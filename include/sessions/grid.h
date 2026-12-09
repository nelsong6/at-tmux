// The grid (grid.c, grid-view.c): lines of cells with history, the extended-cell table, reflow.
//
// A grid is lines of cells. A line holds no cells until one is written. Lines 0 to hsize-1 are the
// history and hsize to hsize+sy-1 what shows; the sessions_grid_ functions take absolute line
// numbers, the sessions_grid_view_ ones the visible ones (y 0 is the first line that shows).
//
// A cell is stored in five bytes (attr, fg, bg and one ASCII byte, and flags) unless it needs more
// (a wider or longer character, RGB colours, an attribute above 0xff, an underscore colour, a
// hyperlink, a tab), when it names an entry in its line's extended table. The layout is tmux's,
// since the move carries lines' cells as their bytes.
#ifndef SESSIONS_GRID_H
#define SESSIONS_GRID_H

#include "base.h"

#include "sessions/utf8.h"

struct sessions_hyperlinks;

// A cell's flags (GRID_FLAG_*).
#define SESSIONS_GRID_FLAG_FG256 0x1
#define SESSIONS_GRID_FLAG_BG256 0x2
#define SESSIONS_GRID_FLAG_PADDING 0x4
#define SESSIONS_GRID_FLAG_EXTENDED 0x8
#define SESSIONS_GRID_FLAG_SELECTED 0x10
#define SESSIONS_GRID_FLAG_NOPALETTE 0x20
#define SESSIONS_GRID_FLAG_CLEARED 0x40
#define SESSIONS_GRID_FLAG_TAB 0x80

// A line's flags (GRID_LINE_*).
#define SESSIONS_GRID_LINE_WRAPPED 0x1
#define SESSIONS_GRID_LINE_EXTENDED 0x2
#define SESSIONS_GRID_LINE_DEAD 0x4
#define SESSIONS_GRID_LINE_START_PROMPT 0x8
#define SESSIONS_GRID_LINE_START_OUTPUT 0x10
#define SESSIONS_GRID_LINE_DOUBLE_WIDTH 0x20
#define SESSIONS_GRID_LINE_DOUBLE_TOP 0x40
#define SESSIONS_GRID_LINE_DOUBLE_BOTTOM 0x80
#define SESSIONS_GRID_LINE_HIDDEN_TEXT 0x100
#define SESSIONS_GRID_LINE_SIZE                                                                                        \
    (SESSIONS_GRID_LINE_DOUBLE_WIDTH | SESSIONS_GRID_LINE_DOUBLE_TOP | SESSIONS_GRID_LINE_DOUBLE_BOTTOM)

// What sessions_grid_string_cells writes (GRID_STRING_*).
#define SESSIONS_GRID_STRING_WITH_SEQUENCES 0x1
#define SESSIONS_GRID_STRING_ESCAPE_SEQUENCES 0x2
#define SESSIONS_GRID_STRING_TRIM_SPACES 0x4
#define SESSIONS_GRID_STRING_USED_ONLY 0x8
#define SESSIONS_GRID_STRING_EMPTY_CELLS 0x10

// The grid keeps lines scrolled off the top (GRID_HISTORY).
#define SESSIONS_GRID_HISTORY 0x1

// A cell as it is read and written (struct grid_cell).
struct sessions_grid_cell {
    struct sessions_utf8_data data;
    uint16_t attr;
    uint8_t flags;
    int32_t fg;
    int32_t bg;
    int32_t us;
    uint32_t link;
};

// The default cell (grid_default_cell).
extern const struct sessions_grid_cell sessions_grid_default_cell;
// The padding after a wide character: the only zero-width cell in a grid, so always extended
// (grid_padding_cell).
extern const struct sessions_grid_cell sessions_grid_padding_cell;
// A cleared cell (grid_cleared_cell).
extern const struct sessions_grid_cell sessions_grid_cleared_cell;

// Whether two cells look the same, characters aside (grid_cells_look_equal).
bool sessions_grid_cells_look_equal(const struct sessions_grid_cell *a, const struct sessions_grid_cell *b);
// Whether two cells are the same (grid_cells_equal).
bool sessions_grid_cells_equal(const struct sessions_grid_cell *a, const struct sessions_grid_cell *b);
// Makes it a tab width columns wide (grid_set_tab).
void sessions_grid_set_tab(struct sessions_grid_cell *gc, uint32_t width);

// A stored cell (struct grid_cell_entry), five bytes as tmux packs it: either the offset of an
// extended entry (little-endian), or attr, fg, bg and one character byte; then flags.
struct sessions_grid_cell_entry {
    uint8_t data[4];
    uint8_t flags;
};

// An extended cell (struct grid_extd_entry).
struct sessions_grid_extd_entry {
    sessions_utf8_char data;
    uint16_t attr;
    uint8_t flags;
    int32_t fg;
    int32_t bg;
    int32_t us;
    uint32_t link;
};

// A line (struct grid_line): cellsize cells, cellused of them written, extdsize extended entries.
struct sessions_grid_line {
    struct sessions_grid_cell_entry *celldata;
    uint32_t cellsize;
    uint32_t cellused;
    struct sessions_grid_extd_entry *extddata;
    uint32_t extdsize;
    int32_t flags;
    int64_t time;
};

// The cell at a position of a line, which must exist (grid_get_cell1).
void sessions_grid_line_get_cell(const struct sessions_grid_line *gl, uint32_t px, struct sessions_grid_cell *gc);

// A grid (struct grid): linedata holds lines lines, hsize + sy but while a reflow builds one.
struct sessions_grid {
    struct allocator *a;
    int32_t flags;
    uint32_t sx;
    uint32_t sy;
    uint32_t hscrolled;
    uint32_t hsize;
    uint32_t hlimit;
    struct sessions_grid_line *linedata;
    uint32_t lines;
};

// A new grid, keeping history if hlimit isn't 0 (grid_create).
void sessions_grid_init(struct sessions_grid *gd, struct allocator *a, uint32_t sx, uint32_t sy, uint32_t hlimit);
// Gives back its lines (grid_destroy).
void sessions_grid_drop(struct sessions_grid *gd);

// A line (grid_get_line).
struct sessions_grid_line *sessions_grid_get_line(struct sessions_grid *gd, uint32_t line);
// Sets how many lines it holds (grid_adjust_lines); new ones are empty.
void sessions_grid_adjust_lines(struct sessions_grid *gd, uint32_t lines);
// Whether two grids' visible cells differ (grid_compare: true where tmux returns 1).
bool sessions_grid_differs(const struct sessions_grid *a, const struct sessions_grid *b);
// Frees the oldest history when at the limit: the top 10%, or with all everything over it
// (grid_collect_history).
void sessions_grid_collect_history(struct sessions_grid *gd, bool all);
// Removes lines from the bottom, taking them from the history (grid_remove_history).
void sessions_grid_remove_history(struct sessions_grid *gd, uint32_t ny);
// Scrolls the whole visible grid up, its top line into the history (grid_scroll_history).
void sessions_grid_scroll_history(struct sessions_grid *gd, int32_t bg);
// Clears the history (grid_clear_history).
void sessions_grid_clear_history(struct sessions_grid *gd);
// Scrolls a region up, its top line into the history (grid_scroll_history_region); upper and lower
// are absolute.
void sessions_grid_scroll_history_region(struct sessions_grid *gd, uint32_t upper, uint32_t lower, int32_t bg);
// Empties a line, giving it a background if not the default (grid_empty_line).
void sessions_grid_empty_line(struct sessions_grid *gd, uint32_t py, int32_t bg);
// A line if it exists, else nullptr (grid_peek_line).
const struct sessions_grid_line *sessions_grid_peek_line(const struct sessions_grid *gd, uint32_t py);
// The cell at a position, the default past a line's end (grid_get_cell).
void sessions_grid_get_cell(const struct sessions_grid *gd, uint32_t px, uint32_t py, struct sessions_grid_cell *gc);
// Sets the cell at a position (grid_set_cell).
void sessions_grid_set_cell(struct sessions_grid *gd, uint32_t px, uint32_t py, const struct sessions_grid_cell *gc);
// Sets padding at a position (grid_set_padding).
void sessions_grid_set_padding(struct sessions_grid *gd, uint32_t px, uint32_t py);
// Sets a run of one-byte characters in one style (grid_set_cells).
void sessions_grid_set_cells(struct sessions_grid *gd, uint32_t px, uint32_t py, const struct sessions_grid_cell *gc,
                             str s);
// Clears an area (grid_clear).
void sessions_grid_clear(struct sessions_grid *gd, uint32_t px, uint32_t py, uint32_t nx, uint32_t ny, int32_t bg);
// Clears whole lines (grid_clear_lines).
void sessions_grid_clear_lines(struct sessions_grid *gd, uint32_t py, uint32_t ny, int32_t bg);
// Moves lines (grid_move_lines).
void sessions_grid_move_lines(struct sessions_grid *gd, uint32_t dy, uint32_t py, uint32_t ny, int32_t bg);
// Moves cells along a line (grid_move_cells).
void sessions_grid_move_cells(struct sessions_grid *gd, uint32_t dx, uint32_t px, uint32_t py, uint32_t nx,
                              int32_t bg);

// The style sessions_grid_string_cells wrote last, kept across calls (its lastgc).
struct sessions_grid_last_cell {
    bool set;
    struct sessions_grid_cell gc;
};

// Cells as a string, appended to out, with the escape sequences that set their style if asked,
// last (nullptr for none kept) holding the style written so far (grid_string_cells). The bytes are
// the cells' own.
void sessions_grid_string_cells(const struct sessions_grid *gd, uint32_t px, uint32_t py, uint32_t nx,
                                struct sessions_grid_last_cell *last, int flags, const struct sessions_hyperlinks *hl,
                                struct buf *out);
// Reflows every line to a new width (grid_reflow).
void sessions_grid_reflow(struct sessions_grid *gd, uint32_t sx);
// A position counted along wrapped lines (grid_wrap_position): x is UINT32_MAX past a line's end.
void sessions_grid_wrap_position(const struct sessions_grid *gd, uint32_t px, uint32_t py, uint32_t *wx,
                                 uint32_t *wy);
// The position a wrapped one names (grid_unwrap_position).
void sessions_grid_unwrap_position(const struct sessions_grid *gd, uint32_t *px, uint32_t *py, uint32_t wx,
                                   uint32_t wy);
// A line's length less its trailing spaces (grid_line_length).
uint32_t sessions_grid_line_length(const struct sessions_grid *gd, uint32_t py);
// Whether the character at a position is in a set (grid_in_set): for a tab, when the set holds
// one, the columns left of it; otherwise 1 or 0.
uint32_t sessions_grid_in_set(const struct sessions_grid *gd, uint32_t px, uint32_t py, str set);

struct sessions_wire_reader;

// The grid for the server's replacement, appended to out: every line's cells as stored, each
// extended cell's character and hyperlink written out, since both index tables are this process's
// (grid_upgrade_save). The bytes are one object's (the move writes them as one).
void sessions_grid_upgrade_save(const struct sessions_grid *gd, const struct sessions_hyperlinks *hl,
                                struct buf *out);
// A grid saved by sessions_grid_upgrade_save, from its object's reader, into gd (grid_upgrade_
// restore). False sets the reader's error and leaves gd with nothing to drop.
bool sessions_grid_upgrade_restore(struct sessions_wire_reader *o, struct sessions_hyperlinks *hl,
                                   struct allocator *a, struct sessions_grid *gd);

// Copies lines between grids, or within one, as far as both have them (grid_duplicate_lines).
void sessions_grid_duplicate_lines(struct sessions_grid *dst, uint32_t dy, const struct sessions_grid *src,
                                   uint32_t sy, uint32_t ny);

// The grid by visible position (grid-view.c). Unsigned arithmetic wraps as tmux's does, where a
// caller's numbers can run past the screen (the grid then refuses the line).
void sessions_grid_view_get_cell(const struct sessions_grid *gd, uint32_t px, uint32_t py,
                                 struct sessions_grid_cell *gc);
void sessions_grid_view_set_cell(struct sessions_grid *gd, uint32_t px, uint32_t py,
                                 const struct sessions_grid_cell *gc);
void sessions_grid_view_set_padding(struct sessions_grid *gd, uint32_t px, uint32_t py);
void sessions_grid_view_set_cells(struct sessions_grid *gd, uint32_t px, uint32_t py,
                                  const struct sessions_grid_cell *gc, str s);
// Clears the screen into the history: the lines down to the last used one scroll into it, the rest
// are cleared (grid_view_clear_history).
void sessions_grid_view_clear_history(struct sessions_grid *gd, int32_t bg);
void sessions_grid_view_clear(struct sessions_grid *gd, uint32_t px, uint32_t py, uint32_t nx, uint32_t ny,
                              int32_t bg);
// Scrolls a region up, into the history if the grid keeps one (grid_view_scroll_region_up).
void sessions_grid_view_scroll_region_up(struct sessions_grid *gd, uint32_t rupper, uint32_t rlower, int32_t bg);
void sessions_grid_view_scroll_region_down(struct sessions_grid *gd, uint32_t rupper, uint32_t rlower, int32_t bg);
void sessions_grid_view_insert_lines(struct sessions_grid *gd, uint32_t py, uint32_t ny, int32_t bg);
void sessions_grid_view_insert_lines_region(struct sessions_grid *gd, uint32_t rlower, uint32_t py, uint32_t ny,
                                            int32_t bg);
void sessions_grid_view_delete_lines(struct sessions_grid *gd, uint32_t py, uint32_t ny, int32_t bg);
void sessions_grid_view_delete_lines_region(struct sessions_grid *gd, uint32_t rlower, uint32_t py, uint32_t ny,
                                            int32_t bg);
void sessions_grid_view_insert_cells(struct sessions_grid *gd, uint32_t px, uint32_t py, uint32_t nx, int32_t bg);
void sessions_grid_view_delete_cells(struct sessions_grid *gd, uint32_t px, uint32_t py, uint32_t nx, int32_t bg);
// The cells as text, appended to out (grid_view_string_cells).
void sessions_grid_view_string_cells(const struct sessions_grid *gd, uint32_t px, uint32_t py, uint32_t nx,
                                     struct buf *out);

#endif
