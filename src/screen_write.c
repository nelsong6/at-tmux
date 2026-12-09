// Writing into a screen: what input.c and the core draw through.
//
// From tmux's screen-write.c:
// Copyright (c) 2007 Nicholas Marriott <nicholas.marriott@gmail.com>
// ISC licence: see COPYING.
#include "sessions/screen_write.h"

#include "sessions/colour.h"

#include <string.h>

// The target's answers, the defaults where it gives none.

static bool screen_write_is_pane(const struct sessions_write_target *h) {
    return h->ops != nullptr && h->ops->is_pane != nullptr && h->ops->is_pane(h->self);
}

static bool screen_write_is_active_pane(const struct sessions_write_target *h) {
    return h->ops != nullptr && h->ops->is_active_pane != nullptr && h->ops->is_active_pane(h->self);
}

static void screen_write_target_tty(struct sessions_write_target *h, enum sessions_tty_cmd cmd,
                                    struct sessions_tty_ctx *ctx) {
    if (h->ops != nullptr && h->ops->tty != nullptr) {
        h->ops->tty(h->self, cmd, ctx);
    }
}

static void screen_write_target_redraw(struct sessions_write_target *h) {
    if (h->ops != nullptr && h->ops->redraw != nullptr) {
        h->ops->redraw(h->self);
    }
}

static void screen_write_target_redraw_scrollbar(struct sessions_write_target *h) {
    if (h->ops != nullptr && h->ops->redraw_scrollbar != nullptr) {
        h->ops->redraw_scrollbar(h->self);
    }
}

static void screen_write_target_cursor_moved(struct sessions_write_target *h) {
    if (h->ops != nullptr && h->ops->cursor_moved != nullptr) {
        h->ops->cursor_moved(h->self);
    }
}

static bool screen_write_scroll_on_clear(const struct sessions_write_target *h) {
    return h->ops != nullptr && h->ops->scroll_on_clear != nullptr && h->ops->scroll_on_clear(h->self);
}

static bool screen_write_alternate_screen(const struct sessions_write_target *h) {
    return h->ops == nullptr || h->ops->alternate_screen == nullptr || h->ops->alternate_screen(h->self);
}

static void screen_write_target_alternate_changed(struct sessions_write_target *h) {
    if (h->ops != nullptr && h->ops->alternate_changed != nullptr) {
        h->ops->alternate_changed(h->self);
    }
}

// The collected lines.

struct sessions_collect_line *sessions_screen_write_make_list(struct allocator *a, uint32_t sy) {
    return ALLOC_ZEROED(a, struct sessions_collect_line, sy);
}

void sessions_screen_write_free_list(struct allocator *a, struct sessions_collect_line *list, size_t n) {
    if (list == nullptr) {
        return;
    }
    for (size_t i = 0; i < n; i++) {
        ALLOC_DROP(a, list[i].data, list[i].ndata);
        ALLOC_DROP(a, list[i].items, list[i].items_cap);
    }
    ALLOC_DROP(a, list, n);
}

// No run (CollectItem::default): its cell is set before a text run is drawn, and a clear has
// none.
static const struct sessions_collect_item screen_write_no_item = {.kind = SESSIONS_COLLECT_TEXT};

static struct sessions_collect_line *screen_write_lines(struct sessions_write_target *h) {
    struct sessions_screen *s = h->screen;
    if (s->write_list == nullptr) {
        s->write_list = sessions_screen_write_make_list(s->a, s->grid.sy);
        s->nwrite_list = s->grid.sy;
    }
    return s->write_list;
}

static void screen_write_items_insert(struct allocator *a, struct sessions_collect_line *l, size_t at,
                                      struct sessions_collect_item ci) {
    if (l->nitems == l->items_cap) {
        size_t cap = l->items_cap == 0 ? 8 : l->items_cap * 2;
        l->items = l->items == nullptr ? ALLOC(a, struct sessions_collect_item, cap)
                                       : ALLOC_RESIZE(a, l->items, l->items_cap, cap);
        l->items_cap = cap;
    }
    memmove(&l->items[at + 1], &l->items[at], (l->nitems - at) * sizeof l->items[0]);
    l->items[at] = ci;
    l->nitems++;
}

static struct sessions_collect_item screen_write_items_remove(struct sessions_collect_line *l, size_t at) {
    struct sessions_collect_item ci = l->items[at];
    memmove(&l->items[at], &l->items[at + 1], (l->nitems - at - 1) * sizeof l->items[0]);
    l->nitems--;
    return ci;
}

// The run being collected ends as another run at x, used cells, of a kind (Rust's
// ..std::mem::take(&mut self.item)): its wrapped and cell go with it.
static struct sessions_collect_item screen_write_take_item(struct sessions_screen_write *w, uint32_t x, uint32_t used,
                                                           enum sessions_collect_kind kind, int32_t bg) {
    struct sessions_collect_item ci = w->item;
    w->item = screen_write_no_item;
    ci.x = x;
    ci.used = used;
    ci.kind = kind;
    ci.bg = bg;
    return ci;
}

// The border tables.

const char sessions_cell_borders[14] = " xqlkmjwvtun~";
const char sessions_simple_borders[14] = " |-+++++++++.";
const char sessions_padded_borders[14] = "             ";

const str sessions_double_borders[13] = {
    STR(""),    STR("║"), STR("═"), STR("╔"), STR("╗"), STR("╚"), STR("╝"),
    STR("╦"), STR("╩"), STR("╠"), STR("╣"), STR("╬"), STR("·"),
};
const str sessions_heavy_borders[13] = {
    STR(""),    STR("┃"), STR("━"), STR("┏"), STR("┓"), STR("┗"), STR("┛"),
    STR("┳"), STR("┻"), STR("┣"), STR("┫"), STR("╋"), STR("·"),
};
const str sessions_rounded_borders[13] = {
    STR(""),    STR("│"), STR("─"), STR("╭"), STR("╮"), STR("╰"), STR("╯"),
    STR("┳"), STR("┻"), STR("┤"), STR("├"), STR("╋"), STR("·"),
};

static struct sessions_utf8_data screen_write_utf8_str(str s) {
    struct sessions_utf8_data ud = {0};
    memcpy(ud.data, s.ptr, s.len);
    ud.size = (uint8_t)s.len;
    ud.have = 0;
    ud.width = s.len == 0 ? 0 : 1;
    return ud;
}

static uint8_t screen_write_border_byte(const char *table, size_t cell) {
    return cell < 13 ? (uint8_t)table[cell] : (uint8_t)' ';
}

void sessions_screen_write_box_border_set(enum sessions_box_lines lines, size_t cell, struct sessions_grid_cell *gc) {
    switch (lines) {
    case SESSIONS_BOX_LINES_NONE:
        break;
    case SESSIONS_BOX_LINES_DOUBLE:
    case SESSIONS_BOX_LINES_HEAVY:
    case SESSIONS_BOX_LINES_ROUNDED: {
        gc->attr &= (uint16_t)~SESSIONS_ATTR_CHARSET;
        const str *table = lines == SESSIONS_BOX_LINES_DOUBLE  ? sessions_double_borders
                           : lines == SESSIONS_BOX_LINES_HEAVY ? sessions_heavy_borders
                                                               : sessions_rounded_borders;
        struct sessions_utf8_data ud = screen_write_utf8_str(cell < 13 ? table[cell] : STR(""));
        sessions_utf8_copy(&gc->data, &ud);
        break;
    }
    case SESSIONS_BOX_LINES_SIMPLE:
        gc->attr &= (uint16_t)~SESSIONS_ATTR_CHARSET;
        gc->data = sessions_utf8_one(screen_write_border_byte(sessions_simple_borders, cell));
        break;
    case SESSIONS_BOX_LINES_PADDED:
        gc->attr &= (uint16_t)~SESSIONS_ATTR_CHARSET;
        gc->data = sessions_utf8_one(screen_write_border_byte(sessions_padded_borders, cell));
        break;
    case SESSIONS_BOX_LINES_SINGLE:
    case SESSIONS_BOX_LINES_DEFAULT:
        gc->attr |= SESSIONS_ATTR_CHARSET;
        gc->data = sessions_utf8_one(screen_write_border_byte(sessions_cell_borders, cell));
        break;
    }
}

uint32_t sessions_screen_write_strlen(str msg) {
    uint32_t size = 0;
    size_t i = 0;
    while (i < msg.len) {
        uint8_t b = (uint8_t)msg.ptr[i];
        struct sessions_utf8_data ud = {0};
        if (b > 0x7f && sessions_utf8_open(&ud, b) == SESSIONS_UTF8_MORE) {
            i++;
            if (msg.len - i < (size_t)ud.size - 1) {
                break;
            }
            enum sessions_utf8_state more;
            for (;;) {
                more = sessions_utf8_append(&ud, (uint8_t)msg.ptr[i]);
                if (more != SESSIONS_UTF8_MORE) {
                    break;
                }
                i++;
            }
            i++;
            if (more == SESSIONS_UTF8_DONE) {
                size += ud.width;
            }
        } else {
            if (b == '\t' || (b > 0x1f && b < 0x7f)) {
                size++;
            }
            i++;
        }
    }
    return size;
}

// The numbers a command applies at, taken before the change (screen_write_initctx).
struct screen_write_base {
    uint32_t ocx;
    uint32_t ocy;
    uint32_t orupper;
    uint32_t orlower;
    uint32_t sx;
    uint32_t sy;
};

static void screen_write_emit(struct sessions_write_target *h, enum sessions_tty_cmd cmd, struct screen_write_base b,
                              const struct sessions_grid_cell *cell, bool wrapped, uint32_t num, int32_t bg,
                              struct sessions_ctx_data data, bool allow_invisible_panes) {
    struct sessions_tty_ctx ctx = {
        .target = {.kind = SESSIONS_CTX_TARGET_NONE},
        .redraw = nullptr,
        .set_client = nullptr,
        .cell = cell != nullptr ? *cell : sessions_grid_default_cell,
        .wrapped = wrapped,
        .num = num,
        .data = data,
        .allow_invisible_panes = allow_invisible_panes,
        .ocx = b.ocx,
        .ocy = b.ocy,
        .orupper = b.orupper,
        .orlower = b.orlower,
        .sx = b.sx,
        .sy = b.sy,
        .bg = (uint32_t)bg,
        .defaults = sessions_grid_default_cell,
    };
    screen_write_target_tty(h, cmd, &ctx);
}

static const struct sessions_ctx_data screen_write_no_data = {.kind = SESSIONS_CTX_DATA_NONE};

static void screen_write_send(struct sessions_write_target *h, enum sessions_tty_cmd cmd, struct screen_write_base b,
                              uint32_t num, int32_t bg) {
    screen_write_emit(h, cmd, b, nullptr, false, num, bg, screen_write_no_data, false);
}

static void screen_write_redraw(struct sessions_write_target *h) {
    if (screen_write_is_pane(h)) {
        screen_write_target_redraw(h);
    }
}

// Sets the cursor, -1 leaving a coordinate (screen_write_set_cursor).
static void screen_write_set_cursor(struct sessions_write_target *h, int32_t cx, int32_t cy) {
    struct sessions_screen *s = h->screen;
    if (cx != -1 && (uint32_t)cx == s->cx && cy != -1 && (uint32_t)cy == s->cy) {
        return;
    }
    if (cx != -1) {
        uint32_t x = (uint32_t)cx;
        if (x > s->grid.sx) {
            // The last column is allowed.
            x = s->grid.sx - 1;
        }
        s->cx = x;
    }
    if (cy != -1) {
        uint32_t y = (uint32_t)cy;
        s->cy = y < s->grid.sy - 1 ? y : s->grid.sy - 1;
    }
    uint32_t lsx = sessions_screen_line_size_x(s, s->cy);
    if (s->cx > lsx) {
        s->cx = lsx - 1;
    }
    if (screen_write_is_pane(h)) {
        screen_write_target_cursor_moved(h);
    }
}

// Takes the numbers for a command, starting the client's synchronized update first if this
// write hasn't (screen_write_initctx).
static struct screen_write_base screen_write_initctx(struct sessions_screen_write *w, struct sessions_write_target *h,
                                                     uint32_t sync) {
    struct sessions_screen *s = h->screen;
    struct screen_write_base base = {
        .ocx = s->cx,
        .ocy = s->cy,
        .orupper = s->rupper,
        .orlower = s->rlower,
        .sx = s->grid.sx,
        .sy = s->grid.sy,
    };
    if (!w->synced) {
        // The active pane or an overlay uses a synchronized update only when asked (a command
        // moving the cursor); another pane always, since the cursor must move.
        uint32_t num;
        if (screen_write_is_pane(h)) {
            num = screen_write_is_active_pane(h) ? sync : 1;
        } else {
            num = 0x10U | sync;
        }
        screen_write_emit(h, SESSIONS_TTY_SYNC_START, base, nullptr, false, num, 0, screen_write_no_data, false);
        w->synced = true;
    }
    return base;
}

static void screen_write_collect_flush(struct sessions_screen_write *w, struct sessions_write_target *h,
                                       bool scroll_only);
static void screen_write_collect_clear(struct sessions_write_target *h, uint32_t y, uint32_t n);
static void screen_write_collect_scroll(struct sessions_write_target *h, int32_t bg);
static void screen_write_collect_insert(struct sessions_write_target *h, struct sessions_collect_item ci);

void sessions_screen_write_start(struct sessions_screen_write *w, struct sessions_write_target *h) {
    (void)screen_write_lines(h);
    *w = (struct sessions_screen_write){
        .synced = false,
        .item = screen_write_no_item,
        .scrolled = 0,
        .bg = 8,
    };
}

void sessions_screen_write_stop(struct sessions_screen_write *w, struct sessions_write_target *h) {
    sessions_screen_write_collect_end(w, h);
    screen_write_collect_flush(w, h, false);
}

void sessions_screen_write_reset(struct sessions_screen_write *w, struct sessions_write_target *h) {
    struct sessions_screen *s = h->screen;
    sessions_screen_reset_tabs(s);
    sessions_screen_write_scroll_region(w, h, 0, s->grid.sy - 1);
    s->mode = SESSIONS_MODE_CURSOR | SESSIONS_MODE_WRAP;
    if (sessions_screen_extended_keys() == 2) {
        s->mode = (s->mode & ~SESSIONS_EXTENDED_KEY_MODES) | SESSIONS_MODE_KEYS_EXTENDED;
    }
    sessions_screen_write_clear_screen(w, h, 8);
    screen_write_set_cursor(h, 0, 0);
}

void sessions_screen_write_putc(struct sessions_screen_write *w, struct sessions_write_target *h,
                                const struct sessions_grid_cell *gcp, uint8_t ch) {
    struct sessions_grid_cell gc = *gcp;
    gc.data = sessions_utf8_one(ch);
    sessions_screen_write_cell(w, h, &gc);
}

static bool screen_write_text_is(const struct sessions_utf8_list *text, size_t i, uint8_t c) {
    return i < text->len && text->items[i].size == 1 && text->items[i].data[0] == c;
}

bool sessions_screen_write_text(struct sessions_screen_write *w, struct sessions_write_target *h, uint32_t cx,
                                uint32_t width, uint32_t lines, bool more, const struct sessions_grid_cell *gcp,
                                str msg) {
    struct sessions_screen *s = h->screen;
    uint32_t cy = s->cy;
    struct sessions_grid_cell gc = *gcp;
    struct sessions_utf8_list text;
    sessions_utf8_list_init(&text, s->a);
    sessions_utf8_fromcstr(msg, &text);
    size_t idx = 0;
    uint32_t left = cx + width - s->cx;
    for (;;) {
        // The end of what fits on the line.
        uint32_t at = 0;
        size_t end = idx;
        while (end < text.len) {
            if (screen_write_text_is(&text, end, '\n')) {
                break;
            }
            if (at + text.items[end].width > left) {
                break;
            }
            at += text.items[end].width;
            end++;
        }
        // On a space that's the end; if not, walk back to one.
        size_t next;
        if (end >= text.len) {
            next = end;
        } else if (screen_write_text_is(&text, end, '\n') || screen_write_text_is(&text, end, ' ')) {
            next = end + 1;
        } else {
            size_t i = end;
            while (i > idx) {
                if (screen_write_text_is(&text, i, ' ')) {
                    break;
                }
                i--;
            }
            if (i != idx) {
                next = i + 1;
                end = i;
            } else {
                next = end;
            }
        }
        for (size_t k = idx; k < end; k++) {
            sessions_utf8_copy(&gc.data, &text.items[k]);
            sessions_screen_write_cell(w, h, &gc);
        }
        idx = next;
        if (s->cy == cy + lines - 1 || idx >= text.len) {
            break;
        }
        sessions_screen_write_cursor_move(w, h, (int32_t)cx, (int32_t)(s->cy + 1), false);
        left = width;
    }
    bool fits;
    // Fail on the last line with more to come or at the end, or if not all was written.
    if ((s->cy == cy + lines - 1 && (!more || s->cx == cx + width)) || idx < text.len) {
        fits = false;
    } else {
        // Nothing more to come: to the next line. Otherwise stay, unless at the end.
        if (!more || s->cx == cx + width) {
            sessions_screen_write_cursor_move(w, h, (int32_t)cx, (int32_t)(s->cy + 1), false);
        }
        fits = true;
    }
    sessions_utf8_list_drop(&text);
    return fits;
}

void sessions_screen_write_puts(struct sessions_screen_write *w, struct sessions_write_target *h,
                                const struct sessions_grid_cell *gcp, str msg) {
    sessions_screen_write_nputs(w, h, -1, gcp, msg);
}

void sessions_screen_write_nputs(struct sessions_screen_write *w, struct sessions_write_target *h, int64_t maxlen,
                                 const struct sessions_grid_cell *gcp, str msg) {
    struct sessions_grid_cell gc = *gcp;
    uint64_t size = 0;
    size_t i = 0;
    while (i < msg.len) {
        uint8_t b = (uint8_t)msg.ptr[i];
        if (b > 0x7f && sessions_utf8_open(&gc.data, b) == SESSIONS_UTF8_MORE) {
            i++;
            if (msg.len - i < (size_t)gc.data.size - 1) {
                break;
            }
            enum sessions_utf8_state more;
            for (;;) {
                more = sessions_utf8_append(&gc.data, (uint8_t)msg.ptr[i]);
                if (more != SESSIONS_UTF8_MORE) {
                    break;
                }
                i++;
            }
            i++;
            if (more != SESSIONS_UTF8_DONE) {
                continue;
            }
            if (maxlen > 0 && size + gc.data.width > (uint64_t)maxlen) {
                while (size < (uint64_t)maxlen) {
                    sessions_screen_write_putc(w, h, &gc, ' ');
                    size++;
                }
                break;
            }
            size += gc.data.width;
            sessions_screen_write_cell(w, h, &gc);
        } else {
            if (maxlen > 0 && size + 1 > (uint64_t)maxlen) {
                break;
            }
            if (b == 1) {
                gc.attr ^= SESSIONS_ATTR_CHARSET;
            } else if (b == '\n') {
                sessions_screen_write_linefeed(w, h, false, 8);
                sessions_screen_write_carriage_return(w, h);
            } else if (b == '\t' || (b > 0x1f && b < 0x7f)) {
                size++;
                sessions_screen_write_putc(w, h, &gc, b);
            }
            i++;
        }
    }
}

void sessions_screen_write_fast_copy(struct sessions_screen_write *w, struct sessions_write_target *h,
                                     const struct sessions_screen *src, uint32_t px, uint32_t py, uint32_t nx,
                                     uint32_t ny) {
    if (nx == 0 || ny == 0) {
        return;
    }
    struct sessions_screen *s = h->screen;
    uint32_t cx = s->cx;
    uint32_t cy = s->cy;
    const struct sessions_grid *gd = &src->grid;
    bool pane = screen_write_is_pane(h);
    for (uint32_t yy = py; yy < py + ny; yy++) {
        if (yy >= gd->hsize + gd->sy) {
            break;
        }
        s->cx = cx;
        struct screen_write_base base = {0};
        if (pane) {
            base = screen_write_initctx(w, h, 0);
        }
        const struct sessions_grid_line *sgl = sessions_grid_peek_line(gd, yy);
        uint32_t ssize = sgl == nullptr ? 0 : sgl->cellsize;
        for (uint32_t xx = px; xx < px + nx; xx++) {
            uint32_t own = sessions_grid_get_line(&s->grid, s->grid.hsize + s->cy)->cellsize;
            if (xx >= ssize && s->cx >= own) {
                break;
            }
            struct sessions_grid_cell gc;
            sessions_grid_get_cell(gd, xx, yy, &gc);
            if (xx + gc.data.width > px + nx) {
                break;
            }
            sessions_grid_view_set_cell(&s->grid, s->cx, s->cy, &gc);
            if (pane) {
                screen_write_emit(h, SESSIONS_TTY_CELL, base, &gc, false, 0, -1, screen_write_no_data, false);
                base.ocx++;
            }
            s->cx++;
        }
        s->cy++;
    }
    s->cx = cx;
    s->cy = cy;
}

void sessions_screen_write_hline(struct sessions_screen_write *w, struct sessions_write_target *h, uint32_t nx,
                                 bool left, bool right, enum sessions_box_lines lines,
                                 const struct sessions_grid_cell *border_gc) {
    uint32_t cx = h->screen->cx;
    uint32_t cy = h->screen->cy;
    struct sessions_grid_cell gc = border_gc != nullptr ? *border_gc : sessions_grid_default_cell;
    gc.attr |= SESSIONS_ATTR_CHARSET;
    sessions_screen_write_box_border_set(lines, left ? SESSIONS_CELL_LEFTJOIN : SESSIONS_CELL_LEFTRIGHT, &gc);
    sessions_screen_write_cell(w, h, &gc);
    sessions_screen_write_box_border_set(lines, SESSIONS_CELL_LEFTRIGHT, &gc);
    for (uint32_t i = 1; i + 1 < nx; i++) {
        sessions_screen_write_cell(w, h, &gc);
    }
    sessions_screen_write_box_border_set(lines, right ? SESSIONS_CELL_RIGHTJOIN : SESSIONS_CELL_LEFTRIGHT, &gc);
    sessions_screen_write_cell(w, h, &gc);
    screen_write_set_cursor(h, (int32_t)cx, (int32_t)cy);
}

void sessions_screen_write_vline(struct sessions_screen_write *w, struct sessions_write_target *h, uint32_t ny,
                                 bool top, bool bottom) {
    uint32_t cx = h->screen->cx;
    uint32_t cy = h->screen->cy;
    struct sessions_grid_cell gc = sessions_grid_default_cell;
    gc.attr |= SESSIONS_ATTR_CHARSET;
    sessions_screen_write_putc(w, h, &gc, top ? 'w' : 'x');
    for (uint32_t i = 1; i + 1 < ny; i++) {
        screen_write_set_cursor(h, (int32_t)cx, (int32_t)(cy + i));
        sessions_screen_write_putc(w, h, &gc, 'x');
    }
    screen_write_set_cursor(h, (int32_t)cx, (int32_t)(cy + ny - 1));
    sessions_screen_write_putc(w, h, &gc, bottom ? 'v' : 'x');
    screen_write_set_cursor(h, (int32_t)cx, (int32_t)cy);
}

void sessions_screen_write_menu(struct sessions_screen_write *w, struct sessions_write_target *h, const str *items,
                                size_t nitems, uint32_t width, const str *title, int32_t choice,
                                enum sessions_box_lines lines, const struct sessions_grid_cell *menu_gc,
                                const struct sessions_grid_cell *border_gc, const struct sessions_grid_cell *choice_gc,
                                const struct sessions_format_draw *format_draw) {
    uint32_t cx = h->screen->cx;
    uint32_t cy = h->screen->cy;
    struct sessions_grid_cell default_gc = *menu_gc;
    sessions_screen_write_box(w, h, width + 4, (uint32_t)nitems + 2, lines, border_gc, title, format_draw);
    for (size_t n = 0; n < nitems; n++) {
        uint32_t i = (uint32_t)n;
        str name = items[n];
        if (name.ptr == nullptr) {
            sessions_screen_write_cursor_move(w, h, (int32_t)cx, (int32_t)(cy + 1 + i), false);
            sessions_screen_write_hline(w, h, width + 4, true, true, lines, border_gc);
            continue;
        }
        bool dimmed = name.len > 0 && name.ptr[0] == '-';
        bool chosen = choice >= 0 && i == (uint32_t)choice && !dimmed;
        struct sessions_grid_cell gc = chosen ? *choice_gc : default_gc;
        sessions_screen_write_cursor_move(w, h, (int32_t)(cx + 1), (int32_t)(cy + 1 + i), false);
        for (uint32_t k = 0; k < width + 2; k++) {
            sessions_screen_write_putc(w, h, &gc, ' ');
        }
        sessions_screen_write_cursor_move(w, h, (int32_t)(cx + 2), (int32_t)(cy + 1 + i), false);
        if (dimmed) {
            default_gc.attr |= SESSIONS_ATTR_DIM;
            struct sessions_grid_cell g = chosen ? gc : default_gc;
            format_draw->draw(format_draw->arg, w, h, &g, width, str_slice(name, 1, name.len - 1));
            default_gc.attr &= (uint16_t)~SESSIONS_ATTR_DIM;
            continue;
        }
        format_draw->draw(format_draw->arg, w, h, &gc, width, name);
    }
    screen_write_set_cursor(h, (int32_t)cx, (int32_t)cy);
}

static void screen_write_box_edge(struct sessions_screen_write *w, struct sessions_write_target *h,
                                  enum sessions_box_lines lines, uint32_t nx, size_t l, size_t m, size_t r,
                                  struct sessions_grid_cell *gc) {
    sessions_screen_write_box_border_set(lines, l, gc);
    sessions_screen_write_cell(w, h, gc);
    sessions_screen_write_box_border_set(lines, m, gc);
    for (uint32_t i = 1; i + 1 < nx; i++) {
        sessions_screen_write_cell(w, h, gc);
    }
    sessions_screen_write_box_border_set(lines, r, gc);
    sessions_screen_write_cell(w, h, gc);
}

void sessions_screen_write_box(struct sessions_screen_write *w, struct sessions_write_target *h, uint32_t nx,
                               uint32_t ny, enum sessions_box_lines lines, const struct sessions_grid_cell *gcp,
                               const str *title, const struct sessions_format_draw *format_draw) {
    uint32_t cx = h->screen->cx;
    uint32_t cy = h->screen->cy;
    struct sessions_grid_cell gc = gcp != nullptr ? *gcp : sessions_grid_default_cell;
    gc.attr |= SESSIONS_ATTR_CHARSET;
    gc.flags |= SESSIONS_GRID_FLAG_NOPALETTE;

    screen_write_box_edge(w, h, lines, nx, SESSIONS_CELL_TOPLEFT, SESSIONS_CELL_LEFTRIGHT, SESSIONS_CELL_TOPRIGHT,
                          &gc);
    screen_write_set_cursor(h, (int32_t)cx, (int32_t)(cy + ny - 1));
    screen_write_box_edge(w, h, lines, nx, SESSIONS_CELL_BOTTOMLEFT, SESSIONS_CELL_LEFTRIGHT,
                          SESSIONS_CELL_BOTTOMRIGHT, &gc);

    sessions_screen_write_box_border_set(lines, SESSIONS_CELL_TOPBOTTOM, &gc);
    for (uint32_t i = 1; i + 1 < ny; i++) {
        screen_write_set_cursor(h, (int32_t)cx, (int32_t)(cy + i));
        sessions_screen_write_cell(w, h, &gc);
        screen_write_set_cursor(h, (int32_t)(cx + nx - 1), (int32_t)(cy + i));
        sessions_screen_write_cell(w, h, &gc);
    }

    if (title != nullptr && format_draw != nullptr) {
        gc.attr &= (uint16_t)~SESSIONS_ATTR_CHARSET;
        sessions_screen_write_cursor_move(w, h, (int32_t)(cx + 2), (int32_t)cy, false);
        format_draw->draw(format_draw->arg, w, h, &gc, nx > 4 ? nx - 4 : 0, *title);
    }
    screen_write_set_cursor(h, (int32_t)cx, (int32_t)cy);
}

void sessions_screen_write_preview(struct sessions_screen_write *w, struct sessions_write_target *h,
                                   const struct sessions_screen *src, uint32_t nx, uint32_t ny) {
    uint32_t cx = h->screen->cx;
    uint32_t cy = h->screen->cy;
    uint32_t px = 0;
    uint32_t py = 0;
    uint32_t ssx = src->grid.sx;
    uint32_t ssy = src->grid.sy;
    if ((src->mode & SESSIONS_MODE_CURSOR) != 0) {
        px = src->cx < nx / 3 ? 0 : src->cx - nx / 3;
        if (px + nx > ssx) {
            px = nx > ssx ? 0 : ssx - nx;
        }
        py = src->cy < ny / 3 ? 0 : src->cy - ny / 3;
        if (py + ny > ssy) {
            py = ny > ssy ? 0 : ssy - ny;
        }
    }
    sessions_screen_write_fast_copy(w, h, src, px, src->grid.hsize + py, nx, ny);
    if ((src->mode & SESSIONS_MODE_CURSOR) != 0) {
        struct sessions_grid_cell gc;
        sessions_grid_view_get_cell(&src->grid, src->cx, src->cy, &gc);
        gc.attr |= SESSIONS_ATTR_REVERSE;
        screen_write_set_cursor(h, (int32_t)(cx + (src->cx - px)), (int32_t)(cy + (src->cy - py)));
        sessions_screen_write_cell(w, h, &gc);
    }
}

void sessions_screen_write_mode_set(struct sessions_screen_write *w, struct sessions_write_target *h, uint32_t m) {
    (void)w;
    h->screen->mode |= m;
}

void sessions_screen_write_mode_clear(struct sessions_screen_write *w, struct sessions_write_target *h, uint32_t m) {
    (void)w;
    h->screen->mode &= ~m;
}

void sessions_screen_write_start_sync(struct sessions_screen_write *w, struct sessions_write_target *h) {
    (void)w;
    h->screen->mode |= SESSIONS_MODE_SYNC;
}

void sessions_screen_write_stop_sync(struct sessions_screen_write *w, struct sessions_write_target *h) {
    (void)w;
    h->screen->mode &= ~SESSIONS_MODE_SYNC;
}

void sessions_screen_write_cursor_up(struct sessions_screen_write *w, struct sessions_write_target *h, uint32_t ny) {
    (void)w;
    struct sessions_screen *s = h->screen;
    uint32_t cx = s->cx;
    uint32_t cy = s->cy;
    if (ny == 0) {
        ny = 1;
    }
    uint32_t room = cy < s->rupper ? cy : cy - s->rupper;
    if (ny > room) {
        ny = room;
    }
    if (cx == s->grid.sx) {
        cx--;
    }
    cy -= ny;
    screen_write_set_cursor(h, (int32_t)cx, (int32_t)cy);
}

void sessions_screen_write_cursor_down(struct sessions_screen_write *w, struct sessions_write_target *h, uint32_t ny) {
    (void)w;
    struct sessions_screen *s = h->screen;
    uint32_t cx = s->cx;
    uint32_t cy = s->cy;
    if (ny == 0) {
        ny = 1;
    }
    uint32_t room = cy > s->rlower ? s->grid.sy - 1 - cy : s->rlower - cy;
    if (ny > room) {
        ny = room;
    }
    if (cx == s->grid.sx) {
        cx--;
    } else if (ny == 0) {
        return;
    }
    cy += ny;
    screen_write_set_cursor(h, (int32_t)cx, (int32_t)cy);
}

void sessions_screen_write_cursor_right(struct sessions_screen_write *w, struct sessions_write_target *h, uint32_t nx) {
    (void)w;
    struct sessions_screen *s = h->screen;
    uint32_t cx = s->cx;
    uint32_t cy = s->cy;
    uint32_t lsx = sessions_screen_line_size_x(s, cy);
    if (cx > lsx - 1) {
        return;
    }
    if (nx == 0) {
        nx = 1;
    }
    if (nx > lsx - 1 - cx) {
        nx = lsx - 1 - cx;
    }
    if (nx == 0) {
        return;
    }
    cx += nx;
    screen_write_set_cursor(h, (int32_t)cx, (int32_t)cy);
}

void sessions_screen_write_cursor_left(struct sessions_screen_write *w, struct sessions_write_target *h, uint32_t nx) {
    (void)w;
    uint32_t cx = h->screen->cx;
    uint32_t cy = h->screen->cy;
    if (nx == 0) {
        nx = 1;
    }
    if (nx > cx) {
        nx = cx;
    }
    if (nx == 0) {
        return;
    }
    screen_write_set_cursor(h, (int32_t)(cx - nx), (int32_t)cy);
}

void sessions_screen_write_backspace(struct sessions_screen_write *w, struct sessions_write_target *h) {
    (void)w;
    struct sessions_screen *s = h->screen;
    uint32_t cx = s->cx;
    uint32_t cy = s->cy;
    if (cx == 0) {
        if (cy == 0) {
            return;
        }
        if ((sessions_grid_get_line(&s->grid, s->grid.hsize + cy - 1)->flags & SESSIONS_GRID_LINE_WRAPPED) != 0) {
            cy--;
            cx = sessions_screen_line_size_x(s, cy) - 1;
        }
    } else {
        cx--;
    }
    screen_write_set_cursor(h, (int32_t)cx, (int32_t)cy);
}

void sessions_screen_write_alignment_test(struct sessions_screen_write *w, struct sessions_write_target *h) {
    struct sessions_screen *s = h->screen;
    struct sessions_grid_cell gc = sessions_grid_default_cell;
    gc.data = sessions_utf8_one('E');
    if (sessions_images_clear(&s->images)) {
        screen_write_redraw(h);
    }
    uint32_t sx = s->grid.sx;
    uint32_t sy = s->grid.sy;
    for (uint32_t yy = 0; yy < sy; yy++) {
        sessions_grid_get_line(&s->grid, s->grid.hsize + yy)->flags &= ~SESSIONS_GRID_LINE_SIZE;
        for (uint32_t xx = 0; xx < sx; xx++) {
            sessions_grid_view_set_cell(&s->grid, xx, yy, &gc);
        }
    }
    screen_write_set_cursor(h, 0, 0);
    s->rupper = 0;
    s->rlower = sy - 1;
    struct screen_write_base b = screen_write_initctx(w, h, 1);
    screen_write_collect_clear(h, 0, sy - 1);
    screen_write_send(h, SESSIONS_TTY_ALIGNMENT_TEST, b, 0, -1);
}

void sessions_screen_write_line_size(struct sessions_screen_write *w, struct sessions_write_target *h, uint32_t size) {
    struct sessions_screen *s = h->screen;
    uint32_t sx = s->grid.sx;
    uint32_t y = s->grid.hsize + s->cy;
    if ((sessions_grid_get_line(&s->grid, y)->flags & SESSIONS_GRID_LINE_SIZE) == (int32_t)size) {
        return;
    }
    screen_write_collect_flush(w, h, false);
    struct sessions_grid_line *gl = sessions_grid_get_line(&s->grid, y);
    gl->flags = (gl->flags & ~SESSIONS_GRID_LINE_SIZE) | (int32_t)size;
    uint32_t half = sessions_screen_line_size_x(s, s->cy);
    if (half < sx) {
        sessions_grid_view_clear(&s->grid, half, s->cy, sx - half, 1, 8);
    }
    if (s->cx > half - 1) {
        screen_write_set_cursor(h, (int32_t)(half - 1), -1);
    }
    screen_write_redraw(h);
}

static void screen_write_character_op(struct sessions_screen_write *w, struct sessions_write_target *h, uint32_t nx,
                                      int32_t bg, enum sessions_tty_cmd kind) {
    struct sessions_screen *s = h->screen;
    uint32_t sx = s->grid.sx;
    if (nx == 0) {
        nx = 1;
    }
    uint32_t room = sx > s->cx ? sx - s->cx : 0;
    if (nx > room) {
        nx = room;
    }
    if (nx == 0 || s->cx > sx - 1) {
        return;
    }
    uint32_t cx = s->cx;
    uint32_t cy = s->cy;
    uint32_t area = kind == SESSIONS_TTY_CLEAR_CHARACTER ? nx : sx - cx;
    if (sessions_images_check_cells(&s->images, cx, cy, area, 1)) {
        screen_write_redraw(h);
    }
    struct screen_write_base b = screen_write_initctx(w, h, 0);
    if (kind == SESSIONS_TTY_INSERT_CHARACTER) {
        sessions_grid_view_insert_cells(&s->grid, cx, cy, nx, bg);
    } else if (kind == SESSIONS_TTY_DELETE_CHARACTER) {
        sessions_grid_view_delete_cells(&s->grid, cx, cy, nx, bg);
    } else {
        sessions_grid_view_clear(&s->grid, cx, cy, nx, 1, bg);
    }
    screen_write_collect_flush(w, h, false);
    screen_write_send(h, kind, b, nx, bg);
}

void sessions_screen_write_insert_character(struct sessions_screen_write *w, struct sessions_write_target *h,
                                            uint32_t nx, int32_t bg) {
    screen_write_character_op(w, h, nx, bg, SESSIONS_TTY_INSERT_CHARACTER);
}

void sessions_screen_write_delete_character(struct sessions_screen_write *w, struct sessions_write_target *h,
                                            uint32_t nx, int32_t bg) {
    screen_write_character_op(w, h, nx, bg, SESSIONS_TTY_DELETE_CHARACTER);
}

void sessions_screen_write_clear_character(struct sessions_screen_write *w, struct sessions_write_target *h,
                                           uint32_t nx, int32_t bg) {
    screen_write_character_op(w, h, nx, bg, SESSIONS_TTY_CLEAR_CHARACTER);
}

static void screen_write_line_op(struct sessions_screen_write *w, struct sessions_write_target *h, uint32_t ny,
                                 int32_t bg, bool insert) {
    struct sessions_screen *s = h->screen;
    uint32_t sy = s->grid.sy;
    if (ny == 0) {
        ny = 1;
    }
    bool outside = s->cy < s->rupper || s->cy > s->rlower;
    uint32_t lower = outside ? sy - 1 : s->rlower;
    int32_t delta = insert ? (int32_t)ny : -(int32_t)ny;
    uint32_t cy = s->cy;
    if (sessions_images_move_rows(&s->images, cy, lower, delta)) {
        screen_write_redraw(h);
    }
    enum sessions_tty_cmd cmd = insert ? SESSIONS_TTY_INSERT_LINE : SESSIONS_TTY_DELETE_LINE;
    if (outside) {
        if (ny > sy - s->cy) {
            ny = sy - s->cy;
        }
        if (ny == 0) {
            return;
        }
        struct screen_write_base b = screen_write_initctx(w, h, 1);
        if (insert) {
            sessions_grid_view_insert_lines(&s->grid, cy, ny, bg);
        } else {
            sessions_grid_view_delete_lines(&s->grid, cy, ny, bg);
        }
        screen_write_collect_flush(w, h, false);
        screen_write_send(h, cmd, b, ny, bg);
        return;
    }
    if (ny > s->rlower + 1 - s->cy) {
        ny = s->rlower + 1 - s->cy;
    }
    if (ny == 0) {
        return;
    }
    uint32_t rlower = s->rlower;
    struct screen_write_base b = screen_write_initctx(w, h, 1);
    if (insert) {
        sessions_grid_view_insert_lines_region(&s->grid, rlower, cy, ny, bg);
    } else {
        sessions_grid_view_delete_lines_region(&s->grid, rlower, cy, ny, bg);
    }
    screen_write_collect_flush(w, h, false);
    screen_write_send(h, cmd, b, ny, bg);
}

void sessions_screen_write_insert_line(struct sessions_screen_write *w, struct sessions_write_target *h, uint32_t ny,
                                       int32_t bg) {
    screen_write_line_op(w, h, ny, bg, true);
}

void sessions_screen_write_delete_line(struct sessions_screen_write *w, struct sessions_write_target *h, uint32_t ny,
                                       int32_t bg) {
    screen_write_line_op(w, h, ny, bg, false);
}

void sessions_screen_write_clear_line(struct sessions_screen_write *w, struct sessions_write_target *h, int32_t bg) {
    struct sessions_screen *s = h->screen;
    uint32_t sx = s->grid.sx;
    uint32_t cy = s->cy;
    uint32_t y = s->grid.hsize + cy;
    if (sessions_grid_get_line(&s->grid, y)->cellsize == 0 && SESSIONS_COLOUR_DEFAULT(bg)) {
        return;
    }
    if (sessions_images_check_line(&s->images, cy, 1)) {
        screen_write_redraw(h);
    }
    int32_t size = sessions_grid_get_line(&s->grid, y)->flags & SESSIONS_GRID_LINE_SIZE;
    sessions_grid_view_clear(&s->grid, 0, cy, sx, 1, bg);
    sessions_grid_get_line(&s->grid, y)->flags |= size;
    screen_write_collect_clear(h, cy, 1);
    struct sessions_collect_item ci = screen_write_take_item(w, 0, sx, SESSIONS_COLLECT_CLEAR, bg);
    struct sessions_collect_line *line = &screen_write_lines(h)[cy];
    screen_write_items_insert(s->a, line, line->nitems, ci);
}

void sessions_screen_write_clear_end_of_line(struct sessions_screen_write *w, struct sessions_write_target *h,
                                             int32_t bg) {
    struct sessions_screen *s = h->screen;
    if (s->cx == 0) {
        sessions_screen_write_clear_line(w, h, bg);
        return;
    }
    uint32_t sx = s->grid.sx;
    uint32_t cx = s->cx;
    uint32_t cy = s->cy;
    const struct sessions_grid_line *gl = sessions_grid_get_line(&s->grid, s->grid.hsize + cy);
    if (cx > sx - 1 || (cx >= gl->cellsize && SESSIONS_COLOUR_DEFAULT(bg))) {
        return;
    }
    if (sessions_images_check_cells(&s->images, cx, cy, sx - cx, 1)) {
        screen_write_redraw(h);
    }
    sessions_grid_view_clear(&s->grid, cx, cy, sx - cx, 1, bg);
    screen_write_collect_insert(h, screen_write_take_item(w, cx, sx - cx, SESSIONS_COLLECT_CLEAR, bg));
}

void sessions_screen_write_clear_start_of_line(struct sessions_screen_write *w, struct sessions_write_target *h,
                                               int32_t bg) {
    struct sessions_screen *s = h->screen;
    uint32_t sx = s->grid.sx;
    uint32_t cx = s->cx;
    uint32_t cy = s->cy;
    if (cx >= sx - 1) {
        sessions_screen_write_clear_line(w, h, bg);
        return;
    }
    if (sessions_images_check_cells(&s->images, 0, cy, cx + 1, 1)) {
        screen_write_redraw(h);
    }
    if (cx > sx - 1) {
        sessions_grid_view_clear(&s->grid, 0, cy, sx, 1, bg);
    } else {
        sessions_grid_view_clear(&s->grid, 0, cy, cx + 1, 1, bg);
    }
    screen_write_collect_insert(h, screen_write_take_item(w, 0, cx + 1, SESSIONS_COLLECT_CLEAR, bg));
}

void sessions_screen_write_cursor_move(struct sessions_screen_write *w, struct sessions_write_target *h, int32_t px,
                                       int32_t py, bool origin) {
    (void)w;
    struct sessions_screen *s = h->screen;
    if (origin && py != -1 && (s->mode & SESSIONS_MODE_ORIGIN) != 0) {
        if ((uint32_t)py > s->rlower - s->rupper) {
            py = (int32_t)s->rlower;
        } else {
            py += (int32_t)s->rupper;
        }
    }
    if (py != -1 && (uint32_t)py > s->grid.sy - 1) {
        py = (int32_t)(s->grid.sy - 1);
    }
    uint32_t sx = sessions_screen_line_size_x(s, py == -1 ? s->cy : (uint32_t)py);
    if (px != -1 && (uint32_t)px > sx - 1) {
        px = (int32_t)(sx - 1);
    }
    screen_write_set_cursor(h, px, py);
}

void sessions_screen_write_reverse_index(struct sessions_screen_write *w, struct sessions_write_target *h, int32_t bg) {
    struct sessions_screen *s = h->screen;
    if (s->cy == s->rupper) {
        uint32_t u = s->rupper;
        uint32_t l = s->rlower;
        if (sessions_images_move_rows(&s->images, u, l, 1)) {
            screen_write_redraw(h);
        }
        sessions_grid_view_scroll_region_down(&s->grid, u, l, bg);
        screen_write_collect_flush(w, h, false);
        struct screen_write_base b = screen_write_initctx(w, h, 1);
        screen_write_send(h, SESSIONS_TTY_REVERSE_INDEX, b, 0, bg);
    } else if (s->cy > 0) {
        screen_write_set_cursor(h, -1, (int32_t)(s->cy - 1));
    }
}

void sessions_screen_write_scroll_region(struct sessions_screen_write *w, struct sessions_write_target *h,
                                         uint32_t rupper, uint32_t rlower) {
    struct sessions_screen *s = h->screen;
    uint32_t last = s->grid.sy - 1;
    if (rupper > last) {
        rupper = last;
    }
    if (rlower > last) {
        rlower = last;
    }
    // It cannot be one line.
    if (rupper >= rlower) {
        return;
    }
    screen_write_collect_flush(w, h, false);
    screen_write_set_cursor(h, 0, 0);
    s->rupper = rupper;
    s->rlower = rlower;
}

void sessions_screen_write_linefeed(struct sessions_screen_write *w, struct sessions_write_target *h, bool wrapped,
                                    int32_t bg) {
    struct sessions_screen *s = h->screen;
    uint32_t y = s->grid.hsize + s->cy;
    if (wrapped) {
        sessions_grid_get_line(&s->grid, y)->flags |= SESSIONS_GRID_LINE_WRAPPED;
    }
    if (bg != w->bg) {
        screen_write_collect_flush(w, h, true);
        w->bg = bg;
    }
    uint32_t rupper = s->rupper;
    uint32_t rlower = s->rlower;
    if (s->cy == s->rlower) {
        bool redraw;
        if (rupper == 0 && rlower == s->grid.sy - 1) {
            redraw = sessions_images_scroll_up(&s->images, 1);
        } else {
            redraw = sessions_images_move_rows(&s->images, rupper, rlower, -1);
        }
        if (redraw) {
            screen_write_redraw(h);
        }
        sessions_grid_view_scroll_region_up(&s->grid, rupper, rlower, bg);
        screen_write_collect_scroll(h, bg);
        w->scrolled++;
    } else if (s->cy < s->grid.sy - 1) {
        screen_write_set_cursor(h, -1, (int32_t)(s->cy + 1));
    }
}

void sessions_screen_write_scroll_up(struct sessions_screen_write *w, struct sessions_write_target *h, uint32_t lines,
                                     int32_t bg) {
    struct sessions_screen *s = h->screen;
    if (lines == 0) {
        lines = 1;
    } else if (lines > s->rlower - s->rupper + 1) {
        lines = s->rlower - s->rupper + 1;
    }
    if (bg != w->bg) {
        screen_write_collect_flush(w, h, true);
        w->bg = bg;
    }
    uint32_t u = s->rupper;
    uint32_t l = s->rlower;
    bool redraw;
    if (u == 0 && l == s->grid.sy - 1) {
        redraw = sessions_images_scroll_up(&s->images, lines);
    } else {
        redraw = sessions_images_move_rows(&s->images, u, l, -(int32_t)lines);
    }
    if (redraw) {
        screen_write_redraw(h);
    }
    for (uint32_t i = 0; i < lines; i++) {
        sessions_grid_view_scroll_region_up(&s->grid, u, l, bg);
        screen_write_collect_scroll(h, bg);
    }
    w->scrolled += lines;
}

void sessions_screen_write_scroll_down(struct sessions_screen_write *w, struct sessions_write_target *h,
                                       uint32_t lines, int32_t bg) {
    struct screen_write_base b = screen_write_initctx(w, h, 1);
    struct sessions_screen *s = h->screen;
    if (lines == 0) {
        lines = 1;
    } else if (lines > s->rlower - s->rupper + 1) {
        lines = s->rlower - s->rupper + 1;
    }
    uint32_t u = s->rupper;
    uint32_t l = s->rlower;
    if (sessions_images_move_rows(&s->images, u, l, (int32_t)lines)) {
        screen_write_redraw(h);
    }
    for (uint32_t i = 0; i < lines; i++) {
        sessions_grid_view_scroll_region_down(&s->grid, u, l, bg);
    }
    screen_write_collect_flush(w, h, false);
    screen_write_send(h, SESSIONS_TTY_SCROLL_DOWN, b, lines, bg);
}

void sessions_screen_write_carriage_return(struct sessions_screen_write *w, struct sessions_write_target *h) {
    (void)w;
    screen_write_set_cursor(h, 0, -1);
}

void sessions_screen_write_clear_end_of_screen(struct sessions_screen_write *w, struct sessions_write_target *h,
                                               int32_t bg) {
    struct sessions_screen *s = h->screen;
    uint32_t sx = s->grid.sx;
    uint32_t sy = s->grid.sy;
    uint32_t cx = s->cx;
    uint32_t cy = s->cy;
    if (sessions_images_check_line(&s->images, cy, sy - cy)) {
        screen_write_redraw(h);
    }
    struct screen_write_base b = screen_write_initctx(w, h, 1);
    // Into the history if it is on and the whole screen is cleared.
    if (cx == 0 && cy == 0 && (s->grid.flags & SESSIONS_GRID_HISTORY) != 0 && screen_write_is_pane(h) &&
        screen_write_scroll_on_clear(h)) {
        sessions_grid_view_clear_history(&s->grid, bg);
    } else {
        if (cx <= sx - 1) {
            sessions_grid_view_clear(&s->grid, cx, cy, sx - cx, 1, bg);
        }
        sessions_grid_view_clear(&s->grid, 0, cy + 1, sx, sy - (cy + 1), bg);
    }
    screen_write_collect_clear(h, cy + 1, sy - (cy + 1));
    screen_write_collect_flush(w, h, false);
    screen_write_send(h, SESSIONS_TTY_CLEAR_END_OF_SCREEN, b, 0, bg);
}

void sessions_screen_write_clear_start_of_screen(struct sessions_screen_write *w, struct sessions_write_target *h,
                                                 int32_t bg) {
    struct sessions_screen *s = h->screen;
    uint32_t sx = s->grid.sx;
    uint32_t cx = s->cx;
    uint32_t cy = s->cy;
    if (sessions_images_check_line(&s->images, 0, cy - 1)) {
        screen_write_redraw(h);
    }
    struct screen_write_base b = screen_write_initctx(w, h, 1);
    if (cy > 0) {
        sessions_grid_view_clear(&s->grid, 0, 0, sx, cy, bg);
    }
    if (cx > sx - 1) {
        sessions_grid_view_clear(&s->grid, 0, cy, sx, 1, bg);
    } else {
        sessions_grid_view_clear(&s->grid, 0, cy, cx + 1, 1, bg);
    }
    screen_write_collect_clear(h, 0, cy);
    screen_write_collect_flush(w, h, false);
    screen_write_send(h, SESSIONS_TTY_CLEAR_START_OF_SCREEN, b, 0, bg);
}

void sessions_screen_write_clear_screen(struct sessions_screen_write *w, struct sessions_write_target *h, int32_t bg) {
    struct sessions_screen *s = h->screen;
    uint32_t sx = s->grid.sx;
    uint32_t sy = s->grid.sy;
    if (sessions_images_clear(&s->images)) {
        screen_write_redraw(h);
    }
    struct screen_write_base b = screen_write_initctx(w, h, 1);
    if ((s->grid.flags & SESSIONS_GRID_HISTORY) != 0 && screen_write_is_pane(h) && screen_write_scroll_on_clear(h)) {
        sessions_grid_view_clear_history(&s->grid, bg);
    } else {
        sessions_grid_view_clear(&s->grid, 0, 0, sx, sy, bg);
    }
    screen_write_collect_clear(h, 0, sy);
    screen_write_send(h, SESSIONS_TTY_CLEAR_SCREEN, b, 0, bg);
}

void sessions_screen_write_clear_history(struct sessions_screen_write *w, struct sessions_write_target *h) {
    (void)w;
    sessions_grid_clear_history(&h->screen->grid);
}

void sessions_screen_write_full_redraw(struct sessions_screen_write *w, struct sessions_write_target *h) {
    screen_write_collect_flush(w, h, false);
    (void)screen_write_initctx(w, h, 1);
    screen_write_target_redraw(h);
}

// Trims a line's runs where a new one goes; the index to insert before, or SIZE_MAX for the end
// (screen_write_collect_trim).
static size_t screen_write_collect_trim(struct sessions_write_target *h, uint32_t y, uint32_t x, uint32_t used,
                                        bool *wrapped) {
    struct sessions_collect_line *line = &screen_write_lines(h)[y];
    uint32_t sx = x;
    uint32_t ex = x + used - 1;
    size_t i = 0;
    while (i < line->nitems) {
        struct sessions_collect_item *ci = &line->items[i];
        uint32_t csx = ci->x;
        uint32_t cex = ci->x + ci->used - 1;
        if (cex < sx) {
            // Entirely before.
            i++;
            continue;
        }
        if (csx > ex) {
            // Entirely after.
            return i;
        }
        if (csx >= sx && cex <= ex) {
            // Entirely inside.
            struct sessions_collect_item gone = screen_write_items_remove(line, i);
            if (csx == 0 && gone.wrapped) {
                *wrapped = true;
            }
            continue;
        }
        if (csx < sx && cex >= sx && cex <= ex) {
            // Under the start.
            ci->used = sx - csx;
            i++;
            continue;
        }
        if (cex > ex && csx >= sx && csx <= ex) {
            // Covers the end.
            ci->x = ex + 1;
            ci->used = cex - ex;
            return i;
        }
        // Covers both sides.
        struct sessions_collect_item ci2 = {
            .kind = ci->kind,
            .bg = ci->bg,
            .gc = ci->gc,
            .x = ex + 1,
            .used = cex - ex,
            .wrapped = false,
        };
        ci->used = sx - csx;
        screen_write_items_insert(h->screen->a, line, i + 1, ci2);
        return i + 1;
    }
    return SIZE_MAX;
}

// Clears the runs of lines y to y+n (screen_write_collect_clear).
static void screen_write_collect_clear(struct sessions_write_target *h, uint32_t y, uint32_t n) {
    struct sessions_collect_line *lines = screen_write_lines(h);
    size_t count = h->screen->nwrite_list;
    uint32_t end = y + n;
    for (uint32_t i = y; i < end; i++) {
        if (i < count) {
            lines[i].nitems = 0;
        }
    }
}

// Scrolls the collected lines up (screen_write_collect_scroll).
static void screen_write_collect_scroll(struct sessions_write_target *h, int32_t bg) {
    struct sessions_screen *s = h->screen;
    size_t u = s->rupper;
    size_t l = s->rlower;
    uint32_t sx = s->grid.sx;
    struct sessions_collect_line *lines = screen_write_lines(h);
    struct sessions_collect_line first = lines[u];
    memmove(&lines[u], &lines[u + 1], (l - u) * sizeof lines[0]);
    lines[l] = first;
    lines[l].nitems = 0;
    struct sessions_collect_item ci = screen_write_no_item;
    ci.x = 0;
    ci.used = sx;
    ci.kind = SESSIONS_COLLECT_CLEAR;
    ci.bg = bg;
    screen_write_items_insert(s->a, &lines[l], 0, ci);
}

// Draws what is collected: the scroll first, then each line's runs (screen_write_collect_flush).
static void screen_write_collect_flush(struct sessions_screen_write *w, struct sessions_write_target *h,
                                       bool scroll_only) {
    struct sessions_screen *s = h->screen;
    if ((s->mode & SESSIONS_MODE_SYNC) != 0) {
        struct sessions_collect_line *lines = screen_write_lines(h);
        for (size_t i = 0; i < s->nwrite_list; i++) {
            lines[i].nitems = 0;
        }
        return;
    }
    if (w->scrolled != 0) {
        if (w->scrolled > s->rlower - s->rupper + 1) {
            w->scrolled = s->rlower - s->rupper + 1;
        }
        struct screen_write_base b = screen_write_initctx(w, h, 1);
        screen_write_send(h, SESSIONS_TTY_SCROLL_UP, b, w->scrolled, w->bg);
        if (screen_write_is_pane(h)) {
            screen_write_target_redraw_scrollbar(h);
        }
    }
    w->scrolled = 0;
    w->bg = 8;
    if (scroll_only) {
        return;
    }
    uint32_t cx = s->cx;
    uint32_t cy = s->cy;
    for (uint32_t y = 0; y < s->grid.sy; y++) {
        // The line's runs are taken, so any added while they are drawn are kept.
        struct sessions_collect_line *line = &screen_write_lines(h)[y];
        struct sessions_collect_item *items = line->items;
        size_t nitems = line->nitems;
        size_t cap = line->items_cap;
        line->items = nullptr;
        line->nitems = 0;
        line->items_cap = 0;
        uint32_t last = UINT32_MAX;
        for (size_t i = 0; i < nitems; i++) {
            struct sessions_collect_item ci = items[i];
            if (last != UINT32_MAX && ci.x <= last) {
                fault("collect list not in order: %u <= %u", ci.x, last);
            }
            screen_write_set_cursor(h, (int32_t)ci.x, (int32_t)y);
            if (ci.kind == SESSIONS_COLLECT_CLEAR) {
                struct screen_write_base b = screen_write_initctx(w, h, 1);
                screen_write_send(h, SESSIONS_TTY_CLEAR_CHARACTER, b, ci.used, ci.bg);
            } else {
                struct screen_write_base b = screen_write_initctx(w, h, 0);
                const struct sessions_collect_line *dl = &screen_write_lines(h)[y];
                struct sessions_ctx_data data = {
                    .kind = SESSIONS_CTX_DATA_BYTES,
                    .bytes = {(const char *)&dl->data[ci.x], ci.used},
                };
                screen_write_emit(h, SESSIONS_TTY_CELLS, b, &ci.gc, ci.wrapped, ci.used, -1, data, false);
            }
            last = ci.x;
        }
        line = &screen_write_lines(h)[y];
        if (line->items == nullptr) {
            line->items = items;
            line->items_cap = cap;
        } else {
            ALLOC_DROP(s->a, items, cap);
        }
    }
    s->cx = cx;
    s->cy = cy;
}

// Inserts a run on the cursor line (screen_write_collect_insert).
static void screen_write_collect_insert(struct sessions_write_target *h, struct sessions_collect_item ci) {
    uint32_t cy = h->screen->cy;
    size_t before = screen_write_collect_trim(h, cy, ci.x, ci.used, &ci.wrapped);
    struct sessions_collect_line *line = &screen_write_lines(h)[cy];
    screen_write_items_insert(h->screen->a, line, before == SIZE_MAX ? line->nitems : before, ci);
}

void sessions_screen_write_collect_end(struct sessions_screen_write *w, struct sessions_write_target *h) {
    if (w->item.used == 0) {
        return;
    }
    struct sessions_screen *s = h->screen;
    struct sessions_collect_item ci = w->item;
    w->item = screen_write_no_item;
    uint32_t cx = s->cx;
    uint32_t cy = s->cy;
    ci.x = cx;
    uint32_t used = ci.used;
    struct sessions_grid_cell cgc = ci.gc;
    screen_write_collect_insert(h, ci);

    bool has_bci = false;
    struct sessions_collect_item bci = screen_write_no_item;
    if (cx != 0) {
        uint32_t xx = cx;
        struct sessions_grid_cell gc = sessions_grid_default_cell;
        while (xx > 0) {
            sessions_grid_view_get_cell(&s->grid, xx, cy, &gc);
            if ((gc.flags & SESSIONS_GRID_FLAG_PADDING) == 0) {
                break;
            }
            sessions_grid_view_set_cell(&s->grid, xx, cy, &sessions_grid_default_cell);
            xx--;
        }
        if (xx != cx) {
            if (xx == 0) {
                sessions_grid_view_get_cell(&s->grid, 0, cy, &gc);
            }
            if (gc.data.width > 1 || (gc.flags & SESSIONS_GRID_FLAG_PADDING) != 0) {
                sessions_grid_view_set_cell(&s->grid, xx, cy, &sessions_grid_default_cell);
            }
            has_bci = true;
            bci.kind = SESSIONS_COLLECT_CLEAR;
            bci.x = xx;
            bci.bg = 8;
            bci.used = cx - xx;
        }
    }

    if (sessions_images_check_area(&s->images, cx, cy, used, 1)) {
        screen_write_redraw(h);
    }
    const struct sessions_collect_line *line = &screen_write_lines(h)[cy];
    str data = {(const char *)&line->data[cx], used};
    sessions_grid_view_set_cells(&s->grid, cx, cy, &cgc, data);
    if (has_bci) {
        screen_write_collect_insert(h, bci);
    }
    screen_write_set_cursor(h, (int32_t)(cx + used), -1);

    uint32_t ncx = s->cx;
    uint32_t xx = ncx;
    while (xx < s->grid.sx) {
        struct sessions_grid_cell gc;
        sessions_grid_view_get_cell(&s->grid, xx, cy, &gc);
        if ((gc.flags & SESSIONS_GRID_FLAG_PADDING) == 0) {
            break;
        }
        sessions_grid_view_set_cell(&s->grid, xx, cy, &sessions_grid_default_cell);
        xx++;
    }
    if (xx != ncx) {
        struct sessions_collect_item aci = screen_write_no_item;
        aci.kind = SESSIONS_COLLECT_CLEAR;
        aci.x = ncx;
        aci.bg = 8;
        aci.used = xx - ncx;
        screen_write_collect_insert(h, aci);
    }
}

void sessions_screen_write_collect_add(struct sessions_screen_write *w, struct sessions_write_target *h,
                                       const struct sessions_grid_cell *gc) {
    struct sessions_screen *s = h->screen;
    uint32_t sx = sessions_screen_line_size_x(s, s->cy);
    // input.c ends the collection at anything not a plain character, so the style needn't be
    // checked.
    bool collect = !(gc->data.width != 1 || gc->data.size != 1 || gc->data.data[0] >= 0x7f ||
                     (gc->flags & SESSIONS_GRID_FLAG_TAB) != 0 || (gc->attr & SESSIONS_ATTR_CHARSET) != 0 ||
                     (s->mode & SESSIONS_MODE_WRAP) == 0 || (s->mode & SESSIONS_MODE_INSERT) != 0 || s->has_sel);
    if (!collect) {
        sessions_screen_write_collect_end(w, h);
        screen_write_collect_flush(w, h, false);
        sessions_screen_write_cell(w, h, gc);
        return;
    }
    if (s->cx > sx - 1 || w->item.used > sx - 1 - s->cx) {
        sessions_screen_write_collect_end(w, h);
    }
    if (s->cx > sx - 1) {
        w->item.wrapped = true;
        sessions_screen_write_linefeed(w, h, true, 8);
        screen_write_set_cursor(h, 0, -1);
    }
    if (w->item.used == 0) {
        w->item.gc = *gc;
    }
    uint32_t cx = s->cx;
    uint32_t cy = s->cy;
    uint32_t used = w->item.used;
    size_t size_x = s->grid.sx;
    struct sessions_collect_line *line = &screen_write_lines(h)[cy];
    if (line->ndata < size_x) {
        line->data = line->data == nullptr ? ALLOC(s->a, uint8_t, size_x)
                                           : ALLOC_RESIZE(s->a, line->data, line->ndata, size_x);
        memset(&line->data[line->ndata], 0, size_x - line->ndata);
        line->ndata = size_x;
    }
    line->data[cx + used] = gc->data.data[0];
    w->item.used++;
}

// Combines a zero-width character, a modifier or the like onto the cell before; whether it was
// taken (screen_write_combine).
static bool screen_write_combine(struct sessions_screen_write *w, struct sessions_write_target *h,
                                 const struct sessions_grid_cell *gc) {
    struct sessions_screen *s = h->screen;
    const struct sessions_utf8_data *ud = &gc->data;
    uint32_t cx = s->cx;
    uint32_t cy = s->cy;
    // U+3164 HANGUL FILLER is ignored entirely.
    if (sessions_utf8_is_hangul_filler(ud)) {
        return true;
    }
    // A character that makes no sense alone is dropped if it can't combine.
    bool force_wide = false;
    bool zero_width;
    if (sessions_utf8_is_zwj(ud)) {
        zero_width = true;
    } else if (sessions_utf8_is_vs(ud)) {
        if (sessions_screen_variation_selector_always_wide()) {
            force_wide = true;
        }
        zero_width = true;
    } else {
        zero_width = ud->width == 0;
    }
    // Nothing combines an empty character or at the left.
    if (ud->size < 2 || cx == 0) {
        return zero_width;
    }
    uint32_t n = 1;
    struct sessions_grid_cell last;
    sessions_grid_view_get_cell(&s->grid, cx - n, cy, &last);
    if (cx != 1 && (last.flags & SESSIONS_GRID_FLAG_PADDING) != 0) {
        n = 2;
        sessions_grid_view_get_cell(&s->grid, cx - n, cy, &last);
    }
    if (n != last.data.width || (last.flags & SESSIONS_GRID_FLAG_PADDING) != 0) {
        return zero_width;
    }
    // Combine a Hangul Jamo, a zero width character, a modifier, or after a ZWJ.
    if (!zero_width) {
        switch (sessions_hanguljamo_check_state(&last.data, ud)) {
        case SESSIONS_HANGULJAMO_NOT_COMPOSABLE:
            return true;
        case SESSIONS_HANGULJAMO_CHOSEONG:
            return false;
        case SESSIONS_HANGULJAMO_COMPOSABLE:
            break;
        case SESSIONS_HANGULJAMO_NOT_HANGULJAMO:
            if (sessions_utf8_should_combine(&last.data, ud) || sessions_utf8_should_combine(ud, &last.data)) {
                force_wide = true;
            } else if (!sessions_utf8_has_zwj(&last.data)) {
                return false;
            }
            break;
        }
    }
    // Too long once combined.
    if ((size_t)last.data.size + ud->size > SESSIONS_UTF8_SIZE) {
        return false;
    }
    screen_write_collect_flush(w, h, false);

    memcpy(&last.data.data[last.data.size], ud->data, ud->size);
    last.data.size = (uint8_t)(last.data.size + ud->size);

    // Modifiers and the variation selector make it two wide.
    if (last.data.width == 1 && force_wide) {
        last.data.width = 2;
        n = 2;
        cx++;
    } else {
        force_wide = false;
    }
    sessions_grid_view_set_cell(&s->grid, cx - n, cy, &last);
    if (force_wide) {
        sessions_grid_view_set_padding(&s->grid, cx - 1, cy);
    }
    // Redraw it; made two wide, the terminal's cursor is reset too, since whether it took the
    // character as one or two wide is unknown.
    screen_write_set_cursor(h, (int32_t)(cx - n), (int32_t)cy);
    struct screen_write_base b = screen_write_initctx(w, h, 0);
    screen_write_emit(h, SESSIONS_TTY_CELL, b, &last, false, force_wide ? 1 : 0, -1, screen_write_no_data, false);
    screen_write_set_cursor(h, (int32_t)cx, (int32_t)cy);
    return true;
}

// Overwriting a wide character or its padding clears every cell it covered
// (screen_write_overwrite); whether any was.
static bool screen_write_overwrite(struct sessions_write_target *h, const struct sessions_grid_cell *gc,
                                   uint32_t width) {
    struct sessions_screen *s = h->screen;
    uint32_t cx = s->cx;
    uint32_t cy = s->cy;
    uint32_t sx = s->grid.sx;
    struct sessions_grid *gd = &s->grid;
    bool done = false;
    struct sessions_grid_cell tmp;
    if ((gc->flags & SESSIONS_GRID_FLAG_PADDING) != 0) {
        // Padding: clear back to its character (this cell is written later anyway).
        uint32_t xx = cx + 1;
        for (;;) {
            xx--;
            if (xx == 0) {
                break;
            }
            sessions_grid_view_get_cell(gd, xx, cy, &tmp);
            if ((tmp.flags & SESSIONS_GRID_FLAG_PADDING) == 0) {
                break;
            }
            sessions_grid_view_set_cell(gd, xx, cy, &sessions_grid_default_cell);
        }
        sessions_grid_view_set_cell(gd, xx, cy, &sessions_grid_default_cell);
        done = true;
    }
    // The padding of characters the new one covers.
    if (width != 1 || gc->data.width != 1 || (gc->flags & SESSIONS_GRID_FLAG_PADDING) != 0) {
        uint32_t xx = cx + width - 1;
        for (;;) {
            xx++;
            if (xx >= sx) {
                break;
            }
            sessions_grid_view_get_cell(gd, xx, cy, &tmp);
            if ((tmp.flags & SESSIONS_GRID_FLAG_PADDING) == 0) {
                break;
            }
            if ((gc->flags & SESSIONS_GRID_FLAG_TAB) != 0) {
                struct sessions_grid_cell t = *gc;
                t.data = sessions_utf8_one(' ');
                sessions_grid_view_set_cell(gd, xx, cy, &t);
            } else {
                sessions_grid_view_set_cell(gd, xx, cy, &sessions_grid_default_cell);
            }
            done = true;
        }
    }
    return done;
}

void sessions_screen_write_cell(struct sessions_screen_write *w, struct sessions_write_target *h,
                                const struct sessions_grid_cell *gc) {
    struct sessions_screen *s = h->screen;
    // Padding cells are ignored.
    if ((gc->flags & SESSIONS_GRID_FLAG_PADDING) != 0) {
        return;
    }
    // Combining with the cell before.
    if (screen_write_combine(w, h, gc)) {
        return;
    }
    // Any scrolling first.
    screen_write_collect_flush(w, h, true);

    uint32_t width = gc->data.width;
    uint32_t sx = sessions_screen_line_size_x(s, s->cy);
    uint32_t sy = s->grid.sy;
    bool skip = true;
    bool redraw = false;

    // A character that doesn't fit is ignored.
    if ((s->mode & SESSIONS_MODE_WRAP) == 0 && width > 1 && (width > sx || (s->cx != sx && s->cx > sx - width))) {
        return;
    }
    // In insert mode, room for the cells.
    if ((s->mode & SESSIONS_MODE_INSERT) != 0) {
        sessions_grid_view_insert_cells(&s->grid, s->cx, s->cy, width, 8);
        skip = false;
    }
    // Wrap if it doesn't fit on the line.
    if ((s->mode & SESSIONS_MODE_WRAP) != 0 && s->cx > sx - width) {
        sessions_screen_write_linefeed(w, h, true, 8);
        screen_write_set_cursor(h, 0, -1);
        screen_write_collect_flush(w, h, false);
        sx = sessions_screen_line_size_x(s, s->cy);
    }
    // The cursor must be in range.
    if (s->cx > sx - width || s->cy > sy - 1) {
        return;
    }
    struct screen_write_base b = screen_write_initctx(w, h, 0);

    // Overwriting UTF-8 characters.
    uint32_t cx = s->cx;
    uint32_t cy = s->cy;
    uint32_t y = s->grid.hsize + cy;
    if ((sessions_grid_get_line(&s->grid, y)->flags & SESSIONS_GRID_LINE_EXTENDED) != 0) {
        struct sessions_grid_cell now;
        sessions_grid_view_get_cell(&s->grid, cx, cy, &now);
        if (screen_write_overwrite(h, &now, width)) {
            redraw = true;
            skip = false;
        }
    }
    // A wide character's padding: there is room already.
    for (uint32_t xx = cx + 1; xx < cx + width; xx++) {
        sessions_grid_view_set_padding(&s->grid, xx, cy);
        skip = false;
    }
    // No change, no draw.
    if (skip) {
        const struct sessions_grid_line *gl = sessions_grid_get_line(&s->grid, y);
        if (cx >= gl->cellsize) {
            skip = sessions_grid_cells_equal(gc, &sessions_grid_default_cell);
        } else {
            const struct sessions_grid_cell_entry *gce = &gl->celldata[cx];
            skip = !((gce->flags & SESSIONS_GRID_FLAG_EXTENDED) != 0 || gc->flags != gce->flags ||
                     gc->attr != gce->data[0] || gc->fg != gce->data[1] || gc->bg != gce->data[2] ||
                     gc->data.width != 1 || gc->data.size != 1 || gce->data[3] != gc->data.data[0]);
        }
    }
    // The selected flag, and the cell.
    bool selected = sessions_screen_check_selection(s, cx, cy);
    if (selected && (gc->flags & SESSIONS_GRID_FLAG_SELECTED) == 0) {
        struct sessions_grid_cell t = *gc;
        t.flags |= SESSIONS_GRID_FLAG_SELECTED;
        sessions_grid_view_set_cell(&s->grid, cx, cy, &t);
    } else if (!selected && (gc->flags & SESSIONS_GRID_FLAG_SELECTED) != 0) {
        struct sessions_grid_cell t = *gc;
        t.flags &= (uint8_t)~SESSIONS_GRID_FLAG_SELECTED;
        sessions_grid_view_set_cell(&s->grid, cx, cy, &t);
    } else if (!skip) {
        sessions_grid_view_set_cell(&s->grid, cx, cy, gc);
    }
    if (selected) {
        skip = false;
    }
    // The cursor: not wrapping, it stays on the last character to replace it.
    uint32_t not_wrap = (s->mode & SESSIONS_MODE_WRAP) == 0 ? 1 : 0;
    if (cx <= sx - not_wrap - width && sx >= not_wrap + width) {
        screen_write_set_cursor(h, (int32_t)(cx + width), -1);
    } else {
        screen_write_set_cursor(h, (int32_t)(sx - not_wrap), -1);
    }
    // Room for it in insert mode.
    if ((s->mode & SESSIONS_MODE_INSERT) != 0) {
        screen_write_collect_flush(w, h, false);
        screen_write_send(h, SESSIONS_TTY_INSERT_CHARACTER, b, width, -1);
    }
    // To the terminal.
    if (!skip && (s->mode & SESSIONS_MODE_SYNC) == 0) {
        struct sessions_grid_cell cell = *gc;
        if (selected) {
            struct sessions_grid_cell sc;
            if (sessions_screen_select_cell(s, gc, &sc)) {
                cell = sc;
            }
        }
        screen_write_emit(h, SESSIONS_TTY_CELL, b, &cell, false, redraw ? 2 : 0, -1, screen_write_no_data, false);
    }
}

void sessions_screen_write_set_selection(struct sessions_screen_write *w, struct sessions_write_target *h, str flags,
                                         str data) {
    struct screen_write_base b = screen_write_initctx(w, h, 0);
    struct sessions_ctx_data d = {.kind = SESSIONS_CTX_DATA_SELECTION, .flags = flags, .data = data};
    screen_write_emit(h, SESSIONS_TTY_SET_SELECTION, b, nullptr, false, (uint32_t)data.len, -1, d, false);
}

void sessions_screen_write_raw_string(struct sessions_screen_write *w, struct sessions_write_target *h, str data,
                                      bool allow_invisible_panes) {
    struct screen_write_base b = screen_write_initctx(w, h, 0);
    struct sessions_ctx_data d = {.kind = SESSIONS_CTX_DATA_BYTES, .bytes = data};
    screen_write_emit(h, SESSIONS_TTY_RAW_STRING, b, nullptr, false, (uint32_t)data.len, -1, d,
                      allow_invisible_panes);
}

static void screen_write_emit_image(struct sessions_write_target *h, struct screen_write_base b, size_t i) {
    struct sessions_ctx_data d = {.kind = SESSIONS_CTX_DATA_IMAGE, .image = h->screen->images.images.items[i].serial};
    screen_write_emit(h, SESSIONS_TTY_SIXEL_IMAGE, b, nullptr, false, 0, -1, d, false);
}

void sessions_screen_write_place_image(struct sessions_screen_write *w, struct sessions_write_target *h,
                                       struct sessions_sixel_image si, uint32_t id, uint32_t placement, bool stay,
                                       const uint8_t *pixels, size_t npixels, uint32_t pw, uint32_t ph,
                                       uint32_t bpp) {
    struct sessions_screen *s = h->screen;
    uint32_t cx = s->cx;
    uint32_t cy = s->cy;
    uint32_t x;
    uint32_t y;
    sessions_sixel_size_in_cells(&si, &x, &y);
    uint32_t sx = s->grid.sx - cx;
    uint32_t sy = s->grid.sy - cy;
    if (x > sx || y > sy) {
        struct sessions_sixel_image scaled;
        bool ok = sessions_sixel_scale(&si, 0, 0, 0, 0, x < sx ? x : sx, y < sy ? y : sy, true, &scaled);
        sessions_sixel_drop(&si);
        if (!ok) {
            return;
        }
        si = scaled;
        sessions_sixel_size_in_cells(&si, &x, &y);
        pixels = nullptr;
    }
    screen_write_collect_flush(w, h, false);
    struct screen_write_base b = screen_write_initctx(w, h, 0);
    bool replaced;
    size_t i = sessions_images_place(&s->images, si, cx, cy, id, placement, &replaced);
    if (pixels != nullptr) {
        size_t n = (size_t)pw * ph * bpp;
        if (n > npixels) {
            n = npixels;
        }
        sessions_image_set_pixels(&s->images.images.items[i], (str){(const char *)pixels, n}, pw, ph, bpp, x, y);
    }
    if (replaced) {
        screen_write_redraw(h);
    }
    screen_write_emit_image(h, b, i);
    if (!stay) {
        sessions_screen_write_cursor_move(w, h, (int32_t)(cx + x), (int32_t)(cy + y - 1), false);
    }
}

void sessions_screen_write_place_image_virtual(struct sessions_screen_write *w, struct sessions_write_target *h,
                                               struct sessions_sixel_image si, uint32_t id, const uint8_t *pixels,
                                               size_t npixels, uint32_t pw, uint32_t ph, uint32_t bpp, uint32_t cols,
                                               uint32_t rows) {
    (void)w;
    (void)sessions_images_virtual_place(&h->screen->images, si, id, pixels, npixels, pw, ph, bpp, cols, rows);
    screen_write_redraw(h);
}

void sessions_screen_write_delete_images(struct sessions_screen_write *w, struct sessions_write_target *h, bool all,
                                         uint32_t id) {
    (void)w;
    bool redraw = sessions_images_delete(&h->screen->images, all, id);
    redraw |= sessions_images_virtual_delete(&h->screen->images, all, id);
    if (redraw) {
        screen_write_redraw(h);
    }
}

void sessions_screen_write_sixel_image(struct sessions_screen_write *w, struct sessions_write_target *h,
                                       struct sessions_sixel_image si, int32_t bg) {
    struct sessions_screen *s = h->screen;
    uint32_t sx_s = s->grid.sx;
    uint32_t sy_s = s->grid.sy;
    uint32_t cy = s->cy;
    uint32_t cx = s->cx;
    if (sy_s == 1) {
        sessions_sixel_drop(&si);
        return;
    }
    uint32_t x;
    uint32_t y;
    sessions_sixel_size_in_cells(&si, &x, &y);
    if (x > sx_s || y > sy_s - 1) {
        uint32_t sx = x > sx_s - cx ? sx_s - cx : x;
        uint32_t sy = y < sy_s - 1 ? y : sy_s - 1;
        struct sessions_sixel_image scaled;
        bool ok = sessions_sixel_scale(&si, 0, 0, 0, y - sy, sx, sy, true, &scaled);
        sessions_sixel_drop(&si);
        if (!ok) {
            return;
        }
        si = scaled;
        sessions_sixel_size_in_cells(&si, &x, &y);
    }
    uint32_t sy = sy_s - cy;
    if (sy <= y) {
        uint32_t lines = y - sy + 1;
        if (sessions_images_scroll_up(&s->images, lines)) {
            screen_write_redraw(h);
        }
        for (uint32_t i = 0; i < lines; i++) {
            sessions_grid_view_scroll_region_up(&s->grid, 0, sy_s - 1, bg);
            screen_write_collect_scroll(h, bg);
        }
        w->scrolled += lines;
        if (lines > cy) {
            sessions_screen_write_cursor_move(w, h, -1, 0, false);
        } else {
            sessions_screen_write_cursor_move(w, h, -1, (int32_t)(cy - lines), false);
        }
    }
    screen_write_collect_flush(w, h, false);
    struct screen_write_base b = screen_write_initctx(w, h, 0);
    size_t i = sessions_images_store(&s->images, si, s->cx, s->cy);
    screen_write_emit_image(h, b, i);
    sessions_screen_write_cursor_move(w, h, 0, (int32_t)(cy + y), false);
}

void sessions_screen_write_alternate_on(struct sessions_screen_write *w, struct sessions_write_target *h,
                                        const struct sessions_grid_cell *gc, bool cursor) {
    if (screen_write_is_pane(h) && !screen_write_alternate_screen(h)) {
        return;
    }
    screen_write_collect_flush(w, h, false);
    sessions_screen_alternate_on(h->screen, gc, cursor);
    if (screen_write_is_pane(h)) {
        screen_write_target_alternate_changed(h);
    }
    (void)screen_write_initctx(w, h, 1);
    screen_write_target_redraw(h);
}

void sessions_screen_write_alternate_off(struct sessions_screen_write *w, struct sessions_write_target *h,
                                         struct sessions_grid_cell *gc, bool cursor) {
    if (screen_write_is_pane(h) && !screen_write_alternate_screen(h)) {
        return;
    }
    screen_write_collect_flush(w, h, false);
    sessions_screen_alternate_off(h->screen, gc, cursor);
    if (screen_write_is_pane(h)) {
        screen_write_target_alternate_changed(h);
    }
    (void)screen_write_initctx(w, h, 1);
    screen_write_target_redraw(h);
}

void sessions_sixel_to_screen(struct allocator *a, const struct sessions_sixel_image *si, struct sessions_screen *s) {
    uint32_t sx;
    uint32_t sy;
    sessions_sixel_size_in_cells(si, &sx, &sy);
    sessions_screen_init(s, a, sx, sy, 0);
    struct sessions_grid_cell gc = sessions_grid_default_cell;
    gc.attr |= SESSIONS_ATTR_CHARSET | SESSIONS_ATTR_DIM;
    gc.data = sessions_utf8_one('~');
    struct sessions_write_target h = {.screen = s};
    struct sessions_screen_write w;
    sessions_screen_write_start(&w, &h);
    if (sx == 1 || sy == 1) {
        for (uint32_t y = 0; y < sy; y++) {
            for (uint32_t x = 0; x < sx; x++) {
                sessions_grid_view_set_cell(&s->grid, x, y, &gc);
            }
        }
    } else {
        sessions_screen_write_box(&w, &h, sx, sy, SESSIONS_BOX_LINES_DEFAULT, nullptr, nullptr, nullptr);
        for (uint32_t y = 1; y + 1 < sy; y++) {
            for (uint32_t x = 1; x + 1 < sx; x++) {
                sessions_grid_view_set_cell(&s->grid, x, y, &gc);
            }
        }
    }
    sessions_screen_write_stop(&w, &h);
}
