// What the other pieces ask about panes by number: processes to panes and their owners, a pane's
// text and shell words, its exit, its successor and respawn.
//
// From tmux's window.c and spawn.c:
// Copyright (c) 2007 Nicholas Marriott <nicholas.marriott@gmail.com>
// Copyright (c) 2019 Nicholas Marriott <nicholas.marriott@gmail.com>
// ISC licence: see COPYING.
#include "sessions/query.h"

#include "sessions/command.h"
#include "sessions/core.h"
#include "sessions/environment.h"
#include "sessions/job.h"
#include "sessions/objects.h"
#include "sessions/server.h"
#include "sessions/spawn.h"
#include "sessions/world_shell.h"

#include "platform.h"

bool sessions_query_pane_input_state(const struct sessions_core *core, uint32_t pane, size_t *queued,
                                     uint64_t *blocked_ms) {
    const struct sessions_pane *wp = sessions_core_pane(core, pane);
    if (wp == nullptr || wp->pty == nullptr) {
        return false;
    }
    platform_pty_backlog(wp->pty, queued, blocked_ms);
    return true;
}

bool sessions_query_pane_of_process(const struct sessions_core *core, uint32_t pid, const uint32_t *parents,
                                    size_t nparents, const str *tty, uint32_t *pane) {
    for (size_t i = 0; i < vt_map_count(&core->tabs); i++) {
        const struct sessions_core_tab_entry *e = vt_map_at(&core->tabs, i);
        const struct sessions_tab *w = e->tab;
        for (size_t k = 0; k < w->panes.len; k++) {
            uint32_t p = w->panes.items[k];
            const struct sessions_pane *wp = sessions_core_pane(core, p);
            if (wp == nullptr || !sessions_pane_has_terminal(wp) || (wp->flags & SESSIONS_PANE_EXITED) != 0) {
                continue;
            }
            if (wp->has_pid && wp->pid > 0) {
                bool found = wp->pid == pid;
                for (size_t n = 0; !found && n < nparents; n++) {
                    found = parents[n] == wp->pid;
                }
                if (found) {
                    *pane = p;
                    return true;
                }
            }
            if (tty != nullptr && tty->len != 0 && wp->tty.len != 0 && str_eq(*tty, buf_str(&wp->tty))) {
                *pane = p;
                return true;
            }
        }
    }
    return false;
}

void sessions_query_process_owner_register(struct sessions_core *core, sessions_process_owner *f) {
    struct sessions_objects_state *st = core->objects;
    if (st->nprocess_owners == st->process_owners_cap) {
        size_t cap = st->process_owners_cap == 0 ? 4 : st->process_owners_cap * 2;
        st->process_owners = st->process_owners_cap == 0
                                 ? ALLOC(st->a, sessions_process_owner *, cap)
                                 : ALLOC_RESIZE(st->a, st->process_owners, st->process_owners_cap, cap);
        st->process_owners_cap = cap;
    }
    st->process_owners[st->nprocess_owners] = f;
    st->nprocess_owners++;
}

bool sessions_query_process_owner(const struct sessions_core *core, const uint32_t *pids, size_t count,
                                  uint32_t *over) {
    if (sessions_job_has_pid(core, pids, count, over)) {
        return true;
    }
    const struct sessions_objects_state *st = core->objects;
    for (size_t i = 0; i < st->nprocess_owners; i++) {
        if (st->process_owners[i](core, pids, count, over)) {
            return true;
        }
    }
    return false;
}

bool sessions_query_pane_exit(const struct sessions_core *core, uint32_t pane, int32_t *code, bool *has_signal,
                              struct buf *signal) {
    const struct sessions_pane *wp = sessions_core_pane(core, pane);
    if (wp == nullptr || (wp->flags & SESSIONS_PANE_STATUSREADY) == 0) {
        return false;
    }
    switch (wp->status.kind) {
    case platform_exit_code:
        *code = wp->status.code;
        *has_signal = false;
        break;
    case platform_exit_signal:
        // sig2name: no signal names on this build, the number.
        *code = 0;
        *has_signal = true;
        buf_format(signal, "%d", wp->status.code);
        break;
    }
    return true;
}

bool sessions_query_pane_of_pid(const struct sessions_core *core, uint32_t pid, bool live, uint32_t *pane) {
    for (size_t i = 0; i < vt_map_count(&core->panes); i++) {
        const struct sessions_core_pane_entry *e = vt_map_at(&core->panes, i);
        const struct sessions_pane *wp = e->pane;
        if (wp->has_pid && wp->pid == pid && !(live && (wp->flags & SESSIONS_PANE_EXITED) != 0)) {
            *pane = e->id;
            return true;
        }
    }
    return false;
}

void sessions_query_pane_text(const struct sessions_core *core, uint32_t pane, size_t tail, struct buf *out) {
    const struct sessions_pane *wp = sessions_core_pane(core, pane);
    if (wp == nullptr) {
        return;
    }
    const struct vt_grid *g = &wp->base.grid;
    struct buf text;
    buf_init(&text, core->a);
    struct buf line;
    buf_init(&line, core->a);
    size_t keep = 0;
    for (uint32_t y = 0; y < g->sy; y++) {
        buf_clear(&line);
        vt_grid_view_string_cells(g, 0, y, g->sx, &line);
        size_t len = line.len;
        while (len != 0 && line.ptr[len - 1] == ' ') {
            len--;
        }
        buf_put(&text, str_slice(buf_str(&line), 0, len));
        buf_put_byte(&text, '\n');
        if (len != 0) {
            keep = text.len;
        }
    }
    size_t start = keep > tail ? keep - tail : 0;
    buf_put(out, str_slice(buf_str(&text), start, keep));
    buf_drop(&line);
    buf_drop(&text);
}

STATUS enum status sessions_query_pane_succeed(struct sessions_core *core, uint32_t pane, const str *argv,
                                               size_t argc, const str *cwd, const struct sessions_environment *env,
                                               uint32_t *pid, struct error *err) {
    struct allocator *a = core->a;
    struct sessions_pane *wp = sessions_core_pane(core, pane);
    if (wp == nullptr || wp->pty == nullptr) {
        error_set(err, "pane %u has no console to start a successor on", pane);
        return status_failed;
    }
    str folder = cwd != nullptr && cwd->len != 0 ? *cwd : wp->has_cwd ? buf_str(&wp->cwd) : STR("");

    struct sessions_words words;
    sessions_spawn_program_words(core, argv, argc, &words);
    // The world's shell runs as an app in a native pane, never on a console (ORD-856): a line is no
    // successor.
    if (sessions_words_are_shell(&words)) {
        sessions_words_drop(&words);
        struct buf line;
        buf_init(&line, a);
        sessions_stringify_argv(argv, argc, &line);
        error_set(err, "%.*s isn't a world app; run it from the shell", (int)line.len, line.ptr);
        buf_drop(&line);
        return status_failed;
    }
    size_t nargs = words.count > 2 ? words.count - 2 : 0;
    str *args = nargs == 0 ? nullptr : ALLOC(a, str, nargs);
    for (size_t i = 0; i < nargs; i++) {
        args[i] = buf_str(&words.words[i + 2]);
    }
    struct platform_env_var *vars;
    size_t nvars;
    sessions_environment_for_program(env, a, &vars, &nvars);
    struct platform_spawn spawn = {
        .run = platform_run_role,
        .role = words.count > 1 ? buf_str(&words.words[1]) : STR(""),
        .args = args,
        .arg_count = nargs,
        .cwd = folder,
        .env = vars,
        .env_count = nvars,
    };
    uint32_t started;
    struct error e;
    enum status r = platform_pty_succeed(wp->pty, &spawn, &started, &e);
    if (vars != nullptr) {
        ALLOC_DROP(a, vars, nvars);
    }
    if (args != nullptr) {
        ALLOC_DROP(a, args, nargs);
    }
    sessions_words_drop(&words);
    if (r != status_ok) {
        str why = error_text(&e);
        str first = argc == 0 ? STR("") : argv[0];
        error_set(err, "can't start %.*s in pane %u (%.*s)", (int)first.len, first.ptr, pane, (int)why.len, why.ptr);
        return status_failed;
    }
    wp = sessions_core_pane(core, pane);
    for (size_t i = 0; i < wp->nwords; i++) {
        buf_drop(&wp->words[i]);
    }
    if (argc > wp->words_cap) {
        if (wp->words_cap != 0) {
            ALLOC_DROP(wp->a, wp->words, wp->words_cap);
        }
        wp->words = ALLOC(wp->a, struct buf, argc);
        wp->words_cap = argc;
    }
    for (size_t i = 0; i < argc; i++) {
        buf_init(&wp->words[i], wp->a);
        buf_put(&wp->words[i], argv[i]);
    }
    wp->nwords = argc;
    wp->has_pid = true;
    wp->pid = started;
    *pid = started;
    return status_ok;
}

void sessions_query_pane_take_back(struct sessions_core *core, uint32_t pane, uint32_t pid) {
    struct sessions_pane *wp = sessions_core_pane(core, pane);
    if (wp == nullptr) {
        return;
    }
    if (wp->pty != nullptr) {
        platform_pty_restore(wp->pty, pid);
    }
    wp->has_pid = true;
    wp->pid = pid;
}

bool sessions_query_option_tab_get(const struct sessions_core *core, uint32_t tab, str name, struct buf *out) {
    if (sessions_core_tab(core, tab) == nullptr ||
        !sessions_opts_has_own(core, (struct sessions_place){.kind = SESSIONS_PLACE_TAB, .id = tab}, name)) {
        return false;
    }
    buf_put(out, sessions_opts_tab_string(core, tab, name));
    return true;
}

bool sessions_query_option_pane_get(const struct sessions_core *core, uint32_t pane, str name, struct buf *out) {
    if (sessions_core_pane(core, pane) == nullptr ||
        !sessions_opts_has_own(core, (struct sessions_place){.kind = SESSIONS_PLACE_PANE, .id = pane}, name)) {
        return false;
    }
    buf_put(out, sessions_opts_pane_string(core, pane, name));
    return true;
}

bool sessions_query_pane_running(const struct sessions_core *core, uint32_t pane) {
    const struct sessions_pane *wp = sessions_core_pane(core, pane);
    return wp != nullptr && sessions_pane_has_terminal(wp) && (wp->flags & SESSIONS_PANE_EXITED) == 0 &&
           wp->has_pid && wp->pid > 0;
}

bool sessions_query_pane_is_exited(const struct sessions_core *core, uint32_t pane) {
    const struct sessions_pane *wp = sessions_core_pane(core, pane);
    return wp != nullptr && (wp->flags & SESSIONS_PANE_EXITED) != 0;
}

STATUS enum status sessions_query_pane_respawn(struct sessions_core *core, uint32_t pane, const str *argv,
                                               size_t argc, struct sessions_item *item, struct error *err) {
    const struct sessions_pane *wp = sessions_core_pane(core, pane);
    if (wp == nullptr) {
        error_set(err, "its pane has gone");
        return status_failed;
    }
    uint32_t t = wp->tab;
    const struct sessions_tab *w = sessions_core_tab(core, t);
    if (w == nullptr || w->nwinlinks == 0) {
        error_set(err, "its pane is in no session");
        return status_failed;
    }
    struct sessions_spawn_context sc = sessions_spawn_context(w->winlinks[0].session);
    uint32_t client;
    struct sessions_found target;
    if (item != nullptr) {
        if (sessions_item_client(item, &client)) {
            sc.client = &client;
        }
        sessions_item_target(item, &target);
        if (target.has_session) {
            sc.target_session = &target.session;
        }
    }
    sc.has_wl = true;
    sc.wl = w->winlinks[0].idx;
    sc.has_wp0 = true;
    sc.wp0 = pane;
    // The words are a role call as given (spawn's): the world's file first is the world's own, so no
    // word needs quoting for a command line (the Rust quoted each on Windows, ORD-68).
    sc.argv = argv;
    sc.argc = argc;
    struct sessions_environment *empty = sessions_environment_new(core->a);
    sc.environment = empty;
    sc.idx = -1;
    sc.flags = SESSIONS_SPAWN_RESPAWN | SESSIONS_SPAWN_KILL;
    // A role call into the pane it was asked for: the pane keeps its kind.
    if (wp->native) {
        sc.flags |= SESSIONS_SPAWN_NATIVE;
    }
    uint32_t made;
    enum status r = sessions_spawn_pane(core, &sc, &made, err);
    sessions_environment_free(core->a, empty);
    if (r != status_ok) {
        return status_failed;
    }
    struct sessions_pane *p = sessions_core_pane(core, pane);
    if (p != nullptr) {
        p->flags |= SESSIONS_PANE_REDRAW;
    }
    sessions_server_redraw_window_borders(core, t);
    sessions_server_status_window(core, t);
    return status_ok;
}

void sessions_query_pane_destroy(struct sessions_core *core, uint32_t pane) {
    if (sessions_core_pane(core, pane) != nullptr) {
        sessions_server_destroy_pane(core, pane, true);
    }
}
