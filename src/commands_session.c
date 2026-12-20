// session: new, has, attach, kill, rename, list, restore, reorder, set-status, lock; and tab
// set-status, which shares set-status's file. close and copy-name are chunk 14's.
//
// Stated differences from the C (nothing reads them):
// - Control mode is gone, so no session command treats a client as a control client.
// - reorder's menu is a built-in menu whose entries call the reorder (kb ix-is-functions-commands-only-in-the-shell).
// - A new session's environment is its -e variables alone: the world keeps no client environment
//   (ORD-253 decision 1), so update-environment copies nothing from the client, and attach and
//   switch update none.
// - A new session's panes start with the terminal's defaults: the client's terminal settings
//   aren't carried.
// - A restore's command waits for its steps unless a hook's program runs it; with no client
//   environment, nothing says it does, so it always waits.
//
// From tmux's cmd-new-session.c, cmd-attach-session.c, cmd-kill-session.c, cmd-rename-session.c
// and cmd-list-sessions.c:
// Copyright (c) 2007 Nicholas Marriott <nicholas.marriott@gmail.com>
// From tmux's cmd-lock-server.c:
// Copyright (c) 2008 Nicholas Marriott <nicholas.marriott@gmail.com>
// From tmux's cmd-set-status.c:
// Copyright (c) 2026 Nelson Grip
// ISC licence: see COPYING.
#include "sessions/commands.h"

#include <stdio.h>

#include "sessions/answer.h"
#include "sessions/cfg.h"
#include "sessions/client.h"
#include "sessions/core.h"
#include "sessions/environment.h"
#include "sessions/format.h"
#include "sessions/job.h"
#include "sessions/key_bindings.h"
#include "sessions/menu.h"
#include "sessions/notify.h"
#include "sessions/objects.h"
#include "sessions/options.h"
#include "sessions/registry.h"
#include "sessions/resize.h"
#include "sessions/restore.h"
#include "sessions/server.h"
#include "sessions/session.h"
#include "sessions/sort.h"
#include "sessions/spawn.h"
#include "sessions/status.h"
#include "sessions/tab.h"
#include "sessions/tty.h"
#include "sessions/ui.h"

#define SESSION_CMD_NEW_TEMPLATE "#{session_name}:"
#define SESSION_CMD_LIST_TEMPLATE                                                                                      \
    "#{session_name}: #{session_tabs} windows (created #{t:session_created})#{?session_grouped, (group ,}"            \
    "#{session_group}#{?session_grouped,),}#{?session_attached, (attached),}"
#define SESSIONS_SET_STATUS_OPTION "@claude"
#define SESSION_CMD_NESTED "sessions should be nested with care, unset $IX to force"

static struct sessions_client *session_cmd_client(const struct sessions_core *core, bool has, uint32_t c) {
    return has ? sessions_core_client(core, c) : nullptr;
}

static bool session_cmd_is_tool(const struct sessions_core *core, uint32_t c) {
    const struct sessions_client *cl = sessions_core_client(core, c);
    return cl != nullptr && (cl->flags & SESSIONS_CLIENT_TOOL) != 0;
}

// --- session has, new -----------------------------------------------------------------------------

static enum sessions_cmd_result session_cmd_has(struct sessions_core *core, struct sessions_sink *sink,
                                                const struct lang_request *request) {
    const struct lang_session_has *r = lang_request_get_session_has(request);
    if (r == nullptr) {
        return sessions_commands_wrong(sink);
    }
    // Finding the target fails if the session isn't there, so this always succeeds.
    struct sessions_found f;
    return sessions_commands_find(core, sink, r->target, SESSIONS_TARGET_SESSION, 0, &f) ? SESSIONS_CMD_NORMAL
                                                                                         : SESSIONS_CMD_ERROR;
}

enum status sessions_session_size_flag(str value, bool has_client, uint32_t client, uint32_t dflt, const char *what,
                                       uint32_t *out, struct error *err) {
    if (str_eq(value, STR("-"))) {
        *out = has_client ? client : dflt;
        return status_ok;
    }
    int64_t n;
    struct error why;
    if (vt_strtonum(value, 1, UINT16_MAX, &n, &why) != status_ok) {
        error_set(err, "%s %.*s", what, (int)error_text(&why).len, error_text(&why).ptr);
        return status_failed;
    }
    *out = (uint32_t)n;
    return status_ok;
}

// The digits at the start of s, as %u reads them; false for none.
static bool session_cmd_digits(str s, uint32_t *out) {
    size_t n = 0;
    uint64_t v = 0;
    while (n < s.len && s.ptr[n] >= '0' && s.ptr[n] <= '9') {
        v = v * 10 + (uint64_t)(s.ptr[n] - '0');
        if (v > UINT32_MAX) {
            return false;
        }
        n++;
    }
    *out = (uint32_t)v;
    return n != 0;
}

bool sessions_session_parse_size(str text, uint32_t *x, uint32_t *y) {
    for (size_t i = 0; i < text.len; i++) {
        if (text.ptr[i] == 'x') {
            return session_cmd_digits(str_slice(text, 0, i), x) &&
                   session_cmd_digits(str_slice(text, i + 1, text.len - i - 1), y);
        }
    }
    return false;
}

// How session new attaches to a session that is there (-A) or session attach does
// (attach-session's flags).
struct session_cmd_attach {
    // -d: other clients on the session detach; -x: they detach and their shells hang up.
    bool detach_others;
    bool hangup_others;
    // -r: the client is read only and doesn't size the session.
    bool read_only;
    // -c: the session's working directory, a format.
    bool has_cwd;
    str cwd;
    // -f: the client's flags.
    bool has_flags;
    str flags;
};

static bool session_attach_found(struct sessions_core *core, uint32_t c, uint32_t s, const struct sessions_found *target,
                                 const struct session_cmd_attach *how, bool repeating, struct error *err);

// Attaches the function's client to the session (or pane) target text names (cmd_attach_session).
static enum sessions_cmd_result session_cmd_attach_to(struct sessions_core *core, struct sessions_sink *sink,
                                                      const str *tflag, const struct session_cmd_attach *how) {
    if (vt_map_count(&core->sessions) == 0) {
        sessions_sink_fail(sink, STR("no sessions"));
        return SESSIONS_CMD_ERROR;
    }
    if (!sink->has_client) {
        return SESSIONS_CMD_NORMAL;
    }
    uint32_t c = sink->client;
    if (sessions_client_check_nested(core, c)) {
        sessions_sink_fail(sink, STR(SESSION_CMD_NESTED));
        return SESSIONS_CMD_ERROR;
    }

    enum sessions_target_kind kind = SESSIONS_TARGET_SESSION;
    uint32_t flags = SESSIONS_FIND_PREFER_UNATTACHED;
    if (tflag != nullptr && (str_find(*tflag, STR(":")) != tflag->len || str_find(*tflag, STR(".")) != tflag->len)) {
        kind = SESSIONS_TARGET_PANE;
        flags = 0;
    }
    struct sessions_found target;
    struct error err;
    if (sessions_find_target(core, sink, tflag, kind, flags, &target, &err) != status_ok || !target.has_session) {
        return SESSIONS_CMD_ERROR;
    }
    uint32_t s = target.session;
    if (target.has_tab_index) {
        if (target.has_pane && target.has_tab) {
            sessions_tab_set_active_pane(core, target.tab, target.pane, true);
        }
        sessions_session_set_current(core, s, &target.tab_index);
        struct sessions_found current;
        bool found = target.has_pane
                         ? sessions_find_from_winlink_pane(core, s, target.tab_index, target.pane, &current)
                         : sessions_find_from_winlink(core, s, target.tab_index, &current);
        if (found) {
            sink->current = current;
        }
    }

    if (!session_attach_found(core, c, s, &target, how, sessions_commands_repeating(sink), &err)) {
        sessions_sink_fail(sink, error_text(&err));
        return SESSIONS_CMD_ERROR;
    }
    return SESSIONS_CMD_NORMAL;
}

// Client c attaches to session s, found as target (its tab and pane, for -c's format): its work
// once the session is known, for a command and a call alike (cmd_attach_session's end). False with
// why when its terminal won't open.
static bool session_attach_found(struct sessions_core *core, uint32_t c, uint32_t s, const struct sessions_found *target,
                                 const struct session_cmd_attach *how, bool repeating, struct error *err) {
    if (how->has_cwd) {
        struct sessions_format_context ctx = {.has_client = true,
                                              .client = c,
                                              .has_session = true,
                                              .session = s,
                                              .has_tab = target->has_tab,
                                              .tab = target->tab,
                                              .has_pane = target->has_pane,
                                              .pane = target->pane};
        struct buf cwd;
        buf_init(&cwd, core->a);
        sessions_format_expand(core, &ctx, how->cwd, &cwd);
        struct sessions_session *ss = sessions_core_session(core, s);
        if (ss != nullptr) {
            buf_clear(&ss->cwd);
            buf_put(&ss->cwd, buf_str(&cwd));
        }
        buf_drop(&cwd);
    }
    if (how->has_flags) {
        sessions_client_set_flags(core, c, how->flags);
    }
    struct sessions_client *client = sessions_core_client(core, c);
    if (client == nullptr) {
        return true;
    }
    if (how->read_only) {
        client->flags |= SESSIONS_CLIENT_READONLY | SESSIONS_CLIENT_IGNORESIZE;
    }
    client->has_last_session = client->has_session;
    client->last_session = client->session;
    bool was_attached = client->has_session;

    struct error why;
    if (!was_attached && sessions_client_open(core, c, &why) != status_ok) {
        error_set(err, "open terminal failed: %.*s", (int)error_text(&why).len, error_text(&why).ptr);
        return false;
    }
    if (how->detach_others || how->hangup_others) {
        struct sessions_id_list others = {0};
        for (size_t i = 0; i < vt_map_count(&core->clients); i++) {
            const struct sessions_core_client_entry *e = vt_map_at(&core->clients, i);
            if (e->id != c && e->client->has_session && e->client->session == s) {
                sessions_id_list_push(core->a, &others, e->id);
            }
        }
        for (size_t i = 0; i < others.len; i++) {
            sessions_client_detach(core, others.items[i]);
        }
        sessions_id_list_drop(core->a, &others);
    }
    sessions_client_set_session(core, c, &s);
    if (was_attached) {
        if (!repeating) {
            sessions_client_set_key_table(core, c, nullptr);
        }
    } else {
        sessions_client_set_key_table(core, c, nullptr);
        sessions_notify_client(core, "client-attached", c);
        client = sessions_core_client(core, c);
        if (client != nullptr) {
            client->flags |= SESSIONS_CLIENT_ATTACHED;
        }
        sessions_key_bindings_client_attached(core, c);
    }

    return true;
}

// What session new decided before making the session.
struct session_cmd_new {
    const struct lang_session_new *r;
    bool has_c;
    uint32_t c;
    struct buf newname;
    bool has_newname;
    // -t's text (the group), the session it names, the group it is in and the prefix.
    struct buf group;
    bool has_group;
    bool has_groupwith;
    uint32_t groupwith;
    struct buf sg;
    bool has_sg;
    struct buf prefix;
    bool has_prefix;
    struct buf cwd;
    // Its program is a line a person gave (SESSIONS_SPAWN_LINE): a typed session new's.
    bool line;
    // Its first pane's app's run, typed, in place of the request's words (a call's); nullptr: none.
    const struct lang_app_run *run;
};

static void session_cmd_new_drop(struct session_cmd_new *n) {
    buf_drop(&n->newname);
    buf_drop(&n->group);
    buf_drop(&n->sg);
    buf_drop(&n->prefix);
    buf_drop(&n->cwd);
}

// The group and prefix: -t's session joins (or names) a group the new session is in.
static bool session_cmd_new_group(struct sessions_core *core, struct sessions_sink *sink, struct session_cmd_new *n,
                                  const struct sessions_found *target) {
    if (!sessions_commands_target_text(sink, n->r->group_with, &n->has_group, &n->group)) {
        return false;
    }
    if (!n->has_group) {
        return true;
    }
    n->has_groupwith = target->has_session;
    n->groupwith = target->session;
    if (!n->has_groupwith) {
        n->has_sg = sessions_session_group_find(core, buf_str(&n->group));
        if (n->has_sg) {
            buf_put(&n->sg, buf_str(&n->group));
        }
    } else {
        str name;
        n->has_sg = sessions_session_group_contains(core, n->groupwith, &name);
        if (n->has_sg) {
            buf_put(&n->sg, name);
        }
    }
    n->has_prefix = true;
    if (n->has_sg) {
        buf_put(&n->prefix, buf_str(&n->sg));
    } else if (n->has_groupwith) {
        buf_put(&n->prefix, buf_str(&sessions_core_session(core, n->groupwith)->name));
    } else if (!sessions_session_check_name(buf_str(&n->group), &n->prefix)) {
        sessions_sink_failf(sink, "invalid session group: %.*s", (int)n->group.len, n->group.ptr);
        return false;
    }
    return true;
}

// The new session's size, from the client's terminal or default-size and -x/-y.
static bool session_cmd_new_size(struct sessions_core *core, const struct session_cmd_new *n, bool detached,
                                 uint32_t *sx, uint32_t *sy, bool *has_default, uint32_t *dsx_out, uint32_t *dsy_out,
                                 struct error *err) {
    const struct lang_session_new *r = n->r;
    const struct sessions_client *cl = session_cmd_client(core, n->has_c, n->c);
    bool has_size = cl != nullptr && cl->tty != nullptr;
    uint32_t csx = has_size ? cl->tty->sx : 0;
    uint32_t csy = has_size ? cl->tty->sy : 0;
    uint32_t dsx = 80;
    uint32_t dsy = 24;
    if (r->has_width && sessions_session_size_flag(r->width, has_size, csx, 80, "width", &dsx, err) != status_ok) {
        return false;
    }
    if (r->has_height && sessions_session_size_flag(r->height, has_size, csy, 24, "height", &dsy, err) != status_ok) {
        return false;
    }
    if (!detached) {
        *sx = csx;
        *sy = csy;
        struct sessions_place global = {.kind = SESSIONS_PLACE_GLOBAL_SESSION};
        if (*sy > 0 && sessions_options_get_number(core, global, STR("status")) != 0) {
            (*sy)--;
        }
    } else {
        struct sessions_place global = {.kind = SESSIONS_PLACE_GLOBAL_SESSION};
        uint32_t x;
        uint32_t y;
        if (!sessions_session_parse_size(sessions_options_get_string(core, global, STR("default-size")), &x, &y)) {
            *sx = dsx;
            *sy = dsy;
        } else {
            *sx = r->has_width ? dsx : x;
            *sy = r->has_height ? dsy : y;
        }
    }
    *sx = *sx == 0 ? 1 : *sx;
    *sy = *sy == 0 ? 1 : *sy;
    *has_default = r->has_width || r->has_height;
    *dsx_out = r->has_width ? dsx : *sx;
    *dsy_out = r->has_height ? dsy : *sy;
    return true;
}

// The client takes the new session.
static void session_cmd_new_take(struct sessions_core *core, bool repeating, const struct session_cmd_new *n,
                                 bool already_attached, uint32_t s) {
    uint32_t c = n->c;
    if (n->r->has_client_flags) {
        sessions_client_set_flags(core, c, n->r->client_flags);
    }
    struct sessions_client *cl = sessions_core_client(core, c);
    if (already_attached && cl != nullptr && cl->has_session) {
        cl->has_last_session = true;
        cl->last_session = cl->session;
    }
    sessions_client_set_session(core, c, &s);
    if (!repeating) {
        sessions_client_set_key_table(core, c, nullptr);
    }
}

// The new session's group joined and its tabs taken from the group.
static void session_cmd_new_join(struct sessions_core *core, const struct session_cmd_new *n, uint32_t s) {
    struct buf name;
    buf_init(&name, core->a);
    if (n->has_sg) {
        buf_put(&name, buf_str(&n->sg));
    } else if (n->has_groupwith) {
        buf_put(&name, buf_str(&sessions_core_session(core, n->groupwith)->name));
        sessions_session_group_add(core, buf_str(&name), n->groupwith);
    } else {
        buf_put(&name, buf_str(&n->group));
    }
    sessions_session_group_add(core, buf_str(&name), s);
    buf_drop(&name);
    sessions_session_group_synchronize_to(core, s);
    const struct sessions_session *ss = sessions_core_session(core, s);
    if (ss != nullptr && vt_map_count(&ss->tabs) != 0) {
        const struct sessions_winlink *first = vt_map_at(&ss->tabs, 0);
        sessions_session_select(core, s, first->idx);
    }
}

// Makes the session, its first tab and its group, for who asks (nullptr for none) and the session they are on;
// false, with why, on failure.
static bool session_cmd_new_make(struct sessions_core *core, const uint32_t *asking, const uint32_t *target_session,
                                 const struct session_cmd_new *n, bool detached, uint32_t *out, struct error *err) {
    const struct lang_session_new *r = n->r;
    uint32_t sx;
    uint32_t sy;
    uint32_t dsx;
    uint32_t dsy;
    bool has_default;
    if (!session_cmd_new_size(core, n, detached, &sx, &sy, &has_default, &dsx, &dsy, err)) {
        return false;
    }
    struct sessions_environment *env = sessions_environment_new(core->a);
    if (r->program != nullptr) {
        for (size_t i = 0; i < r->program->environment.len; i++) {
            const struct lang_pair *p = &r->program->environment.items[i];
            sessions_environment_set(env, p->key, 0, p->value);
        }
    }
    str prefix = buf_str(&n->prefix);
    str newname = buf_str(&n->newname);
    uint32_t s = sessions_session_create(core, n->has_prefix ? &prefix : nullptr, n->has_newname ? &newname : nullptr,
                                         buf_str(&n->cwd), env, nullptr, nullptr);
    if (has_default) {
        char size[32];
        int len = snprintf(size, sizeof size, "%ux%u", dsx, dsy);
        sessions_options_set_string(core, (struct sessions_place){.kind = SESSIONS_PLACE_SESSION, .id = s},
                                    STR("default-size"), false, (str){size, (size_t)len});
    }
    if (r->hidden) {
        sessions_core_session(core, s)->flags |= SESSIONS_SESSION_HIDDEN;
    } else {
        sessions_status_sessions_changed(core);
    }

    // Spawn the initial window.
    struct sessions_spawn_context sc = sessions_spawn_context(s);
    sc.client = asking;
    sc.target_session = target_session;
    sc.command = "session new";
    sc.tc = detached ? nullptr : &n->c;
    sc.name = r->has_tab_name ? &r->tab_name : nullptr;
    if (r->program != nullptr && r->program->argv.len != 0) {
        sc.argv = r->program->argv.items;
        sc.argc = r->program->argv.len;
    }
    sc.run = n->run;
    sc.idx = -1;
    if (n->line) {
        sc.flags |= SESSIONS_SPAWN_LINE;
    }
    if (r->native) {
        sc.flags |= SESSIONS_SPAWN_NATIVE;
    }
    sc.cwd = r->program != nullptr && r->program->working_directory.len != 0 ? &r->program->working_directory
                                                                            : nullptr;
    uint32_t wl;
    struct error why;
    if (sessions_spawn_window(core, &sc, &wl, &why) != status_ok) {
        sessions_session_destroy(core, s, false, "cmd_new_session_exec");
        error_set(err, "create window failed: %.*s", (int)error_text(&why).len, error_text(&why).ptr);
        return false;
    }
    if (n->has_group) {
        session_cmd_new_join(core, n, s);
    }
    sessions_notify_session(core, "session-created", s);
    *out = s;
    return true;
}

// The rest of session new once its target is found and the session isn't there to attach to.
static enum sessions_cmd_result session_cmd_new_with(struct sessions_core *core, struct sessions_sink *sink,
                                                     struct session_cmd_new *n,
                                                     const struct sessions_found *target) {
    const struct lang_session_new *r = n->r;
    if (n->has_newname && sessions_session_find(core, buf_str(&n->newname), &(uint32_t){0})) {
        sessions_sink_failf(sink, "duplicate session: %.*s", (int)n->newname.len, n->newname.ptr);
        return SESSIONS_CMD_ERROR;
    }
    if (!session_cmd_new_group(core, sink, n, target)) {
        return SESSIONS_CMD_ERROR;
    }

    // Detached if there is no client, or a tool's, which has no screen.
    bool detached = r->detached || !n->has_c || session_cmd_is_tool(core, n->c);
    const struct sessions_client *cl = session_cmd_client(core, n->has_c, n->c);
    bool already_attached = cl != nullptr && cl->has_session;

    // The new session's working directory.
    if (r->program == nullptr || r->program->working_directory.len == 0) {
        sessions_client_cwd(core, n->has_c ? &n->c : nullptr, nullptr, &n->cwd);
    } else {
        struct sessions_format_context ctx = {.has_client = n->has_c, .client = n->c};
        sessions_format_expand(core, &ctx, r->program->working_directory, &n->cwd);
    }

    // A new client is checked for nesting before its terminal is opened.
    if (!detached && !already_attached) {
        if (sessions_client_check_nested(core, n->c)) {
            sessions_sink_fail(sink, STR(SESSION_CMD_NESTED));
            return SESSIONS_CMD_ERROR;
        }
        struct error err;
        if (sessions_client_open(core, n->c, &err) != status_ok) {
            sessions_sink_failf(sink, "open terminal failed: %.*s", (int)error_text(&err).len,
                                 error_text(&err).ptr);
            return SESSIONS_CMD_ERROR;
        }
    }

    uint32_t s;
    struct error err;
    n->line = true;
    if (!session_cmd_new_make(core, sink->has_client ? &sink->client : nullptr,
                              sink->target.has_session ? &sink->target.session : nullptr, n, detached, &s, &err)) {
        sessions_sink_fail(sink, error_text(&err));
        return SESSIONS_CMD_ERROR;
    }
    if (!detached) {
        session_cmd_new_take(core, sessions_commands_repeating(sink), n, already_attached, s);
    }

    // Print if asked.
    if (r->print) {
        str template = r->has_print_format ? r->print_format : STR(SESSION_CMD_NEW_TEMPLATE);
        struct sessions_found fs;
        sessions_find_from_session(core, s, &fs);
        struct sessions_format_context ctx = {.has_client = n->has_c,
                                              .client = n->c,
                                              .has_session = true,
                                              .session = s,
                                              .has_tab = fs.has_tab,
                                              .tab = fs.tab};
        struct buf line;
        buf_init(&line, core->a);
        sessions_format_expand(core, &ctx, template, &line);
        sessions_sink_print(sink, buf_str(&line));
        buf_drop(&line);
    }

    struct sessions_client *client = detached ? nullptr : sessions_core_client(core, n->c);
    if (client != nullptr) {
        client->flags |= SESSIONS_CLIENT_ATTACHED;
    }
    struct sessions_found fs;
    sessions_find_from_session(core, s, &fs);
    if (!r->detached) {
        sink->current = fs;
    }
    sessions_commands_insert_hook(core, sink, &s, &fs, "after-session-new");
    return SESSIONS_CMD_NORMAL;
}

static enum sessions_cmd_result session_cmd_new(struct sessions_core *core, struct sessions_sink *sink,
                                                const struct lang_request *request) {
    const struct lang_session_new *r = lang_request_get_session_new(request);
    if (r == nullptr) {
        return sessions_commands_wrong(sink);
    }
    struct sessions_found target;
    if (!sessions_commands_find(core, sink, r->group_with, SESSIONS_TARGET_SESSION, SESSIONS_FIND_CANFAIL,
                                &target)) {
        return SESSIONS_CMD_ERROR;
    }
    size_t count = r->program == nullptr ? 0 : r->program->argv.len;
    if (r->group_with != nullptr && (count != 0 || r->has_tab_name)) {
        sessions_sink_fail(sink, STR("command or window name given with target"));
        return SESSIONS_CMD_ERROR;
    }
    struct session_cmd_new n = {.r = r, .has_c = sink->has_client, .c = sink->client};
    buf_init(&n.newname, core->a);
    buf_init(&n.group, core->a);
    buf_init(&n.sg, core->a);
    buf_init(&n.prefix, core->a);
    buf_init(&n.cwd, core->a);
    enum sessions_cmd_result result = SESSIONS_CMD_ERROR;

    if (r->has_name) {
        struct sessions_format_context ctx = {.has_client = n.has_c, .client = n.c};
        struct buf name;
        buf_init(&name, core->a);
        sessions_format_expand(core, &ctx, r->name, &name);
        n.has_newname = sessions_session_check_name(buf_str(&name), &n.newname);
        if (!n.has_newname) {
            sessions_sink_failf(sink, "invalid session: %.*s", (int)name.len, name.ptr);
        }
        buf_drop(&name);
        if (!n.has_newname) {
            goto done;
        }
    }
    if (r->attach_existing) {
        uint32_t existing = target.session;
        bool has_existing = n.has_newname ? sessions_session_find(core, buf_str(&n.newname), &existing)
                                          : target.has_session;
        if (has_existing) {
            // A tool has no screen to attach: the session is its answer.
            if (n.has_c && session_cmd_is_tool(core, n.c)) {
                result = SESSIONS_CMD_NORMAL;
                goto done;
            }
            struct session_cmd_attach how = {.detach_others = r->detach_others,
                                             .hangup_others = r->hangup_others,
                                             .has_flags = r->has_client_flags,
                                             .flags = r->client_flags};
            struct buf name;
            buf_init(&name, core->a);
            buf_put(&name, buf_str(&sessions_core_session(core, existing)->name));
            str tflag = buf_str(&name);
            result = session_cmd_attach_to(core, sink, &tflag, &how);
            buf_drop(&name);
            goto done;
        }
    }
    result = session_cmd_new_with(core, sink, &n, &target);
done:
    session_cmd_new_drop(&n);
    return result;
}

enum status sessions_session_system(struct sessions_core *core, struct error *err) {
    if (core->registry->system_session == nullptr) {
        error_set(err, "this world has no system session");
        return status_failed;
    }
    return core->registry->system_session(core, err);
}

STATUS enum status sessions_session_new(struct sessions_core *core, const struct sessions_session_new_how *how,
                                        uint32_t *session, struct error *err) {
    struct lang_session_new r = {
        .has_name = true,
        .name = how->name,
        .has_tab_name = how->tab_name != nullptr,
        .tab_name = how->tab_name != nullptr ? *how->tab_name : STR(""),
        .detached = how->detached,
        .native = how->native,
        .program = (struct lang_program *)how->program,
        .has_width = how->width != nullptr,
        .width = how->width != nullptr ? *how->width : STR(""),
        .has_height = how->height != nullptr,
        .height = how->height != nullptr ? *how->height : STR(""),
        .hidden = how->hidden,
    };
    struct session_cmd_new n = {
        .r = &r, .has_c = how->client != nullptr, .c = how->client != nullptr ? *how->client : 0, .run = how->run};
    buf_init(&n.newname, core->a);
    buf_init(&n.group, core->a);
    buf_init(&n.sg, core->a);
    buf_init(&n.prefix, core->a);
    buf_init(&n.cwd, core->a);
    enum status st = status_failed;
    const struct sessions_client *cl = session_cmd_client(core, n.has_c, n.c);
    bool detached = how->detached || cl == nullptr || !cl->has_session;
    n.has_newname = sessions_session_check_name(how->name, &n.newname);
    // -t: the group of that session, as session_cmd_new_group finds it for a session found.
    if (how->group_with != nullptr && sessions_core_session(core, *how->group_with) != nullptr) {
        n.has_group = true;
        n.has_groupwith = true;
        n.groupwith = *how->group_with;
        buf_put(&n.group, buf_str(&sessions_core_session(core, n.groupwith)->name));
        str group;
        n.has_sg = sessions_session_group_contains(core, n.groupwith, &group);
        if (n.has_sg) {
            buf_put(&n.sg, group);
        }
        n.has_prefix = true;
        buf_put(&n.prefix, n.has_sg ? buf_str(&n.sg) : buf_str(&n.group));
    }
    if (how->group_with != nullptr && !n.has_group) {
        error_set(err, "no session to group with");
    } else if (!n.has_newname) {
        error_set(err, "invalid session: %.*s", (int)how->name.len, how->name.ptr);
    } else if (sessions_session_find(core, buf_str(&n.newname), &(uint32_t){0})) {
        error_set(err, "duplicate session: %.*s", (int)n.newname.len, n.newname.ptr);
    } else {
        if (how->program == nullptr || how->program->working_directory.len == 0) {
            sessions_client_cwd(core, n.has_c ? &n.c : nullptr, nullptr, &n.cwd);
        } else {
            buf_put(&n.cwd, how->program->working_directory);
        }
        uint32_t current = cl != nullptr && cl->has_session ? cl->session : 0;
        uint32_t s;
        if (session_cmd_new_make(core, how->client, cl != nullptr && cl->has_session ? &current : nullptr, &n,
                                 detached, &s, err)) {
            if (!detached) {
                session_cmd_new_take(core, false, &n, true, s);
                struct sessions_client *client = sessions_core_client(core, n.c);
                if (client != nullptr) {
                    client->flags |= SESSIONS_CLIENT_ATTACHED;
                }
            }
            *session = s;
            st = status_ok;
        }
    }
    session_cmd_new_drop(&n);
    return st;
}

// A new session for client c, named name (empty: the next free name), which c goes to (session new
// for a client with no request, by a call); its id into *out. False with why.
static bool session_new_for_client(struct sessions_core *core, uint32_t c, str name, uint32_t *out,
                                   struct error *err) {
    struct lang_session_new r = {.has_name = name.len != 0, .name = name};
    struct session_cmd_new n = {.r = &r, .has_c = true, .c = c};
    buf_init(&n.newname, core->a);
    buf_init(&n.group, core->a);
    buf_init(&n.sg, core->a);
    buf_init(&n.prefix, core->a);
    buf_init(&n.cwd, core->a);
    bool ok = false;
    if (name.len != 0 && !(n.has_newname = sessions_session_check_name(name, &n.newname))) {
        error_set(err, "invalid session: %.*s", (int)name.len, name.ptr);
        goto done;
    }
    // Detached for a tool's client, which has no screen.
    bool detached = session_cmd_is_tool(core, c);
    const struct sessions_client *cl = sessions_core_client(core, c);
    bool already_attached = cl != nullptr && cl->has_session;
    sessions_client_cwd(core, &c, nullptr, &n.cwd);
    if (!detached && !already_attached) {
        if (sessions_client_check_nested(core, c)) {
            error_set(err, SESSION_CMD_NESTED);
            goto done;
        }
        struct error why;
        if (sessions_client_open(core, c, &why) != status_ok) {
            error_set(err, "open terminal failed: %.*s", (int)error_text(&why).len, error_text(&why).ptr);
            goto done;
        }
    }
    if (!session_cmd_new_make(core, &c, nullptr, &n, detached, out, err)) {
        goto done;
    }
    if (!detached) {
        session_cmd_new_take(core, false, &n, already_attached, *out);
        struct sessions_client *client = sessions_core_client(core, c);
        if (client != nullptr) {
            client->flags |= SESSIONS_CLIENT_ATTACHED;
        }
    }
    ok = true;
done:
    session_cmd_new_drop(&n);
    return ok;
}

enum status sessions_session_attach_client(struct sessions_core *core, uint32_t client,
                                           const struct sessions_session_attach_how *how, struct error *err) {
    if (sessions_core_client(core, client) == nullptr) {
        error_set(err, "no client %u", client);
        return status_failed;
    }
    uint32_t s = 0;
    bool there = how->name.len != 0 ? sessions_session_find(core, how->name, &s) : false;
    if (how->create && !there) {
        return session_new_for_client(core, client, how->name, &s, err) ? status_ok : status_failed;
    }
    if (vt_map_count(&core->sessions) == 0) {
        error_set(err, "no sessions");
        return status_failed;
    }
    struct sessions_found target = {0};
    if (there) {
        sessions_find_from_session(core, s, &target);
    } else if (how->name.len != 0) {
        error_set(err, "can't find session: %.*s", (int)how->name.len, how->name.ptr);
        return status_failed;
    } else {
        sessions_find_from_nothing(core, &target);
        if (!target.has_session) {
            error_set(err, "no sessions");
            return status_failed;
        }
        s = target.session;
    }
    if (sessions_client_check_nested(core, client)) {
        error_set(err, SESSION_CMD_NESTED);
        return status_failed;
    }
    struct session_cmd_attach attach = {0};
    return session_attach_found(core, client, s, &target, &attach, false, err) ? status_ok : status_failed;
}

// --- session attach -----------------------------------------------------------------------------------

static enum sessions_cmd_result session_cmd_attach(struct sessions_core *core, struct sessions_sink *sink,
                                                   const struct lang_request *request) {
    const struct lang_session_attach *r = lang_request_get_session_attach(request);
    if (r == nullptr) {
        return sessions_commands_wrong(sink);
    }
    struct buf text;
    buf_init(&text, core->a);
    bool has;
    enum sessions_cmd_result result = SESSIONS_CMD_ERROR;
    if (sessions_commands_target_text(sink, r->target, &has, &text)) {
        struct session_cmd_attach how = {.detach_others = r->detach_others,
                                         .hangup_others = r->hangup_others,
                                         .read_only = r->read_only,
                                         .has_cwd = r->has_working_directory,
                                         .cwd = r->working_directory,
                                         .has_flags = r->has_client_flags,
                                         .flags = r->client_flags};
        str tflag = buf_str(&text);
        result = session_cmd_attach_to(core, sink, has ? &tflag : nullptr, &how);
    }
    buf_drop(&text);
    return result;
}

// --- session kill --------------------------------------------------------------------------------------

static enum sessions_cmd_result session_cmd_kill(struct sessions_core *core, struct sessions_sink *sink,
                                                 const struct lang_request *request) {
    const struct lang_kill *r = lang_request_get_kill(request);
    if (r == nullptr || r->kind != lang_kill_session) {
        return sessions_commands_wrong(sink);
    }
    struct sessions_found target;
    if (!sessions_commands_find(core, sink, r->target, SESSIONS_TARGET_SESSION, 0, &target) || !target.has_session) {
        return SESSIONS_CMD_ERROR;
    }
    uint32_t s = target.session;
    if (r->clear_alerts) {
        struct sessions_session *ss = sessions_core_session(core, s);
        for (size_t i = 0; i < vt_map_count(&ss->tabs); i++) {
            struct sessions_winlink *wl = vt_map_at(&ss->tabs, i);
            wl->flags &= ~SESSIONS_WINLINK_ALERTFLAGS;
            struct sessions_tab *t = sessions_core_tab(core, wl->tab);
            if (t != nullptr) {
                t->flags &= ~SESSIONS_TAB_ALERTFLAGS;
            }
        }
        sessions_server_redraw_session(core, s);
    } else if (r->all_others) {
        struct sessions_id_list others = {0};
        for (size_t i = 0; i < vt_map_count(&core->sessions); i++) {
            const struct sessions_core_session_entry *e = vt_map_at(&core->sessions, i);
            if (e->id != s) {
                sessions_id_list_push(core->a, &others, e->id);
            }
        }
        for (size_t i = 0; i < others.len; i++) {
            if (sessions_core_session(core, others.items[i]) != nullptr) {
                sessions_server_destroy_session(core, others.items[i]);
                sessions_session_destroy(core, others.items[i], true, "cmd_kill_session_exec");
            }
        }
        sessions_id_list_drop(core->a, &others);
    } else {
        sessions_session_kill(core, s);
    }
    return SESSIONS_CMD_NORMAL;
}

void sessions_session_kill(struct sessions_core *core, uint32_t session) {
    sessions_server_destroy_session(core, session);
    sessions_session_destroy(core, session, true, "cmd_kill_session_exec");
}

// --- session rename -------------------------------------------------------------------------------------

static enum sessions_cmd_result session_cmd_rename(struct sessions_core *core, struct sessions_sink *sink,
                                                   const struct lang_request *request) {
    const struct lang_session_rename *r = lang_request_get_session_rename(request);
    if (r == nullptr) {
        return sessions_commands_wrong(sink);
    }
    struct sessions_found target;
    if (!sessions_commands_find(core, sink, r->target, SESSIONS_TARGET_SESSION, 0, &target) || !target.has_session) {
        return SESSIONS_CMD_ERROR;
    }
    struct buf tmp;
    buf_init(&tmp, core->a);
    sessions_commands_expand_from_target(core, sink, r->name, &tmp);
    struct error err;
    enum status st = sessions_session_rename(core, target.session, buf_str(&tmp), &err);
    buf_drop(&tmp);
    if (st != status_ok) {
        sessions_sink_fail(sink, error_text(&err));
        return SESSIONS_CMD_ERROR;
    }
    return SESSIONS_CMD_NORMAL;
}

enum status sessions_session_rename(struct sessions_core *core, uint32_t session, str name, struct error *err) {
    struct sessions_session *ss = sessions_core_session(core, session);
    if (ss == nullptr) {
        error_set(err, "no session to rename");
        return status_failed;
    }
    struct buf newname;
    buf_init(&newname, core->a);
    enum status st = status_failed;
    if (!sessions_session_check_name(name, &newname)) {
        error_set(err, "invalid session: %.*s", (int)name.len, name.ptr);
    } else if (str_eq(buf_str(&newname), buf_str(&ss->name))) {
        st = status_ok;
    } else if (sessions_session_find(core, buf_str(&newname), &(uint32_t){0})) {
        error_set(err, "duplicate session: %.*s", (int)newname.len, newname.ptr);
    } else {
        buf_clear(&ss->name);
        buf_put(&ss->name, buf_str(&newname));
        sessions_server_status_session(core, session);
        sessions_notify_session(core, "session-renamed", session);
        st = status_ok;
    }
    buf_drop(&newname);
    return st;
}

// --- session list -----------------------------------------------------------------------------------------

static enum sessions_cmd_result session_cmd_list(struct sessions_core *core, struct sessions_sink *sink,
                                                 const struct lang_request *request) {
    const struct lang_list *r = lang_request_get_list(request);
    if (r == nullptr || r->kind != lang_list_sessions) {
        return sessions_commands_wrong(sink);
    }
    struct sessions_commands_list l;
    sessions_commands_list_start(core, sink, r, SESSION_CMD_LIST_TEMPLATE, &l);
    struct sessions_sort_criteria crit =
        sessions_sort_criteria(sessions_sort_order_from_string(r->order.len == 0 ? nullptr : &r->order), r->reverse);
    struct sessions_id_list sessions = sessions_sort_sessions(core, &crit);
    for (size_t i = 0; i < sessions.len; i++) {
        struct sessions_format_context ctx = {.has_client = sink->has_client,
                                              .client = sink->client,
                                              .has_session = true,
                                              .session = sessions.items[i]};
        char number[24];
        int n = snprintf(number, sizeof number, "%zu", i);
        struct sessions_format_extra line = {.key = STR("line"), .value = {number, (size_t)n}};
        sessions_commands_list_one(core, sink, &l, &ctx, &line, 1);
    }
    sessions_id_list_drop(core->a, &sessions);
    return SESSIONS_CMD_NORMAL;
}

// --- session restore ---------------------------------------------------------------------------------------

static enum sessions_cmd_result session_cmd_restore(struct sessions_core *core, struct sessions_sink *sink,
                                                    const struct lang_request *request) {
    const struct lang_session_restore *r = lang_request_get_session_restore(request);
    if (r == nullptr) {
        return sessions_commands_wrong(sink);
    }
    if (r->files.len == 0) {
        struct buf status;
        buf_init(&status, core->a);
        sessions_restore_set_status(core, &status);
        str last;
        if (status.len != 0) {
            sessions_sink_print(sink, buf_str(&status));
        } else if (sessions_restore_set_last(core, &last)) {
            buf_format(&status, "no restore running; last %.*s", (int)last.len, last.ptr);
            sessions_sink_print(sink, buf_str(&status));
        } else {
            sessions_sink_print(sink, STR("no restore running"));
        }
        buf_drop(&status);
        return SESSIONS_CMD_NORMAL;
    }

    // The steps can't run until a hook's program running this client ends, so a client that is
    // one doesn't wait for them. With no client environment nothing says it is one.
    bool wait = sink->has_client && !sessions_job_holds_queue(core, STR(""));
    const struct sessions_client *tcl =
        r->detached ? nullptr : session_cmd_client(core, sink->has_target_client, sink->target_client);
    bool has_tc = tcl != nullptr && tcl->has_session;
    struct error err;
    if (sessions_restore_set_restore(core, r->files.items, r->files.len, has_tc ? &sink->target_client : nullptr,
                                     wait ? &sink->run : nullptr, sink->has_client ? &sink->client : nullptr,
                                     &err) != status_ok) {
        sessions_sink_fail(sink, error_text(&err));
        return SESSIONS_CMD_ERROR;
    }
    return wait ? SESSIONS_CMD_WAIT : SESSIONS_CMD_NORMAL;
}

// --- session reorder ----------------------------------------------------------------------------------------

bool sessions_session_place_from_name(str name, enum sessions_session_place *out) {
    static const char *const names[] = {"front", "back", "forward", "backward"};
    for (size_t i = 0; i < sizeof names / sizeof names[0]; i++) {
        if (str_eq(name, str_from(names[i]))) {
            *out = (enum sessions_session_place)i;
            return true;
        }
    }
    return false;
}

void sessions_session_reorder_row(uint32_t *row, size_t n, uint32_t s, enum sessions_session_place place,
                                  uint32_t other, bool after) {
    size_t from = n;
    for (size_t i = 0; i < n; i++) {
        if (row[i] == s) {
            from = i;
        }
    }
    if (from == n) {
        fault("session %u not in the sessions row", s);
    }
    // The row without s.
    for (size_t i = from; i + 1 < n; i++) {
        row[i] = row[i + 1];
    }
    size_t to = 0;
    switch (place) {
    case SESSIONS_SESSION_PLACE_FRONT:
        to = 0;
        break;
    case SESSIONS_SESSION_PLACE_BACK:
        to = n - 1;
        break;
    case SESSIONS_SESSION_PLACE_FORWARD:
        to = from == 0 ? 0 : from - 1;
        break;
    case SESSIONS_SESSION_PLACE_BACKWARD:
        to = from == n - 1 ? from : from + 1;
        break;
    case SESSIONS_SESSION_PLACE_AT:
        to = n - 1;
        for (size_t i = 0; i + 1 < n; i++) {
            if (row[i] == other) {
                to = i;
                break;
            }
        }
        if (after) {
            to++;
        }
        break;
    }
    if (to > n - 1) {
        to = n - 1;
    }
    for (size_t i = n - 1; i > to; i--) {
        row[i] = row[i - 1];
    }
    row[to] = s;
}

struct lang_target *sessions_session_target(struct allocator *a, uint32_t s) {
    struct lang_target *t = lang_new(a, &lang_target_desc);
    struct lang_session_id *id = lang_new(a, &lang_session_id_desc);
    id->id = s;
    lang_target_set_session(t, id);
    return t;
}

// What a reorder menu's entry calls with: the session and its place.
struct session_cmd_reorder_pick {
    uint32_t session;
    enum sessions_session_place place;
};

// A reorder menu's entry: the session to its place.
static void session_cmd_reorder_picked(struct sessions_core *core, const struct sessions_key_press *press,
                                       const void *data) {
    (void)press;
    const struct session_cmd_reorder_pick *pick = data;
    sessions_session_reorder(core, pick->session, pick->place, 0, false);
}

// Reorder with no place and no -t: the menu of places opens, each a call.
static void session_cmd_reorder_menu_after(struct sessions_core *core, struct sessions_sink *sink, uint32_t s) {
    static const struct {
        const char *label;
        const char *key;
        enum sessions_session_place place;
    } places[] = {
        {"Front", "f", SESSIONS_SESSION_PLACE_FRONT},
        {"Forward", "w", SESSIONS_SESSION_PLACE_FORWARD},
        {"Backward", "s", SESSIONS_SESSION_PLACE_BACKWARD},
        {"Back", "b", SESSIONS_SESSION_PLACE_BACK},
    };
    struct sessions_menu_entry entries[4];
    for (size_t i = 0; i < 4; i++) {
        struct session_cmd_reorder_pick pick = {.session = s, .place = places[i].place};
        entries[i] = (struct sessions_menu_entry){
            .label = str_from(places[i].label),
            .has_key = true,
            .key = str_from(places[i].key),
            .has_action = true,
            .action = sessions_action_call(core->a, "reorder-session", session_cmd_reorder_picked, &pick, sizeof pick),
        };
    }
    struct sessions_key_press press = {.has_client = sink->has_client, .client = sink->client};
    sessions_find_from_session(core, s, &press.current);
    struct sessions_menu_place centre = {.kind = SESSIONS_MENU_PLACE_CENTRE};
    (void)sessions_menu_open(core, &press, STR(" reorder session "), centre, centre, entries, 4);
}

// Where reorder puts the session: -t's session, or a place's name; false (the sink told, or
// nothing to do with *done) when it can't.
static bool session_cmd_reorder_place(struct sessions_core *core, struct sessions_sink *sink,
                                      const struct lang_session_reorder *r, uint32_t s,
                                      enum sessions_session_place *place, uint32_t *other, bool *done) {
    if (r->has_place) {
        if (!sessions_session_place_from_name(r->place, place)) {
            sessions_sink_failf(sink, "unknown place: %.*s", (int)r->place.len, r->place.ptr);
            return false;
        }
        return true;
    }
    struct sessions_found target;
    if (!sessions_commands_find(core, sink, r->target, SESSIONS_TARGET_SESSION, 0, &target) || !target.has_session) {
        return false;
    }
    if (target.session == s) {
        *done = true;
        return false;
    }
    *place = SESSIONS_SESSION_PLACE_AT;
    *other = target.session;
    return true;
}

static enum sessions_cmd_result session_cmd_reorder(struct sessions_core *core, struct sessions_sink *sink,
                                                    const struct lang_request *request) {
    const struct lang_session_reorder *r = lang_request_get_session_reorder(request);
    if (r == nullptr) {
        return sessions_commands_wrong(sink);
    }
    struct sessions_found source;
    if (!sessions_commands_find_source(core, sink, r->source, SESSIONS_TARGET_SESSION, 0, &source) ||
        !source.has_session) {
        return SESSIONS_CMD_ERROR;
    }
    uint32_t s = source.session;
    if (r->after && r->before) {
        sessions_sink_fail(sink, STR("-a and -b cannot be used together"));
        return SESSIONS_CMD_ERROR;
    }
    if (r->has_place && (r->target != nullptr || r->after || r->before)) {
        sessions_sink_failf(sink, "%.*s cannot be used with -t, -a or -b", (int)r->place.len, r->place.ptr);
        return SESSIONS_CMD_ERROR;
    }
    if (!r->has_place && r->target == nullptr) {
        if (r->after || r->before) {
            sessions_sink_fail(sink, STR("-a and -b need -t"));
            return SESSIONS_CMD_ERROR;
        }
        session_cmd_reorder_menu_after(core, sink, s);
        return SESSIONS_CMD_NORMAL;
    }
    enum sessions_session_place place;
    uint32_t other = 0;
    bool done = false;
    if (!session_cmd_reorder_place(core, sink, r, s, &place, &other, &done)) {
        return done ? SESSIONS_CMD_NORMAL : SESSIONS_CMD_ERROR;
    }

    sessions_session_reorder(core, s, place, other, r->after);
    return SESSIONS_CMD_NORMAL;
}

void sessions_session_reorder(struct sessions_core *core, uint32_t session, enum sessions_session_place place,
                              uint32_t other, bool after) {
    if (sessions_core_session(core, session) == nullptr) {
        return;
    }
    str index = STR("index");
    struct sessions_sort_criteria crit = sessions_sort_criteria(sessions_sort_order_from_string(&index), false);
    struct sessions_id_list row = sessions_sort_sessions(core, &crit);
    sessions_session_reorder_row(row.items, row.len, session, place, other, after);
    for (size_t i = 0; i < row.len; i++) {
        struct sessions_session *ss = sessions_core_session(core, row.items[i]);
        if (ss != nullptr) {
            ss->order = (uint32_t)i;
        }
    }
    core->objects->next_session_order = (uint32_t)row.len;
    sessions_id_list_drop(core->a, &row);
    struct sessions_id_list attached = {0};
    for (size_t i = 0; i < vt_map_count(&core->clients); i++) {
        const struct sessions_core_client_entry *e = vt_map_at(&core->clients, i);
        if (e->client->has_session) {
            sessions_id_list_push(core->a, &attached, e->id);
        }
    }
    for (size_t i = 0; i < attached.len; i++) {
        sessions_server_status_client(core, attached.items[i]);
    }
    sessions_id_list_drop(core->a, &attached);
}

// --- set-status -----------------------------------------------------------------------------------------------

bool sessions_session_status_value(enum lang_work_status status, const char **value) {
    switch (status) {
    case lang_work_status_working:
        *value = "working";
        return true;
    case lang_work_status_waiting:
        *value = "waiting";
        return true;
    case lang_work_status_attention:
        *value = "attention";
        return true;
    case lang_work_status_done:
        *value = nullptr;
        return true;
    case lang_work_status_none:
        break;
    }
    return false;
}

static struct sessions_place session_cmd_tab_place(uint32_t t) {
    return (struct sessions_place){.kind = SESSIONS_PLACE_TAB, .id = t};
}

// Sets or removes a tab's @claude (cmd_set_status_window).
static void session_cmd_set_status_tab(struct sessions_core *core, uint32_t t, const char *state) {
    if (state != nullptr) {
        sessions_options_set_string(core, session_cmd_tab_place(t), STR(SESSIONS_SET_STATUS_OPTION), false,
                                    str_from(state));
        return;
    }
    const struct sessions_tab *tab = sessions_core_tab(core, t);
    if (tab != nullptr && sessions_options_get_only(&tab->options, STR(SESSIONS_SET_STATUS_OPTION)) != nullptr) {
        struct error err;
        (void)sessions_options_remove_or_default(core, session_cmd_tab_place(t), STR(SESSIONS_SET_STATUS_OPTION),
                                                 nullptr, &err);
    }
}

static enum sessions_cmd_result session_cmd_set_status(struct sessions_core *core, struct sessions_sink *sink,
                                                       const struct lang_request *request) {
    enum lang_work_status status;
    const struct lang_target *spec;
    enum sessions_target_kind kind;
    const struct lang_tab_set_status *tr = lang_request_get_tab_set_status(request);
    const struct lang_session_set_status *sr = lang_request_get_session_set_status(request);
    if (tr != nullptr) {
        status = tr->status;
        spec = tr->target;
        kind = SESSIONS_TARGET_TAB;
    } else if (sr != nullptr) {
        status = sr->status;
        spec = sr->target;
        kind = SESSIONS_TARGET_SESSION;
    } else {
        return sessions_commands_wrong(sink);
    }
    struct sessions_found target;
    if (!sessions_commands_find(core, sink, spec, kind, 0, &target)) {
        return SESSIONS_CMD_ERROR;
    }
    const char *state;
    if (!sessions_session_status_value(status, &state)) {
        // As a person writes a status: its word, or the number a tool sent.
        const char *word = nullptr;
        for (size_t i = 0; i < lang_work_status_enum.count; i++) {
            if (lang_work_status_enum.values[i].number == (int32_t)status) {
                word = lang_work_status_enum.values[i].word;
            }
        }
        if (word != nullptr) {
            sessions_sink_failf(sink, "unknown status %s: working, waiting, attention or done", word);
        } else {
            sessions_sink_failf(sink, "unknown status %d: working, waiting, attention or done", (int)status);
        }
        return SESSIONS_CMD_ERROR;
    }
    if (kind == SESSIONS_TARGET_TAB) {
        if (target.has_tab) {
            session_cmd_set_status_tab(core, target.tab, state);
        }
    } else {
        const struct sessions_session *ss = target.has_session ? sessions_core_session(core, target.session) : nullptr;
        struct sessions_id_list tabs = {0};
        for (size_t i = 0; ss != nullptr && i < vt_map_count(&ss->tabs); i++) {
            const struct sessions_winlink *wl = vt_map_at(&ss->tabs, i);
            sessions_id_list_push(core->a, &tabs, wl->tab);
        }
        for (size_t i = 0; i < tabs.len; i++) {
            session_cmd_set_status_tab(core, tabs.items[i], state);
        }
        sessions_id_list_drop(core->a, &tabs);
    }
    sessions_options_push_changes(core, STR(SESSIONS_SET_STATUS_OPTION));
    return SESSIONS_CMD_NORMAL;
}

// The tab a client is looking at: the current one of a client with focus (window_seen_by).
static bool session_cmd_tab_seen_by(const struct sessions_core *core, const struct sessions_client *c, uint32_t *t) {
    if (!c->has_session) {
        return false;
    }
    const struct sessions_session *s = sessions_core_session(core, c->session);
    if (s == nullptr || !sessions_session_current_tab(s, t)) {
        return false;
    }
    if ((c->flags & (SESSIONS_CLIENT_SUSPENDED | SESSIONS_CLIENT_EXIT)) != 0) {
        return false;
    }
    return (c->flags & SESSIONS_CLIENT_FOCUSED) != 0;
}

bool sessions_session_tab_seen(const struct sessions_core *core, uint32_t t) {
    for (size_t i = 0; i < vt_map_count(&core->clients); i++) {
        const struct sessions_core_client_entry *e = vt_map_at(&core->clients, i);
        uint32_t seen;
        if (session_cmd_tab_seen_by(core, e->client, &seen) && seen == t) {
            return true;
        }
    }
    return false;
}

void sessions_needs_window_status_seen(struct sessions_core *core) {
    struct sessions_id_list seen = {0};
    for (size_t i = 0; i < vt_map_count(&core->clients); i++) {
        const struct sessions_core_client_entry *e = vt_map_at(&core->clients, i);
        uint32_t t;
        if (session_cmd_tab_seen_by(core, e->client, &t)) {
            sessions_id_list_push(core->a, &seen, t);
        }
    }
    for (size_t i = 0; i < seen.len; i++) {
        uint32_t t = seen.items[i];
        const struct sessions_tab *tab = sessions_core_tab(core, t);
        bool attention =
            tab != nullptr && sessions_options_get_only(&tab->options, STR(SESSIONS_SET_STATUS_OPTION)) != nullptr &&
            str_eq(sessions_options_get_string(core, session_cmd_tab_place(t), STR(SESSIONS_SET_STATUS_OPTION)),
                   STR("attention"));
        if (attention) {
            struct error err;
            (void)sessions_options_remove_or_default(core, session_cmd_tab_place(t), STR(SESSIONS_SET_STATUS_OPTION),
                                                     nullptr, &err);
            sessions_server_status_window(core, t);
        }
    }
    sessions_id_list_drop(core->a, &seen);
}

// --- session lock -----------------------------------------------------------------------------------------------

static enum sessions_cmd_result session_cmd_lock(struct sessions_core *core, struct sessions_sink *sink,
                                                 const struct lang_request *request) {
    const struct lang_session_lock *r = lang_request_get_session_lock(request);
    if (r == nullptr) {
        return sessions_commands_wrong(sink);
    }
    struct sessions_found target;
    if (!sessions_commands_find(core, sink, r->target, SESSIONS_TARGET_SESSION, 0, &target)) {
        return SESSIONS_CMD_ERROR;
    }
    if (target.has_session) {
        sessions_server_lock_session(core, target.session);
    }
    sessions_resize_recalculate_sizes_now(core, false);
    return SESSIONS_CMD_NORMAL;
}

// --- The entries ---------------------------------------------------------------------------------------------------

const struct sessions_command_entry sessions_cmd_session_new = {
    .piece = "sessions",
    .noun = "session",
    .verb = "new",
    .old_name = "new-session",
    .alias = "new",
    .usage = "[-AdDEHNPX] [-c start-directory] [-e environment] [-F format] [-f flags] [-n window-name] [-s "
             "session-name] [-t target-session] [-x width] [-y height] [shell-command [argument ...]]",
    .target = SESSIONS_TARGET_SESSION,
    .flags = SESSIONS_COMMAND_START_SERVER | SESSIONS_COMMAND_WAITS_RESTORE,
    .call = session_cmd_new,
};

const struct sessions_command_entry sessions_cmd_session_has = {
    .piece = "sessions",
    .noun = "session",
    .verb = "has",
    .old_name = "has-session",
    .alias = "has",
    .usage = "[-t target-session]",
    .target = SESSIONS_TARGET_SESSION,
    .call = session_cmd_has,
};

const struct sessions_command_entry sessions_cmd_session_attach = {
    .piece = "sessions",
    .noun = "session",
    .verb = "attach",
    .old_name = "attach-session",
    .alias = "attach",
    .usage = "[-dErx] [-c working-directory] [-f flags] [-t target-session]",
    .target = SESSIONS_TARGET_NONE,
    .flags = SESSIONS_COMMAND_START_SERVER | SESSIONS_COMMAND_READ_ONLY,
    .call = session_cmd_attach,
};

const struct sessions_command_entry sessions_cmd_session_kill = {
    .piece = "sessions",
    .noun = "session",
    .verb = "kill",
    .old_name = "kill-session",
    .usage = "[-aC] [-t target-session]",
    .target = SESSIONS_TARGET_SESSION,
    .call = session_cmd_kill,
};

const struct sessions_command_entry sessions_cmd_session_rename = {
    .piece = "sessions",
    .noun = "session",
    .verb = "rename",
    .old_name = "rename-session",
    .alias = "rename",
    .usage = "[-t target-session] new-name",
    .target = SESSIONS_TARGET_SESSION,
    .flags = SESSIONS_COMMAND_AFTER_HOOK,
    .call = session_cmd_rename,
};

const struct sessions_command_entry sessions_cmd_session_list = {
    .piece = "sessions",
    .noun = "session",
    .verb = "list",
    .old_name = "list-sessions",
    .alias = "ls",
    .usage = "[-r] [-F format] [-f filter] [-O order]",
    .target = SESSIONS_TARGET_NONE,
    .flags = SESSIONS_COMMAND_AFTER_HOOK,
    .call = session_cmd_list,
};

const struct sessions_command_entry sessions_cmd_session_restore = {
    .piece = "sessions",
    .noun = "session",
    .verb = "restore",
    .old_name = "restore-set",
    .usage = "[-d] [file ...]",
    .target = SESSIONS_TARGET_NONE,
    .call = session_cmd_restore,
};

const struct sessions_command_entry sessions_cmd_session_reorder = {
    .piece = "sessions",
    .noun = "session",
    .verb = "reorder",
    .old_name = "reorder-session",
    .alias = "reorders",
    .usage = "[-ab] [-s src-session] [-t dst-session] [front|back|forward|backward]",
    .target = SESSIONS_TARGET_SESSION,
    .call = session_cmd_reorder,
};

const struct sessions_command_entry sessions_cmd_session_set_status = {
    .piece = "sessions",
    .noun = "session",
    .verb = "set-status",
    .old_name = "set-session-status",
    .usage = "[-t target-session] working|waiting|attention|done",
    .target = SESSIONS_TARGET_SESSION,
    .flags = SESSIONS_COMMAND_AFTER_HOOK,
    .call = session_cmd_set_status,
};

const struct sessions_command_entry sessions_cmd_tab_set_status = {
    .piece = "sessions",
    .noun = "tab",
    .verb = "set-status",
    .old_name = "set-window-status",
    .usage = "[-t target-window] working|waiting|attention|done",
    .target = SESSIONS_TARGET_TAB,
    .flags = SESSIONS_COMMAND_AFTER_HOOK,
    .call = session_cmd_set_status,
};

const struct sessions_command_entry sessions_cmd_session_lock = {
    .piece = "sessions",
    .noun = "session",
    .verb = "lock",
    .old_name = "lock-session",
    .alias = "locks",
    .usage = "[-t target-session]",
    .target = SESSIONS_TARGET_SESSION,
    .flags = SESSIONS_COMMAND_AFTER_HOOK,
    .call = session_cmd_lock,
};

const struct sessions_command_entry *const sessions_cmd_session_entries[] = {
    &sessions_cmd_session_new,     &sessions_cmd_session_has,     &sessions_cmd_session_attach,
    &sessions_cmd_session_kill,    &sessions_cmd_session_rename,  &sessions_cmd_session_list,
    &sessions_cmd_session_restore, &sessions_cmd_session_reorder, &sessions_cmd_session_set_status,
    &sessions_cmd_tab_set_status,  &sessions_cmd_session_lock,
};
const size_t sessions_cmd_session_entries_count =
    sizeof sessions_cmd_session_entries / sizeof sessions_cmd_session_entries[0];
