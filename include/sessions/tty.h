// What screen-write asks every client's terminal to do (tty.c's tty_cmd_* and struct tty_ctx):
// the command, whose screen it applies to, what it carries, and its context. The rest of the
// terminal model comes with the terminal itself.
#ifndef SESSIONS_TTY_H
#define SESSIONS_TTY_H

#include "base.h"

#include "sessions/client.h"
#include "sessions/colour.h"
#include "sessions/draw.h"
#include "sessions/grid.h"
#include "sessions/hyperlinks.h"
#include "sessions/term.h"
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

// TTY_* flags.
#define SESSIONS_TTYF_NOCURSOR 0x1
#define SESSIONS_TTYF_FREEZE 0x2
#define SESSIONS_TTYF_TIMER 0x4
#define SESSIONS_TTYF_NOBLOCK 0x8
#define SESSIONS_TTYF_STARTED 0x10
#define SESSIONS_TTYF_OPENED 0x20
#define SESSIONS_TTYF_OSC52QUERY 0x40
#define SESSIONS_TTYF_BLOCK 0x80
#define SESSIONS_TTYF_HAVEDA 0x100
#define SESSIONS_TTYF_HAVEXDA 0x200
#define SESSIONS_TTYF_SYNCING 0x400
#define SESSIONS_TTYF_HAVEDA2 0x800
#define SESSIONS_TTYF_WINSIZEQUERY 0x1000
#define SESSIONS_TTYF_WAITFG 0x2000
#define SESSIONS_TTYF_WAITBG 0x4000
#define SESSIONS_TTYF_LINESIZED 0x8000
#define SESSIONS_TTYF_INHERITED 0x10000
#define SESSIONS_TTYF_EXTKEYS 0x20000
#define SESSIONS_TTYF_CELLWAIT 0x40000
#define SESSIONS_TTYF_THEMEASKED 0x80000
// A window: cells, not escape codes (the client has a backend).
#define SESSIONS_TTYF_CELLS 0x100000
#define SESSIONS_TTYF_ALL_REQUEST_FLAGS (SESSIONS_TTYF_HAVEDA | SESSIONS_TTYF_HAVEDA2 | SESSIONS_TTYF_HAVEXDA)

// The timers a client's terminal owns, by their kind in a timer source (0x70 to 0x7f); n is the
// client: a partial sequence's wait (tty->key_timer), what the terminal was asked at start has had
// its time (start_timer), the clipboard query's wait, and output dropped while the terminal
// couldn't keep up (tty->timer).
#define SESSIONS_TIMER_TTY_KEY 0x70
#define SESSIONS_TIMER_TTY_START 0x71
#define SESSIONS_TIMER_TTY_CLIPBOARD 0x72
#define SESSIONS_TIMER_TTY_BLOCK 0x73

// How long after the last query or reply a terminal counts as answering (s), and the block
// timer's interval (us).
#define SESSIONS_TTY_QUERY_TIMEOUT 5u
#define SESSIONS_TTY_BLOCK_INTERVAL 100000u

// UINT_MAX: a position or region not known.
#define SESSIONS_TTY_UNKNOWN UINT32_MAX

struct sessions_tty_keys;

// A client's terminal (struct tty). The timers are the reactor's, by the kinds above; the input
// and output buffers are plain bytes.
struct sessions_tty {
    struct allocator *a;
    // When the requests were last sent (seconds), and the last query or reply (ms).
    int64_t last_requests;
    uint64_t last_exchange;
    // Bytes dropped while it couldn't keep up.
    size_t discarded;
    // Line size (grid line flags' SIZE bits) of each terminal row once one is used (nullptr
    // before), line_sizes_len of them.
    int32_t *line_sizes;
    size_t line_sizes_len;
    // The key tree its keys are looked up in (tty-keys.c).
    struct sessions_tty_keys *keys;
    // What was discarded for this client over its life (c->discarded).
    size_t client_discarded;
    // What was written to it over its life (c->written).
    size_t written;
    // A piece's drawing (draw.h), or none (ops nullptr): escape codes.
    struct sessions_draw_backend backend;
    // What the terminal sent, not yet read as keys or replies, and what waits to be written to it.
    struct buf input;
    struct buf output;
    // What the terminal called itself in its XTVERSION reply (c->term_type).
    struct buf term_type;
    struct sessions_term term;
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
    // The ms the key timer was started with.
    uint32_t key_delay;
    // The pen the terminal has, and the last one asked for.
    struct sessions_grid_cell cell;
    struct sessions_grid_cell last_cell;
    // The drawing area is bigger than the terminal (oox, ooy, osx, osy).
    bool oflag;
    // term holds a description.
    bool has_term;
    // The terminal's erase character, read as Backspace (0 for none).
    uint8_t verase;
    // term_type holds XTVERSION's answer, and pan_tab a panned tab.
    bool has_term_type;
    bool has_pan_tab;
};

// A closed terminal for a client (tty_init's state before tty_open), and its memory freed.
struct sessions_tty *sessions_tty_create(struct allocator *a, uint32_t client);
void sessions_tty_destroy(struct sessions_tty *tty);
// The key tree a terminal's keys are looked up in (tty-keys.c), made empty and freed.
struct sessions_tty_keys *sessions_tty_keys_create(struct allocator *a);
void sessions_tty_keys_destroy(struct allocator *a, struct sessions_tty_keys *keys);
// Back to the state sessions_tty_create gives, keeping its size and backend.
void sessions_tty_clear(struct sessions_tty *tty);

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
struct sessions_screen;
struct sessions_tty_screen_cursor sessions_tty_screen_cursor(const struct sessions_screen *s);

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
// A query went to the terminal, or a reply came from it (tty_exchanged), and whether one went
// either way in the last SESSIONS_TTY_QUERY_TIMEOUT seconds (tty_exchange_recent).
void sessions_tty_exchanged(struct sessions_tty *tty);
bool sessions_tty_exchange_recent(const struct sessions_tty *tty);
// Left and right margins are used: the terminal has DECSLRM and no row is double size.
bool sessions_tty_use_margin(const struct sessions_tty *tty);
// A row's line size, or -1 if not known (tty_get_line_size).
int32_t sessions_tty_get_line_size(const struct sessions_tty *tty, uint32_t py);
// Stops holding a new client's size out of window sizing (tty_cell_size_known).
void sessions_tty_cell_size_known(struct sessions_core *core, uint32_t client);

// The output half of tty.c (tty_out.c): codes, bytes, characters, modes, region, margins, the
// cursor, attributes and colours.
void sessions_ttyw_putcode(struct sessions_ttyw *w, enum sessions_term_code code);
void sessions_ttyw_putcode_i(struct sessions_ttyw *w, enum sessions_term_code code, int32_t a);
void sessions_ttyw_putcode_ii(struct sessions_ttyw *w, enum sessions_term_code code, int32_t a, int32_t b);
void sessions_ttyw_putcode_iii(struct sessions_ttyw *w, enum sessions_term_code code, int32_t a, int32_t b,
                               int32_t c);
void sessions_ttyw_putcode_s(struct sessions_ttyw *w, enum sessions_term_code code, str a);
void sessions_ttyw_putcode_ss(struct sessions_ttyw *w, enum sessions_term_code code, str a, str b);
bool sessions_ttyw_has(const struct sessions_ttyw *w, enum sessions_term_code code);
bool sessions_ttyw_cells(const struct sessions_ttyw *w);
void sessions_ttyw_add(struct sessions_ttyw *w, str bytes);
void sessions_ttyw_puts(struct sessions_ttyw *w, str bytes);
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
bool sessions_ttyw_fake_bce(const struct sessions_ttyw *w, const struct sessions_grid_cell *gc, uint32_t bg);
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
void sessions_ttyw_attributes(struct sessions_ttyw *w, const struct sessions_grid_cell *gc,
                              const struct sessions_grid_cell *defaults, const struct sessions_colour_palette *palette,
                              const struct sessions_hyperlinks *hl);
void sessions_ttyw_default_attributes(struct sessions_ttyw *w, const struct sessions_grid_cell *defaults,
                                      const struct sessions_colour_palette *palette, uint32_t bg,
                                      const struct sessions_hyperlinks *hl);
struct sessions_grid_cell sessions_ttyw_check_codeset(const struct sessions_ttyw *w,
                                                      const struct sessions_grid_cell *gc);
void sessions_ttyw_check_overlay_range(struct sessions_ttyw *w, uint32_t px, uint32_t py, uint32_t nx,
                                       struct sessions_visible_ranges *out);
bool sessions_ttyw_check_overlay(struct sessions_ttyw *w, uint32_t px, uint32_t py);
bool sessions_ttyw_has_overlay_check(const struct sessions_ttyw *w);
void sessions_ttyw_cell(struct sessions_ttyw *w, const struct sessions_grid_cell *gc,
                        const struct sessions_grid_cell *defaults, const struct sessions_colour_palette *palette,
                        const struct sessions_hyperlinks *hl);
void sessions_ttyw_invalidate(struct sessions_ttyw *w);
void sessions_ttyw_set_selection(struct sessions_ttyw *w, str flags, str bytes);
// The output log (tmux-out-<pid>.log) closed.
void sessions_tty_out_close_log(void);

// The screen a command draws from: one given (an overlay's), or a pane's current one (the Rust's
// Src).
struct sessions_tty_src {
    struct sessions_screen *given;
    uint32_t pane;
};
const struct sessions_screen *sessions_tty_src_get(const struct sessions_core *core, struct sessions_tty_src src);
// Where line py hides text, as screen_hidden_text answers for the source's screen.
bool sessions_tty_src_hidden_text(struct sessions_core *core, struct sessions_tty_src src, uint32_t py,
                                  uint32_t *start, uint32_t *end);
// Line py's flags, 0 for a line the grid doesn't have.
int32_t sessions_tty_src_line_flags(const struct sessions_screen *s, uint32_t py);
// Cells px to px+nx of line py drawn at atx,aty (tty_draw_line).
void sessions_ttyw_draw_line(struct sessions_ttyw *w, struct sessions_tty_src src, uint32_t px, uint32_t py,
                             uint32_t nx, uint32_t atx, uint32_t aty, const struct sessions_grid_cell *defaults,
                             const struct sessions_colour_palette *palette);
// The image placeholders on cells px to px+nx of line py, drawn at atx,aty (tty_draw_placeholders).
void sessions_ttyw_draw_placeholders(struct sessions_ttyw *w, struct sessions_tty_src src, uint32_t px, uint32_t py,
                                     uint32_t nx, uint32_t atx, uint32_t aty);
// A command drawn from a screen that is no pane's, an overlay's (tty_write with its ctx->ptr).
void sessions_tty_write_screen(struct sessions_core *core, enum sessions_tty_cmd cmd, struct sessions_tty_ctx *ctx,
                               struct sessions_screen *s, const struct sessions_colour_palette *palette);
// The theme asked (CSI ? 996 n), alone and once the other answers are in, or with force once the
// start timer has given up on them: over SSH to a Windows PC its answer was lost with the bytes after
// it in the same burst (TMUX-258).
void sessions_tty_ask_theme(struct sessions_core *core, uint32_t client, bool force);
// The client's features applied to its terminal, and what follows (tty_update_features).
void sessions_tty_update_features(struct sessions_core *core, uint32_t client);
// The bytes waiting for one client, sent (tty_write_callback).
void sessions_tty_write_out(struct sessions_core *core, uint32_t client);
// The terminal's clipboard asked, its answer kept as a paste buffer (tty_clipboard_query).
void sessions_tty_clipboard_query(struct sessions_core *core, uint32_t client);
// The key reader (tty_keys.c): the table emptied (tty_keys_free), the next key or reply read from
// the input, false when there is none whole (tty_keys_next), and its timer (tty_keys_callback).
void sessions_tty_keys_free(struct sessions_tty *tty);
bool sessions_tty_keys_next(struct sessions_core *core, uint32_t client);
void sessions_tty_keys_timer(struct sessions_core *core, uint32_t client);
// How long the rest of a reply that came in pieces is waited for (ms), and a lone Escape shortly
// after a query: on the laptop a reply's ESC came alone and the rest 24 to 33 ms later. Short, so
// the Escape key stays quick.
#define SESSIONS_TTY_REPLY_WAIT 1000u
#define SESSIONS_TTY_ESCAPE_WAIT 100u
// A reply parser's answer: not this, this (its size given), or the start of one.
enum sessions_tty_parse {
    SESSIONS_TTY_PARSE_NO,
    SESSIONS_TTY_PARSE_YES,
    SESSIONS_TTY_PARSE_PARTIAL,
};
// A key added to a key tree, or the one s reaches replaced (tty_keys_add), and the key at the node
// buf reaches with how many of its bytes that took (tty_keys_find): false for none.
void sessions_tty_keys_add(struct sessions_tty_keys *keys, str s, platform_key_code key);
bool sessions_tty_keys_find(const struct sessions_tty_keys *keys, str buf, platform_key_code *key, size_t *size);
// The next key in buf (tty_keys_next1): 0 for a key, 1 for part of one, -1 for none, with its size.
int32_t sessions_tty_keys_next1(const struct sessions_tty *tty, str name, str buf, bool expired,
                                platform_key_code *key, size_t *size);
// An extended key: `ESC [ 27 ; m ; k ~`, `ESC [ k ; m u` or `ESC [ k u` (tty_keys_extended_key);
// PLATFORM_KEYC_UNKNOWN for a kitty key with no name, read and dropped.
enum sessions_tty_parse sessions_tty_keys_extended_key(const struct sessions_tty *tty, str name, str buf,
                                                       size_t *size, platform_key_code *key);
// Whether buf starts as only a terminal's reply does, never a key: device attributes, XTVERSION, a
// colour, palette or clipboard report, an at-protocol message, or a size report once its second
// number has begun (tty_keys_reply_start).
bool sessions_tty_keys_reply_start(str buf);
// The size of what is left of a reply whose start was lost, or 0 (tty_keys_reply_tail): shortly
// after a query, digits and semicolons ended by t, c, R or n, or text ended by ST.
size_t sessions_tty_keys_reply_tail(const struct sessions_tty *tty, str buf);
// OSC 10 or 11, the terminal's foreground or background (tty_keys_colours), into fg or bg; tty's
// wait for it ends (none: a control client's pane colours). name is the client's for the log.
enum sessions_tty_parse sessions_tty_keys_colours(struct sessions_tty *tty, str name, str buf, int32_t *fg,
                                                  int32_t *bg, size_t *size);
// A command for the clients drawing its target (tty_write): each client ctx->set_client takes.
void sessions_tty_write(struct sessions_core *core, enum sessions_tty_cmd cmd, struct sessions_tty_ctx *ctx);
// Every image of a pane's screen drawn for one client (tty_draw_images).
void sessions_tty_draw_images(struct sessions_core *core, uint32_t client, uint32_t pane);

// --- The terminal's life (tty_life.c) -----------------------------------------------------------

// What was drawn written to each client's terminal, once a pass (tty_write_all).
void sessions_tty_write_all(struct sessions_core *core);
// A terminal's timer fired, by its kind (0x70 to 0x7f).
void sessions_tty_timer(struct sessions_core *core, uint8_t kind, uint32_t n);
// At -vv, every byte a terminal is sent goes to tmux-out-<pid>.log too (tty_create_log).
void sessions_tty_out_create_log(void);
// The features -T names, as a feature bit set (tty_add_features over the names).
int32_t sessions_tty_features_from_names(const struct platform_buf_list *names);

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
