// Each piece's own world-wide state, by its type.
#include "sessions/pieces.h"

#include "sessions/core.h"

#include <string.h>

void sessions_pieces_init(struct sessions_pieces *p) {
    *p = (struct sessions_pieces){0};
}

static void pieces_free_state(struct allocator *a, const struct sessions_piece_type *type, void *state) {
    if (type->drop != nullptr) {
        type->drop(a, state);
    }
    alloc_drop(a, state, 1, type->size, type->align, ALLOC_SITE);
}

void sessions_pieces_drop(struct allocator *a, struct sessions_pieces *p) {
    for (size_t i = 0; i < p->len; i++) {
        pieces_free_state(a, p->items[i].type, p->items[i].state);
    }
    if (p->cap != 0) {
        ALLOC_DROP(a, p->items, p->cap);
    }
    *p = (struct sessions_pieces){0};
}

static struct sessions_piece_entry *pieces_find(const struct sessions_pieces *p,
                                                const struct sessions_piece_type *type) {
    for (size_t i = 0; i < p->len; i++) {
        if (p->items[i].type == type) {
            return &p->items[i];
        }
    }
    return nullptr;
}

static struct sessions_piece_entry *pieces_add(struct allocator *a, struct sessions_pieces *p,
                                               const struct sessions_piece_type *type) {
    if (p->len == p->cap) {
        size_t cap = p->cap == 0 ? 4 : p->cap * 2;
        p->items = p->cap == 0 ? ALLOC(a, struct sessions_piece_entry, cap) : ALLOC_RESIZE(a, p->items, p->cap, cap);
        p->cap = cap;
    }
    struct sessions_piece_entry *e = &p->items[p->len];
    p->len++;
    e->type = type;
    e->state = alloc_grab_zeroed(a, 1, type->size, type->align, ALLOC_SITE);
    return e;
}

void *sessions_core_piece(const struct sessions_core *core, const struct sessions_piece_type *type) {
    struct sessions_piece_entry *e = pieces_find(core->pieces, type);
    return e == nullptr ? nullptr : e->state;
}

void *sessions_core_piece_or_default(struct sessions_core *core, const struct sessions_piece_type *type) {
    struct sessions_piece_entry *e = pieces_find(core->pieces, type);
    if (e == nullptr) {
        e = pieces_add(core->a, core->pieces, type);
        if (type->init != nullptr) {
            type->init(e->state);
        }
    }
    return e->state;
}

void sessions_core_set_piece(struct sessions_core *core, const struct sessions_piece_type *type, const void *state) {
    struct sessions_piece_entry *e = pieces_find(core->pieces, type);
    if (e == nullptr) {
        e = pieces_add(core->a, core->pieces, type);
    } else if (type->drop != nullptr) {
        type->drop(core->a, e->state);
    }
    memcpy(e->state, state, type->size);
}

void *sessions_pieces_get(const struct sessions_pieces *p, const struct sessions_piece_type *type) {
    struct sessions_piece_entry *e = pieces_find(p, type);
    return e == nullptr ? nullptr : e->state;
}

void *sessions_pieces_entry(struct allocator *a, struct sessions_pieces *p, const struct sessions_piece_type *type) {
    struct sessions_piece_entry *e = pieces_find(p, type);
    if (e == nullptr) {
        e = pieces_add(a, p, type);
        if (type->init != nullptr) {
            type->init(e->state);
        }
    }
    return e->state;
}

bool sessions_pieces_remove(struct allocator *a, struct sessions_pieces *p, const struct sessions_piece_type *type,
                            void *out) {
    for (size_t i = 0; i < p->len; i++) {
        if (p->items[i].type != type) {
            continue;
        }
        void *state = p->items[i].state;
        memcpy(out, state, type->size);
        alloc_drop(a, state, 1, type->size, type->align, ALLOC_SITE);
        for (size_t j = i + 1; j < p->len; j++) {
            p->items[j - 1] = p->items[j];
        }
        p->len--;
        return true;
    }
    return false;
}
