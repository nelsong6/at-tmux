// The objects' ids as text (objects/mod.rs).
#include <ammon_test.h>

#include "sessions/objects.h"

TEST(ids_parse) {
    uint32_t n;
    CHECK(sessions_parse_id(STR("$3"), '$', &n));
    CHECK_EQ(n, 3);
    CHECK(!sessions_parse_id(STR("$"), '$', &n));
    CHECK(!sessions_parse_id(STR("@x"), '@', &n));
    CHECK(!sessions_parse_id(STR("%-1"), '%', &n));
    CHECK(!sessions_parse_id(STR("3"), '$', &n));
}
