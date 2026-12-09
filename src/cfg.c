// The config (cfg.c): the files -f names, read when the first client comes, before its command
// runs; their errors kept and shown once a session is attached.
//
// A config file is the person's command syntax, parsed to typed requests; nothing in it is
// scripted.
//
// From tmux's cfg.c:
// Copyright (c) 2008 Nicholas Marriott <nicholas.marriott@gmail.com>
// ISC licence: see COPYING.
#include "sessions/cfg.h"

#include "sessions/client.h"
#include "sessions/command.h"
#include "sessions/core.h"
#include "sessions/key_bindings.h"
#include "sessions/parse.h"
#include "sessions/server.h"
#include "sessions/session.h"
#include "sessions/tab.h"
#include "sessions/ui.h"

#include <language.h>

// The first client's command waits until the config is done (cfg_client_done).
static enum sessions_cmd_result cfg_client_done(struct sessions_core *core, struct sessions_item *item, void *data) {
    (void)item;
    (void)data;
    return core->config_finished ? SESSIONS_CMD_NORMAL : SESSIONS_CMD_WAIT;
}

// The config is done: its errors shown, the first client let go (cfg_done).
static enum sessions_cmd_result cfg_done(struct sessions_core *core, struct sessions_item *item, void *data) {
    (void)item;
    (void)data;
    if (core->config_finished) {
        return SESSIONS_CMD_NORMAL;
    }
    core->config_finished = true;
    sessions_cfg_show_causes(core, nullptr);
    struct sessions_server_state *s = core->server;
    if (s->has_cfg_item) {
        s->has_cfg_item = false;
        sessions_queue_continue(core, s->cfg_item);
    }
    sessions_status_prompt_load_history(core);
    return SESSIONS_CMD_NORMAL;
}

void sessions_cfg_start(struct sessions_core *core) {
    struct sessions_server_state *s = core->server;
    s->has_cfg_client = sessions_map_count(&core->clients) != 0;
    if (s->has_cfg_client) {
        s->cfg_client = ((const struct sessions_core_client_entry *)sessions_map_at(&core->clients, 0))->id;
        struct sessions_item *item = sessions_item_callback_new(core, "server", cfg_client_done, nullptr, nullptr);
        sessions_queue_append(core, &s->cfg_client, item);
        // Numbered as it is queued.
        s->has_cfg_item = true;
        s->cfg_item = item->id;
    }
    // The files are copied first: loading may change the list.
    struct platform_buf_list files;
    platform_buf_list_init(&files, alloc_heap());
    for (size_t i = 0; i < s->cfg_files.len; i++) {
        platform_buf_list_push(&files, buf_str(&s->cfg_files.items[i]));
    }
    for (size_t i = 0; i < files.len; i++) {
        (void)sessions_cfg_load(core, buf_str(&files.items[i]), s->has_cfg_client ? &s->cfg_client : nullptr,
                                nullptr, s->cfg_quiet, false);
    }
    platform_buf_list_drop(&files);
    sessions_queue_append(core, nullptr, sessions_item_callback_new(core, "server", cfg_done, nullptr, nullptr));
}

bool sessions_cfg_load(struct sessions_core *core, str path, const uint32_t *client, const struct sessions_item *item,
                       bool quiet, bool parse_only) {
    sessions_log_debug("loading %.*s", (int)path.len, path.ptr);
    struct buf bytes;
    buf_init(&bytes, alloc_heap());
    struct error err;
    if (!platform_file_exists(path)) {
        buf_drop(&bytes);
        if (quiet) {
            return true;
        }
        struct buf cause;
        buf_init(&cause, alloc_heap());
        buf_format(&cause, "%.*s: No such file or directory", (int)path.len, path.ptr);
        sessions_cfg_add_cause(core, buf_str(&cause));
        buf_drop(&cause);
        return false;
    }
    if (platform_file_read(path, &bytes, &err) != status_ok) {
        buf_drop(&bytes);
        struct buf cause;
        buf_init(&cause, alloc_heap());
        buf_format(&cause, "%.*s: %s", (int)path.len, path.ptr, err.text);
        sessions_cfg_add_cause(core, buf_str(&cause));
        buf_drop(&cause);
        return false;
    }
    bool ok = sessions_cfg_load_buffer(core, buf_str(&bytes), path, client, item, parse_only);
    buf_drop(&bytes);
    return ok;
}

bool sessions_cfg_load_buffer(struct sessions_core *core, str bytes, str path, const uint32_t *client,
                              const struct sessions_item *item, bool parse_only) {
    (void)client;
    sessions_log_debug("loading %.*s", (int)path.len, path.ptr);
    struct sessions_parse_env env = sessions_parse_core_env(core);
    struct lang_request **requests = nullptr;
    size_t count = 0;
    uint32_t line = 0;
    struct error err;
    if (sessions_parse_config_to_requests_in(core->a, bytes, &env, &requests, &count, &line, &err) != status_ok) {
        struct buf cause;
        buf_init(&cause, alloc_heap());
        buf_format(&cause, "%.*s:%u: %s", (int)path.len, path.ptr, line, err.text);
        sessions_cfg_add_cause(core, buf_str(&cause));
        buf_drop(&cause);
        return false;
    }
    if (parse_only) {
        for (size_t i = 0; i < count; i++) {
            lang_free(core->a, &lang_request_desc, requests[i]);
        }
    } else if (item != nullptr) {
        struct sessions_actions actions;
        sessions_actions_init(&actions);
        for (size_t i = 0; i < count; i++) {
            sessions_actions_push(core->a, &actions, sessions_action_request(requests[i]));
        }
        sessions_queue_insert_actions_after(core, item, &actions);
    } else {
        for (size_t i = 0; i < count; i++) {
            struct sessions_origin origin = {0};
            struct sessions_item *one = sessions_item_command(core, requests[i]);
            sessions_queue_append_with(core, nullptr, nullptr, &origin, &one, 1);
        }
    }
    if (requests != nullptr) {
        ALLOC_DROP(core->a, requests, count);
    }
    return true;
}

void sessions_cfg_add_cause(struct sessions_core *core, str cause) {
    platform_buf_list_push(&core->server->cfg_causes, cause);
}

void sessions_cfg_print_causes(struct sessions_core *core, struct sessions_item *item) {
    struct platform_buf_list *causes = &core->server->cfg_causes;
    for (size_t i = 0; i < causes->len; i++) {
        sessions_item_print(item, buf_str(&causes->items[i]));
    }
    platform_buf_list_drop(causes);
    platform_buf_list_init(causes, core->server->a);
}

void sessions_cfg_show_causes(struct sessions_core *core, const uint32_t *session) {
    struct platform_buf_list *causes = &core->server->cfg_causes;
    if (causes->len == 0) {
        return;
    }
    uint32_t s = 0;
    bool found = false;
    if (session != nullptr) {
        s = *session;
        found = true;
    } else {
        if (sessions_map_count(&core->clients) != 0) {
            const struct sessions_core_client_entry *e = sessions_map_at(&core->clients, 0);
            found = sessions_client_session(e->client, &s);
        }
        if (!found && sessions_map_count(&core->sessions) != 0) {
            s = ((const struct sessions_core_session_entry *)sessions_map_at(&core->sessions, 0))->id;
            found = true;
        }
    }
    const struct sessions_session *ss = found ? sessions_core_session(core, s) : nullptr;
    // Wait for an attached session.
    if (ss == nullptr || ss->attached == 0) {
        return;
    }
    uint32_t tab = 0;
    if (!sessions_session_current_tab(ss, &tab)) {
        return;
    }
    const struct sessions_tab *t = sessions_core_tab(core, tab);
    if (t == nullptr || !t->has_active) {
        return;
    }
    uint32_t wp = t->active;
    sessions_view_mode_enter(core, wp);
    for (size_t i = 0; i < causes->len; i++) {
        sessions_view_mode_add(core, wp, false, buf_str(&causes->items[i]));
    }
    platform_buf_list_drop(causes);
    platform_buf_list_init(causes, core->server->a);
}

void sessions_config_files(const struct sessions_core *core, struct buf *out) {
    const struct platform_buf_list *files = &core->server->cfg_files;
    for (size_t i = 0; i < files->len; i++) {
        if (i != 0) {
            buf_put_byte(out, ',');
        }
        buf_put(out, buf_str(&files->items[i]));
    }
}
