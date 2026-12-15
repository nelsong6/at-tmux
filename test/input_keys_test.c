// The mouse sent to a pane's program (input-keys.c); a key's bytes are vt's tests (vt_input_key).
#include <test_harness.h>

#include "sessions/input.h"
#include "sessions/keys.h"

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
