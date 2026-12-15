// Popups (ui/popup.rs's tests): the status a program's wait status gives.
#include <test_harness.h>

#include "sessions/popup.h"

TEST(statuses) {
    CHECK(sessions_popup_exit_status(0) == 0);
    CHECK(sessions_popup_exit_status(1 << 8) == 1);
    CHECK(sessions_popup_exit_status(130 << 8) == 130);
    CHECK(sessions_popup_exit_status(9) == 9);
}
