// More of what an app asks of the core as calls (calls.h says how a call runs): a pane's hook that calls a function,
// a pane's captured lines, a sound for a pane, and a channel that tells a ready, or a wait on one. Each runs its work
// on the core's thread through the app's line and returns; a wait is the app's, on ix/retry's ready, never the core's.
#ifndef SESSIONS_CALLS_PANE_H
#define SESSIONS_CALLS_PANE_H

#include "sessions/calls.h"
#include "sessions/key_bindings.h"

#include <retry.h>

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

// A channel that tells a ready the app holds (ix/retry's) as it is signalled, so one retry_ready_wait is over any
// number of channels, each telling the same ready: no thread, queue or wait a channel. The app's wait is retry's.
struct sessions_channel_tell;

// The channel tells ready once, as it is signalled or as the core ends (its channels flushed). A channel signalled
// before is told at once, its signal taken as a wait takes it. *out is the app's, read by sessions_channel_told and
// ended by sessions_call_channel_tell_end, told or not; ready outlives it.
STATUS enum status sessions_call_channel_tell(struct sessions_door_line *line, str channel, struct retry_ready *ready,
                                              struct sessions_channel_tell **out, struct sessions_call_error *err);
// Whether the channel has told its ready (a retry_check_fn's test, from any thread); *signalled (may be nullptr)
// says whether it was signalled or the core ended.
bool sessions_channel_told(const struct sessions_channel_tell *t, bool *signalled);
// The core forgets the tell if it hasn't told (a signal after it is kept for the next wait, as with nobody waiting),
// and t is freed: whether the channel was signalled by then. After it the core never tells ready for t.
bool sessions_call_channel_tell_end(struct sessions_door_line *line, struct sessions_channel_tell *t);

// Waits until the channel is signalled (at once if it was), until the platform_timer_ms deadline until at most: the
// channel's tell, waited on with retry_ready_wait_until. The core tells it as the channel is signalled, or as the
// core ends (its channels flushed). At the deadline the app stops waiting and the core forgets the wait. *signalled
// says which ended it.
STATUS enum status sessions_call_channel_wait(struct sessions_door_line *line, str channel, uint64_t until,
                                              bool *signalled, struct sessions_call_error *err);

#endif
