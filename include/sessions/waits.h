// Requests that wait (the C's four: channel wait, wait-move, role wait, window wait-shown) in one
// shape, so requests answers a tool's held request without depending on the piece that knows when
// it is done (channels, the move, roles, the window). The piece registers a waiter; when the wait
// ends it calls sessions_waits_waited, which requests' registered wait_answered turns into the
// tool's answer.
#ifndef SESSIONS_WAITS_H
#define SESSIONS_WAITS_H

#include "base.h"
#include "language.h"

struct sessions_core;

enum sessions_wait_on_kind {
    SESSIONS_WAIT_CHANNEL,
    SESSIONS_WAIT_MOVE,
    SESSIONS_WAIT_ROLE,
    SESSIONS_WAIT_SHOWN,
};

// What a request waits on; only the members of its kind are used, its text borrowed for the call.
struct sessions_wait_on {
    enum sessions_wait_on_kind kind;
    str channel; // CHANNEL
    bool lock;   // CHANNEL
    uint64_t move;     // MOVE
    uint64_t instance; // ROLE
    bool whole;        // ROLE
    uint32_t window;   // SHOWN
    bool shown;        // SHOWN
};

bool sessions_wait_on_eq(const struct sessions_wait_on *a, const struct sessions_wait_on *b);

// How a wait ended: an answer (owned, freed with lang_free) or why not.
struct sessions_wait_result {
    bool ok;
    struct lang_answer *answer;
    struct buf error;
};

// An error result whose text is a copy of why, from a.
struct sessions_wait_result sessions_wait_result_error(struct allocator *a, str why);
// Frees what a result owns, from a.
void sessions_wait_result_drop(struct allocator *a, struct sessions_wait_result *r);

struct sessions_waited {
    // Answered at once, with result; else held: sessions_waits_waited gives the answer later,
    // under the ticket.
    bool now;
    struct sessions_wait_result result;
};

// A piece's waiter: its functions and its state.
struct sessions_waiter_ops {
    // Whether this waiter is the one for on (by its kind).
    bool (*handles)(const void *data, const struct sessions_wait_on *on);
    void (*wait)(void *data, struct sessions_core *core, uint64_t ticket, const struct sessions_wait_on *on,
                 struct sessions_waited *out);
    // The held wait is carried to a new build by the move: it is given the wait again, since the
    // new build never saw it (nullptr: nothing to do).
    void (*carried)(void *data, struct sessions_core *core, uint64_t ticket, const struct sessions_wait_on *on);
    // The asker went away (nullptr: nothing to do).
    void (*cancel)(void *data, struct sessions_core *core, uint64_t ticket);
    // Frees the state when the registry goes (nullptr: it owns nothing).
    void (*drop)(struct allocator *a, void *data);
};

struct sessions_waiter {
    const struct sessions_waiter_ops *ops;
    void *data;
};

// Starts a wait with the waiter for its kind, into out.
void sessions_waits_wait(struct sessions_core *core, uint64_t ticket, const struct sessions_wait_on *on,
                         struct sessions_waited *out);
// A held wait ended (result taken): requests answers the tool that asked.
void sessions_waits_waited(struct sessions_core *core, uint64_t ticket, struct sessions_wait_result *result);

#endif
