// format_draw's cases (format/draw.rs), each expectation worked through tmux's format-draw.c:
// escapes and characters, alignment and trimming, fill, styles and the default stack, ranges, and
// lists (whole, cut with markers, collapse, focus-only, centre and right).
#include <ammon_test.h>

#include <stdio.h>
#include <string.h>

#include "sessions/format_draw.h"
#include "sessions/screen.h"
#include "sessions/screen_write.h"

// A one-row screen width+at wide with text drawn over the default cell from column at, and its
// ranges.
struct drawn {
    struct sessions_screen s;
    struct sessions_style_ranges ranges;
    struct buf row;
};

static void drawn_at(struct drawn *d, uint32_t width, uint32_t at, const char *text) {
    sessions_screen_init(&d->s, alloc_heap(), width + at, 1, 0);
    sessions_style_ranges_init(&d->ranges, alloc_heap());
    buf_init(&d->row, alloc_heap());
    struct sessions_write_target h = {.screen = &d->s, .ops = nullptr, .self = nullptr};
    struct sessions_screen_write w;
    sessions_screen_write_start(&w, &h);
    sessions_screen_write_cursor_move(&w, &h, (int32_t)at, 0, false);
    sessions_format_draw_text(alloc_heap(), &w, &h, &sessions_grid_default_cell, width, str_from(text), &d->ranges);
    sessions_screen_write_stop(&w, &h);
}

static void drawn_drop(struct drawn *d) {
    buf_drop(&d->row);
    sessions_style_ranges_drop(&d->ranges);
    sessions_screen_drop(&d->s);
}

// The row as text, trailing spaces left out.
static str row(struct drawn *d) {
    buf_clear(&d->row);
    sessions_grid_view_string_cells(&d->s.grid, 0, 0, d->s.grid.sx, &d->row);
    str r = buf_str(&d->row);
    while (r.len > 0 && r.ptr[r.len - 1] == ' ') {
        r.len--;
    }
    return r;
}

static struct sessions_grid_cell cell(const struct drawn *d, uint32_t x) {
    struct sessions_grid_cell gc;
    sessions_grid_view_get_cell(&d->s.grid, x, 0, &gc);
    return gc;
}

static str cell_bytes(const struct sessions_grid_cell *gc) {
    return (str){(const char *)gc->data.data, gc->data.size};
}

// Draws text width wide and checks the row.
static void check_row(uint32_t width, const char *text, const char *want) {
    struct drawn d;
    drawn_at(&d, width, 0, text);
    CHECK_STR_EQ(row(&d), str_from(want));
    drawn_drop(&d);
}

// Checks range i as (type, argument, start, end).
static void check_range(const struct drawn *d, size_t i, enum sessions_style_range_type type, uint32_t argument,
                        uint32_t start, uint32_t end) {
    CHECK(i < d->ranges.len);
    if (i >= d->ranges.len) {
        return;
    }
    const struct sessions_style_range *r = &d->ranges.items[i];
    CHECK_EQ(r->type, type);
    CHECK_EQ(r->argument, argument);
    CHECK_EQ(r->start, start);
    CHECK_EQ(r->end, end);
}

TEST(escapes_and_characters) {
    // ## is one #, ### two; ##[ is a # and a [, not a style.
    check_row(20, "a##b###c ##[x", "a#b##c #[x");
    CHECK_EQ(sessions_format_width(STR("a##b###c ##[x")), 10u);

    // Control characters are left out; a wide character takes two columns.
    struct drawn d;
    const char *text = "a\x01\xc3\xa9\xe6\xbc\xa2" "b";
    drawn_at(&d, 10, 0, text);
    struct sessions_grid_cell gc = cell(&d, 0);
    CHECK_STR_EQ(cell_bytes(&gc), STR("a"));
    gc = cell(&d, 1);
    CHECK_STR_EQ(cell_bytes(&gc), STR("\xc3\xa9"));
    gc = cell(&d, 2);
    CHECK_STR_EQ(cell_bytes(&gc), STR("\xe6\xbc\xa2"));
    gc = cell(&d, 4);
    CHECK_STR_EQ(cell_bytes(&gc), STR("b"));
    drawn_drop(&d);
    CHECK_EQ(sessions_format_width(str_from(text)), 5u);

    // ignore draws later styles as text.
    check_row(20, "#[ignore]#[fg=red]x", "#[fg=red]x");

    // A style with no closing ] draws nothing at all.
    drawn_at(&d, 10, 0, "ab#[fg=red");
    CHECK_STR_EQ(row(&d), STR(""));
    CHECK_EQ(d.ranges.len, (size_t)0);
    drawn_drop(&d);

    // Empty text draws nothing.
    check_row(10, "", "");
}

TEST(alignment) {
    check_row(9, "#[align=left]L#[align=centre]C#[align=right]R", "L   C   R");
    // The centre is the middle of what the left and right leave; the absolute centre the middle of
    // all of it.
    check_row(11, "#[align=left]LLL#[align=centre]C", "LLL    C");
    check_row(11, "#[align=left]LLL#[align=absolute-centre]A", "LLL  A");
}

TEST(drawing_starts_at_the_cursor_and_leaves_it) {
    struct drawn d;
    drawn_at(&d, 4, 3, "#[align=right]R");
    CHECK_STR_EQ(row(&d), STR("      R"));
    CHECK_EQ(d.s.cx, 3u);
    drawn_drop(&d);
}

TEST(trimming_keeps_left_and_right_over_the_centre) {
    // The centre goes first, from both its ends.
    check_row(8, "#[align=left]ab#[align=centre]cdefg#[align=right]yz", "abcdefyz");
    // Then the right, from its start.
    check_row(7, "#[align=left]abcdef#[align=right]XYZ", "abcdefZ");
}

TEST(fill) {
    struct drawn d;
    drawn_at(&d, 5, 0, "#[fill=red]x");
    CHECK_STR_EQ(row(&d), STR("x"));
    CHECK_EQ(cell(&d, 0).bg, 8);
    for (uint32_t x = 1; x < 5; x++) {
        CHECK_EQ(cell(&d, x).bg, 1);
    }
    drawn_drop(&d);
    // No fill leaves the rest alone.
    drawn_at(&d, 5, 0, "x");
    CHECK_EQ(cell(&d, 1).bg, 8);
    drawn_drop(&d);
}

TEST(styles_and_the_default_stack) {
    struct drawn d;
    drawn_at(&d, 10, 0, "#[fg=red]a#[default]b");
    CHECK_EQ(cell(&d, 0).fg, 1);
    CHECK_EQ(cell(&d, 1).fg, 8);
    drawn_drop(&d);

    // push-default makes the current style what default means until pop-default.
    drawn_at(&d, 10, 0, "#[fg=blue]#[push-default]x#[default]y#[pop-default]#[default]z");
    CHECK_STR_EQ(row(&d), STR("xyz"));
    CHECK_EQ(cell(&d, 0).fg, 4);
    CHECK_EQ(cell(&d, 1).fg, 4);
    CHECK_EQ(cell(&d, 2).fg, 8);
    drawn_drop(&d);

    // set-default changes the base too, so pop-default comes back to it.
    drawn_at(&d, 10, 0, "#[fg=green]#[set-default]#[fg=red]x#[pop-default]#[default]y");
    CHECK_EQ(cell(&d, 0).fg, 1);
    CHECK_EQ(cell(&d, 1).fg, 2);
    drawn_drop(&d);
}

TEST(ranges) {
    struct drawn d;
    drawn_at(&d, 20, 0, "#[range=left]L#[norange]  #[range=window|3]w3#[norange]#[range=user|hi]U#[norange]");
    CHECK_STR_EQ(row(&d), STR("L  w3U"));
    CHECK_EQ(d.ranges.len, (size_t)3);
    check_range(&d, 0, SESSIONS_STYLE_RANGE_LEFT, 0, 0, 1);
    check_range(&d, 1, SESSIONS_STYLE_RANGE_WINDOW, 3, 3, 5);
    check_range(&d, 2, SESSIONS_STYLE_RANGE_USER, 0, 5, 6);
    if (d.ranges.len == 3) {
        CHECK_STR_EQ(((str){d.ranges.items[2].string, d.ranges.items[2].string_len}), STR("hi"));
    }
    drawn_drop(&d);

    // A range is moved with its part.
    drawn_at(&d, 10, 0, "#[align=right range=right]R#[norange]");
    CHECK_STR_EQ(row(&d), STR("         R"));
    CHECK_EQ(d.ranges.len, (size_t)1);
    check_range(&d, 0, SESSIONS_STYLE_RANGE_RIGHT, 0, 9, 10);
    drawn_drop(&d);

    // One never ended is dropped, as is one with nothing in it.
    drawn_at(&d, 10, 0, "#[range=left]L");
    CHECK_EQ(d.ranges.len, (size_t)0);
    drawn_drop(&d);
    drawn_at(&d, 10, 0, "#[range=left]#[norange]L");
    CHECK_EQ(d.ranges.len, (size_t)0);
    drawn_drop(&d);

    // Without asking for ranges, none are kept.
    struct sessions_screen s;
    sessions_screen_init(&s, alloc_heap(), 10, 1, 0);
    struct sessions_write_target h = {.screen = &s, .ops = nullptr, .self = nullptr};
    struct sessions_screen_write w;
    sessions_screen_write_start(&w, &h);
    sessions_format_draw_text(alloc_heap(), &w, &h, &sessions_grid_default_cell, 10, STR("#[range=left]L#[norange]"),
                              nullptr);
    sessions_screen_write_stop(&w, &h);
    struct buf b;
    buf_init(&b, alloc_heap());
    sessions_grid_view_string_cells(&s.grid, 0, 0, 1, &b);
    CHECK_STR_EQ(buf_str(&b), STR("L"));
    buf_drop(&b);
    sessions_screen_drop(&s);
}

TEST(a_list_that_fits_is_drawn_whole) {
    struct drawn d;
    drawn_at(&d, 20, 0,
             "#[align=left]AB#[list=on]#[range=window|1]w1#[norange] "
             "#[range=window|2 list=focus]w2#[norange list=on]#[nolist]Z");
    CHECK_STR_EQ(row(&d), STR("ABw1 w2Z"));
    CHECK_EQ(d.ranges.len, (size_t)2);
    check_range(&d, 0, SESSIONS_STYLE_RANGE_WINDOW, 1, 2, 4);
    check_range(&d, 1, SESSIONS_STYLE_RANGE_WINDOW, 2, 5, 7);
    drawn_drop(&d);
}

TEST(a_list_too_long_is_cut_around_its_focus_with_markers) {
    const char *text = "#[list=on align=left]#[list=left-marker]<#[list=right-marker]>#[list=on]"
                       "aaaa bbbb #[list=focus]cccc#[list=on] dddd";
    check_row(8, text, "< cccc >");
    // Room for it all: no markers.
    check_row(19, text, "aaaa bbbb cccc dddd");
}

// The window bar's shape: markers, windows 1..=n each with its range, the current one the focus,
// and a right part after the list.
static void bar(struct buf *b, const char *kind, uint32_t n, uint32_t current) {
    buf_clear(b);
    buf_format(b, "#[list=%s align=left]#[list=left-marker]<#[list=right-marker]>#[list=on]", kind);
    for (uint32_t i = 1; i <= n; i++) {
        if (i == current) {
            buf_format(b, "#[range=window|%u list=focus]w%u#[norange list=on]", i, i);
        } else {
            buf_format(b, "#[range=window|%u]w%u#[norange]", i, i);
        }
        if (i != n) {
            buf_put_byte(b, ' ');
        }
    }
    buf_put(b, STR("#[nolist align=right]R"));
}

// Draws a bar and checks its row; the ranges are left in d.
static void check_bar(struct drawn *d, uint32_t width, const char *kind, uint32_t n, uint32_t current,
                      const char *want) {
    struct buf b;
    buf_init(&b, alloc_heap());
    bar(&b, kind, n, current);
    buf_put_byte(&b, 0);
    drawn_at(d, width, 0, (const char *)buf_str(&b).ptr);
    CHECK_STR_EQ(row(d), str_from(want));
    buf_drop(&b);
}

TEST(collapse_draws_everything_when_it_fits) {
    struct drawn d;
    check_bar(&d, 30, "collapse", 5, 3, "w1 w2 w3 w4 w5               R");
    CHECK_EQ(d.ranges.len, (size_t)5);
    check_range(&d, 0, SESSIONS_STYLE_RANGE_WINDOW, 1, 0, 2);
    check_range(&d, 1, SESSIONS_STYLE_RANGE_WINDOW, 2, 3, 5);
    check_range(&d, 2, SESSIONS_STYLE_RANGE_WINDOW, 3, 6, 8);
    check_range(&d, 3, SESSIONS_STYLE_RANGE_WINDOW, 4, 9, 11);
    check_range(&d, 4, SESSIONS_STYLE_RANGE_WINDOW, 5, 12, 14);
    drawn_drop(&d);
}

TEST(collapse_keeps_the_focus_and_its_neighbours_counting_the_rest) {
    struct drawn d;
    check_bar(&d, 16, "collapse", 7, 4, "<2 w3 w4 w5 2> R");
    CHECK_EQ(d.ranges.len, (size_t)3);
    check_range(&d, 0, SESSIONS_STYLE_RANGE_WINDOW, 3, 3, 5);
    check_range(&d, 1, SESSIONS_STYLE_RANGE_WINDOW, 4, 6, 8);
    check_range(&d, 2, SESSIONS_STYLE_RANGE_WINDOW, 5, 9, 11);
    drawn_drop(&d);
}

TEST(collapse_keeps_the_focus_alone_when_neighbours_will_not_fit) {
    struct drawn d;
    check_bar(&d, 12, "collapse", 5, 3, "<2 w3 2>   R");
    CHECK_EQ(d.ranges.len, (size_t)1);
    check_range(&d, 0, SESSIONS_STYLE_RANGE_WINDOW, 3, 3, 5);
    drawn_drop(&d);
}

TEST(focus_only_keeps_the_focus_however_much_room) {
    struct drawn d;
    check_bar(&d, 40, "focus-only", 7, 4, "<3 w4 3>                               R");
    CHECK_EQ(d.ranges.len, (size_t)1);
    check_range(&d, 0, SESSIONS_STYLE_RANGE_WINDOW, 4, 3, 5);
    drawn_drop(&d);

    // The first window has nothing before it: no left marker or count.
    check_bar(&d, 20, "focus-only", 3, 1, "w1 2>              R");
    drawn_drop(&d);
}

TEST(a_list_in_the_centre_or_on_the_right) {
    check_row(12, "#[align=left]L#[list=on align=centre]abcd#[nolist align=right]R", "L   abcd   R");
    // On the right, what follows the list ends the line.
    check_row(12, "#[align=left]L#[list=on align=right]abcd#[nolist]Z", "L      abcdZ");
}
