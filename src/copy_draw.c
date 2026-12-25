// Drawing copy mode's view (window-copy.c's window_copy_write_line and its callers; the Rust's
// ui/copy/draw.rs and shim.rs): each line of the backing the view shows, with search matches, the
// current match and the mark in their styles, the position indicator on the top line and a `$`
// where the cursor is past the line's end.
//
// From tmux's window-copy.c:
// Copyright (c) 2007 Nicholas Marriott <nicholas.marriott@gmail.com>
// ISC licence: see COPYING.
#include "sessions/copy.h"

#include "sessions/core.h"
#include "sessions/format.h"
#include "sessions/format_draw.h"
#include "sessions/options.h"
#include "sessions/pane.h"
#include "vt/screen_write.h"
#include "sessions/style.h"

// A style option of the pane's tab as a cell (style_apply(gc, oo, name, ft)): its text expanded as
// a format when it holds one, parsed over the default cell.
static struct vt_grid_cell copy_style_option(const struct sessions_core *core, uint32_t pane, str name) {
    const struct sessions_pane *p = sessions_core_pane(core, pane);
    struct sessions_place place = {.kind = SESSIONS_PLACE_GLOBAL_TAB};
    if (p != nullptr) {
        place = (struct sessions_place){.kind = SESSIONS_PLACE_TAB, .id = p->tab};
    }
    str text = sessions_options_get_string(core, place, name);
    struct buf expanded;
    buf_init(&expanded, core->a);
    if (str_find(text, STR("#{")) < text.len) {
        struct sessions_format_context ctx = {.has_pane = true, .pane = pane};
        if (p != nullptr) {
            ctx.has_tab = true;
            ctx.tab = p->tab;
        }
        sessions_format_expand(core, &ctx, text, &expanded);
        text = buf_str(&expanded);
    }
    struct sessions_style sy = sessions_style_from_cell(&vt_grid_default_cell);
    struct vt_grid_cell gc = vt_grid_default_cell;
    struct error err;
    if (sessions_style_parse(&sy, &vt_grid_default_cell, text, &err) == status_ok) {
        sessions_style_apply(&gc, &sy);
    } else {
        sessions_style_apply(&gc, nullptr);
    }
    buf_drop(&expanded);
    return gc;
}

static struct vt_grid_cell copy_style_cell(const struct sessions_core *core, uint32_t pane, str name) {
    struct vt_grid_cell gc = copy_style_option(core, pane, name);
    gc.flags |= VT_GRID_FLAG_NOPALETTE;
    return gc;
}

void sessions_copy_styles_read(const struct sessions_core *core, uint32_t pane, struct sessions_copy_styles *out) {
    out->position = copy_style_cell(core, pane, STR("copy-mode-position-style"));
    out->matched = copy_style_cell(core, pane, STR("copy-mode-match-style"));
    out->current = copy_style_cell(core, pane, STR("copy-mode-current-match-style"));
    out->mark = copy_style_cell(core, pane, STR("copy-mode-mark-style"));
    out->selection = copy_style_cell(core, pane, STR("copy-mode-selection-style"));
}

// A cell's colours from a style's, swapped when inv.
static void copy_take_style(struct vt_grid_cell *gc, const struct vt_grid_cell *from, bool inv) {
    gc->attr = from->attr;
    if (inv) {
        gc->fg = from->bg;
        gc->bg = from->fg;
    } else {
        gc->fg = from->fg;
        gc->bg = from->bg;
    }
}

// A cell's look from the mark and the search marks (window_copy_update_style): the mark's line in
// the mark style (its cell reversed), a match in the match style, the match at the cursor in the
// current match style.
static void copy_update_style(const struct sessions_copy_mode *c, uint32_t fx, uint32_t fy,
                              struct vt_grid_cell *gc, const struct sessions_copy_styles *styles) {
    bool inv = false;
    if (c->showmark && fy == c->my) {
        if (fx == c->mx) {
            inv = true;
        }
        copy_take_style(gc, &styles->mark, inv);
    }

    if (c->searchmark == nullptr) {
        return;
    }
    size_t current;
    if (!sessions_copy_search_mark_at(c, fx, fy, &current)) {
        return;
    }
    uint8_t mark = c->searchmark[current];
    if (mark == 0) {
        return;
    }

    uint32_t cy = sessions_copy_hsize(c) - c->oy + c->cy;
    size_t cursor;
    if (sessions_copy_search_mark_at(c, c->cx, cy, &cursor)) {
        bool found = false;
        if (cursor != 0 && c->keys == SESSIONS_MODE_KEYS_EMACS && c->searchdirection) {
            if (c->searchmark[cursor - 1] == mark) {
                cursor--;
                found = true;
            }
        } else if (c->searchmark[cursor] == mark) {
            found = true;
        }
        if (found) {
            size_t start;
            size_t end;
            sessions_copy_match_start_end(c, cursor, &start, &end);
            if (current >= start && current <= end) {
                copy_take_style(gc, &styles->current, inv);
                return;
            }
        }
    }
    copy_take_style(gc, &styles->matched, inv);
}

void sessions_copy_flush(struct sessions_copy_mode *c, struct sessions_core *core) {
    if (!c->dirty) {
        return;
    }
    sessions_copy_render(c, core);
    struct sessions_pane *p = sessions_core_pane(core, c->pane);
    if (p != nullptr) {
        p->flags |= SESSIONS_PANE_REDRAW | SESSIONS_PANE_REDRAWSCROLLBAR;
    }
}

struct copy_extras {
    struct allocator *a;
    struct sessions_format_extra *items;
    size_t len;
    size_t cap;
};

// Each field kept as its own copy, both key and value.
static void copy_extras_add(void *arg, str key, str value) {
    struct copy_extras *e = arg;
    if (e->len == e->cap) {
        size_t cap = e->cap == 0 ? 32 : e->cap * 2;
        e->items = e->cap == 0 ? ALLOC(e->a, struct sessions_format_extra, cap)
                               : ALLOC_RESIZE(e->a, e->items, e->cap, cap);
        e->cap = cap;
    }
    char *k = ALLOC(e->a, char, key.len + value.len + 1);
    for (size_t i = 0; i < key.len; i++) {
        k[i] = key.ptr[i];
    }
    for (size_t i = 0; i < value.len; i++) {
        k[key.len + i] = value.ptr[i];
    }
    e->items[e->len] = (struct sessions_format_extra){
        .key = (str){.ptr = k, .len = key.len},
        .value = (str){.ptr = &k[key.len], .len = value.len},
    };
    e->len++;
}

static void copy_extras_drop(struct copy_extras *e) {
    for (size_t i = 0; i < e->len; i++) {
        ALLOC_DROP(e->a, (char *)e->items[i].key.ptr, e->items[i].key.len + e->items[i].value.len + 1);
    }
    if (e->items != nullptr) {
        ALLOC_DROP(e->a, e->items, e->cap);
    }
}

// copy-mode-position-format expanded for the pane with copy mode's own fields added
// (format_create_defaults, which adds the mode's formats, then format_expand): the mode may not be
// in the pane yet, so it gives its fields itself. False when empty.
static bool copy_position_format(const struct sessions_copy_mode *c, const struct sessions_core *core,
                                 struct buf *out) {
    str template = sessions_options_get_string(core, (struct sessions_place){.kind = SESSIONS_PLACE_PANE, .id = c->pane},
                                               STR("copy-mode-position-format"));
    if (template.len == 0) {
        return false;
    }
    struct sessions_format_context ctx = {.has_pane = true, .pane = c->pane};
    const struct sessions_pane *p = sessions_core_pane(core, c->pane);
    if (p != nullptr) {
        ctx.has_tab = true;
        ctx.tab = p->tab;
    }
    struct copy_extras e = {.a = core->a};
    sessions_copy_formats_each(c, core, copy_extras_add, &e);
    sessions_format_expand_with(core, &ctx, e.items, e.len, template, out);
    copy_extras_drop(&e);
    return out->len != 0;
}

void sessions_copy_render(struct sessions_copy_mode *c, const struct sessions_core *core) {
    c->dirty = false;
    struct sessions_copy_styles styles;
    sessions_copy_styles_read(core, c->pane, &styles);
    if (c->screen.has_sel) {
        c->screen.sel.cell = styles.selection;
    }
    struct buf position;
    buf_init(&position, c->a);
    bool has_position = !c->hide_position && copy_position_format(c, core, &position);

    uint32_t sx = sessions_copy_sx(c);
    uint32_t sy = sessions_copy_sy(c);
    uint32_t top = sessions_copy_hsize(c) - c->oy;
    struct vt_write_target h = {.screen = &c->screen, .ops = nullptr, .self = nullptr};
    struct vt_screen_write w;
    vt_screen_write_start(&w, &h);
    for (uint32_t py = 0; py < sy; py++) {
        // Row py of the view from line top + py of the backing (window_copy_write_one): a
        // character that would run past the edge is left out.
        uint32_t fy = top + py;
        vt_screen_write_cursor_move(&w, &h, 0, (int32_t)py, false);
        for (uint32_t fx = 0; fx < sx; fx++) {
            struct vt_grid_cell gc;
            vt_grid_get_cell(&c->backing.grid, fx, fy, &gc);
            if (fx + gc.data.width <= sx) {
                copy_update_style(c, fx, fy, &gc, &styles);
                vt_screen_write_cell(&w, &h, &gc);
            }
        }
        // A row that goes on in the next does so here too, but the top one with the position written over its end.
        const struct vt_grid_line *from = vt_grid_peek_line(&c->backing.grid, fy);
        struct vt_grid_line *to = vt_grid_get_line(&c->screen.grid, c->screen.grid.hsize + py);
        to->flags &= ~VT_GRID_LINE_WRAPPED;
        if (from != nullptr && (py != 0 || !has_position)) {
            to->flags |= from->flags & VT_GRID_LINE_WRAPPED;
        }
    }
    if (c->screen.rupper < c->screen.rlower && has_position) {
        // format_draw from the top left of the view.
        vt_screen_write_cursor_move(&w, &h, 0, 0, false);
        sessions_format_draw_text(c->a, &w, &h, &styles.position, sx, buf_str(&position), nullptr);
    }
    if (c->cx == sx) {
        vt_screen_write_cursor_move(&w, &h, (int32_t)sx - 1, (int32_t)c->cy, false);
        vt_screen_write_putc(&w, &h, &vt_grid_default_cell, '$');
    }
    vt_screen_write_cursor_move(&w, &h, (int32_t)c->cx, (int32_t)c->cy, false);
    vt_screen_write_stop(&w, &h);
    buf_drop(&position);
}
