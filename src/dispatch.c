// A client's frames as the server reads them (server_client_dispatch and what it calls: identify,
// command, shell, resize, the terminal's bytes, files).
//
// From tmux's server-client.c:
// Copyright (c) 2009 Nicholas Marriott <nicholas.marriott@gmail.com>
// ISC licence: see COPYING.
#include "sessions/dispatch.h"

#include "sessions/cfg.h"
#include "sessions/client.h"
#include "sessions/command.h"
#include "sessions/core.h"
#include "sessions/environment.h"
#include "sessions/file.h"
#include "sessions/key_bindings.h"
#include "sessions/options.h"
#include "sessions/parse.h"
#include "sessions/registry.h"
#include "sessions/resize.h"
#include "sessions/server.h"
#include "sessions/session.h"
#include "sessions/start.h"
#include "sessions/tty.h"
#include "sessions/world_shell.h"

#include "platform/core.h"
#include "platform/file.h"

#include <language.h>

// An invalid message ends the client (the dispatch's `bad`).
static void dispatch_bad(struct sessions_core *core, uint32_t client, uint32_t kind) {
    sessions_log_debug("client %u invalid message type %u", client, kind);
    struct sessions_client *c = sessions_core_client(core, client);
    if (c != nullptr && c->has_peer) {
        sessions_peer_kill(&c->peer);
    }
}

// The terminal's size (MSG_RESIZE): the size it sent, or asked of the terminal.
static bool dispatch_resize(struct sessions_core *core, uint32_t client, str data) {
    if (data.len != 0 && data.len != 8) {
        return false;
    }
    struct sessions_client *c = sessions_core_client(core, client);
    if (c == nullptr || sessions_client_has(c, SESSIONS_CLIENT_CONTROL)) {
        return true;
    }
    sessions_client_update_latest(core, client);
    uint32_t sx;
    uint32_t sy;
    if (sessions_proto_get_resize(data, &sx, &sy)) {
        sx = sx == 0 ? 80 : sx;
        sy = sy == 0 ? 24 : sy;
        sessions_log_debug("client %u resize from msg: %ux%u", client, sx, sy);
        uint32_t old_sx;
        uint32_t old_sy;
        uint32_t xpixel;
        uint32_t ypixel;
        sessions_client_tty_size(sessions_core_client(core, client), &old_sx, &old_sy, &xpixel, &ypixel);
        sessions_tty_set_size(core, client, sx, sy, xpixel, ypixel);
        sessions_tty_invalidate(core, client);
        sessions_tty_query_cell_size(core, client);
    } else {
        sessions_tty_resize(core, client);
    }
    sessions_tty_repeat_requests(core, client, false);
    sessions_client_after_resize(core, client);
    return true;
}

// A suspended or locked client is back (MSG_WAKEUP, MSG_UNLOCK).
static void dispatch_wakeup(struct sessions_core *core, uint32_t client) {
    struct sessions_client *c = sessions_core_client(core, client);
    if (c == nullptr || !sessions_client_has(c, SESSIONS_CLIENT_SUSPENDED)) {
        return;
    }
    c->flags &= ~SESSIONS_CLIENT_SUSPENDED;
    if (!c->has_terminal || !c->has_session) {
        return;
    }
    uint32_t session = c->session;
    c->activity_time = platform_timer_ms();
    c->activity_wall = platform_unix_ns();
    sessions_tty_start_tty(core, client);
    sessions_server_redraw_client(core, client);
    sessions_resize_recalculate_sizes(core);
    sessions_session_update_activity(core, session, true, platform_unix_ns());
}

// -c's shell: the client is told to run its command in the world's shell, and goes
// (server_client_dispatch_shell; ORD-109). The world's file goes with it for the log.
static bool dispatch_shell(struct sessions_core *core, uint32_t client) {
    struct sessions_client *c = sessions_core_client(core, client);
    if (c == nullptr) {
        return true;
    }
    struct buf shell;
    buf_init(&shell, alloc_heap());
    sessions_shell_file(&shell);
    struct buf msg;
    buf_init(&msg, alloc_heap());
    sessions_proto_put_c_string(&msg, buf_str(&shell));
    (void)sessions_client_send(c, SESSIONS_MSG_SHELL, buf_str(&msg));
    if (c->has_peer) {
        sessions_peer_kill(&c->peer);
    }
    buf_drop(&msg);
    buf_drop(&shell);
    return true;
}

// A folder a client gave, or home when it isn't one (usable_cwd), into out.
static void dispatch_usable_cwd(str cwd, struct buf *out) {
    buf_clear(out);
    if (cwd.len != 0 && platform_is_dir(cwd)) {
        buf_put(out, cwd);
        return;
    }
    if (!sessions_find_home(out)) {
        buf_put_byte(out, '/');
    }
}

// The identify message's 4-byte number, or false.
static bool dispatch_i32(str data, int32_t *out) {
    return data.len == 4 && sessions_proto_get_i32(data, out);
}

// One identify message (server_client_dispatch_identify); false is a bad message.
static bool dispatch_identify(struct sessions_core *core, uint32_t client, uint32_t kind, str data) {
    struct sessions_client *c = sessions_core_client(core, client);
    if (c == nullptr) {
        return true;
    }
    if (sessions_client_has(c, SESSIONS_CLIENT_IDENTIFIED)) {
        return false;
    }
    int32_t n;
    uint64_t u;
    str s;
    switch (kind) {
    case SESSIONS_MSG_IDENTIFY_FEATURES:
        if (!dispatch_i32(data, &n)) {
            return false;
        }
        c->term_features |= n;
        sessions_log_debug("client %u IDENTIFY_FEATURES %#x", client, (unsigned)n);
        break;
    case SESSIONS_MSG_IDENTIFY_FLAGS:
        if (!dispatch_i32(data, &n)) {
            return false;
        }
        c->flags |= (uint64_t)(uint32_t)n;
        sessions_log_debug("client %u IDENTIFY_FLAGS %#x", client, (unsigned)n);
        break;
    case SESSIONS_MSG_IDENTIFY_LONGFLAGS:
        if (data.len != 8 || !sessions_proto_get_u64(data, &u)) {
            return false;
        }
        c->flags |= u;
        sessions_log_debug("client %u IDENTIFY_LONGFLAGS %#llx", client, (unsigned long long)u);
        break;
    case SESSIONS_MSG_IDENTIFY_TERM:
        if (!sessions_proto_c_string(data, &s)) {
            return false;
        }
        sessions_log_debug("client %u IDENTIFY_TERM %.*s", client, (int)s.len, s.ptr);
        buf_clear(&c->term_name);
        buf_put(&c->term_name, s);
        break;
    case SESSIONS_MSG_IDENTIFY_TERMINFO:
        if (!sessions_proto_c_string(data, &s)) {
            return false;
        }
        sessions_log_debug("client %u IDENTIFY_TERMINFO %.*s", client, (int)s.len, s.ptr);
        platform_buf_list_push(&c->term_caps, s);
        break;
    case SESSIONS_MSG_IDENTIFY_TTYNAME:
        if (!sessions_proto_c_string(data, &s)) {
            return false;
        }
        sessions_log_debug("client %u IDENTIFY_TTYNAME %.*s", client, (int)s.len, s.ptr);
        buf_clear(&c->ttyname);
        buf_put(&c->ttyname, s);
        break;
    case SESSIONS_MSG_IDENTIFY_CWD:
        if (!sessions_proto_c_string(data, &s)) {
            return false;
        }
        sessions_log_debug("client %u IDENTIFY_CWD %.*s", client, (int)s.len, s.ptr);
        dispatch_usable_cwd(s, &c->cwd);
        c->has_cwd = true;
        break;
    case SESSIONS_MSG_IDENTIFY_STDIN:
        if (data.len != 0) {
            return false;
        }
        // Its stdin is a terminal: its bytes ride this connection.
        c->has_terminal = true;
        sessions_log_debug("client %u IDENTIFY_STDIN", client);
        break;
    case SESSIONS_MSG_IDENTIFY_STDOUT:
        if (data.len != 0) {
            return false;
        }
        sessions_log_debug("client %u IDENTIFY_STDOUT", client);
        break;
    case SESSIONS_MSG_IDENTIFY_ENVIRON:
        if (!sessions_proto_c_string(data, &s)) {
            return false;
        }
        if (str_find(s, STR("=")) != s.len) {
            sessions_environment_put(c->environment, s, 0);
        }
        sessions_log_debug("client %u IDENTIFY_ENVIRON %.*s", client, (int)s.len, s.ptr);
        break;
    case SESSIONS_MSG_IDENTIFY_CLIENTPID:
        if (!dispatch_i32(data, &n)) {
            return false;
        }
        c->has_pid = true;
        c->pid = (uint32_t)n;
        sessions_log_debug("client %u IDENTIFY_CLIENTPID %d", client, n);
        break;
    default:
        break;
    }
    if (kind != SESSIONS_MSG_IDENTIFY_DONE) {
        return true;
    }
    c->flags |= SESSIONS_CLIENT_IDENTIFIED;
    (void)sessions_client_send(c, SESSIONS_MSG_HEARD, STR(""));
    if (c->term_name.len == 0) {
        buf_put(&c->term_name, STR("unknown"));
    }
    bool control = sessions_client_has(c, SESSIONS_CLIENT_CONTROL);
    bool terminal = c->has_terminal;
    sessions_client_set_name(core, client);
    // Control mode is not ported: no client is a control client (the Rust's control_start did
    // nothing).
    if (!control && terminal) {
        struct error err;
        if (sessions_tty_init(core, client, &err) == status_ok) {
            sessions_tty_resize(core, client);
            c = sessions_core_client(core, client);
            if (c != nullptr) {
                c->flags |= SESSIONS_CLIENT_TERMINAL;
            }
        } else {
            c = sessions_core_client(core, client);
            if (c != nullptr) {
                c->has_terminal = false;
            }
        }
    }
    // The first client loads the configuration; later ones go on, as they may have been started
    // from inside it.
    c = sessions_core_client(core, client);
    bool exiting = c != nullptr && sessions_client_has(c, SESSIONS_CLIENT_EXIT);
    if (!exiting && !core->config_finished && vt_map_count(&core->clients) != 0 &&
        ((const struct sessions_core_client_entry *)vt_map_at(&core->clients, 0))->id == client) {
        sessions_cfg_start(core);
    }
    return true;
}

// A read-only client's command that writes (server_client_read_only).
static enum sessions_cmd_result dispatch_read_only(struct sessions_core *core, struct sessions_item *item,
                                                   void *data) {
    (void)core;
    (void)data;
    sessions_item_error(item, STR("client is read-only"));
    return SESSIONS_CMD_ERROR;
}

enum sessions_cmd_result sessions_dispatch_command_done(struct sessions_core *core, struct sessions_item *item,
                                                        void *data) {
    (void)data;
    uint32_t client;
    if (!sessions_item_client(item, &client)) {
        return SESSIONS_CMD_NORMAL;
    }
    struct sessions_client *c = sessions_core_client(core, client);
    if (c == nullptr) {
        return SESSIONS_CMD_NORMAL;
    }
    if (!sessions_client_has(c, SESSIONS_CLIENT_ATTACHED)) {
        c->flags |= SESSIONS_CLIENT_EXIT;
    } else if (!sessions_client_has(c, SESSIONS_CLIENT_EXIT)) {
        // Control mode is not ported: control_ready did nothing.
        sessions_tty_send_requests(core, client);
    }
    return SESSIONS_CMD_NORMAL;
}

// Whether a request's command only reads (CMD_READONLY).
static bool dispatch_request_read_only(const struct sessions_core *core, const struct lang_request *r) {
    str name = sessions_parse_request_command(r);
    size_t space = str_find(name, STR(" "));
    str noun = str_slice(name, 0, space);
    str verb = space == name.len ? STR("") : str_slice(name, space + 1, name.len - space - 1);
    const struct sessions_command_entry *e = sessions_registry_find(core->registry, noun, verb);
    return e != nullptr && (e->flags & SESSIONS_COMMAND_READ_ONLY) != 0;
}

// Queues a client's requests (taken), with its trust, unless it is read-only and one of them
// writes (server_client_get_command, server_client_read_only).
static void dispatch_queue_commands(struct sessions_core *core, uint32_t client, struct lang_request **requests,
                                    size_t count) {
    struct sessions_client *c = sessions_core_client(core, client);
    bool refuse = false;
    bool low = false;
    if (c != nullptr) {
        low = sessions_client_has(c, SESSIONS_CLIENT_LOWTRUST);
        if (sessions_client_has(c, SESSIONS_CLIENT_READONLY)) {
            for (size_t i = 0; i < count; i++) {
                if (!dispatch_request_read_only(core, requests[i])) {
                    refuse = true;
                }
            }
        }
    }
    for (size_t i = 0; i < count; i++) {
        if (c == nullptr || refuse) {
            lang_free(core->a, &lang_request_desc, requests[i]);
            continue;
        }
        struct sessions_origin origin = {.flags = low ? SESSIONS_STATE_LOW_TRUST : 0};
        struct sessions_item *item = sessions_item_command(core, requests[i]);
        sessions_queue_append_with(core, &client, &client, &origin, &item, 1);
    }
    if (c != nullptr && refuse) {
        sessions_queue_append(core, &client,
                              sessions_item_callback_new(core, "server", dispatch_read_only, nullptr, nullptr));
    }
}

// default-client-command's requests (server_client_default_command): its requests in order, a
// handler being no request a client sends.
static void dispatch_default_requests(struct sessions_core *core, const struct sessions_actions *actions,
                                      struct lang_request ***out, size_t *len, size_t *cap) {
    for (size_t i = 0; actions != nullptr && i < actions->len; i++) {
        const struct sessions_action *a = &actions->items[i];
        switch (a->kind) {
        case SESSIONS_ACTION_REQUEST:
            if (*len == *cap) {
                size_t grown = *cap == 0 ? 4 : *cap * 2;
                *out = *out == nullptr ? ALLOC(core->a, struct lang_request *, grown)
                                       : ALLOC_RESIZE(core->a, *out, *cap, grown);
                *cap = grown;
            }
            (*out)[(*len)++] = sessions_request_clone(core->a, a->request);
            break;
        case SESSIONS_ACTION_SEQUENCE:
            dispatch_default_requests(core, &a->sequence, out, len, cap);
            break;
        case SESSIONS_ACTION_HANDLER:
            break;
        }
    }
}

// The client is told the command couldn't be read, and exits.
static void dispatch_command_error(struct sessions_core *core, uint32_t client, str text) {
    sessions_queue_append(core, &client, sessions_item_error_item(core, text));
    struct sessions_client *c = sessions_core_client(core, client);
    if (c != nullptr) {
        c->flags |= SESSIONS_CLIENT_EXIT;
    }
}

// A command client's requests, run in its queue, then it exits unless attached
// (server_client_dispatch_command). The payload is one language Batch the client parsed; an
// empty one runs default-client-command.
static bool dispatch_command(struct sessions_core *core, uint32_t client, str data) {
    struct sessions_client *c = sessions_core_client(core, client);
    if (c == nullptr || sessions_client_has(c, SESSIONS_CLIENT_EXIT)) {
        return true;
    }
    struct lang_batch *batch = lang_new(core->a, &lang_batch_desc);
    struct error err;
    if (lang_decode(core->a, &lang_batch_desc, data, batch, &err) != status_ok) {
        lang_free(core->a, &lang_batch_desc, batch);
        dispatch_command_error(core, client, STR("command too long"));
        sessions_log_debug("client %u sent a bad command: %s", client, err.text);
        return true;
    }
    struct lang_request **requests = nullptr;
    size_t len = 0;
    size_t cap = 0;
    if (batch->requests.len == 0) {
        dispatch_default_requests(core,
                                  sessions_options_get_commands(core, (struct sessions_place){SESSIONS_PLACE_SERVER, 0},
                                                                STR("default-client-command")),
                                  &requests, &len, &cap);
    } else {
        for (size_t i = 0; i < batch->requests.len; i++) {
            const struct lang_request *r = &batch->requests.items[i];
            if (r->request_case == lang_request_request_none) {
                continue;
            }
            if (len == cap) {
                size_t grown = cap == 0 ? 4 : cap * 2;
                requests = requests == nullptr ? ALLOC(core->a, struct lang_request *, grown)
                                               : ALLOC_RESIZE(core->a, requests, cap, grown);
                cap = grown;
            }
            requests[len++] = sessions_request_clone(core->a, r);
        }
    }
    lang_free(core->a, &lang_batch_desc, batch);
    dispatch_queue_commands(core, client, requests, len);
    if (requests != nullptr) {
        ALLOC_DROP(core->a, requests, cap);
    }
    sessions_queue_append(core, &client,
                          sessions_item_callback_new(core, SESSIONS_COMMAND_DONE, sessions_dispatch_command_done,
                                                     nullptr, nullptr));
    return true;
}

// The window and tools speak only their own messages; a piece's registered range is the piece's.
static bool dispatch_registered(struct sessions_core *core, uint32_t client, uint32_t kind, str data) {
    const struct sessions_registry *r = core->registry;
    for (size_t i = 0; i < r->connections.len; i++) {
        const struct sessions_registry_connection *h = &r->connections.items[i];
        if (kind >= h->first && kind <= h->last && h->handler(core, client, kind, data)) {
            return true;
        }
    }
    return false;
}

void sessions_dispatch(struct sessions_core *core, uint32_t client, uint32_t kind, str data) {
    struct sessions_client *c = sessions_core_client(core, client);
    if (c == nullptr || sessions_client_has(c, SESSIONS_CLIENT_DEAD)) {
        return;
    }
    // A message type a piece registered (connection.h) is that piece's.
    if (dispatch_registered(core, client, kind, data)) {
        return;
    }
    c = sessions_core_client(core, client);
    if (c == nullptr) {
        return;
    }
    // The window and tools speak only their own messages, taken above.
    if (sessions_client_has(c, SESSIONS_CLIENT_CELLS | SESSIONS_CLIENT_TOOL)) {
        dispatch_bad(core, client, kind);
        return;
    }
    bool ok = true;
    switch (kind) {
    case SESSIONS_MSG_IDENTIFY_CLIENTPID:
    case SESSIONS_MSG_IDENTIFY_CWD:
    case SESSIONS_MSG_IDENTIFY_ENVIRON:
    case SESSIONS_MSG_IDENTIFY_FEATURES:
    case SESSIONS_MSG_IDENTIFY_FLAGS:
    case SESSIONS_MSG_IDENTIFY_LONGFLAGS:
    case SESSIONS_MSG_IDENTIFY_STDIN:
    case SESSIONS_MSG_IDENTIFY_STDOUT:
    case SESSIONS_MSG_IDENTIFY_TERM:
    case SESSIONS_MSG_IDENTIFY_TERMINFO:
    case SESSIONS_MSG_IDENTIFY_TTYNAME:
    case SESSIONS_MSG_IDENTIFY_TTYTOKEN:
    case SESSIONS_MSG_IDENTIFY_DONE:
        ok = dispatch_identify(core, client, kind, data);
        break;
    case SESSIONS_MSG_COMMAND:
        ok = dispatch_command(core, client, data);
        break;
    case SESSIONS_MSG_RESIZE:
        ok = dispatch_resize(core, client, data);
        break;
    case SESSIONS_MSG_EXITING:
        if (data.len != 0) {
            ok = false;
            break;
        }
        sessions_client_set_session(core, client, nullptr);
        sessions_resize_recalculate_sizes(core);
        sessions_tty_close(core, client);
        c = sessions_core_client(core, client);
        if (c != nullptr) {
            (void)sessions_client_send(c, SESSIONS_MSG_EXITED, STR(""));
        }
        break;
    case SESSIONS_MSG_TTY_INPUT:
        // The client's terminal's bytes, into its tty input.
        if (data.len != 0) {
            sessions_tty_input(core, client, data);
        }
        break;
    case SESSIONS_MSG_TTY_RESIZE:
        if (!sessions_client_has(c, SESSIONS_CLIENT_CONTROL)) {
            sessions_client_update_latest(core, client);
            sessions_tty_resize(core, client);
            sessions_client_after_resize(core, client);
        }
        break;
    case SESSIONS_MSG_WAKEUP:
    case SESSIONS_MSG_UNLOCK:
        if (data.len != 0) {
            ok = false;
            break;
        }
        dispatch_wakeup(core, client);
        break;
    case SESSIONS_MSG_SHELL:
        ok = data.len == 0 && dispatch_shell(core, client);
        break;
    case SESSIONS_MSG_WRITE_READY:
        sessions_file_write_ready(core, client, data);
        break;
    case SESSIONS_MSG_READ:
        sessions_file_read_data(core, client, data);
        break;
    case SESSIONS_MSG_READ_DONE:
        sessions_file_read_done(core, client, data);
        break;
    default:
        break;
    }
    if (!ok) {
        dispatch_bad(core, client, kind);
    }
}

void sessions_dispatch_read(struct sessions_core *core, uint32_t client, const str *bytes) {
    struct sessions_client *c = sessions_core_client(core, client);
    if (c == nullptr) {
        return;
    }
    if (bytes == nullptr) {
        if (!sessions_client_has(c, SESSIONS_CLIENT_DEAD)) {
            sessions_client_lost(core, client);
        }
        return;
    }
    if (!c->has_peer) {
        return;
    }
    if (bytes->len != 0) {
        c->heard = true;
    }
    sessions_proto_decoder_push(&c->peer.decoder, *bytes);
    for (;;) {
        c = sessions_core_client(core, client);
        if (c == nullptr || !c->has_peer) {
            return;
        }
        uint32_t kind;
        str payload;
        struct error err;
        switch (sessions_proto_decoder_next(&c->peer.decoder, &kind, &payload, &err)) {
        case sessions_proto_frame:
            sessions_dispatch(core, client, kind, payload);
            break;
        case sessions_proto_partial:
            return;
        case sessions_proto_bad:
            sessions_log_debug("client %u sent %s", client, err.text);
            sessions_client_lost(core, client);
            return;
        }
    }
}

bool sessions_dispatch_command_waits_last(const struct sessions_core *core, uint64_t item) {
    return sessions_queue_waits_last(core, item, SESSIONS_COMMAND_DONE);
}

void sessions_dispatch_encode_command(struct lang_request *const *requests, size_t count, struct buf *out) {
    struct lang_batch batch = {0};
    struct lang_request *items = count == 0 ? nullptr : ALLOC_ZEROED(alloc_heap(), struct lang_request, count);
    for (size_t i = 0; i < count; i++) {
        items[i] = *requests[i];
    }
    batch.requests.items = items;
    batch.requests.len = count;
    lang_encode(&lang_batch_desc, &batch, out);
    if (items != nullptr) {
        ALLOC_DROP(alloc_heap(), items, count);
    }
}
