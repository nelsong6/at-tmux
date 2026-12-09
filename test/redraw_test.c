// Drawing a client's screen (ui/redraw.rs's tests): which cell is which part of a border, the
// border characters and the scrollbar's slider.
#include <ammon_test.h>

#include "sessions/colour.h"
#include "sessions/redraw.h"
#include "sessions/screen_write.h"

static struct sessions_redraw_pane t_pane(uint32_t id, uint32_t xoff, uint32_t yoff, uint32_t sx, uint32_t sy) {
    return (struct sessions_redraw_pane){.id = id, .xoff = xoff, .yoff = yoff, .sx = sx, .sy = sy, .visible = true};
}

// An 80x24 tab split left and right at column 40: panes 0-39 and 41-79, border at 40.
static struct sessions_redraw_geometry t_side_by_side(struct sessions_redraw_pane *panes) {
    panes[0] = t_pane(0, 0, 0, 40, 24);
    panes[1] = t_pane(1, 41, 0, 39, 24);
    return (struct sessions_redraw_geometry){.sx = 80, .sy = 24, .panes = panes, .npanes = 2};
}

// Three panes: the top full width (rows 0-11), the bottom split at column 40.
static struct sessions_redraw_geometry t_three(struct sessions_redraw_pane *panes) {
    panes[0] = t_pane(0, 0, 0, 80, 12);
    panes[1] = t_pane(1, 0, 13, 40, 11);
    panes[2] = t_pane(2, 41, 13, 39, 11);
    return (struct sessions_redraw_geometry){.sx = 80, .sy = 24, .panes = panes, .npanes = 3};
}

// A cell's kind and its pane (-1 for none).
static bool t_cell(const struct sessions_redraw_geometry *g, uint32_t x, uint32_t y, size_t kind, int pane) {
    bool has;
    size_t p;
    size_t k = sessions_redraw_check_cell(g, x, y, &has, &p);
    return k == kind && (pane < 0 ? !has : has && p == (size_t)pane);
}

TEST(borders_of_two_panes_side_by_side) {
    struct sessions_redraw_pane panes[2];
    struct sessions_redraw_geometry g = t_side_by_side(panes);
    CHECK(sessions_redraw_pane_border(&g, &panes[0], 5, 5) == SESSIONS_BORDER_INSIDE);
    CHECK(sessions_redraw_pane_border(&g, &panes[0], 40, 5) == SESSIONS_BORDER_RIGHT);
    CHECK(sessions_redraw_pane_border(&g, &panes[1], 40, 5) == SESSIONS_BORDER_LEFT);
    CHECK(sessions_redraw_pane_border(&g, &panes[1], 5, 5) == SESSIONS_BORDER_OUTSIDE);
    CHECK(sessions_redraw_cell_border(&g, 40, 0));
    CHECK(!sessions_redraw_cell_border(&g, 39, 0));
    CHECK(sessions_redraw_cell_border(&g, 80, 3));
    CHECK(!sessions_redraw_cell_border(&g, 81, 3));
    CHECK(t_cell(&g, 40, 10, SESSIONS_CELL_TOPBOTTOM, 0));
    CHECK(t_cell(&g, 10, 10, SESSIONS_CELL_INSIDE, 0));
    CHECK(t_cell(&g, 50, 10, SESSIONS_CELL_INSIDE, 1));
    CHECK(t_cell(&g, 90, 10, SESSIONS_CELL_OUTSIDE, -1));
}

TEST(joins) {
    struct sessions_redraw_pane panes[3];
    struct sessions_redraw_geometry g = t_three(panes);
    // The horizontal border is row 12; the vertical one column 40 below it.
    CHECK(sessions_redraw_type_of_cell(&g, 10, 12) == SESSIONS_CELL_LEFTRIGHT);
    CHECK(sessions_redraw_type_of_cell(&g, 40, 12) == SESSIONS_CELL_TOPJOIN);
    CHECK(sessions_redraw_type_of_cell(&g, 40, 18) == SESSIONS_CELL_TOPBOTTOM);
    CHECK(sessions_redraw_type_of_cell(&g, 40, 24) == SESSIONS_CELL_BOTTOMJOIN);
    bool has;
    size_t p;
    CHECK(sessions_redraw_check_cell(&g, 40, 12, &has, &p) == SESSIONS_CELL_TOPJOIN);
    CHECK(sessions_redraw_check_cell(&g, 20, 5, &has, &p) == SESSIONS_CELL_INSIDE);
}

TEST(colour_indicators_split_the_border_between_two_panes) {
    struct sessions_redraw_pane panes[2];
    struct sessions_redraw_geometry g = t_side_by_side(panes);
    g.indicators = SESSIONS_PANE_BORDER_COLOUR;
    // The first pane owns the top half of the shared border, the second the bottom.
    CHECK(sessions_redraw_pane_border(&g, &panes[0], 40, 5) == SESSIONS_BORDER_RIGHT);
    CHECK(sessions_redraw_pane_border(&g, &panes[0], 40, 20) == SESSIONS_BORDER_OUTSIDE);
    CHECK(sessions_redraw_pane_border(&g, &panes[1], 40, 20) == SESSIONS_BORDER_LEFT);
    CHECK(sessions_redraw_pane_border(&g, &panes[1], 40, 5) == SESSIONS_BORDER_OUTSIDE);
    CHECK(sessions_redraw_two_panes(&g, 0));
    CHECK(!sessions_redraw_two_panes(&g, 1));
}

TEST(a_zoomed_tab_shows_only_its_active_pane) {
    struct sessions_redraw_pane panes[2];
    struct sessions_redraw_geometry g = t_side_by_side(panes);
    panes[1].visible = false;
    panes[0].sx = 80;
    CHECK(t_cell(&g, 50, 3, SESSIONS_CELL_INSIDE, 0));
}

TEST(scrollbars_are_their_own_cells) {
    struct sessions_redraw_pane panes[2];
    struct sessions_redraw_geometry g = t_side_by_side(panes);
    g.pane_scrollbars = SESSIONS_PANE_SCROLLBARS_ALWAYS;
    panes[0].sx = 39;
    panes[0].scrollbar = true;
    panes[0].sb_width = 1;
    CHECK(t_cell(&g, 39, 5, SESSIONS_CELL_SCROLLBAR, 0));
    CHECK(sessions_redraw_pane_border(&g, &panes[0], 40, 5) == SESSIONS_BORDER_RIGHT);
}

TEST(pane_status_lines_are_inside) {
    struct sessions_redraw_pane panes[3];
    struct sessions_redraw_geometry g = t_three(panes);
    g.pane_status = SESSIONS_PANE_STATUS_TOP;
    panes[1].status_size = 20;
    // Pane 1's status line is row 12, from column 2 to 21.
    CHECK(t_cell(&g, 5, 12, SESSIONS_CELL_INSIDE, -1));
    bool has;
    size_t p;
    CHECK(sessions_redraw_check_cell(&g, 30, 12, &has, &p) == SESSIONS_CELL_LEFTRIGHT);
}

// The cell's one byte, and whether it is drawn from the line-drawing set.
static bool t_is(const struct sessions_grid_cell *gc, char ch, bool charset) {
    return gc->data.size == 1 && gc->data.data[0] == (uint8_t)ch &&
           ((gc->attr & SESSIONS_ATTR_CHARSET) != 0) == charset;
}

TEST(border_characters) {
    struct sessions_grid_cell gc = sessions_grid_default_cell;
    sessions_redraw_border_set(nullptr, false, 0, SESSIONS_PANE_LINES_SINGLE, SESSIONS_CELL_TOPBOTTOM, &gc);
    CHECK(t_is(&gc, 'x', true));
    sessions_redraw_border_set(nullptr, true, 13, SESSIONS_PANE_LINES_NUMBER, SESSIONS_CELL_TOPBOTTOM, &gc);
    CHECK(t_is(&gc, '3', false));
    sessions_redraw_border_set(nullptr, false, 0, SESSIONS_PANE_LINES_NUMBER, SESSIONS_CELL_TOPBOTTOM, &gc);
    CHECK(t_is(&gc, '*', false));
    sessions_redraw_border_set(nullptr, false, 0, SESSIONS_PANE_LINES_SIMPLE, SESSIONS_CELL_LEFTRIGHT, &gc);
    CHECK(t_is(&gc, '-', false));
    sessions_redraw_border_set(nullptr, false, 0, SESSIONS_PANE_LINES_SPACES, SESSIONS_CELL_LEFTRIGHT, &gc);
    CHECK(t_is(&gc, ' ', false));
    struct sessions_utf8_data fill = sessions_utf8_one('.');
    sessions_redraw_border_set(&fill, false, 0, SESSIONS_PANE_LINES_SINGLE, SESSIONS_CELL_OUTSIDE, &gc);
    CHECK(gc.data.size == 1 && gc.data.data[0] == '.');
}

// The slider's height and top for a screen and history, or copy mode's place.
static bool t_history(uint32_t sb_h, uint32_t size_y, uint32_t hsize, uint32_t h, uint32_t y) {
    struct sessions_redraw_history history = {size_y, hsize};
    uint32_t sh;
    uint32_t sy;
    sessions_redraw_slider(sb_h, &history, nullptr, &sh, &sy);
    return sh == h && sy == y;
}

static bool t_copy(uint32_t sb_h, int32_t offset, int32_t size, uint32_t h, uint32_t y) {
    struct sessions_redraw_copy copy = {offset, size};
    uint32_t sh;
    uint32_t sy;
    sessions_redraw_slider(sb_h, nullptr, &copy, &sh, &sy);
    return sh == h && sy == y;
}

TEST(sliders) {
    // No mode: at the bottom, as tall as the screen's share of screen and history.
    CHECK(t_history(10, 10, 90, 1, 9));
    CHECK(t_history(10, 10, 10, 5, 5));
    CHECK(t_history(10, 10, 0, 10, 0));
    // Copy mode at the top of a long history, and at its bottom.
    CHECK(t_copy(10, 0, 90, 1, 0));
    CHECK(t_copy(10, 90, 90, 1, 9));
}
