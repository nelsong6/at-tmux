// The grid by visible position (grid_view.rs's tests).
#include <ammon_test.h>

#include "sessions/grid.h"

static void row(struct sessions_grid *gd, uint32_t y, str s) {
    for (size_t x = 0; x < s.len; x++) {
        struct sessions_grid_cell gc = sessions_grid_default_cell;
        gc.data = sessions_utf8_one((uint8_t)s.ptr[x]);
        sessions_grid_view_set_cell(gd, (uint32_t)x, y, &gc);
    }
}

// The visible rows, trimmed of trailing spaces, joined by |.
static void check_rows(const char *file, int line, const struct sessions_grid *gd, str want) {
    struct buf all;
    buf_init(&all, alloc_heap());
    for (uint32_t y = 0; y < gd->sy; y++) {
        struct buf b;
        buf_init(&b, alloc_heap());
        sessions_grid_view_string_cells(gd, 0, y, gd->sx, &b);
        size_t len = b.len;
        while (len > 0 && b.ptr[len - 1] == ' ') {
            len--;
        }
        if (y != 0) {
            buf_put_byte(&all, '|');
        }
        buf_put(&all, str_slice(buf_str(&b), 0, len));
        buf_drop(&b);
    }
    if (!str_eq(buf_str(&all), want)) {
        ammon_test_fail(file, line, "rows are \"%.*s\", want \"%.*s\"", (int)all.len, all.ptr, (int)want.len,
                        want.ptr);
    }
    buf_drop(&all);
}

#define CHECK_ROWS(gd, want) check_rows(__FILE__, __LINE__, (gd), STR(want))

static void check_cells(const char *file, int line, const struct sessions_grid *gd, uint32_t y, str want) {
    struct buf b;
    buf_init(&b, alloc_heap());
    sessions_grid_view_string_cells(gd, 0, y, 5, &b);
    if (!str_eq(buf_str(&b), want)) {
        ammon_test_fail(file, line, "row %u is \"%.*s\", want \"%.*s\"", y, (int)b.len, b.ptr, (int)want.len,
                        want.ptr);
    }
    buf_drop(&b);
}

TEST(lines_insert_delete_scroll) {
    struct sessions_grid gd;
    sessions_grid_init(&gd, alloc_heap(), 4, 4, 0);
    row(&gd, 0, STR("a"));
    row(&gd, 1, STR("b"));
    row(&gd, 2, STR("c"));
    row(&gd, 3, STR("d"));
    sessions_grid_view_insert_lines(&gd, 1, 1, 8);
    CHECK_ROWS(&gd, "a||b|c");
    sessions_grid_view_delete_lines(&gd, 0, 2, 8);
    CHECK_ROWS(&gd, "b|c||");
    sessions_grid_view_scroll_region_down(&gd, 0, 1, 8);
    CHECK_ROWS(&gd, "|b||");
    sessions_grid_view_scroll_region_up(&gd, 0, 3, 8);
    CHECK_ROWS(&gd, "b|||");
    sessions_grid_drop(&gd);
}

TEST(region_insert_delete) {
    struct sessions_grid gd;
    sessions_grid_init(&gd, alloc_heap(), 4, 4, 0);
    row(&gd, 0, STR("a"));
    row(&gd, 1, STR("b"));
    row(&gd, 2, STR("c"));
    row(&gd, 3, STR("d"));
    sessions_grid_view_insert_lines_region(&gd, 2, 0, 1, 8);
    CHECK_ROWS(&gd, "|a|b|d");
    sessions_grid_view_delete_lines_region(&gd, 2, 0, 2, 8);
    CHECK_ROWS(&gd, "b|||d");
    sessions_grid_drop(&gd);
}

TEST(cells_and_history) {
    struct sessions_grid gd;
    sessions_grid_init(&gd, alloc_heap(), 5, 2, 10);
    row(&gd, 0, STR("abcde"));
    sessions_grid_view_insert_cells(&gd, 1, 0, 2, 8);
    check_cells(__FILE__, __LINE__, &gd, 0, STR("a  bc"));
    sessions_grid_view_delete_cells(&gd, 0, 0, 3, 8);
    CHECK_ROWS(&gd, "bc|");
    sessions_grid_view_clear_history(&gd, 8);
    CHECK_EQ(gd.hsize, 1);
    CHECK_ROWS(&gd, "|");
    row(&gd, 1, STR("z"));
    sessions_grid_view_scroll_region_up(&gd, 0, 1, 8);
    CHECK_EQ(gd.hsize, 2);
    CHECK_ROWS(&gd, "z|");
    sessions_grid_drop(&gd);
}
