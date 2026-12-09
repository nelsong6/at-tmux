// What screen-write asks every client's terminal to do (tty.c's tty_cmd_* and struct tty_ctx):
// the command, whose screen it applies to, what it carries, and its context. The rest of the
// terminal model comes with the terminal itself.
#ifndef SESSIONS_TTY_H
#define SESSIONS_TTY_H

#include "base.h"

#include "sessions/grid.h"
#include "platform/text.h"

// What screen-write asks every client's terminal to do (the tty_cmd_* functions).
enum sessions_tty_cmd : uint8_t {
    SESSIONS_TTY_ALIGNMENT_TEST,
    SESSIONS_TTY_CELL,
    SESSIONS_TTY_CELLS,
    SESSIONS_TTY_CLEAR_END_OF_LINE,
    SESSIONS_TTY_CLEAR_END_OF_SCREEN,
    SESSIONS_TTY_CLEAR_LINE,
    SESSIONS_TTY_CLEAR_SCREEN,
    SESSIONS_TTY_CLEAR_START_OF_LINE,
    SESSIONS_TTY_CLEAR_START_OF_SCREEN,
    SESSIONS_TTY_DELETE_CHARACTER,
    SESSIONS_TTY_CLEAR_CHARACTER,
    SESSIONS_TTY_DELETE_LINE,
    SESSIONS_TTY_INSERT_CHARACTER,
    SESSIONS_TTY_INSERT_LINE,
    SESSIONS_TTY_LINEFEED,
    SESSIONS_TTY_SCROLL_UP,
    SESSIONS_TTY_SCROLL_DOWN,
    SESSIONS_TTY_REVERSE_INDEX,
    SESSIONS_TTY_SET_SELECTION,
    SESSIONS_TTY_RAW_STRING,
    SESSIONS_TTY_SIXEL_IMAGE,
    SESSIONS_TTY_SYNC_START,
};

// Whose screen a command applies to (tty_ctx's s and arg): a pane's, or a client's overlay (a
// popup).
enum sessions_ctx_target_kind : uint8_t {
    SESSIONS_CTX_TARGET_NONE,
    SESSIONS_CTX_TARGET_PANE,
    SESSIONS_CTX_TARGET_OVERLAY,
};

struct sessions_ctx_target {
    enum sessions_ctx_target_kind kind;
    // The pane's id for SESSIONS_CTX_TARGET_PANE, the client's for SESSIONS_CTX_TARGET_OVERLAY.
    uint32_t id;
};

// What a command carries beside its cell (tty_ctx's ptr, ptr2 and num): the bytes of
// SESSIONS_TTY_CELLS and SESSIONS_TTY_RAW_STRING, a selection's flags and data, a sixel image.
enum sessions_ctx_data_kind : uint8_t {
    SESSIONS_CTX_DATA_NONE,
    SESSIONS_CTX_DATA_BYTES,
    SESSIONS_CTX_DATA_SELECTION,
    SESSIONS_CTX_DATA_IMAGE,
};

// The bytes are views of what the writer holds, valid for the call that is given them.
struct sessions_ctx_data {
    enum sessions_ctx_data_kind kind;
    // SESSIONS_CTX_DATA_BYTES.
    str bytes;
    // SESSIONS_CTX_DATA_SELECTION.
    str flags;
    str data;
    // SESSIONS_CTX_DATA_IMAGE: the image's serial (ImageId).
    uint32_t image;
};

struct sessions_core;
struct sessions_tty_ctx;

// For each client: draw for it (1), not for it (0), or stop and redraw instead (-1)
// (tty_ctx_set_client_cb). It fills the offsets of ctx for that client.
typedef int (*sessions_tty_set_client_fn)(struct sessions_core *core, struct sessions_tty_ctx *ctx, uint32_t client);
// Redraw what the command was for instead (tty_ctx_redraw_cb).
typedef void (*sessions_tty_redraw_fn)(struct sessions_core *core, const struct sessions_tty_ctx *ctx);

// A command's context (struct tty_ctx), built by screen-write.
struct sessions_tty_ctx {
    struct sessions_ctx_target target;
    sessions_tty_redraw_fn redraw;
    sessions_tty_set_client_fn set_client;

    struct sessions_grid_cell cell;
    bool wrapped;

    uint32_t num;
    struct sessions_ctx_data data;

    // Sent even when the pane is not visible (a passthrough with allow-passthrough "all").
    bool allow_invisible_panes;

    // Cursor and region before the screen was updated: where the command applies.
    uint32_t ocx;
    uint32_t ocy;
    uint32_t orupper;
    uint32_t orlower;

    // The target region's (usually the pane's) offset and size.
    uint32_t xoff;
    uint32_t yoff;
    uint32_t rxoff;
    uint32_t ryoff;
    uint32_t sx;
    uint32_t sy;

    // The background colour clearing uses.
    uint32_t bg;

    // The default colours, and the palette (the target's).
    struct sessions_grid_cell defaults;

    // The containing region (usually the tab) is bigger than the terminal, and its offset and
    // size.
    bool bigger;
    uint32_t wox;
    uint32_t woy;
    uint32_t wsx;
    uint32_t wsy;
};

struct sessions_core;
struct sessions_client;
struct sessions_draw_leaving;

// One of user-keys' items: its index (User<idx>) and the sequence it reads.
struct sessions_tty_user_key {
    uint32_t idx;
    str key;
};

// --- Unported (chunk 11) ------------------------------------------------------------------------

// What was drawn written to each client's terminal, once a pass (tty_write_all).
void sessions_tty_write_all(struct sessions_core *core);
// A terminal's timer fired, by its kind (0x70 to 0x7f).
void sessions_tty_timer(struct sessions_core *core, uint8_t kind, uint32_t n);
// At -vv, every byte a terminal is sent goes to tmux-out-<pid>.log too (tty_create_log).
void sessions_tty_out_create_log(void);
// The features -T names, as a feature bit set (tty_add_features over the names).
int32_t sessions_tty_features_from_names(const struct platform_buf_list *names);
// A terminal's terminfo capabilities as NAME=VALUE strings, for the server that has no terminfo
// of its own (MSG_IDENTIFY_TERMINFO); false when the terminal is unknown.
bool sessions_tty_term_capabilities(str term, struct platform_buf_list *out);

// A client's terminal reads terminal-features and terminal-overrides again (tty_update_term).
void sessions_tty_update_term(struct sessions_core *core, uint32_t client);
// A client's terminal asks for extended keys as extended-keys says (tty_update_extended_keys).
void sessions_tty_update_extended_keys(struct sessions_core *core, uint32_t client);
// A client's terminal's key table built again with user-keys (tty_keys_build).
void sessions_tty_keys_build(struct sessions_client *c, const struct sessions_tty_user_key *keys, size_t count);
// Whether a pane's styles changed since it was last drawn (tty_window_pane_styles_changed).
bool sessions_tty_window_pane_styles_changed(struct sessions_core *core, uint32_t pane);
// Every client on a tab's sessions has its view's offset worked out again
// (tty_update_window_offset).
void sessions_tty_update_window_offset(struct sessions_core *core, uint32_t tab);
// A pane's default cells, normal and active, worked out again from its options (tty_default_colours'
// window_pane's cached cells).
void sessions_tty_pane_styles(const struct sessions_core *core, uint32_t pane, struct sessions_grid_cell *normal,
                              struct sessions_grid_cell *active);
// The tab's offset in a client smaller than it (tty_window_offset): true with the offset and the
// size shown when the tab is bigger, false when it fits.
bool sessions_tty_window_offset(const struct sessions_core *core, uint32_t client, uint32_t *ox, uint32_t *oy,
                                uint32_t *sx, uint32_t *sy);
// A pane's terminal's default colours now (tty_default_colours).
void sessions_tty_default_colours_now(const struct sessions_core *core, uint32_t pane,
                                      struct sessions_grid_cell *gc);
// A command for the clients drawing its target (tty_write): each client ctx->set_client takes.
void sessions_tty_write(struct sessions_core *core, enum sessions_tty_cmd cmd, struct sessions_tty_ctx *ctx);
// A pane's terminal's default colours, its cached cells worked out again if its styles changed
// (tty_default_colours).
void sessions_tty_default_colours(struct sessions_core *core, uint32_t pane, struct sessions_grid_cell *gc);
// A client's terminal asked a palette colour (OSC 4 ?) and the clipboard (OSC 52 ?) for a pane's
// request (tty_query_palette, tty_query_clipboard).
void sessions_tty_query_palette(struct sessions_core *core, uint32_t client, int32_t index);
void sessions_tty_query_clipboard(struct sessions_core *core, uint32_t client);
// A bell to a client's terminal (tty_putcode(TTYC_BEL)).
void sessions_client_bell(struct sessions_core *core, uint32_t client);

// A client's terminal made ready to draw on (tty_init); fails when it can't be.
STATUS enum status sessions_tty_init(struct sessions_core *core, uint32_t client, struct error *err);
// Bytes from a client's terminal, into its tty input (tty_read_callback).
void sessions_tty_input(struct sessions_core *core, uint32_t client, str bytes);
// A client's terminal size asked again (tty_resize).
void sessions_tty_resize(struct sessions_core *core, uint32_t client);
// A client's terminal size set (tty_set_size).
void sessions_tty_set_size(struct sessions_core *core, uint32_t client, uint32_t sx, uint32_t sy, uint32_t xpixel,
                            uint32_t ypixel);
// What a client's terminal shows is unknown (tty_invalidate).
void sessions_tty_invalidate(struct sessions_core *core, uint32_t client);
// A client's terminal asked its cell size (CSI 14 t).
void sessions_tty_query_cell_size(struct sessions_core *core, uint32_t client);
// A client's terminal asked its colours again (tty_repeat_requests).
void sessions_tty_repeat_requests(struct sessions_core *core, uint32_t client, bool force);
// A client's terminal started (tty_start_tty).
void sessions_tty_start_tty(struct sessions_core *core, uint32_t client);
// A client's terminal closed (tty_close).
void sessions_tty_close(struct sessions_core *core, uint32_t client);
// A client's terminal sent its first queries (tty_send_requests).
void sessions_tty_send_requests(struct sessions_core *core, uint32_t client);

// What chunk 10's clients and redraw ask of a client's terminal (tty.c): it opened
// (tty_open), freed (tty_free), stopped (tty_stop_tty), cleared for a lock (tty_lock_screen), its
// view's offset worked out again (tty_update_client_offset), the bytes it has not taken
// (tty output left), its scroll region and margins off, its cursor moved, its modes set from the
// screen the cursor is on (tty_update_mode), reset (tty_reset), a synchronized update ended,
// TTY_BLOCK taken off for the reset and given back, its redraw's flags (frozen, no cursor) set
// and put back, its title and path, a clipboard answer, a window's backend told why it leaves,
// what was drawn for a window flushed to its backend, and a window's terminal made blank: 80 by
// 24, no cell size, its colours unknown (client_window_tty).
enum sessions_tty_cursor_screen : uint8_t {
    SESSIONS_TTY_CURSOR_NONE,
    SESSIONS_TTY_CURSOR_OVERLAY,
    SESSIONS_TTY_CURSOR_PANE,
    SESSIONS_TTY_CURSOR_PROMPT,
};
STATUS enum status sessions_tty_open(struct sessions_core *core, uint32_t client, struct error *err);
void sessions_tty_free(struct sessions_core *core, uint32_t client);
void sessions_tty_stop_tty(struct sessions_core *core, uint32_t client);
void sessions_tty_lock_screen(struct sessions_core *core, uint32_t client);
void sessions_tty_update_client_offset(struct sessions_core *core, uint32_t client);
size_t sessions_tty_output_left(const struct sessions_core *core, uint32_t client);
void sessions_tty_region_off(struct sessions_core *core, uint32_t client);
void sessions_tty_margin_off(struct sessions_core *core, uint32_t client);
void sessions_tty_cursor(struct sessions_core *core, uint32_t client, uint32_t cx, uint32_t cy);
void sessions_tty_update_mode(struct sessions_core *core, uint32_t client, uint32_t mode,
                              enum sessions_tty_cursor_screen screen, uint32_t pane);
void sessions_tty_reset(struct sessions_core *core, uint32_t client);
void sessions_tty_sync_end(struct sessions_core *core, uint32_t client);
bool sessions_tty_take_block(struct sessions_core *core, uint32_t client);
void sessions_tty_restore_block(struct sessions_core *core, uint32_t client, bool block);
uint32_t sessions_tty_begin_redraw(struct sessions_core *core, uint32_t client);
void sessions_tty_end_redraw(struct sessions_core *core, uint32_t client, uint32_t saved);
void sessions_tty_set_title(struct sessions_core *core, uint32_t client, str title);
void sessions_tty_set_path(struct sessions_core *core, uint32_t client, str path);
void sessions_tty_clipboard_answered(struct sessions_core *core, uint32_t client, str data);
void sessions_tty_backend_exit(struct sessions_core *core, uint32_t client,
                               const struct sessions_draw_leaving *leaving);
void sessions_tty_flush(struct sessions_core *core, uint32_t client);
void sessions_tty_window_blank(struct sessions_core *core, uint32_t client);

#endif
