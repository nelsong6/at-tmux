// Styles (style.rs's tests).
#include <ammon_test.h>

#include "sessions/colour.h"
#include "sessions/style.h"

static bool parse(str s, struct sessions_style *out) {
    *out = sessions_style_from_cell(&sessions_grid_default_cell);
    struct error err;
    return sessions_style_parse(out, &sessions_grid_default_cell, s, &err) == status_ok;
}

static void check_tostring(const char *file, int line, const struct sessions_style *sy, str want) {
    struct buf b;
    buf_init(&b, alloc_heap());
    sessions_style_tostring(sy, &b);
    if (!str_eq(buf_str(&b), want)) {
        ammon_test_fail(file, line, "tostring gave \"%.*s\", want \"%.*s\"", (int)b.len, b.ptr, (int)want.len,
                        want.ptr);
    }
    buf_drop(&b);
}

TEST(colours_and_attributes) {
    struct sessions_style sy;
    CHECK(parse(STR("fg=red,bg=colour3 bright,underscore"), &sy));
    CHECK_EQ(sy.gc.fg, 1);
    CHECK_EQ(sy.gc.bg, 3 | SESSIONS_COLOUR_FLAG_256);
    CHECK_EQ(sy.gc.attr, SESSIONS_ATTR_BRIGHT | SESSIONS_ATTR_UNDERSCORE);
    check_tostring(__FILE__, __LINE__, &sy, STR("fg=red,bg=colour3,bright,underscore"));
    CHECK(parse(STR("bold,nobold"), &sy));
    CHECK_EQ(sy.gc.attr, 0);
    CHECK(parse(STR("us=#010203,noattr"), &sy));
    CHECK_EQ(sy.gc.us & SESSIONS_COLOUR_FLAG_RGB, SESSIONS_COLOUR_FLAG_RGB);
    CHECK_EQ(sy.gc.attr, SESSIONS_ATTR_NOATTR);
}

TEST(status_extras) {
    struct sessions_style sy;
    CHECK(parse(STR("align=centre,list=focus,range=pane|%3,fill=blue,width=5,pad=1"), &sy));
    CHECK_EQ(sy.align, SESSIONS_STYLE_ALIGN_CENTRE);
    CHECK_EQ(sy.list, SESSIONS_STYLE_LIST_FOCUS);
    CHECK_EQ(sy.range_type, SESSIONS_STYLE_RANGE_PANE);
    CHECK_EQ(sy.range_argument, 3);
    check_tostring(__FILE__, __LINE__, &sy, STR("list=focus,range=pane|%3,align=centre,fill=blue,width=5,pad=1"));
    CHECK(parse(STR("range=user|abcdefghijklmnopqrst"), &sy));
    str range_string = {sy.range_string, sy.range_string_len};
    CHECK_STR_EQ(range_string, STR("abcdefghijklmno"));
    CHECK(parse(STR("range=session|$2,push-default"), &sy));
    check_tostring(__FILE__, __LINE__, &sy, STR("range=session|$2,push-default"));
    CHECK(!parse(STR("range=left|x"), &sy));
    CHECK(!parse(STR("range=pane|3"), &sy));
    CHECK(!parse(STR("range=window|"), &sy));
    CHECK(parse(STR("range=bogus"), &sy));
}

TEST(errors_leave_the_style_alone) {
    struct sessions_style sy = sessions_style_from_cell(&sessions_grid_default_cell);
    struct error err;
    CHECK(sessions_style_parse(&sy, &sessions_grid_default_cell, STR("fg=red"), &err) == status_ok);
    CHECK(sessions_style_parse(&sy, &sessions_grid_default_cell, STR("bg=blue,wrong"), &err) != status_ok);
    CHECK_EQ(sy.gc.bg, 8);
    CHECK_EQ(sy.gc.fg, 1);
    CHECK(!sessions_style_parses(STR("fg=nosuch")));
    CHECK(sessions_style_parses(STR("")));
    CHECK(sessions_style_parses(STR(",,")));
    CHECK(!sessions_style_parses(STR("xg=red")));
}

TEST(default_means_the_base) {
    struct sessions_grid_cell base = sessions_grid_default_cell;
    base.fg = 4;
    struct sessions_style sy = sessions_style_from_cell(&sessions_grid_default_cell);
    struct error err;
    CHECK(sessions_style_parse(&sy, &base, STR("fg=default"), &err) == status_ok);
    CHECK_EQ(sy.gc.fg, 4);
    struct sessions_style plain = sessions_style_from_cell(&sessions_grid_default_cell);
    check_tostring(__FILE__, __LINE__, &plain, STR("default"));
    // tmux's default style has underscore colour 0.
    struct sessions_style def = sessions_style_default();
    check_tostring(__FILE__, __LINE__, &def, STR("us=black"));
}

TEST(add_and_apply) {
    struct sessions_style sy;
    CHECK(parse(STR("fg=red,bold"), &sy));
    struct sessions_grid_cell gc = sessions_grid_default_cell;
    gc.bg = 5;
    sessions_style_add(&gc, &sy);
    CHECK_EQ(gc.fg, 1);
    CHECK_EQ(gc.bg, 5);
    CHECK_EQ(gc.attr, SESSIONS_ATTR_BRIGHT);
    sessions_style_apply(&gc, &sy);
    CHECK_EQ(gc.bg, 8);
    struct sessions_style sb = sessions_style_scrollbar(nullptr);
    CHECK_EQ(sb.width, 1);
    CHECK_EQ(sb.pad, 0);
}
