// config: load. Reads each file for the client (or the server) at once, one after another, and its commands run next
// in the load's place in its run. The parser keeps the cut: no %if, no { }, no formats in command text.
//
// Stated differences from the C (nothing reads them):
// - A nested load inherits no verbosity from the file it is in (cmd_get_parse_flags): a typed
//   request carries no parse flags; -v is given on the load itself.
// - Off Windows, only the path a person gave is matched as a pattern; the client's folder in front
//   of a relative one is taken as it is (the C quoted it for glob, to the same end).
//
// From tmux's cmd-source-file.c:
// Copyright (c) 2008 Tiago Cunha <me@tiagocunha.org>
// ISC licence: see COPYING.
#include "sessions/commands.h"

#include <errno.h>
#include <inttypes.h>
#include <stdlib.h>

#include "platform/file.h"
#include "platform/text.h"
#include "sessions/cfg.h"
#include "sessions/client.h"
#include "sessions/core.h"
#include "sessions/file.h"
#include "sessions/fnmatch.h"
#include "sessions/log.h"
#include "sessions/parse.h"
#include "sessions/registry.h"
#include "sessions/server.h"

// One load (struct cmd_source_file_data): for whom, how, the files it reads, and what it ends with.
struct config_load {
    bool has_client;
    uint32_t client;
    uint32_t flags;
    enum sessions_cmd_result retval;
    struct platform_buf_list files;
};

// The depth counter a load counts in: the client's, or the server's for none.
static uint32_t *config_depth(struct sessions_core *core, bool has_client, uint32_t client) {
    if (has_client) {
        struct sessions_client *c = sessions_core_client(core, client);
        if (c != nullptr) {
            return &c->source_file_depth;
        }
    }
    return &core->commands->config_depth;
}

bool sessions_config_is_absolute(str path) {
    if (path.len >= 1 && path.ptr[0] == '/') {
        return true;
    }
#ifdef _WIN32
    return path.len >= 2 && (path.ptr[1] == ':' || (path.ptr[1] == '\\' && path.len >= 3 && path.ptr[2] == ':'));
#else
    return false;
#endif
}

void sessions_config_pattern(str cwd, str path, struct buf *out) {
    struct buf p;
    buf_init(&p, out->a);
    if (sessions_config_is_absolute(path)) {
        buf_put(&p, path);
    } else {
        buf_format(&p, "%.*s/%.*s", (int)cwd.len, cwd.ptr, (int)path.len, path.ptr);
    }
    str s = buf_str(&p);
#ifdef _WIN32
    // MSYS2's C\:/foo is C:/foo.
    if (s.len >= 3 && s.ptr[1] == '\\' && s.ptr[2] == ':') {
        buf_put(out, str_slice(s, 0, 1));
        buf_put(out, str_slice(s, 2, s.len - 2));
        buf_drop(&p);
        return;
    }
#endif
    buf_put(out, s);
    buf_drop(&p);
}

#ifndef _WIN32
static bool config_magic(str s) {
    for (size_t i = 0; i < s.len; i++) {
        if (s.ptr[i] == '*' || s.ptr[i] == '?' || s.ptr[i] == '[') {
            return true;
        }
    }
    return false;
}

static int config_name_order(const void *a, const void *b) {
    return str_compare(buf_str(a), buf_str(b));
}

// One part of a glob over each path so far, into next.
static void config_glob_part(struct platform_buf_list *paths, str part, struct platform_buf_list *next) {
    struct buf joined;
    buf_init(&joined, next->a);
    for (size_t i = 0; i < paths->len; i++) {
        str base = buf_str(&paths->items[i]);
        if (!config_magic(part)) {
            buf_clear(&joined);
            buf_format(&joined, "%.*s/%.*s", (int)base.len, base.ptr, (int)part.len, part.ptr);
            platform_buf_list_push(next, buf_str(&joined));
            continue;
        }
        struct platform_buf_list names;
        platform_buf_list_init(&names, next->a);
        struct error err;
        if (platform_dir_list(base.len == 0 ? STR("/") : base, &names, &err) == status_ok) {
            if (names.len > 1) {
                qsort(names.items, names.len, sizeof names.items[0], config_name_order);
            }
            bool dot = part.len != 0 && part.ptr[0] == '.';
            for (size_t k = 0; k < names.len; k++) {
                str n = buf_str(&names.items[k]);
                if ((n.len != 0 && n.ptr[0] == '.' && !dot) || !sessions_fnmatch(part, n, false)) {
                    continue;
                }
                buf_clear(&joined);
                buf_format(&joined, "%.*s/%.*s", (int)base.len, base.ptr, (int)n.len, n.ptr);
                platform_buf_list_push(next, buf_str(&joined));
            }
        }
        platform_buf_list_drop(&names);
    }
    buf_drop(&joined);
}

enum status sessions_config_glob(str prefix, str typed, struct platform_buf_list *out, int32_t *error) {
    struct allocator *a = out->a;
    struct platform_buf_list paths;
    platform_buf_list_init(&paths, a);
    str rest = typed;
    if (sessions_config_is_absolute(typed)) {
        platform_buf_list_push(&paths, STR(""));
        size_t skip = 0;
        while (skip < rest.len && rest.ptr[skip] == '/') {
            skip++;
        }
        rest = str_slice(rest, skip, rest.len - skip);
    } else {
        platform_buf_list_push(&paths, prefix);
    }
    size_t at = 0;
    while (at <= rest.len) {
        size_t end = at;
        while (end < rest.len && rest.ptr[end] != '/') {
            end++;
        }
        if (end > at) {
            struct platform_buf_list next;
            platform_buf_list_init(&next, a);
            config_glob_part(&paths, str_slice(rest, at, end - at), &next);
            platform_buf_list_drop(&paths);
            paths = next;
        }
        at = end + 1;
    }
    size_t found = 0;
    for (size_t i = 0; i < paths.len; i++) {
        if (platform_file_exists(buf_str(&paths.items[i]))) {
            platform_buf_list_push(out, buf_str(&paths.items[i]));
            found++;
        }
    }
    platform_buf_list_drop(&paths);
    if (found == 0) {
        *error = ENOENT;
        return status_failed;
    }
    return status_ok;
}
#endif

// load_cfg_from_buffer: a config's commands parsed whole, appended to actions; false when the file had errors (kept
// for cfg_print_causes), and then nothing of it runs. With parse-only nothing runs either.
static bool config_load_buffer(struct sessions_core *core, str text, str path, const struct config_load *load,
                               struct sessions_actions *actions) {
    sessions_log_debug("loading %.*s", (int)path.len, path.ptr);
    struct sessions_parse_env env = sessions_parse_core_env(core);
    struct sessions_actions parsed;
    sessions_actions_init(&parsed);
    uint32_t line = 0;
    struct error err;
    if (sessions_parse_config_to_functions(core->a, text, &env, &parsed, &line, &err) != status_ok) {
        struct buf cause;
        buf_init(&cause, core->a);
        buf_format(&cause, "%.*s:%" PRIu32 ": %s", (int)path.len, path.ptr, line, err.text);
        sessions_cfg_add_cause(core, buf_str(&cause));
        buf_drop(&cause);
        return false;
    }
    if ((load->flags & SESSIONS_CONFIG_PARSEONLY) != 0) {
        sessions_actions_drop(core->a, &parsed);
        return true;
    }
    for (size_t i = 0; i < parsed.len; i++) {
        sessions_actions_push(core->a, actions, parsed.items[i]);
        parsed.items[i] = sessions_action_sequence();
    }
    sessions_actions_drop(core->a, &parsed);
    return true;
}

// cmd_source_file_done: once the load's commands have run, the depth counted back and the errors said.
static enum sessions_cmd_result config_load_done(struct sessions_core *core, struct sessions_sink *sink, void *data) {
    (void)data;
    uint32_t *d = config_depth(core, sink->has_client, sink->client);
    if (*d != 0) {
        (*d)--;
    }
    sessions_log_debug("config load done: depth now %" PRIu32, *d);
    sessions_cfg_print_causes(core, sink);
    return SESSIONS_CMD_NORMAL;
}

// Each file read now (cmd_source_file_done for each), its commands appended to actions; a file that can't be read is
// said why (-q: one that isn't there is no error; on Windows, with no glob, the read is what finds it missing:
// TMUX-254).
static void config_read_files(struct sessions_core *core, struct sessions_sink *sink, struct config_load *load,
                              struct sessions_actions *actions) {
    struct buf bytes;
    struct buf found;
    buf_init(&bytes, core->a);
    buf_init(&found, core->a);
    for (size_t i = 0; i < load->files.len; i++) {
        str path = buf_str(&load->files.items[i]);
        buf_clear(&bytes);
        buf_clear(&found);
        int32_t error = sessions_file_read(core, load->has_client ? &load->client : nullptr, path, &bytes, &found);
        if (error != 0) {
            if (!(error == ENOENT && (load->flags & SESSIONS_CONFIG_QUIET) != 0)) {
                struct buf text;
                buf_init(&text, core->a);
                sessions_file_strerror(error, &text);
                buf_format(&text, ": %.*s", (int)path.len, path.ptr);
                sessions_sink_fail(sink, buf_str(&text));
                buf_drop(&text);
            }
        } else if (bytes.len != 0 && !config_load_buffer(core, buf_str(&bytes), path, load, actions)) {
            load->retval = SESSIONS_CMD_ERROR;
        }
    }
    buf_drop(&found);
    buf_drop(&bytes);
}

// Each path given, as the files to read, into load; retval Error for a pattern that matched none.
static void config_find_files(struct sessions_core *core, struct sessions_sink *sink, const struct lang_config_load *r,
                              struct config_load *load) {
    struct buf cwd;
    struct buf path;
    struct buf pattern;
    buf_init(&cwd, core->a);
    buf_init(&path, core->a);
    buf_init(&pattern, core->a);
    sessions_client_cwd(core, load->has_client ? &load->client : nullptr, nullptr, &cwd);
    for (size_t i = 0; i < r->paths.len; i++) {
        buf_clear(&path);
        if (r->expand_format) {
            sessions_commands_expand_from_target(core, sink, r->paths.items[i], &path);
        } else {
            buf_put(&path, r->paths.items[i]);
        }
        str p = buf_str(&path);
        if (str_eq(p, STR("-"))) {
            platform_buf_list_push(&load->files, p);
            continue;
        }
        buf_clear(&pattern);
        sessions_config_pattern(buf_str(&cwd), p, &pattern);
        sessions_log_debug("config load: %.*s", (int)pattern.len, buf_str(&pattern).ptr);
#ifdef _WIN32
        platform_buf_list_push(&load->files, buf_str(&pattern));
#else
        str typed = sessions_config_is_absolute(p) ? buf_str(&pattern) : p;
        int32_t error = 0;
        if (sessions_config_glob(buf_str(&cwd), typed, &load->files, &error) != status_ok &&
            (load->flags & SESSIONS_CONFIG_QUIET) == 0) {
            struct buf text;
            buf_init(&text, core->a);
            sessions_file_strerror(error, &text);
            buf_format(&text, ": %.*s", (int)p.len, p.ptr);
            sessions_sink_fail(sink, buf_str(&text));
            buf_drop(&text);
            load->retval = SESSIONS_CMD_ERROR;
        }
#endif
    }
    buf_drop(&pattern);
    buf_drop(&path);
    buf_drop(&cwd);
}

enum sessions_cmd_result sessions_commands_config_load(struct sessions_core *core, struct sessions_sink *sink,
                                                       const struct lang_config_load *r) {
    uint32_t *d = config_depth(core, sink->has_client, sink->client);
    if (*d >= SESSIONS_CONFIG_DEPTH_LIMIT) {
        sessions_sink_fail(sink, STR("too many nested files"));
        return SESSIONS_CMD_ERROR;
    }
    (*d)++;
    sessions_log_debug("config load: depth now %" PRIu32, *d);

    struct config_load load = {
        .has_client = sink->has_client,
        .client = sink->client,
        .retval = SESSIONS_CMD_NORMAL,
        .flags = (r->quiet ? SESSIONS_CONFIG_QUIET : 0) | (r->parse_only ? SESSIONS_CONFIG_PARSEONLY : 0) |
                 (r->verbose ? SESSIONS_CONFIG_VERBOSE : 0),
    };
    platform_buf_list_init(&load.files, core->a);
    config_find_files(core, sink, r, &load);
    // A load that found files ends as its commands do (tmux's waited for them); one that found none with its own
    // result.
    enum sessions_cmd_result retval = load.files.len == 0 ? load.retval : SESSIONS_CMD_NORMAL;
    struct sessions_actions actions;
    sessions_actions_init(&actions);
    config_read_files(core, sink, &load, &actions);
    // cmd_source_file_complete: once the startup config is done, the depth is counted back and the errors said after
    // the commands, in the load's turn.
    if (core->config_finished) {
        if (load.retval == SESSIONS_CMD_ERROR && load.has_client) {
            struct sessions_client *c = sessions_core_client(core, load.client);
            if (c != nullptr && !c->has_session) {
                c->retval = 1;
            }
        }
        sessions_sink_then(core, sink, &actions, config_load_done, nullptr, nullptr);
    } else {
        sessions_sink_then(core, sink, &actions, nullptr, nullptr, nullptr);
    }
    platform_buf_list_drop(&load.files);
    return retval;
}

static enum sessions_cmd_result config_cmd_load(struct sessions_core *core, struct sessions_sink *sink,
                                                const struct lang_request *request) {
    const struct lang_config_load *r = lang_request_get_config_load(request);
    if (r == nullptr) {
        return sessions_commands_wrong(sink);
    }
    struct sessions_found found;
    if (!sessions_commands_find(core, sink, r->target, SESSIONS_TARGET_PANE, SESSIONS_FIND_CANFAIL, &found)) {
        return SESSIONS_CMD_ERROR;
    }
    return sessions_commands_config_load(core, sink, r);
}

const struct sessions_command_entry sessions_cmd_config_load = {
    .piece = "sessions",
    .noun = "config",
    .verb = "load",
    .old_name = "source-file",
    .alias = "source",
    .usage = "[-Fnqv] [-t target-pane] path ...",
    .target = SESSIONS_TARGET_PANE,
    .flags = 0,
    .call = config_cmd_load,
};
