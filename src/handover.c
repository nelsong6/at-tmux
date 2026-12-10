// house: counter
// The hand-over's process state (handover.c) and the time its encoding carries (server-upgrade.c's
// upw_time and upr_time); the rest of the encoding is wire.c's.
//
// From tmux's handover.c and server-upgrade.c (this fork's own files, which name no copyright
// holder).
// ISC licence: see COPYING.
#include "sessions/restore.h"

#include <stdckdint.h>

#define HANDOVER_NS_PER_SEC 1000000000
#define HANDOVER_NS_PER_USEC 1000

static size_t handover_plus(size_t a, size_t b) {
    size_t r;
    if (ckd_add(&r, a, b)) {
        fault("hand-over: %zu + %zu overflows", a, b);
    }
    return r;
}

static size_t handover_times(size_t a, size_t b) {
    size_t r;
    if (ckd_mul(&r, a, b)) {
        fault("hand-over: %zu * %zu overflows", a, b);
    }
    return r;
}

void sessions_wire_put_time(struct buf *w, bool has, int64_t ns) {
    if (!has || ns < 0) {
        ns = 0;
    }
    sessions_wire_put_u64(w, (uint64_t)(ns / HANDOVER_NS_PER_SEC));
    sessions_wire_put_u64(w, (uint64_t)(ns % HANDOVER_NS_PER_SEC / HANDOVER_NS_PER_USEC));
}

bool sessions_wire_get_time(struct sessions_wire_reader *r, int64_t *ns) {
    uint64_t sec = sessions_wire_get_u64(r);
    uint64_t usec = sessions_wire_get_u64(r);
    if (sec == 0 && usec == 0) {
        return false;
    }
    int64_t secs;
    int64_t usecs;
    int64_t whole;
    int64_t part;
    if (sec > (uint64_t)INT64_MAX || usec > (uint64_t)INT64_MAX) {
        return false;
    }
    secs = (int64_t)sec;
    usecs = (int64_t)usec;
    if (ckd_mul(&whole, secs, (int64_t)HANDOVER_NS_PER_SEC) || ckd_mul(&part, usecs, (int64_t)HANDOVER_NS_PER_USEC) ||
        ckd_add(ns, whole, part)) {
        return false;
    }
    return true;
}

void sessions_handover_state_init(struct sessions_handover_state *h, struct allocator *a) {
    *h = (struct sessions_handover_state){0};
    platform_buf_list_init(&h->platform_names, a);
    platform_buf_list_init(&h->platform_values, a);
}

void sessions_handover_state_drop(struct allocator *a, struct sessions_handover_state *h) {
    if (h->kept_fds != nullptr) {
        ALLOC_DROP(a, h->kept_fds, h->kept_cap);
    }
    platform_buf_list_drop(&h->platform_names);
    platform_buf_list_drop(&h->platform_values);
    *h = (struct sessions_handover_state){0};
}

void sessions_handover_keep_fd(struct allocator *a, struct sessions_handover_state *h, int32_t fd) {
    if (h->kept_len == h->kept_cap) {
        size_t cap = h->kept_cap == 0 ? 8 : handover_times(h->kept_cap, 2);
        h->kept_fds = h->kept_fds == nullptr ? ALLOC(a, int32_t, cap) : ALLOC_RESIZE(a, h->kept_fds, h->kept_cap, cap);
        h->kept_cap = cap;
    }
    h->kept_fds[h->kept_len] = fd;
    h->kept_len++;
}

void sessions_handover_kept_reset(struct sessions_handover_state *h) {
    h->kept_len = 0;
}

// Where a record is; false for none.
static bool handover_platform_find(const struct sessions_handover_state *h, str name, size_t *at) {
    for (size_t i = 0; i < h->platform_names.len; i++) {
        if (str_eq(buf_str(&h->platform_names.items[i]), name)) {
            *at = i;
            return true;
        }
    }
    return false;
}

bool sessions_handover_platform_get(const struct sessions_handover_state *h, str name, str *value) {
    size_t at;
    if (!handover_platform_find(h, name, &at)) {
        return false;
    }
    *value = buf_str(&h->platform_values.items[at]);
    return true;
}

void sessions_handover_platform_set(struct sessions_handover_state *h, str name, str value) {
    size_t at;
    if (handover_platform_find(h, name, &at)) {
        buf_clear(&h->platform_values.items[at]);
        buf_put(&h->platform_values.items[at], value);
        return;
    }
    platform_buf_list_push(&h->platform_names, name);
    platform_buf_list_push(&h->platform_values, value);
}

// Removes entry at from a list, keeping the rest in order.
static void handover_list_remove(struct platform_buf_list *l, size_t at) {
    buf_drop(&l->items[at]);
    for (size_t i = at; handover_plus(i, 1) < l->len; i++) {
        l->items[i] = l->items[handover_plus(i, 1)];
    }
    l->len--;
}

void sessions_handover_platform_clear(struct sessions_handover_state *h) {
    struct allocator *a = h->platform_names.a;
    platform_buf_list_drop(&h->platform_names);
    platform_buf_list_drop(&h->platform_values);
    platform_buf_list_init(&h->platform_names, a);
    platform_buf_list_init(&h->platform_values, a);
}

void sessions_handover_platform_remove(struct sessions_handover_state *h, str name) {
    size_t at;
    if (!handover_platform_find(h, name, &at)) {
        return;
    }
    handover_list_remove(&h->platform_names, at);
    handover_list_remove(&h->platform_values, at);
}
