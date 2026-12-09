// Drawing a line of a screen to a terminal (tty.h; the Rust's tty/draw_line.rs): runs of like cells
// written together, blank runs cleared with the cheapest code the terminal has, line sizes kept,
// hidden text and placeholders drawn blank.
//
// From tmux's tty-draw.c:
// Copyright (c) 2026 Nicholas Marriott <nicholas.marriott@gmail.com>
// ISC licence: see COPYING.
#include "sessions/tty.h"

#include "sessions/core.h"
#include "sessions/image_placeholder.h"
#include "sessions/pane.h"
#include "sessions/screen.h"
#include "sessions/server.h"
#include "sessions/ui.h"

const struct sessions_screen *sessions_tty_src_get(const struct sessions_core *core, struct sessions_tty_src src) {
    if (src.given != nullptr) {
        return src.given;
    }
    const struct sessions_pane *p = sessions_core_pane(core, src.pane);
    if (p == nullptr) {
        return nullptr;
    }
    if (p->nmodes != 0) {
        return sessions_mode_screen(p->modes[0]);
    }
    return sessions_pane_shown_screen(p);
}

bool sessions_tty_src_hidden_text(struct sessions_core *core, struct sessions_tty_src src, uint32_t py,
                                  uint32_t *start, uint32_t *end) {
    if (src.given != nullptr) {
        struct sessions_screen *s = src.given;
        if (!sessions_screen_hides_text(s)) {
            return false;
        }
        // Asked as of a copy: the line's mark is put back as it was.
        struct sessions_grid_line *gl = sessions_grid_get_line(&s->grid, s->grid.hsize + py);
        int32_t flags = gl->flags;
        bool found = sessions_screen_hidden_text(s, py, start, end);
        gl = sessions_grid_get_line(&s->grid, s->grid.hsize + py);
        gl->flags = flags;
        return found;
    }
    struct sessions_pane *p = sessions_core_pane(core, src.pane);
    if (p == nullptr || p->nmodes != 0 || p->held != nullptr) {
        return false;
    }
    return sessions_screen_hidden_text(&p->base, py, start, end);
}

// A visible line's flags, 0 for one the grid hasn't.
int32_t sessions_tty_src_line_flags(const struct sessions_screen *s, uint32_t py) {
    const struct sessions_grid_line *gl = sessions_grid_peek_line(&s->grid, s->grid.hsize + py);
    return gl == nullptr ? 0 : gl->flags;
}

// Clears part of a line while drawing it (tty_draw_line_clear).
static void tty_draw_line_clear(struct sessions_ttyw *w, uint32_t px, uint32_t py, uint32_t nx,
                                const struct sessions_grid_cell *defaults, uint32_t bg, bool wrapped) {
    if (nx == 0) {
        return;
    }
    // A window clears a rectangle in the pen's background.
    if (sessions_ttyw_cells(w)) {
        struct sessions_draw_terminal dt;
        if (sessions_ttyw_draw_begin(w, &dt)) {
            w->tty->backend.ops->clear(w->tty->backend.data, &dt, px, py, nx, 1);
            sessions_ttyw_draw_end(w, &dt);
        }
        return;
    }

    uint32_t lsx = w->tty->sx;
    if (sessions_tty_get_line_size(w->tty, py) > 0) {
        lsx /= 2;
    }

    // Genuine BCE: escape sequences.
    if (!wrapped && nx >= 10 && !sessions_ttyw_fake_bce(w, defaults, bg)) {
        if (px + nx >= lsx && sessions_ttyw_has(w, SESSIONS_TTYC_EL)) {
            sessions_ttyw_cursor(w, px, py);
            sessions_ttyw_putcode(w, SESSIONS_TTYC_EL);
            return;
        }
        if (px == 0 && sessions_ttyw_has(w, SESSIONS_TTYC_EL1)) {
            sessions_ttyw_cursor(w, px + nx - 1, py);
            sessions_ttyw_putcode(w, SESSIONS_TTYC_EL1);
            return;
        }
        if (sessions_ttyw_has(w, SESSIONS_TTYC_ECH)) {
            sessions_ttyw_cursor(w, px, py);
            sessions_ttyw_putcode_i(w, SESSIONS_TTYC_ECH, (int32_t)nx);
            return;
        }
    }

    // Spaces.
    if (px != 0 || !wrapped) {
        sessions_ttyw_cursor(w, px, py);
    }
    if (nx == 1) {
        sessions_ttyw_putc(w, ' ');
    } else if (nx == 2) {
        sessions_ttyw_putn(w, STR("  "), 2);
    } else {
        sessions_ttyw_repeat_space(w, nx);
    }
}

// How many cells from here are empty (tty_draw_line_get_empty).
static uint32_t tty_draw_get_empty(const struct sessions_grid_cell *gc, uint32_t nx) {
    if (gc->data.width != 1 && gc->data.width > nx) {
        return nx;
    }
    if (gc->attr != 0 || gc->link != 0) {
        return 0;
    }
    if ((gc->flags & SESSIONS_GRID_FLAG_CLEARED) != 0) {
        return 1;
    }
    if ((gc->flags & SESSIONS_GRID_FLAG_TAB) != 0) {
        return gc->data.width;
    }
    if (gc->data.size == 1 && gc->data.data[0] == ' ') {
        return 1;
    }
    return 0;
}

enum tty_draw_state : uint8_t {
    TTY_DRAW_FIRST,
    TTY_DRAW_FLUSH,
    TTY_DRAW_NEW1,
    TTY_DRAW_NEW2,
    TTY_DRAW_EMPTY,
    TTY_DRAW_SAME,
    TTY_DRAW_PAD,
    TTY_DRAW_DONE,
};

// The most bytes collected before a run is written.
#define TTY_DRAW_BUF_SIZE 1000u

// What a run being collected holds: its bytes, where each cell ends and its width.
struct tty_draw_run {
    struct buf bytes;
    size_t *ends;
    uint8_t *widths;
    size_t count;
    size_t cap;
    uint32_t width;
};

static void tty_draw_run_push(struct tty_draw_run *r, struct allocator *a, const struct sessions_grid_cell *gc) {
    buf_put(&r->bytes, sessions_utf8_bytes(&gc->data));
    if (r->count == r->cap) {
        size_t cap = r->cap == 0 ? 64 : r->cap * 2;
        r->ends = r->ends == nullptr ? ALLOC(a, size_t, cap) : ALLOC_RESIZE(a, r->ends, r->cap, cap);
        r->widths = r->widths == nullptr ? ALLOC(a, uint8_t, cap) : ALLOC_RESIZE(a, r->widths, r->cap, cap);
        r->cap = cap;
    }
    r->ends[r->count] = r->bytes.len;
    r->widths[r->count] = gc->data.width;
    r->count++;
    r->width += gc->data.width;
}

// Writes what a run collected, as last looks (the flush of tty_draw_line).
static void tty_draw_run_flush(struct sessions_ttyw *w, struct tty_draw_run *r, const struct sessions_grid_cell *last) {
    if (sessions_ttyw_cells(w)) {
        size_t start = 0;
        for (size_t k = 0; k < r->count; k++) {
            sessions_ttyw_putn(w, str_slice(buf_str(&r->bytes), start, r->ends[k] - start), r->widths[k]);
            start = r->ends[k];
        }
    } else if ((last->attr & SESSIONS_ATTR_CHARSET) == 0) {
        sessions_ttyw_putn(w, buf_str(&r->bytes), r->width);
    } else {
        for (size_t k = 0; k < r->bytes.len; k++) {
            sessions_ttyw_putc(w, (uint8_t)r->bytes.ptr[k]);
        }
    }
    buf_clear(&r->bytes);
    r->width = 0;
    r->count = 0;
}

static const char *tty_draw_state_name(enum tty_draw_state s) {
    switch (s) {
    case TTY_DRAW_FIRST:
        return "First";
    case TTY_DRAW_FLUSH:
        return "Flush";
    case TTY_DRAW_NEW1:
        return "New1";
    case TTY_DRAW_NEW2:
        return "New2";
    case TTY_DRAW_EMPTY:
        return "Empty";
    case TTY_DRAW_SAME:
        return "Same";
    case TTY_DRAW_PAD:
        return "Pad";
    case TTY_DRAW_DONE:
        return "Done";
    }
    return "?";
}

// The cell at x of the line, as the screen has it (the default where it hasn't the screen).
static struct sessions_grid_cell tty_draw_cell_at(const struct sessions_core *core, struct sessions_tty_src src,
                                                  uint32_t x, uint32_t py) {
    const struct sessions_screen *s = sessions_tty_src_get(core, src);
    struct sessions_grid_cell gc = sessions_grid_default_cell;
    if (s != nullptr) {
        sessions_grid_view_get_cell(&s->grid, x, py, &gc);
    }
    return gc;
}

// A selected cell as the selection draws it, else itself.
static struct sessions_grid_cell tty_draw_select(const struct sessions_core *core, struct sessions_tty_src src,
                                                 const struct sessions_grid_cell *gc) {
    const struct sessions_screen *s = sessions_tty_src_get(core, src);
    struct sessions_grid_cell out;
    if (s != nullptr && sessions_screen_select_cell(s, gc, &out)) {
        return out;
    }
    return *gc;
}

// Draws cells px..px+nx of screen line py at atx,aty on the terminal (tty_draw_line).
void sessions_ttyw_draw_line(struct sessions_ttyw *w, struct sessions_tty_src src, uint32_t px, uint32_t py,
                             uint32_t nx, uint32_t atx, uint32_t aty, const struct sessions_grid_cell *defaults,
                             const struct sessions_colour_palette *palette) {
    sessions_log_debug("tty_draw_line: px=%u py=%u nx=%u atx=%u aty=%u", px, py, nx, atx, aty);

    // Nothing past the end of the terminal (TMUX-250: a whole line passes UINT_MAX).
    uint32_t tsx = w->tty->sx;
    if (atx >= tsx) {
        return;
    }
    if (nx > tsx - atx) {
        nx = tsx - atx;
    }
    if (nx == 0) {
        return;
    }

    const struct sessions_screen *sc = sessions_tty_src_get(w->core, src);
    if (sc == nullptr) {
        return;
    }
    uint32_t ssx = sc->grid.sx;
    const struct sessions_grid_line *gl = sessions_grid_peek_line(&sc->grid, sc->grid.hsize + py);
    int32_t line_size = gl == nullptr ? 0 : gl->flags & SESSIONS_GRID_LINE_SIZE;
    uint32_t cellsize = gl == nullptr ? 0 : gl->cellsize;
    bool prev_wrapped = py != 0 && (sessions_tty_src_line_flags(sc, py - 1) & SESSIONS_GRID_LINE_WRAPPED) != 0;
    const struct sessions_hyperlinks *hl = sc->hyperlinks;
    struct sessions_tty_screen_cursor cursor = sessions_tty_screen_cursor(sc);

    // A line across the whole row gives the row its size; anything else needs it normal.
    if (atx == px && ssx == tsx) {
        if (px == 0 && nx >= tsx) {
            sessions_ttyw_set_line_size(w, aty, line_size);
        }
    } else if (sessions_tty_get_line_size(w->tty, aty) != 0) {
        sessions_ttyw_set_line_size(w, aty, 0);
    }
    if (sessions_tty_get_line_size(w->tty, aty) > 0) {
        uint32_t lsx = tsx / 2;
        if (atx >= lsx) {
            return;
        }
        if (nx > lsx - atx) {
            nx = lsx - atx;
        }
    }

    // Clamp to cellsize, not cellused: background cells may follow (BCE).
    uint32_t ex;
    if (ssx > cellsize) {
        ex = cellsize;
    } else {
        ex = ssx;
        if (px > ex) {
            return;
        }
        if (px + nx > ex) {
            nx = ex - px;
        }
    }
    if (ex < nx) {
        ex = nx;
    }
    sessions_log_debug("tty_draw_line: drawing %u-%u,%u (end %u) at %u,%u; defaults: fg=%d, bg=%d", px, px + nx, py,
                       ex, atx, aty, defaults->fg, defaults->bg);

    // Padding at the start: a wide character was cut. Clear it.
    uint32_t cx = 0;
    for (uint32_t i = px; i < px + nx; i++) {
        if ((tty_draw_cell_at(w->core, src, i, py).flags & SESSIONS_GRID_FLAG_PADDING) == 0) {
            break;
        }
        cx++;
    }
    if (cx != 0) {
        // The previous cell's background.
        uint32_t i = px + 1;
        struct sessions_grid_cell gc = sessions_grid_default_cell;
        while (i > 0) {
            gc = tty_draw_cell_at(w->core, src, i - 1, py);
            if ((gc.flags & SESSIONS_GRID_FLAG_PADDING) == 0) {
                break;
            }
            i--;
        }
        int32_t bg = gc.bg;
        if (i == 0) {
            bg = defaults->bg;
        } else if ((gc.flags & SESSIONS_GRID_FLAG_SELECTED) != 0) {
            bg = tty_draw_select(w->core, src, &gc).bg;
        }
        // The C sets the attributes from its last cell, not yet set here: the default.
        sessions_ttyw_attributes(w, &sessions_grid_default_cell, defaults, palette, hl);
        sessions_log_debug("tty_draw_line: clearing %u padding cells", cx);
        tty_draw_line_clear(w, atx, aty, cx, defaults, (uint32_t)bg, false);
        if (cx == nx) {
            return;
        }
        atx += cx;
        px += cx;
        nx -= cx;
        ex -= cx;
    }

    // Did the previous line wrap on to this one? Not on Windows, whose console wraps a row itself
    // (win32-wrap.sh).
    bool wrapped = false;
#ifndef _WIN32
    if (py != 0 && atx == 0 && w->tty->cx != SESSIONS_TTY_UNKNOWN && w->tty->cx >= w->tty->sx && nx == w->tty->sx &&
        prev_wrapped) {
        wrapped = true;
    }
#else
    (void)prev_wrapped;
#endif

    // Cursor off while drawing, region and margins reset.
    int32_t saved = w->tty->flags & SESSIONS_TTYF_NOCURSOR;
    w->tty->flags |= SESSIONS_TTYF_NOCURSOR;
    sessions_ttyw_update_mode(w, w->tty->mode, &cursor);
    sessions_ttyw_region_off(w);
    sessions_ttyw_margin_off(w);

    struct sessions_grid_cell last = sessions_grid_default_cell;
    last.bg = defaults->bg;
    sessions_ttyw_default_attributes(w, defaults, palette, 8, hl);

    uint32_t hsx = 0;
    uint32_t hex = 0;
    bool hidden = sessions_tty_src_hidden_text(w->core, src, py, &hsx, &hex);

    struct allocator *a = w->tty->a;
    struct tty_draw_run run = {0};
    buf_init(&run.bytes, a);
    uint32_t last_i = 0;
    uint32_t i = 0;
    enum tty_draw_state current = TTY_DRAW_FIRST;
    for (;;) {
        uint32_t empty = 0;
        enum tty_draw_state next;
        struct sessions_grid_cell gcp = sessions_grid_default_cell;
        if (i == nx) {
            next = TTY_DRAW_DONE;
        } else {
            struct sessions_grid_cell gc = tty_draw_cell_at(w->core, src, px + i, py);
            if (hidden && px + i >= hsx && px + i < hex) {
                gc = sessions_grid_default_cell;
            }
            // A placeholder is blank; its image cell goes over it.
            if (sessions_image_placeholder_cell(&gc, nullptr)) {
                gc = sessions_image_placeholder_blank(&gc);
            }
            gcp = sessions_ttyw_check_codeset(w, &gc);
            if ((gcp.flags & SESSIONS_GRID_FLAG_SELECTED) != 0) {
                gcp = tty_draw_select(w->core, src, &gcp);
            }

            // The empty width.
            if (i >= ex) {
                empty = 1;
            } else if (gcp.data.width > nx - i) {
                empty = nx - i;
            } else if (gcp.bg != last.bg) {
                empty = 0;
            } else {
                empty = tty_draw_get_empty(&gcp, nx - i);
            }

            if (empty != 0) {
                next = TTY_DRAW_EMPTY;
            } else if (current == TTY_DRAW_FIRST) {
                next = TTY_DRAW_SAME;
            } else if ((gcp.flags & SESSIONS_GRID_FLAG_PADDING) != 0) {
                next = TTY_DRAW_PAD;
            } else if (sessions_grid_cells_look_equal(&gcp, &last)) {
                next = gcp.data.size > TTY_DRAW_BUF_SIZE - run.bytes.len ? TTY_DRAW_FLUSH : TTY_DRAW_SAME;
            } else if (current == TTY_DRAW_NEW1) {
                next = TTY_DRAW_NEW2;
            } else {
                next = TTY_DRAW_NEW1;
            }
        }
        if (sessions_log_enabled()) {
            sessions_log_debug("tty_draw_line: cell %u empty %u, bg %d; state: current %s, next %s", px + i, empty,
                               gcp.bg, tty_draw_state_name(current), tty_draw_state_name(next));
        }

        // A change of state flushes what was collected.
        if (next != current) {
            if (current == TTY_DRAW_EMPTY) {
                sessions_ttyw_attributes(w, &last, defaults, palette, hl);
                tty_draw_line_clear(w, atx + last_i, aty, i - last_i, defaults, (uint32_t)last.bg, wrapped);
                wrapped = false;
            } else if (next != TTY_DRAW_SAME && run.bytes.len != 0) {
                sessions_ttyw_attributes(w, &last, defaults, palette, hl);
                if (atx + i - run.width != 0 || !wrapped) {
                    sessions_ttyw_cursor(w, atx + i - run.width, aty);
                }
                tty_draw_run_flush(w, &run, &last);
                wrapped = false;
            }
            last_i = i;
        }

        // The cell, if neither empty nor padding.
        if (next != TTY_DRAW_EMPTY && next != TTY_DRAW_PAD && next != TTY_DRAW_DONE) {
            tty_draw_run_push(&run, a, &gcp);
        }

        if (next == TTY_DRAW_DONE) {
            break;
        }
        current = next;
        last = gcp;
        i += empty != 0 ? empty : gcp.data.width;
    }
    buf_drop(&run.bytes);
    if (run.ends != nullptr) {
        ALLOC_DROP(a, run.ends, run.cap);
        ALLOC_DROP(a, run.widths, run.cap);
    }

    w->tty->flags = (w->tty->flags & ~SESSIONS_TTYF_NOCURSOR) | saved;
    sessions_ttyw_update_mode(w, w->tty->mode, &cursor);
}
