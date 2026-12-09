// What a pane's program writes, parsed onto its screen, and keys sent to it (input.c,
// input-keys.c).
//
// Chunk 8 ports this area; chunk 4 declared what the panes use. Its functions here are stubs in
// src/unported.c until then.
#ifndef SESSIONS_INPUT_H
#define SESSIONS_INPUT_H

#include "base.h"
#include "platform.h"

struct sessions_core;
struct sessions_mouse;
// A pane's parser (struct input_ctx).
struct sessions_input_parser;

// --- Unported (chunk 8) -------------------------------------------------------------------------

// Frees a pane's parser (input_free).
void sessions_input_parser_free(struct allocator *a, struct sessions_input_parser *parser);
// What a pane's program wrote, onto its screen (input_parse_pane).
void sessions_input_parse(struct sessions_core *core, uint32_t pane, str data);
// A key (or mouse event) for a pane's program (input_key_pane); failed when it has no way to send it.
STATUS enum status sessions_input_key_pane(struct sessions_core *core, uint32_t pane, platform_key_code key,
                                           const struct sessions_mouse *mouse);
// A new parser for a pane (input_init).
struct sessions_input_parser *sessions_input_parser_new(struct sessions_core *core, uint32_t pane);
// Text put at the bottom of a pane's screen, as its program's output would be (a respawn's cause;
// screen_write_puts at the bottom row).
void sessions_input_pane_puts_bottom(struct sessions_core *core, uint32_t pane, str text);

#endif
