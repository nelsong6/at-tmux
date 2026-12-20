// A client's keys (server_client_handle_key, server_client_key_callback): overlays and the prompt
// first, then the key tables, the prefix, repeat and the any key, then the pane. The Rust's
// server/input.rs; input.h is a pane's output.
#ifndef SESSIONS_CLIENT_INPUT_H
#define SESSIONS_CLIENT_INPUT_H

#include "base.h"

#include "platform/keys.h"

struct sessions_client_key;
struct sessions_core;

// A key or mouse event from a client (server_client_handle_key), taken: taken by a message, an overlay or the prompt,
// else its work done now (server_client_key_callback). True when it went past those to the key tables.
bool sessions_input_handle_key(struct sessions_core *core, uint32_t client, struct sessions_client_key *event);
// KEYC_IS_MOUSE.
bool sessions_input_is_mouse_key(platform_key_code key);

#endif
