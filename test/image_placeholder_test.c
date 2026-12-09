// Unicode placeholders (image/placeholder.rs's tests).
#include <ammon_test.h>

#include "sessions/colour.h"
#include "sessions/image_placeholder.h"

static struct sessions_grid_cell cell(str s, int32_t fg) {
    struct sessions_grid_cell gc = sessions_grid_default_cell;
    struct sessions_utf8_data ud = {0};
    memcpy(ud.data, s.ptr, s.len);
    ud.size = (uint8_t)s.len;
    ud.width = 1;
    gc.data = ud;
    gc.fg = fg;
    return gc;
}

TEST(placeholders) {
    struct sessions_image_placeholder p;
    // U+10EEEE, then U+0305 and U+030D.
    struct sessions_grid_cell full = cell(STR("\xf4\x8e\xbb\xae\xcc\x85\xcc\x8d"), 7 | SESSIONS_COLOUR_FLAG_256);
    CHECK(sessions_image_placeholder_cell(&full, &p));
    CHECK_EQ(p.id, 7);
    CHECK_EQ(p.row, 0);
    CHECK_EQ(p.col, 1);
    CHECK(p.complete);
    struct sessions_grid_cell partial = cell(STR("\xf4\x8e\xbb\xae\xcc\x85"), 0x02000005);
    CHECK(sessions_image_placeholder_cell(&partial, &p));
    CHECK(!p.complete);
    CHECK_EQ(p.id, 5);
    struct sessions_grid_cell x = cell(STR("x"), 1);
    CHECK(!sessions_image_placeholder_cell(&x, &p));
    struct sessions_grid_cell blank = sessions_image_placeholder_blank(&full);
    CHECK_STR_EQ(sessions_utf8_bytes(&blank.data), STR(" "));
    CHECK_EQ(blank.fg, 8);
}
