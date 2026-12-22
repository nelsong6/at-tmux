// What the other pieces ask about panes by number: processes to panes, a pane's exit and respawn.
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

STATUS enum status sessions_query_pane_respawn(struct sessions_core *core, uint32_t pane, const str *argv,
                                               size_t argc, struct sessions_sink *sink, struct error *err) {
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
    if (sink != nullptr) {
        if (sink->has_client) {
            client = sink->client;
            sc.client = &client;
        }
        target = sink->target;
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
