// Key tables: root, copy-mode, global, ... Each binding's action is a typed request or a compiled
// handler, with its note; the world's own bindings come from the registry, bound at start and kept
// as each table's defaults.
//
// From tmux's key-bindings.c:
// Copyright (c) 2007 Nicholas Marriott <nicholas.marriott@gmail.com>
// ISC licence: see COPYING.
#include "sessions/key_bindings.h"

#include <string.h>

#include "sessions/command.h"
#include "sessions/core.h"
#include "sessions/events.h"
#include "sessions/log.h"
#include "sessions/options.h"
#include "sessions/registry.h"
#include "sessions/server.h"
#include "sessions/ui.h"

#include "platform/desktop.h"
#include "platform/reactor.h"

// --- Actions --------------------------------------------------------------------------------------

struct sessions_action sessions_action_request(struct lang_request *request) {
    return (struct sessions_action){.kind = SESSIONS_ACTION_REQUEST, .request = request};
}

enum status sessions_action_function(struct allocator *a, struct lang_request *request, struct sessions_action *out,
                                     struct error *err) {
    const struct lang_batch *batch = request == nullptr ? nullptr : lang_request_get_batch(request);
    if (batch != nullptr) {
        struct sessions_action sequence = sessions_action_sequence();
        for (size_t i = 0; i < batch->requests.len; i++) {
            if (batch->requests.items[i].request_case == lang_request_request_none) {
                continue;
            }
            struct sessions_action one;
            if (sessions_action_function(a, sessions_request_clone(a, &batch->requests.items[i]), &one, err) !=
                status_ok) {
                sessions_action_drop(a, &sequence);
                lang_free(a, &lang_request_desc, request);
                return status_failed;
            }
            sessions_actions_push(a, &sequence.sequence, one);
        }
        lang_free(a, &lang_request_desc, request);
        *out = sequence;
        return status_ok;
    }
    const char *name = request == nullptr ? nullptr : lang_command_name(request);
    size_t function = 0;
    if (name == nullptr || !sessions_function_named(str_from(name), &function)) {
        error_set(err, "%s names no function", name == nullptr ? "it" : name);
        lang_free(a, &lang_request_desc, request);
        return status_failed;
    }
    *out = (struct sessions_action){.kind = SESSIONS_ACTION_FUNCTION, .function = function, .request = request};
    return status_ok;
}

struct sessions_action sessions_action_handler(const char *name) {
    return (struct sessions_action){.kind = SESSIONS_ACTION_HANDLER, .handler = name};
}

struct sessions_action sessions_action_sequence(void) {
    struct sessions_action a = {.kind = SESSIONS_ACTION_SEQUENCE};
    sessions_actions_init(&a.sequence);
    return a;
}

struct sessions_action sessions_action_call(struct allocator *a, const char *name, sessions_call_fn *fn,
                                            const void *data, size_t size) {
    struct sessions_action act = {.kind = SESSIONS_ACTION_CALL, .call = fn, .call_name = name, .call_size = size};
    if (size != 0) {
        act.call_data = ALLOC(a, uint8_t, size);
        memcpy(act.call_data, data, size);
    }
    return act;
}

struct lang_request *sessions_request_clone(struct allocator *a, const struct lang_request *from) {
    struct buf bytes;
    buf_init(&bytes, a);
    lang_encode(&lang_request_desc, from, &bytes);
    struct lang_request *to = lang_new(a, &lang_request_desc);
    struct error err;
    if (lang_decode(a, &lang_request_desc, buf_str(&bytes), to, &err) != status_ok) {
        str why = error_text(&err);
        fault("a request doesn't read back: %.*s", (int)why.len, why.ptr);
    }
    buf_drop(&bytes);
    return to;
}

void sessions_action_clone(struct allocator *a, struct sessions_action *to, const struct sessions_action *from) {
    switch (from->kind) {
    case SESSIONS_ACTION_REQUEST:
        *to = sessions_action_request(sessions_request_clone(a, from->request));
        return;
    case SESSIONS_ACTION_FUNCTION:
        *to = (struct sessions_action){.kind = SESSIONS_ACTION_FUNCTION,
                                       .function = from->function,
                                       .request = sessions_request_clone(a, from->request)};
        return;
    case SESSIONS_ACTION_HANDLER:
        *to = sessions_action_handler(from->handler);
        return;
    case SESSIONS_ACTION_SEQUENCE:
        *to = sessions_action_sequence();
        sessions_actions_clone(a, &to->sequence, &from->sequence);
        return;
    case SESSIONS_ACTION_CALL:
        *to = sessions_action_call(a, from->call_name, from->call, from->call_data, from->call_size);
        return;
    }
}

void sessions_action_drop(struct allocator *a, struct sessions_action *action) {
    switch (action->kind) {
    case SESSIONS_ACTION_REQUEST:
    case SESSIONS_ACTION_FUNCTION:
        lang_free(a, &lang_request_desc, action->request);
        break;
    case SESSIONS_ACTION_HANDLER:
        break;
    case SESSIONS_ACTION_SEQUENCE:
        sessions_actions_drop(a, &action->sequence);
        break;
    case SESSIONS_ACTION_CALL:
        if (action->call_size != 0) {
            ALLOC_DROP(a, (uint8_t *)action->call_data, action->call_size);
        }
        break;
    }
    *action = sessions_action_handler("");
}

void sessions_actions_init(struct sessions_actions *l) {
    *l = (struct sessions_actions){0};
}

void sessions_actions_push(struct allocator *a, struct sessions_actions *l, struct sessions_action action) {
    if (l->len == l->cap) {
        size_t cap = l->cap == 0 ? 4 : l->cap * 2;
        l->items = l->cap == 0 ? ALLOC(a, struct sessions_action, cap) : ALLOC_RESIZE(a, l->items, l->cap, cap);
        l->cap = cap;
    }
    l->items[l->len] = action;
    l->len++;
}

void sessions_actions_clone(struct allocator *a, struct sessions_actions *to, const struct sessions_actions *from) {
    for (size_t i = 0; i < from->len; i++) {
        struct sessions_action copy;
        sessions_action_clone(a, &copy, &from->items[i]);
        sessions_actions_push(a, to, copy);
    }
}

void sessions_actions_drop(struct allocator *a, struct sessions_actions *l) {
    for (size_t i = 0; i < l->len; i++) {
        sessions_action_drop(a, &l->items[i]);
    }
    if (l->cap != 0) {
        ALLOC_DROP(a, l->items, l->cap);
    }
    sessions_actions_init(l);
}

// --- Bindings and tables --------------------------------------------------------------------------

// A key as a table holds it: no flags (KEYC_MASK_FLAGS off).
static platform_key_code kb_bare(platform_key_code key) {
    return key & ~PLATFORM_KEYC_MASK_FLAGS;
}

static void kb_binding_drop(struct allocator *a, struct sessions_binding *b) {
    sessions_action_drop(a, &b->action);
    buf_drop(&b->note);
}

// A copy of a binding into an entry (the entry's old contents already dropped), from a.
static void kb_binding_copy(struct allocator *a, struct sessions_binding *to, const struct sessions_binding *from) {
    to->key = from->key;
    sessions_action_clone(a, &to->action, &from->action);
    to->has_note = from->has_note;
    buf_init(&to->note, a);
    buf_put(&to->note, buf_str(&from->note));
    to->repeat = from->repeat;
}

static void kb_bindings_clear(struct allocator *a, struct vt_map *m) {
    for (size_t i = 0; i < vt_map_count(m); i++) {
        kb_binding_drop(a, vt_map_at(m, i));
    }
    vt_map_clear(m);
}

static void kb_table_free(struct allocator *a, struct sessions_key_table *t) {
    kb_bindings_clear(a, &t->bindings);
    kb_bindings_clear(a, &t->defaults);
    vt_map_drop(&t->bindings);
    vt_map_drop(&t->defaults);
    buf_drop(&t->name);
    ALLOC_DROP(a, t, 1);
}

void sessions_key_tables_init(struct sessions_key_tables *kt, struct allocator *a) {
    kt->a = a;
    VT_MAP_INIT(&kt->tables, a, struct sessions_key_table_entry, vt_map_compare_str);
}

void sessions_key_tables_drop(struct sessions_key_tables *kt) {
    for (size_t i = 0; i < vt_map_count(&kt->tables); i++) {
        struct sessions_key_table_entry *e = vt_map_at(&kt->tables, i);
        kb_table_free(kt->a, e->table);
    }
    vt_map_drop(&kt->tables);
}

static struct sessions_key_table *kb_find(const struct sessions_core *core, str name) {
    const struct sessions_key_table_entry *e = vt_map_find(&core->bindings->tables, &name);
    return e == nullptr ? nullptr : e->table;
}

struct sessions_key_table *sessions_key_bindings_table(struct sessions_core *core, str name, bool create) {
    struct sessions_key_table *t = kb_find(core, name);
    if (t != nullptr || !create) {
        return t;
    }
    struct allocator *a = core->bindings->a;
    t = ALLOC(a, struct sessions_key_table, 1);
    buf_init(&t->name, a);
    buf_put(&t->name, name);
    VT_MAP_INIT(&t->bindings, a, struct sessions_binding, vt_map_compare_u64);
    VT_MAP_INIT(&t->defaults, a, struct sessions_binding, vt_map_compare_u64);
    str key = buf_str(&t->name);
    bool added;
    struct sessions_key_table_entry *e = vt_map_put(&core->bindings->tables, &key, &added);
    e->name = key;
    e->table = t;
    return t;
}

const struct sessions_binding *sessions_key_bindings_get(const struct sessions_core *core, str table,
                                                         platform_key_code key) {
    const struct sessions_key_table *t = kb_find(core, table);
    platform_key_code bare = kb_bare(key);
    return t == nullptr ? nullptr : vt_map_find(&t->bindings, &bare);
}

const struct sessions_binding *sessions_key_bindings_get_default(const struct sessions_core *core, str table,
                                                                 platform_key_code key) {
    const struct sessions_key_table *t = kb_find(core, table);
    platform_key_code bare = kb_bare(key);
    return t == nullptr ? nullptr : vt_map_find(&t->defaults, &bare);
}

// The Win key's two taps. Alt+Tab from anywhere has its function as well, but stays Windows' until
// the menu it opens has been tried (kb alt-tab-summons-at-terminal); in front, ix's window takes it
// itself.
static bool kb_desktop_takes(platform_key_code key) {
    return (key & ~(platform_key_code)PLATFORM_KEYC_CTRL) == PLATFORM_KEYC_WIN;
}

void sessions_key_bindings_desktop(struct sessions_core *core) {
    const struct sessions_registry *r = core->registry;
    struct platform_queue *q = platform_reactor_sender(core->reactor);
    platform_desktop_set_loop(q);
    platform_queue_unref(q);
    for (size_t i = 0; i < r->desktop_keys.len; i++) {
        if (kb_desktop_takes(r->desktop_keys.items[i].key)) {
            platform_desktop_global_key_add(r->desktop_keys.items[i].key);
        }
    }
}

void sessions_key_bindings_add(struct sessions_core *core, str table, platform_key_code key, const str *note,
                               bool repeat, struct sessions_action *action) {
    struct allocator *a = core->bindings->a;
    key = kb_bare(key);
    struct sessions_key_table *t = sessions_key_bindings_table(core, table, true);
    if (action == nullptr) {
        struct sessions_binding *b = vt_map_find(&t->bindings, &key);
        if (b != nullptr) {
            if (note != nullptr) {
                buf_clear(&b->note);
                buf_put(&b->note, *note);
                b->has_note = true;
            }
            if (repeat) {
                b->repeat = true;
            }
        }
        return;
    }
    bool added;
    struct sessions_binding *b = vt_map_put(&t->bindings, &key, &added);
    if (!added) {
        kb_binding_drop(a, b);
    }
    b->key = key;
    b->action = *action;
    *action = sessions_action_handler("");
    b->has_note = note != nullptr;
    buf_init(&b->note, a);
    if (note != nullptr) {
        buf_put(&b->note, *note);
    }
    b->repeat = repeat;
}

void sessions_key_bindings_remove(struct sessions_core *core, str table, platform_key_code key) {
    struct allocator *a = core->bindings->a;
    key = kb_bare(key);
    struct sessions_key_table *t = kb_find(core, table);
    if (t == nullptr) {
        return;
    }
    struct sessions_binding old;
    if (!vt_map_remove(&t->bindings, &key, &old)) {
        return;
    }
    kb_binding_drop(a, &old);
    bool empty = vt_map_count(&t->bindings) == 0 && vt_map_count(&t->defaults) == 0;
    if (empty) {
        sessions_key_bindings_remove_table(core, table);
    }
}

void sessions_key_bindings_reset(struct sessions_core *core, str table, platform_key_code key) {
    struct allocator *a = core->bindings->a;
    key = kb_bare(key);
    struct sessions_key_table *t = kb_find(core, table);
    if (t == nullptr) {
        return;
    }
    struct sessions_binding *b = vt_map_find(&t->bindings, &key);
    if (b == nullptr) {
        return;
    }
    const struct sessions_binding *d = vt_map_find(&t->defaults, &key);
    if (d == nullptr) {
        sessions_key_bindings_remove(core, table, key);
        return;
    }
    kb_binding_drop(a, b);
    kb_binding_copy(a, b, d);
}

void sessions_key_bindings_remove_table(struct sessions_core *core, str table) {
    struct allocator *a = core->bindings->a;
    // The name may be the table's own, which goes with it.
    struct buf name;
    buf_init(&name, a);
    buf_put(&name, table);
    str n = buf_str(&name);
    struct sessions_key_table_entry e;
    if (!vt_map_remove(&core->bindings->tables, &n, &e)) {
        buf_drop(&name);
        return;
    }
    kb_table_free(a, e.table);
    size_t count = vt_map_count(&core->clients);
    uint32_t *in_it = count == 0 ? nullptr : ALLOC(a, uint32_t, count);
    size_t len = 0;
    for (size_t i = 0; i < count; i++) {
        const struct sessions_core_client_entry *c = vt_map_at(&core->clients, i);
        if (str_eq(sessions_client_key_table(c->client), n)) {
            in_it[len] = c->id;
            len++;
        }
    }
    for (size_t i = 0; i < len; i++) {
        sessions_client_set_key_table(core, in_it[i], nullptr);
    }
    if (in_it != nullptr) {
        ALLOC_DROP(a, in_it, count);
    }
    buf_drop(&name);
}

void sessions_key_bindings_reset_table(struct sessions_core *core, str table) {
    struct allocator *a = core->bindings->a;
    struct sessions_key_table *t = kb_find(core, table);
    if (t == nullptr) {
        return;
    }
    if (vt_map_count(&t->defaults) == 0) {
        sessions_key_bindings_remove_table(core, table);
        return;
    }
    struct buf name;
    buf_init(&name, a);
    buf_put(&name, table);
    size_t count = vt_map_count(&t->bindings);
    platform_key_code *keys = count == 0 ? nullptr : ALLOC(a, platform_key_code, count);
    for (size_t i = 0; i < count; i++) {
        const struct sessions_binding *b = vt_map_at(&t->bindings, i);
        keys[i] = b->key;
    }
    for (size_t i = 0; i < count; i++) {
        sessions_key_bindings_reset(core, buf_str(&name), keys[i]);
    }
    if (keys != nullptr) {
        ALLOC_DROP(a, keys, count);
    }
    buf_drop(&name);
}

void sessions_key_bindings_init(struct sessions_core *core, bool handed_over) {
    struct allocator *a = core->bindings->a;
    const struct sessions_registry *r = core->registry;
    // Every built-in's key reads, or none is bound: one that doesn't is a fault naming it.
    platform_key_code *keys = r->default_bindings.len == 0 ? nullptr : ALLOC(a, platform_key_code, r->default_bindings.len);
    for (size_t i = 0; i < r->default_bindings.len; i++) {
        const struct sessions_default_binding *d = &r->default_bindings.items[i];
        if (!sessions_key_from_name(str_from(d->key), &keys[i])) {
            fault("bad default key: %s in %s", d->key, d->table);
        }
    }
    size_t count = r->default_bindings.len;
    for (size_t i = 0; i < count; i++) {
        const struct sessions_default_binding *d = &core->registry->default_bindings.items[i];
        struct sessions_action action;
        sessions_action_clone(a, &action, &d->action);
        str note = d->note == nullptr ? STR("") : str_from(d->note);
        sessions_key_bindings_add(core, str_from(d->table), keys[i], d->note == nullptr ? nullptr : &note, d->repeat,
                                  &action);
    }
    if (keys != nullptr) {
        ALLOC_DROP(a, keys, count);
    }
    sessions_core_raise(core, &(struct sessions_event){.kind = SESSIONS_EVENT_DEFAULTS});
    struct vt_map *tables = &core->bindings->tables;
    for (size_t i = 0; i < vt_map_count(tables); i++) {
        struct sessions_key_table *t = ((struct sessions_key_table_entry *)vt_map_at(tables, i))->table;
        kb_bindings_clear(a, &t->defaults);
        for (size_t k = 0; k < vt_map_count(&t->bindings); k++) {
            const struct sessions_binding *b = vt_map_at(&t->bindings, k);
            bool added;
            struct sessions_binding *d = vt_map_put(&t->defaults, &b->key, &added);
            kb_binding_copy(a, d, b);
        }
    }
    // A build a move starts raises it once it has read the old build's state, so the starts see
    // the options saying what already ran.
    if (!handed_over) {
        sessions_core_raise(core, &(struct sessions_event){.kind = SESSIONS_EVENT_DEFAULTS_LATE});
    }
}

// --- Running a binding ----------------------------------------------------------------------------

bool sessions_key_bindings_all_read_only(const struct sessions_core *core, const struct sessions_action *action) {
    switch (action->kind) {
    case SESSIONS_ACTION_REQUEST: {
        const char *name = lang_command_name(action->request);
        str s = name == nullptr ? STR("") : str_from(name);
        size_t space = str_find(s, STR(" "));
        str noun = str_slice(s, 0, space);
        str verb = space == s.len ? STR("") : str_slice(s, space + 1, s.len - space - 1);
        const struct sessions_command_entry *e = sessions_registry_find(core->registry, noun, verb);
        return e != nullptr && (e->flags & SESSIONS_COMMAND_READ_ONLY) != 0;
    }
    case SESSIONS_ACTION_FUNCTION: {
        const struct sessions_command_entry *e = sessions_registry_function(core->registry, action->function);
        return e != nullptr && (e->flags & SESSIONS_COMMAND_READ_ONLY) != 0;
    }
    case SESSIONS_ACTION_HANDLER:
        return true;
    case SESSIONS_ACTION_SEQUENCE:
        for (size_t i = 0; i < action->sequence.len; i++) {
            if (!sessions_key_bindings_all_read_only(core, &action->sequence.items[i])) {
                return false;
            }
        }
        return true;
    case SESSIONS_ACTION_CALL:
        return false;
    }
    return false;
}

// The action is a function, which a read-only client doesn't press.
static bool kb_calls(const struct sessions_core *core, const struct sessions_action *action) {
    if (action->kind == SESSIONS_ACTION_CALL) {
        return true;
    }
    if (action->kind != SESSIONS_ACTION_HANDLER) {
        return false;
    }
    const struct sessions_handler *h = sessions_registry_find_handler(core->registry, str_from(action->handler));
    return h != nullptr && h->call != nullptr;
}

void sessions_key_failed(struct sessions_core *core, const struct sessions_key_press *press, str why) {
    struct buf key;
    buf_init(&key, core->a);
    if (press->has_event) {
        sessions_key_name(&key, press->event.key);
    }
    struct sessions_log_field fields[] = {{STR("key"), buf_str(&key), !press->has_event}, {STR("why"), why, false}};
    sessions_log_message(STR("a key didn't do what it is for"), fields, 2);
    buf_drop(&key);
    if (press->has_client && sessions_core_client(core, press->client) != nullptr) {
        sessions_status_message_set(core, press->client, why);
    }
}

// Whether an action is called as the key is pressed: a call, a handler that is a function, a function of the table,
// or a sequence of those.
static bool kb_callable(const struct sessions_core *core, const struct sessions_action *action) {
    if (action->kind == SESSIONS_ACTION_FUNCTION) {
        return true;
    }
    if (action->kind == SESSIONS_ACTION_SEQUENCE) {
        for (size_t i = 0; i < action->sequence.len; i++) {
            if (!kb_callable(core, &action->sequence.items[i])) {
                return false;
            }
        }
        return action->sequence.len != 0;
    }
    return kb_calls(core, action);
}

// Calls a call, a handler that is a function or a function of the table, with who it is for; false for any other
// action.
static bool kb_call_now(struct sessions_core *core, const struct sessions_key_press *press,
                        const struct sessions_action *action) {
    if (action->kind == SESSIONS_ACTION_CALL) {
        action->call(core, press, action->call_data);
        return true;
    }
    if (action->kind == SESSIONS_ACTION_FUNCTION) {
        sessions_function_call(core, press, action, 0, nullptr);
        return true;
    }
    if (action->kind != SESSIONS_ACTION_HANDLER) {
        return false;
    }
    const struct sessions_handler *h = sessions_registry_find_handler(core->registry, str_from(action->handler));
    if (h == nullptr || h->call == nullptr) {
        return false;
    }
    h->call(core, press, h->data);
    return true;
}

// Calls a callable action (kb_callable): a sequence's each in order.
static void kb_call_all(struct sessions_core *core, const struct sessions_key_press *press,
                        const struct sessions_action *action, uint32_t flags) {
    if (action->kind == SESSIONS_ACTION_SEQUENCE) {
        for (size_t i = 0; i < action->sequence.len; i++) {
            kb_call_all(core, press, &action->sequence.items[i], flags);
        }
    } else if (action->kind == SESSIONS_ACTION_FUNCTION) {
        sessions_function_call(core, press, action, flags, nullptr);
    } else {
        (void)kb_call_now(core, press, action);
    }
}

void sessions_action_run_now(struct sessions_core *core, const uint32_t *client, const struct sessions_found *current,
                             const struct sessions_key_event *event, struct sessions_action *action) {
    struct sessions_key_press press = {0};
    if (client != nullptr) {
        press.has_client = true;
        press.client = *client;
    }
    if (event != nullptr) {
        press.has_event = true;
        press.event = *event;
    }
    if (current != nullptr) {
        press.current = *current;
    } else if (client != nullptr) {
        sessions_find_from_client(core, *client, &press.current);
    }
    if (action->kind == SESSIONS_ACTION_SEQUENCE) {
        for (size_t i = 0; i < action->sequence.len; i++) {
            sessions_action_run_now(core, client, &press.current, event, &action->sequence.items[i]);
        }
        sessions_action_drop(core->a, action);
        return;
    }
    if (kb_call_now(core, &press, action)) {
        sessions_action_drop(core->a, action);
        return;
    }
    struct sessions_origin origin = {.current = press.current};
    if (event != nullptr) {
        origin.has_event = true;
        origin.event = *event;
    }
    struct sessions_actions actions;
    sessions_actions_init(&actions);
    sessions_actions_push(core->a, &actions, *action);
    *action = sessions_action_handler("");
    sessions_queue_run_actions(core, client, &origin, &actions);
}

void sessions_key_bindings_dispatch(struct sessions_core *core, const struct sessions_binding *binding,
                                    const struct sessions_item *after, const uint32_t *client,
                                    const struct sessions_key_event *event, const struct sessions_found *current,
                                    bool server_queue) {
    struct allocator *a = core->a;
    bool read_only = false;
    if (client != nullptr) {
        struct sessions_client *c = sessions_core_client(core, *client);
        read_only = c != nullptr && (sessions_client_flags(c) & SESSIONS_CLIENT_READONLY) != 0;
    }
    if (read_only && kb_calls(core, &binding->action)) {
        struct sessions_key_press press = {.has_client = true, .client = *client};
        sessions_key_failed(core, &press, STR("this window is read-only"));
        return;
    }
    if (read_only && !sessions_key_bindings_all_read_only(core, &binding->action)) {
        struct sessions_item *item = sessions_item_error_item(core, STR("client is read-only"));
        if (after != nullptr) {
            sessions_queue_insert_items_after(core, after, &item, 1);
        } else {
            struct sessions_origin origin = {0};
            sessions_queue_append_with(core, server_queue ? nullptr : client, client, &origin, &item, 1);
        }
        return;
    }
    // A function: called now, as the key is pressed.
    if (kb_callable(core, &binding->action)) {
        struct sessions_key_press press = {0};
        if (client != nullptr) {
            press.has_client = true;
            press.client = *client;
        }
        if (event != nullptr) {
            press.has_event = true;
            press.event = *event;
        }
        if (current != nullptr) {
            press.current = *current;
        } else if (client != nullptr) {
            sessions_find_from_client(core, *client, &press.current);
        }
        kb_call_all(core, &press, &binding->action, binding->repeat ? SESSIONS_STATE_REPEAT : 0);
        return;
    }
    struct sessions_origin origin = {0};
    if (current != nullptr) {
        origin.current = *current;
    }
    if (event != nullptr) {
        origin.has_event = true;
        origin.event = *event;
    }
    origin.flags = binding->repeat ? SESSIONS_STATE_REPEAT : 0;
    struct sessions_actions actions;
    sessions_actions_init(&actions);
    struct sessions_action copy;
    sessions_action_clone(a, &copy, &binding->action);
    sessions_actions_push(a, &actions, copy);
    if (after != nullptr) {
        // Its own state either way, from the key's event and target: the key's item has none.
        sessions_queue_insert_after_with(core, after, &origin, &actions);
    } else {
        sessions_queue_run_actions_on(core, server_queue ? nullptr : client, client, &origin, &actions);
    }
}

void sessions_key_bindings_desktop_pressed(struct sessions_core *core, platform_key_code key, bool has_foreground,
                                           uint32_t foreground) {
    const struct sessions_registry *r = core->registry;
    sessions_desktop_key_fn *pressed = nullptr;
    for (size_t i = 0; i < r->desktop_keys.len && pressed == nullptr; i++) {
        if (r->desktop_keys.items[i].key == key) {
            pressed = r->desktop_keys.items[i].pressed;
        }
    }
    if (pressed == nullptr) {
        return;
    }
    uint32_t c;
    if (!sessions_find_best_client(core, nullptr, &c)) {
        pressed(core, key, nullptr, false);
        return;
    }
    struct sessions_client *client = sessions_core_client(core, c);
#ifdef _WIN32
    bool in_front = has_foreground && platform_terminal_foreground_for(sessions_client_pid(client), foreground);
#else
    (void)has_foreground;
    (void)foreground;
    bool in_front = (sessions_client_flags(client) & SESSIONS_CLIENT_FOCUSED) != 0;
#endif
    pressed(core, key, &c, in_front);
}

void sessions_key_bindings_client_attached(struct sessions_core *core, uint32_t client) {
    struct sessions_place g = {.kind = SESSIONS_PLACE_GLOBAL_SESSION};
    struct sessions_place found;
    const struct sessions_option_item *o = sessions_options_get_item(core, g, STR("@start-program-key"), &found);
    if (o == nullptr || found.kind != SESSIONS_PLACE_GLOBAL_SESSION || o->value.kind != SESSIONS_VALUE_STRING) {
        return;
    }
    struct buf name;
    buf_init(&name, core->a);
    buf_put(&name, buf_str(&o->value.string));
    struct error err;
    (void)sessions_options_remove_or_default(core, g, STR("@start-program-key"), nullptr, &err);
    platform_key_code key = sessions_key_lookup_string(buf_str(&name));
    buf_drop(&name);
    const struct sessions_binding *b = sessions_key_bindings_get(core, STR("root"), key);
    if (b != nullptr) {
        struct sessions_key_event event = sessions_key_event_of_key(key);
        sessions_key_bindings_dispatch(core, b, nullptr, &client, &event, nullptr, false);
    }
}

bool sessions_key_bindings_from_language(const struct sessions_core *core, const struct lang_action *action,
                                         struct sessions_action *out) {
    switch (action->action_case) {
    case lang_action_action_none:
        return false;
    case lang_action_is_request: {
        const struct lang_request *r = lang_action_get_request(action);
        if (r == nullptr || r->request_case == lang_request_request_none) {
            return false;
        }
        struct error ignored;
        return sessions_action_function(core->a, sessions_request_clone(core->a, r), out, &ignored) == status_ok;
    }
    case lang_action_is_handler: {
        const struct sessions_handler *h = sessions_registry_find_handler(core->registry, *lang_action_get_handler(action));
        if (h == nullptr) {
            return false;
        }
        *out = sessions_action_handler(h->name);
        return true;
    }
    }
    return false;
}
