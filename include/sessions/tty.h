// What screen-write asks every client's terminal to do (tty.c's tty_cmd_* and struct tty_ctx):
// the command, whose screen it applies to, what it carries, and its context. The rest of the
// terminal model comes with the terminal itself.
//
// A client's terminal is the window's. The model works out its cursor, scroll region, margins, pen
// and modes, and hands each operation to the window's cells backend (draw.h): nothing is written
// as escape codes, and nothing is read back from a terminal.
#ifndef SESSIONS_TTY_H
#define SESSIONS_TTY_H

#include "base.h"

#include "sessions/client.h"
#include "vt/colour.h"
#include "sessions/draw.h"
#include "vt/grid.h"
#include "vt/hyperlinks.h"
#include "platform/text.h"

#include "vt/ctx.h"
#include "vt/screen.h"


struct sessions_core;
struct sessions_client;
struct sessions_draw_leaving;

// TTY_* flags.
#define SESSIONS_TTYF_NOCURSOR 0x1
#define SESSIONS_TTYF_FREEZE 0x2
#define SESSIONS_TTYF_STARTED 0x10
#define SESSIONS_TTYF_OPENED 0x20
#define SESSIONS_TTYF_OSC52QUERY 0x40
#define SESSIONS_TTYF_BLOCK 0x80
#define SESSIONS_TTYF_SYNCING 0x400
#define SESSIONS_TTYF_LINESIZED 0x8000
#define SESSIONS_TTYF_INHERITED 0x10000

// The timers a client's terminal owns, by their kind in a timer source (0x70 to 0x7f); n is the
// client: the clipboard query's wait, and drawing dropped while the window couldn't keep up
// (tty->timer).
#define SESSIONS_TIMER_TTY_CLIPBOARD 0x72
#define SESSIONS_TIMER_TTY_BLOCK 0x73

// How long the clipboard's answer is waited for (s), and the block timer's interval (us).
#define SESSIONS_TTY_QUERY_TIMEOUT 5u
#define SESSIONS_TTY_BLOCK_INTERVAL 100000u

// UINT_MAX: a position or region not known.
#define SESSIONS_TTY_UNKNOWN UINT32_MAX

// A client's terminal (struct tty): the model the window's backend draws from. The timers are
// the reactor's, by the kinds above.
struct sessions_tty {
    struct allocator *a;
    // Cells dropped while it couldn't keep up.
    size_t discarded;
    // Line size (grid line flags' SIZE bits) of each terminal row once one is used (nullptr
    // before), line_sizes_len of them.
    int32_t *line_sizes;
    size_t line_sizes_len;
    // What was discarded for this client over its life (c->discarded).
    size_t client_discarded;
    // The window's drawing (draw.h), or none (ops nullptr) before the window gives it.
    struct sessions_draw_backend backend;
    uint32_t client;
    uint32_t sx;
    uint32_t sy;
    // Cell size in pixels.
    uint32_t xpixel;
    uint32_t ypixel;
    uint32_t cx;
    uint32_t cy;
    // SESSIONS_SCREEN_CURSOR_*.
    int32_t cstyle;
    int32_t ccolour;
    // The drawing area's offset and size when it is bigger than the terminal (oflag).
    uint32_t oox;
    uint32_t ooy;
    uint32_t osx;
    uint32_t osy;
    uint32_t mode;
    int32_t fg;
    int32_t bg;
    uint32_t rlower;
    uint32_t rupper;
    uint32_t rleft;
    uint32_t rright;
    int32_t flags;
    // The tab the client panned (has_pan_tab), and where to (c->pan_window, pan_ox, pan_oy).
    uint32_t pan_tab;
    uint32_t pan_ox;
    uint32_t pan_oy;
    // The pen the terminal has, and the last one asked for.
    struct vt_grid_cell cell;
    struct vt_grid_cell last_cell;
    // The drawing area is bigger than the terminal (oox, ooy, osx, osy).
    bool oflag;
    // pan_tab holds a panned tab.
    bool has_pan_tab;
};

// A closed terminal for a client (tty_init's state before tty_open), and its memory freed.
struct sessions_tty *sessions_tty_create(struct allocator *a, uint32_t client);
void sessions_tty_destroy(struct sessions_tty *tty);

// One client's terminal as the writer works on it (the C's struct tty *): looked up once, as
// neither moves while a command is drawn.
struct sessions_ttyw {
    struct sessions_core *core;
    struct sessions_client *c;
    struct sessions_tty *tty;
    uint32_t id;
};
// False when there is no such client.
bool sessions_ttyw_get(struct sessions_core *core, uint32_t client, struct sessions_ttyw *w);

// A screen's cursor as tty_update_cursor reads it.
struct sessions_tty_screen_cursor {
    int32_t ccolour;
    int32_t default_ccolour;
    int32_t cstyle;
    int32_t default_cstyle;
    uint32_t default_mode;
};
struct sessions_tty_screen_cursor sessions_tty_screen_cursor(const struct vt_screen *s);

// Drawing through the client's backend with the terminal model filled and read back (draw.h's
// draw_terminal_* calls): begin fills dt, end reads it back, sends the backend's frames as
// MSG_WINDOW and hands them to the taps, begins a drawing it started and takes a block it asked
// for. Begin is false when the client has no backend.
bool sessions_ttyw_draw_begin(struct sessions_ttyw *w, struct sessions_draw_terminal *dt);
void sessions_ttyw_draw_end(struct sessions_ttyw *w, struct sessions_draw_terminal *dt);
// It can't keep up: what was not sent is dropped, nothing more is drawn for usec, then it is
// drawn again whole (draw_terminal_block).
void sessions_tty_block_for(struct sessions_core *core, uint32_t client, size_t discarded, uint32_t usec);
// The terminal's timers.
void sessions_tty_timer_add(struct sessions_core *core, uint32_t client, uint8_t kind, uint64_t ms);
void sessions_tty_timer_del(struct sessions_core *core, uint32_t client, uint8_t kind);
bool sessions_tty_timer_pending(const struct sessions_core *core, uint32_t client, uint8_t kind);
// Left and right margins are used: the terminal is open and no row is double size.
bool sessions_tty_use_margin(const struct sessions_tty *tty);
// A row's line size, or -1 if not known (tty_get_line_size).
int32_t sessions_tty_get_line_size(const struct sessions_tty *tty, uint32_t py);

// The output half of tty.c (tty_out.c): codes, characters, modes, region, margins, the cursor,
// attributes and colours, each handed to the backend.
void sessions_ttyw_putcode(struct sessions_ttyw *w, enum sessions_term_code code);
void sessions_ttyw_putcode_i(struct sessions_ttyw *w, enum sessions_term_code code, int32_t a);
void sessions_ttyw_putcode_ii(struct sessions_ttyw *w, enum sessions_term_code code, int32_t a, int32_t b);
void sessions_ttyw_putcode_s(struct sessions_ttyw *w, enum sessions_term_code code, str a);
void sessions_ttyw_putcode_ss(struct sessions_ttyw *w, enum sessions_term_code code, str a, str b);
// Whether the terminal has a code: an open window's has every one but sixel's.
bool sessions_ttyw_has(const struct sessions_ttyw *w, enum sessions_term_code code);
void sessions_ttyw_putc(struct sessions_ttyw *w, uint8_t ch);
void sessions_ttyw_putn(struct sessions_ttyw *w, str bytes, uint32_t width);
void sessions_ttyw_set_title(struct sessions_ttyw *w, str title);
void sessions_ttyw_set_path(struct sessions_ttyw *w, str path);
void sessions_ttyw_force_cursor_colour(struct sessions_ttyw *w, int32_t c);
// The screen's cursor is nullptr for none.
void sessions_ttyw_update_mode(struct sessions_ttyw *w, uint32_t mode, const struct sessions_tty_screen_cursor *s);
void sessions_ttyw_emulate_repeat(struct sessions_ttyw *w, enum sessions_term_code code,
                                  enum sessions_term_code code1, uint32_t n);
void sessions_ttyw_repeat_space(struct sessions_ttyw *w, uint32_t n);
bool sessions_ttyw_fake_bce(const struct sessions_ttyw *w, const struct vt_grid_cell *gc, uint32_t bg);
void sessions_ttyw_sync_start(struct sessions_ttyw *w);
void sessions_ttyw_sync_end(struct sessions_ttyw *w);
void sessions_ttyw_set_line_size(struct sessions_ttyw *w, uint32_t py, int32_t size);
void sessions_ttyw_region_off(struct sessions_ttyw *w);
void sessions_ttyw_region(struct sessions_ttyw *w, uint32_t rupper, uint32_t rlower);
void sessions_ttyw_margin_off(struct sessions_ttyw *w);
void sessions_ttyw_margin(struct sessions_ttyw *w, uint32_t rleft, uint32_t rright);
void sessions_ttyw_cursor(struct sessions_ttyw *w, uint32_t cx, uint32_t cy);
void sessions_ttyw_reset(struct sessions_ttyw *w);
// A cell's attributes and colours after its defaults and the palette (either may be nullptr).
void sessions_ttyw_attributes(struct sessions_ttyw *w, const struct vt_grid_cell *gc,
                              const struct vt_grid_cell *defaults, const struct vt_colour_palette *palette,
                              const struct vt_hyperlinks *hl);
void sessions_ttyw_default_attributes(struct sessions_ttyw *w, const struct vt_grid_cell *defaults,
                                      const struct vt_colour_palette *palette, uint32_t bg,
                                      const struct vt_hyperlinks *hl);
void sessions_ttyw_check_overlay_range(struct sessions_ttyw *w, uint32_t px, uint32_t py, uint32_t nx,
                                       struct sessions_visible_ranges *out);
bool sessions_ttyw_check_overlay(struct sessions_ttyw *w, uint32_t px, uint32_t py);
bool sessions_ttyw_has_overlay_check(const struct sessions_ttyw *w);
void sessions_ttyw_cell(struct sessions_ttyw *w, const struct vt_grid_cell *gc,
                        const struct vt_grid_cell *defaults, const struct vt_colour_palette *palette,
                        const struct vt_hyperlinks *hl);
void sessions_ttyw_invalidate(struct sessions_ttyw *w);
void sessions_ttyw_set_selection(struct sessions_ttyw *w, str flags, str bytes);

// The screen a command draws from: one given (an overlay's), or a pane's current one (the Rust's
// Src).
struct sessions_tty_src {
    struct vt_screen *given;
    uint32_t pane;
};
const struct vt_screen *sessions_tty_src_get(const struct sessions_core *core, struct sessions_tty_src src);
// Where line py hides text, as screen_hidden_text answers for the source's screen.
bool sessions_tty_src_hidden_text(struct sessions_core *core, struct sessions_tty_src src, uint32_t py,
                                  uint32_t *start, uint32_t *end);
// Line py's flags, 0 for a line the grid doesn't have.
int32_t sessions_tty_src_line_flags(const struct vt_screen *s, uint32_t py);
// Cells px to px+nx of line py drawn at atx,aty (tty_draw_line).
void sessions_ttyw_draw_line(struct sessions_ttyw *w, struct sessions_tty_src src, uint32_t px, uint32_t py,
                             uint32_t nx, uint32_t atx, uint32_t aty, const struct vt_grid_cell *defaults,
                             const struct vt_colour_palette *palette);
// The image placeholders on cells px to px+nx of line py, drawn at atx,aty (tty_draw_placeholders).
void sessions_ttyw_draw_placeholders(struct sessions_ttyw *w, struct sessions_tty_src src, uint32_t px, uint32_t py,
                                     uint32_t nx, uint32_t atx, uint32_t aty);
// A command drawn from a screen that is no pane's, an overlay's (tty_write with its ctx->ptr).
void sessions_tty_write_screen(struct sessions_core *core, enum vt_tty_cmd cmd, struct vt_tty_ctx *ctx,
                               struct vt_screen *s, const struct vt_colour_palette *palette);
// The window's clipboard asked, its answer kept as a paste buffer (tty_clipboard_query).
void sessions_tty_clipboard_query(struct sessions_core *core, uint32_t client);
// A command for the clients drawing its target (tty_write): each client ctx->set_client takes.
void sessions_tty_write(struct sessions_core *core, enum vt_tty_cmd cmd, struct vt_tty_ctx *ctx);
// Every image of a pane's screen drawn for one client (tty_draw_images).
void sessions_tty_draw_images(struct sessions_core *core, uint32_t client, uint32_t pane);

// --- The terminal's life (tty_life.c) -----------------------------------------------------------

// A terminal's timer fired, by its kind (0x70 to 0x7f).
void sessions_tty_timer(struct sessions_core *core, uint8_t kind, uint32_t n);
// Whether a pane's styles changed since it was last drawn (tty_window_pane_styles_changed).
bool sessions_tty_window_pane_styles_changed(struct sessions_core *core, uint32_t pane);
// Every client on a tab's sessions has its view's offset worked out again
// (tty_update_window_offset).
void sessions_tty_update_window_offset(struct sessions_core *core, uint32_t tab);
// A pane's default cells, normal and active, worked out again from its options (tty_default_colours'
// window_pane's cached cells).
void sessions_tty_pane_styles(const struct sessions_core *core, uint32_t pane, struct vt_grid_cell *normal,
                              struct vt_grid_cell *active);
// The tab's offset in a client smaller than it (tty_window_offset): true with the offset and the
// size shown when the tab is bigger, false when it fits.
bool sessions_tty_window_offset(const struct sessions_core *core, uint32_t client, uint32_t *ox, uint32_t *oy,
                                uint32_t *sx, uint32_t *sy);
// A pane's terminal's default colours now (tty_default_colours).
void sessions_tty_default_colours_now(const struct sessions_core *core, uint32_t pane,
                                      struct vt_grid_cell *gc);
// A pane's terminal's default colours, its cached cells worked out again if its styles changed
// (tty_default_colours).
void sessions_tty_default_colours(struct sessions_core *core, uint32_t pane, struct vt_grid_cell *gc);
// A client's window asked the clipboard (OSC 52 ?) for a pane's request (tty_query_clipboard).
void sessions_tty_query_clipboard(struct sessions_core *core, uint32_t client);
// A bell to a client's terminal (tty_putcode(TTYC_BEL)).
void sessions_client_bell(struct sessions_core *core, uint32_t client);

// A client's terminal size set (tty_set_size).
void sessions_tty_set_size(struct sessions_core *core, uint32_t client, uint32_t sx, uint32_t sy, uint32_t xpixel,
                            uint32_t ypixel);
// What a client's terminal shows is unknown (tty_invalidate).
void sessions_tty_invalidate(struct sessions_core *core, uint32_t client);
// A client's terminal started (tty_start_tty): the window's backend begins on it.
void sessions_tty_start_tty(struct sessions_core *core, uint32_t client);
// A client's terminal closed (tty_close).
void sessions_tty_close(struct sessions_core *core, uint32_t client);

// What chunk 10's clients and redraw ask of a client's terminal (tty.c): it opened
// (tty_open), freed (tty_free), stopped (tty_stop_tty), its view's offset worked out again
// (tty_update_client_offset), its scroll region and margins off, its cursor moved, its modes set
// from the screen the cursor is on (tty_update_mode), reset (tty_reset), a synchronized update
// ended, TTY_BLOCK taken off for the reset and given back, its redraw's flags (frozen, no cursor)
// set and put back, its title and path, a clipboard answer, a window's backend told why it leaves,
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
void sessions_tty_update_client_offset(struct sessions_core *core, uint32_t client);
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
