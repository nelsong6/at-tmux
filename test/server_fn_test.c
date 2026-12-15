// Where a dead pane's message goes (server/fns.rs's test).
#include <test_harness.h>

#include "sessions/server.h"

TEST(the_dead_line_is_below_the_last_written_row) {
    CHECK_EQ(sessions_server_dead_line((const uint32_t[]){3, 0, 5, 0, 0}, 5), 3u);
    CHECK_EQ(sessions_server_dead_line((const uint32_t[]){0, 0, 0}, 3), 0u);
    CHECK_EQ(sessions_server_dead_line((const uint32_t[]){1, 1, 1}, 3), 3u);
}
