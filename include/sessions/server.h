// The server: its log, the low-trust gate, the client protocol (chunk 9), and its clients and
// redraw (server-client.c, server-fn.c; chunk 10).
//
// Chunk 3 declared what the options, the bindings, the registry and the core use. Its functions
// here are stubs in src/unported.c until those chunks land.
#ifndef SESSIONS_SERVER_H
#define SESSIONS_SERVER_H

#include "base.h"

struct sessions_core;
struct sessions_client;
struct sessions_item;

// A client's flags (CLIENT_*).
#define SESSIONS_CLIENT_REDRAWSTATUS 0x10ull
#define SESSIONS_CLIENT_REDRAWBORDERS 0x400ull
#define SESSIONS_CLIENT_READONLY 0x800ull
#define SESSIONS_CLIENT_FOCUSED 0x8000ull

// What the low-trust gate says of an item from a client below the server's integrity level
// (server-low.c): fine, or why not into err.
typedef enum status sessions_gate(const struct sessions_core *core, const struct sessions_item *item,
                                  struct error *err);

// A handler for one kind of message on a client's connection (the protocol's extensions): the
// client, the message type and its bytes; true if it took it.
typedef bool sessions_connection_handler(struct sessions_core *core, uint32_t client, uint32_t type, str bytes);

// --- Unported (chunk 9) -------------------------------------------------------------------------

// fatalx: says why in the log and ends the server.
[[noreturn]] void sessions_log_fatalx(str text);
// A line in the log at debug level.
[[gnu::format(printf, 1, 2)]] void sessions_log_debug(const char *format, ...);

// --- Unported (chunk 10) ------------------------------------------------------------------------

// Frees a client the core's map held.
void sessions_client_free(struct sessions_core *core, struct sessions_client *c);
uint64_t sessions_client_flags(const struct sessions_client *c);
// The client's process.
uint32_t sessions_client_pid(const struct sessions_client *c);
void sessions_client_add_flags(struct sessions_client *c, uint64_t flags);
// The key table a client is in.
str sessions_client_key_table(const struct sessions_client *c);
// Whether a client shows a menu or popup (its overlay).
bool sessions_client_has_overlay(const struct sessions_client *c);
// The session a client is on; false for none.
bool sessions_client_session(const struct sessions_client *c, uint32_t *session);
// Whether a client's terminal is open (TTY_OPENED).
bool sessions_client_tty_opened(const struct sessions_client *c);
// Puts a client in a key table, or its default table when name is nullptr
// (server_client_set_key_table).
void sessions_client_set_key_table(struct sessions_core *core, uint32_t client, const str *name);
// Redraws a client whole (server_redraw_client).
void sessions_server_redraw_client(struct sessions_core *core, uint32_t client);

#endif
