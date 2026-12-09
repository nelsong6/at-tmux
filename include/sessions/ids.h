// The numbers everything is named by: session $N, tab @N, pane %N, client N (from 0 as clients
// connect, carried by the move), image N. Printed as tmux prints them.
#ifndef SESSIONS_IDS_H
#define SESSIONS_IDS_H

#include "base.h"

// The next numbers to give out; the move carries them (sessions' part).
struct sessions_next_ids {
    uint32_t session;
    uint32_t tab;
    uint32_t pane;
    uint32_t client;
    uint32_t image;
};

// $N, @N and %N, appended to out.
void sessions_session_id_put(struct buf *out, uint32_t id);
void sessions_tab_id_put(struct buf *out, uint32_t id);
void sessions_pane_id_put(struct buf *out, uint32_t id);

// What an input the platform delivers belongs to (its source id): one numbering for every area,
// the kind in the top byte, a sub-kind (a timer's owner) in the next, the number in the low 32
// bits. The server's loop decodes it and calls the owner.
enum sessions_source_kind : uint8_t {
    SESSIONS_SOURCE_PANE = 1,
    SESSIONS_SOURCE_JOB = 2,
    SESSIONS_SOURCE_CLIENT = 3,
    // A timer: whose (timer_kind, a constant its owner defines) and which.
    SESSIONS_SOURCE_TIMER = 4,
};

struct sessions_source {
    enum sessions_source_kind kind;
    uint8_t timer_kind; // SESSIONS_SOURCE_TIMER only
    uint32_t n;
};

uint64_t sessions_source_encode(struct sessions_source s);
// False for an id no kind has.
bool sessions_source_decode(uint64_t id, struct sessions_source *out);

#endif
