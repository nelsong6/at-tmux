// Options across the move (options.c's HAVE_SERVER_UPGRADE part): what this build's globals
// started as, so one still at its start is left to the next build's own; and an object's options
// saved and restored.
//
// The cutover's bridge (reading tmux's release's old names and command text) is not ported: the
// C world's first build takes over from a build of its own kind.
//
// From tmux's options.c:
// Copyright (c) 2008 Nicholas Marriott <nicholas.marriott@gmail.com>
// ISC licence: see COPYING.
#include "sessions/options.h"

#include "sessions/core.h"
#include "sessions/keys.h"
#include "sessions/restore.h"

#include "platform/keys.h"

// One option's text as the build started it: a map entry by name.
struct upg_start {
    str name;
    struct buf owned_name;
    struct buf text;
};

// The global options as this build started, its built-in settings applied and before any
// configuration (options_upgrade_start, options_upgrade_users): each global tree's options as
// text, by name.
struct sessions_option_baseline {
    struct vt_map trees[3];
};

// Which of the baseline's trees a place is; false for an object's own.
static bool upg_tree(struct sessions_place place, size_t *out) {
    switch (place.kind) {
    case SESSIONS_PLACE_SERVER:
        *out = 0;
        return true;
    case SESSIONS_PLACE_GLOBAL_SESSION:
        *out = 1;
        return true;
    case SESSIONS_PLACE_GLOBAL_TAB:
        *out = 2;
        return true;
    case SESSIONS_PLACE_SESSION:
    case SESSIONS_PLACE_TAB:
    case SESSIONS_PLACE_PANE:
        return false;
    }
    return false;
}

void sessions_options_baseline_drop(struct allocator *a, struct sessions_option_baseline *b) {
    if (b == nullptr) {
        return;
    }
    for (size_t t = 0; t < 3; t++) {
        for (size_t i = 0; i < vt_map_count(&b->trees[t]); i++) {
            struct upg_start *e = vt_map_at(&b->trees[t], i);
            buf_drop(&e->owned_name);
            buf_drop(&e->text);
        }
        vt_map_drop(&b->trees[t]);
    }
    ALLOC_DROP(a, b, 1);
}

void sessions_options_upgrade_baseline(struct sessions_core *core) {
    struct allocator *a = core->global_options->a;
    struct sessions_option_baseline *b = ALLOC(a, struct sessions_option_baseline, 1);
    static const enum sessions_place_kind places[3] = {
        SESSIONS_PLACE_SERVER,
        SESSIONS_PLACE_GLOBAL_SESSION,
        SESSIONS_PLACE_GLOBAL_TAB,
    };
    for (size_t t = 0; t < 3; t++) {
        VT_MAP_INIT(&b->trees[t], a, struct upg_start, vt_map_compare_str);
        const struct sessions_options *oo = sessions_options_at(core, (struct sessions_place){.kind = places[t]});
        if (oo == nullptr) {
            continue;
        }
        for (size_t i = 0; i < sessions_options_count(oo); i++) {
            const struct sessions_option_item *o = sessions_options_item_at(oo, i);
            str name = buf_str(&o->name);
            bool added;
            struct upg_start *e = vt_map_put(&b->trees[t], &name, &added);
            if (!added) {
                buf_clear(&e->text);
            } else {
                buf_init(&e->owned_name, a);
                buf_put(&e->owned_name, name);
                e->name = buf_str(&e->owned_name);
                buf_init(&e->text, a);
            }
            sessions_options_to_string(&e->text, o, nullptr, false);
        }
    }
    struct sessions_option_state *state = &core->global_options->state;
    sessions_options_baseline_drop(a, state->upgrade_start);
    state->upgrade_start = b;
}

// Is a global option still as this build started it (options_upgrade_unchanged)?
static bool upg_unchanged(const struct sessions_core *core, struct sessions_place place,
                          const struct sessions_option_item *o) {
    size_t t;
    const struct sessions_option_baseline *b = core->global_options->state.upgrade_start;
    if (!upg_tree(place, &t) || b == nullptr) {
        return false;
    }
    str name = buf_str(&o->name);
    const struct upg_start *start = vt_map_find(&b->trees[t], &name);
    if (start == nullptr) {
        return false;
    }
    struct buf now;
    buf_init(&now, core->a);
    sessions_options_to_string(&now, o, nullptr, false);
    bool same = str_eq(buf_str(&now), buf_str(&start->text));
    buf_drop(&now);
    return same;
}

static void upg_put_text(struct buf *w, struct allocator *a, const struct sessions_option_item *o,
                         const uint32_t *idx) {
    struct buf text;
    buf_init(&text, a);
    sessions_options_to_string(&text, o, idx, false);
    str s = buf_str(&text);
    vt_wire_put_str(w, &s);
    buf_drop(&text);
}

// A key by its name and its other flags (upw_key).
static void upg_put_key(struct buf *w, struct allocator *a, platform_key_code key) {
    struct buf name;
    buf_init(&name, a);
    sessions_key_name(&name, key);
    str s = buf_str(&name);
    vt_wire_put_str(w, &s);
    buf_drop(&name);
    vt_wire_put_u64(w, key & ~(PLATFORM_KEYC_MASK_KEY | PLATFORM_KEYC_MASK_MODIFIERS));
}

void sessions_options_upgrade_save(const struct sessions_core *core, struct sessions_place place, struct buf *w) {
    struct allocator *a = core->a;
    struct buf o;
    buf_init(&o, a);
    const struct sessions_options *oo = sessions_options_at(core, place);
    uint32_t count = 0;
    if (oo != nullptr) {
        for (size_t i = 0; i < sessions_options_count(oo); i++) {
            if (!upg_unchanged(core, place, sessions_options_item_at(oo, i))) {
                count++;
            }
        }
    }
    vt_wire_put_u32(&o, count);
    for (size_t i = 0; oo != nullptr && i < sessions_options_count(oo); i++) {
        const struct sessions_option_item *item = sessions_options_item_at(oo, i);
        if (upg_unchanged(core, place, item)) {
            continue;
        }
        str name = buf_str(&item->name);
        vt_wire_put_str(&o, &name);
        bool has_kind = item->table != nullptr;
        enum sessions_option_type kind = has_kind ? item->table->kind : SESSIONS_OPTION_STRING;
        if (item->value.kind == SESSIONS_VALUE_ARRAY && sessions_option_item_is_array(item)) {
            const struct vt_map *values = &item->value.array;
            vt_wire_put_u32(&o, 3);
            vt_wire_put_u32(&o, (uint32_t)vt_map_count(values));
            for (size_t k = 0; k < vt_map_count(values); k++) {
                const struct sessions_option_array_item *v = vt_map_at(values, k);
                vt_wire_put_u32(&o, v->idx);
                upg_put_text(&o, a, item, &v->idx);
            }
        } else if (has_kind && kind == SESSIONS_OPTION_COMMAND) {
            vt_wire_put_u32(&o, 2);
            upg_put_text(&o, a, item, nullptr);
        } else if (has_kind && kind == SESSIONS_OPTION_KEY) {
            vt_wire_put_u32(&o, 4);
            uint64_t key = item->value.kind == SESSIONS_VALUE_NUMBER ? (uint64_t)item->value.number : 0;
            upg_put_key(&o, a, key);
        } else if (item->value.kind == SESSIONS_VALUE_NUMBER && has_kind) {
            vt_wire_put_u32(&o, 1);
            vt_wire_put_u64(&o, (uint64_t)item->value.number);
        } else {
            vt_wire_put_u32(&o, 0);
            upg_put_text(&o, a, item, nullptr);
        }
    }
    vt_wire_put_obj(w, &o);
    buf_drop(&o);
}

STATUS static enum status upg_short(struct error *err) {
    error_set(err, "the hand-over is short or malformed");
    return status_failed;
}

// A command option's actions from the record's text, into out (empty, taken): a compiled function's call by its stable
// name, resolved here, else the functions the words name (sessions_upgrade_action_from_text). False for text that is
// neither.
static bool upg_commands_from_text(const struct sessions_core *core, str text, struct sessions_actions *out) {
    if (text.len == 0) {
        return true;
    }
    struct sessions_action action;
    struct error ignored;
    if (sessions_upgrade_action_from_text(core, text, &action, &ignored) != status_ok) {
        return false;
    }
    if (action.kind == SESSIONS_ACTION_SEQUENCE) {
        *out = action.sequence;
        return true;
    }
    sessions_actions_push(core->a, out, action);
    return true;
}

// A key by its name, or KEYC_UNKNOWN for one this build lacks (upr_key).
STATUS static enum status upg_read_key(struct vt_wire_reader *r, platform_key_code *out, struct error *err) {
    str name;
    bool has_name = vt_wire_get_str(r, &name);
    uint64_t flags = vt_wire_get_u64(r);
    if (r->error) {
        return upg_short(err);
    }
    if (!has_name) {
        error_set(err, "a key with no name");
        return status_failed;
    }
    platform_key_code key;
    *out = sessions_key_from_name(name, &key) ? key | flags : PLATFORM_KEYC_UNKNOWN;
    return status_ok;
}

STATUS enum status sessions_options_upgrade_restore(struct sessions_core *core, struct sessions_place place,
                                                    struct vt_wire_reader *r, struct error *err) {
    struct vt_wire_reader o = vt_wire_get_obj(r);
    uint32_t n = vt_wire_get_u32(&o);
    if (r->error || o.error) {
        return upg_short(err);
    }
    for (uint32_t i = 0; i < n; i++) {
        str read_name;
        bool has_name = vt_wire_get_str(&o, &read_name);
        uint32_t kind = vt_wire_get_u32(&o);
        if (o.error) {
            return upg_short(err);
        }
        str name = {0};
        if (has_name) {
            bool user = read_name.len > 0 && read_name.ptr[0] == '@';
            name = user ? read_name : sessions_options_map_name(read_name);
        }
        bool user = has_name && name.len > 0 && name.ptr[0] == '@';
        const struct sessions_option_entry *entry =
            has_name && !user ? sessions_options_table_find(core, name) : nullptr;
        if (!has_name || (!user && entry == nullptr)) {
            entry = nullptr;
            has_name = false;
        }
        switch (kind) {
        case 3: {
            uint32_t items = vt_wire_get_u32(&o);
            if (o.error) {
                return upg_short(err);
            }
            bool array = has_name && entry != nullptr && sessions_option_entry_is_array(entry);
            if (array) {
                const struct sessions_options *oo = sessions_options_at(core, place);
                if (oo != nullptr && sessions_options_get_only(oo, name) != nullptr) {
                    sessions_options_array_clear(core, place, name);
                } else {
                    sessions_options_empty(core, place, entry);
                }
            }
            for (uint32_t k = 0; k < items; k++) {
                uint32_t idx = vt_wire_get_u32(&o);
                str text;
                bool has_text = vt_wire_get_str(&o, &text);
                if (o.error) {
                    return upg_short(err);
                }
                if (!array || !has_text) {
                    continue;
                }
                struct error ignored;
                if (entry->kind != SESSIONS_OPTION_COMMAND) {
                    (void)sessions_options_array_set(core, place, name, idx, &text, false, &ignored);
                    continue;
                }
                // A hook's item: its calls carried by their stable names.
                struct sessions_actions commands;
                sessions_actions_init(&commands);
                if (upg_commands_from_text(core, text, &commands)) {
                    (void)sessions_options_array_add_commands(core, place, name, &idx, &commands, &ignored);
                }
                sessions_actions_drop(core->a, &commands);
            }
            break;
        }
        case 2: {
            str text;
            bool has_text = vt_wire_get_str(&o, &text);
            if (o.error) {
                return upg_short(err);
            }
            bool command = entry != nullptr && entry->kind == SESSIONS_OPTION_COMMAND &&
                           !sessions_option_entry_is_array(entry);
            if (command && has_name && has_text) {
                struct sessions_actions commands;
                sessions_actions_init(&commands);
                if (upg_commands_from_text(core, text, &commands)) {
                    sessions_options_set_commands(core, place, name, &commands);
                } else {
                    sessions_actions_drop(core->a, &commands);
                }
            }
            break;
        }
        case 1: {
            uint64_t number = vt_wire_get_u64(&o);
            if (o.error) {
                return upg_short(err);
            }
            if (entry != nullptr && has_name && entry->kind != SESSIONS_OPTION_STRING &&
                entry->kind != SESSIONS_OPTION_COMMAND && !sessions_option_entry_is_array(entry)) {
                sessions_options_set_number(core, place, name, (int64_t)number);
            }
            break;
        }
        case 4: {
            platform_key_code key;
            if (upg_read_key(&o, &key, err) != status_ok) {
                return status_failed;
            }
            if (entry != nullptr && has_name && entry->kind == SESSIONS_OPTION_KEY &&
                (key & PLATFORM_KEYC_MASK_KEY) != PLATFORM_KEYC_UNKNOWN) {
                sessions_options_set_number(core, place, name, (int64_t)key);
            }
            break;
        }
        default: {
            str text;
            bool has_text = vt_wire_get_str(&o, &text);
            if (o.error) {
                return upg_short(err);
            }
            if (!has_text || !has_name) {
                break;
            }
            bool string = user || (entry != nullptr && entry->kind == SESSIONS_OPTION_STRING &&
                                   !sessions_option_entry_is_array(entry));
            if (string) {
                sessions_options_set_string(core, place, name, false, text);
            }
            break;
        }
        }
    }
    return status_ok;
}
