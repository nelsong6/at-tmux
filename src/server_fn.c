// server-fn.c: marking clients for redraw, locking, killing and closing panes, tabs and sessions,
// linking tabs, and what a pane's program's end does to it (server.h).
//
// From tmux's server-fn.c:
// Copyright (c) 2007 Nicholas Marriott <nicholas.marriott@gmail.com>
// ISC licence: see COPYING.
#include "sessions/server.h"

#include "sessions/client.h"
#include "sessions/command.h"
#include "sessions/commands.h"
#include "sessions/core.h"
#include "sessions/events.h"
#include "sessions/format.h"
#include "sessions/ids.h"
#include "sessions/input.h"
#include "sessions/layout.h"
#include "sessions/log.h"
#include "sessions/menus.h"
#include "sessions/native.h"
#include "sessions/status.h"
#include "sessions/notify.h"
#include "sessions/objects.h"
#include "sessions/pane.h"
#include "sessions/proto.h"
#include "sessions/resize.h"
#include "vt/screen.h"
#include "sessions/session.h"
#include "sessions/sort.h"
#include "sessions/spawn.h"
#include "sessions/tab.h"
#include "sessions/tty.h"

#include "platform/core.h"
#include "platform/pty.h"

static struct sessions_client *fn_client_at(const struct sessions_core *core, size_t i) {
    const struct sessions_core_client_entry *e = vt_map_at(&core->clients, i);
    return e->client;
}

// The clients on a session, appended to out.
static void fn_clients_on(const struct sessions_core *core, uint32_t s, struct sessions_id_list *out) {
    for (size_t i = 0; i < vt_map_count(&core->clients); i++) {
        const struct sessions_client *c = fn_client_at(core, i);
        if (c->has_session && c->session == s) {
            sessions_id_list_push(core->a, out, c->id);
        }
    }
}

// The sessions of a session's group, or itself (session_group_contains), appended to out.
static void fn_group_of(const struct sessions_core *core, uint32_t s, struct sessions_id_list *out) {
    for (size_t i = 0; i < vt_map_count(&core->objects->groups); i++) {
        const struct sessions_session_group *g = vt_map_at(&core->objects->groups, i);
        if (sessions_id_list_contains(&g->members, s)) {
            for (size_t j = 0; j < g->members.len; j++) {
                sessions_id_list_push(core->a, out, g->members.items[j]);
            }
            return;
        }
    }
    sessions_id_list_push(core->a, out, s);
}

// Whether a session is in a group.
static bool fn_grouped(const struct sessions_core *core, uint32_t s) {
    for (size_t i = 0; i < vt_map_count(&core->objects->groups); i++) {
        const struct sessions_session_group *g = vt_map_at(&core->objects->groups, i);
        if (sessions_id_list_contains(&g->members, s)) {
            return true;
        }
    }
    return false;
}

// The sessions there are now, appended to out.
static void fn_sessions(const struct sessions_core *core, struct sessions_id_list *out) {
    for (size_t i = 0; i < vt_map_count(&core->sessions); i++) {
        const struct sessions_core_session_entry *e = vt_map_at(&core->sessions, i);
        sessions_id_list_push(core->a, out, e->id);
    }
}

void sessions_server_redraw_client(struct sessions_core *core, uint32_t client) {
    struct sessions_client *c = sessions_core_client(core, client);
    if (c != nullptr) {
        c->flags |= SESSIONS_CLIENT_ALLREDRAWFLAGS;
    }
}

void sessions_server_status_client(struct sessions_core *core, uint32_t client) {
    struct sessions_client *c = sessions_core_client(core, client);
    if (c != nullptr) {
        c->flags |= SESSIONS_CLIENT_REDRAWSTATUS;
    }
}

void sessions_server_redraw_session(struct sessions_core *core, uint32_t session) {
    for (size_t i = 0; i < vt_map_count(&core->clients); i++) {
        struct sessions_client *c = fn_client_at(core, i);
        if (c->has_session && c->session == session) {
            c->flags |= SESSIONS_CLIENT_ALLREDRAWFLAGS;
        }
    }
}

void sessions_server_redraw_session_group(struct sessions_core *core, uint32_t session) {
    struct sessions_id_list group = {0};
    fn_group_of(core, session, &group);
    for (size_t i = 0; i < group.len; i++) {
        sessions_server_redraw_session(core, group.items[i]);
    }
    sessions_id_list_drop(core->a, &group);
}

void sessions_server_status_session(struct sessions_core *core, uint32_t session) {
    for (size_t i = 0; i < vt_map_count(&core->clients); i++) {
        struct sessions_client *c = fn_client_at(core, i);
        if (c->has_session && c->session == session) {
            c->flags |= SESSIONS_CLIENT_REDRAWSTATUS;
        }
    }
}

void sessions_server_status_session_group(struct sessions_core *core, uint32_t session) {
    struct sessions_id_list group = {0};
    fn_group_of(core, session, &group);
    for (size_t i = 0; i < group.len; i++) {
        sessions_server_status_session(core, group.items[i]);
    }
    sessions_id_list_drop(core->a, &group);
}

// Whether a client's current tab is tab.
static bool fn_shows(const struct sessions_core *core, const struct sessions_client *c, uint32_t tab) {
    if (!c->has_session) {
        return false;
    }
    const struct sessions_session *s = sessions_core_session(core, c->session);
    uint32_t current;
    return s != nullptr && sessions_session_current_tab(s, &current) && current == tab;
}

void sessions_server_redraw_window(struct sessions_core *core, uint32_t tab) {
    for (size_t i = 0; i < vt_map_count(&core->clients); i++) {
        struct sessions_client *c = fn_client_at(core, i);
        if (fn_shows(core, c, tab)) {
            c->flags |= SESSIONS_CLIENT_ALLREDRAWFLAGS;
        }
    }
}

void sessions_server_redraw_window_borders(struct sessions_core *core, uint32_t tab) {
    for (size_t i = 0; i < vt_map_count(&core->clients); i++) {
        struct sessions_client *c = fn_client_at(core, i);
        if (fn_shows(core, c, tab)) {
            c->flags |= SESSIONS_CLIENT_REDRAWBORDERS;
        }
    }
}

void sessions_server_status_window(struct sessions_core *core, uint32_t tab) {
    for (size_t i = 0; i < vt_map_count(&core->sessions); i++) {
        const struct sessions_core_session_entry *e = vt_map_at(&core->sessions, i);
        if (sessions_session_has(core, e->id, tab)) {
            sessions_server_status_session(core, e->id);
        }
    }
}

void sessions_server_lock(struct sessions_core *core) {
    struct sessions_id_list cs = {0};
    for (size_t i = 0; i < vt_map_count(&core->clients); i++) {
        const struct sessions_client *c = fn_client_at(core, i);
        if (c->has_session) {
            sessions_id_list_push(core->a, &cs, c->id);
        }
    }
    for (size_t i = 0; i < cs.len; i++) {
        sessions_server_lock_client(core, cs.items[i]);
    }
    sessions_id_list_drop(core->a, &cs);
}

void sessions_server_lock_session(struct sessions_core *core, uint32_t session) {
    struct sessions_id_list cs = {0};
    fn_clients_on(core, session, &cs);
    for (size_t i = 0; i < cs.len; i++) {
        sessions_server_lock_client(core, cs.items[i]);
    }
    sessions_id_list_drop(core->a, &cs);
}

void sessions_server_lock_client(struct sessions_core *core, uint32_t client) {
    struct sessions_client *c = sessions_core_client(core, client);
    if (c == nullptr || (c->flags & (SESSIONS_CLIENT_CONTROL | SESSIONS_CLIENT_SUSPENDED)) != 0 ||
        !c->has_session) {
        return;
    }
    uint32_t s = c->session;
    str cmd = sessions_opts_session_string(core, &s, STR("lock-command"));
    if (cmd.len == 0 || cmd.len + 1 > SESSIONS_PROTO_MAX_IMSGSIZE - SESSIONS_PROTO_HEADER) {
        return;
    }
    struct buf payload;
    buf_init(&payload, core->a);
    buf_put(&payload, cmd);
    buf_put(&payload, (str){.ptr = "", .len = 1});
    sessions_tty_lock_screen(core, client);
    c = sessions_core_client(core, client);
    if (c != nullptr) {
        c->flags |= SESSIONS_CLIENT_SUSPENDED;
        (void)sessions_client_send(c, SESSIONS_MSG_LOCK, buf_str(&payload));
    }
    buf_drop(&payload);
}

// A pane removed from its tab, its clients and layout told (server_kill_pane's and
// server_destroy_pane's common end).
static void fn_remove_pane(struct sessions_core *core, uint32_t tab, uint32_t pane) {
    sessions_server_unzoom_window(core, tab);
    sessions_server_client_remove_pane(core, pane);
    sessions_layout_close_pane(core, pane);
    sessions_tab_remove_pane(core, tab, pane);
}

void sessions_server_kill_pane(struct sessions_core *core, uint32_t pane) {
    const struct sessions_pane *p = sessions_core_pane(core, pane);
    if (p == nullptr) {
        return;
    }
    uint32_t w = p->tab;
    const struct sessions_tab *t = sessions_core_tab(core, w);
    if (t != nullptr && t->panes.len == 1) {
        sessions_server_kill_window(core, w, true);
        sessions_resize_recalculate_sizes(core);
    } else {
        fn_remove_pane(core, w, pane);
        sessions_server_redraw_window(core, w);
    }
}

// A session's index for a tab; false when it doesn't have it.
static bool fn_index_of(const struct sessions_core *core, uint32_t s, uint32_t tab, uint32_t *idx) {
    const struct sessions_session *ss = sessions_core_session(core, s);
    if (ss == nullptr) {
        return false;
    }
    for (size_t i = 0; i < vt_map_count(&ss->tabs); i++) {
        const struct sessions_winlink *wl = vt_map_at(&ss->tabs, i);
        if (wl->tab == tab) {
            *idx = wl->idx;
            return true;
        }
    }
    return false;
}

static void fn_destroy_session_group(struct sessions_core *core, uint32_t session) {
    struct sessions_id_list group = {0};
    fn_group_of(core, session, &group);
    for (size_t i = 0; i < group.len; i++) {
        sessions_server_destroy_session(core, group.items[i]);
        sessions_session_destroy(core, group.items[i], true, "server_destroy_session_group");
    }
    sessions_id_list_drop(core->a, &group);
}

void sessions_server_kill_window(struct sessions_core *core, uint32_t tab, bool renumber) {
    struct sessions_id_list sessions = {0};
    fn_sessions(core, &sessions);
    for (size_t i = 0; i < sessions.len; i++) {
        uint32_t s = sessions.items[i];
        if (!sessions_session_has(core, s, tab)) {
            continue;
        }
        sessions_server_unzoom_window(core, tab);
        uint32_t idx;
        while (fn_index_of(core, s, tab, &idx)) {
            if (sessions_session_detach(core, s, idx)) {
                fn_destroy_session_group(core, s);
                break;
            }
            sessions_server_redraw_session_group(core, s);
        }
        if (renumber && sessions_core_session(core, s) != nullptr) {
            sessions_server_renumber_session(core, s);
        }
    }
    sessions_id_list_drop(core->a, &sessions);
    sessions_resize_recalculate_sizes(core);
}

void sessions_server_close_pane(struct sessions_core *core, uint32_t pane) {
    struct sessions_pane *p = sessions_core_pane(core, pane);
    if (p == nullptr || (p->flags & SESSIONS_PANE_CLOSING) != 0) {
        return;
    }
    if (sessions_menus_close(core, pane)) {
        return; // what is up in it goes first
    }
#ifdef _WIN32
    if ((p->flags & SESSIONS_PANE_EXITED) == 0 && p->pty != nullptr) {
        platform_pty_close(p->pty);
        p->flags |= SESSIONS_PANE_CLOSING;
        return;
    }
#endif
    if (sessions_native_close(core, pane)) {
        return;
    }
    sessions_server_kill_pane(core, pane);
}

// How long a message to a tab stays, unless a key comes first.
#define FN_TELL_MS 6000

void sessions_server_tell_window(struct sessions_core *core, uint32_t tab, str text) {
    struct sessions_id_list clients = {0};
    for (size_t i = 0; i < vt_map_count(&core->clients); i++) {
        const struct sessions_client *c = fn_client_at(core, i);
        if (fn_shows(core, c, tab)) {
            sessions_id_list_push(core->a, &clients, c->id);
        }
    }
    for (size_t i = 0; i < clients.len; i++) {
        sessions_status_message_set_for(core, &clients.items[i], FN_TELL_MS, true, false, false, text);
    }
    sessions_id_list_drop(core->a, &clients);
}

void sessions_server_close_window(struct sessions_core *core, uint32_t tab) {
    sessions_tab_add_ref(core, tab, "server");
    const struct sessions_tab *t = sessions_core_tab(core, tab);
    struct sessions_id_list panes = {0};
    if (t != nullptr) {
        panes = sessions_id_list_copy(core->a, &t->panes);
    }
    for (size_t i = 0; i < panes.len; i++) {
        if (sessions_core_pane(core, panes.items[i]) != nullptr) {
            sessions_server_close_pane(core, panes.items[i]);
        }
    }
    sessions_id_list_drop(core->a, &panes);
    sessions_tab_remove_ref(core, tab, "server");
}

void sessions_server_close_session(struct sessions_core *core, uint32_t session) {
    struct sessions_id_list group = {0};
    fn_group_of(core, session, &group);
    size_t n = group.len;
    sessions_id_list_drop(core->a, &group);
    if (n > 1) {
        sessions_server_destroy_session(core, session);
        sessions_session_destroy(core, session, true, "server_close_session");
        return;
    }
    struct sessions_session *ss = sessions_core_session(core, session);
    if (ss == nullptr) {
        return;
    }
    ss->flags |= SESSIONS_SESSION_CLOSING;
    size_t count = vt_map_count(&ss->tabs);
    struct sessions_winlink *links = ALLOC_ZEROED(core->a, struct sessions_winlink, count == 0 ? 1 : count);
    for (size_t i = 0; i < count; i++) {
        links[i] = *(const struct sessions_winlink *)vt_map_at(&ss->tabs, i);
    }
    for (size_t i = 0; i < count; i++) {
        ss = sessions_core_session(core, session);
        if (ss == nullptr || sessions_session_winlink(ss, links[i].idx) == nullptr) {
            continue;
        }
        if (sessions_session_is_linked(core, session, links[i].tab)) {
            sessions_server_unlink_window(core, session, links[i].idx);
        } else {
            sessions_server_close_window(core, links[i].tab);
        }
    }
    ALLOC_DROP(core->a, links, count == 0 ? 1 : count);
}

void sessions_server_renumber_session(struct sessions_core *core, uint32_t session) {
    if (sessions_opts_session_number(core, &session, STR("renumber-tabs")) == 0) {
        return;
    }
    struct sessions_id_list group = {0};
    fn_group_of(core, session, &group);
    for (size_t i = 0; i < group.len; i++) {
        sessions_session_renumber_windows(core, group.items[i]);
    }
    sessions_id_list_drop(core->a, &group);
}

void sessions_server_renumber_all(struct sessions_core *core) {
    struct sessions_id_list sessions = {0};
    fn_sessions(core, &sessions);
    for (size_t i = 0; i < sessions.len; i++) {
        sessions_server_renumber_session(core, sessions.items[i]);
    }
    sessions_id_list_drop(core->a, &sessions);
}

// What is at the destination index goes, unless it is the tab itself; true when it was the
// session's current one (link_window with kill).
STATUS static enum status fn_link_clear(struct sessions_core *core, uint32_t w, uint32_t dst, int32_t dst_idx,
                                        bool kill, bool *select, struct error *err) {
    struct sessions_session *ds = sessions_core_session(core, dst);
    struct sessions_winlink *wl = ds != nullptr ? sessions_session_winlink(ds, (uint32_t)dst_idx) : nullptr;
    if (wl == nullptr) {
        return status_ok;
    }
    uint32_t existing = wl->tab;
    if (existing == w) {
        error_set(err, "same index: %d", dst_idx);
        return status_failed;
    }
    if (!kill) {
        return status_ok;
    }
    // Not session_detach, which would destroy the session if this empties it.
    sessions_notify_session_tab(core, "tab-unlinked", dst, existing);
    ds = sessions_core_session(core, dst);
    if (ds == nullptr) {
        return status_ok;
    }
    bool was_current = ds->has_current && ds->current == (uint32_t)dst_idx;
    wl = sessions_session_winlink(ds, (uint32_t)dst_idx);
    if (wl != nullptr) {
        wl->flags &= ~SESSIONS_WINLINK_ALERTFLAGS;
    }
    sessions_id_list_remove(&ds->last, (uint32_t)dst_idx);
    sessions_winlink_remove(core, dst, (uint32_t)dst_idx);
    if (was_current) {
        *select = true;
        ds = sessions_core_session(core, dst);
        if (ds != nullptr) {
            ds->has_current = false;
        }
    }
    return status_ok;
}

STATUS enum status sessions_server_link_window(struct sessions_core *core, uint32_t src, uint32_t src_idx, uint32_t dst,
                                               int32_t dst_idx, bool kill, bool select, struct error *err) {
    struct sessions_id_list sg = {0};
    fn_group_of(core, src, &sg);
    bool grouped = src != dst && sg.len > 1 && sessions_id_list_contains(&sg, dst);
    sessions_id_list_drop(core->a, &sg);
    if (grouped) {
        error_set(err, "sessions are grouped");
        return status_failed;
    }
    const struct sessions_session *ss = sessions_core_session(core, src);
    const struct sessions_winlink *swl = ss != nullptr ? sessions_session_winlink(ss, src_idx) : nullptr;
    if (swl == nullptr) {
        error_set(err, "no tab");
        return status_failed;
    }
    uint32_t w = swl->tab;
    if (dst_idx != -1 && fn_link_clear(core, w, dst, dst_idx, kill, &select, err) != status_ok) {
        return status_failed;
    }
    int32_t idx = dst_idx;
    if (dst_idx == -1) {
        idx = -1 - (int32_t)sessions_opts_session_number(core, &dst, STR("base-index"));
    }
    uint32_t new_idx;
    if (sessions_session_attach(core, dst, w, idx, &new_idx, err) != status_ok) {
        return status_failed;
    }
    struct sessions_server_marked *m = &core->server->marked;
    if (core->server->has_marked && m->session == src && m->index == src_idx) {
        m->session = dst;
        m->index = new_idx;
    }
    if (select) {
        (void)sessions_session_select(core, dst, new_idx);
    }
    sessions_server_redraw_session_group(core, dst);
    return status_ok;
}

void sessions_server_unlink_window(struct sessions_core *core, uint32_t session, uint32_t idx) {
    if (sessions_session_detach(core, session, idx)) {
        fn_destroy_session_group(core, session);
    } else {
        sessions_server_redraw_session_group(core, session);
    }
}

uint32_t sessions_server_dead_line(const uint32_t *lengths, size_t count) {
    size_t y = count;
    while (y > 0 && lengths[y - 1] == 0) {
        y--;
    }
    return (uint32_t)y;
}

// The line below remain-on-exit's when an exit 75 isn't relaunched.
#define FN_RELAUNCH_REFUSED "It asked to be relaunched (exit 75) but drew nothing, so it wasn't."

// An exit 75 asking to be relaunched starts the program again at once, keeping its screen until
// it draws (TMUX-193); not one that drew nothing, nor a pane in no session
// (server_relaunch_pane). True if it was started.
static bool fn_relaunch_pane(struct sessions_core *core, uint32_t pane) {
    const struct sessions_pane *p = sessions_core_pane(core, pane);
    if (p == nullptr || (p->flags & SESSIONS_PANE_DREW) == 0) {
        return false;
    }
    const struct sessions_tab *t = sessions_core_tab(core, p->tab);
    if (t == nullptr || t->nwinlinks == 0) {
        return false;
    }
    struct sessions_winlink_ref wl = t->winlinks[0];
    struct buf name;
    buf_init(&name, core->a);
    buf_format(&name, "%%%u", pane);
    str program = p->nwords != 0 ? buf_str(&p->words[0]) : p->has_shell ? buf_str(&p->shell) : STR("");
    struct sessions_log_field fields[] = {
        {.key = STR("pane"), .value = buf_str(&name)},
        {.key = STR("program"), .value = program},
        {.key = STR("status"), .value = STR("75")},
    };
    sessions_log_event(STR("pane relaunched"), fields, sizeof fields / sizeof fields[0]);
    buf_drop(&name);
    struct error err;
    if (sessions_spawn_relaunch(core, nullptr, wl.session, wl.idx, pane, &err) != status_ok) {
        sessions_log_debug("server_relaunch_pane: %%%u: %s", pane, err.text);
    }
    return true;
}

// A dead pane that stays: told, its message drawn, its cursor off (destroy_pane's remain-on-exit
// half).
static void fn_pane_stays(struct sessions_core *core, uint32_t pane, bool notify) {
    bool refused = false;
    if (sessions_pane_asks_relaunch(core, pane)) {
        if (fn_relaunch_pane(core, pane)) {
            return;
        }
        refused = true;
    }
    struct sessions_pane *p = sessions_core_pane(core, pane);
    if (p == nullptr) {
        return;
    }
    p->flags |= SESSIONS_PANE_STATUSDRAWN;
    p->has_dead_time = true;
    p->dead_time = platform_unix_ns();
    if (notify) {
        sessions_notify_pane(core, "pane-died", pane);
    }
    str format = sessions_opts_pane_string(core, pane, STR("remain-on-exit-format"));
    if (format.len != 0) {
        // A program that ended without drawing shows that.
        sessions_pane_release(core, pane);
        struct buf text;
        buf_init(&text, core->a);
        sessions_format_single(core, nullptr, format, nullptr, nullptr, nullptr, &pane, &text);
        str then = STR(FN_RELAUNCH_REFUSED);
        sessions_input_pane_draw_dead(core, pane, buf_str(&text), refused ? &then : nullptr);
        buf_drop(&text);
    }
    p = sessions_core_pane(core, pane);
    if (p != nullptr) {
        p->base.mode &= ~VT_MODE_CURSOR;
        p->flags |= SESSIONS_PANE_REDRAW;
    }
    // An empty remain-on-exit-format may leave nothing drawn.
    sessions_new_tab_draw_check(core, pane);
    sessions_new_tab_draw_end(core, pane, "exited before drawing");
}

void sessions_server_destroy_pane(struct sessions_core *core, uint32_t pane, bool notify) {
    struct sessions_pane *p = sessions_core_pane(core, pane);
    if (p == nullptr) {
        return;
    }
    uint32_t w = p->tab;
    // What it wrote before exiting is parsed already: a pane's output is parsed as it arrives.
    // A pane asked to close goes whatever remain-on-exit says.
    int64_t remain = 0;
    if ((p->flags & SESSIONS_PANE_CLOSING) == 0) {
        remain = sessions_opts_pane_number(core, pane, STR("remain-on-exit"));
    }
    // A pane that stays keeps a new-window -W waiting until its dead message is drawn.
    if (remain == 0) {
        sessions_new_tab_draw_end(core, pane, "exited before drawing");
    }
    p = sessions_core_pane(core, pane);
    if (p != nullptr && p->pty != nullptr) {
        platform_pty_close(p->pty);
        platform_pty_free(p->pty);
        p->pty = nullptr;
    }
    sessions_native_stop(core, sessions_core_pane(core, pane), false);
    // Its program's spare-space request ends with it (ATT-37).
    sessions_core_raise(core, &(struct sessions_event){.kind = SESSIONS_EVENT_PANE_RESET, .pane = pane});
    p = sessions_core_pane(core, pane);
    if (p == nullptr || (remain != 0 && (p->flags & SESSIONS_PANE_STATUSREADY) == 0)) {
        return;
    }
    bool stays = remain != 0;
    if (remain == 2) {
        if (p->status.kind == platform_exit_code && p->status.code == 0) {
            sessions_new_tab_draw_end(core, pane, "exited before drawing");
            stays = false;
        }
    }
    if (stays) {
        p = sessions_core_pane(core, pane);
        if (p == nullptr || (p->flags & SESSIONS_PANE_STATUSDRAWN) != 0) {
            return;
        }
        fn_pane_stays(core, pane, notify);
        return;
    }
    if (notify) {
        sessions_notify_pane(core, "pane-exited", pane);
    }
    fn_remove_pane(core, w, pane);
    const struct sessions_tab *t = sessions_core_tab(core, w);
    if (t == nullptr || t->panes.len == 0) {
        sessions_server_kill_window(core, w, true);
    } else {
        sessions_server_redraw_window(core, w);
    }
}

// The most recently active session but s, only unattached ones if detached_only; false for none.
static bool fn_newest(const struct sessions_core *core, uint32_t s, bool detached_only, uint32_t *out) {
    const struct sessions_session *best = nullptr;
    for (size_t i = 0; i < vt_map_count(&core->sessions); i++) {
        const struct sessions_core_session_entry *e = vt_map_at(&core->sessions, i);
        const struct sessions_session *l = e->session;
        if (l->id == s || (detached_only && l->attached != 0)) {
            continue;
        }
        if (best == nullptr || l->activity > best->activity) {
            best = l;
        }
    }
    if (best == nullptr) {
        return false;
    }
    *out = best->id;
    return true;
}

void sessions_server_destroy_session(struct sessions_core *core, uint32_t session) {
    int64_t detach = sessions_opts_session_number(core, &session, STR("detach-on-destroy"));
    struct sessions_sort_criteria crit = {.order = SESSIONS_SORT_END};
    uint32_t s_new = 0;
    bool has_new = false;
    switch (detach) {
    case 0:
        has_new = fn_newest(core, session, false, &s_new);
        break;
    case 2:
        has_new = fn_newest(core, session, true, &s_new);
        break;
    case 3:
        has_new = sessions_session_previous_session(core, session, &crit, &s_new);
        break;
    case 4:
        has_new = sessions_session_next_session(core, session, &crit, &s_new);
        break;
    default:
        break;
    }
    // A session in case a client needs one anyway.
    uint32_t cs_new = 0;
    bool has_cs_new = false;
    if (!has_new && (detach == 1 || detach == 2)) {
        has_cs_new = fn_newest(core, session, false, &cs_new);
    }
    struct sessions_id_list cs = {0};
    fn_clients_on(core, session, &cs);
    for (size_t i = 0; i < cs.len; i++) {
        struct sessions_client *c = sessions_core_client(core, cs.items[i]);
        if (c == nullptr) {
            continue;
        }
        bool has_use = has_new;
        uint32_t use = s_new;
        if (!has_use && (c->flags & SESSIONS_CLIENT_NO_DETACH_ON_DESTROY) != 0) {
            has_use = has_cs_new;
            use = cs_new;
        }
        c->has_session = false;
        c->has_last_session = false;
        sessions_client_set_session(core, cs.items[i], has_use ? &use : nullptr);
        if (!has_use) {
            c = sessions_core_client(core, cs.items[i]);
            if (c != nullptr) {
                c->flags |= SESSIONS_CLIENT_EXIT;
            }
        }
    }
    sessions_id_list_drop(core->a, &cs);
    sessions_resize_recalculate_sizes(core);
}

void sessions_server_check_unattached(struct sessions_core *core) {
    struct sessions_id_list sessions = {0};
    fn_sessions(core, &sessions);
    for (size_t i = 0; i < sessions.len; i++) {
        uint32_t s = sessions.items[i];
        const struct sessions_session *ss = sessions_core_session(core, s);
        if (ss == nullptr || ss->attached != 0) {
            continue;
        }
        struct sessions_id_list group = {0};
        fn_group_of(core, s, &group);
        size_t n = group.len;
        sessions_id_list_drop(core->a, &group);
        bool grouped = fn_grouped(core, s);
        bool go = false;
        switch (sessions_opts_session_number(core, &s, STR("destroy-unattached"))) {
        case 1:
            go = true;
            break;
        case 2: // keep-last
            go = grouped && n > 1;
            break;
        case 3: // keep-group
            go = !(grouped && n == 1);
            break;
        default:
            break;
        }
        if (go) {
            sessions_session_destroy(core, s, true, "server_check_unattached");
        }
    }
    sessions_id_list_drop(core->a, &sessions);
}

void sessions_server_unzoom_window(struct sessions_core *core, uint32_t tab) {
    if (sessions_tab_unzoom(core, tab, true)) {
        sessions_server_redraw_window(core, tab);
    }
}
