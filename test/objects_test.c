// The objects' ids as text (objects/mod.rs).
#include <test_harness.h>

#include "sessions/core.h"
#include "sessions/objects.h"
#include "sessions/query.h"

TEST(ids_parse) {
    uint32_t n;
    CHECK(sessions_parse_id(STR("$3"), '$', &n));
    CHECK_EQ(n, 3);
    CHECK(!sessions_parse_id(STR("$"), '$', &n));
    CHECK(!sessions_parse_id(STR("@x"), '@', &n));
    CHECK(!sessions_parse_id(STR("%-1"), '%', &n));
    CHECK(!sessions_parse_id(STR("3"), '$', &n));
}

// A piece's process owners, registered on a fresh core (the first starts the list), are asked in
// order until one says the processes are its.
static bool owner_none(const struct sessions_core *core, const uint32_t *pids, size_t count, uint32_t *over) {
    (void)core;
    (void)pids;
    (void)count;
    (void)over;
    return false;
}

static bool owner_of_7(const struct sessions_core *core, const uint32_t *pids, size_t count, uint32_t *over) {
    (void)core;
    for (size_t i = 0; i < count; i++) {
        if (pids[i] == 7) {
            *over = 70;
            return true;
        }
    }
    return false;
}

TEST(process_owners_register_on_a_fresh_core) {
    struct sessions_core *core = sessions_core_new(alloc_heap());
    for (int i = 0; i < 5; i++) {
        sessions_query_process_owner_register(core, owner_none);
    }
    sessions_query_process_owner_register(core, owner_of_7);
    uint32_t pids[] = {3, 7};
    uint32_t over = 0;
    CHECK(sessions_query_process_owner(core, pids, 2, &over));
    EXPECT(over == 70);
    EXPECT(!sessions_query_process_owner(core, pids, 1, &over));
    sessions_core_drop(core);
}
