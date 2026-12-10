// What a pane's program writes, parsed onto its screen, and keys sent to it (input.c,
// input-keys.c).
//
// The parser is Paul Williams' DEC ANSI parser (vt100.net/emu/dec_ansi_parser) as tmux has it:
// 7-bit, with UTF-8; OSC (not APC) also ended by BEL; an APC state like OSC's; screen's
// `ESC k ... ST` naming the tab; ESC inside DCS doubled to pass any bytes through.
//
// Everything it changes or asks outside itself goes through a sessions_input_target: the screen
// being written (screen-write.c) and the pane, popup or copy mode it writes for. Its two timers (a
// string left unfinished for 5 s goes back to ground; requests to clients answered or given up
// after 500 ms, checked every 100 ms) are deadlines the loop reads with sessions_input_deadline
// and fires with sessions_input_timer.
//
// Stated differences from input.c (nothing reads them): no debug log lines but input_send_reply's;
// the input buffer limit (input-buffer-size) is read from the option when the buffer grows rather
// than pushed by options.c; a parser restored mid-UTF-8 character continues it rather than ending
// the server on its next byte.
#ifndef SESSIONS_INPUT_H
#define SESSIONS_INPUT_H

#include "base.h"
#include "language.h"
#include "platform.h"

#include "sessions/colour.h"
#include "sessions/grid.h"
#include "sessions/hyperlinks.h"
#include "sessions/screen_write.h"
#include "sessions/utf8.h"
#include "sessions/wire.h"

struct sessions_core;
struct sessions_mouse;

// input-buffer-size's default (INPUT_BUF_DEFAULT_SIZE).
#define SESSIONS_INPUT_BUF_DEFAULT_SIZE 1048576
// Most parameters a sequence may have (param_list's size).
#define SESSIONS_INPUT_MAX_PARAMS 24
// interm_buf's and param_buf's sizes: one less is kept, the last byte being C's NUL.
#define SESSIONS_INPUT_INTERM_SIZE 4
#define SESSIONS_INPUT_PARAM_SIZE 64

// How a string ended (enum input_end_type); its reply ends the same way.
enum sessions_input_end : uint8_t {
    SESSIONS_INPUT_END_ST,
    SESSIONS_INPUT_END_BEL,
};

// The parser's states (struct input_state), named as tmux names them: the move carries the name
// of the one a pane's parser is in.
enum sessions_input_state : uint8_t {
    SESSIONS_INPUT_GROUND,
    SESSIONS_INPUT_ESC_ENTER,
    SESSIONS_INPUT_ESC_INTERMEDIATE,
    SESSIONS_INPUT_CSI_ENTER,
    SESSIONS_INPUT_CSI_PARAMETER,
    SESSIONS_INPUT_CSI_INTERMEDIATE,
    SESSIONS_INPUT_CSI_IGNORE,
    SESSIONS_INPUT_DCS_ENTER,
    SESSIONS_INPUT_DCS_PARAMETER,
    SESSIONS_INPUT_DCS_INTERMEDIATE,
    SESSIONS_INPUT_DCS_HANDLER,
    SESSIONS_INPUT_DCS_ESCAPE,
    SESSIONS_INPUT_DCS_IGNORE,
    SESSIONS_INPUT_OSC_STRING,
    SESSIONS_INPUT_APC_STRING,
    SESSIONS_INPUT_RENAME_STRING,
    SESSIONS_INPUT_CONSUME_ST,
};
#define SESSIONS_INPUT_NSTATES 17

// A state's name ("ground", "csi_parameter"), and the state a name is; false for none.
str sessions_input_state_name(enum sessions_input_state state);
bool sessions_input_state_from_name(str name, enum sessions_input_state *out);

// The cell being written and the character sets (struct input_cell).
struct sessions_input_cell {
    struct sessions_grid_cell cell;
    // SO/SI: 1 when G1 is in use.
    uint32_t set;
    // 1 when G0 (G1) is the line-drawing set.
    uint32_t g0set;
    uint32_t g1set;
};

// A CSI or DCS parameter (struct input_param): a string is the bytes of the parameter text from
// start, len of them.
enum sessions_input_param_kind : uint8_t {
    SESSIONS_INPUT_PARAM_MISSING,
    SESSIONS_INPUT_PARAM_NUMBER,
    SESSIONS_INPUT_PARAM_STRING,
};

struct sessions_input_param {
    enum sessions_input_param_kind kind;
    int32_t number;
    uint8_t start;
    uint8_t len;
};

// enum input_request_type.
enum sessions_input_request_kind : uint8_t {
    SESSIONS_INPUT_REQUEST_PALETTE,
    SESSIONS_INPUT_REQUEST_CLIPBOARD,
    // A reply held behind an earlier request.
    SESSIONS_INPUT_REQUEST_QUEUE,
};

// A question sent on to a client's terminal, or a reply queued behind one (struct
// input_request). A client's list of the requests it was sent (c->input_requests) is not kept on
// the client: every request carries the client it went to and a number from one counter, so a
// client's requests in the order they were made are the panes' requests for it sorted by that
// number.
struct sessions_input_request {
    uint64_t seq;
    // get_timer() when made.
    uint64_t t;
    // A queued reply's bytes.
    struct buf data;
    uint32_t client;
    // The palette index asked, or for the clipboard how the query ended.
    int32_t idx;
    enum sessions_input_request_kind kind;
    enum sessions_input_end end;
    bool has_client;
};

// What a client's terminal answered (input_request_palette_data, input_request_clipboard_data):
// a palette entry, or the clipboard's bytes (a view, valid for the call).
struct sessions_input_reply {
    enum sessions_input_request_kind kind;
    int32_t idx;
    int32_t colour;
    str data;
};

// A pane's parser (struct input_ctx): what it has read of a sequence, the cell it writes with, what
// DECSC saved, and its requests to clients.
struct sessions_input_parser {
    struct allocator *a;
    struct sessions_input_cell cell;
    struct sessions_input_cell old_cell;
    uint32_t old_cx;
    uint32_t old_cy;
    uint32_t old_mode;

    uint8_t interm[SESSIONS_INPUT_INTERM_SIZE];
    size_t ninterm;
    uint8_t param[SESSIONS_INPUT_PARAM_SIZE];
    size_t nparam;
    struct buf input;
    // The string buffer's size as input.c grows it (input_space), which decides when a string is
    // too long and is discarded.
    size_t input_space;
    enum sessions_input_end input_end;

    struct sessions_input_param params[SESSIONS_INPUT_MAX_PARAMS];
    size_t nparams;

    struct sessions_utf8_data utf8data;
    bool utf8started;

    uint8_t ch;
    struct sessions_utf8_data last;

    enum sessions_input_state state;
    uint32_t flags;

    // Oldest first.
    struct sessions_input_request *requests;
    size_t nrequests;
    size_t requests_cap;
    bool has_request_deadline;
    uint64_t request_deadline;

    // Everything read since the parser was last in ground (capture-pane -P).
    struct buf since_ground;
    bool has_ground_deadline;
    uint64_t ground_deadline;
};

// --- What the parser writes to and asks ---------------------------------------------------------
//
// input.c's calls outside itself: the screen being written, named as screen-write.c's functions,
// and the pane or popup it writes for (its options, palette, program, clients). A pane's target is
// built from the core for one pane (sessions_input_parse); a popup's and copy mode's are theirs,
// and say is_pane false, as input.c's `wp == NULL`. Each op is given its half's pointer.

struct sessions_input_screen_ops {
    // --- Writing the screen (screen-write.c) ---
    void (*collect_add)(void *screen, const struct sessions_grid_cell *gc);
    void (*collect_end)(void *screen);
    void (*backspace)(void *screen);
    void (*linefeed)(void *screen, bool wrapped, int32_t bg);
    void (*carriage_return)(void *screen);
    void (*reverse_index)(void *screen, int32_t bg);
    void (*mode_set)(void *screen, uint32_t mode);
    void (*mode_clear)(void *screen, uint32_t mode);
    // screen_write_cursormove: -1 leaves that coordinate.
    void (*cursor_move)(void *screen, int32_t x, int32_t y, bool origin);
    void (*cursor_left)(void *screen, uint32_t n);
    void (*cursor_right)(void *screen, uint32_t n);
    void (*cursor_up)(void *screen, uint32_t n);
    void (*cursor_down)(void *screen, uint32_t n);
    void (*reset)(void *screen);
    void (*full_redraw)(void *screen);
    void (*alignment_test)(void *screen);
    // screen_write_linesize: 0 or a GRID_LINE_DOUBLE_* flag.
    void (*line_size)(void *screen, uint32_t size);
    void (*clear_character)(void *screen, uint32_t n, int32_t bg);
    void (*delete_character)(void *screen, uint32_t n, int32_t bg);
    void (*insert_character)(void *screen, uint32_t n, int32_t bg);
    void (*delete_line)(void *screen, uint32_t n, int32_t bg);
    void (*insert_line)(void *screen, uint32_t n, int32_t bg);
    void (*scroll_region)(void *screen, uint32_t upper, uint32_t lower);
    void (*scroll_up)(void *screen, uint32_t n, int32_t bg);
    void (*scroll_down)(void *screen, uint32_t n, int32_t bg);
    void (*clear_end_of_screen)(void *screen, int32_t bg);
    void (*clear_start_of_screen)(void *screen, int32_t bg);
    void (*clear_screen)(void *screen, int32_t bg);
    void (*clear_history)(void *screen);
    void (*clear_end_of_line)(void *screen, int32_t bg);
    void (*clear_start_of_line)(void *screen, int32_t bg);
    void (*clear_line)(void *screen, int32_t bg);
    void (*alternate_on)(void *screen, const struct sessions_grid_cell *gc, bool cursor);
    // screen_write_alternateoff: with the cursor, the cell saved with it comes back into the
    // parser's cell (screen_alternate_off's memcpy into gc).
    void (*alternate_off)(void *screen, struct sessions_grid_cell *gc, bool cursor);
    // screen_write_start_sync / stop_sync: the pane's synchronized output (mode 2026).
    void (*start_sync)(void *screen);
    void (*stop_sync)(void *screen);
    // screen_write_rawstring: passthrough to the terminals (DCS tmux;).
    void (*raw_string)(void *screen, str data, bool allow_invisible_panes);

    // --- Reading the screen (struct screen, grid.c, screen.c) ---
    uint32_t (*cx)(void *screen);
    uint32_t (*cy)(void *screen);
    // Sets the cursor's column directly, as input.c does for tabs (s->cx = ...).
    void (*set_cx)(void *screen, uint32_t x);
    uint32_t (*size_x)(void *screen);
    uint32_t (*size_y)(void *screen);
    uint32_t (*mode)(void *screen);
    bool (*tab_is_set)(void *screen, uint32_t x);
    void (*tab_set)(void *screen, uint32_t x);
    void (*tab_clear)(void *screen, uint32_t x);
    // bit_nclear(s->tabs, 0, size_x - 1).
    void (*tab_clear_all)(void *screen);
    // s->cstyle, a SCREEN_CURSOR_* value.
    int32_t (*cursor_style)(void *screen);
    // screen_set_cursor_style(n, &s->cstyle, &s->mode).
    void (*set_cursor_style)(void *screen, int32_t n);
    uint32_t (*hsize)(void *screen);
    // grid_get_cell on the screen's grid (line counts history).
    void (*cell_at)(void *screen, uint32_t x, uint32_t line, struct sessions_grid_cell *gc);
    // Adds GRID_LINE_* flags to a line of the grid (line counts history; in range).
    void (*line_flags_add)(void *screen, uint32_t line, int32_t flags);
    void (*push_title)(void *screen);
    void (*pop_title)(void *screen);
    // screen_set_title: false (and nothing set) for text that isn't valid UTF-8.
    bool (*set_title)(void *screen, str title);
    // The screen's path, false for none.
    bool (*path)(void *screen, str *out);
    void (*set_path)(void *screen, str path);
    // s->ccolour, s->default_ccolour, screen_set_cursor_colour.
    int32_t (*cursor_colour)(void *screen);
    int32_t (*default_cursor_colour)(void *screen);
    void (*set_cursor_colour)(void *screen, int32_t colour);
    // hyperlinks_put on the screen's hyperlinks; id nullptr for none.
    uint32_t (*hyperlink)(void *screen, str uri, const str *id);
};

struct sessions_input_target_ops {
    // sixel_parse then screen_write_sixelimage, at the pane's tab's cell size.
    void (*sixel)(void *self, str data, uint32_t p2, int32_t bg);
    // image_kitty: an APC G command; its reply appended to reply, if it makes one.
    bool (*kitty)(void *self, str data, struct buf *reply);
    // OSC 52 setting the selection: a pane's screen_write_setselection and its pane-set-clipboard
    // notification, or a popup's client's tty_set_selection. False when there is nobody to set
    // it on (a popup with no client): then nothing is pasted either.
    bool (*set_selection)(void *self, str flags, str data);

    // input.c's `wp != NULL`: a pane, not a popup or copy mode's backing screen.
    bool (*is_pane)(void *self);
    // options_get_number(wp->options, name), the pane's options with inheritance; asked only of
    // a pane.
    int64_t (*pane_option)(void *self, str name);
    // options_get_number(global_options, name).
    int64_t (*global_option)(void *self, str name);
    // Writes a reply to the program (ictx->event); nothing where there is none.
    void (*reply)(void *self, str bytes);
    // alerts_queue(wp->window, WINDOW_BELL).
    void (*bell)(void *self);
    // The pane's title changed: notify pane-title-changed, redraw borders and status.
    void (*title_changed)(void *self);
    // OSC 7 set the screen's path: the session set saves it if it changed, and a pane's borders
    // and status are redrawn.
    void (*path_changed)(void *self, bool changed);
    // A program named its tab with ESC k (input_exit_rename's tab part): nullptr returns the tab
    // to automatic-rename, a name names it and turns that off.
    void (*rename_tab)(void *self, const str *name);
    // ictx->palette != NULL.
    bool (*has_palette)(void *self);
    int32_t (*palette_get)(void *self, int32_t n);
    bool (*palette_set)(void *self, int32_t n, int32_t colour);
    void (*palette_clear)(void *self);
    void (*palette_set_fg)(void *self, int32_t colour);
    void (*palette_set_bg)(void *self, int32_t colour);
    // Sets or clears the pane's PANE_* flags (STYLECHANGED, THEMECHANGED, REDRAW).
    void (*pane_flags_set)(void *self, uint32_t flags);
    void (*pane_flags_clear)(void *self, uint32_t flags);
    // window_pane_get_theme.
    enum sessions_theme (*theme)(void *self);
    void (*set_last_theme)(void *self, enum sessions_theme theme);
    // The pane's tab's cell size in pixels (w->xpixel, w->ypixel).
    void (*pixel_size)(void *self, uint32_t *x, uint32_t *y);
    // window_pane_get_fg_control_client, tty_default_colours' fg, window_pane_get_fg,
    // window_pane_get_bg: the colours OSC 10 and 11 answer.
    int32_t (*fg_control_client)(void *self);
    int32_t (*default_fg)(void *self);
    int32_t (*pane_fg)(void *self);
    int32_t (*pane_bg)(void *self);
    // paste_add(NULL, ...) and paste_get_top(NULL): the top buffer's bytes, appended to out;
    // false for none.
    void (*paste_add)(void *self, str data);
    bool (*paste_top)(void *self, struct buf *out);
    // An APC raised as EVENT_PANE_MESSAGE (the at-protocol in band): true if a listener took it.
    bool (*pane_message)(void *self, str data);
    // getversion(): the world's version, answered to XTVERSION.
    str (*version)(void *self);

    // --- Asking the pane's clients (input_add_request) ---
    // The client to ask: of the attached clients whose session has the pane's tab and whose
    // terminal has started, the most recently active; false for none.
    bool (*request_client)(void *self, uint32_t *client);
    // A window client's palette, said when it attached (backend->palette): false to ask.
    bool (*client_palette)(void *self, uint32_t client, int32_t index, int32_t *colour);
    // Writes OSC 4 ? (or OSC 52 ?) to the client's terminal and marks it exchanged.
    void (*client_query_palette)(void *self, uint32_t client, int32_t index);
    void (*client_query_clipboard)(void *self, uint32_t client);

    // get_timer(): the loop's clock, in milliseconds.
    uint64_t (*now_ms)(void *self);
};

// The screen half and the rest, each with its own pointer.
struct sessions_input_target {
    const struct sessions_input_screen_ops *screen_ops;
    void *screen;
    const struct sessions_input_target_ops *ops;
    void *self;
};

// --- The parser ---------------------------------------------------------------------------------

// input_init: a parser in ground with the default cell, allocating from a; and freed.
void sessions_input_parser_init(struct sessions_input_parser *p, struct allocator *a);
void sessions_input_parser_drop(struct sessions_input_parser *p);
// Parses bytes through a target (input_parse, and input_parse_screen for popups and copy mode).
void sessions_input_parse_into(struct sessions_input_parser *p, const struct sessions_input_target *t, str buf);
// input_reset: the default cell, ground, and with clear the pane's screen reset (send-keys -R).
void sessions_input_reset(struct sessions_input_parser *p, const struct sessions_input_target *t, bool clear);
// input_free's part beyond freeing: the pane's synchronized output ends.
void sessions_input_end_sync(struct sessions_input_parser *p, const struct sessions_input_target *t);
// Whether bytes are a synchronized update's end alone (mode 2026 reset, ESC [ ? 2026 l), which draws
// nothing: roles' residents leave a menu's frame of only this undrawn.
bool sessions_input_is_sync_end(str bytes);
// input_pending: what was read since the parser was last in ground.
str sessions_input_pending(const struct sessions_input_parser *p);
// The state the parser is in.
enum sessions_input_state sessions_input_state(const struct sessions_input_parser *p);
// When the loop must call sessions_input_timer next, in get_timer milliseconds; false for never.
bool sessions_input_deadline(const struct sessions_input_parser *p, uint64_t *out);
// Runs whichever timer is due: a string waiting 5 s for its end goes back to ground
// (input_ground_timer_callback); requests older than 500 ms are given up, a queued reply sent
// (input_request_timer_callback).
void sessions_input_timer(struct sessions_input_parser *p, const struct sessions_input_target *t);

// Whether the parser has requests sent to a client.
bool sessions_input_has_client_requests(const struct sessions_input_parser *p, uint32_t client);
// input_request_reply's first half: a client's terminal answered. Its requests across the n
// parsers are walked in the order they were made, those of another kind (or another palette
// index) given up, to the one this answers: false for none, else which parser (an index into
// parsers) and request to answer with sessions_input_answer, called with that pane's target.
bool sessions_input_request_reply(struct sessions_input_parser *const *parsers, size_t n, uint32_t client,
                                  const struct sessions_input_reply *reply, size_t *index, uint64_t *seq);
// The second half of input_request_reply, on the parser whose request was answered: the queued
// replies before it are sent, then its answer, then those queued behind it up to the next request
// still waiting.
void sessions_input_answer(struct sessions_input_parser *p, const struct sessions_input_target *t, uint64_t found,
                           const struct sessions_input_reply *reply);
// input_cancel_requests: a client going takes its requests with it.
void sessions_input_request_cancel(struct sessions_input_parser *const *parsers, size_t n, uint32_t client);

// input_upgrade_save: the parser as one object, hl the pane's base screen's hyperlinks (nullptr
// none). The bytes are the C build's, field for field.
void sessions_input_handover_save(const struct sessions_input_parser *p, struct buf *w,
                                  const struct sessions_hyperlinks *hl);
// input_upgrade_restore: a parser saved by sessions_input_handover_save. An unknown state name is
// ground; a field too long for its buffer marks the reader in error, as upr_* do.
void sessions_input_handover_restore(struct sessions_input_parser *p, struct sessions_wire_reader *r,
                                     struct sessions_hyperlinks *hl);

// --- Keys (input-keys.c) ------------------------------------------------------------------------

// What encoding a key asks of the rest of the world.
struct sessions_input_key_env {
    // options_get_number(global_options, name): backspace, extended-keys-format.
    int64_t (*global_option)(void *self, str name);
    // utf8_to_data: the bytes of a Unicode key (a packed utf8_char), appended to out.
    void (*unicode_bytes)(void *self, uint32_t uc, struct buf *out);
    void *self;
};

// input_key: the bytes a key sends to a program whose screen has mode, appended to out; failed
// when it has no way to send it. Bytes may be written before a failure (Meta's Escape, as input.c
// wrote them).
STATUS enum status sessions_input_key(uint32_t mode, const struct sessions_input_key_env *env, struct buf *out,
                                      platform_key_code key);
// input_key_get_mouse: a mouse event at (x, y) in the pane as the program's mouse mode encodes it,
// appended to out; false when the mode doesn't want it.
bool sessions_input_key_get_mouse(uint32_t mode, const struct sessions_mouse *m, uint32_t x, uint32_t y,
                                  struct buf *out);
// input_key_mouse: a mouse event for a pane, if it has a mouse mode and is visible and the event
// is inside it (at true, at (x, y) in the pane, cmd_mouse_at's position).
bool sessions_input_key_mouse(uint32_t mode, const struct sessions_mouse *m, bool at, uint32_t x, uint32_t y,
                              bool visible, struct buf *out);

// --- Base64 as OSC 52 carries the clipboard -----------------------------------------------------

// b64_ntop: padded base64, appended to out.
void sessions_base64_encode(str src, struct buf *out);
// b64_pton into a buffer of size bytes, appended to out: false (out as it was) for a character
// outside base64, padding in the wrong place, bits left over, or more than fits.
bool sessions_base64_decode(str src, size_t size, struct buf *out);

// --- The screen half through the writer ---------------------------------------------------------

// A screen half written through the writer (screen-write.c): every write a sessions_screen_write
// call with h, every read from h's screen. A pane's target, a popup's and copy mode's use it.
struct sessions_input_writer {
    struct sessions_screen_write sw;
    struct sessions_write_target h;
};
extern const struct sessions_input_screen_ops sessions_input_writer_ops;

// --- A pane's parser over the core --------------------------------------------------------------
//
// The parser lives in the pane (wp->input); while it runs it is taken out, so a pane gone
// meanwhile frees it.

// screen_write_setselection in a write of its own on a pane's current screen (wp->screen: its base,
// or a mode's): the clipboards of the terminals showing it get data.
void sessions_input_pane_set_clipboard(struct sessions_core *core, uint32_t pane, str flags, str data);
// A native pane's program's Draw (native.h) onto its base screen, as its output would be parsed
// there: the terminals see it when nothing is over the pane.
void sessions_input_pane_draw(struct sessions_core *core, uint32_t pane, const struct lang_draw *draw);
// A native pane's program's title for its pane, as OSC 2 sets it.
// Takes a native pane's picture off its screen (ImageDrop, native.h).
void sessions_input_pane_drop_image(struct sessions_core *core, uint32_t pane, uint32_t id);
void sessions_input_pane_title(struct sessions_core *core, uint32_t pane, str title);

// A new parser for a pane (input_init).
struct sessions_input_parser *sessions_input_parser_new(struct sessions_core *core, uint32_t pane);
// Frees a pane's parser (input_free).
void sessions_input_parser_free(struct allocator *a, struct sessions_input_parser *parser);
// What a pane's program wrote, onto its screen (input_parse_buffer).
void sessions_input_parse(struct sessions_core *core, uint32_t pane, str data);
// input_reset for a pane (send-keys -R, a respawn): with clear, its screen reset too.
void sessions_input_reset_pane(struct sessions_core *core, uint32_t pane, bool clear);
// The pane's parser's timers, when its deadline has come.
void sessions_input_timer_pane(struct sessions_core *core, uint32_t pane);
// Whether any pane's parser waits on this client's terminal (c->input_requests not empty).
bool sessions_input_client_has_requests(const struct sessions_core *core, uint32_t client);
// input_cancel_requests: a client going takes its requests with it.
void sessions_input_cancel_requests(struct sessions_core *core, uint32_t client);
// input_request_reply: a client's terminal answered OSC 4 ? or OSC 52 ?; the pane whose request it
// answers gets it.
void sessions_input_pane_request_reply(struct sessions_core *core, uint32_t client,
                                       const struct sessions_input_reply *reply);
// A key (or mouse event) for a pane's program (input_key_pane), encoded for the screen it shows (a
// mode's or its own); failed when it has no way to send it. A mouse key reaches it only if the
// event was over it.
STATUS enum status sessions_input_key_pane(struct sessions_core *core, uint32_t pane, platform_key_code key,
                                           const struct sessions_mouse *mouse);
// Text put at the bottom of a pane's screen, as its program's output would be (a respawn's cause;
// screen_write_puts at the bottom row).
void sessions_input_pane_puts_bottom(struct sessions_core *core, uint32_t pane, str text);
// A dead pane's message below the last row its program wrote, then a second line if any, as
// remain-on-exit draws it (server_destroy_pane's dead message).
void sessions_input_pane_draw_dead(struct sessions_core *core, uint32_t pane, str text, const str *then);

#endif
