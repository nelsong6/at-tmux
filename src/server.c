// The server's own state (server.h): the marked pane, the message log and the file streams.
//
// From tmux's server.c:
// Copyright (c) 2007 Nicholas Marriott <nicholas.marriott@gmail.com>
// ISC licence: see COPYING.
#include "sessions/server.h"

#include "sessions/core.h"
#include "sessions/file.h"
#include "sessions/ids.h"
#include "sessions/options.h"
#include "sessions/session.h"
#include "sessions/tab.h"

#include "platform/core.h"

#include <string.h>

static int server_compare_uid(const void *key, const void *entry) {
    uint32_t a = *(const uint32_t *)key;
    uint32_t b = ((const struct sessions_acl_user *)entry)->uid;
    return a < b ? -1 : a > b ? 1 : 0;
}

struct sessions_server_state *sessions_server_state_new(struct allocator *a) {
    struct sessions_server_state *s = ALLOC_ZEROED(a, struct sessions_server_state, 1);
    s->a = a;
    s->socket_attached = -1;
    buf_init(&s->socket_path, a);
    platform_buf_list_init(&s->cfg_causes, a);
    platform_buf_list_init(&s->cfg_files, a);
    s->files = sessions_files_new(a);
    sessions_map_init(&s->acl, a, sizeof(struct sessions_acl_user), alignof(struct sessions_acl_user),
                      server_compare_uid);
    SESSIONS_MAP_INIT(&s->dead, a, struct sessions_core_client_entry, sessions_map_compare_u32);
    return s;
}

void sessions_server_state_free(struct sessions_server_state *s) {
    struct allocator *a = s->a;
    if (s->listener != nullptr) {
        platform_listener_free(s->listener);
    }
    buf_drop(&s->socket_path);
    for (size_t i = 0; i < s->messages_len; i++) {
        buf_drop(&s->messages[i].text);
    }
    if (s->messages != nullptr) {
        ALLOC_DROP(a, s->messages, s->messages_cap);
    }
    platform_buf_list_drop(&s->cfg_causes);
    platform_buf_list_drop(&s->cfg_files);
    sessions_map_drop(&s->acl);
    sessions_map_drop(&s->dead);
    sessions_id_list_drop(a, &s->freed);
    sessions_id_list_drop(a, &s->resize_pending);
    sessions_files_free(s->files);
    ALLOC_DROP(a, s, 1);
}

int32_t sessions_server_next_stream(struct sessions_server_state *s) {
    if (s->next_stream < 3) {
        s->next_stream = 3;
    }
    return s->next_stream++;
}

void sessions_server_add_message(struct sessions_core *core, str text) {
    struct sessions_server_state *s = core->server;
    sessions_log_debug("message: %.*s", (int)text.len, text.ptr);
    uint32_t num = s->message_next++;
    if (s->messages_len == s->messages_cap) {
        size_t cap = s->messages_cap == 0 ? 16 : s->messages_cap * 2;
        s->messages = s->messages == nullptr ? ALLOC(s->a, struct sessions_server_message, cap)
                                             : ALLOC_RESIZE(s->a, s->messages, s->messages_cap, cap);
        s->messages_cap = cap;
    }
    struct sessions_server_message *m = &s->messages[s->messages_len++];
    m->num = num;
    m->time = platform_unix_ns();
    buf_init(&m->text, s->a);
    buf_put(&m->text, text);
    int64_t limit = sessions_options_get_number(core, (struct sessions_place){SESSIONS_PLACE_SERVER, 0},
                                                STR("message-limit"));
    uint64_t keep = limit < 0 ? 0 : (uint64_t)limit;
    size_t drop = 0;
    while (drop < s->messages_len && (uint64_t)s->messages[drop].num + keep < (uint64_t)s->message_next) {
        buf_drop(&s->messages[drop].text);
        drop++;
    }
    if (drop > 0) {
        memmove(s->messages, &s->messages[drop], (s->messages_len - drop) * sizeof *s->messages);
        s->messages_len -= drop;
    }
}

void sessions_server_set_marked(struct sessions_core *core, uint32_t session, uint32_t index, uint32_t pane) {
    struct sessions_server_state *s = core->server;
    const struct sessions_session *ss = sessions_core_session(core, session);
    const struct sessions_winlink *wl = ss == nullptr ? nullptr : sessions_session_winlink(ss, index);
    s->has_marked = wl != nullptr;
    if (wl != nullptr) {
        s->marked = (struct sessions_server_marked){session, index, wl->tab, pane};
    }
}

void sessions_server_clear_marked(struct sessions_core *core) {
    core->server->has_marked = false;
}

bool sessions_server_check_marked(const struct sessions_core *core) {
    const struct sessions_server_state *s = core->server;
    if (s == nullptr || !s->has_marked) {
        return false;
    }
    const struct sessions_session *ss = sessions_core_session(core, s->marked.session);
    const struct sessions_winlink *wl = ss == nullptr ? nullptr : sessions_session_winlink(ss, s->marked.index);
    if (wl == nullptr || wl->tab != s->marked.tab) {
        return false;
    }
    const struct sessions_tab *t = sessions_core_tab(core, s->marked.tab);
    return t != nullptr && sessions_id_list_contains(&t->panes, s->marked.pane);
}

bool sessions_server_is_marked(const struct sessions_core *core, uint32_t session, uint32_t index, uint32_t pane) {
    const struct sessions_server_state *s = core->server;
    return s != nullptr && s->has_marked && s->marked.session == session && s->marked.index == index &&
           s->marked.pane == pane && sessions_server_check_marked(core);
}

bool sessions_server_marked_winlink(const struct sessions_core *core, uint32_t *session, uint32_t *idx) {
    if (!sessions_server_check_marked(core)) {
        return false;
    }
    *session = core->server->marked.session;
    *idx = core->server->marked.index;
    return true;
}

bool sessions_server_marked_pane(const struct sessions_core *core, uint32_t *pane) {
    if (!sessions_server_check_marked(core)) {
        return false;
    }
    *pane = core->server->marked.pane;
    return true;
}

void sessions_server_set_marked_winlink(struct sessions_core *core, uint32_t session, uint32_t idx) {
    if (core->server->has_marked) {
        sessions_server_set_marked(core, session, idx, core->server->marked.pane);
    }
}
