// A person's config files (cmd-parse.y as the world keeps it): the lexer, the grammar without conditions or blocks,
// each command read as the function it calls, and requests back to text.
//
// From tmux's cmd-parse.y:
// Copyright (c) 2019 Nicholas Marriott <nicholas.marriott@gmail.com>
// ISC licence: see COPYING.
#include "sessions/parse.h"

#include <inttypes.h>

#include "sessions/command.h"
#include "sessions/core.h"
#include "sessions/environment.h"
#include "sessions/options.h"

#include "platform/system.h"

// --- Lists ------------------------------------------------------------------------------------------

void sessions_parsed_commands_drop(struct allocator *a, struct sessions_parsed_commands *cmds) {
    for (size_t i = 0; i < cmds->len; i++) {
        lang_strs_drop(a, &cmds->items[i].words);
    }
    if (cmds->cap != 0) {
        ALLOC_DROP(a, cmds->items, cmds->cap);
    }
    *cmds = (struct sessions_parsed_commands){0};
}

static struct sessions_parsed_command *parse_commands_push(struct allocator *a, struct sessions_parsed_commands *cmds,
                                                           uint32_t line) {
    if (cmds->len == cmds->cap) {
        size_t cap = cmds->cap == 0 ? 8 : cmds->cap * 2;
        cmds->items = SESSIONS_ARRAY_GROW(a, cmds->items, cmds->cap, cap);
        cmds->cap = cap;
    }
    struct sessions_parsed_command *c = &cmds->items[cmds->len++];
    *c = (struct sessions_parsed_command){.line = line};
    return c;
}

// --- The server's environment -------------------------------------------------------------------

static bool parse_core_var(const void *context, str name, struct buf *out) {
    const struct sessions_core *core = context;
    const struct sessions_environment_entry *e = sessions_environment_find(core->environment, name);
    if (e == nullptr || !e->has_value) {
        return false;
    }
    buf_put(out, buf_str(&e->value));
    return true;
}

static bool parse_core_home(const void *context, struct buf *out) {
    const struct sessions_core *core = context;
    const struct sessions_environment_entry *e = sessions_environment_find(core->environment, STR("HOME"));
    if (e != nullptr && e->has_value && e->value.len != 0) {
        buf_put(out, buf_str(&e->value));
        return true;
    }
    size_t was = out->len;
    if (!platform_home(out) || out->len == was) {
        out->len = was;
        return false;
    }
    return true;
}

struct sessions_parse_env sessions_parse_core_env(const struct sessions_core *core) {
    return (struct sessions_parse_env){.context = core, .var = parse_core_var, .home = parse_core_home};
}

// --- The lexer --------------------------------------------------------------------------------------

#define PARSE_EOF (-1)

enum parse_tok_kind {
    PARSE_TOK_NEWLINE,
    PARSE_TOK_SEMI,
    PARSE_TOK_WORD,
    PARSE_TOK_ERROR,
    PARSE_TOK_END,
};

enum parse_quote {
    PARSE_QUOTE_START,
    PARSE_QUOTE_NONE,
    PARSE_QUOTE_DOUBLE,
    PARSE_QUOTE_SINGLE,
};

// The lexer (yylex and its helpers), over bytes as tmux reads a file.
struct parse_lexer {
    struct allocator *a;
    str text;
    size_t off;
    int unget[16];
    size_t nunget;
    uint32_t escapes;
    uint32_t line;
    bool eof;
    bool eol;
    bool has_error;
    struct buf error;
    const struct sessions_parse_env *env;
    // The last word token's text.
    struct buf word;
};

[[gnu::format(printf, 2, 3)]] static void lex_error(struct parse_lexer *lx, const char *format, ...) {
    if (lx->has_error) {
        return;
    }
    lx->has_error = true;
    va_list args;
    va_start(args, format);
    buf_vformat(&lx->error, format, args);
    va_end(args);
}

static int lex_getc1(struct parse_lexer *lx) {
    if (lx->nunget != 0) {
        return lx->unget[--lx->nunget];
    }
    if (lx->off == lx->text.len) {
        return PARSE_EOF;
    }
    return (unsigned char)lx->text.ptr[lx->off++];
}

static void lex_ungetc(struct parse_lexer *lx, int ch) {
    if (ch == PARSE_EOF) {
        return;
    }
    if (lx->nunget == sizeof lx->unget / sizeof lx->unget[0]) {
        fault("parse: too many characters put back");
    }
    lx->unget[lx->nunget++] = ch;
}

// The next character, a backslash before a line end joining the lines (yylex_getc).
static int lex_getc(struct parse_lexer *lx) {
    if (lx->escapes != 0) {
        lx->escapes--;
        return '\\';
    }
    for (;;) {
        int ch = lex_getc1(lx);
        if (ch == '\\') {
            lx->escapes++;
            continue;
        }
        if (ch == '\r' && lx->escapes % 2 == 1) {
            int next = lex_getc1(lx);
            if (next == '\n') {
                ch = '\n';
            } else {
                lex_ungetc(lx, next);
            }
        }
        if (ch == '\n' && lx->escapes % 2 == 1) {
            lx->line++;
            lx->escapes--;
            continue;
        }
        if (lx->escapes != 0) {
            lex_ungetc(lx, ch);
            lx->escapes--;
            return '\\';
        }
        return ch;
    }
}

static bool lex_is_eol(struct parse_lexer *lx, int ch) {
    if (ch == PARSE_EOF || ch == '\n') {
        return true;
    }
    if (ch != '\r') {
        return false;
    }
    int next = lex_getc(lx);
    lex_ungetc(lx, next);
    return next == '\n';
}

// A raw word up to white space or the line's end (yylex_get_word), into out.
static void lex_get_word(struct parse_lexer *lx, int ch, struct buf *out) {
    for (;;) {
        buf_put_byte(out, (char)ch);
        ch = lex_getc(lx);
        if (lex_is_eol(lx, ch) || ch == ' ' || ch == '\t') {
            break;
        }
    }
    lex_ungetc(lx, ch);
}

static bool lex_is_digit(int ch) {
    return ch >= '0' && ch <= '9';
}

static bool lex_is_alpha(int ch) {
    return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z');
}

static int lex_hex_value(int ch) {
    if (lex_is_digit(ch)) {
        return ch - '0';
    }
    if (ch >= 'a' && ch <= 'f') {
        return ch - 'a' + 10;
    }
    if (ch >= 'A' && ch <= 'F') {
        return ch - 'A' + 10;
    }
    return -1;
}

// A code point as UTF-8, into out.
static void lex_put_utf8(struct buf *out, uint32_t c) {
    if (c < 0x80) {
        buf_put_byte(out, (char)c);
    } else if (c < 0x800) {
        buf_put_byte(out, (char)(0xc0 | (c >> 6)));
        buf_put_byte(out, (char)(0x80 | (c & 0x3f)));
    } else if (c < 0x10000) {
        buf_put_byte(out, (char)(0xe0 | (c >> 12)));
        buf_put_byte(out, (char)(0x80 | ((c >> 6) & 0x3f)));
        buf_put_byte(out, (char)(0x80 | (c & 0x3f)));
    } else {
        buf_put_byte(out, (char)(0xf0 | (c >> 18)));
        buf_put_byte(out, (char)(0x80 | ((c >> 12) & 0x3f)));
        buf_put_byte(out, (char)(0x80 | ((c >> 6) & 0x3f)));
        buf_put_byte(out, (char)(0x80 | (c & 0x3f)));
    }
}

// A backslash escape (yylex_token_escape); false is an error.
static bool lex_token_escape(struct parse_lexer *lx, struct buf *out) {
    int ch = lex_getc(lx);
    if (ch >= '4' && ch <= '7') {
        lex_error(lx, "invalid octal escape");
        return false;
    }
    if (ch >= '0' && ch <= '3') {
        int o2 = lex_getc(lx);
        if (o2 >= '0' && o2 <= '7') {
            int o3 = lex_getc(lx);
            if (o3 >= '0' && o3 <= '7') {
                buf_put_byte(out, (char)(64 * (ch - '0') + 8 * (o2 - '0') + (o3 - '0')));
                return true;
            }
        }
        lex_error(lx, "invalid octal escape");
        return false;
    }
    if (ch == PARSE_EOF) {
        return false;
    }
    char kind;
    int size;
    if (ch == 'u') {
        kind = 'u';
        size = 4;
    } else if (ch == 'U') {
        kind = 'U';
        size = 8;
    } else {
        switch (ch) {
        case 'a':
            ch = 0x07;
            break;
        case 'b':
            ch = 0x08;
            break;
        case 'e':
            ch = 0x1b;
            break;
        case 'f':
            ch = 0x0c;
            break;
        case 's':
            ch = ' ';
            break;
        case 'v':
            ch = 0x0b;
            break;
        case 'r':
            ch = '\r';
            break;
        case 'n':
            ch = '\n';
            break;
        case 't':
            ch = '\t';
            break;
        default:
            break;
        }
        buf_put_byte(out, (char)ch);
        return true;
    }
    uint32_t value = 0;
    for (int i = 0; i < size; i++) {
        int c = lex_getc(lx);
        if (c == PARSE_EOF || c == '\n') {
            return false;
        }
        int v = lex_hex_value(c);
        if (v < 0) {
            lex_error(lx, "invalid \\%c argument", kind);
            return false;
        }
        value = value * 16 + (uint32_t)v;
    }
    if (value == 0 || value > 0x10ffff || (value >= 0xd800 && value <= 0xdfff)) {
        lex_error(lx, "invalid \\%c argument", kind);
        return false;
    }
    lex_put_utf8(out, value);
    return true;
}

static bool lex_is_var(int ch, bool first) {
    if (ch == PARSE_EOF || ch == '=') {
        return false;
    }
    if (first && lex_is_digit(ch)) {
        return false;
    }
    return lex_is_alpha(ch) || lex_is_digit(ch) || ch == '_';
}

// `$NAME` or `${NAME}` (yylex_token_variable); false is an error.
static bool lex_token_variable(struct parse_lexer *lx, struct buf *out) {
    int ch = lex_getc(lx);
    if (ch == PARSE_EOF) {
        return false;
    }
    bool brackets = ch == '{';
    struct buf name;
    buf_init(&name, lx->a);
    if (!brackets) {
        if (!lex_is_var(ch, true)) {
            buf_put_byte(out, '$');
            lex_ungetc(lx, ch);
            buf_drop(&name);
            return true;
        }
        buf_put_byte(&name, (char)ch);
    }
    for (;;) {
        ch = lex_getc(lx);
        if (brackets && ch == '}') {
            break;
        }
        if (ch == PARSE_EOF || !lex_is_var(ch, false)) {
            if (!brackets) {
                lex_ungetc(lx, ch);
                break;
            }
            lex_error(lx, "invalid environment variable");
            buf_drop(&name);
            return false;
        }
        if (name.len == 1022) {
            lex_error(lx, "environment variable is too long");
            buf_drop(&name);
            return false;
        }
        buf_put_byte(&name, (char)ch);
    }
    if (lx->env != nullptr && lx->env->var != nullptr) {
        (void)lx->env->var(lx->env->context, buf_str(&name), out);
    }
    buf_drop(&name);
    return true;
}

// `~` or `~user` (yylex_token_tilde); false is an error. `~user` is always one.
static bool lex_token_tilde(struct parse_lexer *lx, struct buf *out) {
    size_t name = 0;
    for (;;) {
        int ch = lex_getc(lx);
        if (lex_is_eol(lx, ch) || ch == '/' || ch == ' ' || ch == '\t' || ch == '"' || ch == '\'') {
            lex_ungetc(lx, ch);
            break;
        }
        if (name == 1022) {
            lex_error(lx, "user name is too long");
            return false;
        }
        name++;
    }
    if (name != 0 || lx->env == nullptr || lx->env->home == nullptr) {
        return false;
    }
    return lx->env->home(lx->env->context, out);
}

// A word: quotes, escapes, `$` and `~` (yylex_token), into lx->word; false is an error.
static bool lex_token(struct parse_lexer *lx, int ch) {
    struct buf *out = &lx->word;
    buf_clear(out);
    enum parse_quote state = PARSE_QUOTE_NONE;
    enum parse_quote last = PARSE_QUOTE_START;
    for (;;) {
        if (ch == PARSE_EOF) {
            break;
        }
        if (state == PARSE_QUOTE_NONE && ch == '\r') {
            ch = lex_getc(lx);
            if (ch != '\n') {
                lex_ungetc(lx, ch);
                ch = '\r';
            }
        }
        if (ch == '\n') {
            if (state == PARSE_QUOTE_NONE) {
                break;
            }
            lx->line++;
        }
        if (state == PARSE_QUOTE_NONE && (ch == ' ' || ch == '\t' || ch == ';' || ch == '}')) {
            break;
        }

        // In quotes a line end stays; spaces after it and a comment line go.
        if (ch == '\n' && state != PARSE_QUOTE_NONE) {
            buf_put_byte(out, '\n');
            do {
                ch = lex_getc(lx);
            } while (ch == ' ' || ch == '\t');
            if (ch != '#') {
                continue;
            }
            ch = lex_getc(lx);
            if (ch == ',' || ch == '#' || ch == '{' || ch == '}' || ch == ':') {
                lex_ungetc(lx, ch);
                ch = '#';
            } else {
                do {
                    ch = lex_getc(lx);
                } while (ch != '\n' && ch != PARSE_EOF);
            }
            continue;
        }

        bool skip = false;
        if (ch == '\\' && state != PARSE_QUOTE_SINGLE) {
            if (!lex_token_escape(lx, out)) {
                return false;
            }
            skip = true;
        } else if (ch == '~' && last != state && state != PARSE_QUOTE_SINGLE) {
            if (!lex_token_tilde(lx, out)) {
                return false;
            }
            skip = true;
        } else if (ch == '$' && state != PARSE_QUOTE_SINGLE) {
            if (!lex_token_variable(lx, out)) {
                return false;
            }
            skip = true;
        }
        if (!skip) {
            // Quotes start and end (and go).
            if (ch == '\'' && (state == PARSE_QUOTE_NONE || state == PARSE_QUOTE_SINGLE)) {
                state = state == PARSE_QUOTE_NONE ? PARSE_QUOTE_SINGLE : PARSE_QUOTE_NONE;
                ch = lex_getc(lx);
                continue;
            }
            if (ch == '"' && (state == PARSE_QUOTE_NONE || state == PARSE_QUOTE_DOUBLE)) {
                state = state == PARSE_QUOTE_NONE ? PARSE_QUOTE_DOUBLE : PARSE_QUOTE_NONE;
                ch = lex_getc(lx);
                continue;
            }
            buf_put_byte(out, (char)ch);
        }
        last = state;
        ch = lex_getc(lx);
    }
    lex_ungetc(lx, ch);
    return true;
}

// The next token (yylex, without conditions, formats, assignments or blocks); a word's text is
// lx->word.
static enum parse_tok_kind lex_next(struct parse_lexer *lx) {
    if (lx->eol) {
        lx->line++;
    }
    lx->eol = false;
    for (;;) {
        int ch = lex_getc(lx);
        if (ch == PARSE_EOF) {
            // Every text ends with a line end.
            if (lx->eof) {
                return PARSE_TOK_END;
            }
            lx->eof = true;
            return PARSE_TOK_NEWLINE;
        }
        if (ch == ' ' || ch == '\t') {
            continue;
        }
        if (ch == '\r') {
            ch = lex_getc(lx);
            if (ch != '\n') {
                lex_ungetc(lx, ch);
                ch = '\r';
            }
        }
        if (ch == '\n') {
            lx->eol = true;
            return PARSE_TOK_NEWLINE;
        }
        if (ch == ';') {
            return PARSE_TOK_SEMI;
        }
        if (ch == '{' || ch == '}') {
            lex_error(lx, "{ } blocks are not part of the world's config");
            return PARSE_TOK_ERROR;
        }
        if (ch == '#') {
            // A comment, to the end of the line.
            int next = lex_getc(lx);
            while (next != '\n' && next != PARSE_EOF) {
                next = lex_getc(lx);
            }
            if (next == '\n') {
                lx->line++;
                return PARSE_TOK_NEWLINE;
            }
            continue;
        }
        if (ch == '%') {
            // All % or digits is a word; anything else was a condition.
            buf_clear(&lx->word);
            lex_get_word(lx, '%', &lx->word);
            bool plain = true;
            for (size_t i = 0; i < lx->word.len; i++) {
                if (lx->word.ptr[i] != '%' && !lex_is_digit((unsigned char)lx->word.ptr[i])) {
                    plain = false;
                }
            }
            if (plain) {
                return PARSE_TOK_WORD;
            }
            lex_error(lx, "%.*s is not part of the world's config", (int)lx->word.len, lx->word.ptr);
            return PARSE_TOK_ERROR;
        }
        return lex_token(lx, ch) ? PARSE_TOK_WORD : PARSE_TOK_ERROR;
    }
}

// --- The grammar ------------------------------------------------------------------------------------

// The lexer's error: its line and message (syntax error when it gave none).
static void parse_fail(struct parse_lexer *lx, uint32_t *line, struct buf *msg) {
    *line = lx->line;
    buf_put(msg, lx->has_error ? buf_str(&lx->error) : STR("syntax error"));
}

// Text as commands' words: statements a line each, commands on a line separated by `;`; on failure the line it was
// found on and the message alone.
STATUS static enum status parse_lines(struct allocator *a, str text, uint32_t first,
                                      const struct sessions_parse_env *env, struct sessions_parsed_commands *out,
                                      uint32_t *line, struct buf *msg) {
    struct parse_lexer lx = {.a = a, .text = text, .line = first, .env = env};
    buf_init(&lx.error, a);
    buf_init(&lx.word, a);
    enum status result = status_ok;
    enum parse_tok_kind tok = lex_next(&lx);
    for (;;) {
        // statement: empty, or commands; then a line end.
        if (tok == PARSE_TOK_END) {
            break;
        }
        if (tok == PARSE_TOK_NEWLINE) {
            tok = lex_next(&lx);
            continue;
        }
        if (tok == PARSE_TOK_SEMI || tok == PARSE_TOK_ERROR) {
            parse_fail(&lx, line, msg);
            result = status_failed;
            break;
        }
        // commands: command (';' command?)*
        for (;;) {
            struct lang_strs words = {0};
            while (tok == PARSE_TOK_WORD) {
                lang_strs_push(a, &words, buf_str(&lx.word));
                tok = lex_next(&lx);
            }
            if (words.len != 0) {
                parse_commands_push(a, out, lx.line)->words = words;
            }
            if (tok == PARSE_TOK_SEMI) {
                tok = lex_next(&lx);
                while (tok == PARSE_TOK_SEMI) {
                    tok = lex_next(&lx);
                }
                if (tok == PARSE_TOK_WORD) {
                    continue;
                }
            }
            break;
        }
        if (tok == PARSE_TOK_NEWLINE) {
            tok = lex_next(&lx);
        } else if (tok == PARSE_TOK_END) {
            break;
        } else {
            parse_fail(&lx, line, msg);
            result = status_failed;
            break;
        }
    }
    buf_drop(&lx.error);
    buf_drop(&lx.word);
    return result;
}

STATUS enum status sessions_parse_config_to_functions(struct allocator *a, str text,
                                                      const struct sessions_parse_env *env, bool command,
                                                      struct sessions_actions *out, uint32_t *line,
                                                      struct error *err) {
    struct sessions_parsed_commands cmds = {0};
    struct buf msg;
    buf_init(&msg, a);
    uint32_t at = 0;
    enum status result = parse_lines(a, text, 1, env, &cmds, &at, &msg);
    if (result != status_ok) {
        error_set(err, "%.*s", (int)msg.len, msg.ptr);
    }
    buf_drop(&msg);
    // Read whole first: a file with an error calls nothing.
    struct sessions_actions read;
    sessions_actions_init(&read);
    for (size_t i = 0; i < cmds.len && result == status_ok; i++) {
        const struct sessions_parsed_command *c = &cmds.items[i];
        at = c->line;
        struct lang_request *r = lang_new(a, &lang_request_desc);
        if (lang_words_parse(a, c->words.items, c->words.len, r, err) != status_ok) {
            lang_free(a, &lang_request_desc, r);
            result = status_failed;
            break;
        }
        if (r->request_case == lang_request_request_none) {
            lang_free(a, &lang_request_desc, r);
            error_set(err, "an empty request");
            result = status_failed;
            break;
        }
        struct sessions_action action;
        if ((command ? sessions_action_command(a, r, &action, err) : sessions_action_function(a, r, &action, err)) !=
            status_ok) {
            result = status_failed;
            break;
        }
        sessions_actions_push(a, &read, action);
    }
    sessions_parsed_commands_drop(a, &cmds);
    if (result != status_ok) {
        if (line != nullptr) {
            *line = at;
        }
        sessions_actions_drop(a, &read);
        return status_failed;
    }
    for (size_t i = 0; i < read.len; i++) {
        sessions_actions_push(a, out, read.items[i]);
        read.items[i] = sessions_action_handler("");
    }
    sessions_actions_drop(a, &read);
    return status_ok;
}

// --- Requests back to text ------------------------------------------------------------------------

void sessions_parse_request_to_words(struct allocator *a, const struct lang_request *request, struct lang_strs *out) {
    (void)lang_words_print(a, request, out);
}

str sessions_parse_request_command(const struct lang_request *request) {
    const char *name = request == nullptr ? nullptr : lang_command_name(request);
    return name == nullptr ? (str){0} : str_from(name);
}

void sessions_parse_request_line(struct allocator *a, const struct lang_request *request, struct buf *out) {
    struct lang_strs words = {0};
    sessions_parse_request_to_words(a, request, &words);
    for (size_t i = 0; i < words.len; i++) {
        if (i != 0) {
            buf_put_byte(out, ' ');
        }
        if (str_eq(words.items[i], STR(";"))) {
            buf_put_byte(out, ';');
        } else {
            sessions_args_escape(words.items[i], out);
        }
    }
    lang_strs_drop(a, &words);
}
