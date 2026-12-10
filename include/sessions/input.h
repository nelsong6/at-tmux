// Keys sent to a pane's program (input-keys.c) and a pane's parser over the core (input_pane.c).
// The parser itself is ix/vt's (vt/input.h).
#ifndef SESSIONS_INPUT_H
#define SESSIONS_INPUT_H

#include "base.h"
#include "language.h"
#include "platform.h"

#include "vt/input.h"

struct sessions_core;
struct sessions_mouse;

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
struct vt_input_parser *sessions_input_parser_new(struct sessions_core *core, uint32_t pane);
// Frees a pane's parser (input_free).
void sessions_input_parser_free(struct allocator *a, struct vt_input_parser *parser);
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
