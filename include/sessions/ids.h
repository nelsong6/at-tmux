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

// Numbers in order (the Rust's Vec of ids): a tab's panes, a session's last-tab stack.
struct sessions_id_list {
    uint32_t *items;
    size_t len;
    size_t cap;
};

void sessions_id_list_push(struct allocator *a, struct sessions_id_list *l, uint32_t id);
void sessions_id_list_insert(struct allocator *a, struct sessions_id_list *l, size_t at, uint32_t id);
void sessions_id_list_remove_at(struct sessions_id_list *l, size_t at);
// Takes out every one equal to id (retain).
void sessions_id_list_remove(struct sessions_id_list *l, uint32_t id);
// Where the first equal to id is; false for none.
bool sessions_id_list_position(const struct sessions_id_list *l, uint32_t id, size_t *at);
bool sessions_id_list_contains(const struct sessions_id_list *l, uint32_t id);
// A copy of src, from a (free with sessions_id_list_drop).
struct sessions_id_list sessions_id_list_copy(struct allocator *a, const struct sessions_id_list *src);
// Empty again, keeping its memory.
void sessions_id_list_clear(struct sessions_id_list *l);
void sessions_id_list_drop(struct allocator *a, struct sessions_id_list *l);

#endif
