// The config (cfg.c): the files -f names, read as the server starts, before anything comes to it;
// their errors logged.
//
// A config file is the person's command syntax, each line read as the functions it calls; nothing in it is
// scripted.
//
// From tmux's cfg.c:
// Copyright (c) 2008 Nicholas Marriott <nicholas.marriott@gmail.com>
// ISC licence: see COPYING.
#include "sessions/cfg.h"
#include "sessions/log.h"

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

// A file's run is done: what failed in it is said.
static enum sessions_cmd_result cfg_file_done(struct sessions_core *core, struct sessions_sink *sink, void *data) {
    (void)sink;
    (void)data;
    sessions_cfg_log_causes(core);
    return SESSIONS_CMD_NORMAL;
}

// A file's commands from its bytes (load_cfg_from_buffer), in a run of their own. A file with an error runs nothing, the
// error kept as a cause.
static void cfg_load_buffer(struct sessions_core *core, str bytes, str path) {
    sessions_log_debug("loading %.*s", (int)path.len, path.ptr);
    struct sessions_parse_env env = sessions_parse_core_env(core);
    struct sessions_actions actions;
    sessions_actions_init(&actions);
    uint32_t line = 0;
    struct error err;
    if (sessions_parse_config_to_functions(core->a, bytes, &env, &actions, &line, &err) != status_ok) {
        struct buf cause;
        buf_init(&cause, alloc_heap());
        buf_format(&cause, "%.*s:%u: %s", (int)path.len, path.ptr, line, err.text);
        sessions_cfg_add_cause(core, buf_str(&cause));
        buf_drop(&cause);
        return;
    }
    // The file's functions, called in order now (one that fails ends none of the others); one that waits holds the rest
    // behind it in its run. What fails is said as the file's cause, by its name.
    struct sessions_origin origin = {.command = true, .has_file = true};
    buf_init(&origin.file, core->a);
    buf_put(&origin.file, path);
    sessions_run_then(core, &origin, &actions, cfg_file_done, nullptr, nullptr, false);
}

// Loads one file (load_cfg). An error, a missing file too, is kept as a cause.
static void cfg_load(struct sessions_core *core, str path) {
    sessions_log_debug("loading %.*s", (int)path.len, path.ptr);
    struct buf bytes;
    buf_init(&bytes, alloc_heap());
    struct error err;
    if (!platform_file_exists(path)) {
        buf_drop(&bytes);
        struct buf cause;
        buf_init(&cause, alloc_heap());
        buf_format(&cause, "%.*s: No such file or directory", (int)path.len, path.ptr);
        sessions_cfg_add_cause(core, buf_str(&cause));
        buf_drop(&cause);
        return;
    }
    if (platform_file_read(path, &bytes, &err) != status_ok) {
        buf_drop(&bytes);
        struct buf cause;
        buf_init(&cause, alloc_heap());
        buf_format(&cause, "%.*s: %s", (int)path.len, path.ptr, err.text);
        sessions_cfg_add_cause(core, buf_str(&cause));
        buf_drop(&cause);
        return;
    }
    cfg_load_buffer(core, buf_str(&bytes), path);
    buf_drop(&bytes);
}

void sessions_cfg_start(struct sessions_core *core) {
    const struct platform_buf_list *files = &core->server->cfg_files;
    core->config_reading = true;
    for (size_t i = 0; i < files->len; i++) {
        cfg_load(core, buf_str(&files->items[i]));
    }
    core->config_reading = false;
    sessions_cfg_log_causes(core);
}

void sessions_cfg_add_cause(struct sessions_core *core, str cause) {
    platform_buf_list_push(&core->server->cfg_causes, cause);
}

void sessions_cfg_print_causes(struct sessions_core *core, struct sessions_sink *sink) {
    struct platform_buf_list *causes = &core->server->cfg_causes;
    for (size_t i = 0; i < causes->len; i++) {
        sessions_sink_print(sink, buf_str(&causes->items[i]));
    }
    platform_buf_list_drop(causes);
    platform_buf_list_init(causes, core->server->a);
}

void sessions_cfg_log_causes(struct sessions_core *core) {
    struct platform_buf_list *causes = &core->server->cfg_causes;
    for (size_t i = 0; i < causes->len; i++) {
        struct sessions_log_field fields[] = {{STR("why"), buf_str(&causes->items[i]), false}};
        sessions_log_message(STR("a config line didn't run"), fields, 1);
        sessions_server_add_message(core, buf_str(&causes->items[i]));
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
