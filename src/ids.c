// The numbers everything is named by, and the one numbering of the inputs the platform delivers.
#include "sessions/ids.h"

#include <string.h>

void sessions_session_id_put(struct buf *out, uint32_t id) {
    buf_format(out, "$%u", (unsigned)id);
}

void sessions_tab_id_put(struct buf *out, uint32_t id) {
    buf_format(out, "@%u", (unsigned)id);
}

void sessions_pane_id_put(struct buf *out, uint32_t id) {
    buf_format(out, "%%%u", (unsigned)id);
}

uint64_t sessions_source_encode(struct sessions_source s) {
    uint64_t sub = 0;
    switch (s.kind) {
    case SESSIONS_SOURCE_PANE:
    case SESSIONS_SOURCE_JOB:
    case SESSIONS_SOURCE_CLIENT:
        break;
    case SESSIONS_SOURCE_TIMER:
        sub = s.timer_kind;
        break;
    }
    return (uint64_t)s.kind << 56 | sub << 32 | s.n;
}

bool sessions_source_decode(uint64_t id, struct sessions_source *out) {
    uint64_t tag = id >> 56;
    if (tag < SESSIONS_SOURCE_PANE || tag > SESSIONS_SOURCE_TIMER) {
        return false;
    }
    *out = (struct sessions_source){.kind = (enum sessions_source_kind)tag, .n = (uint32_t)id};
    if (tag == SESSIONS_SOURCE_TIMER) {
        out->timer_kind = (uint8_t)(id >> 32);
    }
    return true;
}

static void id_list_grow(struct allocator *a, struct sessions_id_list *l) {
    if (l->len < l->cap) {
        return;
    }
    size_t cap = l->cap == 0 ? 4 : l->cap * 2;
    if (l->cap == 0) {
        l->items = ALLOC(a, uint32_t, cap);
    } else {
        l->items = ALLOC_RESIZE(a, l->items, l->cap, cap);
    }
    l->cap = cap;
}

void sessions_id_list_push(struct allocator *a, struct sessions_id_list *l, uint32_t id) {
    id_list_grow(a, l);
    l->items[l->len] = id;
    l->len++;
}

void sessions_id_list_insert(struct allocator *a, struct sessions_id_list *l, size_t at, uint32_t id) {
    if (at > l->len) {
        fault("sessions_id_list_insert: %zu past %zu", at, l->len);
    }
    id_list_grow(a, l);
    memmove(&l->items[at + 1], &l->items[at], (l->len - at) * sizeof l->items[0]);
    l->items[at] = id;
    l->len++;
}

void sessions_id_list_remove_at(struct sessions_id_list *l, size_t at) {
    if (at >= l->len) {
        fault("sessions_id_list_remove_at: %zu past %zu", at, l->len);
    }
    memmove(&l->items[at], &l->items[at + 1], (l->len - at - 1) * sizeof l->items[0]);
    l->len--;
}

void sessions_id_list_remove(struct sessions_id_list *l, uint32_t id) {
    size_t kept = 0;
    for (size_t i = 0; i < l->len; i++) {
        if (l->items[i] != id) {
            l->items[kept] = l->items[i];
            kept++;
        }
    }
    l->len = kept;
}

bool sessions_id_list_position(const struct sessions_id_list *l, uint32_t id, size_t *at) {
    for (size_t i = 0; i < l->len; i++) {
        if (l->items[i] == id) {
            if (at != nullptr) {
                *at = i;
            }
            return true;
        }
    }
    return false;
}

bool sessions_id_list_contains(const struct sessions_id_list *l, uint32_t id) {
    return sessions_id_list_position(l, id, nullptr);
}

struct sessions_id_list sessions_id_list_copy(struct allocator *a, const struct sessions_id_list *src) {
    struct sessions_id_list l = {0};
    for (size_t i = 0; i < src->len; i++) {
        sessions_id_list_push(a, &l, src->items[i]);
    }
    return l;
}

void sessions_id_list_clear(struct sessions_id_list *l) {
    l->len = 0;
}

void sessions_id_list_drop(struct allocator *a, struct sessions_id_list *l) {
    if (l->cap != 0) {
        ALLOC_DROP(a, l->items, l->cap);
    }
    *l = (struct sessions_id_list){0};
}
