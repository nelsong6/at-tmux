// A tab (tmux's struct window, window.c): its panes in order, the active one and the stack of
// last ones, its layout, size, options, and the winlinks that show it.
//
// From tmux's window.c:
// Copyright (c) 2007 Nicholas Marriott <nicholas.marriott@gmail.com>
// ISC licence: see COPYING.
#include "sessions/tab.h"

#include <string.h>

#include "sessions/core.h"
#include "sessions/notify.h"
#include "sessions/objects.h"
#include "sessions/pane.h"
#include "sessions/restore.h"
#include "sessions/server.h"
#include "sessions/session.h"
#include "sessions/tty.h"
#include "vt/utf8.h"

#include "platform.h"

bool sessions_tab_zoomed(const struct sessions_tab *t) {
    return (t->flags & SESSIONS_TAB_ZOOMED) != 0;
}

struct sessions_options *sessions_tab_options(struct sessions_tab *t) {
    return &t->options;
}

bool sessions_tab_active_pane(const struct sessions_tab *t, uint32_t *pane) {
    if (!t->has_active) {
        return false;
    }
    *pane = t->active;
    return true;
}

void sessions_tab_free(struct sessions_core *core, struct sessions_tab *t) {
    struct allocator *a = core->a;
    buf_drop(&t->name);
    buf_drop(&t->old_layout);
    buf_drop(&t->session_set_line);
    buf_drop(&t->fill_character);
    sessions_id_list_drop(a, &t->last_panes);
    sessions_id_list_drop(a, &t->panes);
    sessions_layout_drop(&t->layout);
    sessions_options_drop(&t->options);
    if (t->winlinks_cap != 0) {
        ALLOC_DROP(a, t->winlinks, t->winlinks_cap);
    }
    ALLOC_DROP(a, t, 1);
}

void sessions_tab_link(struct sessions_core *core, uint32_t tab, uint32_t session, uint32_t idx) {
    struct sessions_tab *t = sessions_core_tab(core, tab);
    if (t != nullptr) {
        if (t->nwinlinks == t->winlinks_cap) {
            size_t cap = t->winlinks_cap == 0 ? 4 : t->winlinks_cap * 2;
            t->winlinks = t->winlinks_cap == 0 ? ALLOC(core->a, struct sessions_winlink_ref, cap)
                                               : ALLOC_RESIZE(core->a, t->winlinks, t->winlinks_cap, cap);
            t->winlinks_cap = cap;
        }
        t->winlinks[t->nwinlinks] = (struct sessions_winlink_ref){.session = session, .idx = idx};
        t->nwinlinks++;
    }
    sessions_tab_add_ref(core, tab, "winlink_set_window");
}

void sessions_tab_unlink(struct sessions_core *core, uint32_t tab, uint32_t session, uint32_t idx) {
    struct sessions_tab *t = sessions_core_tab(core, tab);
    if (t != nullptr) {
        for (size_t i = 0; i < t->nwinlinks; i++) {
            if (t->winlinks[i].session == session && t->winlinks[i].idx == idx) {
                memmove(&t->winlinks[i], &t->winlinks[i + 1], (t->nwinlinks - i - 1) * sizeof *t->winlinks);
                t->nwinlinks--;
                break;
            }
        }
    }
    sessions_tab_remove_ref(core, tab, "winlink_remove");
}

void sessions_tab_relink(struct sessions_core *core, uint32_t tab, uint32_t session, uint32_t from, uint32_t to) {
    struct sessions_tab *t = sessions_core_tab(core, tab);
    if (t == nullptr) {
        return;
    }
    for (size_t i = 0; i < t->nwinlinks; i++) {
        if (t->winlinks[i].session == session && t->winlinks[i].idx == from) {
            t->winlinks[i].idx = to;
            return;
        }
    }
}

void sessions_tab_add_ref(struct sessions_core *core, uint32_t tab, const char *from) {
    struct sessions_tab *t = sessions_core_tab(core, tab);
    if (t != nullptr) {
        t->references++;
        sessions_log_debug("window_add_ref: @%u %s, now %u", tab, from, t->references);
    }
}

static void tab_destroy(struct sessions_core *core, uint32_t tab);

void sessions_tab_remove_ref(struct sessions_core *core, uint32_t tab, const char *from) {
    struct sessions_tab *t = sessions_core_tab(core, tab);
    if (t == nullptr) {
        return;
    }
    if (t->references != 0) {
        t->references--;
    }
    sessions_log_debug("window_remove_ref: @%u %s, now %u", tab, from, t->references);
    if (t->references == 0) {
        tab_destroy(core, tab);
    }
}

bool sessions_tab_find_by_id_str(const struct sessions_core *core, str s, uint32_t *tab) {
    uint32_t id;
    if (!sessions_parse_id(s, '@', &id) || sessions_core_tab(core, id) == nullptr) {
        return false;
    }
    *tab = id;
    return true;
}

void sessions_tab_update_activity(struct sessions_core *core, uint32_t tab) {
    struct sessions_tab *t = sessions_core_tab(core, tab);
    if (t != nullptr) {
        t->activity = platform_unix_ns();
    }
    sessions_alerts_queue(core, tab, SESSIONS_TAB_ACTIVITY);
}

uint32_t sessions_tab_create(struct sessions_core *core, uint32_t sx, uint32_t sy, uint32_t xpixel, uint32_t ypixel) {
    struct allocator *a = core->a;
    xpixel = xpixel == 0 ? VT_DEFAULT_XPIXEL : xpixel;
    ypixel = ypixel == 0 ? VT_DEFAULT_YPIXEL : ypixel;
    uint32_t id = core->next.tab;
    core->next.tab = id + 1;
    int64_t now = platform_unix_ns();

    struct sessions_tab *t = ALLOC_ZEROED(a, struct sessions_tab, 1);
    t->id = id;
    buf_init(&t->name, a);
    t->created = now;
    t->activity = now;
    t->last_layout = -1;
    sessions_layout_init(&t->layout, a);
    buf_init(&t->old_layout, a);
    t->sx = sx;
    t->sy = sy;
    t->manual_sx = sx;
    t->manual_sy = sy;
    t->xpixel = xpixel;
    t->ypixel = ypixel;
    buf_init(&t->session_set_line, a);
    buf_init(&t->fill_character, a);
    sessions_options_init(&t->options, a);
    bool added;
    struct sessions_core_tab_entry *e = vt_map_put(&core->tabs, &id, &added);
    *e = (struct sessions_core_tab_entry){.id = id, .tab = t};

    sessions_tab_set_fill_character(core, id);
    sessions_tab_update_activity(core, id);
    sessions_log_debug("window_create: @%u create %ux%u (%ux%u)", id, sx, sy, xpixel, ypixel);
    return id;
}

// window_destroy: the tab and its panes go, told as TabClosed.
static void tab_destroy(struct sessions_core *core, uint32_t tab) {
    struct allocator *a = core->a;
    sessions_log_debug("window @%u destroyed", tab);
    sessions_restore_set_tab_destroyed(core, tab);
    struct sessions_event event = {.kind = SESSIONS_EVENT_TAB_CLOSED};
    event.tab = tab;
    sessions_core_raise(core, &event);

    sessions_tab_unzoom(core, tab, false);
    struct sessions_core_tab_entry e;
    if (!vt_map_remove(&core->tabs, &tab, &e)) {
        return;
    }
    struct sessions_tab *t = e.tab;

    if (t->layout.root != SESSIONS_NO_CELL) {
        sessions_layout_free_cell_of(&t->layout, t->layout.root, nullptr);
        t->layout.root = SESSIONS_NO_CELL;
    }
    if (t->layout.saved_root != SESSIONS_NO_CELL) {
        sessions_layout_free_cell_of(&t->layout, t->layout.saved_root, nullptr);
        t->layout.saved_root = SESSIONS_NO_CELL;
    }

    // window_destroy_panes.
    sessions_id_list_clear(&t->last_panes);
    struct sessions_id_list panes = t->panes;
    t->panes = (struct sessions_id_list){0};
    for (size_t i = 0; i < panes.len; i++) {
        sessions_pane_destroy(core, panes.items[i]);
    }
    sessions_id_list_drop(a, &panes);

    sessions_objects_disarm(core, SESSIONS_TIMER_NAME, tab);
    sessions_objects_disarm(core, SESSIONS_TIMER_ALERTS_SILENCE, tab);
    sessions_id_list_remove(&core->objects->alerts, tab);
    sessions_tab_free(core, t);
}

void sessions_tab_set_name(struct sessions_core *core, uint32_t tab, str name) {
    struct sessions_tab *t = sessions_core_tab(core, tab);
    if (t == nullptr) {
        return;
    }
    struct buf printable;
    buf_init(&printable, core->a);
    vt_utf8_strvis(&printable, name, SESSIONS_OBJECTS_VIS);
    buf_drop(&t->name);
    t->name = printable;
    sessions_notify_tab(core, "window-renamed", tab);
}

void sessions_tab_resize(struct sessions_core *core, uint32_t tab, uint32_t sx, uint32_t sy, int32_t xpixel,
                         int32_t ypixel) {
    struct sessions_tab *t = sessions_core_tab(core, tab);
    if (t == nullptr) {
        return;
    }
    xpixel = xpixel == 0 ? (int32_t)VT_DEFAULT_XPIXEL : xpixel;
    ypixel = ypixel == 0 ? (int32_t)VT_DEFAULT_YPIXEL : ypixel;
    sessions_log_debug("window_resize: @%u resize %ux%u (%ux%u)", tab, sx, sy,
                       xpixel == -1 ? t->xpixel : (uint32_t)xpixel, ypixel == -1 ? t->ypixel : (uint32_t)ypixel);
    t->sx = sx;
    t->sy = sy;
    if (xpixel != -1) {
        t->xpixel = (uint32_t)xpixel;
    }
    if (ypixel != -1) {
        t->ypixel = (uint32_t)ypixel;
    }
}

bool sessions_tab_has_pane(const struct sessions_core *core, uint32_t tab, uint32_t pane) {
    const struct sessions_tab *t = sessions_core_tab(core, tab);
    return t != nullptr && sessions_id_list_contains(&t->panes, pane);
}

void sessions_tab_update_focus(struct sessions_core *core, uint32_t tab) {
    sessions_log_debug("window_update_focus: @%u", tab);
    const struct sessions_tab *t = sessions_core_tab(core, tab);
    if (t != nullptr && t->has_active) {
        sessions_pane_update_focus(core, t->active);
    }
}

bool sessions_tab_set_active_pane(struct sessions_core *core, uint32_t tab, uint32_t pane, bool notify_change) {
    sessions_log_debug("window_set_active_pane: pane %%%u", pane);
    struct sessions_tab *t = sessions_core_tab(core, tab);
    if (t == nullptr) {
        return false;
    }
    if (t->has_active && t->active == pane) {
        return false;
    }
    bool has_last = t->has_active;
    uint32_t lastwp = t->active;
    sessions_tab_pane_stack_remove(core, tab, pane);
    if (has_last) {
        sessions_tab_pane_stack_push(core, tab, lastwp);
    }

    uint32_t point = core->objects->next_active_point;
    core->objects->next_active_point = point + 1;
    t->has_active = true;
    t->active = pane;
    struct sessions_pane *p = sessions_core_pane(core, pane);
    if (p != nullptr) {
        p->active_point = point;
        p->flags |= SESSIONS_PANE_CHANGED;
    }

    if (sessions_opts_server_number(core, STR("focus-events")) != 0) {
        if (has_last) {
            sessions_pane_update_focus(core, lastwp);
        }
        sessions_pane_update_focus(core, pane);
    }
    sessions_tty_update_window_offset(core, tab);
    if (notify_change) {
        sessions_notify_tab(core, "window-pane-changed", tab);
    }
    return true;
}

void sessions_tab_redraw_active_switch(struct sessions_core *core, uint32_t tab, uint32_t pane) {
    const struct sessions_tab *t = sessions_core_tab(core, tab);
    if (t == nullptr || !t->has_active || t->active == pane) {
        return;
    }
    uint32_t both[2] = {pane, t->active};
    for (size_t i = 0; i < 2; i++) {
        struct sessions_pane *p = sessions_core_pane(core, both[i]);
        if (p == nullptr) {
            continue;
        }
        const struct vt_grid_cell *gc1 = &p->cached_cell;
        const struct vt_grid_cell *gc2 = &p->cached_active_cell;
        bool redraw;
        if (!vt_grid_cells_look_equal(gc1, gc2)) {
            redraw = true;
        } else {
            redraw = vt_colour_palette_get(&p->palette, gc1->fg) !=
                         vt_colour_palette_get(&p->palette, gc2->fg) ||
                     vt_colour_palette_get(&p->palette, gc1->bg) !=
                         vt_colour_palette_get(&p->palette, gc2->bg);
        }
        if (redraw) {
            p->flags |= SESSIONS_PANE_REDRAW;
        }
    }
}

bool sessions_tab_get_active_at(const struct sessions_core *core, uint32_t tab, uint32_t x, uint32_t y,
                                uint32_t *pane) {
    const struct sessions_tab *t = sessions_core_tab(core, tab);
    if (t == nullptr) {
        return false;
    }
    for (size_t i = 0; i < t->panes.len; i++) {
        uint32_t p = t->panes.items[i];
        if (!sessions_pane_visible(core, p)) {
            continue;
        }
        uint32_t xoff;
        uint32_t yoff;
        uint32_t sx;
        uint32_t sy;
        sessions_pane_full_size_offset(core, p, &xoff, &yoff, &sx, &sy);
        if (x < xoff || x > xoff + sx) {
            continue;
        }
        if (y < yoff || y > yoff + sy) {
            continue;
        }
        *pane = p;
        return true;
    }
    return false;
}

static bool tab_word_is(str s, const char *word) {
    str w = str_from(word);
    if (s.len != w.len) {
        return false;
    }
    for (size_t i = 0; i < s.len; i++) {
        char c = s.ptr[i];
        if (c >= 'A' && c <= 'Z') {
            c = (char)(c - 'A' + 'a');
        }
        if (c != w.ptr[i]) {
            return false;
        }
    }
    return true;
}

bool sessions_tab_find_string(const struct sessions_core *core, uint32_t tab, str s, uint32_t *pane) {
    const struct sessions_tab *t = sessions_core_tab(core, tab);
    if (t == nullptr) {
        return false;
    }
    uint32_t top = 0;
    uint32_t bottom = t->sy - 1;
    uint32_t x = t->sx / 2;
    uint32_t y = t->sy / 2;
    int64_t status = sessions_opts_tab_number(core, tab, STR("pane-border-status"));
    if (status == SESSIONS_PANE_STATUS_TOP) {
        top++;
    } else if (status == SESSIONS_PANE_STATUS_BOTTOM) {
        bottom--;
    }
    uint32_t right = t->sx - 1;
    if (tab_word_is(s, "top")) {
        y = top;
    } else if (tab_word_is(s, "bottom")) {
        y = bottom;
    } else if (tab_word_is(s, "left")) {
        x = 0;
    } else if (tab_word_is(s, "right")) {
        x = right;
    } else if (tab_word_is(s, "top-left")) {
        x = 0;
        y = top;
    } else if (tab_word_is(s, "top-right")) {
        x = right;
        y = top;
    } else if (tab_word_is(s, "bottom-left")) {
        x = 0;
        y = bottom;
    } else if (tab_word_is(s, "bottom-right")) {
        x = right;
        y = bottom;
    } else {
        return false;
    }
    return sessions_tab_get_active_at(core, tab, x, y, pane);
}

STATUS enum status sessions_tab_zoom(struct sessions_core *core, uint32_t pane) {
    const struct sessions_pane *p = sessions_core_pane(core, pane);
    if (p == nullptr) {
        return status_failed;
    }
    uint32_t tab = p->tab;
    struct sessions_tab *t = sessions_core_tab(core, tab);
    if (t == nullptr || sessions_tab_zoomed(t) || t->panes.len == 1) {
        return status_failed;
    }
    if (!t->has_active || t->active != pane) {
        sessions_tab_set_active_pane(core, tab, pane, true);
    }
    for (size_t i = 0; i < t->panes.len; i++) {
        struct sessions_pane *q = sessions_core_pane(core, t->panes.items[i]);
        if (q != nullptr) {
            q->saved_layout_cell = q->layout_cell;
            q->layout_cell = SESSIONS_NO_CELL;
        }
    }
    t->layout.saved_root = t->layout.root;
    t->layout.root = SESSIONS_NO_CELL;
    sessions_layout_init_pane(core, tab, pane);
    t->flags |= SESSIONS_TAB_ZOOMED;
    sessions_notify_tab(core, "window-layout-changed", tab);
    return status_ok;
}

bool sessions_tab_unzoom(struct sessions_core *core, uint32_t tab, bool notify_change) {
    struct sessions_tab *t = sessions_core_tab(core, tab);
    if (t == nullptr || !sessions_tab_zoomed(t)) {
        return false;
    }
    t->flags &= ~SESSIONS_TAB_ZOOMED;
    sessions_layout_free(core, tab);
    t->layout.root = t->layout.saved_root;
    t->layout.saved_root = SESSIONS_NO_CELL;
    for (size_t i = 0; i < t->panes.len; i++) {
        struct sessions_pane *q = sessions_core_pane(core, t->panes.items[i]);
        if (q != nullptr) {
            q->layout_cell = q->saved_layout_cell;
            q->saved_layout_cell = SESSIONS_NO_CELL;
        }
    }
    sessions_layout_fix_panes(core, tab, nullptr);
    if (notify_change) {
        sessions_notify_tab(core, "window-layout-changed", tab);
    }
    return true;
}

bool sessions_tab_push_zoom(struct sessions_core *core, uint32_t tab, bool always, bool flag) {
    struct sessions_tab *t = sessions_core_tab(core, tab);
    if (t == nullptr) {
        return false;
    }
    sessions_log_debug("window_push_zoom: @%u %s", tab, flag && sessions_tab_zoomed(t) ? "true" : "false");
    if (flag && (always || sessions_tab_zoomed(t))) {
        t->flags |= SESSIONS_TAB_WASZOOMED;
    } else {
        t->flags &= ~SESSIONS_TAB_WASZOOMED;
    }
    return sessions_tab_unzoom(core, tab, true);
}

bool sessions_tab_pop_zoom(struct sessions_core *core, uint32_t tab) {
    const struct sessions_tab *t = sessions_core_tab(core, tab);
    if (t == nullptr) {
        return false;
    }
    bool was = (t->flags & SESSIONS_TAB_WASZOOMED) != 0;
    sessions_log_debug("window_pop_zoom: @%u %s", tab, was ? "true" : "false");
    if (was && t->has_active) {
        return sessions_tab_zoom(core, t->active) == status_ok;
    }
    return false;
}

// Puts pane in the tab's panes, beside other (the active pane for nullptr) as flags say
// (window_add_pane's list half).
static void tab_link_pane(struct sessions_core *core, struct sessions_tab *t, uint32_t pane, const uint32_t *other,
                          uint32_t flags) {
    uint32_t tab = t->id;
    bool has_other = other != nullptr || t->has_active;
    uint32_t o = other != nullptr ? *other : t->active;
    bool before = (flags & SESSIONS_SPAWN_BEFORE) != 0;
    bool fullsize = (flags & SESSIONS_SPAWN_FULLSIZE) != 0;
    size_t at = 0;
    bool has_at = has_other && sessions_id_list_position(&t->panes, o, &at);
    if (t->panes.len == 0) {
        sessions_log_debug("window_add_pane: @%u at start", tab);
        sessions_id_list_insert(core->a, &t->panes, 0, pane);
    } else if (before) {
        sessions_log_debug("window_add_pane: @%u before %%%u", tab, pane);
        sessions_id_list_insert(core->a, &t->panes, !fullsize && has_at ? at : 0, pane);
    } else {
        sessions_log_debug("window_add_pane: @%u after %%%u", tab, pane);
        if (!fullsize && has_at) {
            sessions_id_list_insert(core->a, &t->panes, at + 1, pane);
        } else {
            sessions_id_list_push(core->a, &t->panes, pane);
        }
    }
}

uint32_t sessions_tab_add_pane(struct sessions_core *core, uint32_t tab, const uint32_t *other, uint32_t hlimit,
                               uint32_t flags) {
    struct sessions_tab *t = sessions_core_tab(core, tab);
    if (t == nullptr) {
        fault("window_add_pane: no tab @%u", tab);
    }
    uint32_t pane = sessions_pane_create(core, tab, t->sx, t->sy, hlimit);
    tab_link_pane(core, t, pane, other, flags);
    return pane;
}

void sessions_tab_adopt_pane(struct sessions_core *core, uint32_t tab, uint32_t pane, const uint32_t *other,
                             uint32_t flags) {
    struct sessions_tab *t = sessions_core_tab(core, tab);
    struct sessions_pane *p = sessions_core_pane(core, pane);
    if (t == nullptr || p == nullptr) {
        fault("window_adopt_pane: no tab @%u or pane %%%u", tab, pane);
    }
    p->tab = tab;
    tab_link_pane(core, t, pane, other, flags);
}

void sessions_tab_lost_pane(struct sessions_core *core, uint32_t tab, uint32_t pane) {
    sessions_log_debug("window_lost_pane: @%u pane %%%u", tab, pane);
    uint32_t marked;
    if (sessions_server_marked_pane(core, &marked) && marked == pane) {
        sessions_server_clear_marked(core);
    }
    sessions_tab_pane_stack_remove(core, tab, pane);
    struct sessions_tab *t = sessions_core_tab(core, tab);
    if (t == nullptr || !t->has_active || t->active != pane) {
        return;
    }
    size_t at;
    bool has_at = sessions_id_list_position(&t->panes, pane, &at);
    bool has_active = t->last_panes.len != 0;
    uint32_t active = has_active ? t->last_panes.items[0] : 0;
    if (!has_active && has_at && at != 0) {
        has_active = true;
        active = t->panes.items[at - 1];
    }
    if (!has_active && has_at && at + 1 < t->panes.len) {
        has_active = true;
        active = t->panes.items[at + 1];
    }
    t->has_active = has_active;
    t->active = has_active ? active : 0;
    if (has_active) {
        sessions_tab_pane_stack_remove(core, tab, active);
        struct sessions_pane *p = sessions_core_pane(core, active);
        if (p != nullptr) {
            p->flags |= SESSIONS_PANE_CHANGED;
        }
        sessions_notify_tab(core, "window-pane-changed", tab);
        sessions_tab_update_focus(core, tab);
    }
}

void sessions_tab_remove_pane(struct sessions_core *core, uint32_t tab, uint32_t pane) {
    sessions_tab_lost_pane(core, tab, pane);
    struct sessions_tab *t = sessions_core_tab(core, tab);
    if (t != nullptr) {
        sessions_id_list_remove(&t->panes, pane);
    }
    sessions_pane_destroy(core, pane);
}

static uint32_t tab_pane_base_index(const struct sessions_core *core, uint32_t tab) {
    int64_t base = sessions_opts_tab_number(core, tab, STR("pane-base-index"));
    return base < 0 ? 0 : (uint32_t)base;
}

bool sessions_tab_pane_at_index(const struct sessions_core *core, uint32_t tab, uint32_t idx, uint32_t *pane) {
    uint32_t base = tab_pane_base_index(core, tab);
    const struct sessions_tab *t = sessions_core_tab(core, tab);
    if (t == nullptr || idx < base || idx - base >= t->panes.len) {
        return false;
    }
    *pane = t->panes.items[idx - base];
    return true;
}

uint32_t sessions_tab_pane_next_by_number(const struct sessions_core *core, uint32_t tab, uint32_t pane, uint32_t n) {
    const struct sessions_tab *t = sessions_core_tab(core, tab);
    size_t i;
    if (t == nullptr || !sessions_id_list_position(&t->panes, pane, &i)) {
        return pane;
    }
    for (uint32_t k = 0; k < n; k++) {
        i = (i + 1) % t->panes.len;
    }
    return t->panes.items[i];
}

uint32_t sessions_tab_pane_previous_by_number(const struct sessions_core *core, uint32_t tab, uint32_t pane,
                                              uint32_t n) {
    const struct sessions_tab *t = sessions_core_tab(core, tab);
    size_t i;
    if (t == nullptr || !sessions_id_list_position(&t->panes, pane, &i)) {
        return pane;
    }
    for (uint32_t k = 0; k < n; k++) {
        i = i == 0 ? t->panes.len - 1 : i - 1;
    }
    return t->panes.items[i];
}

bool sessions_tab_pane_index(const struct sessions_core *core, uint32_t pane, uint32_t *idx) {
    const struct sessions_pane *p = sessions_core_pane(core, pane);
    if (p == nullptr) {
        return false;
    }
    uint32_t base = tab_pane_base_index(core, p->tab);
    const struct sessions_tab *t = sessions_core_tab(core, p->tab);
    size_t i;
    if (t == nullptr || !sessions_id_list_position(&t->panes, pane, &i)) {
        return false;
    }
    *idx = base + (uint32_t)i;
    return true;
}

uint32_t sessions_tab_count_panes(const struct sessions_core *core, uint32_t tab) {
    const struct sessions_tab *t = sessions_core_tab(core, tab);
    return t == nullptr ? 0 : (uint32_t)t->panes.len;
}

void sessions_tab_destroy_panes(struct sessions_core *core, uint32_t tab) {
    struct sessions_tab *t = sessions_core_tab(core, tab);
    if (t == nullptr) {
        return;
    }
    struct sessions_id_list last = t->last_panes;
    struct sessions_id_list panes = t->panes;
    t->last_panes = (struct sessions_id_list){0};
    t->panes = (struct sessions_id_list){0};
    for (size_t i = 0; i < last.len; i++) {
        struct sessions_pane *p = sessions_core_pane(core, last.items[i]);
        if (p != nullptr) {
            p->flags &= ~SESSIONS_PANE_VISITED;
        }
    }
    for (size_t i = 0; i < panes.len; i++) {
        sessions_pane_destroy(core, panes.items[i]);
    }
    sessions_id_list_drop(core->a, &last);
    sessions_id_list_drop(core->a, &panes);
}

void sessions_tab_printable_flags(const struct sessions_core *core, uint32_t session, uint32_t idx, bool escape,
                                  struct buf *out) {
    const struct sessions_session *s = sessions_core_session(core, session);
    const struct sessions_winlink *wl = s == nullptr ? nullptr : sessions_session_winlink(s, idx);
    if (wl == nullptr) {
        return;
    }
    if ((wl->flags & SESSIONS_WINLINK_ACTIVITY) != 0) {
        buf_put_byte(out, '#');
        if (escape) {
            buf_put_byte(out, '#');
        }
    }
    if ((wl->flags & SESSIONS_WINLINK_BELL) != 0) {
        buf_put_byte(out, '!');
    }
    if ((wl->flags & SESSIONS_WINLINK_SILENCE) != 0) {
        buf_put_byte(out, '~');
    }
    if (s->has_current && s->current == idx) {
        buf_put_byte(out, '*');
    }
    if (s->last.len != 0 && s->last.items[0] == idx) {
        buf_put_byte(out, '-');
    }
    uint32_t ms;
    uint32_t mi;
    if (sessions_server_check_marked(core) && sessions_server_marked_winlink(core, &ms, &mi) && ms == session &&
        mi == idx) {
        buf_put_byte(out, 'M');
    }
    const struct sessions_tab *t = sessions_core_tab(core, wl->tab);
    if (t != nullptr && sessions_tab_zoomed(t)) {
        buf_put_byte(out, 'Z');
    }
}

bool sessions_tab_closing(const struct sessions_core *core, uint32_t tab) {
    const struct sessions_tab *t = sessions_core_tab(core, tab);
    if (t == nullptr || t->panes.len == 0) {
        return false;
    }
    for (size_t i = 0; i < t->panes.len; i++) {
        const struct sessions_pane *p = sessions_core_pane(core, t->panes.items[i]);
        if (p == nullptr || (p->flags & SESSIONS_PANE_CLOSING) == 0) {
            return false;
        }
    }
    return true;
}

// window_pane_choose_best: the most recently active.
static bool tab_choose_best(const struct sessions_core *core, const struct sessions_id_list *list, uint32_t *out) {
    if (list->len == 0) {
        return false;
    }
    uint32_t best = list->items[0];
    for (size_t i = 1; i < list->len; i++) {
        uint32_t next = list->items[i];
        if (sessions_core_pane(core, next)->active_point > sessions_core_pane(core, best)->active_point) {
            best = next;
        }
    }
    *out = best;
    return true;
}

static bool tab_overlaps(uint32_t start, uint32_t end, uint32_t lo, uint32_t hi) {
    return (start < lo && end > hi) || (start >= lo && start <= hi) || (end >= lo && end <= hi);
}

// The panes beside a pane: those of its tab (not it) whose full size offset matches.
enum tab_direction { TAB_UP, TAB_DOWN, TAB_LEFT, TAB_RIGHT };

static bool tab_pane_find(const struct sessions_core *core, const uint32_t *pane, enum tab_direction dir,
                          uint32_t *out) {
    if (pane == nullptr) {
        return false;
    }
    uint32_t p = *pane;
    const struct sessions_pane *wp = sessions_core_pane(core, p);
    if (wp == nullptr) {
        return false;
    }
    uint32_t tab = wp->tab;
    const struct sessions_tab *t = sessions_core_tab(core, tab);
    if (t == nullptr) {
        return false;
    }
    uint32_t xoff;
    uint32_t yoff;
    uint32_t sx;
    uint32_t sy;
    sessions_pane_full_size_offset(core, p, &xoff, &yoff, &sx, &sy);
    uint32_t edge = 0;
    uint32_t lo = 0;
    uint32_t hi = 0;
    if (dir == TAB_UP || dir == TAB_DOWN) {
        int64_t status = sessions_opts_tab_number(core, tab, STR("pane-border-status"));
        if (dir == TAB_UP) {
            edge = yoff;
            if (status == SESSIONS_PANE_STATUS_TOP) {
                if (edge == 1) {
                    edge = t->sy + 1;
                }
            } else if (status == SESSIONS_PANE_STATUS_BOTTOM) {
                if (edge == 0) {
                    edge = t->sy;
                }
            } else if (edge == 0) {
                edge = t->sy + 1;
            }
            lo = xoff;
            hi = xoff + sx;
        } else {
            edge = yoff + sy + 1;
            if (status == SESSIONS_PANE_STATUS_TOP) {
                if (edge >= t->sy) {
                    edge = 1;
                }
            } else if (status == SESSIONS_PANE_STATUS_BOTTOM) {
                if (edge >= t->sy - 1) {
                    edge = 0;
                }
            } else if (edge >= t->sy) {
                edge = 0;
            }
            // The C takes left and right from the pane itself here, not its full size.
            lo = wp->xoff;
            hi = wp->xoff + wp->sx;
        }
    } else if (dir == TAB_LEFT) {
        edge = xoff;
        if (edge == 0) {
            edge = t->sx + 1;
        }
        lo = yoff;
        hi = yoff + sy;
    } else {
        edge = xoff + sx + 1;
        if (edge >= t->sx) {
            edge = 0;
        }
        lo = wp->yoff;
        hi = wp->yoff + wp->sy;
    }

    struct sessions_id_list list = {0};
    for (size_t i = 0; i < t->panes.len; i++) {
        uint32_t n = t->panes.items[i];
        if (n == p) {
            continue;
        }
        uint32_t nx;
        uint32_t ny;
        uint32_t nsx;
        uint32_t nsy;
        sessions_pane_full_size_offset(core, n, &nx, &ny, &nsx, &nsy);
        bool beside = false;
        switch (dir) {
        case TAB_UP:
            beside = ny + nsy + 1 == edge && tab_overlaps(nx, nx + nsx - 1, lo, hi);
            break;
        case TAB_DOWN:
            beside = ny == edge && tab_overlaps(nx, nx + nsx - 1, lo, hi);
            break;
        case TAB_LEFT:
            beside = nx + nsx + 1 == edge && tab_overlaps(ny, ny + nsy - 1, lo, hi);
            break;
        case TAB_RIGHT:
            beside = nx == edge && tab_overlaps(ny, ny + nsy - 1, lo, hi);
            break;
        }
        if (beside) {
            sessions_id_list_push(core->a, &list, n);
        }
    }
    bool found = tab_choose_best(core, &list, out);
    sessions_id_list_drop(core->a, &list);
    return found;
}

bool sessions_tab_pane_find_up(const struct sessions_core *core, const uint32_t *pane, uint32_t *out) {
    return tab_pane_find(core, pane, TAB_UP, out);
}

bool sessions_tab_pane_find_down(const struct sessions_core *core, const uint32_t *pane, uint32_t *out) {
    return tab_pane_find(core, pane, TAB_DOWN, out);
}

bool sessions_tab_pane_find_left(const struct sessions_core *core, const uint32_t *pane, uint32_t *out) {
    return tab_pane_find(core, pane, TAB_LEFT, out);
}

bool sessions_tab_pane_find_right(const struct sessions_core *core, const uint32_t *pane, uint32_t *out) {
    return tab_pane_find(core, pane, TAB_RIGHT, out);
}

void sessions_tab_pane_stack_push(struct sessions_core *core, uint32_t tab, uint32_t pane) {
    sessions_tab_pane_stack_remove(core, tab, pane);
    struct sessions_pane *p = sessions_core_pane(core, pane);
    if (p == nullptr) {
        return;
    }
    p->flags |= SESSIONS_PANE_VISITED;
    struct sessions_tab *t = sessions_core_tab(core, tab);
    if (t != nullptr) {
        sessions_id_list_insert(core->a, &t->last_panes, 0, pane);
    }
}

void sessions_tab_pane_stack_remove(struct sessions_core *core, uint32_t tab, uint32_t pane) {
    struct sessions_pane *p = sessions_core_pane(core, pane);
    if (p == nullptr) {
        return;
    }
    if ((p->flags & SESSIONS_PANE_VISITED) != 0) {
        p->flags &= ~SESSIONS_PANE_VISITED;
        struct sessions_tab *t = sessions_core_tab(core, tab);
        if (t != nullptr) {
            sessions_id_list_remove(&t->last_panes, pane);
        }
    }
}

void sessions_tab_set_fill_character(struct sessions_core *core, uint32_t tab) {
    str value = sessions_opts_tab_string(core, tab, STR("fill-character"));
    bool fill = value.len != 0 && vt_utf8_isvalid(value) && vt_utf8_cstrwidth(value) == 1;
    struct sessions_tab *t = sessions_core_tab(core, tab);
    if (t == nullptr) {
        return;
    }
    buf_clear(&t->fill_character);
    t->has_fill_character = fill;
    if (fill) {
        buf_put(&t->fill_character, value);
    }
}
