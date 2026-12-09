// A client's frames as the server reads them (server_client_dispatch and what it calls: identify,
// command, shell, resize, the terminal's bytes, files).
#ifndef SESSIONS_DISPATCH_H
#define SESSIONS_DISPATCH_H

#include "base.h"
#include "language.h"

#include "sessions/command.h"

struct sessions_core;

// The name a command client's done callback is known by (cmdq_waits_last finds it by it).
#define SESSIONS_COMMAND_DONE "command done"

// Bytes from a client's connection, or its end (bytes nullptr: proc_event_cb, then dispatch).
void sessions_dispatch_read(struct sessions_core *core, uint32_t client, const str *bytes);
// One frame from a client (server_client_dispatch).
void sessions_dispatch(struct sessions_core *core, uint32_t client, uint32_t kind, str data);
// A command client's commands are done: it exits unless it attached (server_client_command_done).
enum sessions_cmd_result sessions_dispatch_command_done(struct sessions_core *core, struct sessions_item *item,
                                                        void *data);
// Whether item is all a command client has left before it exits: a wait-for that a move carries
// (server_client_command_waits_last).
bool sessions_dispatch_command_waits_last(const struct sessions_core *core, uint64_t item);
// The Batch a command line becomes on the wire, appended to out; the requests are only read.
void sessions_dispatch_encode_command(struct lang_request *const *requests, size_t count, struct buf *out);

#endif
