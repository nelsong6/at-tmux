// A client's making, freeing and fields (client.h; server.h's accessors that only read a field).
// The rest of server-client.c is chunk 10's.
//
// From tmux's server-client.c:
// Copyright (c) 2009 Nicholas Marriott <nicholas.marriott@gmail.com>
// ISC licence: see COPYING.
#include "sessions/client.h"

#include "sessions/core.h"
#include "sessions/environment.h"
#include "sessions/key_bindings.h"
#include "sessions/server.h"
#include "sessions/session.h"
#include "sessions/start.h"

#include "platform/core.h"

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
    sessions_map_init(&c->tab_panes, a, sizeof(struct sessions_client_tab_pane),
                      alignof(struct sessions_client_tab_pane), client_compare_tab);
    buf_init(&c->title, a);
    buf_init(&c->path, a);
    c->theme = SESSIONS_THEME_UNKNOWN;
    sessions_map_init(&c->tab_sizes, a, sizeof(struct sessions_client_tab_size),
                      alignof(struct sessions_client_tab_size), client_compare_tab);
    sessions_pieces_init(&c->parts);
    bool added;
    struct sessions_core_client_entry *e = sessions_map_put(&core->clients, &id, &added);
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
    sessions_map_drop(&c->tab_panes);
    if (c->hold_release != nullptr) {
        sessions_actions_drop(a, c->hold_release);
        ALLOC_DROP(a, c->hold_release, 1);
    }
    buf_drop(&c->title);
    buf_drop(&c->path);
    sessions_map_drop(&c->tab_sizes);
    sessions_pieces_drop(a, &c->parts);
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

enum sessions_theme sessions_client_theme(const struct sessions_client *c) {
    return c->theme;
}

bool sessions_client_tab_size(const struct sessions_client *c, uint32_t tab, uint32_t *sx, uint32_t *sy) {
    const struct sessions_client_tab_size *e = sessions_map_find(&c->tab_sizes, &tab);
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
