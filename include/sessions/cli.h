// The command client (client.c): the process a person's command line runs as. It reaches the
// world's server, starting it when the command needs one, sends the command line as typed
// requests, and then either prints what comes back and exits with its status, or, once attached,
// relays its terminal both ways until it is detached. sessions_cli_main (server.h) runs it.
#ifndef SESSIONS_CLI_H
#define SESSIONS_CLI_H

#include "base.h"

// Why a client ended (client_exitreason).
enum sessions_cli_exit_reason : uint8_t {
    SESSIONS_CLI_EXIT_NONE,
    SESSIONS_CLI_EXIT_DETACHED,
    SESSIONS_CLI_EXIT_DETACHED_HUP,
    SESSIONS_CLI_EXIT_LOST_TTY,
    SESSIONS_CLI_EXIT_TERMINATED,
    SESSIONS_CLI_EXIT_LOST_SERVER,
    SESSIONS_CLI_EXIT_EXITED,
    SESSIONS_CLI_EXIT_SERVER_EXITED,
    SESSIONS_CLI_EXIT_MESSAGE,
};

// The text for why a client ended (client_exit_message), appended to out: session names the
// session it was detached from (nullptr for none), message is the server's own text.
void sessions_cli_exit_message(enum sessions_cli_exit_reason reason, const str *session, str message,
                               struct buf *out);

// Holds the server's output to an attached terminal until the end of the last whole escape
// sequence, so each reaches the terminal in one write (TMUX-240): a console writing to the
// terminal between two writes (a cursor position request) would otherwise land inside one.
struct sessions_relay_scanner {
    struct buf held;
    uint8_t state;
    bool osc;
    bool reported;
};

void sessions_relay_scanner_init(struct sessions_relay_scanner *s, struct allocator *a);
void sessions_relay_scanner_drop(struct sessions_relay_scanner *s);
// Takes bytes from the server; what can be written now, whole, is appended to out.
void sessions_relay_scanner_push(struct sessions_relay_scanner *s, str bytes, struct buf *out);
// What is held, as it came, appended to out, and back to ground.
void sessions_relay_scanner_flush(struct sessions_relay_scanner *s, struct buf *out);

#endif
