// config: load. Reads each file for the client (or the server), queues its commands after the item
// that loads it, one file after another, and waits until the last is queued. A file a piece
// composes over (roles' program table over programs.conf) is told once the files have run
// (SESSIONS_EVENT_CONFIG_SOURCED). The parser keeps the cut: no %if, no { }, no formats in command
// text.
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
#include "sessions/events.h"
#include "sessions/file.h"
#include "sessions/fnmatch.h"
#include "sessions/log.h"
#include "sessions/parse.h"
#include "sessions/registry.h"
#include "sessions/server.h"

// One load in progress (struct cmd_source_file_data).
struct config_load {
    uint64_t item;
    bool has_client;
    uint32_t client;
    struct sessions_found target;
    uint32_t flags;
    // The last item queued: the next file's commands go after it.
    uint64_t after;
    enum sessions_cmd_result retval;
    struct platform_buf_list files;
    size_t current;
    // The file a piece composes over, once one is among them.
    bool has_programs;
    struct buf programs;
};

static void config_load_free(struct allocator *a, struct config_load *load) {
    platform_buf_list_drop(&load->files);
    buf_drop(&load->programs);
    ALLOC_DROP(a, load, 1);
}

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

// load_cfg_from_buffer: a config's commands queued after item after; *last the last one queued
// (unchanged for none), or false when the file had errors (kept for cfg_print_causes). Parsed
// whole first, so a file with an error queues nothing; with parse-only nothing runs.
static bool config_load_buffer(struct sessions_core *core, str text, str path, const struct config_load *load,
                               uint64_t *last) {
    sessions_log_debug("loading %.*s", (int)path.len, path.ptr);
    struct sessions_parse_env env = sessions_parse_core_env(core);
    struct lang_request **requests = nullptr;
    size_t count = 0;
    uint32_t line = 0;
    struct error err;
    if (sessions_parse_config_to_requests_in(core->a, text, &env, &requests, &count, &line, &err) != status_ok) {
        struct buf cause;
        buf_init(&cause, core->a);
        buf_format(&cause, "%.*s:%" PRIu32 ": %s", (int)path.len, path.ptr, line, err.text);
        sessions_cfg_add_cause(core, buf_str(&cause));
        buf_drop(&cause);
        return false;
    }
    bool ok = true;
    if ((load->flags & SESSIONS_CONFIG_PARSEONLY) != 0) {
        for (size_t i = 0; i < count; i++) {
            lang_free(core->a, &lang_request_desc, requests[i]);
        }
    } else if (load->after == 0) {
        for (size_t i = 0; i < count; i++) {
            lang_free(core->a, &lang_request_desc, requests[i]);
        }
        ok = sessions_cfg_load_buffer(core, text, path, load->has_client ? &load->client : nullptr, nullptr, false);
    } else if (count != 0) {
        struct sessions_item **items = ALLOC(core->a, struct sessions_item *, count);
        for (size_t i = 0; i < count; i++) {
            items[i] = sessions_item_command(core, requests[i]);
            items[i]->current = load->target;
            items[i]->has_file = true;
            buf_put(&items[i]->file, path);
            items[i]->line = 0;
        }
        uint64_t got;
        if (sessions_queue_insert_items_after_id(core, load->after, items, count, &got)) {
            *last = got;
        }
        ALLOC_DROP(core->a, items, count);
    }
    if (requests != nullptr) {
        ALLOC_DROP(core->a, requests, count);
    }
    return ok;
}

static enum sessions_cmd_result config_composed(struct sessions_core *core, struct sessions_item *item, void *data) {
    (void)item;
    struct buf *path = data;
    struct sessions_event ev = {.kind = SESSIONS_EVENT_CONFIG_SOURCED};
    ev.config.path = buf_str(path);
    sessions_core_raise(core, &ev);
    return SESSIONS_CMD_NORMAL;
}

static void config_composed_drop(struct allocator *a, void *data) {
    struct buf *path = data;
    buf_drop(path);
    ALLOC_DROP(a, path, 1);
}

static enum sessions_cmd_result config_load_done(struct sessions_core *core, struct sessions_item *item, void *data) {
    (void)data;
    uint32_t *d = config_depth(core, item->has_client, item->client);
    if (*d != 0) {
        (*d)--;
    }
    sessions_log_debug("config load done: depth now %" PRIu32, *d);
    sessions_cfg_print_causes(core, item);
    return SESSIONS_CMD_NORMAL;
}

// Inserts a callback after the item numbered after: the callback's number, or after when it
// couldn't go in.
static uint64_t config_insert_callback(struct sessions_core *core, uint64_t after, const char *name,
                                       sessions_item_callback *cb, void *data, sessions_item_data_drop *drop) {
    struct sessions_item *item = sessions_item_callback_new(core, name, cb, data, drop);
    uint64_t last = after;
    if (!sessions_queue_insert_items_after_id(core, after, &item, 1, &last)) {
        return after;
    }
    return last;
}

// cmd_source_file_complete: tell a composing piece once its files have run, and once the startup
// config is done, count the depth back and say the errors. The load is freed.
static void config_complete(struct sessions_core *core, struct config_load *load) {
    if (load->has_programs) {
        struct buf *path = ALLOC(core->a, struct buf, 1);
        buf_init(path, core->a);
        buf_put(path, buf_str(&load->programs));
        load->after = config_insert_callback(core, load->after, "config composed", config_composed, path,
                                             config_composed_drop);
    }
    if (core->config_finished) {
        if (load->retval == SESSIONS_CMD_ERROR && load->has_client) {
            struct sessions_client *c = sessions_core_client(core, load->client);
            if (c != nullptr && !c->has_session) {
                c->retval = 1;
            }
        }
        config_insert_callback(core, load->after, "config load done", config_load_done, nullptr, nullptr);
    }
    config_load_free(core->a, load);
}

// What a read's callback holds: the load, until it is handed on.
struct config_reading {
    struct config_load *load;
};

static void config_read_next(struct sessions_core *core, struct config_load *load);

// cmd_source_file_done: a file read, its commands queued; the next file, or the end.
static void config_file_read(struct sessions_core *core, const struct sessions_file_done *done, void *data) {
    struct config_reading *reading = data;
    if (!done->closed || reading->load == nullptr) {
        return;
    }
    struct config_load *load = reading->load;
    reading->load = nullptr;
    str path = buf_str(&load->files.items[load->current]);
    if (done->error != 0) {
        // -q: a file that isn't there is no error (on Windows, with no glob, the read is what
        // finds it missing; TMUX-254).
        if (!(done->error == ENOENT && (load->flags & SESSIONS_CONFIG_QUIET) != 0)) {
            struct sessions_item *item = sessions_queue_find(core, load->item);
            if (item != nullptr) {
                struct buf text;
                buf_init(&text, core->a);
                sessions_file_strerror(done->error, &text);
                buf_format(&text, ": %.*s", (int)path.len, path.ptr);
                sessions_item_error(item, buf_str(&text));
                buf_drop(&text);
            }
        }
    } else if (done->buffer != nullptr && done->buffer->len != 0) {
        uint64_t last = load->after;
        if (!config_load_buffer(core, buf_str(done->buffer), path, load, &last)) {
            load->retval = SESSIONS_CMD_ERROR;
        } else {
            load->after = last;
        }
    }

    load->current++;
    if (load->current < load->files.len) {
        config_read_next(core, load);
    } else {
        uint64_t item = load->item;
        config_complete(core, load);
        sessions_queue_continue(core, item);
    }
}

static void config_reading_drop(struct allocator *a, void *data) {
    struct config_reading *reading = data;
    if (reading->load != nullptr) {
        config_load_free(a, reading->load);
    }
    ALLOC_DROP(a, reading, 1);
}

// file_read of the load's current file, then config_file_read.
static void config_read_next(struct sessions_core *core, struct config_load *load) {
    struct config_reading *reading = ALLOC(core->a, struct config_reading, 1);
    reading->load = load;
    struct sessions_file_key key;
    sessions_file_read(core, load->has_client ? &load->client : nullptr, buf_str(&load->files.items[load->current]),
                       config_file_read, reading, config_reading_drop, &key);
}

static bool config_composes_over(const struct sessions_core *core, str path) {
    const struct sessions_registry *r = core->registry;
    for (size_t i = 0; r != nullptr && i < r->composes_over.len; i++) {
        if (r->composes_over.items[i](core, path)) {
            return true;
        }
    }
    return false;
}

// Each path given, as the files to read, into load; retval Error for a pattern that matched none.
static void config_find_files(struct sessions_core *core, struct sessions_item *item, const struct lang_config_load *r,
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
            sessions_commands_expand_from_target(core, item, r->paths.items[i], &path);
        } else {
            buf_put(&path, r->paths.items[i]);
        }
        str p = buf_str(&path);
        if (str_eq(p, STR("-"))) {
            platform_buf_list_push(&load->files, p);
            continue;
        }
        // What the last programs.conf set goes before this one.
        if (!load->has_programs && (load->flags & SESSIONS_CONFIG_PARSEONLY) == 0) {
            if (config_composes_over(core, p)) {
                load->has_programs = true;
                buf_put(&load->programs, p);
            }
            struct sessions_event ev = {.kind = SESSIONS_EVENT_CONFIG_SOURCING};
            ev.config.path = p;
            sessions_core_raise(core, &ev);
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
            sessions_item_error(item, buf_str(&text));
            buf_drop(&text);
            load->retval = SESSIONS_CMD_ERROR;
        }
#endif
    }
    buf_drop(&pattern);
    buf_drop(&path);
    buf_drop(&cwd);
}

enum sessions_cmd_result sessions_commands_config_load(struct sessions_core *core, struct sessions_item *item,
                                                       const struct lang_config_load *r) {
    uint32_t *d = config_depth(core, item->has_client, item->client);
    if (*d >= SESSIONS_CONFIG_DEPTH_LIMIT) {
        sessions_item_error(item, STR("too many nested files"));
        return SESSIONS_CMD_ERROR;
    }
    (*d)++;
    sessions_log_debug("config load: depth now %" PRIu32, *d);

    struct config_load *load = ALLOC_ZEROED(core->a, struct config_load, 1);
    load->item = item->id;
    load->has_client = item->has_client;
    load->client = item->client;
    load->target = item->target;
    load->after = item->id;
    load->retval = SESSIONS_CMD_NORMAL;
    load->flags = (r->quiet ? SESSIONS_CONFIG_QUIET : 0) | (r->parse_only ? SESSIONS_CONFIG_PARSEONLY : 0) |
                  (r->verbose ? SESSIONS_CONFIG_VERBOSE : 0);
    platform_buf_list_init(&load->files, core->a);
    buf_init(&load->programs, core->a);
    config_find_files(core, item, r, load);

    if (load->files.len == 0) {
        enum sessions_cmd_result retval = load->retval;
        config_complete(core, load);
        return retval;
    }
    config_read_next(core, load);
    return SESSIONS_CMD_WAIT;
}

static enum sessions_cmd_result config_cmd_load(struct sessions_core *core, struct sessions_item *item) {
    const struct lang_config_load *r = lang_request_get_config_load(item->request);
    if (r == nullptr) {
        return sessions_commands_wrong(item);
    }
    struct sessions_found found;
    if (!sessions_commands_find(core, item, r->target, SESSIONS_TARGET_PANE, SESSIONS_FIND_CANFAIL, &found)) {
        return SESSIONS_CMD_ERROR;
    }
    return sessions_commands_config_load(core, item, r);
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
    .exec = config_cmd_load,
};
