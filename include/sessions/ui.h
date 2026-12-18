// What the server draws over panes: the status line, menus and popups (status.c, menu.c,
// popup.c).
#ifndef SESSIONS_UI_H
#define SESSIONS_UI_H

#include "base.h"
#include "platform.h"

#include "sessions/client.h"
#include "vt/grid.h"
#include "vt/hyperlinks.h"
#include "vt/screen.h"

struct sessions_client_key;
struct sessions_core;
struct sessions_format_tree;
struct sessions_mouse;
struct sessions_style_range;
// A pane's mode: copy, view, a chooser (struct window_mode_entry).
struct sessions_mode;
// A menu: its title and entries (struct menu).
struct sessions_menu;
// What runs the world's popup programs (popup.rs's PopupProvider; resident.h).
struct sessions_popup_provider;

// What copy mode is asked for at a cell (window_copy_get_word, _line, _hyperlink).
enum sessions_copy_text : uint8_t {
    SESSIONS_COPY_TEXT_WORD,
    SESSIONS_COPY_TEXT_LINE,
    SESSIONS_COPY_TEXT_HYPERLINK,
};

// Copy mode's drag timer's kind (window_copy's drag timer).
#define SESSIONS_TIMER_COPY_DRAG 25
// A click's copy once its selection has shown (sessions_copy_copy_after): n is the pane.
#define SESSIONS_TIMER_COPY_PAUSE 27

// --- Copy and view mode (chunk 13; the rest in sessions/copy.h) --------------------------------

// Copy mode's drag timer fired for a pane (window_copy_drag_timer).
void sessions_copy_drag_timer(struct sessions_core *core, uint32_t pane);
// SESSIONS_TIMER_COPY_PAUSE fired: the click's copy (sessions_copy_copy_after).
void sessions_copy_pause_timer(struct sessions_core *core, uint32_t pane);
// Copy mode's place in its history and the history's size (window_copy_get_current_offset); false
// for a pane in no such mode.
bool sessions_copy_current_offset(const struct sessions_core *core, uint32_t pane, uint32_t *offset, uint32_t *size);

// The word, line or link at a cell of a pane in copy or view mode (window_copy_get_word, _line,
// _hyperlink), appended to out; false for none, or a pane in no such mode.
bool sessions_copy_text_at(const struct sessions_core *core, uint32_t pane, uint32_t x, uint32_t y,
                           enum sessions_copy_text what, struct buf *out);
// The word, line or link at a cell of a grid, y counting the history (format_grid_word, _line,
// _hyperlink), appended to out; false for none. A link is looked up in hl.
bool sessions_format_grid_text(const struct sessions_core *core, const struct vt_grid *gd, uint32_t x,
                               uint32_t y, enum sessions_copy_text what, const struct vt_hyperlinks *hl,
                               struct buf *out);
// A pane put in view mode (window_copy_init_view), and a line added to it (window_copy_add):
// parse reads its escape sequences.
void sessions_view_mode_enter(struct sessions_core *core, uint32_t pane);
void sessions_view_mode_add(struct sessions_core *core, uint32_t pane, bool parse, str line);

// --- Modes over a pane (struct window_mode) ------------------------------------------------------

// A key sent to a pane's mode (window_mode's key callback): the key without its flags, the mouse
// event if it is a mouse key, and the client, session and winlink it came from.
struct sessions_mode_key {
    platform_key_code key;
    const struct sessions_mouse *mouse;
    uint32_t client;
    const uint32_t *session;
    const uint32_t *winlink;
};

// What the caller does after a mode's command.
enum sessions_mode_action : uint8_t {
    // The mode stays.
    SESSIONS_MODE_STAY,
    // The mode is over: the caller resets it (window_pane_reset_mode).
    SESSIONS_MODE_LEAVE,
    // The mode takes no commands ("not in a mode").
    SESSIONS_MODE_NOT_IN_MODE,
};

// A command sent to a pane's mode (send-keys -X): its words (the command's name first), the count
// given with -N, and the client, session and mouse event it came with (each nullptr for none).
struct sessions_mode_command {
    const str *words;
    size_t nwords;
    bool has_count;
    uint32_t count;
    const uint32_t *client;
    const uint32_t *session;
    const struct sessions_mouse *mouse;
};

// A mode's functions (struct window_mode). name, key, resize, screen and free are always there;
// the rest may be nullptr for a mode without them. A mode whose key or command resets it
// (window_pane_reset_mode) is freed by that, so it touches nothing of itself after.
struct sessions_mode_ops {
    str name;
    void (*key)(struct sessions_core *core, struct sessions_mode *mode, const struct sessions_mode_key *key);
    void (*resize)(struct sessions_mode *mode, uint32_t sx, uint32_t sy);
    // What the mode draws in place of the pane's screen.
    const struct vt_screen *(*screen)(const struct sessions_mode *mode);
    // Frees the mode's data.
    void (*free)(struct sessions_mode *mode);
    // Its timer fired (the clock's second).
    void (*timer)(struct sessions_core *core, struct sessions_mode *mode);
    // The key table its keys are looked up in, or false to send them to key.
    bool (*key_table)(const struct sessions_core *core, const struct sessions_mode *mode, str *out);
    enum sessions_mode_action (*command)(struct sessions_core *core, struct sessions_mode *mode,
                                         const struct sessions_mode_command *cmd);
    // The fields it adds to a format of its pane.
    void (*formats)(const struct sessions_mode *mode, const struct sessions_core *core,
                    struct sessions_format_tree *ft);
    // Its pane's styles changed.
    void (*style_changed)(struct sessions_core *core, struct sessions_mode *mode);
    // Draws what a change it couldn't draw at once left (a resize, which has no core).
    void (*draw)(struct sessions_core *core, struct sessions_mode *mode);
};

// A pane's mode (struct window_mode_entry): its functions, its data, and the allocator the entry is
// from.
struct sessions_mode {
    const struct sessions_mode_ops *ops;
    struct allocator *a;
    void *data;
};

// A mode entry for ops and data (taken: ops->free frees it), from a.
struct sessions_mode *sessions_mode_new(struct allocator *a, const struct sessions_mode_ops *ops, void *data);

// Puts a pane in clock mode (window_clock_init); false for no such pane.
bool sessions_clock_mode_start(struct sessions_core *core, uint32_t pane);
// Whether a big digit's cell (row and column, 0 to 4) is filled, as the clock draws it
// (window_clock_table); false past 9.
bool sessions_clock_digit(uint32_t digit, uint32_t row, uint32_t col);
// The time as the clock shows it for clock-mode-style (0 and 2 twelve-hour, 2 and 3 with seconds),
// appended to out.
struct sessions_tm;
void sessions_clock_text(const struct sessions_tm *tm, int64_t style, struct buf *out);
// How the clock draws on a screen sx by sy: true with the cells to fill for the large digits
// (cells from a, ncells long; dropped with ALLOC_DROP(a, *cells, *cap)), or false with where the
// small text goes (has_small false if it doesn't fit either).
struct sessions_clock_cell {
    uint32_t x;
    uint32_t y;
};
struct sessions_clock_layout {
    bool large;
    struct sessions_clock_cell *cells;
    size_t ncells;
    size_t cap;
    bool has_small;
    uint32_t x;
    uint32_t y;
};
void sessions_clock_layout(struct allocator *a, uint32_t sx, uint32_t sy, str tim, struct sessions_clock_layout *out);
void sessions_clock_layout_drop(struct allocator *a, struct sessions_clock_layout *l);

// --- Chunk 12 -----------------------------------------------------------------------------------

// A status line's timer fired, by its kind (16 to 19).
void sessions_ui_timer(struct sessions_core *core, uint8_t kind, uint32_t n);
// The prompt history saved to its file (status_prompt_save_history).
void sessions_status_prompt_save_history(struct sessions_core *core);

// A client shows a message (c->message_string != NULL).
bool sessions_status_message_active(const struct sessions_core *core, uint32_t client);
// Its message takes keys (MESSAGE_IGNORE_KEYS).
bool sessions_status_message_ignore_keys(const struct sessions_core *core, uint32_t client);
// Its message cleared (status_message_clear).
void sessions_status_message_clear(struct sessions_core *core, uint32_t client);
// A client shows the command prompt (c->prompt_string != NULL).
bool sessions_status_prompt_active(const struct sessions_core *core, uint32_t client);
// A key to the prompt (status_prompt_key): 0 when it took it.
int sessions_status_prompt_key(struct sessions_core *core, uint32_t client, platform_key_code key);
// A key to a client's overlay (overlay_key_cb): 0 taken, 1 taken and the overlay goes, else not taken.
int sessions_overlay_key(struct sessions_core *core, uint32_t client, const struct sessions_client_key *event);
// The key table a pane's mode reads its keys in (wme->mode->key_table), appended to out; false for none.
bool sessions_pane_mode_key_table(const struct sessions_core *core, uint32_t pane, struct buf *out);

// The prompt's history read from history-file (status_prompt_load_history).
void sessions_status_prompt_load_history(struct sessions_core *core);
// Every client's status timer started again (status_timer_start_all).
void sessions_status_timer_start_all(struct sessions_core *core);
// A session's status line cache worked out again (status_update_cache).
void sessions_status_update_cache(struct sessions_core *core, uint32_t session);
// The sessions row drawn again after a session came or went (status_sessions_changed).
void sessions_status_sessions_changed(struct sessions_core *core);
// The status lines a client shows (status_line_size).
uint32_t sessions_status_line_size(const struct sessions_core *core, uint32_t client);
// The line a client's status starts at: 0 at the top, -1 for none (status_at_line).
int32_t sessions_status_at_line(const struct sessions_core *core, uint32_t client);
// A pane's mode (struct window_mode_entry): its name, a new size, and freed.
str sessions_mode_name(const struct sessions_mode *mode);
void sessions_mode_resize(struct sessions_mode *mode, uint32_t sx, uint32_t sy);
void sessions_mode_free(struct sessions_mode *mode);
// A mode's own variables added to a tree (wme->mode->formats), and the screen it shows
// (wme->screen).
void sessions_mode_formats(const struct sessions_mode *mode, const struct sessions_core *core,
                           struct sessions_format_tree *ft);
const struct vt_screen *sessions_mode_screen(const struct sessions_mode *mode);
// The status line range at a cell of a client's status lines (status_get_range); false for none.
bool sessions_status_get_range(const struct sessions_core *core, uint32_t client, uint32_t x, uint32_t y,
                               struct sessions_style_range *out);
// A message on a client's status line (status_message_set(c, -1, 1, 0, 0, text)).
void sessions_status_message_set(struct sessions_core *core, uint32_t client, str text);
// A key for a pane's mode (the mode's key function, through the seams).
void sessions_needs_mode_key(struct sessions_core *core, uint32_t pane, uint32_t client,
                             const uint32_t *session, const uint32_t *winlink, platform_key_code key,
                             const struct sessions_mouse *mouse);

// What chunk 10's clients and redraw ask of the status line, menus, modes and the screen redraw: a
// client's status line freed (status_free) and its timer started (status_timer_start); its prompt
// cleared, the line it is on, its cursor and its screen's mode (status_prompt_*); a message as
// status_message_set takes it; a pane's mode told its styles changed (mode style_changed); a
// client's screen drawn whole or one pane of it (screen_redraw_screen, screen_redraw_pane); and a
// menu centred on a client, false when it is too small (menu_centred).
void sessions_status_free(struct sessions_core *core, uint32_t client);
void sessions_status_timer_start(struct sessions_core *core, uint32_t client);
void sessions_status_prompt_clear(struct sessions_core *core, uint32_t client);
uint32_t sessions_status_prompt_line_at(const struct sessions_core *core, uint32_t client);
uint32_t sessions_status_prompt_cursor(const struct sessions_core *core, uint32_t client);
uint32_t sessions_status_prompt_mode(const struct sessions_core *core, uint32_t client);
void sessions_status_message_set_with(struct sessions_core *core, uint32_t client, int32_t delay, bool ignore_styles,
                                      bool ignore_keys, bool no_freeze, str text);
void sessions_mode_style_changed(struct sessions_core *core, uint32_t pane);
void sessions_screen_redraw_screen(struct sessions_core *core, uint32_t client);
void sessions_screen_redraw_pane(struct sessions_core *core, uint32_t client, uint32_t pane, bool scrollbar_only);
bool sessions_menu_centred(struct sessions_core *core, uint32_t client, str title,
                           const struct sessions_client_menu_line *lines, size_t count,
                           sessions_client_menu_choice *choice, void *data);

#endif
