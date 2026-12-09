// Who may connect (server-acl.c): users by number, each with write access or read-only. The
// server's own user and root are allowed from the start. A connection is the server's own user's:
// the world's pipe and socket let no other user's process open them.
//
// From tmux's server-acl.c:
// Copyright (c) 2021 Holland Schutte, Jayson Morberg
// Copyright (c) 2021 Dallas Lyons <dallasdlyons@gmail.com>
// ISC licence: see COPYING.
#include "sessions/acl.h"

#include "sessions/client.h"
#include "sessions/core.h"
#include "sessions/server.h"

#include "platform/system.h"

// Read-only (SERVER_ACL_READONLY).
#define ACL_READONLY 0x1u

bool sessions_server_peer_uid(const struct sessions_core *core, uint32_t client, uint32_t *uid) {
    if (sessions_core_client(core, client) == nullptr) {
        return false;
    }
    *uid = platform_uid();
    return true;
}

void sessions_acl_init(struct sessions_core *core) {
    sessions_map_clear(&core->server->acl);
    uint32_t me = platform_uid();
    if (me != 0) {
        sessions_acl_allow(core, 0);
    }
    sessions_acl_allow(core, me);
}

void sessions_acl_display(const struct sessions_core *core, struct platform_buf_list *out) {
    const struct sessions_map *acl = &core->server->acl;
    struct buf line;
    buf_init(&line, alloc_heap());
    for (size_t i = 0; i < sessions_map_count(acl); i++) {
        const struct sessions_acl_user *u = sessions_map_at(acl, i);
        if (u->uid == 0) {
            continue;
        }
        buf_clear(&line);
        if (!platform_user_name(u->uid, &line)) {
            buf_clear(&line);
            buf_put(&line, STR("unknown"));
        }
        buf_put(&line, (u->flags & ACL_READONLY) != 0 ? STR(" (R)") : STR(" (W)"));
        platform_buf_list_push(out, buf_str(&line));
    }
    buf_drop(&line);
}

void sessions_acl_allow(struct sessions_core *core, uint32_t uid) {
    bool added;
    struct sessions_acl_user *u = sessions_map_put(&core->server->acl, &uid, &added);
    if (added) {
        *u = (struct sessions_acl_user){uid, 0};
    }
}

void sessions_acl_deny(struct sessions_core *core, uint32_t uid) {
    (void)sessions_map_remove(&core->server->acl, &uid, nullptr);
}

// Each client of a user's made read-only or not.
static void acl_set_clients(struct sessions_core *core, uint32_t uid, bool read_only) {
    for (size_t i = 0; i < sessions_map_count(&core->clients); i++) {
        const struct sessions_core_client_entry *e = sessions_map_at(&core->clients, i);
        uint32_t peer = 0;
        if (!sessions_server_peer_uid(core, e->id, &peer) || peer != uid) {
            continue;
        }
        if (read_only) {
            e->client->flags |= SESSIONS_CLIENT_READONLY;
        } else {
            e->client->flags &= ~SESSIONS_CLIENT_READONLY;
        }
    }
}

void sessions_acl_allow_write(struct sessions_core *core, uint32_t uid) {
    struct sessions_acl_user *u = sessions_map_find(&core->server->acl, &uid);
    if (u == nullptr) {
        return;
    }
    u->flags &= ~ACL_READONLY;
    acl_set_clients(core, uid, false);
}

void sessions_acl_deny_write(struct sessions_core *core, uint32_t uid) {
    struct sessions_acl_user *u = sessions_map_find(&core->server->acl, &uid);
    if (u == nullptr) {
        return;
    }
    u->flags |= ACL_READONLY;
    acl_set_clients(core, uid, true);
}

bool sessions_acl_join(struct sessions_core *core, uint32_t client) {
    uint32_t uid = 0;
    if (!sessions_server_peer_uid(core, client, &uid)) {
        return false;
    }
    const struct sessions_acl_user *u = sessions_map_find(&core->server->acl, &uid);
    if (u == nullptr) {
        return false;
    }
    if ((u->flags & ACL_READONLY) != 0) {
        sessions_core_client(core, client)->flags |= SESSIONS_CLIENT_READONLY;
    }
    return true;
}
