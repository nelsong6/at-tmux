// The screen (screen/mod.rs's tests).
#include <ammon_test.h>

#include "sessions/screen.h"

static void put(struct sessions_screen *s, uint32_t x, uint32_t y, str text) {
    for (size_t i = 0; i < text.len; i++) {
        struct sessions_grid_cell gc = sessions_grid_default_cell;
        gc.data = sessions_utf8_one((uint8_t)text.ptr[i]);
        sessions_grid_view_set_cell(&s->grid, x + (uint32_t)i, y, &gc);
    }
}

// A visible row, trimmed of trailing spaces.
static void check_row(const char *file, int line, const struct sessions_screen *s, uint32_t y, str want) {
    struct buf b;
    buf_init(&b, alloc_heap());
    sessions_grid_view_string_cells(&s->grid, 0, y, s->grid.sx, &b);
    size_t len = b.len;
    while (len > 0 && b.ptr[len - 1] == ' ') {
        len--;
    }
    str got = str_slice(buf_str(&b), 0, len);
    if (!str_eq(got, want)) {
        ammon_test_fail(file, line, "row %u is \"%.*s\", want \"%.*s\"", y, (int)got.len, got.ptr, (int)want.len,
                        want.ptr);
    }
    buf_drop(&b);
}

#define CHECK_ROW(s, y, want) check_row(__FILE__, __LINE__, (s), (y), STR(want))

TEST(new_screen) {
    struct sessions_screen s;
    sessions_screen_init(&s, alloc_heap(), 80, 24, 2000);
    CHECK_EQ(s.grid.sx, 80);
    CHECK_EQ(s.grid.sy, 24);
    CHECK_EQ(s.rlower, 23);
    CHECK_EQ(s.mode, SESSIONS_MODE_CURSOR | SESSIONS_MODE_WRAP);
    CHECK(s.tabs[8] && s.tabs[16] && !s.tabs[0] && !s.tabs[9]);
    CHECK(sessions_screen_is_blank(&s));
    CHECK(s.hyperlinks != nullptr);
    sessions_screen_drop(&s);
}

TEST(resize_shrinks_into_history_and_back) {
    struct sessions_screen s;
    sessions_screen_init(&s, alloc_heap(), 10, 4, 100);
    put(&s, 0, 0, STR("l0"));
    put(&s, 0, 1, STR("l1"));
    put(&s, 0, 2, STR("l2"));
    put(&s, 0, 3, STR("l3"));
    s.cy = 3;
    sessions_screen_resize(&s, 10, 2, false);
    CHECK_EQ(s.grid.hsize, 2);
    CHECK_ROW(&s, 0, "l2");
    CHECK_EQ(s.cy, 1);
    sessions_screen_resize(&s, 10, 4, false);
    CHECK_EQ(s.grid.hsize, 0);
    CHECK_ROW(&s, 0, "l0");
    CHECK_EQ(s.cy, 3);
    sessions_screen_drop(&s);
}

TEST(resize_eats_empty_lines_first) {
    struct sessions_screen s;
    sessions_screen_init(&s, alloc_heap(), 10, 4, 100);
    put(&s, 0, 0, STR("top"));
    sessions_screen_resize(&s, 10, 2, false);
    CHECK_EQ(s.grid.hsize, 0);
    CHECK_ROW(&s, 0, "top");
    sessions_screen_drop(&s);
}

TEST(reflow_keeps_the_cursor_on_its_character) {
    struct sessions_screen s;
    sessions_screen_init(&s, alloc_heap(), 6, 2, 100);
    put(&s, 0, 0, STR("abcdef"));
    s.grid.linedata[0].flags |= SESSIONS_GRID_LINE_WRAPPED;
    put(&s, 0, 1, STR("gh"));
    s.cx = 1;
    s.cy = 1;
    sessions_screen_resize(&s, 4, 2, true);
    CHECK_ROW(&s, 0, "abcd");
    CHECK_ROW(&s, 1, "efgh");
    CHECK_EQ(s.cx, 3);
    CHECK_EQ(s.cy, 1);
    sessions_screen_drop(&s);
}

TEST(alternate_screen) {
    struct sessions_screen s;
    sessions_screen_init(&s, alloc_heap(), 5, 2, 10);
    put(&s, 0, 0, STR("main"));
    s.cx = 2;
    struct sessions_grid_cell gc = sessions_grid_default_cell;
    gc.fg = 3;
    sessions_screen_alternate_on(&s, &gc, true);
    CHECK(sessions_screen_is_alternate(&s));
    CHECK(sessions_screen_is_blank(&s));
    put(&s, 0, 0, STR("alt"));
    s.cx = 0;
    struct sessions_grid_cell back = sessions_grid_default_cell;
    sessions_screen_alternate_off(&s, &back, true);
    CHECK(!sessions_screen_is_alternate(&s));
    CHECK_ROW(&s, 0, "main");
    CHECK_EQ(s.cx, 2);
    CHECK_EQ(back.fg, 3);
    CHECK_EQ(s.grid.flags & SESSIONS_GRID_HISTORY, SESSIONS_GRID_HISTORY);
    sessions_screen_drop(&s);
}

TEST(selection_rules) {
    struct sessions_screen s;
    sessions_screen_init(&s, alloc_heap(), 10, 5, 0);
    const struct sessions_grid_cell *gc = &sessions_grid_default_cell;
    sessions_screen_set_selection(&s, 2, 1, 4, 3, false, SESSIONS_MODEKEY_EMACS, gc);
    CHECK(!sessions_screen_check_selection(&s, 1, 1));
    CHECK(sessions_screen_check_selection(&s, 2, 1));
    CHECK(sessions_screen_check_selection(&s, 9, 2));
    CHECK(sessions_screen_check_selection(&s, 3, 3));
    CHECK(!sessions_screen_check_selection(&s, 4, 3));
    sessions_screen_set_selection(&s, 2, 1, 4, 3, false, SESSIONS_MODEKEY_VI, gc);
    CHECK(sessions_screen_check_selection(&s, 4, 3));
    sessions_screen_set_selection(&s, 4, 1, 2, 3, true, SESSIONS_MODEKEY_VI, gc);
    CHECK(sessions_screen_check_selection(&s, 2, 2) && sessions_screen_check_selection(&s, 4, 2) &&
          !sessions_screen_check_selection(&s, 5, 2));
    sessions_screen_hide_selection(&s);
    CHECK(!sessions_screen_check_selection(&s, 3, 2));
    struct sessions_grid_cell dst;
    CHECK(!sessions_screen_select_cell(&s, gc, &dst));
    sessions_screen_drop(&s);
}

TEST(titles_and_paths) {
    struct sessions_screen s;
    sessions_screen_init(&s, alloc_heap(), 5, 1, 0);
    CHECK(sessions_screen_set_title(&s, STR("one")));
    sessions_screen_push_title(&s);
    CHECK(sessions_screen_set_title(&s, STR("two")));
    CHECK(!sessions_screen_set_title(&s, STR("bad\xff")));
    CHECK_STR_EQ(buf_str(&s.title), STR("two"));
    sessions_screen_pop_title(&s);
    CHECK_STR_EQ(buf_str(&s.title), STR("one"));
    sessions_screen_set_path(&s, STR("/a\tb"));
    CHECK(s.has_path);
    CHECK_STR_EQ(buf_str(&s.path), STR("/a\\tb"));
    sessions_screen_drop(&s);
}

TEST(hidden_text) {
    struct sessions_screen s;
    sessions_screen_init(&s, alloc_heap(), 20, 2, 0);
    put(&s, 0, 0, STR("  secret rest"));
    uint32_t start;
    uint32_t end;
    CHECK(!sessions_screen_hidden_text(&s, 0, &start, &end));
    const str items[] = {STR("nope"), STR("secret")};
    sessions_screen_set_hidden_text(&s, items, 2);
    CHECK(sessions_screen_hidden_text(&s, 0, &start, &end));
    CHECK_EQ(start, 2);
    CHECK_EQ(end, 8);
    CHECK((sessions_grid_get_line(&s.grid, 0)->flags & SESSIONS_GRID_LINE_HIDDEN_TEXT) != 0);
    CHECK(!sessions_screen_hidden_text(&s, 1, &start, &end));
    sessions_screen_drop(&s);
}

TEST(cursor_styles_and_modes) {
    int32_t c = 0;
    uint32_t m = 0;
    sessions_screen_set_cursor_style(5, &c, &m);
    CHECK_EQ(c, SESSIONS_SCREEN_CURSOR_BAR);
    CHECK_EQ(m, SESSIONS_MODE_CURSOR_BLINKING);
    sessions_screen_set_cursor_style(2, &c, &m);
    CHECK_EQ(c, SESSIONS_SCREEN_CURSOR_BLOCK);
    CHECK_EQ(m, 0);
    struct buf b;
    buf_init(&b, alloc_heap());
    sessions_screen_mode_to_string(SESSIONS_MODE_CURSOR | SESSIONS_MODE_SYNC, &b);
    CHECK_STR_EQ(buf_str(&b), STR("CURSOR,SYNC"));
    buf_clear(&b);
    sessions_screen_mode_to_string(0, &b);
    CHECK_STR_EQ(buf_str(&b), STR("NONE"));
    buf_drop(&b);
}
