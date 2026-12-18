// More of what an app asks of the core as calls (calls.h says how a call runs): a pane's hook that calls a function,
// a pane's captured lines, a sound for a pane, and a wait on a channel. Each runs its work on the core's thread through
// the app's line and returns; a wait is the app's, on a queue of its own, never the core's.
#ifndef SESSIONS_CALLS_PANE_H
#define SESSIONS_CALLS_PANE_H

#include "sessions/calls.h"
#include "sessions/key_bindings.h"

// The pane's hook (pane-died, ...) set to call fn on the core's thread as it fires, the hook's pane in its press's
// current, in place of what it ran. name is the call's for a listing, and the handler a move's new build looks it up
// by (static). Nothing else is given it.
STATUS enum status sessions_call_pane_hook(struct sessions_door_line *line, uint32_t pane, str hook,
                                           sessions_call_fn *fn, const char *name, struct sessions_call_error *err);

// Which lines of a pane a capture takes, as `pane capture` reads them: from start to end (counted from the history's
// end, negative back into it; unset: the screen's first and last), wrapped lines joined, as cells with their styles
// (the answer's rows) or text, trailing spaces kept or trimmed.
struct sessions_call_capture {
    bool has_start;
    int32_t start;
    bool has_end;
    int32_t end;
    bool join;
    bool cells;
    bool keep_spaces;
    bool trim_trailing;
};
// The pane's lines, as `pane capture` answers them, made from a into *out.
STATUS enum status sessions_call_pane_capture(struct sessions_door_line *line, uint32_t pane,
                                              const struct sessions_call_capture *how, struct allocator *a,
                                              struct lang_captured **out, struct sessions_call_error *err);

// The sound at path played for the pane's tab (has_pane false: for none), as `sound play` plays it: held back while
// muted or while the tab is looked at, and with a reason played not at all, the reason kept in the log.
STATUS enum status sessions_call_sound(struct sessions_door_line *line, bool has_pane, uint32_t pane, str path,
                                       const str *reason, struct sessions_call_error *err);

// Waits until the channel is signalled (at once if it was), until the platform_timer_ms deadline until at most. The
// app waits on a queue of its own: the core tells it as the channel is signalled, or as the core ends (its channels
// flushed). At the deadline the app stops waiting and the core forgets the wait. *signalled says which ended it.
STATUS enum status sessions_call_channel_wait(struct sessions_door_line *line, str channel, uint64_t until,
                                              bool *signalled, struct sessions_call_error *err);

#endif
