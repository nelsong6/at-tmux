// A person's command line and plain config files (cmd-parse.y as the world keeps it): words,
// single and double quotes, backslash escapes, `$VAR` and `~`, `#` comments, `\` continuations,
// CRLF, `;` between commands, and `\;` inside `key bind` making its action a chain (a Batch). The
// words of each command become the typed request they are through the language's own reader
// (lang_words_parse), so this parser and the tools agree by construction. Not ported (a stated
// difference: tmux's config scripting is not the world's): `%if`/`%elif`/`%else`/`%endif`,
// `%hidden`, `VAR=value` lines, `{ }` blocks and formats in command text.
#ifndef SESSIONS_PARSE_H
#define SESSIONS_PARSE_H

#include "base.h"
#include "language.h"

struct sessions_core;

// What `$NAME`, `~` and an alias read while parsing. Each appends to out and says whether it had
// one; a function left nullptr has none. `~user` is always an error: the world reads no other
// account's home.
struct sessions_parse_env {
    const void *context;
    // A variable's value; false when unset (it expands to nothing).
    bool (*var)(const void *context, str name, struct buf *out);
    // `~`'s home folder; false makes the word an error.
    bool (*home)(const void *context, struct buf *out);
    // An alias's command text (command-alias `name=text`).
    bool (*alias)(const void *context, str name, struct buf *out);
};

// The server's: the global environment's variables, `~` its HOME when set and not empty (else the
// account's home folder), and the server's command-alias option.
struct sessions_parse_env sessions_parse_core_env(const struct sessions_core *core);

// Where text comes from, for errors (`file:line: message`) and the first line's number.
struct sessions_parse_input {
    bool has_file;
    str file;
    uint32_t line;
};

// One command as parsed: its words (owned) and the line it was read on.
struct sessions_parsed_command {
    struct lang_strs words;
    uint32_t line;
};

struct sessions_parsed_commands {
    struct sessions_parsed_command *items;
    size_t len;
    size_t cap;
};

void sessions_parsed_commands_drop(struct allocator *a, struct sessions_parsed_commands *cmds);

// One request as built (owned), with the line its command was read on.
struct sessions_parsed_request {
    struct lang_request *request;
    uint32_t line;
};

struct sessions_parsed_requests {
    struct sessions_parsed_request *items;
    size_t len;
    size_t cap;
};

void sessions_parsed_requests_drop(struct allocator *a, struct sessions_parsed_requests *requests);

// Text as commands' words (cmd_parse_do_buffer and the grammar without conditions or blocks):
// statements a line each, commands on a line separated by `;`. env nullptr reads nothing. The
// error is `file:line: message`, or the message alone with no file.
STATUS enum status sessions_parse_commands(struct allocator *a, str text, const struct sessions_parse_input *input,
                                           const struct sessions_parse_env *env, struct sessions_parsed_commands *out,
                                           struct error *err);
// Words as commands, split at words ending in an unescaped `;` (cmd_parse_from_arguments): `a;`
// ends a command and is `a`, `;` alone only ends one, `a\;` is the word `a;`. Appended to out, each
// with line 0.
void sessions_parse_split_commands(struct allocator *a, const str *words, size_t count,
                                   struct sessions_parsed_commands *out);
// The requests parsed commands are, each with its line, appended to out; the first error as
// `file:line: message` (cmd_parse_build_commands).
STATUS enum status sessions_parse_build(struct allocator *a, const struct sessions_parsed_commands *cmds,
                                        const struct sessions_parse_input *input, const struct sessions_parse_env *env,
                                        struct sessions_parsed_requests *out, struct error *err);
// A person's command line as typed requests: its words split at `;` (from the shell's words;
// cmd_parse_from_arguments), each command read by the language. Nothing is expanded.
STATUS enum status sessions_parse_words_to_requests(struct allocator *a, const str *words, size_t count,
                                                    struct sessions_parsed_requests *out, struct error *err);
// Command text (a config's, a prompt's) as requests with their lines, in env.
STATUS enum status sessions_parse_text_to_requests(struct allocator *a, str text,
                                                   const struct sessions_parse_input *input,
                                                   const struct sessions_parse_env *env,
                                                   struct sessions_parsed_requests *out, struct error *err);
// A config's text as requests (option defaults hold such text): no variables or aliases. *out is
// an array of count requests (the caller's: each with lang_free, the array with ALLOC_DROP).
STATUS enum status sessions_parse_config_to_requests(struct allocator *a, str text, struct lang_request ***out,
                                                     size_t *count, struct error *err);
// The same with `$VAR`, `~` and aliases read from env: a config file the server loads reads its
// global environment and command-alias. On failure *line is the line the error was found on.
STATUS enum status sessions_parse_config_to_requests_in(struct allocator *a, str text,
                                                        const struct sessions_parse_env *env,
                                                        struct lang_request ***out, size_t *count, uint32_t *line,
                                                        struct error *err);
// A request as the words a person types for it (a Batch's separated by `;` words), appended to out.
void sessions_parse_request_to_words(struct allocator *a, const struct lang_request *request, struct lang_strs *out);
// The command a request runs, its noun and verb ("pane split"); empty for a Batch and the requests
// that are no command.
str sessions_parse_request_command(const struct lang_request *request);
// A request as one line of text, each word quoted where it needs it (sessions_args_escape), a
// Batch's commands joined by ` ; ` (cmd_print, cmd_list_print); appended to out.
void sessions_parse_request_line(struct allocator *a, const struct lang_request *request, struct buf *out);

#endif
