// What an app asks of the core, as calls (calls.h; kb ix-is-functions-commands-only-in-the-shell). Each runs its work on
// the core's thread through the app's line and returns; the app waits on the line meanwhile (door.c). Each call's
// arguments and results are in a struct on the asking thread's stack: the core's side reads the arguments and writes
// the results there, made from the asker's allocator. Nothing here waits.
#include "sessions/calls.h"

#include "sessions/answer.h"
#include "sessions/command.h"
#include "sessions/commands.h"
#include "sessions/core.h"
#include "sessions/door.h"
#include "sessions/environment.h"
#include "sessions/options.h"
#include "sessions/pane.h"
#include "sessions/registry.h"
#include "sessions/restore.h"
#include "sessions/server.h"
#include "sessions/session.h"
#include "sessions/sort.h"
#include "sessions/status.h"
#include "sessions/tab.h"

#include "platform/thread.h"

#include <inttypes.h>
#include <stdarg.h>

// --- How a call is made

// What every call's work sets: how it failed, if it did.
struct calls_done {
    bool failed;
    enum sessions_call_failure kind;
    struct error error;
};

static void calls_fail(struct calls_done *d, enum sessions_call_failure kind, str why) {
    d->failed = true;
    d->kind = kind;
    error_set(&d->error, "%.*s", (int)why.len, why.ptr);
}

[[gnu::format(printf, 3, 4)]] static void calls_failf(struct calls_done *d, enum sessions_call_failure kind,
                                                      const char *format, ...) {
    struct buf text;
    buf_init(&text, alloc_heap_runtime());
    va_list args;
    va_start(args, format);
    buf_vformat(&text, format, args);
    va_end(args);
    calls_fail(d, kind, buf_str(&text));
    buf_drop(&text);
}

// Runs work(core, data) on the core through line, data's first member its calls_done; its failure, or the line's, into
// err.
STATUS static enum status calls_run(struct sessions_door_line *line, void (*work)(struct sessions_core *, void *),
                                    void *data, struct sessions_call_error *err) {
    struct calls_done *d = data;
    if (line == nullptr || !sessions_door_line_run(line, work, data)) {
        err->kind = sessions_call_no_core;
        error_set(&err->error, "%s", line == nullptr ? "not an app of this ix: only its apps call its core"
                                                    : "ix's core has ended");
        return status_failed;
    }
    if (d->failed) {
        err->kind = d->kind;
        err->error = d->error;
        return status_failed;
    }
    return status_ok;
}

// What target names, found as the core's objects: false for nothing here. An app names its own pane; the caller and
// typed text are a person's way of naming, the shell's.
static bool calls_find(const struct sessions_core *core, const struct lang_target *t, struct sessions_found *out) {
    *out = (struct sessions_found){0};
    if (t == nullptr) {
        return false;
    }
    uint32_t id = 0;
    if (lang_target_get_pane(t) != nullptr) {
        sessions_find_from_pane(core, lang_target_get_pane(t)->id, out);
    } else if (lang_target_get_tab(t) != nullptr) {
        sessions_find_from_tab(core, lang_target_get_tab(t)->id, out);
    } else if (lang_target_get_session(t) != nullptr) {
        id = lang_target_get_session(t)->id;
        if (sessions_core_session(core, id) == nullptr) {
            return false;
        }
        sessions_find_from_session(core, id, out);
    } else if (lang_target_get_session_named(t) != nullptr) {
        if (!sessions_session_find(core, *lang_target_get_session_named(t), &id)) {
            return false;
        }
        sessions_find_from_session(core, id, out);
    } else if (lang_target_get_client(t) != nullptr) {
        if (!sessions_find_client_by_name(core, lang_target_get_client(t)->name, &id)) {
            return false;
        }
        sessions_find_from_client(core, id, out);
    } else if (lang_target_get_tab_in(t) != nullptr) {
        const struct lang_tab_in *in = lang_target_get_tab_in(t);
        if (lang_tab_in_get_session_id(in) != nullptr) {
            id = lang_tab_in_get_session_id(in)->id;
        } else if (lang_tab_in_get_session_name(in) == nullptr ||
                   !sessions_session_find(core, *lang_tab_in_get_session_name(in), &id)) {
            return false;
        }
        const struct sessions_session *s = sessions_core_session(core, id);
        if (s == nullptr) {
            return false;
        }
        if (lang_tab_in_get_index(in) != nullptr) {
            return sessions_find_from_winlink(core, id, *lang_tab_in_get_index(in), out);
        }
        if (lang_tab_in_get_name(in) == nullptr) {
            sessions_find_from_session(core, id, out);
            return out->has_session;
        }
        for (size_t k = 0; k < vt_map_count(&s->tabs); k++) {
            const struct sessions_winlink *wl = vt_map_at(&s->tabs, k);
            const struct sessions_tab *tab = sessions_core_tab(core, wl->tab);
            if (tab != nullptr && str_eq(buf_str(&tab->name), *lang_tab_in_get_name(in))) {
                return sessions_find_from_winlink(core, id, wl->idx, out);
            }
        }
        return false;
    } else {
        return false;
    }
    return out->has_session;
}

// The client a call names ("": the best one of session, if any), false for none.
static bool calls_client(const struct sessions_core *core, str name, const uint32_t *session, uint32_t *client) {
    if (name.len > 0) {
        return sessions_find_client_by_name(core, name, client);
    }
    return sessions_find_best_client(core, session, client) || sessions_find_best_client(core, nullptr, client);
}

// The format context of what was found, for its record.
static struct sessions_format_context calls_context(const struct sessions_core *core, const struct sessions_found *at) {
    uint32_t client = 0;
    bool has_client = at->has_session && sessions_find_best_client(core, &at->session, &client);
    return (struct sessions_format_context){.has_client = has_client,
                                            .client = client,
                                            .has_session = at->has_session,
                                            .session = at->session,
                                            .has_tab = at->has_tab,
                                            .tab = at->tab,
                                            .has_pane = at->has_pane,
                                            .pane = at->pane};
}

// A record made in the core's heap, copied to the asker's.
static struct lang_record *calls_record_of(struct sessions_core *core, const struct sessions_format_context *ctx,
                                           const struct lang_field_ref *fields, size_t count, struct allocator *a) {
    struct lang_field_ref_list asked = {(struct lang_field_ref *)fields, count};
    struct lang_record *r = sessions_commands_record(core, ctx, &asked);
    struct lang_record *copy = lang_copy(a, &lang_record_desc, r);
    lang_free(core->a, &lang_record_desc, r);
    return copy;
}

// --- A record

struct record_call {
    struct calls_done done;
    const struct lang_target *target;
    const struct lang_field_ref *fields;
    size_t count;
    struct allocator *a;
    struct lang_record *out;
};

static void record_work(struct sessions_core *core, void *data) {
    struct record_call *c = data;
    struct sessions_found at = {0};
    // No target: the world's own fields alone (its socket, its version).
    if (c->target != nullptr && !calls_find(core, c->target, &at)) {
        calls_fail(&c->done, sessions_call_not_found, STR("no such pane, tab or session"));
        return;
    }
    struct sessions_format_context ctx = calls_context(core, &at);
    c->out = calls_record_of(core, &ctx, c->fields, c->count, c->a);
}

enum status sessions_call_record(struct sessions_door_line *line, const struct lang_target *target,
                                 const struct lang_field_ref *fields, size_t count, struct allocator *a,
                                 struct lang_record **out, struct sessions_call_error *err) {
    struct record_call c = {.target = target, .fields = fields, .count = count, .a = a};
    *out = nullptr;
    if (calls_run(line, record_work, &c, err) != status_ok) {
        return status_failed;
    }
    *out = c.out;
    return status_ok;
}

// --- Records

struct records_call {
    struct calls_done done;
    const struct lang_list *list;
    struct allocator *a;
    struct lang_records *out;
};

static void records_push(struct sessions_core *core, struct records_call *c, const struct sessions_found *at) {
    struct sessions_format_context ctx = calls_context(core, at);
    struct lang_record *r = calls_record_of(core, &ctx, c->list->fields.items, c->list->fields.len, c->a);
    struct lang_record *place = lang_list_push(c->a, &lang_record_desc, &c->out->records);
    *place = *r;
    ALLOC_DROP(c->a, r, 1);
}

// A winlink's panes, as pane list orders them.
static void records_panes_of(struct sessions_core *core, struct records_call *c,
                             const struct sessions_sort_criteria *crit, uint32_t session, uint32_t idx) {
    const struct sessions_session *s = sessions_core_session(core, session);
    const struct sessions_winlink *wl = s == nullptr ? nullptr : sessions_session_winlink(s, idx);
    if (wl == nullptr) {
        return;
    }
    struct sessions_id_list panes = sessions_sort_panes_tab(core, wl->tab, crit);
    for (size_t i = 0; i < panes.len; i++) {
        struct sessions_found at = {.has_session = true,
                                    .session = session,
                                    .has_tab = true,
                                    .tab = wl->tab,
                                    .has_tab_index = true,
                                    .tab_index = idx,
                                    .has_pane = true,
                                    .pane = panes.items[i]};
        records_push(core, c, &at);
    }
    sessions_id_list_drop(core->a, &panes);
}

static void records_work(struct sessions_core *core, void *data) {
    struct records_call *c = data;
    const struct lang_list *l = c->list;
    if (l->has_format || l->has_filter) {
        calls_fail(&c->done, sessions_call_failed, STR("a list's format and filter are a person's: an app names fields"));
        return;
    }
    bool all = l->scope == lang_list_scope_all;
    struct sessions_found at = {0};
    if (!all && l->kind != lang_list_sessions && !calls_find(core, l->target, &at)) {
        calls_fail(&c->done, sessions_call_not_found, STR("no such pane, tab or session"));
        return;
    }
    struct sessions_sort_criteria crit =
        sessions_sort_criteria(sessions_sort_order_from_string(l->order.len == 0 ? nullptr : &l->order), l->reverse);
    c->out = lang_new(c->a, &lang_records_desc);
    switch (l->kind) {
    case lang_list_panes:
        if (all) {
            for (size_t i = 0; i < vt_map_count(&core->sessions); i++) {
                const struct sessions_core_session_entry *se = vt_map_at(&core->sessions, i);
                for (size_t k = 0; k < vt_map_count(&se->session->tabs); k++) {
                    const struct sessions_winlink *wl = vt_map_at(&se->session->tabs, k);
                    records_panes_of(core, c, &crit, se->id, wl->idx);
                }
            }
        } else if (l->scope == lang_list_scope_session) {
            const struct sessions_session *s = sessions_core_session(core, at.session);
            for (size_t k = 0; s != nullptr && k < vt_map_count(&s->tabs); k++) {
                const struct sessions_winlink *wl = vt_map_at(&s->tabs, k);
                records_panes_of(core, c, &crit, at.session, wl->idx);
            }
        } else if (at.has_tab_index) {
            records_panes_of(core, c, &crit, at.session, at.tab_index);
        }
        return;
    case lang_list_tabs: {
        size_t count = 0;
        struct sessions_winlink_ref *wls = all ? sessions_sort_winlinks(core, &crit, &count)
                                               : sessions_sort_winlinks_session(core, at.session, &crit, &count);
        for (size_t i = 0; i < count; i++) {
            struct sessions_found one;
            if (sessions_find_from_winlink(core, wls[i].session, wls[i].idx, &one)) {
                one.has_pane = false;
                records_push(core, c, &one);
            }
        }
        if (wls != nullptr) {
            ALLOC_DROP(core->a, wls, count);
        }
        return;
    }
    case lang_list_sessions: {
        struct sessions_id_list sessions = sessions_sort_sessions(core, &crit);
        for (size_t i = 0; i < sessions.len; i++) {
            struct sessions_found one = {.has_session = true, .session = sessions.items[i]};
            records_push(core, c, &one);
        }
        sessions_id_list_drop(core->a, &sessions);
        return;
    }
    case lang_list_clients:
    case lang_list_buffers:
        calls_fail(&c->done, sessions_call_failed, STR("an app lists panes, tabs and sessions"));
        return;
    }
}

enum status sessions_call_records(struct sessions_door_line *line, const struct lang_list *list, struct allocator *a,
                                  struct lang_records **out, struct sessions_call_error *err) {
    struct records_call c = {.list = list, .a = a};
    *out = nullptr;
    enum status s = calls_run(line, records_work, &c, err);
    if (s != status_ok && c.out != nullptr) {
        lang_free(a, &lang_records_desc, c.out);
        c.out = nullptr;
    }
    *out = c.out;
    return s;
}

// --- Options

// Where the options of at are, on the core; false (d told) for none.
static bool options_place(const struct sessions_core *core, const struct sessions_call_option_at *at,
                          struct sessions_place *place, struct calls_done *d) {
    if (at->scope == lang_option_scope_server) {
        *place = (struct sessions_place){.kind = SESSIONS_PLACE_SERVER};
        return true;
    }
    if (at->global && at->scope != lang_option_scope_pane) {
        *place = (struct sessions_place){
            .kind = at->scope == lang_option_scope_tab ? SESSIONS_PLACE_GLOBAL_TAB : SESSIONS_PLACE_GLOBAL_SESSION};
        return true;
    }
    struct sessions_found found;
    if (!calls_find(core, at->target, &found)) {
        calls_fail(d, sessions_call_not_found, STR("no such pane, tab or session"));
        return false;
    }
    switch (at->scope) {
    case lang_option_scope_session:
        *place = (struct sessions_place){.kind = SESSIONS_PLACE_SESSION, .id = found.session};
        return true;
    case lang_option_scope_tab:
        if (!found.has_tab) {
            break;
        }
        *place = (struct sessions_place){.kind = SESSIONS_PLACE_TAB, .id = found.tab};
        return true;
    case lang_option_scope_pane:
        if (!found.has_pane) {
            break;
        }
        *place = (struct sessions_place){.kind = SESSIONS_PLACE_PANE, .id = found.pane};
        return true;
    case lang_option_scope_server:
        break;
    }
    calls_fail(d, sessions_call_not_found, STR("no such pane or tab"));
    return false;
}

struct option_call {
    struct calls_done done;
    const struct sessions_call_option_at *at;
    str name;
    bool inherited;
    struct buf *out;
    bool set;
};

static void option_work(struct sessions_core *core, void *data) {
    struct option_call *c = data;
    struct sessions_place place;
    if (!options_place(core, c->at, &place, &c->done)) {
        return;
    }
    str name = c->name;
    bool has_idx = false;
    uint32_t idx = 0;
    if (!sessions_options_parse(c->name, &name, &has_idx, &idx)) {
        calls_failf(&c->done, sessions_call_failed, "invalid option: %.*s", (int)c->name.len, c->name.ptr);
        return;
    }
    const struct sessions_options *oo = sessions_options_at(core, place);
    const struct sessions_option_item *o = oo == nullptr ? nullptr : sessions_options_get_only(oo, name);
    if (o == nullptr && c->inherited) {
        o = sessions_options_get_item(core, place, name, nullptr);
    }
    if (o != nullptr && has_idx && sessions_options_array_get(o, idx) == nullptr) {
        o = nullptr;
    }
    if (o != nullptr) {
        c->set = true;
        sessions_options_to_string(c->out, o, has_idx ? &idx : nullptr, false);
    }
}

enum status sessions_call_option(struct sessions_door_line *line, const struct sessions_call_option_at *at, str name,
                                 bool inherited, struct buf *out, bool *set, struct sessions_call_error *err) {
    struct option_call c = {.at = at, .name = name, .inherited = inherited, .out = out};
    enum status s = calls_run(line, option_work, &c, err);
    if (set != nullptr) {
        *set = c.set;
    }
    return s;
}

// One set, or unset (value nullptr), as option set does it with no flags but -u; name may be an array's item,
// name[i].
static void option_set_one(struct sessions_core *core, struct calls_done *d, const struct sessions_call_option_at *at,
                           str full, const str *value) {
    struct sessions_place place;
    if (!options_place(core, at, &place, d)) {
        return;
    }
    str name = full;
    bool has_idx = false;
    uint32_t idx = 0;
    if (!sessions_options_parse(full, &name, &has_idx, &idx)) {
        calls_failf(d, sessions_call_failed, "invalid option: %.*s", (int)full.len, full.ptr);
        return;
    }
    bool user = str_starts_with(name, STR("@"));
    const struct sessions_option_entry *entry = user ? nullptr : sessions_options_table_find(core, name);
    if (!user && entry == nullptr) {
        calls_failf(d, sessions_call_failed, "invalid option: %.*s", (int)name.len, name.ptr);
        return;
    }
    const struct sessions_option_item *parent = user ? nullptr : sessions_options_get_item(core, place, name, nullptr);
    bool array = parent != nullptr && sessions_option_item_is_array(parent);
    if (has_idx && !array) {
        calls_failf(d, sessions_call_failed, "not an array: %.*s", (int)full.len, full.ptr);
        return;
    }
    if (array && !has_idx && value != nullptr) {
        calls_failf(d, sessions_call_failed, "%.*s is an array: a call sets one item of it, %.*s[i]", (int)name.len,
                    name.ptr, (int)name.len, name.ptr);
        return;
    }
    const struct sessions_options *oo = sessions_options_at(core, place);
    bool held = oo != nullptr && sessions_options_get_only(oo, name) != nullptr;
    struct error why;
    if (value == nullptr) {
        if (held && sessions_options_remove_or_default(core, place, name, has_idx ? &idx : nullptr, &why) != status_ok) {
            calls_fail(d, sessions_call_failed, error_text(&why));
            return;
        }
    } else if (user) {
        sessions_options_set_string(core, place, name, false, *value);
    } else if (has_idx) {
        if (!held) {
            sessions_options_empty(core, place, entry);
        }
        if (sessions_options_array_set(core, place, name, idx, value, false, &why) != status_ok) {
            calls_fail(d, sessions_call_failed, error_text(&why));
            return;
        }
    } else if (sessions_options_from_string(core, place, entry, name, value, false, &why) != status_ok) {
        calls_fail(d, sessions_call_failed, error_text(&why));
        return;
    }
    sessions_options_push_changes(core, name);
}

struct option_set_call {
    struct calls_done done;
    const struct sessions_call_option_at *at;
    str name;
    const str *value;
    const struct lang_option_set *many;
    size_t count;
};

static void option_set_work(struct sessions_core *core, void *data) {
    struct option_set_call *c = data;
    // What changes is reported once, as it ends up, as for a command.
    sessions_options_change_begin(core);
    if (c->many == nullptr) {
        option_set_one(core, &c->done, c->at, c->name, c->value);
    }
    for (size_t i = 0; c->many != nullptr && i < c->count && !c->done.failed; i++) {
        const struct lang_option_set *one = &c->many[i];
        struct sessions_call_option_at at = {.scope = one->scope, .global = one->global, .target = one->target};
        struct buf text;
        buf_init(&text, core->a);
        bool unset = one->value == nullptr || lang_value_get_unset(one->value) != nullptr;
        if (!unset && lang_value_get_text(one->value) != nullptr) {
            buf_put(&text, *lang_value_get_text(one->value));
        } else if (!unset && lang_value_get_number(one->value) != nullptr) {
            buf_format(&text, "%" PRId64, *lang_value_get_number(one->value));
        } else if (!unset && lang_value_get_flag(one->value) != nullptr) {
            buf_put(&text, *lang_value_get_flag(one->value) ? STR("on") : STR("off"));
        } else if (!unset) {
            calls_failf(&c->done, sessions_call_failed, "%.*s: an option is set from text, a number or a flag",
                        (int)one->name.len, one->name.ptr);
            buf_drop(&text);
            break;
        }
        str value = buf_str(&text);
        option_set_one(core, &c->done, &at, one->name, unset ? nullptr : &value);
        buf_drop(&text);
    }
    sessions_options_change_end(core);
    // A pane's marks say what it comes back as (a Claude window's session).
    sessions_restore_set_changed(core);
}

enum status sessions_call_option_set(struct sessions_door_line *line, const struct sessions_call_option_at *at,
                                     str name, const str *value, struct sessions_call_error *err) {
    struct option_set_call c = {.at = at, .name = name, .value = value};
    return calls_run(line, option_set_work, &c, err);
}

enum status sessions_call_options_set(struct sessions_door_line *line, const struct lang_option_set *options,
                                      size_t count, struct sessions_call_error *err) {
    struct option_set_call c = {.many = options, .count = count};
    return calls_run(line, option_set_work, &c, err);
}

// --- The tabs closed

struct tabs_closed_call {
    struct calls_done done;
    struct buf *out;
};

static void tabs_closed_work(struct sessions_core *core, void *data) {
    struct tabs_closed_call *c = data;
    sessions_restore_set_closed_text(core, c->out);
}

enum status sessions_call_tabs_closed(struct sessions_door_line *line, struct buf *out,
                                      struct sessions_call_error *err) {
    struct tabs_closed_call c = {.out = out};
    return calls_run(line, tabs_closed_work, &c, err);
}

// --- The environment

struct environment_call {
    struct calls_done done;
    struct allocator *a;
    struct lang_environment *out;
};

static void environment_work(struct sessions_core *core, void *data) {
    struct environment_call *c = data;
    c->out = lang_new(c->a, &lang_environment_desc);
    const struct sessions_environment *env = core->environment;
    for (size_t i = 0; env != nullptr && i < sessions_environment_count(env); i++) {
        const struct sessions_environment_entry *e = sessions_environment_at(env, i);
        if ((e->flags & SESSIONS_ENVIRON_HIDDEN) != 0) {
            continue;
        }
        struct lang_environment_variable *v = lang_list_push(c->a, &lang_environment_variable_desc, &c->out->variables);
        v->name = lang_str_copy(c->a, buf_str(&e->name));
        v->has_value = e->has_value;
        if (e->has_value) {
            v->value = lang_str_copy(c->a, buf_str(&e->value));
        }
    }
}

enum status sessions_call_environment(struct sessions_door_line *line, struct allocator *a,
                                      struct lang_environment **out, struct sessions_call_error *err) {
    struct environment_call c = {.a = a};
    enum status s = calls_run(line, environment_work, &c, err);
    *out = c.out;
    return s;
}

// --- Panes, tabs, sessions, clients

struct pane_call {
    struct calls_done done;
    uint32_t pane;
    const struct lang_program *program;
    const struct lang_app_run *run;
    const uint32_t *umask;
    bool native;
};

static bool pane_here(struct sessions_core *core, struct pane_call *c) {
    if (sessions_core_pane(core, c->pane) == nullptr) {
        calls_failf(&c->done, sessions_call_not_found, "no pane %%%" PRIu32, c->pane);
        return false;
    }
    return true;
}

// An app that a Claude session's tool runs only knows the pane its session is in (lang_app_caller's pane_named). Bare
// `claude-harness`, run that way, started a window there and so ended the session it was run by.
STATUS static enum status pane_may_take(uint32_t pane, struct sessions_call_error *err) {
    const struct lang_world *w = lang_world_current();
    const struct lang_app_caller *caller = w != nullptr ? lang_world_app_caller(w) : nullptr;
    if (caller == nullptr || !caller->has_pane || !caller->pane_named || caller->pane != pane) {
        return status_ok;
    }
    err->kind = sessions_call_failed;
    error_set(&err->error, "the pane is another app's, which only had this one run");
    return status_failed;
}

static void pane_select_work(struct sessions_core *core, void *data) {
    struct pane_call *c = data;
    if (pane_here(core, c)) {
        sessions_pane_select(core, nullptr, c->pane);
    }
}

enum status sessions_call_pane_select(struct sessions_door_line *line, uint32_t pane, struct sessions_call_error *err) {
    struct pane_call c = {.pane = pane};
    return calls_run(line, pane_select_work, &c, err);
}

static void pane_respawn_work(struct sessions_core *core, void *data) {
    struct pane_call *c = data;
    struct error why;
    if (pane_here(core, c) && sessions_pane_respawn(core, nullptr, c->pane, c->program, c->native, &why) != status_ok) {
        calls_fail(&c->done, sessions_call_failed, error_text(&why));
    }
    sessions_restore_set_changed(core);
}

enum status sessions_call_pane_respawn(struct sessions_door_line *line, uint32_t pane,
                                       const struct lang_program *program, bool native,
                                       struct sessions_call_error *err) {
    struct pane_call c = {.pane = pane, .program = program, .native = native};
    return pane_may_take(pane, err) == status_ok ? calls_run(line, pane_respawn_work, &c, err) : status_failed;
}

static void pane_exec_work(struct sessions_core *core, void *data) {
    struct pane_call *c = data;
    struct error why;
    if (pane_here(core, c) && sessions_pane_exec(core, c->pane, c->program, c->umask, &why) != status_ok) {
        calls_fail(&c->done, sessions_call_failed, error_text(&why));
    }
    sessions_restore_set_changed(core);
}

enum status sessions_call_pane_exec(struct sessions_door_line *line, uint32_t pane, const struct lang_program *program,
                                    const uint32_t *umask, struct sessions_call_error *err) {
    struct pane_call c = {.pane = pane, .program = program, .umask = umask};
    return pane_may_take(pane, err) == status_ok ? calls_run(line, pane_exec_work, &c, err) : status_failed;
}

static void pane_run_work(struct sessions_core *core, void *data) {
    struct pane_call *c = data;
    struct error why;
    if (pane_here(core, c) && sessions_pane_respawn_run(core, c->pane, c->run, &why) != status_ok) {
        calls_fail(&c->done, sessions_call_failed, error_text(&why));
    }
    sessions_restore_set_changed(core);
}

enum status sessions_call_pane_run(struct sessions_door_line *line, uint32_t pane, const struct lang_app_run *run,
                                   struct sessions_call_error *err) {
    struct pane_call c = {.pane = pane, .run = run};
    return pane_may_take(pane, err) == status_ok ? calls_run(line, pane_run_work, &c, err) : status_failed;
}

struct target_call {
    struct calls_done done;
    const struct lang_target *target;
    str text;
    const struct lang_kill *kill;
};

static bool target_found(struct sessions_core *core, struct target_call *c, struct sessions_found *at) {
    if (!calls_find(core, c->target, at)) {
        calls_fail(&c->done, sessions_call_not_found, STR("no such pane, tab or session"));
        return false;
    }
    return true;
}

static void show_work(struct sessions_core *core, void *data) {
    struct target_call *c = data;
    struct sessions_found at;
    if (!target_found(core, c, &at)) {
        return;
    }
    uint32_t client;
    if (!calls_client(core, c->text, &at.session, &client)) {
        calls_fail(&c->done, sessions_call_not_found, STR("no client shows ix here"));
        return;
    }
    sessions_client_show_tab(core, client, &at);
}

enum status sessions_call_show(struct sessions_door_line *line, const struct lang_target *target, str client,
                               struct sessions_call_error *err) {
    struct target_call c = {.target = target, .text = client};
    return calls_run(line, show_work, &c, err);
}

static void tab_rename_work(struct sessions_core *core, void *data) {
    struct target_call *c = data;
    struct sessions_found at;
    if (!target_found(core, c, &at)) {
        return;
    }
    if (!at.has_tab) {
        calls_fail(&c->done, sessions_call_not_found, STR("no tab there"));
        return;
    }
    sessions_tab_rename(core, at.tab, c->text);
}

enum status sessions_call_tab_rename(struct sessions_door_line *line, const struct lang_target *target, str name,
                                     struct sessions_call_error *err) {
    struct target_call c = {.target = target, .text = name};
    return calls_run(line, tab_rename_work, &c, err);
}

static void kill_work(struct sessions_core *core, void *data) {
    struct target_call *c = data;
    const struct lang_kill *k = c->kill;
    struct sessions_found at;
    if (k->kind == lang_kill_ix) {
        calls_fail(&c->done, sessions_call_failed, STR("ix ends by a person's word, not an app's call"));
        return;
    }
    if (k->all_others) {
        calls_fail(&c->done, sessions_call_failed, STR("an app closes what it names, not all the others"));
        return;
    }
    if (!target_found(core, c, &at)) {
        return;
    }
    switch (k->kind) {
    case lang_kill_pane:
        if (!at.has_pane) {
            calls_fail(&c->done, sessions_call_not_found, STR("no pane there"));
            return;
        }
        sessions_server_kill_pane(core, at.pane);
        return;
    case lang_kill_tab:
        if (!at.has_tab) {
            calls_fail(&c->done, sessions_call_not_found, STR("no tab there"));
            return;
        }
        sessions_server_kill_window(core, at.tab, true);
        return;
    case lang_kill_session:
        sessions_session_kill(core, at.session);
        return;
    case lang_kill_ix:
        return;
    }
}

enum status sessions_call_kill(struct sessions_door_line *line, const struct lang_kill *kill,
                               struct sessions_call_error *err) {
    struct target_call c = {.target = kill->target, .kill = kill};
    return calls_run(line, kill_work, &c, err);
}

struct session_new_call {
    struct calls_done done;
    const struct lang_session_new *how;
    struct allocator *a;
    struct lang_session_new_answer *out;
};

static void session_new_work(struct sessions_core *core, void *data) {
    struct session_new_call *c = data;
    const struct lang_session_new *r = c->how;
    if (!r->has_name) {
        calls_fail(&c->done, sessions_call_failed, STR("an app names the session it makes"));
        return;
    }
    uint32_t session;
    bool made = true;
    if (!(r->attach_existing && sessions_session_find(core, r->name, &session))) {
        struct sessions_session_new_how how = {
            .name = r->name,
            .tab_name = r->has_tab_name ? &r->tab_name : nullptr,
            .program = r->program,
            .detached = r->detached,
            .native = r->native,
            .width = r->has_width ? &r->width : nullptr,
            .height = r->has_height ? &r->height : nullptr,
        };
        struct error why;
        made = sessions_session_new(core, &how, &session, &why) == status_ok;
        if (!made) {
            calls_fail(&c->done, sessions_call_failed, error_text(&why));
            return;
        }
    }
    struct sessions_found at;
    sessions_find_from_session(core, session, &at);
    c->out = lang_new(c->a, &lang_session_new_answer_desc);
    c->out->session = lang_new(c->a, &lang_session_id_desc);
    c->out->session->id = session;
    if (at.has_tab) {
        c->out->tab = lang_new(c->a, &lang_tab_id_desc);
        c->out->tab->id = at.tab;
    }
    if (at.has_pane) {
        c->out->pane = lang_new(c->a, &lang_pane_id_desc);
        c->out->pane->id = at.pane;
    }
}

enum status sessions_call_session_new(struct sessions_door_line *line, const struct lang_session_new *how,
                                      struct allocator *a, struct lang_session_new_answer **out,
                                      struct sessions_call_error *err) {
    struct session_new_call c = {.how = how, .a = a};
    enum status s = calls_run(line, session_new_work, &c, err);
    *out = c.out;
    return s;
}

struct split_call {
    struct calls_done done;
    const struct sessions_call_split *how;
    uint32_t made;
};

static void split_work(struct sessions_core *core, void *data) {
    struct split_call *c = data;
    struct sessions_found at;
    if (!calls_find(core, c->how->target, &at) || !at.has_pane) {
        calls_fail(&c->done, sessions_call_not_found, STR("no such pane"));
        return;
    }
    struct sessions_pane_split_how how = {.pane = at.pane,
                                          .right = c->how->right,
                                          .program = c->how->program,
                                          .run = c->how->run,
                                          .native = c->how->native,
                                          .keep_shell_on_failure = c->how->keep_shell_on_failure,
                                          .has_size = c->how->has_size,
                                          .cells = c->how->cells,
                                          .detached = c->how->detached};
    struct error why;
    if (sessions_pane_split_with(core, &how, &c->made, &why) != status_ok) {
        calls_fail(&c->done, sessions_call_failed, error_text(&why));
    }
}

enum status sessions_call_pane_split(struct sessions_door_line *line, const struct sessions_call_split *how,
                                     uint32_t *made, struct sessions_call_error *err) {
    struct split_call c = {.how = how};
    enum status s = calls_run(line, split_work, &c, err);
    if (s == status_ok && made != nullptr) {
        *made = c.made;
    }
    return s;
}

struct tab_call {
    struct calls_done done;
    const struct sessions_call_tab *how;
    uint32_t tab;
    uint32_t pane;
};

static void tab_new_work(struct sessions_core *core, void *data) {
    struct tab_call *c = data;
    const struct sessions_call_tab *req = c->how;
    struct sessions_tab_open_how how = {
        .name = req->name.len > 0 ? &req->name : nullptr,
        .app = req->app,
        .program = req->program,
        .run = req->run,
        .detached = req->detached,
        .native = req->native,
        .keep_shell_on_failure = req->keep_shell_on_failure,
    };
    uint32_t idx = 0;
    struct sessions_found at;
    if (req->beside != nullptr) {
        if (!calls_find(core, req->beside, &at) || !at.has_tab_index) {
            calls_fail(&c->done, sessions_call_not_found, STR("no such tab to open one beside"));
            return;
        }
        how.session = at.session;
        idx = at.tab_index;
        how.at = &idx;
        how.after = true;
    } else if (req->in != nullptr) {
        if (!calls_find(core, req->in, &at)) {
            calls_fail(&c->done, sessions_call_not_found, STR("no such session"));
            return;
        }
        how.session = at.session;
    } else {
        uint32_t client;
        if (!calls_client(core, STR(""), nullptr, &client)) {
            calls_fail(&c->done, sessions_call_not_found, STR("no window shows a session to open a tab in"));
            return;
        }
        sessions_find_from_client(core, client, &at);
        if (!at.has_session) {
            calls_fail(&c->done, sessions_call_not_found, STR("the window shows no session to open a tab in"));
            return;
        }
        how.session = at.session;
    }
    struct lang_pairs options = {(struct lang_pair *)req->options, req->noptions};
    if (req->noptions > 0) {
        how.options = &options;
    }
    uint32_t show = 0;
    if (req->show_to.len > 0 && sessions_find_client_by_name(core, req->show_to, &show)) {
        how.show_to = &show;
    }
    struct error why;
    if (sessions_tab_open(core, &how, &c->tab, nullptr, &why) != status_ok) {
        calls_fail(&c->done, sessions_call_failed, error_text(&why));
        return;
    }
    sessions_find_from_tab(core, c->tab, &at);
    c->pane = at.pane;
}

enum status sessions_call_tab_new(struct sessions_door_line *line, const struct sessions_call_tab *how, uint32_t *tab,
                                  uint32_t *pane, struct sessions_call_error *err) {
    struct tab_call c = {.how = how};
    enum status s = calls_run(line, tab_new_work, &c, err);
    if (s == status_ok && tab != nullptr) {
        *tab = c.tab;
    }
    if (s == status_ok && pane != nullptr) {
        *pane = c.pane;
    }
    return s;
}

static void system_session_work(struct sessions_core *core, void *data) {
    struct calls_done *d = data;
    struct error why;
    if (sessions_session_system(core, &why) != status_ok) {
        calls_fail(d, sessions_call_failed, error_text(&why));
    }
}

enum status sessions_call_system_session(struct sessions_door_line *line, struct sessions_call_error *err) {
    struct calls_done d = {0};
    return calls_run(line, system_session_work, &d, err);
}

struct say_call {
    struct calls_done done;
    str client;
    str text;
    int64_t delay;
};

static void say_work(struct sessions_core *core, void *data) {
    struct say_call *c = data;
    uint32_t client;
    if (!calls_client(core, c->client, nullptr, &client)) {
        // With nobody to show it to, it goes in the message log, as the status line's would.
        sessions_status_message_set_for(core, nullptr, c->delay, false, false, false, c->text);
        return;
    }
    sessions_status_message_set_for(core, &client, c->delay, false, false, false, c->text);
}

enum status sessions_call_say(struct sessions_door_line *line, str client, str text, int64_t delay,
                              struct sessions_call_error *err) {
    struct say_call c = {.client = client, .text = text, .delay = delay};
    return calls_run(line, say_work, &c, err);
}

// --- Channels

static void channel_signal_work(struct sessions_core *core, void *data) {
    struct target_call *c = data;
    (void)sessions_channel_signal(core, c->text);
}

enum status sessions_call_channel_signal(struct sessions_door_line *line, str channel,
                                         struct sessions_call_error *err) {
    struct target_call c = {.text = channel};
    return calls_run(line, channel_signal_work, &c, err);
}

// --- The apps of ix's table

static const struct sessions_app_starter *apps_table(struct sessions_core *core, struct calls_done *d, bool has) {
    if (!has) {
        calls_fail(d, sessions_call_failed, STR("this world has no app table"));
        return nullptr;
    }
    return &core->registry->app_starter;
}

struct app_call {
    struct calls_done done;
    const struct sessions_call_app_start *how;
    uint64_t instance;
    bool whole;
    struct allocator *a;
    struct lang_running_roles *list;
    struct platform_queue *told; // the wait's: one struct app_told_item
};

static void app_start_work(struct sessions_core *core, void *data) {
    struct app_call *c = data;
    const struct sessions_app_starter *t = apps_table(core, &c->done, core->registry->app_starter.start != nullptr);
    struct error why;
    if (t != nullptr && t->start(core, t->ctx, c->how, &c->instance, &why) != status_ok) {
        calls_fail(&c->done, sessions_call_failed, error_text(&why));
    }
}

enum status sessions_call_app_start(struct sessions_door_line *line, const struct sessions_call_app_start *how,
                                    uint64_t *instance, struct sessions_call_error *err) {
    struct app_call c = {.how = how};
    enum status s = calls_run(line, app_start_work, &c, err);
    *instance = c.instance;
    return s;
}

static void app_up_work(struct sessions_core *core, void *data) {
    struct app_call *c = data;
    const struct sessions_app_starter *t = apps_table(core, &c->done, core->registry->app_starter.up != nullptr);
    if (t != nullptr && !t->up(core, t->ctx, c->instance)) {
        calls_failf(&c->done, sessions_call_not_found, "no app %" PRIu64 " runs in this world", c->instance);
    }
}

enum status sessions_call_app_up(struct sessions_door_line *line, uint64_t instance, struct sessions_call_error *err) {
    struct app_call c = {.instance = instance};
    return calls_run(line, app_up_work, &c, err);
}

static void app_stop_work(struct sessions_core *core, void *data) {
    struct app_call *c = data;
    const struct sessions_app_starter *t = apps_table(core, &c->done, core->registry->app_starter.stop != nullptr);
    if (t != nullptr) {
        t->stop(core, t->ctx, c->instance);
    }
}

enum status sessions_call_app_stop(struct sessions_door_line *line, uint64_t instance,
                                   struct sessions_call_error *err) {
    struct app_call c = {.instance = instance};
    return calls_run(line, app_stop_work, &c, err);
}

// What a wait is told, through its queue: the state, its text from the C runtime's heap (the queue outlives the
// asker's stack if the asker has gone).
struct app_told_item {
    bool up, ended, gone;
    int64_t exit;
    struct buf how;
};

static void app_told(void *data, const struct sessions_app_told *state) {
    struct platform_queue *q = data;
    struct app_told_item item = {.up = state->up, .ended = state->ended, .gone = state->gone, .exit = state->exit};
    buf_init(&item.how, alloc_heap_runtime());
    buf_put(&item.how, state->how);
    if (!platform_queue_send(q, &item)) {
        buf_drop(&item.how);
    }
    platform_queue_unref(q);
}

static void app_wait_work(struct sessions_core *core, void *data) {
    struct app_call *c = data;
    const struct sessions_app_starter *t = apps_table(core, &c->done, core->registry->app_starter.watch != nullptr);
    if (t == nullptr) {
        return;
    }
    // The watch holds its own reference, let go once told.
    struct platform_queue *q = platform_queue_ref(c->told);
    if (!t->watch(core, t->ctx, c->instance, c->whole, app_told, q)) {
        platform_queue_unref(q);
        calls_failf(&c->done, sessions_call_not_found, "no app %" PRIu64 " in this world", c->instance);
    }
}

enum status sessions_call_app_wait(struct sessions_door_line *line, uint64_t instance, bool whole,
                                   struct sessions_call_app_state *out, struct sessions_call_error *err) {
    struct app_call c = {.instance = instance, .whole = whole,
                         .told = platform_queue_new(alloc_heap_runtime(), sizeof(struct app_told_item))};
    enum status s = calls_run(line, app_wait_work, &c, err);
    if (s == status_ok) {
        // The app waits here, never the core: told once the run is up or has ended, or as the core ends.
        struct app_told_item item;
        if (!platform_queue_recv(c.told, &item)) {
            item = (struct app_told_item){.gone = true};
            buf_init(&item.how, alloc_heap_runtime());
        }
        if (item.gone) {
            err->kind = sessions_call_no_core;
            error_set(&err->error, "ix's core ended before app %" PRIu64 " was %s", instance, whole ? "over" : "up");
            s = status_failed;
        } else {
            out->up = item.up;
            out->ended = item.ended;
            out->exit = item.exit;
            buf_put(&out->how, buf_str(&item.how));
        }
        buf_drop(&item.how);
    }
    platform_queue_unref(c.told);
    return s;
}

static void apps_work(struct sessions_core *core, void *data) {
    struct app_call *c = data;
    const struct sessions_app_starter *t = apps_table(core, &c->done, core->registry->app_starter.list != nullptr);
    c->list = lang_new(c->a, &lang_running_roles_desc);
    if (t != nullptr) {
        t->list(core, t->ctx, c->a, c->list);
    }
}

enum status sessions_call_apps(struct sessions_door_line *line, struct allocator *a, struct lang_running_roles **out,
                               struct sessions_call_error *err) {
    struct app_call c = {.a = a};
    enum status s = calls_run(line, apps_work, &c, err);
    if (s != status_ok && c.list != nullptr) {
        lang_free(a, &lang_running_roles_desc, c.list);
        c.list = nullptr;
    }
    *out = c.list;
    return s;
}
