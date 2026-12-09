// Winlinks (window.c's winlink_*): a tab in a session at an index. They are kept in the session's
// map by index and named by (session, index); a tab lists the winlinks showing it.
//
// From tmux's window.c:
// Copyright (c) 2007 Nicholas Marriott <nicholas.marriott@gmail.com>
// ISC licence: see COPYING.
#include "sessions/session.h"

#include "sessions/core.h"
#include "sessions/server.h"
#include "sessions/tab.h"

bool sessions_winlink_find_by_tab(const struct sessions_session *s, uint32_t tab, uint32_t *idx) {
    for (size_t i = 0; i < sessions_map_count(&s->tabs); i++) {
        const struct sessions_winlink *wl = sessions_map_at(&s->tabs, i);
        if (wl->tab == tab) {
            *idx = wl->idx;
            return true;
        }
    }
    return false;
}

// winlink_next_index: the first free index from idx on, wrapping at INT32_MAX to 0.
static bool winlink_next_free(const struct sessions_session *s, uint32_t idx, uint32_t *out) {
    uint32_t i = idx;
    for (;;) {
        if (sessions_session_winlink(s, i) == nullptr) {
            *out = i;
            return true;
        }
        i = i == (uint32_t)INT32_MAX ? 0 : i + 1;
        if (i == idx) {
            return false;
        }
    }
}

bool sessions_winlink_free_index(const struct sessions_session *s, int32_t idx, uint32_t *out) {
    if (idx < 0) {
        return winlink_next_free(s, (uint32_t)(-(int64_t)idx - 1), out);
    }
    if (sessions_session_winlink(s, (uint32_t)idx) != nullptr) {
        return false;
    }
    *out = (uint32_t)idx;
    return true;
}

uint32_t sessions_winlink_count(const struct sessions_session *s) {
    return (uint32_t)sessions_map_count(&s->tabs);
}

bool sessions_winlink_add(struct sessions_core *core, uint32_t session, int32_t idx, uint32_t tab, uint32_t *out) {
    struct sessions_session *s = sessions_core_session(core, session);
    uint32_t i;
    if (s == nullptr || !sessions_winlink_free_index(s, idx, &i)) {
        return false;
    }
    bool added;
    struct sessions_winlink *wl = sessions_map_put(&s->tabs, &i, &added);
    *wl = (struct sessions_winlink){.idx = i, .tab = tab, .flags = 0};
    sessions_tab_link(core, tab, session, i);
    *out = i;
    return true;
}

void sessions_winlink_set_tab(struct sessions_core *core, uint32_t session, uint32_t idx, uint32_t tab) {
    struct sessions_session *s = sessions_core_session(core, session);
    struct sessions_winlink *wl = s == nullptr ? nullptr : sessions_session_winlink(s, idx);
    if (wl == nullptr) {
        return;
    }
    uint32_t was = wl->tab;
    wl->tab = tab;
    sessions_tab_unlink(core, was, session, idx);
    sessions_tab_link(core, tab, session, idx);
}

void sessions_winlink_remove(struct sessions_core *core, uint32_t session, uint32_t idx) {
    struct sessions_session *s = sessions_core_session(core, session);
    struct sessions_winlink wl;
    if (s == nullptr || !sessions_map_remove(&s->tabs, &idx, &wl)) {
        return;
    }
    sessions_id_list_remove(&s->last, idx);
    sessions_tab_unlink(core, wl.tab, session, idx);
}

bool sessions_winlink_next_index_of(const struct sessions_session *s, uint32_t idx, uint32_t *out) {
    if (idx == UINT32_MAX) {
        return false;
    }
    uint32_t from = idx + 1;
    bool found;
    size_t at = sessions_map_position(&s->tabs, &from, &found);
    if (at == sessions_map_count(&s->tabs)) {
        return false;
    }
    *out = ((const struct sessions_winlink *)sessions_map_at(&s->tabs, at))->idx;
    return true;
}

bool sessions_winlink_previous_index_of(const struct sessions_session *s, uint32_t idx, uint32_t *out) {
    bool found;
    size_t at = sessions_map_position(&s->tabs, &idx, &found);
    if (at == 0) {
        return false;
    }
    *out = ((const struct sessions_winlink *)sessions_map_at(&s->tabs, at - 1))->idx;
    return true;
}

uint32_t sessions_winlink_next_by_number(const struct sessions_session *s, uint32_t idx, uint32_t n) {
    for (uint32_t k = 0; k < n; k++) {
        uint32_t next;
        if (sessions_winlink_next_index_of(s, idx, &next)) {
            idx = next;
        } else if (sessions_map_count(&s->tabs) != 0) {
            idx = ((const struct sessions_winlink *)sessions_map_at(&s->tabs, 0))->idx;
        }
    }
    return idx;
}

uint32_t sessions_winlink_previous_by_number(const struct sessions_session *s, uint32_t idx, uint32_t n) {
    for (uint32_t k = 0; k < n; k++) {
        uint32_t prev;
        size_t count = sessions_map_count(&s->tabs);
        if (sessions_winlink_previous_index_of(s, idx, &prev)) {
            idx = prev;
        } else if (count != 0) {
            idx = ((const struct sessions_winlink *)sessions_map_at(&s->tabs, count - 1))->idx;
        }
    }
    return idx;
}

void sessions_winlink_stack_push(struct sessions_core *core, uint32_t session, uint32_t idx) {
    sessions_winlink_stack_remove(core, session, idx);
    struct sessions_session *s = sessions_core_session(core, session);
    struct sessions_winlink *wl = s == nullptr ? nullptr : sessions_session_winlink(s, idx);
    if (wl == nullptr) {
        return;
    }
    wl->flags |= SESSIONS_WINLINK_VISITED;
    sessions_id_list_insert(core->a, &s->last, 0, idx);
}

void sessions_winlink_stack_remove(struct sessions_core *core, uint32_t session, uint32_t idx) {
    struct sessions_session *s = sessions_core_session(core, session);
    struct sessions_winlink *wl = s == nullptr ? nullptr : sessions_session_winlink(s, idx);
    if (wl == nullptr) {
        return;
    }
    if ((wl->flags & SESSIONS_WINLINK_VISITED) != 0) {
        wl->flags &= ~SESSIONS_WINLINK_VISITED;
        sessions_id_list_remove(&s->last, idx);
    }
}

void sessions_winlink_clear_flags(struct sessions_core *core, uint32_t session, uint32_t idx) {
    const struct sessions_session *s = sessions_core_session(core, session);
    const struct sessions_winlink *wl0 = s == nullptr ? nullptr : sessions_session_winlink(s, idx);
    if (wl0 == nullptr) {
        return;
    }
    struct sessions_tab *t = sessions_core_tab(core, wl0->tab);
    if (t == nullptr) {
        return;
    }
    t->flags &= ~SESSIONS_TAB_ALERTFLAGS;
    size_t n = t->nwinlinks;
    if (n == 0) {
        return;
    }
    struct sessions_winlink_ref *links = ALLOC(core->a, struct sessions_winlink_ref, n);
    for (size_t i = 0; i < n; i++) {
        links[i] = t->winlinks[i];
    }
    for (size_t i = 0; i < n; i++) {
        struct sessions_session *ls = sessions_core_session(core, links[i].session);
        struct sessions_winlink *wl = ls == nullptr ? nullptr : sessions_session_winlink(ls, links[i].idx);
        if (wl != nullptr && (wl->flags & SESSIONS_WINLINK_ALERTFLAGS) != 0) {
            wl->flags &= ~SESSIONS_WINLINK_ALERTFLAGS;
            sessions_server_status_session(core, links[i].session);
        }
    }
    ALLOC_DROP(core->a, links, n);
}

bool sessions_winlink_shuffle_up(struct sessions_core *core, uint32_t session, const uint32_t *idx, bool before,
                                 uint32_t *out) {
    if (idx == nullptr) {
        return false;
    }
    uint32_t at = before ? *idx : *idx + 1;
    struct sessions_session *s = sessions_core_session(core, session);
    if (s == nullptr) {
        return false;
    }
    uint32_t last = at;
    while (last < (uint32_t)INT32_MAX && sessions_session_winlink(s, last) != nullptr) {
        last++;
    }
    if (last == (uint32_t)INT32_MAX) {
        return false;
    }
    // Move everything from last - 1 down to at up one.
    while (last > at) {
        uint32_t from = last - 1;
        s = sessions_core_session(core, session);
        struct sessions_winlink wl;
        if (s == nullptr || !sessions_map_remove(&s->tabs, &from, &wl)) {
            return false;
        }
        uint32_t tab = wl.tab;
        wl.idx = last;
        bool added;
        *(struct sessions_winlink *)sessions_map_put(&s->tabs, &last, &added) = wl;
        for (size_t i = 0; i < s->last.len; i++) {
            if (s->last.items[i] == from) {
                s->last.items[i] = last;
            }
        }
        if (s->has_current && s->current == from) {
            s->current = last;
        }
        sessions_tab_relink(core, tab, session, from, last);
        // The marked pane's winlink moves with it, as its pointer did.
        uint32_t ms;
        uint32_t mi;
        if (sessions_server_marked_winlink(core, &ms, &mi) && ms == session && mi == from) {
            sessions_server_set_marked_winlink(core, session, last);
        }
        last--;
    }
    *out = at;
    return true;
}
