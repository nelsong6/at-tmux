// The preset layouts' names (objects/layout_set.rs).
#include <test_harness.h>

#include "sessions/layout.h"

TEST(names_and_prefixes) {
    uint32_t n;
    CHECK(sessions_layout_set_lookup(STR("tiled"), &n));
    CHECK_EQ(n, 6);
    CHECK(sessions_layout_set_lookup(STR("even-v"), &n));
    CHECK_EQ(n, 1);
    CHECK(sessions_layout_set_lookup(STR("main-horizontal"), &n));
    CHECK_EQ(n, 2);
    // Ambiguous.
    CHECK(!sessions_layout_set_lookup(STR("main"), &n));
    CHECK(!sessions_layout_set_lookup(STR("nope"), &n));
}
