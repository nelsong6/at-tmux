// Everything a piece registers at start: the core keeps the lists and calls through them; it
// never names a piece.
#include "sessions/registry.h"

// Room for one more in a list of T (items, len, cap), from a.
#define REGISTRY_GROW(a, list)                                                                                     \
    do {                                                                                                           \
        if ((list).len == (list).cap) {                                                                            \
            size_t registry_cap_ = (list).cap == 0 ? 4 : (list).cap * 2;                                           \
            (list).items = (list).cap == 0 ? ALLOC((a), typeof(*(list).items), registry_cap_)                      \
                                           : ALLOC_RESIZE((a), (list).items, (list).cap, registry_cap_);          \
            (list).cap = registry_cap_;                                                                            \
        }                                                                                                          \
    } while (0)

#define REGISTRY_PUSH(a, list, value)                                                                              \
    do {                                                                                                           \
        REGISTRY_GROW((a), (list));                                                                                \
        (list).items[(list).len] = (value);                                                                        \
        (list).len++;                                                                                              \
    } while (0)

#define REGISTRY_FREE(a, list)                                                                                     \
    do {                                                                                                           \
        if ((list).cap != 0) {                                                                                     \
            ALLOC_DROP((a), (list).items, (list).cap);                                                             \
        }                                                                                                          \
        (list).items = nullptr;                                                                                    \
        (list).len = 0;                                                                                            \
        (list).cap = 0;                                                                                            \
    } while (0)

void sessions_registry_init(struct sessions_registry *r, struct allocator *a) {
    *r = (struct sessions_registry){.a = a};
}

void sessions_registry_drop(struct sessions_registry *r) {
    struct allocator *a = r->a;
    REGISTRY_FREE(a, r->listeners);
    REGISTRY_FREE(a, r->options);
    REGISTRY_FREE(a, r->option_defaults);
    for (size_t i = 0; i < r->default_bindings.len; i++) {
        sessions_action_drop(a, &r->default_bindings.items[i].action);
    }
    REGISTRY_FREE(a, r->default_bindings);
    REGISTRY_FREE(a, r->formats);
    REGISTRY_FREE(a, r->handlers);
    REGISTRY_FREE(a, r->parts);
    REGISTRY_FREE(a, r->channels);
    REGISTRY_FREE(a, r->pane_messages);
    REGISTRY_FREE(a, r->draw_taps);
    REGISTRY_FREE(a, r->timers);
    REGISTRY_FREE(a, r->child_exiting);
    REGISTRY_FREE(a, r->handler_menus);
    REGISTRY_FREE(a, r->desktop_keys);
    if (r->functions != nullptr) {
        ALLOC_DROP(a, r->functions, lang_command_count);
    }
    *r = (struct sessions_registry){.a = a};
}

STATUS enum status sessions_registry_command(struct sessions_registry *r, str piece,
                                             const struct sessions_command_entry *entry, struct error *err) {
    struct buf name;
    buf_init(&name, r->a);
    buf_format(&name, "%s %s", entry->noun, entry->verb);
    size_t function = 0;
    bool declared = sessions_function_named(buf_str(&name), &function);
    buf_drop(&name);
    if (!declared) {
        error_set(err, "%.*s registers %s %s, which the language declares no command for", (int)piece.len, piece.ptr,
                  entry->noun, entry->verb);
        return status_failed;
    }
    if (r->functions == nullptr) {
        r->functions = ALLOC_ZEROED(r->a, const struct sessions_command_entry *, lang_command_count);
    }
    if (r->functions[function] != nullptr) {
        error_set(err, "%s %s is registered twice", entry->noun, entry->verb);
        return status_failed;
    }
    r->functions[function] = entry;
    return status_ok;
}

bool sessions_function_named(str name, size_t *function) {
    for (size_t i = 0; i < lang_command_count; i++) {
        if (str_eq(str_from(lang_commands[i].name), name)) {
            *function = i;
            return true;
        }
    }
    return false;
}

const struct sessions_command_entry *sessions_registry_function(const struct sessions_registry *r, size_t function) {
    if (r->functions == nullptr || function >= lang_command_count) {
        return nullptr;
    }
    return r->functions[function];
}

void sessions_registry_listen(struct sessions_registry *r, struct sessions_listener listener) {
    REGISTRY_PUSH(r->a, r->listeners, listener);
}

void sessions_registry_channel(struct sessions_registry *r, struct sessions_registry_channel channel) {
    for (size_t i = 0; i < r->channels.len; i++) {
        if (r->channels.items[i].kind == channel.kind) {
            fault("sessions: channel kind %u registered twice", (unsigned)channel.kind);
        }
    }
    REGISTRY_PUSH(r->a, r->channels, channel);
}

void sessions_registry_options(struct sessions_registry *r, const struct sessions_option_entry *entries,
                               size_t count) {
    for (size_t i = 0; i < count; i++) {
        REGISTRY_PUSH(r->a, r->options, &entries[i]);
    }
}

const struct sessions_handler *sessions_registry_named(const struct sessions_registry *r, str name) {
    for (size_t i = 0; i < r->handlers.len; i++) {
        if (str_eq(str_from(r->handlers.items[i].name), name)) {
            return &r->handlers.items[i];
        }
    }
    return nullptr;
}

const struct sessions_handler *sessions_registry_handler_of(const struct sessions_registry *r,
                                                            const struct sessions_action *action) {
    if (action->kind != SESSIONS_ACTION_CALL || action->call_name == nullptr) {
        return nullptr;
    }
    const struct sessions_handler *h = sessions_registry_named(r, str_from(action->call_name));
    // A built-in menu's entry may share a function's name; it isn't that function.
    if (h == nullptr || h->call != action->call || h->data != action->call_data || action->call_size != 0) {
        return nullptr;
    }
    return h;
}

void sessions_registry_handler(struct sessions_registry *r, struct sessions_handler handler) {
    REGISTRY_PUSH(r->a, r->handlers, handler);
}

void sessions_registry_desktop_key(struct sessions_registry *r, struct sessions_desktop_key key) {
    REGISTRY_PUSH(r->a, r->desktop_keys, key);
}

void sessions_registry_part(struct sessions_registry *r, struct sessions_handover_part *part) {
    REGISTRY_PUSH(r->a, r->parts, part);
}

void sessions_registry_default_binding(struct sessions_registry *r, struct sessions_default_binding binding) {
    REGISTRY_PUSH(r->a, r->default_bindings, binding);
}
