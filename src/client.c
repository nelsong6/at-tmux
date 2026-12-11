// A client (server-client.c): its making, freeing and fields; its overlay; its key tables, its
// session, its loss and freeing once nothing holds it; its flags and printing to it; and the
// client half of objects.c, through which the window link and other pieces act on one by number.
// Its mouse is client_mouse.c's and its loop client_loop.c's.
//
// From tmux's server-client.c:
// Copyright (c) 2009 Nicholas Marriott <nicholas.marriott@gmail.com>
// ISC licence: see COPYING.
#include "sessions/client.h"

#include "sessions/cfg.h"
#include "sessions/client_input.h"
#include "sessions/command.h"
#include "sessions/commands.h"
#include "sessions/core.h"
#include "sessions/environment.h"
#include "sessions/file.h"
#include "sessions/input.h"
#include "sessions/key_bindings.h"
#include "sessions/keys.h"
#include "sessions/mouse.h"
#include "sessions/notify.h"
#include "sessions/objects.h"
#include "sessions/options.h"
#include "sessions/pane.h"
#include "sessions/proto.h"
#include "sessions/registry.h"
#include "sessions/resize.h"
#include "sessions/restore.h"
#include "sessions/server.h"
#include "sessions/session.h"
#include "sessions/start.h"
#include "sessions/tab.h"
#include "sessions/tty.h"
#include "sessions/ui.h"
#include "vt/utf8.h"
#include "sessions/world_shell.h"

#include "platform/core.h"
#include "platform/desktop.h"
#include "platform/file.h"

static int client_compare_tab(const void *key, const void *entry) {
    uint32_t a = *(const uint32_t *)key;
    uint32_t b = *(const uint32_t *)entry;
    return a < b ? -1 : a > b ? 1 : 0;
}

uint32_t sessions_client_create(struct sessions_core *core, struct platform_connection *conn) {
    struct allocator *a = core->a;
    uint32_t id = core->next.client++;
    struct sessions_client *c = ALLOC_ZEROED(a, struct sessions_client, 1);
    uint64_t now = platform_timer_ms();
    int64_t wall = platform_unix_ns();
    c->id = id;
    buf_init(&c->name, a);
    c->flags = SESSIONS_CLIENT_FOCUSED;
    buf_init(&c->cwd, a);
    buf_init(&c->key_table, a);
    buf_put(&c->key_table, STR("root"));
    c->key_table_time = now;
    if (conn != nullptr) {
        c->has_peer = true;
        sessions_peer_init(&c->peer, conn, a);
    }
    c->references = 1;
    c->environment = sessions_environment_new(a);
    buf_init(&c->ttyname, a);
    buf_init(&c->term_name, a);
    platform_buf_list_init(&c->term_caps, a);
    c->creation_time = wall;
    c->activity_time = now;
    c->last_activity_time = now;
    c->activity_wall = wall;
    c->exit_type = SESSIONS_CLIENT_EXIT_RETURN;
    buf_init(&c->exit_session, a);
    buf_init(&c->exit_message, a);
    vt_map_init(&c->tab_panes, a, sizeof(struct sessions_client_tab_pane),
                      alignof(struct sessions_client_tab_pane), client_compare_tab);
    buf_init(&c->title, a);
    buf_init(&c->path, a);
    c->theme = VT_THEME_UNKNOWN;
    vt_map_init(&c->tab_sizes, a, sizeof(struct sessions_client_tab_size),
                      alignof(struct sessions_client_tab_size), client_compare_tab);
    sessions_pieces_init(&c->parts);
    c->tty = sessions_tty_create(a, id);
    bool added;
    struct sessions_core_client_entry *e = vt_map_put(&core->clients, &id, &added);
    *e = (struct sessions_core_client_entry){.id = id, .client = c};
    (void)sessions_key_bindings_table(core, STR("root"), true);
    sessions_log_debug("new client %u", id);
    return id;
}

void sessions_client_free(struct sessions_core *core, struct sessions_client *c) {
    struct allocator *a = core->a;
    buf_drop(&c->name);
    buf_drop(&c->cwd);
    buf_drop(&c->key_table);
    if (c->has_peer) {
        sessions_peer_drop(&c->peer);
    }
    sessions_environment_free(a, c->environment);
    buf_drop(&c->ttyname);
    buf_drop(&c->term_name);
    platform_buf_list_drop(&c->term_caps);
    buf_drop(&c->exit_session);
    buf_drop(&c->exit_message);
    vt_map_drop(&c->tab_panes);
    if (c->hold_release != nullptr) {
        sessions_actions_drop(a, c->hold_release);
        ALLOC_DROP(a, c->hold_release, 1);
    }
    buf_drop(&c->title);
    buf_drop(&c->path);
    vt_map_drop(&c->tab_sizes);
    sessions_pieces_drop(a, &c->parts);
    sessions_tty_destroy(c->tty);
    if (c->overlay != nullptr) {
        if (c->overlay->ops->drop != nullptr) {
            c->overlay->ops->drop(a, c->overlay->data);
        }
        ALLOC_DROP(a, c->overlay, 1);
    }
    for (size_t i = 0; i < c->keys_len; i++) {
        buf_drop(&c->keys[i].buf);
    }
    if (c->keys != nullptr) {
        ALLOC_DROP(a, c->keys, c->keys_cap);
    }
    ALLOC_DROP(a, c, 1);
}

bool sessions_client_send(struct sessions_client *c, uint32_t kind, str payload) {
    return c->has_peer && sessions_peer_send(&c->peer, kind, payload);
}

uint64_t sessions_client_flags(const struct sessions_client *c) {
    return c->flags;
}

uint32_t sessions_client_pid(const struct sessions_client *c) {
    return c->has_pid ? c->pid : 0;
}

void sessions_client_add_flags(struct sessions_client *c, uint64_t flags) {
    c->flags |= flags;
}

str sessions_client_key_table(const struct sessions_client *c) {
    return buf_str(&c->key_table);
}

bool sessions_client_has_overlay(const struct sessions_client *c) {
    return c->overlay != nullptr;
}

bool sessions_client_session(const struct sessions_client *c, uint32_t *session) {
    *session = c->session;
    return c->has_session;
}

str sessions_client_ttyname(const struct sessions_client *c) {
    return buf_str(&c->ttyname);
}

bool sessions_client_low_trust(const struct sessions_client *c) {
    return c->low_trust;
}

enum vt_theme sessions_client_theme(const struct sessions_client *c) {
    return c->theme;
}

bool sessions_client_tab_size(const struct sessions_client *c, uint32_t tab, uint32_t *sx, uint32_t *sy) {
    const struct sessions_client_tab_size *e = vt_map_find(&c->tab_sizes, &tab);
    if (e == nullptr) {
        return false;
    }
    *sx = e->sx;
    *sy = e->sy;
    return true;
}

void sessions_client_set_status_off(struct sessions_client *c, bool off) {
    if (off) {
        c->flags |= SESSIONS_CLIENT_STATUSOFF;
    } else {
        c->flags &= ~SESSIONS_CLIENT_STATUSOFF;
    }
}

bool sessions_client_name(const struct sessions_core *core, uint32_t client, struct buf *out) {
    const struct sessions_client *c = sessions_core_client(core, client);
    if (c == nullptr || c->name.len == 0) {
        return false;
    }
    buf_put(out, buf_str(&c->name));
    return true;
}

void sessions_client_cwd(const struct sessions_core *core, const uint32_t *client, const uint32_t *session,
                         struct buf *out) {
    const struct sessions_server_state *s = core->server;
    if (!core->config_finished && s->has_cfg_client) {
        const struct sessions_client *cfg = sessions_core_client(core, s->cfg_client);
        if (cfg != nullptr && cfg->has_cwd) {
            buf_put(out, buf_str(&cfg->cwd));
            return;
        }
    }
    const struct sessions_client *c = client == nullptr ? nullptr : sessions_core_client(core, *client);
    if (c != nullptr && !c->has_session && c->has_cwd) {
        buf_put(out, buf_str(&c->cwd));
        return;
    }
    const struct sessions_session *ss = session == nullptr ? nullptr : sessions_core_session(core, *session);
    if (ss == nullptr && c != nullptr && c->has_session) {
        ss = sessions_core_session(core, c->session);
    }
    if (ss != nullptr) {
        buf_put(out, buf_str(&ss->cwd));
        return;
    }
    if (!sessions_find_home(out)) {
        buf_put_byte(out, '/');
    }
}

// --- Overlays -----------------------------------------------------------------------------------

bool sessions_visible_ranges_empty(const struct sessions_visible_ranges *r) {
    for (size_t i = 0; i < r->count; i++) {
        if (r->ranges[i].nx != 0) {
            return false;
        }
    }
    return true;
}

void sessions_visible_ranges_push(struct sessions_visible_ranges *r, uint32_t px, uint32_t nx) {
    if (r->count == SESSIONS_VISIBLE_RANGES_MAX) {
        fault("sessions_visible_ranges_push: more than four ranges");
    }
    r->ranges[r->count] = (struct sessions_visible_range){.px = px, .nx = nx};
    r->count++;
}

void sessions_overlay_range(uint32_t x, uint32_t y, uint32_t sx, uint32_t sy, uint32_t px, uint32_t py, uint32_t nx,
                            struct sessions_visible_ranges *out) {
    out->count = 0;
    // No overlap in the y direction.
    if (py < y || py > y + sy - 1) {
        sessions_visible_ranges_push(out, px, nx);
        return;
    }
    // Visible to the left of the popup.
    if (px < x) {
        sessions_visible_ranges_push(out, px, x - px < nx ? x - px : nx);
    } else {
        sessions_visible_ranges_push(out, 0, 0);
    }
    // Visible to the right of the popup.
    uint32_t ox = x + sx > px ? x + sx : px;
    uint32_t onx = px + nx;
    if (onx > ox) {
        sessions_visible_ranges_push(out, ox, onx - ox);
    } else {
        sessions_visible_ranges_push(out, 0, 0);
    }
}

static uint64_t client_timer(uint8_t kind, uint32_t n) {
    return sessions_source_encode((struct sessions_source){SESSIONS_SOURCE_TIMER, kind, n});
}

static void client_arm(struct sessions_core *core, uint8_t kind, uint32_t n, uint64_t ms) {
    uint64_t id = client_timer(kind, n);
    platform_reactor_cancel_timer(core->reactor, id);
    platform_reactor_timer(core->reactor, id, ms);
}

static void client_disarm(struct sessions_core *core, uint8_t kind, uint32_t n) {
    platform_reactor_cancel_timer(core->reactor, client_timer(kind, n));
}

// The tab a client's session shows; false for none.
static bool client_current_tab(const struct sessions_core *core, const struct sessions_client *c, uint32_t *tab) {
    if (c == nullptr || !c->has_session) {
        return false;
    }
    const struct sessions_session *s = sessions_core_session(core, c->session);
    return s != nullptr && sessions_session_current_tab(s, tab);
}

// An overlay's data freed.
static void client_overlay_drop(struct allocator *a, struct sessions_overlay *o) {
    if (o->ops->drop != nullptr) {
        o->ops->drop(a, o->data);
    }
    ALLOC_DROP(a, o, 1);
}

// An overlay taken out of a client while it is called goes back, unless another took its place
// meanwhile; then it is freed.
static void client_overlay_restore(struct sessions_core *core, uint32_t client, struct sessions_overlay *o) {
    struct sessions_client *c = sessions_core_client(core, client);
    if (c != nullptr && c->overlay == nullptr) {
        c->overlay = o;
        return;
    }
    client_overlay_drop(core->a, o);
}

void sessions_client_set_overlay(struct sessions_core *core, uint32_t client, uint32_t delay,
                                 const struct sessions_overlay *overlay) {
    struct sessions_client *c = sessions_core_client(core, client);
    if (c != nullptr && c->overlay != nullptr) {
        sessions_client_clear_overlay(core, client);
    }
    client_disarm(core, SESSIONS_TIMER_CLIENT_OVERLAY, client);
    if (delay != 0) {
        client_arm(core, SESSIONS_TIMER_CLIENT_OVERLAY, client, delay);
    }
    c = sessions_core_client(core, client);
    if (c == nullptr) {
        struct sessions_overlay o = *overlay;
        if (o.ops->drop != nullptr) {
            o.ops->drop(core->a, o.data);
        }
        return;
    }
    struct sessions_overlay *o = ALLOC(core->a, struct sessions_overlay, 1);
    *o = *overlay;
    c->overlay_freezes = o->ops->check == nullptr;
    c->overlay_hides_cursor = o->ops->mode == nullptr;
    c->overlay = o;
    uint32_t tab;
    if (client_current_tab(core, c, &tab)) {
        sessions_tab_update_focus(core, tab);
    }
    sessions_server_redraw_client(core, client);
}

void sessions_client_clear_overlay(struct sessions_core *core, uint32_t client) {
    struct sessions_client *c = sessions_core_client(core, client);
    if (c == nullptr || c->overlay == nullptr) {
        return;
    }
    struct sessions_overlay *o = c->overlay;
    c->overlay = nullptr;
    c->overlay_freezes = false;
    c->overlay_hides_cursor = false;
    client_disarm(core, SESSIONS_TIMER_CLIENT_OVERLAY, client);
    if (o->ops->free != nullptr) {
        o->ops->free(core, client, o->data);
    }
    client_overlay_drop(core->a, o);
    c = sessions_core_client(core, client);
    uint32_t tab;
    if (client_current_tab(core, c, &tab)) {
        sessions_tab_update_focus(core, tab);
    }
    sessions_server_redraw_client(core, client);
}

void sessions_client_resize_overlay(struct sessions_core *core, uint32_t client) {
    struct sessions_client *c = sessions_core_client(core, client);
    if (c == nullptr || c->overlay == nullptr) {
        return;
    }
    if (c->overlay->ops->resize == nullptr) {
        sessions_client_clear_overlay(core, client);
        return;
    }
    struct sessions_overlay *o = c->overlay;
    c->overlay = nullptr;
    o->ops->resize(core, client, o->data);
    client_overlay_restore(core, client, o);
}

int sessions_overlay_key(struct sessions_core *core, uint32_t client, const struct sessions_client_key *event) {
    struct sessions_client *c = sessions_core_client(core, client);
    if (c == nullptr || c->overlay == nullptr || c->overlay->ops->key == nullptr) {
        return -1;
    }
    struct sessions_overlay *o = c->overlay;
    c->overlay = nullptr;
    int result = o->ops->key(core, client, o->data, event);
    client_overlay_restore(core, client, o);
    return result;
}

bool sessions_client_overlay_mode(struct sessions_core *core, uint32_t client, uint32_t *mode, uint32_t *cx,
                                  uint32_t *cy) {
    struct sessions_client *c = sessions_core_client(core, client);
    if (c == nullptr || c->overlay == nullptr || c->overlay->ops->mode == nullptr) {
        return false;
    }
    struct sessions_overlay *o = c->overlay;
    c->overlay = nullptr;
    bool has = o->ops->mode(core, client, o->data, mode, cx, cy);
    client_overlay_restore(core, client, o);
    return has;
}

void sessions_client_overlay_draw(struct sessions_core *core, uint32_t client) {
    struct sessions_client *c = sessions_core_client(core, client);
    if (c == nullptr || c->overlay == nullptr) {
        return;
    }
    struct sessions_overlay *o = c->overlay;
    c->overlay = nullptr;
    o->ops->draw(core, client, o->data);
    client_overlay_restore(core, client, o);
}

// --- Clients ------------------------------------------------------------------------------------

uint32_t sessions_client_how_many(const struct sessions_core *core) {
    uint32_t n = 0;
    for (size_t i = 0; i < vt_map_count(&core->clients); i++) {
        const struct sessions_core_client_entry *e = vt_map_at(&core->clients, i);
        if (e->client->has_session && (e->client->flags & SESSIONS_CLIENT_UNATTACHEDFLAGS) == 0) {
            n++;
        }
    }
    return n;
}

bool sessions_client_check_nested(const struct sessions_core *core, uint32_t client) {
    const struct sessions_client *c = sessions_core_client(core, client);
    if (c == nullptr) {
        return false;
    }
    const struct sessions_environment_entry *e = sessions_environment_find(c->environment, STR("IX"));
    if (e == nullptr || !e->has_value || e->value.len == 0 || c->ttyname.len == 0) {
        return false;
    }
    for (size_t i = 0; i < vt_map_count(&core->panes); i++) {
        const struct sessions_core_pane_entry *p = vt_map_at(&core->panes, i);
        if (str_eq(buf_str(&p->pane->tty), buf_str(&c->ttyname))) {
            return true;
        }
    }
    return false;
}

void sessions_client_default_key_table(const struct sessions_core *core, uint32_t client, struct buf *out) {
    const struct sessions_client *c = sessions_core_client(core, client);
    if (c != nullptr && c->has_session) {
        uint32_t s = c->session;
        str name = sessions_opts_session_string(core, &s, STR("key-table"));
        if (name.len != 0) {
            buf_put(out, name);
            return;
        }
    }
    buf_put(out, STR("root"));
}

void sessions_client_set_key_table(struct sessions_core *core, uint32_t client, const str *name) {
    struct buf table;
    buf_init(&table, core->a);
    if (name != nullptr) {
        buf_put(&table, *name);
    } else {
        sessions_client_default_key_table(core, client, &table);
    }
    sessions_client_cancel_hold(core, client);
    (void)sessions_key_bindings_table(core, buf_str(&table), true);
    struct sessions_client *c = sessions_core_client(core, client);
    if (c != nullptr) {
        buf_clear(&c->key_table);
        buf_put(&c->key_table, buf_str(&table));
        c->key_table_time = platform_timer_ms();
    }
    buf_drop(&table);
}

void sessions_client_hold_key_table(struct sessions_core *core, uint32_t client, uint64_t modifiers,
                                    struct sessions_actions *release) {
    sessions_client_cancel_hold(core, client);
    struct sessions_client *c = sessions_core_client(core, client);
    if (c != nullptr) {
        c->hold_modifiers = modifiers;
        c->hold_release = release;
    } else if (release != nullptr) {
        sessions_actions_drop(core->a, release);
        ALLOC_DROP(core->a, release, 1);
    }
    client_arm(core, SESSIONS_TIMER_CLIENT_HOLD, client, 10);
}

void sessions_client_cancel_hold(struct sessions_core *core, uint32_t client) {
    client_disarm(core, SESSIONS_TIMER_CLIENT_HOLD, client);
    struct sessions_client *c = sessions_core_client(core, client);
    if (c != nullptr && c->hold_release != nullptr) {
        sessions_actions_drop(core->a, c->hold_release);
        ALLOC_DROP(core->a, c->hold_release, 1);
        c->hold_release = nullptr;
    }
}

void sessions_client_hold_timer(struct sessions_core *core, uint32_t client) {
    struct sessions_client *c = sessions_core_client(core, client);
    if (c == nullptr) {
        return;
    }
    if (platform_desktop_modifiers_held(c->hold_modifiers)) {
        client_arm(core, SESSIONS_TIMER_CLIENT_HOLD, client, 10);
        return;
    }
    struct sessions_actions *release = c->hold_release;
    c->hold_release = nullptr;
    sessions_client_set_key_table(core, client, nullptr);
    sessions_server_status_client(core, client);
    if (release != nullptr) {
        struct sessions_origin origin = {0};
        sessions_queue_run_actions(core, &client, &origin, release);
        ALLOC_DROP(core->a, release, 1);
    }
}

uint32_t sessions_client_next_id(const struct sessions_core *core) {
    return core->next.client;
}

void sessions_client_set_id(struct sessions_core *core, uint32_t client, uint32_t id) {
    struct sessions_core_client_entry e;
    if (vt_map_remove(&core->clients, &client, &e)) {
        e.id = id;
        e.client->id = id;
        bool added;
        struct sessions_core_client_entry *n = vt_map_put(&core->clients, &id, &added);
        if (!added) {
            sessions_client_free(core, n->client);
        }
        *n = e;
    }
    if (id >= core->next.client) {
        core->next.client = id + 1;
    }
}

void sessions_client_set_next_id(struct sessions_core *core, uint32_t id) {
    if (id > core->next.client) {
        core->next.client = id;
    }
}

void sessions_client_set_name(struct sessions_core *core, uint32_t client) {
    struct sessions_client *c = sessions_core_client(core, client);
    if (c == nullptr) {
        return;
    }
    str tty = buf_str(&c->ttyname);
#ifdef _WIN32
    // Every Windows console reports the same terminal, so that names none.
    if (str_eq(tty, STR("CON"))) {
        tty = STR("");
    }
#endif
    struct buf name;
    buf_init(&name, core->a);
    if (tty.len != 0) {
        buf_put(&name, tty);
    } else {
        buf_format(&name, "client-%u", c->has_pid ? c->pid : 0);
    }
    buf_clear(&c->name);
    buf_put(&c->name, buf_str(&name));
    buf_drop(&name);
    sessions_log_debug("client %u name is %.*s", client, (int)c->name.len, (const char *)c->name.ptr);
}

STATUS enum status sessions_client_open(struct sessions_core *core, uint32_t client, struct error *err) {
    const struct sessions_client *c = sessions_core_client(core, client);
    if (c == nullptr) {
        error_set(err, "no client");
        return status_failed;
    }
    if ((c->flags & SESSIONS_CLIENT_CONTROL) != 0) {
        return status_ok;
    }
    if ((c->flags & SESSIONS_CLIENT_TERMINAL) == 0) {
        error_set(err, "not a terminal");
        return status_failed;
    }
    return sessions_tty_open(core, client, err);
}

// The most recently active other client showing a tab this one was latest in
// (server_client_attached_lost).
static void client_attached_lost(struct sessions_core *core, uint32_t client) {
    sessions_log_debug("lost attached client %u", client);
    struct sessions_id_list tabs = {0};
    for (size_t i = 0; i < vt_map_count(&core->tabs); i++) {
        const struct sessions_core_tab_entry *e = vt_map_at(&core->tabs, i);
        if (e->tab->has_latest && e->tab->latest == client) {
            sessions_id_list_push(core->a, &tabs, e->id);
        }
    }
    for (size_t i = 0; i < tabs.len; i++) {
        const struct sessions_client *found = nullptr;
        for (size_t j = 0; j < vt_map_count(&core->clients); j++) {
            const struct sessions_core_client_entry *e = vt_map_at(&core->clients, j);
            uint32_t w;
            if (e->id == client || !client_current_tab(core, e->client, &w) || w != tabs.items[i]) {
                continue;
            }
            if (found == nullptr || e->client->activity_time > found->activity_time) {
                found = e->client;
            }
        }
        if (found != nullptr) {
            sessions_client_update_latest(core, found->id);
        }
    }
    sessions_id_list_drop(core->a, &tabs);
}

// s->curw->flags &= ~WINLINK_ALERTFLAGS.
static void client_clear_current_alerts(struct sessions_core *core, uint32_t session) {
    struct sessions_session *s = sessions_core_session(core, session);
    if (s == nullptr || !s->has_current) {
        return;
    }
    struct sessions_winlink *wl = sessions_session_winlink(s, s->current);
    if (wl != nullptr) {
        wl->flags &= ~SESSIONS_WINLINK_ALERTFLAGS;
    }
}

void sessions_client_set_session(struct sessions_core *core, uint32_t client, const uint32_t *session) {
    struct sessions_client *c = sessions_core_client(core, client);
    if (c == nullptr) {
        return;
    }
    bool had = c->has_session;
    uint32_t old = c->session;
    if (session != nullptr && had && old != *session) {
        c->has_last_session = true;
        c->last_session = old;
    } else if (session == nullptr) {
        c->has_last_session = false;
    }
    c->has_session = session != nullptr;
    c->session = session != nullptr ? *session : 0;
    // A window's focus is only what it says (Focus).
    if ((c->flags & SESSIONS_CLIENT_CELLS) == 0) {
        c->flags |= SESSIONS_CLIENT_FOCUSED;
    }
    const struct sessions_session *os = had ? sessions_core_session(core, old) : nullptr;
    uint32_t tab;
    if (os != nullptr && sessions_session_current_tab(os, &tab)) {
        sessions_tab_update_focus(core, tab);
    }
    if (session != nullptr) {
        uint32_t s = *session;
        const struct sessions_session *ss = sessions_core_session(core, s);
        if (ss != nullptr && sessions_session_current_tab(ss, &tab)) {
            struct sessions_tab *t = sessions_core_tab(core, tab);
            if (t != nullptr) {
                t->has_latest = true;
                t->latest = client;
            }
            sessions_resize_recalculate_sizes(core);
            sessions_tab_update_focus(core, tab);
        }
        sessions_session_update_activity(core, s, false, 0);
        sessions_session_theme_changed(core, &s);
        struct sessions_session *ms = sessions_core_session(core, s);
        if (ms != nullptr) {
            ms->last_attached = platform_unix_ns();
        }
        client_clear_current_alerts(core, s);
        sessions_alerts_check_session(core, s);
        sessions_needs_window_status_seen(core);
        sessions_tty_update_client_offset(core, client);
        sessions_status_timer_start(core, client);
        sessions_notify_client(core, "client-session-changed", client);
        sessions_server_redraw_client(core, client);
        if (!had) {
            sessions_restore_set_offer_soon(core);
        }
        sessions_core_raise(core, &(struct sessions_event){
                                      .kind = SESSIONS_EVENT_CLIENT_SESSION,
                                      .client_session = {.client = client, .session = s, .first = !had},
                                  });
    }
    sessions_server_check_unattached(core);
    sessions_server_update_socket(core);
}

// A client by number in either list, the live one first.
static struct sessions_client *client_any(const struct sessions_core *core, uint32_t client) {
    struct sessions_client *c = sessions_core_client(core, client);
    if (c != nullptr) {
        return c;
    }
    const struct sessions_core_client_entry *e = vt_map_find(&core->server->dead, &client);
    return e != nullptr ? e->client : nullptr;
}

void sessions_client_lost(struct sessions_core *core, uint32_t client) {
    struct sessions_client *c = sessions_core_client(core, client);
    if (c == nullptr || ((c->flags & SESSIONS_CLIENT_DEAD) != 0 && !c->has_peer)) {
        return;
    }
    c->flags |= SESSIONS_CLIENT_DEAD;
    // A wait-for a move carried for it is waited no longer.
    if (sessions_channel_cancel_client(core, client) != 0) {
        sessions_client_unref(core, client);
    }
    sessions_core_raise(core, &(struct sessions_event){.kind = SESSIONS_EVENT_CLIENT_LOST, .client = client});
    sessions_client_clear_overlay(core, client);
    sessions_status_prompt_clear(core, client);
    sessions_status_message_clear(core, client);
    sessions_file_fail_client(core, client, SESSIONS_EINTR);
    c = sessions_core_client(core, client);
    if (c == nullptr) {
        return;
    }
    vt_map_clear(&c->tab_panes);
    uint64_t flags = c->flags;
    sessions_log_debug("lost client %u", client);
    if ((flags & SESSIONS_CLIENT_ATTACHED) != 0) {
        client_attached_lost(core, client);
        sessions_notify_client(core, "client-detached", client);
    }
    if ((flags & SESSIONS_CLIENT_TERMINAL) != 0) {
        sessions_tty_free(core, client);
    }
    sessions_status_free(core, client);
    sessions_input_cancel_requests(core, client);
    sessions_new_tab_draw_client_lost(core, client);
    client_disarm(core, SESSIONS_TIMER_CLIENT_REPEAT, client);
    client_disarm(core, SESSIONS_TIMER_CLIENT_CLICK, client);
    sessions_client_cancel_hold(core, client);
    c = sessions_core_client(core, client);
    if (c != nullptr && c->has_peer) {
        sessions_peer_drop(&c->peer);
        c->has_peer = false;
    }
    // Out of the list; held until its last reference goes.
    struct sessions_core_client_entry e;
    if (vt_map_remove(&core->clients, &client, &e)) {
        bool added;
        struct sessions_core_client_entry *d = vt_map_put(&core->server->dead, &client, &added);
        if (!added) {
            sessions_client_free(core, d->client);
        }
        *d = e;
    }
    sessions_client_unref(core, client);
    sessions_resize_recalculate_sizes(core);
    sessions_server_check_unattached(core);
    sessions_server_update_socket(core);
}

void sessions_client_unref(struct sessions_core *core, uint32_t client) {
    struct sessions_client *c = client_any(core, client);
    if (c == nullptr) {
        return;
    }
    sessions_log_debug("unref client %u (%u references)", client, c->references);
    if (c->references > 0) {
        c->references--;
    }
    if (c->references == 0) {
        sessions_id_list_push(core->a, &core->server->freed, client);
    }
}

void sessions_client_free_unreferenced(struct sessions_core *core) {
    struct sessions_id_list freed = core->server->freed;
    core->server->freed = (struct sessions_id_list){0};
    for (size_t i = 0; i < freed.len; i++) {
        uint32_t client = freed.items[i];
        sessions_queue_free_client(core, client);
        const struct sessions_core_client_entry *d = vt_map_find(&core->server->dead, &client);
        if (d != nullptr && d->client->references == 0) {
            sessions_log_debug("free client %u", client);
            struct sessions_core_client_entry e;
            (void)vt_map_remove(&core->server->dead, &client, &e);
            sessions_client_free(core, e.client);
        }
    }
    sessions_id_list_drop(core->a, &freed);
}

void sessions_client_suspend(struct sessions_core *core, uint32_t client) {
    const struct sessions_client *c = sessions_core_client(core, client);
    if (c == nullptr || !c->has_session || (c->flags & SESSIONS_CLIENT_UNATTACHEDFLAGS) != 0) {
        return;
    }
    sessions_tty_stop_tty(core, client);
    struct sessions_client *m = sessions_core_client(core, client);
    if (m != nullptr) {
        m->flags |= SESSIONS_CLIENT_SUSPENDED;
        (void)sessions_client_send(m, SESSIONS_MSG_SUSPEND, STR(""));
    }
}

void sessions_client_detach(struct sessions_core *core, uint32_t client, uint32_t msgtype) {
    struct sessions_client *c = sessions_core_client(core, client);
    if (c == nullptr || !c->has_session || (c->flags & SESSIONS_CLIENT_NODETACHFLAGS) != 0) {
        return;
    }
    const struct sessions_session *s = sessions_core_session(core, c->session);
    c->flags |= SESSIONS_CLIENT_EXIT;
    c->exit_type = SESSIONS_CLIENT_EXIT_DETACH;
    c->exit_msgtype = msgtype;
    buf_clear(&c->exit_session);
    if (s != nullptr) {
        buf_put(&c->exit_session, buf_str(&s->name));
    }
    c->has_exit_session = true;
}

// A string and its NUL, appended (proto's to_c_string).
static void client_put_c_string(struct buf *out, str s) {
    buf_put(out, s);
    buf_put(out, (str){.ptr = "", .len = 1});
}

void sessions_client_exec(struct sessions_core *core, uint32_t client, str cmd) {
    if (cmd.len == 0) {
        return;
    }
    // The client runs cmd in the world's shell (ORD-109); the world's file goes with it for the
    // log.
    struct buf shell;
    buf_init(&shell, core->a);
    sessions_shell_file(&shell);
    struct buf msg;
    buf_init(&msg, core->a);
    client_put_c_string(&msg, cmd);
    client_put_c_string(&msg, buf_str(&shell));
    struct sessions_client *c = sessions_core_client(core, client);
    if (c != nullptr) {
        (void)sessions_client_send(c, SESSIONS_MSG_EXEC, buf_str(&msg));
    }
    buf_drop(&msg);
    buf_drop(&shell);
}

void sessions_client_update_latest(struct sessions_core *core, uint32_t client) {
    const struct sessions_client *c = sessions_core_client(core, client);
    uint32_t w;
    if (!client_current_tab(core, c, &w)) {
        return;
    }
    struct sessions_tab *t = sessions_core_tab(core, w);
    if (t == nullptr || (t->has_latest && t->latest == client)) {
        return;
    }
    t->has_latest = true;
    t->latest = client;
    if (sessions_opts_tab_number(core, w, STR("tab-size")) == SESSIONS_SIZE_LATEST) {
        sessions_resize_recalculate_size(core, w, false);
    }
    sessions_notify_client(core, "client-active", client);
}

void sessions_client_repeat_timer(struct sessions_core *core, uint32_t client) {
    struct sessions_client *c = sessions_core_client(core, client);
    if (c == nullptr || (c->flags & SESSIONS_CLIENT_REPEAT) == 0) {
        return;
    }
    c->flags &= ~SESSIONS_CLIENT_REPEAT;
    sessions_client_set_key_table(core, client, nullptr);
    sessions_server_status_client(core, client);
}

void sessions_client_click_timer(struct sessions_core *core, uint32_t client) {
    sessions_log_debug("click timer expired");
    struct sessions_client *c = sessions_core_client(core, client);
    if (c == nullptr) {
        return;
    }
    bool triple = (c->flags & SESSIONS_CLIENT_TRIPLECLICK) != 0;
    struct sessions_mouse m = c->click_event;
    c->flags &= ~(SESSIONS_CLIENT_DOUBLECLICK | SESSIONS_CLIENT_TRIPLECLICK);
    if (triple) {
        struct sessions_client_key event = {.key = PLATFORM_KEYC_DOUBLECLICK, .m = m};
        buf_init(&event.buf, core->a);
        (void)sessions_input_handle_key(core, client, &event);
    }
}

// A control client's own flags (server_client_control_flags): control mode is not ported, so a
// pause takes no age.
static uint64_t client_control_flags(str next) {
    if (str_eq(next, STR("pause-after"))) {
        return SESSIONS_CLIENT_CONTROL_PAUSEAFTER;
    }
    if (str_starts_with(next, STR("pause-after="))) {
        str n = str_slice(next, 12, next.len - 12);
        uint64_t v = 0;
        bool ok = n.len != 0;
        for (size_t i = 0; i < n.len && ok; i++) {
            ok = n.ptr[i] >= '0' && n.ptr[i] <= '9';
            v = v * 10 + (uint64_t)(n.ptr[i] - '0');
            ok = ok && v <= UINT32_MAX;
        }
        if (ok) {
            return SESSIONS_CLIENT_CONTROL_PAUSEAFTER;
        }
    }
    if (str_eq(next, STR("no-output"))) {
        return SESSIONS_CLIENT_CONTROL_NOOUTPUT;
    }
    if (str_eq(next, STR("wait-exit"))) {
        return SESSIONS_CLIENT_CONTROL_WAITEXIT;
    }
    return 0;
}

// One flag by name for set_flags.
static void client_set_flag(struct sessions_client *c, str next) {
    bool not = next.len != 0 && next.ptr[0] == '!';
    if (not) {
        next = str_slice(next, 1, next.len - 1);
    }
    uint64_t flag = (c->flags & SESSIONS_CLIENT_CONTROL) != 0 ? client_control_flags(next) : 0;
    if (str_eq(next, STR("read-only"))) {
        flag = SESSIONS_CLIENT_READONLY;
    } else if (str_eq(next, STR("ignore-size"))) {
        flag = SESSIONS_CLIENT_IGNORESIZE;
    } else if (str_eq(next, STR("active-pane"))) {
        flag = SESSIONS_CLIENT_ACTIVEPANE;
    } else if (str_eq(next, STR("no-detach-on-destroy"))) {
        flag = SESSIONS_CLIENT_NO_DETACH_ON_DESTROY;
    }
    if (flag == 0) {
        return;
    }
    sessions_log_debug("client %.*s set flag %.*s", (int)c->name.len, (const char *)c->name.ptr, (int)next.len,
                       (const char *)next.ptr);
    if (not) {
        if ((c->flags & SESSIONS_CLIENT_READONLY) != 0) {
            flag &= ~SESSIONS_CLIENT_READONLY;
        }
        c->flags &= ~flag;
    } else {
        c->flags |= flag;
    }
}

void sessions_client_set_flags(struct sessions_core *core, uint32_t client, str names) {
    struct sessions_client *c = sessions_core_client(core, client);
    if (c == nullptr) {
        return;
    }
    size_t start = 0;
    for (size_t i = 0; i <= names.len; i++) {
        if (i == names.len || names.ptr[i] == ',') {
            client_set_flag(c, str_slice(names, start, i - start));
            start = i + 1;
        }
    }
    char bytes[8];
    for (size_t i = 0; i < 8; i++) {
        bytes[i] = (char)(uint8_t)(c->flags >> (8 * i));
    }
    (void)sessions_client_send(c, SESSIONS_MSG_FLAGS, (str){.ptr = bytes, .len = sizeof bytes});
}

// A name added to a comma-separated list.
static void client_flag_name(struct buf *out, str name) {
    if (out->len != 0) {
        buf_put(out, STR(","));
    }
    buf_put(out, name);
}

void sessions_client_get_flags(const struct sessions_core *core, uint32_t client, struct buf *out) {
    const struct sessions_client *c = sessions_core_client(core, client);
    if (c == nullptr) {
        return;
    }
    struct buf list;
    buf_init(&list, core->a);
    static const struct {
        uint64_t flag;
        const char *name;
    } named[] = {
        {SESSIONS_CLIENT_ATTACHED, "attached"},
        {SESSIONS_CLIENT_FOCUSED, "focused"},
        {SESSIONS_CLIENT_CONTROL, "control-mode"},
        {SESSIONS_CLIENT_IGNORESIZE, "ignore-size"},
        {SESSIONS_CLIENT_NO_DETACH_ON_DESTROY, "no-detach-on-destroy"},
        {SESSIONS_CLIENT_CONTROL_NOOUTPUT, "no-output"},
        {SESSIONS_CLIENT_CONTROL_WAITEXIT, "wait-exit"},
        {SESSIONS_CLIENT_CONTROL_PAUSEAFTER, "pause-after=0"},
        {SESSIONS_CLIENT_READONLY, "read-only"},
        {SESSIONS_CLIENT_ACTIVEPANE, "active-pane"},
        {SESSIONS_CLIENT_SUSPENDED, "suspended"},
        {SESSIONS_CLIENT_UTF8, "UTF-8"},
    };
    for (size_t i = 0; i < sizeof named / sizeof named[0]; i++) {
        if ((c->flags & named[i].flag) != 0) {
            client_flag_name(&list, str_from(named[i].name));
        }
    }
    buf_put(out, buf_str(&list));
    buf_drop(&list);
}

bool sessions_client_get_pane(const struct sessions_core *core, uint32_t client, uint32_t *pane) {
    const struct sessions_client *c = sessions_core_client(core, client);
    uint32_t w;
    if (!client_current_tab(core, c, &w)) {
        return false;
    }
    const struct sessions_tab *t = sessions_core_tab(core, w);
    uint32_t active;
    bool has_active = t != nullptr && sessions_tab_active_pane(t, &active);
    if ((c->flags & SESSIONS_CLIENT_ACTIVEPANE) != 0) {
        const struct sessions_client_tab_pane *tp = vt_map_find(&c->tab_panes, &w);
        if (tp != nullptr) {
            *pane = tp->pane;
            return true;
        }
    }
    if (has_active) {
        *pane = active;
    }
    return has_active;
}

void sessions_client_set_pane(struct sessions_core *core, uint32_t client, uint32_t pane) {
    struct sessions_client *c = sessions_core_client(core, client);
    uint32_t w;
    if (!client_current_tab(core, c, &w)) {
        return;
    }
    bool added;
    struct sessions_client_tab_pane *tp = vt_map_put(&c->tab_panes, &w, &added);
    *tp = (struct sessions_client_tab_pane){.tab = w, .pane = pane};
    sessions_log_debug("%.*s pane now %%%u", (int)c->name.len, (const char *)c->name.ptr, pane);
}

void sessions_server_client_remove_pane(struct sessions_core *core, uint32_t pane) {
    const struct sessions_pane *p = sessions_core_pane(core, pane);
    if (p == nullptr) {
        return;
    }
    uint32_t w = p->tab;
    for (size_t i = 0; i < vt_map_count(&core->clients); i++) {
        const struct sessions_core_client_entry *e = vt_map_at(&core->clients, i);
        const struct sessions_client_tab_pane *tp = vt_map_find(&e->client->tab_panes, &w);
        if (tp != nullptr && tp->pane == pane) {
            (void)vt_map_remove(&e->client->tab_panes, &w, nullptr);
        }
    }
}

void sessions_client_stravis_noslash(str text, struct buf *out) {
    int flags = VT_VIS_OCTAL | VT_VIS_CSTYLE | VT_VIS_TAB | VT_VIS_NL | VT_VIS_NOSLASH;
    vt_utf8_strvis(out, text, flags);
}

// Parsed text, to its first NUL, as lines into a pane's view mode.
static void client_print_lines(struct sessions_core *core, uint32_t pane, str msg) {
    size_t start = 0;
    for (size_t i = 0; i <= msg.len; i++) {
        if (i == msg.len || msg.ptr[i] == '\n') {
            if (i == msg.len && start == msg.len) {
                break;
            }
            sessions_view_mode_add(core, pane, true, str_slice(msg, start, i - start));
            start = i + 1;
        }
    }
}

void sessions_client_print(struct sessions_core *core, const uint32_t *client, bool parse, str text) {
    struct buf msg;
    buf_init(&msg, core->a);
    if (parse) {
        size_t end = 0;
        while (end < text.len && text.ptr[end] != 0) {
            end++;
        }
        buf_put(&msg, str_slice(text, 0, end));
    } else {
        sessions_client_stravis_noslash(text, &msg);
    }
    sessions_log_debug("server_client_print: %.*s", (int)msg.len, (const char *)msg.ptr);
    const struct sessions_client *c = client != nullptr ? sessions_core_client(core, *client) : nullptr;
    if (c == nullptr) {
        buf_drop(&msg);
        return;
    }
    if (!c->has_session || (c->flags & SESSIONS_CLIENT_CONTROL) != 0) {
        // Control mode is not ported: a control client is printed to as a command client.
        struct buf line;
        buf_init(&line, core->a);
        if ((c->flags & SESSIONS_CLIENT_UTF8) == 0) {
            vt_utf8_sanitize(&line, buf_str(&msg));
        } else {
            buf_put(&line, buf_str(&msg));
        }
        buf_put(&line, STR("\n"));
        sessions_file_print(core, client, buf_str(&line));
        buf_drop(&line);
        buf_drop(&msg);
        return;
    }
    uint32_t wp;
    if (sessions_client_get_pane(core, *client, &wp)) {
        sessions_view_mode_enter(core, wp);
        if (parse) {
            client_print_lines(core, wp, buf_str(&msg));
        } else {
            sessions_view_mode_add(core, wp, false, buf_str(&msg));
        }
    }
    buf_drop(&msg);
}

void sessions_client_report_theme(struct sessions_core *core, uint32_t client, enum vt_theme theme) {
    struct sessions_client *c = sessions_core_client(core, client);
    if (c == nullptr) {
        return;
    }
    if (theme == VT_THEME_LIGHT) {
        c->theme = VT_THEME_LIGHT;
        sessions_notify_client(core, "client-light-theme", client);
    } else {
        c->theme = VT_THEME_DARK;
        sessions_notify_client(core, "client-dark-theme", client);
    }
    // Ask for the colours again; 2031 waits for the answer.
    sessions_tty_repeat_requests(core, client, true);
}

void sessions_client_after_resize(struct sessions_core *core, uint32_t client) {
    sessions_resize_recalculate_sizes(core);
    sessions_client_resize_overlay(core, client);
    sessions_server_redraw_client(core, client);
    const struct sessions_client *c = sessions_core_client(core, client);
    if (c != nullptr && c->has_session) {
        sessions_notify_client(core, "client-resized", client);
        sessions_restore_set_offer_soon(core);
    }
}

struct sessions_client_sort_key sessions_client_sort_key(const struct sessions_client *c) {
    struct sessions_client_sort_key k = {
        .name = buf_str(&c->name),
        .created = c->creation_time,
        .activity = c->activity_wall,
    };
    uint32_t xpixel;
    uint32_t ypixel;
    sessions_client_tty_size(c, &k.sx, &k.sy, &xpixel, &ypixel);
    return k;
}

void sessions_client_format_facts(const struct sessions_core *core, uint32_t client,
                                  struct sessions_client_facts *out) {
    const struct sessions_client *c = sessions_core_client(core, client);
    if (c == nullptr) {
        return;
    }
    out->utf8 = (c->flags & SESSIONS_CLIENT_UTF8) != 0;
    out->has_last_session = c->has_last_session;
    out->last_session = c->last_session;
    sessions_client_get_flags(core, client, &out->flags);
    buf_put(&out->term_name, buf_str(&c->term_name));
    sessions_client_default_key_table(core, client, &out->default_key_table);
    sessions_client_tty_facts(c, out);
}

// --- The client half of objects.c ---------------------------------------------------------------

void sessions_client_become_window(struct sessions_core *core, uint32_t client,
                                   const struct sessions_client_window_facts *facts) {
    struct sessions_client *c = sessions_core_client(core, client);
    if (c == nullptr) {
        return;
    }
    c->flags |= SESSIONS_CLIENT_CELLS | SESSIONS_CLIENT_UTF8 | SESSIONS_CLIENT_TERMINAL;
    c->flags &= ~SESSIONS_CLIENT_FOCUSED;
    if (facts->read_only) {
        c->flags |= SESSIONS_CLIENT_READONLY;
    }
    if (facts->ignore_size) {
        c->flags |= SESSIONS_CLIENT_IGNORESIZE;
    }
    buf_clear(&c->cwd);
    sessions_client_usable_cwd(facts->cwd, &c->cwd);
    c->has_cwd = true;
    c->has_pid = true;
    c->pid = facts->pid;
    buf_clear(&c->term_name);
    buf_put(&c->term_name, STR("at-terminal"));
    buf_clear(&c->ttyname);
}

void sessions_client_usable_cwd(str cwd, struct buf *out) {
    if (cwd.len != 0 && platform_is_dir(cwd)) {
        buf_put(out, cwd);
        return;
    }
    if (!sessions_find_home(out)) {
        buf_put(out, STR("/"));
    }
}

void sessions_client_window_tty(struct sessions_core *core, uint32_t client) {
    struct sessions_client *c = sessions_core_client(core, client);
    if (c == nullptr) {
        return;
    }
    sessions_tty_window_blank(core, client);
    c->mouse = (struct sessions_client_mouse){.slider_mpos = -1};
    c->flags |= SESSIONS_CLIENT_CELLS | SESSIONS_CLIENT_TERMINAL;
}

void sessions_client_window_size(struct sessions_core *core, uint32_t client, uint32_t sx, uint32_t sy, uint32_t xpixel,
                                 uint32_t ypixel) {
    sessions_tty_set_size(core, client, sx == 0 ? 80 : sx, sy == 0 ? 24 : sy, xpixel, ypixel);
}

void sessions_client_identify_window(struct sessions_core *core, uint32_t client) {
    struct sessions_client *c = sessions_core_client(core, client);
    if (c == nullptr) {
        return;
    }
    c->flags |= SESSIONS_CLIENT_IDENTIFIED;
    sessions_client_set_name(core, client);
    sessions_log_debug("client %u is a window", client);
}

void sessions_client_start_config(struct sessions_core *core, uint32_t client) {
    if (core->config_finished || vt_map_count(&core->clients) == 0) {
        return;
    }
    const struct sessions_core_client_entry *first = vt_map_at(&core->clients, 0);
    if (first->id == client) {
        sessions_cfg_start(core);
    }
}

void sessions_client_set_theme(struct sessions_core *core, uint32_t client, enum vt_theme theme) {
    struct sessions_client *c = sessions_core_client(core, client);
    if (c == nullptr) {
        return;
    }
    bool has_session = c->has_session;
    uint32_t s = c->session;
    if (has_session) {
        sessions_session_theme_changed(core, &s);
    }
    c = sessions_core_client(core, client);
    if (c == nullptr || c->theme == theme) {
        return;
    }
    c->theme = theme;
    if (!has_session) {
        return;
    }
    switch (theme) {
    case VT_THEME_LIGHT:
        sessions_notify_client(core, "client-light-theme", client);
        break;
    case VT_THEME_DARK:
        sessions_notify_client(core, "client-dark-theme", client);
        break;
    case VT_THEME_UNKNOWN:
        break;
    }
}

void sessions_client_fire_key(struct sessions_core *core, uint32_t client, platform_key_code key, str bytes) {
    if (sessions_core_client(core, client) == nullptr) {
        return;
    }
    struct sessions_client_key event = {.key = key};
    buf_init(&event.buf, core->a);
    buf_put(&event.buf, bytes);
    (void)sessions_input_handle_key(core, client, &event);
}

// The button byte of a window's mouse button.
static uint32_t client_mouse_button(enum sessions_client_mouse_button button) {
    switch (button) {
    case SESSIONS_CLIENT_MOUSE_NONE:
        return 3;
    case SESSIONS_CLIENT_MOUSE_LEFT:
        return SESSIONS_MOUSE_BUTTON_1;
    case SESSIONS_CLIENT_MOUSE_MIDDLE:
        return SESSIONS_MOUSE_BUTTON_2;
    case SESSIONS_CLIENT_MOUSE_RIGHT:
        return SESSIONS_MOUSE_BUTTON_3;
    case SESSIONS_CLIENT_MOUSE_WHEEL_UP:
        return SESSIONS_MOUSE_WHEEL_UP;
    case SESSIONS_CLIENT_MOUSE_WHEEL_DOWN:
        return SESSIONS_MOUSE_WHEEL_DOWN;
    case SESSIONS_CLIENT_MOUSE_WHEEL_LEFT:
        return SESSIONS_MOUSE_BUTTON_6;
    case SESSIONS_CLIENT_MOUSE_WHEEL_RIGHT:
        return SESSIONS_MOUSE_BUTTON_7;
    case SESSIONS_CLIENT_MOUSE_B8:
        return SESSIONS_MOUSE_BUTTON_8;
    case SESSIONS_CLIENT_MOUSE_B9:
        return SESSIONS_MOUSE_BUTTON_9;
    case SESSIONS_CLIENT_MOUSE_B10:
        return SESSIONS_MOUSE_BUTTON_10;
    case SESSIONS_CLIENT_MOUSE_B11:
        return SESSIONS_MOUSE_BUTTON_11;
    }
    return 3;
}

void sessions_client_window_mouse(struct sessions_core *core, uint32_t client,
                                  const struct sessions_client_window_mouse *cm) {
    struct sessions_client *c = sessions_core_client(core, client);
    if (c == nullptr) {
        return;
    }
    uint32_t b = client_mouse_button(cm->button);
    // A wheel has no release.
    if (cm->action == SESSIONS_CLIENT_MOUSE_RELEASE && sessions_mouse_wheel(b)) {
        return;
    }
    if (cm->shift) {
        b |= SESSIONS_MOUSE_MASK_SHIFT;
    }
    if (cm->meta) {
        b |= SESSIONS_MOUSE_MASK_META;
    }
    if (cm->ctrl) {
        b |= SESSIONS_MOUSE_MASK_CTRL;
    }
    if (cm->action == SESSIONS_CLIENT_MOUSE_MOTION) {
        b |= SESSIONS_MOUSE_MASK_DRAG;
    }
    bool release = cm->action == SESSIONS_CLIENT_MOUSE_RELEASE;
    struct sessions_mouse m = {
        .lx = c->mouse.last_x,
        .x = cm->col,
        .ly = c->mouse.last_y,
        .y = cm->row,
        .lb = c->mouse.last_b,
        .sgr_b = b,
        .sgr_type = release ? 'm' : 'M',
        .b = release ? 3 : b,
    };
    c->mouse.last_x = m.x;
    c->mouse.last_y = m.y;
    c->mouse.last_b = m.b;
    struct sessions_client_key event = {.key = PLATFORM_KEYC_MOUSE, .m = m};
    buf_init(&event.buf, core->a);
    (void)sessions_input_handle_key(core, client, &event);
}

void sessions_client_paste(struct sessions_core *core, uint32_t client, str bytes) {
    const struct sessions_client *c = sessions_core_client(core, client);
    uint32_t w;
    if (c == nullptr || !client_current_tab(core, c, &w) || (c->flags & SESSIONS_CLIENT_READONLY) != 0 ||
        bytes.len == 0) {
        return;
    }
    const struct sessions_tab *t = sessions_core_tab(core, w);
    uint32_t wp;
    if (t == nullptr || !sessions_tab_active_pane(t, &wp)) {
        return;
    }
    sessions_client_update_latest(core, client);
    sessions_pane_paste(core, wp, PLATFORM_KEYC_PASTE_START, STR("\x1b[200~"));
    sessions_pane_paste(core, wp, PLATFORM_KEYC_NONE, bytes);
    sessions_pane_paste(core, wp, PLATFORM_KEYC_PASTE_END, STR("\x1b[201~"));
}

void sessions_client_focus(struct sessions_core *core, uint32_t client, bool focused) {
    struct sessions_client *c = sessions_core_client(core, client);
    uint32_t w;
    if (!client_current_tab(core, c, &w)) {
        return;
    }
    if (focused) {
        c->flags |= SESSIONS_CLIENT_FOCUSED;
        sessions_needs_window_status_seen(core);
        sessions_notify_client(core, "client-focus-in", client);
        sessions_tab_update_focus(core, w);
        sessions_client_fire_key(core, client, PLATFORM_KEYC_FOCUS_IN, STR(""));
    } else {
        c->flags &= ~SESSIONS_CLIENT_FOCUSED;
        sessions_tab_update_focus(core, w);
        sessions_notify_client(core, "client-focus-out", client);
        sessions_client_fire_key(core, client, PLATFORM_KEYC_FOCUS_OUT, STR(""));
    }
}

void sessions_client_resized(struct sessions_core *core, uint32_t client, uint32_t sx, uint32_t sy, uint32_t xpixel,
                             uint32_t ypixel) {
    if (sessions_core_client(core, client) == nullptr) {
        return;
    }
    sessions_client_update_latest(core, client);
    sessions_client_window_size(core, client, sx, sy, xpixel, ypixel);
    sessions_tty_invalidate(core, client);
    sessions_client_after_resize(core, client);
}

void sessions_client_clipboard_answer(struct sessions_core *core, uint32_t client, str bytes) {
    if (sessions_core_client(core, client) == nullptr) {
        return;
    }
    struct vt_input_reply reply = {.kind = VT_INPUT_REQUEST_CLIPBOARD, .data = bytes};
    sessions_input_pane_request_reply(core, client, &reply);
    sessions_tty_clipboard_answered(core, client, bytes);
}

void sessions_client_detach_asked(struct sessions_core *core, uint32_t client) {
    struct sessions_client *c = sessions_core_client(core, client);
    if (c == nullptr) {
        return;
    }
    if (c->has_session && (c->flags & SESSIONS_CLIENT_NODETACHFLAGS) == 0) {
        sessions_client_detach(core, client, SESSIONS_MSG_DETACH);
    } else {
        c->flags |= SESSIONS_CLIENT_EXIT;
        c->exit_type = SESSIONS_CLIENT_EXIT_DETACH;
    }
}

void sessions_client_replace(struct sessions_core *core, uint32_t client) {
    struct sessions_client *c = sessions_core_client(core, client);
    if (c == nullptr || (c->flags & SESSIONS_CLIENT_DEAD) != 0) {
        return;
    }
    c->exit_type = SESSIONS_CLIENT_EXIT_REPLACED;
    c->flags |= SESSIONS_CLIENT_EXIT;
}

bool sessions_client_menu(struct sessions_core *core, uint32_t client, str title,
                          const struct sessions_client_menu_line *lines, size_t count,
                          sessions_client_menu_choice *choice, void *data) {
    if (sessions_core_client(core, client) == nullptr) {
        return false;
    }
    return sessions_menu_centred(core, client, title, lines, count, choice, data);
}

struct sessions_client *sessions_client_by_id(const struct sessions_core *core, uint32_t client) {
    return client_any(core, client);
}

bool sessions_client_find(const struct sessions_core *core, str name, uint32_t *client) {
    for (size_t i = 0; i < vt_map_count(&core->clients); i++) {
        const struct sessions_core_client_entry *e = vt_map_at(&core->clients, i);
        if (str_eq(buf_str(&e->client->name), name)) {
            *client = e->id;
            return true;
        }
    }
    return false;
}

bool sessions_client_best(const struct sessions_core *core, uint32_t *client) {
    return sessions_find_best_client(core, nullptr, client);
}

void sessions_client_show_message(struct sessions_core *core, uint32_t client, str text) {
    if (sessions_core_client(core, client) != nullptr) {
        sessions_status_message_set_with(core, client, -1, true, false, false, text);
    }
}

void sessions_client_status_message(struct sessions_core *core, uint32_t client, int32_t delay, bool ignore_styles,
                                    bool ignore_keys, bool no_freeze, str text) {
    if (sessions_core_client(core, client) != nullptr) {
        sessions_status_message_set_with(core, client, delay, ignore_styles, ignore_keys, no_freeze, text);
    }
}

struct sessions_draw_leaving sessions_client_leaving(const struct sessions_core *core, uint32_t client) {
    const struct sessions_client *c = client_any(core, client);
    if (c == nullptr) {
        return (struct sessions_draw_leaving){.kind = SESSIONS_DRAW_LEAVING_SESSION_ENDED};
    }
    switch (c->exit_type) {
    case SESSIONS_CLIENT_EXIT_SHUTDOWN:
        return (struct sessions_draw_leaving){.kind = SESSIONS_DRAW_LEAVING_SERVER_ENDED};
    case SESSIONS_CLIENT_EXIT_REPLACED:
        return (struct sessions_draw_leaving){.kind = SESSIONS_DRAW_LEAVING_REPLACED};
    case SESSIONS_CLIENT_EXIT_DETACH:
        return (struct sessions_draw_leaving){
            .kind = SESSIONS_DRAW_LEAVING_DETACHED, .text = buf_str(&c->exit_session), .has_text = c->has_exit_session};
    case SESSIONS_CLIENT_EXIT_RETURN:
        return (struct sessions_draw_leaving){.kind = SESSIONS_DRAW_LEAVING_SESSION_ENDED,
                                              .text = buf_str(&c->exit_message),
                                              .has_text = c->has_exit_message};
    }
    return (struct sessions_draw_leaving){.kind = SESSIONS_DRAW_LEAVING_SESSION_ENDED};
}

void sessions_client_hold(struct sessions_core *core, uint32_t client) {
    struct sessions_client *c = client_any(core, client);
    if (c != nullptr) {
        c->references++;
    }
}

void sessions_client_release(struct sessions_core *core, uint32_t client) {
    sessions_client_unref(core, client);
}

// Whether a client, live or held, has any of flags.
static bool client_by_id_has(const struct sessions_core *core, uint32_t client, uint64_t flags) {
    const struct sessions_client *c = client_any(core, client);
    return c != nullptr && (c->flags & flags) != 0;
}

bool sessions_client_is_dead(const struct sessions_core *core, uint32_t client) {
    const struct sessions_client *c = client_any(core, client);
    return c == nullptr || (c->flags & SESSIONS_CLIENT_DEAD) != 0;
}

bool sessions_client_is_tool(const struct sessions_core *core, uint32_t client) {
    return client_by_id_has(core, client, SESSIONS_CLIENT_TOOL);
}

bool sessions_client_is_identified(const struct sessions_core *core, uint32_t client) {
    return client_by_id_has(core, client, SESSIONS_CLIENT_CELLS | SESSIONS_CLIENT_IDENTIFIED);
}

bool sessions_client_is_window(const struct sessions_core *core, uint32_t client) {
    return client_by_id_has(core, client, SESSIONS_CLIENT_CELLS);
}

bool sessions_client_is_focused(const struct sessions_core *core, uint32_t client) {
    return client_by_id_has(core, client, SESSIONS_CLIENT_FOCUSED);
}

bool sessions_client_is_attached(const struct sessions_core *core, uint32_t client) {
    return client_by_id_has(core, client, SESSIONS_CLIENT_ATTACHED);
}

bool sessions_client_is_exiting(const struct sessions_core *core, uint32_t client) {
    return client_by_id_has(core, client, SESSIONS_CLIENT_EXIT);
}

bool sessions_client_is_silent(const struct sessions_core *core, uint32_t client) {
    const struct sessions_client *c = client_any(core, client);
    uint64_t something = SESSIONS_CLIENT_TOOL | SESSIONS_CLIENT_CELLS | SESSIONS_CLIENT_IDENTIFIED |
                         SESSIONS_CLIENT_ATTACHED | SESSIONS_CLIENT_DEAD | SESSIONS_CLIENT_EXIT;
    return c != nullptr && c->has_peer && !c->heard && (c->flags & something) == 0;
}

bool sessions_client_is_low_trust(const struct sessions_core *core, uint32_t client) {
    return client_by_id_has(core, client, SESSIONS_CLIENT_LOWTRUST);
}

void sessions_client_exit(struct sessions_core *core, uint32_t client) {
    struct sessions_client *c = sessions_core_client(core, client);
    if (c != nullptr) {
        c->flags |= SESSIONS_CLIENT_EXIT;
    }
}

void sessions_client_become_tool(struct sessions_core *core, uint32_t client, uint32_t pid) {
    struct sessions_client *c = sessions_core_client(core, client);
    if (c == nullptr) {
        return;
    }
    c->flags |= SESSIONS_CLIENT_TOOL | SESSIONS_CLIENT_UTF8;
    c->has_pid = true;
    c->pid = pid;
    buf_clear(&c->ttyname);
    buf_clear(&c->name);
    buf_format(&c->name, "tool-%u", pid);
    sessions_log_debug("client %u is a tool (%.*s)", client, (int)c->name.len, (const char *)c->name.ptr);
}

void sessions_client_rename_tool(struct sessions_core *core, uint32_t client) {
    struct sessions_client *c = sessions_core_client(core, client);
    if (c == nullptr) {
        return;
    }
    buf_clear(&c->name);
    buf_format(&c->name, "tool-%u", c->has_pid ? c->pid : 0);
}

void sessions_client_set_cwd(struct sessions_core *core, uint32_t client, str cwd) {
    struct sessions_client *c = sessions_core_client(core, client);
    if (c != nullptr) {
        buf_clear(&c->cwd);
        buf_put(&c->cwd, cwd);
        c->has_cwd = true;
    }
}

bool sessions_client_of_process(const struct sessions_core *core, uint32_t pid, bool window, uint32_t *client) {
    for (size_t i = 0; i < vt_map_count(&core->clients); i++) {
        const struct sessions_core_client_entry *e = vt_map_at(&core->clients, i);
        const struct sessions_client *c = e->client;
        if ((!window || (c->flags & SESSIONS_CLIENT_CELLS) != 0) && (c->flags & SESSIONS_CLIENT_DEAD) == 0 &&
            c->has_pid && c->pid == pid) {
            *client = e->id;
            return true;
        }
    }
    return false;
}

bool sessions_client_active_pane(const struct sessions_core *core, uint32_t client, uint32_t *pane) {
    uint32_t w;
    if (!client_current_tab(core, client_any(core, client), &w)) {
        return false;
    }
    const struct sessions_tab *t = sessions_core_tab(core, w);
    return t != nullptr && sessions_tab_active_pane(t, pane);
}

bool sessions_client_tab(const struct sessions_core *core, uint32_t client, uint32_t *tab) {
    return client_current_tab(core, client_any(core, client), tab);
}

void sessions_client_caller_register(struct sessions_core *core, sessions_client_caller_fn *f) {
    core->server->caller = f;
}

bool sessions_client_caller_pane(const struct sessions_core *core, uint32_t client, uint32_t *pane) {
    if (core->server->caller != nullptr) {
        return core->server->caller(core, client, pane);
    }
    if (core->registry->caller_pane == nullptr) {
        return false;
    }
    struct sessions_caller_pane cp = core->registry->caller_pane(core, client);
    switch (cp.kind) {
    case SESSIONS_CALLER_PANE:
        *pane = cp.pane;
        return true;
    case SESSIONS_CALLER_NO_PANE:
    case SESSIONS_CALLER_NOT_HERE:
        return false;
    }
    return false;
}

void sessions_client_list(const struct sessions_core *core, struct allocator *a, struct sessions_id_list *out) {
    for (size_t i = 0; i < vt_map_count(&core->clients); i++) {
        const struct sessions_core_client_entry *e = vt_map_at(&core->clients, i);
        sessions_id_list_push(a, out, e->id);
    }
}

void sessions_client_tab_view(const struct sessions_core *core, uint32_t client, uint32_t *ox, uint32_t *oy,
                              uint32_t *sx, uint32_t *sy) {
    *ox = 0;
    *oy = 0;
    *sx = 0;
    *sy = 0;
    if (client_any(core, client) == nullptr) {
        return;
    }
    (void)sessions_tty_window_offset(core, client, ox, oy, sx, sy);
}

uint32_t sessions_client_rows_above(const struct sessions_core *core, uint32_t client) {
    const struct sessions_client *c = client_any(core, client);
    if (c == nullptr || !c->has_session) {
        return 0;
    }
    uint32_t s = c->session;
    uint32_t lines = sessions_status_line_size(core, client);
    if ((sessions_status_message_active(core, client) || sessions_status_prompt_active(core, client)) && lines < 1) {
        lines = 1;
    }
    if (lines != 0 && sessions_opts_session_number(core, &s, STR("status-position")) == 0) {
        return lines;
    }
    return 0;
}

void sessions_client_press(struct sessions_core *core, uint32_t client, str keyname) {
    if (sessions_core_client(core, client) == nullptr) {
        return;
    }
    platform_key_code key;
    if (!sessions_key_from_name(keyname, &key)) {
        return;
    }
    const struct sessions_binding *b = sessions_key_bindings_get(core, STR("root"), key);
    if (b == nullptr) {
        return;
    }
    struct sessions_key_event event = sessions_key_event_of_key(key);
    sessions_key_bindings_dispatch(core, b, nullptr, &client, &event, nullptr, false);
}

uint64_t sessions_client_activity(const struct sessions_core *core, uint32_t client) {
    const struct sessions_client *c = client_any(core, client);
    if (c == nullptr || c->activity_wall < 0) {
        return 0;
    }
    return (uint64_t)c->activity_wall / 1000u;
}
