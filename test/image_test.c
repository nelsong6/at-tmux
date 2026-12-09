// A screen's images (image.rs's tests).
#include <ammon_test.h>

#include "sessions/image.h"
#include "sessions/wire.h"

// An image of cols by rows cells at 1x6 pixels a cell.
static struct sessions_sixel_image image(uint32_t cols, uint32_t rows) {
    struct buf data;
    buf_init(&data, alloc_heap());
    buf_put(&data, STR("q#0;2;100;0;0"));
    for (uint32_t r = 0; r < rows; r++) {
        if (r > 0) {
            buf_put_byte(&data, '-');
        }
        buf_format(&data, "!%u~", cols);
    }
    struct sessions_sixel_image si;
    if (!sessions_sixel_parse(alloc_heap(), buf_str(&data), 0, 1, 6, &si)) {
        fault("test image doesn't parse");
    }
    buf_drop(&data);
    return si;
}

// Whether the dropped pictures queued since the last call hold id. The queue is process-wide.
static bool dropped(uint32_t id) {
    uint32_t *ids;
    size_t n = sessions_take_dropped_pictures(alloc_heap(), &ids);
    bool found = false;
    for (size_t i = 0; i < n; i++) {
        if (ids[i] == id) {
            found = true;
        }
    }
    ALLOC_DROP(alloc_heap(), ids, n);
    return found;
}

static void check_fallback(const char *file, int line, uint32_t sx, uint32_t sy, str want) {
    struct buf b;
    buf_init(&b, alloc_heap());
    sessions_image_fallback(sx, sy, &b);
    if (!str_eq(buf_str(&b), want)) {
        ammon_test_fail(file, line, "fallback is \"%.*s\", want \"%.*s\"", (int)b.len, b.ptr, (int)want.len,
                        want.ptr);
    }
    buf_drop(&b);
}

TEST(fallback_text) {
    check_fallback(__FILE__, __LINE__, 3, 2, STR("SIXEL IMAGE (3x2)\r\n+++\r\n"));
    check_fallback(__FILE__, __LINE__, 24, 1, STR("SIXEL IMAGE (24x1)++++++\r\n"));
}

TEST(store_evicts_sixel_before_placed) {
    struct sessions_images ims;
    sessions_images_init(&ims, alloc_heap());
    bool replaced;
    (void)sessions_images_place(&ims, image(1, 1), 0, 0, 7, 0, &replaced);
    for (uint32_t i = 0; i < 20; i++) {
        (void)sessions_images_store(&ims, image(1, 1), i, 1);
    }
    CHECK_EQ(ims.images.len, 20);
    CHECK(ims.images.items[0].placed);
    CHECK_EQ(ims.images.items[1].px, 1);
    sessions_images_drop(&ims);
}

TEST(rows_and_clears) {
    struct sessions_images ims;
    sessions_images_init(&ims, alloc_heap());
    bool replaced;
    (void)sessions_images_store(&ims, image(2, 2), 0, 0);
    (void)sessions_images_place(&ims, image(2, 2), 5, 0, 3, 0, &replaced);
    CHECK(sessions_images_check_line(&ims, 1, 1));
    CHECK_EQ(ims.images.len, 1);
    // Cells beside the placed image leave it alone; its own cells redraw it.
    CHECK(!sessions_images_check_cells(&ims, 0, 0, 2, 1));
    CHECK(sessions_images_check_cells(&ims, 5, 0, 2, 1));
    CHECK_EQ(ims.images.len, 1);
    CHECK(sessions_images_move_rows(&ims, 0, 10, 2));
    CHECK_EQ(ims.images.items[0].py, 2);
    CHECK(sessions_images_move_rows(&ims, 0, 3, 1));
    CHECK_EQ(ims.images.len, 0);
    (void)sessions_images_place(&ims, image(1, 1), 0, 0, 3, 0, &replaced);
    CHECK(!replaced);
    (void)sessions_images_place(&ims, image(1, 1), 0, 0, 3, 0, &replaced);
    CHECK(replaced);
    CHECK(sessions_images_clear(&ims));
    CHECK_EQ(ims.images.len, 1);
    CHECK(sessions_images_delete(&ims, false, 3));
    CHECK_EQ(ims.images.len, 0);
    sessions_images_drop(&ims);
}

TEST(scroll_cuts) {
    struct sessions_images ims;
    sessions_images_init(&ims, alloc_heap());
    (void)sessions_images_store(&ims, image(1, 3), 0, 1);
    CHECK(sessions_images_scroll_up(&ims, 2));
    CHECK_EQ(ims.images.items[0].py, 0);
    CHECK_EQ(ims.images.items[0].sy, 2);
    CHECK(sessions_images_scroll_up(&ims, 5));
    CHECK_EQ(ims.images.len, 0);
    sessions_images_drop(&ims);
}

TEST(alternate_screen_keeps_its_own) {
    struct sessions_images ims;
    sessions_images_init(&ims, alloc_heap());
    (void)sessions_images_store(&ims, image(1, 1), 0, 0);
    sessions_images_save(&ims);
    (void)sessions_images_store(&ims, image(1, 1), 1, 1);
    sessions_images_restore(&ims);
    CHECK_EQ(ims.images.len, 1);
    CHECK_EQ(ims.images.items[0].px, 0);
    sessions_images_drop(&ims);
}

TEST(virtual_and_dropped) {
    struct sessions_images ims;
    sessions_images_init(&ims, alloc_heap());
    static const uint8_t px[] = {1, 2, 3};
    CHECK(!sessions_images_virtual_place(&ims, image(2, 1), 9, px, sizeof px, 1, 1, 3, 2, 1));
    uint32_t first = ims.virtual_images.items[0].at_id;
    CHECK(sessions_images_virtual_place(&ims, image(2, 1), 9, nullptr, 0, 0, 0, 0, 0, 0));
    // The queue is process-wide and tests may run at once: look for ours.
    CHECK(dropped(first));
    uint32_t second = ims.virtual_images.items[0].at_id;
    CHECK(sessions_images_virtual_delete(&ims, true, 0));
    CHECK(dropped(second));
    struct sessions_images kept;
    sessions_images_init(&kept, alloc_heap());
    (void)sessions_images_store(&kept, image(1, 1), 0, 0);
    CHECK(sessions_image_ensure_pixels(&kept.images.items[0]));
    uint32_t third = kept.images.items[0].at_id;
    sessions_images_drop(&kept);
    CHECK(dropped(third));
    sessions_images_drop(&ims);
}

TEST(move_round_trip) {
    struct sessions_images ims;
    sessions_images_init(&ims, alloc_heap());
    bool replaced;
    (void)sessions_images_store(&ims, image(2, 1), 1, 2);
    CHECK(sessions_image_ensure_pixels(&ims.images.items[0]));
    (void)sessions_images_place(&ims, image(1, 1), 3, 0, 4, 5, &replaced);
    static const uint8_t px[] = {9, 9, 9};
    (void)sessions_images_virtual_place(&ims, image(1, 1), 8, px, sizeof px, 1, 1, 3, 1, 1);
    struct buf ids;
    struct buf o;
    struct buf pixels;
    buf_init(&ids, alloc_heap());
    buf_init(&o, alloc_heap());
    buf_init(&pixels, alloc_heap());
    sessions_images_upgrade_save(&ims, &ids, &o);
    sessions_images_upgrade_save_pixels(&ims, &pixels);
    struct buf a;
    struct buf b;
    struct buf c;
    buf_init(&a, alloc_heap());
    buf_init(&b, alloc_heap());
    buf_init(&c, alloc_heap());
    sessions_wire_put_obj(&a, &o);
    sessions_wire_put_obj(&b, &pixels);
    sessions_wire_put_obj(&c, &ids);

    struct sessions_images back;
    sessions_images_init(&back, alloc_heap());
    struct sessions_wire_reader ra = sessions_wire_reader_init(buf_str(&a));
    struct sessions_image_slot *slots;
    size_t nslots = sessions_images_upgrade_restore(&back, &ra, &slots);
    struct sessions_wire_reader rb = sessions_wire_reader_init(buf_str(&b));
    sessions_images_upgrade_restore_pixels(&back, &rb);
    struct sessions_wire_reader rc = sessions_wire_reader_init(buf_str(&c));
    sessions_images_upgrade_restore_ids(&back, &rc, slots, nslots);
    CHECK(!ra.error && !rb.error && !rc.error);
    CHECK_EQ(back.images.len, 2);
    CHECK(sessions_sixel_lines_eq(&back.images.items[0].data, &ims.images.items[0].data));
    CHECK_EQ(back.images.items[0].at_id, ims.images.items[0].at_id);
    CHECK(back.images.items[0].has_pixels);
    CHECK_BYTES_EQ(back.images.items[0].pixels, back.images.items[0].npixels, ims.images.items[0].pixels,
                   ims.images.items[0].npixels);
    CHECK(back.images.items[1].placed);
    CHECK_EQ(back.images.items[1].id, 4);
    CHECK_EQ(back.images.items[1].placement, 5);
    CHECK(back.virtual_images.items[0].has_pixels);
    CHECK_BYTES_EQ(back.virtual_images.items[0].pixels, back.virtual_images.items[0].npixels, px, sizeof px);

    ALLOC_DROP(alloc_heap(), slots, nslots);
    sessions_images_drop(&back);
    sessions_images_drop(&ims);
    buf_drop(&a);
    buf_drop(&b);
    buf_drop(&c);
    buf_drop(&ids);
    buf_drop(&o);
    buf_drop(&pixels);
}
