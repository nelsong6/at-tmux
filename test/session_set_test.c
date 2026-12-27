// session-set.c: the set home kept comes back beside the sessions opened meanwhile.
#include <test_harness.h>

#include "command_world.h"
#include "sessions/client.h"
#include "sessions/commands.h"
#include "sessions/registry.h"
#include "sessions/restore.h"
#include "sessions/server.h"
#include "sessions/tty.h"
#include "sessions/ui.h"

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

// text, a snapshot's, as a save's set, borrowing it; its lines from a list of the test's own.
struct set_test_set {
    struct sessions_set_snap snap;
    struct sessions_save_set set;
};

static void set_test_lines(struct sessions_save_line_list *l, const struct platform_buf_list *lines, size_t n) {
    *l = (struct sessions_save_line_list){.items = ALLOC_ZEROED(alloc_heap(), struct sessions_save_line, n), .len = n};
    for (size_t i = 0; i < n; i++) {
        l->items[i].fields = (struct lang_strs){.items = ALLOC(alloc_heap(), str, lines[i].len), .len = lines[i].len};
        for (size_t k = 0; k < lines[i].len; k++) {
            l->items[i].fields.items[k] = buf_str(&lines[i].items[k]);
        }
    }
}

static void set_test_lines_drop(struct sessions_save_line_list *l) {
    for (size_t i = 0; i < l->len; i++) {
        ALLOC_DROP(alloc_heap(), l->items[i].fields.items, l->items[i].fields.len);
    }
    ALLOC_DROP(alloc_heap(), l->items, l->len);
}

static void set_test_set(str text, struct set_test_set *t) {
    sessions_set_snap_init(&t->snap, alloc_heap());
    CHECK(sessions_set_parse_snap(text, &t->snap));
    t->set = (struct sessions_save_set){.start = t->snap.start,
                                        .pid = t->snap.pid,
                                        .seen = t->snap.seen,
                                        .stopped = t->snap.stopped,
                                        .attached = buf_str(&t->snap.attached),
                                        .socket = buf_str(&t->snap.socket)};
    set_test_lines(&t->set.windows, t->snap.windows, t->snap.nwindows);
}

static void set_test_set_drop(struct set_test_set *t) {
    set_test_lines_drop(&t->set.windows);
    sessions_set_snap_drop(&t->snap);
}

// sessions' save as an ix before left it, at path (empty: the app's own): text its set, closed the one tab closed (empty:
// none), and archived, when there is one, the set at-9.set of its archive.
static void set_test_save(str path, str text, str closed, str archived) {
    struct set_test_set t;
    set_test_set(text, &t);
    struct platform_buf_list line;
    platform_buf_list_init(&line, alloc_heap());
    struct sessions_save_save m = {.set = &t.set};
    if (closed.len != 0) {
        sessions_set_split(closed, &line);
        set_test_lines(&m.closed, &line, 1);
    }
    struct save_file f = {0};
    bool held = false;
    struct error err;
    CHECK((path.len != 0 ? save_open_at(path, sessions_save_save_declaration, &f, &held, &err)
                         : save_open(STR("sessions"), sessions_save_save_declaration, &f, &held, &err)) == status_ok);
    CHECK(save_write(&f, &sessions_save_save_desc, &m, &err) == status_ok);
    if (archived.len != 0) {
        struct set_test_set old;
        set_test_set(archived, &old);
        CHECK(save_archive_put(&f, STR("at-9.set"), &sessions_save_set_desc, &old.set, 50, &err) == status_ok);
        set_test_set_drop(&old);
    }
    save_close(&f);
    if (closed.len != 0) {
        set_test_lines_drop(&m.closed);
    }
    platform_buf_list_drop(&line);
    set_test_set_drop(&t);
}

// Whatever a pane runs is an app here, started and never heard of again.
static enum sessions_app_start set_test_starts(struct sessions_core *core, void *ctx,
                                               const struct sessions_app_starting *how, uint64_t *instance,
                                               struct error *err) {
    (void)core;
    (void)ctx;
    (void)err;
    *instance = how->pane + 1;
    return sessions_app_started;
}

// A window, attached to session name, made for it when there is none.
static uint32_t set_test_window(struct sessions_core *core, str name) {
    const uint32_t client = sessions_client_create(core, nullptr);
    const struct sessions_client_window_facts facts = {.cwd = STR("/"), .pid = 1};
    sessions_client_become_window(core, client, &facts);
    sessions_client_window_size(core, client, 120, 40, 8, 16);
    sessions_client_identify_window(core, client);
    const struct sessions_session_attach_how how = {.name = name, .create = true};
    struct error err;
    EXPECT(sessions_session_attach_client(core, client, &how, &err) == status_ok);
    return client;
}

// Home was out of reach as ix started (backend 4.4): the server opened at once with its own sessions, and the set home
// kept comes later. It goes in the archive by its name, its tabs are rebuilt beside the sessions there (none taken
// over), its tabs closed go after this server's; the same set coming again brings nothing.
TEST(the_set_home_kept_comes_back_beside_the_sessions_opened_meanwhile) {
    struct allocator *a = alloc_heap();
    struct error err;
    platform_saves_dir_for_test();
    // What home kept: a set of two sessions and three tabs, with a tab closed.
    struct buf home;
    buf_init(&home, a);
    set_test_dir("set-came-home", &home);
    str h = buf_str(&home);
    struct buf sub;
    buf_init(&sub, a);
    buf_format(&sub, "%.*s/sessions.save", (int)h.len, h.ptr);
    set_test_save(buf_str(&sub),
                  STR(SESSIONS_SET_VERSION "\nstart\t9\npid\t2\nseen\t3\nclosed\t0\nstopped\t0\nrestoring\t0\nattached\twork\n"
                                           "socket\t/tmp/x/at\n"
                                           "window\t2\t100\t30\twork\t/w\t1\t1\tone\tL1\t0\t\t\t/w\t\tbash\t\t\n"
                                           "window\t1\t100\t30\twork\t/w\t2\t0\ttwo\tL2\t1\t@m-window=1\tfx\t/a\t\tvim\tvim "
                                           "x\t\t/b\tid9\tnode\t\t\n"
                                           "window\t1\t80\t20\tprimary\t/p\t1\t3\tz\tL3\t0\t\t\t/p\t\tsh\t\t\n"),
                  STR("8\tkept-closed"), STR(""));
    struct save_file f = {0};
    bool held = false;
    CHECK(save_open_at(buf_str(&sub), sessions_save_save_declaration, &f, &held, &err) == status_ok);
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

    // The tabs are back, and a line on the status line says so: what is typed then is the tab's, as ix has just started.
    core->registry->app_starter = (struct sessions_app_starter){.start_in = set_test_starts};
    core->next.session = core->next.tab = core->next.pane = 5; // after the world's own
    struct sessions_pane *front = sessions_core_pane(core, 3); // main's tab in front, which runs an app
    front->native = front->native_running = front->native_app = true;
    const uint32_t window = set_test_window(core, STR("main"));
    while (sessions_restore_set_restoring(core)) {
        sessions_restore_set_timer(core, SESSIONS_TIMER_SET_STEP, 0);
    }
    sessions_client_focus(core, window, true); // the window came up: no key
    CHECK(sessions_status_message_active(core, window));
    sessions_client_fire_key(core, window, 'x', STR("x"));
    CHECK(!sessions_status_message_active(core, window));
    EXPECT_EQ(sessions_core_pane(core, 3)->ntyped_ahead, 1U);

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

// ix starts, and the person types before the tabs of before are back: it goes to the one that was in front, not to the
// fresh shell whose place they take.
TEST(what_is_typed_before_the_tabs_are_back_goes_to_the_one_in_front) {
    struct buf dir;
    buf_init(&dir, alloc_heap());
    set_test_dir("set-typed", &dir);
    struct buf sub;
    buf_init(&sub, alloc_heap());
    buf_format(&sub, "%.*s/saves", (int)dir.len, dir.ptr);
    struct error err;
    CHECK(platform_dir_create_all(buf_str(&sub), &err) == status_ok);
    platform_set_saves_dir(buf_str(&sub)); // its own: the test before this one left a set in theirs
    set_test_save(STR(""),
                  STR(SESSIONS_SET_VERSION "\nstart\t9\npid\t2\nseen\t3\nclosed\t0\nstopped\t4\nrestoring\t0\nattached\tprimary\n"
                                           "socket\t/tmp/x/at\n"
                                           "window\t1\t100\t30\tprimary\t/w\t1\t0\tone\t\t0\t\t\t/w\t\tshell\t\t1\n"
                                           "window\t0\t100\t30\tprimary\t/w\t2\t0\ttwo\t\t0\t\t\t/w\t\tshell\t\t1\n"),
                  STR(""), STR(""));
    struct sessions_core *core = world_core();
    buf_put(&core->server->socket_path, STR("/tmp/x/at"));
    sessions_options_set_string(core, (struct sessions_place){SESSIONS_PLACE_GLOBAL_SESSION, 0},
                                STR("@session-set-dir"), false, buf_str(&dir));
    core->registry->app_starter = (struct sessions_app_starter){.start_in = set_test_starts};

    const uint32_t window = set_test_window(core, STR("primary"));
    sessions_client_fire_key(core, window, 'x', STR("x"));
    CHECK(!sessions_restore_set_restoring(core));
    uint32_t tab;
    CHECK(sessions_session_current_tab(sessions_core_session(core, sessions_core_client(core, window)->session), &tab));
    const struct sessions_tab *front = sessions_core_tab(core, tab);
    CHECK_STR_EQ(buf_str(&front->name), STR("one"));
    EXPECT_EQ(sessions_core_pane(core, front->active)->ntyped_ahead, 1U);

    sessions_core_drop(core);
    (void)platform_dir_remove_all(buf_str(&dir), &err);
    buf_drop(&sub);
    buf_drop(&dir);
}

// The offer to restore opens by itself over what is typed: an Enter or Escape of running text is the tab's, and neither
// brings the set nor puts it away.
TEST(the_offer_to_restore_takes_no_running_text) {
    struct buf dir;
    buf_init(&dir, alloc_heap());
    set_test_dir("set-offer", &dir);
    struct buf sub;
    buf_init(&sub, alloc_heap());
    buf_format(&sub, "%.*s/saves", (int)dir.len, dir.ptr);
    struct error err;
    CHECK(platform_dir_create_all(buf_str(&sub), &err) == status_ok);
    platform_set_saves_dir(buf_str(&sub));
    set_test_save(STR(""),
                  STR(SESSIONS_SET_VERSION "\nstart\t9\npid\t2\nseen\t3\nclosed\t0\nstopped\t4\nrestoring\t0\nattached\tprimary\n"
                                           "socket\t/tmp/x/at\n"
                                           "window\t1\t100\t30\tprimary\t/w\t1\t0\tone\t\t0\t\t\t/w\t\tshell\t\t1\n"),
                  STR(""), STR(""));
    struct sessions_core *core = world(); // in use already: the set is offered, not brought back unasked
    buf_put(&core->server->socket_path, STR("/tmp/x/at"));
    sessions_options_set_string(core, (struct sessions_place){SESSIONS_PLACE_GLOBAL_SESSION, 0},
                                STR("@session-set-dir"), false, buf_str(&dir));
    struct sessions_pane *front = sessions_core_pane(core, 3);
    front->native = front->native_running = front->native_app = true;
    const uint32_t window = set_test_window(core, STR("main"));
    sessions_restore_set_timer(core, SESSIONS_TIMER_SET_OFFER, 0);
    CHECK(sessions_restore_set_offer_shown_on(core, window));
    sessions_client_fire_key(core, window, PLATFORM_C0_CR, STR(""));
    sessions_client_fire_key(core, window, PLATFORM_C0_ESC, STR(""));
    CHECK(sessions_restore_set_offer_shown_on(core, window));
    CHECK(!sessions_restore_set_restoring(core));
    EXPECT_EQ(front->ntyped_ahead, 2U);
    sessions_core_client(core, window)->typed_at = 0; // a pause
    sessions_client_fire_key(core, window, PLATFORM_C0_CR, STR(""));
    CHECK(!sessions_restore_set_offer_shown_on(core, window));
    CHECK(sessions_restore_set_restoring(core));

    sessions_restore_set_stop(core);
    sessions_core_drop(core);
    (void)platform_dir_remove_all(buf_str(&dir), &err);
    buf_drop(&sub);
    buf_drop(&dir);
}

static struct lang_app_run *set_test_carry(struct sessions_core *core, struct allocator *a, const str *words, size_t count,
                                           str folder) {
    (void)core;
    (void)folder;
    if (count != 1 || !str_eq(words[0], STR("tuner"))) {
        return nullptr;
    }
    struct lang_shell_resume resume = {.id = STR("0123456789abcdef")};
    struct lang_app_run run = {0};
    lang_app_run_set_shell_resume(&run, &resume);
    return lang_copy(a, &lang_app_run_desc, &run);
}

// The tabs and sets of an ix on this PC's Windows are written as they are kept today, none lost, and once.
TEST(the_sets_of_builds_before_are_written_anew) {
    struct allocator *a = alloc_heap();
    struct buf dir;
    buf_init(&dir, a);
    set_test_dir("set-before", &dir);
    struct buf sub;
    buf_init(&sub, a);
    buf_format(&sub, "%.*s/saves", (int)dir.len, dir.ptr);
    struct error err;
    CHECK(platform_dir_create_all(buf_str(&sub), &err) == status_ok);
    platform_set_saves_dir(buf_str(&sub));
    set_test_save(STR(""),
                  STR(SESSIONS_SET_VERSION "\nstart\t9\npid\t2\nseen\t3\nclosed\t0\nstopped\t4\nrestoring\t0\nattached\tprimary\n"
                                           "socket\t/tmp/x/at\n"
                                           "window\t1\t100\t30\tprimary\t/w\t1\t0\tone\t\t0\t\t\t/w\t\tshell\t\t1\n"),
                  STR("8\ts\tD:\\\\repos\t1\t0\tn\tL\t0\t\t\tD:/repos/D:/repos/ix\t\ttuner\tix tuner\t1\tD:/w\tid9\tnode\tvim x\t"),
                  STR(SESSIONS_SET_VERSION "\nstart\t9\npid\t2\nseen\t3\nclosed\t0\nstopped\t4\nrestoring\t0\nattached\tsystem\n"
                                           "socket\t/tmp/x/at\n"
                                           "window\t1\t100\t30\tsystem\tD:/repos\t1\t0\tone\t\t0\t\t\tC:/Users/Nelson\t\tspt\tix "
                                           "spt\t1\n"));
    struct sessions_core *core = world();
    core->registry->pane_carry = set_test_carry;
    sessions_options_set_string(core, (struct sessions_place){SESSIONS_PLACE_GLOBAL_SESSION, 0},
                                STR("@session-set-dir"), false, buf_str(&dir));
    sessions_restore_set_offer_try(core); // it first looks at what the server before left
    struct buf text;
    buf_init(&text, a);
    sessions_restore_set_closed_text(core, &text);
    CHECK_CONTAINS(buf_str(&text), "8\ts\t/d/repos\t1\t0\tn\tL\t0\t\t\t/d/repos/ix\t\ttuner\trun:");
    CHECK_CONTAINS(buf_str(&text), "\t1\t/d/w\tid9\tnode\tvim x\t\n");
    sessions_core_drop(core);

    struct save_file f = {0};
    bool held = false;
    bool found = false;
    struct sessions_save_set old = {0};
    CHECK(save_open(STR("sessions"), sessions_save_save_declaration, &f, &held, &err) == status_ok);
    CHECK(save_archive_read(&f, STR("at-9.set"), a, &sessions_save_set_desc, &old, &found, &err) == status_ok);
    save_close(&f);
    CHECK(found && old.windows.len == 1);
    const struct lang_strs *l = &old.windows.items[0].fields;
    CHECK_STR_EQ(l->items[5], STR("/d/repos"));
    CHECK_STR_EQ(l->items[SESSIONS_SET_WINDOW_PANES], STR("/c/Users/Nelson"));
    CHECK_STR_EQ(l->items[SESSIONS_SET_WINDOW_PANES + 3], STR("spt"));
    lang_clear(a, &sessions_save_set_desc, &old);
    (void)platform_dir_remove_all(buf_str(&dir), &err);
    buf_drop(&text);
    buf_drop(&sub);
    buf_drop(&dir);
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
