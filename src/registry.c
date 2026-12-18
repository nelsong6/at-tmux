// Everything a piece registers at start: the core keeps the lists and calls through them; it
// never names a piece.
#include "sessions/registry.h"

// The owner a shared noun records.
#define REGISTRY_SHARED "(shared)"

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

static struct sessions_registry_noun registry_noun(struct allocator *a, str noun, str piece) {
    struct sessions_registry_noun n;
    buf_init(&n.noun, a);
    buf_put(&n.noun, noun);
    buf_init(&n.piece, a);
    buf_put(&n.piece, piece);
    return n;
}

void sessions_registry_drop(struct sessions_registry *r) {
    struct allocator *a = r->a;
    REGISTRY_FREE(a, r->commands);
    for (size_t i = 0; i < r->nouns.len; i++) {
        buf_drop(&r->nouns.items[i].noun);
        buf_drop(&r->nouns.items[i].piece);
    }
    REGISTRY_FREE(a, r->nouns);
    REGISTRY_FREE(a, r->listeners);
    REGISTRY_FREE(a, r->options);
    REGISTRY_FREE(a, r->option_defaults);
    for (size_t i = 0; i < r->default_bindings.len; i++) {
        sessions_action_drop(a, &r->default_bindings.items[i].action);
    }
    REGISTRY_FREE(a, r->default_bindings);
    REGISTRY_FREE(a, r->composes_over);
    REGISTRY_FREE(a, r->formats);
    REGISTRY_FREE(a, r->handlers);
    REGISTRY_FREE(a, r->parts);
    REGISTRY_FREE(a, r->channels);
    REGISTRY_FREE(a, r->pane_messages);
    REGISTRY_FREE(a, r->draw_taps);
    REGISTRY_FREE(a, r->timers);
    REGISTRY_FREE(a, r->child_exiting);
    for (size_t i = 0; i < r->noun_also.len; i++) {
        buf_drop(&r->noun_also.items[i].noun);
        buf_drop(&r->noun_also.items[i].piece);
    }
    REGISTRY_FREE(a, r->noun_also);
    REGISTRY_FREE(a, r->handler_menus);
    REGISTRY_FREE(a, r->desktop_keys);
    if (r->functions != nullptr) {
        ALLOC_DROP(a, r->functions, lang_command_count);
    }
    *r = (struct sessions_registry){.a = a};
}

STATUS enum status sessions_registry_command(struct sessions_registry *r, str piece,
                                             const struct sessions_command_entry *entry, struct error *err) {
    str noun = str_from(entry->noun);
    str verb = str_from(entry->verb);
    size_t owned = r->nouns.len;
    for (size_t i = 0; i < r->nouns.len; i++) {
        if (str_eq(buf_str(&r->nouns.items[i].noun), noun)) {
            owned = i;
            break;
        }
    }
    if (owned < r->nouns.len) {
        str owner = buf_str(&r->nouns.items[owned].piece);
        bool allowed = false;
        for (size_t i = 0; i < r->noun_also.len; i++) {
            if (str_eq(buf_str(&r->noun_also.items[i].noun), noun) &&
                str_eq(buf_str(&r->noun_also.items[i].piece), piece)) {
                allowed = true;
            }
        }
        if (!str_eq(owner, piece) && !str_eq(owner, STR(REGISTRY_SHARED)) && !allowed) {
            error_set(err, "%.*s registers %s %s, but the noun %s is %.*s's", (int)piece.len, piece.ptr, entry->noun,
                      entry->verb, entry->noun, (int)owner.len, owner.ptr);
            return status_failed;
        }
    } else {
        REGISTRY_PUSH(r->a, r->nouns, registry_noun(r->a, noun, piece));
    }
    if (sessions_registry_find(r, noun, verb) != nullptr) {
        error_set(err, "%s %s is registered twice", entry->noun, entry->verb);
        return status_failed;
    }
    REGISTRY_PUSH(r->a, r->commands, entry);
    // Its place in the generated table, for the bindings that call it.
    struct buf name;
    buf_init(&name, r->a);
    buf_format(&name, "%s %s", entry->noun, entry->verb);
    size_t function = 0;
    if (sessions_function_named(buf_str(&name), &function)) {
        if (r->functions == nullptr) {
            r->functions = ALLOC_ZEROED(r->a, const struct sessions_command_entry *, lang_command_count);
        }
        r->functions[function] = entry;
    }
    buf_drop(&name);
    return status_ok;
}

bool sessions_function_named(str name, size_t *function) {
    const struct lang_command *c = lang_command_named(name);
    for (size_t i = 0; c != nullptr && i < lang_command_count; i++) {
        if (&lang_commands[i] == c) {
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

void sessions_registry_share_noun(struct sessions_registry *r, str noun) {
    for (size_t i = 0; i < r->nouns.len; i++) {
        if (str_eq(buf_str(&r->nouns.items[i].noun), noun)) {
            buf_clear(&r->nouns.items[i].piece);
            buf_put(&r->nouns.items[i].piece, STR(REGISTRY_SHARED));
            return;
        }
    }
    REGISTRY_PUSH(r->a, r->nouns, registry_noun(r->a, noun, STR(REGISTRY_SHARED)));
}

void sessions_registry_allow_noun(struct sessions_registry *r, str noun, str piece) {
    REGISTRY_PUSH(r->a, r->noun_also, registry_noun(r->a, noun, piece));
}

const struct sessions_command_entry *sessions_registry_find(const struct sessions_registry *r, str noun, str verb) {
    for (size_t i = 0; i < r->commands.len; i++) {
        const struct sessions_command_entry *e = r->commands.items[i];
        if (str_eq(str_from(e->noun), noun) && str_eq(str_from(e->verb), verb)) {
            return e;
        }
    }
    return nullptr;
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

const struct sessions_handler *sessions_registry_find_handler(const struct sessions_registry *r, str name) {
    for (size_t i = 0; i < r->handlers.len; i++) {
        if (str_eq(str_from(r->handlers.items[i].name), name)) {
            return &r->handlers.items[i];
        }
    }
    return nullptr;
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
