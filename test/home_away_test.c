// Starting with home out of reach (backend 4.4's "done when": tried with the network off). This PC's server kept its
// session set at home, and lost its disk. It starts with home away: the set's save opens at once and finds none, and the
// server goes on with its own sessions. When home answers, ix/save hears what home kept and gives it to the set's save;
// it comes through the door line to the server's loop, and its tabs are rebuilt beside the sessions opened meanwhile.
// The whole way is the real one, ix/save's backup and sessions' loop; only the store is made up (a list, away or not).
#include <test_harness.h>

#include "command_world.h"
#include "sessions/core.h"
#include "sessions/door.h"
#include "sessions/restore.h"

#include "backup/save.h"
#include "platform/thread.h"
#include "save.h"
#include "save/backup.h"
#include "save/save.h"

#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

// ---- the store: what it was given of PC one, the newest of each home's app; away or not

static struct {
    struct platform_mutex mu;
    bool away;
    int stores; // saves it was given
    int asks;   // how often it was asked for one
    struct buf kept[4];
    char app[4][32];
    uint64_t start[4], sequence[4];
    size_t len;
} home = {.mu = PLATFORM_MUTEX_INIT};

STATUS static enum status store_put(void *ctx, str pc, const struct save_backup_copy *save, struct error *err) {
    (void)ctx, (void)pc;
    platform_mutex_lock(&home.mu);
    enum status st = status_ok;
    if (home.away) {
        error_set(err, "can't reach home: the network is off");
        st = status_failed;
    } else {
        size_t at = home.len;
        for (size_t i = 0; i < home.len; i++) {
            at = str_eq(str_from(home.app[i]), save->app) ? i : at;
        }
        if (at == home.len && home.len < 4) {
            buf_init(&home.kept[home.len], alloc_heap());
            (void)snprintf(home.app[home.len], sizeof home.app[0], "%.*s", (int)save->app.len, save->app.ptr);
            home.len++;
        }
        if (at < home.len && (save->start > home.start[at] ||
                              (save->start == home.start[at] && save->sequence > home.sequence[at]))) {
            home.start[at] = save->start;
            home.sequence[at] = save->sequence;
            buf_clear(&home.kept[at]);
            lang_encode(&save_backup_copy_desc, save, &home.kept[at]);
        }
        home.stores++;
    }
    platform_mutex_unlock(&home.mu);
    return st;
}

STATUS static enum status store_get(void *ctx, str pc, str app, struct allocator *a, struct save_backup_copy *out,
                                    struct error *err) {
    (void)ctx, (void)pc;
    platform_mutex_lock(&home.mu);
    home.asks++;
    enum status st = status_ok;
    if (home.away) {
        error_set(err, "can't reach home: the network is off");
        st = status_failed;
    }
    for (size_t i = 0; i < home.len && st == status_ok; i++) {
        if (str_eq(str_from(home.app[i]), app)) {
            st = lang_decode(a, &save_backup_copy_desc, buf_str(&home.kept[i]), out, err);
        }
    }
    platform_mutex_unlock(&home.mu);
    return st;
}

static void home_away(bool away) {
    platform_mutex_lock(&home.mu);
    home.away = away;
    platform_mutex_unlock(&home.mu);
}

static int home_stores(void) {
    platform_mutex_lock(&home.mu);
    int n = home.stores;
    platform_mutex_unlock(&home.mu);
    return n;
}

static int home_asks(void) {
    platform_mutex_lock(&home.mu);
    int n = home.asks;
    platform_mutex_unlock(&home.mu);
    return n;
}

static struct save_backup_config config = {.pc = {"one", 3}, .put = store_put, .get = store_get};

// ---- the server's loop, turned until a check holds or ms pass

static atomic_bool waking;

static void nothing(struct sessions_core *core, void *data) {
    (void)core, (void)data;
}

// Wakes the loop now and then, so it looks again.
static void waker(void *arg) {
    struct sessions_door_line *line = arg;
    while (atomic_load(&waking)) {
        (void)sessions_door_line_call(line, nothing, nullptr);
        platform_retry_pause_ms(50);
    }
}

static bool loop_until(struct sessions_core *core, bool (*holds)(struct sessions_core *core), uint64_t ms) {
    struct sessions_door_line *line = sessions_door_line(core, alloc_heap());
    atomic_store(&waking, true);
    struct platform_thread *t = nullptr;
    struct error err;
    if (platform_thread_start(waker, line, 0, "waker", &t, &err) != status_ok) {
        fault("no thread to wake the loop");
    }
    const uint64_t until = platform_timer_ms() + ms;
    bool held = false;
    while (!(held = holds(core)) && platform_timer_ms() < until) {
        struct platform_input in = platform_reactor_next(core->reactor);
        platform_input_free(&in);
        sessions_door_run(core);
    }
    atomic_store(&waking, false);
    platform_thread_join(t);
    sessions_door_run(core);
    sessions_door_line_free(line);
    return held;
}

static bool restoring(struct sessions_core *core) {
    return sessions_restore_set_restoring(core);
}

// ---- files

static void a_dir(const char *name, struct buf *dir) {
    platform_temp_dir(dir);
    buf_format(dir, "/%s-%u", name, platform_process_id());
    struct error err;
    if (platform_is_dir(buf_str(dir))) {
        (void)platform_dir_remove_all(buf_str(dir), &err);
    }
    if (platform_dir_create_all(buf_str(dir), &err) != status_ok) {
        fault("a folder: %.*s", (int)error_text(&err).len, error_text(&err).ptr);
    }
}

static void a_file(str dir, const char *name, str text) {
    struct buf path;
    buf_init(&path, alloc_heap());
    buf_format(&path, "%.*s/%s", (int)dir.len, dir.ptr, name);
    struct error err;
    CHECK(platform_file_write(buf_str(&path), text, &err) == status_ok);
    buf_drop(&path);
}

// This PC's saves gone, as with its disk.
static void disk_lost(void) {
    struct buf dir;
    struct platform_buf_list names;
    struct error err;
    buf_init(&dir, alloc_heap());
    platform_buf_list_init(&names, alloc_heap());
    save_folder(&dir);
    CHECK(platform_dir_list(buf_str(&dir), &names, &err) == status_ok);
    for (size_t i = 0; i < names.len; i++) {
        struct buf path;
        buf_init(&path, alloc_heap());
        platform_path_join(&path, buf_str(&dir), buf_str(&names.items[i]));
        if (platform_is_file(buf_str(&path))) {
            CHECK(platform_file_remove(buf_str(&path), &err) == status_ok);
        }
        buf_drop(&path);
    }
    platform_buf_list_drop(&names);
    buf_drop(&dir);
}

// The set an earlier run of this PC's server kept: two sessions, three tabs and one closed, carried from the files
// Nelson's set was in into the set's save, which home is given; then that ix ended.
static void kept_at_home(void) {
    struct allocator *a = alloc_heap();
    struct error err;
    struct buf old;
    buf_init(&old, a);
    a_dir("away-old", &old);
    str h = buf_str(&old);
    struct buf live;
    buf_init(&live, a);
    buf_format(&live, "%.*s/live", (int)h.len, h.ptr);
    CHECK(platform_dir_create_all(buf_str(&live), &err) == status_ok);
    a_file(h, "live/at.set",
           STR(SESSIONS_SET_VERSION "\nstart\t9\npid\t2\nseen\t3\nclosed\t0\nstopped\t0\nrestoring\t0\nattached\twork\n"
                                    "socket\t/tmp/x/at\n"
                                    "window\t2\t100\t30\twork\t/w\t1\t1\tone\tL1\t0\t\t\t/w\t\tbash\t\t\n"
                                    "window\t1\t100\t30\twork\t/w\t2\t0\ttwo\tL2\t1\t@m-window=1\tfx\t/a\t\tvim\tvim "
                                    "x\t\t/b\tid9\tnode\t\t\n"
                                    "window\t1\t80\t20\tprimary\t/p\t1\t3\tz\tL3\t0\t\t\t/p\t\tsh\t\t\n"));
    a_file(h, "closed-windows", STR(SESSIONS_SET_VERSION "\n8\tkept-closed\n"));
    save_backup_starts(&config);
    struct save_file f = {0};
    bool held = false;
    CHECK(save_open(STR("sessions"), sessions_save_save_declaration, &f, &held, &err) == status_ok);
    CHECK(sessions_set_carry(a, &f, &h, STR("at"), nullptr, &err) == status_ok);
    CHECK(save_backup_begin(&config, &err) == status_ok);
    const uint64_t until = platform_timer_ms() + 20'000;
    while (home_stores() < 1 && platform_timer_ms() < until) {
        platform_retry_pause_ms(10);
    }
    CHECK(home_stores() >= 1);
    save_close(&f);
    save_backup_end();
    (void)platform_dir_remove_all(h, &err);
    buf_drop(&live);
    buf_drop(&old);
}

TEST(with_home_out_of_reach_the_server_opens_at_once_and_its_old_tabs_come_back_beside_when_home_answers) {
    struct allocator *a = alloc_heap();
    struct error err;
    platform_saves_dir_for_test();
    disk_lost();
    kept_at_home();
    disk_lost();

    // The network off: this ix starts, and its server with it, with its own sessions.
    home_away(true);
    save_backup_starts(&config);
    struct buf dir;
    buf_init(&dir, a);
    a_dir("away-set", &dir);
    const int asks = home_asks();
    struct sessions_core *core = world();
    sessions_options_set_string(core, (struct sessions_place){SESSIONS_PLACE_GLOBAL_SESSION, 0},
                                STR("@session-set-dir"), false, buf_str(&dir));
    struct buf closed;
    buf_init(&closed, a);
    sessions_restore_set_closed_text(core, &closed); // the set's save opened: none here
    CHECK_EQ(home_asks(), asks); // nothing waited for home; not by the clock, as a busy drive is slow
    CHECK_STR_EQ(buf_str(&closed), STR(""));
    CHECK(!sessions_restore_set_restoring(core));
    CHECK(save_backup_begin(&config, &err) == status_ok);
    // Home stays away a while: nothing comes, and the server goes on.
    CHECK(!loop_until(core, restoring, 1'000));
    uint32_t s;
    CHECK(sessions_session_find(core, STR("main"), &s));

    // The network back: what home kept comes to the loop, and its tabs are rebuilt beside.
    home_away(false);
    save_backup_look();
    CHECK(loop_until(core, restoring, 20'000));
    CHECK(sessions_session_find(core, STR("main"), &s));
    CHECK(sessions_session_find(core, STR("other"), &s));
    buf_clear(&closed);
    sessions_restore_set_closed_text(core, &closed);
    CHECK_STR_EQ(buf_str(&closed), STR("8\tkept-closed\n"));
    sessions_restore_set_stop(core);

    sessions_core_drop(core);
    save_backup_end();
    (void)platform_dir_remove_all(buf_str(&dir), &err);
    for (size_t i = 0; i < home.len; i++) {
        buf_drop(&home.kept[i]);
    }
    home.len = 0;
    buf_drop(&closed);
    buf_drop(&dir);
}
