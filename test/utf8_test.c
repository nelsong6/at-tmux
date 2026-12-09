// UTF-8 characters, widths, vis(3) and combining (utf8.rs's tests).
#include <ammon_test.h>

#include "sessions/utf8.h"

static struct sessions_utf8_data first_of(str s) {
    struct sessions_utf8_list l;
    sessions_utf8_list_init(&l, alloc_heap());
    sessions_utf8_fromcstr(s, &l);
    struct sessions_utf8_data ud = l.items[0];
    sessions_utf8_list_drop(&l);
    return ud;
}

TEST(stored_round_trip) {
    str cases[] = {STR("a"), STR("é"), STR("€"), STR("😀"), STR("🇬🇧"), STR("👍🏽")};
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        str s = cases[i];
        struct sessions_utf8_list l;
        sessions_utf8_list_init(&l, alloc_heap());
        sessions_utf8_fromcstr(s, &l);
        struct sessions_utf8_data one = l.items[0];
        if (l.len > 1) {
            // Combined by the writer; store the whole sequence as one cell would.
            one.size = (uint8_t)s.len;
            memcpy(one.data, s.ptr, s.len);
        }
        sessions_utf8_list_drop(&l);
        sessions_utf8_char uc;
        CHECK(sessions_utf8_from_data(&one, &uc));
        struct sessions_utf8_data back = sessions_utf8_to_data(uc);
        CHECK_STR_EQ(sessions_utf8_bytes(&back), sessions_utf8_bytes(&one));
        CHECK_EQ(back.width, one.width);
    }
    struct sessions_utf8_data x = sessions_utf8_one('x');
    sessions_utf8_char uc;
    CHECK(sessions_utf8_from_data(&x, &uc));
    CHECK_EQ(SESSIONS_UTF8_BUILD_ONE('x'), uc);
}

TEST(widths) {
    CHECK_EQ(sessions_utf8_cstrwidth(STR("abc")), 3);
    CHECK_EQ(sessions_utf8_cstrwidth(STR("世界")), 4);
    CHECK_EQ(sessions_utf8_cstrwidth(STR("😀")), 2);
    CHECK_EQ(sessions_utf8_cstrwidth(STR("\x01" "a\x7f")), 1);
    CHECK_EQ(sessions_utf8_cstrwidth(STR("a\xff" "b")), 2);
    CHECK_EQ(sessions_utf8_codepoint_width(0xe000), 1);
    CHECK_EQ(sessions_utf8_codepoint_width(0x301), 0);
    CHECK_EQ(sessions_utf8_codepoint_width(0x1F1E6), 1);
    CHECK_EQ(sessions_utf8_codepoint_width(0x261D), 2);
}

TEST(width_overrides) {
    str items[] = {STR("U+2603=2"), STR("x=2"), STR("U+0=1"), STR("U+110000=1"), STR("U+41=3"), STR("bad")};
    sessions_utf8_update_width_cache(items, sizeof items / sizeof items[0]);
    CHECK_EQ(sessions_utf8_codepoint_width(0x2603), 2);
    CHECK_EQ(sessions_utf8_codepoint_width('x'), 2);
    CHECK_EQ(sessions_utf8_codepoint_width(0x41), 1);
    sessions_utf8_update_width_cache(nullptr, 0);
    CHECK_EQ(sessions_utf8_codepoint_width('x'), 1);
}

TEST(invalid_sequences) {
    struct sessions_utf8_list v;
    sessions_utf8_list_init(&v, alloc_heap());
    sessions_utf8_fromcstr(STR("a\xc3(b"), &v);
    CHECK_EQ(v.len, 4);
    CHECK_STR_EQ(sessions_utf8_bytes(&v.items[1]), STR("\xc3"));
    sessions_utf8_list_drop(&v);
    CHECK(!sessions_utf8_isvalid(STR("a\xc3(b")));
    CHECK(sessions_utf8_isvalid(STR("é ok")));
    CHECK(!sessions_utf8_isvalid(STR("tab\t")));
    struct buf b;
    buf_init(&b, alloc_heap());
    sessions_utf8_sanitize(&b, STR("a世\x01"));
    CHECK_STR_EQ(buf_str(&b), STR("a___"));
    buf_drop(&b);
}

static void check_vis(const char *file, int line, str src, int flag, str want) {
    struct buf b;
    buf_init(&b, alloc_heap());
    sessions_utf8_strvis(&b, src, flag);
    if (!str_eq(buf_str(&b), want)) {
        ammon_test_fail(file, line, "strvis gave \"%.*s\", want \"%.*s\"", (int)b.len, b.ptr, (int)want.len, want.ptr);
    }
    buf_drop(&b);
}

TEST(vis_encoding) {
    check_vis(__FILE__, __LINE__, STR("a\nb"),
              SESSIONS_VIS_OCTAL | SESSIONS_VIS_CSTYLE | SESSIONS_VIS_TAB | SESSIONS_VIS_NL, STR("a\\nb"));
    check_vis(__FILE__, __LINE__, STR("\x01"), SESSIONS_VIS_OCTAL, STR("\\001"));
    check_vis(__FILE__, __LINE__, STR("\x01"), 0, STR("\\^A"));
    check_vis(__FILE__, __LINE__, STR("\x81"), 0, STR("\\M^A"));
    check_vis(__FILE__, __LINE__, STR("$HOME \"x\""), SESSIONS_VIS_DQ, STR("\\$HOME \\\"x\\\""));
    check_vis(__FILE__, __LINE__, STR("é\\"), 0, STR("é\\\\"));
}

TEST(padding) {
    struct buf b;
    buf_init(&b, alloc_heap());
    sessions_utf8_padcstr(&b, STR("世"), 4);
    CHECK_STR_EQ(buf_str(&b), STR("世  "));
    buf_clear(&b);
    sessions_utf8_rpadcstr(&b, STR("ab"), 4);
    CHECK_STR_EQ(buf_str(&b), STR("  ab"));
    buf_clear(&b);
    sessions_utf8_padcstr(&b, STR("abcde"), 4);
    CHECK_STR_EQ(buf_str(&b), STR("abcde"));
    buf_drop(&b);
}

TEST(combining) {
    struct sessions_utf8_data flag_a = first_of(STR("🇬"));
    struct sessions_utf8_data flag_b = first_of(STR("🇧"));
    CHECK(sessions_utf8_should_combine(&flag_a, &flag_b));
    struct sessions_utf8_data tone = first_of(STR("🏽"));
    struct sessions_utf8_data thumb = first_of(STR("👍"));
    CHECK(sessions_utf8_should_combine(&tone, &thumb));
    CHECK(!sessions_utf8_should_combine(&thumb, &tone));
    struct sessions_utf8_data cho = first_of(STR("ᄀ"));
    struct sessions_utf8_data jung = first_of(STR("ᅡ"));
    CHECK_EQ(sessions_hanguljamo_check_state(&cho, &jung), SESSIONS_HANGULJAMO_COMPOSABLE);
    CHECK_EQ(sessions_hanguljamo_check_state(&jung, &jung), SESSIONS_HANGULJAMO_NOT_COMPOSABLE);
    CHECK_EQ(sessions_hanguljamo_check_state(&jung, &cho), SESSIONS_HANGULJAMO_CHOSEONG);
    struct sessions_utf8_data zwj = first_of(STR("‍"));
    struct sessions_utf8_data vs = first_of(STR("️"));
    CHECK(sessions_utf8_is_zwj(&zwj));
    CHECK(sessions_utf8_is_vs(&vs));
}
