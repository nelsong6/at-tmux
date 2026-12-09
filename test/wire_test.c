// The move's encoding (wire.rs's tests).
#include <ammon_test.h>

#include "sessions/hyperlinks.h"
#include "sessions/wire.h"

TEST(short_object_reads_zeroes_without_error) {
    struct buf w;
    struct buf outer;
    buf_init(&w, alloc_heap());
    buf_init(&outer, alloc_heap());
    sessions_wire_put_u32(&w, 7);
    sessions_wire_put_obj(&outer, &w);
    struct sessions_wire_reader r = sessions_wire_reader_init(buf_str(&outer));
    struct sessions_wire_reader o = sessions_wire_get_obj(&r);
    CHECK_EQ(sessions_wire_get_u32(&o), 7);
    CHECK_EQ(sessions_wire_get_u32(&o), 0);
    CHECK(!o.error);
    struct sessions_wire_reader bad = sessions_wire_reader_init((str){"\x01\x00", 2});
    CHECK_EQ(sessions_wire_get_u32(&bad), 0);
    CHECK(bad.error);
    buf_drop(&w);
    buf_drop(&outer);
}

TEST(cell_round_trip) {
    struct sessions_hyperlinks *hl = sessions_hyperlinks_new(alloc_heap());
    struct sessions_grid_cell gc = sessions_grid_default_cell;
    struct sessions_utf8_list l;
    sessions_utf8_list_init(&l, alloc_heap());
    sessions_utf8_fromcstr(STR("é"), &l);
    gc.data = l.items[0];
    sessions_utf8_list_drop(&l);
    gc.fg = 0x02000102;
    gc.link = sessions_hyperlinks_put(hl, STR("https://x"), STR("id"));
    struct buf w;
    buf_init(&w, alloc_heap());
    sessions_wire_put_cell(&w, hl, &gc);
    struct sessions_hyperlinks *hl2 = sessions_hyperlinks_new(alloc_heap());
    struct sessions_wire_reader r = sessions_wire_reader_init(buf_str(&w));
    struct sessions_grid_cell back;
    sessions_wire_get_cell(&r, hl2, &back);
    CHECK_STR_EQ(sessions_utf8_bytes(&back.data), sessions_utf8_bytes(&gc.data));
    CHECK_EQ(back.fg, gc.fg);
    struct sessions_hyperlink h;
    sessions_hyperlink_init(&h, alloc_heap());
    CHECK(sessions_hyperlinks_get(hl2, back.link, &h));
    CHECK_STR_EQ(buf_str(&h.uri), STR("https://x"));
    sessions_hyperlink_drop(&h);
    buf_drop(&w);
    sessions_hyperlinks_drop(hl);
    sessions_hyperlinks_drop(hl2);
}
