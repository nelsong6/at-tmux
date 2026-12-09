// The ordered map that stands in for the Rust's BTreeMap (ORD-253): entries kept sorted by key in
// one array, found by binary search. tmux has hundreds of objects at most, and ids only grow, so a
// put by id is an append.
//
// An entry is a struct whose key comes first: { uint32_t id; struct pane *pane; } by id, or
// { str name; ... } by name. The map compares a key with an entry by the function it was made
// with; sessions_map_compare_u32, _u64 and _str compare a key of that type with an entry's first
// member. A pointer to an entry is good until the map next changes.
#ifndef SESSIONS_MAP_H
#define SESSIONS_MAP_H

#include "base.h"

// <0, 0 or >0 as key sorts before, with or after entry's key.
typedef int sessions_map_compare(const void *key, const void *entry);

struct sessions_map {
    struct allocator *a;
    unsigned char *items;
    size_t len;
    size_t cap;
    size_t entry_size;
    size_t entry_align;
    sessions_map_compare *compare;
};

void sessions_map_init(struct sessions_map *m, struct allocator *a, size_t entry_size, size_t entry_align,
                       sessions_map_compare *compare);
#define SESSIONS_MAP_INIT(m, a, type, compare) sessions_map_init((m), (a), sizeof(type), alignof(type), (compare))
// Gives back the array. What an entry owns is its owner's to drop first.
void sessions_map_drop(struct sessions_map *m);
// Empty again, keeping its memory.
void sessions_map_clear(struct sessions_map *m);

size_t sessions_map_count(const struct sessions_map *m);
// The ith entry in key order.
void *sessions_map_at(const struct sessions_map *m, size_t i);
// Where key's entry is, or would go: the first entry not before it. *found says whether it is key's.
size_t sessions_map_position(const struct sessions_map *m, const void *key, bool *found);
// key's entry, or nullptr.
void *sessions_map_find(const struct sessions_map *m, const void *key);
// key's entry: the one there, or a new one, zeroed, put in key's place (*added says which). The
// caller fills a new entry, its key first.
void *sessions_map_put(struct sessions_map *m, const void *key, bool *added);
// Takes key's entry out, copying it to out (when not nullptr) first. False when there is none.
bool sessions_map_remove(struct sessions_map *m, const void *key, void *out);
// Takes the ith entry out.
void sessions_map_remove_at(struct sessions_map *m, size_t i);

// A key of uint32_t, uint64_t or str against an entry whose first member is one.
int sessions_map_compare_u32(const void *key, const void *entry);
int sessions_map_compare_u64(const void *key, const void *entry);
int sessions_map_compare_str(const void *key, const void *entry);

#endif
