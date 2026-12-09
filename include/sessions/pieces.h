// Each piece's own world-wide state, by its type: a piece's handlers and listeners are plain
// functions, so they reach what the piece keeps here, with no globals. A piece sets its state in
// its register; per-client state is the client's parts.
#ifndef SESSIONS_PIECES_H
#define SESSIONS_PIECES_H

#include "base.h"

struct sessions_core;

// A piece's state type: one static descriptor per type, known by its address.
struct sessions_piece_type {
    const char *name;
    size_t size;
    size_t align;
    // Makes a zeroed state its default (nullptr: zeroed is the default).
    void (*init)(void *state);
    // Frees what a state owns, not the state itself (nullptr: it owns nothing).
    void (*drop)(struct allocator *a, void *state);
};

#define SESSIONS_PIECE_TYPE(type, init_fn, drop_fn)                                                                \
    {.name = #type, .size = sizeof(type), .align = alignof(type), .init = (init_fn), .drop = (drop_fn)}

struct sessions_piece_entry {
    const struct sessions_piece_type *type;
    void *state;
};

struct sessions_pieces {
    struct sessions_piece_entry *items;
    size_t len;
    size_t cap;
};

void sessions_pieces_init(struct sessions_pieces *p);
// Drops every state, from a.
void sessions_pieces_drop(struct allocator *a, struct sessions_pieces *p);
// A list's state of this type (a client's parts, client.rs's Parts), or nullptr if unset; made
// from its default the first time (entry); taken out into *out, the caller owning what it holds,
// false when unset (remove).
void *sessions_pieces_get(const struct sessions_pieces *p, const struct sessions_piece_type *type);
void *sessions_pieces_entry(struct allocator *a, struct sessions_pieces *p, const struct sessions_piece_type *type);
bool sessions_pieces_remove(struct allocator *a, struct sessions_pieces *p, const struct sessions_piece_type *type,
                            void *out);

// The piece state of this type, or nullptr if unset.
void *sessions_core_piece(const struct sessions_core *core, const struct sessions_piece_type *type);
// The piece state of this type, made from its default the first time.
void *sessions_core_piece_or_default(struct sessions_core *core, const struct sessions_piece_type *type);
// Sets the piece state of this type to a copy of *state's bytes (the state is moved in), dropping
// any it had.
void sessions_core_set_piece(struct sessions_core *core, const struct sessions_piece_type *type, const void *state);

#endif
