// cmd.c and arguments.c's pieces (command/mod.rs's tests): typed sizes, prompt templates, and words
// quoted as command text.
#include <test_harness.h>

#include "sessions/command.h"

static struct lang_size size_of(enum lang_size_size_case kind, uint32_t n) {
    struct lang_size s = {.size_case = kind};
    if (kind == lang_size_is_cells) {
        s.size.cells = n;
    } else if (kind == lang_size_is_percent) {
        s.size.percent = n;
    }
    return s;
}

static bool cells_fail(struct lang_size s, int64_t total, const char *want) {
    int64_t out;
    struct error err;
    return sessions_size_cells(&s, 1, 100, total, &out, &err) != status_ok && str_eq(error_text(&err), str_from(want));
}

TEST(sizes_as_args_string_percentage) {
    int64_t out;
    struct error err;
    struct lang_size s = size_of(lang_size_is_cells, 10);
    CHECK(sessions_size_cells(&s, 1, 100, 80, &out, &err) == status_ok);
    CHECK_EQ(out, 10);
    s = size_of(lang_size_is_percent, 50);
    CHECK(sessions_size_cells(&s, 1, 100, 81, &out, &err) == status_ok);
    CHECK_EQ(out, 40);
    CHECK(cells_fail(size_of(lang_size_is_percent, 0), 80, "too small"));
    CHECK(cells_fail(size_of(lang_size_is_cells, 200), 80, "too large"));
    CHECK(cells_fail(size_of(lang_size_size_none, 0), 80, "empty"));
}

static bool replaced(const char *template, const char *s, uint32_t idx, const char *want) {
    struct buf b;
    buf_init(&b, alloc_heap());
    sessions_template_replace(str_from(template), str_from(s), idx, &b);
    bool same = str_eq(buf_str(&b), str_from(want));
    buf_drop(&b);
    return same;
}

TEST(template_replace_as_tmux) {
    CHECK(replaced("rename %%", "a b", 1, "rename a b"));
    CHECK(replaced("x %% %%", "v", 1, "x v %%"));
    CHECK(replaced("say %%%", "a;b", 1, "say a\\;b"));
    CHECK(replaced("%1 and %2", "two", 2, "%1 and two"));
    CHECK(replaced("no percent", "v", 1, "no percent"));
    CHECK(replaced("50%", "v", 1, "50%"));
}

static bool escaped(const char *word, const char *want) {
    struct buf b;
    buf_init(&b, alloc_heap());
    sessions_args_escape(str_from(word), &b);
    bool same = str_eq(buf_str(&b), str_from(want));
    buf_drop(&b);
    return same;
}

TEST(words_escape_as_the_c_does) {
    CHECK(escaped("", "''"));
    CHECK(escaped("plain", "plain"));
    CHECK(escaped("a b", "\"a b\""));
    CHECK(escaped("say \"hi\"", "\"say \\\"hi\\\"\""));
    CHECK(escaped("x\"y", "'x\"y'"));
    CHECK(escaped(";", "\\;"));
    CHECK(escaped("~", "\\~"));
    CHECK(escaped("~/x", "\\~/x"));
    str argv[] = {STR("pwsh"), STR("-c"), STR("a b")};
    struct buf b;
    buf_init(&b, alloc_heap());
    sessions_stringify_argv(argv, 3, &b);
    CHECK_STR_EQ(buf_str(&b), STR("pwsh -c \"a b\""));
    buf_drop(&b);
}
