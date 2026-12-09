// A session (struct session, session.c): its tabs by index (winlinks), the current one and the
// stack of last ones, options, environment, group.
//
// From tmux's session.c:
// Copyright (c) 2007 Nicholas Marriott <nicholas.marriott@gmail.com>
// ISC licence: see COPYING.
#include "sessions/session.h"

#include "sessions/core.h"
#include "sessions/environment.h"
#include "sessions/notify.h"
#include "sessions/objects.h"
#include "sessions/pane.h"
#include "sessions/restore.h"
#include "sessions/resize.h"
#include "sessions/server.h"
#include "sessions/spawn.h"
#include "sessions/tab.h"
#include "sessions/tty.h"
#include "sessions/ui.h"
#include "sessions/utf8.h"

#include "platform.h"

// A winlink's index and tab, copied out of a session's map while it changes.
struct session_link {
    uint32_t idx;
    uint32_t tab;
    uint32_t flags;
};

static struct session_link *session_links(struct allocator *a, const struct sessions_session *s, size_t *count) {
    size_t n = sessions_map_count(&s->tabs);
    *count = n;
    if (n == 0) {
        return nullptr;
    }
    struct session_link *v = ALLOC(a, struct session_link, n);
    for (size_t i = 0; i < n; i++) {
        const struct sessions_winlink *wl = sessions_map_at(&s->tabs, i);
        v[i] = (struct session_link){.idx = wl->idx, .tab = wl->tab, .flags = wl->flags};
    }
    return v;
}

static void session_links_drop(struct allocator *a, struct session_link *v, size_t count) {
    if (count != 0) {
        ALLOC_DROP(a, v, count);
    }
}

// Puts a winlink into a session's map.
static struct sessions_winlink *session_put(struct sessions_session *s, uint32_t idx, uint32_t tab, uint32_t flags) {
    bool added;
    struct sessions_winlink *wl = sessions_map_put(&s->tabs, &idx, &added);
    *wl = (struct sessions_winlink){.idx = idx, .tab = tab, .flags = flags};
    return wl;
}

struct sessions_winlink *sessions_session_winlink(const struct sessions_session *s, uint32_t idx) {
    return sessions_map_find(&s->tabs, &idx);
}

bool sessions_session_current_tab(const struct sessions_session *s, uint32_t *tab) {
    if (!s->has_current) {
        return false;
    }
    const struct sessions_winlink *wl = sessions_session_winlink(s, s->current);
    if (wl == nullptr) {
        return false;
    }
    *tab = wl->tab;
    return true;
}

bool sessions_session_hidden(const struct sessions_session *s) {
    return (s->flags & SESSIONS_SESSION_HIDDEN) != 0;
}

struct sessions_options *sessions_session_options(struct sessions_session *s) {
    return &s->options;
}

void sessions_session_free(struct sessions_core *core, struct sessions_session *s) {
    buf_drop(&s->name);
    buf_drop(&s->cwd);
    buf_drop(&s->tio);
    sessions_map_drop(&s->tabs);
    sessions_id_list_drop(core->a, &s->last);
    sessions_options_drop(&s->options);
    if (s->environment != nullptr) {
        sessions_environment_free(core->a, s->environment);
    }
    ALLOC_DROP(core->a, s, 1);
}

// --- session.c ---------------------------------------------------------------------------------

bool sessions_session_alive(const struct sessions_core *core, uint32_t session) {
    return sessions_core_session(core, session) != nullptr;
}

bool sessions_session_find(const struct sessions_core *core, str name, uint32_t *session) {
    for (size_t i = 0; i < sessions_map_count(&core->sessions); i++) {
        const struct sessions_core_session_entry *e = sessions_map_at(&core->sessions, i);
        if (str_eq(buf_str(&e->session->name), name)) {
            *session = e->id;
            return true;
        }
    }
    return false;
}

bool sessions_session_find_by_id_str(const struct sessions_core *core, str s, uint32_t *session) {
    uint32_t id;
    if (!sessions_parse_id(s, '$', &id) || !sessions_session_alive(core, id)) {
        return false;
    }
    *session = id;
    return true;
}

static int session_by_name_cmp(const void *a, const void *b, void *context) {
    const struct sessions_core *core = context;
    const struct sessions_session *sa = sessions_core_session(core, *(const uint32_t *)a);
    const struct sessions_session *sb = sessions_core_session(core, *(const uint32_t *)b);
    return str_compare(buf_str(&sa->name), buf_str(&sb->name));
}

struct sessions_id_list sessions_session_by_name(const struct sessions_core *core) {
    struct sessions_id_list l = {0};
    for (size_t i = 0; i < sessions_map_count(&core->sessions); i++) {
        const struct sessions_core_session_entry *e = sessions_map_at(&core->sessions, i);
        sessions_id_list_push(core->a, &l, e->id);
    }
    struct sessions_sort_criteria crit = sessions_sort_criteria(SESSIONS_SORT_NAME, false);
    sessions_sort_by(l.items, l.len, sizeof *l.items, &crit, session_by_name_cmp, (void *)core);
    return l;
}

uint32_t sessions_session_create(struct sessions_core *core, const str *prefix, const str *name, str cwd,
                                 struct sessions_environment *environment, struct sessions_options *options,
                                 const str *tio) {
    struct allocator *a = core->a;
    struct sessions_objects_state *st = core->objects;
    uint32_t order = st->next_session_order;
    st->next_session_order = order + 1;

    struct sessions_session *s = ALLOC_ZEROED(a, struct sessions_session, 1);
    buf_init(&s->name, a);
    uint32_t id;
    if (name != nullptr) {
        id = core->next.session;
        core->next.session = id + 1;
        buf_put(&s->name, *name);
    } else {
        for (;;) {
            id = core->next.session;
            core->next.session = id + 1;
            buf_clear(&s->name);
            if (prefix != nullptr) {
                buf_format(&s->name, "%.*s-%u", (int)prefix->len, prefix->ptr, id);
            } else {
                buf_format(&s->name, "%u", id);
            }
            uint32_t found;
            if (!sessions_session_find(core, buf_str(&s->name), &found)) {
                break;
            }
        }
    }

    int64_t now = platform_unix_ns();
    s->id = id;
    s->order = order;
    buf_init(&s->cwd, a);
    buf_put(&s->cwd, cwd);
    s->created = now;
    s->last_attached = now;
    s->activity = now;
    s->last_activity = now;
    SESSIONS_MAP_INIT(&s->tabs, a, struct sessions_winlink, sessions_map_compare_u32);
    if (options != nullptr) {
        s->options = *options;
        *options = (struct sessions_options){0};
    } else {
        sessions_options_init(&s->options, a);
    }
    buf_init(&s->tio, a);
    if (tio != nullptr) {
        s->has_tio = true;
        buf_put(&s->tio, *tio);
    }
    s->environment = environment;

    bool added;
    struct sessions_core_session_entry *e = sessions_map_put(&core->sessions, &id, &added);
    *e = (struct sessions_core_session_entry){.id = id, .session = s};

    sessions_status_update_cache(core, id);
    sessions_log_debug("new session %.*s $%u", (int)s->name.len, s->name.ptr, id);
    sessions_session_update_activity(core, id, true, now);
    return id;
}

static void session_group_remove(struct sessions_core *core, uint32_t session);

void sessions_session_destroy(struct sessions_core *core, uint32_t session, bool notify_closed, const char *from) {
    struct sessions_session *s = sessions_core_session(core, session);
    if (s == nullptr) {
        return;
    }
    sessions_log_debug("session %.*s destroyed (%s)", (int)s->name.len, s->name.ptr, from);
    if (!s->has_current) {
        return;
    }
    s->has_current = false;
    bool hidden = sessions_session_hidden(s);

    // Out of the sessions now; what follows works on what it had.
    sessions_map_remove(&core->sessions, &session, nullptr);
    if (sessions_map_count(&core->sessions) == 0) {
        sessions_restore_set_closed(core);
    }
    if (!hidden) {
        sessions_status_sessions_changed(core);
    }
    if (notify_closed) {
        sessions_notify_session(core, "session-closed", session);
    }

    sessions_objects_disarm(core, SESSIONS_TIMER_SESSION_LOCK, session);
    session_group_remove(core, session);

    sessions_id_list_clear(&s->last);
    size_t n;
    struct session_link *links = session_links(core->a, s, &n);
    sessions_map_clear(&s->tabs);
    for (size_t i = 0; i < n; i++) {
        sessions_notify_session_tab(core, "tab-unlinked", session, links[i].tab);
        sessions_tab_unlink(core, links[i].tab, session, links[i].idx);
    }
    session_links_drop(core->a, links, n);
    sessions_session_free(core, s);
}

bool sessions_session_check_name(str name, struct buf *out) {
    if (name.len == 0) {
        return false;
    }
    struct buf copy;
    buf_init(&copy, out->a);
    for (size_t i = 0; i < name.len; i++) {
        char c = name.ptr[i];
        buf_put_byte(&copy, c == ':' || c == '.' ? '_' : c);
    }
    sessions_utf8_strvis(out, buf_str(&copy), SESSIONS_OBJECTS_VIS);
    buf_drop(&copy);
    return true;
}

void sessions_session_lock_timer(struct sessions_core *core, uint32_t session) {
    const struct sessions_session *s = sessions_core_session(core, session);
    if (s == nullptr || s->attached == 0) {
        return;
    }
    sessions_server_lock_session(core, session);
    sessions_resize_recalculate_sizes(core);
}

void sessions_session_update_activity(struct sessions_core *core, uint32_t session, bool has_from, int64_t from) {
    struct sessions_session *s = sessions_core_session(core, session);
    if (s == nullptr) {
        return;
    }
    s->activity = has_from ? from : platform_unix_ns();
    uint32_t attached = s->attached;
    sessions_objects_disarm(core, SESSIONS_TIMER_SESSION_LOCK, session);
    if (attached != 0) {
        int64_t secs = sessions_opts_session_number(core, &session, STR("lock-after-time"));
        if (secs != 0) {
            uint64_t after = secs < 0 ? 0 : (uint64_t)secs * 1000;
            sessions_objects_arm(core, SESSIONS_TIMER_SESSION_LOCK, session, after);
        }
    }
}

static const struct sessions_session_group *session_group_of(const struct sessions_core *core, uint32_t session,
                                                              size_t *at) {
    const struct sessions_map *groups = &core->objects->groups;
    for (size_t i = 0; i < sessions_map_count(groups); i++) {
        const struct sessions_session_group *g = sessions_map_at(groups, i);
        if (sessions_id_list_contains(&g->members, session)) {
            if (at != nullptr) {
                *at = i;
            }
            return g;
        }
    }
    return nullptr;
}

bool sessions_session_shown(const struct sessions_core *core, const uint32_t *session, uint32_t *out) {
    if (session == nullptr) {
        return false;
    }
    const struct sessions_session *s = sessions_core_session(core, *session);
    if (s == nullptr) {
        return false;
    }
    if (!sessions_session_hidden(s)) {
        *out = *session;
        return true;
    }
    const struct sessions_session_group *g = session_group_of(core, *session, nullptr);
    if (g == nullptr) {
        return false;
    }
    for (size_t i = 0; i < g->members.len; i++) {
        const struct sessions_session *m = sessions_core_session(core, g->members.items[i]);
        if (m != nullptr && !sessions_session_hidden(m)) {
            *out = g->members.items[i];
            return true;
        }
    }
    return false;
}

bool sessions_session_next_session(const struct sessions_core *core, uint32_t session,
                                   const struct sessions_sort_criteria *crit, uint32_t *out) {
    if (sessions_map_count(&core->sessions) == 0 || !sessions_session_alive(core, session)) {
        return false;
    }
    struct sessions_id_list l = sessions_sort_sessions(core, crit);
    size_t n = l.len;
    size_t i;
    if (!sessions_id_list_position(&l, session, &i)) {
        fault("session not found in sorted list");
    }
    for (size_t k = 0; k < n; k++) {
        i++;
        if (i == n) {
            i = 0;
        }
        if (!sessions_session_hidden(sessions_core_session(core, l.items[i]))) {
            break;
        }
    }
    *out = l.items[i];
    sessions_id_list_drop(core->a, &l);
    return true;
}

bool sessions_session_previous_session(const struct sessions_core *core, uint32_t session,
                                       const struct sessions_sort_criteria *crit, uint32_t *out) {
    if (sessions_map_count(&core->sessions) == 0 || !sessions_session_alive(core, session)) {
        return false;
    }
    struct sessions_id_list l = sessions_sort_sessions(core, crit);
    size_t n = l.len;
    size_t i;
    if (!sessions_id_list_position(&l, session, &i)) {
        fault("session not found in sorted list");
    }
    for (size_t k = 0; k < n; k++) {
        if (i == 0) {
            i = n;
        }
        i--;
        if (!sessions_session_hidden(sessions_core_session(core, l.items[i]))) {
            break;
        }
    }
    *out = l.items[i];
    sessions_id_list_drop(core->a, &l);
    return true;
}

STATUS enum status sessions_session_attach(struct sessions_core *core, uint32_t session, uint32_t tab, int32_t idx,
                                           uint32_t *out, struct error *err) {
    uint32_t i;
    if (!sessions_winlink_add(core, session, idx, tab, &i)) {
        error_set(err, "index in use: %d", (int)idx);
        return status_failed;
    }
    sessions_notify_session_tab(core, "tab-linked", session, tab);
    sessions_session_group_synchronize_from(core, session);
    *out = i;
    return status_ok;
}

// session_keep_alive: open keep-alive-tab in a session that has just lost its last tab. A
// keep-alive tab whose program ended within a second of opening is not replaced, so a shell that
// cannot start does not respawn forever.
static bool session_keep_alive(struct sessions_core *core, uint32_t session, uint32_t gone_flags, bool gone_empty,
                               int64_t gone_created) {
    str value = sessions_opts_session_string(core, &session, STR("keep-alive-tab"));
    const struct sessions_session *s = sessions_core_session(core, session);
    bool closing = s != nullptr && (s->flags & SESSIONS_SESSION_CLOSING) != 0;
    if (value.len == 0 || closing) {
        return false;
    }
    if ((gone_flags & SESSIONS_TAB_KEEPALIVE) != 0 && gone_empty) {
        int64_t age = platform_unix_ns() - gone_created;
        if (age < 1000000000) {
            return false;
        }
    }

    struct sessions_session *sm = sessions_core_session(core, session);
    if (sm != nullptr) {
        sm->has_current = false;
    }
    struct buf name;
    buf_init(&name, core->a);
    buf_put(&name, value);
    uint32_t idx;
    struct error err;
    bool ok = sessions_spawn_keep_alive_window(core, session, buf_str(&name), &idx, &err) == status_ok;
    buf_drop(&name);
    if (!ok) {
        str cause = error_text(&err);
        sessions_log_debug("session_keep_alive: %.*s", (int)cause.len, cause.ptr);
        return false;
    }
    sm = sessions_core_session(core, session);
    const struct sessions_winlink *wl = sm == nullptr ? nullptr : sessions_session_winlink(sm, idx);
    if (wl != nullptr) {
        struct sessions_tab *t = sessions_core_tab(core, wl->tab);
        if (t != nullptr) {
            t->flags |= SESSIONS_TAB_KEEPALIVE;
        }
    }
    return true;
}

bool sessions_session_detach(struct sessions_core *core, uint32_t session, uint32_t idx) {
    struct sessions_session *s = sessions_core_session(core, session);
    const struct sessions_winlink *wl0 = s == nullptr ? nullptr : sessions_session_winlink(s, idx);
    if (wl0 == nullptr) {
        return false;
    }
    uint32_t tab = wl0->tab;
    bool is_current = s->has_current && s->current == idx;
    if (is_current && sessions_session_last(core, session) != 0 &&
        sessions_session_previous(core, session, false) != 0) {
        sessions_session_next(core, session, false);
    }

    struct sessions_winlink *wl = sessions_session_winlink(s, idx);
    if (wl != nullptr) {
        wl->flags &= ~SESSIONS_WINLINK_ALERTFLAGS;
    }
    sessions_notify_session_tab(core, "tab-unlinked", session, tab);
    sessions_winlink_stack_remove(core, session, idx);
    sessions_tab_add_ref(core, tab, "session_detach");
    sessions_winlink_remove(core, session, idx);

    uint32_t gone_flags = 0;
    bool gone_empty = true;
    int64_t gone_created = platform_unix_ns();
    const struct sessions_tab *t = sessions_core_tab(core, tab);
    if (t != nullptr) {
        gone_flags = t->flags;
        gone_empty = t->panes.len == 0;
        gone_created = t->created;
    }
    s = sessions_core_session(core, session);
    bool empty = s != nullptr && sessions_map_count(&s->tabs) == 0 &&
                 !session_keep_alive(core, session, gone_flags, gone_empty, gone_created);
    sessions_tab_remove_ref(core, tab, "session_detach");

    sessions_session_group_synchronize_from(core, session);
    return empty;
}

bool sessions_session_has(const struct sessions_core *core, uint32_t session, uint32_t tab) {
    const struct sessions_tab *t = sessions_core_tab(core, tab);
    if (t == nullptr) {
        return false;
    }
    for (size_t i = 0; i < t->nwinlinks; i++) {
        if (t->winlinks[i].session == session) {
            return true;
        }
    }
    return false;
}

bool sessions_session_is_linked(const struct sessions_core *core, uint32_t session, uint32_t tab) {
    const struct sessions_tab *t = sessions_core_tab(core, tab);
    uint32_t refs = t == nullptr ? 0 : t->references;
    const struct sessions_session_group *g = session_group_of(core, session, nullptr);
    if (g != nullptr) {
        return refs != (uint32_t)g->members.len;
    }
    return refs != 1;
}

static bool session_next_alert(const struct sessions_session *s, bool has, uint32_t from, uint32_t *out) {
    uint32_t cur = from;
    while (has) {
        if ((sessions_session_winlink(s, cur)->flags & SESSIONS_WINLINK_ALERTFLAGS) != 0) {
            *out = cur;
            return true;
        }
        has = sessions_winlink_next_index_of(s, cur, &cur);
    }
    return false;
}

static bool session_previous_alert(const struct sessions_session *s, bool has, uint32_t from, uint32_t *out) {
    uint32_t cur = from;
    while (has) {
        if ((sessions_session_winlink(s, cur)->flags & SESSIONS_WINLINK_ALERTFLAGS) != 0) {
            *out = cur;
            return true;
        }
        has = sessions_winlink_previous_index_of(s, cur, &cur);
    }
    return false;
}

int32_t sessions_session_next(struct sessions_core *core, uint32_t session, bool alert) {
    const struct sessions_session *s = sessions_core_session(core, session);
    if (s == nullptr || !s->has_current) {
        return -1;
    }
    uint32_t wl;
    bool has = sessions_winlink_next_index_of(s, s->current, &wl);
    if (alert) {
        has = session_next_alert(s, has, wl, &wl);
    }
    if (!has) {
        has = sessions_map_count(&s->tabs) != 0;
        if (has) {
            wl = ((const struct sessions_winlink *)sessions_map_at(&s->tabs, 0))->idx;
        }
        if (alert) {
            has = session_next_alert(s, has, wl, &wl);
            if (!has) {
                return -1;
            }
        }
    }
    return sessions_session_set_current(core, session, has ? &wl : nullptr);
}

int32_t sessions_session_previous(struct sessions_core *core, uint32_t session, bool alert) {
    const struct sessions_session *s = sessions_core_session(core, session);
    if (s == nullptr || !s->has_current) {
        return -1;
    }
    uint32_t wl;
    bool has = sessions_winlink_previous_index_of(s, s->current, &wl);
    if (alert) {
        has = session_previous_alert(s, has, wl, &wl);
    }
    if (!has) {
        size_t n = sessions_map_count(&s->tabs);
        has = n != 0;
        if (has) {
            wl = ((const struct sessions_winlink *)sessions_map_at(&s->tabs, n - 1))->idx;
        }
        if (alert) {
            has = session_previous_alert(s, has, wl, &wl);
            if (!has) {
                return -1;
            }
        }
    }
    return sessions_session_set_current(core, session, has ? &wl : nullptr);
}

int32_t sessions_session_select(struct sessions_core *core, uint32_t session, uint32_t idx) {
    const struct sessions_session *s = sessions_core_session(core, session);
    bool has = s != nullptr && sessions_session_winlink(s, idx) != nullptr;
    return sessions_session_set_current(core, session, has ? &idx : nullptr);
}

int32_t sessions_session_last(struct sessions_core *core, uint32_t session) {
    const struct sessions_session *s = sessions_core_session(core, session);
    if (s == nullptr || s->last.len == 0) {
        return -1;
    }
    uint32_t wl = s->last.items[0];
    if (s->has_current && s->current == wl) {
        return 1;
    }
    return sessions_session_set_current(core, session, &wl);
}

int32_t sessions_session_set_current(struct sessions_core *core, uint32_t session, const uint32_t *idx) {
    if (idx == nullptr) {
        return -1;
    }
    uint32_t wl = *idx;
    struct sessions_session *s = sessions_core_session(core, session);
    if (s == nullptr) {
        return -1;
    }
    if (s->has_current && s->current == wl) {
        return 1;
    }
    bool has_old = s->has_current;
    uint32_t old = s->current;
    uint32_t old_tab;
    bool has_old_tab = sessions_session_current_tab(s, &old_tab);
    sessions_winlink_stack_remove(core, session, wl);
    if (has_old) {
        sessions_winlink_stack_push(core, session, old);
    }
    s->has_current = true;
    s->current = wl;
    uint32_t new_tab = sessions_session_winlink(s, wl)->tab;
    if (sessions_opts_server_number(core, STR("focus-events")) != 0) {
        if (has_old_tab) {
            sessions_tab_update_focus(core, old_tab);
        }
        sessions_tab_update_focus(core, new_tab);
    }
    sessions_winlink_clear_flags(core, session, wl);
    sessions_needs_window_status_seen(core);
    sessions_tab_update_activity(core, new_tab);
    sessions_tty_update_window_offset(core, new_tab);
    sessions_notify_session(core, "session-tab-changed", session);
    return 0;
}

bool sessions_session_group_contains(const struct sessions_core *core, uint32_t session, str *out) {
    const struct sessions_session_group *g = session_group_of(core, session, nullptr);
    if (g == nullptr) {
        return false;
    }
    *out = g->name;
    return true;
}

bool sessions_session_group_find(const struct sessions_core *core, str name) {
    return sessions_map_find(&core->objects->groups, &name) != nullptr;
}

static struct sessions_session_group *session_group_get(struct sessions_core *core, str name) {
    bool added;
    struct sessions_session_group *g = sessions_map_put(&core->objects->groups, &name, &added);
    if (added) {
        buf_init(&g->owned, core->a);
        buf_put(&g->owned, name);
        g->name = buf_str(&g->owned);
        g->members = (struct sessions_id_list){0};
    }
    return g;
}

void sessions_session_group_new(struct sessions_core *core, str name) {
    session_group_get(core, name);
}

void sessions_session_group_add(struct sessions_core *core, str group, uint32_t session) {
    if (session_group_of(core, session, nullptr) == nullptr) {
        struct sessions_session_group *g = session_group_get(core, group);
        sessions_id_list_push(core->a, &g->members, session);
    }
}

// session_group_remove: out of its group; an emptied group goes.
static void session_group_remove(struct sessions_core *core, uint32_t session) {
    size_t at;
    if (session_group_of(core, session, &at) == nullptr) {
        return;
    }
    struct sessions_session_group *g = sessions_map_at(&core->objects->groups, at);
    sessions_id_list_remove(&g->members, session);
    if (g->members.len == 0) {
        buf_drop(&g->owned);
        sessions_id_list_drop(core->a, &g->members);
        sessions_map_remove_at(&core->objects->groups, at);
    }
}

uint32_t sessions_session_group_count(const struct sessions_core *core, str group) {
    const struct sessions_session_group *g = sessions_map_find(&core->objects->groups, &group);
    return g == nullptr ? 0 : (uint32_t)g->members.len;
}

uint32_t sessions_session_group_attached_count(const struct sessions_core *core, str group) {
    const struct sessions_session_group *g = sessions_map_find(&core->objects->groups, &group);
    if (g == nullptr) {
        return 0;
    }
    uint32_t n = 0;
    for (size_t i = 0; i < g->members.len; i++) {
        const struct sessions_session *s = sessions_core_session(core, g->members.items[i]);
        if (s != nullptr) {
            n += s->attached;
        }
    }
    return n;
}

static void session_synchronize1(struct sessions_core *core, uint32_t target, uint32_t session);

void sessions_session_group_synchronize_to(struct sessions_core *core, uint32_t session) {
    const struct sessions_session_group *g = session_group_of(core, session, nullptr);
    if (g == nullptr) {
        return;
    }
    for (size_t i = 0; i < g->members.len; i++) {
        if (g->members.items[i] != session) {
            session_synchronize1(core, g->members.items[i], session);
            return;
        }
    }
}

void sessions_session_group_synchronize_from(struct sessions_core *core, uint32_t target) {
    const struct sessions_session_group *g = session_group_of(core, target, nullptr);
    if (g == nullptr) {
        return;
    }
    struct sessions_id_list others = {0};
    for (size_t i = 0; i < g->members.len; i++) {
        if (g->members.items[i] != target) {
            sessions_id_list_push(core->a, &others, g->members.items[i]);
        }
    }
    for (size_t i = 0; i < others.len; i++) {
        session_synchronize1(core, target, others.items[i]);
    }
    sessions_id_list_drop(core->a, &others);
}

// session_group_synchronize1: session gets target's winlinks, keeping its current tab, last stack
// and alerts where the index still is.
static void session_synchronize1(struct sessions_core *core, uint32_t target, uint32_t session) {
    struct allocator *a = core->a;
    const struct sessions_session *ts = sessions_core_session(core, target);
    if (ts == nullptr) {
        return;
    }
    // An empty session is on its way out.
    if (sessions_map_count(&ts->tabs) == 0) {
        return;
    }
    size_t ntarget;
    struct session_link *target_links = session_links(a, ts, &ntarget);
    bool has_target_current = ts->has_current;
    uint32_t target_current = ts->current;

    // If the current tab has vanished, move to the next now.
    struct sessions_session *s = sessions_core_session(core, session);
    if (s != nullptr && s->has_current) {
        bool found = false;
        for (size_t i = 0; i < ntarget; i++) {
            found = found || target_links[i].idx == s->current;
        }
        if (!found && sessions_session_last(core, session) != 0 &&
            sessions_session_previous(core, session, false) != 0) {
            sessions_session_next(core, session, false);
        }
    }

    s = sessions_core_session(core, session);
    if (s == nullptr) {
        session_links_drop(a, target_links, ntarget);
        return;
    }
    struct sessions_map old_windows = s->tabs;
    SESSIONS_MAP_INIT(&s->tabs, a, struct sessions_winlink, sessions_map_compare_u32);
    struct sessions_id_list old_last = s->last;
    s->last = (struct sessions_id_list){0};
    bool has_cur = s->has_current;
    uint32_t cur = s->current;

    // Link all the target's tabs.
    for (size_t i = 0; i < ntarget; i++) {
        session_put(s, target_links[i].idx, target_links[i].tab, target_links[i].flags & SESSIONS_WINLINK_ALERTFLAGS);
        sessions_tab_link(core, target_links[i].tab, session, target_links[i].idx);
        sessions_notify_session_tab(core, "tab-linked", session, target_links[i].tab);
    }

    // The current tab, at the same index (or the target's).
    if (has_cur) {
        s->has_current = sessions_session_winlink(s, cur) != nullptr;
        s->current = cur;
    } else {
        s->has_current = has_target_current && sessions_session_winlink(s, target_current) != nullptr;
        s->current = target_current;
    }
    if (!s->has_current) {
        s->current = 0;
    }
    // The last stack, where its indexes still are.
    for (size_t i = 0; i < old_last.len; i++) {
        struct sessions_winlink *wl = sessions_session_winlink(s, old_last.items[i]);
        if (wl != nullptr) {
            wl->flags |= SESSIONS_WINLINK_VISITED;
            sessions_id_list_push(a, &s->last, old_last.items[i]);
        }
    }

    // Then the old winlinks go.
    for (size_t i = 0; i < sessions_map_count(&old_windows); i++) {
        const struct sessions_winlink *old = sessions_map_at(&old_windows, i);
        bool still = false;
        for (size_t j = 0; j < sessions_map_count(&s->tabs); j++) {
            still = still || ((const struct sessions_winlink *)sessions_map_at(&s->tabs, j))->tab == old->tab;
        }
        if (!still) {
            sessions_notify_session_tab(core, "tab-unlinked", session, old->tab);
        }
        sessions_tab_unlink(core, old->tab, session, old->idx);
    }
    sessions_map_drop(&old_windows);
    sessions_id_list_drop(a, &old_last);
    session_links_drop(a, target_links, ntarget);
}

void sessions_session_renumber_windows(struct sessions_core *core, uint32_t session) {
    struct allocator *a = core->a;
    int64_t base_option = sessions_opts_session_number(core, &session, STR("base-index"));
    uint32_t base = base_option < 0 ? 0 : (uint32_t)base_option;
    uint32_t marked_session;
    uint32_t marked_idx;
    bool marked = sessions_server_marked_winlink(core, &marked_session, &marked_idx);
    struct sessions_session *s = sessions_core_session(core, session);
    if (s == nullptr) {
        return;
    }
    struct sessions_map old_wins = s->tabs;
    SESSIONS_MAP_INIT(&s->tabs, a, struct sessions_winlink, sessions_map_compare_u32);
    struct sessions_id_list old_last = s->last;
    s->last = (struct sessions_id_list){0};
    bool has_old_cur = s->has_current;
    uint32_t old_cur = s->current;

    uint32_t new_idx = base;
    uint32_t new_cur = 0;
    bool has_new_marked = false;
    uint32_t new_marked = 0;
    for (size_t i = 0; i < sessions_map_count(&old_wins); i++) {
        const struct sessions_winlink *wl = sessions_map_at(&old_wins, i);
        session_put(s, new_idx, wl->tab, wl->flags & SESSIONS_WINLINK_ALERTFLAGS);
        sessions_tab_link(core, wl->tab, session, new_idx);
        if (marked && marked_session == session && marked_idx == wl->idx) {
            has_new_marked = true;
            new_marked = new_idx;
        }
        if (has_old_cur && old_cur == wl->idx) {
            new_cur = new_idx;
        }
        new_idx++;
    }

    // The last stack, by tab: its first winlink in the new numbering.
    for (size_t i = 0; i < old_last.len; i++) {
        const struct sessions_winlink *old = sessions_map_find(&old_wins, &old_last.items[i]);
        if (old == nullptr) {
            continue;
        }
        for (size_t j = 0; j < sessions_map_count(&s->tabs); j++) {
            struct sessions_winlink *wl = sessions_map_at(&s->tabs, j);
            if (wl->tab == old->tab) {
                wl->flags |= SESSIONS_WINLINK_VISITED;
                sessions_id_list_push(a, &s->last, wl->idx);
                break;
            }
        }
    }
    s->has_current = sessions_session_winlink(s, new_cur) != nullptr;
    s->current = s->has_current ? new_cur : 0;

    if (has_new_marked) {
        sessions_server_set_marked_winlink(core, session, new_marked);
    }

    // The old winlinks go (their tabs' references with them).
    for (size_t i = 0; i < sessions_map_count(&old_wins); i++) {
        const struct sessions_winlink *wl = sessions_map_at(&old_wins, i);
        sessions_tab_unlink(core, wl->tab, session, wl->idx);
    }
    sessions_map_drop(&old_wins);
    sessions_id_list_drop(a, &old_last);
}

void sessions_session_theme_changed(struct sessions_core *core, const uint32_t *session) {
    const struct sessions_session *s = session == nullptr ? nullptr : sessions_core_session(core, *session);
    if (s == nullptr) {
        return;
    }
    for (size_t i = 0; i < sessions_map_count(&s->tabs); i++) {
        const struct sessions_winlink *wl = sessions_map_at(&s->tabs, i);
        const struct sessions_tab *t = sessions_core_tab(core, wl->tab);
        if (t == nullptr) {
            continue;
        }
        for (size_t j = 0; j < t->panes.len; j++) {
            struct sessions_pane *p = sessions_core_pane(core, t->panes.items[j]);
            if (p != nullptr) {
                p->flags |= SESSIONS_PANE_THEMECHANGED;
            }
        }
    }
}

void sessions_session_update_history(struct sessions_core *core, uint32_t session) {
    int64_t limit_option = sessions_opts_session_number(core, &session, STR("history-limit"));
    uint32_t limit = limit_option < 0 ? 0 : (uint32_t)limit_option;
    const struct sessions_session *s = sessions_core_session(core, session);
    if (s == nullptr) {
        return;
    }
    for (size_t i = 0; i < sessions_map_count(&s->tabs); i++) {
        const struct sessions_winlink *wl = sessions_map_at(&s->tabs, i);
        const struct sessions_tab *t = sessions_core_tab(core, wl->tab);
        if (t == nullptr) {
            continue;
        }
        for (size_t j = 0; j < t->panes.len; j++) {
            struct sessions_pane *p = sessions_core_pane(core, t->panes.items[j]);
            if (p == nullptr) {
                continue;
            }
            uint32_t osize = p->base.grid.hsize;
            p->base.grid.hlimit = limit;
            sessions_grid_collect_history(&p->base.grid, true);
            if (p->base.grid.hsize != osize) {
                sessions_log_debug("session_update_history: %%%u %u -> %u", p->id, osize, p->base.grid.hsize);
            }
        }
    }
}
