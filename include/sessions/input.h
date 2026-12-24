// Keys sent to a pane's program (input-keys.c) and a pane's parser over the core (input_pane.c).
// The parser itself is ix/vt's (vt/input.h).
#ifndef SESSIONS_INPUT_H
#define SESSIONS_INPUT_H

#include "base.h"
#include "language.h"
#include "platform/keys.h"

#include "vt/input.h"

struct sessions_core;
struct sessions_mouse;

// --- The mouse (input-keys.c) -------------------------------------------------------------------
//
// A key's bytes are vt's (vt_input_key, vt/input_keys.h); a mouse event's need the pane.

// input_key_get_mouse: a mouse event at (x, y) in the pane as the program's mouse mode encodes it,
// appended to out; false when the mode doesn't want it.
bool sessions_input_key_get_mouse(uint32_t mode, const struct sessions_mouse *m, uint32_t x, uint32_t y,
                                  struct buf *out);
// input_key_mouse: a mouse event for a pane, if it has a mouse mode and is visible and the event
// is inside it (at true, at (x, y) in the pane, cmd_mouse_at's position).
bool sessions_input_key_mouse(uint32_t mode, const struct sessions_mouse *m, bool at, uint32_t x, uint32_t y,
                              bool visible, struct buf *out);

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
// The folder a native pane's shell is in, as OSC 7 says a program's.
void sessions_input_pane_folder(struct sessions_core *core, uint32_t pane, str folder);

// A new parser for a pane (input_init).
struct vt_input_parser *sessions_input_parser_new(struct sessions_core *core, uint32_t pane);
// Frees a pane's parser (input_free).
void sessions_input_parser_free(struct allocator *a, struct vt_input_parser *parser);
// What a pane's program wrote, onto its screen (input_parse_buffer).
void sessions_input_parse(struct sessions_core *core, uint32_t pane, str data);
// SESSIONS_TIMER_PANE_INPUT fired: a string the pane's program left unended for 5 s is given up, so what
// it writes next shows; what waited 500 ms on a terminal's answer goes on without it.
void sessions_input_pane_timer(struct sessions_core *core, uint32_t pane);
// A pane's parser came with it from another build: a string open in it has its 5 s from now.
void sessions_input_pane_restored(struct sessions_core *core, uint32_t pane);
// input_reset for a pane (send-keys -R, a respawn): with clear, its screen reset too.
void sessions_input_reset_pane(struct sessions_core *core, uint32_t pane, bool clear);
// Whether any pane's parser waits on this client's terminal (c->input_requests not empty).
bool sessions_input_client_has_requests(const struct sessions_core *core, uint32_t client);
// input_cancel_requests: a client going takes its requests with it.
void sessions_input_cancel_requests(struct sessions_core *core, uint32_t client);
// input_request_reply: a client's terminal answered OSC 4 ? or OSC 52 ?; the pane whose request it
// answers gets it.
void sessions_input_pane_request_reply(struct sessions_core *core, uint32_t client,
                                       const struct vt_input_reply *reply);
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
