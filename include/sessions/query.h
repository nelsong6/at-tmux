// What the other pieces ask about panes by number (objects.c's object half; its client half is the
// server's): processes to panes and their owners, a pane's text and shell words, its exit, its
// successor and respawn. The Rust's plain lookups (a session's name, a tab's panes, a pane's place
// and folder) are the core's maps and the objects' fields here, read where they are needed.
#ifndef SESSIONS_QUERY_H
#define SESSIONS_QUERY_H

#include "base.h"

#include "sessions/objects.h"
#include "sessions/world_shell.h"

struct sessions_core;
struct sessions_environment;
struct sessions_item;

// pane_input_state: bytes queued to its program and how long writing has been blocked (ms); false
// for a pane with no terminal.
bool sessions_query_pane_input_state(const struct sessions_core *core, uint32_t pane, size_t *queued,
                                     uint64_t *blocked_ms);
// pane_of_process: the live pane whose program is the process or one of its parents (in that order,
// pane by pane, tab by tab), or whose terminal is tty (Unix; nullptr for none).
bool sessions_query_pane_of_process(const struct sessions_core *core, uint32_t pid, const uint32_t *parents,
                                    size_t nparents, const str *tty, uint32_t *pane);
// process_owner_register: another piece that owns processes the world started.
void sessions_query_process_owner_register(struct sessions_core *core, sessions_process_owner *f);
// process_owner: whether one of the pids is a job's or another piece's; the pane it shows over plus
// one (0 for none) into *over.
bool sessions_query_process_owner(const struct sessions_core *core, const uint32_t *pids, size_t count,
                                  uint32_t *over);
// pane_exit: its program's end once known: the exit code, or (has_signal) the signal's name into
// signal (its number: no signal names on this build).
bool sessions_query_pane_exit(const struct sessions_core *core, uint32_t pane, int32_t *code, bool *has_signal,
                              struct buf *signal);
// pane_of_pid: the first pane (by number) whose program is the process; with live, only one not yet
// exited.
bool sessions_query_pane_of_pid(const struct sessions_core *core, uint32_t pid, bool live, uint32_t *pane);
// pane_shell_words: the words its shell runs its one command line with.
bool sessions_query_pane_shell_words(const struct sessions_core *core, uint32_t pane, struct allocator *a,
                                     struct sessions_words *out);
// pane_text: its screen's rows, trailing spaces off, up to its last row with anything on it, the last
// tail bytes at most, appended to out.
void sessions_query_pane_text(const struct sessions_core *core, uint32_t pane, size_t tail, struct buf *out);
// pane_succeed: a program (its words, as spawn's) started on the pane's own terminal as its program
// from then on (Windows): its pid. A respawn runs it again, and its end is the pane's. cwd nullptr or
// empty: the pane's folder.
STATUS enum status sessions_query_pane_succeed(struct sessions_core *core, uint32_t pane, const str *argv,
                                               size_t argc, const str *cwd, const struct sessions_environment *env,
                                               uint32_t *pid, struct error *err);
// pane_take_back: the pane's program is this process again (a successor that died).
void sessions_query_pane_take_back(struct sessions_core *core, uint32_t pane, uint32_t pid);
// option_tab_get, option_pane_get: an object's own option as text, appended to out; false if it has
// none of its own.
bool sessions_query_option_tab_get(const struct sessions_core *core, uint32_t tab, str name, struct buf *out);
bool sessions_query_option_pane_get(const struct sessions_core *core, uint32_t pane, str name, struct buf *out);
// pane_running: its terminal open, not exited, with a process.
bool sessions_query_pane_running(const struct sessions_core *core, uint32_t pane);
// pane_is_exited.
bool sessions_query_pane_is_exited(const struct sessions_core *core, uint32_t pane);
// pane_respawn: the pane with these words, what runs there ended (respawn -k), started with its
// start environment, for an item or none.
STATUS enum status sessions_query_pane_respawn(struct sessions_core *core, uint32_t pane, const str *argv,
                                               size_t argc, struct sessions_item *item, struct error *err);
// pane_destroy: a pane whose program has gone removed, as its end would have.
void sessions_query_pane_destroy(struct sessions_core *core, uint32_t pane);

#endif
