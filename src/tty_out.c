// What a client's terminal is handed (tty.h; the Rust's tty/out.rs): the terminal codes and
// characters, the cursor, scroll region and margins, the modes, and a cell's attributes and
// colours, each given to the window's backend (draw.h) with the model it may read and move.
//
// An open window has every code but sixel's, takes 256 colours and RGB, and has left and right
// margins (tty_term_create_cells); before it opens it has none of them.
//
// From tmux's tty.c:
// Copyright (c) 2007 Nicholas Marriott <nicholas.marriott@gmail.com>
// ISC licence: see COPYING.
#include "sessions/tty.h"

#include "sessions/acs.h"
#include "sessions/client.h"
#include "sessions/core.h"
#include "vt/image_placeholder.h"
#include "sessions/input.h"
#include "sessions/options.h"
#include "sessions/registry.h"
#include "vt/screen.h"
#include "sessions/server.h"

bool sessions_ttyw_get(struct sessions_core *core, uint32_t client, struct sessions_ttyw *w) {
    struct sessions_client *c = sessions_core_client(core, client);
    if (c == nullptr || c->tty == nullptr) {
        return false;
    }
    *w = (struct sessions_ttyw){.core = core, .c = c, .tty = c->tty, .id = client};
    return true;
}

static bool tty_out_opened(const struct sessions_ttyw *w) {
    return (w->tty->flags & SESSIONS_TTYF_OPENED) != 0;
}

bool sessions_ttyw_has(const struct sessions_ttyw *w, enum sessions_term_code code) {
    (void)code;
    return tty_out_opened(w);
}

bool sessions_ttyw_has_overlay_check(const struct sessions_ttyw *w) {
    return w->c->overlay != nullptr && w->c->overlay->ops->check != nullptr;
}

// What a line-drawing character draws as (tty_acs_get): its UTF-8, unless the open window is no
// UTF-8 client, which has no line-drawing set of its own.
static bool tty_out_line_drawing(const struct sessions_ttyw *w, uint8_t ch, str *out) {
    if (tty_out_opened(w) && (w->c->flags & SESSIONS_CLIENT_UTF8) == 0) {
        return false;
    }
    return sessions_acs_get(ch, out);
}

// --- Drawing through a backend ------------------------------------------------------------------

bool sessions_ttyw_draw_begin(struct sessions_ttyw *w, struct sessions_draw_terminal *dt) {
    const struct sessions_tty *t = w->tty;
    if (t->backend.ops == nullptr) {
        return false;
    }
    *dt = (struct sessions_draw_terminal){
        .queued = 0,
        .sx = t->sx,
        .sy = t->sy,
        .xpixel = t->xpixel,
        .ypixel = t->ypixel,
        .cx = t->cx,
        .cy = t->cy,
        .rupper = t->rupper,
        .rlower = t->rlower,
        .rleft = t->rleft,
        .rright = t->rright,
        .mode = t->mode,
        .cstyle = t->cstyle,
        .ccolour = t->ccolour,
        .margins = sessions_tty_use_margin(t),
        .started = (t->flags & SESSIONS_TTYF_STARTED) != 0,
        .blocked = (t->flags & SESSIONS_TTYF_BLOCK) != 0,
    };
    return true;
}

void sessions_ttyw_draw_end(struct sessions_ttyw *w, struct sessions_draw_terminal *dt) {
    struct sessions_tty *t = w->tty;
    bool was_started = (t->flags & SESSIONS_TTYF_STARTED) != 0;
    t->cx = dt->cx;
    t->cy = dt->cy;
    t->discarded += dt->discarding;
    if (dt->blocked) {
        t->flags |= SESSIONS_TTYF_BLOCK;
    }
    if (dt->started && !was_started) {
        // draw_terminal_begin: started, and nothing known of what it shows.
        t->flags |= SESSIONS_TTYF_STARTED;
        sessions_ttyw_invalidate(w);
    }
    if (dt->has_block) {
        sessions_tty_block_for(w->core, w->id, dt->block_us);
    }
}

// Backend calls that may move the cursor (tty_backend_code, put, putn, control).
static void tty_out_backend_code(struct sessions_ttyw *w, enum sessions_term_code code, int32_t a, int32_t b,
                                 int32_t c, const str *s1, const str *s2) {
    struct sessions_draw_terminal dt;
    if (sessions_ttyw_draw_begin(w, &dt)) {
        w->tty->backend.ops->code(w->tty->backend.data, &dt, code, a, b, c, s1, s2);
        sessions_ttyw_draw_end(w, &dt);
    }
}

static void tty_out_backend_put(struct sessions_ttyw *w, str bytes, uint32_t width, bool n) {
    struct sessions_draw_terminal dt;
    if (sessions_ttyw_draw_begin(w, &dt)) {
        if (n) {
            w->tty->backend.ops->putn(w->tty->backend.data, &dt, bytes, width);
        } else {
            w->tty->backend.ops->put(w->tty->backend.data, &dt, bytes, width);
        }
        sessions_ttyw_draw_end(w, &dt);
    }
}

static void tty_out_backend_control(struct sessions_ttyw *w, uint8_t ch) {
    struct sessions_draw_terminal dt;
    if (sessions_ttyw_draw_begin(w, &dt)) {
        w->tty->backend.ops->control(w->tty->backend.data, &dt, ch);
        sessions_ttyw_draw_end(w, &dt);
    }
}

// --- Terminal codes (tty_putcode and its forms) ---------------------------------------------------

void sessions_ttyw_putcode(struct sessions_ttyw *w, enum sessions_term_code code) {
    tty_out_backend_code(w, code, -1, -1, -1, nullptr, nullptr);
}

void sessions_ttyw_putcode_i(struct sessions_ttyw *w, enum sessions_term_code code, int32_t a) {
    if (a < 0) {
        return;
    }
    tty_out_backend_code(w, code, a, -1, -1, nullptr, nullptr);
}

void sessions_ttyw_putcode_ii(struct sessions_ttyw *w, enum sessions_term_code code, int32_t a, int32_t b) {
    if (a < 0 || b < 0) {
        return;
    }
    tty_out_backend_code(w, code, a, b, -1, nullptr, nullptr);
}

void sessions_ttyw_putcode_s(struct sessions_ttyw *w, enum sessions_term_code code, str a) {
    tty_out_backend_code(w, code, -1, -1, -1, &a, nullptr);
}

void sessions_ttyw_putcode_ss(struct sessions_ttyw *w, enum sessions_term_code code, str a, str b) {
    tty_out_backend_code(w, code, -1, -1, -1, &a, &b);
}

// One character (tty_putc): a control character as itself, line drawing as the character it
// draws.
void sessions_ttyw_putc(struct sessions_ttyw *w, uint8_t ch) {
    str drawn;
    if (ch < 0x20 || ch == 0x7f) {
        tty_out_backend_control(w, ch);
    } else if ((w->tty->cell.attr & VT_ATTR_CHARSET) != 0 && tty_out_line_drawing(w, ch, &drawn)) {
        tty_out_backend_put(w, drawn, 1, false);
    } else {
        tty_out_backend_put(w, (str){(const char *)&ch, 1}, 1, false);
    }
}

// Bytes that make width cells (tty_putn); a line-drawing character goes as the one it draws.
void sessions_ttyw_putn(struct sessions_ttyw *w, str bytes, uint32_t width) {
    str drawn;
    if (bytes.len == 1 && (w->tty->cell.attr & VT_ATTR_CHARSET) != 0 &&
        tty_out_line_drawing(w, (uint8_t)bytes.ptr[0], &drawn)) {
        tty_out_backend_put(w, drawn, 1, false);
        return;
    }
    tty_out_backend_put(w, bytes, width, true);
}

// The cells just put end their row, whose text goes on in the next: the window opens a link over both, and copies them, as
// one line.
void sessions_ttyw_goes_on(struct sessions_ttyw *w) {
    struct sessions_draw_terminal dt;
    if (w->tty->cx >= w->tty->sx && sessions_ttyw_draw_begin(w, &dt)) {
        w->tty->backend.ops->goes_on(w->tty->backend.data, &dt);
        sessions_ttyw_draw_end(w, &dt);
    }
}

void sessions_ttyw_set_title(struct sessions_ttyw *w, str title) {
    struct sessions_draw_terminal dt;
    if (sessions_ttyw_draw_begin(w, &dt)) {
        w->tty->backend.ops->title(w->tty->backend.data, &dt, title);
        sessions_ttyw_draw_end(w, &dt);
    }
}

void sessions_ttyw_set_path(struct sessions_ttyw *w, str path) {
    struct sessions_draw_terminal dt;
    if (sessions_ttyw_draw_begin(w, &dt)) {
        w->tty->backend.ops->path(w->tty->backend.data, &dt, path);
        sessions_ttyw_draw_end(w, &dt);
    }
}

// The cursor's colour, -1 the default (tty_force_cursor_colour).
void sessions_ttyw_force_cursor_colour(struct sessions_ttyw *w, int32_t c) {
    if (c != -1) {
        c = vt_colour_force_rgb(c);
    }
    if (c == w->tty->ccolour) {
        return;
    }
    if (c == -1) {
        sessions_ttyw_putcode(w, SESSIONS_TTYC_CR);
    } else {
        struct buf s;
        buf_init(&s, w->tty->a);
        buf_format(&s, "rgb:%02x/%02x/%02x", (unsigned)((c >> 16) & 0xff), (unsigned)((c >> 8) & 0xff),
                   (unsigned)(c & 0xff));
        sessions_ttyw_putcode_s(w, SESSIONS_TTYC_CS, buf_str(&s));
        buf_drop(&s);
    }
    w->tty->ccolour = c;
}

// Each of a cursor style's DECSCUSR numbers, blinking and steady, where the terminal has Ss;
// else cvvis for blinking.
static void tty_out_styled(struct sessions_ttyw *w, bool blinking, int32_t on, int32_t off) {
    if (sessions_ttyw_has(w, SESSIONS_TTYC_SS)) {
        sessions_ttyw_putcode_i(w, SESSIONS_TTYC_SS, blinking ? on : off);
    } else if (blinking) {
        sessions_ttyw_putcode(w, SESSIONS_TTYC_CVVIS);
    }
}

// The cursor's colour and style (tty_update_cursor); the mode with the blinking the screen's
// style gives it.
static uint32_t tty_out_update_cursor(struct sessions_ttyw *w, uint32_t m,
                                      const struct sessions_tty_screen_cursor *s) {
    uint32_t cmode = m;
    if (s != nullptr) {
        sessions_ttyw_force_cursor_colour(w, s->ccolour == -1 ? s->default_ccolour : s->ccolour);
    }

    // Cursor off: invisible.
    if ((cmode & VT_MODE_CURSOR) == 0) {
        if ((w->tty->mode & VT_MODE_CURSOR) != 0) {
            sessions_ttyw_putcode(w, SESSIONS_TTYC_CIVIS);
        }
        return cmode;
    }

    // Blinking, very visible or style changed?
    int32_t cstyle = w->tty->cstyle;
    if (s != nullptr) {
        cstyle = s->cstyle;
        if (cstyle == VT_SCREEN_CURSOR_DEFAULT) {
            if ((cmode & VT_MODE_CURSOR_BLINKING_SET) == 0) {
                if ((s->default_mode & VT_MODE_CURSOR_BLINKING) != 0) {
                    cmode |= VT_MODE_CURSOR_BLINKING;
                } else {
                    cmode &= ~VT_MODE_CURSOR_BLINKING;
                }
            }
            cstyle = s->default_cstyle;
        }
    }

    uint32_t changed = cmode ^ w->tty->mode;
    if ((changed & VT_CURSOR_MODES) == 0 && cstyle == w->tty->cstyle) {
        return cmode;
    }

    // An explicit style by DECSCUSR where supported, else cvvis for blinking; with no style, cvvis
    // if blinking or very visible.
    sessions_ttyw_putcode(w, SESSIONS_TTYC_CNORM);
    bool blinking = (cmode & VT_MODE_CURSOR_BLINKING) != 0;
    if (cstyle == VT_SCREEN_CURSOR_BLOCK) {
        tty_out_styled(w, blinking, 1, 2);
    } else if (cstyle == VT_SCREEN_CURSOR_UNDERLINE) {
        tty_out_styled(w, blinking, 3, 4);
    } else if (cstyle == VT_SCREEN_CURSOR_BAR) {
        tty_out_styled(w, blinking, 5, 6);
    } else {
        cstyle = VT_SCREEN_CURSOR_DEFAULT;
        if (w->tty->cstyle != VT_SCREEN_CURSOR_DEFAULT) {
            if (sessions_ttyw_has(w, SESSIONS_TTYC_SE)) {
                sessions_ttyw_putcode(w, SESSIONS_TTYC_SE);
            } else {
                sessions_ttyw_putcode_i(w, SESSIONS_TTYC_SS, 0);
            }
        }
        if ((cmode & (VT_MODE_CURSOR_BLINKING | VT_MODE_CURSOR_VERY_VISIBLE)) != 0) {
            sessions_ttyw_putcode(w, SESSIONS_TTYC_CVVIS);
        }
    }
    w->tty->cstyle = cstyle;
    return cmode;
}

// Sets the terminal's modes (tty_update_mode): the cursor, and the mouse modes the window is told.
void sessions_ttyw_update_mode(struct sessions_ttyw *w, uint32_t m, const struct sessions_tty_screen_cursor *s) {
    if ((w->tty->flags & SESSIONS_TTYF_NOCURSOR) != 0) {
        m &= ~VT_MODE_CURSOR;
    }
    if ((tty_out_update_cursor(w, m, s) & VT_MODE_CURSOR_BLINKING) != 0) {
        m |= VT_MODE_CURSOR_BLINKING;
    } else {
        m &= ~VT_MODE_CURSOR_BLINKING;
    }

    uint32_t changed = m ^ w->tty->mode;
    if (sessions_log_enabled() && changed != 0) {
        sessions_log_debug("%.*s: current mode %#x", (int)w->c->name.len, w->c->name.ptr, w->tty->mode);
        sessions_log_debug("%.*s: setting mode %#x", (int)w->c->name.len, w->c->name.ptr, m);
    }

    if ((changed & VT_ALL_MOUSE_MODES) != 0) {
        struct sessions_draw_terminal dt;
        if (sessions_ttyw_draw_begin(w, &dt)) {
            w->tty->backend.ops->mouse_mode(w->tty->backend.data, &dt, m);
            sessions_ttyw_draw_end(w, &dt);
        }
    }
    w->tty->mode = m;
}

// A code with a count where the terminal has it, else the one-step code n times
// (tty_emulate_repeat).
void sessions_ttyw_emulate_repeat(struct sessions_ttyw *w, enum sessions_term_code code,
                                  enum sessions_term_code code1, uint32_t n) {
    if (sessions_ttyw_has(w, code)) {
        sessions_ttyw_putcode_i(w, code, (int32_t)n);
    } else {
        for (uint32_t i = 0; i < n; i++) {
            sessions_ttyw_putcode(w, code1);
        }
    }
}

// n spaces, in pieces of at most 500 (tty_repeat_space).
void sessions_ttyw_repeat_space(struct sessions_ttyw *w, uint32_t n) {
    char spaces[500];
    for (size_t i = 0; i < sizeof spaces; i++) {
        spaces[i] = ' ';
    }
    while (n > 500) {
        sessions_ttyw_putn(w, (str){spaces, 500}, 500);
        n -= 500;
    }
    if (n != 0) {
        sessions_ttyw_putn(w, (str){spaces, n}, n);
    }
}

// Whether BCE is needed but the terminal hasn't it, so it must be emulated (tty_fake_bce): an
// open window has it.
bool sessions_ttyw_fake_bce(const struct sessions_ttyw *w, const struct vt_grid_cell *gc, uint32_t bg) {
    if (tty_out_opened(w)) {
        return false;
    }
    return !VT_COLOUR_DEFAULT((int32_t)bg) || !VT_COLOUR_DEFAULT(gc->bg);
}

void sessions_ttyw_sync_start(struct sessions_ttyw *w) {
    int32_t f = w->tty->flags;
    if ((f & SESSIONS_TTYF_BLOCK) != 0 || (f & SESSIONS_TTYF_SYNCING) != 0) {
        return;
    }
    w->tty->flags |= SESSIONS_TTYF_SYNCING;
    if (sessions_ttyw_has(w, SESSIONS_TTYC_SYNC)) {
        sessions_log_debug("%.*s sync start", (int)w->c->name.len, w->c->name.ptr);
        sessions_ttyw_putcode_i(w, SESSIONS_TTYC_SYNC, 1);
    }
}

void sessions_ttyw_sync_end(struct sessions_ttyw *w) {
    int32_t f = w->tty->flags;
    if ((f & SESSIONS_TTYF_BLOCK) != 0 || (f & SESSIONS_TTYF_SYNCING) == 0) {
        return;
    }
    w->tty->flags &= ~SESSIONS_TTYF_SYNCING;
    if (sessions_ttyw_has(w, SESSIONS_TTYC_SYNC)) {
        sessions_log_debug("%.*s sync end", (int)w->c->name.len, w->c->name.ptr);
        sessions_ttyw_putcode_i(w, SESSIONS_TTYC_SYNC, 2);
    }
}

// Gives a terminal row a line size: double width, double height top or bottom, or single. A row
// is drawn normal size while left and right margins are on, so margins go while any row is
// double size (tty_set_line_size).
void sessions_ttyw_set_line_size(struct sessions_ttyw *w, uint32_t py, int32_t size) {
    struct sessions_tty *t = w->tty;
    if (t->line_sizes == nullptr) {
        if (size == 0) {
            return;
        }
        t->line_sizes_len = t->sy;
        t->line_sizes = ALLOC_ZEROED(t->a, int32_t, t->line_sizes_len == 0 ? 1 : t->line_sizes_len);
    }
    if (py >= t->line_sizes_len || t->line_sizes[py] == size) {
        return;
    }

    if (size > 0 && (t->flags & SESSIONS_TTYF_LINESIZED) == 0) {
        if (sessions_tty_use_margin(t)) {
            sessions_ttyw_margin_off(w);
            sessions_ttyw_putcode(w, SESSIONS_TTYC_DSMG);
        }
        t->flags |= SESSIONS_TTYF_LINESIZED;
    }

    sessions_ttyw_cursor(w, 0, py);
    struct sessions_draw_terminal dt;
    if (sessions_ttyw_draw_begin(w, &dt)) {
        t->backend.ops->line_size(t->backend.data, &dt, py, size);
        sessions_ttyw_draw_end(w, &dt);
    }
    if (t->line_sizes != nullptr && py < t->line_sizes_len) {
        t->line_sizes[py] = size;
    }

    if (size <= 0 && (t->flags & SESSIONS_TTYF_LINESIZED) != 0) {
        for (size_t i = 0; t->line_sizes != nullptr && i < t->line_sizes_len; i++) {
            if (t->line_sizes[i] > 0) {
                return;
            }
        }
        t->flags &= ~SESSIONS_TTYF_LINESIZED;
        if (sessions_tty_use_margin(t)) {
            sessions_ttyw_putcode(w, SESSIONS_TTYC_ENMG);
            t->rleft = SESSIONS_TTY_UNKNOWN;
            t->rright = SESSIONS_TTY_UNKNOWN;
        }
    }
}

// --- Region, margins and cursor -----------------------------------------------------------------

void sessions_ttyw_region_off(struct sessions_ttyw *w) {
    sessions_ttyw_region(w, 0, w->tty->sy - 1);
}

// Sets the scroll region (tty_region).
void sessions_ttyw_region(struct sessions_ttyw *w, uint32_t rupper, uint32_t rlower) {
    struct sessions_tty *t = w->tty;
    if (t->rlower == rlower && t->rupper == rupper) {
        return;
    }
    if (!sessions_ttyw_has(w, SESSIONS_TTYC_CSR)) {
        return;
    }
    t->rupper = rupper;
    t->rlower = rlower;
    // A cursor past the last column goes to its row's start first.
    if (t->cx >= t->sx) {
        sessions_ttyw_cursor(w, 0, t->cy == SESSIONS_TTY_UNKNOWN ? 0 : t->cy);
    }
    sessions_ttyw_putcode_ii(w, SESSIONS_TTYC_CSR, (int32_t)rupper, (int32_t)rlower);
    t->cx = SESSIONS_TTY_UNKNOWN;
    t->cy = SESSIONS_TTY_UNKNOWN;
}

void sessions_ttyw_margin_off(struct sessions_ttyw *w) {
    sessions_ttyw_margin(w, 0, w->tty->sx - 1);
}

// Sets the left and right margins (tty_margin).
void sessions_ttyw_margin(struct sessions_ttyw *w, uint32_t rleft, uint32_t rright) {
    struct sessions_tty *t = w->tty;
    if (!sessions_tty_use_margin(t)) {
        return;
    }
    if (t->rleft == rleft && t->rright == rright) {
        return;
    }
    sessions_ttyw_putcode_ii(w, SESSIONS_TTYC_CSR, (int32_t)t->rupper, (int32_t)t->rlower);
    t->rleft = rleft;
    t->rright = rright;
    if (rleft == 0 && rright == t->sx - 1) {
        sessions_ttyw_putcode(w, SESSIONS_TTYC_CLMG);
    } else {
        sessions_ttyw_putcode_ii(w, SESSIONS_TTYC_CMG, (int32_t)rleft, (int32_t)rright);
    }
    t->cx = SESSIONS_TTY_UNKNOWN;
    t->cy = SESSIONS_TTY_UNKNOWN;
}

// Moves the cursor (tty_cursor): a window's cells are placed where they go, so only the model
// moves.
void sessions_ttyw_cursor(struct sessions_ttyw *w, uint32_t cx, uint32_t cy) {
    struct sessions_tty *t = w->tty;
    if ((t->flags & SESSIONS_TTYF_BLOCK) != 0) {
        return;
    }
    if (cx > t->sx - 1 && !(cx == t->cx && cy == t->cy)) {
        cx = t->sx - 1;
    }
    t->cx = cx;
    t->cy = cy;
}

// --- Attributes and colours ---------------------------------------------------------------------

// Resets the terminal's attributes (tty_reset).
void sessions_ttyw_reset(struct sessions_ttyw *w) {
    struct vt_grid_cell gc = w->tty->cell;
    if (!vt_grid_cells_equal(&gc, &vt_grid_default_cell)) {
        if (gc.link != 0) {
            sessions_ttyw_putcode_ss(w, SESSIONS_TTYC_HLS, STR(""), STR(""));
        }
        sessions_ttyw_putcode(w, SESSIONS_TTYC_SGR0);
        w->tty->cell = vt_grid_default_cell;
    }
}

// The colours the terminal takes: an open window 256 and RGB, a closed one none.
static uint32_t tty_out_colour_count(const struct sessions_ttyw *w) {
    return tty_out_opened(w) ? 256 : 0;
}

static int32_t tty_out_palette(const struct vt_colour_palette *palette, int32_t c) {
    return palette == nullptr ? -1 : vt_colour_palette_get(palette, c);
}

static int32_t tty_out_find_rgb(int32_t c) {
    return vt_colour_find_rgb((uint8_t)((c >> 16) & 0xff), (uint8_t)((c >> 8) & 0xff), (uint8_t)(c & 0xff));
}

// The foreground through the palette and down to what the terminal has (tty_check_fg).
static void tty_out_check_fg(const struct sessions_ttyw *w, const struct vt_colour_palette *palette,
                             struct vt_grid_cell *gc) {
    // The palette; bright without Nobr uses the bright entry (aixterm colour).
    if ((gc->flags & VT_GRID_FLAG_NOPALETTE) == 0) {
        int32_t c = gc->fg;
        if (c < 8 && (gc->attr & VT_ATTR_BRIGHT) != 0 && !sessions_ttyw_has(w, SESSIONS_TTYC_NOBR)) {
            c += 90;
        }
        c = tty_out_palette(palette, c);
        if (c != -1) {
            gc->fg = c;
        }
    }

    if ((gc->fg & VT_COLOUR_FLAG_RGB) != 0) {
        if (tty_out_opened(w)) {
            return;
        }
        gc->fg = tty_out_find_rgb(gc->fg);
    }

    uint32_t colours = tty_out_colour_count(w);
    if ((gc->fg & VT_COLOUR_FLAG_256) != 0) {
        if (colours >= 256) {
            return;
        }
        gc->fg = vt_colour_to_16_of_256(gc->fg);
        if ((gc->fg & 8) == 0) {
            return;
        }
        gc->fg &= 7;
        if (colours >= 16) {
            gc->fg += 90;
        } else if (gc->fg == 0 && gc->bg == 0) {
            // Black on black or white on white is no use: change the foreground.
            gc->fg = 7;
        } else if (gc->fg == 7 && gc->bg == 7) {
            gc->fg = 0;
        }
        return;
    }

    if (gc->fg >= 90 && gc->fg <= 97 && colours < 16) {
        gc->fg -= 90;
        gc->attr |= VT_ATTR_BRIGHT;
    }
}

// The background likewise (tty_check_bg); bold backgrounds don't exist portably.
static void tty_out_check_bg(const struct sessions_ttyw *w, const struct vt_colour_palette *palette,
                             struct vt_grid_cell *gc) {
    if ((gc->flags & VT_GRID_FLAG_NOPALETTE) == 0) {
        int32_t c = tty_out_palette(palette, gc->bg);
        if (c != -1) {
            gc->bg = c;
        }
    }

    if ((gc->bg & VT_COLOUR_FLAG_RGB) != 0) {
        if (tty_out_opened(w)) {
            return;
        }
        gc->bg = tty_out_find_rgb(gc->bg);
    }

    uint32_t colours = tty_out_colour_count(w);
    if ((gc->bg & VT_COLOUR_FLAG_256) != 0) {
        if (colours >= 256) {
            return;
        }
        gc->bg = vt_colour_to_16_of_256(gc->bg);
        if ((gc->bg & 8) == 0) {
            return;
        }
        gc->bg &= 7;
        if (colours >= 16) {
            gc->bg += 90;
        }
        return;
    }

    if (gc->bg >= 90 && gc->bg <= 97 && colours < 16) {
        gc->bg -= 90;
    }
}

// The underline colour (tty_check_us): RGB only where the terminal has no Setulc1.
static void tty_out_check_us(const struct sessions_ttyw *w, const struct vt_colour_palette *palette,
                             struct vt_grid_cell *gc) {
    if ((gc->flags & VT_GRID_FLAG_NOPALETTE) == 0) {
        int32_t c = tty_out_palette(palette, gc->us);
        if (c != -1) {
            gc->us = c;
        }
    }
    if (!sessions_ttyw_has(w, SESSIONS_TTYC_SETULC1)) {
        int32_t c = vt_colour_force_rgb(gc->us);
        gc->us = c == -1 ? 8 : c;
    }
}

// A cell's attributes and colours (tty_attributes), after its defaults and the palette: the
// window takes the resolved look with each run of cells.
void sessions_ttyw_attributes(struct sessions_ttyw *w, const struct vt_grid_cell *gc,
                              const struct vt_grid_cell *defaults, const struct vt_colour_palette *palette,
                              const struct vt_hyperlinks *hl) {
    struct vt_grid_cell gc2 = *gc;
    if ((gc->flags & VT_GRID_FLAG_NOPALETTE) == 0) {
        if (gc2.fg == 8) {
            gc2.fg = defaults->fg;
        }
        if (gc2.bg == 8) {
            gc2.bg = defaults->bg;
        }
    }
    tty_out_check_fg(w, palette, &gc2);
    tty_out_check_bg(w, palette, &gc2);
    tty_out_check_us(w, palette, &gc2);
    struct vt_hyperlink link;
    vt_hyperlink_init(&link, w->tty->a);
    bool has_link = gc2.link != 0 && hl != nullptr && vt_hyperlinks_get(hl, gc2.link, &link);
    struct sessions_draw_pen pen = {
        .attr = gc2.attr,
        .fg = gc2.fg,
        .bg = gc2.bg,
        .us = gc2.us,
        .has_link = has_link,
        .link_uri = buf_str(&link.uri),
        .link_id = buf_str(&link.external_id),
    };
    struct sessions_draw_terminal dt;
    if (sessions_ttyw_draw_begin(w, &dt)) {
        w->tty->backend.ops->attributes(w->tty->backend.data, &dt, &pen);
        sessions_ttyw_draw_end(w, &dt);
    }
    vt_hyperlink_drop(&link);
    w->tty->cell = gc2;
}

// The default attributes with background bg (tty_default_attributes).
void sessions_ttyw_default_attributes(struct sessions_ttyw *w, const struct vt_grid_cell *defaults,
                                      const struct vt_colour_palette *palette, uint32_t bg,
                                      const struct vt_hyperlinks *hl) {
    struct vt_grid_cell gc = vt_grid_default_cell;
    gc.bg = (int32_t)bg;
    sessions_ttyw_attributes(w, &gc, defaults, palette, hl);
}

// The parts of nx cells at px,py an overlay leaves visible (tty_check_overlay_range).
void sessions_ttyw_check_overlay_range(struct sessions_ttyw *w, uint32_t px, uint32_t py, uint32_t nx,
                                       struct sessions_visible_ranges *out) {
    out->count = 0;
    struct sessions_overlay *o = w->c->overlay;
    if (o == nullptr || o->ops->check == nullptr) {
        sessions_visible_ranges_push(out, px, nx);
        return;
    }
    w->c->overlay = nullptr;
    o->ops->check(w->core, w->id, o->data, px, py, nx, out);
    w->c->overlay = o;
}

// Whether one cell is visible past an overlay (tty_check_overlay).
bool sessions_ttyw_check_overlay(struct sessions_ttyw *w, uint32_t px, uint32_t py) {
    struct sessions_visible_ranges r;
    sessions_ttyw_check_overlay_range(w, px, py, 1, &r);
    for (size_t i = 0; i < r.count; i++) {
        if (r.ranges[i].nx != 0) {
            return true;
        }
    }
    return false;
}

// Writes one cell (tty_cell).
void sessions_ttyw_cell(struct sessions_ttyw *w, const struct vt_grid_cell *gc,
                        const struct vt_grid_cell *defaults, const struct vt_colour_palette *palette,
                        const struct vt_hyperlinks *hl) {
    if ((gc->flags & VT_GRID_FLAG_PADDING) != 0) {
        return;
    }
    // A placeholder is blank to the terminal; its image cell goes over it.
    struct vt_grid_cell blank;
    struct vt_image_placeholder ph;
    if (vt_image_placeholder_cell(gc, &ph)) {
        blank = vt_image_placeholder_blank(gc);
        gc = &blank;
    }

    sessions_ttyw_attributes(w, gc, defaults, palette, hl);

    // One byte goes through putc for line drawing.
    if (gc->data.size == 1) {
        uint8_t ch = gc->data.data[0];
        if (ch < 0x20 || ch == 0x7f) {
            return;
        }
        sessions_ttyw_putc(w, ch);
        return;
    }
    sessions_ttyw_putn(w, vt_utf8_bytes(&gc->data), gc->data.width);
}

// Resets the model: nothing is known of the terminal, and a started one is put in a known state
// (tty_invalidate).
void sessions_ttyw_invalidate(struct sessions_ttyw *w) {
    struct sessions_tty *t = w->tty;
    t->cell = vt_grid_default_cell;
    t->cx = SESSIONS_TTY_UNKNOWN;
    t->cy = SESSIONS_TTY_UNKNOWN;
    t->rupper = SESSIONS_TTY_UNKNOWN;
    t->rleft = SESSIONS_TTY_UNKNOWN;
    t->rlower = SESSIONS_TTY_UNKNOWN;
    t->rright = SESSIONS_TTY_UNKNOWN;
    if ((t->flags & SESSIONS_TTYF_STARTED) != 0) {
        if (sessions_tty_use_margin(t)) {
            sessions_ttyw_putcode(w, SESSIONS_TTYC_ENMG);
        }
        sessions_ttyw_putcode(w, SESSIONS_TTYC_SGR0);
        t->mode = VT_ALL_MODES;
        sessions_ttyw_update_mode(w, VT_MODE_CURSOR, nullptr);
        sessions_ttyw_cursor(w, 0, 0);
        sessions_ttyw_region_off(w);
        sessions_ttyw_margin_off(w);
    } else {
        t->mode = VT_MODE_CURSOR;
    }
}

// Sends a selection to the window's clipboard (tty_set_selection).
void sessions_ttyw_set_selection(struct sessions_ttyw *w, str flags, str bytes) {
    if ((w->tty->flags & SESSIONS_TTYF_STARTED) == 0) {
        return;
    }
    struct sessions_draw_terminal dt;
    if (sessions_ttyw_draw_begin(w, &dt)) {
        w->tty->backend.ops->selection(w->tty->backend.data, &dt, flags, bytes);
        sessions_ttyw_draw_end(w, &dt);
    }
}

struct sessions_tty_screen_cursor sessions_tty_screen_cursor(const struct vt_screen *s) {
    return (struct sessions_tty_screen_cursor){
        .ccolour = s->ccolour,
        .default_ccolour = s->default_ccolour,
        .cstyle = s->cstyle,
        .default_cstyle = s->default_cstyle,
        .default_mode = s->default_mode,
    };
}
