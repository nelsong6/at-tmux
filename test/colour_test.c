// Colours, the palette and attributes (colour.rs's tests).
#include <ammon_test.h>

#include "sessions/colour.h"

#define RGB SESSIONS_COLOUR_FLAG_RGB
#define C256 SESSIONS_COLOUR_FLAG_256

TEST(rgb_table_matches_tmux) {
    CHECK_EQ(sessions_colour_rgb_of_256(17), 0x00005f | RGB);
    CHECK_EQ(sessions_colour_rgb_of_256(59), 0x5f5f5f | RGB);
    CHECK_EQ(sessions_colour_rgb_of_256(110), 0x87afd7 | RGB);
    CHECK_EQ(sessions_colour_rgb_of_256(231), 0xffffff | RGB);
    CHECK_EQ(sessions_colour_rgb_of_256(232), 0x080808 | RGB);
    CHECK_EQ(sessions_colour_rgb_of_256(255), 0xeeeeee | RGB);
    CHECK_EQ(sessions_colour_rgb_of_256(7), 0xc0c0c0 | RGB);
}

TEST(names) {
    CHECK_EQ(sessions_colour_fromstring(STR("#ff0080")), sessions_colour_join_rgb(0xff, 0, 0x80));
    CHECK_EQ(sessions_colour_fromstring(STR("#ff008g")), -1);
    CHECK_EQ(sessions_colour_fromstring(STR("colour42")), 42 | C256);
    CHECK_EQ(sessions_colour_fromstring(STR("Color256")), -1);
    CHECK_EQ(sessions_colour_fromstring(STR("brightred")), 91);
    CHECK_EQ(sessions_colour_fromstring(STR("91")), 91);
    CHECK_EQ(sessions_colour_fromstring(STR("Default")), 8);
    CHECK_EQ(sessions_colour_fromstring(STR("AliceBlue")), 0xf0f8ff | RGB);
    CHECK_EQ(sessions_colour_fromstring(STR("yellow4")), 0x8b8b00 | RGB);
    CHECK_EQ(sessions_colour_fromstring(STR("grey50")), sessions_colour_join_rgb(127, 127, 127));
    CHECK_EQ(sessions_colour_fromstring(STR("gray")), 0xbebebe | RGB);
    CHECK_EQ(sessions_colour_fromstring(STR("nosuch")), -1);
    int32_t round_trip[] = {0, 9, 91, 42 | C256, sessions_colour_join_rgb(1, 2, 3)};
    struct buf b;
    buf_init(&b, alloc_heap());
    for (size_t i = 0; i < sizeof round_trip / sizeof round_trip[0]; i++) {
        buf_clear(&b);
        sessions_colour_tostring(&b, round_trip[i]);
        CHECK_EQ(sessions_colour_fromstring(buf_str(&b)), round_trip[i]);
    }
    buf_clear(&b);
    sessions_colour_tostring(&b, -1);
    CHECK_STR_EQ(buf_str(&b), STR("none"));
    buf_drop(&b);
}

TEST(nearest) {
    CHECK_EQ(sessions_colour_find_rgb(0, 0, 0), 16 | C256);
    CHECK_EQ(sessions_colour_find_rgb(0x80, 0x80, 0x80), 244 | C256);
    CHECK_EQ(sessions_colour_find_rgb(0xff, 0, 0), 196 | C256);
}

TEST(x11) {
    CHECK_EQ(sessions_colour_parse_x11(STR("rgb:ff/00/80")), sessions_colour_join_rgb(0xff, 0, 0x80));
    CHECK_EQ(sessions_colour_parse_x11(STR("rgb:ffff/0000/8080")), sessions_colour_join_rgb(0xff, 0, 0x80));
    CHECK_EQ(sessions_colour_parse_x11(STR("#123456")), sessions_colour_join_rgb(0x12, 0x34, 0x56));
    CHECK_EQ(sessions_colour_parse_x11(STR("1,2,3")), sessions_colour_join_rgb(1, 2, 3));
    CHECK_EQ(sessions_colour_parse_x11(STR("cmy:0/1/1")), sessions_colour_join_rgb(255, 0, 0));
    CHECK_EQ(sessions_colour_parse_x11(STR("cmyk:0/0/0/1")), sessions_colour_join_rgb(0, 0, 0));
    CHECK_EQ(sessions_colour_parse_x11(STR(" red ")), sessions_colour_byname(STR("red")));
    CHECK_EQ(sessions_colour_parse_x11(STR("bogus")), -1);
}

TEST(themes) {
    CHECK_EQ(sessions_colour_totheme(0), SESSIONS_THEME_DARK);
    CHECK_EQ(sessions_colour_totheme(97), SESSIONS_THEME_LIGHT);
    CHECK_EQ(sessions_colour_totheme(sessions_colour_join_rgb(200, 200, 200)), SESSIONS_THEME_LIGHT);
    CHECK_EQ(sessions_colour_totheme(8), SESSIONS_THEME_UNKNOWN);
}

TEST(palette) {
    struct sessions_colour_palette p;
    sessions_colour_palette_init(&p, alloc_heap());
    CHECK_EQ(sessions_colour_palette_get(&p, 1), -1);
    CHECK(!sessions_colour_palette_set(&p, 1, -1));
    CHECK(sessions_colour_palette_set(&p, 1, 0x123));
    CHECK_EQ(sessions_colour_palette_get(&p, 1), 0x123);
    CHECK_EQ(sessions_colour_palette_get(&p, 1 | C256), 0x123);
    struct sessions_colour_item items[] = {{2, 5}, {300, 6}};
    sessions_colour_palette_from_option(&p, items, 2);
    CHECK_EQ(sessions_colour_palette_get(&p, 2), 5);
    CHECK_EQ(sessions_colour_palette_get(&p, 91), -1);
    sessions_colour_palette_clear(&p);
    CHECK_EQ(sessions_colour_palette_get(&p, 1), -1);
    CHECK_EQ(sessions_colour_palette_get(&p, 2), 5);
    sessions_colour_palette_drop(&p);
}

TEST(attributes) {
    struct buf b;
    buf_init(&b, alloc_heap());
    sessions_attributes_tostring(&b, 0);
    CHECK_STR_EQ(buf_str(&b), STR("none"));
    buf_clear(&b);
    sessions_attributes_tostring(&b, SESSIONS_ATTR_BRIGHT | SESSIONS_ATTR_CHARSET);
    CHECK_STR_EQ(buf_str(&b), STR("acs,bright"));
    buf_drop(&b);
    uint16_t a;
    CHECK(sessions_attributes_fromstring(STR("bold,italics"), &a));
    CHECK_EQ(a, SESSIONS_ATTR_BRIGHT | SESSIONS_ATTR_ITALICS);
    CHECK(sessions_attributes_fromstring(STR("bold|dim reverse"), &a));
    CHECK_EQ(a, SESSIONS_ATTR_BRIGHT | SESSIONS_ATTR_DIM | SESSIONS_ATTR_REVERSE);
    CHECK(!sessions_attributes_fromstring(STR("bold,"), &a));
    CHECK(sessions_attributes_fromstring(STR("None"), &a));
    CHECK_EQ(a, 0);
    CHECK(!sessions_attributes_fromstring(STR("blah"), &a));
}
