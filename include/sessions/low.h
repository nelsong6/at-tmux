// What a client below the server's integrity level may run (server-low.c): the registry's gate,
// installed by the server's start.
#ifndef SESSIONS_LOW_H
#define SESSIONS_LOW_H

#include "base.h"
#include "language.h"

struct sessions_core;
struct sessions_item;

// Whether a low client may set option name (its format expanded), with an index or not, to value
// (after -F); value nullptr unsets (server_low_option). option set calls this again once it has
// expanded what it will set.
STATUS enum status sessions_low_option(str name, bool has_idx, const str *value, struct error *err);
// Whether a low client may run a request (server_low_command), by what it is.
STATUS enum status sessions_low_request(const struct sessions_core *core, const struct lang_request *request,
                                        struct error *err);
// The gate on a low client's items (command_gate_set's command half): a sessions_gate.
STATUS enum status sessions_low_gate(const struct sessions_core *core, const struct sessions_item *item,
                                     struct error *err);

#endif
