// house: counter
// Sessions' part of the move (server-upgrade.c): the core's own objects handed to another build
// without restarting anything in them. The old build waits until nothing is in flight
// (sessions_upgrade_busy), stops reading its panes' terminals (parsing what was already read), and
// writes its sessions, tabs, panes, screens, options, key bindings, buffers and clients, each
// pane's terminal and each client's connection copied into the new build's process. The new build
// rebuilds all of it without touching any of them; only once the old build has gone does it start
// reading (the part's start). If anything fails before that, the old build carries on as it was
// (the part's resume). The conductor orders the parts and frames the stream. The platform's part
// carries the listening socket, the discovery pipes and the platform's records.
//
// The record is the C build's version 6 layout. The cutover's bridge (a version 5 stream from
// tmux's release, its old client records and names) is not ported: the C world's first build takes
// over from a build of its own kind. A binding's action is carried as its text in this build's
// words (a request's line, or a handler's name).
//
// From tmux's server-upgrade.c (this fork's own file, which names no copyright holder).
// ISC licence: see COPYING.
#include "sessions/restore.h"

#include "sessions/client.h"
#include "sessions/command.h"
#include "sessions/commands.h"
#include "sessions/copy.h"
#include "sessions/core.h"
#include "sessions/environment.h"
#include "sessions/events.h"
#include "sessions/file.h"
#include "sessions/ids.h"
#include "sessions/input.h"
#include "sessions/job.h"
#include "sessions/key_bindings.h"
#include "sessions/keys.h"
#include "sessions/layout.h"
#include "sessions/log.h"
#include "sessions/objects.h"
#include "sessions/options.h"
#include "sessions/pane.h"
#include "sessions/parse.h"
#include "sessions/paste.h"
#include "sessions/popup.h"
#include "sessions/proto.h"
#include "sessions/resize.h"
#include "sessions/server.h"
#include "sessions/session.h"
#include "sessions/start.h"
#include "sessions/tab.h"
#include "sessions/tty.h"
#include "sessions/ui.h"
#include "sessions/world_shell.h"

#include <stdckdint.h>

// A pane `pane export` writes: version 6, a pane record as the move writes it (5 had the console
// of a conhost.exe or OpenConsole.exe, a program of its own).
#define UPGR_PANE_VERSION 6u
#define UPGR_PANE_MAGIC "tmux-pane"
// KEY_BINDING_REPEAT, the only flag carried.
#define UPGR_KEY_REPEAT 0x1u
// How long every client has to take what is queued for it (UPGRADE_FLUSH_TIMEOUT).
#define UPGR_FLUSH_MS 5000u
#define UPGR_NS_PER_MS 1000000

// The flags a client's record carries (UPGRADE_CLIENT_FLAGS).
#define UPGR_CLIENT_FLAGS                                                                                         \
    (SESSIONS_CLIENT_UTF8 | SESSIONS_CLIENT_CONTROL | SESSIONS_CLIENT_CONTROLCONTROL | SESSIONS_CLIENT_READONLY |   \
     SESSIONS_CLIENT_IGNORESIZE | SESSIONS_CLIENT_FOCUSED | SESSIONS_CLIENT_STATUSOFF |                            \
     SESSIONS_CLIENT_CONTROL_NOOUTPUT | SESSIONS_CLIENT_DEFAULTSOCKET | SESSIONS_CLIENT_STARTSERVER |              \
     SESSIONS_CLIENT_NOSTARTSERVER | SESSIONS_CLIENT_NOFORK | SESSIONS_CLIENT_ACTIVEPANE |                         \
     SESSIONS_CLIENT_CONTROL_PAUSEAFTER | SESSIONS_CLIENT_CONTROL_WAITEXIT | SESSIONS_CLIENT_NO_DETACH_ON_DESTROY | \
     SESSIONS_CLIENT_LOGIN | SESSIONS_CLIENT_CELLS | SESSIONS_CLIENT_TOOL)

static size_t upgr_plus(size_t a, size_t b) {
    size_t r;
    if (ckd_add(&r, a, b)) {
        fault("upgrade: %zu + %zu overflows", a, b);
    }
    return r;
}

static size_t upgr_times(size_t a, size_t b) {
    size_t r;
    if (ckd_mul(&r, a, b)) {
        fault("upgrade: %zu * %zu overflows", a, b);
    }
    return r;
}

// Fails with err's text after what format says and a colon. error_set writes err while it reads its
// arguments, so err's text goes in through copies made before it runs.
struct upgr_was {
    struct error e;
};
#define UPGR_WAS(err) (&(struct upgr_was){*(err)}.e)
#define UPGR_PREFIX(err, format, ...)                                                                                \
    (error_set((err), format ": %.*s" __VA_OPT__(, ) __VA_ARGS__, (int)error_text(UPGR_WAS(err)).len,                 \
               error_text(UPGR_WAS(err)).ptr),                                                                       \
     status_failed)

// The reader's failure as a status: its error set, err saying why.
STATUS static enum status upgr_fail(struct vt_wire_reader *r, struct error *err, str why) {
    r->error = true;
    error_set(err, "%.*s", (int)why.len, why.ptr);
    return status_failed;
}

// A count the reader can't hold that many of (each at least four bytes) fails it.
static bool upgr_count_ok(struct vt_wire_reader *r, uint32_t n) {
    if ((size_t)n > vt_wire_left(r)) {
        r->error = true;
        return false;
    }
    return !r->error;
}

static void upgr_put_buf(struct buf *w, const struct buf *b, bool has) {
    str s = buf_str(b);
    vt_wire_put_str(w, has ? &s : nullptr);
}

// --- environments ---------------------------------------------------------------------------------

static void upgr_put_entries(struct buf *o, const struct sessions_environment *env) {
    size_t n = env == nullptr ? 0 : sessions_environment_count(env);
    vt_wire_put_u32(o, (uint32_t)n);
    for (size_t i = 0; i < n; i++) {
        const struct sessions_environment_entry *e = sessions_environment_at(env, i);
        upgr_put_buf(o, &e->name, true);
        upgr_put_buf(o, &e->value, e->has_value);
        vt_wire_put_u32(o, e->flags);
    }
}

// n entries into env, each a name, a value or none (cleared), flags.
static bool upgr_read_entries(struct vt_wire_reader *o, uint32_t n, struct sessions_environment *env) {
    if (!upgr_count_ok(o, n)) {
        return false;
    }
    for (uint32_t i = 0; i < n && !o->error; i++) {
        str name;
        str value;
        bool has_name = vt_wire_get_str(o, &name);
        bool has_value = vt_wire_get_str(o, &value);
        uint32_t flags = vt_wire_get_u32(o);
        if (o->error || !has_name) {
            continue;
        }
        if (has_value) {
            sessions_environment_set(env, name, flags, value);
        } else {
            sessions_environment_clear(env, name);
        }
    }
    return !o->error;
}

void sessions_upgrade_save_environ(struct buf *w, const struct sessions_environment *env) {
    struct buf o;
    buf_init(&o, w->a);
    upgr_put_entries(&o, env);
    vt_wire_put_obj(w, &o);
    buf_drop(&o);
}

enum status sessions_upgrade_restore_environ(struct vt_wire_reader *r, struct sessions_environment *env,
                                             struct error *err) {
    struct vt_wire_reader o = vt_wire_get_obj(r);
    uint32_t n = vt_wire_get_u32(&o);
    if (!upgr_read_entries(&o, n, env)) {
        return upgr_fail(r, err, STR("its environment doesn't read"));
    }
    return status_ok;
}

// --- key bindings ---------------------------------------------------------------------------------

// upw_key: a key by its name and its flags.
static void upgr_put_key(struct buf *w, platform_key_code key) {
    struct buf name;
    buf_init(&name, w->a);
    sessions_key_name(&name, key);
    str s = buf_str(&name);
    vt_wire_put_str(w, &s);
    buf_drop(&name);
    vt_wire_put_u64(w, key & ~(PLATFORM_KEYC_MASK_KEY | PLATFORM_KEYC_MASK_MODIFIERS));
}

// upr_key: false for a key this build has none of (a key gone from this build is no reason to
// fail the move); a key with no name fails the reader.
static bool upgr_get_key(struct vt_wire_reader *r, platform_key_code *key) {
    str name;
    bool has = vt_wire_get_str(r, &name);
    uint64_t flags = vt_wire_get_u64(r);
    if (r->error || !has) {
        r->error = true;
        return false;
    }
    platform_key_code k;
    if (!sessions_key_from_name(name, &k)) {
        sessions_log_debug("upr_key: no key %.*s in this build", (int)name.len, name.ptr);
        return false;
    }
    *key = k | flags;
    return true;
}

void sessions_upgrade_action_text(struct allocator *a, const struct sessions_action *action, struct buf *out) {
    switch (action->kind) {
    case SESSIONS_ACTION_REQUEST:
    case SESSIONS_ACTION_FUNCTION:
        sessions_parse_request_line(a, action->request, out);
        return;
    case SESSIONS_ACTION_HANDLER:
        buf_put(out, str_from(action->handler));
        return;
    case SESSIONS_ACTION_CALL:
        buf_put(out, str_from(action->call_name));
        return;
    case SESSIONS_ACTION_SEQUENCE:
        for (size_t i = 0; i < action->sequence.len; i++) {
            if (i != 0) {
                buf_put(out, STR(" ; "));
            }
            sessions_upgrade_action_text(a, &action->sequence.items[i], out);
        }
        return;
    }
}

// An action from the record's text: a handler this build has by its name, else the functions the words name (a
// binding's is the function's name and its arguments, as it is written).
STATUS static enum status upgr_action_from_text(const struct sessions_core *core, str text, struct sessions_action *out,
                                         struct error *err) {
    const struct sessions_handler *h = sessions_registry_find_handler(core->registry, text);
    if (h != nullptr) {
        *out = sessions_action_handler(h->name);
        return status_ok;
    }
    struct lang_request **requests = nullptr;
    size_t count = 0;
    if (sessions_parse_config_to_requests(core->a, text, &requests, &count, err) != status_ok) {
        return status_failed;
    }
    enum status st = status_ok;
    if (count == 1) {
        st = sessions_action_function(core->a, requests[0], out, err);
    } else {
        *out = sessions_action_sequence();
        for (size_t i = 0; i < count; i++) {
            struct sessions_action one;
            if (st != status_ok) {
                lang_free(core->a, &lang_request_desc, requests[i]);
            } else if (sessions_action_function(core->a, requests[i], &one, err) != status_ok) {
                st = status_failed;
            } else {
                sessions_actions_push(core->a, &out->sequence, one);
            }
        }
        if (st != status_ok) {
            sessions_action_drop(core->a, out);
        }
    }
    if (requests != nullptr) {
        ALLOC_DROP(core->a, requests, count);
    }
    return st;
}

// upgrade_save_key_tables: every table's bindings, or with defaults this build's defaults.
static void upgr_save_key_tables(const struct sessions_core *core, struct buf *o, bool defaults) {
    const struct vt_map *tables = &core->bindings->tables;
    size_t ntables = vt_map_count(tables);
    vt_wire_put_u32(o, (uint32_t)ntables);
    struct buf text;
    buf_init(&text, core->a);
    for (size_t i = 0; i < ntables; i++) {
        const struct sessions_key_table_entry *te = vt_map_at(tables, i);
        vt_wire_put_str(o, &te->name);
        const struct vt_map *list = defaults ? &te->table->defaults : &te->table->bindings;
        size_t n = vt_map_count(list);
        vt_wire_put_u32(o, (uint32_t)n);
        for (size_t j = 0; j < n; j++) {
            const struct sessions_binding *b = vt_map_at(list, j);
            upgr_put_key(o, b->key);
            upgr_put_buf(o, &b->note, b->has_note);
            vt_wire_put_u32(o, b->repeat ? UPGR_KEY_REPEAT : 0u);
            buf_clear(&text);
            sessions_upgrade_action_text(core->a, &b->action, &text);
            upgr_put_buf(o, &text, true);
        }
    }
    buf_drop(&text);
}

void sessions_upgrade_save_keys(const struct sessions_core *core, struct buf *w) {
    struct buf o;
    buf_init(&o, core->a);
    upgr_save_key_tables(core, &o, false);
    upgr_save_key_tables(core, &o, true);
    vt_wire_put_obj(w, &o);
    buf_drop(&o);
}

// A key binding as the move carries it (struct upgrade_key), its strings views of the reader's
// bytes; no table for a key this build no longer has.
struct upgr_key {
    str table;
    str note;
    str cmd;
    platform_key_code key;
    uint32_t flags;
    bool has_table;
    bool has_note;
    bool has_cmd;
};

struct upgr_keys {
    struct allocator *a;
    struct upgr_key *items;
    size_t len;
    size_t cap;
};

static void upgr_keys_push(struct upgr_keys *l, struct upgr_key k) {
    if (l->len == l->cap) {
        size_t cap = l->cap == 0 ? 16 : upgr_times(l->cap, 2);
        l->items = l->items == nullptr ? ALLOC(l->a, struct upgr_key, cap) : ALLOC_RESIZE(l->a, l->items, l->cap, cap);
        l->cap = cap;
    }
    l->items[l->len] = k;
    l->len++;
}

static void upgr_keys_drop(struct upgr_keys *l) {
    if (l->items != nullptr) {
        ALLOC_DROP(l->a, l->items, l->cap);
    }
    *l = (struct upgr_keys){.a = l->a};
}

// upgrade_read_key_tables.
static void upgr_read_key_tables(struct vt_wire_reader *o, struct upgr_keys *list) {
    uint32_t ntables = vt_wire_get_u32(o);
    if (!upgr_count_ok(o, ntables)) {
        return;
    }
    for (uint32_t i = 0; i < ntables && !o->error; i++) {
        str name = STR("");
        bool has_name = vt_wire_get_str(o, &name);
        uint32_t n = vt_wire_get_u32(o);
        if (!upgr_count_ok(o, n)) {
            return;
        }
        for (uint32_t j = 0; j < n && !o->error; j++) {
            struct upgr_key k = {0};
            bool known = upgr_get_key(o, &k.key);
            k.has_note = vt_wire_get_str(o, &k.note);
            k.flags = vt_wire_get_u32(o);
            k.has_cmd = vt_wire_get_str(o, &k.cmd);
            k.has_table = known && has_name;
            k.table = name;
            upgr_keys_push(list, k);
        }
    }
}

// upgrade_find_key.
static const struct upgr_key *upgr_find_key(const struct upgr_keys *list, str table, platform_key_code key) {
    for (size_t i = 0; i < list->len; i++) {
        const struct upgr_key *k = &list->items[i];
        if (k->key == key && k->has_table && str_eq(k->table, table)) {
            return k;
        }
    }
    return nullptr;
}

static bool upgr_same_text(bool has_a, str a, bool has_b, str b) {
    return has_a == has_b && (!has_a || str_eq(a, b));
}

static bool upgr_same_binding(const struct upgr_key *a, const struct upgr_key *b) {
    return upgr_same_text(a->has_cmd, a->cmd, b->has_cmd, b->cmd) &&
           upgr_same_text(a->has_note, a->note, b->has_note, b->note) &&
           (a->flags & UPGR_KEY_REPEAT) == (b->flags & UPGR_KEY_REPEAT);
}

// upgrade_is_default: is a carried binding, as parsed, the same as this build's default?
static bool upgr_is_default(const struct sessions_core *core, const struct upgr_key *k,
                            const struct sessions_action *action) {
    const struct sessions_binding *d = sessions_key_bindings_get_default(core, k->table, k->key);
    if (d == nullptr) {
        return false;
    }
    struct buf da;
    struct buf ka;
    buf_init(&da, core->a);
    buf_init(&ka, core->a);
    sessions_upgrade_action_text(core->a, &d->action, &da);
    sessions_upgrade_action_text(core->a, action, &ka);
    bool same = str_eq(buf_str(&da), buf_str(&ka)) &&
                upgr_same_text(d->has_note, buf_str(&d->note), k->has_note, k->note) &&
                d->repeat == ((k->flags & UPGR_KEY_REPEAT) != 0);
    buf_drop(&da);
    buf_drop(&ka);
    return same;
}

// Binds table's key to a copy of binding d (a default).
static void upgr_add_default(struct sessions_core *core, str table, const struct sessions_binding *d) {
    struct sessions_action action;
    sessions_action_clone(core->a, &action, &d->action);
    struct buf note;
    buf_init(&note, core->a);
    buf_put(&note, buf_str(&d->note));
    str n = buf_str(&note);
    bool has_note = d->has_note;
    platform_key_code key = d->key;
    bool repeat = d->repeat;
    sessions_key_bindings_add(core, table, key, has_note ? &n : nullptr, repeat, &action);
    buf_drop(&note);
}

// upgrade_take_default: bind the key to this build's default for it, if it has one.
static void upgr_take_default(struct sessions_core *core, str table, platform_key_code key) {
    const struct sessions_binding *d = sessions_key_bindings_get_default(core, table, key);
    if (d != nullptr) {
        upgr_add_default(core, table, d);
    }
}

// Takes out every binding of this build's own.
static void upgr_remove_own_keys(struct sessions_core *core) {
    struct platform_buf_list names;
    platform_buf_list_init(&names, core->a);
    platform_key_code *keys = nullptr;
    size_t nkeys = 0;
    size_t cap = 0;
    const struct vt_map *tables = &core->bindings->tables;
    for (size_t i = 0; i < vt_map_count(tables); i++) {
        const struct sessions_key_table_entry *te = vt_map_at(tables, i);
        for (size_t j = 0; j < vt_map_count(&te->table->bindings); j++) {
            const struct sessions_binding *b = vt_map_at(&te->table->bindings, j);
            if (nkeys == cap) {
                size_t next = cap == 0 ? 64 : upgr_times(cap, 2);
                keys = keys == nullptr ? ALLOC(core->a, platform_key_code, next)
                                       : ALLOC_RESIZE(core->a, keys, cap, next);
                cap = next;
            }
            keys[nkeys] = b->key;
            nkeys++;
            platform_buf_list_push(&names, te->name);
        }
    }
    for (size_t i = 0; i < nkeys; i++) {
        sessions_key_bindings_remove(core, buf_str(&names.items[i]), keys[i]);
    }
    if (keys != nullptr) {
        ALLOC_DROP(core->a, keys, cap);
    }
    platform_buf_list_drop(&names);
}

// One carried binding put in; untouched: still the old build's default.
static void upgr_restore_key(struct sessions_core *core, const struct upgr_key *k, bool untouched) {
    struct sessions_action action;
    struct error e;
    if (upgr_action_from_text(core, k->cmd, &action, &e) != status_ok) {
        // A command this build no longer has: the old build's default for the key becomes this
        // build's, as it would had it parsed.
        str why = error_text(&e);
        sessions_log_debug("upgrade_restore_keys: %.*s: %.*s", (int)k->table.len, k->table.ptr, (int)why.len,
                           why.ptr);
        if (untouched) {
            upgr_take_default(core, k->table, k->key);
        }
        return;
    }
    if (!untouched) {
        untouched = upgr_is_default(core, k, &action);
    }
    bool repeat = (k->flags & UPGR_KEY_REPEAT) != 0;
    sessions_key_bindings_add(core, k->table, k->key, k->has_note ? &k->note : nullptr, repeat, &action);
    if (untouched) {
        sessions_key_bindings_reset(core, k->table, k->key);
    }
}

enum status sessions_upgrade_restore_keys(struct sessions_core *core, struct vt_wire_reader *r,
                                          struct error *err) {
    upgr_remove_own_keys(core);
    struct vt_wire_reader o = vt_wire_get_obj(r);
    struct upgr_keys keys = {.a = core->a};
    struct upgr_keys old = {.a = core->a};
    upgr_read_key_tables(&o, &keys);
    bool defaults = vt_wire_left(&o) != 0;
    if (defaults) {
        upgr_read_key_tables(&o, &old);
    }
    if (o.error) {
        upgr_keys_drop(&keys);
        upgr_keys_drop(&old);
        return upgr_fail(r, err, STR("the key bindings don't read"));
    }
    for (size_t i = 0; i < keys.len; i++) {
        const struct upgr_key *k = &keys.items[i];
        if (!k->has_table || !k->has_cmd) {
            continue;
        }
        const struct upgr_key *d = defaults ? upgr_find_key(&old, k->table, k->key) : nullptr;
        upgr_restore_key(core, k, d != nullptr && upgr_same_binding(d, k));
    }
    if (defaults) {
        // A default new in this build is added unless the old server had it and it was unbound.
        const struct vt_map *tables = &core->bindings->tables;
        for (size_t i = 0; i < vt_map_count(tables); i++) {
            const struct sessions_key_table_entry *te = vt_map_at(tables, i);
            for (size_t j = 0; j < vt_map_count(&te->table->defaults); j++) {
                const struct sessions_binding *d = vt_map_at(&te->table->defaults, j);
                if (upgr_find_key(&keys, te->name, d->key) == nullptr &&
                    upgr_find_key(&old, te->name, d->key) == nullptr) {
                    upgr_add_default(core, te->name, d);
                }
            }
        }
    }
    upgr_keys_drop(&keys);
    upgr_keys_drop(&old);
    return status_ok;
}

// --- screens --------------------------------------------------------------------------------------

void sessions_upgrade_tabs_bits(const bool *tabs, size_t ntabs, uint32_t sx, struct buf *out) {
    size_t nbytes = upgr_plus((size_t)sx, 7) / 8;
    for (size_t i = 0; i < nbytes; i++) {
        uint8_t byte = 0;
        for (unsigned bit = 0; bit < 8U; bit++) {
            size_t x = upgr_plus(upgr_times(i, 8), (size_t)bit);
            if (x < ntabs && x < (size_t)sx && tabs[x]) {
                byte |= (uint8_t)(1U << bit);
            }
        }
        buf_put_byte(out, (char)byte);
    }
}

void sessions_upgrade_tabs_from_bits(str bits, uint32_t sx, bool *out) {
    for (size_t x = 0; x < (size_t)sx; x++) {
        size_t at = x / 8;
        out[x] = at < bits.len && (((uint32_t)(uint8_t)bits.ptr[at] >> (unsigned)(x % 8)) & 1U) != 0;
    }
}

uint32_t sessions_upgrade_status_raw(struct platform_exit_status s) {
    switch (s.kind) {
    case platform_exit_code:
        return ((uint32_t)s.code & 0xffU) << 8U;
    case platform_exit_signal:
        return (uint32_t)s.code & 0x7fu;
    }
    return 0;
}

struct platform_exit_status sessions_upgrade_status_from_raw(uint32_t raw) {
    if ((raw & 0x7fu) == 0) {
        return (struct platform_exit_status){platform_exit_code, (int32_t)((raw >> 8U) & 0xffU)};
    }
    return (struct platform_exit_status){platform_exit_signal, (int32_t)(raw & 0x7fu)};
}

void sessions_upgrade_save_palette(struct buf *w, const struct vt_colour_palette *p) {
    vt_wire_put_u32(w, (uint32_t)p->fg);
    vt_wire_put_u32(w, (uint32_t)p->bg);
    struct buf bytes;
    buf_init(&bytes, w->a);
    if (p->palette != nullptr) {
        for (size_t i = 0; i < 256; i++) {
            uint32_t c = (uint32_t)p->palette[i];
            buf_put_byte(&bytes, (char)(c & 0xffu));
            buf_put_byte(&bytes, (char)((c >> 8U) & 0xffU));
            buf_put_byte(&bytes, (char)((c >> 16U) & 0xffU));
            buf_put_byte(&bytes, (char)((c >> 24U) & 0xffU));
        }
    }
    vt_wire_put_data(w, buf_str(&bytes));
    buf_drop(&bytes);
}

enum status sessions_upgrade_restore_palette(struct vt_wire_reader *r, struct vt_colour_palette *p,
                                             struct error *err) {
    int32_t fg = (int32_t)vt_wire_get_u32(r);
    int32_t bg = (int32_t)vt_wire_get_u32(r);
    str data = vt_wire_get_data(r);
    if (r->error) {
        return upgr_fail(r, err, STR("its palette doesn't read"));
    }
    p->fg = fg;
    p->bg = bg;
    if (data.len == upgr_times(256, 4)) {
        if (p->palette == nullptr) {
            p->palette = ALLOC(p->a, int32_t, 256);
        }
        for (size_t i = 0; i < 256; i++) {
            size_t at = upgr_times(i, 4);
            uint32_t c = (uint32_t)(uint8_t)data.ptr[at] | ((uint32_t)(uint8_t)data.ptr[upgr_plus(at, 1)] << 8U) |
                         ((uint32_t)(uint8_t)data.ptr[upgr_plus(at, 2)] << 16U) |
                         ((uint32_t)(uint8_t)data.ptr[upgr_plus(at, 3)] << 24U);
            p->palette[i] = (int32_t)c;
        }
    }
    return status_ok;
}

static void upgr_put_grid(struct buf *o, const struct vt_grid *gd, const struct vt_hyperlinks *hl) {
    struct buf g;
    buf_init(&g, o->a);
    vt_grid_upgrade_save(gd, hl, &g);
    vt_wire_put_obj(o, &g);
    buf_drop(&g);
}

void sessions_upgrade_save_screen(struct buf *w, const struct vt_screen *s) {
    struct buf o;
    buf_init(&o, w->a);
    upgr_put_buf(&o, &s->title, true);
    upgr_put_buf(&o, &s->path, s->has_path);
    upgr_put_grid(&o, &s->grid, s->hyperlinks);
    vt_wire_put_u32(&o, s->saved_grid != nullptr ? 1u : 0u);
    if (s->saved_grid != nullptr) {
        upgr_put_grid(&o, s->saved_grid, s->hyperlinks);
    }
    vt_wire_put_u32(&o, s->cx);
    vt_wire_put_u32(&o, s->cy);
    vt_wire_put_u32(&o, (uint32_t)s->cstyle);
    vt_wire_put_u32(&o, (uint32_t)s->default_cstyle);
    vt_wire_put_u32(&o, (uint32_t)s->ccolour);
    vt_wire_put_u32(&o, (uint32_t)s->default_ccolour);
    vt_wire_put_u32(&o, s->rupper);
    vt_wire_put_u32(&o, s->rlower);
    vt_wire_put_u32(&o, s->mode);
    vt_wire_put_u32(&o, s->default_mode);
    vt_wire_put_u32(&o, s->saved_cx);
    vt_wire_put_u32(&o, s->saved_cy);
    vt_wire_put_cell(&o, s->hyperlinks, &s->saved_cell);
    vt_wire_put_u32(&o, (uint32_t)s->saved_flags);
    struct buf bits;
    buf_init(&bits, w->a);
    sessions_upgrade_tabs_bits(s->tabs, s->ntabs, s->grid.sx, &bits);
    vt_wire_put_data(&o, buf_str(&bits));
    buf_drop(&bits);
    struct buf ids;
    struct buf images;
    struct buf pixels;
    buf_init(&ids, w->a);
    buf_init(&images, w->a);
    buf_init(&pixels, w->a);
    vt_images_upgrade_save(&s->images, &ids, &images);
    vt_images_upgrade_save_pixels(&s->images, &pixels);
    vt_wire_put_obj(&o, &images);
    vt_wire_put_obj(&o, &pixels);
    vt_wire_put_obj(&o, &ids);
    buf_drop(&ids);
    buf_drop(&images);
    buf_drop(&pixels);
    vt_wire_put_obj(w, &o);
    buf_drop(&o);
}

// A grid from its object into gd; false fails o.
static bool upgr_get_grid(struct vt_wire_reader *o, struct vt_screen *s, struct vt_grid *gd) {
    str data = vt_wire_get_data(o);
    if (o->error) {
        return false;
    }
    struct vt_wire_reader g = vt_wire_reader_init(data);
    if (!vt_grid_upgrade_restore(&g, s->hyperlinks, s->a, gd)) {
        o->error = true;
        return false;
    }
    return true;
}

enum status sessions_upgrade_restore_screen(struct vt_wire_reader *r, struct vt_screen *s,
                                            struct error *err) {
    struct vt_wire_reader o = vt_wire_get_obj(r);
    str title;
    str path;
    bool has_title = vt_wire_get_str(&o, &title);
    bool has_path = vt_wire_get_str(&o, &path);
    struct vt_grid grid;
    if (!upgr_get_grid(&o, s, &grid)) {
        return upgr_fail(r, err, STR("its grid doesn't read"));
    }
    vt_grid_drop(&s->grid);
    s->grid = grid;
    if (vt_wire_get_u32(&o) != 0) {
        struct vt_grid *saved = ALLOC(s->a, struct vt_grid, 1);
        if (!upgr_get_grid(&o, s, saved)) {
            ALLOC_DROP(s->a, saved, 1);
            return upgr_fail(r, err, STR("its alternate screen's grid doesn't read"));
        }
        if (s->saved_grid != nullptr) {
            vt_grid_drop(s->saved_grid);
            ALLOC_DROP(s->a, s->saved_grid, 1);
        }
        s->saved_grid = saved;
    }
    if (has_title) {
        (void)vt_screen_set_title(s, title);
    }
    if (has_path) {
        vt_screen_set_path(s, path);
    }
    s->cx = vt_wire_get_u32(&o);
    s->cy = vt_wire_get_u32(&o);
    s->cstyle = (int32_t)vt_wire_get_u32(&o);
    s->default_cstyle = (int32_t)vt_wire_get_u32(&o);
    s->ccolour = (int32_t)vt_wire_get_u32(&o);
    s->default_ccolour = (int32_t)vt_wire_get_u32(&o);
    s->rupper = vt_wire_get_u32(&o);
    s->rlower = vt_wire_get_u32(&o);
    s->mode = vt_wire_get_u32(&o);
    s->default_mode = vt_wire_get_u32(&o);
    s->saved_cx = vt_wire_get_u32(&o);
    s->saved_cy = vt_wire_get_u32(&o);
    vt_wire_get_cell(&o, s->hyperlinks, &s->saved_cell);
    if (o.error) {
        return upgr_fail(r, err, STR("its saved cell doesn't read"));
    }
    s->saved_flags = (int32_t)vt_wire_get_u32(&o);
    str bits = vt_wire_get_data(&o);
    if (s->tabs != nullptr) {
        ALLOC_DROP(s->a, s->tabs, s->ntabs);
    }
    s->ntabs = s->grid.sx;
    s->tabs = s->ntabs == 0 ? nullptr : ALLOC(s->a, bool, s->ntabs);
    if (s->tabs != nullptr) {
        sessions_upgrade_tabs_from_bits(bits, s->grid.sx, s->tabs);
    }
    // A build before images were carried sent none, and one before the virtual images' pixels no
    // pixels.
    struct vt_image_slot *slots = nullptr;
    size_t nslots = 0;
    if (vt_wire_left(&o) != 0) {
        nslots = vt_images_upgrade_restore(&s->images, &o, &slots);
    }
    if (vt_wire_left(&o) != 0) {
        vt_images_upgrade_restore_pixels(&s->images, &o);
    }
    if (vt_wire_left(&o) != 0) {
        vt_images_upgrade_restore_ids(&s->images, &o, slots, nslots);
    }
    if (slots != nullptr) {
        ALLOC_DROP(s->a, slots, nslots);
    }
    if (o.error) {
        return upgr_fail(r, err, STR("its images or tab stops don't read"));
    }
    if (s->cx > s->grid.sx || s->cy >= s->grid.sy || s->rlower >= s->grid.sy || s->rupper > s->rlower) {
        r->error = true;
        error_set(err, "its cursor %u,%u or region %u-%u is outside its %ux%u grid", s->cx, s->cy, s->rupper,
                  s->rlower, s->grid.sx, s->grid.sy);
        return status_failed;
    }
    return status_ok;
}

// --- layouts --------------------------------------------------------------------------------------

void sessions_upgrade_save_layout(struct buf *w, const struct sessions_layout *l, sessions_cell_id lc) {
    const struct sessions_layout_cell *c = sessions_layout_get(l, lc);
    vt_wire_put_u32(w, (uint32_t)c->kind);
    vt_wire_put_u32(w, c->sx);
    vt_wire_put_u32(w, c->sy);
    vt_wire_put_u32(w, c->xoff);
    vt_wire_put_u32(w, c->yoff);
    vt_wire_put_u32(w, c->has_pane ? c->pane : UINT32_MAX);
    vt_wire_put_u32(w, (uint32_t)c->ncells);
    for (size_t i = 0; i < c->ncells; i++) {
        sessions_upgrade_save_layout(w, l, c->cells[i]);
    }
}

enum status sessions_upgrade_restore_layout(struct sessions_core *core, struct vt_wire_reader *r,
                                            uint32_t tab, sessions_cell_id parent, uint32_t depth,
                                            sessions_cell_id *out, struct error *err) {
    uint32_t kind = vt_wire_get_u32(r);
    uint32_t sx = vt_wire_get_u32(r);
    uint32_t sy = vt_wire_get_u32(r);
    uint32_t xoff = vt_wire_get_u32(r);
    uint32_t yoff = vt_wire_get_u32(r);
    uint32_t id = vt_wire_get_u32(r);
    uint32_t n = vt_wire_get_u32(r);
    struct sessions_tab *t = sessions_core_tab(core, tab);
    if (r->error || depth > 100 || kind > (uint32_t)SESSIONS_LAYOUT_PANE || t == nullptr) {
        return upgr_fail(r, err, STR("a cell doesn't read"));
    }
    sessions_cell_id lc = sessions_layout_create(&t->layout, parent);
    sessions_layout_set_size(core, tab, lc, sx, sy, xoff, yoff);
    if (kind == (uint32_t)SESSIONS_LAYOUT_PANE) {
        const struct sessions_pane *wp = sessions_core_pane(core, id);
        if (n != 0 || wp == nullptr || wp->tab != tab || wp->layout_cell != SESSIONS_NO_CELL) {
            return upgr_fail(r, err, STR("a cell names a pane that isn't this tab's or is placed twice"));
        }
        sessions_layout_make_leaf(core, tab, lc, id);
        *out = lc;
        return status_ok;
    }
    sessions_layout_make_node(core, tab, lc, (enum sessions_layout_type)kind);
    if (n == 0 || !upgr_count_ok(r, n)) {
        return upgr_fail(r, err, STR("a cell has no children"));
    }
    for (uint32_t i = 0; i < n; i++) {
        sessions_cell_id child;
        if (sessions_upgrade_restore_layout(core, r, tab, lc, depth + 1, &child, err) != status_ok) {
            return status_failed;
        }
        sessions_layout_append(&t->layout, lc, child);
    }
    *out = lc;
    return status_ok;
}

// --- clients --------------------------------------------------------------------------------------

void sessions_client_record_init(struct sessions_client_record *rec, struct allocator *a) {
    *rec = (struct sessions_client_record){.session = UINT32_MAX, .last_session = UINT32_MAX, .fg = -1, .bg = -1};
    buf_init(&rec->peer, a);
    buf_init(&rec->tty, a);
    buf_init(&rec->term_name, a);
    buf_init(&rec->term_type, a);
    buf_init(&rec->ttyname, a);
    buf_init(&rec->cwd, a);
    platform_buf_list_init(&rec->term_caps, a);
    rec->environment = sessions_environment_new(a);
}

void sessions_client_record_drop(struct sessions_client_record *rec) {
    struct allocator *a = rec->peer.a;
    buf_drop(&rec->peer);
    buf_drop(&rec->tty);
    buf_drop(&rec->term_name);
    buf_drop(&rec->term_type);
    buf_drop(&rec->ttyname);
    buf_drop(&rec->cwd);
    platform_buf_list_drop(&rec->term_caps);
    if (rec->environment != nullptr) {
        sessions_environment_free(a, rec->environment);
    }
    rec->environment = nullptr;
}

void sessions_client_record_write(const struct sessions_client_record *rec, struct buf *o) {
#ifdef _WIN32
    vt_wire_put_data(o, buf_str(&rec->peer));
    vt_wire_put_u32(o, rec->has_tty ? 1u : 0u);
    if (rec->has_tty) {
        vt_wire_put_data(o, buf_str(&rec->tty));
    }
#else
    vt_wire_put_u32(o, rec->peer_fd);
    vt_wire_put_u32(o, rec->has_tty_fd ? 1u : 0u);
    if (rec->has_tty_fd) {
        vt_wire_put_u32(o, rec->tty_fd);
    }
    vt_wire_put_u32(o, rec->has_out_fd ? 1u : 0u);
    if (rec->has_out_fd) {
        vt_wire_put_u32(o, rec->out_fd);
    }
#endif
    vt_wire_put_u64(o, rec->flags);
    vt_wire_put_u32(o, rec->pid);
    upgr_put_buf(o, &rec->term_name, rec->has_term_name);
    vt_wire_put_u32(o, rec->term_features);
    upgr_put_buf(o, &rec->term_type, rec->has_term_type);
    vt_wire_put_u32(o, (uint32_t)rec->term_caps.len);
    for (size_t i = 0; i < rec->term_caps.len; i++) {
        upgr_put_buf(o, &rec->term_caps.items[i], true);
    }
    upgr_put_buf(o, &rec->ttyname, rec->has_ttyname);
    upgr_put_buf(o, &rec->cwd, rec->has_cwd);
    sessions_upgrade_save_environ(o, rec->environment);
    sessions_wire_put_time(o, rec->has_created, rec->created);
    sessions_wire_put_time(o, rec->has_activity, rec->activity);
    vt_wire_put_u32(o, rec->sx);
    vt_wire_put_u32(o, rec->sy);
    vt_wire_put_u32(o, rec->xpixel);
    vt_wire_put_u32(o, rec->ypixel);
    vt_wire_put_u32(o, rec->theme);
    vt_wire_put_u32(o, rec->session);
    vt_wire_put_u32(o, rec->last_session);
    vt_wire_put_u32(o, rec->pause_age);
    // Control mode's own record would follow: no control clients in the world.
    vt_wire_put_u32(o, rec->has_control ? 1u : 0u);
    // Written one up so an older writer's zero reads as unknown.
    vt_wire_put_u32(o, (uint32_t)rec->fg + 1u);
    vt_wire_put_u32(o, (uint32_t)rec->bg + 1u);
    vt_wire_put_u32(o, rec->id);
}

static void upgr_get_buf(struct vt_wire_reader *r, struct buf *b, bool *has) {
    str s;
    *has = vt_wire_get_str(r, &s);
    buf_clear(b);
    if (*has) {
        buf_put(b, s);
    }
}

bool sessions_client_record_read(struct vt_wire_reader *o, struct sessions_client_record *rec) {
#ifdef _WIN32
    buf_put(&rec->peer, vt_wire_get_data(o));
    rec->has_tty = vt_wire_get_u32(o) != 0;
    if (rec->has_tty) {
        buf_put(&rec->tty, vt_wire_get_data(o));
    }
#else
    rec->peer_fd = vt_wire_get_u32(o);
    rec->has_tty_fd = vt_wire_get_u32(o) != 0;
    if (rec->has_tty_fd) {
        rec->tty_fd = vt_wire_get_u32(o);
    }
    rec->has_out_fd = vt_wire_get_u32(o) != 0;
    if (rec->has_out_fd) {
        rec->out_fd = vt_wire_get_u32(o);
    }
#endif
    rec->flags = vt_wire_get_u64(o);
    rec->pid = vt_wire_get_u32(o);
    upgr_get_buf(o, &rec->term_name, &rec->has_term_name);
    rec->term_features = vt_wire_get_u32(o);
    upgr_get_buf(o, &rec->term_type, &rec->has_term_type);
    uint32_t ncaps = vt_wire_get_u32(o);
    if (!upgr_count_ok(o, ncaps)) {
        return false;
    }
    for (uint32_t i = 0; i < ncaps && !o->error; i++) {
        str cap = STR("");
        (void)vt_wire_get_str(o, &cap);
        platform_buf_list_push(&rec->term_caps, cap);
    }
    upgr_get_buf(o, &rec->ttyname, &rec->has_ttyname);
    upgr_get_buf(o, &rec->cwd, &rec->has_cwd);
    struct vt_wire_reader env = vt_wire_get_obj(o);
    uint32_t n = vt_wire_get_u32(&env);
    if (!upgr_read_entries(&env, n, rec->environment)) {
        o->error = true;
        return false;
    }
    rec->has_created = sessions_wire_get_time(o, &rec->created);
    rec->has_activity = sessions_wire_get_time(o, &rec->activity);
    rec->sx = vt_wire_get_u32(o);
    rec->sy = vt_wire_get_u32(o);
    rec->xpixel = vt_wire_get_u32(o);
    rec->ypixel = vt_wire_get_u32(o);
    rec->theme = vt_wire_get_u32(o);
    rec->session = vt_wire_get_u32(o);
    rec->last_session = vt_wire_get_u32(o);
    rec->pause_age = vt_wire_get_u32(o);
    if (vt_wire_get_u32(o) != 0) {
        // Control mode is not in the world: a control client's record can't be read past, so the
        // move fails rather than misread what follows.
        o->error = true;
        return false;
    }
    rec->fg = (int32_t)(vt_wire_get_u32(o) - 1u);
    rec->bg = (int32_t)(vt_wire_get_u32(o) - 1u);
    rec->id = vt_wire_get_u32(o);
    return !o->error;
}

bool sessions_upgrade_skip_panel(struct vt_wire_reader *o) {
    if (vt_wire_left(o) == 0 || vt_wire_get_u32(o) == 0) {
        return !o->error;
    }
    // Source pane, tabs, top, choice, focused; the generation and the title.
    for (size_t i = 0; i < 5; i++) {
        (void)vt_wire_get_u32(o);
    }
    str s;
    (void)vt_wire_get_str(o, &s);
    (void)vt_wire_get_str(o, &s);
    uint32_t count = vt_wire_get_u32(o);
    if (!upgr_count_ok(o, count)) {
        return false;
    }
    for (uint32_t i = 0; i < count && !o->error; i++) {
        (void)vt_wire_get_str(o, &s);
        if (vt_wire_get_u32(o) != 0) {
            platform_key_code key;
            (void)upgr_get_key(o, &key);
        }
        (void)vt_wire_get_str(o, &s);
        (void)vt_wire_get_str(o, &s);
    }
    return !o->error;
}

// enum client_theme's numbers as the record carries them.
static uint32_t upgr_theme_number(enum vt_theme t) {
    switch (t) {
    case VT_THEME_UNKNOWN:
        return 0;
    case VT_THEME_LIGHT:
        return 1;
    case VT_THEME_DARK:
        return 2;
    }
    return 0;
}

static enum vt_theme upgr_theme_from_number(uint32_t n) {
    if (n == 1) {
        return VT_THEME_LIGHT;
    }
    if (n == 2) {
        return VT_THEME_DARK;
    }
    return VT_THEME_UNKNOWN;
}

// The new build's process, opened to copy handles into.
STATUS static enum status upgr_child(const struct sessions_core *core, struct platform_process *child, struct error *err) {
    const struct sessions_handover_child *c = &core->restore->handover.child;
    if (!c->has_pid) {
        error_set(err, "no new build to hand over to");
        return status_failed;
    }
    if (platform_process_open(c->pid, child, err) != status_ok) {
        return UPGR_PREFIX(err, "can't open process %u", c->pid);
    }
    return status_ok;
}

#ifndef _WIN32
// A descriptor number as the platform describes it ("7").
static bool upgr_fd_number(str s, uint32_t *fd) {
    if (s.len == 0) {
        return false;
    }
    uint64_t v = 0;
    for (size_t i = 0; i < s.len; i++) {
        char ch = s.ptr[i];
        if (ch < '0' || ch > '9' || ckd_mul(&v, v, 10u) || ckd_add(&v, v, (uint64_t)(ch - '0')) || v > UINT32_MAX) {
            return false;
        }
    }
    *fd = (uint32_t)v;
    return true;
}
#endif

enum status sessions_upgrade_client_record(struct sessions_core *core, uint32_t client,
                                           struct sessions_client_record *rec, struct error *err) {
    struct sessions_client *c = sessions_core_client(core, client);
    if (c == nullptr || !c->has_peer) {
        error_set(err, "client %u has no connection", client);
        return status_failed;
    }
    const struct sessions_handover_child *child = &core->restore->handover.child;
    if (!child->has_pid) {
        error_set(err, "no new build to hand over to");
        return status_failed;
    }
    // This build stops reading it first: what the client sends from here is the new build's, and
    // no read may be pending when this process ends (it would reset the connection).
    platform_connection_stop_reading(c->peer.conn);
    struct buf exported;
    buf_init(&exported, core->a);
    if (platform_connection_export(c->peer.conn, child->pid, &exported, err) != status_ok) {
        str why = error_text(err);
        sessions_log_debug("client %u: can't export: %.*s", client, (int)why.len, why.ptr);
        buf_drop(&exported);
        return status_failed;
    }
#ifdef _WIN32
    buf_put(&rec->peer, buf_str(&exported));
#else
    if (!upgr_fd_number(buf_str(&exported), &rec->peer_fd)) {
        buf_drop(&exported);
        error_set(err, "client %u's connection isn't a descriptor", client);
        return status_failed;
    }
#endif
    buf_drop(&exported);
    // The C kept a client's terminal on a descriptor of its own; here every client's terminal
    // rides its connection, so a terminal client says so with CLIENT_TERMINAL among its flags.
    uint64_t flags = c->flags & UPGR_CLIENT_FLAGS;
    if (sessions_client_has(c, SESSIONS_CLIENT_TERMINAL) && !sessions_client_has(c, SESSIONS_CLIENT_CELLS)) {
        flags |= SESSIONS_CLIENT_TERMINAL;
    }
    rec->flags = flags;
    rec->pid = c->has_pid ? c->pid : 0;
    rec->has_term_name = c->term_name.len != 0;
    buf_put(&rec->term_name, buf_str(&c->term_name));
    rec->term_features = (uint32_t)c->term_features;
    if (c->tty != nullptr) {
        rec->has_term_type = c->tty->term_type.len != 0;
        buf_put(&rec->term_type, buf_str(&c->tty->term_type));
        rec->sx = c->tty->sx;
        rec->sy = c->tty->sy;
        rec->xpixel = c->tty->xpixel;
        rec->ypixel = c->tty->ypixel;
        rec->fg = c->tty->fg;
        rec->bg = c->tty->bg;
    }
    for (size_t i = 0; i < c->term_caps.len; i++) {
        platform_buf_list_push(&rec->term_caps, buf_str(&c->term_caps.items[i]));
    }
    rec->has_ttyname = c->ttyname.len != 0;
    buf_put(&rec->ttyname, buf_str(&c->ttyname));
    rec->has_cwd = c->has_cwd;
    buf_put(&rec->cwd, buf_str(&c->cwd));
    if (c->environment != nullptr) {
        sessions_environment_copy_into(c->environment, rec->environment);
    }
    rec->has_created = true;
    rec->created = c->creation_time;
    rec->has_activity = true;
    rec->activity = c->activity_wall;
    rec->theme = upgr_theme_number(c->theme);
    rec->session = c->has_session ? c->session : UINT32_MAX;
    rec->last_session = c->has_last_session ? c->last_session : UINT32_MAX;
    rec->pause_age = 0;
    rec->has_control = false;
    rec->id = client;
#ifndef _WIN32
    sessions_handover_keep_fd(core->a, &core->restore->handover, (int32_t)rec->peer_fd);
#endif
    return status_ok;
}

// The record's connection, the new build's own copy, taken over.
STATUS static enum status upgr_import_connection(const struct sessions_client_record *rec,
                                                 struct platform_connection **conn, struct error *err) {
#ifdef _WIN32
    return platform_connection_import(buf_str(&rec->peer), conn, err);
#else
    struct buf n;
    buf_init(&n, rec->peer.a);
    buf_format(&n, "%u", rec->peer_fd);
    enum status st = platform_connection_import(buf_str(&n), conn, err);
    buf_drop(&n);
    return st;
#endif
}

// A terminal the record carries on a descriptor of its own: taken so it closes with the record's
// other copies; nothing reads it.
static void upgr_close_own_terminal(const struct sessions_client_record *rec) {
    struct platform_connection *t = nullptr;
    struct error e;
#ifdef _WIN32
    if (rec->has_tty && platform_connection_import(buf_str(&rec->tty), &t, &e) == status_ok) {
        platform_connection_close(t);
        platform_connection_free(t);
    }
#else
    uint32_t fds[2] = {rec->tty_fd, rec->out_fd};
    bool has[2] = {rec->has_tty_fd, rec->has_out_fd};
    struct buf n;
    buf_init(&n, rec->peer.a);
    for (size_t i = 0; i < 2; i++) {
        if (!has[i]) {
            continue;
        }
        buf_clear(&n);
        buf_format(&n, "%u", fds[i]);
        if (platform_connection_import(buf_str(&n), &t, &e) == status_ok) {
            platform_connection_close(t);
            platform_connection_free(t);
        }
    }
    buf_drop(&n);
#endif
}

// The client's fields from its record.
static void upgr_client_fields(struct sessions_core *core, struct sessions_client *c,
                               const struct sessions_client_record *rec) {
    c->flags |= rec->flags & ~SESSIONS_CLIENT_TERMINAL;
    if ((rec->flags & SESSIONS_CLIENT_TOOL) == 0) {
        c->flags |= SESSIONS_CLIENT_IDENTIFIED;
    }
    c->has_pid = rec->pid != 0;
    c->pid = rec->pid;
    buf_clear(&c->term_name);
    buf_put(&c->term_name, rec->has_term_name ? buf_str(&rec->term_name) : STR("unknown"));
    c->term_features = (int32_t)rec->term_features;
    platform_buf_list_drop(&c->term_caps);
    platform_buf_list_init(&c->term_caps, core->a);
    for (size_t i = 0; i < rec->term_caps.len; i++) {
        platform_buf_list_push(&c->term_caps, buf_str(&rec->term_caps.items[i]));
    }
    buf_clear(&c->ttyname);
    buf_put(&c->ttyname, buf_str(&rec->ttyname));
    buf_clear(&c->cwd);
    c->has_cwd = true;
    if (rec->has_cwd) {
        buf_put(&c->cwd, buf_str(&rec->cwd));
    } else if (!sessions_find_home(&c->cwd)) {
        buf_put(&c->cwd, STR("/"));
    }
    if (c->environment != nullptr) {
        sessions_environment_copy_into(rec->environment, c->environment);
    }
    if (rec->has_created) {
        c->creation_time = rec->created;
    }
    if (rec->has_activity) {
        c->activity_wall = rec->activity;
        int64_t now = platform_unix_ns();
        int64_t ago = now > rec->activity ? (now - rec->activity) / UPGR_NS_PER_MS : 0;
        uint64_t mono = platform_timer_ms();
        if ((uint64_t)ago <= mono) {
            c->activity_time = mono - (uint64_t)ago;
            c->last_activity_time = c->activity_time;
        }
    }
    c->theme = upgr_theme_from_number(rec->theme);
}

enum status sessions_upgrade_client_from_record(struct sessions_core *core, const struct sessions_client_record *rec,
                                                uint32_t *client, struct error *err) {
    struct platform_connection *conn = nullptr;
    if (upgr_import_connection(rec, &conn, err) != status_ok) {
        return UPGR_PREFIX(err, "can't take over client %u's connection", rec->pid);
    }
    bool own_terminal = rec->has_tty || rec->has_tty_fd || rec->has_out_fd;
    if (own_terminal) {
        upgr_close_own_terminal(rec);
        if (rec->session != UINT32_MAX) {
            platform_connection_close(conn);
            platform_connection_free(conn);
            error_set(err,
                      "client %u is attached with a terminal on a descriptor of its own (a plain attach), which the "
                      "world can't carry",
                      rec->pid);
            return status_failed;
        }
    }
    uint32_t c = sessions_client_create(core, conn);
    if (rec->id != 0) {
        sessions_client_set_id(core, c, rec->id);
        c = rec->id;
    }
    struct sessions_client *cl = sessions_core_client(core, c);
    upgr_client_fields(core, cl, rec);
    sessions_client_set_name(core, c);
    if ((rec->flags & SESSIONS_CLIENT_CELLS) != 0) {
        // A window: its tty at the size it had, showing what the old build drew.
        sessions_client_window_tty(core, c);
        sessions_tty_set_size(core, c, rec->sx, rec->sy, rec->xpixel, rec->ypixel);
    } else if ((rec->flags & SESSIONS_CLIENT_TERMINAL) != 0) {
        if (sessions_tty_init(core, c, err) != status_ok) {
            sessions_client_lost(core, c);
            return status_failed;
        }
        sessions_tty_set_size(core, c, rec->sx, rec->sy, rec->xpixel, rec->ypixel);
        cl = sessions_core_client(core, c);
        cl->flags |= SESSIONS_CLIENT_TERMINAL;
        cl->has_terminal = true;
    }
    cl = sessions_core_client(core, c);
    if (cl->tty != nullptr) {
        if ((rec->flags & (SESSIONS_CLIENT_CELLS | SESSIONS_CLIENT_TERMINAL)) != 0) {
            cl->tty->flags = (int32_t)((uint32_t)cl->tty->flags | (uint32_t)SESSIONS_TTYF_INHERITED);
        }
        buf_clear(&cl->tty->term_type);
        buf_put(&cl->tty->term_type, buf_str(&rec->term_type));
        cl->tty->fg = rec->fg;
        cl->tty->bg = rec->bg;
    }
    // Read from here on, by the number the loop knows it by.
    platform_source_id source = sessions_source_encode((struct sessions_source){SESSIONS_SOURCE_CLIENT, 0, c});
    struct platform_queue *q = platform_reactor_sender(core->reactor);
    enum status st = platform_connection_start(cl->peer.conn, source, q, err);
    platform_queue_unref(q);
    if (st != status_ok) {
        sessions_client_lost(core, c);
        return UPGR_PREFIX(err, "can't read client %u", c);
    }
    *client = c;
    return status_ok;
}

// --- busy -----------------------------------------------------------------------------------------

bool sessions_upgrade_client_busy(const struct sessions_upgrade_client_facts *f, struct buf *why) {
    int nl = (int)f->name.len;
    const char *n = f->name.ptr;
    if (f->closing) {
        buf_format(why, "client %.*s is closing", nl, n);
        return true;
    }
    if (f->tool || f->silent) {
        // A tool's request: requests' part says. A connection that has sent nothing runs nothing, and
        // requests' part ends it with the tools (ORD-997).
        return false;
    }
    if (f->clipboard_asked) {
        buf_format(why, "window %.*s is asked for its clipboard", nl, n);
        return true;
    }
    if (!f->attached) {
        // One waiting on a channel, and only that, is carried.
        if (f->waits_on_channel) {
            return false;
        }
        buf_put(why, STR("a tmux command is running"));
        return true;
    }
    if (f->connecting) {
        buf_format(why, "client %.*s is connecting", nl, n);
    } else if (f->overlay != nullptr) {
        buf_format(why, "client %.*s has a %s open", nl, n, f->overlay);
    } else if (f->prompt) {
        buf_format(why, "client %.*s has a prompt open", nl, n);
    } else if (!str_eq(f->key_table, STR("root"))) {
        buf_format(why, "client %.*s is in key table %.*s", nl, n, (int)f->key_table.len, f->key_table.ptr);
    } else if (f->reading_file) {
        buf_format(why, "client %.*s is reading a file", nl, n);
    } else if (f->sending_keys) {
        buf_format(why, "client %.*s is sending keys", nl, n);
    } else {
        return false;
    }
    return true;
}

// What upgrade_busy asks of a client.
static struct sessions_upgrade_client_facts upgr_client_facts(const struct sessions_core *core, uint32_t client) {
    const struct sessions_client *c = sessions_core_client(core, client);
    if (c == nullptr) {
        return (struct sessions_upgrade_client_facts){.closing = true, .key_table = STR("root")};
    }
    str channel;
    bool cells = sessions_client_has(c, SESSIONS_CLIENT_CELLS);
    bool osc52 = c->tty != nullptr && ((uint32_t)c->tty->flags & (uint32_t)SESSIONS_TTYF_OSC52QUERY) != 0;
    bool overlay = c->overlay != nullptr && !sessions_restore_set_offer_shown_on(core, client);
    bool typed = sessions_client_has(c, SESSIONS_CLIENT_TERMINAL) && c->tty != nullptr && c->tty->input.len != 0;
    return (struct sessions_upgrade_client_facts){
        .name = buf_str(&c->name),
        .key_table = buf_str(&c->key_table),
        .overlay = !overlay ? nullptr : sessions_popup_present(core, client) ? "popup" : "menu",
        .closing = sessions_client_has(c, SESSIONS_CLIENT_DEAD | SESSIONS_CLIENT_EXIT | SESSIONS_CLIENT_SUSPENDED),
        .tool = sessions_client_has(c, SESSIONS_CLIENT_TOOL),
        .silent = sessions_client_is_silent(core, client),
        .clipboard_asked = cells && (osc52 || sessions_input_client_has_requests(core, client)),
        .attached = sessions_client_has(c, SESSIONS_CLIENT_ATTACHED),
        .waits_on_channel = sessions_channel_client_channel(core, client, &channel),
        // A tty channel waiting for its client: none, since a client's terminal rides its own
        // connection.
        .connecting = false,
        .prompt = sessions_status_prompt_active(core, client),
        .reading_file = sessions_file_open_for(core, client),
        .sending_keys = (c->has_peer && sessions_proto_decoder_pending(&c->peer.decoder)) || typed,
    };
}

// A pane's reason to hold the move, appended to why.
static bool upgr_pane_busy(const struct sessions_core *core, const struct sessions_pane *wp, struct buf *why) {
    if (!sessions_copy_upgrade_carries(core, wp->id)) {
        str mode = wp->nmodes == 0 ? STR("") : wp->modes[0]->ops->name;
        buf_format(why, "pane %%%u is in %.*s", wp->id, (int)mode.len, mode.ptr);
    } else if (wp->has_pipe) {
        buf_format(why, "pane %%%u is piped", wp->id);
    } else if (sessions_new_tab_draw_waiting(core, wp->id)) {
        buf_format(why, "pane %%%u is waiting to draw", wp->id);
    } else if ((wp->flags & SESSIONS_PANE_CLOSING) != 0) {
        buf_format(why, "pane %%%u is closing", wp->id);
    } else {
        return false;
    }
    return true;
}

bool sessions_upgrade_busy(const struct sessions_core *core, struct buf *why) {
    if (sessions_restore_set_restoring(core)) {
        buf_put(why, STR("a restore is running"));
        return true;
    }
    if (sessions_job_still_running(core)) {
        buf_put(why, STR("a command started by tmux is still running"));
        return true;
    }
    // Panes first: a client running a command is often the one asking for the status, and would
    // hide what holds the move.
    for (size_t i = 0; i < vt_map_count(&core->panes); i++) {
        const struct sessions_core_pane_entry *e = vt_map_at(&core->panes, i);
        if (upgr_pane_busy(core, e->pane, why)) {
            return true;
        }
    }
    for (size_t i = 0; i < vt_map_count(&core->clients); i++) {
        const struct sessions_core_client_entry *e = vt_map_at(&core->clients, i);
        struct sessions_upgrade_client_facts f = upgr_client_facts(core, e->id);
        if (sessions_upgrade_client_busy(&f, why)) {
            return true;
        }
    }
    return false;
}

// --- the parts' state -----------------------------------------------------------------------------

void sessions_upgrade_state_init(struct sessions_upgrade_state *st, struct allocator *a) {
    *st = (struct sessions_upgrade_state){.a = a};
    buf_init(&st->pipes.nonces, a);
    buf_init(&st->pipes.listen, a);
}

// Every pane's bytes gone.
static void upgr_bytes_clear(struct allocator *a, struct sessions_upgrade_bytes **items, size_t *n, size_t *cap) {
    for (size_t i = 0; i < *n; i++) {
        buf_drop(&(*items)[i].data);
    }
    if (*items != nullptr) {
        ALLOC_DROP(a, *items, *cap);
    }
    *items = nullptr;
    *n = 0;
    *cap = 0;
}

static void upgr_copies_clear(struct sessions_upgrade_state *st) {
    for (size_t i = 0; i < st->ncopies; i++) {
        sessions_copy_pending_free(st->a, st->copies[i].pending);
    }
    if (st->copies != nullptr) {
        ALLOC_DROP(st->a, st->copies, st->copies_cap);
    }
    st->copies = nullptr;
    st->ncopies = 0;
    st->copies_cap = 0;
}

static void upgr_attaches_clear(struct sessions_upgrade_state *st) {
    if (st->attaches != nullptr) {
        ALLOC_DROP(st->a, st->attaches, st->attaches_cap);
    }
    st->attaches = nullptr;
    st->nattaches = 0;
    st->attaches_cap = 0;
}

static void upgr_pipes_clear(struct sessions_upgrade_state *st) {
    buf_clear(&st->pipes.nonces);
    buf_clear(&st->pipes.listen);
    st->pipes.pipe = 0;
    st->pipes.port = 0;
    st->has_pipes = false;
}

void sessions_upgrade_state_drop(struct sessions_upgrade_state *st) {
    upgr_bytes_clear(st->a, &st->inputs, &st->ninputs, &st->inputs_cap);
    upgr_bytes_clear(st->a, &st->unsent, &st->nunsent, &st->unsent_cap);
    upgr_copies_clear(st);
    upgr_attaches_clear(st);
    buf_drop(&st->pipes.nonces);
    buf_drop(&st->pipes.listen);
    st->has_pipes = false;
}

// A pane's bytes in the list, replacing any it had.
static void upgr_bytes_put(struct allocator *a, struct sessions_upgrade_bytes **items, size_t *n, size_t *cap,
                           uint32_t pane, str data) {
    for (size_t i = 0; i < *n; i++) {
        if ((*items)[i].pane == pane) {
            buf_clear(&(*items)[i].data);
            buf_put(&(*items)[i].data, data);
            return;
        }
    }
    if (*n == *cap) {
        size_t next = *cap == 0 ? 8 : upgr_times(*cap, 2);
        *items = *items == nullptr ? ALLOC(a, struct sessions_upgrade_bytes, next)
                                   : ALLOC_RESIZE(a, *items, *cap, next);
        *cap = next;
    }
    struct sessions_upgrade_bytes *b = &(*items)[*n];
    b->pane = pane;
    buf_init(&b->data, a);
    buf_put(&b->data, data);
    (*n)++;
}

// A pane's bytes taken out of the list into out (empty for none): false for none.
static bool upgr_bytes_take(struct sessions_upgrade_bytes *items, size_t *n, uint32_t pane, struct buf *out) {
    for (size_t i = 0; i < *n; i++) {
        if (items[i].pane != pane) {
            continue;
        }
        buf_put(out, buf_str(&items[i].data));
        buf_drop(&items[i].data);
        for (size_t j = i; upgr_plus(j, 1) < *n; j++) {
            items[j] = items[upgr_plus(j, 1)];
        }
        (*n)--;
        return true;
    }
    return false;
}

// A pane's bytes as a view, empty for none.
static str upgr_bytes_view(const struct sessions_upgrade_bytes *items, size_t n, uint32_t pane) {
    for (size_t i = 0; i < n; i++) {
        if (items[i].pane == pane) {
            return buf_str(&items[i].data);
        }
    }
    return STR("");
}

static void upgr_copy_put(struct sessions_upgrade_state *st, uint32_t pane, struct sessions_copy_pending *pending) {
    if (st->ncopies == st->copies_cap) {
        size_t next = st->copies_cap == 0 ? 8 : upgr_times(st->copies_cap, 2);
        st->copies = st->copies == nullptr ? ALLOC(st->a, struct sessions_upgrade_copy, next)
                                           : ALLOC_RESIZE(st->a, st->copies, st->copies_cap, next);
        st->copies_cap = next;
    }
    st->copies[st->ncopies] = (struct sessions_upgrade_copy){.pending = pending, .pane = pane};
    st->ncopies++;
}

// Every copy mode read, applied (and the list emptied).
static void upgr_copies_apply(struct sessions_core *core, struct sessions_upgrade_state *st) {
    for (size_t i = 0; i < st->ncopies; i++) {
        sessions_copy_upgrade_apply(core, st->copies[i].pane, st->copies[i].pending);
        st->copies[i].pending = nullptr;
    }
    st->ncopies = 0;
}

static void upgr_attach_put(struct sessions_upgrade_state *st, struct sessions_upgrade_attach a) {
    if (st->nattaches == st->attaches_cap) {
        size_t next = st->attaches_cap == 0 ? 8 : upgr_times(st->attaches_cap, 2);
        st->attaches = st->attaches == nullptr ? ALLOC(st->a, struct sessions_upgrade_attach, next)
                                               : ALLOC_RESIZE(st->a, st->attaches, st->attaches_cap, next);
        st->attaches_cap = next;
    }
    st->attaches[st->nattaches] = a;
    st->nattaches++;
}

// --- panes ----------------------------------------------------------------------------------------

// A time on platform_timer_ms's clock as one since the epoch, and back (the tab's name time).
static int64_t upgr_wall_from_timer(uint64_t at) {
    uint64_t now = platform_timer_ms();
    uint64_t ago = now > at ? now - at : 0;
    return platform_unix_ns() - (int64_t)ago * UPGR_NS_PER_MS;
}

static bool upgr_timer_from_wall(int64_t wall, uint64_t *at) {
    int64_t now = platform_unix_ns();
    uint64_t ago = now > wall ? (uint64_t)((now - wall) / UPGR_NS_PER_MS) : 0;
    uint64_t mono = platform_timer_ms();
    if (ago > mono) {
        return false;
    }
    *at = mono - ago;
    return true;
}

// The pane's terminal copied into the new build's process, appended to o (upgrade_save_pane's
// pty).
STATUS static enum status upgr_export_pty(struct sessions_core *core, const struct sessions_pane *wp, struct buf *o,
                                   struct error *err) {
    struct platform_process child;
    if (upgr_child(core, &child, err) != status_ok) {
        return status_failed;
    }
    struct platform_pty_handoff h = {0};
    enum status st = platform_pty_export(wp->pty, &child, &h, err);
    platform_process_close(&child);
    if (st != status_ok) {
        return status_failed;
    }
#ifdef _WIN32
    vt_wire_put_u64(o, h.server);
    vt_wire_put_u64(o, h.reference);
    vt_wire_put_u64(o, h.ready);
    vt_wire_put_u64(o, h.input);
    vt_wire_put_u64(o, h.process);
    vt_wire_put_u32(o, h.pid);
#else
    vt_wire_put_u32(o, (uint32_t)h.input);
    sessions_handover_keep_fd(core->a, &core->restore->handover, (int32_t)h.input);
#endif
    return status_ok;
}

// The flags a native pane's record carries.
#define UPGR_NATIVE 1u
#define UPGR_NATIVE_RUNNING 2u
// 4 was a connection's (UPGR_NATIVE_CLIENT, gone with ORD-565): never written, passed over.
#define UPGR_NATIVE_TITLE 8u

void sessions_upgrade_save_native(struct buf *o, const struct sessions_pane *wp) {
    uint32_t flags = (wp->native ? UPGR_NATIVE : 0) | (wp->native_running ? UPGR_NATIVE_RUNNING : 0) |
                     (wp->native_title_set ? UPGR_NATIVE_TITLE : 0);
    vt_wire_put_u32(o, flags);
    // A connection's client once stood here: the layout keeps it, 0.
    vt_wire_put_u32(o, 0);
    const struct sessions_native_images *ims = &wp->native_images;
    vt_wire_put_u32(o, (uint32_t)ims->len);
    for (size_t i = 0; i < ims->len; i++) {
        const struct sessions_native_image *im = &ims->items[i];
        vt_wire_put_u32(o, im->id);
        vt_wire_put_u32(o, im->width);
        vt_wire_put_u32(o, im->height);
        vt_wire_put_u32(o, im->cols);
        vt_wire_put_u32(o, im->rows);
        vt_wire_put_u32(o, im->bpp);
        vt_wire_put_data(o, buf_str(&im->pixels));
    }
}

bool sessions_upgrade_restore_native(struct sessions_core *core, struct vt_wire_reader *o, uint32_t pane) {
    if (vt_wire_left(o) < 4) {
        return true;
    }
    struct sessions_pane *wp = sessions_core_pane(core, pane);
    uint32_t flags = vt_wire_get_u32(o);
    wp->native = (flags & UPGR_NATIVE) != 0;
    wp->native_running = (flags & UPGR_NATIVE_RUNNING) != 0;
    wp->native_title_set = (flags & UPGR_NATIVE_TITLE) != 0;
    // A connection's client, from a build before ORD-565 took them out: passed over.
    (void)vt_wire_get_u32(o);
    uint32_t n = vt_wire_get_u32(o);
    if (!upgr_count_ok(o, n)) {
        return false;
    }
    for (uint32_t i = 0; i < n && !o->error; i++) {
        struct lang_image_store store = {0};
        store.id = vt_wire_get_u32(o);
        store.width = vt_wire_get_u32(o);
        store.height = vt_wire_get_u32(o);
        store.cols = vt_wire_get_u32(o);
        store.rows = vt_wire_get_u32(o);
        store.format = vt_wire_get_u32(o) == 3 ? lang_pixel_format_rgb : lang_pixel_format_rgba;
        store.pixels = vt_wire_get_data(o);
        str why = STR("");
        if (!o->error && !sessions_native_image_store(core->a, &wp->native_images, &store, &why)) {
            sessions_log_debug("upgrade: %%%u's picture %u isn't kept: %.*s", pane, store.id, (int)why.len, why.ptr);
        }
    }
    return !o->error;
}

// upgrade_save_pane: one pane's record, its terminal copied into the new build's process.
STATUS static enum status upgr_save_pane(struct sessions_core *core, struct sessions_upgrade_state *st, struct buf *w,
                                  uint32_t pane, struct error *err) {
    // A held picture is not carried: the pane's own screen is.
    sessions_pane_release(core, pane);
    const struct sessions_pane *wp = sessions_core_pane(core, pane);
    if (wp == nullptr) {
        error_set(err, "no pane %%%u", pane);
        return status_failed;
    }
    struct buf o;
    buf_init(&o, core->a);
    vt_wire_put_u32(&o, pane);
    vt_wire_put_u32(&o, wp->sx);
    vt_wire_put_u32(&o, wp->sy);
    vt_wire_put_u32(&o, wp->xoff);
    vt_wire_put_u32(&o, wp->yoff);
    vt_wire_put_u32(&o, wp->flags);
    vt_wire_put_u32(&o, (uint32_t)wp->nwords);
    for (size_t i = 0; i < wp->nwords; i++) {
        upgr_put_buf(&o, &wp->words[i], true);
    }
    upgr_put_buf(&o, &wp->shell, wp->has_shell);
    upgr_put_buf(&o, &wp->cwd, wp->has_cwd);
    vt_wire_put_u32(&o, wp->has_pid ? wp->pid : 0);
    upgr_put_buf(&o, &wp->tty, true);
    vt_wire_put_u32(&o, sessions_upgrade_status_raw(wp->status));
    sessions_wire_put_time(&o, wp->has_dead_time, wp->dead_time);
    sessions_options_upgrade_save(core, (struct sessions_place){SESSIONS_PLACE_PANE, pane}, &o);
    sessions_upgrade_save_palette(&o, &wp->palette);
    sessions_upgrade_save_screen(&o, &wp->base);

    vt_wire_put_u32(&o, wp->pty != nullptr ? 1u : 0u);
    if (wp->pty != nullptr && upgr_export_pty(core, wp, &o, err) != status_ok) {
        buf_drop(&o);
        return status_failed;
    }
    if (wp->input != nullptr) {
        vt_wire_put_u32(&o, 1);
        vt_input_handover_save(wp->input, &o, wp->base.hyperlinks);
    } else {
        vt_wire_put_u32(&o, 0);
    }
    sessions_copy_upgrade_save(core, &o, pane);
    // Last, so a build that doesn't know it ignores it (ATT-37).
    vt_wire_put_u32(&o, wp->at_spare_row);
    // What the program hasn't been given yet, for the build that reads the terminal next to give
    // it first (TMUX-292).
    vt_wire_put_data(&o, upgr_bytes_view(st->unsent, st->nunsent, pane));
    // Its program's start environment (what -e gave it), for the move's respawn.
    upgr_put_entries(&o, wp->start_environment);
    // A native pane's state and its program's pictures (ORD-490).
    sessions_upgrade_save_native(&o, wp);
    vt_wire_put_obj(w, &o);
    buf_drop(&o);
    return status_ok;
}

// The pane's words from the record, replacing what it had (query.c's pattern): typed, its app then
// the app's words. A build before this one sent ix.exe's path first: read once, it is dropped.
static void upgr_set_words(struct sessions_pane *wp, const struct platform_buf_list *words) {
    for (size_t i = 0; i < wp->nwords; i++) {
        buf_drop(&wp->words[i]);
    }
    size_t at = 0;
    if (words->len >= 2) {
        str first[] = {buf_str(&words->items[0]), buf_str(&words->items[1])};
        at = sessions_words_app_at(first, 2);
    }
    size_t count = 0;
    (void)ckd_sub(&count, words->len, at);
    if (count > wp->words_cap) {
        if (wp->words_cap != 0) {
            ALLOC_DROP(wp->a, wp->words, wp->words_cap);
        }
        wp->words = ALLOC(wp->a, struct buf, count);
        wp->words_cap = count;
    }
    for (size_t i = 0, k = at; k < words->len; i++, k++) {
        buf_init(&wp->words[i], wp->a);
        buf_put(&wp->words[i], buf_str(&words->items[k]));
    }
    wp->nwords = count;
}

static void upgr_set_text(struct buf *b, bool *has, bool present, str value) {
    buf_clear(b);
    *has = present;
    if (present) {
        buf_put(b, value);
    }
}

// The first fields of a pane's record after its number: its size, place, flags, program and status.
static bool upgr_read_pane_head(struct sessions_core *core, struct vt_wire_reader *o, uint32_t pane,
                                bool moved) {
    uint32_t sx = vt_wire_get_u32(o);
    uint32_t sy = vt_wire_get_u32(o);
    uint32_t xoff = vt_wire_get_u32(o);
    uint32_t yoff = vt_wire_get_u32(o);
    uint32_t flags = vt_wire_get_u32(o);
    uint32_t argc = vt_wire_get_u32(o);
    if (!upgr_count_ok(o, argc)) {
        return false;
    }
    struct sessions_pane *wp = sessions_core_pane(core, pane);
    wp->sx = sx;
    wp->sy = sy;
    if (moved) {
        flags = wp->flags & ~SESSIONS_PANE_EMPTY;
    } else {
        wp->xoff = xoff;
        wp->yoff = yoff;
        flags &= ~SESSIONS_PANE_VISITED;
    }
    // Its cached default style is this process's to work out again.
    wp->flags = flags | SESSIONS_PANE_REDRAW | SESSIONS_PANE_STYLECHANGED;
    struct platform_buf_list words;
    platform_buf_list_init(&words, core->a);
    for (uint32_t i = 0; i < argc && !o->error; i++) {
        str word = STR("");
        (void)vt_wire_get_str(o, &word);
        platform_buf_list_push(&words, word);
    }
    str shell;
    str cwd;
    str tty;
    bool has_shell = vt_wire_get_str(o, &shell);
    bool has_cwd = vt_wire_get_str(o, &cwd);
    uint32_t pid = vt_wire_get_u32(o);
    bool has_tty = vt_wire_get_str(o, &tty);
    uint32_t status = vt_wire_get_u32(o);
    int64_t dead_time = 0;
    bool has_dead_time = sessions_wire_get_time(o, &dead_time);
    if (o->error) {
        platform_buf_list_drop(&words);
        return false;
    }
    upgr_set_words(wp, &words);
    platform_buf_list_drop(&words);
    upgr_set_text(&wp->shell, &wp->has_shell, has_shell, shell);
    upgr_set_text(&wp->cwd, &wp->has_cwd, has_cwd, cwd);
    wp->has_pid = pid != 0;
    wp->pid = pid;
    if (has_tty) {
        buf_clear(&wp->tty);
        buf_put(&wp->tty, tty);
    }
    wp->status = sessions_upgrade_status_from_raw(status);
    wp->has_dead_time = has_dead_time;
    wp->dead_time = dead_time;
    return true;
}

// The pane's screen from the record, made at its size.
STATUS static enum status upgr_read_pane_screen(struct sessions_core *core, struct vt_wire_reader *o, uint32_t pane,
                                         struct error *err) {
    struct sessions_pane *wp = sessions_core_pane(core, pane);
    if (sessions_upgrade_restore_palette(o, &wp->palette, err) != status_ok) {
        return UPGR_PREFIX(err, "pane %%%u's palette", pane);
    }
    // The screen was made at the tab's size; make it the pane's. The grid restored into it brings
    // its own history limit.
    struct vt_screen base;
    vt_screen_init(&base, wp->a, wp->sx, wp->sy, 0);
    base.hidden_text = wp->base.hidden_text;
    base.nhidden_text = wp->base.nhidden_text;
    wp->base.hidden_text = nullptr;
    wp->base.nhidden_text = 0;
    if (sessions_upgrade_restore_screen(o, &base, err) != status_ok) {
        vt_screen_drop(&base);
        return UPGR_PREFIX(err, "pane %%%u's screen", pane);
    }
    // A build before exit 75's relaunch didn't keep whether it drew.
    if (!vt_screen_is_blank(&base)) {
        wp->flags |= SESSIONS_PANE_DREW;
    }
    if (base.grid.sx != wp->sx || base.grid.sy != wp->sy) {
        o->error = true;
        error_set(err, "pane %%%u's screen is %ux%u, not its %ux%u", pane, base.grid.sx, base.grid.sy, wp->sx,
                  wp->sy);
        vt_screen_drop(&base);
        return status_failed;
    }
    vt_screen_drop(&wp->base);
    wp->base = base;
    return status_ok;
}

// The pane's terminal the old build handed over, not read until resumed.
STATUS static enum status upgr_read_pane_pty(struct sessions_core *core, const struct sessions_upgrade_state *st,
                                             struct vt_wire_reader *o, uint32_t pane, struct error *err) {
    struct platform_pty_handoff h = {0};
#ifdef _WIN32
    if (st->old_consoles) {
        o->error = true;
        error_set(err, "pane %%%u's console is a program of its own, which this build can't take over", pane);
        return status_failed;
    }
    h.server = vt_wire_get_u64(o);
    h.reference = vt_wire_get_u64(o);
    h.ready = vt_wire_get_u64(o);
    h.input = vt_wire_get_u64(o);
    h.process = vt_wire_get_u64(o);
    h.pid = vt_wire_get_u32(o);
#else
    (void)st;
    // Inherited at the same number; not read until the old server goes.
    h.input = vt_wire_get_u32(o);
    h.pid = sessions_core_pane(core, pane)->pid;
#endif
    if (o->error) {
        error_set(err, SESSIONS_HANDOVER_SHORT);
        return status_failed;
    }
    platform_source_id source = sessions_source_encode((struct sessions_source){SESSIONS_SOURCE_PANE, 0, pane});
    struct platform_queue *q = platform_reactor_sender(core->reactor);
    struct platform_pty *pty = nullptr;
    enum status taken = platform_pty_import(source, &h, q, &pty, err);
    platform_queue_unref(q);
    if (taken != status_ok) {
        o->error = true;
        return UPGR_PREFIX(err, "pane %%%u can't take over its console", pane);
    }
    sessions_core_pane(core, pane)->pty = pty;
    return status_ok;
}

// The pane's parser from its object.
STATUS static enum status upgr_read_pane_input(struct sessions_core *core, struct vt_wire_reader *o, uint32_t pane,
                                        struct error *err) {
    struct sessions_pane *wp = sessions_core_pane(core, pane);
    struct vt_input_parser *parser = sessions_input_parser_new(core, pane);
    vt_input_handover_restore(parser, o, wp->base.hyperlinks);
    if (o->error) {
        sessions_input_parser_free(core->a, parser);
        error_set(err, "pane %%%u's parser: " SESSIONS_HANDOVER_SHORT, pane);
        return status_failed;
    }
    if (wp->input != nullptr) {
        sessions_input_parser_free(core->a, wp->input);
    }
    wp->input = parser;
    return status_ok;
}

// What follows the parser: copy mode, the spare-space row, what the program wasn't given, its start
// environment; each but copy mode missing from an older build's record.
STATUS static enum status upgr_read_pane_tail(struct sessions_core *core, struct sessions_upgrade_state *st,
                                       struct vt_wire_reader *o, uint32_t pane, struct error *err) {
    struct sessions_copy_pending *pending = nullptr;
    if (!sessions_copy_upgrade_read(core, o, pane, &pending)) {
        error_set(err, "pane %%%u's copy mode: " SESSIONS_HANDOVER_SHORT, pane);
        return status_failed;
    }
    if (pending != nullptr) {
        upgr_copy_put(st, pane, pending);
    }
    // A spare-space request, which a build before ATT-37 didn't write.
    uint32_t spare = vt_wire_left(o) >= 4 ? vt_wire_get_u32(o) : UINT32_MAX;
    sessions_core_pane(core, pane)->at_spare_row = spare;
    // What the program hasn't been given yet; none before TMUX-292.
    if (vt_wire_left(o) >= 4) {
        str data = vt_wire_get_data(o);
        if (!o->error && data.len != 0) {
            upgr_bytes_put(st->a, &st->inputs, &st->ninputs, &st->inputs_cap, pane, data);
        }
    }
    // Its program's start environment; none before TMUX-299.
    struct sessions_environment *env = sessions_environment_new(core->a);
    if (vt_wire_left(o) >= 4) {
        uint32_t n = vt_wire_get_u32(o);
        if (!upgr_read_entries(o, n, env)) {
            sessions_environment_free(core->a, env);
            error_set(err, "pane %%%u's start environment: " SESSIONS_HANDOVER_SHORT, pane);
            return status_failed;
        }
    }
    struct sessions_pane *wp = sessions_core_pane(core, pane);
    if (wp->start_environment != nullptr) {
        sessions_environment_free(core->a, wp->start_environment);
    }
    wp->start_environment = env;
    if (!sessions_upgrade_restore_native(core, o, pane)) {
        error_set(err, "pane %%%u's native state: " SESSIONS_HANDOVER_SHORT, pane);
        return status_failed;
    }
    if (o->error) {
        error_set(err, "pane %%%u: " SESSIONS_HANDOVER_SHORT, pane);
        return status_failed;
    }
    return status_ok;
}

// upgrade_read_pane: what upgr_save_pane wrote after the pane's number, into pane. A pane moved
// from another server keeps the place it was given here and none of that server's options or pane
// flags; its screen and size are the old server's until it is resized.
STATUS static enum status upgr_read_pane(struct sessions_core *core, struct sessions_upgrade_state *st,
                                  struct vt_wire_reader *o, uint32_t pane, bool moved, struct error *err) {
    if (!upgr_read_pane_head(core, o, pane, moved)) {
        error_set(err, "pane %%%u: " SESSIONS_HANDOVER_SHORT, pane);
        return status_failed;
    }
    if (moved) {
        (void)vt_wire_get_obj(o);
    } else if (sessions_options_upgrade_restore(core, (struct sessions_place){SESSIONS_PLACE_PANE, pane}, o, err) !=
               status_ok) {
        return UPGR_PREFIX(err, "pane %%%u's options", pane);
    }
    if (upgr_read_pane_screen(core, o, pane, err) != status_ok) {
        return status_failed;
    }
    if (vt_wire_get_u32(o) != 0 && upgr_read_pane_pty(core, st, o, pane, err) != status_ok) {
        return status_failed;
    }
    if (vt_wire_get_u32(o) != 0 && upgr_read_pane_input(core, o, pane, err) != status_ok) {
        return status_failed;
    }
    return upgr_read_pane_tail(core, st, o, pane, err);
}

// upgrade_restore_pane: a pane with the number it had, in tab.
STATUS static enum status upgr_restore_pane(struct sessions_core *core, struct sessions_upgrade_state *st,
                                     struct vt_wire_reader *r, uint32_t tab, struct error *err) {
    struct vt_wire_reader o = vt_wire_get_obj(r);
    uint32_t id = vt_wire_get_u32(&o);
    if (o.error || sessions_core_pane(core, id) != nullptr) {
        return upgr_fail(r, err, STR("a pane doesn't read, or its number is taken"));
    }
    uint32_t next_tab;
    uint32_t next_pane;
    sessions_pane_next_ids(core, &next_tab, &next_pane);
    sessions_pane_set_next_ids(core, next_tab, id);
    uint32_t pane = sessions_tab_add_pane(core, tab, nullptr, 0, SESSIONS_SPAWN_FULLSIZE);
    sessions_pane_set_next_ids(core, next_tab, next_pane);
    if (upgr_read_pane(core, st, &o, pane, false, err) != status_ok) {
        r->error = true;
        return status_failed;
    }
    return status_ok;
}

// --- tabs -----------------------------------------------------------------------------------------

// upgrade_save_window.
STATUS static enum status upgr_save_window(struct sessions_core *core, struct sessions_upgrade_state *st, struct buf *w,
                                    uint32_t tab, struct error *err) {
    const struct sessions_tab *t = sessions_core_tab(core, tab);
    struct buf o;
    buf_init(&o, core->a);
    vt_wire_put_u32(&o, tab);
    upgr_put_buf(&o, &t->name, true);
    vt_wire_put_u32(&o, t->flags & ~(SESSIONS_TAB_ZOOMED | SESSIONS_TAB_WASZOOMED | SESSIONS_TAB_RESIZE));
    vt_wire_put_u32(&o, sessions_tab_zoomed(t) ? 1u : 0u);
    vt_wire_put_u32(&o, t->sx);
    vt_wire_put_u32(&o, t->sy);
    vt_wire_put_u32(&o, t->manual_sx);
    vt_wire_put_u32(&o, t->manual_sy);
    vt_wire_put_u32(&o, t->xpixel);
    vt_wire_put_u32(&o, t->ypixel);
    sessions_wire_put_time(&o, true, t->activity);
    sessions_wire_put_time(&o, true, t->created);
    sessions_wire_put_time(&o, t->has_name_time, t->has_name_time ? upgr_wall_from_timer(t->name_time) : 0);
    sessions_options_upgrade_save(core, (struct sessions_place){SESSIONS_PLACE_TAB, tab}, &o);
    struct sessions_id_list panes = sessions_id_list_copy(core->a, &t->panes);
    vt_wire_put_u32(&o, (uint32_t)panes.len);
    for (size_t i = 0; i < panes.len; i++) {
        if (upgr_save_pane(core, st, &o, panes.items[i], err) != status_ok) {
            sessions_id_list_drop(core->a, &panes);
            buf_drop(&o);
            return status_failed;
        }
    }
    sessions_id_list_drop(core->a, &panes);
    t = sessions_core_tab(core, tab);
    sessions_cell_id root = sessions_tab_zoomed(t) ? t->layout.saved_root : t->layout.root;
    if (root != SESSIONS_NO_CELL) {
        sessions_upgrade_save_layout(&o, &t->layout, root);
    }
    vt_wire_put_u32(&o, t->has_active ? t->active : UINT32_MAX);
    vt_wire_put_u32(&o, (uint32_t)t->last_panes.len);
    for (size_t i = 0; i < t->last_panes.len; i++) {
        vt_wire_put_u32(&o, t->last_panes.items[i]);
    }
    vt_wire_put_obj(w, &o);
    buf_drop(&o);
    return status_ok;
}

// A restored tab's fields after its size.
static void upgr_read_tab_fields(struct sessions_core *core, struct vt_wire_reader *o, uint32_t tab, str name,
                                 uint32_t flags) {
    uint32_t manual_sx = vt_wire_get_u32(o);
    uint32_t manual_sy = vt_wire_get_u32(o);
    uint32_t xpixel = vt_wire_get_u32(o);
    uint32_t ypixel = vt_wire_get_u32(o);
    int64_t activity = 0;
    int64_t created = 0;
    int64_t name_time = 0;
    bool has_activity = sessions_wire_get_time(o, &activity);
    bool has_created = sessions_wire_get_time(o, &created);
    bool has_name_time = sessions_wire_get_time(o, &name_time);
    struct sessions_tab *t = sessions_core_tab(core, tab);
    buf_clear(&t->name);
    buf_put(&t->name, name);
    t->flags = flags;
    t->manual_sx = manual_sx;
    t->manual_sy = manual_sy;
    t->xpixel = xpixel;
    t->ypixel = ypixel;
    if (has_activity) {
        t->activity = activity;
    }
    if (has_created) {
        t->created = created;
    }
    uint64_t at = 0;
    t->has_name_time = has_name_time && upgr_timer_from_wall(name_time, &at);
    t->name_time = t->has_name_time ? at : 0;
}

// A restored tab's active pane, last-pane stack and zoom.
static void upgr_read_tab_panes(struct sessions_core *core, struct vt_wire_reader *o, uint32_t tab,
                                uint32_t zoomed) {
    uint32_t want = vt_wire_get_u32(o);
    struct sessions_tab *t = sessions_core_tab(core, tab);
    const struct sessions_pane *wa = sessions_core_pane(core, want);
    if (wa != nullptr && wa->tab == tab) {
        t->has_active = true;
        t->active = want;
    } else {
        t->has_active = t->panes.len != 0;
        t->active = t->panes.len != 0 ? t->panes.items[0] : 0;
    }
    uint32_t n = vt_wire_get_u32(o);
    if (!upgr_count_ok(o, n)) {
        return;
    }
    for (uint32_t i = 0; i < n && !o->error; i++) {
        uint32_t p = vt_wire_get_u32(o);
        struct sessions_pane *wp = sessions_core_pane(core, p);
        bool ok = !(t->has_active && p == t->active) && wp != nullptr && wp->tab == tab &&
                  (wp->flags & SESSIONS_PANE_VISITED) == 0;
        if (ok) {
            sessions_id_list_push(core->a, &t->last_panes, p);
            wp->flags |= SESSIONS_PANE_VISITED;
        }
    }
    if (zoomed != 0 && t->has_active && sessions_tab_zoom(core, t->active) != status_ok) {
        sessions_log_debug("upgrade: can't zoom tab @%u", tab);
    }
}

// upgrade_restore_window: a tab with the number it had, its panes, layout, active pane and last-pane
// stack.
STATUS static enum status upgr_restore_window(struct sessions_core *core, struct sessions_upgrade_state *st,
                                       struct vt_wire_reader *r, struct error *err) {
    struct vt_wire_reader o = vt_wire_get_obj(r);
    uint32_t id = vt_wire_get_u32(&o);
    str name = STR("");
    (void)vt_wire_get_str(&o, &name);
    uint32_t flags = vt_wire_get_u32(&o);
    uint32_t zoomed = vt_wire_get_u32(&o);
    uint32_t sx = vt_wire_get_u32(&o);
    uint32_t sy = vt_wire_get_u32(&o);
    if (o.error || sx == 0 || sy == 0 || sessions_core_tab(core, id) != nullptr) {
        return upgr_fail(r, err, STR("a tab doesn't read, or its number is taken"));
    }
    uint32_t next_tab;
    uint32_t next_pane;
    sessions_pane_next_ids(core, &next_tab, &next_pane);
    sessions_pane_set_next_ids(core, id, next_pane);
    uint32_t tab = sessions_tab_create(core, sx, sy, 0, 0);
    sessions_pane_set_next_ids(core, next_tab, next_pane);
    upgr_read_tab_fields(core, &o, tab, name, flags);
    if (sessions_options_upgrade_restore(core, (struct sessions_place){SESSIONS_PLACE_TAB, tab}, &o, err) !=
        status_ok) {
        r->error = true;
        return UPGR_PREFIX(err, "tab @%u's options", id);
    }
    sessions_tab_set_fill_character(core, tab);

    uint32_t n = vt_wire_get_u32(&o);
    if (!upgr_count_ok(&o, n)) {
        return upgr_fail(r, err, STR("a tab's panes don't read"));
    }
    for (uint32_t i = 0; i < n; i++) {
        if (upgr_restore_pane(core, st, &o, tab, err) != status_ok) {
            r->error = true;
            return status_failed;
        }
    }
    sessions_cell_id root;
    if (sessions_upgrade_restore_layout(core, &o, tab, SESSIONS_NO_CELL, 0, &root, err) != status_ok) {
        r->error = true;
        return UPGR_PREFIX(err, "tab @%u's layout", id);
    }
    struct sessions_tab *t = sessions_core_tab(core, tab);
    t->layout.root = root;
    for (size_t i = 0; i < t->panes.len; i++) {
        if (sessions_core_pane(core, t->panes.items[i])->layout_cell == SESSIONS_NO_CELL) {
            r->error = true;
            error_set(err, "tab @%u has a pane its layout doesn't place", id);
            return status_failed;
        }
    }
    upgr_read_tab_panes(core, &o, tab, zoomed);
    if (o.error) {
        return upgr_fail(r, err, STR("a tab's active pane doesn't read"));
    }
    return status_ok;
}

// --- sessions -------------------------------------------------------------------------------------

// upgrade_save_session.
static void upgr_save_session(const struct sessions_core *core, struct buf *w, const struct sessions_session *s) {
    struct buf o;
    buf_init(&o, core->a);
    vt_wire_put_u32(&o, s->id);
    upgr_put_buf(&o, &s->name, true);
    upgr_put_buf(&o, &s->cwd, true);
    sessions_wire_put_time(&o, true, s->created);
    sessions_wire_put_time(&o, true, s->last_attached);
    sessions_wire_put_time(&o, true, s->activity);
    sessions_wire_put_time(&o, true, s->last_activity);
    vt_wire_put_u32(&o, s->flags);
    sessions_options_upgrade_save(core, (struct sessions_place){SESSIONS_PLACE_SESSION, s->id}, &o);
    sessions_upgrade_save_environ(&o, s->environment);
    str group;
    bool grouped = sessions_session_group_contains(core, s->id, &group);
    vt_wire_put_str(&o, grouped ? &group : nullptr);
    size_t n = vt_map_count(&s->tabs);
    vt_wire_put_u32(&o, (uint32_t)n);
    for (size_t i = 0; i < n; i++) {
        const struct sessions_winlink *wl = vt_map_at(&s->tabs, i);
        vt_wire_put_u32(&o, wl->idx);
        vt_wire_put_u32(&o, wl->tab);
        vt_wire_put_u32(&o, wl->flags);
    }
    vt_wire_put_u32(&o, s->has_current ? s->current : UINT32_MAX);
    vt_wire_put_u32(&o, (uint32_t)s->last.len);
    for (size_t i = 0; i < s->last.len; i++) {
        vt_wire_put_u32(&o, s->last.items[i]);
    }
    vt_wire_put_u32(&o, s->order);
    vt_wire_put_obj(w, &o);
    buf_drop(&o);
}

// A restored session's tabs, linked at their indexes, and its current and last tabs.
static bool upgr_read_session_tabs(struct sessions_core *core, struct vt_wire_reader *o, uint32_t session) {
    struct sessions_session *s = sessions_core_session(core, session);
    uint32_t n = vt_wire_get_u32(o);
    if (!upgr_count_ok(o, n)) {
        return false;
    }
    for (uint32_t i = 0; i < n; i++) {
        uint32_t idx = vt_wire_get_u32(o);
        uint32_t tab = vt_wire_get_u32(o);
        uint32_t flags = vt_wire_get_u32(o);
        if (o->error || sessions_core_tab(core, tab) == nullptr) {
            o->error = true;
            return false;
        }
        bool added = false;
        struct sessions_winlink *wl = vt_map_put(&s->tabs, &idx, &added);
        if (!added) {
            o->error = true;
            return false;
        }
        *wl = (struct sessions_winlink){.idx = idx, .tab = tab, .flags = flags & ~SESSIONS_WINLINK_VISITED};
        sessions_tab_link(core, tab, session, idx);
    }
    uint32_t current = vt_wire_get_u32(o);
    if (sessions_session_winlink(s, current) != nullptr) {
        s->has_current = true;
        s->current = current;
    } else if (vt_map_count(&s->tabs) != 0) {
        s->has_current = true;
        s->current = ((const struct sessions_winlink *)vt_map_at(&s->tabs, 0))->idx;
    }
    n = vt_wire_get_u32(o);
    if (!upgr_count_ok(o, n)) {
        return false;
    }
    for (uint32_t i = 0; i < n && !o->error; i++) {
        uint32_t idx = vt_wire_get_u32(o);
        struct sessions_winlink *wl = sessions_session_winlink(s, idx);
        if ((!s->has_current || idx != s->current) && wl != nullptr && (wl->flags & SESSIONS_WINLINK_VISITED) == 0) {
            wl->flags |= SESSIONS_WINLINK_VISITED;
            sessions_id_list_push(core->a, &s->last, idx);
        }
    }
    return !o->error;
}

// upgrade_restore_session: a session with the number and name it had, its tabs linked at their
// indexes, its current and last tabs, its place in the sessions row.
STATUS static enum status upgr_restore_session(struct sessions_core *core, struct vt_wire_reader *r,
                                        struct error *err) {
    struct vt_wire_reader o = vt_wire_get_obj(r);
    uint32_t id = vt_wire_get_u32(&o);
    str name;
    str cwd = STR("");
    bool has_name = vt_wire_get_str(&o, &name);
    (void)vt_wire_get_str(&o, &cwd);
    int64_t times[4] = {0};
    bool has_times[4];
    for (size_t i = 0; i < 4; i++) {
        has_times[i] = sessions_wire_get_time(&o, &times[i]);
    }
    uint32_t flags = vt_wire_get_u32(&o);
    // The options are read into the session once it is made.
    struct vt_wire_reader opts = o;
    (void)vt_wire_get_obj(&o);
    struct sessions_environment *env = sessions_environment_new(core->a);
    str group;
    if (sessions_upgrade_restore_environ(&o, env, err) != status_ok) {
        sessions_environment_free(core->a, env);
        r->error = true;
        return status_failed;
    }
    bool has_group = vt_wire_get_str(&o, &group);
    uint32_t found;
    if (o.error || !has_name || sessions_session_find(core, name, &found) || sessions_core_session(core, id) != nullptr) {
        sessions_environment_free(core->a, env);
        return upgr_fail(r, err, STR("a session doesn't read, or its name or number is taken"));
    }
    core->next.session = id;
    uint32_t session = sessions_session_create(core, nullptr, &name, cwd, env, nullptr, nullptr);
    if (sessions_options_upgrade_restore(core, (struct sessions_place){SESSIONS_PLACE_SESSION, session}, &opts, err) !=
        status_ok) {
        r->error = true;
        return status_failed;
    }
    struct sessions_session *s = sessions_core_session(core, session);
    int64_t *fields[4] = {&s->created, &s->last_attached, &s->activity, &s->last_activity};
    for (size_t i = 0; i < 4; i++) {
        if (has_times[i]) {
            *fields[i] = times[i];
        }
    }
    s->flags = flags;
    if (!sessions_session_hidden(s)) {
        sessions_status_sessions_changed(core);
    }
    if (has_group) {
        if (!sessions_session_group_find(core, group)) {
            sessions_session_group_new(core, group);
        }
        sessions_session_group_add(core, group, session);
    }
    if (!upgr_read_session_tabs(core, &o, session)) {
        return upgr_fail(r, err, STR("a session's tabs don't read"));
    }
    // The session's place in the sessions row comes last; a build without it kept sessions in
    // number order.
    uint32_t order = vt_wire_left(&o) >= 4 ? vt_wire_get_u32(&o) : id;
    s = sessions_core_session(core, session);
    s->order = order;
    if (order >= core->objects->next_session_order) {
        core->objects->next_session_order = order + 1;
    }
    if (!s->has_current) {
        return upgr_fail(r, err, STR("a session has no tabs"));
    }
    return status_ok;
}

// --- clients --------------------------------------------------------------------------------------

// upgrade_restore_client: a client keeps its connection, so it only sees its screen drawn again;
// attached once every part has restored.
STATUS static enum status upgr_restore_client(struct sessions_core *core, struct sessions_upgrade_state *st,
                                       struct vt_wire_reader *r, struct error *err) {
    struct vt_wire_reader o = vt_wire_get_obj(r);
    struct sessions_client_record rec;
    sessions_client_record_init(&rec, core->a);
    if (!sessions_client_record_read(&o, &rec)) {
        sessions_client_record_drop(&rec);
        return upgr_fail(r, err, STR("a client's record doesn't read"));
    }
    uint32_t client;
    if (sessions_upgrade_client_from_record(core, &rec, &client, err) != status_ok) {
        sessions_client_record_drop(&rec);
        r->error = true;
        return status_failed;
    }
    bool panel = sessions_upgrade_skip_panel(&o);
    struct sessions_upgrade_attach a = {
        .flags = rec.flags, .client = client, .session = rec.session, .last = rec.last_session};
    sessions_client_record_drop(&rec);
    if (!panel) {
        return upgr_fail(r, err, STR("a client's side panel doesn't read"));
    }
    if (sessions_core_session(core, a.session) != nullptr) {
        upgr_attach_put(st, a);
    }
    return status_ok;
}

// upgrade_attach_clients' each: opened, its session set with no hook, focus as it was, its last
// session, the root table, attached.
STATUS static enum status upgr_attach_restored(struct sessions_core *core, const struct sessions_upgrade_attach *a,
                                        struct error *err) {
    if (sessions_client_open(core, a->client, err) != status_ok) {
        return status_failed;
    }
    sessions_client_set_session(core, a->client, &a->session);
    struct sessions_client *c = sessions_core_client(core, a->client);
    if (c != nullptr) {
        if ((a->flags & SESSIONS_CLIENT_FOCUSED) == 0) {
            c->flags &= ~SESSIONS_CLIENT_FOCUSED;
        }
        c->has_last_session = sessions_core_session(core, a->last) != nullptr;
        c->last_session = c->has_last_session ? a->last : 0;
    }
    sessions_client_set_key_table(core, a->client, nullptr);
    c = sessions_core_client(core, a->client);
    if (c != nullptr) {
        c->flags |= SESSIONS_CLIENT_ATTACHED;
    }
    return status_ok;
}

// upgrade_attach_clients: each restored client attached to its session, as the old build had it.
STATUS static enum status upgr_attach_clients(struct sessions_core *core, struct sessions_upgrade_state *st,
                                       struct error *err) {
    enum status result = status_ok;
    for (size_t i = 0; i < st->nattaches && result == status_ok; i++) {
        const struct sessions_upgrade_attach *a = &st->attaches[i];
        if (sessions_core_client(core, a->client) == nullptr || sessions_core_session(core, a->session) == nullptr) {
            continue;
        }
        if (upgr_attach_restored(core, a, err) != status_ok) {
            str why = error_text(err);
            sessions_log_debug("upgrade_attach_clients: %.*s", (int)why.len, why.ptr);
            error_set(err, "can't take over the clients");
            result = status_failed;
        }
    }
    upgr_attaches_clear(st);
    return result;
}

// --- the move's steps -----------------------------------------------------------------------------

static void upgr_log_step(str step, str pane) {
    struct sessions_log_field fields[2] = {
        {.key = STR("step"), .value = step},
        {.key = STR("pane"), .value = pane},
    };
    sessions_log_event(STR("upgrade-server hands over"), fields, pane.len != 0 ? 2 : 1);
}

// upgrade_stop_pane: stop reading a terminal and parse what was read, so the new server starts at
// the next byte; what the program hasn't taken is kept for the record.
static void upgr_stop_pane(struct sessions_core *core, struct sessions_upgrade_state *st, uint32_t pane, bool log) {
    struct sessions_pane *wp = sessions_core_pane(core, pane);
    if (wp == nullptr || wp->pty == nullptr) {
        return;
    }
    struct platform_pty_stopped stopped;
    platform_pty_stop(wp->pty, &stopped);
    if (log && stopped.stalled) {
        struct buf name;
        buf_init(&name, core->a);
        buf_format(&name, "%%%u", pane);
        upgr_log_step(STR("a pane's console didn't take its input in 5 s; what it hasn't taken goes to the new build"),
                      buf_str(&name));
        buf_drop(&name);
    }
    if (log) {
        sessions_log_debug("upgrade: %%%u stopped with %zu bytes left, %zu to send", pane, stopped.output.len,
                           stopped.left.len);
    }
    if (stopped.left.len != 0) {
        upgr_bytes_put(st->a, &st->unsent, &st->nunsent, &st->unsent_cap, pane, buf_str(&stopped.left));
    }
    sessions_pane_upgrade_feed(core, pane, buf_str(&stopped.output));
    platform_pty_stopped_drop(&stopped);
}

// A copy of the panes' numbers, which a step may change.
static struct sessions_id_list upgr_pane_ids(const struct sessions_core *core) {
    struct sessions_id_list l = {0};
    for (size_t i = 0; i < vt_map_count(&core->panes); i++) {
        const struct sessions_core_pane_entry *e = vt_map_at(&core->panes, i);
        sessions_id_list_push(core->a, &l, e->id);
    }
    return l;
}

static struct sessions_id_list upgr_client_ids(const struct sessions_core *core) {
    struct sessions_id_list l = {0};
    for (size_t i = 0; i < vt_map_count(&core->clients); i++) {
        const struct sessions_core_client_entry *e = vt_map_at(&core->clients, i);
        sessions_id_list_push(core->a, &l, e->id);
    }
    return l;
}

// The clients the new build takes over: each with a connection. A client with none is an app's,
// on the core's door (a World's, requests' app.c, or a window's channel, window's channel.c): it
// isn't handed over, since its app starts again in the new build and makes its own (ORD-909).
static struct sessions_id_list upgr_handed_client_ids(const struct sessions_core *core) {
    struct sessions_id_list l = {0};
    for (size_t i = 0; i < vt_map_count(&core->clients); i++) {
        const struct sessions_core_client_entry *e = vt_map_at(&core->clients, i);
        if (e->client != nullptr && e->client->has_peer) {
            sessions_id_list_push(core->a, &l, e->id);
        }
    }
    return l;
}

// Reads a pane's terminal again (false if it can't, the pane then exited).
static bool upgr_resume_pty(struct sessions_core *core, uint32_t pane) {
    struct sessions_pane *wp = sessions_core_pane(core, pane);
    if (wp == nullptr || wp->pty == nullptr) {
        return false;
    }
    struct platform_queue *q = platform_reactor_sender(core->reactor);
    struct error e;
    enum status st = platform_pty_resume(wp->pty, q, &e);
    platform_queue_unref(q);
    if (st != status_ok) {
        wp->flags |= SESSIONS_PANE_EXITED;
        return false;
    }
    return true;
}

// upgrade_resume_panes: read each terminal again after a move that didn't happen, giving it first
// what upgr_stop_pane kept.
static void upgr_resume_panes(struct sessions_core *core, struct sessions_upgrade_state *st) {
    struct sessions_id_list panes = upgr_pane_ids(core);
    struct buf kept;
    buf_init(&kept, core->a);
    for (size_t i = 0; i < panes.len; i++) {
        uint32_t pane = panes.items[i];
        buf_clear(&kept);
        bool has = upgr_bytes_take(st->unsent, &st->nunsent, pane, &kept);
        if (!upgr_resume_pty(core, pane) || !has) {
            continue;
        }
        struct error e;
        if (platform_pty_write(sessions_core_pane(core, pane)->pty, buf_str(&kept), &e) != status_ok) {
            sessions_log_debug("upgrade: %%%u can't be given what it kept", pane);
        }
    }
    buf_drop(&kept);
    sessions_id_list_drop(core->a, &panes);
    upgr_bytes_clear(st->a, &st->unsent, &st->nunsent, &st->unsent_cap);
}

// upgrade_give_input: the terminal is read now; give its program what was kept for it, first.
static void upgr_give_input(struct sessions_core *core, struct sessions_upgrade_state *st, uint32_t pane) {
    struct buf data;
    buf_init(&data, core->a);
    if (upgr_bytes_take(st->inputs, &st->ninputs, pane, &data)) {
        sessions_log_debug("upgrade: %%%u given %zu bytes kept for it", pane, data.len);
        sessions_pane_write(core, pane, buf_str(&data));
    }
    buf_drop(&data);
}

// win32_process_watch: the pane's program watched for its exit.
static void upgr_process_watch(struct sessions_core *core, uint32_t pane) {
    const struct sessions_pane *wp = sessions_core_pane(core, pane);
    if (wp == nullptr || !wp->has_pid) {
        return;
    }
    struct platform_queue *q = platform_reactor_sender(core->reactor);
    struct error e;
    if (platform_watch(wp->pid, q, &e) != status_ok) {
        str why = error_text(&e);
        sessions_log_debug("upgrade: can't watch %%%u's program %u: %.*s", pane, wp->pid, (int)why.len, why.ptr);
    }
    platform_queue_unref(q);
}

// A native pane's program watched for its exit, the old build having started it (so on Linux it is
// no child of this one); whether the pane is a running native one. One that can't be watched has
// ended or will be missed, and is taken as ended.
static bool upgr_native_watch(struct sessions_core *core, uint32_t pane) {
    struct sessions_pane *wp = sessions_core_pane(core, pane);
    if (wp == nullptr || !wp->native_running) {
        return false;
    }
    // An app in process, which the world's entry started again in its pane as this build took over
    // (ORD-817): it has no process to watch.
    if (wp->native_app) {
        return true;
    }
    struct error e;
    if (!wp->has_pid || platform_watch_adopted(wp->pid, platform_reactor_sender(core->reactor), &e) != status_ok) {
        sessions_log_debug("upgrade: can't watch native %%%u's program %u", pane, wp->pid);
        sessions_native_stop(core, wp, false);
        wp->flags |= SESSIONS_PANE_EXITED;
    }
    return true;
}

// upgrade_send_all: each terminal's output into its connection, then every connection given up to
// UPGR_FLUSH_MS to take what is queued.
static bool upgr_flush_clients(struct sessions_core *core) {
    sessions_tty_write_all(core);
    size_t n = vt_map_count(&core->clients);
    if (n == 0) {
        return true;
    }
    struct platform_connection **conns = ALLOC(core->a, struct platform_connection *, n);
    size_t count = 0;
    for (size_t i = 0; i < n; i++) {
        const struct sessions_core_client_entry *e = vt_map_at(&core->clients, i);
        if (e->client->has_peer) {
            conns[count] = e->client->peer.conn;
            count++;
        }
    }
    bool drained = platform_connection_drained_within(conns, count, UPGR_FLUSH_MS);
    ALLOC_DROP(core->a, conns, n);
    return drained;
}

// upgrade_save: the stream for the new build, with handles that are its own.
STATUS static enum status upgr_save_all(struct sessions_core *core, struct sessions_upgrade_state *st, struct buf *w,
                                 struct error *err) {
    struct buf o;
    buf_init(&o, core->a);
    uint32_t next_tab;
    uint32_t next_pane;
    sessions_pane_next_ids(core, &next_tab, &next_pane);
    sessions_wire_put_time(&o, true, core->start_time);
    vt_wire_put_u32(&o, core->next.session);
    vt_wire_put_u32(&o, next_tab);
    vt_wire_put_u32(&o, next_pane);
    // Client numbers, carried from stream v6.
    vt_wire_put_u32(&o, sessions_client_next_id(core));
    // The client showing the session set's offer, which the new build shows it again (ORD-114).
    str offer;
    bool has_offer = sessions_restore_set_offer_carry(core, &offer);
    vt_wire_put_str(&o, has_offer ? &offer : nullptr);
    vt_wire_put_obj(w, &o);
    buf_drop(&o);

    sessions_options_upgrade_save(core, (struct sessions_place){SESSIONS_PLACE_SERVER, 0}, w);
    sessions_options_upgrade_save(core, (struct sessions_place){SESSIONS_PLACE_GLOBAL_SESSION, 0}, w);
    sessions_options_upgrade_save(core, (struct sessions_place){SESSIONS_PLACE_GLOBAL_TAB, 0}, w);
    sessions_upgrade_save_environ(w, core->environment);
    sessions_upgrade_save_keys(core, w);
    sessions_paste_upgrade_save(core, w);

    size_t ntabs = vt_map_count(&core->tabs);
    struct sessions_id_list tabs = {0};
    for (size_t i = 0; i < ntabs; i++) {
        const struct sessions_core_tab_entry *e = vt_map_at(&core->tabs, i);
        sessions_id_list_push(core->a, &tabs, e->id);
    }
    vt_wire_put_u32(w, (uint32_t)tabs.len);
    for (size_t i = 0; i < tabs.len; i++) {
        if (upgr_save_window(core, st, w, tabs.items[i], err) != status_ok) {
            str why = error_text(err);
            sessions_log_debug("upgrade_save_window: %.*s", (int)why.len, why.ptr);
            sessions_id_list_drop(core->a, &tabs);
            error_set(err, "can't hand over a pane's console");
            return status_failed;
        }
    }
    sessions_id_list_drop(core->a, &tabs);
    size_t nsessions = vt_map_count(&core->sessions);
    vt_wire_put_u32(w, (uint32_t)nsessions);
    for (size_t i = 0; i < nsessions; i++) {
        const struct sessions_core_session_entry *e = vt_map_at(&core->sessions, i);
        upgr_save_session(core, w, e->session);
    }
    struct sessions_id_list clients = upgr_handed_client_ids(core);
    vt_wire_put_u32(w, (uint32_t)clients.len);
    for (size_t i = 0; i < clients.len; i++) {
        struct sessions_client_record rec;
        sessions_client_record_init(&rec, core->a);
        if (sessions_upgrade_client_record(core, clients.items[i], &rec, err) != status_ok) {
            sessions_client_record_drop(&rec);
            sessions_id_list_drop(core->a, &clients);
            error_set(err, "can't hand over a client");
            return status_failed;
        }
        buf_init(&o, core->a);
        sessions_client_record_write(&rec, &o);
        vt_wire_put_obj(w, &o);
        buf_drop(&o);
        sessions_client_record_drop(&rec);
    }

    // The command clients waiting on a channel, by number, and the channels signalled with nobody
    // waiting (cmd-wait-for.c).
    uint32_t nwaiting = 0;
    str channel;
    for (size_t i = 0; i < clients.len; i++) {
        if (sessions_channel_client_channel(core, clients.items[i], &channel)) {
            nwaiting++;
        }
    }
    vt_wire_put_u32(w, nwaiting);
    for (size_t i = 0; i < clients.len; i++) {
        if (sessions_channel_client_channel(core, clients.items[i], &channel)) {
            vt_wire_put_u32(w, clients.items[i]);
            vt_wire_put_str(w, &channel);
        }
    }
    sessions_id_list_drop(core->a, &clients);
    size_t nwoken = sessions_channel_woken_count(core);
    vt_wire_put_u32(w, (uint32_t)nwoken);
    for (size_t i = 0; i < nwoken; i++) {
        str name = sessions_channel_woken_at(core, i);
        vt_wire_put_str(w, &name);
    }
    return status_ok;
}

// upgrade_restore_waits: the command clients the old build carried waiting on a channel, each
// waiting there again, and the channels signalled with nobody waiting.
STATUS static enum status upgr_restore_waits(struct sessions_core *core, struct vt_wire_reader *r, struct error *err) {
    if (vt_wire_left(r) == 0) {
        return status_ok;
    }
    uint32_t n = vt_wire_get_u32(r);
    if (!upgr_count_ok(r, n)) {
        return upgr_fail(r, err, STR("can't take over the waits on channels"));
    }
    for (uint32_t i = 0; i < n; i++) {
        uint32_t client = vt_wire_get_u32(r);
        str name;
        if (!vt_wire_get_str(r, &name) || r->error) {
            return upgr_fail(r, err, STR("can't take over the waits on channels"));
        }
        if (sessions_core_client(core, client) != nullptr) {
            sessions_channel_carry(core, name, client);
        }
    }
    n = vt_wire_get_u32(r);
    if (!upgr_count_ok(r, n)) {
        return upgr_fail(r, err, STR("can't take over the waits on channels"));
    }
    for (uint32_t i = 0; i < n; i++) {
        str name;
        if (!vt_wire_get_str(r, &name) || r->error) {
            return upgr_fail(r, err, STR("can't take over the waits on channels"));
        }
        sessions_channel_carry_woken(core, name);
    }
    return status_ok;
}

// --- sessions' part -------------------------------------------------------------------------------

static bool upgr_sessions_busy(const struct sessions_core *core, void *self, struct buf *why) {
    (void)self;
    return sessions_upgrade_busy(core, why);
}

// sessions_prepare: every client sent what is queued for it, the prompt history saved.
STATUS static enum status upgr_sessions_prepare(struct sessions_core *core, void *self, struct error *err) {
    (void)self;
    if (!upgr_flush_clients(core)) {
        error_set(err, "a client is not reading");
        return status_failed;
    }
    sessions_status_prompt_save_history(core);
    return status_ok;
}

// sessions_quiesce.
STATUS static enum status upgr_sessions_quiesce(struct sessions_core *core, void *self, struct error *err) {
    (void)err;
    struct sessions_upgrade_state *st = self;
    upgr_log_step(STR("stopping the panes' consoles"), STR(""));
    struct sessions_id_list panes = upgr_pane_ids(core);
    for (size_t i = 0; i < panes.len; i++) {
        upgr_stop_pane(core, st, panes.items[i], true);
    }
    sessions_id_list_drop(core->a, &panes);
    return status_ok;
}

STATUS static enum status upgr_sessions_save(struct sessions_core *core, void *self, struct buf *w, struct error *err) {
    return upgr_save_all(core, self, w, err);
}

static void upgr_part_failed(struct sessions_core *core, void *self, str cause) {
    (void)core;
    (void)self;
    (void)cause;
}

// sessions_resume: the move failed: read the panes again and draw every client.
static void upgr_sessions_resume(struct sessions_core *core, void *self) {
    upgr_resume_panes(core, self);
    struct sessions_id_list clients = upgr_client_ids(core);
    for (size_t i = 0; i < clients.len; i++) {
        struct sessions_client *c = sessions_core_client(core, clients.items[i]);
        // Its connection stopped being read as it was saved for the new build.
        struct error e;
        if (c != nullptr && c->has_peer && platform_connection_resume_reading(c->peer.conn, &e) != status_ok) {
            sessions_log_debug("upgrade: client %u can't be read again", clients.items[i]);
        }
        sessions_server_redraw_client(core, clients.items[i]);
    }
    sessions_id_list_drop(core->a, &clients);
}

// The global options, environment, key bindings and buffers.
STATUS static enum status upgr_restore_globals(struct sessions_core *core, struct vt_wire_reader *r,
                                        struct error *err) {
    enum sessions_place_kind places[3] = {SESSIONS_PLACE_SERVER, SESSIONS_PLACE_GLOBAL_SESSION,
                                          SESSIONS_PLACE_GLOBAL_TAB};
    for (size_t i = 0; i < 3; i++) {
        if (sessions_options_upgrade_restore(core, (struct sessions_place){places[i], 0}, r, err) != status_ok) {
            return status_failed;
        }
    }
    // The old server's global environment replaces the one built from this process's, which holds
    // what was removed since. The platform keeps TMUX_UPGRADE from it.
    struct sessions_environment *env = sessions_environment_new(core->a);
    if (sessions_upgrade_restore_environ(r, env, err) != status_ok) {
        sessions_environment_free(core->a, env);
        return status_failed;
    }
    sessions_environment_free(core->a, core->environment);
    core->environment = env;
    if (sessions_upgrade_restore_keys(core, r, err) != status_ok) {
        return status_failed;
    }
    return sessions_paste_upgrade_restore(core, r, err);
}

// The tabs, then the sessions linking them.
STATUS static enum status upgr_restore_objects(struct sessions_core *core, struct sessions_upgrade_state *st,
                                        struct vt_wire_reader *r, struct error *err) {
    uint32_t n = vt_wire_get_u32(r);
    if (!upgr_count_ok(r, n)) {
        return upgr_fail(r, err, STR("can't rebuild the windows: " SESSIONS_HANDOVER_SHORT));
    }
    for (uint32_t i = 0; i < n; i++) {
        if (upgr_restore_window(core, st, r, err) != status_ok) {
            return UPGR_PREFIX(err, "can't rebuild the windows");
        }
    }
    n = vt_wire_get_u32(r);
    if (!upgr_count_ok(r, n)) {
        return upgr_fail(r, err, STR("can't rebuild the sessions: " SESSIONS_HANDOVER_SHORT));
    }
    for (uint32_t i = 0; i < n; i++) {
        if (upgr_restore_session(core, r, err) != status_ok) {
            return UPGR_PREFIX(err, "can't rebuild the sessions");
        }
    }
    return status_ok;
}

// sessions_restore. Version 2's panes carry a console of our own on Windows; version 1's had one
// that was a program of its own, refused here, so the old build carries on with its panes. The rest
// of the record is the same.
STATUS static enum status upgr_sessions_restore(struct sessions_core *core, void *self, struct vt_wire_reader *r,
                                         uint32_t version, struct error *err) {
    struct sessions_upgrade_state *st = self;
    core->restore->upgrading = true;
    // This build's default key bindings are queued; set them first.
    while (sessions_queue_next(core, nullptr) != 0) {
    }

    struct vt_wire_reader o = vt_wire_get_obj(r);
    int64_t start = 0;
    if (sessions_wire_get_time(&o, &start)) {
        core->start_time = start;
    }
    uint32_t next_session = vt_wire_get_u32(&o);
    uint32_t next_tab = vt_wire_get_u32(&o);
    uint32_t next_pane = vt_wire_get_u32(&o);
    uint32_t next_client = vt_wire_get_u32(&o);
    str offer = STR("");
    bool has_offer = vt_wire_get_str(&o, &offer);
    if (o.error) {
        return upgr_fail(r, err, STR(SESSIONS_HANDOVER_SHORT));
    }
    sessions_client_set_next_id(core, next_client);
    sessions_restore_set_upgraded(core, has_offer ? &offer : nullptr);

    if (upgr_restore_globals(core, r, err) != status_ok) {
        str why = error_text(err);
        sessions_log_debug("sessions_restore: %.*s", (int)why.len, why.ptr);
        r->error = true;
        error_set(err, "can't read the options");
        return status_failed;
    }
    st->old_consoles = version == 1;
    enum status objects = upgr_restore_objects(core, st, r, err);
    st->old_consoles = false;
    if (objects != status_ok) {
        r->error = true;
        return status_failed;
    }
    sessions_pane_set_next_ids(core, next_tab, next_pane);
    core->next.session = next_session;
    upgr_copies_apply(core, st);

    uint32_t n = vt_wire_get_u32(r);
    if (!upgr_count_ok(r, n)) {
        return upgr_fail(r, err, STR("can't take over the clients: " SESSIONS_HANDOVER_SHORT));
    }
    for (uint32_t i = 0; i < n; i++) {
        if (upgr_restore_client(core, st, r, err) != status_ok) {
            return UPGR_PREFIX(err, "can't take over the clients");
        }
    }
    if (upgr_restore_waits(core, r, err) != status_ok) {
        return status_failed;
    }
    core->config_finished = true;
    sessions_status_prompt_load_history(core);
    return status_ok;
}

// sessions_adopt: clients attached, and on Windows every pane's job held before the old build exits
// (a job whose last handle closes ends everything in it).
STATUS static enum status upgr_sessions_adopt(struct sessions_core *core, void *self, struct error *err) {
    if (upgr_attach_clients(core, self, err) != status_ok) {
        return status_failed;
    }
#ifdef _WIN32
    for (size_t i = 0; i < vt_map_count(&core->panes); i++) {
        const struct sessions_core_pane_entry *e = vt_map_at(&core->panes, i);
        if ((e->pane->pty != nullptr || e->pane->native_running) && e->pane->has_pid) {
            platform_jobs_keep(e->pane->pid);
        }
    }
#endif
    return status_ok;
}

// sessions_start: the old server has gone; start reading, giving each program first what was kept
// for it, and ask each terminal again for what it reports.
static void upgr_sessions_start(struct sessions_core *core, void *self) {
    struct sessions_upgrade_state *st = self;
    struct sessions_id_list panes = upgr_pane_ids(core);
    for (size_t i = 0; i < panes.len; i++) {
        if (upgr_native_watch(core, panes.items[i]) || !upgr_resume_pty(core, panes.items[i])) {
            continue;
        }
        upgr_give_input(core, st, panes.items[i]);
        upgr_process_watch(core, panes.items[i]);
    }
    sessions_id_list_drop(core->a, &panes);
    upgr_bytes_clear(st->a, &st->inputs, &st->ninputs, &st->inputs_cap);
    sessions_resize_recalculate_sizes(core);
    struct sessions_id_list clients = upgr_client_ids(core);
    for (size_t i = 0; i < clients.len; i++) {
        sessions_server_redraw_client(core, clients.items[i]);
        sessions_tty_send_requests(core, clients.items[i]);
    }
    sessions_id_list_drop(core->a, &clients);
    core->restore->upgrading = false;
}

// sessions_moved: the starts queued only now, with the options the old build
// carried; the set written; each tab's focus told.
static void upgr_sessions_moved(struct sessions_core *core, void *self) {
    (void)self;
    sessions_core_raise(core, &(struct sessions_event){.kind = SESSIONS_EVENT_DEFAULTS_LATE});
    sessions_restore_set_changed(core);
    sessions_restore_set_moved(core);
    struct sessions_id_list tabs = {0};
    for (size_t i = 0; i < vt_map_count(&core->tabs); i++) {
        const struct sessions_core_tab_entry *e = vt_map_at(&core->tabs, i);
        sessions_id_list_push(core->a, &tabs, e->id);
    }
    for (size_t i = 0; i < tabs.len; i++) {
        sessions_tab_update_focus(core, tabs.items[i]);
    }
    sessions_id_list_drop(core->a, &tabs);
}

// --- the platform's part --------------------------------------------------------------------------

#ifdef _WIN32
// The hand-over's platform records as the platform's state.
static bool upgr_state_get(void *self, str name, struct buf *out) {
    str value;
    if (!sessions_handover_platform_get(self, name, &value)) {
        return false;
    }
    buf_put(out, value);
    return true;
}

static void upgr_state_set(void *self, str name, str value) {
    sessions_handover_platform_set(self, name, value);
}

static void upgr_state_remove(void *self, str name) {
    sessions_handover_platform_remove(self, name);
}

static struct platform_state upgr_platform_state(struct sessions_core *core) {
    return (struct platform_state){
        .self = &core->restore->handover, .get = upgr_state_get, .set = upgr_state_set, .remove = upgr_state_remove};
}
#endif

static bool upgr_platform_busy(const struct sessions_core *core, void *self, struct buf *why) {
    (void)core;
    (void)self;
    (void)why;
    return false;
}

STATUS static enum status upgr_part_ok(struct sessions_core *core, void *self, struct error *err) {
    (void)core;
    (void)self;
    (void)err;
    return status_ok;
}

static void upgr_part_nothing(struct sessions_core *core, void *self) {
    (void)core;
    (void)self;
}

// The pipes' record: on Windows the discovery pipe, the port, the nonces and the socket; on Unix
// the socket's descriptor number.
static void upgr_write_pipes(struct buf *w, const struct platform_listener_handoff *p) {
#ifdef _WIN32
    vt_wire_put_u64(w, p->pipe);
    vt_wire_put_u32(w, p->port);
    upgr_put_buf(w, &p->nonces, true);
    vt_wire_put_data(w, buf_str(&p->listen));
#else
    uint32_t fd = UINT32_MAX;
    if (!upgr_fd_number(buf_str(&p->listen), &fd)) {
        fd = UINT32_MAX;
    }
    vt_wire_put_u32(w, fd);
#endif
}

static bool upgr_read_pipes(struct vt_wire_reader *r, uint32_t version, struct platform_listener_handoff *p) {
#ifdef _WIN32
    p->pipe = vt_wire_get_u64(r);
    p->port = (uint16_t)vt_wire_get_u32(r);
    str nonces = STR("");
    (void)vt_wire_get_str(r, &nonces);
    buf_put(&p->nonces, nonces);
    if (version == 1) {
        // A build before version 2 hands over a second pipe here, its copy in this process: closed.
        struct platform_file second = {.handle = (intptr_t)vt_wire_get_u64(r)};
        if (!r->error && second.handle != 0) {
            platform_file_close(&second);
        }
    }
    buf_put(&p->listen, vt_wire_get_data(r));
    if (p->listen.len == 0) {
        r->error = true;
    }
#else
    (void)version;
    uint32_t fd = vt_wire_get_u32(r);
    buf_format(&p->listen, "%u", fd);
#endif
    return !r->error;
}

// platform_part_save: the socket and pipes copied into the new build, then the platform's records,
// which this build carries on keeping its own of. On Windows they are copied into its process,
// started before the parts save; on Linux and macOS it inherits the socket's descriptor, and is
// started only after they have saved (move's conductor.c), so there is no process to open yet
// (ORD-921).
STATUS static enum status upgr_platform_save(struct sessions_core *core, void *self, struct buf *w, struct error *err) {
    (void)self;
    if (core->server->listener == nullptr) {
        error_set(err, "can't hand over the server's socket: it has none");
        return status_failed;
    }
    struct platform_process child = {.pid = 0, .handle = -1};
#ifdef _WIN32
    if (upgr_child(core, &child, err) != status_ok) {
        return UPGR_PREFIX(err, "can't hand over the server's socket");
    }
#endif
    struct platform_listener_handoff pipes = {0};
    enum status st = platform_listener_export(core->server->listener, &child, &pipes, err);
    if (st != status_ok) {
        platform_process_close(&child);
        return UPGR_PREFIX(err, "can't hand over the server's socket");
    }
    upgr_write_pipes(w, &pipes);
    struct sessions_handover_state *h = &core->restore->handover;
#ifdef _WIN32
    // The jobs' completion port, which they tell and no other, with the process records and the
    // moved panes' jobs that tell another server's (win32_pane_names_export).
    sessions_handover_platform_clear(h);
    struct platform_state state = upgr_platform_state(core);
    platform_jobs_names_export(&child, &state);
#else
    uint32_t fd;
    if (upgr_fd_number(buf_str(&pipes.listen), &fd)) {
        sessions_handover_keep_fd(core->a, h, (int32_t)fd);
    }
#endif
    platform_process_close(&child);
    platform_listener_handoff_drop(&pipes);
    vt_wire_put_u32(w, (uint32_t)h->platform_names.len);
    for (size_t i = 0; i < h->platform_names.len; i++) {
        upgr_put_buf(w, &h->platform_names.items[i], true);
        upgr_put_buf(w, &h->platform_values.items[i], true);
    }
    sessions_handover_platform_clear(h);
    return status_ok;
}

static void upgr_platform_resume(struct sessions_core *core, void *self) {
    (void)self;
    if (core->server->listener != nullptr) {
        platform_listener_resume(core->server->listener);
    }
}

// platform_part_restore.
STATUS static enum status upgr_platform_restore(struct sessions_core *core, void *self, struct vt_wire_reader *r,
                                         uint32_t version, struct error *err) {
    struct sessions_upgrade_state *st = self;
    upgr_pipes_clear(st);
    if (!upgr_read_pipes(r, version, &st->pipes)) {
        return upgr_fail(r, err, STR("can't take over the server's socket"));
    }
    st->has_pipes = true;
    uint32_t n = vt_wire_get_u32(r);
    if (!upgr_count_ok(r, n)) {
        return upgr_fail(r, err, STR("can't read the platform's records"));
    }
    for (uint32_t i = 0; i < n; i++) {
        str name;
        str value;
        bool has_name = vt_wire_get_str(r, &name);
        bool has_value = vt_wire_get_str(r, &value);
        if (r->error) {
            return upgr_fail(r, err, STR("can't read the platform's records"));
        }
        if (has_name && has_value) {
            sessions_handover_platform_set(&core->restore->handover, name, value);
        }
    }
#ifdef _WIN32
    struct platform_state state = upgr_platform_state(core);
    platform_jobs_names_import(&state);
#endif
    return status_ok;
}

// platform_part_adopt: the discovery pipes taken over.
STATUS static enum status upgr_platform_adopt(struct sessions_core *core, void *self, struct error *err) {
    struct sessions_upgrade_state *st = self;
    if (!st->has_pipes) {
        return status_ok;
    }
    struct platform_queue *q = platform_reactor_sender(core->reactor);
    struct platform_listener *l = nullptr;
    enum status result =
        platform_listener_import(buf_str(&core->server->socket_path), &st->pipes, q, &l, err);
    platform_queue_unref(q);
    upgr_pipes_clear(st);
    if (result != status_ok) {
        str why = error_text(err);
        sessions_log_debug("platform_part_adopt: %.*s", (int)why.len, why.ptr);
        error_set(err, "can't take over the discovery pipe");
        return status_failed;
    }
    core->server->listener = l;
    return status_ok;
}

void sessions_upgrade_register(struct sessions_core *core) {
    struct sessions_upgrade_state *st = &core->restore->upgrade;
    st->platform_part = (struct sessions_handover_part){
        .name = "platform",
        .version = 2,
        .oldest = 1,
        .self = st,
        .busy = upgr_platform_busy,
        .prepare = upgr_part_ok,
        .quiesce = upgr_part_ok,
        .save = upgr_platform_save,
        .failed = upgr_part_failed,
        .restore = upgr_platform_restore,
        .adopt = upgr_platform_adopt,
        .start = upgr_part_nothing,
        .moved = upgr_part_nothing,
        .resume = upgr_platform_resume,
    };
    st->sessions_part = (struct sessions_handover_part){
        .name = "sessions",
        .version = 2,
        .oldest = 1,
        .self = st,
        .busy = upgr_sessions_busy,
        .prepare = upgr_sessions_prepare,
        .quiesce = upgr_sessions_quiesce,
        .save = upgr_sessions_save,
        .failed = upgr_part_failed,
        .restore = upgr_sessions_restore,
        .adopt = upgr_sessions_adopt,
        .start = upgr_sessions_start,
        .moved = upgr_sessions_moved,
        .resume = upgr_sessions_resume,
    };
    sessions_registry_part(core->registry, &st->platform_part);
    sessions_registry_part(core->registry, &st->sessions_part);
}

// --- a pane moved to another server ---------------------------------------------------------------

enum status sessions_restore_export_pane(struct sessions_core *core, uint32_t pane, uint32_t server_pid, str file,
                                         struct error *err) {
#ifndef _WIN32
    (void)core;
    (void)pane;
    (void)server_pid;
    (void)file;
    error_set(err, "moving a pane is only on Windows");
    return status_failed;
#else
    const struct sessions_pane *wp = sessions_core_pane(core, pane);
    if (wp != nullptr && wp->native) {
        error_set(err, "a native pane's program draws over this server's connection, so it can't move to another");
        return status_failed;
    }
    if (wp == nullptr || wp->pty == nullptr || (wp->flags & SESSIONS_PANE_EXITED) != 0) {
        error_set(err, "the pane's program isn't running");
        return status_failed;
    }
    struct sessions_handover_child saved_child = core->restore->handover.child;
    core->restore->handover.child = (struct sessions_handover_child){.has_pid = true, .pid = server_pid};
    sessions_pane_reset_mode_all(core, pane);
    struct sessions_upgrade_state st;
    sessions_upgrade_state_init(&st, core->a);
    upgr_stop_pane(core, &st, pane, false);
    struct buf w;
    buf_init(&w, core->a);
    str magic = STR(UPGR_PANE_MAGIC);
    vt_wire_put_str(&w, &magic);
    vt_wire_put_u32(&w, UPGR_PANE_VERSION);
    struct error e;
    bool saved = upgr_save_pane(core, &st, &w, pane, &e) == status_ok;
    core->restore->handover.child = saved_child;
    // The pane's job goes with it (kb ordos-container-is-lifetime).
    struct buf job;
    buf_init(&job, core->a);
    uint64_t job_handle = 0;
    bool has_job = false;
    struct platform_process child;
    bool has_child = saved && platform_process_open(server_pid, &child, &e) == status_ok;
    wp = sessions_core_pane(core, pane);
    if (has_child && wp->has_pid) {
        has_job = platform_jobs_hand(wp->pid, &child, &job, &job_handle);
    }
    if (saved) {
        str name = buf_str(&job);
        vt_wire_put_str(&w, &name);
        vt_wire_put_u64(&w, has_job ? job_handle : 0);
    }
    bool written = saved && platform_file_write(file, buf_str(&w), &e) == status_ok;
    if (saved && !written) {
        (void)platform_file_remove(file, &e);
    }
    if (has_job && !written) {
        // Not moved after all: take the job back, close the copy given.
        platform_jobs_keep_named(wp->pid, buf_str(&job));
        (void)platform_jobs_close_given(&child, job_handle);
    }
    if (has_child) {
        platform_process_close(&child);
    }
    buf_drop(&job);
    buf_drop(&w);
    if (!saved || !written) {
        upgr_resume_panes(core, &st);
        sessions_upgrade_state_drop(&st);
        if (!saved) {
            error_set(err, "can't hand the console to process %u", server_pid);
        } else {
            error_set(err, "can't write %.*s", (int)file.len, file.ptr);
        }
        return status_failed;
    }
    sessions_upgrade_state_drop(&st);

    // The program is the other server's: let it go without ending it.
    struct sessions_pane *mp = sessions_core_pane(core, pane);
    platform_pty_forget(mp->pty);
    mp->pty = nullptr;
    mp->has_pid = false;
    mp->pid = 0;
    mp->status = (struct platform_exit_status){platform_exit_code, 0};
    mp->flags |= SESSIONS_PANE_EXITED | SESSIONS_PANE_STATUSREADY;
    struct sessions_place place = {SESSIONS_PLACE_PANE, pane};
    sessions_options_set_number(core, place, STR("remain-on-exit"), 1);
    struct buf why;
    buf_init(&why, core->a);
    buf_format(&why, "Moved to the tmux server with process %u", server_pid);
    sessions_options_set_string(core, place, STR("remain-on-exit-format"), false, buf_str(&why));
    buf_drop(&why);
    sessions_server_destroy_pane(core, pane, false);
    return status_ok;
#endif
}

enum status sessions_restore_import_pane(struct sessions_core *core, uint32_t pane, str file, struct error *err) {
#ifndef _WIN32
    (void)core;
    (void)pane;
    (void)file;
    error_set(err, "moving a pane is only on Windows");
    return status_failed;
#else
    const struct sessions_pane *wp = sessions_core_pane(core, pane);
    if (wp == nullptr) {
        error_set(err, "no pane %%%u", pane);
        return status_failed;
    }
    uint32_t sx = wp->sx;
    uint32_t sy = wp->sy;
    struct buf data;
    buf_init(&data, core->a);
    if (platform_file_read(file, &data, err) != status_ok) {
        buf_drop(&data);
        return UPGR_PREFIX(err, "%.*s", (int)file.len, file.ptr);
    }
    if (data.len == 0) {
        buf_drop(&data);
        error_set(err, "%.*s is empty", (int)file.len, file.ptr);
        return status_failed;
    }
    struct vt_wire_reader r = vt_wire_reader_init(buf_str(&data));
    str magic = STR("");
    bool has_magic = vt_wire_get_str(&r, &magic);
    uint32_t version = vt_wire_get_u32(&r);
    if (r.error || !has_magic || !str_eq(magic, STR(UPGR_PANE_MAGIC)) || version != UPGR_PANE_VERSION) {
        buf_drop(&data);
        error_set(err, "%.*s is not a pane this build can take", (int)file.len, file.ptr);
        return status_failed;
    }
    struct sessions_upgrade_state st;
    sessions_upgrade_state_init(&st, core->a);
    struct vt_wire_reader o = vt_wire_get_obj(&r);
    (void)vt_wire_get_u32(&o);
    struct error e;
    bool ok = !o.error && upgr_read_pane(core, &st, &o, pane, true, &e) == status_ok;
    // The pane's job, handed with it: hold it before anything else.
    str job = STR("");
    (void)vt_wire_get_str(&r, &job);
    uint64_t job_handle = vt_wire_get_u64(&r);
    wp = sessions_core_pane(core, pane);
    if (ok && !r.error && wp->has_pid) {
        platform_jobs_take(wp->pid, job, job_handle);
    }
    buf_drop(&data);
    if (!ok || !upgr_resume_pty(core, pane)) {
        struct sessions_pane *mp = sessions_core_pane(core, pane);
        if (mp->pty != nullptr) {
            platform_pty_close(mp->pty);
            platform_pty_free(mp->pty);
            mp->pty = nullptr;
        }
        sessions_upgrade_state_drop(&st);
        error_set(err, "can't take over the pane's console");
        return status_failed;
    }
    upgr_give_input(core, &st, pane);
    upgr_process_watch(core, pane);
    upgr_copies_apply(core, &st);
    sessions_upgrade_state_drop(&st);
    sessions_pane_resize(core, pane, sx, sy);
    return status_ok;
#endif
}
