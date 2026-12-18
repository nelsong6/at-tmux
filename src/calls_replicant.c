// replicant's show as a call on the core (calls_replicant.h): pane split -M's work, with no item and nothing printed.
// It runs on the core's thread and returns; the asker waits on its line.
#include "sessions/calls_replicant.h"

#include "sessions/core.h"
#include "sessions/door.h"
#include "sessions/layout.h"
#include "sessions/objects.h"
#include "sessions/restore.h"
#include "sessions/server.h"
#include "sessions/spawn.h"
#include "sessions/tab.h"

#include "sessions/command.h"

struct calls_replicant_adopt {
    bool failed;
    enum sessions_call_failure kind;
    struct error error;
    uint32_t pane;
    uint32_t percent;
    str file;
    uint32_t made;
};

static void calls_replicant_adopt_fail(struct calls_replicant_adopt *c, enum sessions_call_failure kind, str why) {
    c->failed = true;
    c->kind = kind;
    error_set(&c->error, "%.*s", (int)why.len, why.ptr);
}

static void calls_replicant_adopt_work(struct sessions_core *core, void *data) {
    struct calls_replicant_adopt *c = data;
    struct sessions_found at;
    sessions_find_from_pane(core, c->pane, &at);
    const struct sessions_pane *wp = sessions_core_pane(core, c->pane);
    if (!at.has_session || !at.has_tab || !at.has_tab_index || wp == nullptr) {
        calls_replicant_adopt_fail(c, sessions_call_not_found, STR("no such pane"));
        return;
    }
    if (c->percent > 100) {
        calls_replicant_adopt_fail(c, sessions_call_failed, STR("size too large"));
        return;
    }
    uint32_t t = at.tab;
    int32_t size = (int32_t)((uint64_t)wp->sy * c->percent / 100);
    (void)sessions_tab_push_zoom(core, t, true, false);
    sessions_cell_id lc =
        sessions_layout_split_pane(core, c->pane, SESSIONS_LAYOUT_TOPBOTTOM, true, size, SESSIONS_SPAWN_EMPTY);
    if (lc == SESSIONS_NO_CELL) {
        (void)sessions_tab_pop_zoom(core, t);
        calls_replicant_adopt_fail(c, sessions_call_failed, STR("no space for new pane"));
        return;
    }
    struct sessions_spawn_context sc = sessions_spawn_context(at.session);
    sc.command = "pane split";
    sc.target_session = &at.session;
    sc.has_wl = true;
    sc.wl = at.tab_index;
    sc.has_wp0 = true;
    sc.wp0 = c->pane;
    sc.has_lc = true;
    sc.lc = lc;
    sc.idx = -1;
    sc.flags = SESSIONS_SPAWN_EMPTY | SESSIONS_SPAWN_DETACHED;
    struct error why;
    if (sessions_spawn_pane(core, &sc, &c->made, &why) != status_ok) {
        (void)sessions_tab_pop_zoom(core, t);
        str w = error_text(&why);
        c->failed = true;
        c->kind = sessions_call_failed;
        error_set(&c->error, "create pane failed: %.*s", (int)w.len, w.ptr);
        return;
    }
    if (sessions_restore_import_pane(core, c->made, c->file, &why) != status_ok) {
        sessions_server_client_remove_pane(core, c->made);
        sessions_layout_close_pane(core, c->made);
        sessions_tab_remove_pane(core, t, c->made);
        (void)sessions_tab_pop_zoom(core, t);
        calls_replicant_adopt_fail(c, sessions_call_failed, error_text(&why));
        return;
    }
    (void)sessions_tab_pop_zoom(core, t);
    sessions_server_redraw_window(core, t);
    sessions_server_status_session(core, at.session);
}

enum status sessions_call_pane_adopt(struct sessions_door_line *line, uint32_t pane, uint32_t percent, str file,
                                     uint32_t *made, struct sessions_call_error *err) {
    struct calls_replicant_adopt c = {.pane = pane, .percent = percent, .file = file};
    if (line == nullptr || !sessions_door_line_run(line, calls_replicant_adopt_work, &c)) {
        err->kind = sessions_call_no_core;
        error_set(&err->error, "%s", line == nullptr ? "not an app of this ix: only its apps call its core"
                                                    : "ix's core has ended");
        return status_failed;
    }
    if (c.failed) {
        err->kind = c.kind;
        err->error = c.error;
        return status_failed;
    }
    *made = c.made;
    return status_ok;
}
