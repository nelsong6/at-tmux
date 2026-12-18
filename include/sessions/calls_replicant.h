// What replicant's show asks of the core, as a call on its line (calls.h's way; kb
// ix-is-functions-commands-only-in-the-shell): a test world's pane, exported to a file, taken into a split here.
#ifndef SESSIONS_CALLS_REPLICANT_H
#define SESSIONS_CALLS_REPLICANT_H

#include "sessions/calls.h"

// A pane split off below pane, percent of its height, that takes the program and screen another server exported to
// file (pane split -M's work), left behind the pane split (detached); the new pane into *made. Fails as calls.h's do.
STATUS enum status sessions_call_pane_adopt(struct sessions_door_line *line, uint32_t pane, uint32_t percent, str file,
                                            uint32_t *made, struct sessions_call_error *err);

#endif
