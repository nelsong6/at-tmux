// Regular expression substitution (objects/regsub.rs's tests).
#include <test_harness.h>

#include "sessions/regsub.h"

// The substitution of pattern in text, into out (cleared first); false for a bad pattern.
static bool sub(struct buf *out, const char *pattern, const char *with, const char *text, bool icase) {
    buf_clear(out);
    return sessions_regsub(alloc_heap(), str_from(pattern), str_from(with), str_from(text), icase, out);
}

TEST(replaces_every_match) {
    struct buf b;
    buf_init(&b, alloc_heap());
    CHECK(sub(&b, "a", "b", "banana", false));
    CHECK_STR_EQ(buf_str(&b), STR("bbnbnb"));
    buf_drop(&b);
}

TEST(groups_expand) {
    struct buf b;
    buf_init(&b, alloc_heap());
    CHECK(sub(&b, "(x)(y)", "\\2\\1", "axyb", false));
    CHECK_STR_EQ(buf_str(&b), STR("ayxb"));
    // A group that matched nothing leaves its digit.
    CHECK(sub(&b, "a(z?)", "[\\1]", "ab", false));
    CHECK_STR_EQ(buf_str(&b), STR("[1]b"));
    buf_drop(&b);
}

TEST(anchored_replaces_once) {
    struct buf b;
    buf_init(&b, alloc_heap());
    CHECK(sub(&b, "^a", "X", "aaa", false));
    CHECK_STR_EQ(buf_str(&b), STR("Xaa"));
    buf_drop(&b);
}

TEST(empty_text_and_bad_pattern) {
    struct buf b;
    buf_init(&b, alloc_heap());
    CHECK(sub(&b, "a", "b", "", false));
    CHECK_STR_EQ(buf_str(&b), STR(""));
    CHECK(!sub(&b, "(", "b", "abc", false));
    CHECK_EQ(b.len, 0);
    buf_drop(&b);
}

TEST(case_folds) {
    struct buf b;
    buf_init(&b, alloc_heap());
    CHECK(sub(&b, "A", "-", "aAb", true));
    CHECK_STR_EQ(buf_str(&b), STR("--b"));
    buf_drop(&b);
}

TEST(empty_matches_step_on) {
    struct buf b;
    buf_init(&b, alloc_heap());
    // As the C traces: the first empty match steps on, every later one is expanded.
    CHECK(sub(&b, "x*", "-", "abc", false));
    CHECK_STR_EQ(buf_str(&b), STR("a-b-c-"));
    buf_drop(&b);
}
