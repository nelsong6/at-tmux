// session-set.c: the set home kept comes back beside the sessions opened meanwhile.
#include <test_harness.h>

#include "command_world.h"
#include "sessions/client.h"
#include "sessions/restore.h"
#include "sessions/server.h"
#include "sessions/tty.h"

#include "save.h"
#include "save/save.h"
#include "platform/core.h"
#include "platform/system.h"

// A folder of the test's own in the temp folder, made empty.
static void set_test_dir(const char *name, struct buf *dir) {
    platform_temp_dir(dir);
    buf_format(dir, "/%s-%u", name, platform_process_id());
    struct error err;
    if (platform_is_dir(buf_str(dir))) {
        (void)platform_dir_remove_all(buf_str(dir), &err);
    }
    if (platform_dir_create_all(buf_str(dir), &err) != status_ok) {
        fault("set_test_dir: %.*s", (int)error_text(&err).len, error_text(&err).ptr);
    }
}

static void set_test_file(str dir, const char *name, str text) {
    struct buf path;
    buf_init(&path, alloc_heap());
    buf_format(&path, "%.*s/%s", (int)dir.len, dir.ptr, name);
    struct error err;
    CHECK(platform_file_write(buf_str(&path), text, &err) == status_ok);
    buf_drop(&path);
}

// Home was out of reach as ix started (backend 4.4): the server opened at once with its own sessions, and the set home
// kept comes later. It goes in the archive by its name, its tabs are rebuilt beside the sessions there (none taken
// over), its tabs closed go after this server's; the same set coming again brings nothing.
TEST(the_set_home_kept_comes_back_beside_the_sessions_opened_meanwhile) {
    struct allocator *a = alloc_heap();
    struct error err;
    platform_saves_dir_for_test();
    // What home kept: a set of two sessions and three tabs, with a tab closed, made as Nelson's files were carried.
    struct buf home;
    buf_init(&home, a);
    set_test_dir("set-came-home", &home);
    str h = buf_str(&home);
    struct buf sub;
    buf_init(&sub, a);
    buf_format(&sub, "%.*s/live", (int)h.len, h.ptr);
    CHECK(platform_dir_create_all(buf_str(&sub), &err) == status_ok);
    set_test_file(h, "live/at.set",
                  STR(SESSIONS_SET_VERSION "\nstart\t9\npid\t2\nseen\t3\nclosed\t0\nstopped\t0\nrestoring\t0\nattached\twork\n"
                                           "socket\t/tmp/x/at\n"
                                           "window\t2\t100\t30\twork\t/w\t1\t1\tone\tL1\t0\t\t\t/w\t\tbash\t\t\n"
                                           "window\t1\t100\t30\twork\t/w\t2\t0\ttwo\tL2\t1\t@m-window=1\tfx\t/a\t\tvim\tvim "
                                           "x\t\t/b\tid9\tnode\t\t\n"
                                           "window\t1\t80\t20\tprimary\t/p\t1\t3\tz\tL3\t0\t\t\t/p\t\tsh\t\t\n"));
    set_test_file(h, "closed-windows", STR(SESSIONS_SET_VERSION "\n8\tkept-closed\n"));
    buf_clear(&sub);
    buf_format(&sub, "%.*s/sessions.save", (int)h.len, h.ptr);
    struct save_file f = {0};
    bool held = false;
    CHECK(save_open_at(buf_str(&sub), sessions_save_save_declaration, &f, &held, &err) == status_ok);
    CHECK(sessions_set_carry(a, &f, &h, STR("at"), nullptr, &err) == status_ok);
    struct sessions_save_save m = {0};
    enum save_got got;
    CHECK(save_read(&f, a, &sessions_save_save_desc, &m, &got, &err) == status_ok);
    struct buf kept;
    buf_init(&kept, a);
    lang_encode(&sessions_save_save_desc, &m, &kept);
    lang_clear(a, &sessions_save_save_desc, &m);
    save_close(&f);

    // This PC's server, started with home away: its own sessions, and a folder for its set.
    struct buf dir;
    buf_init(&dir, a);
    set_test_dir("set-came", &dir);
    struct sessions_core *core = world();
    sessions_options_set_string(core, (struct sessions_place){SESSIONS_PLACE_GLOBAL_SESSION, 0},
                                STR("@session-set-dir"), false, buf_str(&dir));
    CHECK(!sessions_restore_set_restoring(core));

    CHECK(sessions_restore_set_came_back(core, buf_str(&kept), &err) == status_ok);
    // Rebuilt beside: a restore of its three tabs runs, and this server's sessions stay as they were.
    CHECK(sessions_restore_set_restoring(core));
    struct buf status;
    buf_init(&status, a);
    sessions_restore_set_status(core, &status);
    CHECK_STR_EQ(buf_str(&status), STR("restoring 0 of 3 windows"));
    uint32_t s;
    CHECK(sessions_session_find(core, STR("main"), &s));
    CHECK(sessions_session_find(core, STR("other"), &s));
    struct buf closed;
    buf_init(&closed, a);
    sessions_restore_set_closed_text(core, &closed);
    CHECK_STR_EQ(buf_str(&closed), STR("8\tkept-closed\n"));

    // The server ends that restore; the same set coming again is in the archive already, and brings nothing.
    sessions_restore_set_stop(core);
    CHECK(!sessions_restore_set_restoring(core));
    CHECK(sessions_restore_set_came_back(core, buf_str(&kept), &err) == status_ok);
    CHECK(!sessions_restore_set_restoring(core));
    buf_clear(&closed);
    sessions_restore_set_closed_text(core, &closed);
    CHECK_STR_EQ(buf_str(&closed), STR("8\tkept-closed\n"));
    // It is there by its name, for `session restore`.
    str name = STR("archive/at-9.set");
    CHECK(sessions_restore_set_restore(core, &name, 1, nullptr, nullptr, nullptr, &err) == status_ok);
    CHECK(sessions_restore_set_restoring(core));

    // Bytes that aren't a save are refused, saying so.
    CHECK(sessions_restore_set_came_back(core, STR("\xff\xff\xff"), &err) != status_ok);

    sessions_core_drop(core);
    (void)platform_dir_remove_all(buf_str(&dir), &err);
    (void)platform_dir_remove_all(h, &err);
    buf_drop(&closed);
    buf_drop(&status);
    buf_drop(&dir);
    buf_drop(&kept);
    buf_drop(&sub);
    buf_drop(&home);
}

// A tab's name a person gave comes back before its other panes and its layout: one of those that fails ends the rest.
TEST(a_tabs_name_comes_back_before_what_may_fail) {
    struct allocator *a = alloc_heap();
    struct platform_buf_list f;
    platform_buf_list_init(&f, a);
    for (size_t i = 0; i < SESSIONS_SET_CLOSED_PANES + (2 * SESSIONS_SET_PANE_FIELDS); i++) {
        platform_buf_list_push(&f, i == 1 ? STR("s") : i == 5 ? STR("mine") : i == 3 || i == 4 ? STR("0") : STR(""));
    }
    struct sessions_set_dos dos = {0};
    const uint32_t indexes[] = {0};
    sessions_set_reopen_dos(a, &f, indexes, 1, true, 0, false, &dos);
    CHECK(dos.len >= 4 && dos.items[0].kind == SESSIONS_SET_DO_TAB_OPEN);
    CHECK(dos.len >= 4 && dos.items[1].kind == SESSIONS_SET_DO_TAB_RENAME);
    CHECK_STR_EQ(buf_str(&dos.items[1].text), STR("mine"));
    CHECK(dos.len >= 4 && dos.items[2].kind == SESSIONS_SET_DO_PANE_SPLIT);
    sessions_set_dos_drop(a, &dos);
    platform_buf_list_drop(&f);
}
