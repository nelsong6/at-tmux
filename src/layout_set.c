// The preset layouts (layout-set.c): even-horizontal, even-vertical, main-horizontal (and
// mirrored), main-vertical (and mirrored), tiled. Each builds a new tree from the tab's panes in
// order.
//
// From tmux's layout-set.c:
// Copyright (c) 2009 Nicholas Marriott <nicholas.marriott@gmail.com>
// ISC licence: see COPYING.
#include "sessions/layout.h"

#include "sessions/command.h"
#include "sessions/commands.h"
#include "sessions/core.h"
#include "sessions/notify.h"
#include "sessions/objects.h"
#include "sessions/server.h"

enum layout_arrange : uint8_t {
    LAYOUT_EVEN_H,
    LAYOUT_EVEN_V,
    LAYOUT_MAIN_H,
    LAYOUT_MAIN_H_MIRRORED,
    LAYOUT_MAIN_V,
    LAYOUT_MAIN_V_MIRRORED,
    LAYOUT_TILED,
};

struct layout_set_entry {
    str name;
    enum layout_arrange arrange;
};

static const struct layout_set_entry layout_sets[] = {
    {STR("even-horizontal"), LAYOUT_EVEN_H},
    {STR("even-vertical"), LAYOUT_EVEN_V},
    {STR("main-horizontal"), LAYOUT_MAIN_H},
    {STR("main-horizontal-mirrored"), LAYOUT_MAIN_H_MIRRORED},
    {STR("main-vertical"), LAYOUT_MAIN_V},
    {STR("main-vertical-mirrored"), LAYOUT_MAIN_V_MIRRORED},
    {STR("tiled"), LAYOUT_TILED},
};
#define LAYOUT_NSETS ((uint32_t)(sizeof layout_sets / sizeof layout_sets[0]))

bool sessions_layout_set_lookup(str name, uint32_t *out) {
    for (uint32_t i = 0; i < LAYOUT_NSETS; i++) {
        if (str_eq(layout_sets[i].name, name)) {
            *out = i;
            return true;
        }
    }
    bool matched = false;
    uint32_t found = 0;
    for (uint32_t i = 0; i < LAYOUT_NSETS; i++) {
        str n = layout_sets[i].name;
        if (name.len <= n.len && str_eq(str_slice(n, 0, name.len), name)) {
            if (matched) {
                return false;
            }
            matched = true;
            found = i;
        }
    }
    if (matched) {
        *out = found;
    }
    return matched;
}

static void layout_set_even(struct sessions_core *core, uint32_t tab, enum sessions_layout_type kind);
static void layout_set_main_h(struct sessions_core *core, uint32_t tab, bool mirrored);
static void layout_set_main_v(struct sessions_core *core, uint32_t tab, bool mirrored);

static void layout_set_arrange(struct sessions_core *core, uint32_t tab, uint32_t layout) {
    switch (layout_sets[layout].arrange) {
    case LAYOUT_EVEN_H:
        layout_set_even(core, tab, SESSIONS_LAYOUT_LEFTRIGHT);
        break;
    case LAYOUT_EVEN_V:
        layout_set_even(core, tab, SESSIONS_LAYOUT_TOPBOTTOM);
        break;
    case LAYOUT_MAIN_H:
        layout_set_main_h(core, tab, false);
        break;
    case LAYOUT_MAIN_H_MIRRORED:
        layout_set_main_h(core, tab, true);
        break;
    case LAYOUT_MAIN_V:
        layout_set_main_v(core, tab, false);
        break;
    case LAYOUT_MAIN_V_MIRRORED:
        layout_set_main_v(core, tab, true);
        break;
    case LAYOUT_TILED:
        sessions_layout_set_tiled(core, tab);
        break;
    }
}

static void layout_set_last(struct sessions_core *core, uint32_t tab, uint32_t layout) {
    struct sessions_tab *w = sessions_core_tab(core, tab);
    if (w != nullptr) {
        w->last_layout = (int32_t)layout;
    }
}

uint32_t sessions_layout_set_select(struct sessions_core *core, uint32_t tab, uint32_t layout) {
    if (layout > LAYOUT_NSETS - 1) {
        layout = LAYOUT_NSETS - 1;
    }
    layout_set_arrange(core, tab, layout);
    layout_set_last(core, tab, layout);
    return layout;
}

static int32_t layout_set_last_of(const struct sessions_core *core, uint32_t tab) {
    const struct sessions_tab *w = sessions_core_tab(core, tab);
    return w == nullptr ? -1 : w->last_layout;
}

uint32_t sessions_layout_set_next(struct sessions_core *core, uint32_t tab) {
    int32_t last = layout_set_last_of(core, tab);
    uint32_t layout = last == -1 ? 0 : (uint32_t)last + 1;
    if (layout > LAYOUT_NSETS - 1) {
        layout = 0;
    }
    layout_set_arrange(core, tab, layout);
    layout_set_last(core, tab, layout);
    return layout;
}

uint32_t sessions_layout_set_previous(struct sessions_core *core, uint32_t tab) {
    int32_t last = layout_set_last_of(core, tab);
    uint32_t layout = last == -1 || last == 0 ? LAYOUT_NSETS - 1 : (uint32_t)last - 1;
    layout_set_arrange(core, tab, layout);
    layout_set_last(core, tab, layout);
    return layout;
}

static void layout_set_print(const struct sessions_core *core, uint32_t tab, str from) {
    sessions_cell_id root = sessions_core_tab(core, tab)->layout.root;
    if (root != SESSIONS_NO_CELL) {
        sessions_layout_print_cell(core, tab, root, from, 1);
    }
}

// A new root, the old tree freed (layout_free then layout_create_cell(NULL)).
static sessions_cell_id layout_set_new_root(struct sessions_core *core, uint32_t tab) {
    sessions_layout_free(core, tab);
    struct sessions_layout *l = &sessions_core_tab(core, tab)->layout;
    sessions_cell_id lc = sessions_layout_create(l, SESSIONS_NO_CELL);
    l->root = lc;
    return lc;
}

static sessions_cell_id layout_set_new_child(struct sessions_core *core, uint32_t tab, sessions_cell_id parent) {
    struct sessions_layout *l = &sessions_core_tab(core, tab)->layout;
    sessions_cell_id lc = sessions_layout_create(l, parent);
    sessions_layout_append(l, parent, lc);
    return lc;
}

// The end of each preset: offsets, panes, the tab sized to the layout, told and redrawn.
static void layout_set_finish(struct sessions_core *core, uint32_t tab, str from) {
    sessions_layout_fix_offsets(core, tab);
    sessions_layout_fix_panes(core, tab, nullptr);
    layout_set_print(core, tab, from);
    const struct sessions_layout *l = &sessions_core_tab(core, tab)->layout;
    if (l->root == SESSIONS_NO_CELL) {
        fault("just made");
    }
    const struct sessions_layout_cell *c = sessions_layout_get(l, l->root);
    sessions_tab_resize(core, tab, c->sx, c->sy, -1, -1);
    sessions_notify_tab(core, "window-layout-changed", tab);
    sessions_server_redraw_window(core, tab);
}

static uint32_t layout_set_max(uint32_t a, uint32_t b) {
    return a > b ? a : b;
}

// layout_set_even: every pane side by side (or above each other), equal.
static void layout_set_even(struct sessions_core *core, uint32_t tab, enum sessions_layout_type kind) {
    layout_set_print(core, tab, STR("layout_set_even"));
    uint32_t n = sessions_tab_count_panes(core, tab);
    if (n <= 1) {
        return;
    }
    const struct sessions_tab *w = sessions_core_tab(core, tab);
    uint32_t wsx = w->sx;
    uint32_t wsy = w->sy;
    sessions_cell_id lc = layout_set_new_root(core, tab);
    uint32_t sx;
    uint32_t sy;
    if (kind == SESSIONS_LAYOUT_LEFTRIGHT) {
        sx = layout_set_max(n * (SESSIONS_PANE_MINIMUM + 1) - 1, wsx);
        sy = wsy;
    } else {
        sx = wsx;
        sy = layout_set_max(n * (SESSIONS_PANE_MINIMUM + 1) - 1, wsy);
    }
    sessions_layout_set_size(core, tab, lc, sx, sy, 0, 0);
    sessions_layout_make_node(core, tab, lc, kind);

    struct sessions_id_list panes = sessions_id_list_copy(core->a, &sessions_core_tab(core, tab)->panes);
    for (size_t i = 0; i < panes.len; i++) {
        sessions_cell_id c = layout_set_new_child(core, tab, lc);
        sessions_layout_make_leaf(core, tab, c, panes.items[i]);
        struct sessions_layout_cell *cell = sessions_layout_get(&sessions_core_tab(core, tab)->layout, c);
        cell->sx = wsx;
        cell->sy = wsy;
    }
    sessions_id_list_drop(core->a, &panes);
    sessions_layout_spread_cell(core, tab, lc);
    layout_set_finish(core, tab, STR("layout_set_even"));
}

// main-pane-height or -width as a number or percentage of avail, or fallback.
static uint32_t layout_set_main_size(const struct sessions_core *core, uint32_t tab, str option, uint32_t avail,
                                     uint32_t fallback) {
    str s = sessions_opts_tab_string(core, tab, option);
    int64_t v;
    struct error err;
    if (sessions_string_percentage(s, 0, (int64_t)avail, (int64_t)avail, &v, &err) != status_ok) {
        return fallback;
    }
    return (uint32_t)v;
}

// The main and other sizes along avail (the shared part of main-h and main-v).
static void layout_set_main_other(const struct sessions_core *core, uint32_t tab, uint32_t avail, str main_opt,
                                  str other_opt, uint32_t fallback, uint32_t *main_out, uint32_t *other_out) {
    uint32_t main = layout_set_main_size(core, tab, main_opt, avail, fallback);
    uint32_t other;
    if (main + SESSIONS_PANE_MINIMUM >= avail) {
        main = avail <= SESSIONS_PANE_MINIMUM + SESSIONS_PANE_MINIMUM ? SESSIONS_PANE_MINIMUM
                                                                      : avail - SESSIONS_PANE_MINIMUM;
        other = SESSIONS_PANE_MINIMUM;
    } else {
        str s = sessions_opts_tab_string(core, tab, other_opt);
        int64_t o;
        struct error err;
        if (sessions_string_percentage(s, 0, (int64_t)avail, (int64_t)avail, &o, &err) != status_ok || o == 0) {
            other = avail - main;
        } else {
            uint32_t ou = (uint32_t)o;
            if (ou > avail || avail - ou < main) {
                other = avail - main;
            } else {
                other = ou;
                main = avail - ou;
            }
        }
    }
    *main_out = main;
    *other_out = other;
}

// The main pane's cell at the root (main-h and main-v).
static void layout_set_add_main(struct sessions_core *core, uint32_t tab, sessions_cell_id lc, uint32_t sx,
                                uint32_t sy, uint32_t pane) {
    sessions_cell_id m = layout_set_new_child(core, tab, lc);
    sessions_layout_set_size(core, tab, m, sx, sy, 0, 0);
    sessions_layout_make_leaf(core, tab, m, pane);
}

// layout_set_main_h (and mirrored): the first pane across the top (bottom), the rest side by side
// below (above).
static void layout_set_main_h(struct sessions_core *core, uint32_t tab, bool mirrored) {
    str from = mirrored ? STR("layout_set_main_h_mirrored") : STR("layout_set_main_h");
    layout_set_print(core, tab, from);
    uint32_t n = sessions_tab_count_panes(core, tab);
    if (n <= 1) {
        return;
    }
    n--;
    const struct sessions_tab *w = sessions_core_tab(core, tab);
    uint32_t wsx = w->sx;
    uint32_t wsy = w->sy;
    uint32_t sy = wsy - 1;
    uint32_t mainh;
    uint32_t otherh;
    layout_set_main_other(core, tab, sy, STR("main-pane-height"), STR("other-pane-height"), 24, &mainh, &otherh);
    uint32_t sx = layout_set_max(n * (SESSIONS_PANE_MINIMUM + 1) - 1, wsx);

    sessions_cell_id lc = layout_set_new_root(core, tab);
    sessions_layout_set_size(core, tab, lc, sx, mainh + otherh + 1, 0, 0);
    sessions_layout_make_node(core, tab, lc, SESSIONS_LAYOUT_TOPBOTTOM);
    struct sessions_id_list all = sessions_id_list_copy(core->a, &sessions_core_tab(core, tab)->panes);

    if (!mirrored) {
        layout_set_add_main(core, tab, lc, sx, mainh, all.items[0]);
    }
    sessions_cell_id other = layout_set_new_child(core, tab, lc);
    sessions_layout_set_size(core, tab, other, sx, otherh, 0, 0);
    if (n == 1) {
        sessions_layout_make_leaf(core, tab, other, all.items[1]);
    } else {
        sessions_layout_make_node(core, tab, other, SESSIONS_LAYOUT_LEFTRIGHT);
        for (size_t i = 1; i < all.len; i++) {
            sessions_cell_id c = layout_set_new_child(core, tab, other);
            sessions_layout_set_size(core, tab, c, SESSIONS_PANE_MINIMUM, otherh, 0, 0);
            sessions_layout_make_leaf(core, tab, c, all.items[i]);
        }
        sessions_layout_spread_cell(core, tab, other);
    }
    if (mirrored) {
        layout_set_add_main(core, tab, lc, sx, mainh, all.items[0]);
    }
    sessions_id_list_drop(core->a, &all);
    layout_set_finish(core, tab, from);
}

// layout_set_main_v (and mirrored): the first pane down the left (right), the rest above each
// other beside it.
static void layout_set_main_v(struct sessions_core *core, uint32_t tab, bool mirrored) {
    str from = mirrored ? STR("layout_set_main_v_mirrored") : STR("layout_set_main_v");
    layout_set_print(core, tab, from);
    uint32_t n = sessions_tab_count_panes(core, tab);
    if (n <= 1) {
        return;
    }
    n--;
    const struct sessions_tab *w = sessions_core_tab(core, tab);
    uint32_t wsx = w->sx;
    uint32_t wsy = w->sy;
    uint32_t sx = wsx - 1;
    uint32_t mainw;
    uint32_t otherw;
    layout_set_main_other(core, tab, sx, STR("main-pane-width"), STR("other-pane-width"), 80, &mainw, &otherw);
    uint32_t sy = layout_set_max(n * (SESSIONS_PANE_MINIMUM + 1) - 1, wsy);

    sessions_cell_id lc = layout_set_new_root(core, tab);
    sessions_layout_set_size(core, tab, lc, mainw + otherw + 1, sy, 0, 0);
    sessions_layout_make_node(core, tab, lc, SESSIONS_LAYOUT_LEFTRIGHT);
    struct sessions_id_list all = sessions_id_list_copy(core->a, &sessions_core_tab(core, tab)->panes);

    if (!mirrored) {
        layout_set_add_main(core, tab, lc, mainw, sy, all.items[0]);
    }
    sessions_cell_id other = layout_set_new_child(core, tab, lc);
    sessions_layout_set_size(core, tab, other, otherw, sy, 0, 0);
    if (n == 1) {
        sessions_layout_make_leaf(core, tab, other, all.items[1]);
    } else {
        sessions_layout_make_node(core, tab, other, SESSIONS_LAYOUT_TOPBOTTOM);
        for (size_t i = 1; i < all.len; i++) {
            sessions_cell_id c = layout_set_new_child(core, tab, other);
            sessions_layout_set_size(core, tab, c, otherw, SESSIONS_PANE_MINIMUM, 0, 0);
            sessions_layout_make_leaf(core, tab, c, all.items[i]);
        }
        sessions_layout_spread_cell(core, tab, other);
    }
    if (mirrored) {
        layout_set_add_main(core, tab, lc, mainw, sy, all.items[0]);
    }
    sessions_id_list_drop(core->a, &all);
    layout_set_finish(core, tab, from);
}

void sessions_layout_set_tiled(struct sessions_core *core, uint32_t tab) {
    layout_set_print(core, tab, STR("layout_set_tiled"));
    uint32_t n = sessions_tab_count_panes(core, tab);
    if (n <= 1) {
        return;
    }
    int64_t max_option = sessions_opts_tab_number(core, tab, STR("tiled-layout-max-columns"));
    uint32_t max_columns = max_option < 0 ? 0 : (uint32_t)max_option;
    uint32_t rows = 1;
    uint32_t columns = 1;
    while (rows * columns < n) {
        rows++;
        if (rows * columns < n && (max_columns == 0 || columns < max_columns)) {
            columns++;
        }
    }
    const struct sessions_tab *w = sessions_core_tab(core, tab);
    uint32_t wsx = w->sx;
    uint32_t wsy = w->sy;
    uint32_t width = layout_set_max((wsx - (columns - 1)) / columns, SESSIONS_PANE_MINIMUM);
    uint32_t height = layout_set_max((wsy - (rows - 1)) / rows, SESSIONS_PANE_MINIMUM);

    sessions_cell_id lc = layout_set_new_root(core, tab);
    uint32_t sx = layout_set_max((width + 1) * columns - 1, wsx);
    uint32_t sy = layout_set_max((height + 1) * rows - 1, wsy);
    sessions_layout_set_size(core, tab, lc, sx, sy, 0, 0);
    sessions_layout_make_node(core, tab, lc, SESSIONS_LAYOUT_TOPBOTTOM);

    struct sessions_id_list all = sessions_id_list_copy(core->a, &sessions_core_tab(core, tab)->panes);
    size_t next = 0;
    for (uint32_t j = 0; j < rows; j++) {
        if (next >= all.len) {
            break;
        }
        sessions_cell_id row = layout_set_new_child(core, tab, lc);
        sessions_layout_set_size(core, tab, row, wsx, height, 0, 0);
        if (n - j * columns == 1 || columns == 1) {
            sessions_layout_make_leaf(core, tab, row, all.items[next]);
            next++;
            continue;
        }
        sessions_layout_make_node(core, tab, row, SESSIONS_LAYOUT_LEFTRIGHT);
        uint32_t i = 0;
        while (i < columns) {
            sessions_cell_id c = layout_set_new_child(core, tab, row);
            sessions_layout_set_size(core, tab, c, width, height, 0, 0);
            sessions_layout_make_leaf(core, tab, c, all.items[next]);
            next++;
            if (next >= all.len) {
                break;
            }
            i++;
        }
        // The row's last column takes the width left over.
        if (i == columns) {
            i--;
        }
        uint32_t used = (i + 1) * (width + 1) - 1;
        if (wsx <= used) {
            continue;
        }
        sessions_cell_id last = sessions_layout_last(&sessions_core_tab(core, tab)->layout, row);
        sessions_layout_resize_adjust(core, tab, last, SESSIONS_LAYOUT_LEFTRIGHT, (int32_t)(wsx - used));
    }
    sessions_id_list_drop(core->a, &all);

    // The last row takes the height left over.
    uint32_t used = rows * height + rows - 1;
    if (wsy > used) {
        sessions_cell_id last = sessions_layout_last(&sessions_core_tab(core, tab)->layout, lc);
        sessions_layout_resize_adjust(core, tab, last, SESSIONS_LAYOUT_TOPBOTTOM, (int32_t)(wsy - used));
    }
    layout_set_finish(core, tab, STR("layout_set_tiled"));
}
