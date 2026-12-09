// The grid (grid.rs's tests).
#include <ammon_test.h>

#include "sessions/colour.h"
#include "sessions/grid.h"
#include "sessions/hyperlinks.h"
#include "sessions/wire.h"

// Line y's text, into a buf the caller drops.
static struct buf text(const struct sessions_grid *gd, uint32_t y) {
    struct buf b;
    buf_init(&b, alloc_heap());
    sessions_grid_string_cells(gd, 0, y, gd->sx, nullptr, 0, nullptr, &b);
    return b;
}

static void check_text(const char *file, int line, const struct sessions_grid *gd, uint32_t y, str want) {
    struct buf b = text(gd, y);
    if (!str_eq(buf_str(&b), want)) {
        ammon_test_fail(file, line, "line %u is \"%.*s\", want \"%.*s\"", y, (int)b.len, b.ptr, (int)want.len,
                        want.ptr);
    }
    buf_drop(&b);
}

#define CHECK_TEXT(gd, y, want) check_text(__FILE__, __LINE__, (gd), (y), STR(want))

static void put(struct sessions_grid *gd, uint32_t y, str s) {
    struct sessions_utf8_list l;
    sessions_utf8_list_init(&l, alloc_heap());
    sessions_utf8_fromcstr(s, &l);
    uint32_t x = 0;
    for (size_t i = 0; i < l.len; i++) {
        struct sessions_grid_cell gc = sessions_grid_default_cell;
        gc.data = l.items[i];
        sessions_grid_set_cell(gd, x, y, &gc);
        for (uint8_t w = 1; w < l.items[i].width; w++) {
            x++;
            sessions_grid_set_padding(gd, x, y);
        }
        x++;
    }
    sessions_utf8_list_drop(&l);
}

static struct sessions_utf8_data first_of(str s) {
    struct sessions_utf8_list l;
    sessions_utf8_list_init(&l, alloc_heap());
    sessions_utf8_fromcstr(s, &l);
    struct sessions_utf8_data ud = l.items[0];
    sessions_utf8_list_drop(&l);
    return ud;
}

static bool cell_equals(const struct sessions_grid *gd, uint32_t x, uint32_t y, const struct sessions_grid_cell *want) {
    struct sessions_grid_cell gc;
    sessions_grid_get_cell(gd, x, y, &gc);
    return sessions_grid_cells_equal(&gc, want);
}

TEST(compact_and_extended_cells) {
    struct sessions_grid gd;
    sessions_grid_init(&gd, alloc_heap(), 10, 2, 100);
    struct sessions_grid_cell gc = sessions_grid_default_cell;
    gc.data = sessions_utf8_one('a');
    gc.fg = 3;
    gc.bg = 200 | SESSIONS_COLOUR_FLAG_256;
    sessions_grid_set_cell(&gd, 1, 0, &gc);
    CHECK_EQ(sessions_grid_get_line(&gd, 0)->extdsize, 0);
    CHECK(cell_equals(&gd, 1, 0, &gc));
    gc.fg = sessions_colour_join_rgb(1, 2, 3);
    gc.data = first_of(STR("é"));
    sessions_grid_set_cell(&gd, 2, 0, &gc);
    CHECK_EQ(sessions_grid_get_line(&gd, 0)->extdsize, 1);
    CHECK(cell_equals(&gd, 2, 0, &gc));
    CHECK(cell_equals(&gd, 9, 0, &sessions_grid_default_cell));
    CHECK(cell_equals(&gd, 0, 5, &sessions_grid_default_cell));
    // A line grows by a quarter of the width at a time.
    CHECK_EQ(sessions_grid_get_line(&gd, 0)->cellsize, 5);
    CHECK_EQ(sessions_grid_get_line(&gd, 0)->cellused, 3);
    sessions_grid_drop(&gd);
}

TEST(history_and_scrolling) {
    struct sessions_grid gd;
    sessions_grid_init(&gd, alloc_heap(), 5, 3, 10);
    put(&gd, 0, STR("l0"));
    put(&gd, 1, STR("l1"));
    put(&gd, 2, STR("l2"));
    sessions_grid_scroll_history(&gd, 8);
    CHECK_EQ(gd.hsize, 1);
    CHECK_TEXT(&gd, 0, "l0");
    CHECK_TEXT(&gd, 1, "l1");
    CHECK_TEXT(&gd, 3, "");
    // Region scroll of the bottom two visible lines (absolute 2..3).
    put(&gd, 3, STR("l3"));
    sessions_grid_scroll_history_region(&gd, 2, 3, 8);
    CHECK_EQ(gd.hsize, 2);
    CHECK_TEXT(&gd, 1, "l2");
    CHECK_TEXT(&gd, 2, "l1");
    CHECK_TEXT(&gd, 3, "l3");
    CHECK_TEXT(&gd, 4, "");
    CHECK_EQ(gd.lines, 5);
    sessions_grid_clear_history(&gd);
    CHECK_EQ(gd.hsize, 0);
    CHECK_EQ(gd.lines, 3);
    CHECK_TEXT(&gd, 0, "l1");
    sessions_grid_drop(&gd);
}

TEST(collect_history_trims_a_tenth) {
    struct sessions_grid gd;
    sessions_grid_init(&gd, alloc_heap(), 5, 2, 20);
    for (int i = 0; i < 20; i++) {
        struct buf b;
        buf_init(&b, alloc_heap());
        buf_format(&b, "%d", i);
        put(&gd, 1, buf_str(&b));
        buf_drop(&b);
        sessions_grid_scroll_history(&gd, 8);
    }
    CHECK_EQ(gd.hsize, 20);
    sessions_grid_collect_history(&gd, false);
    CHECK_EQ(gd.hsize, 18);
    CHECK_EQ(gd.lines, 20);
    sessions_grid_drop(&gd);
}

TEST(move_and_clear) {
    struct sessions_grid gd;
    sessions_grid_init(&gd, alloc_heap(), 10, 4, 0);
    put(&gd, 0, STR("abcdef"));
    sessions_grid_move_cells(&gd, 1, 3, 0, 3, 8);
    CHECK_TEXT(&gd, 0, "adef  ");
    sessions_grid_clear(&gd, 1, 0, 2, 1, 8);
    struct buf b;
    buf_init(&b, alloc_heap());
    sessions_grid_string_cells(&gd, 0, 0, 10, nullptr, SESSIONS_GRID_STRING_TRIM_SPACES, nullptr, &b);
    CHECK_STR_EQ(buf_str(&b), STR("a  f"));
    buf_drop(&b);
    put(&gd, 1, STR("one"));
    sessions_grid_move_lines(&gd, 2, 1, 1, 8);
    CHECK_TEXT(&gd, 2, "one");
    CHECK_TEXT(&gd, 1, "");
    sessions_grid_drop(&gd);
}

TEST(sequences) {
    struct sessions_grid gd;
    sessions_grid_init(&gd, alloc_heap(), 10, 1, 0);
    struct sessions_grid_cell gc = sessions_grid_default_cell;
    gc.data = sessions_utf8_one('x');
    gc.attr = SESSIONS_ATTR_BRIGHT;
    gc.fg = 1;
    sessions_grid_set_cell(&gd, 0, 0, &gc);
    gc.attr = 0;
    gc.fg = 8;
    gc.data = sessions_utf8_one('y');
    sessions_grid_set_cell(&gd, 1, 0, &gc);
    struct buf b;
    buf_init(&b, alloc_heap());
    sessions_grid_string_cells(&gd, 0, 0, 10, nullptr, SESSIONS_GRID_STRING_WITH_SEQUENCES, nullptr, &b);
    CHECK_STR_EQ(buf_str(&b), STR("\x1b[1m\x1b[31mx\x1b[0my"));
    buf_clear(&b);
    sessions_grid_string_cells(&gd, 0, 0, 10, nullptr,
                               SESSIONS_GRID_STRING_WITH_SEQUENCES | SESSIONS_GRID_STRING_ESCAPE_SEQUENCES, nullptr,
                               &b);
    CHECK_STR_EQ(buf_str(&b), STR("\\033[1m\\033[31mx\\033[0my"));
    buf_drop(&b);
    sessions_grid_drop(&gd);
}

TEST(reflow_wraps_and_joins) {
    struct sessions_grid gd;
    sessions_grid_init(&gd, alloc_heap(), 6, 2, 100);
    put(&gd, 0, STR("abcdef"));
    gd.linedata[0].flags |= SESSIONS_GRID_LINE_WRAPPED;
    put(&gd, 1, STR("gh"));
    sessions_grid_reflow(&gd, 4);
    gd.sx = 4;
    CHECK_EQ(gd.hsize + gd.sy, 2);
    CHECK_TEXT(&gd, 0, "abcd");
    CHECK_TEXT(&gd, 1, "efgh");
    sessions_grid_reflow(&gd, 8);
    gd.sx = 8;
    CHECK_TEXT(&gd, 0, "abcdefgh");
    sessions_grid_drop(&gd);
}

TEST(wide_characters_reflow_whole) {
    struct sessions_grid gd;
    sessions_grid_init(&gd, alloc_heap(), 5, 1, 100);
    put(&gd, 0, STR("ab世界"));
    sessions_grid_reflow(&gd, 3);
    CHECK_EQ(gd.hsize + gd.sy, 3);
    CHECK_TEXT(&gd, 0, "ab");
    CHECK_TEXT(&gd, 1, "世");
    CHECK_TEXT(&gd, 2, "界");
    sessions_grid_drop(&gd);
}

TEST(wrap_positions) {
    struct sessions_grid gd;
    sessions_grid_init(&gd, alloc_heap(), 4, 3, 0);
    put(&gd, 0, STR("abcd"));
    gd.linedata[0].flags |= SESSIONS_GRID_LINE_WRAPPED;
    put(&gd, 1, STR("ef"));
    put(&gd, 2, STR("gh"));
    uint32_t x;
    uint32_t y;
    sessions_grid_wrap_position(&gd, 1, 1, &x, &y);
    CHECK_EQ(x, 5);
    CHECK_EQ(y, 0);
    sessions_grid_unwrap_position(&gd, &x, &y, 5, 0);
    CHECK_EQ(x, 1);
    CHECK_EQ(y, 1);
    sessions_grid_wrap_position(&gd, 1, 2, &x, &y);
    CHECK_EQ(x, 1);
    CHECK_EQ(y, 1);
    sessions_grid_unwrap_position(&gd, &x, &y, UINT32_MAX, 0);
    CHECK_EQ(x, 2);
    CHECK_EQ(y, 1);
    sessions_grid_drop(&gd);
}

TEST(line_length_and_sets) {
    struct sessions_grid gd;
    sessions_grid_init(&gd, alloc_heap(), 10, 1, 0);
    put(&gd, 0, STR("ab  "));
    CHECK_EQ(sessions_grid_line_length(&gd, 0), 2);
    CHECK_EQ(sessions_grid_in_set(&gd, 0, 0, STR("xa")), 1);
    CHECK_EQ(sessions_grid_in_set(&gd, 1, 0, STR("xa")), 0);
    struct sessions_grid_cell tab = sessions_grid_default_cell;
    sessions_grid_set_tab(&tab, 3);
    sessions_grid_set_cell(&gd, 4, 0, &tab);
    sessions_grid_set_padding(&gd, 5, 0);
    sessions_grid_set_padding(&gd, 6, 0);
    CHECK_EQ(sessions_grid_in_set(&gd, 4, 0, STR("\t")), 3);
    CHECK_EQ(sessions_grid_in_set(&gd, 6, 0, STR("\t")), 1);
    sessions_grid_drop(&gd);
}

TEST(upgrade_round_trip) {
    struct sessions_hyperlinks *hl = sessions_hyperlinks_new(alloc_heap());
    struct sessions_grid gd;
    sessions_grid_init(&gd, alloc_heap(), 8, 2, 10);
    put(&gd, 0, STR("a世😀"));
    struct sessions_grid_cell gc = sessions_grid_default_cell;
    gc.data = sessions_utf8_one('L');
    gc.link = sessions_hyperlinks_put(hl, STR("https://example.com"), STR(""));
    sessions_grid_set_cell(&gd, 6, 0, &gc);
    sessions_grid_clear(&gd, 0, 1, 3, 1, 4);
    sessions_grid_scroll_history(&gd, 8);
    struct buf w;
    buf_init(&w, alloc_heap());
    sessions_grid_upgrade_save(&gd, hl, &w);
    struct sessions_hyperlinks *hl2 = sessions_hyperlinks_new(alloc_heap());
    struct sessions_wire_reader r = sessions_wire_reader_init(buf_str(&w));
    struct sessions_grid back;
    CHECK(sessions_grid_upgrade_restore(&r, hl2, alloc_heap(), &back));
    CHECK(!r.error);
    CHECK_EQ(back.hsize, 1);
    struct buf want = text(&gd, 0);
    struct buf got = text(&back, 0);
    CHECK_STR_EQ(buf_str(&got), buf_str(&want));
    buf_drop(&want);
    buf_drop(&got);
    CHECK_EQ(sessions_grid_get_line(&back, 1)->cellsize, sessions_grid_get_line(&gd, 1)->cellsize);
    struct sessions_grid_cell c;
    sessions_grid_get_cell(&back, 1, 1, &c);
    CHECK_EQ(c.bg, 4);
    sessions_grid_get_cell(&back, 6, 0, &c);
    struct sessions_hyperlink h;
    sessions_hyperlink_init(&h, alloc_heap());
    CHECK(sessions_hyperlinks_get(hl2, c.link, &h));
    CHECK_STR_EQ(buf_str(&h.uri), STR("https://example.com"));
    sessions_hyperlink_drop(&h);
    struct sessions_wire_reader bad = sessions_wire_reader_init(str_slice(buf_str(&w), 0, 10));
    struct sessions_grid none;
    CHECK(!sessions_grid_upgrade_restore(&bad, nullptr, alloc_heap(), &none));
    buf_drop(&w);
    sessions_grid_drop(&back);
    sessions_grid_drop(&gd);
    sessions_hyperlinks_drop(hl);
    sessions_hyperlinks_drop(hl2);
}
