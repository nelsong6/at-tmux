// The terminal codes a backend is asked for keep tmux's numbers (draw.rs's test).
#include <test_harness.h>

#include "sessions/draw.h"

TEST(codes_keep_the_cs_numbers) {
    CHECK_EQ((uint32_t)SESSIONS_TTYC_ACSC, 0u);
    CHECK_EQ((uint32_t)SESSIONS_TTYC_XT, SESSIONS_TTYC_COUNT - 1);
}
