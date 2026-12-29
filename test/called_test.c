// A tab that asked to be looked at says so in its brackets when he lands on it, until his first key or click in it, or
// until he leaves it: for another tab, another session or another program.
#include <test_harness.h>

#include "command_world.h"
#include "sessions/client.h"
#include "sessions/format.h"
#include "sessions/objects.h"
#include "sessions/server.h"
#include "sessions/tty.h"

#include "platform/core.h"

#define ORANGE "#[fg=#ffb454]"

// He is in session main (1: mail and builds, builds in front); session system (2) has notes and alerts, alerts in front.
struct called {
    struct sessions_core *core;
    uint32_t client;
    uint32_t main;
    uint32_t system;
};

static struct called called_world(void) {
    struct called w = {.core = world_core()};
    w.main = world_session(w.core, 1, "main", 0);
    world_tab(w.core, w.main, 1, 1, "mail", 1, 1);
    world_tab(w.core, w.main, 2, 2, "builds", 2, 1);
    w.system = world_session(w.core, 2, "system", 0);
    world_tab(w.core, w.system, 1, 3, "notes", 3, 1);
    world_tab(w.core, w.system, 2, 4, "alerts", 4, 1);
    w.client = sessions_client_create(w.core, nullptr);
    struct sessions_client *c = sessions_core_client(w.core, w.client);
    c->tty->sx = 80;
    c->tty->sy = 24;
    sessions_client_set_session(w.core, w.client, &w.main);
    return w;
}

static void rings(struct called *w, uint32_t session, uint32_t idx) {
    sessions_session_winlink(sessions_core_session(w->core, session), idx)->flags |= SESSIONS_WINLINK_BELL;
}

static bool called(struct called *w, uint32_t session, uint32_t idx) {
    const struct sessions_winlink *wl = sessions_session_winlink(sessions_core_session(w->core, session), idx);
    EXPECT((wl->flags & SESSIONS_WINLINK_BELL) == 0);
    return (wl->flags & SESSIONS_WINLINK_CALLED) != 0;
}

static void lands_on_alerts(struct called *w) {
    sessions_client_set_session(w->core, w->client, &w->main);
    rings(w, w->system, 2);
    sessions_client_set_session(w->core, w->client, &w->system);
    CHECK(called(w, w->system, 2));
}

static void front_says(struct called *w, const char *want) {
    const uint32_t tab = 4;
    struct buf out;
    buf_init(&out, w->core->a);
    sessions_format_expand_context(w->core, &w->client, &w->system, &tab, nullptr,
                                   STR("#{E:tab-status-current-format}"), &out);
    CHECK_STR_EQ(buf_str(&out), str_from(want));
    buf_drop(&out);
}

TEST(a_tab_that_called_him_says_so_until_he_answers_or_leaves) {
    struct called w = called_world();
    struct sessions_core *core = w.core;

    // Landing on it by its session: orange brackets around a grey name, and grey ones after a key.
    lands_on_alerts(&w);
    front_says(&w, ORANGE "[#[default]alerts" ORANGE "]#[none]");
    sessions_client_fire_key(core, w.client, 'x', STR("x"));
    EXPECT(!called(&w, w.system, 2));
    front_says(&w, "[alerts]#[none]");

    // Landing on a quiet tab says nothing.
    sessions_client_set_session(core, w.client, &w.main);
    EXPECT(!called(&w, w.main, 2));

    // A paste answers it as a key does.
    lands_on_alerts(&w);
    sessions_client_paste_at(core, w.client, 4, STR("pasted"));
    EXPECT(!called(&w, w.system, 2));

    // Leaving it: for another tab of its session, another session, another program.
    lands_on_alerts(&w);
    uint32_t notes = 1;
    CHECK(sessions_session_set_current(core, w.system, &notes) == 0);
    EXPECT(!called(&w, w.system, 2));
    uint32_t alerts = 2;
    rings(&w, w.system, 2);
    CHECK(sessions_session_set_current(core, w.system, &alerts) == 0);
    EXPECT(called(&w, w.system, 2));
    sessions_client_set_session(core, w.client, &w.main);
    EXPECT(!called(&w, w.system, 2));
    lands_on_alerts(&w);
    sessions_client_focus(core, w.client, false);
    EXPECT(!called(&w, w.system, 2));
    sessions_core_drop(core);
}

TEST(a_click_in_the_tab_answers_it_and_the_mouse_moving_does_not) {
    struct called w = called_world();
    struct sessions_client_window_mouse m = {.col = 5, .row = 10};
    lands_on_alerts(&w);
    struct sessions_client *c = sessions_core_client(w.core, w.client);
    c->focused_time = 0;
    c->tty->osx = 80; // its view of the tab, whole
    c->tty->osy = 24;

    m.action = SESSIONS_CLIENT_MOUSE_MOTION;
    m.button = SESSIONS_CLIENT_MOUSE_NONE;
    sessions_client_window_mouse(w.core, w.client, &m);
    m.action = SESSIONS_CLIENT_MOUSE_RELEASE; // of the click on the bar that brought him
    m.button = SESSIONS_CLIENT_MOUSE_LEFT;
    sessions_client_window_mouse(w.core, w.client, &m);
    m.action = SESSIONS_CLIENT_MOUSE_PRESS;
    m.button = SESSIONS_CLIENT_MOUSE_WHEEL_DOWN;
    sessions_client_window_mouse(w.core, w.client, &m);
    EXPECT(called(&w, w.system, 2));

    m.button = SESSIONS_CLIENT_MOUSE_LEFT;
    sessions_core_client(w.core, w.client)->focused_time = platform_timer_ms(); // the click that brought ix forward
    sessions_client_window_mouse(w.core, w.client, &m);
    EXPECT(called(&w, w.system, 2));
    sessions_core_client(w.core, w.client)->focused_time = 0;
    sessions_client_window_mouse(w.core, w.client, &m);
    EXPECT(!called(&w, w.system, 2));
    sessions_core_drop(w.core);
}

static void claude_is_done(struct called *w) {
    sessions_options_set_string(w->core, (struct sessions_place){.kind = SESSIONS_PLACE_TAB, .id = 4}, STR("@claude"),
                                false, STR("attention"));
    sessions_options_push_changes(w->core, STR("@claude"));
}

TEST(a_claude_tab_that_wants_attention_calls_him_too) {
    struct called w = called_world();
    claude_is_done(&w);
    sessions_client_set_session(w.core, w.client, &w.system);
    EXPECT(called(&w, w.system, 2));
    front_says(&w, ORANGE "[#[default]alerts" ORANGE "]#[none]");

    // Done while he looks at it: nothing called him.
    sessions_client_fire_key(w.core, w.client, 'x', STR("x"));
    claude_is_done(&w);
    EXPECT(!called(&w, w.system, 2));
    front_says(&w, "[alerts]#[none]");

    // Done while he is in another program, this tab in front: it called him back.
    sessions_client_focus(w.core, w.client, false);
    claude_is_done(&w);
    EXPECT(!called(&w, w.system, 2));
    sessions_client_focus(w.core, w.client, true);
    EXPECT(called(&w, w.system, 2));
    sessions_core_drop(w.core);
}
