// The grid reader (grid_reader.rs's tests).
#include <ammon_test.h>

#include "sessions/grid_reader.h"

static void grid(struct sessions_grid *gd, const char *const *lines, uint32_t n, uint32_t sx) {
    sessions_grid_init(gd, alloc_heap(), sx, n, 0);
    for (uint32_t y = 0; y < n; y++) {
        str s = str_from(lines[y]);
        for (size_t x = 0; x < s.len; x++) {
            struct sessions_grid_cell gc = sessions_grid_default_cell;
            gc.data = sessions_utf8_one((uint8_t)s.ptr[x]);
            sessions_grid_set_cell(gd, (uint32_t)x, y, &gc);
        }
    }
}

static void check_cursor(const char *file, int line, const struct sessions_grid_reader *gr, uint32_t x, uint32_t y) {
    uint32_t cx;
    uint32_t cy;
    sessions_grid_reader_get_cursor(gr, &cx, &cy);
    if (cx != x || cy != y) {
        ammon_test_fail(file, line, "cursor at (%u, %u), want (%u, %u)", cx, cy, x, y);
    }
}

#define CHECK_CURSOR(gr, x, y) check_cursor(__FILE__, __LINE__, (gr), (x), (y))

TEST(words) {
    static const char *const lines[] = {"foo bar-baz  qux"};
    struct sessions_grid gd;
    grid(&gd, lines, 1, 20);
    struct sessions_grid_reader gr;
    sessions_grid_reader_start(&gr, &gd, 0, 0);
    sessions_grid_reader_cursor_next_word(&gr, STR("-"));
    CHECK_CURSOR(&gr, 4, 0);
    sessions_grid_reader_cursor_next_word(&gr, STR("-"));
    CHECK_CURSOR(&gr, 7, 0);
    sessions_grid_reader_cursor_next_word(&gr, STR("-"));
    CHECK_CURSOR(&gr, 8, 0);
    sessions_grid_reader_cursor_next_word_end(&gr, STR("-"));
    CHECK_CURSOR(&gr, 11, 0);
    sessions_grid_reader_cursor_previous_word(&gr, STR("-"), false, false);
    CHECK_CURSOR(&gr, 8, 0);
    // From a word's start it stays unless told it is already there.
    sessions_grid_reader_cursor_previous_word(&gr, STR("-"), false, false);
    CHECK_CURSOR(&gr, 8, 0);
    sessions_grid_reader_cursor_previous_word(&gr, STR("-"), true, false);
    CHECK_CURSOR(&gr, 7, 0);
    sessions_grid_drop(&gd);
}

TEST(wrapped_lines_and_jumps) {
    static const char *const lines[] = {"abcd", "ef", "  gh"};
    struct sessions_grid gd;
    grid(&gd, lines, 3, 4);
    gd.linedata[0].flags |= SESSIONS_GRID_LINE_WRAPPED;
    struct sessions_grid_reader gr;
    sessions_grid_reader_start(&gr, &gd, 3, 0);
    sessions_grid_reader_cursor_right(&gr, false, true);
    sessions_grid_reader_cursor_right(&gr, true, true);
    CHECK_CURSOR(&gr, 0, 1);
    sessions_grid_reader_cursor_left(&gr, false);
    CHECK_CURSOR(&gr, 4, 0);
    sessions_grid_reader_start(&gr, &gd, 0, 0);
    struct sessions_utf8_data f = sessions_utf8_one('f');
    struct sessions_utf8_data g = sessions_utf8_one('g');
    struct sessions_utf8_data b = sessions_utf8_one('b');
    CHECK(sessions_grid_reader_cursor_jump(&gr, &f));
    CHECK_CURSOR(&gr, 1, 1);
    CHECK(!sessions_grid_reader_cursor_jump(&gr, &g));
    CHECK(sessions_grid_reader_cursor_jump_back(&gr, &b));
    CHECK_CURSOR(&gr, 1, 0);
    sessions_grid_reader_start(&gr, &gd, 3, 2);
    sessions_grid_reader_cursor_back_to_indentation(&gr);
    CHECK_CURSOR(&gr, 2, 2);
    sessions_grid_reader_cursor_start_of_line(&gr, true);
    gr.cy = 1;
    sessions_grid_reader_cursor_start_of_line(&gr, true);
    CHECK_CURSOR(&gr, 0, 0);
    sessions_grid_reader_cursor_end_of_line(&gr, true, false);
    CHECK_CURSOR(&gr, 2, 1);
    sessions_grid_drop(&gd);
}
