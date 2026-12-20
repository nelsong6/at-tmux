// pane: split, kill, close (and tab and session close), select, last, swap, join, move, break,
// resize, respawn. The rest of the pane commands are commands_pane_io.c's.
//
// Stated differences from the C (nothing reads them):
// - Sizes (-l, -p, -x, -y) are not format-expanded: a request's value is a number or a
//   percentage, never a `#{...}`.
// - `pane select -T` sets the title as given; the C expanded formats in it.
// - `pane join -p N` and `pane move -p N` take N percent; the C read -l there by mistake and
//   failed with "size missing".
//
// From tmux's cmd-split-window.c, cmd-kill-pane.c, cmd-select-pane.c, cmd-swap-pane.c,
// cmd-break-pane.c and cmd-resize-pane.c:
// Copyright (c) 2009 Nicholas Marriott <nicholas.marriott@gmail.com>
// From tmux's cmd-join-pane.c:
// Copyright (c) 2011 George Nachman <tmux@georgester.com>
// Copyright (c) 2009 Nicholas Marriott <nicholas.marriott@gmail.com>
// From tmux's cmd-respawn-pane.c:
// Copyright (c) 2008 Nicholas Marriott <nicholas.marriott@gmail.com>
// Copyright (c) 2011 Marcel P. Partap <mpartap@gmx.net>
// ISC licence: see COPYING.
#include "sessions/commands.h"

#include <inttypes.h>
#include <stdio.h>

#include "sessions/answer.h"
#include "sessions/client.h"
#include "sessions/core.h"
#include "sessions/environment.h"
#include "sessions/layout.h"
#include "sessions/names.h"
#include "sessions/notify.h"
#include "sessions/objects.h"
#include "sessions/options.h"
#include "sessions/pane.h"
#include "sessions/resize.h"
#include "sessions/restore.h"
#include "sessions/server.h"
#include "sessions/session.h"
#include "sessions/spawn.h"
#include "sessions/style.h"
#include "sessions/tab.h"
#include "sessions/tty.h"

#define PANE_CMD_SPLIT_TEMPLATE "#{session_name}:#{tab_index}.#{pane_index}"
#define PANE_CMD_BREAK_TEMPLATE "#{session_name}:#{tab_index}.#{pane_index}"

static struct sessions_place pane_cmd_place(enum sessions_place_kind kind, uint32_t id) {
    return (struct sessions_place){.kind = kind, .id = id};
}

void sessions_commands_pane_flags(struct sessions_core *core, uint32_t pane, uint32_t set, uint32_t clear) {
    struct sessions_pane *wp = sessions_core_pane(core, pane);
    if (wp != nullptr) {
        wp->flags = (wp->flags | set) & ~clear;
    }
}

void sessions_commands_pane_changed(struct sessions_core *core, uint32_t pane) {
    const struct sessions_pane *wp = sessions_core_pane(core, pane);
    if (wp == nullptr) {
        return;
    }
    uint32_t t = wp->tab;
    sessions_server_redraw_window_borders(core, t);
    sessions_server_status_window(core, t);
}

bool sessions_commands_size(struct sessions_sink *sink, const char *what, str text, int64_t curval, int32_t *out) {
    int64_t n;
    struct error err;
    if (sessions_string_percentage(text, 0, INT32_MAX, curval, &n, &err) != status_ok) {
        str why = error_text(&err);
        sessions_sink_failf(sink, "%s %.*s", what, (int)why.len, why.ptr);
        return false;
    }
    *out = (int32_t)n;
    return true;
}

// The current size a -l or -p reads against: the tab's with -f, else the pane's, across a
// left-right split and down a top-bottom one.
static uint32_t pane_cmd_curval(const struct sessions_core *core, uint32_t t, uint32_t p, bool full,
                                enum sessions_layout_type kind) {
    const struct sessions_tab *w = sessions_core_tab(core, t);
    const struct sessions_pane *wp = sessions_core_pane(core, p);
    bool down = kind == SESSIONS_LAYOUT_TOPBOTTOM;
    if (full) {
        return w == nullptr ? 0 : down ? w->sy : w->sx;
    }
    return wp == nullptr ? 0 : down ? wp->sy : wp->sx;
}

// -l given as a typed size, or -p's legacy percentage: the size (-1 for none), false (the sink
// told why) when it doesn't read.
static bool pane_cmd_split_size(struct sessions_sink *sink, const struct lang_size *size, bool has_percent,
                                uint32_t percent, int64_t curval, int32_t *out) {
    *out = -1;
    if (size != nullptr) {
        char text[32];
        str s;
        switch (size->size_case) {
        case lang_size_is_cells:
            s = (str){text, (size_t)snprintf(text, sizeof text, "%" PRIu32, *lang_size_get_cells(size))};
            break;
        case lang_size_is_percent:
            s = (str){text, (size_t)snprintf(text, sizeof text, "%" PRIu32 "%%", *lang_size_get_percent(size))};
            break;
        case lang_size_size_none:
            s = STR("");
            break;
        }
        return sessions_commands_size(sink, "size", s, curval, out);
    }
    if (has_percent) {
        if (percent > 100) {
            sessions_sink_fail(sink, STR("size too large"));
            return false;
        }
        *out = (int32_t)(curval * percent / 100);
    }
    return true;
}

enum status sessions_commands_pane_options(struct sessions_core *core, const struct sessions_command_program *prog,
                                           const uint32_t *pane, struct error *err) {
    for (size_t i = 0; i < prog->noptions; i++) {
        str name = prog->options[i].name;
        str value = prog->options[i].value;
        if (name.len != 0 && name.ptr[0] == '@') {
            if (pane != nullptr) {
                sessions_options_set_string(core, pane_cmd_place(SESSIONS_PLACE_PANE, *pane), name, false, value);
            }
            continue;
        }
        const struct sessions_option_entry *entry = sessions_options_table_find(core, name);
        if (entry == nullptr || (entry->scope & SESSIONS_SCOPE_PANE) == 0) {
            error_set(err, "not a pane option: %.*s", (int)name.len, name.ptr);
            return status_failed;
        }
        enum status ok = pane != nullptr
                             ? sessions_options_from_string(core, pane_cmd_place(SESSIONS_PLACE_PANE, *pane), entry,
                                                            str_from(entry->name), &value, false, err)
                             : sessions_options_value_check(core->a, entry, value, err);
        if (ok != status_ok) {
            return status_failed;
        }
    }
    return status_ok;
}

// A pane spawned (or respawned) for who sc says asks, under command's name in the log.
STATUS static enum status pane_cmd_spawn_as(struct sessions_core *core, const char *command,
                                            struct sessions_spawn_context *sc,
                                            const struct sessions_command_program *prog, uint32_t *pane,
                                            struct error *err) {
    sc->command = command;
    sc->argv = prog->argv;
    sc->argc = prog->argc;
    sc->run = prog->run;
    sc->cwd = prog->has_cwd ? &prog->cwd : nullptr;
    struct sessions_environment *env = nullptr;
    if (prog->nenvironment != 0) {
        env = sessions_environment_new(core->a);
        for (size_t i = 0; i < prog->nenvironment; i++) {
            sessions_environment_set(env, prog->environment[i].name, 0, prog->environment[i].value);
        }
        sc->environment = env;
    }
    enum status ok = sessions_spawn_pane(core, sc, pane, err);
    if (env != nullptr) {
        sessions_environment_free(core->a, env);
    }
    return ok;
}

enum status sessions_commands_spawn_pane(struct sessions_core *core, const struct sessions_sink *sink,
                                         struct sessions_spawn_context *sc,
                                         const struct sessions_command_program *prog, uint32_t *pane,
                                         struct error *err) {
    sc->client = sink->has_client ? &sink->client : nullptr;
    sc->target_session = sink->target.has_session ? &sink->target.session : nullptr;
    sc->tc = sink->has_target_client ? &sink->target_client : nullptr;
    // A person's typed program is a line they gave.
    sc->flags |= SESSIONS_SPAWN_LINE;
    return pane_cmd_spawn_as(core, "pane split", sc, prog, pane, err);
}

// A pane made and then given up: out of the clients, its cell and its tab.
static void pane_cmd_unmake(struct sessions_core *core, uint32_t t, uint32_t p) {
    sessions_server_client_remove_pane(core, p);
    sessions_layout_close_pane(core, p);
    sessions_tab_remove_pane(core, t, p);
}

// --- pane split --------------------------------------------------------------------------------------

static enum sessions_cmd_result pane_cmd_split_with(struct sessions_core *core, struct sessions_sink *sink,
                                                    const struct lang_pane_split *r,
                                                    const struct sessions_command_program *prog,
                                                    const struct sessions_at *at) {
    uint32_t s = at->s;
    uint32_t idx = at->idx;
    uint32_t p = at->p;
    const struct sessions_pane *pp = sessions_core_pane(core, p);
    if (pp == nullptr) {
        return SESSIONS_CMD_ERROR;
    }
    uint32_t t = pp->tab;
    enum sessions_layout_type kind =
        r->direction == lang_split_right ? SESSIONS_LAYOUT_LEFTRIGHT : SESSIONS_LAYOUT_TOPBOTTOM;

    // If the 'p' flag is dropped then this bit can be moved into 'l'.
    int64_t curval = 0;
    if (r->size != nullptr || r->has_percent_legacy) {
        curval = pane_cmd_curval(core, t, p, r->full, kind);
    }
    int32_t size;
    if (!pane_cmd_split_size(sink, r->size, r->has_percent_legacy, r->percent_legacy, curval, &size)) {
        return SESSIONS_CMD_ERROR;
    }

    if (r->has_adopt_file && (prog->argc != 0 || r->stdin_to_pane)) {
        sessions_sink_fail(sink, STR("-M takes the pane's program from pane-file"));
        return SESSIONS_CMD_ERROR;
    }

    (void)sessions_tab_push_zoom(core, t, true, r->zoom);
    bool input = r->stdin_to_pane && prog->argc == 0;

    uint32_t flags = 0;
    if (r->before) {
        flags |= SESSIONS_SPAWN_BEFORE;
    }
    if (r->full) {
        flags |= SESSIONS_SPAWN_FULLSIZE;
    }
    if (input || r->has_adopt_file || (prog->argc == 1 && prog->argv[0].len == 0)) {
        flags |= SESSIONS_SPAWN_EMPTY;
    }

    sessions_cell_id lc = sessions_layout_split_pane(core, p, kind, size >= 0, size, flags);
    if (lc == SESSIONS_NO_CELL) {
        sessions_sink_fail(sink, STR("no space for new pane"));
        return SESSIONS_CMD_ERROR;
    }

    struct sessions_spawn_context sc = sessions_spawn_context(s);
    sc.has_wl = true;
    sc.wl = idx;
    sc.has_wp0 = true;
    sc.wp0 = p;
    sc.has_lc = true;
    sc.lc = lc;
    sc.idx = -1;
    sc.flags = flags;
    if (r->detached) {
        sc.flags |= SESSIONS_SPAWN_DETACHED;
    }
    if (r->zoom) {
        sc.flags |= SESSIONS_SPAWN_ZOOM;
    }
    if (r->native) {
        sc.flags |= SESSIONS_SPAWN_NATIVE;
    }
    if (r->keep_shell_on_failure) {
        sc.flags |= SESSIONS_SPAWN_SHELLFALLBACK;
    }

    struct error err;
    if (prog->noptions != 0 && sessions_commands_pane_options(core, prog, nullptr, &err) != status_ok) {
        sessions_sink_fail(sink, error_text(&err));
        return SESSIONS_CMD_ERROR;
    }
    uint32_t new_wp;
    if (sessions_commands_spawn_pane(core, sink, &sc, prog, &new_wp, &err) != status_ok) {
        str why = error_text(&err);
        sessions_sink_failf(sink, "create pane failed: %.*s", (int)why.len, why.ptr);
        return SESSIONS_CMD_ERROR;
    }
    if (prog->noptions != 0) {
        (void)sessions_commands_pane_options(core, prog, &new_wp, &err);
    }
    if (r->has_adopt_file && sessions_restore_import_pane(core, new_wp, r->adopt_file, &err) != status_ok) {
        pane_cmd_unmake(core, t, new_wp);
        (void)sessions_tab_pop_zoom(core, t);
        sessions_sink_fail(sink, error_text(&err));
        return SESSIONS_CMD_ERROR;
    }
    if (input) {
        bool reading;
        if (sessions_pane_start_input(core, new_wp, sink, &reading, &err) != status_ok) {
            pane_cmd_unmake(core, t, new_wp);
            sessions_sink_fail(sink, error_text(&err));
            return SESSIONS_CMD_ERROR;
        }
        // Reading the client's stdin: the run waits for its end; nothing to read: done now.
        input = reading;
    }
    if (!r->detached && !sessions_find_from_winlink_pane(core, s, idx, new_wp, &sink->current)) {
        sink->current = (struct sessions_found){0};
    }
    (void)sessions_tab_pop_zoom(core, t);
    sessions_server_redraw_window(core, t);
    sessions_server_status_session(core, s);

    if (r->print) {
        str template = r->has_print_format ? r->print_format : STR(PANE_CMD_SPLIT_TEMPLATE);
        sessions_commands_print_format(core, sink, template, sink->has_target_client ? &sink->target_client : nullptr,
                                       s, t, &new_wp);
    }

    struct sessions_found fs = {0};
    (void)sessions_find_from_winlink_pane(core, s, idx, new_wp, &fs);
    sessions_commands_insert_hook(core, sink, &s, &fs, "after-pane-split");
    return input ? SESSIONS_CMD_WAIT : SESSIONS_CMD_NORMAL;
}

static enum sessions_cmd_result pane_cmd_split(struct sessions_core *core, struct sessions_sink *sink,
                                               const struct lang_request *request) {
    const struct lang_pane_split *r = lang_request_get_pane_split(request);
    if (r == nullptr) {
        sessions_sink_fail(sink, STR("not a PaneSplit request"));
        return SESSIONS_CMD_ERROR;
    }
    struct sessions_at at;
    if (!sessions_commands_target(core, sink, r->target, SESSIONS_TARGET_PANE, &at)) {
        return SESSIONS_CMD_ERROR;
    }
    struct sessions_command_program prog;
    sessions_command_program_from(core->a, r->program, &r->options, &prog);
    enum sessions_cmd_result result = pane_cmd_split_with(core, sink, r, &prog, &at);
    sessions_command_program_drop(core->a, &prog);
    return result;
}

STATUS enum status sessions_pane_split(struct sessions_core *core, const uint32_t *client, uint32_t pane, bool right,
                                      struct error *err) {
    struct sessions_pane_split_how how = {.client = client, .pane = pane, .right = right};
    return sessions_pane_split_with(core, &how, nullptr, err);
}

STATUS enum status sessions_pane_split_with(struct sessions_core *core, const struct sessions_pane_split_how *how,
                                           uint32_t *made, struct error *err) {
    const uint32_t *client = how->client;
    uint32_t pane = how->pane;
    struct sessions_found at;
    sessions_find_from_pane(core, pane, &at);
    if (!at.has_session || !at.has_tab_index || !at.has_tab) {
        error_set(err, "no pane to split");
        return status_failed;
    }
    uint32_t t = at.tab;
    enum sessions_layout_type kind = how->right ? SESSIONS_LAYOUT_LEFTRIGHT : SESSIONS_LAYOUT_TOPBOTTOM;
    (void)sessions_tab_push_zoom(core, t, true, false);
    sessions_cell_id lc = sessions_layout_split_pane(core, pane, kind, how->has_size,
                                                     how->has_size ? (int32_t)how->cells : -1, 0);
    if (lc == SESSIONS_NO_CELL) {
        (void)sessions_tab_pop_zoom(core, t);
        error_set(err, "no space for new pane");
        return status_failed;
    }
    struct sessions_spawn_context sc = sessions_spawn_context(at.session);
    sc.client = client;
    sc.target_session = &at.session;
    sc.has_wl = true;
    sc.wl = at.tab_index;
    sc.has_wp0 = true;
    sc.wp0 = pane;
    sc.has_lc = true;
    sc.lc = lc;
    sc.idx = -1;
    if (how->native) {
        sc.flags |= SESSIONS_SPAWN_NATIVE;
    }
    if (how->keep_shell_on_failure) {
        sc.flags |= SESSIONS_SPAWN_SHELLFALLBACK;
    }
    if (how->detached) {
        sc.flags |= SESSIONS_SPAWN_DETACHED;
    }
    struct sessions_command_program prog;
    sessions_command_program_from(core->a, how->program, nullptr, &prog);
    prog.run = how->run;
    uint32_t new_wp;
    struct error why;
    enum status spawned = pane_cmd_spawn_as(core, "pane split", &sc, &prog, &new_wp, &why);
    sessions_command_program_drop(core->a, &prog);
    if (spawned != status_ok) {
        (void)sessions_tab_pop_zoom(core, t);
        str w = error_text(&why);
        error_set(err, "create pane failed: %.*s", (int)w.len, w.ptr);
        return status_failed;
    }
    if (made != nullptr) {
        *made = new_wp;
    }
    (void)sessions_tab_pop_zoom(core, t);
    sessions_server_redraw_window(core, t);
    sessions_server_status_session(core, at.session);
    return status_ok;
}

// --- pane kill -----------------------------------------------------------------------------------------

static enum sessions_cmd_result pane_cmd_kill(struct sessions_core *core, struct sessions_sink *sink,
                                              const struct lang_request *request) {
    const struct lang_kill *r = lang_request_get_kill(request);
    if (r == nullptr) {
        sessions_sink_fail(sink, STR("not a Kill request"));
        return SESSIONS_CMD_ERROR;
    }
    struct sessions_at at;
    if (!sessions_commands_target(core, sink, r->target, SESSIONS_TARGET_PANE, &at)) {
        return SESSIONS_CMD_ERROR;
    }
    if (!r->all_others) {
        sessions_server_kill_pane(core, at.p);
        return SESSIONS_CMD_NORMAL;
    }
    uint32_t t = at.t;
    sessions_server_unzoom_window(core, t);
    struct sessions_id_list panes = sessions_id_list_copy(core->a, &sessions_core_tab(core, t)->panes);
    for (size_t i = 0; i < panes.len; i++) {
        if (panes.items[i] != at.p) {
            pane_cmd_unmake(core, t, panes.items[i]);
        }
    }
    sessions_id_list_drop(core->a, &panes);
    sessions_server_redraw_window(core, t);
    return SESSIONS_CMD_NORMAL;
}

// --- close -----------------------------------------------------------------------------------------------

// cmd_close_other_windows: every tab in the session but keep, each once however often it is linked;
// closing one may remove it at once, so they are listed first.
static void pane_cmd_close_other_tabs(struct sessions_core *core, uint32_t s, uint32_t keep) {
    struct sessions_id_list list = {0};
    const struct sessions_session *ss = sessions_core_session(core, s);
    for (size_t i = 0; ss != nullptr && i < vt_map_count(&ss->tabs); i++) {
        const struct sessions_winlink *wl = vt_map_at(&ss->tabs, i);
        if (wl->tab != keep && !sessions_id_list_contains(&list, wl->tab)) {
            sessions_id_list_push(core->a, &list, wl->tab);
        }
    }
    for (size_t i = 0; i < list.len; i++) {
        sessions_tab_add_ref(core, list.items[i], "close_other_tabs");
    }
    for (size_t i = 0; i < list.len; i++) {
        sessions_server_close_window(core, list.items[i]);
        sessions_tab_remove_ref(core, list.items[i], "close_other_tabs");
    }
    sessions_id_list_drop(core->a, &list);
}

static enum sessions_cmd_result pane_cmd_close_pane(struct sessions_core *core, struct sessions_sink *sink,
                                                    const struct lang_request *request) {
    const struct lang_pane_close *r = lang_request_get_pane_close(request);
    if (r == nullptr) {
        sessions_sink_fail(sink, STR("not a PaneClose request"));
        return SESSIONS_CMD_ERROR;
    }
    struct sessions_at at;
    if (!sessions_commands_target(core, sink, r->target, SESSIONS_TARGET_PANE, &at)) {
        return SESSIONS_CMD_ERROR;
    }
    if (!r->all_others) {
        sessions_server_close_pane(core, at.p);
        return SESSIONS_CMD_NORMAL;
    }
    struct sessions_id_list panes = sessions_id_list_copy(core->a, &sessions_core_tab(core, at.t)->panes);
    for (size_t i = 0; i < panes.len; i++) {
        if (panes.items[i] != at.p) {
            sessions_server_close_pane(core, panes.items[i]);
        }
    }
    sessions_id_list_drop(core->a, &panes);
    return SESSIONS_CMD_NORMAL;
}

static enum sessions_cmd_result pane_cmd_close_tab(struct sessions_core *core, struct sessions_sink *sink,
                                                   const struct lang_request *request) {
    const struct lang_tab_close *r = lang_request_get_tab_close(request);
    if (r == nullptr) {
        sessions_sink_fail(sink, STR("not a TabClose request"));
        return SESSIONS_CMD_ERROR;
    }
    struct sessions_at at;
    if (!sessions_commands_target(core, sink, r->target, SESSIONS_TARGET_TAB, &at)) {
        return SESSIONS_CMD_ERROR;
    }
    if (r->all_others) {
        pane_cmd_close_other_tabs(core, at.s, at.t);
    } else {
        sessions_server_close_window(core, at.t);
    }
    return SESSIONS_CMD_NORMAL;
}

static enum sessions_cmd_result pane_cmd_close_session(struct sessions_core *core, struct sessions_sink *sink,
                                                       const struct lang_request *request) {
    const struct lang_session_close *r = lang_request_get_session_close(request);
    if (r == nullptr) {
        sessions_sink_fail(sink, STR("not a SessionClose request"));
        return SESSIONS_CMD_ERROR;
    }
    struct sessions_found f;
    if (!sessions_commands_target_found(core, sink, r->target, SESSIONS_TARGET_SESSION, &f) || !f.has_session) {
        return SESSIONS_CMD_ERROR;
    }
    uint32_t s = f.session;
    if (!r->all_others) {
        sessions_server_close_session(core, s);
        return SESSIONS_CMD_NORMAL;
    }
    struct sessions_id_list others = {0};
    for (size_t i = 0; i < vt_map_count(&core->sessions); i++) {
        const struct sessions_core_session_entry *se = vt_map_at(&core->sessions, i);
        if (se->id != s) {
            sessions_id_list_push(core->a, &others, se->id);
        }
    }
    for (size_t i = 0; i < others.len; i++) {
        if (sessions_core_session(core, others.items[i]) != nullptr) {
            sessions_server_close_session(core, others.items[i]);
        }
    }
    sessions_id_list_drop(core->a, &others);
    return SESSIONS_CMD_NORMAL;
}

// --- pane select, last -----------------------------------------------------------------------------------

// select-pane's and last-pane's arguments.
struct pane_cmd_select_args {
    bool last;
    bool down;
    bool up;
    bool left;
    bool right;
    bool disable_input;
    bool enable_input;
    bool mark;
    bool clear_mark;
    bool keep_zoom;
    bool show_style;
    bool has_style;
    str style;
    bool has_title;
    str title;
};

// cmd_select_pane_redraw: the whole tab for a client showing it bigger than its terminal (the
// offset may change), else its borders and the status of each client it is in.
static void pane_cmd_select_redraw(struct sessions_core *core, uint32_t t) {
    struct sessions_id_list clients = {0};
    sessions_client_list(core, core->a, &clients);
    for (size_t i = 0; i < clients.len; i++) {
        uint32_t c = clients.items[i];
        struct sessions_client *cl = sessions_core_client(core, c);
        if (cl == nullptr || !cl->has_session) {
            continue;
        }
        uint32_t s = cl->session;
        const struct sessions_session *ss = sessions_core_session(core, s);
        uint32_t current_tab;
        bool current = ss != nullptr && sessions_session_current_tab(ss, &current_tab) && current_tab == t;
        uint32_t ox;
        uint32_t oy;
        uint32_t sx;
        uint32_t sy;
        if (current && sessions_tty_window_offset(core, c, &ox, &oy, &sx, &sy)) {
            sessions_server_redraw_client(core, c);
            continue;
        }
        bool has = sessions_session_has(core, s, t);
        cl = sessions_core_client(core, c);
        if (current) {
            cl->flags |= SESSIONS_CLIENT_REDRAWBORDERS;
        }
        if (has) {
            cl->flags |= SESSIONS_CLIENT_REDRAWSTATUS;
        }
    }
    sessions_id_list_drop(core->a, &clients);
}

static void pane_cmd_input_on_off(struct sessions_core *core, uint32_t p, bool off) {
    if (off) {
        sessions_commands_pane_flags(core, p, SESSIONS_PANE_INPUTOFF, 0);
    } else {
        sessions_commands_pane_flags(core, p, 0, SESSIONS_PANE_INPUTOFF);
    }
    sessions_commands_pane_changed(core, p);
}

// No last pane found may be because the other pane was spawned without being visited (for example
// split-window -d): with two panes, the other one.
static bool pane_cmd_last_pane(const struct sessions_core *core, uint32_t w, uint32_t *out) {
    const struct sessions_tab *tab = sessions_core_tab(core, w);
    if (tab == nullptr) {
        return false;
    }
    if (tab->last_panes.len != 0) {
        *out = tab->last_panes.items[0];
        return true;
    }
    size_t at;
    if (tab->panes.len != 2 || !tab->has_active || !sessions_id_list_position(&tab->panes, tab->active, &at)) {
        return false;
    }
    if (at > 0) {
        *out = tab->panes.items[at - 1];
        return true;
    }
    if (at + 1 < tab->panes.len) {
        *out = tab->panes.items[at + 1];
        return true;
    }
    return false;
}

static enum sessions_cmd_result pane_cmd_select_last(struct sessions_core *core, struct sessions_sink *sink,
                                                     const struct pane_cmd_select_args *a,
                                                     const struct sessions_at *at) {
    uint32_t w = at->t;
    uint32_t lastwp;
    if (!pane_cmd_last_pane(core, w, &lastwp)) {
        sessions_sink_fail(sink, STR("no last pane"));
        return SESSIONS_CMD_ERROR;
    }
    if (a->enable_input) {
        pane_cmd_input_on_off(core, lastwp, false);
    } else if (a->disable_input) {
        pane_cmd_input_on_off(core, lastwp, true);
    } else {
        if (sessions_tab_push_zoom(core, w, false, a->keep_zoom)) {
            sessions_server_redraw_window(core, w);
        }
        sessions_tab_redraw_active_switch(core, w, lastwp);
        if (sessions_tab_set_active_pane(core, w, lastwp, true)) {
            if (!sessions_find_from_winlink(core, at->s, at->idx, &sink->current)) {
                sink->current = (struct sessions_found){0};
            }
            pane_cmd_select_redraw(core, w);
        }
        if (sessions_tab_pop_zoom(core, w)) {
            sessions_server_redraw_window(core, w);
        }
    }
    return SESSIONS_CMD_NORMAL;
}

static void pane_cmd_select_mark(struct sessions_core *core, const struct pane_cmd_select_args *a,
                                 const struct sessions_at *at) {
    uint32_t lastwp;
    bool has_last = sessions_server_marked_pane(core, &lastwp);
    if (a->clear_mark || sessions_server_is_marked(core, at->s, at->idx, at->p)) {
        sessions_server_clear_marked(core);
    } else {
        sessions_server_set_marked(core, at->s, at->idx, at->p);
    }
    uint32_t markedwp;
    bool has_marked = sessions_server_marked_pane(core, &markedwp);
    uint32_t changed = SESSIONS_PANE_REDRAW | SESSIONS_PANE_STYLECHANGED | SESSIONS_PANE_THEMECHANGED;
    if (has_last) {
        sessions_commands_pane_flags(core, lastwp, changed, 0);
        sessions_commands_pane_changed(core, lastwp);
    }
    if (has_marked) {
        sessions_commands_pane_flags(core, markedwp, changed, 0);
        sessions_commands_pane_changed(core, markedwp);
    }
}

// The pane in a direction, the tab's zoom put aside while it is found; false for none.
static bool pane_cmd_select_direction(struct sessions_core *core, const struct pane_cmd_select_args *a, uint32_t w,
                                      uint32_t wp, uint32_t *out) {
    if (!a->left && !a->right && !a->up && !a->down) {
        *out = wp;
        return true;
    }
    (void)sessions_tab_push_zoom(core, w, false, true);
    bool found;
    if (a->left) {
        found = sessions_tab_pane_find_left(core, &wp, out);
    } else if (a->right) {
        found = sessions_tab_pane_find_right(core, &wp, out);
    } else if (a->up) {
        found = sessions_tab_pane_find_up(core, &wp, out);
    } else {
        found = sessions_tab_pane_find_down(core, &wp, out);
    }
    (void)sessions_tab_pop_zoom(core, w);
    return found;
}

// The pane becomes the active one: the client's own when it keeps one (ACTIVEPANE), else the tab's;
// *changed when the tab's active pane changed. False when it already was.
static bool pane_cmd_select_plain(struct sessions_core *core, const uint32_t *client, uint32_t w, uint32_t wp,
                                  bool keep_zoom, bool *changed) {
    *changed = false;
    const struct sessions_client *cl = client != nullptr ? sessions_core_client(core, *client) : nullptr;
    bool has_c = cl != nullptr && cl->has_session && (cl->flags & SESSIONS_CLIENT_ACTIVEPANE) != 0;
    uint32_t activewp;
    bool has_active;
    if (has_c) {
        has_active = sessions_client_get_pane(core, *client, &activewp);
    } else {
        const struct sessions_tab *tab = sessions_core_tab(core, w);
        has_active = tab != nullptr && sessions_tab_active_pane(tab, &activewp);
    }
    if (has_active && activewp == wp) {
        return false;
    }
    if (sessions_tab_push_zoom(core, w, false, keep_zoom)) {
        sessions_server_redraw_window(core, w);
    }
    sessions_tab_redraw_active_switch(core, w, wp);
    if (has_c) {
        sessions_client_set_pane(core, *client, wp);
    } else {
        *changed = sessions_tab_set_active_pane(core, w, wp, true);
    }
    pane_cmd_select_redraw(core, w);
    if (sessions_tab_pop_zoom(core, w)) {
        sessions_server_redraw_window(core, w);
    }
    return true;
}

static enum sessions_cmd_result pane_cmd_select_with(struct sessions_core *core, struct sessions_sink *sink,
                                                     const struct pane_cmd_select_args *a,
                                                     const struct sessions_at *at) {
    // A tab target found its active pane, which stands in for the target pane.
    uint32_t s = at->s;
    uint32_t idx = at->idx;
    uint32_t w = at->t;
    uint32_t wp = at->p;

    if (a->last) {
        return pane_cmd_select_last(core, sink, a, at);
    }

    if (a->mark || a->clear_mark) {
        if (a->mark && !sessions_pane_visible(core, wp)) {
            return SESSIONS_CMD_NORMAL;
        }
        pane_cmd_select_mark(core, a, at);
        return SESSIONS_CMD_NORMAL;
    }

    struct sessions_place place = pane_cmd_place(SESSIONS_PLACE_PANE, wp);
    if (a->has_style) {
        if (!sessions_style_parses(a->style)) {
            sessions_sink_failf(sink, "bad style: %.*s", (int)a->style.len, a->style.ptr);
            return SESSIONS_CMD_ERROR;
        }
        sessions_options_set_string(core, place, STR("tab-style"), false, a->style);
        sessions_options_set_string(core, place, STR("tab-active-style"), false, a->style);
        sessions_commands_pane_flags(
            core, wp, SESSIONS_PANE_REDRAW | SESSIONS_PANE_STYLECHANGED | SESSIONS_PANE_THEMECHANGED, 0);
    }
    if (a->show_style) {
        sessions_sink_print(sink, sessions_options_get_string(core, place, STR("tab-style")));
        return SESSIONS_CMD_NORMAL;
    }

    if (!pane_cmd_select_direction(core, a, w, wp, &wp)) {
        return SESSIONS_CMD_NORMAL;
    }

    if (a->enable_input || a->disable_input) {
        pane_cmd_input_on_off(core, wp, a->disable_input && !a->enable_input);
        return SESSIONS_CMD_NORMAL;
    }

    if (a->has_title) {
        struct sessions_pane *pane = sessions_core_pane(core, wp);
        if (pane != nullptr && vt_screen_set_title(&pane->base, a->title)) {
            sessions_notify_pane(core, "pane-title-changed", wp);
            sessions_commands_pane_changed(core, wp);
        }
        return SESSIONS_CMD_NORMAL;
    }

    bool changed = false;
    if (!pane_cmd_select_plain(core, sink->has_client ? &sink->client : nullptr, w, wp, a->keep_zoom, &changed)) {
        return SESSIONS_CMD_NORMAL;
    }
    if (changed && !sessions_find_from_winlink_pane(core, s, idx, wp, &sink->current)) {
        sink->current = (struct sessions_found){0};
    }
    struct sessions_found current = sink->current;
    sessions_commands_insert_hook(core, sink, &s, &current, "after-pane-select");
    return SESSIONS_CMD_NORMAL;
}

void sessions_pane_mark(struct sessions_core *core, uint32_t pane) {
    struct sessions_found f;
    sessions_find_from_pane(core, pane, &f);
    if (!f.has_session || !f.has_tab_index || !f.has_tab) {
        return;
    }
    struct sessions_at at = {.s = f.session, .idx = f.tab_index, .t = f.tab, .p = pane};
    struct pane_cmd_select_args a = {.mark = true};
    pane_cmd_select_mark(core, &a, &at);
}

void sessions_pane_select(struct sessions_core *core, const uint32_t *client, uint32_t pane) {
    const struct sessions_pane *p = sessions_core_pane(core, pane);
    if (p == nullptr) {
        return;
    }
    bool changed;
    (void)pane_cmd_select_plain(core, client, p->tab, pane, false, &changed);
}

static enum sessions_cmd_result pane_cmd_select(struct sessions_core *core, struct sessions_sink *sink,
                                                const struct lang_request *request) {
    // last-pane's target is a tab; select-pane's a pane.
    struct pane_cmd_select_args a = {0};
    const struct lang_target *spec;
    enum sessions_target_kind kind = SESSIONS_TARGET_PANE;
    const struct lang_pane_select *sel = lang_request_get_pane_select(request);
    const struct lang_set_pane_title *title = lang_request_get_set_pane_title(request);
    const struct lang_pane_last *last = lang_request_get_pane_last(request);
    if (sel != nullptr) {
        a = (struct pane_cmd_select_args){.last = sel->last,
                                          .down = sel->down,
                                          .up = sel->up,
                                          .left = sel->left,
                                          .right = sel->right,
                                          .disable_input = sel->disable_input,
                                          .enable_input = sel->enable_input,
                                          .mark = sel->mark,
                                          .clear_mark = sel->clear_mark,
                                          .keep_zoom = sel->keep_zoom,
                                          .show_style = sel->show_style,
                                          .has_style = sel->has_style,
                                          .style = sel->style};
        spec = sel->target;
    } else if (title != nullptr) {
        a.has_title = true;
        a.title = title->title;
        spec = title->target;
    } else if (last != nullptr) {
        a.last = true;
        a.disable_input = last->disable_input;
        a.enable_input = last->enable_input;
        a.keep_zoom = last->keep_zoom;
        spec = last->target;
        kind = SESSIONS_TARGET_TAB;
    } else {
        sessions_sink_fail(sink, STR("not a PaneSelect request"));
        return SESSIONS_CMD_ERROR;
    }
    struct sessions_at at;
    if (!sessions_commands_target(core, sink, spec, kind, &at)) {
        return SESSIONS_CMD_ERROR;
    }
    return pane_cmd_select_with(core, sink, &a, &at);
}

// --- pane swap -------------------------------------------------------------------------------------------

// A pane's place in its tab: its cell, offsets and size.
struct pane_cmd_spot {
    sessions_cell_id lc;
    uint32_t xoff;
    uint32_t yoff;
    uint32_t sx;
    uint32_t sy;
};

static struct pane_cmd_spot pane_cmd_spot_of(const struct sessions_pane *wp) {
    return (struct pane_cmd_spot){
        .lc = wp->layout_cell, .xoff = wp->xoff, .yoff = wp->yoff, .sx = wp->sx, .sy = wp->sy};
}

// The pane takes a spot in tab w: the cell (its pane now this one), the tab (and so its options'
// parent), offsets, then the size.
static void pane_cmd_take_spot(struct sessions_core *core, uint32_t w, uint32_t p, const struct pane_cmd_spot *spot) {
    if (spot->lc != SESSIONS_NO_CELL) {
        struct sessions_layout_cell *cell = sessions_layout_get(&sessions_core_tab(core, w)->layout, spot->lc);
        cell->has_pane = true;
        cell->pane = p;
    }
    struct sessions_pane *wp = sessions_core_pane(core, p);
    wp->layout_cell = spot->lc;
    wp->tab = w;
    wp->flags |= SESSIONS_PANE_STYLECHANGED | SESSIONS_PANE_THEMECHANGED;
    wp->xoff = spot->xoff;
    wp->yoff = spot->yoff;
    sessions_pane_resize(core, p, spot->sx, spot->sy);
}

// The lists: dst_wp takes src_wp's place, src_wp goes where dst_wp was (after the pane before it,
// which is dst_wp itself when src_wp was that pane).
static void pane_cmd_swap_lists(struct sessions_core *core, uint32_t src_w, uint32_t src_wp, uint32_t dst_w,
                                uint32_t dst_wp) {
    struct sessions_id_list *dst_panes = &sessions_core_tab(core, dst_w)->panes;
    size_t at;
    if (!sessions_id_list_position(dst_panes, dst_wp, &at)) {
        fault("pane_cmd_swap_lists: target not in its tab");
    }
    bool has_tmp = at > 0;
    uint32_t tmp = has_tmp ? dst_panes->items[at - 1] : 0;
    sessions_id_list_remove_at(dst_panes, at);
    struct sessions_id_list *src_panes = &sessions_core_tab(core, src_w)->panes;
    size_t s_at;
    if (!sessions_id_list_position(src_panes, src_wp, &s_at)) {
        fault("pane_cmd_swap_lists: source not in its tab");
    }
    src_panes->items[s_at] = dst_wp;
    if (has_tmp && tmp == src_wp) {
        tmp = dst_wp;
    }
    dst_panes = &sessions_core_tab(core, dst_w)->panes;
    size_t after;
    if (!has_tmp || !sessions_id_list_position(dst_panes, tmp, &after)) {
        sessions_id_list_insert(core->a, dst_panes, 0, src_wp);
    } else {
        sessions_id_list_insert(core->a, dst_panes, after + 1, src_wp);
    }
}

// The two panes trade places: their places in their tabs' lists, their layout cells, their tabs (and
// so their options' parents), their offsets and sizes.
static void pane_cmd_swap_panes(struct sessions_core *core, uint32_t src_w, uint32_t src_wp, uint32_t dst_w,
                                uint32_t dst_wp, bool detached) {
    sessions_server_client_remove_pane(core, src_wp);
    sessions_server_client_remove_pane(core, dst_wp);
    pane_cmd_swap_lists(core, src_w, src_wp, dst_w, dst_wp);

    struct pane_cmd_spot src_spot = pane_cmd_spot_of(sessions_core_pane(core, src_wp));
    struct pane_cmd_spot dst_spot = pane_cmd_spot_of(sessions_core_pane(core, dst_wp));
    pane_cmd_take_spot(core, dst_w, src_wp, &dst_spot);
    pane_cmd_take_spot(core, src_w, dst_wp, &src_spot);

    if (!detached) {
        (void)sessions_tab_set_active_pane(core, src_w, dst_wp, true);
        if (src_w != dst_w) {
            (void)sessions_tab_set_active_pane(core, dst_w, src_wp, true);
        }
    } else {
        const struct sessions_tab *sw = sessions_core_tab(core, src_w);
        if (sw->has_active && sw->active == src_wp) {
            (void)sessions_tab_set_active_pane(core, src_w, dst_wp, true);
        }
        const struct sessions_tab *dw = sessions_core_tab(core, dst_w);
        if (dw->has_active && dw->active == dst_wp) {
            (void)sessions_tab_set_active_pane(core, dst_w, src_wp, true);
        }
    }
    if (src_w != dst_w) {
        sessions_tab_pane_stack_remove(core, src_w, src_wp);
        sessions_tab_pane_stack_remove(core, dst_w, dst_wp);
        sessions_pane_palette_init(core, src_wp);
        sessions_pane_palette_init(core, dst_wp);
        sessions_layout_fix_panes(core, src_w, nullptr);
        sessions_server_redraw_window(core, src_w);
    }
    sessions_layout_fix_panes(core, dst_w, nullptr);
    sessions_server_redraw_window(core, dst_w);
    sessions_notify_tab(core, "window-layout-changed", src_w);
    if (src_w != dst_w) {
        sessions_notify_tab(core, "window-layout-changed", dst_w);
    }
}

// pane swap's work, once its panes are found: up or down take the pane before or after dst's in its tab as the source.
static void pane_cmd_swap_do(struct sessions_core *core, uint32_t dst_w, uint32_t dst_wp, uint32_t src_w,
                             uint32_t src_wp, bool up, bool down, bool keep_zoom, bool detached) {
    if (sessions_tab_push_zoom(core, dst_w, false, keep_zoom)) {
        sessions_server_redraw_window(core, dst_w);
    }
    if (down || up) {
        const struct sessions_id_list *panes = &sessions_core_tab(core, dst_w)->panes;
        size_t at = 0;
        (void)sessions_id_list_position(panes, dst_wp, &at);
        src_w = dst_w;
        if (panes->len == 0) {
            src_wp = dst_wp;
        } else if (down) {
            src_wp = at + 1 < panes->len ? panes->items[at + 1] : panes->items[0];
        } else {
            src_wp = at > 0 ? panes->items[at - 1] : panes->items[panes->len - 1];
        }
    }
    if (src_w != dst_w && sessions_tab_push_zoom(core, src_w, false, keep_zoom)) {
        sessions_server_redraw_window(core, src_w);
    }
    if (src_wp != dst_wp) {
        pane_cmd_swap_panes(core, src_w, src_wp, dst_w, dst_wp, detached);
    }
    if (sessions_tab_pop_zoom(core, src_w)) {
        sessions_server_redraw_window(core, src_w);
    }
    if (src_w != dst_w && sessions_tab_pop_zoom(core, dst_w)) {
        sessions_server_redraw_window(core, dst_w);
    }
}

static enum sessions_cmd_result pane_cmd_swap(struct sessions_core *core, struct sessions_sink *sink,
                                              const struct lang_request *request) {
    const struct lang_pane_swap *r = lang_request_get_pane_swap(request);
    if (r == nullptr) {
        sessions_sink_fail(sink, STR("not a PaneSwap request"));
        return SESSIONS_CMD_ERROR;
    }
    struct sessions_at dst;
    struct sessions_at src;
    if (!sessions_commands_target(core, sink, r->target, SESSIONS_TARGET_PANE, &dst) ||
        !sessions_commands_source(core, sink, r->source, SESSIONS_TARGET_PANE, true, &src)) {
        return SESSIONS_CMD_ERROR;
    }
    pane_cmd_swap_do(core, dst.t, dst.p, src.t, src.p, r->up, r->down, r->keep_zoom, r->detached);
    return SESSIONS_CMD_NORMAL;
}

void sessions_pane_swap_near(struct sessions_core *core, uint32_t pane, enum sessions_pane_swap_with with) {
    const struct sessions_pane *p = sessions_core_pane(core, pane);
    if (p == nullptr) {
        return;
    }
    uint32_t t = p->tab;
    switch (with) {
    case SESSIONS_PANE_SWAP_UP:
    case SESSIONS_PANE_SWAP_DOWN:
        pane_cmd_swap_do(core, t, pane, t, pane, with == SESSIONS_PANE_SWAP_UP, with == SESSIONS_PANE_SWAP_DOWN, false,
                         false);
        return;
    case SESSIONS_PANE_SWAP_MARKED: {
        uint32_t marked;
        const struct sessions_pane *mp =
            sessions_server_marked_pane(core, &marked) ? sessions_core_pane(core, marked) : nullptr;
        if (mp != nullptr) {
            pane_cmd_swap_do(core, t, pane, mp->tab, marked, false, false, false, false);
        }
        return;
    }
    case SESSIONS_PANE_SWAP_ACTIVE: {
        const struct sessions_tab *tab = sessions_core_tab(core, t);
        if (tab != nullptr && tab->has_active) {
            pane_cmd_swap_do(core, t, pane, t, tab->active, false, false, false, false);
        }
        return;
    }
    }
}

// --- pane join, move -------------------------------------------------------------------------------------

// join-pane's and move-pane's arguments (one message each, the same fields).
struct pane_cmd_join_args {
    bool before;
    bool detached;
    bool full;
    bool horizontal;
    bool has_percent;
    uint32_t percent;
    bool has_size;
    str size;
    const struct lang_target *source;
    const struct lang_target *target;
};

// The source pane leaves its tab for the new cell lc in dst_w, beside dst_wp.
static void pane_cmd_join_move(struct sessions_core *core, uint32_t src_w, uint32_t src_wp, uint32_t dst_w,
                               uint32_t dst_wp, sessions_cell_id lc, bool before) {
    sessions_layout_close_pane(core, src_wp);
    sessions_server_client_remove_pane(core, src_wp);
    sessions_tab_lost_pane(core, src_w, src_wp);
    sessions_id_list_remove(&sessions_core_tab(core, src_w)->panes, src_wp);
    struct sessions_pane *wp = sessions_core_pane(core, src_wp);
    wp->tab = dst_w;
    wp->flags |= SESSIONS_PANE_STYLECHANGED | SESSIONS_PANE_THEMECHANGED;
    struct sessions_id_list *panes = &sessions_core_tab(core, dst_w)->panes;
    size_t at;
    if (!sessions_id_list_position(panes, dst_wp, &at)) {
        fault("pane_cmd_join_move: target not in its tab");
    }
    sessions_id_list_insert(core->a, panes, before ? at : at + 1, src_wp);
    sessions_layout_assign_pane(core, dst_w, lc, src_wp, false);
    sessions_pane_palette_init(core, src_wp);
}

static enum sessions_cmd_result pane_cmd_join_with(struct sessions_core *core, struct sessions_sink *sink,
                                                   const struct pane_cmd_join_args *a) {
    struct sessions_at dst;
    if (!sessions_commands_target(core, sink, a->target, SESSIONS_TARGET_PANE, &dst)) {
        return SESSIONS_CMD_ERROR;
    }
    uint32_t dst_s = dst.s;
    uint32_t dst_idx = dst.idx;
    uint32_t dst_w = dst.t;
    uint32_t dst_wp = dst.p;
    sessions_server_unzoom_window(core, dst_w);

    struct sessions_at src;
    if (!sessions_commands_source(core, sink, a->source, SESSIONS_TARGET_PANE, true, &src)) {
        return SESSIONS_CMD_ERROR;
    }
    uint32_t src_w = src.t;
    uint32_t src_wp = src.p;
    sessions_server_unzoom_window(core, src_w);

    if (src_wp == dst_wp) {
        sessions_sink_fail(sink, STR("source and target panes must be different"));
        return SESSIONS_CMD_ERROR;
    }

    enum sessions_layout_type kind = a->horizontal ? SESSIONS_LAYOUT_LEFTRIGHT : SESSIONS_LAYOUT_TOPBOTTOM;
    int64_t curval = 0;
    if (a->has_size || a->has_percent) {
        curval = pane_cmd_curval(core, dst_w, dst_wp, a->full, kind);
    }
    int32_t size = -1;
    if (a->has_size) {
        if (!sessions_commands_size(sink, "size", a->size, curval, &size)) {
            return SESSIONS_CMD_ERROR;
        }
    } else if (a->has_percent) {
        // The C read -p through 'l' here (args_strtonum_and_expand(args, 'l', ...)), which with no
        // -l is "missing"; the typed -p is the percentage it meant.
        if (a->percent > 100) {
            sessions_sink_fail(sink, STR("size too large"));
            return SESSIONS_CMD_ERROR;
        }
        size = (int32_t)(curval * a->percent / 100);
    }

    uint32_t flags = 0;
    if (a->before) {
        flags |= SESSIONS_SPAWN_BEFORE;
    }
    if (a->full) {
        flags |= SESSIONS_SPAWN_FULLSIZE;
    }
    sessions_cell_id lc = sessions_layout_split_pane(core, dst_wp, kind, size >= 0, size, flags);
    if (lc == SESSIONS_NO_CELL) {
        sessions_sink_fail(sink, STR("create pane failed: pane too small"));
        return SESSIONS_CMD_ERROR;
    }
    pane_cmd_join_move(core, src_w, src_wp, dst_w, dst_wp, lc, a->before);

    sessions_resize_recalculate_sizes(core);
    sessions_server_redraw_window(core, src_w);
    sessions_server_redraw_window(core, dst_w);

    if (!a->detached) {
        (void)sessions_tab_set_active_pane(core, dst_w, src_wp, true);
        (void)sessions_session_select(core, dst_s, dst_idx);
        sessions_find_from_session(core, dst_s, &sink->current);
        sessions_server_redraw_session(core, dst_s);
    } else {
        sessions_server_status_session(core, dst_s);
    }

    const struct sessions_tab *sw = sessions_core_tab(core, src_w);
    if (sw != nullptr && sw->panes.len == 0) {
        sessions_server_kill_window(core, src_w, true);
    } else {
        sessions_notify_tab(core, "window-layout-changed", src_w);
    }
    sessions_notify_tab(core, "window-layout-changed", dst_w);
    return SESSIONS_CMD_NORMAL;
}

static enum sessions_cmd_result pane_cmd_join(struct sessions_core *core, struct sessions_sink *sink,
                                              const struct lang_request *request) {
    struct pane_cmd_join_args a;
    const struct lang_pane_join *join = lang_request_get_pane_join(request);
    const struct lang_pane_move *move = lang_request_get_pane_move(request);
    if (join != nullptr) {
        a = (struct pane_cmd_join_args){.before = join->before,
                                        .detached = join->detached,
                                        .full = join->full,
                                        .horizontal = join->horizontal,
                                        .has_percent = join->has_percent_legacy,
                                        .percent = join->percent_legacy,
                                        .has_size = join->has_size,
                                        .size = join->size,
                                        .source = join->source,
                                        .target = join->target};
    } else if (move != nullptr) {
        a = (struct pane_cmd_join_args){.before = move->before,
                                        .detached = move->detached,
                                        .full = move->full,
                                        .horizontal = move->horizontal,
                                        .has_percent = move->has_percent_legacy,
                                        .percent = move->percent_legacy,
                                        .has_size = move->has_size,
                                        .size = move->size,
                                        .source = move->source,
                                        .target = move->target};
    } else {
        sessions_sink_fail(sink, STR("not a PaneJoin request"));
        return SESSIONS_CMD_ERROR;
    }
    return pane_cmd_join_with(core, sink, &a);
}

// --- pane break --------------------------------------------------------------------------------------------

static void pane_cmd_name_tab(struct sessions_core *core, uint32_t w, const struct lang_pane_break *r) {
    if (r->has_tab_name) {
        sessions_tab_set_name(core, w, r->tab_name);
        sessions_options_set_number(core, pane_cmd_place(SESSIONS_PLACE_TAB, w), STR("automatic-rename"), 0);
        return;
    }
    struct buf name;
    buf_init(&name, core->a);
    sessions_names_default(core, w, &name);
    sessions_tab_set_name(core, w, buf_str(&name));
    buf_drop(&name);
}

// The pane leaves its tab for a new one of its own, linked into dst_s at idx (-1 for the next
// free); its winlink's index, false (why said: why) if it can't be.
static bool pane_cmd_break_out(struct sessions_core *core, struct sessions_sink *sink, const struct lang_pane_break *r,
                               uint32_t *w, uint32_t wp, uint32_t dst_s, int32_t idx, uint32_t *wl) {
    const struct sessions_session *ds = sessions_core_session(core, dst_s);
    if (idx != -1 && ds != nullptr && sessions_session_winlink(ds, (uint32_t)idx) != nullptr) {
        sessions_sink_failf(sink, "index in use: %d", idx);
        return false;
    }
    sessions_id_list_remove(&sessions_core_tab(core, *w)->panes, wp);
    sessions_server_client_remove_pane(core, wp);
    sessions_tab_lost_pane(core, *w, wp);
    sessions_layout_close_pane(core, wp);

    const struct sessions_tab *old = sessions_core_tab(core, *w);
    *w = sessions_tab_create(core, old->sx, old->sy, old->xpixel, old->ypixel);
    struct sessions_pane *pane = sessions_core_pane(core, wp);
    pane->tab = *w;
    pane->flags |= SESSIONS_PANE_STYLECHANGED | SESSIONS_PANE_THEMECHANGED;
    struct sessions_tab *tab = sessions_core_tab(core, *w);
    sessions_id_list_insert(core->a, &tab->panes, 0, wp);
    tab->active = wp;
    tab->has_active = true;
    tab->has_latest = sink->has_target_client;
    tab->latest = sink->target_client;

    pane_cmd_name_tab(core, *w, r);
    sessions_layout_init_pane(core, *w, wp);
    sessions_commands_pane_flags(core, wp, SESSIONS_PANE_CHANGED, 0);
    sessions_pane_palette_init(core, wp);

    if (idx == -1) {
        int64_t base = sessions_options_get_number(core, pane_cmd_place(SESSIONS_PLACE_SESSION, dst_s),
                                                   STR("base-index"));
        idx = (int32_t)(-1 - base);
    }
    struct error err;
    // Can't fail: the index was checked free above.
    if (sessions_session_attach(core, dst_s, *w, idx, wl, &err) != status_ok) {
        sessions_sink_fail(sink, error_text(&err));
        return false;
    }
    return true;
}

static enum sessions_cmd_result pane_cmd_break(struct sessions_core *core, struct sessions_sink *sink,
                                               const struct lang_request *request) {
    const struct lang_pane_break *r = lang_request_get_pane_break(request);
    if (r == nullptr) {
        sessions_sink_fail(sink, STR("not a PaneBreak request"));
        return SESSIONS_CMD_ERROR;
    }
    struct sessions_at src;
    if (!sessions_commands_source(core, sink, r->source, SESSIONS_TARGET_PANE, false, &src)) {
        return SESSIONS_CMD_ERROR;
    }
    uint32_t src_s = src.s;
    uint32_t wp = src.p;
    uint32_t wl = src.idx;
    uint32_t w = src.t;
    struct sessions_found dst;
    if (!sessions_commands_target_found(core, sink, r->target, SESSIONS_TARGET_TAB_INDEX, &dst) ||
        !dst.has_session) {
        return SESSIONS_CMD_ERROR;
    }
    uint32_t dst_s = dst.session;
    // The target's winlink, if its index has one, and the index (-1 for none given).
    int32_t idx = dst.has_idx ? (int32_t)dst.idx : -1;

    if (r->after || r->before) {
        uint32_t from;
        const struct sessions_session *ds = sessions_core_session(core, dst_s);
        if (dst.has_tab && dst.has_tab_index) {
            from = dst.tab_index;
        } else if (ds != nullptr && ds->has_current) {
            from = ds->current;
        } else {
            return SESSIONS_CMD_ERROR;
        }
        uint32_t shuffled;
        if (!sessions_winlink_shuffle_up(core, dst_s, &from, r->before, &shuffled)) {
            return SESSIONS_CMD_ERROR;
        }
        idx = (int32_t)shuffled;
    }
    sessions_server_unzoom_window(core, w);

    struct error err;
    if (sessions_core_tab(core, w)->panes.len == 1) {
        if (sessions_server_link_window(core, src_s, wl, dst_s, idx, false, !r->detached, &err) != status_ok) {
            sessions_sink_fail(sink, error_text(&err));
            return SESSIONS_CMD_ERROR;
        }
        if (r->has_tab_name) {
            pane_cmd_name_tab(core, w, r);
        }
        sessions_server_unlink_window(core, src_s, wl);
        const struct sessions_session *ds = sessions_core_session(core, dst_s);
        if (ds == nullptr || !sessions_winlink_find_by_tab(ds, w, &wl)) {
            return SESSIONS_CMD_ERROR;
        }
    } else {
        if (!pane_cmd_break_out(core, sink, r, &w, wp, dst_s, idx, &wl)) {
            return SESSIONS_CMD_ERROR;
        }
        if (!r->detached) {
            (void)sessions_session_select(core, dst_s, wl);
            sessions_find_from_session(core, dst_s, &sink->current);
        }
        sessions_server_redraw_session(core, src_s);
        if (src_s != dst_s) {
            sessions_server_redraw_session(core, dst_s);
        }
        sessions_server_status_session_group(core, src_s);
        if (src_s != dst_s) {
            sessions_server_status_session_group(core, dst_s);
        }
    }

    if (r->print) {
        str template = r->has_print_format ? r->print_format : STR(PANE_CMD_BREAK_TEMPLATE);
        sessions_commands_print_format(core, sink, template, sink->has_target_client ? &sink->target_client : nullptr,
                                       dst_s, w, &wp);
    }
    return SESSIONS_CMD_NORMAL;
}

// --- pane resize -------------------------------------------------------------------------------------------

// A mouse row without the status line's rows (resize_pane_mouse_update's): below a status line on
// top, less its rows; at or past one at the bottom, the row above it.
static uint32_t pane_cmd_without_status(uint32_t v, const struct sessions_mouse *m) {
    if (m->has_status_at && m->status_at == 0 && v >= m->status_lines) {
        return v - m->status_lines;
    }
    if (m->has_status_at && m->status_at > 0 && v >= m->status_at) {
        return m->status_at - 1;
    }
    return v;
}

// cmd_resize_pane_mouse_update: a drag on a border moves it, and the borders that meet there, by as
// far as the mouse went.
static void pane_cmd_resize_mouse_update(struct sessions_core *core, uint32_t c, const struct sessions_mouse *m) {
    static const int32_t offsets[5][2] = {{0, 0}, {0, 1}, {1, 0}, {0, -1}, {-1, 0}};
    uint32_t s;
    uint32_t idx;
    const struct sessions_session *ss = nullptr;
    const struct sessions_winlink *wl = nullptr;
    if (sessions_mouse_tab(core, m, &s, &idx)) {
        ss = sessions_core_session(core, s);
        wl = ss == nullptr ? nullptr : sessions_session_winlink(ss, idx);
    }
    if (wl == nullptr) {
        struct sessions_client *cl = sessions_core_client(core, c);
        if (cl != nullptr) {
            cl->mouse.drag_update = nullptr;
        }
        return;
    }
    uint32_t w = wl->tab;
    uint32_t y = pane_cmd_without_status(m->y + m->oy, m);
    uint32_t x = m->x + m->ox;
    uint32_t ly = pane_cmd_without_status(m->ly + m->oy, m);
    uint32_t lx = m->lx + m->ox;

    sessions_cell_id cells[5];
    size_t ncells = 0;
    for (size_t i = 0; i < 5; i++) {
        uint32_t cx = (uint32_t)((int64_t)lx + offsets[i][0]);
        uint32_t cy = (uint32_t)((int64_t)ly + offsets[i][1]);
        const struct sessions_tab *tab = sessions_core_tab(core, w);
        sessions_cell_id lc = sessions_layout_search_by_border(core, w, tab->layout.root, cx, cy);
        if (lc == SESSIONS_NO_CELL) {
            continue;
        }
        bool seen = false;
        for (size_t k = 0; k < ncells; k++) {
            seen = seen || cells[k] == lc;
        }
        if (!seen) {
            cells[ncells++] = lc;
        }
    }
    uint32_t resizes = 0;
    for (size_t i = 0; i < ncells; i++) {
        const struct sessions_layout *layout = &sessions_core_tab(core, w)->layout;
        sessions_cell_id parent = sessions_layout_get(layout, cells[i])->parent;
        if (parent == SESSIONS_NO_CELL) {
            continue;
        }
        enum sessions_layout_type kind = sessions_layout_get(layout, parent)->kind;
        if (y != ly && kind == SESSIONS_LAYOUT_TOPBOTTOM) {
            sessions_layout_resize_layout(core, w, cells[i], kind, (int32_t)y - (int32_t)ly, false);
            resizes++;
        } else if (x != lx && kind == SESSIONS_LAYOUT_LEFTRIGHT) {
            sessions_layout_resize_layout(core, w, cells[i], kind, (int32_t)x - (int32_t)lx, false);
            resizes++;
        }
    }
    if (resizes != 0) {
        sessions_server_redraw_window(core, w);
    }
}

// -T: the lines below the cursor go, the history moving down into their place.
static void pane_cmd_trim_below(struct sessions_core *core, uint32_t wp) {
    struct sessions_pane *pane = sessions_core_pane(core, wp);
    if (pane == nullptr || pane->nmodes != 0) {
        return;
    }
    struct vt_grid *gd = &pane->base.grid;
    uint32_t adjust = gd->sy - 1 - pane->base.cy;
    if (adjust > gd->hsize) {
        adjust = gd->hsize;
    }
    vt_grid_remove_history(gd, adjust);
    pane->base.cy += adjust;
    pane->flags |= SESSIONS_PANE_REDRAW;
}

void sessions_pane_resize_by_mouse(struct sessions_core *core, uint32_t client, const struct sessions_mouse *m) {
    uint32_t s;
    uint32_t idx;
    if (!sessions_mouse_tab(core, m, &s, &idx)) {
        return;
    }
    struct sessions_client *cl = sessions_core_client(core, client);
    if (cl == nullptr || !cl->has_session || cl->session != s) {
        return;
    }
    cl->mouse.drag_update = pane_cmd_resize_mouse_update;
    pane_cmd_resize_mouse_update(core, client, m);
}

static void pane_cmd_resize_mouse(struct sessions_core *core, struct sessions_sink *sink) {
    if (!sink->has_event || !sink->event.has_mouse || !sink->has_client) {
        return;
    }
    sessions_pane_resize_by_mouse(core, sink->client, &sink->event.mouse);
}

// -x and -y: the pane resized to a width or height, a pane status line counted in the height.
static bool pane_cmd_resize_to(struct sessions_core *core, struct sessions_sink *sink,
                               const struct lang_pane_resize *r, uint32_t w, uint32_t wp) {
    const struct sessions_tab *tab = sessions_core_tab(core, w);
    uint32_t wsx = tab->sx;
    uint32_t wsy = tab->sy;
    int32_t x;
    if (r->has_width) {
        if (!sessions_commands_size(sink, "width", r->width, wsx, &x)) {
            return false;
        }
        sessions_layout_resize_pane_to(core, wp, SESSIONS_LAYOUT_LEFTRIGHT, (uint32_t)x);
    }
    if (r->has_height) {
        int32_t yy;
        if (!sessions_commands_size(sink, "height", r->height, wsy, &yy)) {
            return false;
        }
        uint32_t y = (uint32_t)yy;
        int64_t status =
            sessions_options_get_number(core, pane_cmd_place(SESSIONS_PLACE_TAB, w), STR("pane-border-status"));
        const struct sessions_pane *pane = sessions_core_pane(core, wp);
        bool unlimited = y == INT32_MAX;
        // A border status line beside the pane counts in its height.
        bool top = status == SESSIONS_PANE_STATUS_TOP && pane->yoff == 1;
        bool bottom = status == SESSIONS_PANE_STATUS_BOTTOM && pane->yoff + pane->sy == wsy - 1;
        if (!unlimited && (top || bottom)) {
            y++;
        }
        sessions_layout_resize_pane_to(core, wp, SESSIONS_LAYOUT_TOPBOTTOM, y);
    }
    return true;
}

void sessions_pane_zoom_toggle(struct sessions_core *core, uint32_t pane) {
    const struct sessions_pane *p = sessions_core_pane(core, pane);
    if (p == nullptr) {
        return;
    }
    uint32_t w = p->tab;
    if (sessions_tab_zoomed(sessions_core_tab(core, w))) {
        (void)sessions_tab_unzoom(core, w, true);
    } else {
        (void)sessions_tab_zoom(core, pane);
    }
    sessions_server_redraw_window(core, w);
}

static enum sessions_cmd_result pane_cmd_resize(struct sessions_core *core, struct sessions_sink *sink,
                                                const struct lang_request *request) {
    const struct lang_pane_resize *r = lang_request_get_pane_resize(request);
    if (r == nullptr) {
        sessions_sink_fail(sink, STR("not a PaneResize request"));
        return SESSIONS_CMD_ERROR;
    }
    struct sessions_at at;
    if (!sessions_commands_target(core, sink, r->target, SESSIONS_TARGET_PANE, &at)) {
        return SESSIONS_CMD_ERROR;
    }
    uint32_t wp = at.p;
    uint32_t w = at.t;

    if (r->trim_below) {
        pane_cmd_trim_below(core, wp);
        return SESSIONS_CMD_NORMAL;
    }
    if (r->mouse) {
        pane_cmd_resize_mouse(core, sink);
        return SESSIONS_CMD_NORMAL;
    }
    if (r->zoom) {
        sessions_pane_zoom_toggle(core, wp);
        return SESSIONS_CMD_NORMAL;
    }
    sessions_server_unzoom_window(core, w);

    int64_t adjust = 1;
    struct error err;
    if (r->has_adjustment && vt_strtonum(r->adjustment, 1, INT32_MAX, &adjust, &err) != status_ok) {
        str why = error_text(&err);
        sessions_sink_failf(sink, "adjustment %.*s", (int)why.len, why.ptr);
        return SESSIONS_CMD_ERROR;
    }
    if (!pane_cmd_resize_to(core, sink, r, w, wp)) {
        return SESSIONS_CMD_ERROR;
    }

    int32_t n = (int32_t)adjust;
    if (r->left) {
        sessions_layout_resize_pane(core, wp, SESSIONS_LAYOUT_LEFTRIGHT, -n, true);
    } else if (r->right) {
        sessions_layout_resize_pane(core, wp, SESSIONS_LAYOUT_LEFTRIGHT, n, true);
    } else if (r->up) {
        sessions_layout_resize_pane(core, wp, SESSIONS_LAYOUT_TOPBOTTOM, -n, true);
    } else if (r->down) {
        sessions_layout_resize_pane(core, wp, SESSIONS_LAYOUT_TOPBOTTOM, n, true);
    }
    sessions_server_redraw_window(core, w);
    return SESSIONS_CMD_NORMAL;
}

// --- pane respawn ------------------------------------------------------------------------------------------

// Whether the function's caller is the app pane runs in process: the world's shell giving its pane to
// the world app `exec` names (ORD-827). Stopping that app would close its World before the answer
// reaches it, so it can't tell a replacement from a failure; it is let go instead.
static bool pane_cmd_asked_by_own_app(const struct sessions_core *core, const struct sessions_sink *sink,
                                      uint32_t pane) {
    const struct sessions_pane *p = sessions_core_pane(core, pane);
    uint32_t caller;
    return p != nullptr && p->native_running && p->native_app && sink->has_client &&
           sessions_client_caller_pane(core, sink->client, &caller) && caller == pane;
}

// pane respawn's work: the pane's program replaced by program (nullptr: its own again), what ran there ended first
// with kill; let_go leaves the app that asks to end by itself; line: its words are a line a person gave.
STATUS static enum status pane_cmd_respawn_do(struct sessions_core *core, const uint32_t *client, uint32_t pane,
                                              const struct lang_program *program, const struct lang_app_run *run,
                                              bool kill, bool native, bool let_go, bool line, struct error *err) {
    struct sessions_found at;
    sessions_find_from_pane(core, pane, &at);
    if (!at.has_session || !at.has_tab_index) {
        error_set(err, "no pane to respawn");
        return status_failed;
    }
    struct sessions_spawn_context sc = sessions_spawn_context(at.session);
    sc.client = client;
    sc.target_session = &at.session;
    sc.has_wl = true;
    sc.wl = at.tab_index;
    sc.has_wp0 = true;
    sc.wp0 = pane;
    sc.idx = -1;
    sc.flags = SESSIONS_SPAWN_RESPAWN;
    if (kill) {
        sc.flags |= SESSIONS_SPAWN_KILL;
    }
    if (native) {
        sc.flags |= SESSIONS_SPAWN_NATIVE;
    }
    if (let_go) {
        sc.flags |= SESSIONS_SPAWN_LET_GO;
    }
    if (line) {
        sc.flags |= SESSIONS_SPAWN_LINE;
    }
    // The program's keep is no option here: only its words, folder and environment.
    struct sessions_command_program prog;
    sessions_command_program_from(core->a, program, nullptr, &prog);
    prog.run = run;
    struct error why;
    uint32_t p;
    enum status ok = pane_cmd_spawn_as(core, "pane respawn", &sc, &prog, &p, &why);
    sessions_command_program_drop(core->a, &prog);
    if (ok != status_ok) {
        str w = error_text(&why);
        error_set(err, "respawn pane failed: %.*s", (int)w.len, w.ptr);
        return status_failed;
    }
    sessions_commands_pane_flags(core, pane, SESSIONS_PANE_REDRAW, 0);
    sessions_commands_pane_changed(core, pane);
    return status_ok;
}

static enum sessions_cmd_result pane_cmd_respawn(struct sessions_core *core, struct sessions_sink *sink,
                                                 const struct lang_request *request) {
    const struct lang_pane_respawn *r = lang_request_get_pane_respawn(request);
    if (r == nullptr) {
        sessions_sink_fail(sink, STR("not a PaneRespawn request"));
        return SESSIONS_CMD_ERROR;
    }
    struct sessions_at at;
    if (!sessions_commands_target(core, sink, r->target, SESSIONS_TARGET_PANE, &at)) {
        return SESSIONS_CMD_ERROR;
    }
    struct error err;
    const uint32_t *client = sink->has_client ? &sink->client : nullptr;
    bool own = pane_cmd_asked_by_own_app(core, sink, at.p);
    if (pane_cmd_respawn_do(core, client, at.p, r->program, nullptr, r->kill, r->native, own, true, &err) != status_ok) {
        sessions_sink_fail(sink, error_text(&err));
        return SESSIONS_CMD_ERROR;
    }
    return SESSIONS_CMD_NORMAL;
}

STATUS enum status sessions_pane_respawn(struct sessions_core *core, const uint32_t *client, uint32_t pane,
                                         const struct lang_program *program, bool native, struct error *err) {
    return pane_cmd_respawn_do(core, client, pane, program, nullptr, true, native, false, false, err);
}

STATUS enum status sessions_pane_respawn_run(struct sessions_core *core, uint32_t pane, const struct lang_app_run *run,
                                             struct error *err) {
    return pane_cmd_respawn_do(core, nullptr, pane, nullptr, run, true, true, false, false, err);
}

// --- The entries -------------------------------------------------------------------------------------------

const struct sessions_command_entry sessions_cmd_pane_split = {
    .piece = "sessions",
    .noun = "pane",
    .verb = "split",
    .old_name = "split-window",
    .alias = "splitw",
    .usage = "[-bdefhINPRvZ] [-c start-directory] [-e environment] [-F format] [-l size] [-M pane-file] [-o "
             "option=value] [-t target-pane] [shell-command [argument ...]]",
    .target = SESSIONS_TARGET_PANE,
    .flags = 0,
    .call = pane_cmd_split,
};

const struct sessions_command_entry sessions_cmd_pane_kill = {
    .piece = "sessions",
    .noun = "pane",
    .verb = "kill",
    .old_name = "kill-pane",
    .alias = "killp",
    .usage = "[-a] [-t target-pane]",
    .target = SESSIONS_TARGET_PANE,
    .flags = SESSIONS_COMMAND_AFTER_HOOK,
    .call = pane_cmd_kill,
};

const struct sessions_command_entry sessions_cmd_pane_close = {
    .piece = "sessions",
    .noun = "pane",
    .verb = "close",
    .old_name = "close-pane",
    .alias = "closep",
    .usage = "[-a] [-t target-pane]",
    .target = SESSIONS_TARGET_PANE,
    .flags = SESSIONS_COMMAND_AFTER_HOOK,
    .call = pane_cmd_close_pane,
};

const struct sessions_command_entry sessions_cmd_tab_close = {
    .piece = "sessions",
    .noun = "tab",
    .verb = "close",
    .old_name = "close-window",
    .alias = "closew",
    .usage = "[-a] [-t target-window]",
    .target = SESSIONS_TARGET_TAB,
    .flags = 0,
    .call = pane_cmd_close_tab,
};

const struct sessions_command_entry sessions_cmd_session_close = {
    .piece = "sessions",
    .noun = "session",
    .verb = "close",
    .old_name = "close-session",
    .usage = "[-a] [-t target-session]",
    .target = SESSIONS_TARGET_SESSION,
    .flags = 0,
    .call = pane_cmd_close_session,
};

const struct sessions_command_entry sessions_cmd_pane_select = {
    .piece = "sessions",
    .noun = "pane",
    .verb = "select",
    .old_name = "select-pane",
    .alias = "selectp",
    .usage = "[-DdeLlMmRUZ] [-T title] [-t target-pane]",
    .target = SESSIONS_TARGET_PANE,
    .flags = 0,
    .call = pane_cmd_select,
};

const struct sessions_command_entry sessions_cmd_pane_last = {
    .piece = "sessions",
    .noun = "pane",
    .verb = "last",
    .old_name = "last-pane",
    .alias = "lastp",
    .usage = "[-deZ] [-t target-window]",
    .target = SESSIONS_TARGET_TAB,
    .flags = 0,
    .call = pane_cmd_select,
};

const struct sessions_command_entry sessions_cmd_pane_swap = {
    .piece = "sessions",
    .noun = "pane",
    .verb = "swap",
    .old_name = "swap-pane",
    .alias = "swapp",
    .usage = "[-dDUZ] [-s src-pane] [-t dst-pane]",
    .target = SESSIONS_TARGET_PANE,
    .flags = 0,
    .call = pane_cmd_swap,
};

const struct sessions_command_entry sessions_cmd_pane_join = {
    .piece = "sessions",
    .noun = "pane",
    .verb = "join",
    .old_name = "join-pane",
    .alias = "joinp",
    .usage = "[-bdfhv] [-l size] [-s src-pane] [-t dst-pane]",
    .target = SESSIONS_TARGET_PANE,
    .flags = 0,
    .call = pane_cmd_join,
};

const struct sessions_command_entry sessions_cmd_pane_move = {
    .piece = "sessions",
    .noun = "pane",
    .verb = "move",
    .old_name = "move-pane",
    .alias = "movep",
    .usage = "[-bdfhv] [-l size] [-s src-pane] [-t dst-pane]",
    .target = SESSIONS_TARGET_PANE,
    .flags = 0,
    .call = pane_cmd_join,
};

const struct sessions_command_entry sessions_cmd_pane_break = {
    .piece = "sessions",
    .noun = "pane",
    .verb = "break",
    .old_name = "break-pane",
    .alias = "breakp",
    .usage = "[-abdP] [-F format] [-n window-name] [-s src-pane] [-t dst-window]",
    .target = SESSIONS_TARGET_TAB_INDEX,
    .flags = 0,
    .call = pane_cmd_break,
};

const struct sessions_command_entry sessions_cmd_pane_resize = {
    .piece = "sessions",
    .noun = "pane",
    .verb = "resize",
    .old_name = "resize-pane",
    .alias = "resizep",
    .usage = "[-DLMRTUZ] [-x width] [-y height] [-t target-pane] [adjustment]",
    .target = SESSIONS_TARGET_PANE,
    .flags = SESSIONS_COMMAND_AFTER_HOOK,
    .call = pane_cmd_resize,
};

const struct sessions_command_entry sessions_cmd_pane_respawn = {
    .piece = "sessions",
    .noun = "pane",
    .verb = "respawn",
    .old_name = "respawn-pane",
    .alias = "respawnp",
    .usage = "[-kN] [-c start-directory] [-e environment] [-t target-pane] [shell-command [argument ...]]",
    .target = SESSIONS_TARGET_PANE,
    .flags = 0,
    .call = pane_cmd_respawn,
};

// The pane commands, and close's tab and session forms (cmd-close.c is one function), in the
// Rust's order.
const struct sessions_command_entry *const sessions_cmd_pane_entries[] = {
    &sessions_cmd_pane_split,         &sessions_cmd_pane_kill,      &sessions_cmd_pane_close,
    &sessions_cmd_tab_close,          &sessions_cmd_session_close,  &sessions_cmd_pane_select,
    &sessions_cmd_pane_last,          &sessions_cmd_pane_swap,      &sessions_cmd_pane_join,
    &sessions_cmd_pane_move,          &sessions_cmd_pane_break,     &sessions_cmd_pane_resize,
    &sessions_cmd_pane_respawn,       &sessions_cmd_pane_capture,   &sessions_cmd_pane_clear_history,
    &sessions_cmd_pane_send_keys,     &sessions_cmd_pane_send_prefix,
    &sessions_cmd_pane_copy_mode,     &sessions_cmd_pane_clock,     &sessions_cmd_pane_display,
    &sessions_cmd_pane_adopt,         &sessions_cmd_pane_export,
};
const size_t sessions_cmd_pane_entries_count = sizeof sessions_cmd_pane_entries / sizeof sessions_cmd_pane_entries[0];
