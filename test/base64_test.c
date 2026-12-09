// Base64 as OSC 52 carries the clipboard (input/base64.rs's tests).
#include <ammon_test.h>

#include "sessions/input.h"

#define CHECK_ENCODE(src, want)                                                                                        \
    do {                                                                                                               \
        buf_clear(&out);                                                                                               \
        sessions_base64_encode(src, &out);                                                                             \
        bool same_ = str_eq(buf_str(&out), want);                                                                      \
        EXPECT_STR_EQ(buf_str(&out), want);                                                                            \
        if (!same_) {                                                                                                  \
            buf_drop(&out);                                                                                            \
        }                                                                                                              \
        CHECK(same_);                                                                                                  \
    } while (0)

TEST(encode_pads) {
    struct buf out;
    buf_init(&out, alloc_heap());
    CHECK_ENCODE(STR(""), STR(""));
    CHECK_ENCODE(STR("a"), STR("YQ=="));
    CHECK_ENCODE(STR("ab"), STR("YWI="));
    CHECK_ENCODE(STR("abc"), STR("YWJj"));
    CHECK_ENCODE(STR("hello world"), STR("aGVsbG8gd29ybGQ="));
    buf_drop(&out);
}

// b64_pton into a buffer of three bytes for every four characters, as OSC 52 sizes it.
static bool decode(str s, struct buf *out) {
    buf_clear(out);
    return sessions_base64_decode(s, (s.len / 4) * 3, out);
}

#define CHECK_DECODE(src, want)                                                                                        \
    do {                                                                                                               \
        bool ok_ = decode(src, &out);                                                                                  \
        bool same_ = ok_ && str_eq(buf_str(&out), want);                                                               \
        EXPECT(ok_);                                                                                                   \
        EXPECT_STR_EQ(buf_str(&out), want);                                                                            \
        if (!same_) {                                                                                                  \
            buf_drop(&out);                                                                                            \
        }                                                                                                              \
        CHECK(same_);                                                                                                  \
    } while (0)

#define CHECK_NO_DECODE(src)                                                                                           \
    do {                                                                                                               \
        bool ok_ = decode(src, &out);                                                                                  \
        bool empty_ = out.len == 0;                                                                                    \
        if (ok_ || !empty_) {                                                                                          \
            buf_drop(&out);                                                                                            \
        }                                                                                                              \
        CHECK(!ok_);                                                                                                   \
        CHECK(empty_);                                                                                                 \
    } while (0)

TEST(decode_as_b64_pton) {
    struct buf out;
    buf_init(&out, alloc_heap());
    CHECK_DECODE(STR("YQ=="), STR("a"));
    CHECK_DECODE(STR("YWI="), STR("ab"));
    CHECK_DECODE(STR("YWJj"), STR("abc"));
    CHECK_DECODE(STR("aGVs bG8="), STR("hello"));
    // A character outside base64, a lone =, a missing second =, bits left over.
    CHECK_NO_DECODE(STR("YW!j"));
    CHECK_NO_DECODE(STR("Y===="));
    CHECK_NO_DECODE(STR("YQ=x"));
    CHECK_NO_DECODE(STR("YR=="));
    // Unpadded and partial: not on a byte boundary.
    CHECK_NO_DECODE(STR("YWJjZ"));
    // Trailing spaces after padding are allowed.
    CHECK_DECODE(STR("YQ==  "), STR("a"));
    buf_drop(&out);
}
