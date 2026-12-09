// OSC 8 hyperlinks: each set's links by inner number and by name, and the process's list of every
// set's links, oldest first, that keeps them to 5000.
//
// From tmux's hyperlinks.c:
// Copyright (c) 2021 Will <author@will.party>
// Copyright (c) 2022 Jeff Chiang <pobomp@gmail.com>
// ISC licence: see COPYING.
#include "sessions/hyperlinks.h"

#include "sessions/map.h"
#include "sessions/utf8.h"

#include "platform.h"

#include <string.h>

#define HYPERLINKS_MAX 5000

// A link, by its inner number (struct hyperlinks_uri). Its bufs are the set's allocator's.
struct hyperlinks_uri {
    uint32_t inner;
    struct buf uri;
    struct buf internal_id;
    struct buf external_id;
};

// A named link's inner number, by internal ID and URI (the by_uri tree); the strs are views of its
// hyperlinks_uri's bufs.
struct hyperlinks_named {
    str internal_id;
    str uri;
    uint32_t inner;
};

struct sessions_hyperlinks {
    struct allocator *a;
    uint32_t next_inner;
    struct sessions_map by_inner;
    struct sessions_map by_uri;
    uint32_t references;
};

// One link of one set in the process's list.
struct hyperlinks_order_entry {
    struct sessions_hyperlinks *set;
    uint32_t inner;
};

// Every set and the list are under this lock, as the Rust kept them in one table behind a mutex.
static struct platform_mutex hyperlinks_lock = PLATFORM_MUTEX_INIT;
static struct hyperlinks_order_entry *hyperlinks_order;
static size_t hyperlinks_order_len;
static size_t hyperlinks_order_cap;
static uint64_t hyperlinks_next_external_id = 1;

static int hyperlinks_compare_named(const void *key, const void *entry) {
    const struct hyperlinks_named *k = key;
    const struct hyperlinks_named *e = entry;
    int c = str_compare(k->internal_id, e->internal_id);
    return c != 0 ? c : str_compare(k->uri, e->uri);
}

void sessions_hyperlink_init(struct sessions_hyperlink *h, struct allocator *a) {
    buf_init(&h->uri, a);
    buf_init(&h->internal_id, a);
    buf_init(&h->external_id, a);
}

void sessions_hyperlink_drop(struct sessions_hyperlink *h) {
    buf_drop(&h->uri);
    buf_drop(&h->internal_id);
    buf_drop(&h->external_id);
}

static void hyperlinks_order_remove_at(size_t i) {
    memmove(&hyperlinks_order[i], &hyperlinks_order[i + 1],
            (hyperlinks_order_len - i - 1) * sizeof hyperlinks_order[0]);
    hyperlinks_order_len--;
}

static void hyperlinks_order_push(struct sessions_hyperlinks *set, uint32_t inner) {
    if (hyperlinks_order_len == hyperlinks_order_cap) {
        size_t cap = hyperlinks_order_cap == 0 ? 64 : hyperlinks_order_cap * 2;
        hyperlinks_order = hyperlinks_order == nullptr
                               ? ALLOC(alloc_process(), struct hyperlinks_order_entry, cap)
                               : ALLOC_RESIZE(alloc_process(), hyperlinks_order, hyperlinks_order_cap, cap);
        hyperlinks_order_cap = cap;
    }
    hyperlinks_order[hyperlinks_order_len++] = (struct hyperlinks_order_entry){set, inner};
}

static void hyperlinks_uri_drop(struct hyperlinks_uri *u) {
    buf_drop(&u->uri);
    buf_drop(&u->internal_id);
    buf_drop(&u->external_id);
}

// Takes a link out of its set, its name with it (the by_inner entry is the caller's to remove).
static void hyperlinks_forget(struct sessions_hyperlinks *set, struct hyperlinks_uri *u) {
    if (u->internal_id.len != 0) {
        struct hyperlinks_named key = {buf_str(&u->internal_id), buf_str(&u->uri), 0};
        const struct hyperlinks_named *named = sessions_map_find(&set->by_uri, &key);
        if (named != nullptr && named->inner == u->inner) {
            (void)sessions_map_remove(&set->by_uri, &key, nullptr);
        }
    }
    hyperlinks_uri_drop(u);
}

// Removes one link from the list and its set (hyperlinks_remove).
static void hyperlinks_remove(struct sessions_hyperlinks *set, uint32_t inner) {
    for (size_t i = 0; i < hyperlinks_order_len; i++) {
        if (hyperlinks_order[i].set == set && hyperlinks_order[i].inner == inner) {
            hyperlinks_order_remove_at(i);
            break;
        }
    }
    bool found;
    size_t at = sessions_map_position(&set->by_inner, &inner, &found);
    if (found) {
        hyperlinks_forget(set, sessions_map_at(&set->by_inner, at));
        sessions_map_remove_at(&set->by_inner, at);
    }
}

// Frees every link of a set (hyperlinks_reset's work).
static void hyperlinks_clear_set(struct sessions_hyperlinks *set) {
    size_t kept = 0;
    for (size_t i = 0; i < hyperlinks_order_len; i++) {
        if (hyperlinks_order[i].set != set) {
            hyperlinks_order[kept++] = hyperlinks_order[i];
        }
    }
    hyperlinks_order_len = kept;
    for (size_t i = 0; i < sessions_map_count(&set->by_inner); i++) {
        hyperlinks_uri_drop(sessions_map_at(&set->by_inner, i));
    }
    sessions_map_clear(&set->by_inner);
    sessions_map_clear(&set->by_uri);
}

struct sessions_hyperlinks *sessions_hyperlinks_new(struct allocator *a) {
    struct sessions_hyperlinks *hl = ALLOC(a, struct sessions_hyperlinks, 1);
    *hl = (struct sessions_hyperlinks){.a = a, .next_inner = 1, .references = 1};
    SESSIONS_MAP_INIT(&hl->by_inner, a, struct hyperlinks_uri, sessions_map_compare_u32);
    SESSIONS_MAP_INIT(&hl->by_uri, a, struct hyperlinks_named, hyperlinks_compare_named);
    return hl;
}

struct sessions_hyperlinks *sessions_hyperlinks_share(struct sessions_hyperlinks *hl) {
    platform_mutex_lock(&hyperlinks_lock);
    hl->references++;
    platform_mutex_unlock(&hyperlinks_lock);
    return hl;
}

void sessions_hyperlinks_drop(struct sessions_hyperlinks *hl) {
    if (hl == nullptr) {
        return;
    }
    platform_mutex_lock(&hyperlinks_lock);
    bool last = --hl->references == 0;
    if (last) {
        hyperlinks_clear_set(hl);
        sessions_map_drop(&hl->by_inner);
        sessions_map_drop(&hl->by_uri);
    }
    platform_mutex_unlock(&hyperlinks_lock);
    if (last) {
        ALLOC_DROP(hl->a, hl, 1);
    }
}

uint32_t sessions_hyperlinks_put(struct sessions_hyperlinks *hl, str uri_in, str internal_in) {
    struct buf uri;
    struct buf internal_id;
    buf_init(&uri, hl->a);
    buf_init(&internal_id, hl->a);
    sessions_utf8_strvis(&uri, uri_in, SESSIONS_VIS_OCTAL | SESSIONS_VIS_CSTYLE);
    sessions_utf8_strvis(&internal_id, internal_in, SESSIONS_VIS_OCTAL | SESSIONS_VIS_CSTYLE);

    platform_mutex_lock(&hyperlinks_lock);
    if (internal_in.len != 0) {
        struct hyperlinks_named key = {buf_str(&internal_id), buf_str(&uri), 0};
        const struct hyperlinks_named *named = sessions_map_find(&hl->by_uri, &key);
        if (named != nullptr) {
            uint32_t inner = named->inner;
            platform_mutex_unlock(&hyperlinks_lock);
            buf_drop(&uri);
            buf_drop(&internal_id);
            return inner;
        }
    }
    struct buf external_id;
    buf_init(&external_id, hl->a);
    buf_format(&external_id, "tmux%llX", (unsigned long long)hyperlinks_next_external_id);
    hyperlinks_next_external_id++;

    uint32_t inner = hl->next_inner++;
    bool added;
    struct hyperlinks_uri *u = sessions_map_put(&hl->by_inner, &inner, &added);
    if (!added) {
        // The numbers wrapped round onto a link still kept.
        hyperlinks_forget(hl, u);
    }
    *u = (struct hyperlinks_uri){inner, uri, internal_id, external_id};
    if (internal_id.len != 0) {
        struct hyperlinks_named key = {buf_str(&u->internal_id), buf_str(&u->uri), inner};
        struct hyperlinks_named *named = sessions_map_put(&hl->by_uri, &key, &added);
        *named = key;
    }
    hyperlinks_order_push(hl, inner);
    if (hyperlinks_order_len == HYPERLINKS_MAX) {
        hyperlinks_remove(hyperlinks_order[0].set, hyperlinks_order[0].inner);
    }
    platform_mutex_unlock(&hyperlinks_lock);
    return inner;
}

bool sessions_hyperlinks_get(const struct sessions_hyperlinks *hl, uint32_t inner, struct sessions_hyperlink *out) {
    platform_mutex_lock(&hyperlinks_lock);
    const struct hyperlinks_uri *u = sessions_map_find(&hl->by_inner, &inner);
    if (u != nullptr) {
        buf_clear(&out->uri);
        buf_clear(&out->internal_id);
        buf_clear(&out->external_id);
        buf_put(&out->uri, buf_str(&u->uri));
        buf_put(&out->internal_id, buf_str(&u->internal_id));
        buf_put(&out->external_id, buf_str(&u->external_id));
    }
    platform_mutex_unlock(&hyperlinks_lock);
    return u != nullptr;
}

void sessions_hyperlinks_reset(struct sessions_hyperlinks *hl) {
    platform_mutex_lock(&hyperlinks_lock);
    hyperlinks_clear_set(hl);
    platform_mutex_unlock(&hyperlinks_lock);
}
