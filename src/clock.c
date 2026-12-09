// Clock mode (window-clock.c; the Rust's ui/clock.rs): a pane shows the time in large digits until
// a key is pressed, drawn again as each second turns.
//
// From tmux's window-clock.c:
// Copyright (c) 2009 Nicholas Marriott <nicholas.marriott@gmail.com>
// ISC licence: see COPYING.
#include "sessions/ui.h"

#include "sessions/core.h"
#include "sessions/format_time.h"
#include "sessions/options.h"
#include "sessions/pane.h"
#include "sessions/screen.h"
#include "sessions/screen_write.h"
#include "sessions/status.h"

// The large characters, five by five (window_clock_table): 0-9, :, A, P, M.
static const uint8_t clock_table[14][5][5] = {
    {{1, 1, 1, 1, 1}, {1, 0, 0, 0, 1}, {1, 0, 0, 0, 1}, {1, 0, 0, 0, 1}, {1, 1, 1, 1, 1}},
    {{0, 0, 0, 0, 1}, {0, 0, 0, 0, 1}, {0, 0, 0, 0, 1}, {0, 0, 0, 0, 1}, {0, 0, 0, 0, 1}},
    {{1, 1, 1, 1, 1}, {0, 0, 0, 0, 1}, {1, 1, 1, 1, 1}, {1, 0, 0, 0, 0}, {1, 1, 1, 1, 1}},
    {{1, 1, 1, 1, 1}, {0, 0, 0, 0, 1}, {1, 1, 1, 1, 1}, {0, 0, 0, 0, 1}, {1, 1, 1, 1, 1}},
    {{1, 0, 0, 0, 1}, {1, 0, 0, 0, 1}, {1, 1, 1, 1, 1}, {0, 0, 0, 0, 1}, {0, 0, 0, 0, 1}},
    {{1, 1, 1, 1, 1}, {1, 0, 0, 0, 0}, {1, 1, 1, 1, 1}, {0, 0, 0, 0, 1}, {1, 1, 1, 1, 1}},
    {{1, 1, 1, 1, 1}, {1, 0, 0, 0, 0}, {1, 1, 1, 1, 1}, {1, 0, 0, 0, 1}, {1, 1, 1, 1, 1}},
    {{1, 1, 1, 1, 1}, {0, 0, 0, 0, 1}, {0, 0, 0, 0, 1}, {0, 0, 0, 0, 1}, {0, 0, 0, 0, 1}},
    {{1, 1, 1, 1, 1}, {1, 0, 0, 0, 1}, {1, 1, 1, 1, 1}, {1, 0, 0, 0, 1}, {1, 1, 1, 1, 1}},
    {{1, 1, 1, 1, 1}, {1, 0, 0, 0, 1}, {1, 1, 1, 1, 1}, {0, 0, 0, 0, 1}, {1, 1, 1, 1, 1}},
    {{0, 0, 0, 0, 0}, {0, 0, 1, 0, 0}, {0, 0, 0, 0, 0}, {0, 0, 1, 0, 0}, {0, 0, 0, 0, 0}},
    {{1, 1, 1, 1, 1}, {1, 0, 0, 0, 1}, {1, 1, 1, 1, 1}, {1, 0, 0, 0, 1}, {1, 0, 0, 0, 1}},
    {{1, 1, 1, 1, 1}, {1, 0, 0, 0, 1}, {1, 1, 1, 1, 1}, {1, 0, 0, 0, 0}, {1, 0, 0, 0, 0}},
    {{1, 0, 0, 0, 1}, {1, 1, 0, 1, 1}, {1, 0, 1, 0, 1}, {1, 0, 0, 0, 1}, {1, 0, 0, 0, 1}},
};

void sessions_clock_text(const struct sessions_tm *tm, int64_t style, struct buf *out) {
    if (style == 0 || style == 2) {
        // %I, not %l: the Windows C runtime ended the process on %l.
        size_t at = out->len;
        sessions_strftime(style == 2 ? STR("%I:%M:%S ") : STR("%I:%M "), tm, out);
        if (out->len > at && out->ptr[at] == '0') {
            out->ptr[at] = ' ';
        }
        buf_put(out, tm->hour >= 12 ? STR("PM") : STR("AM"));
    } else if (style == 3) {
        sessions_strftime(STR("%H:%M:%S"), tm, out);
    } else {
        sessions_strftime(STR("%H:%M"), tm, out);
    }
}

// The large character a text character is; false for none.
static bool clock_table_index(char ch, size_t *idx) {
    if (ch >= '0' && ch <= '9') {
        *idx = (size_t)(ch - '0');
    } else if (ch == ':') {
        *idx = 10;
    } else if (ch == 'A') {
        *idx = 11;
    } else if (ch == 'P') {
        *idx = 12;
    } else if (ch == 'M') {
        *idx = 13;
    } else {
        return false;
    }
    return true;
}

bool sessions_clock_digit(uint32_t digit, uint32_t row, uint32_t col) {
    if (digit > 9 || row > 4 || col > 4) {
        return false;
    }
    return clock_table[digit][row][col] != 0;
}

static void clock_cells_push(struct allocator *a, struct sessions_clock_layout *l, uint32_t x, uint32_t y) {
    if (l->ncells == l->cap) {
        size_t cap = l->cap == 0 ? 64 : l->cap * 2;
        l->cells = l->cap == 0 ? ALLOC(a, struct sessions_clock_cell, cap) : ALLOC_RESIZE(a, l->cells, l->cap, cap);
        l->cap = cap;
    }
    l->cells[l->ncells++] = (struct sessions_clock_cell){x, y};
}

void sessions_clock_layout(struct allocator *a, uint32_t sx, uint32_t sy, str tim, struct sessions_clock_layout *out) {
    *out = (struct sessions_clock_layout){0};
    uint32_t len = (uint32_t)tim.len;
    if (sx < 6 * len || sy < 6) {
        if (sx >= len && sy != 0) {
            out->has_small = true;
            out->x = (sx / 2) - (len / 2);
            out->y = sy / 2;
        }
        return;
    }
    out->large = true;
    uint32_t x = (sx / 2) - 3 * len;
    uint32_t y = (sy / 2) - 3;
    for (size_t c = 0; c < tim.len; c++) {
        size_t idx;
        if (clock_table_index(tim.ptr[c], &idx)) {
            for (uint32_t j = 0; j < 5; j++) {
                for (uint32_t i = 0; i < 5; i++) {
                    if (clock_table[idx][j][i] != 0) {
                        clock_cells_push(a, out, x + i, y + j);
                    }
                }
            }
        }
        x += 6;
    }
}

void sessions_clock_layout_drop(struct allocator *a, struct sessions_clock_layout *l) {
    if (l->cap != 0) {
        ALLOC_DROP(a, l->cells, l->cap);
    }
    *l = (struct sessions_clock_layout){0};
}

// A pane's clock (struct window_clock_mode_data).
struct clock_mode {
    uint32_t pane;
    struct sessions_screen screen;
    // The time last drawn.
    int64_t tim;
    // clock-mode-colour and clock-mode-style as last read.
    int32_t colour;
    int64_t style;
};

// Arms the timer for the start of the next second (window_clock_start_timer).
static void clock_start_timer(struct sessions_core *core, uint32_t pane) {
    int64_t ns = platform_unix_ns();
    int64_t into = ns % 1000000000;
    if (into < 0) {
        into += 1000000000;
    }
    // The reactor's timers are in milliseconds: the next second's start, rounded up.
    uint64_t ms = (uint64_t)((1000000000 - into + 999999) / 1000000);
    if (ms == 0) {
        ms = 1000;
    }
    sessions_ui_arm(core, SESSIONS_TIMER_CLOCK, pane, ms);
}

static void clock_read_options(const struct sessions_core *core, struct clock_mode *c) {
    const struct sessions_pane *p = sessions_core_pane(core, c->pane);
    if (p == nullptr) {
        return;
    }
    struct sessions_place place = {SESSIONS_PLACE_TAB, p->tab};
    c->colour = (int32_t)sessions_options_get_number(core, place, STR("clock-mode-colour"));
    c->style = sessions_options_get_number(core, place, STR("clock-mode-style"));
}

// Draws the time (window_clock_draw_screen).
static void clock_draw(struct clock_mode *c) {
    struct allocator *a = c->screen.a;
    struct sessions_tm tm = sessions_localtime(sessions_time_now());
    struct buf tim;
    buf_init(&tim, a);
    sessions_clock_text(&tm, c->style, &tim);
    uint32_t sx = c->screen.grid.sx;
    uint32_t sy = c->screen.grid.sy;
    struct sessions_grid_cell gc = sessions_grid_default_cell;
    gc.flags |= SESSIONS_GRID_FLAG_NOPALETTE;

    struct sessions_clock_layout l;
    sessions_clock_layout(a, sx, sy, buf_str(&tim), &l);
    struct sessions_screen_write w;
    struct sessions_write_target h = {.screen = &c->screen, .ops = nullptr, .self = nullptr};
    sessions_screen_write_start(&w, &h);
    sessions_screen_write_clear_screen(&w, &h, 8);
    if (l.large) {
        gc.bg = c->colour;
        for (size_t i = 0; i < l.ncells; i++) {
            sessions_screen_write_cursor_move(&w, &h, (int32_t)l.cells[i].x, (int32_t)l.cells[i].y, false);
            sessions_screen_write_putc(&w, &h, &gc, ' ');
        }
    } else if (l.has_small) {
        sessions_screen_write_cursor_move(&w, &h, (int32_t)l.x, (int32_t)l.y, false);
        gc.fg = c->colour;
        sessions_screen_write_puts(&w, &h, &gc, buf_str(&tim));
    }
    sessions_screen_write_stop(&w, &h);
    sessions_clock_layout_drop(a, &l);
    buf_drop(&tim);
}

// Any key leaves it (window_clock_key).
static void clock_key(struct sessions_core *core, struct sessions_mode *mode, const struct sessions_mode_key *key) {
    (void)key;
    const struct clock_mode *c = mode->data;
    sessions_pane_reset_mode(core, c->pane);
}

static void clock_resize(struct sessions_mode *mode, uint32_t sx, uint32_t sy) {
    struct clock_mode *c = mode->data;
    sessions_screen_resize(&c->screen, sx, sy, false);
    clock_draw(c);
}

static const struct sessions_screen *clock_screen(const struct sessions_mode *mode) {
    const struct clock_mode *c = mode->data;
    return &c->screen;
}

static void clock_free(struct sessions_mode *mode) {
    struct clock_mode *c = mode->data;
    sessions_screen_drop(&c->screen);
    ALLOC_DROP(mode->a, c, 1);
}

// Each second (window_clock_timer_callback): drawn again once the second has turned.
static void clock_timer(struct sessions_core *core, struct sessions_mode *mode) {
    struct clock_mode *c = mode->data;
    int64_t t = sessions_time_now();
    if (t != c->tim) {
        c->tim = t;
        clock_read_options(core, c);
        clock_draw(c);
        struct sessions_pane *p = sessions_core_pane(core, c->pane);
        if (p != nullptr) {
            p->flags |= SESSIONS_PANE_REDRAW;
        }
    }
    clock_start_timer(core, c->pane);
}

static const struct sessions_mode_ops clock_mode_ops = {
    .name = STR("clock-mode"),
    .key = clock_key,
    .resize = clock_resize,
    .screen = clock_screen,
    .free = clock_free,
    .timer = clock_timer,
};

bool sessions_clock_mode_start(struct sessions_core *core, uint32_t pane) {
    const struct sessions_pane *p = sessions_core_pane(core, pane);
    if (p == nullptr) {
        return false;
    }
    struct clock_mode *c = ALLOC_ZEROED(core->a, struct clock_mode, 1);
    c->pane = pane;
    sessions_screen_init(&c->screen, core->a, p->base.grid.sx, p->base.grid.sy, 0);
    c->screen.mode &= ~SESSIONS_MODE_CURSOR;
    c->tim = sessions_time_now();
    clock_start_timer(core, pane);
    clock_read_options(core, c);
    clock_draw(c);
    return sessions_pane_set_mode(core, pane, sessions_mode_new(core->a, &clock_mode_ops, c));
}
