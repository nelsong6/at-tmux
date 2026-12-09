// Sizes (objects/resize.rs): default-size read as sscanf reads it, and when a cell size changed.
#include <ammon_test.h>

#include "sessions/image_kitty.h"
#include "sessions/resize.h"

TEST(default_size_parses_as_sscanf) {
    uint32_t sx;
    uint32_t sy;
    CHECK(sessions_resize_parse_size(STR("80x24"), &sx, &sy));
    CHECK_EQ(sx, 80);
    CHECK_EQ(sy, 24);
    CHECK(sessions_resize_parse_size(STR("200x50x"), &sx, &sy));
    CHECK_EQ(sx, 200);
    CHECK_EQ(sy, 50);
    CHECK(!sessions_resize_parse_size(STR("x24"), &sx, &sy));
    CHECK(!sessions_resize_parse_size(STR("80"), &sx, &sy));
}

TEST(cell_change_needs_a_known_size) {
    CHECK(!sessions_resize_cell_changed(10, 20, 0, 0));
    CHECK(!sessions_resize_cell_changed(0, 0, SESSIONS_DEFAULT_XPIXEL, SESSIONS_DEFAULT_YPIXEL));
    CHECK(sessions_resize_cell_changed(10, 20, 9, 18));
}
