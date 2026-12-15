// The logs (log.rs's tests).
#include <test_harness.h>

#include "sessions/log.h"

#include "platform/core.h"
#include "platform/file.h"

static bool vis_is(str in, str want) {
    struct buf out;
    buf_init(&out, alloc_heap());
    sessions_log_vis(in, &out);
    bool same = str_eq(buf_str(&out), want);
    buf_drop(&out);
    return same;
}

TEST(vis_escapes_as_stravis_does) {
    CHECK(vis_is(STR("a b\tc\n"), STR("a b\\tc\\n")));
    CHECK(vis_is(STR("\x1b[1m\\"), STR("\\033[1m\\\\")));
    CHECK(vis_is((str){"\0x\0" "1", 4}, STR("\\0x\\0001")));
    CHECK(vis_is(STR("\xc3\xa9"), STR("\\303\\251")));
}

TEST(flight_logs_are_tmux_digits_dot_log) {
    CHECK(sessions_log_is_flight_log(STR("tmux-123.log")));
    CHECK(sessions_log_is_flight_log(STR("tmux-1.log.1")));
    CHECK(!sessions_log_is_flight_log(STR("tmux-.log")));
    CHECK(!sessions_log_is_flight_log(STR("tmux-12.log.2")));
    CHECK(!sessions_log_is_flight_log(STR("sessions.log")));
}

TEST(a_long_value_is_cut_to_64k_with_its_mark) {
    struct buf x;
    buf_init(&x, alloc_heap());
    for (size_t i = 0; i < 70000; i++) {
        buf_put_byte(&x, 'x');
    }
    struct buf v;
    buf_init(&v, alloc_heap());
    sessions_log_record_value(buf_str(&x), &v);
    CHECK_EQ(v.len, 65536);
    CHECK(str_ends_with(buf_str(&v), STR(" [truncated]")));
    buf_clear(&v);
    sessions_log_record_value(STR("short"), &v);
    CHECK_STR_EQ(buf_str(&v), STR("short"));
    buf_drop(&v);
    buf_drop(&x);
}

// A run's end lets go of what the log kept for it: the record, the socket, an error not yet raised
// and the -v level. The leak report is the check for the rest.
TEST(a_runs_end_lets_the_log_go) {
    struct buf dir, path;
    buf_init(&dir, alloc_heap());
    buf_init(&path, alloc_heap());
    platform_temp_dir(&dir);
    buf_format(&path, "%.*s/sessions-log-end-%u.log", (int)dir.len, dir.ptr, platform_process_id());
    sessions_log_open_record(buf_str(&path));
    sessions_log_set_socket(STR("sessions-log-end"));
    sessions_log_add_level();
    struct sessions_log_field field = {STR("why"), STR("a test"), false};
    sessions_log_message(STR("a test's error"), &field, 1);
    sessions_log_end();
    CHECK_EQ(sessions_log_level(), 0);
    struct buf socket;
    buf_init(&socket, alloc_heap());
    sessions_log_socket(&socket);
    CHECK_EQ(socket.len, 0);
    buf_drop(&socket);
    struct error err;
    (void)platform_file_remove(buf_str(&path), &err);
    buf_drop(&path);
    buf_drop(&dir);
}
