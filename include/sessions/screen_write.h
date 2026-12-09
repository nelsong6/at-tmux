// Writing into a screen (screen-write.c): what input.c and the core draw through.
//
// A sessions_screen_write is a write in progress: what it has collected and whether it has
// started the terminals' synchronized update. Each call takes the target the screen is written
// for, which lends the screen and is told each terminal command the change needs, as tmux's
// tty_write: a sessions_tty_ctx with what the writer knows (the cursor and region before the
// change, the screen's size, the cell, the numbers and data); the target adds who it is for (a
// pane, a popup's or menu's client) and sends it on. The target also answers what the writer asks
// of a pane: whether it is its window's active pane, its scroll-on-clear and alternate-screen,
// and takes PANE_REDRAW and the rest as calls. A screen written for nobody has no ops
// (screen_write_start).
//
// Plain characters are collected a line at a time and drawn as runs (SESSIONS_TTY_CELLS) when
// the collection is flushed: by anything that isn't a plain character, and at
// sessions_screen_write_stop.
#ifndef SESSIONS_SCREEN_WRITE_H
#define SESSIONS_SCREEN_WRITE_H

#include "base.h"

#include "sessions/grid.h"
#include "sessions/image_sixel.h"
#include "sessions/screen.h"
#include "sessions/tty.h"

// What a target answers and is told (screen-write.c's ctx->wp, init_ctx_cb and tty_write). Each
// is given the target's self; one left nullptr takes the default: not a pane, not the active
// pane, no terminal, nothing to redraw, no scroll-on-clear, alternate-screen on.
struct sessions_write_target_ops {
    // Whether it is a pane (ctx->wp != NULL).
    bool (*is_pane)(void *self);
    // Whether the pane is its window's active one.
    bool (*is_active_pane)(void *self);
    // A terminal command (tty_write): the target sets ctx's target, its callbacks and defaults,
    // and sends it to every client showing it, or none.
    void (*tty)(void *self, enum sessions_tty_cmd cmd, struct sessions_tty_ctx *ctx);
    // The pane must be drawn again whole (PANE_REDRAW, the redraw callback).
    void (*redraw)(void *self);
    // Its scrollbar must be drawn again (PANE_REDRAWSCROLLBAR).
    void (*redraw_scrollbar)(void *self);
    // The cursor moved: the window's offset is updated soon (the 10 ms offset timer).
    void (*cursor_moved)(void *self);
    // The pane's scroll-on-clear.
    bool (*scroll_on_clear)(void *self);
    // The pane's alternate-screen.
    bool (*alternate_screen)(void *self);
    // The pane's screen went to or from the alternate screen: its window's layout is fixed and
    // borders drawn again (layout_fix_panes, server_redraw_window_borders).
    void (*alternate_changed)(void *self);
};

// What a screen is written for: the screen, and ops (nullptr for a screen written for nobody,
// so nothing reaches a terminal).
struct sessions_write_target {
    struct sessions_screen *screen;
    const struct sessions_write_target_ops *ops;
    void *self;
};

enum sessions_collect_kind : uint8_t {
    SESSIONS_COLLECT_TEXT,
    SESSIONS_COLLECT_CLEAR,
};

// A collected run (struct screen_write_citem).
struct sessions_collect_item {
    uint32_t x;
    bool wrapped;
    enum sessions_collect_kind kind;
    uint32_t used;
    int32_t bg;
    struct sessions_grid_cell gc;
};

// A line's collected runs (struct screen_write_cline): the bytes of its text runs, ndata of them,
// and its runs in order.
struct sessions_collect_line {
    uint8_t *data;
    size_t ndata;
    struct sessions_collect_item *items;
    size_t nitems;
    size_t items_cap;
};

// sy empty lines, from a (screen_write_make_list).
struct sessions_collect_line *sessions_screen_write_make_list(struct allocator *a, uint32_t sy);
// Gives back n lines made by sessions_screen_write_make_list (screen_write_free_list).
void sessions_screen_write_free_list(struct allocator *a, struct sessions_collect_line *list, size_t n);

// How box and menu borders are drawn (enum box_lines).
enum sessions_box_lines : uint8_t {
    SESSIONS_BOX_LINES_DEFAULT,
    SESSIONS_BOX_LINES_SINGLE,
    SESSIONS_BOX_LINES_DOUBLE,
    SESSIONS_BOX_LINES_HEAVY,
    SESSIONS_BOX_LINES_SIMPLE,
    SESSIONS_BOX_LINES_ROUNDED,
    SESSIONS_BOX_LINES_PADDED,
    SESSIONS_BOX_LINES_NONE,
};

// Cell positions in a border (CELL_*).
#define SESSIONS_CELL_INSIDE 0
#define SESSIONS_CELL_TOPBOTTOM 1
#define SESSIONS_CELL_LEFTRIGHT 2
#define SESSIONS_CELL_TOPLEFT 3
#define SESSIONS_CELL_TOPRIGHT 4
#define SESSIONS_CELL_BOTTOMLEFT 5
#define SESSIONS_CELL_BOTTOMRIGHT 6
#define SESSIONS_CELL_TOPJOIN 7
#define SESSIONS_CELL_BOTTOMJOIN 8
#define SESSIONS_CELL_LEFTJOIN 9
#define SESSIONS_CELL_RIGHTJOIN 10
#define SESSIONS_CELL_JOIN 11
#define SESSIONS_CELL_OUTSIDE 12
#define SESSIONS_CELL_SCROLLBAR 13

// The ACS, simple and padded border characters by cell position, 13 each (CELL_BORDERS,
// SIMPLE_BORDERS, PADDED_BORDERS).
extern const char sessions_cell_borders[14];
extern const char sessions_simple_borders[14];
extern const char sessions_padded_borders[14];
// UTF-8 border characters by cell position (tty-acs.c's double, heavy and rounded lists).
extern const str sessions_double_borders[13];
extern const str sessions_heavy_borders[13];
extern const str sessions_rounded_borders[13];

// The border character for a cell position (screen_write_box_border_set).
void sessions_screen_write_box_border_set(enum sessions_box_lines lines, size_t cell, struct sessions_grid_cell *gc);

// The width a string takes as sessions_screen_write_nputs writes it (screen_write_strlen).
uint32_t sessions_screen_write_strlen(str msg);

// A write in progress (struct screen_write_ctx, less its screen and pane, which the target given
// to each call holds).
struct sessions_screen_write {
    bool synced;
    struct sessions_collect_item item;
    uint32_t scrolled;
    int32_t bg;
};

// format_draw as the writer's box and menu titles call it: writes text in a cell's style, at most
// width columns.
struct sessions_format_draw {
    void (*draw)(void *arg, struct sessions_screen_write *w, struct sessions_write_target *h,
                 const struct sessions_grid_cell *gc, uint32_t width, str text);
    void *arg;
};

// Starts writing a screen (screen_write_start, _start_pane, _start_callback: the target is which).
void sessions_screen_write_start(struct sessions_screen_write *w, struct sessions_write_target *h);
// Finishes writing: what is collected is drawn (screen_write_stop).
void sessions_screen_write_stop(struct sessions_screen_write *w, struct sessions_write_target *h);

// Resets the screen's state (screen_write_reset).
void sessions_screen_write_reset(struct sessions_screen_write *w, struct sessions_write_target *h);
// Writes one byte as a character in a cell's style (screen_write_putc).
void sessions_screen_write_putc(struct sessions_screen_write *w, struct sessions_write_target *h,
                                const struct sessions_grid_cell *gcp, uint8_t ch);
// Writes text wrapped over at most lines lines between columns cx and cx+width; false if it didn't
// all fit (screen_write_text).
bool sessions_screen_write_text(struct sessions_screen_write *w, struct sessions_write_target *h, uint32_t cx,
                                uint32_t width, uint32_t lines, bool more, const struct sessions_grid_cell *gcp,
                                str msg);
// Writes a string with no limit (screen_write_puts).
void sessions_screen_write_puts(struct sessions_screen_write *w, struct sessions_write_target *h,
                                const struct sessions_grid_cell *gcp, str msg);
// Writes a string, at most maxlen columns (-1 none): \001 toggles the line drawing set, a newline
// goes to the next line, control characters are left out (screen_write_nputs).
void sessions_screen_write_nputs(struct sessions_screen_write *w, struct sessions_write_target *h, int64_t maxlen,
                                 const struct sessions_grid_cell *gcp, str msg);
// Copies part of another screen, no selection, into a big enough area (screen_write_fast_copy).
void sessions_screen_write_fast_copy(struct sessions_screen_write *w, struct sessions_write_target *h,
                                     const struct sessions_screen *src, uint32_t px, uint32_t py, uint32_t nx,
                                     uint32_t ny);
// A horizontal line, joined at either end if asked, in border_gc (nullptr the default cell)
// (screen_write_hline).
void sessions_screen_write_hline(struct sessions_screen_write *w, struct sessions_write_target *h, uint32_t nx,
                                 bool left, bool right, enum sessions_box_lines lines,
                                 const struct sessions_grid_cell *border_gc);
// A vertical line, joined at either end if asked (screen_write_vline).
void sessions_screen_write_vline(struct sessions_screen_write *w, struct sessions_write_target *h, uint32_t ny,
                                 bool top, bool bottom);
// A menu: its box and title (nullptr none), its items (one whose ptr is nullptr a separator, a
// leading - dims one) and the choice highlighted (screen_write_menu; the menu's items and width
// given).
void sessions_screen_write_menu(struct sessions_screen_write *w, struct sessions_write_target *h, const str *items,
                                size_t nitems, uint32_t width, const str *title, int32_t choice,
                                enum sessions_box_lines lines, const struct sessions_grid_cell *menu_gc,
                                const struct sessions_grid_cell *border_gc, const struct sessions_grid_cell *choice_gc,
                                const struct sessions_format_draw *format_draw);
// A box, with a title in its top border if given with format_draw (screen_write_box); gcp nullptr
// the default cell.
void sessions_screen_write_box(struct sessions_screen_write *w, struct sessions_write_target *h, uint32_t nx,
                               uint32_t ny, enum sessions_box_lines lines, const struct sessions_grid_cell *gcp,
                               const str *title, const struct sessions_format_draw *format_draw);
// A preview of another screen around its cursor, into a big enough cleared area
// (screen_write_preview).
void sessions_screen_write_preview(struct sessions_screen_write *w, struct sessions_write_target *h,
                                   const struct sessions_screen *src, uint32_t nx, uint32_t ny);
// screen_write_mode_set.
void sessions_screen_write_mode_set(struct sessions_screen_write *w, struct sessions_write_target *h, uint32_t m);
// screen_write_mode_clear.
void sessions_screen_write_mode_clear(struct sessions_screen_write *w, struct sessions_write_target *h, uint32_t m);
// Starts synchronized output (screen_write_start_sync's screen part; the pane arms its 1 s timer,
// ending it with sessions_screen_sync_expired).
void sessions_screen_write_start_sync(struct sessions_screen_write *w, struct sessions_write_target *h);
// Stops synchronized output (screen_write_stop_sync's screen part; the pane stops its timer).
void sessions_screen_write_stop_sync(struct sessions_screen_write *w, struct sessions_write_target *h);
// screen_write_cursorup.
void sessions_screen_write_cursor_up(struct sessions_screen_write *w, struct sessions_write_target *h, uint32_t ny);
// screen_write_cursordown.
void sessions_screen_write_cursor_down(struct sessions_screen_write *w, struct sessions_write_target *h, uint32_t ny);
// screen_write_cursorright.
void sessions_screen_write_cursor_right(struct sessions_screen_write *w, struct sessions_write_target *h, uint32_t nx);
// screen_write_cursorleft.
void sessions_screen_write_cursor_left(struct sessions_screen_write *w, struct sessions_write_target *h, uint32_t nx);
// Back one, up to the end of the line above if this one wrapped there (screen_write_backspace).
void sessions_screen_write_backspace(struct sessions_screen_write *w, struct sessions_write_target *h);
// The VT100 alignment test: the screen filled with E (screen_write_alignmenttest).
void sessions_screen_write_alignment_test(struct sessions_screen_write *w, struct sessions_write_target *h);
// The cursor line's size (DECDHL, DECDWL, DECSWL): a double line holds half the cells, those past
// the half lost (screen_write_linesize).
void sessions_screen_write_line_size(struct sessions_screen_write *w, struct sessions_write_target *h, uint32_t size);
// screen_write_insertcharacter.
void sessions_screen_write_insert_character(struct sessions_screen_write *w, struct sessions_write_target *h,
                                            uint32_t nx, int32_t bg);
// screen_write_deletecharacter.
void sessions_screen_write_delete_character(struct sessions_screen_write *w, struct sessions_write_target *h,
                                            uint32_t nx, int32_t bg);
// screen_write_clearcharacter.
void sessions_screen_write_clear_character(struct sessions_screen_write *w, struct sessions_write_target *h,
                                           uint32_t nx, int32_t bg);
// screen_write_insertline.
void sessions_screen_write_insert_line(struct sessions_screen_write *w, struct sessions_write_target *h, uint32_t ny,
                                       int32_t bg);
// screen_write_deleteline.
void sessions_screen_write_delete_line(struct sessions_screen_write *w, struct sessions_write_target *h, uint32_t ny,
                                       int32_t bg);
// Clears the cursor line (screen_write_clearline).
void sessions_screen_write_clear_line(struct sessions_screen_write *w, struct sessions_write_target *h, int32_t bg);
// Clears from the cursor to the end of the line (screen_write_clearendofline).
void sessions_screen_write_clear_end_of_line(struct sessions_screen_write *w, struct sessions_write_target *h,
                                             int32_t bg);
// Clears from the start of the line to the cursor (screen_write_clearstartofline).
void sessions_screen_write_clear_start_of_line(struct sessions_screen_write *w, struct sessions_write_target *h,
                                               int32_t bg);
// Moves the cursor, -1 leaving a coordinate, inside the region if origin mode asks
// (screen_write_cursormove).
void sessions_screen_write_cursor_move(struct sessions_screen_write *w, struct sessions_write_target *h, int32_t px,
                                       int32_t py, bool origin);
// Up one, scrolling the region down at its top (screen_write_reverseindex).
void sessions_screen_write_reverse_index(struct sessions_screen_write *w, struct sessions_write_target *h, int32_t bg);
// Sets the scroll region, the cursor to the top left (screen_write_scrollregion).
void sessions_screen_write_scroll_region(struct sessions_screen_write *w, struct sessions_write_target *h,
                                         uint32_t rupper, uint32_t rlower);
// A line feed, scrolling at the region's bottom (screen_write_linefeed).
void sessions_screen_write_linefeed(struct sessions_screen_write *w, struct sessions_write_target *h, bool wrapped,
                                    int32_t bg);
// Scrolls the region up (screen_write_scrollup).
void sessions_screen_write_scroll_up(struct sessions_screen_write *w, struct sessions_write_target *h, uint32_t lines,
                                     int32_t bg);
// Scrolls the region down (screen_write_scrolldown).
void sessions_screen_write_scroll_down(struct sessions_screen_write *w, struct sessions_write_target *h,
                                       uint32_t lines, int32_t bg);
// The cursor to the start of the line (screen_write_carriagereturn).
void sessions_screen_write_carriage_return(struct sessions_screen_write *w, struct sessions_write_target *h);
// Clears from the cursor to the end of the screen (screen_write_clearendofscreen).
void sessions_screen_write_clear_end_of_screen(struct sessions_screen_write *w, struct sessions_write_target *h,
                                               int32_t bg);
// Clears from the start of the screen to the cursor (screen_write_clearstartofscreen).
void sessions_screen_write_clear_start_of_screen(struct sessions_screen_write *w, struct sessions_write_target *h,
                                                 int32_t bg);
// Clears the screen, into the history if asked (screen_write_clearscreen).
void sessions_screen_write_clear_screen(struct sessions_screen_write *w, struct sessions_write_target *h, int32_t bg);
// screen_write_clearhistory.
void sessions_screen_write_clear_history(struct sessions_screen_write *w, struct sessions_write_target *h);
// Asks for a full redraw (screen_write_fullredraw).
void sessions_screen_write_full_redraw(struct sessions_screen_write *w, struct sessions_write_target *h);
// Finishes the run being collected: stores it in the grid, erasing any wide character it cuts in
// half (screen_write_collect_end).
void sessions_screen_write_collect_end(struct sessions_screen_write *w, struct sessions_write_target *h);
// Writes a character, collecting it if plain (screen_write_collect_add).
void sessions_screen_write_collect_add(struct sessions_screen_write *w, struct sessions_write_target *h,
                                       const struct sessions_grid_cell *gc);
// Writes a cell (screen_write_cell).
void sessions_screen_write_cell(struct sessions_screen_write *w, struct sessions_write_target *h,
                                const struct sessions_grid_cell *gc);
// Sets the terminal's clipboard (screen_write_setselection).
void sessions_screen_write_set_selection(struct sessions_screen_write *w, struct sessions_write_target *h, str flags,
                                         str data);
// Sends bytes to the terminal as they are (screen_write_rawstring).
void sessions_screen_write_raw_string(struct sessions_screen_write *w, struct sessions_write_target *h, str data,
                                      bool allow_invisible_panes);
// Places an image at the cursor for the program to keep (kitty graphics), taking si: cut to the
// screen, never scrolling it, and drawn now. The cursor moves just right of its last row unless
// told to stay. The program's pixels (nullptr none; pw by ph, bpp bytes each) stay with it unless
// it was cut (screen_write_placeimage).
void sessions_screen_write_place_image(struct sessions_screen_write *w, struct sessions_write_target *h,
                                       struct sessions_sixel_image si, uint32_t id, uint32_t placement, bool stay,
                                       const uint8_t *pixels, size_t npixels, uint32_t pw, uint32_t ph, uint32_t bpp);
// Keeps an image as a virtual placement, taking si, shown where the program writes placeholders
// (screen_write_placeimage_virtual).
void sessions_screen_write_place_image_virtual(struct sessions_screen_write *w, struct sessions_write_target *h,
                                               struct sessions_sixel_image si, uint32_t id, const uint8_t *pixels,
                                               size_t npixels, uint32_t pw, uint32_t ph, uint32_t bpp, uint32_t cols,
                                               uint32_t rows);
// Deletes placed images, those with an ID or all, virtual ones too (screen_write_deleteimages).
void sessions_screen_write_delete_images(struct sessions_screen_write *w, struct sessions_write_target *h, bool all,
                                         uint32_t id);
// Writes a sixel image at the cursor, taking si, scrolling to make room (screen_write_sixelimage).
void sessions_screen_write_sixel_image(struct sessions_screen_write *w, struct sessions_write_target *h,
                                       struct sessions_sixel_image si, int32_t bg);
// The alternate screen on (screen_write_alternateon).
void sessions_screen_write_alternate_on(struct sessions_screen_write *w, struct sessions_write_target *h,
                                        const struct sessions_grid_cell *gc, bool cursor);
// The alternate screen off (screen_write_alternateoff); the saved cell to gc unless nullptr.
void sessions_screen_write_alternate_off(struct sessions_screen_write *w, struct sessions_write_target *h,
                                         struct sessions_grid_cell *gc, bool cursor);

// A screen of an image's fallback, into s from a: a box of ~ in the line drawing set
// (sixel_to_screen).
void sessions_sixel_to_screen(struct allocator *a, const struct sessions_sixel_image *si, struct sessions_screen *s);

#endif
