// option: set, show; hook: set, show. set-hook and show-hooks shared cmd-set-option.c's and
// cmd-show-options.c's execs, so the hook commands run the same functions over the hooks
// (SESSIONS_OF_HOOKS). A hook is an array option of typed actions; each item is one action, a
// request or a handler, never command text.
//
// Stated differences from the C (nothing reads them):
// - The option name is not expanded as a format (format_single_from_target on argument): formats
//   are for drawing. -F still expands the value.
// - set-window-option and show-window-options (the old -w commands) are not commands of the world;
//   `option set -w` is.
// - A hook's action is one typed action (a request or a handler), never parsed text.
//
// From tmux's cmd-set-option.c and cmd-show-options.c:
// Copyright (c) 2007 Nicholas Marriott <nicholas.marriott@gmail.com>
// ISC licence: see COPYING.
#include "sessions/commands.h"

#include <inttypes.h>

#include "sessions/answer.h"
#include "sessions/core.h"
#include "sessions/low.h"
#include "sessions/options.h"
#include "sessions/tab.h"

// --- What was asked -------------------------------------------------------------------------------

bool sessions_commands_value_text(const struct lang_value *v, struct buf *out) {
    switch (v->value_case) {
    case lang_value_is_text:
        buf_put(out, *lang_value_get_text(v));
        return true;
    case lang_value_is_number:
        buf_format(out, "%" PRId64, *lang_value_get_number(v));
        return true;
    case lang_value_is_flag:
        buf_put(out, *lang_value_get_flag(v) ? STR("on") : STR("off"));
        return true;
    case lang_value_is_time:
        buf_format(out, "%" PRId64, *lang_value_get_time(v));
        return true;
    case lang_value_is_pane:
        buf_format(out, "%%%" PRIu32, lang_value_get_pane(v)->id);
        return true;
    case lang_value_is_tab:
        buf_format(out, "@%" PRIu32, lang_value_get_tab(v)->id);
        return true;
    case lang_value_is_session:
        buf_format(out, "$%" PRIu32, lang_value_get_session(v)->id);
        return true;
    case lang_value_is_unset:
    case lang_value_value_none:
        return false;
    }
    return false;
}

void sessions_option_set_args_init(struct allocator *a, struct sessions_option_set_args *args) {
    *args = (struct sessions_option_set_args){0};
    buf_init(&args->value, a);
}

void sessions_option_set_args_drop(struct allocator *a, struct sessions_option_set_args *args) {
    buf_drop(&args->value);
    if (args->has_action) {
        sessions_action_drop(a, &args->action);
    }
    *args = (struct sessions_option_set_args){0};
}

void sessions_commands_option_read_set(const struct lang_option_set *r, struct sessions_option_set_args *out) {
    out->name = r->name;
    if (r->value != nullptr) {
        out->unset = r->value->value_case == lang_value_is_unset;
        out->has_value = sessions_commands_value_text(r->value, &out->value);
    }
    out->flags = (struct sessions_scope_flags){.global = r->global,
                                               .server = r->scope == lang_option_scope_server,
                                               .window = r->scope == lang_option_scope_tab,
                                               .pane = r->scope == lang_option_scope_pane};
    out->target = r->target;
    out->append = r->append;
    out->expand = r->expand_format;
    out->only_if_unset = r->only_if_unset;
    out->quiet = r->quiet;
    out->unset_in_panes = r->unset_in_panes;
}

enum status sessions_commands_hook_read_set(const struct sessions_core *core, const struct lang_hook_set *r,
                                            struct sessions_option_set_args *out, struct error *err) {
    if (r->action != nullptr &&
        sessions_commands_action_from(core, r->action, &out->has_action, &out->action, err) != status_ok) {
        return status_failed;
    }
    out->name = r->hook;
    out->flags = (struct sessions_scope_flags){
        .global = r->global, .window = r->scope == lang_hook_scope_tab, .pane = r->scope == lang_hook_scope_pane};
    out->target = r->target;
    out->append = r->append;
    out->unset = r->unset;
    out->run_now = r->run_now;
    return status_ok;
}

void sessions_commands_option_read_show(const struct lang_option_show *r, struct sessions_option_show_args *out) {
    *out = (struct sessions_option_show_args){
        .has_name = r->has_name,
        .name = r->name,
        .flags = {.global = r->global,
                  .server = r->scope == lang_option_scope_server,
                  .window = r->scope == lang_option_scope_tab,
                  .pane = r->scope == lang_option_scope_pane},
        .target = r->target,
        .inherited = r->inherited,
        .hooks = r->hooks,
        .quiet = r->quiet,
        .value_only = r->value_only,
    };
}

void sessions_commands_hook_read_show(const struct lang_hook_show *r, struct sessions_option_show_args *out) {
    *out = (struct sessions_option_show_args){
        .has_name = r->has_hook,
        .name = r->hook,
        .flags = {.global = r->global, .pane = r->pane, .window = r->tab},
        .target = r->target,
    };
}

// -t as a person would type it (args_get(args, 't')), into text; false for none.
static bool option_cmd_target_text(const struct lang_target *target, struct buf *text) {
    return target != nullptr && sessions_find_target_text(target, text);
}

// options_scope_from_name with -t's text.
STATUS static enum status option_cmd_scope_from_name(const struct sessions_core *core, const struct sessions_item *item,
                                              struct sessions_scope_flags flags, str name,
                                              const struct lang_target *target, struct sessions_place *place,
                                              uint8_t *scope, struct error *err) {
    struct buf text;
    buf_init(&text, item->a);
    str t = {0};
    bool has = option_cmd_target_text(target, &text);
    if (has) {
        t = buf_str(&text);
    }
    enum status s = sessions_options_scope_from_name(core, flags, name, &item->target, has ? &t : nullptr, place,
                                                     scope, err);
    buf_drop(&text);
    return s;
}

// The match of a name a person typed, said on the item unless quiet: whether to go on, and if not
// the result.
static bool option_cmd_match(const struct sessions_core *core, struct sessions_item *item, str argument, bool quiet,
                             str *name, bool *has_idx, uint32_t *idx, enum sessions_cmd_result *result) {
    enum sessions_option_match m = sessions_options_match_name(core, argument, name, has_idx, idx);
    if (m == SESSIONS_OPTION_MATCH_FOUND) {
        return true;
    }
    if (quiet) {
        *result = SESSIONS_CMD_NORMAL;
        return false;
    }
    sessions_item_errorf(item, "%s option: %.*s", m == SESSIONS_OPTION_MATCH_AMBIGUOUS ? "ambiguous" : "invalid",
                         (int)argument.len, argument.ptr);
    *result = SESSIONS_CMD_ERROR;
    return false;
}

// --- option set, hook set -------------------------------------------------------------------------

// Removes or defaults the option, failing the command with its cause.
static bool option_cmd_remove(struct sessions_core *core, struct sessions_item *item, struct sessions_place place,
                              str name, const uint32_t *idx) {
    struct error err;
    if (sessions_options_remove_or_default(core, place, name, idx, &err) != status_ok) {
        sessions_item_error(item, error_text(&err));
        return false;
    }
    return true;
}

// -U: unsets it in every pane of the tab too.
static bool option_cmd_unset_panes(struct sessions_core *core, struct sessions_item *item, str name,
                                   const uint32_t *idx) {
    const struct sessions_tab *tab = item->target.has_tab ? sessions_core_tab(core, item->target.tab) : nullptr;
    if (tab == nullptr) {
        return true;
    }
    struct sessions_id_list panes = {0};
    for (size_t i = 0; i < tab->panes.len; i++) {
        sessions_id_list_push(core->a, &panes, tab->panes.items[i]);
    }
    bool ok = true;
    for (size_t i = 0; ok && i < panes.len; i++) {
        struct sessions_place p = {.kind = SESSIONS_PLACE_PANE, .id = panes.items[i]};
        const struct sessions_options *oo = sessions_options_at(core, p);
        if (oo != nullptr && sessions_options_get_only(oo, name) != nullptr) {
            ok = option_cmd_remove(core, item, p, name, idx);
        }
    }
    sessions_id_list_drop(core->a, &panes);
    return ok;
}

// Sets an array item, or the whole array, or a hook's actions.
STATUS static enum status option_cmd_set_array(struct sessions_core *core, enum sessions_options_of of,
                                        const struct sessions_option_set_args *args, struct sessions_place place,
                                        str name, const uint32_t *idx, str value, struct error *err) {
    if (of == SESSIONS_OF_HOOKS && args->has_action) {
        if (idx == nullptr && !args->append) {
            sessions_options_array_clear(core, place, name);
        }
        struct sessions_actions actions;
        sessions_actions_init(&actions);
        struct sessions_action copy;
        sessions_action_clone(core->a, &copy, &args->action);
        sessions_actions_push(core->a, &actions, copy);
        enum status s = sessions_options_array_add_commands(core, place, name, idx, &actions, err);
        sessions_actions_drop(core->a, &actions);
        return s;
    }
    if (idx != nullptr) {
        return sessions_options_array_set(core, place, name, *idx, &value, args->append, err);
    }
    if (!args->append) {
        sessions_options_array_clear(core, place, name);
    }
    return sessions_options_array_assign(core, place, name, value, err);
}

static enum sessions_cmd_result option_cmd_set_open(struct sessions_core *core, struct sessions_item *item,
                                                    enum sessions_options_of of,
                                                    const struct sessions_option_set_args *args, struct buf *value) {
    str argument = args->name;
    str name;
    bool has_idx;
    uint32_t idx;
    enum sessions_cmd_result result;
    if (!option_cmd_match(core, item, argument, args->quiet, &name, &has_idx, &idx, &result)) {
        return result;
    }
    // The value: -F expanded, or a hook's typed action as its words.
    bool has_value = args->has_value;
    if (has_value && args->expand) {
        sessions_commands_expand_from_target(core, item, buf_str(&args->value), value);
    } else if (has_value) {
        buf_put(value, buf_str(&args->value));
    } else if (args->has_action) {
        sessions_commands_action_text(core->a, &args->action, value);
        has_value = true;
    }
    str v = buf_str(value);
    const uint32_t *idxp = has_idx ? &idx : nullptr;

    struct error err;
    if (item->low_trust) {
        bool gated = has_value && !args->unset;
        if (sessions_low_option(name, has_idx, gated ? &v : nullptr, &err) != status_ok) {
            sessions_item_error(item, error_text(&err));
            return SESSIONS_CMD_ERROR;
        }
    }

    // The scope and the options the option goes in.
    struct sessions_place place;
    uint8_t scope;
    if (option_cmd_scope_from_name(core, item, args->flags, name, args->target, &place, &scope, &err) != status_ok) {
        if (args->quiet) {
            return SESSIONS_CMD_NORMAL;
        }
        sessions_item_error(item, error_text(&err));
        return SESSIONS_CMD_ERROR;
    }
    const struct sessions_options *oo = sessions_options_at(core, place);
    const struct sessions_option_item *here = oo == nullptr ? nullptr : sessions_options_get_only(oo, name);
    bool held = here != nullptr;
    const struct sessions_option_item *parent = sessions_options_get_item(core, place, name, nullptr);
    bool parent_is_array = parent != nullptr && sessions_option_item_is_array(parent);
    const struct sessions_option_entry *parent_entry = parent == nullptr ? nullptr : parent->table;
    bool user = str_starts_with(name, STR("@"));

    // Array options and indexes must match up.
    if (has_idx && (user || !parent_is_array)) {
        sessions_item_errorf(item, "not an array: %.*s", (int)argument.len, argument.ptr);
        return SESSIONS_CMD_ERROR;
    }

    // With -o, the option must not be set already.
    if (!args->unset && args->only_if_unset && here != nullptr &&
        (!has_idx || sessions_options_array_get(here, idx) != nullptr)) {
        if (args->quiet) {
            return SESSIONS_CMD_NORMAL;
        }
        sessions_item_errorf(item, "already set: %.*s", (int)argument.len, argument.ptr);
        return SESSIONS_CMD_ERROR;
    }

    if (args->unset_in_panes && scope == SESSIONS_SCOPE_TAB && !option_cmd_unset_panes(core, item, name, idxp)) {
        return SESSIONS_CMD_ERROR;
    }

    if (args->unset || args->unset_in_panes) {
        if (!held) {
            return SESSIONS_CMD_NORMAL;
        }
        if (!option_cmd_remove(core, item, place, name, idxp)) {
            return SESSIONS_CMD_ERROR;
        }
    } else if (user) {
        if (!has_value) {
            sessions_item_error(item, STR("empty value"));
            return SESSIONS_CMD_ERROR;
        }
        sessions_options_set_string(core, place, name, args->append, v);
    } else if (!has_idx && !parent_is_array) {
        if (parent_entry == nullptr) {
            sessions_item_errorf(item, "invalid option: %.*s", (int)argument.len, argument.ptr);
            return SESSIONS_CMD_ERROR;
        }
        if (sessions_options_from_string(core, place, parent_entry, str_from(parent_entry->name),
                                         has_value ? &v : nullptr, args->append, &err) != status_ok) {
            sessions_item_error(item, error_text(&err));
            return SESSIONS_CMD_ERROR;
        }
    } else {
        if (!has_value) {
            sessions_item_error(item, STR("empty value"));
            return SESSIONS_CMD_ERROR;
        }
        if (parent_entry == nullptr) {
            sessions_item_errorf(item, "not an array: %.*s", (int)argument.len, argument.ptr);
            return SESSIONS_CMD_ERROR;
        }
        if (!held) {
            sessions_options_empty(core, place, parent_entry);
        }
        if (option_cmd_set_array(core, of, args, place, name, idxp, v, &err) != status_ok) {
            sessions_item_error(item, error_text(&err));
            return SESSIONS_CMD_ERROR;
        }
    }

    sessions_options_push_changes(core, name);
    return SESSIONS_CMD_NORMAL;
}

enum sessions_cmd_result sessions_commands_option_set(struct sessions_core *core, struct sessions_item *item,
                                                      enum sessions_options_of of,
                                                      const struct sessions_option_set_args *args) {
    // hook set -R: fire the hook straight away (notify_hook), for the item's target.
    if (of == SESSIONS_OF_HOOKS && args->run_now) {
        const struct sessions_found *t = &item->target;
        struct sessions_hook_facts *facts = sessions_hook_facts_new(core->a, args->name);
        facts->has_pane = t->has_pane;
        facts->pane = t->pane;
        facts->has_tab = t->has_tab;
        facts->tab = t->tab;
        facts->has_session = t->has_session;
        facts->session = t->session;
        sessions_queue_insert_hook(core, item, t->has_session ? &t->session : nullptr, t, facts);
        return SESSIONS_CMD_NORMAL;
    }
    // What changes is reported to tools once, as it ends up.
    struct buf value;
    buf_init(&value, core->a);
    sessions_options_change_begin(core);
    enum sessions_cmd_result result = option_cmd_set_open(core, item, of, args, &value);
    sessions_options_change_end(core);
    buf_drop(&value);
    return result;
}

// --- option show, hook show -----------------------------------------------------------------------

// Where the shown options go: printed for a person, or typed for a tool's answer.
struct option_cmd_shown {
    struct sessions_item *item;
    const struct sessions_option_show_args *args;
    struct lang_answer *typed;
};

static bool option_cmd_is_string(const struct sessions_option_item *o) {
    return o->table == nullptr || o->table->kind == SESSIONS_OPTION_STRING;
}

// cmd_show_options_print: an option, or one item of its array, or with no index every item.
static void option_cmd_print(struct option_cmd_shown *out, const struct sessions_option_item *o,
                             const uint32_t *idx, bool parent) {
    struct allocator *a = out->item->a;
    if (idx == nullptr && o->value.kind == SESSIONS_VALUE_ARRAY && sessions_option_item_is_array(o)) {
        size_t n = sessions_map_count(&o->value.array);
        if (n == 0) {
            if (!out->args->value_only && out->typed == nullptr) {
                struct buf line;
                buf_init(&line, a);
                buf_put(&line, buf_str(&o->name));
                if (parent) {
                    buf_put_byte(&line, '*');
                }
                sessions_item_print(out->item, buf_str(&line));
                buf_drop(&line);
            }
            return;
        }
        for (size_t i = 0; i < n; i++) {
            const struct sessions_option_array_item *it = sessions_map_at(&o->value.array, i);
            option_cmd_print(out, o, &it->idx, parent);
        }
        return;
    }
    struct buf name;
    buf_init(&name, a);
    buf_put(&name, buf_str(&o->name));
    if (idx != nullptr) {
        buf_format(&name, "[%" PRIu32 "]", *idx);
    }

    // A tool's answer is each option, typed (answer_add_option's typing).
    if (out->typed != nullptr) {
        enum sessions_option_type kind = o->table == nullptr ? SESSIONS_OPTION_STRING : o->table->kind;
        bool plain = o->value.kind == SESSIONS_VALUE_NUMBER && !sessions_option_item_is_array(o);
        if (plain && kind == SESSIONS_OPTION_NUMBER) {
            sessions_answer_add_option_number(a, out->typed, buf_str(&name), o->value.number, parent);
        } else if (plain && kind == SESSIONS_OPTION_FLAG) {
            sessions_answer_add_option_flag(a, out->typed, buf_str(&name), o->value.number != 0, parent);
        } else {
            struct buf text;
            buf_init(&text, a);
            sessions_options_to_string(&text, o, idx, true);
            sessions_answer_add_option_text(a, out->typed, buf_str(&name), buf_str(&text), parent);
            buf_drop(&text);
        }
        buf_drop(&name);
        return;
    }
    struct buf value;
    struct buf line;
    buf_init(&value, a);
    buf_init(&line, a);
    sessions_options_to_string(&value, o, idx, false);
    if (out->args->value_only) {
        buf_put(&line, buf_str(&value));
    } else {
        buf_put(&line, buf_str(&name));
        if (parent) {
            buf_put_byte(&line, '*');
        }
        buf_put_byte(&line, ' ');
        if (option_cmd_is_string(o)) {
            lang_words_join((const str[]){buf_str(&value)}, 1, &line);
        } else {
            buf_put(&line, buf_str(&value));
        }
    }
    sessions_item_print(out->item, buf_str(&line));
    buf_drop(&line);
    buf_drop(&value);
    buf_drop(&name);
}

// cmd_show_options_all: the user options held here, then the table's options of this scope (hooks
// only for hook show, and for option show only with -H), inherited ones with -A.
static void option_cmd_show_all(const struct sessions_core *core, struct option_cmd_shown *out,
                                enum sessions_options_of of, uint8_t scope, struct sessions_place place) {
    const struct sessions_options *oo = sessions_options_at(core, place);
    if (oo == nullptr) {
        return;
    }
    if (of != SESSIONS_OF_HOOKS) {
        for (size_t i = 0; i < sessions_options_count(oo); i++) {
            const struct sessions_option_item *o = sessions_options_item_at(oo, i);
            if (o->table == nullptr) {
                option_cmd_print(out, o, nullptr, false);
            }
        }
    }
    for (size_t i = 0; i < sessions_options_table_count(core); i++) {
        const struct sessions_option_entry *entry = sessions_options_table_at(core, i);
        if ((entry->scope & scope) == 0) {
            continue;
        }
        bool is_hook = (entry->flags & SESSIONS_OPTION_IS_HOOK) != 0;
        if ((of != SESSIONS_OF_HOOKS && !out->args->hooks && is_hook) || (of == SESSIONS_OF_HOOKS && !is_hook)) {
            continue;
        }
        str name = str_from(entry->name);
        const struct sessions_option_item *o = sessions_options_get_only(oo, name);
        bool parent = false;
        if (o == nullptr) {
            if (!out->args->inherited) {
                continue;
            }
            o = sessions_options_get_item(core, place, name, nullptr);
            if (o == nullptr) {
                continue;
            }
            parent = true;
        }
        option_cmd_print(out, o, nullptr, parent);
    }
}

static enum sessions_cmd_result option_cmd_show_into(const struct sessions_core *core, struct option_cmd_shown *out,
                                                     enum sessions_options_of of) {
    struct sessions_item *item = out->item;
    const struct sessions_option_show_args *args = out->args;
    struct error err;
    if (!args->has_name) {
        struct buf text;
        buf_init(&text, item->a);
        str t = {0};
        bool has = option_cmd_target_text(args->target, &text);
        if (has) {
            t = buf_str(&text);
        }
        struct sessions_place place;
        uint8_t scope;
        enum status s =
            sessions_options_scope_from_flags(args->flags, &item->target, has ? &t : nullptr, &place, &scope, &err);
        buf_drop(&text);
        if (s == status_ok) {
            option_cmd_show_all(core, out, of, scope, place);
            return SESSIONS_CMD_NORMAL;
        }
        if (args->quiet) {
            return SESSIONS_CMD_NORMAL;
        }
        sessions_item_error(item, error_text(&err));
        return SESSIONS_CMD_ERROR;
    }

    str argument = args->name;
    str name;
    bool has_idx;
    uint32_t idx;
    enum sessions_cmd_result result;
    if (!option_cmd_match(core, item, argument, args->quiet, &name, &has_idx, &idx, &result)) {
        return result;
    }
    struct sessions_place place;
    uint8_t scope;
    if (option_cmd_scope_from_name(core, item, args->flags, name, args->target, &place, &scope, &err) != status_ok) {
        if (args->quiet) {
            return SESSIONS_CMD_NORMAL;
        }
        sessions_item_error(item, error_text(&err));
        return SESSIONS_CMD_ERROR;
    }
    const struct sessions_options *oo = sessions_options_at(core, place);
    const struct sessions_option_item *o = oo == nullptr ? nullptr : sessions_options_get_only(oo, name);
    bool parent = false;
    if (args->inherited && o == nullptr) {
        o = sessions_options_get_item(core, place, name, nullptr);
        parent = true;
    }
    if (o != nullptr) {
        option_cmd_print(out, o, has_idx ? &idx : nullptr, parent);
    } else if (str_starts_with(name, STR("@"))) {
        if (args->quiet) {
            return SESSIONS_CMD_NORMAL;
        }
        sessions_item_errorf(item, "invalid option: %.*s", (int)argument.len, argument.ptr);
        return SESSIONS_CMD_ERROR;
    }
    return SESSIONS_CMD_NORMAL;
}

enum sessions_cmd_result sessions_commands_option_show(const struct sessions_core *core, struct sessions_item *item,
                                                       enum sessions_options_of of,
                                                       const struct sessions_option_show_args *args) {
    struct option_cmd_shown out = {.item = item, .args = args};
    if (sessions_item_answer_wanted(item)) {
        out.typed = sessions_answer_options(core->a);
    }
    enum sessions_cmd_result result = option_cmd_show_into(core, &out, of);
    if (out.typed != nullptr) {
        sessions_item_answer(item, out.typed);
    }
    return result;
}

// --- The entries ------------------------------------------------------------------------------------

static enum sessions_cmd_result option_cmd_set(struct sessions_core *core, struct sessions_item *item) {
    const struct lang_option_set *r = lang_request_get_option_set(item->request);
    if (r == nullptr) {
        return sessions_commands_wrong(item);
    }
    struct sessions_found found;
    if (!sessions_commands_find(core, item, r->target, SESSIONS_TARGET_PANE, SESSIONS_FIND_CANFAIL, &found)) {
        return SESSIONS_CMD_ERROR;
    }
    struct sessions_option_set_args args;
    sessions_option_set_args_init(core->a, &args);
    sessions_commands_option_read_set(r, &args);
    enum sessions_cmd_result result = sessions_commands_option_set(core, item, SESSIONS_OF_OPTIONS, &args);
    sessions_option_set_args_drop(core->a, &args);
    return result;
}

static enum sessions_cmd_result option_cmd_show(struct sessions_core *core, struct sessions_item *item) {
    const struct lang_option_show *r = lang_request_get_option_show(item->request);
    if (r == nullptr) {
        return sessions_commands_wrong(item);
    }
    struct sessions_found found;
    if (!sessions_commands_find(core, item, r->target, SESSIONS_TARGET_PANE, SESSIONS_FIND_CANFAIL, &found)) {
        return SESSIONS_CMD_ERROR;
    }
    struct sessions_option_show_args args;
    sessions_commands_option_read_show(r, &args);
    return sessions_commands_option_show(core, item, SESSIONS_OF_OPTIONS, &args);
}

static enum sessions_cmd_result hook_cmd_set(struct sessions_core *core, struct sessions_item *item) {
    const struct lang_hook_set *r = lang_request_get_hook_set(item->request);
    if (r == nullptr) {
        return sessions_commands_wrong(item);
    }
    struct sessions_found found;
    if (!sessions_commands_find(core, item, r->target, SESSIONS_TARGET_PANE, SESSIONS_FIND_CANFAIL, &found)) {
        return SESSIONS_CMD_ERROR;
    }
    struct sessions_option_set_args args;
    sessions_option_set_args_init(core->a, &args);
    struct error err;
    enum sessions_cmd_result result;
    if (sessions_commands_hook_read_set(core, r, &args, &err) != status_ok) {
        sessions_item_error(item, error_text(&err));
        result = SESSIONS_CMD_ERROR;
    } else {
        result = sessions_commands_option_set(core, item, SESSIONS_OF_HOOKS, &args);
    }
    sessions_option_set_args_drop(core->a, &args);
    return result;
}

static enum sessions_cmd_result hook_cmd_show(struct sessions_core *core, struct sessions_item *item) {
    const struct lang_hook_show *r = lang_request_get_hook_show(item->request);
    if (r == nullptr) {
        return sessions_commands_wrong(item);
    }
    struct sessions_found found;
    if (!sessions_commands_find(core, item, r->target, SESSIONS_TARGET_PANE, SESSIONS_FIND_CANFAIL, &found)) {
        return SESSIONS_CMD_ERROR;
    }
    struct sessions_option_show_args args;
    sessions_commands_hook_read_show(r, &args);
    return sessions_commands_option_show(core, item, SESSIONS_OF_HOOKS, &args);
}

const struct sessions_command_entry sessions_cmd_option_set = {
    .piece = "sessions",
    .noun = "option",
    .verb = "set",
    .old_name = "set-option",
    .alias = "set",
    .usage = "[-aFgopqsuUw] [-t target-pane] option [value]",
    .target = SESSIONS_TARGET_PANE,
    .flags = SESSIONS_COMMAND_AFTER_HOOK,
    .exec = option_cmd_set,
};

const struct sessions_command_entry sessions_cmd_option_show = {
    .piece = "sessions",
    .noun = "option",
    .verb = "show",
    .old_name = "show-options",
    .alias = "show",
    .usage = "[-AgHpqsvw] [-t target-pane] [option]",
    .target = SESSIONS_TARGET_PANE,
    .flags = SESSIONS_COMMAND_AFTER_HOOK,
    .exec = option_cmd_show,
};

const struct sessions_command_entry sessions_cmd_hook_set = {
    .piece = "sessions",
    .noun = "hook",
    .verb = "set",
    .old_name = "set-hook",
    .usage = "[-agpRuw] [-t target-pane] hook [command]",
    .target = SESSIONS_TARGET_PANE,
    .flags = SESSIONS_COMMAND_AFTER_HOOK,
    .exec = hook_cmd_set,
};

const struct sessions_command_entry sessions_cmd_hook_show = {
    .piece = "sessions",
    .noun = "hook",
    .verb = "show",
    .old_name = "show-hooks",
    .usage = "[-gpw] [-t target-pane] [hook]",
    .target = SESSIONS_TARGET_PANE,
    .flags = SESSIONS_COMMAND_AFTER_HOOK,
    .exec = hook_cmd_show,
};
