// The built-ins sessions carries for the world, tested beside their code (ORD-930; regress/'s scripts
// of them, ported with entry's Rust's removal, ORD-915): keep-alive-tab (win32-keep-alive.sh), a
// window's attention seen by the person (claude-attention.sh) and pane-hidden-text drawn as blanks
// (win32-hidden-text.sh). Each runs on a core of the test's own; a window's program is the world's
// shell, an app the test's starter starts, so no process runs.
#include <test_harness.h>

#include "command_world.h"
#include "sessions/client.h"
#include "sessions/commands.h"
#include "sessions/format.h"
#include "sessions/objects.h"
#include "sessions/options.h"
#include "sessions/registry.h"
#include "sessions/server.h"
#include "sessions/session.h"
#include "sessions/spawn.h"
#include "sessions/pane.h"
#include "sessions/tab.h"
#include "sessions/tty.h"
#include "vt/grid.h"
#include "vt/screen.h"
#include "vt/utf8.h"

#include <stdio.h>

#include "platform.h"

// --- The test's starter ------------------------------------------------------------------------

// Starts any app, counting its starts; nothing runs.
static enum sessions_app_start builtins_start_in(struct sessions_core *core, void *ctx,
                                                 const struct sessions_app_starting *how, uint64_t *instance,
                                                 struct error *err) {
    (void)core;
    (void)how;
    (void)err;
    uint64_t *starts = ctx;
    *instance = ++*starts;
    return sessions_app_started;
}

// A core with every option's default whose panes' programs the test's starter starts.
static struct sessions_core *builtins_core(uint64_t *starts) {
    struct sessions_core *core = world_core();
    *starts = 0;
    core->registry->app_starter = (struct sessions_app_starter){.start_in = builtins_start_in, .ctx = starts};
    return core;
}

// A tab named name in session s, its program the world's shell; its id.
static uint32_t builtins_tab(struct sessions_core *core, uint32_t s, const char *name) {
    str n = str_from(name);
    struct sessions_spawn_context sc = sessions_spawn_context(s);
    sc.name = &n;
    sc.idx = -1;
    uint32_t idx = 0;
    struct error err = {0};
    if (sessions_spawn_window(core, &sc, &idx, &err) != status_ok) {
        fault("spawn %s: %.*s", name, (int)error_text(&err).len, error_text(&err).ptr);
    }
    const struct sessions_winlink *wl = sessions_session_winlink(sessions_core_session(core, s), idx);
    return wl->tab;
}

// Session s's tabs' names in index order, separated by spaces; "(gone)" when s is.
static void builtins_tabs_of(struct sessions_core *core, uint32_t s, struct buf *out) {
    buf_clear(out);
    const struct sessions_session *ss = sessions_core_session(core, s);
    if (ss == nullptr) {
        buf_put(out, STR("(gone)"));
        return;
    }
    for (size_t i = 0; i < vt_map_count(&ss->tabs); i++) {
        const struct sessions_winlink *wl = vt_map_at(&ss->tabs, i);
        if (i != 0) {
            buf_put(out, STR(" "));
        }
        buf_put(out, buf_str(&sessions_core_tab(core, wl->tab)->name));
    }
}

static bool builtins_tabs_are(struct sessions_core *core, uint32_t s, const char *want) {
    struct buf got;
    buf_init(&got, alloc_heap());
    builtins_tabs_of(core, s, &got);
    bool same = str_eq(buf_str(&got), str_from(want));
    if (!same) {
        (void)fprintf(stderr, "tabs \"%.*s\", not \"%s\"\n", (int)got.len, got.ptr, want);
    }
    buf_drop(&got);
    return same;
}

// The only pane of session s's only tab.
static uint32_t builtins_only_pane(struct sessions_core *core, uint32_t s) {
    const struct sessions_session *ss = sessions_core_session(core, s);
    const struct sessions_winlink *wl = vt_map_at(&ss->tabs, 0);
    return sessions_core_tab(core, wl->tab)->panes.items[0];
}

static void builtins_keep_alive(struct sessions_core *core, uint32_t s, const char *name) {
    sessions_options_set_string(core, (struct sessions_place){SESSIONS_PLACE_SESSION, s}, STR("keep-alive-tab"),
                                false, str_from(name));
}

// --- keep-alive-tab (win32-keep-alive.sh) ------------------------------------------------------

// A session with keep-alive-tab that loses its last tab, killed, its program ended or moved to
// another session, opens the tab named in its place, named so for good; a replacement whose
// program ends within a second of opening isn't replaced again, so one that can't start doesn't
// start forever.
TEST(keep_alive_tab_opens_in_a_session_that_loses_its_last_tab) {
    uint64_t starts;
    struct sessions_core *core = builtins_core(&starts);
    uint32_t other = world_session(core, 1, "other", 1);
    (void)builtins_tab(core, other, "o");
    uint32_t p = world_session(core, 2, "p", 2);
    uint32_t first = builtins_tab(core, p, "first");
    builtins_keep_alive(core, p, "autolaunched");

    // Its last tab killed.
    uint64_t before = starts;
    sessions_server_kill_window(core, first, true);
    CHECK(builtins_tabs_are(core, p, "autolaunched"));
    CHECK(starts == before + 1);
    const struct sessions_winlink *wl = vt_map_at(&sessions_core_session(core, p)->tabs, 0);
    CHECK((sessions_core_tab(core, wl->tab)->flags & SESSIONS_TAB_KEEPALIVE) != 0);
    CHECK(sessions_opts_tab_number(core, wl->tab, STR("automatic-rename")) == 0);

    // Its last tab's program ends, a second after the tab opened (the shell exiting).
    sessions_core_tab(core, wl->tab)->created -= 2000000000;
    sessions_server_destroy_pane(core, builtins_only_pane(core, p), true);
    CHECK(builtins_tabs_are(core, p, "autolaunched"));
    CHECK(starts == before + 2);

    // Its last tab moved to another session at once: only a program ending is held to the second.
    wl = vt_map_at(&sessions_core_session(core, p)->tabs, 0);
    uint32_t idx = wl->idx;
    struct error err = {0};
    CHECK(sessions_server_link_window(core, p, idx, other, -1, false, false, &err) == status_ok);
    sessions_server_unlink_window(core, p, idx);
    CHECK(builtins_tabs_are(core, p, "autolaunched"));
    CHECK(builtins_tabs_are(core, other, "o autolaunched"));

    // A replacement whose program ends at once isn't replaced: the session ends.
    before = starts;
    sessions_server_destroy_pane(core, builtins_only_pane(core, p), true);
    CHECK(builtins_tabs_are(core, p, "(gone)"));
    CHECK(starts == before);
    CHECK(builtins_tabs_are(core, other, "o autolaunched"));
    sessions_core_drop(core);
}

// Killing a session with keep-alive-tab still ends it, and one without ends with its last tab.
TEST(keep_alive_tab_leaves_a_killed_session_and_one_without_it_alone) {
    uint64_t starts;
    struct sessions_core *core = builtins_core(&starts);
    uint32_t other = world_session(core, 1, "other", 1);
    (void)builtins_tab(core, other, "o");
    uint32_t p = world_session(core, 2, "p", 2);
    (void)builtins_tab(core, p, "first");
    builtins_keep_alive(core, p, "autolaunched");
    uint64_t before = starts;
    sessions_session_destroy(core, p, true, "keep_alive_test");
    CHECK(builtins_tabs_are(core, p, "(gone)"));
    CHECK(starts == before);

    uint32_t q = world_session(core, 3, "q", 3);
    uint32_t only = builtins_tab(core, q, "only");
    sessions_server_kill_window(core, only, true);
    CHECK(builtins_tabs_are(core, q, "(gone)"));
    CHECK(starts == before + 1);
    CHECK(builtins_tabs_are(core, other, "o"));
    sessions_core_drop(core);
}

// --- A window's attention (claude-attention.sh) ------------------------------------------------

// Sets tab t's @claude, as set-status and the option's setters do, the change pushed.
static void builtins_claude(struct sessions_core *core, uint32_t t, const char *state) {
    sessions_options_set_string(core, (struct sessions_place){SESSIONS_PLACE_TAB, t}, STR("@claude"), false,
                                str_from(state));
    sessions_options_push_changes(core, STR("@claude"));
}

// Tab t's own @claude, "" when unset.
static str builtins_state(struct sessions_core *core, uint32_t t) {
    const struct sessions_tab *tab = sessions_core_tab(core, t);
    if (sessions_options_get_only(&tab->options, STR("@claude")) == nullptr) {
        return STR("");
    }
    return sessions_options_get_string(core, (struct sessions_place){SESSIONS_PLACE_TAB, t}, STR("@claude"));
}

// Session s's tab at idx.
static uint32_t builtins_tab_at(struct sessions_core *core, uint32_t s, uint32_t idx) {
    return sessions_session_winlink(sessions_core_session(core, s), idx)->tab;
}

// fmt expanded for session s's tab at idx, into out.
static str builtins_expand(struct buf *out, const struct sessions_core *core, uint32_t s, uint32_t idx,
                           const char *fmt) {
    struct sessions_format_tree ft;
    sessions_format_tree_init(&ft, core, nullptr, nullptr, SESSIONS_FORMAT_TAG_NONE, 0);
    struct sessions_winlink_ref wl = {.session = s, .idx = idx};
    sessions_format_defaults(&ft, nullptr, &s, &wl, nullptr);
    buf_clear(out);
    sessions_format_tree_expand(&ft, str_from(fmt), out);
    sessions_format_tree_drop(&ft);
    return buf_str(out);
}

static bool builtins_has(str s, const char *part) {
    str p = str_from(part);
    bool found = str_find(s, p) != s.len;
    if (!found) {
        (void)fprintf(stderr, "\"%.*s\" has no \"%s\"\n", (int)s.len, s.ptr, part);
    }
    return found;
}

// With no config, a window's tab is coloured by its Claude state, attention amber and working blue,
// and so is its session in the sessions row.
TEST(the_tabs_and_sessions_are_coloured_by_the_claude_state) {
    uint64_t starts;
    struct sessions_core *core = builtins_core(&starts);
    uint32_t a = world_session(core, 1, "a", 1);
    uint32_t a1 = builtins_tab(core, a, "a1");
    uint32_t a2 = builtins_tab(core, a, "a2");
    uint32_t b = world_session(core, 2, "b", 2);
    (void)builtins_tab(core, b, "b1");
    builtins_claude(core, a2, "attention");
    builtins_claude(core, a1, "working");
    struct buf out;
    buf_init(&out, alloc_heap());
    const struct sessions_session *as = sessions_core_session(core, a);
    uint32_t i1 = ((const struct sessions_winlink *)vt_map_at(&as->tabs, 0))->idx;
    uint32_t i2 = ((const struct sessions_winlink *)vt_map_at(&as->tabs, 1))->idx;
    CHECK(builtins_has(builtins_expand(&out, core, a, i2, "#{T:tab-status-format}"), "fg=#ffb454"));
    CHECK(builtins_has(builtins_expand(&out, core, a, i1, "#{T:tab-status-format}"), "fg=#39bae6"));
    const struct sessions_session *bs = sessions_core_session(core, b);
    uint32_t ib = ((const struct sessions_winlink *)vt_map_at(&bs->tabs, 0))->idx;
    CHECK(builtins_has(builtins_expand(&out, core, b, ib, "#{T:status-sessions-format}"), "fg=#ffb454"));
    buf_drop(&out);
    sessions_core_drop(core);
}

// Attention is the person's move: a client looking at the window (its session's current, with
// focus) clears it, as it comes to look or as it is set there, while waiting stays and nothing is
// cleared with no client; play-sound -t is quiet only for the window being looked at.
TEST(attention_goes_once_a_client_looks_at_its_window) {
    uint64_t starts;
    struct sessions_core *core = builtins_core(&starts);
    uint32_t a = world_session(core, 1, "a", 1);
    uint32_t a1 = builtins_tab(core, a, "a1");
    uint32_t a2 = builtins_tab(core, a, "a2");
    uint32_t a3 = builtins_tab(core, a, "a3");
    const struct sessions_session *as = sessions_core_session(core, a);
    uint32_t i1 = ((const struct sessions_winlink *)vt_map_at(&as->tabs, 0))->idx;
    uint32_t i2 = ((const struct sessions_winlink *)vt_map_at(&as->tabs, 1))->idx;
    uint32_t i3 = ((const struct sessions_winlink *)vt_map_at(&as->tabs, 2))->idx;
    CHECK(builtins_tab_at(core, a, i2) == a2);
    builtins_claude(core, a2, "attention");
    builtins_claude(core, a3, "waiting");

    // No client looks at a, so selecting its windows clears nothing.
    (void)sessions_session_select(core, a, i2);
    (void)sessions_session_select(core, a, i1);
    CHECK_STR_EQ(builtins_state(core, a2), STR("attention"));
    CHECK(!sessions_session_tab_seen(core, a1));

    // A client on a looks at its current window, a1: a2 keeps its attention until it is looked at.
    uint32_t c = sessions_client_create(core, nullptr);
    struct sessions_client *cl = sessions_core_client(core, c);
    cl->has_session = true;
    cl->session = a;
    sessions_needs_window_status_seen(core);
    CHECK_STR_EQ(builtins_state(core, a2), STR("attention"));
    CHECK(sessions_session_tab_seen(core, a1) && !sessions_session_tab_seen(core, a2));
    (void)sessions_session_select(core, a, i2);
    CHECK_STR_EQ(builtins_state(core, a2), STR(""));
    (void)sessions_session_select(core, a, i3);
    CHECK_STR_EQ(builtins_state(core, a3), STR("waiting"));

    // Set on the window being looked at, attention is seen at once; on another it stays.
    builtins_claude(core, a3, "attention");
    CHECK_STR_EQ(builtins_state(core, a3), STR(""));
    builtins_claude(core, a1, "attention");
    CHECK_STR_EQ(builtins_state(core, a1), STR("attention"));

    // A client without focus looks at nothing.
    cl = sessions_core_client(core, c);
    cl->flags &= ~SESSIONS_CLIENT_FOCUSED;
    CHECK(!sessions_session_tab_seen(core, a3));
    builtins_claude(core, a3, "attention");
    CHECK_STR_EQ(builtins_state(core, a3), STR("attention"));
    sessions_core_drop(core);
}

// --- pane-hidden-text drawn as blanks (win32-hidden-text.sh) -----------------------------------

// Writes text on row y of pane's screen from column 0.
static void builtins_row(struct sessions_core *core, uint32_t pane, uint32_t y, const char *text) {
    struct sessions_pane *p = sessions_core_pane(core, pane);
    struct vt_grid_cell gc = vt_grid_default_cell;
    for (uint32_t x = 0; text[x] != '\0'; x++) {
        gc.data = vt_utf8_one((uint8_t)text[x]);
        vt_grid_set_cell(&p->base.grid, x, y, &gc);
    }
}

// What client is sent for row y of pane, drawn at the top of its terminal, into out.
static str builtins_drawn(struct sessions_core *core, uint32_t client, uint32_t pane, uint32_t y, struct buf *out) {
    struct sessions_tty *t = sessions_core_client(core, client)->tty;
    buf_clear(&t->output);
    struct sessions_ttyw w;
    if (!sessions_ttyw_get(core, client, &w)) {
        fault("no terminal");
    }
    sessions_ttyw_draw_line(&w, (struct sessions_tty_src){.pane = pane}, 0, y, 80, 0, y, &vt_grid_default_cell,
                            nullptr);
    buf_clear(out);
    buf_put(out, buf_str(&t->output));
    buf_clear(&t->output);
    return buf_str(out);
}

static bool builtins_lacks(str s, const char *part) {
    bool found = str_find(s, str_from(part)) != s.len;
    if (found) {
        (void)fprintf(stderr, "\"%.*s\" has \"%s\"\n", (int)s.len, s.ptr, part);
    }
    return !found;
}

// pane-hidden-text draws as blanks the first of its texts a row starts with, after any spaces, and
// nothing else: not the same text later in a row, nor the row's other text; the pane keeps the text
// (capture-pane reads it), a row that stops starting with it shows it, and unsetting the option
// shows it everywhere.
TEST(pane_hidden_text_is_drawn_as_blanks_where_a_row_starts_with_it) {
    struct sessions_core *core = world_core();
    uint32_t s = world_session(core, 0, "s", 0);
    world_tab(core, s, 0, 0, "w", 0, 1);
    uint32_t c = sessions_client_create(core, nullptr);
    struct sessions_client *cl = sessions_core_client(core, c);
    cl->has_session = true;
    cl->session = s;
    cl->tty->sx = 80;
    cl->tty->sy = 24;
    sessions_core_session(core, s)->attached++;
    buf_put(&cl->term_name, STR("ix-256color"));
    struct error err = {0};
    CHECK(sessions_tty_open(core, c, &err) == status_ok);
    vt_screen_resize(&sessions_core_pane(core, 0)->base, 80, 24, false);
    builtins_row(core, 0, 0, "  mode on . secret rest");
    builtins_row(core, 0, 1, "x mode on later");
    builtins_row(core, 0, 2, "mode on two");

    struct sessions_place g = {SESSIONS_PLACE_GLOBAL_TAB, 0};
    str first = STR("mode on . ");
    str second = STR("mode on");
    CHECK(sessions_options_array_set(core, g, STR("pane-hidden-text"), 0, &first, false, &err) == status_ok);
    CHECK(sessions_options_array_set(core, g, STR("pane-hidden-text"), 1, &second, false, &err) == status_ok);
    sessions_options_push_changes(core, STR("pane-hidden-text"));
    CHECK((sessions_core_pane(core, 0)->flags & SESSIONS_PANE_REDRAW) != 0);

    struct buf out;
    buf_init(&out, alloc_heap());
    // The first text that matches is the one hidden; the row's other text shows.
    str row0 = builtins_drawn(core, c, 0, 0, &out);
    CHECK(builtins_lacks(row0, "mode") && builtins_has(row0, "secret rest"));
    // The same text later in a row is not hidden.
    CHECK(builtins_has(builtins_drawn(core, c, 0, 1, &out), "x mode on later"));
    str row2 = builtins_drawn(core, c, 0, 2, &out);
    CHECK(builtins_lacks(row2, "mode on") && builtins_has(row2, "two"));
    // The pane keeps the text.
    struct vt_grid_cell kept;
    vt_grid_get_cell(&sessions_core_pane(core, 0)->base.grid, 2, 0, &kept);
    CHECK(kept.data.size == 1 && kept.data.data[0] == 'm');

    // One cell changes, and the row no longer starts with the text: every cell shows.
    builtins_row(core, 0, 0, "  model");
    CHECK(builtins_has(builtins_drawn(core, c, 0, 0, &out), "modelon . secret rest"));
    // It matches again: hidden again.
    builtins_row(core, 0, 0, "  mode ");
    CHECK(builtins_lacks(builtins_drawn(core, c, 0, 0, &out), "mode"));

    // Unset, the text shows.
    CHECK(sessions_options_remove_or_default(core, g, STR("pane-hidden-text"), nullptr, &err) == status_ok);
    sessions_options_push_changes(core, STR("pane-hidden-text"));
    CHECK(builtins_has(builtins_drawn(core, c, 0, 0, &out), "mode on . secret rest"));
    buf_drop(&out);
    sessions_core_drop(core);
}
