// palette open (the unit tests of commands/palette.rs): the template, the required arguments, tags,
// names and colours, rows, picks and the manual's descriptions.
#include <ammon_test.h>

#include "sessions/colour.h"
#include "sessions/commands.h"

static bool templated(const char *template, const char *text, const char *want) {
    struct buf out;
    buf_init(&out, alloc_heap());
    sessions_palette_template(str_from(template), str_from(text), &out);
    bool same = str_eq(buf_str(&out), str_from(want));
    buf_drop(&out);
    return same;
}

TEST(the_template_escapes_as_the_c_does) {
    CHECK(templated("tab rename \"%%%\"", "a \"b\" $c", "tab rename \"a \\\"b\\\" \\$c\""));
    // Inside double quotes the text is escaped even with %% (unlike command prompt).
    CHECK(templated("x \"%%\"", "a;b", "x \"a\\;b\""));
    CHECK(templated("x %%", "a;b", "x a;b"));
    CHECK(templated("x %% %%", "v", "x v %%"));
    CHECK(templated("x %1 %1", "v", "x v v"));
    CHECK(templated("x \\%% %%", "v", "x \\%% v"));
    CHECK(templated("50%", "v", "50%"));
}

// Whether the usage's required arguments are want (nullptr: none).
static bool required(const char *usage, const char *want) {
    struct buf out;
    buf_init(&out, alloc_heap());
    bool got = sessions_palette_required(str_from(usage), &out);
    bool same = want == nullptr ? !got : got && str_eq(buf_str(&out), str_from(want));
    buf_drop(&out);
    return same;
}

TEST(required_arguments_are_what_brackets_leave) {
    CHECK(required("[-t target-window] new-name", "new-name"));
    CHECK(required("[-a] [-t target-pane]", nullptr));
    CHECK(required("[-t target-window] working|waiting|attention|done", "working|waiting|attention|done"));
    CHECK(required("-p server-pid [-t target-pane] pane-file", "-p server-pid pane-file"));
    CHECK(required("", nullptr));
}

TEST(tags_are_added_once_each) {
    struct buf t;
    buf_init(&t, alloc_heap());
    sessions_palette_add_tags(&t, STR("session new"), " -");
    sessions_palette_add_tags(&t, STR("new-session"), "-");
    sessions_palette_add_tags(&t, STR("client session"), " ");
    CHECK_STR_EQ(buf_str(&t), STR("session new client"));
    sessions_palette_add_tags(&t, STR("a,,b"), " ,");
    CHECK_STR_EQ(buf_str(&t), STR("session new client a b"));
    buf_drop(&t);
}

static bool stripped(const char *s, const char *want) {
    struct buf out;
    buf_init(&out, alloc_heap());
    sessions_palette_strip_styles(str_from(s), &out);
    bool same = str_eq(buf_str(&out), str_from(want));
    buf_drop(&out);
    return same;
}

static bool sgr(int32_t fg, const char *want) {
    struct buf out;
    buf_init(&out, alloc_heap());
    sessions_palette_sgr_fg(fg, STR("w"), &out);
    bool same = str_eq(buf_str(&out), str_from(want));
    buf_drop(&out);
    return same;
}

TEST(styles_are_stripped_and_colours_are_sgr) {
    CHECK(stripped("#[fg=red]Kill#[default] pane", "Kill pane"));
    CHECK(stripped("#[unclosed", "#[unclosed"));
    CHECK(sgr(1, "\x1b[31mw\x1b[39m"));
    CHECK(sgr(92, "\x1b[92mw\x1b[39m"));
    CHECK(sgr(208 | SESSIONS_COLOUR_FLAG_256, "\x1b[38;5;208mw\x1b[39m"));
    CHECK(sgr(0x102030 | SESSIONS_COLOUR_FLAG_RGB, "\x1b[38;2;16;32;48mw\x1b[39m"));
    CHECK(sgr(8, "w"));
}

// The characters in s: the bytes that start one.
static size_t characters(str s) {
    size_t n = 0;
    for (size_t i = 0; i < s.len; i++) {
        if (((unsigned char)s.ptr[i] & 0xc0u) != 0x80u) {
            n++;
        }
    }
    return n;
}

TEST(a_long_name_is_cut_at_a_character) {
    struct buf in;
    struct buf out;
    struct buf want;
    buf_init(&in, alloc_heap());
    buf_init(&out, alloc_heap());
    buf_init(&want, alloc_heap());
    for (size_t i = 0; i < 60; i++) {
        buf_put_byte(&in, 'x');
    }
    for (size_t i = 0; i < 47; i++) {
        buf_put_byte(&want, 'x');
    }
    buf_put(&want, STR("\xe2\x80\xa6"));
    sessions_palette_cut_name(buf_str(&in), &out);
    CHECK_STR_EQ(buf_str(&out), buf_str(&want));
    // 30 two-byte characters: 60 bytes.
    buf_clear(&in);
    buf_clear(&out);
    for (size_t i = 0; i < 30; i++) {
        buf_put(&in, STR("\xc3\xa9"));
    }
    sessions_palette_cut_name(buf_str(&in), &out);
    CHECK(str_ends_with(buf_str(&out), STR("\xe2\x80\xa6")));
    CHECK_EQ(characters(buf_str(&out)), 24u);
    buf_clear(&out);
    sessions_palette_cut_name(STR("short"), &out);
    CHECK_STR_EQ(buf_str(&out), STR("short"));
    buf_drop(&in);
    buf_drop(&out);
    buf_drop(&want);
}

TEST(rows_are_tab_separated_with_their_ids) {
    struct sessions_palette p;
    sessions_palette_init(&p, alloc_heap());
    buf_put(&p.tags, STR("a b"));
    str hint = STR("hint");
    sessions_palette_add(&p, 0, STR("name\twith tab"), STR("desc"), &hint,
                         (struct sessions_palette_pick){.kind = SESSIONS_PALETTE_PICK_NOTHING});
    sessions_palette_add(&p, 1, STR("child"), STR(""), nullptr,
                         sessions_palette_pick_text(alloc_heap(), SESSIONS_PALETTE_PICK_TEXT, STR("x")));
    CHECK_STR_EQ(buf_str(&p.rows), STR("0\tname with tab\tdesc\thint\t0\ta b\n1\tchild\t\t\t1\t\n"));
    sessions_palette_drop(&p);
}

// Whether the picker's output reads as want_id (-1: no valid row) and want_text, of 5 rows.
static bool pick(str out, int want_id, const char *want_text) {
    struct buf typed;
    buf_init(&typed, alloc_heap());
    size_t id = 0;
    bool got = sessions_palette_read_pick(out, 5, &id, &typed);
    bool same = want_id < 0 ? !got : got && id == (size_t)want_id && str_eq(buf_str(&typed), str_from(want_text));
    buf_drop(&typed);
    return same;
}

TEST(a_pick_names_a_row_and_its_text) {
    CHECK(pick(STR("3\n"), 3, ""));
    CHECK(pick(STR("2\thello world\r\n"), 2, "hello world"));
    CHECK(pick(STR("5"), -1, ""));
    CHECK(pick(STR(""), -1, ""));
    CHECK(pick(STR("x"), -1, ""));
}

static bool described(const struct sessions_palette_description *d, const char *name, const char *text,
                      const char *tags) {
    return str_eq(buf_str(&d->name), str_from(name)) && str_eq(buf_str(&d->text), str_from(text)) &&
           str_eq(buf_str(&d->tags), str_from(tags));
}

TEST(the_manual_gives_first_sentences_and_section_tags) {
    str manual = STR(".Sh CLIENTS AND SESSIONS\n"
                     ".It Xo Ic attach-session\n.Op Fl d\n.Xc\n.D1 Pq alias: Ic attach\n"
                     "If run from outside\n.Nm ,\ncreate a client. More text.\n"
                     ".It Ic has-session Op Fl t Ar target-session\nReport an error and exit with 1 if the\n"
                     "specified session does not exist.\n"
                     ".Sh WINDOWS AND PANES\n.It Xo\n.Ic split-window\n.Xc\nCreate a new pane by splitting\n"
                     ".Ar target-pane :\n.Fl h\ndoes a horizontal split.\n");
    struct sessions_palette_descriptions d;
    sessions_palette_descriptions_of(alloc_heap(), manual, &d);
    CHECK_EQ(d.len, 3u);
    if (d.len == 3) {
        CHECK(described(&d.items[0], "attach-session", "If run from outside tmux, create a client.",
                        "client session"));
        CHECK(described(&d.items[1], "has-session",
                        "Report an error and exit with 1 if the specified session does not exist.", "client session"));
        CHECK(described(&d.items[2], "split-window",
                        "Create a new pane by splitting target-pane: -h does a horizontal split.", "window pane"));
    }
    sessions_palette_descriptions_drop(&d);
}

TEST(the_real_manual_describes_the_palettes_commands) {
    struct sessions_palette_descriptions d;
    sessions_palette_descriptions_of(alloc_heap(), sessions_palette_manual(), &d);
    CHECK(d.len > 100);
    const struct sessions_palette_description *new_session = nullptr;
    bool palette = false;
    for (size_t i = 0; i < d.len; i++) {
        if (str_eq(buf_str(&d.items[i].name), STR("new-session"))) {
            new_session = &d.items[i];
        }
        palette = palette || str_eq(buf_str(&d.items[i].name), STR("display-palette"));
    }
    CHECK(new_session != nullptr);
    if (new_session != nullptr) {
        CHECK(str_ends_with(buf_str(&new_session->text), STR(".")));
        CHECK_STR_EQ(buf_str(&new_session->tags), STR("client session"));
    }
    CHECK(palette);
    sessions_palette_descriptions_drop(&d);
}
