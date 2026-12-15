// Files through a client (file.rs's tests).
#include <test_harness.h>

#include "sessions/client.h"
#include "sessions/core.h"
#include "sessions/file.h"
#include "sessions/server.h"

#include "platform/core.h"
#include "platform/file.h"
#include "platform/reactor.h"

TEST(paths_are_kept_or_made_from_the_folder) {
    struct sessions_core *core = sessions_core_new(alloc_heap());
    struct buf out;
    buf_init(&out, alloc_heap());
    sessions_file_get_path(core, nullptr, STR("/etc/x"), &out);
    CHECK_STR_EQ(buf_str(&out), STR("/etc/x"));
#ifdef _WIN32
    buf_clear(&out);
    sessions_file_get_path(core, nullptr, STR("C:/x"), &out);
    CHECK_STR_EQ(buf_str(&out), STR("C:/x"));
    buf_clear(&out);
    sessions_file_get_path(core, nullptr, STR("C\\:/x"), &out);
    CHECK_STR_EQ(buf_str(&out), STR("C:/x"));
#endif
    buf_clear(&out);
    sessions_file_get_path(core, nullptr, STR("a.conf"), &out);
    CHECK(str_ends_with(buf_str(&out), STR("/a.conf")));
    buf_drop(&out);
    sessions_core_drop(core);
}

struct file_seen {
    int32_t error[4];
    bool closed[4];
    struct buf bytes[4];
    size_t len;
};

static void file_test_cb(struct sessions_core *core, const struct sessions_file_done *done, void *data) {
    (void)core;
    struct file_seen *seen = data;
    seen->error[seen->len] = done->error;
    seen->closed[seen->len] = done->closed;
    buf_init(&seen->bytes[seen->len], alloc_heap());
    buf_put(&seen->bytes[seen->len], buf_str(done->buffer));
    seen->len++;
}

TEST(a_server_side_read_and_write_finish_at_the_end_of_the_pass) {
    struct sessions_core *core = sessions_core_new(alloc_heap());
    struct buf dir;
    buf_init(&dir, alloc_heap());
    platform_temp_dir(&dir);
    buf_format(&dir, "/s6-file-%u", platform_process_id());
    struct error err;
    CHECK(platform_private_dir(buf_str(&dir), &err) == status_ok);
    struct buf path;
    buf_init(&path, alloc_heap());
    buf_format(&path, "%.*s/f.txt", (int)dir.len, dir.ptr);
    struct file_seen seen = {0};
    sessions_file_write(core, nullptr, buf_str(&path), false, STR("one\n"), nullptr, nullptr, nullptr);
    sessions_file_write(core, nullptr, buf_str(&path), true, STR("two\n"), nullptr, nullptr, nullptr);
    sessions_file_run_done(core);
    struct sessions_file_key key;
    CHECK(!sessions_file_read(core, nullptr, buf_str(&path), file_test_cb, &seen, nullptr, &key));
    // Not before the pass ends.
    CHECK_EQ(seen.len, 0);
    sessions_file_run_done(core);
    CHECK_EQ(seen.len, 1);
    CHECK_EQ(seen.error[0], 0);
    CHECK(seen.closed[0]);
    CHECK_STR_EQ(buf_str(&seen.bytes[0]), STR("one\ntwo\n"));
    CHECK_EQ(sessions_files_count(core->server->files), 0);
    struct buf none;
    buf_init(&none, alloc_heap());
    buf_format(&none, "%.*s/none", (int)dir.len, dir.ptr);
    (void)sessions_file_read(core, nullptr, buf_str(&none), file_test_cb, &seen, nullptr, &key);
    sessions_file_run_done(core);
    CHECK_EQ(seen.len, 2);
    CHECK_EQ(seen.error[1], SESSIONS_ENOENT);
    CHECK(seen.closed[1]);
    CHECK_EQ(seen.bytes[1].len, 0);
    struct buf text;
    buf_init(&text, alloc_heap());
    sessions_file_strerror(SESSIONS_ENOENT, &text);
    CHECK_STR_EQ(buf_str(&text), STR("No such file or directory"));
    buf_drop(&text);
    for (size_t i = 0; i < seen.len; i++) {
        buf_drop(&seen.bytes[i]);
    }
    (void)platform_file_remove(buf_str(&path), &err);
    (void)platform_dir_remove(buf_str(&dir), &err);
    buf_drop(&none);
    buf_drop(&path);
    buf_drop(&dir);
    sessions_core_drop(core);
}

// An app's World in process is a client with no connection (requests' app client): its file reads
// and writes are the server's own, as an attached client's are, so a `config load` it sends reads
// the file (ORD-748); `-` is no stdin or stdout of its, and fails.
TEST(an_apps_files_are_the_servers_own) {
    struct sessions_core *core = sessions_core_new(alloc_heap());
    uint32_t app = sessions_client_create(core, nullptr);
    CHECK(!sessions_core_client(core, app)->has_peer);
    struct buf dir;
    buf_init(&dir, alloc_heap());
    platform_temp_dir(&dir);
    buf_format(&dir, "/s6-file-app-%u", platform_process_id());
    struct error err;
    CHECK(platform_private_dir(buf_str(&dir), &err) == status_ok);
    struct buf path;
    buf_init(&path, alloc_heap());
    buf_format(&path, "%.*s/f.txt", (int)dir.len, dir.ptr);
    struct file_seen seen = {0};
    sessions_file_write(core, &app, buf_str(&path), false, STR("app\n"), nullptr, nullptr, nullptr);
    sessions_file_run_done(core);
    struct sessions_file_key key;
    CHECK(!sessions_file_read(core, &app, buf_str(&path), file_test_cb, &seen, nullptr, &key));
    sessions_file_run_done(core);
    CHECK_EQ(seen.len, 1);
    CHECK_EQ(seen.error[0], 0);
    CHECK(seen.closed[0]);
    CHECK_STR_EQ(buf_str(&seen.bytes[0]), STR("app\n"));
    (void)sessions_file_read(core, &app, STR("-"), file_test_cb, &seen, nullptr, &key);
    sessions_file_run_done(core);
    CHECK_EQ(seen.len, 2);
    CHECK_EQ(seen.error[1], SESSIONS_EBADF);
    CHECK_EQ(sessions_files_count(core->server->files), 0);
    for (size_t i = 0; i < seen.len; i++) {
        buf_drop(&seen.bytes[i]);
    }
    (void)platform_file_remove(buf_str(&path), &err);
    (void)platform_dir_remove(buf_str(&dir), &err);
    buf_drop(&path);
    buf_drop(&dir);
    sessions_core_drop(core);
}

static void file_test_nothing(struct sessions_core *core, const struct sessions_file_done *done, void *data) {
    (void)core;
    (void)done;
    (void)data;
}

// A read the server does itself, fired while the queue runs, wakes the loop, so its callback runs
// on the next pass with no other input (win32-session-offer's sixth server: a startup config's
// nested `config load` waited for good, and the first client's command with it).
TEST(a_fired_read_wakes_the_loop) {
    struct sessions_core *core = sessions_core_new(alloc_heap());
    struct platform_input in;
    CHECK(!platform_reactor_try_next(core->reactor, &in));
    struct buf none;
    buf_init(&none, alloc_heap());
    platform_temp_dir(&none);
    buf_put(&none, STR("/s6-file-wake-none"));
    struct sessions_file_key key;
    (void)sessions_file_read(core, nullptr, buf_str(&none), file_test_nothing, nullptr, nullptr, &key);
    CHECK(platform_reactor_try_next(core->reactor, &in));
    CHECK(in.kind == platform_input_wake);
    platform_input_free(&in);
    sessions_file_run_done(core);
    buf_drop(&none);
    sessions_core_drop(core);
}

TEST(printing_needs_a_command_client) {
    struct sessions_core *core = sessions_core_new(alloc_heap());
    CHECK(!sessions_file_can_print(core, nullptr));
    sessions_file_print(core, nullptr, STR("x"));
    CHECK_EQ(sessions_files_count(core->server->files), 0);
    sessions_core_drop(core);
}
