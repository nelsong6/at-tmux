// What sessions gives where its own calendar, UTF-8 and hex reading moved onto ix/base (base/dates.h,
// base/utf8.h, base/codec.h, base/ascii.h): the same text as before the move, on the edges each
// copy handled (a year's ISO week, before 1970, a leap day, a zone's offset, a byte that is not
// UTF-8, a cut inside a character).
#include <test_harness.h>

#include "sessions/commands.h"
#include "sessions/fnmatch.h"
#include "sessions/format_draw.h"
#include "sessions/format_time.h"
#include "sessions/keys.h"

static const struct {
    int64_t t;
    int64_t offset;
    const char *want;
} times[] = {
    {1798804800, 0, "Fri Friday Jan January 001 00 00 5 5 2027-01-01 12:00:00 2026 26 53"},
    {1735560000, 0, "Mon Monday Dec December 365 52 53 1 1 2024-12-30 12:00:00 2025 25 01"},
    {1609675200, 0, "Sun Sunday Jan January 003 01 00 7 0 2021-01-03 12:00:00 2020 20 53"},
    {1797681600, 0, "Sat Saturday Dec December 353 50 50 6 6 2026-12-19 12:00:00 2026 26 51"},
    {-3600, 0, "Wed Wednesday Dec December 365 52 52 3 3 1969-12-31 23:00:00 1970 70 01"},
    {1709208000, 0, "Thu Thursday Feb February 060 08 09 4 4 2024-02-29 12:00:00 2024 24 09"},
    {1798772400, -28800, "Thu Thursday Dec December 365 52 52 4 4 2026-12-31 19:00:00 2026 26 53"},
};

TEST(strftime_gives_the_calendar_it_gave) {
    struct buf out;
    buf_init(&out, alloc_heap());
    for (size_t i = 0; i < sizeof times / sizeof times[0]; i++) {
        struct sessions_tm tm = sessions_tm_broken_down(times[i].t, times[i].offset, false, STR(""));
        buf_clear(&out);
        sessions_strftime(STR("%a %A %b %B %j %U %W %u %w %Y-%m-%d %H:%M:%S %G %g %V"), &tm, &out);
        CHECK_STR_EQ(buf_str(&out), str_from(times[i].want));
        CHECK_EQ(tm.epoch, times[i].t);
        CHECK_EQ(tm.gmtoff, times[i].offset);
    }
    struct sessions_tm tm = sessions_tm_broken_down(1798804800, 0, false, STR(""));
    CHECK_EQ(tm.yday, 0);
    CHECK_EQ(tm.wday, 5);
    buf_clear(&out);
    sessions_ctime(&tm, &out);
    CHECK_STR_EQ(buf_str(&out), STR("Fri Jan  1 12:00:00 2027"));
    buf_drop(&out);
}

static void key_name_of(const char *name, struct buf *out) {
    buf_clear(out);
    platform_key_code key = sessions_key_lookup_string(str_from(name));
    if (key == PLATFORM_KEYC_UNKNOWN) {
        buf_put(out, STR("(unknown)"));
        return;
    }
    sessions_key_name(out, key);
}

TEST(key_names_read_and_write_utf8_as_they_did) {
    struct buf out;
    buf_init(&out, alloc_heap());
    key_name_of("\xc3\xa9", &out);
    CHECK_STR_EQ(buf_str(&out), STR("\xc3\xa9"));
    key_name_of("C-M-\xe6\xbc\xa2", &out);
    CHECK_STR_EQ(buf_str(&out), STR("C-M-\xe6\xbc\xa2"));
    key_name_of("\xf0\x9f\x98\x80", &out);
    CHECK_STR_EQ(buf_str(&out), STR("\xf0\x9f\x98\x80"));
    key_name_of("0xe9", &out);
    CHECK_STR_EQ(buf_str(&out), STR("\xc3\xa9"));
    // A lone lead byte, a surrogate, an overlong form and a byte past U+10FFFF are no key.
    key_name_of("\xc3", &out);
    CHECK_STR_EQ(buf_str(&out), STR("(unknown)"));
    key_name_of("\xed\xa0\x80", &out);
    CHECK_STR_EQ(buf_str(&out), STR("(unknown)"));
    key_name_of("\xc1\x81", &out);
    CHECK_STR_EQ(buf_str(&out), STR("(unknown)"));
    key_name_of("\xf5\x80\x80\x80", &out);
    CHECK_STR_EQ(buf_str(&out), STR("(unknown)"));
    // Names in any case.
    CHECK_EQ(sessions_key_lookup_string(STR("NONE")), PLATFORM_KEYC_NONE);
    CHECK_EQ(sessions_key_lookup_string(STR("f1")), sessions_key_lookup_string(STR("F1")));
    key_name_of("pPaGe", &out);
    CHECK_STR_EQ(buf_str(&out), STR("PPage"));
    key_name_of("^A", &out);
    CHECK_STR_EQ(buf_str(&out), STR("C-a"));
    buf_drop(&out);
}

TEST(fnmatch_reads_characters_as_it_did) {
    CHECK(sessions_fnmatch(STR("*\xc3\xa9?"), STR("a\xc3\xa9" "b"), false));
    CHECK(sessions_fnmatch(STR("?"), STR("\xe6\xbc\xa2"), false));
    CHECK(sessions_fnmatch(STR("[\xc3\xa0-\xc3\xa4]"), STR("\xc3\xa2"), false));
    CHECK(!sessions_fnmatch(STR("[\xc3\xa0-\xc3\xa4]"), STR("\xc3\xa9"), false));
    // A byte that starts nothing is one character.
    CHECK(sessions_fnmatch(STR("?"), STR("\xff"), false));
    CHECK(sessions_fnmatch(STR("a?b"), STR("a\xc3" "b"), false));
    CHECK(sessions_fnmatch(STR("\xc3\x89*"), STR("\xc3\x89t\xc3\xa9"), true));
}

TEST(format_widths_count_characters_as_they_did) {
    CHECK_EQ(sessions_format_width(STR("a\xc3\xa9\xe6\xbc\xa2")), 4);
    // Bytes that aren't UTF-8 have no width: a lone byte, an overlong form, a surrogate.
    CHECK_EQ(sessions_format_width(STR("\xff")), 0);
    CHECK_EQ(sessions_format_width(STR("\xe0\x80\x80" "a")), 1);
    CHECK_EQ(sessions_format_width(STR("\xed\xa0\x80" "ab")), 2);
    CHECK_EQ(sessions_format_width(STR("\xe6\xbc")), 0);
}

TEST(a_long_command_name_is_cut_on_a_character) {
    struct buf out;
    buf_init(&out, alloc_heap());
    // 46 bytes, then an é across the cut at 47.
    str name = STR("aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\xc3\xa9" "bbbbb");
    sessions_palette_cut_name(name, &out);
    CHECK_STR_EQ(buf_str(&out), STR("aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\xe2\x80\xa6"));
    buf_clear(&out);
    sessions_palette_cut_name(STR("short"), &out);
    CHECK_STR_EQ(buf_str(&out), STR("short"));
    buf_drop(&out);
}
