// The ordered map: by id and by name, in key order, through the allocator.
#include <ammon_test.h>

#include "sessions/map.h"

struct by_id {
    uint32_t id;
    int value;
};

struct by_name {
    str name;
    int value;
};

static void put_id(struct sessions_map *m, uint32_t id, int value) {
    bool added;
    struct by_id *e = sessions_map_put(m, &id, &added);
    if (added) {
        e->id = id;
    }
    e->value = value;
}

TEST(ids_append_and_stay_in_order) {
    struct sessions_map m;
    SESSIONS_MAP_INIT(&m, alloc_heap(), struct by_id, sessions_map_compare_u32);
    for (uint32_t id = 0; id < 100; id++) {
        put_id(&m, id, (int)id * 10);
    }
    CHECK_EQ(sessions_map_count(&m), 100);
    for (uint32_t id = 0; id < 100; id++) {
        struct by_id *e = sessions_map_find(&m, &id);
        CHECK(e != nullptr);
        CHECK_EQ(e->value, (int)(id * 10));
    }
    uint32_t missing = 100;
    CHECK(sessions_map_find(&m, &missing) == nullptr);
    sessions_map_drop(&m);
}

TEST(out_of_order_puts_sort_and_a_second_put_finds_the_first) {
    struct sessions_map m;
    SESSIONS_MAP_INIT(&m, alloc_heap(), struct by_id, sessions_map_compare_u32);
    uint32_t ids[] = {50, 7, 99, 7, 0, 23, 50};
    for (size_t i = 0; i < sizeof ids / sizeof ids[0]; i++) {
        put_id(&m, ids[i], (int)i);
    }
    CHECK_EQ(sessions_map_count(&m), 5);
    uint32_t want[] = {0, 7, 23, 50, 99};
    for (size_t i = 0; i < 5; i++) {
        struct by_id *e = sessions_map_at(&m, i);
        CHECK_EQ(e->id, want[i]);
    }
    uint32_t seven = 7;
    CHECK_EQ(((struct by_id *)sessions_map_find(&m, &seven))->value, 3);
    bool found;
    uint32_t between = 30;
    CHECK_EQ(sessions_map_position(&m, &between, &found), 3);
    CHECK(!found);
    sessions_map_drop(&m);
}

TEST(remove_takes_one_out) {
    struct sessions_map m;
    SESSIONS_MAP_INIT(&m, alloc_heap(), struct by_id, sessions_map_compare_u32);
    for (uint32_t id = 1; id <= 5; id++) {
        put_id(&m, id, (int)id);
    }
    uint32_t three = 3;
    struct by_id out = {0};
    CHECK(sessions_map_remove(&m, &three, &out));
    CHECK_EQ(out.value, 3);
    CHECK(!sessions_map_remove(&m, &three, nullptr));
    uint32_t last = 5;
    CHECK(sessions_map_remove(&m, &last, nullptr));
    sessions_map_remove_at(&m, 0);
    CHECK_EQ(sessions_map_count(&m), 2);
    CHECK_EQ(((struct by_id *)sessions_map_at(&m, 0))->id, 2);
    CHECK_EQ(((struct by_id *)sessions_map_at(&m, 1))->id, 4);
    sessions_map_clear(&m);
    CHECK_EQ(sessions_map_count(&m), 0);
    put_id(&m, 9, 9);
    CHECK_EQ(sessions_map_count(&m), 1);
    sessions_map_drop(&m);
}

TEST(names_sort_bytewise) {
    struct sessions_map m;
    SESSIONS_MAP_INIT(&m, alloc_heap(), struct by_name, sessions_map_compare_str);
    str names[] = {STR("main"), STR("b"), STR("a"), STR("ab"), STR("")};
    for (size_t i = 0; i < 5; i++) {
        bool added;
        struct by_name *e = sessions_map_put(&m, &names[i], &added);
        CHECK(added);
        e->name = names[i];
        e->value = (int)i;
    }
    str want[] = {STR(""), STR("a"), STR("ab"), STR("b"), STR("main")};
    for (size_t i = 0; i < 5; i++) {
        CHECK_STR_EQ(((struct by_name *)sessions_map_at(&m, i))->name, want[i]);
    }
    str key = STR("ab");
    CHECK_EQ(((struct by_name *)sessions_map_find(&m, &key))->value, 3);
    sessions_map_drop(&m);
}

TEST(wide_keys) {
    struct entry {
        uint64_t key;
    };
    struct sessions_map m;
    SESSIONS_MAP_INIT(&m, alloc_heap(), struct entry, sessions_map_compare_u64);
    uint64_t keys[] = {UINT64_MAX, 1ull << 40, 3};
    for (size_t i = 0; i < 3; i++) {
        bool added;
        struct entry *e = sessions_map_put(&m, &keys[i], &added);
        e->key = keys[i];
    }
    CHECK_EQ(((struct entry *)sessions_map_at(&m, 0))->key, 3);
    CHECK_EQ(((struct entry *)sessions_map_at(&m, 2))->key, UINT64_MAX);
    sessions_map_drop(&m);
    CHECK_EQ(alloc_live(), 0);
}
