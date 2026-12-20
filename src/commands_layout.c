// layout: select, next, previous (cmd-select-layout.c); bar: toggle, toggle tab, toggle session
// (cmd-toggle-status-bars.c's toggle-status-bars, toggle-window-bar and toggle-session-bar).
//
// From tmux's cmd-select-layout.c:
// Copyright (c) 2009 Nicholas Marriott <nicholas.marriott@gmail.com>
// From tmux's cmd-toggle-status-bars.c:
// Copyright (c) 2026 Nelson Grip
// ISC licence: see COPYING.
#include "sessions/commands.h"

#include "sessions/core.h"
#include "sessions/layout.h"
#include "sessions/notify.h"
#include "sessions/options.h"
#include "sessions/resize.h"
#include "sessions/server.h"
#include "sessions/session.h"
#include "sessions/tab.h"

// select-layout's arguments, and next-layout's and previous-layout's.
struct layout_select_args {
    bool has_name;
    str name;
    bool spread;
    bool next;
    bool previous;
    bool undo;
};

// The tab's layout as layout-custom text into out; false for none.
static bool layout_cmd_dump(const struct sessions_core *core, uint32_t tab, struct buf *out) {
    const struct sessions_tab *w = sessions_core_tab(core, tab);
    if (w == nullptr || w->layout.root == SESSIONS_NO_CELL) {
        return false;
    }
    return sessions_layout_dump(core, tab, w->layout.root, out);
}

// The arrangement asked for: true if the layout changed. False with *failed when a custom layout
// didn't parse (err says why).
static bool layout_cmd_apply(struct sessions_core *core, const struct layout_select_args *a, uint32_t w, uint32_t wp,
                             bool has_old, str old, bool *failed, struct error *err) {
    *failed = false;
    if (a->next || a->previous) {
        if (a->next) {
            (void)sessions_layout_set_next(core, w);
        } else {
            (void)sessions_layout_set_previous(core, w);
        }
        return true;
    }
    if (a->spread) {
        sessions_layout_spread_out(core, wp);
        return true;
    }
    bool has_name = a->has_name || (a->undo && has_old);
    str name = a->has_name ? a->name : old;
    if (!a->undo) {
        int64_t layout = -1;
        if (!has_name) {
            layout = sessions_core_tab(core, w)->last_layout;
        } else {
            uint32_t n;
            if (sessions_layout_set_lookup(name, &n)) {
                layout = n;
            }
        }
        if (layout != -1) {
            (void)sessions_layout_set_select(core, w, (uint32_t)layout);
            return true;
        }
    }
    if (!has_name) {
        return false;
    }
    struct error why;
    if (sessions_layout_parse(core, w, name, &why) != status_ok) {
        str text = error_text(&why);
        error_set(err, "%.*s: %.*s", (int)text.len, text.ptr, (int)name.len, name.ptr);
        *failed = true;
        return false;
    }
    return true;
}

STATUS static enum status layout_cmd_select_in(struct sessions_core *core, const struct layout_select_args *a,
                                               uint32_t w, uint32_t wp, struct error *err);

static enum sessions_cmd_result layout_cmd_select(struct sessions_core *core, struct sessions_sink *sink,
                                                  const struct lang_request *request) {
    struct layout_select_args a = {0};
    const struct lang_target *spec;
    enum sessions_target_kind kind = SESSIONS_TARGET_TAB;
    const struct lang_layout_select *sel = lang_request_get_layout_select(request);
    const struct lang_layout_next *next = lang_request_get_layout_next(request);
    const struct lang_layout_previous *prev = lang_request_get_layout_previous(request);
    if (sel != nullptr) {
        a = (struct layout_select_args){.has_name = sel->has_layout,
                                        .name = sel->layout,
                                        .spread = sel->spread,
                                        .next = sel->next,
                                        .previous = sel->previous,
                                        .undo = sel->undo};
        spec = sel->target;
        kind = SESSIONS_TARGET_PANE;
    } else if (next != nullptr) {
        a.next = true;
        spec = next->target;
    } else if (prev != nullptr) {
        a.previous = true;
        spec = prev->target;
    } else {
        sessions_sink_fail(sink, STR("not a LayoutSelect request"));
        return SESSIONS_CMD_ERROR;
    }
    struct sessions_at at;
    if (!sessions_commands_target(core, sink, spec, kind, &at)) {
        return SESSIONS_CMD_ERROR;
    }
    struct error err;
    if (layout_cmd_select_in(core, &a, at.t, at.p, &err) != status_ok) {
        sessions_sink_fail(sink, error_text(&err));
        return SESSIONS_CMD_ERROR;
    }
    return SESSIONS_CMD_NORMAL;
}

enum status sessions_layout_select_named(struct sessions_core *core, uint32_t tab, str name, struct error *err) {
    const struct sessions_tab *t = sessions_core_tab(core, tab);
    uint32_t p;
    if (t == nullptr || !sessions_tab_active_pane(t, &p)) {
        error_set(err, "no tab for the layout");
        return status_failed;
    }
    struct layout_select_args a = {.has_name = true, .name = name};
    return layout_cmd_select_in(core, &a, tab, p, err);
}

// layout select's work in tab w, its pane wp: failed with why when a custom layout didn't parse, the tab keeping
// what it had.
STATUS static enum status layout_cmd_select_in(struct sessions_core *core, const struct layout_select_args *a,
                                               uint32_t w, uint32_t wp, struct error *err) {
    sessions_server_unzoom_window(core, w);

    // The tab's old layout becomes the one it has now; the one it had is kept for -o.
    struct sessions_tab *tab = sessions_core_tab(core, w);
    struct buf old = tab->old_layout;
    bool has_old = tab->has_old_layout;
    buf_init(&tab->old_layout, core->a);
    tab->has_old_layout = layout_cmd_dump(core, w, &tab->old_layout);

    bool failed;
    bool changed = layout_cmd_apply(core, a, w, wp, has_old, buf_str(&old), &failed, err);
    if (failed) {
        // The tab keeps the old layout it had.
        tab = sessions_core_tab(core, w);
        buf_drop(&tab->old_layout);
        tab->old_layout = old;
        tab->has_old_layout = has_old;
        return status_failed;
    }
    buf_drop(&old);
    if (changed) {
        sessions_resize_recalculate_sizes(core);
        sessions_server_redraw_window(core, w);
        sessions_notify_tab(core, "window-layout-changed", w);
    }
    return status_ok;
}

const struct sessions_command_entry sessions_cmd_layout_select = {
    .piece = "sessions",
    .noun = "layout",
    .verb = "select",
    .old_name = "select-layout",
    .alias = "selectl",
    .usage = "[-Enop] [-t target-pane] [layout-name]",
    .target = SESSIONS_TARGET_PANE,
    .flags = SESSIONS_COMMAND_AFTER_HOOK,
    .call = layout_cmd_select,
};

const struct sessions_command_entry sessions_cmd_layout_next = {
    .piece = "sessions",
    .noun = "layout",
    .verb = "next",
    .old_name = "next-layout",
    .alias = "nextl",
    .usage = "[-t target-window]",
    .target = SESSIONS_TARGET_TAB,
    .flags = SESSIONS_COMMAND_AFTER_HOOK,
    .call = layout_cmd_select,
};

const struct sessions_command_entry sessions_cmd_layout_previous = {
    .piece = "sessions",
    .noun = "layout",
    .verb = "previous",
    .old_name = "previous-layout",
    .alias = "prevl",
    .usage = "[-t target-window]",
    .target = SESSIONS_TARGET_TAB,
    .flags = SESSIONS_COMMAND_AFTER_HOOK,
    .call = layout_cmd_select,
};

// --- bar ---------------------------------------------------------------------------------------------

size_t sessions_bar_toggle(enum sessions_bar bar, uint32_t statuslines, int64_t status, int64_t tab_bar,
                           int64_t session_bar, struct sessions_bar_set out[3]) {
    size_t n = 0;
    const char *name;
    const char *other;
    int64_t own;
    switch (bar) {
    case SESSIONS_BAR_BOTH: {
        bool enabled = statuslines == 0;
        out[n++] = (struct sessions_bar_set){"status", enabled ? 1 : 0};
        if (enabled) {
            out[n++] = (struct sessions_bar_set){"status-tab-bar", 1};
            out[n++] = (struct sessions_bar_set){"status-session-bar", 1};
        }
        return n;
    }
    case SESSIONS_BAR_TAB:
        name = "status-tab-bar";
        other = "status-session-bar";
        own = tab_bar;
        break;
    case SESSIONS_BAR_SESSION:
        name = "status-session-bar";
        other = "status-tab-bar";
        own = session_bar;
        break;
    }
    bool enabled = status != 0;
    if (!enabled) {
        out[n++] = (struct sessions_bar_set){other, 0};
    }
    enabled = enabled && own != 0;
    out[n++] = (struct sessions_bar_set){name, enabled ? 0 : 1};
    out[n++] = (struct sessions_bar_set){"status", 1};
    return n;
}

static enum sessions_cmd_result bar_cmd_toggle(struct sessions_core *core, struct sessions_sink *sink,
                                               const struct lang_request *request) {
    enum sessions_bar bar;
    const struct lang_target *spec;
    const struct lang_bar_toggle *both = lang_request_get_bar_toggle(request);
    const struct lang_bar_toggle_tab *tab = lang_request_get_bar_toggle_tab(request);
    const struct lang_bar_toggle_session *session = lang_request_get_bar_toggle_session(request);
    if (both != nullptr) {
        bar = SESSIONS_BAR_BOTH;
        spec = both->target;
    } else if (tab != nullptr) {
        bar = SESSIONS_BAR_TAB;
        spec = tab->target;
    } else if (session != nullptr) {
        bar = SESSIONS_BAR_SESSION;
        spec = session->target;
    } else {
        sessions_sink_fail(sink, STR("not a BarToggle request"));
        return SESSIONS_CMD_ERROR;
    }
    struct sessions_found found;
    if (!sessions_commands_target_found(core, sink, spec, SESSIONS_TARGET_SESSION, &found) || !found.has_session) {
        return SESSIONS_CMD_ERROR;
    }
    struct sessions_place place = {.kind = SESSIONS_PLACE_SESSION, .id = found.session};
    const struct sessions_session *s = sessions_core_session(core, found.session);
    uint32_t statuslines = s == nullptr ? 0 : s->statuslines;
    int64_t status = sessions_options_get_number(core, place, STR("status"));
    int64_t tab_bar = sessions_options_get_number(core, place, STR("status-tab-bar"));
    int64_t session_bar = sessions_options_get_number(core, place, STR("status-session-bar"));
    struct sessions_bar_set set[3];
    size_t n = sessions_bar_toggle(bar, statuslines, status, tab_bar, session_bar, set);
    for (size_t i = 0; i < n; i++) {
        sessions_options_set_number(core, place, str_from(set[i].name), set[i].value);
    }
    sessions_options_push_changes(core, STR("status"));
    return SESSIONS_CMD_NORMAL;
}

const struct sessions_command_entry sessions_cmd_bar_toggle = {
    .piece = "sessions",
    .noun = "bar",
    .verb = "toggle",
    .old_name = "toggle-status-bars",
    .usage = "[-t target-session]",
    .target = SESSIONS_TARGET_SESSION,
    .flags = SESSIONS_COMMAND_AFTER_HOOK,
    .call = bar_cmd_toggle,
};

const struct sessions_command_entry sessions_cmd_bar_toggle_tab = {
    .piece = "sessions",
    .noun = "bar",
    .verb = "toggle tab",
    .old_name = "toggle-window-bar",
    .usage = "[-t target-session]",
    .target = SESSIONS_TARGET_SESSION,
    .flags = SESSIONS_COMMAND_AFTER_HOOK,
    .call = bar_cmd_toggle,
};

const struct sessions_command_entry sessions_cmd_bar_toggle_session = {
    .piece = "sessions",
    .noun = "bar",
    .verb = "toggle session",
    .old_name = "toggle-session-bar",
    .usage = "[-t target-session]",
    .target = SESSIONS_TARGET_SESSION,
    .flags = SESSIONS_COMMAND_AFTER_HOOK,
    .call = bar_cmd_toggle,
};

const struct sessions_command_entry *const sessions_cmd_layout_entries[] = {
    &sessions_cmd_layout_select, &sessions_cmd_layout_next,       &sessions_cmd_layout_previous,
    &sessions_cmd_bar_toggle,    &sessions_cmd_bar_toggle_tab,    &sessions_cmd_bar_toggle_session,
};
const size_t sessions_cmd_layout_entries_count = sizeof sessions_cmd_layout_entries / sizeof sessions_cmd_layout_entries[0];
