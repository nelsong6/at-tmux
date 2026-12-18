// tab: new, kill, unlink, select, next, previous, last, move, link, swap, rename, rotate, resize,
// respawn, reopen, copy-name (and session copy-name), toggle-single, list; pane list.
//
// Stated differences from the C (nothing reads them):
// - `tab new -S -n name` and `tab rename` take the name as given; the C expanded formats in it.
// - `tab reopen` runs the typed actions the session set gives back, where the C parsed command
//   text it built.
// - `tab new -W` switches the client without updating the session's environment from the
//   client's: the world keeps no client environment.
// - `tab find` is not ported (it opened the dropped choose-tree screen).
//
// From tmux's cmd-new-window.c, cmd-kill-window.c, cmd-select-window.c, cmd-swap-window.c,
// cmd-rename-window.c and cmd-list-windows.c:
// Copyright (c) 2007 Nicholas Marriott <nicholas.marriott@gmail.com>
// From tmux's cmd-move-window.c and cmd-respawn-window.c:
// Copyright (c) 2008 Nicholas Marriott <nicholas.marriott@gmail.com>
// From tmux's cmd-rotate-window.c and cmd-list-panes.c:
// Copyright (c) 2009 Nicholas Marriott <nicholas.marriott@gmail.com>
// From tmux's cmd-resize-window.c:
// Copyright (c) 2018 Nicholas Marriott <nicholas.marriott@gmail.com>
// From tmux's cmd-copy-name.c and cmd-toggle-status-bars.c:
// Copyright (c) 2026 Nelson Grip
// ISC licence: see COPYING.
#include "sessions/commands.h"

#include <stdarg.h>
#include <stdio.h>

#include "sessions/answer.h"
#include "sessions/client.h"
#include "sessions/core.h"
#include "sessions/environment.h"
#include "sessions/format.h"
#include "vt/grid.h"
#include "sessions/key_bindings.h"
#include "sessions/layout.h"
#include "sessions/objects.h"
#include "sessions/options.h"
#include "sessions/pane.h"
#include "sessions/paste.h"
#include "sessions/resize.h"
#include "sessions/restore.h"
#include "sessions/server.h"
#include "sessions/session.h"
#include "sessions/sort.h"
#include "sessions/spawn.h"
#include "sessions/tab.h"
#include "sessions/tty.h"

#define TAB_CMD_NEW_TEMPLATE "#{session_name}:#{tab_index}.#{pane_index}"

static struct sessions_place tab_cmd_place(enum sessions_place_kind kind, uint32_t id) {
    return (struct sessions_place){.kind = kind, .id = id};
}

// --- tab new -W's waits ----------------------------------------------------------------------------

// Has the pane drawn anything? Its visible screen has a cell that isn't a space. A new console's
// own setup (clearing the screen, a title, moving the cursor) leaves it blank.
static bool tab_cmd_drawn(const struct sessions_core *core, uint32_t pane) {
    const struct sessions_pane *wp = sessions_core_pane(core, pane);
    if (wp == nullptr) {
        return false;
    }
    const struct vt_grid *gd = &wp->base.grid;
    for (uint32_t y = gd->hsize; y < gd->hsize + gd->sy; y++) {
        const struct vt_grid_line *gl = vt_grid_peek_line(gd, y);
        if (gl == nullptr) {
            continue;
        }
        for (uint32_t x = 0; x < gl->cellused; x++) {
            struct vt_grid_cell gc;
            vt_grid_get_cell(gd, x, y, &gc);
            if ((gc.flags & VT_GRID_FLAG_PADDING) != 0) {
                continue;
            }
            if (gc.data.size != 1 || gc.data.data[0] != ' ') {
                return true;
            }
        }
    }
    return false;
}

// new_window_switch: the client onto the session, the winlink its current tab.
static void tab_cmd_switch(struct sessions_core *core, uint32_t c, uint32_t s, uint32_t idx) {
    (void)sessions_session_set_current(core, s, &idx);
    sessions_client_set_session(core, c, &s);
}

// new_window_draw_free: the wait gone, its client unreferenced; the wait it was.
static struct sessions_new_tab_draw tab_cmd_draw_free(struct sessions_core *core, size_t at) {
    struct sessions_commands_state *st = core->commands;
    struct sessions_new_tab_draw nwd = st->draws[at];
    for (size_t i = at + 1; i < st->ndraws; i++) {
        st->draws[i - 1] = st->draws[i];
    }
    st->ndraws--;
    sessions_client_unref(core, nwd.client);
    return nwd;
}

static bool tab_cmd_draw_index(const struct sessions_core *core, uint32_t pane, size_t *at) {
    const struct sessions_commands_state *st = core->commands;
    for (size_t i = 0; i < st->ndraws; i++) {
        if (st->draws[i].pane == pane) {
            *at = i;
            return true;
        }
    }
    return false;
}

bool sessions_new_tab_draw_waiting(const struct sessions_core *core, uint32_t pane) {
    size_t at;
    return tab_cmd_draw_index(core, pane, &at);
}

// The error of a waiting item, by number.
[[gnu::format(printf, 3, 4)]] static void tab_cmd_item_errorf(struct sessions_core *core, uint64_t id,
                                                              const char *format, ...) {
    struct sessions_item *item = sessions_queue_find(core, id);
    if (item == nullptr) {
        return;
    }
    struct buf text;
    buf_init(&text, core->a);
    va_list args;
    va_start(args, format);
    buf_vformat(&text, format, args);
    va_end(args);
    sessions_item_error(item, buf_str(&text));
    buf_drop(&text);
}

static str tab_cmd_client_name(const struct sessions_core *core, uint32_t c) {
    const struct sessions_client *cl = sessions_core_client(core, c);
    return cl == nullptr ? STR("") : buf_str(&cl->name);
}

void sessions_new_tab_draw_check(struct sessions_core *core, uint32_t pane) {
    size_t at;
    if (!tab_cmd_draw_index(core, pane, &at) || !tab_cmd_drawn(core, pane)) {
        return;
    }
    struct sessions_new_tab_draw nwd = core->commands->draws[at];
    const struct sessions_pane *wp = sessions_core_pane(core, pane);
    const struct sessions_session *s = sessions_core_session(core, nwd.session);
    uint32_t idx;
    bool has_wl = wp != nullptr && s != nullptr && sessions_winlink_find_by_tab(s, wp->tab, &idx);
    const struct sessions_client *c = sessions_core_client(core, nwd.client);
    bool dead = c == nullptr || sessions_client_has(c, SESSIONS_CLIENT_DEAD);
    if (!has_wl) {
        tab_cmd_item_errorf(core, nwd.item, "window @%u left its session", wp == nullptr ? 0 : wp->tab);
    } else if (dead) {
        str name = tab_cmd_client_name(core, nwd.client);
        tab_cmd_item_errorf(core, nwd.item, "client %.*s has gone", (int)name.len, name.ptr);
    } else {
        tab_cmd_switch(core, nwd.client, nwd.session, idx);
    }
    sessions_log_debug("new_window_draw_check: %%%u drew", pane);
    (void)tab_cmd_draw_free(core, at);
    sessions_queue_continue(core, nwd.item);
}

void sessions_new_tab_draw_end(struct sessions_core *core, uint32_t pane, const char *why) {
    size_t at;
    if (!tab_cmd_draw_index(core, pane, &at)) {
        return;
    }
    struct sessions_new_tab_draw nwd = tab_cmd_draw_free(core, at);
    sessions_log_debug("new_window_draw_end: %%%u %s", pane, why);
    tab_cmd_item_errorf(core, nwd.item, "pane %%%u %s", pane, why);
    sessions_queue_continue(core, nwd.item);
}

void sessions_new_tab_draw_client_lost(struct sessions_core *core, uint32_t client) {
    size_t at = 0;
    while (at < core->commands->ndraws) {
        struct sessions_new_tab_draw nwd = core->commands->draws[at];
        if (nwd.has_item_client && nwd.item_client == client) {
            sessions_log_debug("new_window_draw_client_lost: %%%u given up", nwd.pane);
            (void)tab_cmd_draw_free(core, at);
            sessions_queue_continue(core, nwd.item);
        } else if (nwd.client == client) {
            str name = tab_cmd_client_name(core, client);
            tab_cmd_item_errorf(core, nwd.item, "client %.*s has gone", (int)name.len, name.ptr);
            (void)tab_cmd_draw_free(core, at);
            sessions_queue_continue(core, nwd.item);
        } else {
            at++;
        }
    }
}

// cmd_new_window_wait: the client waits for the pane to draw, then switches to it. item is the command
// that waits with it, or nullptr for a call, which waits for nothing (item 0 is none: queue ids start at 1).
static void tab_cmd_wait(struct sessions_core *core, const struct sessions_item *item, uint32_t pane, uint32_t wc,
                         uint32_t s) {
    struct sessions_client *c = sessions_core_client(core, wc);
    if (c != nullptr) {
        c->references++;
    }
    struct sessions_commands_state *st = core->commands;
    if (st->ndraws == st->draws_cap) {
        size_t cap = st->draws_cap == 0 ? 4 : st->draws_cap * 2;
        st->draws = st->draws == nullptr ? ALLOC(st->a, struct sessions_new_tab_draw, cap)
                                         : ALLOC_RESIZE(st->a, st->draws, st->draws_cap, cap);
        st->draws_cap = cap;
    }
    st->draws[st->ndraws++] = (struct sessions_new_tab_draw){.item = item != nullptr ? item->id : 0,
                                                             .has_item_client = item != nullptr && item->has_client,
                                                             .item_client = item != nullptr ? item->client : 0,
                                                             .pane = pane,
                                                             .client = wc,
                                                             .session = s};
}

// --- tab new -----------------------------------------------------------------------------------------

// cmd_new_window_options: each -o checked as a tab option (or a user option), and set on the tab
// when given (tab nullptr: checked only); the first that isn't, with why.
STATUS static enum status tab_cmd_options(struct sessions_core *core, const struct sessions_command_program *prog,
                                          const uint32_t *tab, struct error *err) {
    for (size_t i = 0; i < prog->noptions; i++) {
        str name = prog->options[i].name;
        str value = prog->options[i].value;
        if (name.len != 0 && name.ptr[0] == '@') {
            if (tab != nullptr) {
                sessions_options_set_string(core, tab_cmd_place(SESSIONS_PLACE_TAB, *tab), name, false, value);
            }
            continue;
        }
        const struct sessions_option_entry *entry = sessions_options_table_find(core, name);
        if (entry == nullptr || (entry->scope & SESSIONS_SCOPE_TAB) == 0) {
            error_set(err, "not a window option: %.*s", (int)name.len, name.ptr);
            return status_failed;
        }
        enum status ok = tab != nullptr
                             ? sessions_options_from_string(core, tab_cmd_place(SESSIONS_PLACE_TAB, *tab), entry,
                                                            str_from(entry->name), &value, false, err)
                             : sessions_options_value_check(core->a, entry, value, err);
        if (ok != status_ok) {
            return status_failed;
        }
    }
    return status_ok;
}

// cmd_new_window_clear_panes: an -o option given to a tab -M found reaches its panes; a pane's
// own value would win over it, so it goes.
static void tab_cmd_clear_pane_options(struct sessions_core *core, const struct sessions_command_program *prog,
                                       uint32_t t) {
    for (size_t i = 0; i < prog->noptions; i++) {
        str name = prog->options[i].name;
        const struct sessions_tab *w = sessions_core_tab(core, t);
        for (size_t k = 0; w != nullptr && k < w->panes.len; k++) {
            uint32_t p = w->panes.items[k];
            const struct sessions_pane *wp = sessions_core_pane(core, p);
            if (wp != nullptr && sessions_options_get_only(&wp->options, name) != nullptr) {
                struct error err;
                (void)sessions_options_remove_or_default(core, tab_cmd_place(SESSIONS_PLACE_PANE, p), name, nullptr,
                                                         &err);
            }
            w = sessions_core_tab(core, t);
        }
    }
}

// The part of path after its last c.
static str tab_cmd_after_last(str path, char c) {
    for (size_t i = path.len; i > 0; i--) {
        if (path.ptr[i - 1] == c) {
            return str_slice(path, i, path.len - i);
        }
    }
    return path;
}

#ifdef _WIN32
// Windows names programs without regard to case.
static bool tab_cmd_eq_ignore_case(str a, str b) {
    if (a.len != b.len) {
        return false;
    }
    for (size_t i = 0; i < a.len; i++) {
        char x = a.ptr[i];
        char y = b.ptr[i];
        if (x >= 'A' && x <= 'Z') {
            x = (char)(x - 'A' + 'a');
        }
        if (y >= 'A' && y <= 'Z') {
            y = (char)(y - 'A' + 'a');
        }
        if (x != y) {
            return false;
        }
    }
    return true;
}
#endif

str sessions_tab_program_name(str path) {
    path = tab_cmd_after_last(path, '/');
#ifdef _WIN32
    path = tab_cmd_after_last(path, '\\');
    if (path.len > 4 && tab_cmd_eq_ignore_case(str_slice(path, path.len - 4, 4), STR(".exe"))) {
        return str_slice(path, 0, path.len - 4);
    }
#endif
    return path;
}

// cmd_new_window_marked: does the tab carry any app's mark, an @<name>-window option?
static bool tab_cmd_marked(const struct sessions_core *core, uint32_t t) {
    const struct sessions_tab *w = sessions_core_tab(core, t);
    if (w == nullptr) {
        return false;
    }
    for (size_t i = 0; i < sessions_options_count(&w->options); i++) {
        str name = buf_str(&sessions_options_item_at(&w->options, i)->name);
        if (name.len > 7 && name.ptr[0] == '@' && str_ends_with(name, STR("-window"))) {
            return true;
        }
    }
    return false;
}

// cmd_new_window_runs: is the tab an app's window with no mark: one pane, started as this same
// command (the program by its name wherever it was found, then the same arguments)?
static bool tab_cmd_runs(const struct sessions_core *core, uint32_t t, const str *argv, size_t argc) {
    const struct sessions_tab *w = sessions_core_tab(core, t);
    if (w == nullptr || w->panes.len != 1) {
        return false;
    }
    const struct sessions_pane *wp = sessions_core_pane(core, w->panes.items[0]);
    if (wp == nullptr || wp->nwords != argc || argc == 0 || tab_cmd_marked(core, t)) {
        return false;
    }
    for (size_t i = 1; i < argc; i++) {
        if (!str_eq(buf_str(&wp->words[i]), argv[i])) {
            return false;
        }
    }
    str a = sessions_tab_program_name(buf_str(&wp->words[0]));
    str b = sessions_tab_program_name(argv[0]);
#ifdef _WIN32
    return tab_cmd_eq_ignore_case(a, b);
#else
    return str_eq(a, b);
#endif
}

// cmd_new_window_find_app: the app's window, in any session: the one marked first, else an
// unmarked tab of one pane started as its command. Its session and winlink index.
static bool tab_cmd_find_app(const struct sessions_core *core, str mark, const str *argv, size_t argc, uint32_t *out_s,
                             uint32_t *out_idx) {
    bool by_program = false;
    for (size_t i = 0; i < vt_map_count(&core->sessions); i++) {
        const struct sessions_core_session_entry *se = vt_map_at(&core->sessions, i);
        const struct sessions_session *s = se->session;
        for (size_t k = 0; k < vt_map_count(&s->tabs); k++) {
            const struct sessions_winlink *wl = vt_map_at(&s->tabs, k);
            const struct sessions_tab *w = sessions_core_tab(core, wl->tab);
            bool marked = w != nullptr && sessions_options_get_only(&w->options, mark) != nullptr &&
                          sessions_format_is_true(
                              sessions_options_get_string(core, tab_cmd_place(SESSIONS_PLACE_TAB, wl->tab), mark));
            if (marked) {
                *out_s = se->id;
                *out_idx = wl->idx;
                return true;
            }
            if (!by_program && tab_cmd_runs(core, wl->tab, argv, argc)) {
                by_program = true;
                *out_s = se->id;
                *out_idx = wl->idx;
            }
        }
    }
    return by_program;
}

// What -W, -d and the clients are for a new tab.
struct tab_cmd_show {
    bool has_wc;
    uint32_t wc;
    bool has_c;
    uint32_t c;
    bool has_tc;
    uint32_t tc;
};

// A client with a session is the tab's latest (w->latest = c).
static void tab_cmd_set_latest(struct sessions_core *core, uint32_t w, bool has_c, uint32_t c) {
    const struct sessions_client *cl = has_c ? sessions_core_client(core, c) : nullptr;
    struct sessions_tab *tab = sessions_core_tab(core, w);
    if (cl == nullptr || !cl->has_session || tab == nullptr) {
        return;
    }
    tab->latest = c;
    tab->has_latest = true;
}

static void tab_cmd_print_new(const struct sessions_core *core, struct sessions_item *item,
                              const struct lang_tab_new *r, const struct tab_cmd_show *show, uint32_t s, uint32_t w) {
    str template = r->has_print_format ? r->print_format : STR(TAB_CMD_NEW_TEMPLATE);
    const struct sessions_tab *tab = sessions_core_tab(core, w);
    uint32_t p = 0;
    bool has_p = tab != nullptr && sessions_tab_active_pane(tab, &p);
    sessions_commands_print_format(core, item, template, show->has_tc ? &show->tc : nullptr, s, w,
                                   has_p ? &p : nullptr);
}

// answer_new_window with no pane: the tab's active one; true when a tool asked.
static bool tab_cmd_answer(const struct sessions_core *core, struct sessions_item *item, uint32_t idx, uint32_t w) {
    const struct sessions_tab *tab = sessions_core_tab(core, w);
    uint32_t p;
    if (tab == nullptr || !sessions_tab_active_pane(tab, &p) || !sessions_item_answer_wanted(item)) {
        return false;
    }
    sessions_item_answer(item, sessions_answer_tab_new(core->a, core, w, idx, &p));
    return true;
}

// The tab a session's winlink shows.
static bool tab_cmd_winlink_tab(const struct sessions_core *core, uint32_t s, uint32_t idx, uint32_t *tab) {
    const struct sessions_session *ss = sessions_core_session(core, s);
    const struct sessions_winlink *wl = ss == nullptr ? nullptr : sessions_session_winlink(ss, idx);
    if (wl == nullptr) {
        return false;
    }
    *tab = wl->tab;
    return true;
}

// cmd_new_window_app: the app's tab found in app_s comes into s, gets its mark and the -o options,
// has its dead panes' programs started again, and shows as a new tab would: switched to on show->wc
// once its pane has drawn (*wait, when item, the command or nullptr for a call, waits with it), else
// made current unless detached. Its tab and winlink index; failed with why when it couldn't come. A
// pane whose program couldn't start again is said in relaunch (the first; the item is told of each),
// and the rest are done all the same.
STATUS static enum status tab_cmd_open_app(struct sessions_core *core, struct sessions_item *item, bool detached,
                                           const struct sessions_command_program *prog, uint32_t app_s, uint32_t wl,
                                           uint32_t s, int32_t idx, str mark, const struct tab_cmd_show *show,
                                           bool *wait, uint32_t *tab_out, uint32_t *idx_out, struct error *relaunch,
                                           struct error *err) {
    *wait = false;
    relaunch->text[0] = 0;
    uint32_t w;
    if (!tab_cmd_winlink_tab(core, app_s, wl, &w)) {
        error_set(err, "the app's tab has gone");
        return status_failed;
    }
    if (app_s != s) {
        sessions_tab_add_ref(core, w, "new_tab_app");
        if (sessions_server_link_window(core, app_s, wl, s, idx, false, false, err) != status_ok) {
            sessions_tab_remove_ref(core, w, "new_tab_app");
            return status_failed;
        }
        sessions_server_unlink_window(core, app_s, wl);
        const struct sessions_session *ss = sessions_core_session(core, s);
        if (ss == nullptr || !sessions_winlink_find_by_tab(ss, w, &wl)) {
            sessions_tab_remove_ref(core, w, "new_tab_app");
            error_set(err, "the app's tab didn't come into its session");
            return status_failed;
        }
        sessions_tab_remove_ref(core, w, "new_tab_app");
        if (sessions_core_session(core, app_s) != nullptr &&
            sessions_options_get_number(core, tab_cmd_place(SESSIONS_PLACE_SESSION, app_s), STR("renumber-tabs")) !=
                0) {
            sessions_session_renumber_windows(core, app_s);
        }
        sessions_resize_recalculate_sizes(core);
    }
    *tab_out = w;
    *idx_out = wl;

    // Checked before the tab was looked for, so this can't fail.
    struct error why;
    (void)tab_cmd_options(core, prog, &w, &why);
    tab_cmd_clear_pane_options(core, prog, w);
    sessions_options_set_string(core, tab_cmd_place(SESSIONS_PLACE_TAB, w), mark, false, STR("1"));

    bool failed = false;
    bool has_relaunched = false;
    uint32_t relaunched = 0;
    struct sessions_id_list panes = {0};
    const struct sessions_tab *tab = sessions_core_tab(core, w);
    if (tab != nullptr) {
        panes = sessions_id_list_copy(core->a, &tab->panes);
    }
    for (size_t i = 0; i < panes.len; i++) {
        uint32_t p = panes.items[i];
        const struct sessions_pane *wp = sessions_core_pane(core, p);
        if (wp != nullptr && sessions_pane_has_terminal(wp)) {
            continue;
        }
        if (sessions_spawn_relaunch(core, item, s, wl, p, &why) != status_ok) {
            str text = error_text(&why);
            if (!failed) {
                error_set(relaunch, "relaunch failed: %.*s", (int)text.len, text.ptr);
            }
            if (item != nullptr) {
                sessions_item_errorf(item, "relaunch failed: %.*s", (int)text.len, text.ptr);
            }
            failed = true;
            continue;
        }
        tab = sessions_core_tab(core, w);
        uint32_t active;
        if (tab != nullptr && sessions_tab_active_pane(tab, &active) && active == p) {
            has_relaunched = true;
            relaunched = p;
        }
    }
    sessions_id_list_drop(core->a, &panes);

    if (show->has_wc) {
        if (has_relaunched && !sessions_new_tab_draw_waiting(core, relaunched)) {
            tab_cmd_wait(core, item, relaunched, show->wc, s);
            *wait = true;
        } else {
            tab_cmd_switch(core, show->wc, s, wl);
        }
    } else if (!detached) {
        if (sessions_session_set_current(core, s, &wl) == 0) {
            sessions_server_redraw_session(core, s);
        }
        tab_cmd_set_latest(core, w, show->has_c, show->c);
        sessions_resize_recalculate_sizes(core);
    } else {
        sessions_server_status_session_group(core, s);
    }
    return status_ok;
}

// tab new -M for a command: the app's tab comes (tab_cmd_open_app), and the command is answered or
// prints it.
static enum sessions_cmd_result tab_cmd_new_app(struct sessions_core *core, struct sessions_item *item,
                                                const struct lang_tab_new *r,
                                                const struct sessions_command_program *prog, uint32_t app_s,
                                                uint32_t wl, uint32_t s, int32_t idx, str mark,
                                                const struct tab_cmd_show *show) {
    bool wait;
    uint32_t w;
    uint32_t at;
    struct error relaunch;
    struct error err;
    if (tab_cmd_open_app(core, item, r->detached, prog, app_s, wl, s, idx, mark, show, &wait, &w, &at, &relaunch,
                         &err) != status_ok) {
        sessions_item_error(item, error_text(&err));
        return SESSIONS_CMD_ERROR;
    }
    if (!tab_cmd_answer(core, item, at, w) && r->print) {
        tab_cmd_print_new(core, item, r, show, s, w);
    }
    if (wait) {
        return SESSIONS_CMD_WAIT;
    }
    return error_text(&relaunch).len != 0 ? SESSIONS_CMD_ERROR : SESSIONS_CMD_NORMAL;
}

// -S with -n and no -t index: the session's one tab of that name selected. Done with *result
// set when there is one (or more than one); false to make a tab.
static bool tab_cmd_select_existing(struct sessions_core *core, struct sessions_item *item,
                                    const struct lang_tab_new *r, const struct tab_cmd_show *show, uint32_t s,
                                    enum sessions_cmd_result *result) {
    const struct sessions_session *ss = sessions_core_session(core, s);
    bool found = false;
    uint32_t idx = 0;
    uint32_t w = 0;
    for (size_t k = 0; ss != nullptr && k < vt_map_count(&ss->tabs); k++) {
        const struct sessions_winlink *wl = vt_map_at(&ss->tabs, k);
        const struct sessions_tab *tab = sessions_core_tab(core, wl->tab);
        if (tab == nullptr || !str_eq(buf_str(&tab->name), r->name)) {
            continue;
        }
        if (!found) {
            found = true;
            idx = wl->idx;
            w = wl->tab;
            continue;
        }
        sessions_item_errorf(item, "multiple windows named %.*s", (int)r->name.len, r->name.ptr);
        *result = SESSIONS_CMD_ERROR;
        return true;
    }
    if (!found) {
        return false;
    }
    *result = SESSIONS_CMD_NORMAL;
    (void)tab_cmd_answer(core, item, idx, w);
    if (show->has_wc) {
        tab_cmd_switch(core, show->wc, s, idx);
        return true;
    }
    if (r->detached) {
        return true;
    }
    if (sessions_session_set_current(core, s, &idx) == 0) {
        sessions_server_redraw_session(core, s);
    }
    ss = sessions_core_session(core, s);
    uint32_t cur;
    if (ss != nullptr && sessions_session_current_tab(ss, &cur)) {
        tab_cmd_set_latest(core, cur, show->has_c, show->c);
    }
    sessions_resize_recalculate_sizes(core);
    return true;
}

// winlink_shuffle_up of a winlink (none: -1).
static int32_t tab_cmd_shuffle_up(struct sessions_core *core, uint32_t s, const uint32_t *from, bool before) {
    uint32_t out;
    if (from == nullptr || !sessions_winlink_shuffle_up(core, s, from, before, &out)) {
        return -1;
    }
    return (int32_t)out;
}

// The spawn's command name, the item's, zero-terminated in b.
static const char *tab_cmd_command_name(const struct sessions_item *item, struct buf *b) {
    buf_put(b, buf_str(&item->name));
    buf_put_byte(b, '\0');
    return b->ptr;
}

// Spawns a tab (or respawns one) for who asks (sc's client, target session and sized-for client set, or none) under
// command's name; its winlink's index.
STATUS static enum status tab_cmd_spawn_as(struct sessions_core *core, const char *command,
                                           struct sessions_spawn_context *sc,
                                           const struct sessions_command_program *prog, uint32_t *wl,
                                           struct error *err) {
    sc->command = command;
    sc->argv = prog->argv;
    sc->argc = prog->argc;
    sc->cwd = prog->has_cwd ? &prog->cwd : nullptr;
    struct sessions_environment *env = nullptr;
    if (prog->nenvironment != 0) {
        env = sessions_environment_new(core->a);
        for (size_t i = 0; i < prog->nenvironment; i++) {
            sessions_environment_set(env, prog->environment[i].name, 0, prog->environment[i].value);
        }
        sc->environment = env;
    }
    enum status ok = sessions_spawn_window(core, sc, wl, err);
    if (env != nullptr) {
        sessions_environment_free(core->a, env);
    }
    return ok;
}

// A new tab's making, as tab new and a call share it: its options checked, the tab spawned at idx (-1: the next
// free), its options set, and in front unless detached. Its winlink's index and tab.
STATUS static enum status tab_cmd_make(struct sessions_core *core, const struct sessions_tab_new_how *how,
                                       const struct sessions_command_program *prog, int32_t idx, uint32_t *wl_out,
                                       uint32_t *tab_out, struct error *err) {
    uint32_t s = how->session;
    if (prog->noptions != 0 && tab_cmd_options(core, prog, nullptr, err) != status_ok) {
        return status_failed;
    }
    struct sessions_spawn_context sc = sessions_spawn_context(s);
    sc.client = how->client;
    sc.target_session = &how->session;
    sc.tc = how->tc;
    sc.name = how->name;
    sc.idx = idx;
    if (how->detached) {
        sc.flags |= SESSIONS_SPAWN_DETACHED;
    }
    if (how->kill_existing) {
        sc.flags |= SESSIONS_SPAWN_KILL;
    }
    if (how->shell_fallback) {
        sc.flags |= SESSIONS_SPAWN_SHELLFALLBACK;
    }
    if (how->native) {
        sc.flags |= SESSIONS_SPAWN_NATIVE;
    }
    uint32_t new_wl;
    struct error why;
    if (tab_cmd_spawn_as(core, how->command != nullptr ? how->command : "tab new", &sc, prog, &new_wl, &why) !=
        status_ok) {
        str w = error_text(&why);
        error_set(err, "create window failed: %.*s", (int)w.len, w.ptr);
        return status_failed;
    }
    uint32_t w;
    if (!tab_cmd_winlink_tab(core, s, new_wl, &w)) {
        error_set(err, "the new tab closed as it opened");
        return status_failed;
    }
    // Checked above, so this can't fail.
    (void)tab_cmd_options(core, prog, &w, &why);
    const struct sessions_session *ss = sessions_core_session(core, s);
    if (!how->detached || (ss != nullptr && ss->has_current && ss->current == new_wl)) {
        sessions_server_redraw_session_group(core, s);
    } else {
        sessions_server_status_session_group(core, s);
    }
    *wl_out = new_wl;
    *tab_out = w;
    return status_ok;
}

STATUS enum status sessions_tab_new(struct sessions_core *core, const struct sessions_tab_new_how *how,
                                    uint32_t *tab, struct error *err) {
    if (sessions_core_session(core, how->session) == nullptr) {
        error_set(err, "no session for the new tab");
        return status_failed;
    }
    int32_t idx = -1;
    if (how->after != nullptr) {
        idx = tab_cmd_shuffle_up(core, how->session, how->after, false);
    }
    struct sessions_command_program prog;
    sessions_command_program_from(core->a, how->program, how->options, &prog);
    uint32_t wl;
    enum status st = tab_cmd_make(core, how, &prog, idx, &wl, tab, err);
    sessions_command_program_drop(core->a, &prog);
    return st;
}

// An app's name for -M: anything but a separator a target or a mark would read.
static bool tab_cmd_app_name_ok(str app) {
    bool bad = app.len == 0;
    for (size_t i = 0; i < app.len && !bad; i++) {
        char ch = app.ptr[i];
        bad = ch == '=' || ch == ':' || ch == '.' || ch == ' ' || ch == '\t';
    }
    return !bad;
}

STATUS enum status sessions_tab_open(struct sessions_core *core, const struct sessions_tab_open_how *how, uint32_t *tab,
                                     uint32_t *idx, struct error *err) {
    uint32_t s = how->session;
    if (sessions_core_session(core, s) == nullptr) {
        error_set(err, "no session for the new tab");
        return status_failed;
    }
    struct tab_cmd_show show = {.has_c = how->client != nullptr, .c = how->client != nullptr ? *how->client : 0};
    if (how->show_to != nullptr) {
        const struct sessions_client *cl = sessions_core_client(core, *how->show_to);
        if (cl == nullptr || !cl->has_session) {
            str name = tab_cmd_client_name(core, *how->show_to);
            error_set(err, "client %.*s is not attached", (int)name.len, name.ptr);
            return status_failed;
        }
        show.has_wc = true;
        show.wc = *how->show_to;
    }
    bool detached = how->detached || show.has_wc;
    struct sessions_command_program prog;
    sessions_command_program_from(core->a, how->program, how->options, &prog);
    enum status st = status_failed;
    struct buf mark;
    buf_init(&mark, core->a);
    int32_t at = -1;
    uint32_t w = 0;
    uint32_t wl = 0;
    if (prog.noptions != 0 && tab_cmd_options(core, &prog, nullptr, err) != status_ok) {
        goto done;
    }
    if (how->app.len != 0) {
        if (!tab_cmd_app_name_ok(how->app)) {
            error_set(err, "bad app name: %.*s", (int)how->app.len, how->app.ptr);
            goto done;
        }
        buf_format(&mark, "@%.*s-window", (int)how->app.len, how->app.ptr);
        uint32_t app_s;
        uint32_t app_wl;
        if (tab_cmd_find_app(core, buf_str(&mark), prog.argv, prog.argc, &app_s, &app_wl)) {
            // Moved in, it takes its place as a new tab would.
            if (app_s != s && (how->after || how->before)) {
                at = tab_cmd_shuffle_up(core, s, how->at, how->before);
                if (at == -1 && how->at != nullptr) {
                    at = (int32_t)*how->at;
                }
            }
            bool wait;
            struct error relaunch;
            st = tab_cmd_open_app(core, nullptr, detached, &prog, app_s, app_wl, s, at, buf_str(&mark), &show, &wait,
                                  &w, &wl, &relaunch, err);
            if (st == status_ok && error_text(&relaunch).len != 0) {
                *err = relaunch;
                st = status_failed;
            }
            goto done;
        }
    }
    if (how->after || how->before) {
        at = tab_cmd_shuffle_up(core, s, how->at, how->before);
    }
    if (at == -1 && how->at != nullptr) {
        at = (int32_t)*how->at;
    }
    struct sessions_tab_new_how make = {
        .client = how->client,
        .command = "tab new",
        .session = s,
        .name = how->name != nullptr ? how->name : how->app.len != 0 ? &how->app : nullptr,
        .detached = detached,
        .native = how->native,
        .shell_fallback = how->keep_shell_on_failure,
    };
    st = tab_cmd_make(core, &make, &prog, at, &wl, &w, err);
    if (st != status_ok) {
        goto done;
    }
    if (how->app.len != 0) {
        sessions_options_set_string(core, tab_cmd_place(SESSIONS_PLACE_TAB, w), buf_str(&mark), false, STR("1"));
    }
    const struct sessions_tab *t = sessions_core_tab(core, w);
    uint32_t p;
    if (show.has_wc && t != nullptr && sessions_tab_active_pane(t, &p)) {
        tab_cmd_wait(core, nullptr, p, show.wc, s);
    }
done:
    if (st == status_ok) {
        *tab = w;
        if (idx != nullptr) {
            *idx = wl;
        }
    }
    buf_drop(&mark);
    sessions_command_program_drop(core->a, &prog);
    return st;
}

// What's left of tab new once its arguments are read and the target found.
static enum sessions_cmd_result tab_cmd_new_with(struct sessions_core *core, struct sessions_item *item,
                                                 const struct lang_tab_new *r,
                                                 const struct sessions_command_program *prog,
                                                 const struct sessions_found *target) {
    uint32_t s = target->session;
    const uint32_t *target_wl = target->has_tab && target->has_tab_index ? &target->tab_index : nullptr;
    int32_t idx = target->has_idx ? (int32_t)target->idx : -1;
    struct tab_cmd_show show = {.has_c = item->has_client,
                                .c = item->client,
                                .has_tc = item->has_target_client,
                                .tc = item->target_client};

    if (r->background_for != nullptr) {
        uint32_t found;
        if (!sessions_find_client(core, item, r->background_for, false, &found)) {
            return SESSIONS_CMD_ERROR;
        }
        const struct sessions_client *cl = sessions_core_client(core, found);
        if (cl == nullptr || !cl->has_session) {
            str name = tab_cmd_client_name(core, found);
            sessions_item_errorf(item, "client %.*s is not attached", (int)name.len, name.ptr);
            return SESSIONS_CMD_ERROR;
        }
        show.has_wc = true;
        show.wc = found;
    }
    bool detached = r->detached || show.has_wc;

    struct error err;
    if (prog->noptions != 0 && tab_cmd_options(core, prog, nullptr, &err) != status_ok) {
        sessions_item_error(item, error_text(&err));
        return SESSIONS_CMD_ERROR;
    }

    // -M name: an app with one place. Its tab, found in any session, moves into the target
    // session, gets the -o options, has a dead pane's program started again and is selected;
    // only with none is a tab made, marked @<name>-window and named for the app.
    struct buf mark;
    buf_init(&mark, core->a);
    if (r->has_app) {
        str app = r->app;
        if (!tab_cmd_app_name_ok(app)) {
            sessions_item_errorf(item, "bad app name: %.*s", (int)app.len, app.ptr);
            buf_drop(&mark);
            return SESSIONS_CMD_ERROR;
        }
        buf_format(&mark, "@%.*s-window", (int)app.len, app.ptr);
        uint32_t app_s;
        uint32_t app_wl;
        if (tab_cmd_find_app(core, buf_str(&mark), prog->argv, prog->argc, &app_s, &app_wl)) {
            // Moved in, it takes its place as a new tab would.
            if (app_s != s && (r->after || r->before)) {
                if (target_wl != nullptr) {
                    idx = tab_cmd_shuffle_up(core, s, target_wl, r->before);
                }
                if (idx == -1) {
                    idx = target->has_idx ? (int32_t)target->idx : -1;
                }
            }
            enum sessions_cmd_result result =
                tab_cmd_new_app(core, item, r, prog, app_s, app_wl, s, idx, buf_str(&mark), &show);
            buf_drop(&mark);
            return result;
        }
    }

    // With -S and -n but no -t index, a single tab with this name is selected.
    enum sessions_cmd_result result;
    if (r->select_existing && !target->has_idx && r->has_name &&
        tab_cmd_select_existing(core, item, r, &show, s, &result)) {
        buf_drop(&mark);
        return result;
    }

    if (r->after || r->before) {
        idx = tab_cmd_shuffle_up(core, s, target_wl, r->before);
        if (idx == -1) {
            idx = target->has_idx ? (int32_t)target->idx : -1;
        }
    }

    struct buf command;
    buf_init(&command, core->a);
    struct sessions_tab_new_how how = {
        .client = item->has_client ? &item->client : nullptr,
        .tc = item->has_target_client ? &item->target_client : nullptr,
        .command = tab_cmd_command_name(item, &command),
        .session = s,
        .name = r->has_name ? &r->name : r->has_app ? &r->app : nullptr,
        .detached = detached,
        .native = r->native,
        .kill_existing = r->kill_existing,
        .shell_fallback = r->keep_shell_on_failure,
    };
    uint32_t new_wl;
    uint32_t w;
    enum status made = tab_cmd_make(core, &how, prog, idx, &new_wl, &w, &err);
    buf_drop(&command);
    if (made != status_ok) {
        sessions_item_error(item, error_text(&err));
        buf_drop(&mark);
        return SESSIONS_CMD_ERROR;
    }
    if (r->has_app) {
        sessions_options_set_string(core, tab_cmd_place(SESSIONS_PLACE_TAB, w), buf_str(&mark), false, STR("1"));
    }
    buf_drop(&mark);

    const struct sessions_session *ss = sessions_core_session(core, s);
    if (!detached || (ss != nullptr && ss->has_current && ss->current == new_wl)) {
        if (!sessions_find_from_winlink(core, s, new_wl, &item->current)) {
            item->current = (struct sessions_found){0};
        }
    }

    if (!tab_cmd_answer(core, item, new_wl, w) && r->print) {
        tab_cmd_print_new(core, item, r, &show, s, w);
    }

    struct sessions_found fs = {0};
    (void)sessions_find_from_winlink(core, s, new_wl, &fs);
    sessions_commands_insert_hook(core, item, &s, &fs, "after-tab-new");

    const struct sessions_tab *tab = sessions_core_tab(core, w);
    uint32_t p;
    if (show.has_wc && tab != nullptr && sessions_tab_active_pane(tab, &p)) {
        tab_cmd_wait(core, item, p, show.wc, s);
        return SESSIONS_CMD_WAIT;
    }
    return SESSIONS_CMD_NORMAL;
}

static enum sessions_cmd_result tab_cmd_new(struct sessions_core *core, struct sessions_item *item) {
    const struct lang_tab_new *r = lang_request_get_tab_new(item->request);
    if (r == nullptr) {
        sessions_item_error(item, STR("not a TabNew request"));
        return SESSIONS_CMD_ERROR;
    }
    struct sessions_found target;
    if (!sessions_commands_target_found(core, item, r->target, SESSIONS_TARGET_TAB_INDEX, &target) ||
        !target.has_session) {
        return SESSIONS_CMD_ERROR;
    }
    struct sessions_command_program prog;
    sessions_command_program_from(core->a, r->program, &r->options, &prog);
    enum sessions_cmd_result result = tab_cmd_new_with(core, item, r, &prog, &target);
    sessions_command_program_drop(core->a, &prog);
    return result;
}

// --- tab kill, unlink --------------------------------------------------------------------------------

static enum sessions_cmd_result tab_cmd_kill(struct sessions_core *core, struct sessions_item *item) {
    const struct lang_kill *r = lang_request_get_kill(item->request);
    if (r == nullptr) {
        sessions_item_error(item, STR("not a Kill request"));
        return SESSIONS_CMD_ERROR;
    }
    struct sessions_at at;
    if (!sessions_commands_target(core, item, r->target, SESSIONS_TARGET_TAB, &at)) {
        return SESSIONS_CMD_ERROR;
    }
    uint32_t s = at.s;
    uint32_t w = at.t;
    if (!r->all_others) {
        sessions_server_kill_window(core, w, true);
        return SESSIONS_CMD_NORMAL;
    }
    const struct sessions_session *ss = sessions_core_session(core, s);
    if (ss != nullptr && vt_map_count(&ss->tabs) == 1) {
        return SESSIONS_CMD_NORMAL;
    }
    // Kill all tabs except the current one.
    for (;;) {
        ss = sessions_core_session(core, s);
        bool has_other = false;
        uint32_t other = 0;
        for (size_t k = 0; ss != nullptr && k < vt_map_count(&ss->tabs); k++) {
            const struct sessions_winlink *wl = vt_map_at(&ss->tabs, k);
            if (wl->tab != w) {
                has_other = true;
                other = wl->tab;
                break;
            }
        }
        if (!has_other) {
            break;
        }
        sessions_server_kill_window(core, other, false);
    }
    // If the current tab appears in the session more than once, kill it as well.
    ss = sessions_core_session(core, s);
    size_t found = 0;
    for (size_t k = 0; ss != nullptr && k < vt_map_count(&ss->tabs); k++) {
        const struct sessions_winlink *wl = vt_map_at(&ss->tabs, k);
        if (wl->tab == w) {
            found++;
        }
    }
    if (found > 1) {
        sessions_server_kill_window(core, w, false);
    }
    sessions_server_renumber_all(core);
    return SESSIONS_CMD_NORMAL;
}

static enum sessions_cmd_result tab_cmd_unlink(struct sessions_core *core, struct sessions_item *item) {
    const struct lang_tab_unlink *r = lang_request_get_tab_unlink(item->request);
    if (r == nullptr) {
        sessions_item_error(item, STR("not a TabUnlink request"));
        return SESSIONS_CMD_ERROR;
    }
    struct sessions_at at;
    if (!sessions_commands_target(core, item, r->target, SESSIONS_TARGET_TAB, &at)) {
        return SESSIONS_CMD_ERROR;
    }
    if (!r->kill_if_last && !sessions_session_is_linked(core, at.s, at.t)) {
        sessions_item_error(item, STR("window only linked to one session"));
        return SESSIONS_CMD_ERROR;
    }
    sessions_server_unlink_window(core, at.s, at.idx);
    sessions_resize_recalculate_sizes(core);
    return SESSIONS_CMD_NORMAL;
}

// --- tab select, next, previous, last ------------------------------------------------------------------

// select-window's arguments, and next-window's, previous-window's and last-window's.
struct tab_select_args {
    bool next;
    bool previous;
    bool last;
    bool activity;
    bool toggle;
};

STATUS enum status sessions_tab_go(struct sessions_core *core, uint32_t session, enum sessions_tab_go go,
                                   uint32_t index, bool alert, const uint32_t *client, struct error *err) {
    const struct sessions_session *ss = sessions_core_session(core, session);
    if (ss == nullptr) {
        error_set(err, "no session");
        return status_failed;
    }
    bool moved = false;
    switch (go) {
    case SESSIONS_TAB_GO_NEXT:
        if (sessions_session_next(core, session, alert) != 0) {
            error_set(err, "no next tab");
            return status_failed;
        }
        moved = true;
        break;
    case SESSIONS_TAB_GO_PREVIOUS:
        if (sessions_session_previous(core, session, alert) != 0) {
            error_set(err, "no previous tab");
            return status_failed;
        }
        moved = true;
        break;
    case SESSIONS_TAB_GO_LAST:
        if (sessions_session_last(core, session) != 0) {
            error_set(err, "no last tab");
            return status_failed;
        }
        moved = true;
        break;
    case SESSIONS_TAB_GO_INDEX:
        if (sessions_session_winlink(ss, index) == nullptr) {
            error_set(err, "no tab %u", index);
            return status_failed;
        }
        moved = sessions_session_select(core, session, index) == 0;
        break;
    }
    if (moved) {
        sessions_server_redraw_session(core, session);
    }
    ss = sessions_core_session(core, session);
    uint32_t cur;
    if (ss != nullptr && sessions_session_current_tab(ss, &cur)) {
        tab_cmd_set_latest(core, cur, client != nullptr, client != nullptr ? *client : 0);
    }
    sessions_resize_recalculate_sizes(core);
    return status_ok;
}

static enum sessions_cmd_result tab_cmd_select(struct sessions_core *core, struct sessions_item *item) {
    struct tab_select_args a = {0};
    const struct lang_target *spec;
    enum sessions_target_kind kind = SESSIONS_TARGET_SESSION;
    const struct lang_tab_select *sel = lang_request_get_tab_select(item->request);
    const struct lang_tab_next *next = lang_request_get_tab_next(item->request);
    const struct lang_tab_previous *prev = lang_request_get_tab_previous(item->request);
    const struct lang_tab_last *last = lang_request_get_tab_last(item->request);
    if (sel != nullptr) {
        a = (struct tab_select_args){
            .next = sel->next, .previous = sel->previous, .last = sel->last, .toggle = sel->toggle};
        spec = sel->target;
        kind = SESSIONS_TARGET_TAB;
    } else if (next != nullptr) {
        a = (struct tab_select_args){.next = true, .activity = next->with_alert};
        spec = next->target;
    } else if (prev != nullptr) {
        a = (struct tab_select_args){.previous = true, .activity = prev->with_alert};
        spec = prev->target;
    } else if (last != nullptr) {
        a.last = true;
        spec = last->target;
    } else {
        sessions_item_error(item, STR("not a TabSelect request"));
        return SESSIONS_CMD_ERROR;
    }
    const uint32_t *client = item->has_client ? &item->client : nullptr;
    struct sessions_found found;
    if (!sessions_commands_target_found(core, item, spec, kind, &found) || !found.has_session) {
        return SESSIONS_CMD_ERROR;
    }
    uint32_t s = found.session;

    enum sessions_tab_go go = SESSIONS_TAB_GO_INDEX;
    uint32_t idx = 0;
    if (a.next || a.previous || a.last) {
        go = a.next ? SESSIONS_TAB_GO_NEXT : a.previous ? SESSIONS_TAB_GO_PREVIOUS : SESSIONS_TAB_GO_LAST;
    } else {
        if (!found.has_tab_index) {
            return SESSIONS_CMD_ERROR;
        }
        idx = found.tab_index;
        const struct sessions_session *ss = sessions_core_session(core, s);
        // With -T on the current tab, go to the last one.
        if (a.toggle && ss != nullptr && ss->has_current && ss->current == idx) {
            go = SESSIONS_TAB_GO_LAST;
        }
    }
    struct error err;
    if (sessions_tab_go(core, s, go, idx, a.activity, client, &err) != status_ok) {
        sessions_item_error(item, error_text(&err));
        return SESSIONS_CMD_ERROR;
    }
    if (go != SESSIONS_TAB_GO_LAST || !a.toggle || (item->current.has_session && item->current.session == s)) {
        sessions_find_from_session(core, s, &item->current);
    }
    struct sessions_found current = item->current;
    sessions_commands_insert_hook(core, item, &s, &current, "after-tab-select");
    return SESSIONS_CMD_NORMAL;
}

// --- tab move, link -------------------------------------------------------------------------------------

// move-window's and link-window's arguments.
struct tab_move_args {
    bool moving;
    bool after;
    bool before;
    bool detached;
    bool kill;
    bool renumber;
    const struct lang_target *source;
    const struct lang_target *target;
};

// The tab at from's idx linked into to at idx (-1: the next free), and with moving unlinked from from; from renumbered
// when it says so and renumber_from.
STATUS static enum status tab_cmd_link(struct sessions_core *core, uint32_t from, uint32_t from_idx, uint32_t to,
                                       int32_t idx, bool moving, bool kill, bool detached, bool renumber_from,
                                       struct error *err) {
    if (sessions_server_link_window(core, from, from_idx, to, idx, kill, !detached, err) != status_ok) {
        return status_failed;
    }
    if (moving) {
        sessions_server_unlink_window(core, from, from_idx);
    }
    // Renumber the source session only: the destination already has the index it was given,
    // automatically or by -s.
    if (renumber_from && sessions_core_session(core, from) != nullptr &&
        sessions_options_get_number(core, tab_cmd_place(SESSIONS_PLACE_SESSION, from), STR("renumber-tabs")) != 0) {
        sessions_session_renumber_windows(core, from);
    }
    sessions_resize_recalculate_sizes(core);
    return status_ok;
}

static enum sessions_cmd_result tab_cmd_move(struct sessions_core *core, struct sessions_item *item) {
    struct tab_move_args a;
    const struct lang_tab_move *mv = lang_request_get_tab_move(item->request);
    const struct lang_tab_link *ln = lang_request_get_tab_link(item->request);
    if (mv != nullptr) {
        a = (struct tab_move_args){.moving = true,
                                   .after = mv->after,
                                   .before = mv->before,
                                   .detached = mv->detached,
                                   .kill = mv->kill_existing,
                                   .renumber = mv->renumber,
                                   .source = mv->source,
                                   .target = mv->target};
    } else if (ln != nullptr) {
        a = (struct tab_move_args){.after = ln->after,
                                   .before = ln->before,
                                   .detached = ln->detached,
                                   .kill = ln->kill_existing,
                                   .source = ln->source,
                                   .target = ln->target};
    } else {
        sessions_item_error(item, STR("not a TabMove request"));
        return SESSIONS_CMD_ERROR;
    }

    if (a.renumber) {
        struct sessions_found found;
        if (!sessions_commands_resolve(core, item, a.target, SESSIONS_TARGET_SESSION, SESSIONS_FIND_QUIET, &found) ||
            !found.has_session) {
            return SESSIONS_CMD_ERROR;
        }
        sessions_tab_renumber(core, found.session);
        return SESSIONS_CMD_NORMAL;
    }

    struct sessions_at src;
    if (!sessions_commands_source(core, item, a.source, SESSIONS_TARGET_TAB, false, &src)) {
        return SESSIONS_CMD_ERROR;
    }
    struct sessions_found target;
    if (!sessions_commands_resolve(core, item, a.target, SESSIONS_TARGET_TAB_INDEX, 0, &target) ||
        !target.has_session) {
        return SESSIONS_CMD_ERROR;
    }
    uint32_t dst = target.session;
    int32_t idx = target.has_idx ? (int32_t)target.idx : -1;
    if (a.after || a.before) {
        const uint32_t *from = nullptr;
        const struct sessions_session *ds = sessions_core_session(core, dst);
        if (target.has_tab && target.has_tab_index) {
            from = &target.tab_index;
        } else if (ds != nullptr && ds->has_current) {
            from = &ds->current;
        }
        uint32_t at = from == nullptr ? 0 : *from;
        idx = tab_cmd_shuffle_up(core, dst, from == nullptr ? nullptr : &at, a.before);
        if (idx == -1) {
            return SESSIONS_CMD_ERROR;
        }
        // In its own session the shuffle may have moved the source up one: tmux held it by pointer.
        const struct sessions_session *ss = sessions_core_session(core, src.s);
        if (src.s == dst && ss != nullptr) {
            (void)sessions_winlink_find_by_tab(ss, src.t, &src.idx);
        }
    }

    struct error err;
    if (tab_cmd_link(core, src.s, src.idx, dst, idx, a.moving, a.kill, a.detached, a.source == nullptr, &err) !=
        status_ok) {
        sessions_item_error(item, error_text(&err));
        return SESSIONS_CMD_ERROR;
    }
    return SESSIONS_CMD_NORMAL;
}

void sessions_tab_renumber(struct sessions_core *core, uint32_t session) {
    if (sessions_core_session(core, session) == nullptr) {
        return;
    }
    sessions_session_renumber_windows(core, session);
    sessions_resize_recalculate_sizes(core);
    sessions_server_status_session(core, session);
}

STATUS enum status sessions_tab_move_to_session(struct sessions_core *core, uint32_t from, uint32_t idx, uint32_t to,
                                                struct error *err) {
    if (sessions_core_session(core, to) == nullptr) {
        error_set(err, "no session to send the tab to");
        return status_failed;
    }
    return tab_cmd_link(core, from, idx, to, -1, true, false, false, true, err);
}

STATUS enum status sessions_tab_to_end(struct sessions_core *core, uint32_t session, uint32_t idx, bool front,
                                       struct error *err) {
    const struct sessions_session *ss = sessions_core_session(core, session);
    size_t count = ss == nullptr ? 0 : vt_map_count(&ss->tabs);
    if (count == 0) {
        error_set(err, "no tab to move");
        return status_failed;
    }
    const struct sessions_winlink *end = vt_map_at(&ss->tabs, front ? 0 : count - 1);
    uint32_t at = end->idx;
    if (at == idx) {
        sessions_tab_renumber(core, session);
        return status_ok;
    }
    uint32_t tab;
    if (!tab_cmd_winlink_tab(core, session, idx, &tab)) {
        error_set(err, "no tab to move");
        return status_failed;
    }
    int32_t to = tab_cmd_shuffle_up(core, session, &at, front);
    // The shuffle may have moved the tab itself up one.
    ss = sessions_core_session(core, session);
    if (to == -1 || ss == nullptr || !sessions_winlink_find_by_tab(ss, tab, &idx)) {
        error_set(err, "no place for the tab");
        return status_failed;
    }
    if (tab_cmd_link(core, session, idx, session, to, true, false, false, false, err) != status_ok) {
        return status_failed;
    }
    sessions_tab_renumber(core, session);
    return status_ok;
}

// --- tab swap -------------------------------------------------------------------------------------------

// A tab's list of winlinks less one (kept in order).
static void tab_cmd_winlinks_remove(struct sessions_tab *t, uint32_t s, uint32_t idx) {
    size_t n = 0;
    for (size_t i = 0; i < t->nwinlinks; i++) {
        if (t->winlinks[i].session != s || t->winlinks[i].idx != idx) {
            t->winlinks[n++] = t->winlinks[i];
        }
    }
    t->nwinlinks = n;
}

// A winlink at the end of a tab's list.
static void tab_cmd_winlinks_push(struct sessions_core *core, struct sessions_tab *t, uint32_t s, uint32_t idx) {
    if (t->nwinlinks == t->winlinks_cap) {
        size_t cap = t->winlinks_cap == 0 ? 4 : t->winlinks_cap * 2;
        t->winlinks = t->winlinks == nullptr ? ALLOC(core->a, struct sessions_winlink_ref, cap)
                                             : ALLOC_RESIZE(core->a, t->winlinks, t->winlinks_cap, cap);
        t->winlinks_cap = cap;
    }
    t->winlinks[t->nwinlinks++] = (struct sessions_winlink_ref){.session = s, .idx = idx};
}

// The two winlinks trade tabs: each tab's list of winlinks loses the old one and gains the other
// at its end, and the mark follows its pane to the winlink now showing its tab.
static void tab_cmd_swap_winlinks(struct sessions_core *core, const struct sessions_at *src,
                                  const struct sessions_at *dst) {
    struct sessions_session *ds = sessions_core_session(core, dst->s);
    struct sessions_winlink *dwl = ds == nullptr ? nullptr : sessions_session_winlink(ds, dst->idx);
    if (dwl != nullptr) {
        dwl->tab = src->t;
    }
    struct sessions_session *ss = sessions_core_session(core, src->s);
    struct sessions_winlink *swl = ss == nullptr ? nullptr : sessions_session_winlink(ss, src->idx);
    if (swl != nullptr) {
        swl->tab = dst->t;
    }
    struct sessions_tab *w_dst = sessions_core_tab(core, dst->t);
    struct sessions_tab *w_src = sessions_core_tab(core, src->t);
    if (w_dst != nullptr) {
        tab_cmd_winlinks_remove(w_dst, dst->s, dst->idx);
    }
    if (w_src != nullptr) {
        tab_cmd_winlinks_remove(w_src, src->s, src->idx);
        tab_cmd_winlinks_push(core, w_src, dst->s, dst->idx);
    }
    if (w_dst != nullptr) {
        tab_cmd_winlinks_push(core, w_dst, src->s, src->idx);
    }
    struct sessions_server_state *sv = core->server;
    if (sv->has_marked && sv->marked.session == src->s && sv->marked.index == src->idx) {
        sv->marked.session = dst->s;
        sv->marked.index = dst->idx;
    }
}

STATUS enum status sessions_tab_swap_places(struct sessions_core *core, uint32_t s1, uint32_t idx1, uint32_t s2,
                                            uint32_t idx2, bool detached, struct error *err) {
    struct sessions_at src = {.s = s1, .idx = idx1};
    struct sessions_at dst = {.s = s2, .idx = idx2};
    if (!tab_cmd_winlink_tab(core, s1, idx1, &src.t) || !tab_cmd_winlink_tab(core, s2, idx2, &dst.t)) {
        error_set(err, "no such tab");
        return status_failed;
    }
    str sg_src;
    str sg_dst;
    bool has_sg_src = sessions_session_group_contains(core, src.s, &sg_src);
    bool has_sg_dst = sessions_session_group_contains(core, dst.s, &sg_dst);
    if (src.s != dst.s && has_sg_src && has_sg_dst && str_eq(sg_src, sg_dst)) {
        error_set(err, "can't move a tab between grouped sessions");
        return status_failed;
    }
    if (dst.t == src.t) {
        return status_ok;
    }
    tab_cmd_swap_winlinks(core, &src, &dst);

    if (detached) {
        (void)sessions_session_select(core, dst.s, dst.idx);
        if (src.s != dst.s) {
            (void)sessions_session_select(core, src.s, src.idx);
        }
    }
    sessions_session_group_synchronize_from(core, src.s);
    sessions_server_redraw_session_group(core, src.s);
    if (src.s != dst.s) {
        sessions_session_group_synchronize_from(core, dst.s);
        sessions_server_redraw_session_group(core, dst.s);
    }
    sessions_resize_recalculate_sizes(core);
    return status_ok;
}

void sessions_tab_shift(struct sessions_core *core, uint32_t session, bool forward, const uint32_t *client) {
    const struct sessions_session *ss = sessions_core_session(core, session);
    if (ss == nullptr || !ss->has_current) {
        return;
    }
    uint32_t cur = ss->current;
    size_t count = vt_map_count(&ss->tabs);
    bool found;
    size_t at = vt_map_position(&ss->tabs, &cur, &found);
    if (!found || count < 2) {
        return;
    }
    at = forward ? (at + 1) % count : (at == 0 ? count - 1 : at - 1);
    uint32_t to = ((const struct sessions_winlink *)vt_map_at(&ss->tabs, at))->idx;
    struct error err;
    if (sessions_tab_swap_places(core, session, cur, session, to, false, &err) != status_ok ||
        sessions_tab_go(core, session, SESSIONS_TAB_GO_INDEX, to, false, client, &err) != status_ok) {
        return; // both winlinks are there and the session is one: neither fails
    }
}

static enum sessions_cmd_result tab_cmd_swap(struct sessions_core *core, struct sessions_item *item) {
    const struct lang_tab_swap *r = lang_request_get_tab_swap(item->request);
    if (r == nullptr) {
        sessions_item_error(item, STR("not a TabSwap request"));
        return SESSIONS_CMD_ERROR;
    }
    struct sessions_at src;
    if (!sessions_commands_source(core, item, r->source, SESSIONS_TARGET_TAB, true, &src)) {
        return SESSIONS_CMD_ERROR;
    }
    struct sessions_at dst;
    if (!sessions_commands_target(core, item, r->target, SESSIONS_TARGET_TAB, &dst)) {
        return SESSIONS_CMD_ERROR;
    }
    struct error err;
    if (sessions_tab_swap_places(core, src.s, src.idx, dst.s, dst.idx, r->detached, &err) != status_ok) {
        sessions_item_error(item, error_text(&err));
        return SESSIONS_CMD_ERROR;
    }
    return SESSIONS_CMD_NORMAL;
}

// --- tab rename -----------------------------------------------------------------------------------------

static enum sessions_cmd_result tab_cmd_rename(struct sessions_core *core, struct sessions_item *item) {
    const struct lang_tab_rename *r = lang_request_get_tab_rename(item->request);
    if (r == nullptr) {
        sessions_item_error(item, STR("not a TabRename request"));
        return SESSIONS_CMD_ERROR;
    }
    struct sessions_at at;
    if (!sessions_commands_target(core, item, r->target, SESSIONS_TARGET_TAB, &at)) {
        return SESSIONS_CMD_ERROR;
    }
    sessions_tab_rename(core, at.t, r->name);
    return SESSIONS_CMD_NORMAL;
}

void sessions_tab_rename(struct sessions_core *core, uint32_t tab, str name) {
    if (sessions_core_tab(core, tab) == nullptr) {
        return;
    }
    sessions_tab_set_name(core, tab, name);
    sessions_options_set_number(core, tab_cmd_place(SESSIONS_PLACE_TAB, tab), STR("automatic-rename"), 0);
    sessions_server_redraw_window_borders(core, tab);
    sessions_server_status_window(core, tab);
}

// --- tab rotate -----------------------------------------------------------------------------------------

// A pane's cell, offsets and size.
struct tab_cmd_place_of {
    sessions_cell_id lc;
    uint32_t xoff;
    uint32_t yoff;
    uint32_t sx;
    uint32_t sy;
};

static struct tab_cmd_place_of tab_cmd_place_get(const struct sessions_core *core, uint32_t p) {
    const struct sessions_pane *wp = sessions_core_pane(core, p);
    return (struct tab_cmd_place_of){
        .lc = wp->layout_cell, .xoff = wp->xoff, .yoff = wp->yoff, .sx = wp->sx, .sy = wp->sy};
}

// The pane takes a place: its cell (the cell's pane now it), offsets and then its size.
static void tab_cmd_place_set(struct sessions_core *core, uint32_t w, uint32_t p, const struct tab_cmd_place_of *at) {
    if (at->lc != SESSIONS_NO_CELL) {
        struct sessions_layout_cell *cell = sessions_layout_get(&sessions_core_tab(core, w)->layout, at->lc);
        cell->has_pane = true;
        cell->pane = p;
    }
    struct sessions_pane *wp = sessions_core_pane(core, p);
    wp->layout_cell = at->lc;
    wp->xoff = at->xoff;
    wp->yoff = at->yoff;
    sessions_pane_resize(core, p, at->sx, at->sy);
}

// The pane order, cells, offsets and sizes rotated one place: down moves the last pane first, up
// the first last, each pane taking the next one's cell and place.
static void tab_cmd_rotate_panes(struct sessions_core *core, uint32_t w, bool down) {
    struct sessions_id_list *panes = &sessions_core_tab(core, w)->panes;
    size_t n = panes->len;
    if (n == 0) {
        return;
    }
    if (down) {
        uint32_t last = panes->items[n - 1];
        for (size_t i = n - 1; i > 0; i--) {
            panes->items[i] = panes->items[i - 1];
        }
        panes->items[0] = last;
    } else {
        uint32_t first = panes->items[0];
        for (size_t i = 1; i < n; i++) {
            panes->items[i - 1] = panes->items[i];
        }
        panes->items[n - 1] = first;
    }

    // The moved pane's own place, taken by the last one walked.
    uint32_t moved = down ? panes->items[0] : panes->items[n - 1];
    struct tab_cmd_place_of saved = tab_cmd_place_get(core, moved);
    for (size_t k = 0; k + 1 < n; k++) {
        panes = &sessions_core_tab(core, w)->panes;
        size_t i = down ? k : n - 1 - k;
        size_t j = down ? k + 1 : n - 2 - k;
        uint32_t wp = panes->items[i];
        struct tab_cmd_place_of next = tab_cmd_place_get(core, panes->items[j]);
        tab_cmd_place_set(core, w, wp, &next);
    }
    panes = &sessions_core_tab(core, w)->panes;
    uint32_t last = panes->items[down ? n - 1 : 0];
    tab_cmd_place_set(core, w, last, &saved);
}

static enum sessions_cmd_result tab_cmd_rotate(struct sessions_core *core, struct sessions_item *item) {
    const struct lang_tab_rotate *r = lang_request_get_tab_rotate(item->request);
    if (r == nullptr) {
        sessions_item_error(item, STR("not a TabRotate request"));
        return SESSIONS_CMD_ERROR;
    }
    struct sessions_at at;
    if (!sessions_commands_target(core, item, r->target, SESSIONS_TARGET_TAB, &at)) {
        return SESSIONS_CMD_ERROR;
    }
    uint32_t w = at.t;
    (void)sessions_tab_push_zoom(core, w, false, r->keep_zoom);
    tab_cmd_rotate_panes(core, w, r->down);
    // The new active pane: the one before the active (down) or after it (up), wrapping.
    const struct sessions_tab *tab = sessions_core_tab(core, w);
    size_t n = tab->panes.len;
    if (n != 0) {
        size_t at_active = 0;
        uint32_t active;
        if (sessions_tab_active_pane(tab, &active)) {
            for (size_t i = 0; i < n; i++) {
                if (tab->panes.items[i] == active) {
                    at_active = i;
                    break;
                }
            }
        }
        uint32_t wp;
        if (r->down) {
            wp = tab->panes.items[at_active > 0 ? at_active - 1 : n - 1];
        } else {
            wp = tab->panes.items[at_active + 1 < n ? at_active + 1 : 0];
        }
        (void)sessions_tab_set_active_pane(core, w, wp, true);
        if (!sessions_find_from_winlink_pane(core, at.s, at.idx, wp, &item->current)) {
            item->current = (struct sessions_found){0};
        }
    }
    (void)sessions_tab_pop_zoom(core, w);
    sessions_server_redraw_window(core, w);
    return SESSIONS_CMD_NORMAL;
}

// --- tab resize -----------------------------------------------------------------------------------------

// A size argument in [min, max], or the item told why (what it is, then why).
static bool tab_cmd_number(struct sessions_item *item, const char *what, str text, int64_t min, int64_t max,
                           uint32_t *out) {
    int64_t n;
    struct error err;
    if (vt_strtonum(text, min, max, &n, &err) != status_ok) {
        str why = error_text(&err);
        sessions_item_errorf(item, "%s %.*s", what, (int)why.len, why.ptr);
        return false;
    }
    *out = (uint32_t)n;
    return true;
}

static enum sessions_cmd_result tab_cmd_resize(struct sessions_core *core, struct sessions_item *item) {
    const struct lang_tab_resize *r = lang_request_get_tab_resize(item->request);
    if (r == nullptr) {
        sessions_item_error(item, STR("not a TabResize request"));
        return SESSIONS_CMD_ERROR;
    }
    struct sessions_at at;
    if (!sessions_commands_target(core, item, r->target, SESSIONS_TARGET_TAB, &at)) {
        return SESSIONS_CMD_ERROR;
    }
    uint32_t s = at.s;
    uint32_t w = at.t;

    uint32_t adjust = 1;
    if (r->has_adjustment && !tab_cmd_number(item, "adjustment", r->adjustment, 1, INT32_MAX, &adjust)) {
        return SESSIONS_CMD_ERROR;
    }
    const struct sessions_tab *tab = sessions_core_tab(core, w);
    uint32_t sx = tab->sx;
    uint32_t sy = tab->sy;
    if (r->has_width &&
        !tab_cmd_number(item, "width", r->width, SESSIONS_WINDOW_MINIMUM, SESSIONS_WINDOW_MAXIMUM, &sx)) {
        return SESSIONS_CMD_ERROR;
    }
    if (r->has_height &&
        !tab_cmd_number(item, "height", r->height, SESSIONS_WINDOW_MINIMUM, SESSIONS_WINDOW_MAXIMUM, &sy)) {
        return SESSIONS_CMD_ERROR;
    }
    if (r->left) {
        if (sx >= adjust) {
            sx -= adjust;
        }
    } else if (r->right) {
        sx += adjust;
    } else if (r->up) {
        if (sy >= adjust) {
            sy -= adjust;
        }
    } else if (r->down) {
        sy += adjust;
    }
    if (r->largest || r->smallest) {
        int64_t kind = r->largest ? SESSIONS_SIZE_LARGEST : SESSIONS_SIZE_SMALLEST;
        uint32_t xpixel;
        uint32_t ypixel;
        sessions_resize_default_window_size(core, nullptr, s, &w, &kind, &sx, &sy, &xpixel, &ypixel);
    }
    sessions_options_set_number(core, tab_cmd_place(SESSIONS_PLACE_TAB, w), STR("tab-size"), SESSIONS_SIZE_MANUAL);
    struct sessions_tab *t = sessions_core_tab(core, w);
    t->manual_sx = sx;
    t->manual_sy = sy;
    sessions_resize_recalculate_size(core, w, true);
    return SESSIONS_CMD_NORMAL;
}

// --- tab respawn ----------------------------------------------------------------------------------------

static enum sessions_cmd_result tab_cmd_respawn(struct sessions_core *core, struct sessions_item *item) {
    const struct lang_tab_respawn *r = lang_request_get_tab_respawn(item->request);
    if (r == nullptr) {
        sessions_item_error(item, STR("not a TabRespawn request"));
        return SESSIONS_CMD_ERROR;
    }
    struct sessions_at at;
    if (!sessions_commands_target(core, item, r->target, SESSIONS_TARGET_TAB, &at)) {
        return SESSIONS_CMD_ERROR;
    }
    struct error err;
    const uint32_t *client = item->has_client ? &item->client : nullptr;
    if (sessions_tab_respawn(core, client, at.s, at.idx, r->program, r->kill, r->native, &err) != status_ok) {
        sessions_item_error(item, error_text(&err));
        return SESSIONS_CMD_ERROR;
    }
    return SESSIONS_CMD_NORMAL;
}

STATUS enum status sessions_tab_respawn(struct sessions_core *core, const uint32_t *client, uint32_t session,
                                        uint32_t idx, const struct lang_program *program, bool kill, bool native,
                                        struct error *err) {
    uint32_t t;
    if (!tab_cmd_winlink_tab(core, session, idx, &t)) {
        error_set(err, "no tab to respawn");
        return status_failed;
    }
    struct sessions_command_program prog;
    sessions_command_program_from(core->a, program, nullptr, &prog);
    struct sessions_spawn_context sc = sessions_spawn_context(session);
    sc.client = client;
    sc.target_session = &session;
    sc.has_wl = true;
    sc.wl = idx;
    sc.idx = -1;
    sc.flags = SESSIONS_SPAWN_RESPAWN;
    if (kill) {
        sc.flags |= SESSIONS_SPAWN_KILL;
    }
    if (native) {
        sc.flags |= SESSIONS_SPAWN_NATIVE;
    }
    uint32_t wl;
    struct error why;
    enum status ok = tab_cmd_spawn_as(core, "tab respawn", &sc, &prog, &wl, &why);
    sessions_command_program_drop(core->a, &prog);
    if (ok != status_ok) {
        str w = error_text(&why);
        error_set(err, "respawn window failed: %.*s", (int)w.len, w.ptr);
        return status_failed;
    }
    sessions_server_redraw_window(core, t);
    return status_ok;
}

// --- tab reopen -----------------------------------------------------------------------------------------

static enum sessions_cmd_result tab_cmd_reopen(struct sessions_core *core, struct sessions_item *item) {
    const struct lang_tab_reopen *r = lang_request_get_tab_reopen(item->request);
    if (r == nullptr) {
        sessions_item_error(item, STR("not a TabReopen request"));
        return SESSIONS_CMD_ERROR;
    }
    const struct sessions_client *tc =
        item->has_target_client ? sessions_core_client(core, item->target_client) : nullptr;
    bool show = !r->detached && tc != nullptr && tc->has_session;
    struct error err;
    if (sessions_restore_set_reopen(core, item->has_target_client ? &item->target_client : nullptr, show, &err) !=
        status_ok) {
        sessions_item_error(item, error_text(&err));
        return SESSIONS_CMD_ERROR;
    }
    return SESSIONS_CMD_NORMAL;
}

// --- tab and session copy-name ----------------------------------------------------------------------------

// Whether the client's terminal takes a clipboard: started, not a control client, and its
// terminal has Ms.
static bool tab_cmd_has_clipboard(struct sessions_core *core, uint32_t c) {
    const struct sessions_client *cl = sessions_core_client(core, c);
    if (cl == nullptr || sessions_client_has(cl, SESSIONS_CLIENT_CONTROL) || !sessions_client_tty_started(cl)) {
        return false;
    }
    struct sessions_ttyw w;
    return sessions_ttyw_get(core, c, &w) && sessions_ttyw_has(&w, SESSIONS_TTYC_MS);
}

static enum sessions_cmd_result tab_cmd_copy_name(struct sessions_core *core, struct sessions_item *item) {
    const struct lang_target *spec;
    const struct lang_target *client;
    bool tab;
    const struct lang_tab_copy_name *t = lang_request_get_tab_copy_name(item->request);
    const struct lang_session_copy_name *s = lang_request_get_session_copy_name(item->request);
    if (t != nullptr) {
        spec = t->target;
        client = t->client;
        tab = true;
    } else if (s != nullptr) {
        spec = s->target;
        client = s->client;
        tab = false;
    } else {
        sessions_item_error(item, STR("not a TabCopyName request"));
        return SESSIONS_CMD_ERROR;
    }
    struct sessions_found found;
    if (!sessions_commands_target_found(core, item, spec, tab ? SESSIONS_TARGET_TAB : SESSIONS_TARGET_SESSION,
                                        &found)) {
        return SESSIONS_CMD_ERROR;
    }
    // -c names the client (CMD_CLIENT_CFLAG).
    uint32_t tc;
    if (!sessions_find_client(core, item, client, false, &tc)) {
        return SESSIONS_CMD_ERROR;
    }
    item->has_target_client = true;
    item->target_client = tc;

    str name = STR("");
    if (tab) {
        const struct sessions_tab *w = found.has_tab ? sessions_core_tab(core, found.tab) : nullptr;
        if (w != nullptr) {
            name = buf_str(&w->name);
        }
    } else {
        const struct sessions_session *ss = found.has_session ? sessions_core_session(core, found.session) : nullptr;
        if (ss != nullptr) {
            name = buf_str(&ss->name);
        }
    }
    if (name.len == 0) {
        sessions_item_error(item, STR("no name to copy"));
        return SESSIONS_CMD_ERROR;
    }
    if (!tab_cmd_has_clipboard(core, tc)) {
        str cname = tab_cmd_client_name(core, tc);
        sessions_item_errorf(item, "%.*s's terminal has no clipboard", (int)cname.len, cname.ptr);
        return SESSIONS_CMD_ERROR;
    }
    // The name is copied before the paste buffers change.
    struct buf copy;
    buf_init(&copy, core->a);
    buf_put(&copy, name);
    struct error err;
    if (sessions_paste_set(core, buf_str(&copy), nullptr, &err) != status_ok) {
        buf_drop(&copy);
        sessions_item_error(item, error_text(&err));
        return SESSIONS_CMD_ERROR;
    }
    struct sessions_ttyw w;
    if (sessions_ttyw_get(core, tc, &w)) {
        sessions_ttyw_set_selection(&w, STR(""), buf_str(&copy));
    }
    buf_drop(&copy);
    return SESSIONS_CMD_NORMAL;
}

// --- tab toggle-single ----------------------------------------------------------------------------------

static enum sessions_cmd_result tab_cmd_toggle_single(struct sessions_core *core, struct sessions_item *item) {
    (void)item;
    str name = STR("status-single-tab");
    struct sessions_place place = tab_cmd_place(SESSIONS_PLACE_GLOBAL_SESSION, 0);
    bool on = sessions_options_get_number(core, place, name) != 0;
    sessions_options_set_number(core, place, name, on ? 0 : 1);
    sessions_options_push_changes(core, name);
    return SESSIONS_CMD_NORMAL;
}

// --- pane list, tab list ----------------------------------------------------------------------------------

static const char *const tab_cmd_list_panes_templates[3] = {
    "#{pane_index}: [#{pane_width}x#{pane_height}] [history #{history_size}/#{history_limit}, #{history_bytes} "
    "bytes] #{pane_id}#{?pane_active, (active),}#{?pane_dead, (dead),}",
    "#{tab_index}.#{pane_index}: [#{pane_width}x#{pane_height}] [history #{history_size}/#{history_limit}, "
    "#{history_bytes} bytes] #{pane_id}#{?pane_active, (active),}#{?pane_dead, (dead),}",
    "#{session_name}:#{tab_index}.#{pane_index}: [#{pane_width}x#{pane_height}] [history "
    "#{history_size}/#{history_limit}, #{history_bytes} bytes] #{pane_id}#{?pane_active, (active),}#{?pane_dead, "
    "(dead),}",
};
#define TAB_CMD_LIST_WINDOWS_TEMPLATE                                                                                \
    "#{tab_index}: #{tab_name}#{tab_raw_flags} (#{tab_panes} panes) [#{tab_width}x#{tab_height}] [layout "             \
    "#{tab_layout}] #{tab_id}#{?tab_active, (active),}"
#define TAB_CMD_LIST_WINDOWS_WITH_SESSION_TEMPLATE                                                                   \
    "#{session_name}:#{tab_index}: #{tab_name}#{tab_raw_flags} (#{tab_panes} panes) [#{tab_width}x#{tab_height}] "

// What a list command shows each object with.
struct tab_cmd_list {
    const struct lang_list *r;
    bool has_c;
    uint32_t c;
    // A tool's records, nullptr to print.
    struct lang_answer *records;
    str template;
    // The objects listed (#{line}).
    size_t count;
};

static void tab_cmd_expand_line(const struct sessions_core *core, const struct sessions_format_context *ctx,
                                size_t line, str fmt, struct buf *out) {
    char number[24];
    int n = snprintf(number, sizeof number, "%zu", line);
    struct sessions_format_extra extra = {.key = STR("line"), .value = {number, (size_t)n}};
    sessions_format_expand_with(core, ctx, &extra, 1, fmt, out);
}

// One object a list command shows.
static void tab_cmd_list_one(const struct sessions_core *core, struct sessions_item *item,
                             const struct tab_cmd_list *l, uint32_t s, uint32_t w, const uint32_t *p) {
    struct sessions_format_context ctx = {.has_client = l->has_c,
                                          .client = l->c,
                                          .has_session = true,
                                          .session = s,
                                          .has_tab = true,
                                          .tab = w,
                                          .has_pane = p != nullptr,
                                          .pane = p == nullptr ? 0 : *p};
    struct buf text;
    buf_init(&text, core->a);
    if (l->r->has_filter) {
        tab_cmd_expand_line(core, &ctx, l->count, l->r->filter, &text);
        bool keep = sessions_format_is_true(buf_str(&text));
        buf_clear(&text);
        if (!keep) {
            buf_drop(&text);
            return;
        }
    }
    if (l->records != nullptr) {
        // A tool's List.
        const struct sessions_session *ss = sessions_core_session(core, s);
        struct sessions_winlink_ref wl = {.session = s};
        bool has_wl = ss != nullptr && sessions_winlink_find_by_tab(ss, w, &wl.idx);
        struct sessions_format_tree ft;
        sessions_format_tree_init_defaults(&ft, core, nullptr, l->has_c ? &l->c : nullptr, &s,
                                           has_wl ? &wl : nullptr, p);
        struct sessions_answer_fields fields;
        sessions_format_answer_fields(&ft, &fields);
        struct lang_record *record = sessions_answer_record_of(core->a, &fields, l->r->fields.items, l->r->fields.len);
        sessions_answer_add_record(core->a, l->records, record);
        sessions_format_tree_drop(&ft);
    } else {
        tab_cmd_expand_line(core, &ctx, l->count, l->template, &text);
        sessions_item_print(item, buf_str(&text));
    }
    buf_drop(&text);
}

// A winlink's panes listed, with the template of its kind.
static void tab_cmd_list_panes_of(const struct sessions_core *core, struct sessions_item *item,
                                  struct tab_cmd_list *l, const struct sessions_sort_criteria *crit, uint32_t s,
                                  uint32_t idx, size_t kind) {
    uint32_t w;
    if (!tab_cmd_winlink_tab(core, s, idx, &w)) {
        return;
    }
    l->template = l->r->has_format ? l->r->format : str_from(tab_cmd_list_panes_templates[kind]);
    struct sessions_id_list panes = sessions_sort_panes_tab(core, w, crit);
    l->count = panes.len;
    for (size_t i = 0; i < panes.len; i++) {
        tab_cmd_list_one(core, item, l, s, w, &panes.items[i]);
    }
    sessions_id_list_drop(core->a, &panes);
}

static enum sessions_cmd_result tab_cmd_list(struct sessions_core *core, struct sessions_item *item) {
    const struct lang_list *r = lang_request_get_list(item->request);
    if (r == nullptr) {
        sessions_item_error(item, STR("not a List request"));
        return SESSIONS_CMD_ERROR;
    }
    bool panes = r->kind == lang_list_panes;
    struct sessions_found found;
    if (!sessions_commands_target_found(core, item, r->target, panes ? SESSIONS_TARGET_TAB : SESSIONS_TARGET_SESSION,
                                        &found) ||
        !found.has_session) {
        return SESSIONS_CMD_ERROR;
    }
    struct tab_cmd_list l = {.r = r, .has_c = item->has_client, .c = item->client};
    if (sessions_item_answer_wanted(item)) {
        l.records = sessions_answer_records(core->a);
    }
    struct sessions_sort_criteria crit =
        sessions_sort_criteria(sessions_sort_order_from_string(r->order.len == 0 ? nullptr : &r->order), r->reverse);
    bool all = r->scope == lang_list_scope_all;

    if (panes) {
        if (all) {
            for (size_t i = 0; i < vt_map_count(&core->sessions); i++) {
                const struct sessions_core_session_entry *se = vt_map_at(&core->sessions, i);
                for (size_t k = 0; k < vt_map_count(&se->session->tabs); k++) {
                    const struct sessions_winlink *wl = vt_map_at(&se->session->tabs, k);
                    tab_cmd_list_panes_of(core, item, &l, &crit, se->id, wl->idx, 2);
                }
            }
        } else if (r->scope == lang_list_scope_session) {
            const struct sessions_session *ss = sessions_core_session(core, found.session);
            for (size_t k = 0; ss != nullptr && k < vt_map_count(&ss->tabs); k++) {
                const struct sessions_winlink *wl = vt_map_at(&ss->tabs, k);
                tab_cmd_list_panes_of(core, item, &l, &crit, found.session, wl->idx, 1);
            }
        } else if (found.has_tab_index) {
            tab_cmd_list_panes_of(core, item, &l, &crit, found.session, found.tab_index, 0);
        }
    } else {
        size_t count = 0;
        struct sessions_winlink_ref *wls = all ? sessions_sort_winlinks(core, &crit, &count)
                                               : sessions_sort_winlinks_session(core, found.session, &crit, &count);
        const char *template = all ? TAB_CMD_LIST_WINDOWS_WITH_SESSION_TEMPLATE : TAB_CMD_LIST_WINDOWS_TEMPLATE;
        l.template = r->has_format ? r->format : str_from(template);
        l.count = count;
        for (size_t i = 0; i < count; i++) {
            uint32_t w;
            if (tab_cmd_winlink_tab(core, wls[i].session, wls[i].idx, &w)) {
                tab_cmd_list_one(core, item, &l, wls[i].session, w, nullptr);
            }
        }
        if (wls != nullptr) {
            ALLOC_DROP(core->a, wls, count);
        }
    }
    if (l.records != nullptr) {
        sessions_item_answer(item, l.records);
    }
    return SESSIONS_CMD_NORMAL;
}

// --- The entries -----------------------------------------------------------------------------------------

const struct sessions_command_entry sessions_cmd_tab_new = {
    .piece = "sessions",
    .noun = "tab",
    .verb = "new",
    .old_name = "new-window",
    .alias = "neww",
    .usage = "[-abdkNPRS] [-c start-directory] [-e environment] [-F format] [-M app-name] [-n window-name] [-o "
             "option=value] [-t target-window] [-W target-client] [shell-command [argument ...]]",
    .target = SESSIONS_TARGET_TAB_INDEX,
    .flags = SESSIONS_COMMAND_WAITS_RESTORE,
    .exec = tab_cmd_new,
};

const struct sessions_command_entry sessions_cmd_tab_kill = {
    .piece = "sessions",
    .noun = "tab",
    .verb = "kill",
    .old_name = "kill-window",
    .alias = "killw",
    .usage = "[-a] [-t target-window]",
    .target = SESSIONS_TARGET_TAB,
    .exec = tab_cmd_kill,
};

const struct sessions_command_entry sessions_cmd_tab_unlink = {
    .piece = "sessions",
    .noun = "tab",
    .verb = "unlink",
    .old_name = "unlink-window",
    .alias = "unlinkw",
    .usage = "[-k] [-t target-window]",
    .target = SESSIONS_TARGET_TAB,
    .exec = tab_cmd_unlink,
};

const struct sessions_command_entry sessions_cmd_tab_select = {
    .piece = "sessions",
    .noun = "tab",
    .verb = "select",
    .old_name = "select-window",
    .alias = "selectw",
    .usage = "[-lnpT] [-t target-window]",
    .target = SESSIONS_TARGET_TAB,
    .exec = tab_cmd_select,
};

const struct sessions_command_entry sessions_cmd_tab_next = {
    .piece = "sessions",
    .noun = "tab",
    .verb = "next",
    .old_name = "next-window",
    .alias = "next",
    .usage = "[-a] [-t target-session]",
    .target = SESSIONS_TARGET_SESSION,
    .exec = tab_cmd_select,
};

const struct sessions_command_entry sessions_cmd_tab_previous = {
    .piece = "sessions",
    .noun = "tab",
    .verb = "previous",
    .old_name = "previous-window",
    .alias = "prev",
    .usage = "[-a] [-t target-session]",
    .target = SESSIONS_TARGET_SESSION,
    .exec = tab_cmd_select,
};

const struct sessions_command_entry sessions_cmd_tab_last = {
    .piece = "sessions",
    .noun = "tab",
    .verb = "last",
    .old_name = "last-window",
    .alias = "last",
    .usage = "[-t target-session]",
    .target = SESSIONS_TARGET_SESSION,
    .exec = tab_cmd_select,
};

const struct sessions_command_entry sessions_cmd_tab_move = {
    .piece = "sessions",
    .noun = "tab",
    .verb = "move",
    .old_name = "move-window",
    .alias = "movew",
    .usage = "[-abdkr] [-s src-window] [-t dst-window]",
    .target = SESSIONS_TARGET_NONE,
    .exec = tab_cmd_move,
};

const struct sessions_command_entry sessions_cmd_tab_link = {
    .piece = "sessions",
    .noun = "tab",
    .verb = "link",
    .old_name = "link-window",
    .alias = "linkw",
    .usage = "[-abdk] [-s src-window] [-t dst-window]",
    .target = SESSIONS_TARGET_NONE,
    .exec = tab_cmd_move,
};

const struct sessions_command_entry sessions_cmd_tab_swap = {
    .piece = "sessions",
    .noun = "tab",
    .verb = "swap",
    .old_name = "swap-window",
    .alias = "swapw",
    .usage = "[-d] [-s src-window] [-t dst-window]",
    .target = SESSIONS_TARGET_TAB,
    .exec = tab_cmd_swap,
};

const struct sessions_command_entry sessions_cmd_tab_rename = {
    .piece = "sessions",
    .noun = "tab",
    .verb = "rename",
    .old_name = "rename-window",
    .alias = "renamew",
    .usage = "[-t target-window] new-name",
    .target = SESSIONS_TARGET_TAB,
    .flags = SESSIONS_COMMAND_AFTER_HOOK,
    .exec = tab_cmd_rename,
};

const struct sessions_command_entry sessions_cmd_tab_rotate = {
    .piece = "sessions",
    .noun = "tab",
    .verb = "rotate",
    .old_name = "rotate-window",
    .alias = "rotatew",
    .usage = "[-DUZ] [-t target-window]",
    .target = SESSIONS_TARGET_TAB,
    .exec = tab_cmd_rotate,
};

const struct sessions_command_entry sessions_cmd_tab_resize = {
    .piece = "sessions",
    .noun = "tab",
    .verb = "resize",
    .old_name = "resize-window",
    .alias = "resizew",
    .usage = "[-aADLRU] [-x width] [-y height] [-t target-window] [adjustment]",
    .target = SESSIONS_TARGET_TAB,
    .flags = SESSIONS_COMMAND_AFTER_HOOK,
    .exec = tab_cmd_resize,
};

const struct sessions_command_entry sessions_cmd_tab_respawn = {
    .piece = "sessions",
    .noun = "tab",
    .verb = "respawn",
    .old_name = "respawn-window",
    .alias = "respawnw",
    .usage = "[-kN] [-c start-directory] [-e environment] [-t target-window] [shell-command [argument ...]]",
    .target = SESSIONS_TARGET_TAB,
    .exec = tab_cmd_respawn,
};

const struct sessions_command_entry sessions_cmd_tab_reopen = {
    .piece = "sessions",
    .noun = "tab",
    .verb = "reopen",
    .old_name = "reopen-window",
    .usage = "[-d]",
    .target = SESSIONS_TARGET_NONE,
    .flags = SESSIONS_COMMAND_WAITS_RESTORE,
    .exec = tab_cmd_reopen,
};

const struct sessions_command_entry sessions_cmd_tab_copy_name = {
    .piece = "sessions",
    .noun = "tab",
    .verb = "copy-name",
    .old_name = "copy-window-name-to-clipboard",
    .usage = "[-c target-client] [-t target-window]",
    .target = SESSIONS_TARGET_TAB,
    .flags = SESSIONS_COMMAND_AFTER_HOOK | SESSIONS_COMMAND_CLIENT_CFLAG,
    .exec = tab_cmd_copy_name,
};

const struct sessions_command_entry sessions_cmd_session_copy_name = {
    .piece = "sessions",
    .noun = "session",
    .verb = "copy-name",
    .old_name = "copy-session-name-to-clipboard",
    .usage = "[-c target-client] [-t target-session]",
    .target = SESSIONS_TARGET_SESSION,
    .flags = SESSIONS_COMMAND_AFTER_HOOK | SESSIONS_COMMAND_CLIENT_CFLAG,
    .exec = tab_cmd_copy_name,
};

const struct sessions_command_entry sessions_cmd_tab_toggle_single = {
    .piece = "sessions",
    .noun = "tab",
    .verb = "toggle-single",
    .old_name = "toggle-single-window",
    .usage = "",
    .target = SESSIONS_TARGET_NONE,
    .flags = SESSIONS_COMMAND_AFTER_HOOK,
    .exec = tab_cmd_toggle_single,
};

const struct sessions_command_entry sessions_cmd_tab_list = {
    .piece = "sessions",
    .noun = "tab",
    .verb = "list",
    .old_name = "list-windows",
    .alias = "lsw",
    .usage = "[-ar] [-F format] [-f filter] [-O order][-t target-session]",
    .target = SESSIONS_TARGET_SESSION,
    .flags = SESSIONS_COMMAND_AFTER_HOOK,
    .exec = tab_cmd_list,
};

const struct sessions_command_entry sessions_cmd_pane_list = {
    .piece = "sessions",
    .noun = "pane",
    .verb = "list",
    .old_name = "list-panes",
    .alias = "lsp",
    .usage = "[-asr] [-F format] [-f filter] [-O order][-t target-window]",
    .target = SESSIONS_TARGET_TAB,
    .flags = SESSIONS_COMMAND_AFTER_HOOK,
    .exec = tab_cmd_list,
};

const struct sessions_command_entry *const sessions_cmd_tab_entries[] = {
    &sessions_cmd_tab_new,       &sessions_cmd_tab_kill,      &sessions_cmd_tab_unlink,
    &sessions_cmd_tab_select,    &sessions_cmd_tab_next,      &sessions_cmd_tab_previous,
    &sessions_cmd_tab_last,      &sessions_cmd_tab_move,      &sessions_cmd_tab_link,
    &sessions_cmd_tab_swap,      &sessions_cmd_tab_rename,    &sessions_cmd_tab_rotate,
    &sessions_cmd_tab_resize,    &sessions_cmd_tab_respawn,   &sessions_cmd_tab_reopen,
    &sessions_cmd_tab_copy_name, &sessions_cmd_session_copy_name, &sessions_cmd_tab_toggle_single,
    &sessions_cmd_tab_list,      &sessions_cmd_pane_list,
};
const size_t sessions_cmd_tab_entries_count = sizeof sessions_cmd_tab_entries / sizeof sessions_cmd_tab_entries[0];
