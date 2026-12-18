// A wait on an app's run that its asker can end (calls.h's sessions_call_app_wait, for an app that must stop while it
// waits): the wait is made by a call on the core, which tells a queue of the app's once the run is up or has ended, or
// as the core ends; the app waits on that queue, and any of its threads may end the wait first. The core never waits.
#ifndef SESSIONS_CALLS_WAIT_H
#define SESSIONS_CALLS_WAIT_H

#include "sessions/calls.h"

struct sessions_call_app_waiting;

// Asks the core to tell once run instance is up, or with whole once it has ended, into *out (the caller's, freed with
// sessions_call_app_waiting_free). A run this world has no record of is not_found.
STATUS enum status sessions_call_app_waiting_new(struct sessions_door_line *line, uint64_t instance, bool whole,
                                                 struct sessions_call_app_waiting **out,
                                                 struct sessions_call_error *err);
// Waits until told: the run's state into out (its how initialised by the caller). Ends with sessions_call_no_core when
// the core ended first, and sessions_call_failed ("the wait was ended") once sessions_call_app_waiting_end was called.
STATUS enum status sessions_call_app_waiting_wait(struct sessions_call_app_waiting *w,
                                                  struct sessions_call_app_state *out,
                                                  struct sessions_call_error *err);
// From any thread: the wait (now or later) returns at once.
void sessions_call_app_waiting_end(struct sessions_call_app_waiting *w);
void sessions_call_app_waiting_free(struct sessions_call_app_waiting *w);

#endif
