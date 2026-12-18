// What window-shot asks of the core, as calls on its line (calls.h's way; kb ix-is-functions-commands-only-in-the-shell):
// a hidden session grouped with a tab's, that session's tab chosen, and its clients detached.
#ifndef SESSIONS_CALLS_WINDOW_H
#define SESSIONS_CALLS_WINDOW_H

#include "sessions/calls.h"

// A new session named name, detached, in the group of session group (session new -d -H -t's work); hidden: no list
// shows it. Its id into *session.
STATUS enum status sessions_call_session_grouped(struct sessions_door_line *line, str name, uint32_t group, bool hidden,
                                                 uint32_t *session, struct sessions_call_error *err);
// The tab at index becomes the current one of the session named session (tab select's work).
STATUS enum status sessions_call_tab_select(struct sessions_door_line *line, str session, uint32_t index,
                                            struct sessions_call_error *err);
// Every client showing the session named session detaches (client detach -s's work); none is no failure.
STATUS enum status sessions_call_detach_session(struct sessions_door_line *line, str session,
                                                struct sessions_call_error *err);

#endif
