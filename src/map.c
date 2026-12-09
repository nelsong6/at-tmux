// The ordered map: a sorted array searched by binary search.
#include "sessions/map.h"

#include <string.h>

void sessions_map_init(struct sessions_map *m, struct allocator *a, size_t entry_size, size_t entry_align,
                       sessions_map_compare *compare) {
    *m = (struct sessions_map){
        .a = a, .entry_size = entry_size, .entry_align = entry_align, .compare = compare};
}

void sessions_map_drop(struct sessions_map *m) {
    if (m->items != nullptr) {
        alloc_drop(m->a, m->items, m->cap, m->entry_size, m->entry_align, ALLOC_SITE);
    }
    m->items = nullptr;
    m->len = 0;
    m->cap = 0;
}

void sessions_map_clear(struct sessions_map *m) {
    m->len = 0;
}

size_t sessions_map_count(const struct sessions_map *m) {
    return m->len;
}

void *sessions_map_at(const struct sessions_map *m, size_t i) {
    if (i >= m->len) {
        fault("sessions_map_at: %zu of %zu", i, m->len);
    }
    return &m->items[i * m->entry_size];
}

size_t sessions_map_position(const struct sessions_map *m, const void *key, bool *found) {
    *found = false;
    // Ids only grow: a key past the last entry goes at the end, found in one comparison.
    if (m->len == 0 || m->compare(key, &m->items[(m->len - 1) * m->entry_size]) > 0) {
        return m->len;
    }
    size_t lo = 0;
    size_t hi = m->len;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        int c = m->compare(key, &m->items[mid * m->entry_size]);
        if (c == 0) {
            *found = true;
            return mid;
        }
        if (c < 0) {
            hi = mid;
        } else {
            lo = mid + 1;
        }
    }
    return lo;
}

void *sessions_map_find(const struct sessions_map *m, const void *key) {
    bool found;
    size_t i = sessions_map_position(m, key, &found);
    return found ? &m->items[i * m->entry_size] : nullptr;
}

void *sessions_map_put(struct sessions_map *m, const void *key, bool *added) {
    bool found;
    size_t i = sessions_map_position(m, key, &found);
    *added = !found;
    if (found) {
        return &m->items[i * m->entry_size];
    }
    if (m->len == m->cap) {
        size_t cap = m->cap == 0 ? 8 : m->cap * 2;
        if (m->items == nullptr) {
            m->items = alloc_grab(m->a, cap, m->entry_size, m->entry_align, ALLOC_SITE);
        } else {
            m->items = alloc_resize(m->a, m->items, m->cap, cap, m->entry_size, m->entry_align, ALLOC_SITE);
        }
        m->cap = cap;
    }
    if (i < m->len) {
        memmove(&m->items[(i + 1) * m->entry_size], &m->items[i * m->entry_size], (m->len - i) * m->entry_size);
    }
    m->len++;
    memset(&m->items[i * m->entry_size], 0, m->entry_size);
    return &m->items[i * m->entry_size];
}

void sessions_map_remove_at(struct sessions_map *m, size_t i) {
    if (i >= m->len) {
        fault("sessions_map_remove_at: %zu of %zu", i, m->len);
    }
    if (i + 1 < m->len) {
        memmove(&m->items[i * m->entry_size], &m->items[(i + 1) * m->entry_size],
                (m->len - i - 1) * m->entry_size);
    }
    m->len--;
}

bool sessions_map_remove(struct sessions_map *m, const void *key, void *out) {
    bool found;
    size_t i = sessions_map_position(m, key, &found);
    if (!found) {
        return false;
    }
    if (out != nullptr) {
        memcpy(out, &m->items[i * m->entry_size], m->entry_size);
    }
    sessions_map_remove_at(m, i);
    return true;
}

int sessions_map_compare_u32(const void *key, const void *entry) {
    uint32_t k = *(const uint32_t *)key;
    uint32_t e = *(const uint32_t *)entry;
    return (k > e) - (k < e);
}

int sessions_map_compare_u64(const void *key, const void *entry) {
    uint64_t k = *(const uint64_t *)key;
    uint64_t e = *(const uint64_t *)entry;
    return (k > e) - (k < e);
}

int sessions_map_compare_str(const void *key, const void *entry) {
    return str_compare(*(const str *)key, *(const str *)entry);
}
