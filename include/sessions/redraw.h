// Drawing a client's screen (screen-redraw.c): the borders between panes, the panes, their status
// lines and scrollbars, the status line and the overlay. Which cell is which part of a border is
// worked out from a geometry of the client's tab, so it is pure and tested; the drawing goes
// through the terminal. sessions_screen_redraw_screen and sessions_screen_redraw_pane (ui.h) draw.
#ifndef SESSIONS_REDRAW_H
#define SESSIONS_REDRAW_H

#include "base.h"

#include "sessions/grid.h"
#include "sessions/tab.h"
#include "sessions/utf8.h"

// pane-border-status and pane-scrollbars are tab.h's SESSIONS_PANE_STATUS_* and
// SESSIONS_PANE_SCROLLBARS_*.
// pane-border-indicators (PANE_BORDER_*).
#define SESSIONS_PANE_BORDER_OFF 0
#define SESSIONS_PANE_BORDER_COLOUR 1
#define SESSIONS_PANE_BORDER_ARROWS 2
#define SESSIONS_PANE_BORDER_BOTH 3
// pane-border-lines (enum pane_lines).
#define SESSIONS_PANE_LINES_SINGLE 0u
#define SESSIONS_PANE_LINES_DOUBLE 1u
#define SESSIONS_PANE_LINES_HEAVY 2u
#define SESSIONS_PANE_LINES_SIMPLE 3u
#define SESSIONS_PANE_LINES_NUMBER 4u
#define SESSIONS_PANE_LINES_SPACES 5u

// Where a cell is beside a pane (enum screen_redraw_border_type).
enum sessions_redraw_border : uint8_t {
    SESSIONS_BORDER_OUTSIDE,
    SESSIONS_BORDER_INSIDE,
    SESSIONS_BORDER_LEFT,
    SESSIONS_BORDER_RIGHT,
    SESSIONS_BORDER_TOP,
    SESSIONS_BORDER_BOTTOM,
};

// A pane as the borders see it.
struct sessions_redraw_pane {
    uint32_t id;
    uint32_t xoff;
    uint32_t yoff;
    uint32_t sx;
    uint32_t sy;
    // Its scrollbar's width and padding (wp->scrollbar_style).
    uint32_t sb_width;
    uint32_t sb_pad;
    // The width its pane status line was last drawn at.
    uint32_t status_size;
    // window_pane_visible: every pane, or only the active one of a zoomed tab.
    bool visible;
    // window_pane_show_scrollbar.
    bool scrollbar;
};

// A client's tab as the borders see it (screen_redraw_ctx with the window): its panes in the tab's
// order, the client's pane an index into them.
struct sessions_redraw_geometry {
    struct sessions_redraw_pane *panes;
    size_t npanes;
    size_t active;
    int64_t indicators;
    uint32_t sx;
    uint32_t sy;
    uint32_t pane_status;
    uint32_t pane_scrollbars;
    uint32_t pane_scrollbars_pos;
};

// Whether the tab has just two panes, side by side (direction 0) or one above the other (1)
// (screen_redraw_two_panes).
bool sessions_redraw_two_panes(const struct sessions_redraw_geometry *g, uint32_t direction);
// Where a cell is beside pane wp (screen_redraw_pane_border); arithmetic wraps as the C's does.
enum sessions_redraw_border sessions_redraw_pane_border(const struct sessions_redraw_geometry *g,
                                                        const struct sessions_redraw_pane *wp, uint32_t px,
                                                        uint32_t py);
// Whether a cell is on a border (screen_redraw_cell_border).
bool sessions_redraw_cell_border(const struct sessions_redraw_geometry *g, uint32_t px, uint32_t py);
// What kind of border cell this is, a SESSIONS_CELL_* (screen_redraw_type_of_cell).
size_t sessions_redraw_type_of_cell(const struct sessions_redraw_geometry *g, uint32_t px, uint32_t py);
// What a cell is, a SESSIONS_CELL_* (screen_redraw_check_cell), and the last visible pane looked at
// (has_pane false for none).
size_t sessions_redraw_check_cell(const struct sessions_redraw_geometry *g, uint32_t px, uint32_t py, bool *has_pane,
                                  size_t *pane);
// Whether a cell is a border of pane wp (screen_redraw_check_is).
bool sessions_redraw_check_is(const struct sessions_redraw_geometry *g, uint32_t px, uint32_t py,
                              const struct sessions_redraw_pane *wp);

// A border cell's character (screen_redraw_border_set): the tab's fill character outside the panes
// (fill nullptr for none), else as pane-border-lines says (number shows the pane's index, has_index
// false for none).
void sessions_redraw_border_set(const struct sessions_utf8_data *fill, bool has_index, uint32_t index,
                                uint32_t pane_lines, size_t cell_type, struct sessions_grid_cell *gc);

// What a scrollbar's slider follows: a screen's height and history, or copy mode's place in its
// history and the history's size.
struct sessions_redraw_history {
    uint32_t size_y;
    uint32_t hsize;
};
struct sessions_redraw_copy {
    int32_t offset;
    int32_t size;
};
// Where a scrollbar's slider is, its height and top (screen_redraw_draw_pane_scrollbar's
// arithmetic): without copy mode at the bottom, sized to the screen's share of its history; in copy
// mode following the view. Either may be nullptr; copy mode wins.
void sessions_redraw_slider(uint32_t sb_h, const struct sessions_redraw_history *history,
                            const struct sessions_redraw_copy *copy, uint32_t *slider_h, uint32_t *slider_y);

#endif
