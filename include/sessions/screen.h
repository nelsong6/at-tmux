// The screen (screen.c): a grid with a cursor, a scroll region, modes, tab stops, a selection,
// titles, images and the alternate screen.
//
// The screen reads two global options, extended-keys and variation-selector-always-wide; the
// options mirror them here when they change (sessions_screen_set_extended_keys,
// sessions_screen_set_variation_selector_always_wide), so writing a screen never reaches for
// options. The pane-scoped ones it reads (scroll-on-clear, alternate-screen, pane-hidden-text)
// come from the writer's target or are set on the screen by its pane.
#ifndef SESSIONS_SCREEN_H
#define SESSIONS_SCREEN_H

#include "base.h"

#include "sessions/grid.h"
#include "sessions/image.h"

// A screen's modes (MODE_*).
#define SESSIONS_MODE_CURSOR 0x1U
#define SESSIONS_MODE_INSERT 0x2U
#define SESSIONS_MODE_KCURSOR 0x4U
#define SESSIONS_MODE_KKEYPAD 0x8U
#define SESSIONS_MODE_WRAP 0x10U
#define SESSIONS_MODE_MOUSE_STANDARD 0x20U
#define SESSIONS_MODE_MOUSE_BUTTON 0x40U
#define SESSIONS_MODE_CURSOR_BLINKING 0x80U
#define SESSIONS_MODE_MOUSE_UTF8 0x100U
#define SESSIONS_MODE_MOUSE_SGR 0x200U
#define SESSIONS_MODE_BRACKETPASTE 0x400U
#define SESSIONS_MODE_FOCUSON 0x800U
#define SESSIONS_MODE_MOUSE_ALL 0x1000U
#define SESSIONS_MODE_ORIGIN 0x2000U
#define SESSIONS_MODE_CRLF 0x4000U
#define SESSIONS_MODE_KEYS_EXTENDED 0x8000U
#define SESSIONS_MODE_CURSOR_VERY_VISIBLE 0x10000U
#define SESSIONS_MODE_CURSOR_BLINKING_SET 0x20000U
#define SESSIONS_MODE_KEYS_EXTENDED_2 0x40000U
#define SESSIONS_MODE_THEME_UPDATES 0x80000U
#define SESSIONS_MODE_SYNC 0x100000U

#define SESSIONS_ALL_MODES 0xffffffU
#define SESSIONS_ALL_MOUSE_MODES (SESSIONS_MODE_MOUSE_STANDARD | SESSIONS_MODE_MOUSE_BUTTON | SESSIONS_MODE_MOUSE_ALL)
#define SESSIONS_MOTION_MOUSE_MODES (SESSIONS_MODE_MOUSE_BUTTON | SESSIONS_MODE_MOUSE_ALL)
#define SESSIONS_CURSOR_MODES                                                                                          \
    (SESSIONS_MODE_CURSOR | SESSIONS_MODE_CURSOR_BLINKING | SESSIONS_MODE_CURSOR_VERY_VISIBLE)
#define SESSIONS_EXTENDED_KEY_MODES (SESSIONS_MODE_KEYS_EXTENDED | SESSIONS_MODE_KEYS_EXTENDED_2)

// Cursor styles (enum screen_cursor_style).
#define SESSIONS_SCREEN_CURSOR_DEFAULT 0
#define SESSIONS_SCREEN_CURSOR_BLOCK 1
#define SESSIONS_SCREEN_CURSOR_UNDERLINE 2
#define SESSIONS_SCREEN_CURSOR_BAR 3

// Mode keys (MODEKEY_*), for the selection.
#define SESSIONS_MODEKEY_EMACS 0
#define SESSIONS_MODEKEY_VI 1

// The global extended-keys (0 off, 1 on, 2 always), mirrored by the options.
void sessions_screen_set_extended_keys(int64_t v);
int64_t sessions_screen_extended_keys(void);
// The global variation-selector-always-wide, mirrored by the options.
void sessions_screen_set_variation_selector_always_wide(bool v);
bool sessions_screen_variation_selector_always_wide(void);

// The selected area (struct screen_sel).
struct sessions_selection {
    bool hidden;
    bool rectangle;
    int32_t modekeys;
    uint32_t sx;
    uint32_t sy;
    uint32_t ex;
    uint32_t ey;
    struct sessions_grid_cell cell;
};

// A line's collected runs (screen-write.c's struct screen_write_cline), the writer's.
struct sessions_collect_line;

// A screen (struct screen). Everything it holds is from a, and sessions_screen_drop frees it.
struct sessions_screen {
    struct allocator *a;
    struct buf title;
    bool has_path;
    struct buf path;
    // The title stack, the top last.
    struct buf *titles;
    size_t ntitles;
    size_t titles_cap;

    struct sessions_grid grid;

    uint32_t cx;
    uint32_t cy;

    int32_t cstyle;
    int32_t default_cstyle;
    int32_t ccolour;
    int32_t default_ccolour;

    uint32_t rupper;
    uint32_t rlower;

    uint32_t mode;
    uint32_t default_mode;

    uint32_t saved_cx;
    uint32_t saved_cy;
    // The alternate screen's kept grid, or nullptr.
    struct sessions_grid *saved_grid;
    struct sessions_grid_cell saved_cell;
    int32_t saved_flags;

    // Tab stops, one a column (ntabs of them).
    bool *tabs;
    size_t ntabs;
    bool has_sel;
    struct sessions_selection sel;

    struct sessions_images images;

    // What a writer has collected and not yet drawn (screen-write.c's write list): nwrite_list
    // lines, or nullptr.
    struct sessions_collect_line *write_list;
    size_t nwrite_list;

    // nullptr until set.
    struct sessions_hyperlinks *hyperlinks;

    // A pane's pane-hidden-text items, set by its pane; none hides nothing.
    struct buf *hidden_text;
    size_t nhidden_text;
};

// A new screen (screen_init).
void sessions_screen_init(struct sessions_screen *s, struct allocator *a, uint32_t sx, uint32_t sy, uint32_t hlimit);
// Gives back what it holds (screen_free); its images' pictures are queued to drop.
void sessions_screen_drop(struct sessions_screen *s);

// SCREEN_IS_ALTERNATE.
bool sessions_screen_is_alternate(const struct sessions_screen *s);
// Back to a fresh screen, keeping its size and history (screen_reinit).
void sessions_screen_reinit(struct sessions_screen *s);
// Whether nothing shows: every visible cell a default space (screen_is_blank).
bool sessions_screen_is_blank(const struct sessions_screen *s);
// screen_reset_hyperlinks.
void sessions_screen_reset_hyperlinks(struct sessions_screen *s);
// Tab stops every eight columns (screen_reset_tabs).
void sessions_screen_reset_tabs(struct sessions_screen *s);
// The default cursor from cursor-colour and cursor-style as read (screen_set_default_cursor).
void sessions_screen_set_default_cursor(struct sessions_screen *s, int32_t colour, uint32_t style);
// screen_set_cursor_colour.
void sessions_screen_set_cursor_colour(struct sessions_screen *s, int32_t colour);
// Sets the title, unless it isn't valid UTF-8 (screen_set_title).
bool sessions_screen_set_title(struct sessions_screen *s, str title);
// The width of a visible line: half for a double-size one (screen_line_size_x).
uint32_t sessions_screen_line_size_x(const struct sessions_screen *s, uint32_t py);
// Sets the pane's pane-hidden-text items, replacing those it had.
void sessions_screen_set_hidden_text(struct sessions_screen *s, const str *items, size_t count);
// Whether it has pane-hidden-text to hide (screen_hides_text).
bool sessions_screen_hides_text(const struct sessions_screen *s);
// The cells of a visible line drawn as blanks: the first hidden text the line starts with after
// any spaces, start to end. The line is marked as having had hidden text, so a later change
// redraws it whole; false if none (screen_hidden_text).
bool sessions_screen_hidden_text(struct sessions_screen *s, uint32_t py, uint32_t *start, uint32_t *end);
// Sets the path, made visible (screen_set_path).
void sessions_screen_set_path(struct sessions_screen *s, str path);
// screen_push_title.
void sessions_screen_push_title(struct sessions_screen *s);
// Pops a title into place; nothing if none (screen_pop_title).
void sessions_screen_pop_title(struct sessions_screen *s);
// Resizes, keeping the cursor and reflowing if asked (screen_resize_cursor).
void sessions_screen_resize_cursor(struct sessions_screen *s, uint32_t sx, uint32_t sy, bool reflow, bool eat_empty,
                                   bool cursor);
// Resizes (screen_resize).
void sessions_screen_resize(struct sessions_screen *s, uint32_t sx, uint32_t sy, bool reflow);
// Sets the selection (screen_set_selection).
void sessions_screen_set_selection(struct sessions_screen *s, uint32_t sx, uint32_t sy, uint32_t ex, uint32_t ey,
                                   bool rectangle, int32_t modekeys, const struct sessions_grid_cell *gc);
// screen_clear_selection.
void sessions_screen_clear_selection(struct sessions_screen *s);
// screen_hide_selection.
void sessions_screen_hide_selection(struct sessions_screen *s);
// Whether a cell is selected (screen_check_selection).
bool sessions_screen_check_selection(const struct sessions_screen *s, uint32_t px, uint32_t py);
// The cell as the selection draws it, into *dst; false if nothing is selected (screen_select_cell).
bool sessions_screen_select_cell(const struct sessions_screen *s, const struct sessions_grid_cell *src,
                                 struct sessions_grid_cell *dst);
// The alternate screen on: what shows is kept and the history not added to (screen_alternate_on).
void sessions_screen_alternate_on(struct sessions_screen *s, const struct sessions_grid_cell *gc, bool cursor);
// The alternate screen off, the kept screen back (screen_alternate_off); the saved cell goes to gc
// with the cursor, if gc isn't nullptr.
void sessions_screen_alternate_off(struct sessions_screen *s, struct sessions_grid_cell *gc, bool cursor);
// Ends synchronized output when its timer expires; whether it was on, so the pane is to be redrawn
// (screen_write_sync_callback; the 1 s timer is the pane's).
bool sessions_screen_sync_expired(struct sessions_screen *s);

// Sets a cursor style and its blinking from DECSCUSR's number (screen_set_cursor_style).
void sessions_screen_set_cursor_style(uint32_t style, int32_t *cstyle, uint32_t *mode);
// Modes by name, comma separated, appended to out (screen_mode_to_string).
void sessions_screen_mode_to_string(uint32_t mode, struct buf *out);

#endif
