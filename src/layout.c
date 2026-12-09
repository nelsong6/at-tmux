// Layouts (layout.c): the tree of cells a tab divides into, kept as an arena per tab.
//
// From tmux's layout.c:
// Copyright (c) 2009 Nicholas Marriott <nicholas.marriott@gmail.com>
// Copyright (c) 2016 Stephen Kent <smkent@smkent.net>
// ISC licence: see COPYING.
#include "sessions/layout.h"

#include "sessions/core.h"
#include "sessions/notify.h"
#include "sessions/objects.h"
#include "sessions/server.h"

// --- The arena ----------------------------------------------------------------------------------

void sessions_layout_init(struct sessions_layout *l, struct allocator *a) {
    *l = (struct sessions_layout){.a = a, .root = SESSIONS_NO_CELL, .saved_root = SESSIONS_NO_CELL};
}

static void layout_cell_drop_children(struct sessions_layout *l, struct sessions_layout_cell *c) {
    if (c->cells_cap != 0) {
        ALLOC_DROP(l->a, c->cells, c->cells_cap);
    }
    c->cells = nullptr;
    c->ncells = 0;
    c->cells_cap = 0;
}

void sessions_layout_drop(struct sessions_layout *l) {
    for (size_t i = 0; i < l->len; i++) {
        layout_cell_drop_children(l, &l->cells[i]);
    }
    if (l->cap != 0) {
        ALLOC_DROP(l->a, l->cells, l->cap);
    }
    if (l->free_cap != 0) {
        ALLOC_DROP(l->a, l->free, l->free_cap);
    }
    sessions_layout_init(l, l->a);
}

sessions_cell_id sessions_layout_create(struct sessions_layout *l, sessions_cell_id parent) {
    struct sessions_layout_cell cell = {
        .used = true,
        .kind = SESSIONS_LAYOUT_PANE,
        .parent = parent,
        .sx = UINT32_MAX,
        .sy = UINT32_MAX,
        .xoff = UINT32_MAX,
        .yoff = UINT32_MAX,
    };
    if (l->nfree != 0) {
        l->nfree--;
        sessions_cell_id id = l->free[l->nfree];
        l->cells[id] = cell;
        return id;
    }
    if (l->len == l->cap) {
        size_t cap = l->cap == 0 ? 8 : l->cap * 2;
        l->cells = l->cap == 0 ? ALLOC(l->a, struct sessions_layout_cell, cap)
                               : ALLOC_RESIZE(l->a, l->cells, l->cap, cap);
        l->cap = cap;
    }
    l->cells[l->len] = cell;
    l->len++;
    return l->len - 1;
}

struct sessions_layout_cell *sessions_layout_get(const struct sessions_layout *l, sessions_cell_id id) {
    if (!sessions_layout_exists(l, id)) {
        fault("a freed layout cell");
    }
    return &l->cells[id];
}

bool sessions_layout_exists(const struct sessions_layout *l, sessions_cell_id id) {
    return id < l->len && l->cells[id].used;
}

void sessions_layout_free_cell_of(struct sessions_layout *l, sessions_cell_id id, struct sessions_id_list *panes) {
    struct sessions_layout_cell *c = sessions_layout_get(l, id);
    c->used = false;
    if (l->nfree == l->free_cap) {
        size_t cap = l->free_cap == 0 ? 8 : l->free_cap * 2;
        l->free = l->free_cap == 0 ? ALLOC(l->a, sessions_cell_id, cap)
                                   : ALLOC_RESIZE(l->a, l->free, l->free_cap, cap);
        l->free_cap = cap;
    }
    l->free[l->nfree] = id;
    l->nfree++;
    switch (c->kind) {
    case SESSIONS_LAYOUT_LEFTRIGHT:
    case SESSIONS_LAYOUT_TOPBOTTOM:
        for (size_t i = 0; i < l->cells[id].ncells; i++) {
            sessions_layout_free_cell_of(l, l->cells[id].cells[i], panes);
        }
        break;
    case SESSIONS_LAYOUT_PANE:
        if (c->has_pane && panes != nullptr) {
            sessions_id_list_push(l->a, panes, c->pane);
        }
        break;
    }
    layout_cell_drop_children(l, &l->cells[id]);
}

sessions_cell_id sessions_layout_first(const struct sessions_layout *l, sessions_cell_id id) {
    const struct sessions_layout_cell *c = sessions_layout_get(l, id);
    return c->ncells == 0 ? SESSIONS_NO_CELL : c->cells[0];
}

sessions_cell_id sessions_layout_last(const struct sessions_layout *l, sessions_cell_id id) {
    const struct sessions_layout_cell *c = sessions_layout_get(l, id);
    return c->ncells == 0 ? SESSIONS_NO_CELL : c->cells[c->ncells - 1];
}

// The cell's parent and its place among the parent's cells; false at the root.
static bool layout_position(const struct sessions_layout *l, sessions_cell_id id, sessions_cell_id *parent,
                            size_t *at) {
    sessions_cell_id p = sessions_layout_get(l, id)->parent;
    if (p == SESSIONS_NO_CELL) {
        return false;
    }
    const struct sessions_layout_cell *pc = sessions_layout_get(l, p);
    for (size_t i = 0; i < pc->ncells; i++) {
        if (pc->cells[i] == id) {
            *parent = p;
            *at = i;
            return true;
        }
    }
    return false;
}

sessions_cell_id sessions_layout_next(const struct sessions_layout *l, sessions_cell_id id) {
    sessions_cell_id parent;
    size_t at;
    if (!layout_position(l, id, &parent, &at)) {
        return SESSIONS_NO_CELL;
    }
    const struct sessions_layout_cell *pc = sessions_layout_get(l, parent);
    return at + 1 < pc->ncells ? pc->cells[at + 1] : SESSIONS_NO_CELL;
}

sessions_cell_id sessions_layout_prev(const struct sessions_layout *l, sessions_cell_id id) {
    sessions_cell_id parent;
    size_t at;
    if (!layout_position(l, id, &parent, &at) || at == 0) {
        return SESSIONS_NO_CELL;
    }
    return sessions_layout_get(l, parent)->cells[at - 1];
}

void sessions_layout_insert(struct sessions_layout *l, sessions_cell_id parent, size_t at, sessions_cell_id child) {
    struct sessions_layout_cell *c = sessions_layout_get(l, parent);
    if (c->ncells == c->cells_cap) {
        size_t cap = c->cells_cap == 0 ? 4 : c->cells_cap * 2;
        c->cells = c->cells_cap == 0 ? ALLOC(l->a, sessions_cell_id, cap)
                                     : ALLOC_RESIZE(l->a, c->cells, c->cells_cap, cap);
        c->cells_cap = cap;
    }
    for (size_t i = c->ncells; i > at; i--) {
        c->cells[i] = c->cells[i - 1];
    }
    c->cells[at] = child;
    c->ncells++;
}

void sessions_layout_append(struct sessions_layout *l, sessions_cell_id parent, sessions_cell_id child) {
    sessions_layout_insert(l, parent, sessions_layout_get(l, parent)->ncells, child);
}

// The child leaves its parent's cells.
static void layout_remove_child(struct sessions_layout *l, sessions_cell_id parent, sessions_cell_id child) {
    struct sessions_layout_cell *c = sessions_layout_get(l, parent);
    size_t out = 0;
    for (size_t i = 0; i < c->ncells; i++) {
        if (c->cells[i] != child) {
            c->cells[out] = c->cells[i];
            out++;
        }
    }
    c->ncells = out;
}

// TAILQ_REPLACE in old's parent: new takes its place.
static void layout_replace_child(struct sessions_layout *l, sessions_cell_id parent, sessions_cell_id old,
                                 sessions_cell_id new) {
    struct sessions_layout_cell *c = sessions_layout_get(l, parent);
    for (size_t i = 0; i < c->ncells; i++) {
        if (c->cells[i] == old) {
            c->cells[i] = new;
            return;
        }
    }
}

// --- layout.c ----------------------------------------------------------------------------------

// u_int plus int, wrapping as C's arithmetic does.
static uint32_t layout_add(uint32_t v, int32_t change) {
    return v + (uint32_t)change;
}

static struct sessions_layout *layout_of(const struct sessions_core *core, uint32_t tab) {
    struct sessions_tab *t = sessions_core_tab(core, tab);
    if (t == nullptr) {
        fault("a tab's layout: no tab @%u", tab);
    }
    return &t->layout;
}

static struct sessions_layout_cell *layout_cell(const struct sessions_core *core, uint32_t tab, sessions_cell_id lc) {
    return sessions_layout_get(layout_of(core, tab), lc);
}

void sessions_layout_free_cell(struct sessions_core *core, uint32_t tab, sessions_cell_id lc) {
    struct sessions_id_list freed = {0};
    struct sessions_layout *l = layout_of(core, tab);
    sessions_layout_free_cell_of(l, lc, &freed);
    for (size_t i = 0; i < freed.len; i++) {
        struct sessions_pane *wp = sessions_core_pane(core, freed.items[i]);
        if (wp != nullptr) {
            wp->layout_cell = SESSIONS_NO_CELL;
        }
    }
    sessions_id_list_drop(l->a, &freed);
}

void sessions_layout_print_cell(const struct sessions_core *core, uint32_t tab, sessions_cell_id lc, str hdr,
                                size_t n) {
    const struct sessions_layout_cell *c = layout_cell(core, tab, lc);
    const char *kind = "WINDOWPANE";
    switch (c->kind) {
    case SESSIONS_LAYOUT_LEFTRIGHT:
        kind = "LEFTRIGHT";
        break;
    case SESSIONS_LAYOUT_TOPBOTTOM:
        kind = "TOPBOTTOM";
        break;
    case SESSIONS_LAYOUT_PANE:
        break;
    }
    // As Rust's Debug printed the parent and pane: Some(3), Some(PaneId(3)), None.
    struct buf parent;
    struct buf wp;
    buf_init(&parent, core->a);
    buf_init(&wp, core->a);
    if (c->parent == SESSIONS_NO_CELL) {
        buf_put(&parent, STR("None"));
    } else {
        buf_format(&parent, "Some(%zu)", c->parent);
    }
    if (c->has_pane) {
        buf_format(&wp, "Some(PaneId(%u))", c->pane);
    } else {
        buf_put(&wp, STR("None"));
    }
    str ps = buf_str(&parent);
    str ws = buf_str(&wp);
    sessions_log_debug("%.*s:%*s%zu type %s [parent %.*s] wp=%.*s [%u,%u %ux%u]", (int)hdr.len, hdr.ptr, (int)n, " ",
                       lc, kind, (int)ps.len, ps.ptr, (int)ws.len, ws.ptr, c->xoff, c->yoff, c->sx, c->sy);
    buf_drop(&parent);
    buf_drop(&wp);
    if (c->kind != SESSIONS_LAYOUT_PANE) {
        struct sessions_layout *l = layout_of(core, tab);
        for (size_t i = 0; i < l->cells[lc].ncells; i++) {
            sessions_layout_print_cell(core, tab, l->cells[lc].cells[i], hdr, n + 1);
        }
    }
}

sessions_cell_id sessions_layout_search_by_border(const struct sessions_core *core, uint32_t tab, sessions_cell_id lc,
                                                  uint32_t x, uint32_t y) {
    const struct sessions_layout *l = layout_of(core, tab);
    const struct sessions_layout_cell *parent = sessions_layout_get(l, lc);
    sessions_cell_id last = SESSIONS_NO_CELL;
    for (size_t i = 0; i < parent->ncells; i++) {
        sessions_cell_id child = parent->cells[i];
        const struct sessions_layout_cell *c = sessions_layout_get(l, child);
        if (x >= c->xoff && x < c->xoff + c->sx && y >= c->yoff && y < c->yoff + c->sy) {
            return sessions_layout_search_by_border(core, tab, child, x, y);
        }
        if (last == SESSIONS_NO_CELL) {
            last = child;
            continue;
        }
        const struct sessions_layout_cell *lc2 = sessions_layout_get(l, last);
        switch (parent->kind) {
        case SESSIONS_LAYOUT_LEFTRIGHT:
            if (x < c->xoff && x >= lc2->xoff + lc2->sx) {
                return last;
            }
            break;
        case SESSIONS_LAYOUT_TOPBOTTOM:
            if (y < c->yoff && y >= lc2->yoff + lc2->sy) {
                return last;
            }
            break;
        case SESSIONS_LAYOUT_PANE:
            break;
        }
        last = child;
    }
    return SESSIONS_NO_CELL;
}

void sessions_layout_set_size(struct sessions_core *core, uint32_t tab, sessions_cell_id lc, uint32_t sx, uint32_t sy,
                              uint32_t xoff, uint32_t yoff) {
    struct sessions_layout_cell *c = layout_cell(core, tab, lc);
    c->sx = sx;
    c->sy = sy;
    c->xoff = xoff;
    c->yoff = yoff;
}

void sessions_layout_make_leaf(struct sessions_core *core, uint32_t tab, sessions_cell_id lc, uint32_t pane) {
    struct sessions_layout_cell *c = layout_cell(core, tab, lc);
    c->kind = SESSIONS_LAYOUT_PANE;
    c->ncells = 0;
    c->has_pane = true;
    c->pane = pane;
    struct sessions_pane *wp = sessions_core_pane(core, pane);
    if (wp != nullptr) {
        wp->layout_cell = lc;
    }
}

void sessions_layout_make_node(struct sessions_core *core, uint32_t tab, sessions_cell_id lc,
                               enum sessions_layout_type kind) {
    if (kind == SESSIONS_LAYOUT_PANE) {
        sessions_log_fatalx(STR("bad layout type"));
    }
    struct sessions_layout_cell *c = layout_cell(core, tab, lc);
    c->kind = kind;
    c->ncells = 0;
    if (c->has_pane) {
        c->has_pane = false;
        struct sessions_pane *wp = sessions_core_pane(core, c->pane);
        if (wp != nullptr) {
            wp->layout_cell = SESSIONS_NO_CELL;
        }
    }
}

static void layout_fix_offsets1(struct sessions_layout *l, sessions_cell_id lc) {
    const struct sessions_layout_cell *c = sessions_layout_get(l, lc);
    if (c->kind == SESSIONS_LAYOUT_LEFTRIGHT) {
        uint32_t xoff = c->xoff;
        for (size_t i = 0; i < l->cells[lc].ncells; i++) {
            sessions_cell_id child = l->cells[lc].cells[i];
            struct sessions_layout_cell *cc = sessions_layout_get(l, child);
            cc->xoff = xoff;
            cc->yoff = l->cells[lc].yoff;
            if (cc->kind != SESSIONS_LAYOUT_PANE) {
                layout_fix_offsets1(l, child);
            }
            xoff = xoff + l->cells[child].sx + 1;
        }
    } else {
        uint32_t yoff = c->yoff;
        for (size_t i = 0; i < l->cells[lc].ncells; i++) {
            sessions_cell_id child = l->cells[lc].cells[i];
            struct sessions_layout_cell *cc = sessions_layout_get(l, child);
            cc->xoff = l->cells[lc].xoff;
            cc->yoff = yoff;
            if (cc->kind != SESSIONS_LAYOUT_PANE) {
                layout_fix_offsets1(l, child);
            }
            yoff = yoff + l->cells[child].sy + 1;
        }
    }
}

void sessions_layout_fix_offsets(struct sessions_core *core, uint32_t tab) {
    struct sessions_layout *l = layout_of(core, tab);
    if (l->root == SESSIONS_NO_CELL) {
        return;
    }
    struct sessions_layout_cell *c = sessions_layout_get(l, l->root);
    c->xoff = 0;
    c->yoff = 0;
    layout_fix_offsets1(l, l->root);
}

static bool layout_cell_is_top(const struct sessions_layout *l, sessions_cell_id lc) {
    while (lc != l->root) {
        sessions_cell_id next = sessions_layout_get(l, lc)->parent;
        if (next == SESSIONS_NO_CELL) {
            break;
        }
        if (sessions_layout_get(l, next)->kind == SESSIONS_LAYOUT_TOPBOTTOM && sessions_layout_first(l, next) != lc) {
            return false;
        }
        lc = next;
    }
    return true;
}

static bool layout_cell_is_bottom(const struct sessions_layout *l, sessions_cell_id lc) {
    while (lc != l->root) {
        sessions_cell_id next = sessions_layout_get(l, lc)->parent;
        if (next == SESSIONS_NO_CELL) {
            break;
        }
        if (sessions_layout_get(l, next)->kind == SESSIONS_LAYOUT_TOPBOTTOM && sessions_layout_last(l, next) != lc) {
            return false;
        }
        lc = next;
    }
    return true;
}

// layout_add_horizontal_border: the topmost or bottom panes give a line to the pane status.
static bool layout_add_horizontal_border(const struct sessions_layout *l, sessions_cell_id lc, int64_t status) {
    if (status == SESSIONS_PANE_STATUS_TOP) {
        return layout_cell_is_top(l, lc);
    }
    if (status == SESSIONS_PANE_STATUS_BOTTOM) {
        return layout_cell_is_bottom(l, lc);
    }
    return false;
}

void sessions_layout_fix_panes(struct sessions_core *core, uint32_t tab, const uint32_t *skip) {
    const struct sessions_tab *w = sessions_core_tab(core, tab);
    if (w == nullptr) {
        return;
    }
    int64_t status = sessions_opts_tab_number(core, tab, STR("pane-border-status"));
    int64_t scrollbars = sessions_opts_tab_number(core, tab, STR("pane-scrollbars"));
    int64_t sb_pos = sessions_opts_tab_number(core, tab, STR("pane-scrollbars-position"));
    struct sessions_id_list panes = sessions_id_list_copy(core->a, &w->panes);
    for (size_t i = 0; i < panes.len; i++) {
        uint32_t p = panes.items[i];
        const struct sessions_pane *wp0 = sessions_core_pane(core, p);
        if (wp0 == nullptr || wp0->layout_cell == SESSIONS_NO_CELL) {
            continue;
        }
        if (skip != nullptr && *skip == p) {
            continue;
        }
        sessions_cell_id lc = wp0->layout_cell;
        const struct sessions_layout *l = layout_of(core, tab);
        const struct sessions_layout_cell *c = sessions_layout_get(l, lc);
        uint32_t xoff = c->xoff;
        uint32_t yoff = c->yoff;
        uint32_t sx = c->sx;
        uint32_t sy = c->sy;
        if (layout_add_horizontal_border(l, lc, status)) {
            if (status == SESSIONS_PANE_STATUS_TOP) {
                yoff = yoff + 1;
            }
            sy = sy - 1;
        }
        bool show = sessions_pane_show_scrollbar(core, p, scrollbars);
        struct sessions_pane *wp = sessions_core_pane(core, p);
        if (show) {
            int32_t sb_w = wp->scrollbar_style.width < 1 ? 1 : wp->scrollbar_style.width;
            int32_t sb_pad = wp->scrollbar_style.pad < 0 ? 0 : wp->scrollbar_style.pad;
            int32_t min = (int32_t)SESSIONS_PANE_MINIMUM;
            if (sb_pos == SESSIONS_PANE_SCROLLBARS_LEFT) {
                if ((int32_t)sx - sb_w < min) {
                    xoff = layout_add(xoff, (int32_t)sx - min);
                    sx = SESSIONS_PANE_MINIMUM;
                } else {
                    sx = layout_add(sx, -sb_w - sb_pad);
                    xoff = layout_add(xoff, sb_w + sb_pad);
                }
            } else if ((int32_t)sx - sb_w - sb_pad < min) {
                sx = SESSIONS_PANE_MINIMUM;
            } else {
                sx = layout_add(sx, -sb_w - sb_pad);
            }
            wp->flags |= SESSIONS_PANE_REDRAWSCROLLBAR;
        }
        wp->xoff = xoff;
        wp->yoff = yoff;
        sessions_pane_resize(core, p, sx, sy);
    }
    sessions_id_list_drop(core->a, &panes);
}

uint32_t sessions_layout_count_cells(const struct sessions_layout *l, sessions_cell_id lc) {
    const struct sessions_layout_cell *c = sessions_layout_get(l, lc);
    switch (c->kind) {
    case SESSIONS_LAYOUT_PANE:
        return 1;
    case SESSIONS_LAYOUT_LEFTRIGHT:
    case SESSIONS_LAYOUT_TOPBOTTOM:
        break;
    }
    uint32_t n = 0;
    for (size_t i = 0; i < c->ncells; i++) {
        n += sessions_layout_count_cells(l, c->cells[i]);
    }
    return n;
}

// layout_resize_check: how much a cell can give up in a direction.
static uint32_t layout_resize_check(const struct sessions_core *core, uint32_t tab, const struct sessions_layout *l,
                                    sessions_cell_id lc, enum sessions_layout_type kind) {
    int64_t status = sessions_opts_tab_number(core, tab, STR("pane-border-status"));
    int64_t scrollbars = sessions_opts_tab_number(core, tab, STR("pane-scrollbars"));
    int32_t sb_width = 1;
    int32_t sb_pad = 0;
    const struct sessions_tab *w = sessions_core_tab(core, tab);
    if (w != nullptr && w->has_active) {
        const struct sessions_pane *wp = sessions_core_pane(core, w->active);
        if (wp != nullptr) {
            sb_width = wp->scrollbar_style.width;
            sb_pad = wp->scrollbar_style.pad;
        }
    }
    const struct sessions_layout_cell *c = sessions_layout_get(l, lc);
    if (c->kind == SESSIONS_LAYOUT_PANE) {
        uint32_t available;
        uint32_t minimum;
        if (kind == SESSIONS_LAYOUT_LEFTRIGHT) {
            available = c->sx;
            minimum = scrollbars != 0 ? layout_add(SESSIONS_PANE_MINIMUM, sb_width + sb_pad) : SESSIONS_PANE_MINIMUM;
        } else {
            available = c->sy;
            minimum = layout_add_horizontal_border(l, lc, status) ? SESSIONS_PANE_MINIMUM + 1 : SESSIONS_PANE_MINIMUM;
        }
        return available > minimum ? available - minimum : 0;
    }
    if (c->kind == kind) {
        uint32_t sum = 0;
        for (size_t i = 0; i < c->ncells; i++) {
            sum += layout_resize_check(core, tab, l, c->cells[i], kind);
        }
        return sum;
    }
    uint32_t min = UINT32_MAX;
    for (size_t i = 0; i < c->ncells; i++) {
        uint32_t v = layout_resize_check(core, tab, l, c->cells[i], kind);
        if (v < min) {
            min = v;
        }
    }
    return min;
}

static uint32_t layout_check_cell(const struct sessions_core *core, uint32_t tab, sessions_cell_id lc,
                                  enum sessions_layout_type kind) {
    return layout_resize_check(core, tab, layout_of(core, tab), lc, kind);
}

void sessions_layout_resize_adjust(struct sessions_core *core, uint32_t tab, sessions_cell_id lc,
                                   enum sessions_layout_type kind, int32_t change) {
    struct sessions_layout_cell *c = layout_cell(core, tab, lc);
    if (kind == SESSIONS_LAYOUT_LEFTRIGHT) {
        c->sx = layout_add(c->sx, change);
    } else {
        c->sy = layout_add(c->sy, change);
    }
    struct sessions_layout *l = layout_of(core, tab);
    if (l->cells[lc].kind != kind) {
        for (size_t i = 0; i < l->cells[lc].ncells; i++) {
            sessions_layout_resize_adjust(core, tab, l->cells[lc].cells[i], kind, change);
        }
        return;
    }
    // Same direction: each child by one in turn until done.
    while (change != 0) {
        for (size_t i = 0; i < l->cells[lc].ncells; i++) {
            if (change == 0) {
                break;
            }
            sessions_cell_id child = l->cells[lc].cells[i];
            if (change > 0) {
                sessions_layout_resize_adjust(core, tab, child, kind, 1);
                change--;
                continue;
            }
            if (layout_check_cell(core, tab, child, kind) > 0) {
                sessions_layout_resize_adjust(core, tab, child, kind, -1);
                change++;
            }
        }
    }
}

void sessions_layout_destroy_cell(struct sessions_core *core, uint32_t tab, sessions_cell_id lc,
                                  sessions_cell_id *root) {
    sessions_cell_id parent = layout_cell(core, tab, lc)->parent;
    if (parent == SESSIONS_NO_CELL) {
        sessions_layout_free_cell(core, tab, lc);
        *root = SESSIONS_NO_CELL;
        return;
    }
    struct sessions_layout *l = layout_of(core, tab);
    sessions_cell_id other = sessions_layout_first(l, parent) == lc ? sessions_layout_next(l, lc)
                                                                     : sessions_layout_prev(l, lc);
    enum sessions_layout_type pkind = l->cells[parent].kind;
    uint32_t lsx = l->cells[lc].sx;
    uint32_t lsy = l->cells[lc].sy;
    if (other != SESSIONS_NO_CELL) {
        if (pkind == SESSIONS_LAYOUT_LEFTRIGHT) {
            sessions_layout_resize_adjust(core, tab, other, pkind, (int32_t)(lsx + 1));
        } else {
            sessions_layout_resize_adjust(core, tab, other, pkind, (int32_t)(lsy + 1));
        }
    }

    layout_remove_child(l, parent, lc);
    sessions_layout_free_cell(core, tab, lc);

    // A parent with one cell left is replaced by that cell.
    if (l->cells[parent].ncells == 1) {
        sessions_cell_id only = l->cells[parent].cells[0];
        sessions_cell_id grand = l->cells[parent].parent;
        l->cells[parent].ncells = 0;
        l->cells[only].parent = grand;
        if (grand == SESSIONS_NO_CELL) {
            l->cells[only].xoff = 0;
            l->cells[only].yoff = 0;
            *root = only;
        } else {
            layout_replace_child(l, grand, parent, only);
        }
        sessions_layout_free_cell(core, tab, parent);
    }
}

void sessions_layout_init_pane(struct sessions_core *core, uint32_t tab, uint32_t pane) {
    const struct sessions_tab *t = sessions_core_tab(core, tab);
    uint32_t sx = t->sx;
    uint32_t sy = t->sy;
    struct sessions_layout *l = layout_of(core, tab);
    sessions_cell_id lc = sessions_layout_create(l, SESSIONS_NO_CELL);
    l->root = lc;
    sessions_layout_set_size(core, tab, lc, sx, sy, 0, 0);
    sessions_layout_make_leaf(core, tab, lc, pane);
    sessions_layout_fix_panes(core, tab, nullptr);
}

void sessions_layout_free(struct sessions_core *core, uint32_t tab) {
    sessions_cell_id root = layout_of(core, tab)->root;
    if (root != SESSIONS_NO_CELL) {
        sessions_layout_free_cell(core, tab, root);
    }
}

void sessions_layout_resize(struct sessions_core *core, uint32_t tab, uint32_t sx, uint32_t sy) {
    sessions_cell_id lc = layout_of(core, tab)->root;
    if (lc == SESSIONS_NO_CELL) {
        return;
    }
    int32_t xchange = (int32_t)(sx - layout_cell(core, tab, lc)->sx);
    int32_t xlimit = (int32_t)layout_check_cell(core, tab, lc, SESSIONS_LAYOUT_LEFTRIGHT);
    if (xchange < 0 && xchange < -xlimit) {
        xchange = -xlimit;
    }
    if (xlimit == 0) {
        uint32_t csx = layout_cell(core, tab, lc)->sx;
        xchange = sx <= csx ? 0 : (int32_t)(sx - csx);
    }
    if (xchange != 0) {
        sessions_layout_resize_adjust(core, tab, lc, SESSIONS_LAYOUT_LEFTRIGHT, xchange);
    }

    int32_t ychange = (int32_t)(sy - layout_cell(core, tab, lc)->sy);
    int32_t ylimit = (int32_t)layout_check_cell(core, tab, lc, SESSIONS_LAYOUT_TOPBOTTOM);
    if (ychange < 0 && ychange < -ylimit) {
        ychange = -ylimit;
    }
    if (ylimit == 0) {
        uint32_t csy = layout_cell(core, tab, lc)->sy;
        ychange = sy <= csy ? 0 : (int32_t)(sy - csy);
    }
    if (ychange != 0) {
        sessions_layout_resize_adjust(core, tab, lc, SESSIONS_LAYOUT_TOPBOTTOM, ychange);
    }

    sessions_layout_fix_offsets(core, tab);
    sessions_layout_fix_panes(core, tab, nullptr);
}

// The pane's cell's nearest ancestor of kind: *child is the ancestor's child on the way.
static bool layout_parent_of_type(const struct sessions_layout *l, sessions_cell_id lc, enum sessions_layout_type kind,
                                  sessions_cell_id *child, sessions_cell_id *ancestor) {
    sessions_cell_id parent = sessions_layout_get(l, lc)->parent;
    while (parent != SESSIONS_NO_CELL) {
        if (sessions_layout_get(l, parent)->kind == kind) {
            *child = lc;
            *ancestor = parent;
            return true;
        }
        lc = parent;
        parent = sessions_layout_get(l, lc)->parent;
    }
    return false;
}

void sessions_layout_resize_pane_to(struct sessions_core *core, uint32_t pane, enum sessions_layout_type kind,
                                    uint32_t new_size) {
    const struct sessions_pane *wp = sessions_core_pane(core, pane);
    if (wp == nullptr || wp->layout_cell == SESSIONS_NO_CELL) {
        return;
    }
    uint32_t tab = wp->tab;
    const struct sessions_layout *l = layout_of(core, tab);
    sessions_cell_id lc;
    sessions_cell_id parent;
    if (!layout_parent_of_type(l, wp->layout_cell, kind, &lc, &parent)) {
        return;
    }
    uint32_t size = kind == SESSIONS_LAYOUT_LEFTRIGHT ? l->cells[lc].sx : l->cells[lc].sy;
    int32_t change = sessions_layout_last(l, parent) == lc ? (int32_t)(size - new_size) : (int32_t)(new_size - size);
    sessions_layout_resize_pane(core, pane, kind, change, true);
}

// layout_resize_pane_grow: take from the first cell after (or with opposite, before) that can give.
static int32_t layout_resize_pane_grow(struct sessions_core *core, uint32_t tab, sessions_cell_id lc,
                                       enum sessions_layout_type kind, int32_t needed, bool opposite) {
    uint32_t size = 0;
    sessions_cell_id remove = sessions_layout_next(layout_of(core, tab), lc);
    while (remove != SESSIONS_NO_CELL) {
        size = layout_check_cell(core, tab, remove, kind);
        if (size > 0) {
            break;
        }
        remove = sessions_layout_next(layout_of(core, tab), remove);
    }
    if (opposite && remove == SESSIONS_NO_CELL) {
        remove = sessions_layout_prev(layout_of(core, tab), lc);
        while (remove != SESSIONS_NO_CELL) {
            size = layout_check_cell(core, tab, remove, kind);
            if (size > 0) {
                break;
            }
            remove = sessions_layout_prev(layout_of(core, tab), remove);
        }
    }
    if (remove == SESSIONS_NO_CELL) {
        return 0;
    }
    if (size > (uint32_t)needed) {
        size = (uint32_t)needed;
    }
    sessions_layout_resize_adjust(core, tab, lc, kind, (int32_t)size);
    sessions_layout_resize_adjust(core, tab, remove, kind, -(int32_t)size);
    return (int32_t)size;
}

// layout_resize_pane_shrink: give from this cell or the first before it that can, to the one after.
static int32_t layout_resize_pane_shrink(struct sessions_core *core, uint32_t tab, sessions_cell_id lc,
                                         enum sessions_layout_type kind, int32_t needed) {
    sessions_cell_id remove = lc;
    uint32_t size = 0;
    while (remove != SESSIONS_NO_CELL) {
        size = layout_check_cell(core, tab, remove, kind);
        if (size != 0) {
            break;
        }
        remove = sessions_layout_prev(layout_of(core, tab), remove);
    }
    if (remove == SESSIONS_NO_CELL) {
        return 0;
    }
    sessions_cell_id addc = sessions_layout_next(layout_of(core, tab), lc);
    if (addc == SESSIONS_NO_CELL) {
        return 0;
    }
    if (size > (uint32_t)-needed) {
        size = (uint32_t)-needed;
    }
    sessions_layout_resize_adjust(core, tab, addc, kind, (int32_t)size);
    sessions_layout_resize_adjust(core, tab, remove, kind, -(int32_t)size);
    return (int32_t)size;
}

void sessions_layout_resize_layout(struct sessions_core *core, uint32_t tab, sessions_cell_id lc,
                                   enum sessions_layout_type kind, int32_t change, bool opposite) {
    int32_t needed = change;
    while (needed != 0) {
        int32_t size;
        if (change > 0) {
            size = layout_resize_pane_grow(core, tab, lc, kind, needed, opposite);
            needed -= size;
        } else {
            size = layout_resize_pane_shrink(core, tab, lc, kind, needed);
            needed += size;
        }
        if (size == 0) {
            break;
        }
    }
    sessions_layout_fix_offsets(core, tab);
    sessions_layout_fix_panes(core, tab, nullptr);
    sessions_notify_tab(core, "window-layout-changed", tab);
}

void sessions_layout_resize_pane(struct sessions_core *core, uint32_t pane, enum sessions_layout_type kind,
                                 int32_t change, bool opposite) {
    const struct sessions_pane *wp = sessions_core_pane(core, pane);
    if (wp == nullptr || wp->layout_cell == SESSIONS_NO_CELL) {
        return;
    }
    uint32_t tab = wp->tab;
    const struct sessions_layout *l = layout_of(core, tab);
    sessions_cell_id lc;
    sessions_cell_id parent;
    if (!layout_parent_of_type(l, wp->layout_cell, kind, &lc, &parent)) {
        return;
    }
    if (sessions_layout_last(l, parent) == lc) {
        lc = sessions_layout_prev(l, lc);
        if (lc == SESSIONS_NO_CELL) {
            return;
        }
    }
    sessions_layout_resize_layout(core, tab, lc, kind, change, opposite);
}

void sessions_layout_assign_pane(struct sessions_core *core, uint32_t tab, sessions_cell_id lc, uint32_t pane,
                                 bool do_not_resize) {
    sessions_layout_make_leaf(core, tab, lc, pane);
    sessions_layout_fix_panes(core, tab, do_not_resize ? &pane : nullptr);
}

// layout_new_pane_size: a cell's share of a resized parent, in proportion to its old size.
static uint32_t layout_new_pane_size(const struct sessions_core *core, uint32_t tab, uint32_t previous,
                                     sessions_cell_id lc, enum sessions_layout_type kind, uint32_t size,
                                     uint32_t count_left, uint32_t size_left) {
    if (count_left == 1) {
        return size_left;
    }
    uint32_t available = layout_check_cell(core, tab, lc, kind);
    const struct sessions_layout_cell *c = layout_cell(core, tab, lc);
    uint32_t min = (SESSIONS_PANE_MINIMUM + 1) * (count_left - 1);
    uint64_t divisor = previous < 1 ? 1 : previous;
    uint32_t new_size;
    if (kind == SESSIONS_LAYOUT_LEFTRIGHT) {
        if (c->sx - available > min) {
            min = c->sx - available;
        }
        new_size = (uint32_t)(((uint64_t)c->sx * size) / divisor);
    } else {
        if (c->sy - available > min) {
            min = c->sy - available;
        }
        new_size = (uint32_t)(((uint64_t)c->sy * size) / divisor);
    }
    uint32_t max = size_left - min;
    if (new_size > max) {
        new_size = max;
    }
    if (new_size < SESSIONS_PANE_MINIMUM) {
        new_size = SESSIONS_PANE_MINIMUM;
    }
    return new_size;
}

// layout_set_size_check: whether a cell and its children fit size.
static bool layout_set_size_check(const struct sessions_core *core, uint32_t tab, sessions_cell_id lc,
                                  enum sessions_layout_type kind, int32_t size) {
    const struct sessions_layout *l = layout_of(core, tab);
    const struct sessions_layout_cell *c = sessions_layout_get(l, lc);
    if (c->kind == SESSIONS_LAYOUT_PANE) {
        return size >= (int32_t)SESSIONS_PANE_MINIMUM;
    }
    uint32_t available = (uint32_t)size;
    uint32_t count = (uint32_t)c->ncells;
    if (c->kind == kind) {
        if (available < count * 2 - 1) {
            return false;
        }
        uint32_t previous = kind == SESSIONS_LAYOUT_LEFTRIGHT ? c->sx : c->sy;
        for (uint32_t idx = 0; idx < count; idx++) {
            sessions_cell_id child = l->cells[lc].cells[idx];
            uint32_t new_size =
                layout_new_pane_size(core, tab, previous, child, kind, (uint32_t)size, count - idx, available);
            if (idx == count - 1) {
                if (new_size > available) {
                    return false;
                }
                available -= new_size;
            } else {
                if (new_size + 1 > available) {
                    return false;
                }
                available -= new_size + 1;
            }
            if (!layout_set_size_check(core, tab, child, kind, (int32_t)new_size)) {
                return false;
            }
        }
    } else {
        for (size_t i = 0; i < c->ncells; i++) {
            sessions_cell_id child = c->cells[i];
            if (sessions_layout_get(l, child)->kind == SESSIONS_LAYOUT_PANE) {
                continue;
            }
            if (!layout_set_size_check(core, tab, child, kind, size)) {
                return false;
            }
        }
    }
    return true;
}

// layout_resize_child_cells: children resized to fit their cell.
static void layout_resize_child_cells(struct sessions_core *core, uint32_t tab, sessions_cell_id lc) {
    struct sessions_layout *l = layout_of(core, tab);
    if (l->cells[lc].kind == SESSIONS_LAYOUT_PANE) {
        return;
    }
    uint32_t count = (uint32_t)l->cells[lc].ncells;
    uint32_t previous = 0;
    for (uint32_t i = 0; i < count; i++) {
        const struct sessions_layout_cell *cc = sessions_layout_get(l, l->cells[lc].cells[i]);
        previous += l->cells[lc].kind == SESSIONS_LAYOUT_LEFTRIGHT ? cc->sx : cc->sy;
    }
    previous += count - 1;
    uint32_t available = l->cells[lc].kind == SESSIONS_LAYOUT_LEFTRIGHT ? l->cells[lc].sx : l->cells[lc].sy;

    for (uint32_t idx = 0; idx < count; idx++) {
        sessions_cell_id child = l->cells[lc].cells[idx];
        struct sessions_layout_cell c = l->cells[lc];
        if (c.kind == SESSIONS_LAYOUT_TOPBOTTOM) {
            l->cells[child].sx = c.sx;
            l->cells[child].xoff = c.xoff;
        } else {
            uint32_t n = layout_new_pane_size(core, tab, previous, child, c.kind, c.sx, count - idx, available);
            l->cells[child].sx = n;
            available -= n + 1;
        }
        if (c.kind == SESSIONS_LAYOUT_LEFTRIGHT) {
            l->cells[child].sy = c.sy;
        } else {
            uint32_t n = layout_new_pane_size(core, tab, previous, child, c.kind, c.sy, count - idx, available);
            l->cells[child].sy = n;
            available -= n + 1;
        }
        layout_resize_child_cells(core, tab, child);
    }
}

sessions_cell_id sessions_layout_split_pane(struct sessions_core *core, uint32_t pane, enum sessions_layout_type kind,
                                            bool has_size, int32_t size, uint32_t flags) {
    const struct sessions_pane *wp = sessions_core_pane(core, pane);
    if (wp == nullptr) {
        return SESSIONS_NO_CELL;
    }
    uint32_t tab = wp->tab;
    int32_t sb_width = wp->scrollbar_style.width;
    int32_t sb_pad = wp->scrollbar_style.pad;
    bool full_size = (flags & SESSIONS_SPAWN_FULLSIZE) != 0;
    bool before = (flags & SESSIONS_SPAWN_BEFORE) != 0;
    struct sessions_layout *l = layout_of(core, tab);
    sessions_cell_id lc = full_size ? l->root : wp->layout_cell;
    if (lc == SESSIONS_NO_CELL) {
        return SESSIONS_NO_CELL;
    }
    int64_t status = sessions_opts_tab_number(core, tab, STR("pane-border-status"));
    int64_t scrollbars = sessions_opts_tab_number(core, tab, STR("pane-scrollbars"));

    struct sessions_layout_cell c = *sessions_layout_get(l, lc);
    uint32_t sx = c.sx;
    uint32_t sy = c.sy;
    uint32_t xoff = c.xoff;
    uint32_t yoff = c.yoff;

    switch (kind) {
    case SESSIONS_LAYOUT_LEFTRIGHT: {
        uint32_t minimum = scrollbars != 0 ? layout_add(SESSIONS_PANE_MINIMUM * 2, sb_width + sb_pad)
                                           : SESSIONS_PANE_MINIMUM * 2 + 1;
        if (sx < minimum) {
            return SESSIONS_NO_CELL;
        }
        break;
    }
    case SESSIONS_LAYOUT_TOPBOTTOM: {
        uint32_t minimum = layout_add_horizontal_border(l, lc, status) ? SESSIONS_PANE_MINIMUM * 2 + 2
                                                                       : SESSIONS_PANE_MINIMUM * 2 + 1;
        if (sy < minimum) {
            return SESSIONS_NO_CELL;
        }
        break;
    }
    case SESSIONS_LAYOUT_PANE:
        sessions_log_fatalx(STR("bad layout type"));
    }

    uint32_t saved_size = kind == SESSIONS_LAYOUT_LEFTRIGHT ? sx : sy;
    uint32_t size2;
    if (!has_size || size < 0) {
        size2 = (saved_size + 1) / 2 - 1;
    } else if (before) {
        size2 = saved_size - (uint32_t)size - 1;
    } else {
        size2 = (uint32_t)size;
    }
    if (size2 < SESSIONS_PANE_MINIMUM) {
        size2 = SESSIONS_PANE_MINIMUM;
    } else if (size2 > saved_size - 2) {
        size2 = saved_size - 2;
    }
    uint32_t size1 = saved_size - 1 - size2;
    uint32_t new_size = before ? size2 : size1;

    if (full_size && !layout_set_size_check(core, tab, lc, kind, (int32_t)new_size)) {
        return SESSIONS_NO_CELL;
    }

    bool resize_first = false;
    sessions_cell_id lcnew;
    sessions_cell_id parent = c.parent;
    if (parent != SESSIONS_NO_CELL && sessions_layout_get(l, parent)->kind == kind) {
        // The parent splits this way: a new cell beside this one.
        lcnew = sessions_layout_create(l, parent);
        sessions_cell_id unused;
        size_t at;
        if (!layout_position(l, lc, &unused, &at)) {
            fault("its parent lists it");
        }
        sessions_layout_insert(l, parent, before ? at : at + 1, lcnew);
    } else if (full_size && parent == SESSIONS_NO_CELL && c.kind == kind) {
        // A full size pane the same way as the root: under the root, the rest made room first.
        if (c.kind == SESSIONS_LAYOUT_LEFTRIGHT) {
            l->cells[lc].sx = new_size;
            layout_resize_child_cells(core, tab, lc);
            l->cells[lc].sx = saved_size;
        } else if (c.kind == SESSIONS_LAYOUT_TOPBOTTOM) {
            l->cells[lc].sy = new_size;
            layout_resize_child_cells(core, tab, lc);
            l->cells[lc].sy = saved_size;
        }
        resize_first = true;
        lcnew = sessions_layout_create(l, lc);
        uint32_t rest = saved_size - 1 - new_size;
        if (c.kind == SESSIONS_LAYOUT_LEFTRIGHT) {
            sessions_layout_set_size(core, tab, lcnew, rest, sy, 0, 0);
        } else {
            sessions_layout_set_size(core, tab, lcnew, sx, rest, 0, 0);
        }
        if (before) {
            sessions_layout_insert(l, lc, 0, lcnew);
        } else {
            sessions_layout_append(l, lc, lcnew);
        }
    } else {
        // A new parent in this cell's place, holding it and the new cell.
        sessions_cell_id lcparent = sessions_layout_create(l, parent);
        sessions_layout_make_node(core, tab, lcparent, kind);
        sessions_layout_set_size(core, tab, lcparent, sx, sy, xoff, yoff);
        if (parent == SESSIONS_NO_CELL) {
            l->root = lcparent;
        } else {
            layout_replace_child(l, parent, lc, lcparent);
        }
        l->cells[lc].parent = lcparent;
        sessions_layout_insert(l, lcparent, 0, lc);
        lcnew = sessions_layout_create(l, lcparent);
        if (before) {
            sessions_layout_insert(l, lcparent, 0, lcnew);
        } else {
            sessions_layout_append(l, lcparent, lcnew);
        }
    }
    sessions_cell_id lc1 = before ? lcnew : lc;
    sessions_cell_id lc2 = before ? lc : lcnew;

    if (!resize_first && kind == SESSIONS_LAYOUT_LEFTRIGHT) {
        sessions_layout_set_size(core, tab, lc1, size1, sy, xoff, yoff);
        uint32_t x2 = xoff + l->cells[lc1].sx + 1;
        sessions_layout_set_size(core, tab, lc2, size2, sy, x2, yoff);
    } else if (!resize_first && kind == SESSIONS_LAYOUT_TOPBOTTOM) {
        sessions_layout_set_size(core, tab, lc1, sx, size1, xoff, yoff);
        uint32_t y2 = yoff + l->cells[lc1].sy + 1;
        sessions_layout_set_size(core, tab, lc2, sx, size2, xoff, y2);
    }
    if (full_size) {
        if (!resize_first) {
            layout_resize_child_cells(core, tab, lc);
        }
        sessions_layout_fix_offsets(core, tab);
    } else {
        sessions_layout_make_leaf(core, tab, lc, pane);
    }
    return lcnew;
}

void sessions_layout_close_pane(struct sessions_core *core, uint32_t pane) {
    const struct sessions_pane *wp = sessions_core_pane(core, pane);
    if (wp == nullptr || wp->layout_cell == SESSIONS_NO_CELL) {
        return;
    }
    uint32_t tab = wp->tab;
    sessions_cell_id root = layout_of(core, tab)->root;
    sessions_layout_destroy_cell(core, tab, wp->layout_cell, &root);
    layout_of(core, tab)->root = root;
    if (root != SESSIONS_NO_CELL) {
        sessions_layout_fix_offsets(core, tab);
        sessions_layout_fix_panes(core, tab, nullptr);
    }
    sessions_notify_tab(core, "window-layout-changed", tab);
}

bool sessions_layout_spread_cell(struct sessions_core *core, uint32_t tab, sessions_cell_id parent) {
    struct sessions_layout *l = layout_of(core, tab);
    const struct sessions_layout_cell *c = sessions_layout_get(l, parent);
    uint32_t number = (uint32_t)c->ncells;
    if (number <= 1) {
        return false;
    }
    int64_t status = sessions_opts_tab_number(core, tab, STR("pane-border-status"));
    uint32_t size = 0;
    switch (c->kind) {
    case SESSIONS_LAYOUT_LEFTRIGHT:
        size = c->sx;
        break;
    case SESSIONS_LAYOUT_TOPBOTTOM:
        size = layout_add_horizontal_border(l, parent, status) ? c->sy - 1 : c->sy;
        break;
    case SESSIONS_LAYOUT_PANE:
        return false;
    }
    if (size < number - 1) {
        return false;
    }
    uint32_t each = (size - (number - 1)) / number;
    if (each == 0) {
        return false;
    }
    // What is left after the even share.
    uint32_t remainder = size - number * (each + 1) + 1;

    enum sessions_layout_type kind = c->kind;
    bool changed = false;
    for (uint32_t i = 0; i < number; i++) {
        sessions_cell_id lc = l->cells[parent].cells[i];
        int32_t change;
        if (kind == SESSIONS_LAYOUT_LEFTRIGHT) {
            change = (int32_t)each - (int32_t)l->cells[lc].sx;
            if (remainder > 0) {
                change++;
                remainder--;
            }
            sessions_layout_resize_adjust(core, tab, lc, SESSIONS_LAYOUT_LEFTRIGHT, change);
        } else {
            uint32_t share = layout_add_horizontal_border(l, lc, status) ? each + 1 : each;
            if (remainder > 0) {
                share++;
                remainder--;
            }
            change = (int32_t)share - (int32_t)l->cells[lc].sy;
            sessions_layout_resize_adjust(core, tab, lc, SESSIONS_LAYOUT_TOPBOTTOM, change);
        }
        if (change != 0) {
            changed = true;
        }
    }
    return changed;
}

void sessions_layout_spread_out(struct sessions_core *core, uint32_t pane) {
    const struct sessions_pane *wp = sessions_core_pane(core, pane);
    if (wp == nullptr || wp->layout_cell == SESSIONS_NO_CELL) {
        return;
    }
    uint32_t tab = wp->tab;
    sessions_cell_id parent = layout_cell(core, tab, wp->layout_cell)->parent;
    while (parent != SESSIONS_NO_CELL) {
        if (sessions_layout_spread_cell(core, tab, parent)) {
            sessions_layout_fix_offsets(core, tab);
            sessions_layout_fix_panes(core, tab, nullptr);
            break;
        }
        parent = layout_cell(core, tab, parent)->parent;
    }
}
