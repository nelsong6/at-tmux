// The config (cfg.c): the files -f names, read when the first window comes, before it attaches;
// their errors kept (server.h's cfg_causes) and logged as it finishes.
#ifndef SESSIONS_CFG_H
#define SESSIONS_CFG_H

#include "base.h"

#include "sessions/keys.h"

struct sessions_core;
struct sessions_sink;

// Reads the config files (start_cfg), once: each file's commands run as client's (the first window), in a run of their
// own; the config is done once every one has.
void sessions_cfg_start(struct sessions_core *core, uint32_t client);
// A step of a run that waits until the config is done (cfg_client's wait, before the first client attaches): Normal
// once it is, else Wait, the run woken as it finishes.
enum sessions_cmd_result sessions_cfg_wait(struct sessions_core *core, struct sessions_sink *sink);
// Keeps an error to show (cfg_add_cause).
void sessions_cfg_add_cause(struct sessions_core *core, str cause);
// Prints the errors to a function's output, and forgets them (cfg_print_causes).
void sessions_cfg_print_causes(struct sessions_core *core, struct sessions_sink *sink);
// The errors as the config finishes, each a line in ix.log and the message log, and forgotten. Nothing is drawn over a
// tab (cfg_show_causes drew them in a view over the active pane).
void sessions_cfg_log_causes(struct sessions_core *core);

#endif
