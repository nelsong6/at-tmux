// What screen-write asks of every client's terminal (tty.h; the Rust's tty/cmd.rs; tty.c's
// tty_write and tty_cmd_*): each change to a pane or overlay drawn on each client showing it, with
// the cheapest codes its terminal has, or by drawing the affected lines again where those can't be
// trusted (a pane narrower than the terminal, an overlay, double-size rows, hidden text, no BCE).
//
// Positions are unsigned and wrap as the C's did.
//
// From tmux's tty.c:
// Copyright (c) 2007 Nicholas Marriott <nicholas.marriott@gmail.com>
// ISC licence: see COPYING.
#include "sessions/tty.h"

#include "sessions/core.h"
#include "sessions/image.h"
#include "sessions/image_placeholder.h"
#include "sessions/image_sixel.h"
#include "sessions/pane.h"
#include "sessions/registry.h"
#include "sessions/screen.h"
#include "sessions/server.h"
#include "sessions/session.h"
#include "sessions/ui.h"

// The pieces of a command's context every handler reads, besides the context itself.
struct tty_cmd_env {
    struct sessions_tty_src src;
    const struct sessions_colour_palette *palette;
    const struct sessions_hyperlinks *hl;
};

static void tty_cmd_sixelimage(struct sessions_ttyw *w, const struct sessions_tty_ctx *ctx,
                               const struct tty_cmd_env *e);

static void tty_cmd_redraw(struct sessions_ttyw *w, const struct sessions_tty_ctx *ctx) {
    if (ctx->redraw != nullptr) {
        ctx->redraw(w->core, ctx);
    }
}

// The pane covers the terminal's width (tty_full_width).
static bool tty_cmd_full_width(const struct sessions_ttyw *w, const struct sessions_tty_ctx *ctx) {
    return ctx->xoff == 0 && ctx->sx >= w->tty->sx;
}

// A window shifts and scrolls inside a pane's columns (tty_cells_margin).
static bool tty_cmd_cells_margin(const struct sessions_ttyw *w) {
    return sessions_ttyw_cells(w) && sessions_tty_use_margin(w->tty);
}

// The region is more than half the pane: redraw once later (tty_large_region).
static bool tty_cmd_large_region(const struct sessions_tty_ctx *ctx) {
    return ctx->orlower - ctx->orupper >= ctx->sy / 2;
}

// Any row of the region not known to be normal size (tty_region_line_sizes).
static bool tty_cmd_region_line_sizes(const struct sessions_ttyw *w, const struct sessions_tty_ctx *ctx) {
    if (w->tty->line_sizes == nullptr) {
        return false;
    }
    for (uint32_t y = ctx->orupper; y <= ctx->orlower; y++) {
        if (sessions_tty_get_line_size(w->tty, ctx->yoff + y - ctx->woy) != 0) {
            return true;
        }
    }
    return false;
}

// The pane's line is drawn at another size than the row has (tty_line_size_differs).
static bool tty_cmd_line_size_differs(const struct sessions_ttyw *w, const struct sessions_tty_ctx *ctx,
                                      const struct tty_cmd_env *e, uint32_t py) {
    if (ctx->bigger || !tty_cmd_full_width(w, ctx) || sessions_ttyw_has_overlay_check(w)) {
        return false;
    }
    const struct sessions_screen *s = sessions_tty_src_get(w->core, e->src);
    if (s == nullptr) {
        return false;
    }
    int32_t size = sessions_tty_src_line_flags(s, py) & SESSIONS_GRID_LINE_SIZE;
    return sessions_tty_get_line_size(w->tty, ctx->yoff + py) != size;
}

// A change to a line with hidden text, or that had some, redraws the line (tty_hidden_text_line).
static bool tty_cmd_hidden_text_line(struct sessions_ttyw *w, const struct tty_cmd_env *e, uint32_t py) {
    const struct sessions_screen *s = sessions_tty_src_get(w->core, e->src);
    if (s == nullptr || !sessions_screen_hides_text(s)) {
        return false;
    }
    uint32_t start;
    uint32_t end;
    if (sessions_tty_src_hidden_text(w->core, e->src, py, &start, &end)) {
        return true;
    }
    s = sessions_tty_src_get(w->core, e->src);
    return s != nullptr && (sessions_tty_src_line_flags(s, py) & SESSIONS_GRID_LINE_HIDDEN_TEXT) != 0;
}

// Rows a pane clears go back to normal size (tty_clear_line_sizes).
static void tty_cmd_clear_line_sizes(struct sessions_ttyw *w, const struct sessions_tty_ctx *ctx, uint32_t py,
                                     uint32_t ny) {
    if (w->tty->line_sizes == nullptr || ctx->bigger || !tty_cmd_full_width(w, ctx)) {
        return;
    }
    for (uint32_t y = py; y < py + ny; y++) {
        sessions_ttyw_set_line_size(w, ctx->yoff + y, 0);
    }
}

// Whether part of the pane is visible (tty_is_visible).
static bool tty_cmd_is_visible(const struct sessions_tty_ctx *ctx, uint32_t px, uint32_t py, uint32_t nx,
                               uint32_t ny) {
    if (!ctx->bigger) {
        return true;
    }
    uint32_t xoff = ctx->rxoff + px;
    uint32_t yoff = ctx->ryoff + py;
    return !(xoff + nx <= ctx->wox || xoff >= ctx->wox + ctx->wsx || yoff + ny <= ctx->woy ||
             yoff >= ctx->woy + ctx->wsy);
}

// The visible columns of nx cells at px: the first cell's index (i), where it goes (x) and how many
// (rx).
static void tty_cmd_clamp_x(const struct sessions_tty_ctx *ctx, uint32_t px, uint32_t nx, uint32_t xoff, uint32_t *i,
                            uint32_t *x, uint32_t *rx) {
    if (xoff >= ctx->wox && xoff + nx <= ctx->wox + ctx->wsx) {
        // All visible.
        *i = 0;
        *x = ctx->xoff + px - ctx->wox;
        *rx = nx;
    } else if (xoff < ctx->wox && xoff + nx > ctx->wox + ctx->wsx) {
        // Neither end visible.
        *i = ctx->wox;
        *x = 0;
        *rx = ctx->wsx;
    } else if (xoff < ctx->wox) {
        // Left not visible.
        *i = ctx->wox - (ctx->xoff + px);
        *x = 0;
        *rx = nx - *i;
    } else {
        // Right not visible.
        *i = 0;
        *x = ctx->xoff + px - ctx->wox;
        *rx = ctx->wsx - *x;
    }
}

// The visible part of a pane line (tty_clamp_line); false for none.
static bool tty_cmd_clamp_line(const struct sessions_tty_ctx *ctx, uint32_t px, uint32_t py, uint32_t nx,
                               uint32_t *i, uint32_t *x, uint32_t *rx, uint32_t *ry) {
    if (!tty_cmd_is_visible(ctx, px, py, nx, 1)) {
        return false;
    }
    *ry = ctx->yoff + py - ctx->woy;
    tty_cmd_clamp_x(ctx, px, nx, ctx->rxoff + px, i, x, rx);
    // The C stopped the server here; a cut that can't happen is clamped instead.
    if (*rx > nx) {
        *rx = nx;
    }
    return true;
}

// The visible part of a pane area (tty_clamp_area); false for none.
struct tty_cmd_area {
    uint32_t i;
    uint32_t j;
    uint32_t x;
    uint32_t y;
    uint32_t rx;
    uint32_t ry;
};

static bool tty_cmd_clamp_area(const struct sessions_tty_ctx *ctx, uint32_t px, uint32_t py, uint32_t nx,
                               uint32_t ny, struct tty_cmd_area *out) {
    if (!tty_cmd_is_visible(ctx, px, py, nx, ny)) {
        return false;
    }
    uint32_t yoff = ctx->ryoff + py;
    tty_cmd_clamp_x(ctx, px, nx, ctx->rxoff + px, &out->i, &out->x, &out->rx);
    if (yoff >= ctx->woy && yoff + ny <= ctx->woy + ctx->wsy) {
        out->j = 0;
        out->y = ctx->yoff + py - ctx->woy;
        out->ry = ny;
    } else if (yoff < ctx->woy && yoff + ny > ctx->woy + ctx->wsy) {
        out->j = ctx->woy;
        out->y = 0;
        out->ry = ctx->wsy;
    } else if (yoff < ctx->woy) {
        out->j = ctx->woy - (ctx->yoff + py);
        out->y = 0;
        out->ry = ny - out->j;
    } else {
        out->j = 0;
        out->y = ctx->yoff + py - ctx->woy;
        out->ry = ctx->wsy - out->y;
    }
    if (out->rx > nx) {
        out->rx = nx;
    }
    if (out->ry > ny) {
        out->ry = ny;
    }
    return true;
}

// Clears part of a terminal row (tty_clear_line).
static void tty_cmd_clear_line(struct sessions_ttyw *w, const struct sessions_grid_cell *defaults, uint32_t py,
                               uint32_t px, uint32_t nx, uint32_t bg) {
    sessions_log_debug("tty_clear_line: %.*s, %u at %u,%u", (int)w->c->name.len, w->c->name.ptr, nx, px, py);

    uint32_t lsx = w->tty->sx;
    if (sessions_tty_get_line_size(w->tty, py) > 0) {
        lsx /= 2;
    }
    if (px >= lsx) {
        return;
    }
    if (nx > lsx - px) {
        nx = lsx - px;
    }
    if (nx == 0) {
        return;
    }

    if (!sessions_ttyw_has_overlay_check(w) && !sessions_ttyw_fake_bce(w, defaults, bg)) {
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

    // Spaces, only where an overlay leaves it visible.
    struct sessions_visible_ranges r;
    sessions_ttyw_check_overlay_range(w, px, py, nx, &r);
    for (size_t k = 0; k < r.count; k++) {
        if (r.ranges[k].nx != 0) {
            sessions_ttyw_cursor(w, r.ranges[k].px, py);
            sessions_ttyw_repeat_space(w, r.ranges[k].nx);
        }
    }
}

static void tty_cmd_clear_pane_line(struct sessions_ttyw *w, const struct sessions_tty_ctx *ctx, uint32_t py,
                                    uint32_t px, uint32_t nx, uint32_t bg) {
    sessions_log_debug("tty_clear_pane_line: %.*s, %u at %u,%u", (int)w->c->name.len, w->c->name.ptr, nx, px, py);
    uint32_t i;
    uint32_t x;
    uint32_t rx;
    uint32_t ry;
    if (tty_cmd_clamp_line(ctx, px, py, nx, &i, &x, &rx, &ry)) {
        tty_cmd_clear_line(w, &ctx->defaults, ry, x, rx, bg);
    }
}

// Clears an area (tty_clear_area): ED, DECFRA, scrolling it away, or line by line.
static void tty_cmd_clear_area(struct sessions_ttyw *w, const struct sessions_grid_cell *defaults, uint32_t py,
                               uint32_t ny, uint32_t px, uint32_t nx, uint32_t bg) {
    sessions_log_debug("tty_clear_area: %.*s, %u,%u at %u,%u", (int)w->c->name.len, w->c->name.ptr, nx, ny, px, py);
    if (nx == 0 || ny == 0) {
        return;
    }

    if (!sessions_ttyw_has_overlay_check(w) && !sessions_ttyw_fake_bce(w, defaults, bg)) {
        if (sessions_ttyw_cells(w)) {
            struct sessions_draw_terminal dt;
            if (sessions_ttyw_draw_begin(w, &dt)) {
                w->tty->backend.ops->clear(w->tty->backend.data, &dt, px, py, nx, ny);
                sessions_ttyw_draw_end(w, &dt);
            }
            return;
        }
        uint32_t sx = w->tty->sx;
        uint32_t sy = w->tty->sy;
        if (px == 0 && px + nx >= sx && py + ny >= sy && sessions_ttyw_has(w, SESSIONS_TTYC_ED)) {
            sessions_ttyw_cursor(w, 0, py);
            sessions_ttyw_putcode(w, SESSIONS_TTYC_ED);
            return;
        }
        // DECFRA on VT420s, if the background isn't default (it fails after SGR 0).
        if (w->tty->has_term && (w->tty->term.flags & SESSIONS_TERM_DECFRA) != 0 &&
            !SESSIONS_COLOUR_DEFAULT((int32_t)bg)) {
            struct buf s;
            buf_init(&s, w->tty->a);
            buf_format(&s, "\x1b[32;%u;%u;%u;%u$x", py + 1, px + 1, py + ny, px + nx);
            sessions_ttyw_puts(w, buf_str(&s));
            buf_drop(&s);
            return;
        }
        // Full lines scroll away.
        if (px == 0 && px + nx >= sx && ny > 2 && sessions_ttyw_has(w, SESSIONS_TTYC_CSR) &&
            sessions_ttyw_has(w, SESSIONS_TTYC_INDN)) {
            sessions_ttyw_region(w, py, py + ny - 1);
            sessions_ttyw_margin_off(w);
            sessions_ttyw_putcode_i(w, SESSIONS_TTYC_INDN, (int32_t)ny);
            return;
        }
        // With margins any area scrolls away.
        if (nx > 2 && ny > 2 && sessions_ttyw_has(w, SESSIONS_TTYC_CSR) && sessions_tty_use_margin(w->tty) &&
            sessions_ttyw_has(w, SESSIONS_TTYC_INDN)) {
            sessions_ttyw_region(w, py, py + ny - 1);
            sessions_ttyw_margin(w, px, px + nx - 1);
            sessions_ttyw_putcode_i(w, SESSIONS_TTYC_INDN, (int32_t)ny);
            return;
        }
    }

    for (uint32_t yy = py; yy < py + ny; yy++) {
        tty_cmd_clear_line(w, defaults, yy, px, nx, bg);
    }
}

static void tty_cmd_clear_pane_area(struct sessions_ttyw *w, const struct sessions_tty_ctx *ctx, uint32_t py,
                                    uint32_t ny, uint32_t px, uint32_t nx, uint32_t bg) {
    struct tty_cmd_area a;
    if (tty_cmd_clamp_area(ctx, px, py, nx, ny, &a)) {
        tty_cmd_clear_area(w, &ctx->defaults, a.y, a.ry, a.x, a.rx, bg);
    }
}

// A line drawn again took the terminal's copy of its placed images: draw them again
// (tty_draw_placed).
static void tty_cmd_draw_placed(struct sessions_ttyw *w, const struct sessions_tty_ctx *ctx,
                                const struct tty_cmd_env *e, uint32_t py) {
    const struct sessions_screen *s = sessions_tty_src_get(w->core, e->src);
    if (s == nullptr) {
        return;
    }
    size_t n = s->images.images.len;
    if (n == 0) {
        return;
    }
    // What to draw is taken first: drawing reads the screen again.
    struct allocator *a = w->tty->a;
    uint32_t *found = ALLOC(a, uint32_t, n * 3);
    size_t count = 0;
    for (size_t k = 0; k < n; k++) {
        const struct sessions_image *im = &s->images.images.items[k];
        if (im->placed && py >= im->py && py < im->py + im->sy) {
            found[count * 3] = im->px;
            found[(count * 3) + 1] = im->py;
            found[(count * 3) + 2] = im->serial;
            count++;
        }
    }
    for (size_t k = 0; k < count; k++) {
        struct sessions_tty_ctx ictx = *ctx;
        ictx.ocx = found[k * 3];
        ictx.ocy = found[(k * 3) + 1];
        ictx.data = (struct sessions_ctx_data){.kind = SESSIONS_CTX_DATA_IMAGE, .image = found[(k * 3) + 2]};
        tty_cmd_sixelimage(w, &ictx, e);
    }
    ALLOC_DROP(a, found, n * 3);
}

// Draws a pane line again from its screen (tty_draw_pane), and what images it has.
static void tty_cmd_draw_pane(struct sessions_ttyw *w, const struct sessions_tty_ctx *ctx,
                              const struct tty_cmd_env *e, uint32_t py) {
    sessions_log_debug("tty_draw_pane: %.*s %u %d", (int)w->c->name.len, w->c->name.ptr, py, ctx->bigger ? 1 : 0);
    uint32_t nx = ctx->sx;
    uint32_t i = 0;
    uint32_t x = ctx->xoff;
    uint32_t rx = nx;
    uint32_t ry = ctx->yoff + py;
    if (ctx->bigger && !tty_cmd_clamp_line(ctx, 0, py, nx, &i, &x, &rx, &ry)) {
        return;
    }
    struct sessions_visible_ranges r;
    sessions_ttyw_check_overlay_range(w, x, ry, rx, &r);
    for (size_t k = 0; k < r.count; k++) {
        uint32_t rpx = r.ranges[k].px;
        uint32_t rnx = r.ranges[k].nx;
        if (rnx != 0) {
            uint32_t from = i + rpx - x;
            sessions_ttyw_draw_line(w, e->src, from, py, rnx, rpx, ry, &ctx->defaults, e->palette);
            sessions_ttyw_draw_placeholders(w, e->src, from, py, rnx, rpx, ry);
        }
    }
    tty_cmd_draw_placed(w, ctx, e, py);
}

// Draws the region again from the screen, or later whole if it is large (tty_redraw_region).
static void tty_cmd_redraw_region(struct sessions_ttyw *w, const struct sessions_tty_ctx *ctx,
                                  const struct tty_cmd_env *e) {
    if (tty_cmd_large_region(ctx)) {
        sessions_log_debug("tty_redraw_region: %.*s large redraw", (int)w->c->name.len, w->c->name.ptr);
        tty_cmd_redraw(w, ctx);
        return;
    }
    for (uint32_t i = ctx->orupper; i <= ctx->orlower; i++) {
        tty_cmd_draw_pane(w, ctx, e, i);
    }
}

static void tty_cmd_region_pane(struct sessions_ttyw *w, const struct sessions_tty_ctx *ctx, uint32_t rupper,
                                uint32_t rlower) {
    sessions_ttyw_region(w, ctx->yoff + rupper - ctx->woy, ctx->yoff + rlower - ctx->woy);
}

static void tty_cmd_margin_pane(struct sessions_ttyw *w, const struct sessions_tty_ctx *ctx) {
    sessions_ttyw_margin(w, ctx->xoff - ctx->wox, ctx->xoff + ctx->sx - 1 - ctx->wox);
}

static void tty_cmd_cursor_pane(struct sessions_ttyw *w, const struct sessions_tty_ctx *ctx, uint32_t cx,
                                uint32_t cy) {
    sessions_ttyw_cursor(w, ctx->xoff + cx - ctx->wox, ctx->yoff + cy - ctx->woy);
}

// Whether the next character wraps the cursor to cx,cy itself.
static bool tty_cmd_will_wrap(const struct sessions_ttyw *w, const struct sessions_tty_ctx *ctx, uint32_t cx,
                              uint32_t cy) {
    const struct sessions_tty *t = w->tty;
    bool noam = t->has_term && (t->term.flags & SESSIONS_TERM_NOAM) != 0;
    return ctx->wrapped && tty_cmd_full_width(w, ctx) && !noam && ctx->xoff + cx == 0 && ctx->yoff + cy == t->cy + 1 &&
           t->cx >= t->sx && t->cy != t->rlower;
}

// Moves the cursor unless the next character wraps it there itself (tty_cursor_pane_unless_wrap).
static void tty_cmd_cursor_pane_unless_wrap(struct sessions_ttyw *w, const struct sessions_tty_ctx *ctx,
                                            uint32_t cx, uint32_t cy) {
    if (!tty_cmd_will_wrap(w, ctx, cx, cy)) {
        tty_cmd_cursor_pane(w, ctx, cx, cy);
    } else {
        sessions_log_debug("tty_cursor_pane_unless_wrap: will wrap at %u,%u", w->tty->cx, w->tty->cy);
    }
}

static void tty_cmd_default_attrs(struct sessions_ttyw *w, const struct sessions_tty_ctx *ctx,
                                  const struct tty_cmd_env *e) {
    sessions_ttyw_default_attributes(w, &ctx->defaults, e->palette, ctx->bg, e->hl);
}

// --- The commands --------------------------------------------------------------------------------

// Insert or delete characters (tty_cmd_insertcharacter, tty_cmd_deletecharacter).
static void tty_cmd_character(struct sessions_ttyw *w, const struct sessions_tty_ctx *ctx,
                              const struct tty_cmd_env *e, bool insert) {
    enum sessions_term_code code = insert ? SESSIONS_TTYC_ICH : SESSIONS_TTYC_DCH;
    enum sessions_term_code code1 = insert ? SESSIONS_TTYC_ICH1 : SESSIONS_TTYC_DCH1;
    if (ctx->bigger || (!tty_cmd_full_width(w, ctx) && !tty_cmd_cells_margin(w)) ||
        sessions_ttyw_fake_bce(w, &ctx->defaults, ctx->bg) ||
        (!sessions_ttyw_has(w, code) && !sessions_ttyw_has(w, code1)) || sessions_ttyw_has_overlay_check(w) ||
        tty_cmd_hidden_text_line(w, e, ctx->ocy)) {
        tty_cmd_draw_pane(w, ctx, e, ctx->ocy);
        return;
    }
    tty_cmd_default_attrs(w, ctx, e);
    if (tty_cmd_cells_margin(w)) {
        tty_cmd_margin_pane(w, ctx);
    }
    tty_cmd_cursor_pane(w, ctx, ctx->ocx, ctx->ocy);
    sessions_ttyw_emulate_repeat(w, code, code1, ctx->num);
}

static void tty_cmd_clearcharacter(struct sessions_ttyw *w, const struct sessions_tty_ctx *ctx,
                                   const struct tty_cmd_env *e) {
    if (tty_cmd_hidden_text_line(w, e, ctx->ocy)) {
        tty_cmd_draw_pane(w, ctx, e, ctx->ocy);
        return;
    }
    tty_cmd_default_attrs(w, ctx, e);
    tty_cmd_clear_pane_line(w, ctx, ctx->ocy, ctx->ocx, ctx->num, ctx->bg);
}

// Insert or delete lines (tty_cmd_insertline, tty_cmd_deleteline).
static void tty_cmd_line(struct sessions_ttyw *w, const struct sessions_tty_ctx *ctx, const struct tty_cmd_env *e,
                         bool insert) {
    enum sessions_term_code code = insert ? SESSIONS_TTYC_IL : SESSIONS_TTYC_DL;
    enum sessions_term_code code1 = insert ? SESSIONS_TTYC_IL1 : SESSIONS_TTYC_DL1;
    if (ctx->bigger || (!tty_cmd_full_width(w, ctx) && !tty_cmd_cells_margin(w)) ||
        sessions_ttyw_fake_bce(w, &ctx->defaults, ctx->bg) || !sessions_ttyw_has(w, SESSIONS_TTYC_CSR) ||
        !sessions_ttyw_has(w, code1) || ctx->sx == 1 || ctx->sy == 1 || sessions_ttyw_has_overlay_check(w) ||
        tty_cmd_region_line_sizes(w, ctx)) {
        tty_cmd_redraw_region(w, ctx, e);
        return;
    }
    tty_cmd_default_attrs(w, ctx, e);
    tty_cmd_region_pane(w, ctx, ctx->orupper, ctx->orlower);
    if (tty_cmd_cells_margin(w)) {
        tty_cmd_margin_pane(w, ctx);
    } else {
        sessions_ttyw_margin_off(w);
    }
    tty_cmd_cursor_pane(w, ctx, ctx->ocx, ctx->ocy);
    sessions_ttyw_emulate_repeat(w, code, code1, ctx->num);
    w->tty->cx = SESSIONS_TTY_UNKNOWN;
    w->tty->cy = SESSIONS_TTY_UNKNOWN;
}

// Clears part of the cursor's line: px for nx cells (clearline, clearendofline, clearstartofline).
static void tty_cmd_clear_part(struct sessions_ttyw *w, const struct sessions_tty_ctx *ctx,
                               const struct tty_cmd_env *e, uint32_t px, uint32_t nx) {
    if (tty_cmd_hidden_text_line(w, e, ctx->ocy)) {
        tty_cmd_draw_pane(w, ctx, e, ctx->ocy);
        return;
    }
    tty_cmd_default_attrs(w, ctx, e);
    tty_cmd_clear_pane_line(w, ctx, ctx->ocy, px, nx, ctx->bg);
}

// Whether a scroll must be drawn as lines instead (the shared test of linefeed, scrollup,
// scrolldown and reverseindex).
static bool tty_cmd_scroll_by_redraw(const struct sessions_ttyw *w, const struct sessions_tty_ctx *ctx,
                                     bool needs_ri) {
    return ctx->bigger || (!tty_cmd_full_width(w, ctx) && !sessions_tty_use_margin(w->tty)) ||
           sessions_ttyw_fake_bce(w, &ctx->defaults, 8) || !sessions_ttyw_has(w, SESSIONS_TTYC_CSR) ||
           (needs_ri && !sessions_ttyw_has(w, SESSIONS_TTYC_RI) && !sessions_ttyw_has(w, SESSIONS_TTYC_RIN)) ||
           ctx->sx == 1 || ctx->sy == 1 || sessions_ttyw_has_overlay_check(w) || tty_cmd_region_line_sizes(w, ctx);
}

static void tty_cmd_reverseindex(struct sessions_ttyw *w, const struct sessions_tty_ctx *ctx,
                                 const struct tty_cmd_env *e) {
    if (ctx->ocy != ctx->orupper) {
        return;
    }
    if (tty_cmd_scroll_by_redraw(w, ctx, true)) {
        tty_cmd_redraw_region(w, ctx, e);
        return;
    }
    tty_cmd_default_attrs(w, ctx, e);
    tty_cmd_region_pane(w, ctx, ctx->orupper, ctx->orlower);
    tty_cmd_margin_pane(w, ctx);
    tty_cmd_cursor_pane(w, ctx, ctx->ocx, ctx->orupper);
    if (sessions_ttyw_has(w, SESSIONS_TTYC_RI)) {
        sessions_ttyw_putcode(w, SESSIONS_TTYC_RI);
    } else {
        sessions_ttyw_putcode_i(w, SESSIONS_TTYC_RIN, 1);
    }
}

static void tty_cmd_linefeed(struct sessions_ttyw *w, const struct sessions_tty_ctx *ctx,
                             const struct tty_cmd_env *e) {
    if (ctx->ocy != ctx->orlower) {
        return;
    }
    if (tty_cmd_scroll_by_redraw(w, ctx, false)) {
        tty_cmd_redraw_region(w, ctx, e);
        return;
    }
    tty_cmd_default_attrs(w, ctx, e);
    tty_cmd_region_pane(w, ctx, ctx->orupper, ctx->orlower);
    tty_cmd_margin_pane(w, ctx);

    // Wrapping a pane with margins needs the cursor just right of the region; one off the edge
    // goes back to it (only with margins: some terminals add spaces).
    uint32_t rright = w->tty->rright;
    if (ctx->xoff + ctx->ocx > rright) {
        if (!sessions_tty_use_margin(w->tty)) {
            sessions_ttyw_cursor(w, 0, ctx->yoff + ctx->ocy);
        } else {
            sessions_ttyw_cursor(w, rright, ctx->yoff + ctx->ocy);
        }
    } else {
        tty_cmd_cursor_pane(w, ctx, ctx->ocx, ctx->ocy);
    }
    sessions_ttyw_putc(w, '\n');
}

static void tty_cmd_scrollup(struct sessions_ttyw *w, const struct sessions_tty_ctx *ctx,
                             const struct tty_cmd_env *e) {
    if (tty_cmd_scroll_by_redraw(w, ctx, false)) {
        tty_cmd_redraw_region(w, ctx, e);
        return;
    }
    tty_cmd_default_attrs(w, ctx, e);
    tty_cmd_region_pane(w, ctx, ctx->orupper, ctx->orlower);
    tty_cmd_margin_pane(w, ctx);

    if (ctx->num == 1 || !sessions_ttyw_has(w, SESSIONS_TTYC_INDN)) {
        uint32_t rright = w->tty->rright;
        uint32_t rlower = w->tty->rlower;
        sessions_ttyw_cursor(w, sessions_tty_use_margin(w->tty) ? rright : 0, rlower);
        for (uint32_t k = 0; k < ctx->num; k++) {
            sessions_ttyw_putc(w, '\n');
        }
    } else {
        uint32_t cy = w->tty->cy;
        sessions_ttyw_cursor(w, 0, cy == SESSIONS_TTY_UNKNOWN ? 0 : cy);
        sessions_ttyw_putcode_i(w, SESSIONS_TTYC_INDN, (int32_t)ctx->num);
    }
}

static void tty_cmd_scrolldown(struct sessions_ttyw *w, const struct sessions_tty_ctx *ctx,
                               const struct tty_cmd_env *e) {
    if (tty_cmd_scroll_by_redraw(w, ctx, true)) {
        tty_cmd_redraw_region(w, ctx, e);
        return;
    }
    tty_cmd_default_attrs(w, ctx, e);
    tty_cmd_region_pane(w, ctx, ctx->orupper, ctx->orlower);
    tty_cmd_margin_pane(w, ctx);
    tty_cmd_cursor_pane(w, ctx, ctx->ocx, ctx->orupper);
    if (sessions_ttyw_has(w, SESSIONS_TTYC_RIN)) {
        sessions_ttyw_putcode_i(w, SESSIONS_TTYC_RIN, (int32_t)ctx->num);
    } else {
        for (uint32_t k = 0; k < ctx->num; k++) {
            sessions_ttyw_putcode(w, SESSIONS_TTYC_RI);
        }
    }
}

static void tty_cmd_clearendofscreen(struct sessions_ttyw *w, const struct sessions_tty_ctx *ctx,
                                     const struct tty_cmd_env *e) {
    tty_cmd_default_attrs(w, ctx, e);
    tty_cmd_region_pane(w, ctx, 0, ctx->sy - 1);
    sessions_ttyw_margin_off(w);

    uint32_t py = ctx->ocy + 1;
    uint32_t ny = ctx->sy - ctx->ocy - 1;
    tty_cmd_clear_line_sizes(w, ctx, py, ny);
    tty_cmd_clear_pane_area(w, ctx, py, ny, 0, ctx->sx, ctx->bg);

    tty_cmd_clear_pane_line(w, ctx, ctx->ocy, ctx->ocx, ctx->sx - ctx->ocx, ctx->bg);
}

static void tty_cmd_clearstartofscreen(struct sessions_ttyw *w, const struct sessions_tty_ctx *ctx,
                                       const struct tty_cmd_env *e) {
    tty_cmd_default_attrs(w, ctx, e);
    tty_cmd_region_pane(w, ctx, 0, ctx->sy - 1);
    sessions_ttyw_margin_off(w);

    tty_cmd_clear_line_sizes(w, ctx, 0, ctx->ocy);
    tty_cmd_clear_pane_area(w, ctx, 0, ctx->ocy, 0, ctx->sx, ctx->bg);

    tty_cmd_clear_pane_line(w, ctx, ctx->ocy, 0, ctx->ocx + 1, ctx->bg);
}

static void tty_cmd_clearscreen(struct sessions_ttyw *w, const struct sessions_tty_ctx *ctx,
                                const struct tty_cmd_env *e) {
    tty_cmd_default_attrs(w, ctx, e);
    tty_cmd_region_pane(w, ctx, 0, ctx->sy - 1);
    sessions_ttyw_margin_off(w);
    tty_cmd_clear_line_sizes(w, ctx, 0, ctx->sy);
    tty_cmd_clear_pane_area(w, ctx, 0, ctx->sy, 0, ctx->sx, ctx->bg);
}

static void tty_cmd_alignmenttest(struct sessions_ttyw *w, const struct sessions_tty_ctx *ctx,
                                  const struct tty_cmd_env *e) {
    if (ctx->bigger) {
        tty_cmd_redraw(w, ctx);
        return;
    }
    sessions_ttyw_attributes(w, &sessions_grid_default_cell, &ctx->defaults, e->palette, e->hl);
    tty_cmd_region_pane(w, ctx, 0, ctx->sy - 1);
    sessions_ttyw_margin_off(w);
    tty_cmd_clear_line_sizes(w, ctx, 0, ctx->sy);
    for (uint32_t j = 0; j < ctx->sy; j++) {
        tty_cmd_cursor_pane(w, ctx, 0, j);
        for (uint32_t k = 0; k < ctx->sx; k++) {
            sessions_ttyw_putc(w, 'E');
        }
    }
}

static void tty_cmd_cell(struct sessions_ttyw *w, const struct sessions_tty_ctx *ctx, const struct tty_cmd_env *e) {
    const struct sessions_grid_cell *gcp = &ctx->cell;
    uint32_t px = ctx->xoff + ctx->ocx - ctx->wox;
    uint32_t py = ctx->yoff + ctx->ocy - ctx->woy;
    if (!tty_cmd_is_visible(ctx, ctx->ocx, ctx->ocy, 1, 1) ||
        (gcp->data.width == 1 && !sessions_ttyw_check_overlay(w, px, py))) {
        return;
    }
    if (tty_cmd_hidden_text_line(w, e, ctx->ocy) || tty_cmd_line_size_differs(w, ctx, e, ctx->ocy) || ctx->num == 2) {
        tty_cmd_draw_pane(w, ctx, e, ctx->ocy);
        return;
    }

    // A wide character an overlay partly covers.
    if (gcp->data.width > 1) {
        struct sessions_visible_ranges r;
        sessions_ttyw_check_overlay_range(w, px, py, gcp->data.width, &r);
        uint32_t vis = 0;
        for (size_t k = 0; k < r.count; k++) {
            vis += r.ranges[k].nx;
        }
        if (vis < gcp->data.width) {
            for (size_t k = 0; k < r.count; k++) {
                if (r.ranges[k].nx == 0) {
                    continue;
                }
                uint32_t from = ctx->ocx + r.ranges[k].px - px;
                sessions_ttyw_draw_line(w, e->src, from, ctx->ocy, r.ranges[k].nx, r.ranges[k].px, py, &ctx->defaults,
                                        e->palette);
            }
            return;
        }
    }

    if (ctx->xoff + ctx->ocx - ctx->wox > w->tty->sx - 1 && ctx->ocy == ctx->orlower && tty_cmd_full_width(w, ctx)) {
        tty_cmd_region_pane(w, ctx, ctx->orupper, ctx->orlower);
    }

    sessions_ttyw_margin_off(w);
    tty_cmd_cursor_pane_unless_wrap(w, ctx, ctx->ocx, ctx->ocy);
    sessions_ttyw_cell(w, &ctx->cell, &ctx->defaults, e->palette, e->hl);

    // A placeholder written is its image cell, drawn over the blank.
    struct sessions_image_placeholder ph;
    if (sessions_image_placeholder_cell(gcp, &ph) && ph.complete) {
        sessions_ttyw_draw_placeholders(w, e->src, ctx->ocx, ctx->ocy, 1, px, py);
    }

    if (ctx->num == 1) {
        sessions_ttyw_invalidate(w);
    }
}

static void tty_cmd_cells(struct sessions_ttyw *w, const struct sessions_tty_ctx *ctx, const struct tty_cmd_env *e) {
    if (ctx->data.kind != SESSIONS_CTX_DATA_BYTES) {
        return;
    }
    str cp = ctx->data.bytes;
    if (!tty_cmd_is_visible(ctx, ctx->ocx, ctx->ocy, ctx->num, 1)) {
        return;
    }
    if (tty_cmd_hidden_text_line(w, e, ctx->ocy) || tty_cmd_line_size_differs(w, ctx, e, ctx->ocy)) {
        tty_cmd_draw_pane(w, ctx, e, ctx->ocy);
        return;
    }

    if (ctx->bigger &&
        (ctx->xoff + ctx->ocx < ctx->wox || ctx->xoff + ctx->ocx + ctx->num > ctx->wox + ctx->wsx)) {
        if (!tty_cmd_will_wrap(w, ctx, ctx->ocx, ctx->ocy)) {
            tty_cmd_draw_pane(w, ctx, e, ctx->ocy);
        } else {
            tty_cmd_redraw(w, ctx);
        }
        return;
    }

    sessions_ttyw_margin_off(w);
    tty_cmd_cursor_pane_unless_wrap(w, ctx, ctx->ocx, ctx->ocy);
    sessions_ttyw_attributes(w, &ctx->cell, &ctx->defaults, e->palette, e->hl);

    // The terminal position, for the overlay check.
    uint32_t px = ctx->xoff + ctx->ocx - ctx->wox;
    uint32_t py = ctx->yoff + ctx->ocy - ctx->woy;
    struct sessions_visible_ranges r;
    sessions_ttyw_check_overlay_range(w, px, py, ctx->num, &r);
    for (size_t k = 0; k < r.count; k++) {
        uint32_t rpx = r.ranges[k].px;
        uint32_t rnx = r.ranges[k].nx;
        if (rnx == 0) {
            continue;
        }
        uint32_t cx = rpx - ctx->xoff + ctx->wox;
        tty_cmd_cursor_pane_unless_wrap(w, ctx, cx, ctx->ocy);
        size_t from = rpx - px;
        size_t to = from + rnx < cp.len ? from + rnx : cp.len;
        if (from < to) {
            sessions_ttyw_putn(w, str_slice(cp, from, to - from), rnx);
        }
    }
}

static void tty_cmd_rawstring(struct sessions_ttyw *w, const struct sessions_tty_ctx *ctx) {
    // Passthrough is bytes for a parser; a window has none.
    if (sessions_ttyw_cells(w) || ctx->data.kind != SESSIONS_CTX_DATA_BYTES) {
        return;
    }
    str b = ctx->data.bytes;
    w->tty->flags |= SESSIONS_TTYF_NOBLOCK;
    sessions_ttyw_add(w, str_slice(b, 0, ctx->num < b.len ? ctx->num : b.len));
    sessions_ttyw_invalidate(w);
}

static void tty_cmd_syncstart(struct sessions_ttyw *w, const struct sessions_tty_ctx *ctx) {
    if (ctx->num == 0x11) {
        // An overlay, and a command that moves the cursor.
        sessions_ttyw_sync_start(w);
    } else if ((ctx->num & 0x10) == 0) {
        // A pane: always with an overlay, else only if asked.
        if (ctx->num != 0 || w->c->overlay != nullptr) {
            sessions_ttyw_sync_start(w);
        }
    }
}

// --- Images --------------------------------------------------------------------------------------

// The image a command names, from its screen (ctx->ptr).
static const struct sessions_image *tty_cmd_image_of(const struct sessions_ttyw *w, const struct tty_cmd_env *e,
                                                     uint32_t serial) {
    const struct sessions_screen *s = sessions_tty_src_get(w->core, e->src);
    if (s == nullptr) {
        return nullptr;
    }
    for (size_t k = 0; k < s->images.images.len; k++) {
        if (s->images.images.items[k].serial == serial) {
            return &s->images.images.items[k];
        }
    }
    for (size_t k = 0; k < s->images.virtual_images.len; k++) {
        if (s->images.virtual_images.items[k].serial == serial) {
            return &s->images.virtual_images.items[k];
        }
    }
    return nullptr;
}

static bool tty_cmd_dialect_speaks(const struct sessions_ttyw *w) {
    const struct sessions_terminal_dialect *d = w->core->registry->dialect;
    return d != nullptr && d->speaks(w->core, w->id);
}

// Places cells of a picture through the dialect (draw_dialect_place).
static void tty_cmd_dialect_place(struct sessions_ttyw *w, const struct sessions_image *im, uint32_t x, uint32_t y,
                                  uint32_t sc, uint32_t sr, uint32_t nx, uint32_t ny) {
    const struct sessions_terminal_dialect *d = w->core->registry->dialect;
    if (d == nullptr) {
        return;
    }
    struct sessions_draw_picture pic = {
        .id = im->id,
        .at_id = im->at_id,
        .width = im->pwidth,
        .height = im->pheight,
        .cols = im->pcols,
        .rows = im->prows,
        .bpp = im->pbpp,
        .pixels = im->has_pixels ? (str){(const char *)im->pixels, im->npixels} : STR(""),
    };
    d->place(w->core, w->id, &pic, x, y, sc, sr, nx, ny);
}

// An image's bytes at x,y (tty_put_image).
static void tty_cmd_put_image(struct sessions_ttyw *w, str data, uint32_t x, uint32_t y) {
    sessions_log_debug("tty_put_image: %zu bytes: %.*s", data.len, (int)data.len, data.ptr);
    sessions_ttyw_region_off(w);
    sessions_ttyw_margin_off(w);
    sessions_ttyw_cursor(w, x, y);
    w->tty->flags |= SESSIONS_TTYF_NOBLOCK;
    sessions_ttyw_add(w, data);
    sessions_ttyw_invalidate(w);
}

// Cells ox,oy of sx by sy of an image as sixel at x,y (tty_draw_sixel_part).
static void tty_cmd_draw_sixel_part(struct sessions_ttyw *w, const struct sessions_sixel_image *si, uint32_t ox,
                                    uint32_t oy, uint32_t sx, uint32_t sy, uint32_t x, uint32_t y) {
    struct sessions_sixel_image scaled;
    if (!sessions_sixel_scale(si, w->tty->xpixel, w->tty->ypixel, ox, oy, sx, sy, false, &scaled)) {
        return;
    }
    struct buf data;
    buf_init(&data, w->tty->a);
    if (sessions_sixel_print(&scaled, si, &data)) {
        tty_cmd_put_image(w, buf_str(&data), x, y);
    }
    buf_drop(&data);
    sessions_sixel_drop(&scaled);
}

// An image (tty_cmd_sixelimage): to a window as a picture by ID, once; to a terminal as sixel, or
// its text stand-in where it takes none or its cell size isn't known.
static void tty_cmd_sixelimage(struct sessions_ttyw *w, const struct sessions_tty_ctx *ctx,
                               const struct tty_cmd_env *e) {
    if (ctx->data.kind != SESSIONS_CTX_DATA_IMAGE) {
        return;
    }
    const struct sessions_image *im = tty_cmd_image_of(w, e, ctx->data.image);
    if (im == nullptr) {
        return;
    }
    uint32_t cx = ctx->ocx;
    uint32_t cy = ctx->ocy;
    struct tty_cmd_area a;

    if (sessions_ttyw_cells(w)) {
        if (im->has_pixels && tty_cmd_clamp_area(ctx, cx, cy, im->pcols, im->prows, &a)) {
            tty_cmd_dialect_place(w, im, a.x, a.y, a.i, a.j, a.rx, a.ry);
        }
        return;
    }

    bool fallback = (w->tty->has_term ? (w->tty->term.flags & SESSIONS_TERM_SIXEL) == 0 : true) &&
                    !sessions_ttyw_has(w, SESSIONS_TTYC_SXL);
    if (w->tty->xpixel == 0 || w->tty->ypixel == 0) {
        fallback = true;
    }

    uint32_t sx;
    uint32_t sy;
    sessions_sixel_size_in_cells(&im->data, &sx, &sy);
    sessions_log_debug("tty_cmd_sixelimage: image is %ux%u", sx, sy);
    if (!tty_cmd_clamp_area(ctx, cx, cy, sx, sy, &a)) {
        return;
    }
    sessions_log_debug("tty_cmd_sixelimage: clamping to %u,%u-%u,%u", a.i, a.j, a.rx, a.ry);

    if (fallback) {
        tty_cmd_put_image(w, im->has_fallback ? buf_str(&im->fallback) : STR(""), a.x, a.y);
        return;
    }
    tty_cmd_draw_sixel_part(w, &im->data, a.i, a.j, a.rx, a.ry, a.x, a.y);
}

// The placeholders on part of a line, each run as its image's cells (tty_draw_placeholders).
void sessions_ttyw_draw_placeholders(struct sessions_ttyw *w, struct sessions_tty_src src, uint32_t px, uint32_t py,
                                     uint32_t nx, uint32_t atx, uint32_t aty) {
    const struct sessions_screen *s = sessions_tty_src_get(w->core, src);
    if (s == nullptr || s->images.virtual_images.len == 0) {
        return;
    }
    if (w->tty->xpixel == 0 || w->tty->ypixel == 0) {
        return;
    }
    bool speaks = tty_cmd_dialect_speaks(w);
    bool sixel = (w->tty->has_term && (w->tty->term.flags & SESSIONS_TERM_SIXEL) != 0) ||
                 sessions_ttyw_has(w, SESSIONS_TTYC_SXL);
    if (!speaks && !sixel) {
        return;
    }
    struct allocator *a = w->tty->a;
    struct sessions_placeholder_run *runs = nullptr;
    size_t n = sessions_placeholder_runs(a, s, px, py, nx, &runs);
    for (size_t k = 0; k < n; k++) {
        const struct sessions_placeholder_run *r = &runs[k];
        s = sessions_tty_src_get(w->core, src);
        const struct sessions_image *im = s == nullptr ? nullptr : sessions_images_virtual_find(&s->images, r->id);
        if (im == nullptr) {
            continue;
        }
        sessions_log_debug("tty_draw_placeholders: id=%u row=%u cols %u-%u at %u,%u", r->id, r->row, r->col,
                           r->col + r->len, atx + r->start, aty);
        if (speaks && im->has_pixels) {
            tty_cmd_dialect_place(w, im, atx + r->start, aty, r->col, r->row, r->len, 1);
            continue;
        }
        if (!sixel) {
            continue;
        }
        tty_cmd_draw_sixel_part(w, &im->data, r->col, r->row, r->len, 1, atx + r->start, aty);
    }
    if (runs != nullptr) {
        ALLOC_DROP(a, runs, n);
    }
}

// --- Running a command -----------------------------------------------------------------------------

// One command for this client (the cmdfn tty_write calls).
static void tty_cmd_run(struct sessions_ttyw *w, enum sessions_tty_cmd cmd, const struct sessions_tty_ctx *ctx,
                        struct sessions_tty_src src, const struct sessions_colour_palette *palette) {
    const struct sessions_screen *s = sessions_tty_src_get(w->core, src);
    struct tty_cmd_env e = {.src = src, .palette = palette, .hl = s == nullptr ? nullptr : s->hyperlinks};
    switch (cmd) {
    case SESSIONS_TTY_ALIGNMENT_TEST:
        tty_cmd_alignmenttest(w, ctx, &e);
        break;
    case SESSIONS_TTY_CELL:
        tty_cmd_cell(w, ctx, &e);
        break;
    case SESSIONS_TTY_CELLS:
        tty_cmd_cells(w, ctx, &e);
        break;
    case SESSIONS_TTY_CLEAR_END_OF_LINE:
        tty_cmd_clear_part(w, ctx, &e, ctx->ocx, ctx->sx - ctx->ocx);
        break;
    case SESSIONS_TTY_CLEAR_END_OF_SCREEN:
        tty_cmd_clearendofscreen(w, ctx, &e);
        break;
    case SESSIONS_TTY_CLEAR_LINE:
        tty_cmd_clear_part(w, ctx, &e, 0, ctx->sx);
        break;
    case SESSIONS_TTY_CLEAR_SCREEN:
        tty_cmd_clearscreen(w, ctx, &e);
        break;
    case SESSIONS_TTY_CLEAR_START_OF_LINE:
        tty_cmd_clear_part(w, ctx, &e, 0, ctx->ocx + 1);
        break;
    case SESSIONS_TTY_CLEAR_START_OF_SCREEN:
        tty_cmd_clearstartofscreen(w, ctx, &e);
        break;
    case SESSIONS_TTY_DELETE_CHARACTER:
        tty_cmd_character(w, ctx, &e, false);
        break;
    case SESSIONS_TTY_CLEAR_CHARACTER:
        tty_cmd_clearcharacter(w, ctx, &e);
        break;
    case SESSIONS_TTY_DELETE_LINE:
        tty_cmd_line(w, ctx, &e, false);
        break;
    case SESSIONS_TTY_INSERT_CHARACTER:
        tty_cmd_character(w, ctx, &e, true);
        break;
    case SESSIONS_TTY_INSERT_LINE:
        tty_cmd_line(w, ctx, &e, true);
        break;
    case SESSIONS_TTY_LINEFEED:
        tty_cmd_linefeed(w, ctx, &e);
        break;
    case SESSIONS_TTY_SCROLL_UP:
        tty_cmd_scrollup(w, ctx, &e);
        break;
    case SESSIONS_TTY_SCROLL_DOWN:
        tty_cmd_scrolldown(w, ctx, &e);
        break;
    case SESSIONS_TTY_REVERSE_INDEX:
        tty_cmd_reverseindex(w, ctx, &e);
        break;
    case SESSIONS_TTY_SET_SELECTION:
        if (ctx->data.kind == SESSIONS_CTX_DATA_SELECTION) {
            str data = ctx->data.data;
            sessions_ttyw_set_selection(w, ctx->data.flags, str_slice(data, 0, ctx->num < data.len ? ctx->num : data.len));
        }
        break;
    case SESSIONS_TTY_RAW_STRING:
        tty_cmd_rawstring(w, ctx);
        break;
    case SESSIONS_TTY_SIXEL_IMAGE:
        tty_cmd_sixelimage(w, ctx, &e);
        break;
    case SESSIONS_TTY_SYNC_START:
        tty_cmd_syncstart(w, ctx);
        break;
    }
}

// Whether a client can be drawn on now (tty_client_ready).
static bool tty_cmd_client_ready(const struct sessions_client *c, const struct sessions_tty_ctx *ctx) {
    if (!c->has_session || c->tty == nullptr || !c->tty->has_term) {
        return false;
    }
    if ((c->flags & SESSIONS_CLIENT_SUSPENDED) != 0) {
        return false;
    }
    // A passthrough to invisible panes doesn't care about redraws or freezes.
    if (ctx->allow_invisible_panes) {
        return true;
    }
    if ((c->flags & SESSIONS_CLIENT_REDRAWWINDOW) != 0) {
        return false;
    }
    return (c->tty->flags & SESSIONS_TTYF_FREEZE) == 0;
}

static void tty_cmd_write_with(struct sessions_core *core, enum sessions_tty_cmd cmd, struct sessions_tty_ctx *ctx,
                               struct sessions_tty_src src, const struct sessions_colour_palette *palette) {
    if (ctx->set_client == nullptr) {
        return;
    }
    // The clients as they are now: a callback may change the map.
    size_t n = core->clients.len;
    if (n == 0) {
        return;
    }
    uint32_t *ids = ALLOC(core->a, uint32_t, n);
    for (size_t k = 0; k < n; k++) {
        ids[k] = ((const struct sessions_core_client_entry *)sessions_map_at(&core->clients, k))->id;
    }
    for (size_t k = 0; k < n; k++) {
        const struct sessions_client *c = sessions_core_client(core, ids[k]);
        if (c == nullptr || !tty_cmd_client_ready(c, ctx)) {
            continue;
        }
        int r = ctx->set_client(core, ctx, ids[k]);
        if (r == -1) {
            break;
        }
        if (r == 0) {
            continue;
        }
        struct sessions_ttyw w;
        if (sessions_ttyw_get(core, ids[k], &w)) {
            tty_cmd_run(&w, cmd, ctx, src, palette);
        }
    }
    ALLOC_DROP(core->a, ids, n);
}

// Runs a command on every client its context draws for (tty_write); the screen is the target
// pane's.
void sessions_tty_write(struct sessions_core *core, enum sessions_tty_cmd cmd, struct sessions_tty_ctx *ctx) {
    if (ctx->target.kind != SESSIONS_CTX_TARGET_PANE) {
        sessions_log_debug("tty_write: an overlay's command needs its screen (write_screen)");
        return;
    }
    struct sessions_pane *p = sessions_core_pane(core, ctx->target.id);
    tty_cmd_write_with(core, cmd, ctx, (struct sessions_tty_src){.pane = ctx->target.id},
                       p == nullptr ? nullptr : &p->palette);
}

void sessions_tty_write_screen(struct sessions_core *core, enum sessions_tty_cmd cmd, struct sessions_tty_ctx *ctx,
                               struct sessions_screen *s, const struct sessions_colour_palette *palette) {
    tty_cmd_write_with(core, cmd, ctx, (struct sessions_tty_src){.given = s}, palette);
}

// tty_set_client_cb: the pane in the client's current tab, its offsets for that client.
static int tty_cmd_images_set_client(struct sessions_core *core, struct sessions_tty_ctx *ctx, uint32_t client) {
    if (ctx->target.kind != SESSIONS_CTX_TARGET_PANE) {
        return 0;
    }
    const struct sessions_pane *p = sessions_core_pane(core, ctx->target.id);
    const struct sessions_client *c = sessions_core_client(core, client);
    if (p == nullptr || c == nullptr || !c->has_session || c->tty == nullptr) {
        return 0;
    }
    const struct sessions_session *s = sessions_core_session(core, c->session);
    uint32_t tab;
    if (s == nullptr || !sessions_session_current_tab(s, &tab) || tab != p->tab || p->layout_cell == SESSIONS_NO_CELL) {
        return 0;
    }
    ctx->bigger = c->tty->oflag;
    ctx->wox = c->tty->oox;
    ctx->woy = c->tty->ooy;
    ctx->wsx = c->tty->osx;
    ctx->wsy = c->tty->osy;
    ctx->yoff = p->yoff;
    ctx->ryoff = p->yoff;
    if (sessions_status_at_line(core, client) == 0) {
        ctx->yoff += sessions_status_line_size(core, client);
    }
    return 1;
}

// Every image of a pane's screen sent to one client (tty_draw_images), as the pane is drawn.
void sessions_tty_draw_images(struct sessions_core *core, uint32_t client, uint32_t pane) {
    struct sessions_pane *p = sessions_core_pane(core, pane);
    if (p == nullptr) {
        return;
    }
    struct sessions_tty_src src = {.pane = pane};
    const struct sessions_screen *s = sessions_tty_src_get(core, src);
    if (s == nullptr || s->images.images.len == 0) {
        return;
    }
    size_t n = s->images.images.len;
    uint32_t *found = ALLOC(core->a, uint32_t, n * 3);
    for (size_t k = 0; k < n; k++) {
        found[k * 3] = s->images.images.items[k].px;
        found[(k * 3) + 1] = s->images.images.items[k].py;
        found[(k * 3) + 2] = s->images.images.items[k].serial;
    }
    uint32_t rlower = s->rlower;
    uint32_t rupper = s->rupper;
    for (size_t k = 0; k < n; k++) {
        p = sessions_core_pane(core, pane);
        if (p == nullptr) {
            break;
        }
        struct sessions_tty_ctx ctx = {
            .target = {SESSIONS_CTX_TARGET_PANE, pane},
            .set_client = tty_cmd_images_set_client,
            .cell = sessions_grid_default_cell,
            .data = {.kind = SESSIONS_CTX_DATA_IMAGE, .image = found[(k * 3) + 2]},
            .allow_invisible_panes = true,
            .ocx = found[k * 3],
            .ocy = found[(k * 3) + 1],
            .orupper = rupper,
            .orlower = rlower,
            .xoff = p->xoff,
            .rxoff = p->xoff,
            .sx = p->sx,
            .sy = p->sy,
            .defaults = sessions_grid_default_cell,
        };
        // tty_write_one: this client only.
        struct sessions_ttyw w;
        if (tty_cmd_images_set_client(core, &ctx, client) == 1 && sessions_ttyw_get(core, client, &w)) {
            tty_cmd_run(&w, SESSIONS_TTY_SIXEL_IMAGE, &ctx, src, &p->palette);
        }
    }
    ALLOC_DROP(core->a, found, n * 3);
}
