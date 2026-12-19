// A person's config files (cmd-parse.y as the world keeps it): words, single and double quotes, backslash escapes,
// `$VAR` and `~`, `#` comments, `\` continuations, CRLF, `;` between commands, and `\;` inside an action making it a
// chain (a Batch, read by the language). The words of each command become the function it calls, with its typed
// arguments, through the language's own reader (lang_words_parse), so this parser and the shell agree by
// construction. Nothing here reads a command a person types in the shell: that is the function itself, called
// (calls.h's sessions_call_function). Not ported (a stated difference: tmux's config scripting is not the world's):
// `%if`/`%elif`/`%else`/`%endif`, `%hidden`, `VAR=value` lines, `{ }` blocks, aliases and formats in command text.
#ifndef SESSIONS_PARSE_H
#define SESSIONS_PARSE_H

#include "base.h"
#include "language.h"

#include "sessions/key_bindings.h"

struct sessions_core;

// What `$NAME` and `~` read while parsing. Each appends to out and says whether it had one; a function left nullptr
// has none. `~user` is always an error: the world reads no other account's home.
struct sessions_parse_env {
    const void *context;
    // A variable's value; false when unset (it expands to nothing).
    bool (*var)(const void *context, str name, struct buf *out);
    // `~`'s home folder; false makes the word an error.
    bool (*home)(const void *context, struct buf *out);
};

// The server's: the global environment's variables, and `~` its HOME when set and not empty (else the account's home
// folder).
struct sessions_parse_env sessions_parse_core_env(const struct sessions_core *core);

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

// A config's text (a file's, a prompt's answer, a command option's value) as the functions its commands call, each
// with its arguments, appended to out in order: read whole first, so text with an error adds nothing. env nullptr
// reads no variables. command: each is a person's command (sessions_action_command), else a binding's or a hook's
// (sessions_action_function). On failure *line (line nullptr: not said) is the line the error was found on.
STATUS enum status sessions_parse_config_to_functions(struct allocator *a, str text,
                                                      const struct sessions_parse_env *env, bool command,
                                                      struct sessions_actions *out, uint32_t *line,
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
