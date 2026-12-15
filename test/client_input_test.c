// A client's keys (server/input.rs's test).
#include <test_harness.h>

#include "sessions/client_input.h"

TEST(mouse_keys_are_between_mouse_and_backspace) {
    CHECK(sessions_input_is_mouse_key(PLATFORM_KEYC_MOUSE));
    CHECK(sessions_input_is_mouse_key(PLATFORM_KEYC_MOUSEDOWN1_PANE | PLATFORM_KEYC_CTRL));
    CHECK(sessions_input_is_mouse_key(PLATFORM_KEYC_TRIPLECLICK11_BORDER));
    CHECK(!sessions_input_is_mouse_key(PLATFORM_KEYC_BSPACE));
    CHECK(!sessions_input_is_mouse_key('a'));
}
