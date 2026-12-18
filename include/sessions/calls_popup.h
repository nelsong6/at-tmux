// A popup closed by an app's call (calls.h; kb ix-is-functions-commands-only-in-the-shell): `popup open -C`'s work,
// with no request, nothing queued behind commands and nothing printed.
#ifndef SESSIONS_CALLS_POPUP_H
#define SESSIONS_CALLS_POPUP_H

#include "sessions/calls.h"

// What client (by its name, "" for the best one) has drawn over its tab closes. A client that isn't there is
// not_found.
STATUS enum status sessions_call_popup_close(struct sessions_door_line *line, str client,
                                             struct sessions_call_error *err);

#endif
