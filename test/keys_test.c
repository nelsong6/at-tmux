// Key names and a character's key code (keys/mod.rs's and keys/code.rs's tests).
#include <test_harness.h>

#include "sessions/keys.h"

// The name a spelling reads as, printed again, into b.
static str name_of(struct buf *b, str s) {
    buf_clear(b);
    sessions_key_lookup_key(b, sessions_key_lookup_string(s), false);
    return buf_str(b);
}

TEST(names_round_trip) {
    static const char *const names[] = {
        "a",       "C-a",       "M-x",     "C-M-S-W-z",      "F1",
        "M-F1",    "Up",        "C-Up",    "Enter",          "Escape",
        "Tab",     "Space",     "BSpace",  "BTab",           "Win",
        "KP0",     "KPEnter",   "User0",   "User999",        "MouseDown1Pane",
        "WheelUpStatus", "DoubleClick1Border", "TripleClick11StatusDefault", "MouseMovePane", "None",
        "Any",     "\xc3\xa9",  "C-\xc3\xa9", "IC",          "NPage",
        "PPage",   "~",         "C-?",
    };
    struct buf b;
    buf_init(&b, alloc_heap());
    for (size_t i = 0; i < sizeof names / sizeof names[0]; i++) {
        CHECK_STR_EQ(name_of(&b, str_from(names[i])), str_from(names[i]));
    }
    buf_drop(&b);
}

TEST(spellings_read_as_the_key_they_name) {
    struct buf b;
    buf_init(&b, alloc_heap());
    CHECK_STR_EQ(name_of(&b, STR("Insert")), STR("IC"));
    CHECK_STR_EQ(name_of(&b, STR("PgDn")), STR("NPage"));
    CHECK_STR_EQ(name_of(&b, STR("pageup")), STR("PPage"));
    CHECK_STR_EQ(name_of(&b, STR("c-a")), STR("C-a"));
    CHECK_STR_EQ(name_of(&b, STR("^A")), STR("C-a"));
    CHECK_STR_EQ(name_of(&b, STR("^M-x")), STR("C-M-x"));
    CHECK_STR_EQ(name_of(&b, STR("0x41")), STR("A"));
    CHECK_STR_EQ(name_of(&b, STR("0x9")), STR("Tab"));
    CHECK_STR_EQ(name_of(&b, STR("0xe9")), STR("\xc3\xa9"));
    CHECK_STR_EQ(name_of(&b, STR("User5x")), STR("User5"));
    CHECK_STR_EQ(name_of(&b, STR("wheelupPANE")), STR("WheelUpPane"));
    buf_drop(&b);
}

TEST(unknown_names) {
    static const char *const names[] = {"", "X-a", "C-", "User1000", "NoSuchKey", "0xzz", "ab"};
    for (size_t i = 0; i < sizeof names / sizeof names[0]; i++) {
        CHECK_EQ(sessions_key_lookup_string(str_from(names[i])), PLATFORM_KEYC_UNKNOWN);
        platform_key_code k;
        CHECK(!sessions_key_from_name(str_from(names[i]), &k));
    }
    platform_key_code k = 0;
    CHECK(sessions_key_from_name(STR("None"), &k));
    CHECK_EQ(k, PLATFORM_KEYC_NONE);
}

TEST(implied_meta_only_with_meta) {
    CHECK_EQ(sessions_key_lookup_string(STR("F1")), PLATFORM_KEYC_F1);
    CHECK_EQ(sessions_key_lookup_string(STR("M-F1")),
             PLATFORM_KEYC_F1 | PLATFORM_KEYC_IMPLIED_META | PLATFORM_KEYC_META);
    CHECK_EQ(sessions_key_lookup_string(STR("Up")), PLATFORM_KEYC_UP | PLATFORM_KEYC_CURSOR);
}

TEST(flags_and_odd_keys) {
    struct buf b;
    buf_init(&b, alloc_heap());
    sessions_key_lookup_key(&b, PLATFORM_KEYC_F1 | PLATFORM_KEYC_IMPLIED_META | PLATFORM_KEYC_KEYPAD, true);
    CHECK_STR_EQ(buf_str(&b), STR("F1[KI]"));
    buf_clear(&b);
    sessions_key_lookup_key(&b, 'x' | PLATFORM_KEYC_LITERAL, true);
    CHECK_STR_EQ(buf_str(&b), STR("x[L]"));
    buf_clear(&b);
    sessions_key_lookup_key(&b, PLATFORM_KEYC_DOUBLECLICK | PLATFORM_KEYC_CTRL, false);
    struct buf want;
    buf_init(&want, alloc_heap());
    buf_format(&want, "Invalid#%llx", (unsigned long long)(PLATFORM_KEYC_DOUBLECLICK | PLATFORM_KEYC_CTRL));
    CHECK_STR_EQ(buf_str(&b), buf_str(&want));
    buf_drop(&want);
    buf_clear(&b);
    sessions_key_lookup_key(&b, 0, false);
    CHECK_STR_EQ(buf_str(&b), STR("[NUL]"));
    // No UTF-8 size: nothing, as tmux.
    buf_clear(&b);
    sessions_key_lookup_key(&b, 0xe9, false);
    CHECK_STR_EQ(buf_str(&b), STR(""));
    buf_drop(&b);
}

TEST(unicode_packs_as_tmux_does) {
    // é is C3 A9: size 2, width 1 (stored 2), the bytes low end first.
    CHECK_EQ(sessions_key_unicode(0xe9), (2ull << 24) | (2ull << 29) | 0xa9c3);
    uint32_t ch = 0;
    CHECK(sessions_key_unicode_char(sessions_key_unicode(0xe9), &ch));
    CHECK_EQ(ch, 0xe9);
    // 中 is wide.
    CHECK_EQ(sessions_key_unicode(0x4e2d) >> 29, 3);
    CHECK(sessions_key_unicode_char(sessions_key_unicode(0x4e2d), &ch));
    CHECK_EQ(ch, 0x4e2d);
    CHECK(sessions_key_unicode_char(sessions_key_unicode(0x1f600), &ch));
    CHECK_EQ(ch, 0x1f600);
    CHECK(platform_key_is_unicode(sessions_key_unicode(0x1f600)));
    CHECK(!platform_key_is_unicode('a'));
    CHECK(!platform_key_is_unicode(PLATFORM_KEYC_F1));
}
