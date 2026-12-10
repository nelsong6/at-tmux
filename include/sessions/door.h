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
// The core's end: the door closes (every app's waiting call ends, and nothing more is posted), and
// what is still in the inbox is freed. sessions_core_drop calls it first.
void sessions_door_finish(struct sessions_core *core);

#endif
