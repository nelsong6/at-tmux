// The config (cfg.c): the files -f names, read as the server starts, before anything comes to it;
// their errors kept (server.h's cfg_causes) and logged.
#ifndef SESSIONS_CFG_H
#define SESSIONS_CFG_H

#include "base.h"

#include "sessions/keys.h"

struct sessions_core;
struct sessions_sink;

// Reads the config files (start_cfg), once, as the server starts: each file's commands run in a run of their own, for no
// client. Nothing waits on it: a line that waits holds the rest of its own file alone, and a file that can't be read is
// said why (sessions_cfg_log_causes) with ix up all the same.
void sessions_cfg_start(struct sessions_core *core);
// Keeps an error to show (cfg_add_cause).
void sessions_cfg_add_cause(struct sessions_core *core, str cause);
// Prints the errors to a function's output, and forgets them (cfg_print_causes).
void sessions_cfg_print_causes(struct sessions_core *core, struct sessions_sink *sink);
// The errors, each a line in ix.log and the message log, and forgotten. Nothing is drawn over a
// tab (cfg_show_causes drew them in a view over the active pane).
void sessions_cfg_log_causes(struct sessions_core *core);

#endif
