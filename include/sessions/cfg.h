// The config (cfg.c): the files -f names, read when the first client comes, before its command
// runs; their errors kept (server.h's cfg_causes) and shown once a session is attached.
#ifndef SESSIONS_CFG_H
#define SESSIONS_CFG_H

#include "base.h"

struct sessions_core;
struct sessions_item;

// Reads the config files (start_cfg). Their commands run in the global queue with no client; the
// first client's queue gets an item ahead of its command that waits for them.
void sessions_cfg_start(struct sessions_core *core);
// Loads one file (load_cfg): its requests run after item if given, else in the global queue. A
// missing file is fine when quiet. False on an error, kept as a cause.
bool sessions_cfg_load(struct sessions_core *core, str path, const uint32_t *client, const struct sessions_item *item,
                       bool quiet, bool parse_only);
// Loads commands from bytes as from a file named path (load_cfg_from_buffer).
bool sessions_cfg_load_buffer(struct sessions_core *core, str bytes, str path, const uint32_t *client,
                              const struct sessions_item *item, bool parse_only);
// Keeps an error to show (cfg_add_cause).
void sessions_cfg_add_cause(struct sessions_core *core, str cause);
// Prints the errors to a command's output, and forgets them (cfg_print_causes).
void sessions_cfg_print_causes(struct sessions_core *core, struct sessions_item *item);
// Shows the errors in a view over the attached session's active pane, once there is one
// (cfg_show_causes); session nullptr: the first client's, else the first session.
void sessions_cfg_show_causes(struct sessions_core *core, const uint32_t *session);

#endif
