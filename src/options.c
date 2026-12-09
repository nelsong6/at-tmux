// Options: each object's own, by name; reading them through the places they inherit from; setting
// them from values and from the text a person gave; arrays; and the batching of change reports.
//
// From tmux's options.c:
// Copyright (c) 2008 Nicholas Marriott <nicholas.marriott@gmail.com>
// ISC licence: see COPYING.
#include "sessions/options.h"

#include "sessions/colour.h"
#include "sessions/command.h"
#include "sessions/core.h"
#include "sessions/events.h"
#include "sessions/fnmatch.h"
#include "sessions/format.h"
#include "sessions/grid.h"
#include "sessions/keys.h"
#include "sessions/objects.h"
#include "sessions/registry.h"
#include "sessions/server.h"

#include <inttypes.h>

// fatalx with the text formatted: the server can't go on.
[[noreturn, gnu::format(printf, 1, 2)]] static void opt_fatal(const char *format, ...) {
    struct buf b;
    buf_init(&b, alloc_heap());
    va_list args;
    va_start(args, format);
    buf_vformat(&b, format, args);
    va_end(args);
    sessions_log_fatalx(buf_str(&b));
}

static bool opt_is_user(str name) {
    return name.len > 0 && name.ptr[0] == '@';
}

static bool opt_has_byte(str s, char c) {
    for (size_t i = 0; i < s.len; i++) {
        if (s.ptr[i] == c) {
            return true;
        }
    }
    return false;
}

// --- Values ---------------------------------------------------------------------------------------

static struct sessions_option_value opt_value_string(struct allocator *a, str s) {
    struct sessions_option_value v = {.kind = SESSIONS_VALUE_STRING};
    buf_init(&v.string, a);
    buf_put(&v.string, s);
    return v;
}

static struct sessions_option_value opt_value_number(int64_t n) {
    return (struct sessions_option_value){.kind = SESSIONS_VALUE_NUMBER, .number = n};
}

// A commands value, the actions taken.
static struct sessions_option_value opt_value_commands(struct sessions_actions *taken) {
    struct sessions_option_value v = {.kind = SESSIONS_VALUE_COMMANDS, .commands = *taken};
    sessions_actions_init(taken);
    return v;
}

static struct sessions_option_value opt_value_array(struct allocator *a) {
    struct sessions_option_value v = {.kind = SESSIONS_VALUE_ARRAY};
    SESSIONS_MAP_INIT(&v.array, a, struct sessions_option_array_item, sessions_map_compare_u32);
    return v;
}

static void opt_value_drop(struct allocator *a, struct sessions_option_value *v) {
    switch (v->kind) {
    case SESSIONS_VALUE_STRING:
        buf_drop(&v->string);
        break;
    case SESSIONS_VALUE_NUMBER:
        break;
    case SESSIONS_VALUE_COMMANDS:
        sessions_actions_drop(a, &v->commands);
        break;
    case SESSIONS_VALUE_ARRAY:
        for (size_t i = 0; i < sessions_map_count(&v->array); i++) {
            struct sessions_option_array_item *item = sessions_map_at(&v->array, i);
            opt_value_drop(a, &item->value);
        }
        sessions_map_drop(&v->array);
        break;
    }
    *v = opt_value_number(0);
}

// Replaces a value with another, taken.
static void opt_value_replace(struct allocator *a, struct sessions_option_value *v,
                              struct sessions_option_value with) {
    opt_value_drop(a, v);
    *v = with;
}

// --- Items ----------------------------------------------------------------------------------------

static bool opt_item_is_string(const struct sessions_option_item *o) {
    return o->table == nullptr || o->table->kind == SESSIONS_OPTION_STRING;
}

static bool opt_item_is_number(const struct sessions_option_item *o) {
    if (o->table == nullptr) {
        return false;
    }
    switch (o->table->kind) {
    case SESSIONS_OPTION_NUMBER:
    case SESSIONS_OPTION_KEY:
    case SESSIONS_OPTION_COLOUR:
    case SESSIONS_OPTION_FLAG:
    case SESSIONS_OPTION_CHOICE:
        return true;
    case SESSIONS_OPTION_STRING:
    case SESSIONS_OPTION_COMMAND:
        return false;
    }
    return false;
}

static bool opt_item_is_command(const struct sessions_option_item *o) {
    return o->table != nullptr && o->table->kind == SESSIONS_OPTION_COMMAND;
}

bool sessions_option_item_is_array(const struct sessions_option_item *o) {
    return o->table != nullptr && sessions_option_entry_is_array(o->table);
}

static void opt_item_free(struct allocator *a, struct sessions_option_item *o) {
    buf_drop(&o->name);
    opt_value_drop(a, &o->value);
    ALLOC_DROP(a, o, 1);
}

// --- Places ---------------------------------------------------------------------------------------

bool sessions_place_eq(struct sessions_place a, struct sessions_place b) {
    if (a.kind != b.kind) {
        return false;
    }
    switch (a.kind) {
    case SESSIONS_PLACE_SERVER:
    case SESSIONS_PLACE_GLOBAL_SESSION:
    case SESSIONS_PLACE_GLOBAL_TAB:
        return true;
    case SESSIONS_PLACE_SESSION:
    case SESSIONS_PLACE_TAB:
    case SESSIONS_PLACE_PANE:
        return a.id == b.id;
    }
    return false;
}

uint8_t sessions_place_scope(struct sessions_place p) {
    switch (p.kind) {
    case SESSIONS_PLACE_SERVER:
        return SESSIONS_SCOPE_SERVER;
    case SESSIONS_PLACE_GLOBAL_SESSION:
    case SESSIONS_PLACE_SESSION:
        return SESSIONS_SCOPE_SESSION;
    case SESSIONS_PLACE_GLOBAL_TAB:
    case SESSIONS_PLACE_TAB:
        return SESSIONS_SCOPE_TAB;
    case SESSIONS_PLACE_PANE:
        return SESSIONS_SCOPE_PANE;
    }
    return SESSIONS_SCOPE_NONE;
}

bool sessions_place_is_global(struct sessions_place p) {
    switch (p.kind) {
    case SESSIONS_PLACE_SERVER:
    case SESSIONS_PLACE_GLOBAL_SESSION:
    case SESSIONS_PLACE_GLOBAL_TAB:
        return true;
    case SESSIONS_PLACE_SESSION:
    case SESSIONS_PLACE_TAB:
    case SESSIONS_PLACE_PANE:
        return false;
    }
    return false;
}

struct sessions_options *sessions_options_at_mut(struct sessions_core *core, struct sessions_place place) {
    switch (place.kind) {
    case SESSIONS_PLACE_SERVER:
        return core->global_options;
    case SESSIONS_PLACE_GLOBAL_SESSION:
        return core->global_session_options;
    case SESSIONS_PLACE_GLOBAL_TAB:
        return core->global_tab_options;
    case SESSIONS_PLACE_SESSION: {
        struct sessions_session *s = sessions_core_session(core, place.id);
        return s == nullptr ? nullptr : sessions_session_options(s);
    }
    case SESSIONS_PLACE_TAB: {
        struct sessions_tab *t = sessions_core_tab(core, place.id);
        return t == nullptr ? nullptr : sessions_tab_options(t);
    }
    case SESSIONS_PLACE_PANE: {
        struct sessions_pane *p = sessions_core_pane(core, place.id);
        return p == nullptr ? nullptr : sessions_pane_options(p);
    }
    }
    return nullptr;
}

const struct sessions_options *sessions_options_at(const struct sessions_core *core, struct sessions_place place) {
    // The objects' maps are read only; the cast is to share the one lookup.
    return sessions_options_at_mut((struct sessions_core *)core, place);
}

bool sessions_options_parent(const struct sessions_core *core, struct sessions_place place,
                             struct sessions_place *out) {
    switch (place.kind) {
    case SESSIONS_PLACE_PANE: {
        struct sessions_pane *p = sessions_core_pane(core, place.id);
        if (p == nullptr) {
            return false;
        }
        *out = (struct sessions_place){.kind = SESSIONS_PLACE_TAB, .id = sessions_pane_tab_id(p)};
        return true;
    }
    case SESSIONS_PLACE_TAB:
        *out = (struct sessions_place){.kind = SESSIONS_PLACE_GLOBAL_TAB};
        return true;
    case SESSIONS_PLACE_SESSION:
        *out = (struct sessions_place){.kind = SESSIONS_PLACE_GLOBAL_SESSION};
        return true;
    case SESSIONS_PLACE_SERVER:
    case SESSIONS_PLACE_GLOBAL_SESSION:
    case SESSIONS_PLACE_GLOBAL_TAB:
        return false;
    }
    return false;
}

// --- The table ------------------------------------------------------------------------------------

str sessions_options_map_name(str name) {
    for (size_t i = 0; i < sessions_options_other_name_count; i++) {
        if (str_eq(name, str_from(sessions_options_other_names[i].from))) {
            return str_from(sessions_options_other_names[i].to);
        }
    }
    return name;
}

size_t sessions_options_table_count(const struct sessions_core *core) {
    size_t n = sessions_options_builtin_count;
    if (core->registry != nullptr) {
        n += core->registry->options.len;
    }
    return n;
}

const struct sessions_option_entry *sessions_options_table_at(const struct sessions_core *core, size_t i) {
    if (i < sessions_options_builtin_count) {
        return &sessions_options_builtin[i];
    }
    return core->registry->options.items[i - sessions_options_builtin_count];
}

const struct sessions_option_entry *sessions_options_table_find(const struct sessions_core *core, str name) {
    size_t n = sessions_options_table_count(core);
    for (size_t i = 0; i < n; i++) {
        const struct sessions_option_entry *e = sessions_options_table_at(core, i);
        if (str_eq(str_from(e->name), name)) {
            return e;
        }
    }
    return nullptr;
}

// --- An object's options --------------------------------------------------------------------------

void sessions_options_init(struct sessions_options *oo, struct allocator *a) {
    *oo = (struct sessions_options){.a = a};
    SESSIONS_MAP_INIT(&oo->items, a, struct sessions_option_slot, sessions_map_compare_str);
}

void sessions_options_drop(struct sessions_options *oo) {
    for (size_t i = 0; i < sessions_map_count(&oo->items); i++) {
        struct sessions_option_slot *slot = sessions_map_at(&oo->items, i);
        opt_item_free(oo->a, slot->item);
    }
    sessions_map_drop(&oo->items);
    struct sessions_option_state *state = &oo->state;
    for (size_t i = 0; i < state->changes_len; i++) {
        buf_drop(&state->changes[i].name);
    }
    if (state->changes_cap != 0) {
        ALLOC_DROP(oo->a, state->changes, state->changes_cap);
    }
    sessions_options_baseline_drop(oo->a, state->upgrade_start);
    *state = (struct sessions_option_state){0};
}

size_t sessions_options_count(const struct sessions_options *oo) {
    return sessions_map_count(&oo->items);
}

const struct sessions_option_item *sessions_options_item_at(const struct sessions_options *oo, size_t i) {
    const struct sessions_option_slot *slot = sessions_map_at(&oo->items, i);
    return slot->item;
}

struct sessions_option_item *sessions_options_get_only_mut(struct sessions_options *oo, str name) {
    struct sessions_option_slot *slot = sessions_map_find(&oo->items, &name);
    if (slot == nullptr) {
        str other = sessions_options_map_name(name);
        slot = sessions_map_find(&oo->items, &other);
    }
    return slot == nullptr ? nullptr : slot->item;
}

const struct sessions_option_item *sessions_options_get_only(const struct sessions_options *oo, str name) {
    return sessions_options_get_only_mut((struct sessions_options *)oo, name);
}

// Removes an option these options hold (options_remove).
static void opt_remove(struct sessions_options *oo, str name) {
    struct sessions_option_item *o = sessions_options_get_only_mut(oo, name);
    if (o == nullptr) {
        return;
    }
    str key = buf_str(&o->name);
    (void)sessions_map_remove(&oo->items, &key, nullptr);
    opt_item_free(oo->a, o);
}

// Adds an option, replacing any of its name (options_add); the value is taken.
static struct sessions_option_item *opt_add(struct sessions_options *oo, str name,
                                            const struct sessions_option_entry *table,
                                            struct sessions_option_value value) {
    struct sessions_option_item *o = ALLOC(oo->a, struct sessions_option_item, 1);
    buf_init(&o->name, oo->a);
    buf_put(&o->name, name);
    o->table = table;
    o->value = value;
    str key = buf_str(&o->name);
    opt_remove(oo, key);
    bool added;
    struct sessions_option_slot *slot = sessions_map_put(&oo->items, &key, &added);
    slot->name = key;
    slot->item = o;
    return o;
}

// A new, empty option of the table's (options_empty), replacing any of that name.
static void opt_empty(struct sessions_options *oo, const struct sessions_option_entry *entry) {
    struct sessions_option_value value;
    if (sessions_option_entry_is_array(entry)) {
        value = opt_value_array(oo->a);
    } else if (entry->kind == SESSIONS_OPTION_STRING) {
        value = opt_value_string(oo->a, STR(""));
    } else if (entry->kind == SESSIONS_OPTION_COMMAND) {
        value = (struct sessions_option_value){.kind = SESSIONS_VALUE_COMMANDS};
        sessions_actions_init(&value.commands);
    } else {
        value = opt_value_number(0);
    }
    (void)opt_add(oo, str_from(entry->name), entry, value);
}

void sessions_options_empty(struct sessions_core *core, struct sessions_place place,
                            const struct sessions_option_entry *entry) {
    struct sessions_options *oo = sessions_options_at_mut(core, place);
    if (oo != nullptr) {
        opt_empty(oo, entry);
    }
}

// --- Reading --------------------------------------------------------------------------------------

const struct sessions_option_item *sessions_options_get_item(const struct sessions_core *core,
                                                             struct sessions_place place, str name,
                                                             struct sessions_place *found) {
    for (;;) {
        const struct sessions_options *oo = sessions_options_at(core, place);
        const struct sessions_option_item *o = oo == nullptr ? nullptr : sessions_options_get_only(oo, name);
        if (o != nullptr) {
            if (found != nullptr) {
                *found = place;
            }
            return o;
        }
        if (!sessions_options_parent(core, place, &place)) {
            return nullptr;
        }
    }
}

str sessions_options_get_string(const struct sessions_core *core, struct sessions_place place, str name) {
    const struct sessions_option_item *o = sessions_options_get_item(core, place, name, nullptr);
    if (o == nullptr) {
        opt_fatal("missing option %.*s", (int)name.len, name.ptr);
    }
    if (o->value.kind != SESSIONS_VALUE_STRING || !opt_item_is_string(o)) {
        opt_fatal("option %.*s is not a string", (int)name.len, name.ptr);
    }
    return buf_str(&o->value.string);
}

int64_t sessions_options_get_number(const struct sessions_core *core, struct sessions_place place, str name) {
    const struct sessions_option_item *o = sessions_options_get_item(core, place, name, nullptr);
    if (o == nullptr) {
        opt_fatal("missing option %.*s", (int)name.len, name.ptr);
    }
    if (o->value.kind != SESSIONS_VALUE_NUMBER || !opt_item_is_number(o)) {
        opt_fatal("option %.*s is not a number", (int)name.len, name.ptr);
    }
    return o->value.number;
}

const struct sessions_actions *sessions_options_get_commands(const struct sessions_core *core,
                                                             struct sessions_place place, str name) {
    const struct sessions_option_item *o = sessions_options_get_item(core, place, name, nullptr);
    if (o == nullptr) {
        opt_fatal("missing option %.*s", (int)name.len, name.ptr);
    }
    if (o->value.kind != SESSIONS_VALUE_COMMANDS || !opt_item_is_command(o)) {
        opt_fatal("option %.*s is not a command", (int)name.len, name.ptr);
    }
    return &o->value.commands;
}

// --- Change reports -------------------------------------------------------------------------------

// Tell the pieces an option was set or unset, whatever set it (options_tell_changed).
static void opt_tell_changed(struct sessions_core *core, struct sessions_place place, str name) {
    struct sessions_event e = {.kind = SESSIONS_EVENT_OPTION_CHANGED};
    e.option_changed.name = name;
    e.option_changed.place = place;
    sessions_core_raise(core, &e);
}

// An option changed: told now, or once the open set closes (options_changed).
static void opt_changed(struct sessions_core *core, struct sessions_place place, str name) {
    struct sessions_options *g = core->global_options;
    struct sessions_option_state *state = &g->state;
    if (state->changing == 0) {
        opt_tell_changed(core, place, name);
        return;
    }
    for (size_t i = 0; i < state->changes_len; i++) {
        if (sessions_place_eq(state->changes[i].place, place) && str_eq(buf_str(&state->changes[i].name), name)) {
            return;
        }
    }
    if (state->changes_len == state->changes_cap) {
        size_t cap = state->changes_cap == 0 ? 4 : state->changes_cap * 2;
        state->changes = state->changes_cap == 0 ? ALLOC(g->a, struct sessions_option_change, cap)
                                                 : ALLOC_RESIZE(g->a, state->changes, state->changes_cap, cap);
        state->changes_cap = cap;
    }
    struct sessions_option_change *c = &state->changes[state->changes_len];
    state->changes_len++;
    c->place = place;
    buf_init(&c->name, g->a);
    buf_put(&c->name, name);
}

void sessions_options_change_begin(struct sessions_core *core) {
    core->global_options->state.changing++;
}

void sessions_options_change_end(struct sessions_core *core) {
    struct sessions_options *g = core->global_options;
    struct sessions_option_state *state = &g->state;
    if (state->changing == 0) {
        return;
    }
    state->changing--;
    if (state->changing != 0) {
        return;
    }
    struct sessions_option_change *changes = state->changes;
    size_t len = state->changes_len;
    size_t cap = state->changes_cap;
    state->changes = nullptr;
    state->changes_len = 0;
    state->changes_cap = 0;
    for (size_t i = 0; i < len; i++) {
        opt_tell_changed(core, changes[i].place, buf_str(&changes[i].name));
    }
    for (size_t i = 0; i < len; i++) {
        buf_drop(&changes[i].name);
    }
    if (cap != 0) {
        ALLOC_DROP(g->a, changes, cap);
    }
}

// --- As text --------------------------------------------------------------------------------------

// A value as text (options_value_to_string), appended to out: a flag as on or off unless numeric.
static void opt_value_to_string(struct buf *out, const struct sessions_option_item *o,
                                const struct sessions_option_value *v, bool numeric) {
    if (opt_item_is_command(o)) {
        if (v->kind == SESSIONS_VALUE_COMMANDS) {
            sessions_options_commands_to_text(out, &v->commands);
        }
        return;
    }
    if (opt_item_is_number(o)) {
        int64_t n = v->kind == SESSIONS_VALUE_NUMBER ? v->number : 0;
        const struct sessions_option_entry *entry = o->table;
        switch (entry->kind) {
        case SESSIONS_OPTION_NUMBER:
            buf_format(out, "%" PRId64, n);
            return;
        case SESSIONS_OPTION_KEY:
            sessions_key_name(out, (platform_key_code)n);
            return;
        case SESSIONS_OPTION_COLOUR:
            sessions_colour_tostring(out, (int32_t)n);
            return;
        case SESSIONS_OPTION_FLAG:
            if (numeric) {
                buf_format(out, "%" PRId64, n);
            } else {
                buf_put(out, n != 0 ? STR("on") : STR("off"));
            }
            return;
        case SESSIONS_OPTION_CHOICE:
            if (n >= 0 && (uint64_t)n < entry->choice_count) {
                buf_put(out, str_from(entry->choices[n]));
            }
            return;
        case SESSIONS_OPTION_STRING:
        case SESSIONS_OPTION_COMMAND:
            opt_fatal("not a number option type");
        }
        return;
    }
    if (v->kind == SESSIONS_VALUE_STRING && opt_item_is_string(o)) {
        buf_put(out, buf_str(&v->string));
    }
}

void sessions_options_to_string(struct buf *out, const struct sessions_option_item *o, const uint32_t *idx,
                                bool numeric) {
    if (o->value.kind == SESSIONS_VALUE_ARRAY && sessions_option_item_is_array(o)) {
        const struct sessions_map *items = &o->value.array;
        if (idx == nullptr) {
            for (size_t i = 0; i < sessions_map_count(items); i++) {
                const struct sessions_option_array_item *item = sessions_map_at(items, i);
                if (i > 0) {
                    buf_put_byte(out, ' ');
                }
                opt_value_to_string(out, o, &item->value, numeric);
            }
            return;
        }
        const struct sessions_option_array_item *item = sessions_map_find(items, idx);
        if (item != nullptr) {
            opt_value_to_string(out, o, &item->value, numeric);
        }
        return;
    }
    opt_value_to_string(out, o, &o->value, numeric);
}

static str opt_or_empty(const char *s) {
    return s == nullptr ? STR("") : str_from(s);
}

void sessions_options_default_to_string(struct buf *out, const struct sessions_option_entry *entry) {
    switch (entry->kind) {
    case SESSIONS_OPTION_STRING:
    case SESSIONS_OPTION_COMMAND:
        buf_put(out, opt_or_empty(entry->default_str));
        return;
    case SESSIONS_OPTION_NUMBER:
        buf_format(out, "%" PRId64, entry->default_num);
        return;
    case SESSIONS_OPTION_KEY:
        sessions_key_name(out, (platform_key_code)entry->default_num);
        return;
    case SESSIONS_OPTION_COLOUR:
        sessions_colour_tostring(out, (int32_t)entry->default_num);
        return;
    case SESSIONS_OPTION_FLAG:
        buf_put(out, entry->default_num != 0 ? STR("on") : STR("off"));
        return;
    case SESSIONS_OPTION_CHOICE:
        if (entry->default_num < 0 || (uint64_t)entry->default_num >= entry->choice_count) {
            fault("%s: default choice %" PRId64 " out of range", entry->name, entry->default_num);
        }
        buf_put(out, str_from(entry->choices[entry->default_num]));
        return;
    }
}

// --- Defaults -------------------------------------------------------------------------------------

// The digits of an index (Rust's u32 parse): an optional +, then only digits, fitting.
static bool opt_parse_u32(str s, uint32_t *out) {
    size_t i = 0;
    if (s.len > 0 && s.ptr[0] == '+') {
        i = 1;
    }
    if (i == s.len) {
        return false;
    }
    uint64_t n = 0;
    for (; i < s.len; i++) {
        if (s.ptr[i] < '0' || s.ptr[i] > '9') {
            return false;
        }
        n = n * 10 + (uint64_t)(s.ptr[i] - '0');
        if (n > UINT32_MAX) {
            return false;
        }
    }
    *out = (uint32_t)n;
    return true;
}

// The world's defaults for an option (at_defaults_option, through the registry): its whole value,
// or one of its array's items as `name[i]`. A default that doesn't read is fatal, as at-defaults
// made it.
static void opt_apply_world_default(struct sessions_core *core, struct sessions_place place,
                                    const struct sessions_option_entry *entry) {
    const struct sessions_registry *r = core->registry;
    if (r == nullptr) {
        return;
    }
    str ename = str_from(entry->name);
    for (size_t i = 0; i < r->option_defaults.len; i++) {
        str name = str_from(r->option_defaults.items[i].name);
        str value = str_from(r->option_defaults.items[i].value);
        if (!str_starts_with(name, ename)) {
            continue;
        }
        str rest = str_slice(name, ename.len, name.len - ename.len);
        struct error err;
        enum status st;
        if (rest.len == 0) {
            st = sessions_options_from_string(core, place, entry, ename, &value, false, &err);
        } else {
            if (rest.ptr[0] != '[') {
                continue;
            }
            str idx = str_slice(rest, 1, rest.len - 1);
            while (idx.len > 0 && idx.ptr[idx.len - 1] == ']') {
                idx.len--;
            }
            uint32_t n;
            if (!opt_parse_u32(idx, &n)) {
                continue;
            }
            st = sessions_options_array_set(core, place, ename, n, &value, false, &err);
        }
        if (st != status_ok) {
            str cause = error_text(&err);
            opt_fatal("bad at default %s: %.*s", entry->name, (int)cause.len, cause.ptr);
        }
    }
}

void sessions_options_default(struct sessions_core *core, struct sessions_place place,
                              const struct sessions_option_entry *entry) {
    struct sessions_options *oo = sessions_options_at_mut(core, place);
    if (oo == nullptr) {
        return;
    }
    opt_empty(oo, entry);
    str name = str_from(entry->name);
    if (sessions_option_entry_is_array(entry)) {
        struct error err;
        if (entry->default_arr == nullptr) {
            (void)sessions_options_array_assign(core, place, name, opt_or_empty(entry->default_str), &err);
        } else {
            for (size_t i = 0; i < entry->default_arr_count; i++) {
                str item = str_from(entry->default_arr[i]);
                (void)sessions_options_array_set(core, place, name, (uint32_t)i, &item, false, &err);
            }
        }
    } else {
        struct sessions_option_value value;
        switch (entry->kind) {
        case SESSIONS_OPTION_STRING:
            value = opt_value_string(oo->a, opt_or_empty(entry->default_str));
            break;
        case SESSIONS_OPTION_COMMAND: {
            // A default that doesn't parse leaves no commands, as the C left a NULL list.
            struct sessions_actions commands;
            sessions_actions_init(&commands);
            struct error err;
            if (sessions_options_parse_commands(oo->a, opt_or_empty(entry->default_str), &commands, &err) !=
                status_ok) {
                sessions_actions_init(&commands);
            }
            value = opt_value_commands(&commands);
            break;
        }
        case SESSIONS_OPTION_NUMBER:
        case SESSIONS_OPTION_KEY:
        case SESSIONS_OPTION_COLOUR:
        case SESSIONS_OPTION_FLAG:
        case SESSIONS_OPTION_CHOICE:
            value = opt_value_number(entry->default_num);
            break;
        }
        struct sessions_option_item *o = sessions_options_get_only_mut(oo, name);
        if (o != nullptr) {
            opt_value_replace(oo->a, &o->value, value);
        } else {
            opt_value_drop(oo->a, &value);
        }
    }
    opt_apply_world_default(core, place, entry);
}

void sessions_options_fill_globals(struct sessions_core *core) {
    size_t n = sessions_options_table_count(core);
    for (size_t i = 0; i < n; i++) {
        const struct sessions_option_entry *entry = sessions_options_table_at(core, i);
        if ((entry->scope & SESSIONS_SCOPE_SERVER) != 0) {
            sessions_options_default(core, (struct sessions_place){.kind = SESSIONS_PLACE_SERVER}, entry);
        }
        if ((entry->scope & SESSIONS_SCOPE_SESSION) != 0) {
            sessions_options_default(core, (struct sessions_place){.kind = SESSIONS_PLACE_GLOBAL_SESSION}, entry);
        }
        if ((entry->scope & SESSIONS_SCOPE_TAB) != 0) {
            sessions_options_default(core, (struct sessions_place){.kind = SESSIONS_PLACE_GLOBAL_TAB}, entry);
        }
    }
    // The world's user options (at-defaults' `option set -g @name value`): no table entry names
    // them, so they go into the global session options as they are.
    const struct sessions_registry *r = core->registry;
    if (r == nullptr) {
        return;
    }
    for (size_t i = 0; i < r->option_defaults.len; i++) {
        str name = str_from(r->option_defaults.items[i].name);
        if (!opt_is_user(name) || opt_has_byte(name, '[')) {
            continue;
        }
        sessions_options_set_string(core, (struct sessions_place){.kind = SESSIONS_PLACE_GLOBAL_SESSION}, name,
                                    false, str_from(r->option_defaults.items[i].value));
    }
}

// --- Arrays ---------------------------------------------------------------------------------------

// The array an option at a place holds, its options and its table entry; nullptr if it isn't one.
static struct sessions_map *opt_array_of(struct sessions_core *core, struct sessions_place place, str name,
                                         struct sessions_options **oo_out,
                                         const struct sessions_option_entry **entry) {
    struct sessions_options *oo = sessions_options_at_mut(core, place);
    struct sessions_option_item *o = oo == nullptr ? nullptr : sessions_options_get_only_mut(oo, name);
    if (o == nullptr || o->table == nullptr || !sessions_option_entry_is_array(o->table) ||
        o->value.kind != SESSIONS_VALUE_ARRAY) {
        return nullptr;
    }
    *oo_out = oo;
    *entry = o->table;
    return &o->value.array;
}

void sessions_options_array_clear(struct sessions_core *core, struct sessions_place place, str name) {
    struct sessions_options *oo;
    const struct sessions_option_entry *entry;
    struct sessions_map *items = opt_array_of(core, place, name, &oo, &entry);
    if (items == nullptr) {
        return;
    }
    for (size_t i = 0; i < sessions_map_count(items); i++) {
        struct sessions_option_array_item *item = sessions_map_at(items, i);
        opt_value_drop(oo->a, &item->value);
    }
    sessions_map_clear(items);
    opt_changed(core, place, name);
}

const struct sessions_option_value *sessions_options_array_get(const struct sessions_option_item *o, uint32_t idx) {
    if (o->value.kind != SESSIONS_VALUE_ARRAY || !sessions_option_item_is_array(o)) {
        return nullptr;
    }
    const struct sessions_option_array_item *item = sessions_map_find(&o->value.array, &idx);
    return item == nullptr ? nullptr : &item->value;
}

// Puts a value (taken) at an index, replacing any there.
static void opt_array_put(struct allocator *a, struct sessions_map *items, uint32_t idx,
                          struct sessions_option_value value) {
    bool added;
    struct sessions_option_array_item *item = sessions_map_put(items, &idx, &added);
    if (!added) {
        opt_value_drop(a, &item->value);
    }
    item->idx = idx;
    item->value = value;
}

STATUS enum status sessions_options_array_set(struct sessions_core *core, struct sessions_place place, str name,
                                              uint32_t idx, const str *value, bool append, struct error *err) {
    struct sessions_options *oo;
    const struct sessions_option_entry *entry;
    struct sessions_map *items = opt_array_of(core, place, name, &oo, &entry);
    if (items == nullptr) {
        error_set(err, "not an array");
        return status_failed;
    }
    if (value == nullptr) {
        struct sessions_option_array_item old;
        if (sessions_map_remove(items, &idx, &old)) {
            opt_value_drop(oo->a, &old.value);
        }
        opt_changed(core, place, name);
        return status_ok;
    }
    struct sessions_option_value nv;
    switch (entry->kind) {
    case SESSIONS_OPTION_COMMAND: {
        struct sessions_actions commands;
        sessions_actions_init(&commands);
        if (sessions_options_parse_commands(oo->a, *value, &commands, err) != status_ok) {
            return status_failed;
        }
        nv = opt_value_commands(&commands);
        break;
    }
    case SESSIONS_OPTION_STRING: {
        const struct sessions_option_array_item *old = sessions_map_find(items, &idx);
        nv = opt_value_string(oo->a, STR(""));
        if (old != nullptr && old->value.kind == SESSIONS_VALUE_STRING && append) {
            buf_put(&nv.string, buf_str(&old->value.string));
        }
        buf_put(&nv.string, *value);
        break;
    }
    case SESSIONS_OPTION_COLOUR: {
        int32_t c = sessions_colour_fromstring(*value);
        if (c == -1) {
            error_set(err, "bad colour: %.*s", (int)value->len, value->ptr);
            return status_failed;
        }
        nv = opt_value_number(c);
        break;
    }
    case SESSIONS_OPTION_NUMBER:
    case SESSIONS_OPTION_KEY:
    case SESSIONS_OPTION_FLAG:
    case SESSIONS_OPTION_CHOICE:
        error_set(err, "wrong array type");
        return status_failed;
    }
    opt_array_put(oo->a, items, idx, nv);
    opt_changed(core, place, name);
    return status_ok;
}

// The first index an array doesn't use.
static uint32_t opt_first_free(const struct sessions_map *items) {
    uint32_t i = 0;
    for (size_t k = 0; k < sessions_map_count(items); k++) {
        const struct sessions_option_array_item *item = sessions_map_at(items, k);
        if (item->idx != i) {
            break;
        }
        if (i == UINT32_MAX) {
            break;
        }
        i++;
    }
    return i;
}

STATUS enum status sessions_options_array_add_commands(struct sessions_core *core, struct sessions_place place,
                                                       str name, const uint32_t *idx,
                                                       struct sessions_actions *commands, struct error *err) {
    struct sessions_options *oo;
    const struct sessions_option_entry *entry;
    struct sessions_map *items = opt_array_of(core, place, name, &oo, &entry);
    if (items == nullptr || entry->kind != SESSIONS_OPTION_COMMAND) {
        sessions_actions_drop(core->a, commands);
        error_set(err, "not a list of commands");
        return status_failed;
    }
    uint32_t i = idx != nullptr ? *idx : opt_first_free(items);
    opt_array_put(oo->a, items, i, opt_value_commands(commands));
    opt_changed(core, place, name);
    return status_ok;
}

STATUS enum status sessions_options_array_assign(struct sessions_core *core, struct sessions_place place, str name,
                                                 str s, struct error *err) {
    struct sessions_options *oo;
    const struct sessions_option_entry *entry;
    struct sessions_map *items = opt_array_of(core, place, name, &oo, &entry);
    if (items == nullptr) {
        error_set(err, "not an array");
        return status_failed;
    }
    str separator = entry->separator == nullptr ? STR(" ,") : str_from(entry->separator);
    if (separator.len == 0) {
        if (s.len == 0) {
            return status_ok;
        }
        uint32_t i = opt_first_free(items);
        return sessions_options_array_set(core, place, name, i, &s, false, err);
    }
    if (s.len == 0) {
        return status_ok;
    }
    size_t start = 0;
    for (size_t j = 0; j <= s.len; j++) {
        if (j < s.len && !opt_has_byte(separator, s.ptr[j])) {
            continue;
        }
        str part = str_slice(s, start, j - start);
        start = j + 1;
        if (part.len == 0) {
            continue;
        }
        items = opt_array_of(core, place, name, &oo, &entry);
        if (items == nullptr) {
            error_set(err, "not an array");
            return status_failed;
        }
        uint32_t i = opt_first_free(items);
        if (i == UINT32_MAX) {
            break;
        }
        if (sessions_options_array_set(core, place, name, i, &part, false, err) != status_ok) {
            return status_failed;
        }
    }
    return status_ok;
}

// --- Names ----------------------------------------------------------------------------------------

static bool opt_is_space(char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f';
}

// sscanf's %d: leading space, an optional sign, then digits up to the first non-digit.
static bool opt_scan_int(str s, int64_t *out) {
    size_t i = 0;
    while (i < s.len && opt_is_space(s.ptr[i])) {
        i++;
    }
    bool neg = false;
    if (i < s.len && (s.ptr[i] == '-' || s.ptr[i] == '+')) {
        neg = s.ptr[i] == '-';
        i++;
    }
    size_t start = i;
    int64_t n = 0;
    while (i < s.len && s.ptr[i] >= '0' && s.ptr[i] <= '9') {
        int64_t d = s.ptr[i] - '0';
        if (n > (INT64_MAX - d) / 10) {
            return false;
        }
        n = n * 10 + d;
        i++;
    }
    if (i == start) {
        return false;
    }
    *out = neg ? -n : n;
    return true;
}

bool sessions_options_parse(str s, str *name, bool *has_idx, uint32_t *idx) {
    if (s.len == 0) {
        return false;
    }
    size_t open = str_find(s, STR("["));
    if (open == s.len) {
        *name = s;
        *has_idx = false;
        return true;
    }
    str rest = str_slice(s, open + 1, s.len - open - 1);
    size_t close = str_find(rest, STR("]"));
    if (close == rest.len) {
        return false;
    }
    if (close + 1 != rest.len || close == 0 || rest.ptr[close - 1] < '0' || rest.ptr[close - 1] > '9') {
        return false;
    }
    int64_t n;
    if (!opt_scan_int(str_slice(rest, 0, close), &n) || n < 0) {
        return false;
    }
    *name = str_slice(s, 0, open);
    *has_idx = true;
    *idx = (uint32_t)n;
    return true;
}

const struct sessions_option_item *sessions_options_parse_get(const struct sessions_core *core,
                                                              struct sessions_place place, str s, bool only,
                                                              bool *has_idx, uint32_t *idx) {
    str name;
    if (!sessions_options_parse(s, &name, has_idx, idx)) {
        return nullptr;
    }
    if (only) {
        const struct sessions_options *oo = sessions_options_at(core, place);
        return oo == nullptr ? nullptr : sessions_options_get_only(oo, name);
    }
    return sessions_options_get_item(core, place, name, nullptr);
}

enum sessions_option_match sessions_options_match_name(const struct sessions_core *core, str s, str *name,
                                                       bool *has_idx, uint32_t *idx) {
    str parsed;
    if (!sessions_options_parse(s, &parsed, has_idx, idx)) {
        return SESSIONS_OPTION_MATCH_NONE;
    }
    if (opt_is_user(parsed)) {
        *name = parsed;
        return SESSIONS_OPTION_MATCH_FOUND;
    }
    str want = sessions_options_map_name(parsed);
    const struct sessions_option_entry *found = nullptr;
    size_t n = sessions_options_table_count(core);
    for (size_t i = 0; i < n; i++) {
        const struct sessions_option_entry *e = sessions_options_table_at(core, i);
        str ename = str_from(e->name);
        if (str_eq(ename, want)) {
            found = e;
            break;
        }
        if (str_starts_with(ename, want)) {
            if (found != nullptr) {
                return SESSIONS_OPTION_MATCH_AMBIGUOUS;
            }
            found = e;
        }
    }
    if (found == nullptr) {
        return SESSIONS_OPTION_MATCH_NONE;
    }
    *name = str_from(found->name);
    return SESSIONS_OPTION_MATCH_FOUND;
}

enum sessions_option_match sessions_options_match_get(const struct sessions_core *core,
                                                      struct sessions_place place, str s, bool only,
                                                      const struct sessions_option_item **out, bool *has_idx,
                                                      uint32_t *idx) {
    str name;
    enum sessions_option_match m = sessions_options_match_name(core, s, &name, has_idx, idx);
    if (m != SESSIONS_OPTION_MATCH_FOUND) {
        return m;
    }
    if (only) {
        const struct sessions_options *oo = sessions_options_at(core, place);
        *out = oo == nullptr ? nullptr : sessions_options_get_only(oo, name);
    } else {
        *out = sessions_options_get_item(core, place, name, nullptr);
    }
    return m;
}

// --- Setting --------------------------------------------------------------------------------------

// The table entry an option at a place gets when it is first set there: its parent's, which is the
// table's for every option but a user one (options_parent_table_entry).
static const struct sessions_option_entry *opt_parent_table_entry(const struct sessions_core *core,
                                                                  struct sessions_place place, str name) {
    struct sessions_place p;
    if (!sessions_options_parent(core, place, &p)) {
        opt_fatal("no parent options for %.*s", (int)name.len, name.ptr);
    }
    const struct sessions_option_item *o = sessions_options_get_item(core, p, name, nullptr);
    if (o == nullptr || o->table == nullptr) {
        opt_fatal("%.*s not in parent options", (int)name.len, name.ptr);
    }
    return o->table;
}

void sessions_options_set_string(struct sessions_core *core, struct sessions_place place, str name, bool append,
                                 str value) {
    const struct sessions_options *at = sessions_options_at(core, place);
    const struct sessions_option_item *existing = at == nullptr ? nullptr : sessions_options_get_only(at, name);
    struct buf nv;
    buf_init(&nv, core->a);
    if (existing != nullptr && append && opt_item_is_string(existing)) {
        str separator = STR("");
        if (!opt_is_user(name) && existing->table != nullptr && existing->table->separator != nullptr) {
            separator = str_from(existing->table->separator);
        }
        if (existing->value.kind == SESSIONS_VALUE_STRING) {
            buf_put(&nv, buf_str(&existing->value.string));
        }
        buf_put(&nv, separator);
    }
    buf_put(&nv, value);
    bool missing = existing == nullptr;
    if (missing && opt_is_user(name)) {
        struct sessions_options *oo = sessions_options_at_mut(core, place);
        if (oo != nullptr) {
            (void)opt_add(oo, name, nullptr, opt_value_string(oo->a, STR("")));
        }
    } else if (missing) {
        sessions_options_default(core, place, opt_parent_table_entry(core, place, name));
    }
    struct sessions_options *oo = sessions_options_at_mut(core, place);
    struct sessions_option_item *o = oo == nullptr ? nullptr : sessions_options_get_only_mut(oo, name);
    if (o == nullptr) {
        buf_drop(&nv);
        return;
    }
    if (!opt_item_is_string(o)) {
        opt_fatal("option %.*s is not a string", (int)name.len, name.ptr);
    }
    opt_value_drop(oo->a, &o->value);
    o->value = (struct sessions_option_value){.kind = SESSIONS_VALUE_STRING, .string = nv};
    opt_changed(core, place, name);
}

// The option a typed setter sets, made at its default if missing; nullptr if the place has none.
static struct sessions_option_item *opt_for_set(struct sessions_core *core, struct sessions_place place, str name,
                                                struct sessions_options **oo_out) {
    if (opt_is_user(name)) {
        opt_fatal("user option %.*s must be a string", (int)name.len, name.ptr);
    }
    const struct sessions_options *at = sessions_options_at(core, place);
    if (at == nullptr || sessions_options_get_only(at, name) == nullptr) {
        sessions_options_default(core, place, opt_parent_table_entry(core, place, name));
    }
    struct sessions_options *oo = sessions_options_at_mut(core, place);
    *oo_out = oo;
    return oo == nullptr ? nullptr : sessions_options_get_only_mut(oo, name);
}

void sessions_options_set_number(struct sessions_core *core, struct sessions_place place, str name, int64_t value) {
    struct sessions_options *oo;
    struct sessions_option_item *o = opt_for_set(core, place, name, &oo);
    if (o == nullptr) {
        return;
    }
    if (!opt_item_is_number(o)) {
        opt_fatal("option %.*s is not a number", (int)name.len, name.ptr);
    }
    opt_value_replace(oo->a, &o->value, opt_value_number(value));
    opt_changed(core, place, name);
}

void sessions_options_set_commands(struct sessions_core *core, struct sessions_place place, str name,
                                   struct sessions_actions *value) {
    struct sessions_options *oo;
    struct sessions_option_item *o = opt_for_set(core, place, name, &oo);
    if (o == nullptr) {
        sessions_actions_drop(core->a, value);
        return;
    }
    if (!opt_item_is_command(o)) {
        opt_fatal("option %.*s is not a command", (int)name.len, name.ptr);
    }
    opt_value_replace(oo->a, &o->value, opt_value_commands(value));
    opt_changed(core, place, name);
}

// --- Scopes ---------------------------------------------------------------------------------------

STATUS static enum status opt_no_such(struct error *err, const str *target, const char *what, const char *current) {
    if (target != nullptr) {
        error_set(err, "no such %s: %.*s", what, (int)target->len, target->ptr);
    } else {
        error_set(err, "%s", current);
    }
    return status_failed;
}

static void opt_place_scope(struct sessions_place *place, uint8_t *scope, enum sessions_place_kind kind, uint32_t id,
                            uint8_t s) {
    *place = (struct sessions_place){.kind = kind, .id = id};
    *scope = s;
}

STATUS static enum status opt_scope_session(struct sessions_scope_flags flags, const struct sessions_found *found,
                                            const str *target, struct sessions_place *place, uint8_t *scope,
                                            struct error *err) {
    if (flags.global) {
        opt_place_scope(place, scope, SESSIONS_PLACE_GLOBAL_SESSION, 0, SESSIONS_SCOPE_SESSION);
        return status_ok;
    }
    if (found->has_session) {
        opt_place_scope(place, scope, SESSIONS_PLACE_SESSION, found->session, SESSIONS_SCOPE_SESSION);
        return status_ok;
    }
    return opt_no_such(err, target, "session", "no current session");
}

STATUS static enum status opt_scope_tab(struct sessions_scope_flags flags, const struct sessions_found *found,
                                        const str *target, struct sessions_place *place, uint8_t *scope,
                                        struct error *err) {
    if (flags.global) {
        opt_place_scope(place, scope, SESSIONS_PLACE_GLOBAL_TAB, 0, SESSIONS_SCOPE_TAB);
        return status_ok;
    }
    if (found->has_tab_index && found->has_tab) {
        opt_place_scope(place, scope, SESSIONS_PLACE_TAB, found->tab, SESSIONS_SCOPE_TAB);
        return status_ok;
    }
    return opt_no_such(err, target, "window", "no current window");
}

STATUS static enum status opt_scope_pane(const struct sessions_found *found, const str *target,
                                         struct sessions_place *place, uint8_t *scope, struct error *err) {
    if (found->has_pane) {
        opt_place_scope(place, scope, SESSIONS_PLACE_PANE, found->pane, SESSIONS_SCOPE_PANE);
        return status_ok;
    }
    return opt_no_such(err, target, "pane", "no current pane");
}

STATUS enum status sessions_options_scope_from_name(const struct sessions_core *core, struct sessions_scope_flags flags,
                                                    str name, const struct sessions_found *found, const str *target,
                                                    struct sessions_place *place, uint8_t *scope, struct error *err) {
    if (opt_is_user(name)) {
        return sessions_options_scope_from_flags(flags, found, target, place, scope, err);
    }
    const struct sessions_option_entry *entry = sessions_options_table_find(core, name);
    if (entry == nullptr) {
        error_set(err, "unknown option: %.*s", (int)name.len, name.ptr);
        return status_failed;
    }
    switch (entry->scope) {
    case SESSIONS_SCOPE_SERVER:
        opt_place_scope(place, scope, SESSIONS_PLACE_SERVER, 0, SESSIONS_SCOPE_SERVER);
        return status_ok;
    case SESSIONS_SCOPE_SESSION:
        return opt_scope_session(flags, found, target, place, scope, err);
    case SESSIONS_SCOPE_TAB_PANE:
        if (flags.pane) {
            return opt_scope_pane(found, target, place, scope, err);
        }
        return opt_scope_tab(flags, found, target, place, scope, err);
    case SESSIONS_SCOPE_TAB:
        return opt_scope_tab(flags, found, target, place, scope, err);
    default:
        // OPTIONS_TABLE_NONE: no scope matched, and no cause. (The scope is a flag set, not an
        // enum.)
        error_set(err, "%s", "");
        return status_failed;
    }
}

STATUS enum status sessions_options_scope_from_flags(struct sessions_scope_flags flags,
                                                     const struct sessions_found *found, const str *target,
                                                     struct sessions_place *place, uint8_t *scope, struct error *err) {
    if (flags.server) {
        opt_place_scope(place, scope, SESSIONS_PLACE_SERVER, 0, SESSIONS_SCOPE_SERVER);
        return status_ok;
    }
    if (flags.pane) {
        return opt_scope_pane(found, target, place, scope, err);
    }
    if (flags.tab_command || flags.window) {
        return opt_scope_tab(flags, found, target, place, scope, err);
    }
    return opt_scope_session(flags, found, target, place, scope, err);
}

// --- From text ------------------------------------------------------------------------------------

// Is a value acceptable for this option (options_from_string_check): the table's pattern, a style
// that parses (unless it holds a format).
STATUS static enum status opt_from_string_check(const struct sessions_option_entry *entry, str value,
                                                struct error *err) {
    if (entry == nullptr) {
        return status_ok;
    }
    if (entry->pattern != nullptr && !sessions_fnmatch(str_from(entry->pattern), value, false)) {
        error_set(err, "value is invalid: %.*s", (int)value.len, value.ptr);
        return status_failed;
    }
    if ((entry->flags & SESSIONS_OPTION_IS_STYLE) != 0 && str_find(value, STR("#{")) == value.len &&
        !sessions_style_parses(value)) {
        error_set(err, "invalid style: %.*s", (int)value.len, value.ptr);
        return status_failed;
    }
    return status_ok;
}

static bool opt_eq_ignore_case(str a, const char *b) {
    str s = str_from(b);
    if (a.len != s.len) {
        return false;
    }
    for (size_t i = 0; i < a.len; i++) {
        char x = a.ptr[i];
        char y = s.ptr[i];
        if (x >= 'A' && x <= 'Z') {
            x = (char)(x - 'A' + 'a');
        }
        if (y >= 'A' && y <= 'Z') {
            y = (char)(y - 'A' + 'a');
        }
        if (x != y) {
            return false;
        }
    }
    return true;
}

// A flag from text (options_from_string_flag): none toggles it; 1, on, yes and 0, off, no (any
// case) set it.
STATUS static enum status opt_from_string_flag(struct sessions_core *core, struct sessions_place place, str name,
                                               const str *value, struct error *err) {
    bool flag;
    if (value == nullptr || value->len == 0) {
        flag = sessions_options_get_number(core, place, name) == 0;
    } else if (str_eq(*value, STR("1")) || opt_eq_ignore_case(*value, "on") || opt_eq_ignore_case(*value, "yes")) {
        flag = true;
    } else if (str_eq(*value, STR("0")) || opt_eq_ignore_case(*value, "off") || opt_eq_ignore_case(*value, "no")) {
        flag = false;
    } else {
        error_set(err, "bad value: %.*s", (int)value->len, value->ptr);
        return status_failed;
    }
    sessions_options_set_number(core, place, name, flag ? 1 : 0);
    return status_ok;
}

STATUS enum status sessions_options_find_choice(const struct sessions_option_entry *entry, str value, int64_t *out,
                                                struct error *err) {
    for (size_t i = entry->choice_count; i > 0; i--) {
        if (str_eq(str_from(entry->choices[i - 1]), value)) {
            *out = (int64_t)(i - 1);
            return status_ok;
        }
    }
    error_set(err, "unknown value: %.*s", (int)value.len, value.ptr);
    return status_failed;
}

// A choice from text (options_from_string_choice): none toggles the first two.
STATUS static enum status opt_from_string_choice(struct sessions_core *core, const struct sessions_option_entry *entry,
                                                 struct sessions_place place, str name, const str *value,
                                                 struct error *err) {
    int64_t choice;
    if (value == nullptr) {
        choice = sessions_options_get_number(core, place, name);
        if (choice < 2) {
            choice = choice == 0 ? 1 : 0;
        }
    } else if (sessions_options_find_choice(entry, *value, &choice, err) != status_ok) {
        return status_failed;
    }
    sessions_options_set_number(core, place, name, choice);
    return status_ok;
}

STATUS enum status sessions_options_from_string(struct sessions_core *core, struct sessions_place place,
                                                const struct sessions_option_entry *entry, str name, const str *value,
                                                bool append, struct error *err) {
    enum sessions_option_type kind;
    if (entry != nullptr) {
        if (value == nullptr && entry->kind != SESSIONS_OPTION_FLAG && entry->kind != SESSIONS_OPTION_CHOICE) {
            error_set(err, "empty value");
            return status_failed;
        }
        kind = entry->kind;
    } else {
        if (!opt_is_user(name)) {
            error_set(err, "bad option name");
            return status_failed;
        }
        kind = SESSIONS_OPTION_STRING;
    }
    str v = value == nullptr ? STR("") : *value;
    switch (kind) {
    case SESSIONS_OPTION_STRING: {
        struct buf old;
        buf_init(&old, core->a);
        buf_put(&old, sessions_options_get_string(core, place, name));
        sessions_options_set_string(core, place, name, append, v);
        str now = sessions_options_get_string(core, place, name);
        if (opt_from_string_check(entry, now, err) != status_ok) {
            sessions_options_set_string(core, place, name, false, buf_str(&old));
            buf_drop(&old);
            return status_failed;
        }
        buf_drop(&old);
        return status_ok;
    }
    case SESSIONS_OPTION_NUMBER: {
        int64_t n;
        struct error cause;
        if (sessions_strtonum(v, entry->minimum, entry->maximum, &n, &cause) != status_ok) {
            str why = error_text(&cause);
            error_set(err, "value is %.*s: %.*s", (int)why.len, why.ptr, (int)v.len, v.ptr);
            return status_failed;
        }
        sessions_options_set_number(core, place, name, n);
        return status_ok;
    }
    case SESSIONS_OPTION_KEY: {
        platform_key_code key;
        if (!sessions_key_from_name(v, &key)) {
            error_set(err, "bad key: %.*s", (int)v.len, v.ptr);
            return status_failed;
        }
        sessions_options_set_number(core, place, name, (int64_t)key);
        return status_ok;
    }
    case SESSIONS_OPTION_COLOUR: {
        int32_t c = sessions_colour_fromstring(v);
        if (c == -1) {
            error_set(err, "bad colour: %.*s", (int)v.len, v.ptr);
            return status_failed;
        }
        sessions_options_set_number(core, place, name, c);
        return status_ok;
    }
    case SESSIONS_OPTION_FLAG:
        return opt_from_string_flag(core, place, name, value, err);
    case SESSIONS_OPTION_CHOICE:
        return opt_from_string_choice(core, entry, place, name, value, err);
    case SESSIONS_OPTION_COMMAND: {
        struct sessions_actions commands;
        sessions_actions_init(&commands);
        if (sessions_options_parse_commands(core->a, v, &commands, err) != status_ok) {
            return status_failed;
        }
        sessions_options_set_commands(core, place, name, &commands);
        return status_ok;
    }
    }
    return status_ok;
}

enum status sessions_options_value_check(struct allocator *a, const struct sessions_option_entry *entry, str v,
                                        struct error *err) {
    switch (entry->kind) {
    case SESSIONS_OPTION_STRING:
        return opt_from_string_check(entry, v, err);
    case SESSIONS_OPTION_NUMBER: {
        int64_t n;
        struct error cause;
        if (sessions_strtonum(v, entry->minimum, entry->maximum, &n, &cause) != status_ok) {
            str why = error_text(&cause);
            error_set(err, "value is %.*s: %.*s", (int)why.len, why.ptr, (int)v.len, v.ptr);
            return status_failed;
        }
        return status_ok;
    }
    case SESSIONS_OPTION_KEY: {
        platform_key_code key;
        if (!sessions_key_from_name(v, &key)) {
            error_set(err, "bad key: %.*s", (int)v.len, v.ptr);
            return status_failed;
        }
        return status_ok;
    }
    case SESSIONS_OPTION_COLOUR:
        if (sessions_colour_fromstring(v) == -1) {
            error_set(err, "bad colour: %.*s", (int)v.len, v.ptr);
            return status_failed;
        }
        return status_ok;
    case SESSIONS_OPTION_FLAG:
        if (v.len == 0 || str_eq(v, STR("1")) || str_eq(v, STR("0")) || opt_eq_ignore_case(v, "on") ||
            opt_eq_ignore_case(v, "yes") || opt_eq_ignore_case(v, "off") || opt_eq_ignore_case(v, "no")) {
            return status_ok;
        }
        error_set(err, "bad value: %.*s", (int)v.len, v.ptr);
        return status_failed;
    case SESSIONS_OPTION_CHOICE: {
        int64_t choice;
        return v.len == 0 ? status_ok : sessions_options_find_choice(entry, v, &choice, err);
    }
    case SESSIONS_OPTION_COMMAND: {
        struct sessions_actions commands;
        sessions_actions_init(&commands);
        if (sessions_options_parse_commands(a, v, &commands, err) != status_ok) {
            return status_failed;
        }
        sessions_actions_drop(a, &commands);
        return status_ok;
    }
    }
    return status_ok;
}

bool sessions_options_is_format(const struct sessions_core *core, struct sessions_place place, str name) {
    str s = sessions_options_get_string(core, place, name);
    return str_find(s, STR("#{")) != s.len;
}

// Options that only the status line, pane borders and their status lines and the terminal title
// read, directly or through formats: user options and these. Panes read them only through
// tab-style and tab-active-style, and in a mode.
static const char *const opt_outside_panes[] = {
    "pane-active-border-style",
    "pane-border-format",
    "pane-border-style",
    "set-titles-string",
    "status-format",
    "status-justify",
    "status-left",
    "status-left-length",
    "status-left-style",
    "status-right",
    "status-right-length",
    "status-right-style",
    "status-single-tab",
    "status-style",
    "tab-status-activity-style",
    "tab-status-bell-style",
    "tab-status-current-format",
    "tab-status-current-style",
    "tab-status-format",
    "tab-status-last-style",
    "tab-status-separator",
    "tab-status-style",
};

bool sessions_options_outside_panes(str name) {
    if (opt_is_user(name)) {
        return true;
    }
    for (size_t i = 0; i < sizeof opt_outside_panes / sizeof opt_outside_panes[0]; i++) {
        if (str_eq(name, str_from(opt_outside_panes[i]))) {
            return true;
        }
    }
    return false;
}

void sessions_options_push_changes(struct sessions_core *core, str name) {
    sessions_options_seams_push_changes(core, name, sessions_options_outside_panes(name));
}

STATUS enum status sessions_options_remove_or_default(struct sessions_core *core, struct sessions_place place,
                                                      str name, const uint32_t *idx, struct error *err) {
    if (idx != nullptr) {
        return sessions_options_array_set(core, place, name, *idx, nullptr, false, err);
    }
    sessions_options_change_begin(core);
    const struct sessions_options *at = sessions_options_at(core, place);
    const struct sessions_option_item *o = at == nullptr ? nullptr : sessions_options_get_only(at, name);
    const struct sessions_option_entry *entry = o == nullptr ? nullptr : o->table;
    struct buf real;
    buf_init(&real, core->a);
    buf_put(&real, o == nullptr ? name : buf_str(&o->name));
    if (entry != nullptr && sessions_place_is_global(place)) {
        sessions_options_default(core, place, entry);
    } else {
        struct sessions_options *oo = sessions_options_at_mut(core, place);
        if (oo != nullptr) {
            opt_remove(oo, buf_str(&real));
        }
    }
    opt_changed(core, place, buf_str(&real));
    sessions_options_change_end(core);
    buf_drop(&real);
    return status_ok;
}

// --- Default texts --------------------------------------------------------------------------------

static void opt_default_text_push(struct allocator *a, struct sessions_option_default_texts *out,
                                  struct sessions_option_default_text t) {
    if (out->len == out->cap) {
        size_t cap = out->cap == 0 ? 64 : out->cap * 2;
        out->items = out->cap == 0 ? ALLOC(a, struct sessions_option_default_text, cap)
                                   : ALLOC_RESIZE(a, out->items, out->cap, cap);
        out->cap = cap;
    }
    out->items[out->len] = t;
    out->len++;
}

void sessions_options_default_texts(struct allocator *a, struct sessions_option_default_texts *out) {
    *out = (struct sessions_option_default_texts){0};
    for (size_t i = 0; i < sessions_options_builtin_count; i++) {
        const struct sessions_option_entry *entry = &sessions_options_builtin[i];
        if (entry->default_arr != nullptr) {
            for (size_t k = 0; k < entry->default_arr_count; k++) {
                struct sessions_option_default_text t = {.kind = 'o', .text = entry->default_arr[k]};
                buf_init(&t.name, a);
                buf_format(&t.name, "%s[%zu]", entry->name, k);
                opt_default_text_push(a, out, t);
            }
            continue;
        }
        if (entry->default_str == nullptr) {
            continue;
        }
        char kind;
        switch (entry->kind) {
        case SESSIONS_OPTION_STRING:
            kind = 'o';
            break;
        case SESSIONS_OPTION_COMMAND:
            kind = 'c';
            break;
        case SESSIONS_OPTION_NUMBER:
        case SESSIONS_OPTION_KEY:
        case SESSIONS_OPTION_COLOUR:
        case SESSIONS_OPTION_FLAG:
        case SESSIONS_OPTION_CHOICE:
            continue;
        }
        struct sessions_option_default_text t = {.kind = kind, .text = entry->default_str};
        buf_init(&t.name, a);
        buf_put(&t.name, str_from(entry->name));
        opt_default_text_push(a, out, t);
    }
}

void sessions_options_default_texts_drop(struct allocator *a, struct sessions_option_default_texts *t) {
    for (size_t i = 0; i < t->len; i++) {
        buf_drop(&t->items[i].name);
    }
    if (t->cap != 0) {
        ALLOC_DROP(a, t->items, t->cap);
    }
    *t = (struct sessions_option_default_texts){0};
}

// --- Styles and typed values ----------------------------------------------------------------------

bool sessions_options_string_to_style(const struct sessions_core *core, struct sessions_place place, str name,
                                      const struct sessions_format_tree *ft, struct sessions_style *out) {
    const struct sessions_option_item *o = sessions_options_get_item(core, place, name, nullptr);
    if (o == nullptr || o->value.kind != SESSIONS_VALUE_STRING || !opt_item_is_string(o)) {
        return false;
    }
    struct sessions_style style = sessions_style_from_cell(&sessions_grid_default_cell);
    str s = buf_str(&o->value.string);
    struct buf expanded;
    buf_init(&expanded, core->a);
    str text = s;
    if (ft != nullptr && str_find(s, STR("#{")) != s.len) {
        sessions_format_tree_expand(ft, s, &expanded);
        text = buf_str(&expanded);
    }
    struct error err;
    bool ok = sessions_style_parse(&style, &sessions_grid_default_cell, text, &err) == status_ok;
    buf_drop(&expanded);
    if (ok) {
        *out = style;
    }
    return ok;
}

bool sessions_options_typed(struct allocator *a, const struct sessions_core *core, struct sessions_place place,
                            str name, struct sessions_format_value *out) {
    const struct sessions_options *oo = sessions_options_at(core, place);
    const struct sessions_option_item *o = oo == nullptr ? nullptr : sessions_options_get_only(oo, name);
    if (o == nullptr) {
        return false;
    }
    int64_t n = o->value.kind == SESSIONS_VALUE_NUMBER ? o->value.number : 0;
    bool array = sessions_option_item_is_array(o);
    *out = (struct sessions_format_value){.has = true};
    buf_init(&out->text, a);
    if (o->table != nullptr && o->table->kind == SESSIONS_OPTION_NUMBER && !array) {
        out->kind = SESSIONS_FORMAT_NUMBER;
        out->number = n;
    } else if (o->table != nullptr && o->table->kind == SESSIONS_OPTION_FLAG && !array) {
        out->kind = SESSIONS_FORMAT_FLAG;
        out->flag = n != 0;
    } else {
        out->kind = SESSIONS_FORMAT_TEXT;
        sessions_options_to_string(&out->text, o, nullptr, false);
    }
    return true;
}
