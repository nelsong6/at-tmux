// Keys sent to a pane's program (input-keys.c).
#include <ammon_test.h>

#include "sessions/input.h"
#include "sessions/keys.h"

static int64_t keys_env_option(void *self, str name) {
    const int64_t *format = self;
    if (str_eq(name, STR("backspace"))) {
        return 0x7f;
    }
    if (str_eq(name, STR("extended-keys-format"))) {
        return *format;
    }
    return 0;
}

static void keys_env_unicode(void *self, uint32_t uc, struct buf *out) {
    (void)self;
    struct vt_utf8_data ud = vt_utf8_to_data(uc);
    buf_put(out, vt_utf8_bytes(&ud));
}

// A key's bytes in mode, with extended-keys-format fmt, and whether it could be sent.
static bool key_bytes(uint32_t mode, platform_key_code key, int64_t fmt, struct buf *out) {
    struct sessions_input_key_env env = {
        .global_option = keys_env_option,
        .unicode_bytes = keys_env_unicode,
        .self = &fmt,
    };
    buf_clear(out);
    return sessions_input_key(mode, &env, out, key) == status_ok;
}

#define CHECK_KEY(mode, key, fmt, ok, want)                                                                            \
    do {                                                                                                               \
        bool ok_ = key_bytes(mode, key, fmt, &out);                                                                    \
        bool same_ = ok_ == (ok) && str_eq(buf_str(&out), want);                                                       \
        EXPECT_EQ(ok_, ok);                                                                                            \
        EXPECT_STR_EQ(buf_str(&out), want);                                                                            \
        if (!same_) {                                                                                                  \
            buf_drop(&out);                                                                                            \
        }                                                                                                              \
        CHECK(same_);                                                                                                  \
    } while (0)

TEST(keys_standard_and_extended) {
    struct buf out;
    buf_init(&out, alloc_heap());
    CHECK_KEY(0, 'a', 0, true, STR("a"));
    CHECK_KEY(0, 'a' | PLATFORM_KEYC_CTRL, 0, true, STR("\x01"));
    CHECK_KEY(0, 'a' | PLATFORM_KEYC_META, 0, true, STR("\x1b"
                                                         "a"));
    CHECK_KEY(0, ' ' | PLATFORM_KEYC_CTRL, 0, true, STR("\0"));
    CHECK_KEY(0, '2' | PLATFORM_KEYC_CTRL, 0, true, STR("\0"));
    CHECK_KEY(0, '/' | PLATFORM_KEYC_CTRL, 0, true, STR("\x1f"));
    CHECK_KEY(0, PLATFORM_KEYC_BSPACE, 0, true, STR("\x7f"));
    CHECK_KEY(0, PLATFORM_KEYC_UP, 0, true, STR("\x1b[A"));
    CHECK_KEY(VT_MODE_KCURSOR, PLATFORM_KEYC_UP | PLATFORM_KEYC_CURSOR, 0, true, STR("\x1bOA"));
    CHECK_KEY(0, PLATFORM_KEYC_UP | PLATFORM_KEYC_CURSOR, 0, true, STR("\x1b[A"));
    CHECK_KEY(0, PLATFORM_KEYC_UP | PLATFORM_KEYC_CTRL, 0, true, STR("\x1b[1;5A"));
    CHECK_KEY(0, PLATFORM_KEYC_F5 | PLATFORM_KEYC_SHIFT | PLATFORM_KEYC_META | PLATFORM_KEYC_IMPLIED_META, 0, true,
              STR("\x1b[15;4~"));
    CHECK_KEY(0, PLATFORM_KEYC_KP_ENTER | PLATFORM_KEYC_KEYPAD, 0, true, STR("\r"));
    CHECK_KEY(VT_MODE_KKEYPAD, PLATFORM_KEYC_KP_ENTER | PLATFORM_KEYC_KEYPAD, 0, true, STR("\x1bOM"));
    CHECK_KEY(0, PLATFORM_KEYC_PASTE_START, 0, true, STR(""));
    CHECK_KEY(VT_MODE_BRACKETPASTE, PLATFORM_KEYC_PASTE_START, 0, true, STR("\x1b[200~"));
    CHECK_KEY(0, PLATFORM_KEYC_BTAB | PLATFORM_KEYC_SHIFT, 0, true, STR("\x1b[Z"));
    CHECK_KEY(VT_MODE_KEYS_EXTENDED_2, PLATFORM_KEYC_BTAB, 1, true, STR("\x1b[27;2;9~"));
    CHECK_KEY(VT_MODE_KEYS_EXTENDED_2, 'a' | PLATFORM_KEYC_CTRL, 0, true, STR("\x1b[97;5u"));
    CHECK_KEY(VT_MODE_KEYS_EXTENDED_2, 'a' | PLATFORM_KEYC_CTRL, 1, true, STR("\x1b[27;5;97~"));
    // Mode 1 keeps Ctrl+a standard and extends Ctrl+Enter.
    CHECK_KEY(VT_MODE_KEYS_EXTENDED, 'a' | PLATFORM_KEYC_CTRL, 0, true, STR("\x01"));
    CHECK_KEY(VT_MODE_KEYS_EXTENDED, '\r' | PLATFORM_KEYC_CTRL, 0, true, STR("\x1b[13;5u"));
    // Standard mode can't send Ctrl+!; the world's own keys send nothing.
    CHECK_KEY(0, '!' | PLATFORM_KEYC_CTRL, 0, true, STR("1"));
    CHECK_KEY(0, '#' | PLATFORM_KEYC_CTRL, 0, false, STR(""));
    CHECK_KEY(0, PLATFORM_KEYC_FOCUS_IN, 0, true, STR(""));
    // Literal and Unicode keys.
    struct vt_utf8_data ud;
    CHECK(vt_utf8_from_codepoint(0x20ac, &ud));
    vt_utf8_char euro;
    CHECK(vt_utf8_from_data(&ud, &euro));
    CHECK_KEY(0, euro, 0, true, STR("\xe2\x82\xac"));
    CHECK_KEY(VT_MODE_KEYS_EXTENDED_2, euro | PLATFORM_KEYC_CTRL, 0, true, STR("\x1b[8364;5u"));
    buf_drop(&out);
}

static int64_t literal_env_option(void *self, str name) {
    (void)self;
    (void)name;
    return 0;
}

static void literal_env_unicode(void *self, uint32_t uc, struct buf *out) {
    (void)self;
    (void)uc;
    (void)out;
}

TEST(literal_key_is_one_byte) {
    struct sessions_input_key_env env = {
        .global_option = literal_env_option,
        .unicode_bytes = literal_env_unicode,
    };
    struct buf out;
    buf_init(&out, alloc_heap());
    bool ok = sessions_input_key(0, &env, &out, 0xe9 | PLATFORM_KEYC_LITERAL) == status_ok;
    bool same = str_eq(buf_str(&out), STR("\xe9"));
    buf_drop(&out);
    CHECK(ok);
    CHECK(same);
}

#define CHECK_MOUSE(mode, m, x, y, want)                                                                               \
    do {                                                                                                               \
        buf_clear(&out);                                                                                               \
        bool some_ = sessions_input_key_get_mouse(mode, m, x, y, &out);                                                \
        bool same_ = some_ && str_eq(buf_str(&out), want);                                                             \
        EXPECT(some_);                                                                                                 \
        EXPECT_STR_EQ(buf_str(&out), want);                                                                            \
        if (!same_) {                                                                                                  \
            buf_drop(&out);                                                                                            \
        }                                                                                                              \
        CHECK(same_);                                                                                                  \
    } while (0)

#define CHECK_MOUSE_NONE(mode, m, x, y)                                                                                \
    do {                                                                                                               \
        buf_clear(&out);                                                                                               \
        bool some_ = sessions_input_key_get_mouse(mode, m, x, y, &out);                                                \
        if (some_) {                                                                                                   \
            buf_drop(&out);                                                                                            \
        }                                                                                                              \
        CHECK(!some_);                                                                                                 \
    } while (0)

#define CHECK_MOUSE_SOME(mode, m, x, y)                                                                                \
    do {                                                                                                               \
        buf_clear(&out);                                                                                               \
        bool some_ = sessions_input_key_get_mouse(mode, m, x, y, &out);                                                \
        if (!some_) {                                                                                                  \
            buf_drop(&out);                                                                                            \
        }                                                                                                              \
        CHECK(some_);                                                                                                  \
    } while (0)

TEST(mouse_encodings) {
    struct buf out;
    buf_init(&out, alloc_heap());
    struct sessions_mouse m = {.b = 0, .lb = 3, .sgr_b = 0, .sgr_type = 'M'};
    CHECK_MOUSE_NONE(0, &m, 1, 2);
    CHECK_MOUSE(VT_MODE_MOUSE_STANDARD, &m, 1, 2, STR("\x1b[M \"#"));
    CHECK_MOUSE(VT_MODE_MOUSE_STANDARD | VT_MODE_MOUSE_SGR, &m, 1, 2, STR("\x1b[<0;2;3M"));
    // Not SGR from the terminal: X10 even in 1006.
    struct sessions_mouse x10 = m;
    x10.sgr_type = ' ';
    CHECK_MOUSE(VT_MODE_MOUSE_STANDARD | VT_MODE_MOUSE_SGR, &x10, 1, 2, STR("\x1b[M \"#"));
    // Clamped past 223 in X10; UTF-8 in 1005.
    CHECK_MOUSE(VT_MODE_MOUSE_STANDARD, &x10, 300, 0, STR("\x1b[M \xff!"));
    CHECK_MOUSE(VT_MODE_MOUSE_STANDARD | VT_MODE_MOUSE_UTF8, &x10, 300, 0, STR("\x1b[M \xc5\x8d!"));
    // A drag needs button or all mode; a drag release needs all mode.
    struct sessions_mouse drag = x10;
    drag.b = 32;
    CHECK_MOUSE_NONE(VT_MODE_MOUSE_STANDARD, &drag, 0, 0);
    CHECK_MOUSE_SOME(VT_MODE_MOUSE_BUTTON, &drag, 0, 0);
    struct sessions_mouse up = {.b = 35, .lb = 3, .sgr_b = 35, .sgr_type = 'm'};
    CHECK_MOUSE_NONE(VT_MODE_MOUSE_BUTTON, &up, 0, 0);
    CHECK_MOUSE_SOME(VT_MODE_MOUSE_ALL, &up, 0, 0);
    buf_drop(&out);
}
