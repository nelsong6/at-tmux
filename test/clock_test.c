// Clock mode (ui/clock.rs's tests): the time's text in each style, and where its large digits go.
#include <test_harness.h>

#include "sessions/format_time.h"
#include "sessions/ui.h"

static str t_text(struct buf *b, int32_t hour, int32_t min, int32_t sec, int64_t style) {
    struct sessions_tm tm = sessions_tm_broken_down(((int64_t)hour * 3600) + ((int64_t)min * 60) + sec, 0, false, STR("UTC"));
    buf_clear(b);
    sessions_clock_text(&tm, style, b);
    return buf_str(b);
}

TEST(twelve_and_twenty_four_hours) {
    struct buf b;
    buf_init(&b, alloc_heap());
    CHECK_STR_EQ(t_text(&b, 0, 5, 9, 0), STR("12:05 AM"));
    CHECK_STR_EQ(t_text(&b, 12, 5, 9, 0), STR("12:05 PM"));
    CHECK_STR_EQ(t_text(&b, 9, 5, 9, 0), STR(" 9:05 AM"));
    CHECK_STR_EQ(t_text(&b, 13, 5, 9, 2), STR(" 1:05:09 PM"));
    CHECK_STR_EQ(t_text(&b, 23, 59, 1, 1), STR("23:59"));
    CHECK_STR_EQ(t_text(&b, 7, 0, 30, 3), STR("07:00:30"));
    buf_drop(&b);
}

TEST(large_digits_or_small_text) {
    struct allocator *a = alloc_heap();
    struct sessions_clock_layout l;
    // "12:05" is 5 characters: large needs 30 columns and 6 rows.
    sessions_clock_layout(a, 29, 24, STR("12:05"), &l);
    CHECK(!l.large && l.has_small && l.x == 12 && l.y == 12);
    sessions_clock_layout_drop(a, &l);
    sessions_clock_layout(a, 30, 5, STR("12:05"), &l);
    CHECK(!l.large && l.has_small && l.x == 13 && l.y == 2);
    sessions_clock_layout_drop(a, &l);
    sessions_clock_layout(a, 4, 5, STR("12:05"), &l);
    CHECK(!l.large && !l.has_small);
    sessions_clock_layout_drop(a, &l);
    // A 1 is its right column, at x = 15 - 3 + 4, rows 0 to 4.
    sessions_clock_layout(a, 30, 6, STR("1"), &l);
    CHECK(l.large && l.ncells == 5);
    for (uint32_t i = 0; i < 5 && i < l.ncells; i++) {
        CHECK(l.cells[i].x == 16 && l.cells[i].y == i);
    }
    sessions_clock_layout_drop(a, &l);
    // A space draws nothing but takes its place.
    sessions_clock_layout(a, 60, 10, STR("1 1"), &l);
    CHECK(l.large && l.ncells == 10);
    CHECK(l.cells[0].x == 25 && l.cells[0].y == 2);
    CHECK(l.cells[l.ncells - 1].x == 37 && l.cells[l.ncells - 1].y == 6);
    sessions_clock_layout_drop(a, &l);
}
