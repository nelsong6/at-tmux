// What an app does to draw Nelson's eye to a pane, as a call on the core through its line (calls.h): its tab's work
// status, the typed `tab set-status`'s work, with nothing queued or printed. (A sound: calls_pane.h's.)
#ifndef SESSIONS_CALLS_ATTENTION_H
#define SESSIONS_CALLS_ATTENTION_H

#include "sessions/calls.h"

// The tab of pane shows status (working, waiting, attention or done), as `tab set-status` sets it.
STATUS enum status sessions_call_tab_status(struct sessions_door_line *line, uint32_t pane, enum lang_work_status status,
                                            struct sessions_call_error *err);
#endif
