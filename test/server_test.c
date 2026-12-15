// The server's own state (server/mod.rs's tests).
#include <test_harness.h>

#include "sessions/core.h"
#include "sessions/options.h"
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

// A server a client launched ends with its last session, but not before its starter has come: the
// world's apps wake the loop as they start, while it has no client and no session yet.
TEST(a_launched_server_waits_for_its_starter) {
    struct sessions_core *core = sessions_core_new(alloc_heap());
    // The server options the loop's end reads, at their defaults: exit-empty on.
    static const char *const read[] = {"exit-empty", "exit-unattached"};
    for (size_t i = 0; i < sizeof read / sizeof read[0]; i++) {
        sessions_options_default(core, (struct sessions_place){.kind = SESSIONS_PLACE_SERVER},
                                 sessions_options_table_find(core, str_from(read[i])));
    }
    core->server->awaits_starter = true;
    CHECK(!sessions_server_loop(core));
    core->server->awaits_starter = false;
    CHECK(sessions_server_loop(core));
    // Told to exit, it ends whether its starter came or not.
    core->server->awaits_starter = true;
    core->server->exit = true;
    CHECK(sessions_server_loop(core));
    sessions_core_drop(core);
}
