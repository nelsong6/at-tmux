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

#include "platform/pty.h"
#include "platform/reactor.h"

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

