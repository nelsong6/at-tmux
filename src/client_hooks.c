// What the client half (a person's command line, in its own process with no core) tells pieces
// that register there before it runs (server.h): flight's moment a client lost its server, and
// why a server is crashing. Each hook is set once, by the entry, before either role runs.
//
// ISC licence: see COPYING.
#include "sessions/server.h"

static void (*client_hooks_lost)(str socket_path);
static void (*client_hooks_crash)(str why);

void sessions_client_hooks_set_lost_server(void (*f)(str socket_path)) {
    if (client_hooks_lost == nullptr) {
        client_hooks_lost = f;
    }
}

void sessions_client_hooks_set_crashed(void (*f)(str why)) {
    if (client_hooks_crash == nullptr) {
        client_hooks_crash = f;
    }
}

void sessions_client_hooks_lost_server(str socket_path) {
    if (client_hooks_lost != nullptr) {
        client_hooks_lost(socket_path);
    }
}

void sessions_client_hooks_crashed(str why) {
    if (client_hooks_crash != nullptr) {
        client_hooks_crash(why);
    }
}
