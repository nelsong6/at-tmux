// Layout strings (objects/layout_custom.rs): the checksum, text to cells and back, bad text.
#include <test_harness.h>

#include "sessions/layout.h"

TEST(checksum_matches_tmux) {
    // A real tmux layout string: "b25d,80x24,0,0,0".
    CHECK_EQ(sessions_layout_checksum(STR("80x24,0,0,0")), 0xb25d);
}

TEST(dumps_and_constructs_round_trip) {
    struct sessions_layout l;
    sessions_layout_init(&l, alloc_heap());
    str text = STR("159x48,0,0{79x48,0,0,1,79x48,80,0[79x24,80,0,2,79x23,80,25,3]}");
    size_t at = 0;
    sessions_cell_id root = sessions_layout_construct(&l, SESSIONS_NO_CELL, text, &at);
    CHECK(root != SESSIONS_NO_CELL);
    CHECK_EQ(at, text.len);
    CHECK_EQ(sessions_layout_count_cells(&l, root), 3);
    CHECK(sessions_layout_check(&l, root));
    // Leaves built from text have no pane yet, so they dump without one.
    struct buf out;
    buf_init(&out, alloc_heap());
    CHECK(sessions_layout_append_text(&l, root, &out));
    CHECK_STR_EQ(buf_str(&out), STR("159x48,0,0{79x48,0,0,79x48,80,0[79x24,80,0,79x23,80,25]}"));
    buf_drop(&out);
    sessions_layout_drop(&l);
}

TEST(bad_text_is_refused) {
    struct sessions_layout l;
    sessions_layout_init(&l, alloc_heap());
    const str bad[] = {STR("x"), STR("80x24"), STR("80x24,0,0{"), STR("80x24,0,0{1x1,0,0]")};
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        size_t at = 0;
        CHECK_EQ(sessions_layout_construct(&l, SESSIONS_NO_CELL, bad[i], &at), SESSIONS_NO_CELL);
    }
    sessions_layout_drop(&l);
}
