// Sixel images (image/sixel.rs's tests).
#include <ammon_test.h>

#include "sessions/image_sixel.h"

#include <string.h>

static bool parse(str data, uint32_t xpixel, uint32_t ypixel, struct sessions_sixel_image *out) {
    return sessions_sixel_parse(alloc_heap(), data, 0, xpixel, ypixel, out);
}

static bool parses(str data) {
    struct sessions_sixel_image si;
    if (!parse(data, 1, 1, &si)) {
        return false;
    }
    sessions_sixel_drop(&si);
    return true;
}

TEST(parse_and_print_round_trip) {
    // Two colours: a 4x6 red block then 2 columns of green below, with raster attributes.
    struct sessions_sixel_image si;
    CHECK(parse(STR("q\"1;1;4;12#0;2;100;0;0#1;2;0;100;0#0!4~-#1~~"), 2, 6, &si));
    CHECK_EQ(si.x, 4);
    CHECK_EQ(si.y, 12);
    uint32_t cx;
    uint32_t cy;
    sessions_sixel_size_in_cells(&si, &cx, &cy);
    CHECK_EQ(cx, 2);
    CHECK_EQ(cy, 2);
    CHECK_EQ(sessions_sixel_get_pixel(&si, 3, 5), 1);
    CHECK_EQ(sessions_sixel_get_pixel(&si, 1, 6), 2);
    CHECK_EQ(sessions_sixel_get_pixel(&si, 3, 6), 0);
    struct buf out;
    buf_init(&out, alloc_heap());
    CHECK(sessions_sixel_print(&si, nullptr, &out));
    str text = buf_str(&out);
    CHECK(str_starts_with(text, STR("\x1bP0;0q\"1;1;4;12#0;2;100;0;0#1;2;0;100;0")));
    CHECK(str_ends_with(text, STR("\x1b\\")));
    // Printing then parsing gives the same pixels.
    size_t q = str_find(text, STR("q"));
    struct sessions_sixel_image back;
    CHECK(parse(str_slice(text, q, text.len - q - 2), 2, 6, &back));
    CHECK(sessions_sixel_lines_eq(&back, &si));
    CHECK(sessions_sixel_colours_eq(&back, &si));
    sessions_sixel_drop(&back);
    buf_drop(&out);
    sessions_sixel_drop(&si);
}

TEST(bad_images) {
    CHECK(!parses(STR("q")));
    CHECK(!parses(STR("x~")));
    CHECK(!parses(STR("q#1;3;0;0;0~")));
    CHECK(!parses(STR("q!0~")));
    CHECK(!parses(STR("q!10001~")));
    CHECK(!parses(STR("q\"1;1;10001;1~")));
    CHECK(parses(STR("q\x80~")));
    CHECK(!parses(STR("q ~")));
}

TEST(scaling) {
    struct sessions_sixel_image si;
    CHECK(parse(STR("q#0;2;100;0;0!8~-!8~"), 4, 6, &si));
    uint32_t cx;
    uint32_t cy;
    sessions_sixel_size_in_cells(&si, &cx, &cy);
    CHECK_EQ(cx, 2);
    CHECK_EQ(cy, 2);
    struct sessions_sixel_image half;
    CHECK(sessions_sixel_scale(&si, 2, 3, 0, 0, 2, 2, true, &half));
    CHECK_EQ(half.x, 4);
    CHECK_EQ(half.y, 6);
    CHECK(sessions_sixel_colours_eq(&half, &si));
    struct sessions_sixel_image bottom;
    CHECK(sessions_sixel_scale(&si, 0, 0, 0, 1, 2, 1, false, &bottom));
    CHECK_EQ(bottom.x, 8);
    CHECK_EQ(bottom.y, 6);
    CHECK_EQ(bottom.ncolours, 0);
    struct sessions_sixel_image none;
    CHECK(!sessions_sixel_scale(&si, 0, 0, 2, 0, 1, 1, true, &none));
    sessions_sixel_drop(&bottom);
    sessions_sixel_drop(&half);
    sessions_sixel_drop(&si);
}

TEST(pixels_round_trip) {
    uint8_t px[3 * 2 * 4];
    for (size_t i = 0; i < 6; i++) {
        px[i * 4] = i % 2 == 0 ? 255 : 0;
        px[i * 4 + 1] = 0;
        px[i * 4 + 2] = 0;
        px[i * 4 + 3] = i == 5 ? 0 : 255;
    }
    struct sessions_sixel_image si;
    CHECK(sessions_sixel_from_pixels(alloc_heap(), px, sizeof px, 3, 2, 4, 1, 1, &si));
    CHECK_EQ(si.used_colours, 2);
    uint8_t *back;
    size_t len;
    CHECK(sessions_sixel_to_pixels(&si, &back, &len));
    CHECK_EQ(si.x, 3);
    CHECK_EQ(si.y, 2);
    CHECK_EQ(len, 24);
    CHECK_BYTES_EQ(back, 4, ((uint8_t[]){255, 0, 0, 255}), 4);
    CHECK_BYTES_EQ(&back[4], 4, ((uint8_t[]){0, 0, 0, 255}), 4);
    CHECK_EQ(back[5 * 4 + 3], 0);
    ALLOC_DROP(si.a, back, len);
    sessions_sixel_drop(&si);
}

TEST(hls_registers) {
    CHECK(!parses(STR("#0;1;120;50;100~")));
    struct sessions_sixel_image si;
    CHECK(parse(STR("q#0;1;120;50;100~"), 1, 1, &si));
    // Sixel hue 120 is red.
    uint8_t rgb[3];
    sessions_sixel_register_rgb(&si, 0, rgb);
    CHECK_BYTES_EQ(rgb, 3, ((uint8_t[]){255, 0, 0}), 3);
    sessions_sixel_register_rgb(&si, 5, rgb);
    CHECK_BYTES_EQ(rgb, 3, ((uint8_t[]){51, 204, 204}), 3);
    sessions_sixel_drop(&si);
}
