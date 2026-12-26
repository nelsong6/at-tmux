// server-upgrade.c's records: a pane's screen comes through a move as it was. And what the person types while a move holds
// the apps (held.h).
#include <test_harness.h>

#include "command_world.h"
#include "sessions/client.h"
#include "sessions/commands.h"
#include "sessions/door.h"
#include "sessions/environment.h"
#include "sessions/held.h"
#include "sessions/native.h"
#include "sessions/session.h"
#include "sessions/ui.h"
#include "vt/screen.h"
#include "sessions/key_bindings.h"
#include "sessions/keys.h"
#include "sessions/parse.h"
#include "sessions/registry.h"
#include "sessions/restore.h"
#include "sessions/server.h"
#include "sessions/tty.h"

#include "base/codec.h"

#include <platform/ipc.h>
#include <platform/reactor.h>

#include <stdio.h>

static struct vt_wire_reader reader_of(const struct buf *b) {
    return vt_wire_reader_init(buf_str(b));
}

TEST(screens_round_trip) {
    struct allocator *a = alloc_heap();
    struct vt_screen s;
    vt_screen_init(&s, a, 10, 3, 100);
    (void)vt_screen_set_title(&s, STR("a title"));
    vt_screen_set_path(&s, STR("/p"));
    s.cx = 4;
    s.cy = 2;
    s.saved_cx = 1;
    s.mode = 0x30;
    for (size_t i = 0; i < s.ntabs; i++) {
        s.tabs[i] = i == 2;
    }
    struct buf w;
    buf_init(&w, a);
    sessions_upgrade_save_screen(&w, &s);
    struct vt_screen back;
    vt_screen_init(&back, a, 10, 3, 0);
    struct error err;
    struct vt_wire_reader r = reader_of(&w);
    CHECK(sessions_upgrade_restore_screen(&r, &back, &err) == status_ok);
    CHECK_STR_EQ(buf_str(&back.title), STR("a title"));
    CHECK(back.has_path);
    CHECK_STR_EQ(buf_str(&back.path), STR("/p"));
    CHECK(back.cx == 4 && back.cy == 2 && back.saved_cx == 1 && back.mode == 0x30);
    CHECK_EQ(back.ntabs, 10);
    for (size_t i = 0; i < back.ntabs && i < s.ntabs; i++) {
        CHECK_EQ(back.tabs[i], s.tabs[i]);
    }
    CHECK(back.grid.sx == 10 && back.grid.sy == 3);
    // A cursor past the screen is refused.
    s.cy = 3;
    buf_clear(&w);
    sessions_upgrade_save_screen(&w, &s);
    struct vt_screen past;
    vt_screen_init(&past, a, 10, 3, 0);
    r = reader_of(&w);
    CHECK(sessions_upgrade_restore_screen(&r, &past, &err) != status_ok);
    CHECK(r.error);
    vt_screen_drop(&past);
    vt_screen_drop(&back);
    vt_screen_drop(&s);
    buf_drop(&w);
}

// What 1.0.235 handed over: session main with the tabs edit (panes 1 and 2) and build (3, an app's), each with two lines written.
// It is a build's own bytes, kept as they came: never make them anew by today's code. Where it no longer reads, no PC with an ix
// of then can move to this one: read what is new only while vt_wire_left says it is there (upgr_read_typed's place shows how).
static const char state_of_235[] = {
#embed "state-1.0.235.bin"
};

TEST(an_older_builds_state_is_taken_over) {
    struct sessions_core *core = world_core();
    const struct sessions_handover_part *part = &core->restore->upgrade.sessions_part;
    struct vt_wire_reader r = vt_wire_reader_init((str){state_of_235, sizeof state_of_235});
    struct error err;
    if (part->oldest > 2 || part->restore(core, part->self, &r, 2, &err) != status_ok) {
        fault("1.0.235's state isn't taken over: %.*s", (int)error_text(&err).len, error_text(&err).ptr);
    }
    CHECK_EQ(vt_wire_left(&r), 0);
    CHECK_STR_EQ(buf_str(&sessions_core_session(core, 1)->name), STR("main"));
    CHECK_STR_EQ(buf_str(&sessions_core_tab(core, 1)->name), STR("edit"));
    CHECK_STR_EQ(buf_str(&sessions_core_tab(core, 2)->name), STR("build"));
    const struct sessions_tab *edit = sessions_core_tab(core, 1);
    CHECK(edit->sx == 80 && edit->sy == 24 && edit->panes.len == 2 && edit->active == 1);
    CHECK_EQ(sessions_core_session(core, 1)->current, 2);
    for (uint32_t p = 1; p <= 3; p++) {
        const struct sessions_pane *pane = sessions_core_pane(core, p);
        struct vt_grid_cell gc;
        vt_grid_get_cell(&pane->base.grid, 5, 0, &gc); // "pane 1"
        CHECK_EQ(gc.data.data[0], '0' + p);
        CHECK_EQ(pane->native, p == 3);
    }
    sessions_core_drop(core);
}

// --- What is typed meanwhile ---------------------------------------------------------------------

// The app's next record from the core, already sent (none waits): nullptr once the channel ended.
static struct lang_to_pane *app_hears(struct lang_channel *ch) {
    void *got = nullptr;
    return lang_channel_recv(ch, &got) ? got : nullptr;
}

// The app's channel, opened and run through the door: the core's first answer is taken.
static struct lang_channel *app_opens(struct sessions_core *core, struct lang_world *w, struct lang_to_pane **answer) {
    struct lang_channel *ch = nullptr;
    struct lang_world_error werr;
    EXPECT(lang_world_channel(w, lang_channel_pane, &ch, &werr) == status_ok);
    sessions_door_run(core);
    *answer = app_hears(ch);
    return ch;
}

static const struct lang_app_caller in_pane_0 = {.has_pane = true, .pane = 0};

// An app in pane 0 of core: its World, and its channel once the core answered PaneStarted.
struct app {
    struct lang_world *world;
    struct lang_channel *channel;
};

static void app_start(struct sessions_core *core, struct app *app) {
    struct lang_world_error werr;
    CHECK(lang_world_in_process(core->a, sessions_door(core), &in_pane_0, &app->world, &werr) == status_ok);
    struct lang_to_pane *to = nullptr;
    app->channel = app_opens(core, app->world, &to);
    CHECK(to != nullptr && lang_to_pane_get_started(to) != nullptr);
    lang_free(core->a, &lang_to_pane_desc, to);
}

static void app_drop(struct sessions_core *core, struct app *app) {
    lang_channel_free(app->channel);
    sessions_door_run(core);
    lang_world_free(app->world);
}

// Whoever's: those that were sent it so far, forgotten.
static void app_heard(struct sessions_core *core, const struct app *app) {
    while (lang_outlet_queued(sessions_core_pane(core, 0)->native_outlet) != 0) {
        lang_free(core->a, &lang_to_pane_desc, app_hears(app->channel));
    }
}

// A core with session s, its tab w and pane 0 (40x24), native and running its app.
static struct sessions_core *native_world(void) {
    struct sessions_core *core = world_core();
    uint32_t s = world_session(core, 0, "s", 0);
    world_tab(core, s, 0, 0, "w", 0, 1);
    struct sessions_pane *p = sessions_core_pane(core, 0);
    p->native = true;
    p->native_running = true;
    p->native_app = true;
    return core;
}

static struct buf held_given;

// The window's record, a key's text here, acted on as the window's link does.
static void held_types(struct sessions_core *core, uint32_t client, str record, const uint32_t *pane) {
    buf_format(&held_given, "%.*s ", (int)record.len, record.ptr);
    if (pane != nullptr) {
        sessions_client_key_at(core, client, *pane, (platform_key_code)record.ptr[0]);
    } else {
        sessions_client_fire_key(core, client, (platform_key_code)record.ptr[0], record);
    }
}

// A window on session s.
static uint32_t held_opens(struct sessions_core *core, bool looks) {
    uint32_t client = sessions_client_create(core, nullptr);
    struct sessions_client_window_facts facts = {.cwd = STR("/"), .pid = 1};
    sessions_client_become_window(core, client, &facts);
    sessions_client_window_size(core, client, 120, 40, 8, 16);
    sessions_client_identify_window(core, client);
    struct sessions_session_attach_how how = {.name = STR("s")};
    struct error err;
    EXPECT(sessions_session_attach_client(core, client, &how, &err) == status_ok);
    if (looks) {
        sessions_core_client(core, client)->flags |= SESSIONS_CLIENT_READONLY;
    }
    sessions_held_attached(core);
    return client;
}

// What is typed while a move holds the apps goes to none of them, and to the one build that goes on, once and in order:
// the old one's when the move is off, else the new one's, and there not before it is ix and has a window he types in.
TEST(what_is_typed_while_a_move_holds_the_apps_is_given_once) {
    buf_init(&held_given, alloc_heap());
    struct sessions_core *was = native_world(), *is = native_world();
    was->registry->held_input = is->registry->held_input = held_types;
    struct app app;
    app_start(was, &app);
    const uint32_t window = held_opens(was, false);
    app_heard(was, &app);
    const struct sessions_pane *p = sessions_core_pane(was, 0);

    // Off: given all, by the build that kept it.
    sessions_held_begin(was);
    sessions_native_key(was, 0, 'a');
    sessions_held_keep(was, window, STR("1"));
    EXPECT_EQ(lang_outlet_queued(p->native_outlet), 0U);
    sessions_held_end(was);
    EXPECT_EQ(lang_outlet_queued(p->native_outlet), 2U);
    CHECK_STR_EQ(buf_str(&held_given), STR("1 "));
    app_heard(was, &app);
    buf_clear(&held_given);

    // Carried through: the pane's in its record, the window's as the old build ends.
    sessions_held_begin(was);
    sessions_native_key(was, 0, 'b');
    sessions_native_paste(was, 0, STR("c"));
    struct buf w, last;
    buf_init(&w, was->a);
    buf_init(&last, was->a);
    sessions_upgrade_save_native(&w, p);
    sessions_held_keep(was, window, STR("2"));
    sessions_held_keep(was, window, STR("3"));
    sessions_held_last(was, &last);
    EXPECT_EQ(lang_outlet_queued(p->native_outlet), 0U);

    sessions_held_begin(is);
    struct vt_wire_reader r = reader_of(&w);
    CHECK(sessions_upgrade_restore_native(is, &r, 0));
    CHECK_EQ(vt_wire_left(&r), 0);
    struct app now;
    app_start(is, &now);
    EXPECT_EQ(lang_outlet_queued(sessions_core_pane(is, 0)->native_outlet), 0U);
    sessions_held_carried(is, buf_str(&last), true);
    sessions_held_end(is);
    EXPECT_EQ(lang_outlet_queued(sessions_core_pane(is, 0)->native_outlet), 2U);
    app_heard(is, &now);
    // No window was there yet: the first he types in is given it.
    (void)held_opens(is, true);
    EXPECT_EQ(held_given.len, 0U);
    (void)held_opens(is, false);
    CHECK_STR_EQ(buf_str(&held_given), STR("2 3 "));

    // None in time: it goes, a password perhaps, and no window later has it.
    buf_clear(&held_given);
    struct sessions_core *late = native_world();
    late->registry->held_input = held_types;
    sessions_held_begin(late);
    sessions_held_carried(late, buf_str(&last), true);
    sessions_held_end(late);
    sessions_held_late(late);
    (void)held_opens(late, false);
    EXPECT_EQ(held_given.len, 0U);

    buf_drop(&w);
    buf_drop(&last);
    app_drop(was, &app);
    app_drop(is, &now);
    sessions_core_drop(was);
    sessions_core_drop(is);
    sessions_core_drop(late);
    buf_drop(&held_given);
}

static uint32_t menu_answers;

static void menu_answered(struct sessions_core *core, uint32_t client, void *data, bool has_line, uint32_t line,
                          platform_key_code key) {
    (void)core;
    (void)client;
    (void)data;
    (void)line;
    (void)key;
    menu_answers += has_line ? 1 : 0;
}

static void desktop_menu(struct sessions_core *core, platform_key_code key, const uint32_t *client, bool in_front) {
    (void)key;
    (void)in_front;
    const struct sessions_client_menu_line lines[] = {
        {.name = STR("One"), .has_name = true, .key = STR("Enter"), .has_key = true}};
    CHECK(client != nullptr);
    CHECK(sessions_menu_centred(core, *client, STR("menu"), false, lines, 1, menu_answered, nullptr));
}

// What he typed at a program goes to no other, whatever came in front meanwhile: not to the menu Win opens after it, nor
// to a tab something else put there. What he typed after Win is the menu's.
TEST(what_is_typed_in_a_move_goes_where_it_was_typed) {
    buf_init(&held_given, alloc_heap());
    struct sessions_core *core = native_world();
    core->registry->held_input = held_types;
    sessions_registry_desktop_key(core->registry,
                                  (struct sessions_desktop_key){.key = PLATFORM_KEYC_WIN, .pressed = desktop_menu});
    world_tab(core, 0, 1, 1, "x", 1, 1);
    struct sessions_pane *other = sessions_core_pane(core, 1);
    other->native = other->native_running = other->native_app = true;
    struct app app;
    app_start(core, &app);
    const struct sessions_pane *p = sessions_core_pane(core, 0);
    const uint32_t first = 0, second = 1;
    (void)sessions_session_set_current(core, 0, &first);
    const uint32_t window = held_opens(core, false);
    app_heard(core, &app);

    menu_answers = 0;
    sessions_held_begin(core);
    sessions_held_keep(core, window, STR("\r"));
    CHECK(sessions_held_desktop(core, PLATFORM_KEYC_WIN, false, 0));
    sessions_held_end(core);
    EXPECT_EQ(lang_outlet_queued(p->native_outlet), 1U);
    EXPECT_EQ(menu_answers, 0U);
    sessions_client_clear_overlay(core, window);
    app_heard(core, &app);

    sessions_held_begin(core);
    CHECK(sessions_held_desktop(core, PLATFORM_KEYC_WIN, false, 0));
    sessions_held_keep(core, window, STR("\r"));
    sessions_held_end(core);
    EXPECT_EQ(lang_outlet_queued(p->native_outlet), 0U);
    EXPECT_EQ(menu_answers, 1U);

    sessions_held_begin(core);
    sessions_held_keep(core, window, STR("x"));
    (void)sessions_session_set_current(core, 0, &second);
    sessions_held_end(core);
    EXPECT_EQ(lang_outlet_queued(p->native_outlet), 1U);
    EXPECT_EQ(other->ntyped_ahead, 0U);
    app_heard(core, &app);

    // Nor to copy mode, come over that program since.
    (void)sessions_session_set_current(core, 0, &first);
    sessions_held_begin(core);
    sessions_held_keep(core, window, STR("q"));
    CHECK(sessions_pane_copy_mode_enter(core, 0, 0, false, false));
    sessions_held_end(core);
    EXPECT(str_find(buf_str(&held_given), STR("q")) == held_given.len); // nor would a paste be
    // It is sent what copy mode asked it meanwhile, its lines, and no key.
    EXPECT_EQ(lang_outlet_queued(p->native_outlet), 1U);
    struct lang_to_pane *to = app_hears(app.channel);
    EXPECT(to != nullptr && lang_to_pane_get_key(to) == nullptr);
    lang_free(core->a, &lang_to_pane_desc, to);
    EXPECT_EQ(p->nmodes, 1U);

    app_drop(core, &app);
    sessions_core_drop(core);
    buf_drop(&held_given);
}

// The notice of a move comes up over a program he types in: running text goes on to that program, its Enter too, and
// only an Enter after a pause answers, none pressed just as the notice opens.
TEST(a_notice_takes_no_running_text) {
    struct sessions_core *core = native_world();
    struct app app;
    app_start(core, &app);
    const struct sessions_pane *p = sessions_core_pane(core, 0);
    const uint32_t window = held_opens(core, false);
    app_heard(core, &app);
    const struct sessions_client_menu_line lines[] = {
        {.name = STR("Move now"), .has_name = true, .key = STR("Enter"), .has_key = true}};
    menu_answers = 0;
    CHECK(sessions_menu_centred(core, window, STR("notice"), true, lines, 1, menu_answered, nullptr));
    sessions_client_fire_key(core, window, PLATFORM_C0_CR, STR(""));
    EXPECT_EQ(lang_outlet_queued(p->native_outlet), 1U);
    app_heard(core, &app);
    sessions_client_fire_key(core, window, 'b', STR("b"));
    sessions_client_paste(core, window, nullptr, STR("c"));
    sessions_client_fire_key(core, window, PLATFORM_C0_CR, STR(""));
    EXPECT_EQ(lang_outlet_queued(p->native_outlet), 3U);
    EXPECT_EQ(menu_answers, 0U);
    struct sessions_client *c = sessions_core_client(core, window);
    EXPECT(sessions_client_has_overlay(c));
    c->typed_at = 0; // a pause
    sessions_client_fire_key(core, window, PLATFORM_C0_CR, STR(""));
    EXPECT_EQ(lang_outlet_queued(p->native_outlet), 3U);
    EXPECT_EQ(menu_answers, 1U);
    app_drop(core, &app);
    sessions_core_drop(core);
}

// A window's link of the test's: each record is a key 'o'.
static struct lang_outlet *there_outlet;
static uint32_t there_client;

static void there_envelope(struct sessions_core *core, struct lang_envelope *e) {
    if (lang_envelope_step(e) == lang_channel_opened) {
        there_outlet = lang_envelope_outlet(e);
    } else if (lang_envelope_step(e) == lang_channel_record) {
        if (sessions_held_on(core)) {
            sessions_held_keep(core, there_client, STR("o"));
        } else {
            held_types(core, there_client, STR("o"), nullptr);
        }
    } else if (lang_envelope_step(e) == lang_channel_closed) {
        lang_outlet_free(there_outlet);
    }
    lang_envelope_free(e);
}

// A new build that can't take over gives back what was typed in its window: what was typed at the old one before that may
// still wait at the door, and comes first.
TEST(a_refusing_builds_text_comes_after_what_was_typed_before) {
    buf_init(&held_given, alloc_heap());
    struct sessions_core *was = native_world(), *is = native_world();
    was->registry->held_input = is->registry->held_input = held_types;
    sessions_registry_channel(was->registry,
                              (struct sessions_registry_channel){.kind = lang_channel_window, .envelope = there_envelope});
    there_client = held_opens(was, false);
    const uint32_t there = held_opens(is, false);
    struct lang_world *w = nullptr;
    struct lang_channel *ch = nullptr;
    struct lang_world_error werr;
    CHECK(lang_world_in_process(was->a, sessions_door(was), &(struct lang_app_caller){}, &w, &werr) == status_ok);
    CHECK(lang_world_channel(w, lang_channel_window, &ch, &werr) == status_ok);
    sessions_door_run(was);

    sessions_held_begin(was);
    sessions_held_begin(is);
    // The loop is in the hand-over: this waits at the door.
    struct lang_focus any = {.focused = true};
    struct lang_from_window m = {};
    lang_from_window_set_focus(&m, &any);
    CHECK(lang_channel_send(ch, &m));
    // Then the new window has the keys, and its build refuses.
    sessions_held_keep(is, there, STR("n"));
    struct buf last;
    buf_init(&last, was->a);
    sessions_held_last(is, &last);
    sessions_held_end_after(was, buf_str(&last));
    sessions_door_run(was);
    CHECK_STR_EQ(buf_str(&held_given), STR("o n "));

    buf_drop(&last);
    lang_channel_free(ch);
    sessions_door_run(was);
    lang_world_free(w);
    sessions_core_drop(was);
    sessions_core_drop(is);
    buf_drop(&held_given);
}

#ifdef _WIN32
// The connection tests run where the move hands a connection on as a copy in the new build's
// process (Windows). On Unix the new build inherits the very descriptor, which one process can't
// stage without the old client's closing it under the new.

#endif
