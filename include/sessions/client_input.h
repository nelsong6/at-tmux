// A client's keys (server_client_handle_key, server_client_key_callback): overlays and the prompt
// first, then the key tables, the prefix, repeat and the any key, then the pane. The Rust's
// server/input.rs; input.h is a pane's output.
#ifndef SESSIONS_CLIENT_INPUT_H
#define SESSIONS_CLIENT_INPUT_H

#include "base.h"

#include "sessions/command.h"

#include "platform/keys.h"

struct sessions_client_key;
struct sessions_core;

// A key or mouse event from a client (server_client_handle_key), taken: taken now by a message,
// an overlay or the prompt, else queued after what earlier keys queued. True when queued.
bool sessions_input_handle_key(struct sessions_core *core, uint32_t client, struct sessions_client_key *event);
// The key's queued turn (server_client_key_callback).
enum sessions_cmd_result sessions_input_key_callback(struct sessions_core *core, struct sessions_item *item,
                                                     void *data);
// KEYC_IS_MOUSE.
bool sessions_input_is_mouse_key(platform_key_code key);

#endif
