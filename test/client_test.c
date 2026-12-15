// A client's overlay ranges, its parts and printing to it (server/client.rs's tests).
#include <test_harness.h>

#include "sessions/client.h"
#include "sessions/pieces.h"
#include "sessions/server.h"

// A range's count and its first two ranges, as one check.
static bool ranges_are(const struct sessions_visible_ranges *r, size_t count, uint32_t px0, uint32_t nx0, uint32_t px1,
                       uint32_t nx1) {
    if (r->count != count) {
        return false;
    }
    if (count >= 1 && (r->ranges[0].px != px0 || r->ranges[0].nx != nx0)) {
        return false;
    }
    return count < 2 || (r->ranges[1].px == px1 && r->ranges[1].nx == nx1);
}

TEST(an_overlay_leaves_both_sides_of_its_rows) {
    struct sessions_visible_ranges r;
    // Not on its rows: the whole range.
    sessions_overlay_range(10, 5, 20, 4, 0, 2, 80, &r);
    CHECK(ranges_are(&r, 1, 0, 80, 0, 0));
    sessions_overlay_range(10, 5, 20, 4, 0, 9, 80, &r);
    CHECK(ranges_are(&r, 1, 0, 80, 0, 0));
    // On them: left of it and right of it.
    sessions_overlay_range(10, 5, 20, 4, 0, 6, 80, &r);
    CHECK(ranges_are(&r, 2, 0, 10, 30, 50));
    // A range inside it: nothing.
    sessions_overlay_range(10, 5, 20, 4, 12, 6, 5, &r);
    CHECK(sessions_visible_ranges_empty(&r));
    // Starting inside, ending past it.
    sessions_overlay_range(10, 5, 20, 4, 25, 6, 10, &r);
    CHECK(ranges_are(&r, 2, 0, 0, 30, 5));
}

struct status_part {
    uint32_t n;
};

static const struct sessions_piece_type STATUS_PART = SESSIONS_PIECE_TYPE(struct status_part, nullptr, nullptr);

TEST(parts_hold_each_areas_state_by_type) {
    struct allocator *a = alloc_heap();
    struct sessions_pieces p;
    sessions_pieces_init(&p);
    CHECK(sessions_pieces_get(&p, &STATUS_PART) == nullptr);
    ((struct status_part *)sessions_pieces_entry(a, &p, &STATUS_PART))->n = 3;
    CHECK_EQ(((const struct status_part *)sessions_pieces_get(&p, &STATUS_PART))->n, 3u);
    struct status_part out = {0};
    CHECK(sessions_pieces_remove(a, &p, &STATUS_PART, &out));
    CHECK_EQ(out.n, 3u);
    CHECK(sessions_pieces_get(&p, &STATUS_PART) == nullptr);
    sessions_pieces_drop(a, &p);
}

// What printing unparsed text shows.
static void check_stravis(str in, str want) {
    struct buf out;
    buf_init(&out, alloc_heap());
    sessions_client_stravis_noslash(in, &out);
    CHECK_STR_EQ(buf_str(&out), want);
    buf_drop(&out);
}

TEST(printing_unparsed_keeps_utf8_and_backslashes) {
    check_stravis(STR("a\\b\x1b" "c"), STR("a\\b\\033c"));
    check_stravis(STR("\xc3\xa9\n"), STR("\xc3\xa9\\n"));
}
