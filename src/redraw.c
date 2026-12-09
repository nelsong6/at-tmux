// Drawing a client's screen (screen-redraw.c; the Rust's ui/redraw.rs): the borders between panes,
// the panes, their status lines and scrollbars, the status line and the overlay.
//
// From tmux's screen-redraw.c:
// Copyright (c) 2007 Nicholas Marriott <nicholas.marriott@gmail.com>
// ISC licence: see COPYING.
#include "sessions/redraw.h"

#include "sessions/client.h"
#include "sessions/colour.h"
#include "sessions/core.h"
#include "sessions/draw.h"
#include "sessions/format.h"
#include "sessions/format_draw.h"
#include "sessions/log.h"
#include "sessions/options.h"
#include "sessions/pane.h"
#include "sessions/screen.h"
#include "sessions/screen_write.h"
#include "sessions/server.h"
#include "sessions/session.h"
#include "sessions/status.h"
#include "sessions/style.h"
#include "sessions/tab.h"
#include "sessions/term.h"
#include "sessions/tty.h"
#include "sessions/ui.h"

// U+2066 LEFT-TO-RIGHT ISOLATE and U+2069 POP DIRECTIONAL ISOLATE, in UTF-8.
static const char redraw_start_isolate[3] = {'\xe2', '\x81', '\xa6'};
static const char redraw_end_isolate[3] = {'\xe2', '\x81', '\xa9'};
// The arrow a border shows by its pane (BORDER_MARKERS), by enum sessions_redraw_border.
static const char redraw_border_markers[] = "  +,.-";

// --- The geometry -------------------------------------------------------------------------------

// The scrollbar's width and padding if it shows, else 0.
static uint32_t redraw_sb_w(const struct sessions_redraw_pane *wp) {
    return wp->scrollbar ? wp->sb_width + wp->sb_pad : 0;
}

bool sessions_redraw_two_panes(const struct sessions_redraw_geometry *g, uint32_t direction) {
    if (g->npanes != 2) {
        return false;
    }
    const struct sessions_redraw_pane *wp = &g->panes[1];
    if (direction == 0 && wp->xoff == 0) {
        return false;
    }
    if (direction == 1 && wp->yoff == 0) {
        return false;
    }
    return true;
}

enum sessions_redraw_border sessions_redraw_pane_border(const struct sessions_redraw_geometry *g,
                                                        const struct sessions_redraw_pane *wp, uint32_t px,
                                                        uint32_t py) {
    uint32_t ex = wp->xoff + wp->sx;
    uint32_t ey = wp->yoff + wp->sy;
    uint32_t pane_status = g->pane_status;
    uint32_t sb_pos = g->pane_scrollbars != 0 ? g->pane_scrollbars_pos : 0;

    // Inside the pane.
    if (px >= wp->xoff && px < ex && py >= wp->yoff && py < ey) {
        return SESSIONS_BORDER_INSIDE;
    }

    // The pane indicator.
    bool hsplit = false;
    bool vsplit = false;
    if (g->indicators == SESSIONS_PANE_BORDER_COLOUR || g->indicators == SESSIONS_PANE_BORDER_BOTH) {
        hsplit = sessions_redraw_two_panes(g, 0);
        vsplit = sessions_redraw_two_panes(g, 1);
    }

    uint32_t sb_w = redraw_sb_w(wp);

    // Left and right borders: the wp->sy / 2 test colours only half the active pane's border when
    // there are two panes.
    if ((wp->yoff == 0 || py >= wp->yoff - 1) && py <= ey) {
        if (sb_pos == SESSIONS_PANE_SCROLLBARS_LEFT) {
            if (wp->xoff - sb_w == 0 && px == wp->sx + sb_w && (!hsplit || py <= wp->sy / 2)) {
                return SESSIONS_BORDER_RIGHT;
            }
            if (wp->xoff - sb_w != 0) {
                if (px == wp->xoff - sb_w - 1 && (!hsplit || py > wp->sy / 2)) {
                    return SESSIONS_BORDER_LEFT;
                }
                if (px == wp->xoff + wp->sx + sb_w - 1) {
                    return SESSIONS_BORDER_RIGHT;
                }
            }
        } else {
            if (wp->xoff == 0 && px == wp->sx + sb_w && (!hsplit || py <= wp->sy / 2)) {
                return SESSIONS_BORDER_RIGHT;
            }
            if (wp->xoff != 0) {
                if (px == wp->xoff - 1 && (!hsplit || py > wp->sy / 2)) {
                    return SESSIONS_BORDER_LEFT;
                }
                if (px == wp->xoff + wp->sx + sb_w) {
                    return SESSIONS_BORDER_RIGHT;
                }
            }
        }
    }

    // Top and bottom borders.
    if (vsplit && pane_status == SESSIONS_PANE_STATUS_OFF && sb_w == 0) {
        if (wp->yoff == 0 && py == ey && px <= wp->sx / 2) {
            return SESSIONS_BORDER_BOTTOM;
        }
        if (wp->yoff != 0 && py == wp->yoff - 1 && px > wp->sx / 2) {
            return SESSIONS_BORDER_TOP;
        }
    } else if (sb_pos == SESSIONS_PANE_SCROLLBARS_LEFT) {
        if ((wp->xoff - sb_w == 0 || px >= wp->xoff - sb_w) && (px <= ex || (sb_w != 0 && px < ex + sb_w))) {
            if (wp->yoff != 0 && py == wp->yoff - 1) {
                return SESSIONS_BORDER_TOP;
            }
            if (py == ey) {
                return SESSIONS_BORDER_BOTTOM;
            }
        }
    } else if ((wp->xoff == 0 || px >= wp->xoff) && (px <= ex || (sb_w != 0 && px < ex + sb_w))) {
        if (pane_status != SESSIONS_PANE_STATUS_BOTTOM && wp->yoff != 0 && py == wp->yoff - 1) {
            return SESSIONS_BORDER_TOP;
        }
        if (pane_status != SESSIONS_PANE_STATUS_TOP && py == ey) {
            return SESSIONS_BORDER_BOTTOM;
        }
    }
    return SESSIONS_BORDER_OUTSIDE;
}

bool sessions_redraw_cell_border(const struct sessions_redraw_geometry *g, uint32_t px, uint32_t py) {
    uint32_t sy = g->sy;
    if (g->pane_status == SESSIONS_PANE_STATUS_BOTTOM) {
        sy--;
    }
    // Outside the tab, or on its edge.
    if (px > g->sx || py > sy) {
        return false;
    }
    if (px == g->sx || py == sy) {
        return true;
    }
    for (size_t i = 0; i < g->npanes; i++) {
        if (!g->panes[i].visible) {
            continue;
        }
        switch (sessions_redraw_pane_border(g, &g->panes[i], px, py)) {
        case SESSIONS_BORDER_INSIDE:
            return false;
        case SESSIONS_BORDER_OUTSIDE:
            break;
        case SESSIONS_BORDER_LEFT:
        case SESSIONS_BORDER_RIGHT:
        case SESSIONS_BORDER_TOP:
        case SESSIONS_BORDER_BOTTOM:
            return true;
        }
    }
    return false;
}

size_t sessions_redraw_type_of_cell(const struct sessions_redraw_geometry *g, uint32_t px, uint32_t py) {
    uint32_t pane_status = g->pane_status;
    uint32_t sx = g->sx;
    uint32_t sy = g->sy;
    if (pane_status == SESSIONS_PANE_STATUS_BOTTOM) {
        sy--;
    }
    if (px > sx || py > sy) {
        return SESSIONS_CELL_OUTSIDE;
    }

    // Left (8), right (4), top (2) and bottom (1) neighbours that are borders.
    uint32_t borders = 0;
    if (px == 0 || sessions_redraw_cell_border(g, px - 1, py)) {
        borders |= 8;
    }
    if (px <= sx && sessions_redraw_cell_border(g, px + 1, py)) {
        borders |= 4;
    }
    if (pane_status == SESSIONS_PANE_STATUS_TOP) {
        if (py != 0 && sessions_redraw_cell_border(g, px, py - 1)) {
            borders |= 2;
        }
        if (sessions_redraw_cell_border(g, px, py + 1)) {
            borders |= 1;
        }
    } else if (pane_status == SESSIONS_PANE_STATUS_BOTTOM) {
        if (py == 0 || sessions_redraw_cell_border(g, px, py - 1)) {
            borders |= 2;
        }
        if (py != sy && sessions_redraw_cell_border(g, px, py + 1)) {
            borders |= 1;
        }
    } else {
        if (py == 0 || sessions_redraw_cell_border(g, px, py - 1)) {
            borders |= 2;
        }
        if (sessions_redraw_cell_border(g, px, py + 1)) {
            borders |= 1;
        }
    }

    // One bit alone makes no border.
    switch (borders) {
    case 15:
        return SESSIONS_CELL_JOIN;
    case 14:
        return SESSIONS_CELL_BOTTOMJOIN;
    case 13:
        return SESSIONS_CELL_TOPJOIN;
    case 12:
        return SESSIONS_CELL_LEFTRIGHT;
    case 11:
        return SESSIONS_CELL_RIGHTJOIN;
    case 10:
        return SESSIONS_CELL_BOTTOMRIGHT;
    case 9:
        return SESSIONS_CELL_TOPRIGHT;
    case 7:
        return SESSIONS_CELL_LEFTJOIN;
    case 6:
        return SESSIONS_CELL_BOTTOMLEFT;
    case 5:
        return SESSIONS_CELL_TOPLEFT;
    case 3:
        return SESSIONS_CELL_TOPBOTTOM;
    default:
        return SESSIONS_CELL_OUTSIDE;
    }
}

size_t sessions_redraw_check_cell(const struct sessions_redraw_geometry *g, uint32_t px, uint32_t py, bool *has_pane,
                                  size_t *pane) {
    uint32_t pane_status = g->pane_status;
    uint32_t sx = g->sx;
    uint32_t sy = g->sy;
    size_t n = g->npanes;
    *has_pane = false;
    *pane = 0;

    if (px > sx || py > sy) {
        return SESSIONS_CELL_OUTSIDE;
    }
    if (px == sx || py == sy) {
        return sessions_redraw_type_of_cell(g, px, py);
    }

    // The panes from the client's, round to the one before it.
    if (pane_status != SESSIONS_PANE_STATUS_OFF) {
        for (size_t k = 0; k < n; k++) {
            const struct sessions_redraw_pane *wp = &g->panes[(g->active + k) % n];
            if (!wp->visible) {
                continue;
            }
            // The C adds the tab's height here, not the pane's.
            uint32_t line = pane_status == SESSIONS_PANE_STATUS_TOP ? wp->yoff - 1 : wp->yoff + sy;
            uint32_t right = wp->xoff + 2 + wp->status_size - 1;
            if (py == line && px >= wp->xoff + 2 && px <= right) {
                return SESSIONS_CELL_INSIDE;
            }
        }
    }

    for (size_t k = 0; k < n; k++) {
        size_t i = (g->active + k) % n;
        const struct sessions_redraw_pane *wp = &g->panes[i];
        if (!wp->visible) {
            continue;
        }
        *has_pane = true;
        *pane = i;

        if (wp->scrollbar) {
            uint32_t line = pane_status == SESSIONS_PANE_STATUS_TOP ? wp->yoff - 1 : wp->yoff + wp->sy;
            uint32_t sb_w = wp->sb_width + wp->sb_pad;
            // Could py be in a scrollbar: 0 to sy at the top, else yoff to yoff + sy.
            if ((pane_status != 0 && py != line) || (wp->yoff == 0 && py < wp->sy) ||
                (py >= wp->yoff && py < wp->yoff + wp->sy)) {
                bool right = g->pane_scrollbars_pos == SESSIONS_PANE_SCROLLBARS_RIGHT && px >= wp->xoff + wp->sx &&
                             px < wp->xoff + wp->sx + sb_w;
                bool left = g->pane_scrollbars_pos == SESSIONS_PANE_SCROLLBARS_LEFT && px >= wp->xoff - sb_w &&
                            px < wp->xoff;
                if (right || left) {
                    return SESSIONS_CELL_SCROLLBAR;
                }
            }
        }

        switch (sessions_redraw_pane_border(g, wp, px, py)) {
        case SESSIONS_BORDER_INSIDE:
            return SESSIONS_CELL_INSIDE;
        case SESSIONS_BORDER_OUTSIDE:
            break;
        case SESSIONS_BORDER_LEFT:
        case SESSIONS_BORDER_RIGHT:
        case SESSIONS_BORDER_TOP:
        case SESSIONS_BORDER_BOTTOM:
            return sessions_redraw_type_of_cell(g, px, py);
        }
    }
    return SESSIONS_CELL_OUTSIDE;
}

bool sessions_redraw_check_is(const struct sessions_redraw_geometry *g, uint32_t px, uint32_t py,
                              const struct sessions_redraw_pane *wp) {
    switch (sessions_redraw_pane_border(g, wp, px, py)) {
    case SESSIONS_BORDER_INSIDE:
    case SESSIONS_BORDER_OUTSIDE:
        return false;
    case SESSIONS_BORDER_LEFT:
    case SESSIONS_BORDER_RIGHT:
    case SESSIONS_BORDER_TOP:
    case SESSIONS_BORDER_BOTTOM:
        return true;
    }
    return false;
}

void sessions_redraw_border_set(const struct sessions_utf8_data *fill, bool has_index, uint32_t index,
                                uint32_t pane_lines, size_t cell_type, struct sessions_grid_cell *gc) {
    if (cell_type == SESSIONS_CELL_OUTSIDE && fill != nullptr) {
        gc->data = *fill;
        return;
    }
    switch (pane_lines) {
    case SESSIONS_PANE_LINES_NUMBER:
        if (cell_type == SESSIONS_CELL_OUTSIDE) {
            gc->attr |= SESSIONS_ATTR_CHARSET;
            gc->data = sessions_utf8_one((uint8_t)sessions_cell_borders[SESSIONS_CELL_OUTSIDE]);
            return;
        }
        gc->attr &= (uint16_t)~SESSIONS_ATTR_CHARSET;
        gc->data = has_index ? sessions_utf8_one((uint8_t)('0' + (index % 10))) : sessions_utf8_one('*');
        break;
    case SESSIONS_PANE_LINES_DOUBLE:
        gc->attr &= (uint16_t)~SESSIONS_ATTR_CHARSET;
        gc->data = sessions_acs_double_borders(cell_type);
        break;
    case SESSIONS_PANE_LINES_HEAVY:
        gc->attr &= (uint16_t)~SESSIONS_ATTR_CHARSET;
        gc->data = sessions_acs_heavy_borders(cell_type);
        break;
    case SESSIONS_PANE_LINES_SIMPLE:
        gc->attr &= (uint16_t)~SESSIONS_ATTR_CHARSET;
        gc->data = sessions_utf8_one((uint8_t)sessions_simple_borders[cell_type]);
        break;
    case SESSIONS_PANE_LINES_SPACES:
        gc->attr &= (uint16_t)~SESSIONS_ATTR_CHARSET;
        gc->data = sessions_utf8_one(' ');
        break;
    default:
        gc->attr |= SESSIONS_ATTR_CHARSET;
        gc->data = sessions_utf8_one((uint8_t)sessions_cell_borders[cell_type]);
        break;
    }
}

// A double as Rust's `as u32` takes it: NaN and below 0 are 0, past the top the top.
static uint32_t redraw_to_u32(double d) {
    if (!(d > 0.0)) {
        return 0;
    }
    if (d >= 4294967295.0) {
        return UINT32_MAX;
    }
    return (uint32_t)d;
}

void sessions_redraw_slider(uint32_t sb_h, const struct sessions_redraw_history *history,
                            const struct sessions_redraw_copy *copy, uint32_t *slider_h, uint32_t *slider_y) {
    uint32_t h = 0;
    uint32_t y = 0;
    if (copy != nullptr) {
        double total_height = (double)copy->size + (double)sb_h;
        double percent_view = (double)sb_h / ((double)copy->size + (double)sb_h);
        h = redraw_to_u32((double)sb_h * percent_view);
        y = redraw_to_u32((double)(sb_h + 1) * ((double)copy->offset / total_height));
    } else if (history != nullptr) {
        uint32_t total_height = history->size_y + history->hsize;
        double percent_view = (double)sb_h / (double)total_height;
        h = redraw_to_u32((double)sb_h * percent_view);
        y = sb_h - h;
    }
    if (h < 1) {
        h = 1;
    }
    if (y >= sb_h) {
        y = sb_h - 1;
    }
    *slider_h = h;
    *slider_y = y;
}

// --- What a redraw works with -------------------------------------------------------------------

// What a redraw works with (struct screen_redraw_ctx); the geometry's panes are from core->a.
struct redraw_ctx {
    struct sessions_redraw_geometry geometry;
    struct sessions_grid_cell no_pane_gc;
    // How many panes geometry.panes was allocated for.
    size_t panes_cap;
    uint32_t c;
    uint32_t statuslines;
    uint32_t pane_lines;
    // The client's view of its tab.
    uint32_t ox;
    uint32_t oy;
    uint32_t sx;
    uint32_t sy;
    bool statustop;
    bool has_no_pane_gc;
};

// The client's tab: its session, winlink index and tab.
static bool redraw_client_tab(const struct sessions_core *core, uint32_t client, uint32_t *session, uint32_t *idx,
                              uint32_t *tab) {
    const struct sessions_client *c = sessions_core_client(core, client);
    if (c == nullptr || !c->has_session) {
        return false;
    }
    const struct sessions_session *s = sessions_core_session(core, c->session);
    if (s == nullptr || !s->has_current) {
        return false;
    }
    const struct sessions_winlink *wl = sessions_session_winlink(s, s->current);
    if (wl == nullptr) {
        return false;
    }
    *session = c->session;
    *idx = s->current;
    *tab = wl->tab;
    return true;
}

// window_pane_mode != WINDOW_PANE_NO_MODE: copy mode or view mode is on the pane.
static bool redraw_in_copy_mode(const struct sessions_core *core, uint32_t pane) {
    const struct sessions_pane *p = sessions_core_pane(core, pane);
    if (p == nullptr || p->nmodes == 0) {
        return false;
    }
    str name = sessions_mode_name(p->modes[0]);
    return str_eq(name, STR("copy-mode")) || str_eq(name, STR("view-mode"));
}

// window_pane_show_scrollbar.
static bool redraw_show_scrollbar(const struct sessions_core *core, uint32_t pane, uint32_t sb_option) {
    const struct sessions_pane *p = sessions_core_pane(core, pane);
    if (p == nullptr || sessions_screen_is_alternate(&p->base)) {
        return false;
    }
    return sb_option == SESSIONS_PANE_SCROLLBARS_ALWAYS ||
           (sb_option == SESSIONS_PANE_SCROLLBARS_MODAL && redraw_in_copy_mode(core, pane));
}

// The geometry of the client's tab; its panes freed with core->a.
static void redraw_geometry(const struct sessions_core *core, uint32_t client, uint32_t pane_status,
                            uint32_t pane_scrollbars, uint32_t pos, struct sessions_redraw_geometry *g,
                            size_t *cap) {
    *g = (struct sessions_redraw_geometry){0};
    *cap = 0;
    uint32_t s;
    uint32_t idx;
    uint32_t tab;
    if (!redraw_client_tab(core, client, &s, &idx, &tab)) {
        return;
    }
    const struct sessions_tab *w = sessions_core_tab(core, tab);
    if (w == nullptr) {
        return;
    }
    bool zoomed = (w->flags & SESSIONS_TAB_ZOOMED) != 0;
    uint32_t active;
    bool has_active = sessions_client_get_pane(core, client, &active);
    if (w->panes.len != 0) {
        g->panes = ALLOC_ZEROED(core->a, struct sessions_redraw_pane, w->panes.len);
        *cap = w->panes.len;
    }
    for (size_t i = 0; i < w->panes.len; i++) {
        const struct sessions_pane *p = sessions_core_pane(core, w->panes.items[i]);
        if (p == nullptr) {
            continue;
        }
        struct sessions_style sy;
        bool has_style = sessions_options_string_to_style(core, (struct sessions_place){SESSIONS_PLACE_PANE, p->id},
                                                          STR("pane-scrollbars-style"), nullptr, &sy);
        struct sessions_style sb = sessions_style_scrollbar(has_style ? &sy : nullptr);
        if (has_active && p->id == active) {
            g->active = g->npanes;
        }
        g->panes[g->npanes++] = (struct sessions_redraw_pane){
            .id = p->id,
            .xoff = p->xoff,
            .yoff = p->yoff,
            .sx = p->sx,
            .sy = p->sy,
            .visible = !zoomed || (w->has_active && w->active == p->id),
            .scrollbar = redraw_show_scrollbar(core, p->id, pane_scrollbars),
            .sb_width = sb.width < 0 ? 0 : (uint32_t)sb.width,
            .sb_pad = sb.pad < 0 ? 0 : (uint32_t)sb.pad,
            .status_size = (uint32_t)p->status_size,
        };
    }
    g->sx = w->sx;
    g->sy = w->sy;
    g->pane_status = pane_status;
    g->pane_scrollbars = pane_scrollbars;
    g->pane_scrollbars_pos = pos;
    g->indicators = sessions_options_get_number(core, (struct sessions_place){SESSIONS_PLACE_TAB, tab},
                                                STR("pane-border-indicators"));
}

static void redraw_ctx_drop(struct sessions_core *core, struct redraw_ctx *ctx) {
    if (ctx->panes_cap != 0) {
        ALLOC_DROP(core->a, ctx->geometry.panes, ctx->panes_cap);
    }
    ctx->geometry.panes = nullptr;
    ctx->panes_cap = 0;
}

// Sets up a redraw (screen_redraw_set_context); false when the client shows no tab.
static bool redraw_set_context(const struct sessions_core *core, uint32_t client, struct redraw_ctx *ctx) {
    uint32_t s;
    uint32_t idx;
    uint32_t tab;
    if (!redraw_client_tab(core, client, &s, &idx, &tab)) {
        return false;
    }
    uint32_t lines = sessions_status_line_size(core, client);
    if ((sessions_status_message_active(core, client) || sessions_status_prompt_active(core, client)) && lines == 0) {
        lines = 1;
    }
    *ctx = (struct redraw_ctx){.c = client, .statuslines = lines};
    ctx->statustop = lines != 0 && sessions_options_get_number(core, (struct sessions_place){SESSIONS_PLACE_SESSION, s},
                                                               STR("status-position")) == 0;
    struct sessions_place wo = {SESSIONS_PLACE_TAB, tab};
    uint32_t pane_status = (uint32_t)sessions_options_get_number(core, wo, STR("pane-border-status"));
    ctx->pane_lines = (uint32_t)sessions_options_get_number(core, wo, STR("pane-border-lines"));
    uint32_t pane_scrollbars = (uint32_t)sessions_options_get_number(core, wo, STR("pane-scrollbars"));
    uint32_t pos = (uint32_t)sessions_options_get_number(core, wo, STR("pane-scrollbars-position"));
    (void)sessions_tty_window_offset(core, client, &ctx->ox, &ctx->oy, &ctx->sx, &ctx->sy);
    redraw_geometry(core, client, pane_status, pane_scrollbars, pos, &ctx->geometry, &ctx->panes_cap);
    return true;
}

// The cell an option's style makes (style_apply with an options tree): the default cell with the
// style's colours and attributes, a format in it expanded with ft.
static struct sessions_grid_cell redraw_option_style(const struct sessions_core *core, struct sessions_place place,
                                                     str name, const struct sessions_format_tree *ft) {
    struct sessions_grid_cell gc = sessions_grid_default_cell;
    struct sessions_style sy;
    if (sessions_options_string_to_style(core, place, name, ft, &sy)) {
        gc.fg = sy.gc.fg;
        gc.bg = sy.gc.bg;
        gc.us = sy.gc.us;
        gc.attr |= sy.gc.attr;
    }
    return gc;
}

// The tab's fill-character, as a character; false for none.
static bool redraw_fill_character(const struct sessions_core *core, uint32_t tab, struct sessions_utf8_data *out) {
    const struct sessions_tab *w = sessions_core_tab(core, tab);
    if (w == nullptr || !w->has_fill_character) {
        return false;
    }
    struct sessions_utf8_list l;
    sessions_utf8_list_init(&l, core->a);
    sessions_utf8_fromcstr(buf_str(&w->fill_character), &l);
    bool has = l.len != 0;
    if (has) {
        *out = l.items[0];
    }
    sessions_utf8_list_drop(&l);
    return has;
}

// The client's terminal, looked up again after anything that may have changed the clients; false
// for no such client.
static bool redraw_tty(struct sessions_core *core, uint32_t client, struct sessions_ttyw *w) {
    return sessions_ttyw_get(core, client, w);
}

// The row a pane's status line is on.
static uint32_t redraw_status_row(const struct redraw_ctx *ctx, const struct sessions_redraw_pane *wpg) {
    return ctx->geometry.pane_status == SESSIONS_PANE_STATUS_TOP ? wpg->yoff - 1 : wpg->yoff + wpg->sy;
}

// Draws a pane's border status line into its status screen (screen_redraw_make_pane_status):
// whether it changed.
static bool redraw_make_pane_status(struct sessions_core *core, const struct redraw_ctx *ctx, size_t gi) {
    uint32_t client = ctx->c;
    const struct sessions_redraw_geometry *geo = &ctx->geometry;
    const struct sessions_redraw_pane *wpg = &geo->panes[gi];
    uint32_t wp = wpg->id;
    uint32_t s;
    uint32_t idx;
    uint32_t tab;
    if (!redraw_client_tab(core, client, &s, &idx, &tab)) {
        return false;
    }
    uint32_t width = wpg->sx < 4 ? 0 : wpg->sx + redraw_sb_w(wpg) - 2;

    struct sessions_format_tree ft;
    sessions_format_tree_init(&ft, core, &client, nullptr, SESSIONS_FORMAT_TAG_PANE | wp, SESSIONS_FORMAT_TREE_STATUS);
    struct sessions_winlink_ref wl = {s, idx};
    sessions_format_defaults(&ft, &client, &s, &wl, &wp);
    uint32_t active;
    bool is_active = sessions_client_get_pane(core, client, &active) && active == wp;
    struct sessions_grid_cell gc =
        redraw_option_style(core, (struct sessions_place){SESSIONS_PLACE_TAB, tab},
                            is_active ? STR("pane-active-border-style") : STR("pane-border-style"), &ft);
    struct buf expanded;
    buf_init(&expanded, core->a);
    sessions_format_tree_expand_time(
        &ft, sessions_options_get_string(core, (struct sessions_place){SESSIONS_PLACE_PANE, wp}, STR("pane-border-format")),
        &expanded);
    sessions_format_tree_drop(&ft);
    struct sessions_utf8_data fill;
    bool has_fill = redraw_fill_character(core, tab, &fill);
    uint32_t index;
    bool has_index = sessions_tab_pane_index(core, wp, &index);

    struct sessions_pane *p = sessions_core_pane(core, wp);
    if (p == nullptr) {
        buf_drop(&expanded);
        return false;
    }
    p->status_size = width;
    struct sessions_screen old = p->status_screen;
    sessions_screen_init(&p->status_screen, core->a, width, 1, 0);
    p->status_screen.mode = 0;

    struct sessions_screen_write w;
    struct sessions_write_target h = {.screen = &p->status_screen, .ops = nullptr, .self = nullptr};
    sessions_screen_write_start(&w, &h);
    for (uint32_t i = 0; i < width; i++) {
        size_t cell_type = sessions_redraw_type_of_cell(geo, wpg->xoff + 2 + i, redraw_status_row(ctx, wpg));
        sessions_redraw_border_set(has_fill ? &fill : nullptr, has_index, index, ctx->pane_lines, cell_type, &gc);
        sessions_screen_write_cell(&w, &h, &gc);
    }
    gc.attr &= (uint16_t)~SESSIONS_ATTR_CHARSET;
    sessions_screen_write_cursor_move(&w, &h, 0, 0, false);
    sessions_format_draw_text(core->a, &w, &h, &gc, width, buf_str(&expanded), nullptr);
    sessions_screen_write_stop(&w, &h);
    buf_drop(&expanded);

    bool changed = sessions_grid_differs(&p->status_screen.grid, &old.grid);
    sessions_screen_drop(&old);
    return changed;
}

// Draws one row of a pane's chrome, clipped to the client's view (screen_redraw_draw_pane_row).
static void redraw_draw_pane_row(struct sessions_core *core, const struct redraw_ctx *ctx, struct sessions_screen *s,
                                 uint32_t size, uint32_t xoff, uint32_t yoff) {
    if (xoff + size <= ctx->ox || xoff >= ctx->ox + ctx->sx || yoff < ctx->oy || yoff >= ctx->oy + ctx->sy) {
        return;
    }
    uint32_t i;
    uint32_t x;
    uint32_t width;
    if (xoff >= ctx->ox && xoff + size <= ctx->ox + ctx->sx) {
        // All visible.
        i = 0;
        x = xoff - ctx->ox;
        width = size;
    } else if (xoff < ctx->ox && xoff + size > ctx->ox + ctx->sx) {
        // Neither edge visible.
        i = ctx->ox;
        x = 0;
        width = ctx->sx;
    } else if (xoff < ctx->ox) {
        // The left not visible.
        i = ctx->ox - xoff;
        x = 0;
        width = size - i;
    } else {
        // The right not visible.
        i = 0;
        x = xoff - ctx->ox;
        width = size - x;
    }
    if (ctx->statustop) {
        yoff += ctx->statuslines;
    }
    struct sessions_ttyw w;
    if (redraw_tty(core, ctx->c, &w)) {
        sessions_ttyw_draw_line(&w, (struct sessions_tty_src){.given = s}, i, 0, width, x, yoff - ctx->oy,
                                &sessions_grid_default_cell, nullptr);
    }
}

// Draws every visible pane's status line (screen_redraw_draw_pane_status).
static void redraw_draw_pane_status(struct sessions_core *core, const struct redraw_ctx *ctx) {
    for (size_t i = 0; i < ctx->geometry.npanes; i++) {
        const struct sessions_redraw_pane *wpg = &ctx->geometry.panes[i];
        if (!wpg->visible) {
            continue;
        }
        struct sessions_pane *p = sessions_core_pane(core, wpg->id);
        if (p == nullptr) {
            continue;
        }
        redraw_draw_pane_row(core, ctx, &p->status_screen, (uint32_t)p->status_size, wpg->xoff + 2,
                             redraw_status_row(ctx, wpg));
    }
    sessions_tty_cursor(core, ctx->c, 0, 0);
}

// Draws the status line, message or prompt, and the pane status lines, into their screens; clears
// the flags of what didn't change (screen_redraw_update).
static uint64_t redraw_update(struct sessions_core *core, struct redraw_ctx *ctx, uint64_t flags) {
    uint32_t c = ctx->c;
    bool redraw;
    if (sessions_status_message_active(core, c)) {
        redraw = sessions_status_message_redraw(core, c);
    } else if (sessions_status_prompt_active(core, c)) {
        redraw = sessions_status_prompt_redraw(core, c);
    } else {
        redraw = sessions_status_redraw(core, c);
    }
    if (!redraw && (flags & SESSIONS_CLIENT_REDRAWSTATUSALWAYS) == 0) {
        flags &= ~SESSIONS_CLIENT_REDRAWSTATUS;
    }

    const struct sessions_client *cl = sessions_core_client(core, c);
    if (cl != nullptr && cl->overlay != nullptr) {
        flags |= SESSIONS_CLIENT_REDRAWOVERLAY;
    }

    if (ctx->geometry.pane_status != SESSIONS_PANE_STATUS_OFF) {
        bool changed = false;
        for (size_t gi = 0; gi < ctx->geometry.npanes; gi++) {
            if (redraw_make_pane_status(core, ctx, gi)) {
                changed = true;
            }
        }
        // The status lines' widths are the panes' now.
        for (size_t gi = 0; gi < ctx->geometry.npanes; gi++) {
            const struct sessions_pane *p = sessions_core_pane(core, ctx->geometry.panes[gi].id);
            if (p != nullptr) {
                ctx->geometry.panes[gi].status_size = (uint32_t)p->status_size;
            }
        }
        if (changed) {
            flags |= SESSIONS_CLIENT_REDRAWBORDERS;
        }
    }
    return flags;
}

// The style of a pane's borders, made once a redraw (screen_redraw_draw_borders_style).
static struct sessions_grid_cell redraw_borders_style(struct sessions_core *core, const struct redraw_ctx *ctx,
                                                      uint32_t x, uint32_t y, size_t gi) {
    const struct sessions_redraw_pane *wpg = &ctx->geometry.panes[gi];
    struct sessions_pane *p = sessions_core_pane(core, wpg->id);
    if (p != nullptr && p->has_border_cell) {
        return p->border_cell;
    }
    uint32_t s;
    uint32_t idx;
    uint32_t tab;
    if (!redraw_client_tab(core, ctx->c, &s, &idx, &tab)) {
        return sessions_grid_default_cell;
    }
    const struct sessions_redraw_pane *active = &ctx->geometry.panes[ctx->geometry.active];
    str name = sessions_redraw_check_is(&ctx->geometry, x, y, active) ? STR("pane-active-border-style")
                                                                       : STR("pane-border-style");
    struct sessions_format_tree ft;
    struct sessions_winlink_ref wl = {s, idx};
    uint32_t client = ctx->c;
    uint32_t pane = wpg->id;
    sessions_format_tree_init_defaults(&ft, core, nullptr, &client, &s, &wl, &pane);
    struct sessions_grid_cell gc = redraw_option_style(core, (struct sessions_place){SESSIONS_PLACE_TAB, tab}, name, &ft);
    sessions_format_tree_drop(&ft);
    p = sessions_core_pane(core, wpg->id);
    if (p != nullptr) {
        p->border_cell = gc;
        p->has_border_cell = true;
    }
    return gc;
}

// The arrow a border shows beside the active pane, if pane-border-indicators asks
// (screen_redraw_draw_border_arrows).
static void redraw_border_arrows(const struct redraw_ctx *ctx, uint32_t i, uint32_t j, size_t cell_type, bool has_gi,
                                 size_t gi, struct sessions_grid_cell *gc) {
    const struct sessions_redraw_geometry *geo = &ctx->geometry;
    if (!has_gi) {
        return;
    }
    const struct sessions_redraw_pane *wp = &geo->panes[gi];
    const struct sessions_redraw_pane *active = &geo->panes[geo->active];
    uint32_t x = ctx->ox + i;
    uint32_t y = ctx->oy + j;
    if (i != wp->xoff + 1 && j != wp->yoff + 1) {
        return;
    }
    if (geo->indicators != SESSIONS_PANE_BORDER_ARROWS && geo->indicators != SESSIONS_PANE_BORDER_BOTH) {
        return;
    }
    enum sessions_redraw_border border = sessions_redraw_pane_border(geo, active, x, y);
    if (border == SESSIONS_BORDER_INSIDE) {
        return;
    }
    bool first = geo->active == 0;
    bool arrows = false;
    if (i == wp->xoff + 1) {
        if (border == SESSIONS_BORDER_OUTSIDE) {
            if (sessions_redraw_two_panes(geo, 1)) {
                border = first ? SESSIONS_BORDER_BOTTOM : SESSIONS_BORDER_TOP;
                arrows = true;
            }
        } else if (cell_type == SESSIONS_CELL_LEFTRIGHT ||
                   (cell_type == SESSIONS_CELL_TOPJOIN && border == SESSIONS_BORDER_BOTTOM) ||
                   (cell_type == SESSIONS_CELL_BOTTOMJOIN && border == SESSIONS_BORDER_TOP)) {
            arrows = true;
        }
    }
    if (j == wp->yoff + 1) {
        if (border == SESSIONS_BORDER_OUTSIDE) {
            if (sessions_redraw_two_panes(geo, 0)) {
                border = first ? SESSIONS_BORDER_RIGHT : SESSIONS_BORDER_LEFT;
                arrows = true;
            }
        } else if (cell_type == SESSIONS_CELL_TOPBOTTOM ||
                   (cell_type == SESSIONS_CELL_LEFTJOIN && border == SESSIONS_BORDER_RIGHT) ||
                   (cell_type == SESSIONS_CELL_RIGHTJOIN && border == SESSIONS_BORDER_LEFT)) {
            arrows = true;
        }
    }
    if (arrows) {
        gc->attr |= SESSIONS_ATTR_CHARSET;
        gc->data = sessions_utf8_one((uint8_t)redraw_border_markers[border]);
    }
}

// The style of a border cell beside no pane, made once a redraw.
static struct sessions_grid_cell redraw_no_pane_style(struct sessions_core *core, struct redraw_ctx *ctx, uint32_t s,
                                                      uint32_t idx, uint32_t tab) {
    if (!ctx->has_no_pane_gc) {
        struct sessions_format_tree ft;
        struct sessions_winlink_ref wl = {s, idx};
        uint32_t client = ctx->c;
        sessions_format_tree_init_defaults(&ft, core, nullptr, &client, &s, &wl, nullptr);
        struct sessions_grid_cell gc = sessions_grid_default_cell;
        struct sessions_style sy;
        if (sessions_options_string_to_style(core, (struct sessions_place){SESSIONS_PLACE_TAB, tab},
                                             STR("pane-border-style"), &ft, &sy)) {
            sessions_style_add(&gc, &sy);
        }
        sessions_format_tree_drop(&ft);
        ctx->no_pane_gc = gc;
        ctx->has_no_pane_gc = true;
    }
    return ctx->no_pane_gc;
}

// Draws one border cell (screen_redraw_draw_borders_cell).
static void redraw_draw_borders_cell(struct sessions_core *core, struct redraw_ctx *ctx, uint32_t i, uint32_t j) {
    uint32_t c = ctx->c;
    uint32_t x = ctx->ox + i;
    uint32_t y = ctx->oy + j;
    struct sessions_ttyw w;
    if (!redraw_tty(core, c, &w)) {
        return;
    }
    if (sessions_ttyw_has_overlay_check(&w)) {
        struct sessions_visible_ranges r;
        sessions_ttyw_check_overlay_range(&w, x, y, 1, &r);
        if (sessions_visible_ranges_empty(&r)) {
            return;
        }
    }

    bool has_gi;
    size_t gi;
    size_t cell_type = sessions_redraw_check_cell(&ctx->geometry, x, y, &has_gi, &gi);
    if (cell_type == SESSIONS_CELL_INSIDE || cell_type == SESSIONS_CELL_SCROLLBAR) {
        return;
    }
    uint32_t s;
    uint32_t idx;
    uint32_t tab;
    if (!redraw_client_tab(core, c, &s, &idx, &tab)) {
        return;
    }

    struct sessions_grid_cell gc;
    if (!has_gi) {
        gc = redraw_no_pane_style(core, ctx, s, idx, tab);
    } else {
        gc = redraw_borders_style(core, ctx, x, y, gi);
        const struct sessions_server_state *server = core->server;
        if (server != nullptr && server->has_marked && sessions_server_is_marked(core, s, idx, server->marked.pane)) {
            for (size_t k = 0; k < ctx->geometry.npanes; k++) {
                const struct sessions_redraw_pane *mg = &ctx->geometry.panes[k];
                if (mg->id == server->marked.pane) {
                    if (sessions_redraw_check_is(&ctx->geometry, x, y, mg)) {
                        gc.attr ^= SESSIONS_ATTR_REVERSE;
                    }
                    break;
                }
            }
        }
    }
    uint32_t index = 0;
    bool has_index = has_gi && sessions_tab_pane_index(core, ctx->geometry.panes[gi].id, &index);
    struct sessions_utf8_data fill;
    bool has_fill = redraw_fill_character(core, tab, &fill);
    sessions_redraw_border_set(has_fill ? &fill : nullptr, has_index, index, ctx->pane_lines, cell_type, &gc);

    if (!redraw_tty(core, c, &w)) {
        return;
    }
    bool isolates = cell_type == SESSIONS_CELL_TOPBOTTOM && (w.c->flags & SESSIONS_CLIENT_UTF8) != 0 &&
                    sessions_ttyw_has(&w, SESSIONS_TTYC_BIDI);
    uint32_t row = ctx->statustop ? ctx->statuslines + j : j;
    sessions_ttyw_set_line_size(&w, row, 0);
    sessions_tty_cursor(core, c, i, row);
    if (!redraw_tty(core, c, &w)) {
        return;
    }
    if (isolates) {
        sessions_ttyw_puts(&w, (str){redraw_end_isolate, sizeof redraw_end_isolate});
    }
    redraw_border_arrows(ctx, i, j, cell_type, has_gi, gi, &gc);
    sessions_ttyw_cell(&w, &gc, &sessions_grid_default_cell, nullptr, nullptr);
    if (isolates) {
        sessions_ttyw_puts(&w, (str){redraw_start_isolate, sizeof redraw_start_isolate});
    }
}

// Draws the borders (screen_redraw_draw_borders).
static void redraw_draw_borders(struct sessions_core *core, struct redraw_ctx *ctx) {
    for (size_t i = 0; i < ctx->geometry.npanes; i++) {
        struct sessions_pane *p = sessions_core_pane(core, ctx->geometry.panes[i].id);
        if (p != nullptr) {
            p->has_border_cell = false;
        }
    }
    const struct sessions_client *cl = sessions_core_client(core, ctx->c);
    if (cl == nullptr) {
        return;
    }
    uint32_t sx = cl->tty->sx;
    uint32_t sy = cl->tty->sy;
    uint32_t rows = sy > ctx->statuslines ? sy - ctx->statuslines : 0;
    for (uint32_t j = 0; j < rows; j++) {
        for (uint32_t i = 0; i < sx; i++) {
            redraw_draw_borders_cell(core, ctx, i, j);
        }
    }
}

// Draws one pane (screen_redraw_draw_pane).
static void redraw_draw_pane(struct sessions_core *core, const struct redraw_ctx *ctx,
                             const struct sessions_redraw_pane *wpg) {
    uint32_t c = ctx->c;
    uint32_t wp = wpg->id;
    struct sessions_pane *p = sessions_core_pane(core, wp);
    if (p == nullptr) {
        return;
    }
    if (sessions_screen_sync_expired(&p->base)) {
        sessions_log_debug("screen_write_stop_sync: %%%u stopped sync mode", wp);
    }
    if (wpg->xoff + wpg->sx <= ctx->ox || wpg->xoff >= ctx->ox + ctx->sx) {
        return;
    }
    uint32_t top = ctx->statustop ? ctx->statuslines : 0;
    for (uint32_t j = 0; j < wpg->sy; j++) {
        if (wpg->yoff + j < ctx->oy || wpg->yoff + j >= ctx->oy + ctx->sy) {
            continue;
        }
        uint32_t y = top + wpg->yoff + j - ctx->oy;
        uint32_t x;
        uint32_t width;
        if (wpg->xoff >= ctx->ox && wpg->xoff + wpg->sx <= ctx->ox + ctx->sx) {
            x = wpg->xoff - ctx->ox;
            width = wpg->sx;
        } else if (wpg->xoff < ctx->ox && wpg->xoff + wpg->sx > ctx->ox + ctx->sx) {
            x = 0;
            width = ctx->sx;
        } else if (wpg->xoff < ctx->ox) {
            x = 0;
            width = wpg->sx - (ctx->ox - wpg->xoff);
        } else {
            x = wpg->xoff - ctx->ox;
            width = ctx->sx - x;
        }

        struct sessions_grid_cell defaults;
        sessions_tty_default_colours(core, wp, &defaults);
        struct sessions_ttyw w;
        if (!redraw_tty(core, c, &w)) {
            return;
        }
        struct sessions_visible_ranges r;
        sessions_ttyw_check_overlay_range(&w, x, y, width, &r);
        for (size_t k = 0; k < r.count; k++) {
            uint32_t px = r.ranges[k].px;
            uint32_t nx = r.ranges[k].nx;
            if (nx == 0) {
                continue;
            }
            p = sessions_core_pane(core, wp);
            if (p == nullptr || !redraw_tty(core, c, &w)) {
                return;
            }
            uint32_t from = px - wpg->xoff;
            struct sessions_tty_src src = {.given = nullptr, .pane = wp};
            sessions_ttyw_draw_line(&w, src, from, j, nx, px, y, &defaults, &p->palette);
            sessions_ttyw_draw_placeholders(&w, src, from, j, nx, px, y);
        }
    }
    sessions_tty_draw_images(core, c, wp);
}

// Draws the visible panes (screen_redraw_draw_panes).
static void redraw_draw_panes(struct sessions_core *core, const struct redraw_ctx *ctx) {
    for (size_t i = 0; i < ctx->geometry.npanes; i++) {
        if (ctx->geometry.panes[i].visible) {
            redraw_draw_pane(core, ctx, &ctx->geometry.panes[i]);
        }
    }
}

// A scrollbar's place and slider (screen_redraw_draw_scrollbar's arguments).
struct redraw_scrollbar {
    int64_t sb_x;
    int64_t sb_y;
    uint32_t sb_h;
    uint32_t slider_h;
    uint32_t slider_y;
};

// Draws a scrollbar's cells (screen_redraw_draw_scrollbar).
static void redraw_draw_scrollbar(struct sessions_core *core, const struct redraw_ctx *ctx,
                                  const struct sessions_redraw_pane *wpg, const struct redraw_scrollbar *sb) {
    uint32_t c = ctx->c;
    int64_t sb_y = sb->sb_y;
    int64_t sy = ctx->sy;
    if (ctx->statustop) {
        sb_y += ctx->statuslines;
        sy += ctx->statuslines;
    }
    int64_t ox = ctx->ox;
    int64_t oy = ctx->oy;
    int64_t sx = ctx->sx;
    int64_t xoff = wpg->xoff;
    int64_t yoff = wpg->yoff;
    int64_t sb_w = wpg->sb_width;
    int64_t sb_pad = wpg->sb_pad;

    struct sessions_style style;
    bool has_style = sessions_options_string_to_style(core, (struct sessions_place){SESSIONS_PLACE_PANE, wpg->id},
                                                      STR("pane-scrollbars-style"), nullptr, &style);
    struct sessions_grid_cell gc = sessions_style_scrollbar(has_style ? &style : nullptr).gc;
    struct sessions_grid_cell slgc = gc;
    slgc.fg = gc.bg;
    slgc.bg = gc.fg;

    int64_t imax = sb_w + sb_pad;
    if (imax + sb->sb_x > sx) {
        imax = sx - sb->sb_x;
    }
    int64_t jmax = sb->sb_h;
    if (jmax + sb_y > sy) {
        jmax = sy - sb_y;
    }

    for (int64_t j = 0; j < jmax; j++) {
        int64_t py = sb_y + j;
        for (int64_t i = 0; i < imax; i++) {
            int64_t px = sb->sb_x + i;
            if (px < xoff - ox - sb_w - sb_pad || px >= sx || px < 0 || py < yoff - oy - 1 || py >= sy || py < 0) {
                continue;
            }
            struct sessions_ttyw w;
            if (!redraw_tty(core, c, &w)) {
                return;
            }
            sessions_ttyw_set_line_size(&w, (uint32_t)py, 0);
            sessions_tty_cursor(core, c, (uint32_t)px, (uint32_t)py);
            if (!redraw_tty(core, c, &w)) {
                return;
            }
            bool pad = ctx->geometry.pane_scrollbars_pos == SESSIONS_PANE_SCROLLBARS_LEFT
                           ? i >= sb_w && i < sb_w + sb_pad
                           : i < sb_pad;
            const struct sessions_grid_cell *cell = &gc;
            if (pad) {
                cell = &sessions_grid_default_cell;
            } else if ((uint32_t)j >= sb->slider_y && (uint32_t)j < sb->slider_y + sb->slider_h) {
                cell = &slgc;
            }
            sessions_ttyw_cell(&w, cell, &sessions_grid_default_cell, nullptr, nullptr);
        }
    }
}

// Draws a pane's scrollbar (screen_redraw_draw_pane_scrollbar).
static void redraw_draw_pane_scrollbar(struct sessions_core *core, const struct redraw_ctx *ctx,
                                       const struct sessions_redraw_pane *wpg) {
    uint32_t wp = wpg->id;
    struct redraw_scrollbar sb = {.sb_h = wpg->sy};
    struct sessions_redraw_history history = {0};
    struct sessions_redraw_copy copy = {0};
    bool has_copy = redraw_in_copy_mode(core, wp);
    if (!has_copy) {
        if (ctx->geometry.pane_scrollbars == SESSIONS_PANE_SCROLLBARS_MODAL) {
            return;
        }
        const struct sessions_pane *p = sessions_core_pane(core, wp);
        if (p == nullptr) {
            return;
        }
        const struct sessions_screen *s = sessions_pane_shown_screen(p);
        history = (struct sessions_redraw_history){s->grid.sy, s->grid.hsize};
    } else {
        uint32_t offset;
        uint32_t size;
        if (!sessions_copy_current_offset(core, wp, &offset, &size)) {
            return;
        }
        copy = (struct sessions_redraw_copy){(int32_t)offset, (int32_t)size};
    }
    sessions_redraw_slider(sb.sb_h, has_copy ? nullptr : &history, has_copy ? &copy : nullptr, &sb.slider_h,
                           &sb.slider_y);

    int64_t sb_w = wpg->sb_width;
    int64_t sb_pad = wpg->sb_pad;
    sb.sb_x = ctx->geometry.pane_scrollbars_pos == SESSIONS_PANE_SCROLLBARS_LEFT
                  ? (int64_t)wpg->xoff - sb_w - sb_pad - (int64_t)ctx->ox
                  : (int64_t)wpg->xoff + (int64_t)wpg->sx - (int64_t)ctx->ox;
    sb.sb_y = (int64_t)wpg->yoff - (int64_t)ctx->oy;
    redraw_draw_scrollbar(core, ctx, wpg, &sb);

    struct sessions_pane *p = sessions_core_pane(core, wp);
    if (p != nullptr) {
        p->sb_slider_y = sb.slider_y;
        p->sb_slider_h = sb.slider_h;
    }
}

// Draws every visible pane's scrollbar (screen_redraw_draw_pane_scrollbars).
static void redraw_draw_pane_scrollbars(struct sessions_core *core, const struct redraw_ctx *ctx) {
    for (size_t i = 0; i < ctx->geometry.npanes; i++) {
        const struct sessions_redraw_pane *wpg = &ctx->geometry.panes[i];
        if (wpg->scrollbar && wpg->visible) {
            redraw_draw_pane_scrollbar(core, ctx, wpg);
        }
    }
}

// Draws the status line, or the message or prompt over it (screen_redraw_draw_status).
static void redraw_draw_status(struct sessions_core *core, const struct redraw_ctx *ctx) {
    uint32_t c = ctx->c;
    const struct sessions_client *cl = sessions_core_client(core, c);
    if (cl == nullptr || sessions_status_get(core, c) == nullptr) {
        return;
    }
    uint32_t y = ctx->statustop ? 0 : cl->tty->sy - ctx->statuslines;
    struct sessions_client_status *st = sessions_status_of(core, c);
    // The active screen: the message's or prompt's while one shows.
    struct sessions_screen *screen;
    if (st->has_active) {
        screen = &st->active;
    } else if (st->has_screen) {
        screen = &st->screen;
    } else {
        return;
    }
    for (uint32_t i = 0; i < ctx->statuslines; i++) {
        struct sessions_ttyw w;
        if (!redraw_tty(core, c, &w)) {
            return;
        }
        sessions_ttyw_draw_line(&w, (struct sessions_tty_src){.given = screen}, 0, i, UINT32_MAX, 0, y + i,
                                &sessions_grid_default_cell, nullptr);
    }
}

// Starts a redraw on the terminal: a synchronized update, and its modes as they are.
static bool redraw_begin(struct sessions_core *core, uint32_t client) {
    struct sessions_ttyw w;
    if (!redraw_tty(core, client, &w)) {
        return false;
    }
    sessions_ttyw_sync_start(&w);
    sessions_tty_update_mode(core, client, w.tty->mode, SESSIONS_TTY_CURSOR_NONE, 0);
    return true;
}

static void redraw_log(const struct sessions_core *core, uint32_t client, const char *what) {
    const struct sessions_client *cl = sessions_core_client(core, client);
    str name = cl == nullptr ? STR("") : buf_str(&cl->name);
    sessions_log_debug("%.*s: redrawing %s", (int)name.len, name.ptr, what);
}

void sessions_screen_redraw_screen(struct sessions_core *core, uint32_t client) {
    const struct sessions_client *cl = sessions_core_client(core, client);
    if (cl == nullptr || (cl->flags & SESSIONS_CLIENT_SUSPENDED) != 0) {
        return;
    }
    uint64_t flags = cl->flags;
    struct redraw_ctx ctx;
    if (!redraw_set_context(core, client, &ctx)) {
        return;
    }
    flags = redraw_update(core, &ctx, flags);
    if ((flags & SESSIONS_CLIENT_ALLREDRAWFLAGS) == 0 || !redraw_begin(core, client)) {
        redraw_ctx_drop(core, &ctx);
        return;
    }

    if ((flags & (SESSIONS_CLIENT_REDRAWWINDOW | SESSIONS_CLIENT_REDRAWBORDERS)) != 0) {
        redraw_log(core, client, "borders");
        redraw_draw_borders(core, &ctx);
        if (ctx.geometry.pane_status != SESSIONS_PANE_STATUS_OFF) {
            redraw_draw_pane_status(core, &ctx);
        }
        redraw_draw_pane_scrollbars(core, &ctx);
    }
    if ((flags & SESSIONS_CLIENT_REDRAWWINDOW) != 0) {
        redraw_log(core, client, "panes");
        redraw_draw_panes(core, &ctx);
        redraw_draw_pane_scrollbars(core, &ctx);
    }
    if (ctx.statuslines != 0 && (flags & (SESSIONS_CLIENT_REDRAWSTATUS | SESSIONS_CLIENT_REDRAWSTATUSALWAYS)) != 0) {
        redraw_log(core, client, "status");
        redraw_draw_status(core, &ctx);
    }
    if ((flags & SESSIONS_CLIENT_REDRAWOVERLAY) != 0) {
        cl = sessions_core_client(core, client);
        if (cl != nullptr && cl->overlay != nullptr) {
            redraw_log(core, client, "overlay");
            sessions_client_overlay_draw(core, client);
        }
    }
    sessions_tty_reset(core, client);
    redraw_ctx_drop(core, &ctx);
}

void sessions_screen_redraw_pane(struct sessions_core *core, uint32_t client, uint32_t pane, bool scrollbar_only) {
    struct redraw_ctx ctx;
    if (!redraw_set_context(core, client, &ctx)) {
        return;
    }
    const struct sessions_redraw_pane *wpg = nullptr;
    for (size_t i = 0; i < ctx.geometry.npanes; i++) {
        if (ctx.geometry.panes[i].id == pane) {
            wpg = &ctx.geometry.panes[i];
            break;
        }
    }
    if (wpg == nullptr || !wpg->visible || !redraw_begin(core, client)) {
        redraw_ctx_drop(core, &ctx);
        return;
    }
    if (!scrollbar_only) {
        redraw_draw_pane(core, &ctx, wpg);
    }
    if (wpg->scrollbar) {
        redraw_draw_pane_scrollbar(core, &ctx, wpg);
    }
    sessions_tty_reset(core, client);
    redraw_ctx_drop(core, &ctx);
}
