// The server's own state (server/mod.rs's tests).
#include <ammon_test.h>

#include "sessions/core.h"
#include "sessions/server.h"

TEST(streams_start_at_three) {
    struct sessions_server_state *s = sessions_server_state_new(alloc_heap());
    CHECK_EQ(sessions_server_next_stream(s), 3);
    CHECK_EQ(sessions_server_next_stream(s), 4);
    sessions_server_state_free(s);
}

TEST(the_mark_needs_its_session_tab_and_pane) {
    struct sessions_core *core = sessions_core_new(alloc_heap());
    CHECK(!sessions_server_check_marked(core));
    CHECK(!sessions_server_is_marked(core, 0, 0, 0));
    sessions_core_drop(core);
}
