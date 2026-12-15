// The command line and config parser (command/parse.rs's tests): words, quotes, escapes and
// expansions, lines and continuations, errors with their lines, `;` on a command line, quoting back,
// requests through the language, `key bind` chains, and conf-crlf.sh's cases.
#include <test_harness.h>

#include "sessions/command.h"
#include "sessions/parse.h"

static bool env_var(const void *context, str name, struct buf *out) {
    (void)context;
    if (!str_eq(name, STR("X"))) {
        return false;
    }
    buf_put(out, STR("ex"));
    return true;
}

static bool env_home(const void *context, struct buf *out) {
    (void)context;
    buf_put(out, STR("/home/n"));
    return true;
}

static bool env_alias(const void *context, str name, struct buf *out) {
    (void)context;
    if (!str_eq(name, STR("two"))) {
        return false;
    }
    buf_put(out, STR("tab next ; tab previous"));
    return true;
}

static const struct sessions_parse_env ENV = {.var = env_var, .home = env_home, .alias = env_alias};

// Commands' words as `[w,w][w]`, into out.
static void render(const struct sessions_parsed_commands *cmds, struct buf *out) {
    for (size_t i = 0; i < cmds->len; i++) {
        buf_put_byte(out, '[');
        for (size_t k = 0; k < cmds->items[i].words.len; k++) {
            if (k != 0) {
                buf_put_byte(out, ',');
            }
            buf_put(out, cmds->items[i].words.items[k]);
        }
        buf_put_byte(out, ']');
    }
}

// Whether text parses (no file, line 0) to the commands want renders.
static bool words_are(const char *text, const char *want) {
    struct allocator *a = alloc_heap();
    struct sessions_parse_input input = {0};
    struct sessions_parsed_commands cmds = {0};
    struct error err;
    bool ok = sessions_parse_commands(a, str_from(text), &input, &ENV, &cmds, &err) == status_ok;
    struct buf b;
    buf_init(&b, a);
    render(&cmds, &b);
    ok = ok && str_eq(buf_str(&b), str_from(want));
    buf_drop(&b);
    sessions_parsed_commands_drop(a, &cmds);
    return ok;
}

// Whether text fails to parse with input, its error want.
static bool fails_with(const char *text, const struct sessions_parse_input *input, const char *want) {
    struct allocator *a = alloc_heap();
    struct sessions_parsed_commands cmds = {0};
    struct error err;
    bool failed = sessions_parse_commands(a, str_from(text), input, &ENV, &cmds, &err) != status_ok;
    sessions_parsed_commands_drop(a, &cmds);
    return failed && (want == nullptr || str_eq(error_text(&err), str_from(want)));
}

TEST(words_quotes_escapes_and_expansions) {
    CHECK(words_are("a b\tc", "[a,b,c]"));
    CHECK(words_are("a 'b c' \"d e\"", "[a,b c,d e]"));
    CHECK(words_are("a \"x\\ty\" 'x\\ty'", "[a,x\ty,x\\ty]"));
    CHECK(words_are("a \\e \\101 \\u00e9", "[a,\x1b,A,\xc3\xa9]"));
    CHECK(words_are("a $X ${X}y '$X' \"$X\" $ z", "[a,ex,exy,$X,ex,$,z]"));
    // A `$` ending the text is an error, as tmux's.
    struct sessions_parse_input none = {0};
    CHECK(fails_with("a $", &none, nullptr));
    // An escape of any other character is that character.
    CHECK(words_are("a \\9 \\;", "[a,9,;]"));
    CHECK(words_are("a $UNSET b", "[a,,b]"));
    CHECK(words_are("a ~/f x~ '~'", "[a,/home/n/f,x~,~]"));
    CHECK(words_are("a b'c'd", "[a,bcd]"));
    CHECK(words_are("a 50% %%", "[a,50%,%%]"));
}

TEST(commands_lines_comments_and_continuations) {
    CHECK(words_are("a; b ;c", "[a][b][c]"));
    CHECK(words_are("a \\; b", "[a,;,b]"));
    CHECK(words_are("a ; ; b ;", "[a][b]"));
    CHECK(words_are("# c\n\na # c\nb", "[a][b]"));
    CHECK(words_are("a \\\n b", "[a,b]"));
    CHECK(words_are("a 'x\n  y'", "[a,x\ny]"));
    // CRLF reads as LF, a continuation too; the lines are the physical ones.
    struct allocator *a = alloc_heap();
    struct sessions_parse_input one = {.line = 1};
    struct sessions_parsed_commands crlf = {0};
    struct sessions_parsed_commands lf = {0};
    struct error err;
    CHECK(sessions_parse_commands(a, STR("a \\\r\n b\r\nc\r\n"), &one, &ENV, &crlf, &err) == status_ok);
    CHECK(sessions_parse_commands(a, STR("a \\\n b\nc\n"), &one, &ENV, &lf, &err) == status_ok);
    struct buf x;
    struct buf y;
    buf_init(&x, a);
    buf_init(&y, a);
    render(&crlf, &x);
    render(&lf, &y);
    CHECK_STR_EQ(buf_str(&x), buf_str(&y));
    CHECK_EQ(lf.len, 2);
    CHECK_EQ(crlf.len, 2);
    CHECK_EQ(lf.items[0].line, 2);
    CHECK_EQ(lf.items[1].line, 3);
    CHECK_EQ(crlf.items[0].line, 2);
    CHECK_EQ(crlf.items[1].line, 3);
    buf_drop(&x);
    buf_drop(&y);
    sessions_parsed_commands_drop(a, &crlf);
    sessions_parsed_commands_drop(a, &lf);
}

TEST(errors_with_their_lines) {
    struct sessions_parse_input input = {.has_file = true, .file = STR("f.conf"), .line = 1};
    CHECK(fails_with("a\n; b", &input, "f.conf:2: syntax error"));
    CHECK(fails_with("a\nb \\5", &input, "f.conf:2: invalid octal escape"));
    // A quote left open at the end of the text just ends the word, as in tmux.
    CHECK(words_are("a 'open", "[a,open]"));
    CHECK(fails_with("%if 1", &input, "f.conf:1: %if is not part of the world's config"));
    CHECK(fails_with("a { b }", &input, "f.conf:1: { } blocks are not part of the world's config"));
    CHECK(fails_with("a ${X", &input, "f.conf:1: invalid environment variable"));
    CHECK(fails_with("a \\uzz", &input, "f.conf:1: invalid \\u argument"));
    // A config's error keeps the line it was found on; its file is the caller's to name.
    struct lang_request **requests = nullptr;
    size_t count = 0;
    uint32_t line = 0;
    struct error err;
    CHECK(sessions_parse_config_to_requests_in(alloc_heap(), STR("\n\n; b"), nullptr, &requests, &count, &line, &err) !=
          status_ok);
    CHECK_EQ(line, 3);
    CHECK_STR_EQ(error_text(&err), STR("syntax error"));
}

TEST(a_config_file_reads_the_environment_it_is_given) {
    // The words read the environment given: `~` is its home, `$X` its variable.
    struct allocator *a = alloc_heap();
    struct lang_request **requests = nullptr;
    size_t count = 0;
    uint32_t line = 0;
    struct error err;
    CHECK(sessions_parse_config_to_requests_in(a, STR("option set -g @h ~/x$X"), &ENV, &requests, &count, &line,
                                               &err) == status_ok);
    CHECK_EQ(count, 1);
    struct buf b;
    buf_init(&b, a);
    sessions_parse_request_line(a, requests[0], &b);
    CHECK(str_find(buf_str(&b), STR("/home/n/xex")) != b.len);
    buf_drop(&b);
    for (size_t i = 0; i < count; i++) {
        lang_free(a, &lang_request_desc, requests[i]);
    }
    ALLOC_DROP(a, requests, count);
}

TEST(a_command_line_splits_at_semicolon_words) {
    struct allocator *a = alloc_heap();
    str words[] = {STR("a"), STR("b;"), STR("c"), STR(";"), STR("d\\;"), STR("e")};
    struct sessions_parsed_commands cmds = {0};
    sessions_parse_split_commands(a, words, 6, &cmds);
    struct buf b;
    buf_init(&b, a);
    render(&cmds, &b);
    CHECK_STR_EQ(buf_str(&b), STR("[a,b][c][d;,e]"));
    buf_drop(&b);
    sessions_parsed_commands_drop(a, &cmds);
}

static bool escape_is(const char *word, const char *want) {
    struct buf b;
    buf_init(&b, alloc_heap());
    sessions_args_escape(str_from(word), &b);
    bool same = str_eq(buf_str(&b), str_from(want));
    buf_drop(&b);
    return same;
}

TEST(escape_as_args_escape) {
    CHECK(escape_is("plain", "plain"));
    CHECK(escape_is("", "''"));
    CHECK(escape_is("a b", "\"a b\""));
    CHECK(escape_is("say \"hi\"", "\"say \\\"hi\\\"\""));
    CHECK(escape_is("say\"hi", "'say\"hi'"));
    CHECK(escape_is(";", "\\;"));
    CHECK(escape_is("~", "\\~"));
    CHECK(escape_is("~/x", "\\~/x"));
    CHECK(escape_is("$HOME/x y", "\"\\$HOME/x y\""));
    CHECK(escape_is("tab\there", "tab\\there"));
    CHECK(escape_is("a\\b", "a\\\\b"));
    CHECK(escape_is("\xc3\xa9", "\xc3\xa9"));
    CHECK(escape_is("#{pane_id}", "\"#{pane_id}\""));
}

TEST(requests_through_the_language) {
    struct allocator *a = alloc_heap();
    struct sessions_parse_input none = {0};
    struct sessions_parsed_requests r = {0};
    struct error err;
    CHECK(sessions_parse_text_to_requests(a, STR("tab next ; tab previous"), &none, &ENV, &r, &err) == status_ok);
    CHECK_EQ(r.len, 2);
    CHECK_STR_EQ(sessions_parse_request_command(r.items[0].request), STR("tab next"));
    sessions_parsed_requests_drop(a, &r);

    struct sessions_parse_input c = {.has_file = true, .file = STR("c"), .line = 1};
    CHECK(sessions_parse_text_to_requests(a, STR("nosuch thing"), &c, &ENV, &r, &err) != status_ok);
    CHECK(str_starts_with(error_text(&err), STR("c:1: unknown command")));
    sessions_parsed_requests_drop(a, &r);

    // An alias's commands, the rest of the words on the last.
    CHECK(sessions_parse_text_to_requests(a, STR("two"), &none, &ENV, &r, &err) == status_ok);
    CHECK_EQ(r.len, 2);
    CHECK_STR_EQ(sessions_parse_request_command(r.items[0].request), STR("tab next"));
    CHECK_STR_EQ(sessions_parse_request_command(r.items[1].request), STR("tab previous"));
    sessions_parsed_requests_drop(a, &r);
}

TEST(a_key_bind_chain_is_a_batch) {
    struct allocator *a = alloc_heap();
    struct sessions_parsed_requests r = {0};
    struct error err;
    // From the shell `\;` reaches the server as the word `\;`: not the command line's end.
    str chain[] = {STR("key"), STR("bind"), STR("-T"),  STR("root"), STR("x"),
                   STR("tab"), STR("next"), STR("\\;"), STR("tab"),  STR("previous")};
    CHECK(sessions_parse_words_to_requests(a, chain, 10, &r, &err) == status_ok);
    CHECK_EQ(r.len, 1);
    const struct lang_key_bind *kb = lang_request_get_key_bind(r.items[0].request);
    CHECK(kb != nullptr);
    CHECK_STR_EQ(kb->key, STR("x"));
    CHECK(kb->has_key_table);
    CHECK_STR_EQ(kb->key_table, STR("root"));
    CHECK(kb->action != nullptr && kb->action->action_case == lang_action_is_request);
    const struct lang_batch *batch = lang_request_get_batch(lang_action_get_request(kb->action));
    CHECK(batch != nullptr);
    CHECK_EQ(batch->requests.len, 2);
    sessions_parsed_requests_drop(a, &r);

    // One command stays one request.
    str one[] = {STR("key"), STR("bind"), STR("y"), STR("tab"), STR("next")};
    CHECK(sessions_parse_words_to_requests(a, one, 5, &r, &err) == status_ok);
    kb = lang_request_get_key_bind(r.items[0].request);
    CHECK(kb != nullptr && kb->action != nullptr && kb->action->action_case == lang_action_is_request);
    CHECK(lang_action_get_request(kb->action)->request_case == lang_request_is_tab_next);
    sessions_parsed_requests_drop(a, &r);

    // At the top level `;` ends the command.
    str two[] = {STR("tab"), STR("next"), STR(";"), STR("tab"), STR("previous")};
    CHECK(sessions_parse_words_to_requests(a, two, 5, &r, &err) == status_ok);
    CHECK_EQ(r.len, 2);
    sessions_parsed_requests_drop(a, &r);
}

// The fourth and fifth words of each command text parses to, as `name=value;`, into out.
static bool values(str text, struct buf *out) {
    struct allocator *a = alloc_heap();
    struct sessions_parse_input one = {.line = 1};
    struct sessions_parsed_commands cmds = {0};
    struct error err;
    bool ok = sessions_parse_commands(a, text, &one, &ENV, &cmds, &err) == status_ok;
    for (size_t i = 0; ok && i < cmds.len; i++) {
        const struct lang_strs *w = &cmds.items[i].words;
        buf_put(out, w->len > 3 ? w->items[3] : (str){0});
        buf_put_byte(out, '=');
        buf_put(out, w->len > 4 ? w->items[4] : (str){0});
        buf_put_byte(out, ';');
    }
    sessions_parsed_commands_drop(a, &cmds);
    return ok;
}

// conf-crlf.sh's cases, as far as parsing reads them (its %if blocks are not the world's config):
// LF and CRLF give the same values, a bare CR is data, and an error names its physical line.
TEST(conf_crlf_cases) {
    struct allocator *a = alloc_heap();
    // The file's lines as conf-crlf.sh writes them.
    const char *const lines[] = {
        "option set -g @plain before\\",
        "after",
        "option set -g @double \"double\\",
        "quoted\"",
        "option set -g @single 'single\\",
        "quoted'",
        "option set -g @even two\\\\",
        "option set -g @next next",
        "# This comment continues\\",
        "option set -g @hidden should-not-be-set",
        "option set -g @home ~",
        "option set -g @home-sub ~/sub",
    };
    struct buf lf;
    struct buf crlf;
    buf_init(&lf, a);
    buf_init(&crlf, a);
    for (size_t i = 0; i < sizeof lines / sizeof lines[0]; i++) {
        buf_format(&lf, "%s\n", lines[i]);
        buf_format(&crlf, "%s\r\n", lines[i]);
    }
    const str want = STR("@plain=beforeafter;@double=doublequoted;@single=singlequoted;@even=two\\;@next=next;"
                         "@home=/home/n;@home-sub=/home/n/sub;");
    struct buf got;
    buf_init(&got, a);
    CHECK(values(buf_str(&lf), &got));
    CHECK_STR_EQ(buf_str(&got), want);
    buf_clear(&got);
    CHECK(values(buf_str(&crlf), &got));
    CHECK_STR_EQ(buf_str(&got), want);
    buf_clear(&got);

    // printf's text in conf-crlf.sh: a raw CR, the escape \r, a backslash before a raw CR, and a
    // dollar before that.
    const str bare = STR("option set -g @raw \"left\rright\"\n"
                         "option set -g @escaped \"left\\rright\"\n"
                         "option set -g @bare \"left\\\rright\"\n"
                         "option set -g @dollar \"$\\\rX\"\n"
                         "option set -g @dollar-expected \"$\\rX\"\n");
    CHECK(values(bare, &got));
    CHECK_STR_EQ(buf_str(&got), STR("@raw=left\rright;@escaped=left\rright;@bare=left\rright;@dollar=$\rX;"
                                    "@dollar-expected=$\rX;"));

    struct sessions_parse_input input = {.has_file = true, .file = STR("bad.conf"), .line = 1};
    struct sessions_parsed_requests r = {0};
    struct error err;
    CHECK(sessions_parse_text_to_requests(a, STR("option set -g @valid before\\\r\nafter\r\nno-such-command\r\n"),
                                          &input, &ENV, &r, &err) != status_ok);
    CHECK(str_starts_with(error_text(&err), STR("bad.conf:3:")));
    sessions_parsed_requests_drop(a, &r);
    buf_drop(&got);
    buf_drop(&lf);
    buf_drop(&crlf);
}
