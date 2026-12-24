// The core's door (ix.md §9, ORD-565): in the one process, each app's World posts its requests
// through it as records, and the loop hands them to the registry's envelope handler (requests').
// The core never waits on an app: posting puts an envelope on the core's inbox and wakes the loop.
#ifndef SESSIONS_DOOR_H
#define SESSIONS_DOOR_H

#include "language.h"

struct sessions_core;

// The door each app's World in process is made on (lang_world_in_process), made the first time it
// is asked for; the core's until sessions_core_drop closes it.
struct lang_door *sessions_door(struct sessions_core *core);
// Hands each envelope that came since the last pass to the registry's envelope handler, in the
// order they came, and a channel's to its kind's handler (sessions_registry_channel); with none
// registered, each is freed unanswered, and a channel opened is ended. The server's loop calls it
// every pass.
void sessions_door_run(struct sessions_core *core);
// The records of the channels of kind that wait, handed to its handler, and nothing else that waits run, which is
// lost: a process's last act, its successor holding all.
void sessions_door_run_records(struct sessions_core *core, enum lang_channel_kind kind);
// A line to the loop that any thread may hold (ORD-658): an app's thread posts a call through it,
// to run on the loop at a later pass, as an envelope would. It is counted apart from the core, so a
// thread that outlives the core posts into nothing rather than into freed memory. Made on the
// loop's thread, from a (which frees it), once the door is.
struct sessions_door_line;
struct sessions_door_line *sessions_door_line(struct sessions_core *core, struct allocator *a);
// On any thread: call(core, data) is run on the loop, after what was posted before it, and never
// waited for. False once the core's door has closed: then call isn't run and data stays the
// caller's. A call still in the inbox at the door's close is run then, the core still whole.
bool sessions_door_line_call(struct sessions_door_line *line, void (*call)(struct sessions_core *core, void *data),
                             void *data);
// On an app's thread, never the loop's: call(core, data) is run on the loop after what was posted before it, and this
// returns once it has run, so what it wrote into data is the caller's to read (kb
// ix-is-functions-commands-only-in-the-shell: an app inside ix calls the core; it doesn't ask it in a request). The
// core never waits on an app (ix.md §9): here the app waits on the core, as it waited for a World's answer. False once
// the core's door has closed: then call isn't run. A call still in the inbox at the door's close is run then.
bool sessions_door_line_run(struct sessions_door_line *line, void (*call)(struct sessions_core *core, void *data),
                            void *data);
// On any thread.
void sessions_door_line_free(struct sessions_door_line *line);

// The line this thread calls the core through: set by ix.exe's entry as it starts an app's thread, beside its World
// (lang_world_set_current), and by an app on a thread of its own it hands work to; nullptr clears it. The thread
// keeps no reference: whoever sets it clears it before the line is freed.
void sessions_core_line_set_current(struct sessions_door_line *line);
// nullptr on a thread no app runs on.
struct sessions_door_line *sessions_core_line_current(void);
// call(core, data) run on the core's thread through this thread's line, waited for (sessions_door_line_run). False
// when the thread has no line (it isn't an app's of this ix) or the core's door has closed: then call isn't run.
bool sessions_core_run(void (*call)(struct sessions_core *core, void *data), void *data);
// The core's end: the door closes (every app's waiting call ends, and nothing more is posted), and
// what is still in the inbox is freed (a call is run). sessions_core_drop calls it first.
void sessions_door_finish(struct sessions_core *core);

#endif
