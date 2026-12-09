// ix: end, access; the noun is shared (other pieces add verbs: `ix move`). start-server
// (cmd_start_server_entry) does nothing on the server: the command role starts a server for it
// when it finds none, and it answers once there is one (`-N start-server` asks whether a server is
// up).
//
// From tmux's cmd-kill-server.c:
// Copyright (c) 2007 Nicholas Marriott <nicholas.marriott@gmail.com>
// From tmux's cmd-server-access.c:
// Copyright (c) 2021 Dallas Lyons <dallasdlyons@gmail.com>
// ISC licence: see COPYING.
#include "sessions/commands.h"

#include "platform/system.h"
#include "platform/text.h"
#include "sessions/acl.h"
#include "sessions/client.h"
#include "sessions/core.h"
#include "sessions/server.h"

// cmd_kill_server_exec: the server ends as on SIGTERM (server_signal's SIGTERM arm).
enum sessions_cmd_result sessions_commands_ix_end(struct sessions_core *core) {
    core->server->exit = true;
    sessions_server_send_exit(core);
    return SESSIONS_CMD_NORMAL;
}

static bool ix_acl_has(const struct sessions_core *core, uint32_t uid) {
    return sessions_map_find(&core->server->acl, &uid) != nullptr;
}

// Every client whose peer is this user exits with the message (cmd_server_access_deny's loop).
static void ix_exit_clients_of(struct sessions_core *core, uint32_t uid, str message) {
    for (size_t i = 0; i < sessions_map_count(&core->clients); i++) {
        const struct sessions_core_client_entry *e = sessions_map_at(&core->clients, i);
        uint32_t peer = 0;
        if (!sessions_server_peer_uid(core, e->id, &peer) || peer != uid) {
            continue;
        }
        buf_clear(&e->client->exit_message);
        buf_put(&e->client->exit_message, message);
        e->client->has_exit_message = true;
        e->client->flags |= SESSIONS_CLIENT_EXIT;
    }
}

static enum sessions_cmd_result ix_access_user(struct sessions_core *core, struct sessions_item *item,
                                               const struct lang_ix_access *r, uint32_t uid, str pw_name) {
    if (uid == 0 || uid == platform_uid()) {
        sessions_item_errorf(item, "%.*s owns the server, can't change access", (int)pw_name.len, pw_name.ptr);
        return SESSIONS_CMD_ERROR;
    }
    if (r->add && r->deny) {
        sessions_item_error(item, STR("-a and -d cannot be used together"));
        return SESSIONS_CMD_ERROR;
    }
    if (r->write && r->read_only) {
        sessions_item_error(item, STR("-r and -w cannot be used together"));
        return SESSIONS_CMD_ERROR;
    }

    if (r->deny) {
        if (!ix_acl_has(core, uid)) {
            sessions_item_errorf(item, "user %.*s not found", (int)pw_name.len, pw_name.ptr);
            return SESSIONS_CMD_ERROR;
        }
        ix_exit_clients_of(core, uid, STR("access not allowed"));
        sessions_acl_deny(core, uid);
        return SESSIONS_CMD_NORMAL;
    }
    if (r->add) {
        if (ix_acl_has(core, uid)) {
            sessions_item_errorf(item, "user %.*s is already added", (int)pw_name.len, pw_name.ptr);
            return SESSIONS_CMD_ERROR;
        }
        sessions_acl_allow(core, uid);
        // Not done: -r or -w may come with -a.
    } else if ((r->read_only || r->write) && !ix_acl_has(core, uid)) {
        // -r or -w adds a user not yet added.
        sessions_acl_allow(core, uid);
    }

    if (r->write || r->read_only) {
        if (!ix_acl_has(core, uid)) {
            sessions_item_errorf(item, "user %.*s not found", (int)pw_name.len, pw_name.ptr);
            return SESSIONS_CMD_ERROR;
        }
        if (r->write) {
            sessions_acl_allow_write(core, uid);
        } else {
            sessions_acl_deny_write(core, uid);
        }
    }
    return SESSIONS_CMD_NORMAL;
}

enum sessions_cmd_result sessions_commands_ix_access(struct sessions_core *core, struct sessions_item *item,
                                                     const struct lang_ix_access *r) {
    if (r->list) {
        struct platform_buf_list lines;
        platform_buf_list_init(&lines, item->a);
        sessions_acl_display(core, &lines);
        for (size_t i = 0; i < lines.len; i++) {
            sessions_item_print(item, buf_str(&lines.items[i]));
        }
        platform_buf_list_drop(&lines);
        return SESSIONS_CMD_NORMAL;
    }
    if (!r->has_user) {
        sessions_item_error(item, STR("missing user argument"));
        return SESSIONS_CMD_ERROR;
    }
    struct buf name;
    struct buf pw_name;
    buf_init(&name, item->a);
    buf_init(&pw_name, item->a);
    sessions_commands_expand_from_target(core, item, r->user, &name);
    uint32_t uid = 0;
    bool found = name.len != 0 && platform_user_by_name(buf_str(&name), &uid, &pw_name);
    enum sessions_cmd_result result;
    if (!found) {
        str n = buf_str(&name);
        sessions_item_errorf(item, "unknown user: %.*s", (int)n.len, n.ptr);
        result = SESSIONS_CMD_ERROR;
    } else {
        result = ix_access_user(core, item, r, uid, buf_str(&pw_name));
    }
    buf_drop(&pw_name);
    buf_drop(&name);
    return result;
}

static enum sessions_cmd_result ix_cmd_end(struct sessions_core *core, struct sessions_item *item) {
    (void)item;
    return sessions_commands_ix_end(core);
}

static enum sessions_cmd_result ix_cmd_access(struct sessions_core *core, struct sessions_item *item) {
    const struct lang_ix_access *r = lang_request_get_ix_access(item->request);
    if (r == nullptr) {
        return sessions_commands_wrong(item);
    }
    return sessions_commands_ix_access(core, item, r);
}

// cmd_start_server_entry: the server is up; nothing more to do.
static enum sessions_cmd_result ix_cmd_start(struct sessions_core *core, struct sessions_item *item) {
    (void)core;
    (void)item;
    return SESSIONS_CMD_NORMAL;
}

const struct sessions_command_entry sessions_cmd_ix_end = {
    .piece = "sessions",
    .noun = "ix",
    .verb = "end",
    .old_name = "kill-server",
    .usage = "",
    .target = SESSIONS_TARGET_NONE,
    .flags = 0,
    .exec = ix_cmd_end,
};

const struct sessions_command_entry sessions_cmd_ix_access = {
    .piece = "sessions",
    .noun = "ix",
    .verb = "access",
    .old_name = "server-access",
    .usage = "[-adlrw] [-t target-pane] [user]",
    .target = SESSIONS_TARGET_NONE,
    .flags = 0,
    .exec = ix_cmd_access,
};

const struct sessions_command_entry sessions_cmd_start_server = {
    .piece = "sessions",
    .noun = "start-server",
    .verb = "",
    .alias = "start",
    .usage = "",
    .target = SESSIONS_TARGET_NONE,
    .flags = SESSIONS_COMMAND_START_SERVER,
    .exec = ix_cmd_start,
};
