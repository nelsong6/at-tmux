// buffer: list, set, delete, load, save, show, paste. choose is the choose screens', which aren't
// ported (PLAN 1.7), so the palette offers no folder of buffers either.
//
// Stated differences from the C (nothing reads them):
// - `buffer show` with no client (a config file's) prints the buffer as any command's output,
//   where the C read a client it didn't have.
//
// From tmux's cmd-list-buffers.c, cmd-set-buffer.c and cmd-paste-buffer.c:
// Copyright (c) 2007 Nicholas Marriott <nicholas.marriott@gmail.com>
// From tmux's cmd-load-buffer.c and cmd-save-buffer.c:
// Copyright (c) 2009 Tiago Cunha <me@tiagocunha.org>
// ISC licence: see COPYING.
#include "sessions/commands.h"

#include "sessions/core.h"
#include "sessions/file.h"
#include "sessions/format.h"
#include "sessions/pane.h"
#include "sessions/paste.h"
#include "vt/screen.h"
#include "sessions/server.h"
#include "sessions/sort.h"
#include "sessions/tty.h"
#include "sessions/ui.h"

#define BUFFER_CMD_LIST_TEMPLATE "#{buffer_name}: #{buffer_size} bytes: \"#{buffer_sample}\""

// --- buffer list ------------------------------------------------------------------------------------

struct buffer_cmd_row {
    const struct sessions_core *core;
    struct sessions_sink *sink;
    struct sessions_commands_list *l;
    const struct sessions_format_context *ctx;
};

static void buffer_cmd_row(void *arg) {
    struct buffer_cmd_row *row = arg;
    sessions_commands_list_one(row->core, row->sink, row->l, row->ctx, nullptr, 0);
}

static enum sessions_cmd_result buffer_cmd_list(struct sessions_core *core, struct sessions_sink *sink,
                                                const struct lang_request *request) {
    const struct lang_list *r = lang_request_get_list(request);
    if (r == nullptr || r->kind != lang_list_buffers) {
        return sessions_commands_wrong(sink);
    }
    struct sessions_commands_list l;
    sessions_commands_list_start(core, sink, r, BUFFER_CMD_LIST_TEMPLATE, &l);
    struct sessions_sort_criteria crit =
        sessions_sort_criteria(sessions_sort_order_from_string(r->order.len == 0 ? nullptr : &r->order), r->reverse);
    size_t count;
    const struct sessions_paste_buffer **buffers = sessions_sort_buffers(core, &crit, &count);
    // The names, as a row's filter or format could change the buffers under the walk's pointers.
    struct buf *names = count == 0 ? nullptr : ALLOC(core->a, struct buf, count);
    for (size_t i = 0; i < count; i++) {
        buf_init(&names[i], core->a);
        buf_put(&names[i], buf_str(&buffers[i]->name));
    }
    if (buffers != nullptr) {
        ALLOC_DROP(core->buffers->a, buffers, count);
    }
    struct sessions_format_context ctx = {.has_client = sink->has_client, .client = sink->client};
    struct buffer_cmd_row row = {.core = core, .sink = sink, .l = &l, .ctx = &ctx};
    for (size_t i = 0; i < count; i++) {
        sessions_format_with_buffer(buf_str(&names[i]), buffer_cmd_row, &row);
        buf_drop(&names[i]);
    }
    if (names != nullptr) {
        ALLOC_DROP(core->a, names, count);
    }
    return SESSIONS_CMD_NORMAL;
}

// --- buffer set, delete -------------------------------------------------------------------------------

// The buffer -b names (an error if it doesn't exist), or with none the newest automatic one: its
// name appended to out; false (why said) for none.
static bool buffer_cmd_named_or_top(const struct sessions_core *core, struct sessions_sink *sink, const str *name,
                                    struct buf *out) {
    if (name != nullptr) {
        if (sessions_paste_get(core->buffers, *name) != nullptr) {
            buf_put(out, *name);
            return true;
        }
        sessions_sink_failf(sink, "unknown buffer: %.*s", (int)name->len, name->ptr);
        return false;
    }
    const struct sessions_paste_buffer *pb = sessions_paste_top(core->buffers);
    if (pb == nullptr) {
        sessions_sink_fail(sink, STR("no buffer"));
        return false;
    }
    buf_put(out, buf_str(&pb->name));
    return true;
}

static enum sessions_cmd_result buffer_cmd_delete(struct sessions_core *core, struct sessions_sink *sink,
                                                  const struct lang_buffer_delete *d) {
    struct buf name;
    buf_init(&name, core->a);
    bool found = buffer_cmd_named_or_top(core, sink, d->has_buffer ? &d->buffer : nullptr, &name);
    if (found) {
        sessions_paste_free(core, buf_str(&name));
    }
    buf_drop(&name);
    return found ? SESSIONS_CMD_NORMAL : SESSIONS_CMD_ERROR;
}

// set -n: the buffer renamed.
static enum sessions_cmd_result buffer_cmd_rename(struct sessions_core *core, struct sessions_sink *sink,
                                                  const struct lang_buffer_set *r) {
    struct buf old;
    buf_init(&old, core->a);
    enum sessions_cmd_result result = SESSIONS_CMD_ERROR;
    if (buffer_cmd_named_or_top(core, sink, r->has_buffer ? &r->buffer : nullptr, &old)) {
        str from = buf_str(&old);
        struct error err;
        if (sessions_paste_rename(core, &from, &r->new_name, &err) != status_ok) {
            sessions_sink_fail(sink, error_text(&err));
        } else {
            result = SESSIONS_CMD_NORMAL;
        }
    }
    buf_drop(&old);
    return result;
}

// set -w: the client's terminal clipboard gets the bytes (tty_set_selection with no flags).
static void buffer_cmd_set_selection(struct sessions_core *core, uint32_t c, str data) {
    struct sessions_ttyw w;
    if (sessions_ttyw_get(core, c, &w)) {
        sessions_ttyw_set_selection(&w, STR(""), data);
    }
}

static enum sessions_cmd_result buffer_cmd_set(struct sessions_core *core, struct sessions_sink *sink,
                                               const struct lang_request *request) {
    const struct lang_buffer_delete *d = lang_request_get_buffer_delete(request);
    if (d != nullptr) {
        return buffer_cmd_delete(core, sink, d);
    }
    const struct lang_buffer_set *r = lang_request_get_buffer_set(request);
    if (r == nullptr) {
        return sessions_commands_wrong(sink);
    }
    bool has_tc;
    uint32_t tc;
    if (!sessions_commands_target_client(core, sink, r->target, true, &has_tc, &tc)) {
        return SESSIONS_CMD_ERROR;
    }
    if (r->has_new_name) {
        return buffer_cmd_rename(core, sink, r);
    }
    if (!r->has_data) {
        sessions_sink_fail(sink, STR("no data specified"));
        return SESSIONS_CMD_ERROR;
    }
    if (r->data.len == 0) {
        return SESSIONS_CMD_NORMAL;
    }
    struct buf data;
    buf_init(&data, core->a);
    if (r->append && r->has_buffer) {
        const struct sessions_paste_buffer *pb = sessions_paste_get(core->buffers, r->buffer);
        if (pb != nullptr) {
            buf_put(&data, buf_str(&pb->data));
        }
    }
    buf_put(&data, r->data);
    enum sessions_cmd_result result = SESSIONS_CMD_NORMAL;
    struct error err;
    if (sessions_paste_set(core, buf_str(&data), r->has_buffer ? &r->buffer : nullptr, &err) != status_ok) {
        sessions_sink_fail(sink, error_text(&err));
        result = SESSIONS_CMD_ERROR;
    } else if (r->clipboard && has_tc) {
        buffer_cmd_set_selection(core, tc, buf_str(&data));
    }
    buf_drop(&data);
    return result;
}

// --- buffer load, save, show ----------------------------------------------------------------------------

// A failed file said: "<path>: <why>: <path as given>", as the Rust's file_done and its callers made it.
static void buffer_cmd_file_failed(struct sessions_core *core, struct sessions_sink *sink, int32_t error, str found,
                                   str shown) {
    struct buf why;
    buf_init(&why, core->a);
    sessions_file_strerror(error, &why);
    sessions_sink_failf(sink, "%.*s: %.*s: %.*s", (int)found.len, found.ptr, (int)why.len, why.ptr, (int)shown.len,
                        shown.ptr);
    buf_drop(&why);
}

// buffer load and save read and write their file at once, and end as they did when they waited for it: what failed
// is said, and no command-error hook runs (tmux's returned CMD_RETURN_WAIT).
static enum sessions_cmd_result buffer_cmd_load(struct sessions_core *core, struct sessions_sink *sink,
                                                const struct lang_request *request) {
    const struct lang_buffer_load *r = lang_request_get_buffer_load(request);
    if (r == nullptr) {
        return sessions_commands_wrong(sink);
    }
    bool has_tc;
    uint32_t tc;
    if (!sessions_commands_target_client(core, sink, r->target, true, &has_tc, &tc)) {
        return SESSIONS_CMD_ERROR;
    }
    struct buf path;
    struct buf found;
    struct buf bytes;
    buf_init(&path, core->a);
    buf_init(&found, core->a);
    buf_init(&bytes, core->a);
    sessions_commands_expand_from_target(core, sink, r->path, &path);
    int32_t error =
        sessions_file_read(core, sink->has_client ? &sink->client : nullptr, buf_str(&path), &bytes, &found);
    if (error != 0) {
        buffer_cmd_file_failed(core, sink, error, buf_str(&found), buf_str(&path));
    } else if (bytes.len != 0) {
        struct error err;
        if (sessions_paste_set(core, buf_str(&bytes), r->has_buffer ? &r->buffer : nullptr, &err) != status_ok) {
            sessions_sink_fail(sink, error_text(&err));
        } else if (r->clipboard && has_tc) {
            const struct sessions_client *c = sessions_core_client(core, tc);
            if (c != nullptr && c->has_session && (c->flags & SESSIONS_CLIENT_DEAD) == 0) {
                buffer_cmd_set_selection(core, tc, buf_str(&bytes));
            }
        }
    }
    buf_drop(&bytes);
    buf_drop(&found);
    buf_drop(&path);
    return SESSIONS_CMD_NORMAL;
}

static enum sessions_cmd_result buffer_cmd_save(struct sessions_core *core, struct sessions_sink *sink,
                                                const struct lang_request *request) {
    const struct lang_buffer_save *save = lang_request_get_buffer_save(request);
    const struct lang_buffer_show *show = lang_request_get_buffer_show(request);
    if (save == nullptr && show == nullptr) {
        return sessions_commands_wrong(sink);
    }
    bool has_name = save != nullptr ? save->has_buffer : show->has_buffer;
    str name = save != nullptr ? save->buffer : show->buffer;
    const struct sessions_paste_buffer *pb;
    if (!has_name) {
        pb = sessions_paste_top(core->buffers);
        if (pb == nullptr) {
            sessions_sink_fail(sink, STR("no buffers"));
            return SESSIONS_CMD_ERROR;
        }
    } else {
        pb = sessions_paste_get(core->buffers, name);
        if (pb == nullptr) {
            sessions_sink_failf(sink, "no buffer %.*s", (int)name.len, name.ptr);
            return SESSIONS_CMD_ERROR;
        }
    }

    struct buf path;
    buf_init(&path, core->a);
    if (save == nullptr) {
        const struct sessions_client *c = sink->has_client ? sessions_core_client(core, sink->client) : nullptr;
        if (c == nullptr || c->has_session) {
            sessions_sink_print(sink, buf_str(&pb->data));
            buf_drop(&path);
            return SESSIONS_CMD_NORMAL;
        }
        buf_put(&path, STR("-"));
    } else {
        sessions_commands_expand_from_target(core, sink, save->path, &path);
    }
    struct buf found;
    buf_init(&found, core->a);
    int32_t error = sessions_file_write(core, sink->has_client ? &sink->client : nullptr, buf_str(&path),
                                        save != nullptr && save->append, buf_str(&pb->data), &found);
    if (error != 0) {
        buffer_cmd_file_failed(core, sink, error, buf_str(&found), buf_str(&path));
    }
    buf_drop(&found);
    buf_drop(&path);
    return SESSIONS_CMD_NORMAL;
}

// --- buffer paste ---------------------------------------------------------------------------------------

void sessions_commands_paste_bytes(str data, str separator, bool bracket, struct buf *out) {
    if (bracket) {
        buf_put(out, STR("\x1b[200~"));
    }
    size_t start = 0;
    for (size_t i = 0; i < data.len; i++) {
        if (data.ptr[i] == '\n') {
            buf_put(out, str_slice(data, start, i - start));
            buf_put(out, separator);
            start = i + 1;
        }
    }
    buf_put(out, str_slice(data, start, data.len - start));
    if (bracket) {
        buf_put(out, STR("\x1b[201~"));
    }
}

// buffer paste's work, once its buffer is found: its text written to the pane, its newlines separator, bracketed when
// asked and the pane's screen takes it; the buffer freed after with delete_after.
static void buffer_cmd_paste_do(struct sessions_core *core, uint32_t pane, const struct sessions_paste_buffer *pb,
                                str separator, bool bracketed, bool delete_after) {
    struct buf name;
    buf_init(&name, core->a);
    buf_put(&name, buf_str(&pb->name));
    const struct sessions_pane *wp = sessions_core_pane(core, pane);
    if ((wp->flags & SESSIONS_PANE_INPUTOFF) == 0 && wp->native) {
        // An app of ix's has no terminal to read: it takes the paste whole, its lines as they are, as the clipboard's.
        struct buf bytes;
        buf_init(&bytes, core->a);
        sessions_commands_paste_bytes(buf_str(&pb->data), str_eq(separator, STR("\r")) ? STR("\n") : separator, false,
                                      &bytes);
        if (sessions_pane_has_terminal(wp)) {
            sessions_native_paste(core, pane, buf_str(&bytes));
        }
        buf_drop(&bytes);
    } else if ((wp->flags & SESSIONS_PANE_INPUTOFF) == 0) {
        // The screen it shows: a mode's, or the program's own.
        uint32_t mode = wp->nmodes != 0 ? sessions_mode_screen(wp->modes[0])->mode : wp->base.mode;
        bool bracket = bracketed && (mode & VT_MODE_BRACKETPASTE) != 0;
        struct buf bytes;
        buf_init(&bytes, core->a);
        sessions_commands_paste_bytes(buf_str(&pb->data), separator, bracket, &bytes);
        sessions_pane_write(core, pane, buf_str(&bytes));
        buf_drop(&bytes);
    }
    if (delete_after) {
        sessions_paste_free(core, buf_str(&name));
    }
    buf_drop(&name);
}

static enum sessions_cmd_result buffer_cmd_paste(struct sessions_core *core, struct sessions_sink *sink,
                                                 const struct lang_request *request) {
    const struct lang_buffer_paste *r = lang_request_get_buffer_paste(request);
    if (r == nullptr) {
        return sessions_commands_wrong(sink);
    }
    struct sessions_found target;
    if (!sessions_commands_find(core, sink, r->target, SESSIONS_TARGET_PANE, 0, &target) || !target.has_pane) {
        return SESSIONS_CMD_ERROR;
    }
    uint32_t pane = target.pane;
    if (sessions_core_pane(core, pane) == nullptr) {
        return SESSIONS_CMD_ERROR;
    }
    if (sessions_pane_exited(core, pane)) {
        sessions_sink_fail(sink, STR("target pane has exited"));
        return SESSIONS_CMD_ERROR;
    }
    const struct sessions_paste_buffer *pb;
    if (!r->has_buffer) {
        pb = sessions_paste_top(core->buffers);
    } else {
        pb = sessions_paste_get(core->buffers, r->buffer);
        if (pb == nullptr) {
            sessions_sink_failf(sink, "no buffer %.*s", (int)r->buffer.len, r->buffer.ptr);
            return SESSIONS_CMD_ERROR;
        }
    }
    if (pb == nullptr) {
        return SESSIONS_CMD_NORMAL;
    }
    str separator = r->has_separator ? r->separator : r->keep_newlines ? STR("\n") : STR("\r");
    buffer_cmd_paste_do(core, pane, pb, separator, r->bracketed, r->delete_after);
    return SESSIONS_CMD_NORMAL;
}

STATUS enum status sessions_paste_into(struct sessions_core *core, uint32_t pane, const str *buffer, bool bracketed,
                                       struct error *err) {
    if (sessions_core_pane(core, pane) == nullptr || sessions_pane_exited(core, pane)) {
        error_set(err, "the pane has exited");
        return status_failed;
    }
    const struct sessions_paste_buffer *pb =
        buffer == nullptr ? sessions_paste_top(core->buffers) : sessions_paste_get(core->buffers, *buffer);
    if (pb == nullptr) {
        error_set(err, buffer == nullptr ? "no buffers" : "no such buffer");
        return status_failed;
    }
    if (sessions_pane_in_copy_mode(core, pane)) {
        sessions_pane_reset_mode_all(core, pane);
    }
    buffer_cmd_paste_do(core, pane, pb, STR("\r"), bracketed, false);
    return status_ok;
}

// --- The entries -----------------------------------------------------------------------------------------

const struct sessions_command_entry sessions_cmd_buffer_list = {
    .piece = "sessions",
    .noun = "buffer",
    .verb = "list",
    .old_name = "list-buffers",
    .alias = "lsb",
    .flags = SESSIONS_COMMAND_AFTER_HOOK,
    .call = buffer_cmd_list,
};

const struct sessions_command_entry sessions_cmd_buffer_set = {
    .piece = "sessions",
    .noun = "buffer",
    .verb = "set",
    .old_name = "set-buffer",
    .alias = "setb",
    .flags = SESSIONS_COMMAND_AFTER_HOOK,
    .call = buffer_cmd_set,
};

const struct sessions_command_entry sessions_cmd_buffer_delete = {
    .piece = "sessions",
    .noun = "buffer",
    .verb = "delete",
    .old_name = "delete-buffer",
    .alias = "deleteb",
    .flags = SESSIONS_COMMAND_AFTER_HOOK,
    .call = buffer_cmd_set,
};

const struct sessions_command_entry sessions_cmd_buffer_load = {
    .piece = "sessions",
    .noun = "buffer",
    .verb = "load",
    .old_name = "load-buffer",
    .alias = "loadb",
    .flags = SESSIONS_COMMAND_AFTER_HOOK,
    .call = buffer_cmd_load,
};

const struct sessions_command_entry sessions_cmd_buffer_save = {
    .piece = "sessions",
    .noun = "buffer",
    .verb = "save",
    .old_name = "save-buffer",
    .alias = "saveb",
    .flags = SESSIONS_COMMAND_AFTER_HOOK,
    .call = buffer_cmd_save,
};

const struct sessions_command_entry sessions_cmd_buffer_show = {
    .piece = "sessions",
    .noun = "buffer",
    .verb = "show",
    .old_name = "show-buffer",
    .alias = "showb",
    .flags = SESSIONS_COMMAND_AFTER_HOOK,
    .call = buffer_cmd_save,
};

const struct sessions_command_entry sessions_cmd_buffer_paste = {
    .piece = "sessions",
    .noun = "buffer",
    .verb = "paste",
    .old_name = "paste-buffer",
    .alias = "pasteb",
    .flags = SESSIONS_COMMAND_AFTER_HOOK,
    .call = buffer_cmd_paste,
};

const struct sessions_command_entry *const sessions_cmd_buffer_entries[] = {
    &sessions_cmd_buffer_list, &sessions_cmd_buffer_set,  &sessions_cmd_buffer_delete, &sessions_cmd_buffer_load,
    &sessions_cmd_buffer_save, &sessions_cmd_buffer_show, &sessions_cmd_buffer_paste,
};
const size_t sessions_cmd_buffer_entries_count =
    sizeof sessions_cmd_buffer_entries / sizeof sessions_cmd_buffer_entries[0];
