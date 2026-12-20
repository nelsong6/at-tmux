// key: bind, unbind, list. A binding's action is a function, called directly as the key is pressed, or a compiled
// function, never command text (kb ix-is-functions-commands-only-in-the-shell): the language reads a person's words to
// it once, as it is bound. `key bind C-x pane kill` names the function `pane kill` of the generated table, with the
// arguments after its name; `key bind C-x handler close-pane` the compiled function registered by
// that name, looked up once, as it is bound.
//
// Stated differences from the C (nothing reads them):
// - A binding's action as `key list` prints it is the language's words for the request, a compiled
//   function as `handler <name>`, and a sequence's parts joined by ` \; `; the C printed its command list.
//
// From tmux's cmd-bind-key.c, cmd-unbind-key.c and cmd-list-keys.c:
// Copyright (c) 2007 Nicholas Marriott <nicholas.marriott@gmail.com>
// ISC licence: see COPYING.
#include "sessions/commands.h"

#include "sessions/core.h"
#include "sessions/key_bindings.h"
#include "sessions/keys.h"
#include "sessions/options.h"
#include "sessions/registry.h"
#include "sessions/status.h"
#include "vt/utf8.h"

// --- Actions --------------------------------------------------------------------------------------

enum status sessions_commands_action_from(const struct sessions_core *core, const struct lang_action *a,
                                          bool *has, struct sessions_action *out, struct error *err) {
    *has = false;
    switch (a->action_case) {
    case lang_action_action_none:
        return status_ok;
    case lang_action_is_request: {
        const struct lang_request *r = lang_action_get_request(a);
        if (r == nullptr || r->request_case == lang_request_request_none) {
            error_set(err, "no command");
            return status_failed;
        }
        if (sessions_action_function(core->a, sessions_request_clone(core->a, r), out, err) != status_ok) {
            return status_failed;
        }
        *has = true;
        return status_ok;
    }
    case lang_action_is_handler: {
        str name = *lang_action_get_handler(a);
        // Resolved once, as it is bound: the binding holds the function and its data.
        const struct sessions_handler *h = sessions_registry_named(core->registry, name);
        if (h == nullptr) {
            error_set(err, "unknown handler: %.*s", (int)name.len, name.ptr);
            return status_failed;
        }
        *out = sessions_action_of_handler(h);
        *has = true;
        return status_ok;
    }
    }
    error_set(err, "no command");
    return status_failed;
}

void sessions_commands_action_text(struct allocator *a, const struct sessions_action *action, struct buf *out) {
    switch (action->kind) {
    case SESSIONS_ACTION_FUNCTION:
        if (!lang_words_print_text(a, action->request, out)) {
            const char *name = lang_command_name(action->request);
            buf_put(out, str_from(name == nullptr ? "" : name));
        }
        return;
    case SESSIONS_ACTION_CALL:
        buf_format(out, "%s %s", LANG_HANDLER, action->call_name);
        return;
    case SESSIONS_ACTION_SEQUENCE:
        for (size_t i = 0; i < action->sequence.len; i++) {
            if (i != 0) {
                buf_put(out, STR(" \\; "));
            }
            sessions_commands_action_text(a, &action->sequence.items[i], out);
        }
        return;
    }
}

// --- key bind, key unbind -------------------------------------------------------------------------

// key_string_lookup_string as bind and unbind take it: false for KEYC_NONE or KEYC_UNKNOWN.
static bool key_cmd_bindable(str name, platform_key_code *key) {
    return sessions_key_from_name(name, key) && *key != PLATFORM_KEYC_NONE;
}

// The table -T or -n names (root, else prefix).
static str key_cmd_table(bool has_table, str table, bool root) {
    if (has_table) {
        return table;
    }
    return root ? STR("root") : STR("prefix");
}

enum sessions_cmd_result sessions_commands_key_bind(struct sessions_core *core, struct sessions_sink *sink,
                                                    const struct lang_key_bind *r) {
    platform_key_code key;
    if (!key_cmd_bindable(r->key, &key)) {
        struct buf why;
        buf_init(&why, sink->a);
        buf_format(&why, "unknown key: %.*s", (int)r->key.len, r->key.ptr);
        sessions_sink_fail(sink, buf_str(&why));
        buf_drop(&why);
        return SESSIONS_CMD_ERROR;
    }
    str table = key_cmd_table(r->has_key_table, r->key_table, r->root_table);
    bool has_action = false;
    struct sessions_action action;
    if (r->action != nullptr) {
        struct error err;
        if (sessions_commands_action_from(core, r->action, &has_action, &action, &err) != status_ok) {
            sessions_sink_fail(sink, error_text(&err));
            return SESSIONS_CMD_ERROR;
        }
    }
    sessions_key_bindings_add(core, table, key, r->has_note ? &r->note : nullptr, r->repeats,
                              has_action ? &action : nullptr);
    return SESSIONS_CMD_NORMAL;
}

// Says why unless -q, and fails.
static enum sessions_cmd_result key_cmd_unbind_fail(struct sessions_sink *sink, bool quiet, str text) {
    if (!quiet) {
        sessions_sink_fail(sink, text);
    }
    return SESSIONS_CMD_ERROR;
}

static bool key_cmd_table_exists(const struct sessions_core *core, str table) {
    return vt_map_find(&core->bindings->tables, &table) != nullptr;
}

enum sessions_cmd_result sessions_commands_key_unbind(struct sessions_core *core, struct sessions_sink *sink,
                                                      const struct lang_key_unbind *r) {
    struct buf why;
    buf_init(&why, sink->a);
    enum sessions_cmd_result result = SESSIONS_CMD_NORMAL;
    if (r->all) {
        str table = key_cmd_table(r->has_key_table, r->key_table, r->root_table);
        if (r->has_key) {
            result = key_cmd_unbind_fail(sink, r->quiet, STR("key given with -a"));
        } else if (!key_cmd_table_exists(core, table)) {
            buf_format(&why, "table %.*s doesn't exist", (int)table.len, table.ptr);
            result = key_cmd_unbind_fail(sink, r->quiet, buf_str(&why));
        } else {
            sessions_key_bindings_remove_table(core, table);
        }
        buf_drop(&why);
        return result;
    }

    platform_key_code key;
    if (!r->has_key) {
        result = key_cmd_unbind_fail(sink, r->quiet, STR("missing key"));
    } else if (!key_cmd_bindable(r->key, &key)) {
        buf_format(&why, "unknown key: %.*s", (int)r->key.len, r->key.ptr);
        result = key_cmd_unbind_fail(sink, r->quiet, buf_str(&why));
    } else if (r->has_key_table && !key_cmd_table_exists(core, r->key_table)) {
        buf_format(&why, "table %.*s doesn't exist", (int)r->key_table.len, r->key_table.ptr);
        result = key_cmd_unbind_fail(sink, r->quiet, buf_str(&why));
    } else {
        sessions_key_bindings_remove(core, key_cmd_table(r->has_key_table, r->key_table, r->root_table), key);
    }
    buf_drop(&why);
    return result;
}

// --- key list -------------------------------------------------------------------------------------

// What key list says: with -1 to the target client's status line, else printed.
struct key_cmd_say {
    struct sessions_core *core;
    struct sessions_sink *sink;
    bool status;
    uint32_t client;
};

static void key_cmd_line(struct key_cmd_say *say, str text) {
    if (say->status) {
        sessions_status_message_set_for(say->core, &say->client, -1, true, false, false, text);
    } else {
        sessions_sink_print(say->sink, text);
    }
}

static const struct sessions_key_table *key_cmd_find_table(const struct sessions_core *core, str name) {
    const struct sessions_key_table_entry *e = vt_map_find(&core->bindings->tables, &name);
    return e == nullptr ? nullptr : e->table;
}

static bool key_cmd_has_note(const struct sessions_binding *b) {
    return b->has_note && b->note.len != 0;
}

// Whether a binding is the one asked for (all with no key).
static bool key_cmd_wanted(const struct sessions_binding *b, bool has_only, platform_key_code only) {
    return !has_only || b->key == only;
}

// cmd_list_keys_get_width: the widest key with a note in a table.
static uint32_t key_cmd_notes_width(const struct sessions_core *core, str table, bool has_only,
                                    platform_key_code only) {
    const struct sessions_key_table *t = key_cmd_find_table(core, table);
    if (t == nullptr) {
        return 0;
    }
    uint32_t width = 0;
    struct buf name;
    buf_init(&name, core->a);
    for (size_t i = 0; i < vt_map_count(&t->bindings); i++) {
        const struct sessions_binding *b = vt_map_at(&t->bindings, i);
        if (!key_cmd_wanted(b, has_only, only) || platform_key_is_mouse(b->key) || !key_cmd_has_note(b)) {
            continue;
        }
        buf_clear(&name);
        sessions_key_name(&name, b->key);
        uint32_t w = vt_utf8_cstrwidth(buf_str(&name));
        if (w > width) {
            width = w;
        }
    }
    buf_drop(&name);
    return width;
}

// cmd_list_keys_print_notes: each binding with a note (with -a, every one, its action standing for
// its note), the key padded to width; whether any was.
static bool key_cmd_print_notes(struct key_cmd_say *say, const struct lang_key_list *r, str table, uint32_t width,
                                bool has_only, platform_key_code only, str prefix) {
    const struct sessions_key_table *t = key_cmd_find_table(say->core, table);
    if (t == nullptr) {
        return false;
    }
    struct allocator *a = say->core->a;
    bool found = false;
    struct buf name;
    struct buf line;
    buf_init(&name, a);
    buf_init(&line, a);
    for (size_t i = 0; i < vt_map_count(&t->bindings); i++) {
        const struct sessions_binding *b = vt_map_at(&t->bindings, i);
        if (!key_cmd_wanted(b, has_only, only) || platform_key_is_mouse(b->key) ||
            (!key_cmd_has_note(b) && !r->include_unnoted)) {
            continue;
        }
        found = true;
        buf_clear(&name);
        sessions_key_name(&name, b->key);
        buf_clear(&line);
        buf_put(&line, prefix);
        vt_utf8_padcstr(&line, buf_str(&name), width + 1);
        if (key_cmd_has_note(b)) {
            buf_put(&line, buf_str(&b->note));
        } else {
            sessions_commands_action_text(a, &b->action, &line);
        }
        key_cmd_line(say, buf_str(&line));
        if (r->first_only) {
            break;
        }
    }
    buf_drop(&name);
    buf_drop(&line);
    return found;
}

// -N with no table: root's notes, then the prefix table's after the prefix key's name (or -P).
static bool key_cmd_list_notes(struct key_cmd_say *say, const struct lang_key_list *r, bool has_only,
                               platform_key_code only) {
    struct allocator *a = say->core->a;
    // cmd_list_keys_get_prefix: -P's text, or the prefix key's name and a space.
    platform_key_code prefix_key = (platform_key_code)sessions_options_get_number(
        say->core, (struct sessions_place){.kind = SESSIONS_PLACE_GLOBAL_SESSION}, STR("prefix"));
    bool prefix = prefix_key != PLATFORM_KEYC_NONE;
    struct buf start;
    buf_init(&start, a);
    if (r->has_prefix) {
        buf_put(&start, r->prefix);
    } else if (prefix) {
        sessions_key_name(&start, prefix_key);
        buf_put_byte(&start, ' ');
    }
    uint32_t width = key_cmd_notes_width(say->core, STR("root"), has_only, only);
    if (prefix) {
        uint32_t w = key_cmd_notes_width(say->core, STR("prefix"), has_only, only);
        if (w == 0) {
            prefix = false;
        } else if (w > width) {
            width = w;
        }
    }
    struct buf empty;
    buf_init(&empty, a);
    vt_utf8_padcstr(&empty, STR(""), vt_utf8_cstrwidth(buf_str(&start)));
    bool found = key_cmd_print_notes(say, r, STR("root"), width, has_only, only, buf_str(&empty));
    if (prefix && key_cmd_print_notes(say, r, STR("prefix"), width, has_only, only, buf_str(&start))) {
        found = true;
    }
    buf_drop(&empty);
    buf_drop(&start);
    return found;
}

// Every binding (of one table, or of one key) as `key bind [-r] -T table key action`, the columns
// padded to their widest; whether any was.
static bool key_cmd_list_bindings(struct key_cmd_say *say, const struct lang_key_list *r, bool has_only,
                                  platform_key_code only) {
    const struct sessions_core *core = say->core;
    struct allocator *a = core->a;
    const struct vt_map *tables = &core->bindings->tables;
    bool repeat = false;
    uint32_t table_width = 0;
    uint32_t key_width = 0;
    struct buf name;
    struct buf key;
    buf_init(&name, a);
    buf_init(&key, a);
    for (int pass = 0; pass < 2; pass++) {
        for (size_t i = 0; i < vt_map_count(tables); i++) {
            const struct sessions_key_table_entry *e = vt_map_at(tables, i);
            if (r->has_table && !str_eq(r->table, e->name)) {
                continue;
            }
            const struct vt_map *bindings = &e->table->bindings;
            for (size_t j = 0; j < vt_map_count(bindings); j++) {
                const struct sessions_binding *b = vt_map_at(bindings, j);
                if (!key_cmd_wanted(b, has_only, only)) {
                    continue;
                }
                buf_clear(&name);
                sessions_key_name(&name, b->key);
                buf_clear(&key);
                lang_words_join((const str[]){buf_str(&name)}, 1, &key);
                if (pass == 0) {
                    repeat |= b->repeat;
                    uint32_t tw = vt_utf8_cstrwidth(e->name);
                    uint32_t kw = vt_utf8_cstrwidth(buf_str(&key));
                    table_width = tw > table_width ? tw : table_width;
                    key_width = kw > key_width ? kw : key_width;
                    continue;
                }
                struct buf line;
                buf_init(&line, a);
                buf_put(&line, STR("key bind "));
                if (repeat) {
                    buf_put(&line, b->repeat ? STR("-r ") : STR("   "));
                }
                buf_put(&line, STR("-T "));
                vt_utf8_padcstr(&line, e->name, table_width);
                buf_put_byte(&line, ' ');
                vt_utf8_padcstr(&line, buf_str(&key), key_width);
                buf_put_byte(&line, ' ');
                sessions_commands_action_text(a, &b->action, &line);
                key_cmd_line(say, buf_str(&line));
                buf_drop(&line);
                if (r->first_only) {
                    break;
                }
            }
        }
    }
    buf_drop(&name);
    buf_drop(&key);
    // Found: anything wanted was there (pass 0 measured it).
    return table_width != 0;
}

enum sessions_cmd_result sessions_commands_key_list(struct sessions_core *core, struct sessions_sink *sink,
                                                    const struct lang_key_list *r) {
    struct key_cmd_say say = {.core = core, .sink = sink};
    if (r->first_only && sink->has_target_client) {
        say.status = true;
        say.client = sink->target_client;
    }

    bool has_only = false;
    platform_key_code only = 0;
    struct buf why;
    buf_init(&why, sink->a);
    if (r->has_key) {
        platform_key_code k;
        if (!sessions_key_from_name(r->key, &k)) {
            buf_format(&why, "invalid key: %.*s", (int)r->key.len, r->key.ptr);
            sessions_sink_fail(sink, buf_str(&why));
            buf_drop(&why);
            return SESSIONS_CMD_ERROR;
        }
        has_only = true;
        only = k & (PLATFORM_KEYC_MASK_KEY | PLATFORM_KEYC_MASK_MODIFIERS);
    }
    if (r->has_table && key_cmd_find_table(core, r->table) == nullptr) {
        buf_format(&why, "table %.*s doesn't exist", (int)r->table.len, r->table.ptr);
        sessions_sink_fail(sink, buf_str(&why));
        buf_drop(&why);
        return SESSIONS_CMD_ERROR;
    }

    bool found;
    if (!r->notes_only) {
        found = key_cmd_list_bindings(&say, r, has_only, only);
    } else if (!r->has_table) {
        found = key_cmd_list_notes(&say, r, has_only, only);
    } else {
        uint32_t width = key_cmd_notes_width(core, r->table, has_only, only);
        found = key_cmd_print_notes(&say, r, r->table, width, has_only, only, r->has_prefix ? r->prefix : STR(""));
    }

    if (has_only && !found) {
        buf_format(&why, "unknown key: %.*s", (int)r->key.len, r->key.ptr);
        sessions_sink_fail(sink, buf_str(&why));
        buf_drop(&why);
        return SESSIONS_CMD_ERROR;
    }
    buf_drop(&why);
    return SESSIONS_CMD_NORMAL;
}

// --- The entries ------------------------------------------------------------------------------------

static enum sessions_cmd_result key_cmd_bind(struct sessions_core *core, struct sessions_sink *sink,
                                             const struct lang_request *request) {
    const struct lang_key_bind *r = lang_request_get_key_bind(request);
    return r == nullptr ? sessions_commands_wrong(sink) : sessions_commands_key_bind(core, sink, r);
}

static enum sessions_cmd_result key_cmd_unbind(struct sessions_core *core, struct sessions_sink *sink,
                                               const struct lang_request *request) {
    const struct lang_key_unbind *r = lang_request_get_key_unbind(request);
    return r == nullptr ? sessions_commands_wrong(sink) : sessions_commands_key_unbind(core, sink, r);
}

static enum sessions_cmd_result key_cmd_list(struct sessions_core *core, struct sessions_sink *sink,
                                             const struct lang_request *request) {
    const struct lang_key_list *r = lang_request_get_key_list(request);
    return r == nullptr ? sessions_commands_wrong(sink) : sessions_commands_key_list(core, sink, r);
}

const struct sessions_command_entry sessions_cmd_key_bind = {
    .piece = "sessions",
    .noun = "key",
    .verb = "bind",
    .old_name = "bind-key",
    .alias = "bind",
    .usage = "[-nr] [-T key-table] [-N note] key [command [argument ...]]",
    .target = SESSIONS_TARGET_NONE,
    .flags = SESSIONS_COMMAND_AFTER_HOOK,
    .call = key_cmd_bind,
};

const struct sessions_command_entry sessions_cmd_key_unbind = {
    .piece = "sessions",
    .noun = "key",
    .verb = "unbind",
    .old_name = "unbind-key",
    .alias = "unbind",
    .usage = "[-anq] [-T key-table] key",
    .target = SESSIONS_TARGET_NONE,
    .flags = SESSIONS_COMMAND_AFTER_HOOK,
    .call = key_cmd_unbind,
};

const struct sessions_command_entry sessions_cmd_key_list = {
    .piece = "sessions",
    .noun = "key",
    .verb = "list",
    .old_name = "list-keys",
    .alias = "lsk",
    .usage = "[-1aN] [-P prefix-string] [-T key-table] [key]",
    .target = SESSIONS_TARGET_NONE,
    .flags = SESSIONS_COMMAND_START_SERVER | SESSIONS_COMMAND_AFTER_HOOK,
    .call = key_cmd_list,
};
