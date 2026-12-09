// A terminal's description (term.rs's tests).
#include <ammon_test.h>

#include "sessions/term.h"

static bool unvis_is(str in, str want) {
    struct buf out;
    buf_init(&out, alloc_heap());
    bool ok = sessions_term_strunvis(in, &out) && str_eq(buf_str(&out), want);
    buf_drop(&out);
    return ok;
}

static bool unvis_fails(str in) {
    struct buf out;
    buf_init(&out, alloc_heap());
    bool failed = !sessions_term_strunvis(in, &out) && out.len == 0;
    buf_drop(&out);
    return failed;
}

TEST(unvis_decodes_as_the_c_did) {
    CHECK(unvis_is(STR("\\E[?2004h"), STR("\x1b[?2004h")));
    CHECK(unvis_is(STR("\\a\\n\\t\\s\\\\"), STR("\x07\n\t \\")));
    CHECK(unvis_is(STR("\\033x\\0"), (str){"\x1bx\0", 3}));
    CHECK(unvis_is(STR("\\^G\\^?"), STR("\x07\x7f")));
    CHECK(unvis_is(STR("\\M-a"), STR("\xe1")));
    CHECK(unvis_fails(STR("\\q")));
    CHECK(unvis_fails(STR("ab\\")));
}

TEST(override_items_split_at_single_colons) {
    str s = STR("xterm*:Ms=a::b:Tc");
    size_t at = 0;
    struct buf item;
    buf_init(&item, alloc_heap());
    CHECK(sessions_term_override_next(s, &at, &item));
    CHECK(str_eq(buf_str(&item), STR("xterm*")));
    buf_clear(&item);
    CHECK(sessions_term_override_next(s, &at, &item));
    CHECK(str_eq(buf_str(&item), STR("Ms=a:b")));
    buf_clear(&item);
    CHECK(sessions_term_override_next(s, &at, &item));
    CHECK(str_eq(buf_str(&item), STR("Tc")));
    buf_clear(&item);
    CHECK(!sessions_term_override_next(s, &at, &item));
    buf_drop(&item);
}

static bool strip_is(str in, str want) {
    struct buf out;
    buf_init(&out, alloc_heap());
    sessions_term_strip(in, &out);
    bool same = str_eq(buf_str(&out), want);
    buf_drop(&out);
    return same;
}

TEST(padding_is_stripped) {
    CHECK(strip_is(STR("\x1b[H$<5>\x1b[2J"), STR("\x1b[H\x1b[2J")));
    CHECK(strip_is(STR("abc$<5"), STR("abc")));
}

// The built-in terminal, described with these options' items.
static int32_t term_builtin(struct sessions_term *term, const char *const *overrides, size_t no,
                            const char *const *features, size_t nf) {
    struct platform_buf_list caps;
    platform_buf_list_init(&caps, alloc_heap());
    sessions_term_read_list(STR("ordos-256color"), &caps);
    struct platform_buf_list o;
    platform_buf_list_init(&o, alloc_heap());
    for (size_t i = 0; i < no; i++) {
        platform_buf_list_push(&o, str_from(overrides[i]));
    }
    struct platform_buf_list f;
    platform_buf_list_init(&f, alloc_heap());
    for (size_t i = 0; i < nf; i++) {
        platform_buf_list_push(&f, str_from(features[i]));
    }
    struct sessions_term_options opts = {&f, &o, {"", 0}, false};
    int32_t feat = 0;
    struct error err;
    enum status st =
        sessions_term_create(term, alloc_heap(), STR("ordos-256color"), &caps, &feat, &opts, STR("client-1"), &err);
    platform_buf_list_drop(&f);
    platform_buf_list_drop(&o);
    platform_buf_list_drop(&caps);
    return st == status_ok ? feat : -1;
}

static bool expands_ii(const struct sessions_term *term, enum sessions_term_code code, int32_t a, int32_t b,
                       str want) {
    struct buf out;
    buf_init(&out, alloc_heap());
    sessions_term_string_ii(term, code, a, b, &out);
    bool same = str_eq(buf_str(&out), want);
    buf_drop(&out);
    return same;
}

static bool describes(const struct sessions_term *term, enum sessions_term_code code, str want) {
    struct buf out;
    buf_init(&out, alloc_heap());
    sessions_term_describe(term, code, &out);
    bool same = str_eq(buf_str(&out), want);
    buf_drop(&out);
    return same;
}

static bool names_hold(int32_t feat, const char *name) {
    struct buf names;
    buf_init(&names, alloc_heap());
    sessions_term_features_names(feat, &names);
    // Each name whole, between commas.
    struct buf padded;
    buf_init(&padded, alloc_heap());
    buf_format(&padded, ",%.*s,", (int)names.len, names.ptr);
    struct buf want;
    buf_init(&want, alloc_heap());
    buf_format(&want, ",%s,", name);
    bool found = str_find(buf_str(&padded), buf_str(&want)) < padded.len;
    buf_drop(&want);
    buf_drop(&padded);
    buf_drop(&names);
    return found;
}

TEST(the_builtin_terminal_is_described) {
    struct sessions_term term;
    int32_t feat = term_builtin(&term, nullptr, 0, nullptr, 0);
    CHECK_GE(feat, 0);
    CHECK((term.flags & SESSIONS_TERM_VT100LIKE) != 0);
#ifdef _WIN32
    bool windows = true;
#else
    bool windows = false;
#endif
    // Windows always adds 256 and RGB; elsewhere the colours come from colors=256.
    CHECK_EQ((term.flags & SESSIONS_TERM_COLOURS256) != 0, windows);
    CHECK_EQ(sessions_term_number(&term, SESSIONS_TTYC_COLORS), 256);
    CHECK(sessions_term_flag(&term, SESSIONS_TTYC_AM));
    CHECK((term.flags & SESSIONS_TERM_NOAM) == 0);
    CHECK(expands_ii(&term, SESSIONS_TTYC_CUP, 2, 4, STR("\x1b[3;5H")));
    CHECK_EQ(term.acs['q'], 'q');
    CHECK_EQ(term.features, feat);
    CHECK(names_hold(feat, "bpaste") && names_hold(feat, "focus") && names_hold(feat, "title"));
    if (windows) {
        CHECK(names_hold(feat, "RGB"));
        CHECK((term.flags & SESSIONS_TERM_RGBCOLOURS) != 0);
    }
    CHECK(describes(&term, SESSIONS_TTYC_AM, STR("   1: am: (flag) true")));
    CHECK(describes(&term, SESSIONS_TTYC_COLORS, STR("  13: colors: (number) 256")));
    CHECK(describes(&term, SESSIONS_TTYC_CUF1, STR("  22: cuf1: (string) \\033[C")));
    CHECK(describes(&term, SESSIONS_TTYC_MS, STR(" 193: Ms: [missing]")));
    sessions_term_free(&term);
}

TEST(overrides_and_features_apply_by_pattern) {
    const char *const overrides[] = {"ordos*:Ms=\\E]52;%p1%s;%p2%s\\a:am@:Bidi=x"};
    // Windows matches terminal-features by part of the name, elsewhere by fnmatch.
#ifdef _WIN32
    const char *const features[] = {"ordos:sixel:margins"};
    bool windows = true;
#else
    const char *const features[] = {"ordos*:sixel:margins"};
    bool windows = false;
#endif
    struct sessions_term term;
    CHECK_GE(term_builtin(&term, overrides, 1, features, 1), 0);
    struct buf ms;
    buf_init(&ms, alloc_heap());
    sessions_term_string_ss(&term, SESSIONS_TTYC_MS, STR("c"), STR("eA=="), &ms);
    CHECK(str_eq(buf_str(&ms), STR("\x1b]52;c;eA==\x07")));
    buf_drop(&ms);
    CHECK(!sessions_term_has(&term, SESSIONS_TTYC_AM));
    CHECK((term.flags & SESSIONS_TERM_NOAM) != 0);
    CHECK(!sessions_term_has(&term, SESSIONS_TTYC_BIDI));
    CHECK((term.flags & SESSIONS_TERM_SIXEL) != 0);
    CHECK(sessions_term_flag(&term, SESSIONS_TTYC_SXL));
    // Windows' console keeps no DECSLRM, so margins never stay there.
    CHECK_EQ(sessions_term_has(&term, SESSIONS_TTYC_CMG), !windows);
    CHECK_EQ((term.flags & SESSIONS_TERM_DECSLRM) != 0, !windows);
    sessions_term_free(&term);

    const char *const other[] = {"xterm*:Ms=x"};
    CHECK_GE(term_builtin(&term, other, 1, nullptr, 0), 0);
    CHECK(!sessions_term_has(&term, SESSIONS_TTYC_MS));
    sessions_term_free(&term);
}

TEST(the_window_terminal_has_everything_but_sixel) {
    struct sessions_term term;
    sessions_term_create_cells(&term, alloc_heap());
    CHECK_EQ(sessions_term_number(&term, SESSIONS_TTYC_COLORS), 256);
    CHECK_EQ(sessions_term_number(&term, SESSIONS_TTYC_U8), 1);
    CHECK(sessions_term_flag(&term, SESSIONS_TTYC_AM));
    CHECK(!sessions_term_has(&term, SESSIONS_TTYC_SXL));
    CHECK_EQ(sessions_term_string(&term, SESSIONS_TTYC_CUP).len, 0);
    CHECK(sessions_term_has(&term, SESSIONS_TTYC_CUP));
    sessions_term_free(&term);
}
