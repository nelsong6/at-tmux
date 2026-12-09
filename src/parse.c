// A person's command line and plain config files (cmd-parse.y as the world keeps it): the lexer,
// the grammar without conditions or blocks, aliases, `key bind` chains, and requests back to text.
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

void sessions_parsed_requests_drop(struct allocator *a, struct sessions_parsed_requests *requests) {
    for (size_t i = 0; i < requests->len; i++) {
        lang_free(a, &lang_request_desc, requests->items[i].request);
    }
    if (requests->cap != 0) {
        ALLOC_DROP(a, requests->items, requests->cap);
    }
    *requests = (struct sessions_parsed_requests){0};
}

static void parse_requests_push(struct allocator *a, struct sessions_parsed_requests *out, struct lang_request *request,
                                uint32_t line) {
    if (out->len == out->cap) {
        size_t cap = out->cap == 0 ? 8 : out->cap * 2;
        out->items = SESSIONS_ARRAY_GROW(a, out->items, out->cap, cap);
        out->cap = cap;
    }
    out->items[out->len++] = (struct sessions_parsed_request){.request = request, .line = line};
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

static bool parse_core_alias(const void *context, str name, struct buf *out) {
    const struct sessions_core *core = context;
    const struct sessions_option_item *o = sessions_options_get_item(
        core, (struct sessions_place){.kind = SESSIONS_PLACE_SERVER}, STR("command-alias"), nullptr);
    if (o == nullptr || o->value.kind != SESSIONS_VALUE_ARRAY) {
        return false;
    }
    for (size_t i = 0; i < sessions_map_count(&o->value.array); i++) {
        const struct sessions_option_array_item *ai = sessions_map_at(&o->value.array, i);
        if (ai->value.kind != SESSIONS_VALUE_STRING) {
            continue;
        }
        str s = buf_str(&ai->value.string);
        size_t eq = str_find(s, STR("="));
        if (eq == s.len || !str_eq(str_slice(s, 0, eq), name)) {
            continue;
        }
        buf_put(out, str_slice(s, eq + 1, s.len - eq - 1));
        return true;
    }
    return false;
}

struct sessions_parse_env sessions_parse_core_env(const struct sessions_core *core) {
    return (struct sessions_parse_env){
        .context = core, .var = parse_core_var, .home = parse_core_home, .alias = parse_core_alias};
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

// The error as it is reported: `file:line: message`, or the message alone with no file
// (cmd_parse_get_error).
static void parse_located(struct error *err, const struct sessions_parse_input *input, uint32_t line, str msg) {
    if (input != nullptr && input->has_file) {
        error_set(err, "%.*s:%" PRIu32 ": %.*s", (int)input->file.len, input->file.ptr, line, (int)msg.len, msg.ptr);
    } else {
        error_set(err, "%.*s", (int)msg.len, msg.ptr);
    }
}

// The lexer's error: its line and message (syntax error when it gave none).
static void parse_fail(struct parse_lexer *lx, uint32_t *line, struct buf *msg) {
    *line = lx->line;
    buf_put(msg, lx->has_error ? buf_str(&lx->error) : STR("syntax error"));
}

// sessions_parse_commands, its error the line it was found on and the message alone.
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

STATUS enum status sessions_parse_commands(struct allocator *a, str text, const struct sessions_parse_input *input,
                                           const struct sessions_parse_env *env, struct sessions_parsed_commands *out,
                                           struct error *err) {
    uint32_t line = 0;
    struct buf msg;
    buf_init(&msg, a);
    enum status s = parse_lines(a, text, input == nullptr ? 0 : input->line, env, out, &line, &msg);
    if (s != status_ok) {
        parse_located(err, input, line, buf_str(&msg));
    }
    buf_drop(&msg);
    return s;
}

void sessions_parse_split_commands(struct allocator *a, const str *words, size_t count,
                                   struct sessions_parsed_commands *out) {
    struct lang_strs cmd = {0};
    struct buf word;
    buf_init(&word, a);
    for (size_t i = 0; i < count; i++) {
        buf_clear(&word);
        buf_put(&word, words[i]);
        bool end = false;
        if (word.len != 0 && word.ptr[word.len - 1] == ';') {
            word.len--;
            if (word.len != 0 && word.ptr[word.len - 1] == '\\') {
                word.ptr[word.len - 1] = ';';
            } else {
                end = true;
            }
        }
        if (!end || word.len != 0) {
            lang_strs_push(a, &cmd, buf_str(&word));
        }
        if (end) {
            parse_commands_push(a, out, 0)->words = cmd;
            cmd = (struct lang_strs){0};
        }
    }
    if (cmd.len != 0) {
        parse_commands_push(a, out, 0)->words = cmd;
    } else {
        lang_strs_drop(a, &cmd);
    }
    buf_drop(&word);
}

// The language's reader gives the request; an empty one is an error. Into a new request.
STATUS static enum status parse_read(struct allocator *a, const str *words, size_t count, struct lang_request **out,
                                     struct error *err) {
    struct lang_request *r = lang_new(a, &lang_request_desc);
    if (lang_words_parse(a, words, count, r, err) != status_ok) {
        lang_free(a, &lang_request_desc, r);
        return status_failed;
    }
    if (r->request_case == lang_request_request_none) {
        lang_free(a, &lang_request_desc, r);
        error_set(err, "an empty request");
        return status_failed;
    }
    *out = r;
    return status_ok;
}

// Whether a command's flag template gives flag a value (`T:`).
static bool parse_flag_takes(const char *template, char flag) {
    for (size_t i = 0; template[i] != '\0'; i++) {
        if (template[i] == flag) {
            return template[i + 1] == ':';
        }
    }
    return false;
}

// `key bind` with its action words split at `;` words into several commands: the action is a Batch
// of them (one command stays one request).
STATUS static enum status parse_key_bind(struct allocator *a, const str *words, size_t count, size_t used,
                                         const char *template, struct lang_request **out, struct error *err) {
    // Past the flags (and their values) is the key; after it the action's words.
    size_t i = used;
    while (i < count) {
        if (!str_starts_with(words[i], STR("-"))) {
            break;
        }
        str rest = str_slice(words[i], 1, words[i].len - 1);
        if (rest.len == 0) {
            break;
        }
        i++;
        if (str_eq(rest, STR("-"))) {
            break;
        }
        for (size_t at = 0; at < rest.len; at++) {
            if (parse_flag_takes(template, rest.ptr[at])) {
                if (at + 1 == rest.len) {
                    i++;
                }
                break;
            }
        }
    }
    size_t key_at = i;
    if (key_at + 1 >= count) {
        return parse_read(a, words, count, out, err);
    }
    struct sessions_parsed_commands parts = {0};
    sessions_parse_split_commands(a, &words[key_at + 1], count - key_at - 1, &parts);
    enum status result = status_ok;
    // The key bind's own words: up to the key, then the first command's (or every part's, for one).
    struct lang_strs head = {0};
    for (size_t k = 0; k <= key_at; k++) {
        lang_strs_push(a, &head, words[k]);
    }
    if (parts.len <= 1) {
        for (size_t p = 0; p < parts.len; p++) {
            for (size_t k = 0; k < parts.items[p].words.len; k++) {
                lang_strs_push(a, &head, parts.items[p].words.items[k]);
            }
        }
        result = parse_read(a, head.items, head.len, out, err);
        lang_strs_drop(a, &head);
        sessions_parsed_commands_drop(a, &parts);
        return result;
    }
    struct lang_batch *batch = lang_new(a, &lang_batch_desc);
    for (size_t p = 0; p < parts.len && result == status_ok; p++) {
        struct lang_request *r = nullptr;
        result = parse_read(a, parts.items[p].words.items, parts.items[p].words.len, &r, err);
        if (result == status_ok) {
            struct lang_request *item = lang_list_push(a, &lang_request_desc, &batch->requests);
            *item = *r;
            *r = (struct lang_request){0};
            lang_free(a, &lang_request_desc, r);
        }
    }
    struct lang_request *bind = nullptr;
    if (result == status_ok) {
        for (size_t k = 0; k < parts.items[0].words.len; k++) {
            lang_strs_push(a, &head, parts.items[0].words.items[k]);
        }
        result = parse_read(a, head.items, head.len, &bind, err);
    }
    if (result == status_ok) {
        struct lang_key_bind *kb = lang_request_get_key_bind(bind);
        if (kb != nullptr) {
            struct lang_request *wrapped = lang_new(a, &lang_request_desc);
            lang_request_set_batch(wrapped, batch);
            batch = nullptr;
            lang_free(a, &lang_action_desc, kb->action);
            kb->action = lang_new(a, &lang_action_desc);
            lang_action_set_request(kb->action, wrapped);
        }
        *out = bind;
    }
    lang_free(a, &lang_batch_desc, batch);
    lang_strs_drop(a, &head);
    sessions_parsed_commands_drop(a, &parts);
    return result;
}

STATUS static enum status parse_command_request(struct allocator *a, const str *words, size_t count,
                                                const struct sessions_parse_env *env, bool aliases, uint32_t line,
                                                struct sessions_parsed_requests *out, struct error *err);

// An alias in place of a command's first word (cmd_parse_expand_alias): its text's commands, the
// command's other words added to the last. An alias named as a command stands in for it only when
// given no other words (TMUX-268). *expanded false: no alias here.
STATUS static enum status parse_expand_alias(struct allocator *a, const str *words, size_t count,
                                             const struct sessions_parse_env *env, uint32_t line,
                                             struct sessions_parsed_requests *out, bool *expanded, struct error *err) {
    *expanded = false;
    if (count == 0 || env == nullptr || env->alias == nullptr) {
        return status_ok;
    }
    struct buf text;
    buf_init(&text, a);
    if (!env->alias(env->context, words[0], &text)) {
        buf_drop(&text);
        return status_ok;
    }
    struct sessions_parsed_commands cmds = {0};
    struct sessions_parse_input none = {0};
    enum status result = sessions_parse_commands(a, buf_str(&text), &none, env, &cmds, err);
    buf_drop(&text);
    if (result != status_ok) {
        sessions_parsed_commands_drop(a, &cmds);
        return status_failed;
    }
    if (count > 1 && lang_command_named(words[0]) != nullptr) {
        bool same = false;
        if (cmds.len == 1) {
            const struct lang_command *c = nullptr;
            size_t used;
            char flag;
            struct error ignored;
            same = lang_words_find(cmds.items[0].words.items, cmds.items[0].words.len, &c, &used, &flag, &ignored) ==
                       status_ok &&
                   str_eq(str_from(c->name), words[0]);
        }
        if (!same) {
            sessions_parsed_commands_drop(a, &cmds);
            return status_ok;
        }
    }
    *expanded = true;
    if (cmds.len != 0) {
        struct lang_strs *last = &cmds.items[cmds.len - 1].words;
        for (size_t i = 1; i < count; i++) {
            lang_strs_push(a, last, words[i]);
        }
    }
    for (size_t i = 0; i < cmds.len && result == status_ok; i++) {
        result =
            parse_command_request(a, cmds.items[i].words.items, cmds.items[i].words.len, env, false, line, out, err);
    }
    sessions_parsed_commands_drop(a, &cmds);
    return result;
}

// One command's words as the requests it is, appended to out: an alias expanded, `key bind`'s
// chain (`\;` in its action) made a Batch.
STATUS static enum status parse_command_request(struct allocator *a, const str *words, size_t count,
                                                const struct sessions_parse_env *env, bool aliases, uint32_t line,
                                                struct sessions_parsed_requests *out, struct error *err) {
    if (aliases) {
        bool expanded;
        if (parse_expand_alias(a, words, count, env, line, out, &expanded, err) != status_ok) {
            return status_failed;
        }
        if (expanded) {
            return status_ok;
        }
    }
    const struct lang_command *c = nullptr;
    size_t used = 0;
    char flag = 0;
    struct error ignored;
    struct lang_request *r = nullptr;
    enum status result;
    if (lang_words_find(words, count, &c, &used, &flag, &ignored) == status_ok &&
        str_eq(str_from(c->name), STR("key bind"))) {
        result = parse_key_bind(a, words, count, used, c->template, &r, err);
    } else {
        result = parse_read(a, words, count, &r, err);
    }
    if (result == status_ok) {
        parse_requests_push(a, out, r, line);
    }
    return result;
}

STATUS enum status sessions_parse_build(struct allocator *a, const struct sessions_parsed_commands *cmds,
                                        const struct sessions_parse_input *input, const struct sessions_parse_env *env,
                                        struct sessions_parsed_requests *out, struct error *err) {
    for (size_t i = 0; i < cmds->len; i++) {
        const struct sessions_parsed_command *c = &cmds->items[i];
        struct error e;
        if (parse_command_request(a, c->words.items, c->words.len, env, true, c->line, out, &e) != status_ok) {
            parse_located(err, input, c->line, error_text(&e));
            return status_failed;
        }
    }
    return status_ok;
}

STATUS enum status sessions_parse_words_to_requests(struct allocator *a, const str *words, size_t count,
                                                    struct sessions_parsed_requests *out, struct error *err) {
    struct sessions_parsed_commands cmds = {0};
    sessions_parse_split_commands(a, words, count, &cmds);
    enum status result = status_ok;
    for (size_t i = 0; i < cmds.len && result == status_ok; i++) {
        result =
            parse_command_request(a, cmds.items[i].words.items, cmds.items[i].words.len, nullptr, false, 0, out, err);
    }
    sessions_parsed_commands_drop(a, &cmds);
    return result;
}

STATUS enum status sessions_parse_text_to_requests(struct allocator *a, str text,
                                                   const struct sessions_parse_input *input,
                                                   const struct sessions_parse_env *env,
                                                   struct sessions_parsed_requests *out, struct error *err) {
    struct sessions_parsed_commands cmds = {0};
    enum status result = sessions_parse_commands(a, text, input, env, &cmds, err);
    if (result == status_ok) {
        result = sessions_parse_build(a, &cmds, input, env, out, err);
    }
    sessions_parsed_commands_drop(a, &cmds);
    return result;
}

STATUS enum status sessions_parse_config_to_requests_in(struct allocator *a, str text,
                                                        const struct sessions_parse_env *env,
                                                        struct lang_request ***out, size_t *count, uint32_t *line,
                                                        struct error *err) {
    struct sessions_parsed_commands cmds = {0};
    struct buf msg;
    buf_init(&msg, a);
    uint32_t at = 0;
    enum status result = parse_lines(a, text, 1, env, &cmds, &at, &msg);
    if (result != status_ok) {
        error_set(err, "%.*s", (int)msg.len, msg.ptr);
        *line = at;
    }
    buf_drop(&msg);
    struct sessions_parsed_requests requests = {0};
    for (size_t i = 0; i < cmds.len && result == status_ok; i++) {
        const struct sessions_parsed_command *c = &cmds.items[i];
        if (parse_command_request(a, c->words.items, c->words.len, env, false, c->line, &requests, err) != status_ok) {
            *line = c->line;
            result = status_failed;
        }
    }
    sessions_parsed_commands_drop(a, &cmds);
    if (result != status_ok) {
        sessions_parsed_requests_drop(a, &requests);
        return status_failed;
    }
    *out = nullptr;
    *count = requests.len;
    if (requests.len != 0) {
        *out = ALLOC(a, struct lang_request *, requests.len);
        for (size_t i = 0; i < requests.len; i++) {
            (*out)[i] = requests.items[i].request;
        }
        ALLOC_DROP(a, requests.items, requests.cap);
    } else if (requests.cap != 0) {
        ALLOC_DROP(a, requests.items, requests.cap);
    }
    return status_ok;
}

STATUS enum status sessions_parse_config_to_requests(struct allocator *a, str text, struct lang_request ***out,
                                                     size_t *count, struct error *err) {
    uint32_t line;
    return sessions_parse_config_to_requests_in(a, text, nullptr, out, count, &line, err);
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
