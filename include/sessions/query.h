// What the other pieces ask about panes by number (objects.c's object half; its client half is the
// server's): processes to panes, a pane's exit and respawn. The Rust's plain lookups (a session's
// name, a tab's panes, a pane's place and folder) are the core's maps and the objects' fields here,
// read where they are needed.
#ifndef SESSIONS_QUERY_H
#define SESSIONS_QUERY_H

#include "base.h"

#include "sessions/objects.h"

struct sessions_core;
struct sessions_environment;
struct sessions_sink;

// pane_input_state: bytes queued to its program and how long writing has been blocked (ms); false
// for a pane with no terminal.
bool sessions_query_pane_input_state(const struct sessions_core *core, uint32_t pane, size_t *queued,
                                     uint64_t *blocked_ms);
// pane_of_process: the live pane whose program is the process or one of its parents (in that order,
// pane by pane, tab by tab), or whose terminal is tty (Unix; nullptr for none).
bool sessions_query_pane_of_process(const struct sessions_core *core, uint32_t pid, const uint32_t *parents,
                                    size_t nparents, const str *tty, uint32_t *pane);
// pane_exit: its program's end once known: the exit code, or (has_signal) the signal's name into
// signal (its number: no signal names on this build).
bool sessions_query_pane_exit(const struct sessions_core *core, uint32_t pane, int32_t *code, bool *has_signal,
                              struct buf *signal);
// pane_of_pid: the first pane (by number) whose program is the process; with live, only one not yet
// exited.
bool sessions_query_pane_of_pid(const struct sessions_core *core, uint32_t pid, bool live, uint32_t *pane);
// pane_respawn: the pane with these words, what runs there ended (respawn -k), started with its
// start environment, for a function's call (its sink) or none.
STATUS enum status sessions_query_pane_respawn(struct sessions_core *core, uint32_t pane, const str *argv,
                                               size_t argc, struct sessions_sink *sink, struct error *err);

#endif
