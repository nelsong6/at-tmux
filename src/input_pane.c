// A pane's parser over the core: input_parse_buffer and the rest of input.c's entry points that
// take a pane, the pane's target (input.c's ictx->wp and ictx->ctx), and the pane's write target
// for the writer (screen-write.c's ctx->wp: screen_write_start_pane, screen_write_set_client_cb,
// screen_write_redraw_cb, the pane's options and timers).
//
// The parser lives in the pane (wp->input); while it runs it is taken out, so a pane gone
// meanwhile frees it.
//
// From tmux's input.c:
// Copyright (c) 2007 Nicholas Marriott <nicholas.marriott@gmail.com>
// ISC licence: see COPYING.
#include "sessions/input.h"

#include "sessions/command.h"
#include "sessions/commands.h"
#include "sessions/core.h"
#include "sessions/format_draw.h"
#include "sessions/grid.h"
#include "sessions/image_kitty.h"
#include "sessions/image_sixel.h"
#include "sessions/layout.h"
#include "sessions/map.h"
#include "sessions/native.h"
#include "sessions/notify.h"
#include "sessions/objects.h"
#include "sessions/options.h"
#include "sessions/pane.h"
#include "sessions/paste.h"
#include "sessions/registry.h"
#include "sessions/restore.h"
#include "sessions/screen.h"
#include "sessions/server.h"
#include "sessions/session.h"
#include "sessions/tab.h"
#include "sessions/tty.h"
#include "sessions/typed.h"
#include "sessions/ui.h"

// --- The screen half through the writer ---------------------------------------------------------

static struct sessions_screen *input_writer_screen(void *screen) {
    struct sessions_input_writer *wr = screen;
    return wr->h.screen;
}

static void input_writer_collect_add(void *screen, const struct sessions_grid_cell *gc) {
    struct sessions_input_writer *wr = screen;
    sessions_screen_write_collect_add(&wr->sw, &wr->h, gc);
}

static void input_writer_collect_end(void *screen) {
    struct sessions_input_writer *wr = screen;
    sessions_screen_write_collect_end(&wr->sw, &wr->h);
}

static void input_writer_backspace(void *screen) {
    struct sessions_input_writer *wr = screen;
    sessions_screen_write_backspace(&wr->sw, &wr->h);
}

static void input_writer_linefeed(void *screen, bool wrapped, int32_t bg) {
    struct sessions_input_writer *wr = screen;
    sessions_screen_write_linefeed(&wr->sw, &wr->h, wrapped, bg);
}

static void input_writer_carriage_return(void *screen) {
    struct sessions_input_writer *wr = screen;
    sessions_screen_write_carriage_return(&wr->sw, &wr->h);
}

static void input_writer_reverse_index(void *screen, int32_t bg) {
    struct sessions_input_writer *wr = screen;
    sessions_screen_write_reverse_index(&wr->sw, &wr->h, bg);
}

static void input_writer_mode_set(void *screen, uint32_t mode) {
    struct sessions_input_writer *wr = screen;
    sessions_screen_write_mode_set(&wr->sw, &wr->h, mode);
}

static void input_writer_mode_clear(void *screen, uint32_t mode) {
    struct sessions_input_writer *wr = screen;
    sessions_screen_write_mode_clear(&wr->sw, &wr->h, mode);
}

static void input_writer_cursor_move(void *screen, int32_t x, int32_t y, bool origin) {
    struct sessions_input_writer *wr = screen;
    sessions_screen_write_cursor_move(&wr->sw, &wr->h, x, y, origin);
}

static void input_writer_cursor_left(void *screen, uint32_t n) {
    struct sessions_input_writer *wr = screen;
    sessions_screen_write_cursor_left(&wr->sw, &wr->h, n);
}

static void input_writer_cursor_right(void *screen, uint32_t n) {
    struct sessions_input_writer *wr = screen;
    sessions_screen_write_cursor_right(&wr->sw, &wr->h, n);
}

static void input_writer_cursor_up(void *screen, uint32_t n) {
    struct sessions_input_writer *wr = screen;
    sessions_screen_write_cursor_up(&wr->sw, &wr->h, n);
}

static void input_writer_cursor_down(void *screen, uint32_t n) {
    struct sessions_input_writer *wr = screen;
    sessions_screen_write_cursor_down(&wr->sw, &wr->h, n);
}

static void input_writer_reset(void *screen) {
    struct sessions_input_writer *wr = screen;
    sessions_screen_write_reset(&wr->sw, &wr->h);
}

static void input_writer_full_redraw(void *screen) {
    struct sessions_input_writer *wr = screen;
    sessions_screen_write_full_redraw(&wr->sw, &wr->h);
}

static void input_writer_alignment_test(void *screen) {
    struct sessions_input_writer *wr = screen;
    sessions_screen_write_alignment_test(&wr->sw, &wr->h);
}

static void input_writer_line_size(void *screen, uint32_t size) {
    struct sessions_input_writer *wr = screen;
    sessions_screen_write_line_size(&wr->sw, &wr->h, size);
}

static void input_writer_clear_character(void *screen, uint32_t n, int32_t bg) {
    struct sessions_input_writer *wr = screen;
    sessions_screen_write_clear_character(&wr->sw, &wr->h, n, bg);
}

static void input_writer_delete_character(void *screen, uint32_t n, int32_t bg) {
    struct sessions_input_writer *wr = screen;
    sessions_screen_write_delete_character(&wr->sw, &wr->h, n, bg);
}

static void input_writer_insert_character(void *screen, uint32_t n, int32_t bg) {
    struct sessions_input_writer *wr = screen;
    sessions_screen_write_insert_character(&wr->sw, &wr->h, n, bg);
}

static void input_writer_delete_line(void *screen, uint32_t n, int32_t bg) {
    struct sessions_input_writer *wr = screen;
    sessions_screen_write_delete_line(&wr->sw, &wr->h, n, bg);
}

static void input_writer_insert_line(void *screen, uint32_t n, int32_t bg) {
    struct sessions_input_writer *wr = screen;
    sessions_screen_write_insert_line(&wr->sw, &wr->h, n, bg);
}

static void input_writer_scroll_region(void *screen, uint32_t upper, uint32_t lower) {
    struct sessions_input_writer *wr = screen;
    sessions_screen_write_scroll_region(&wr->sw, &wr->h, upper, lower);
}

static void input_writer_scroll_up(void *screen, uint32_t n, int32_t bg) {
    struct sessions_input_writer *wr = screen;
    sessions_screen_write_scroll_up(&wr->sw, &wr->h, n, bg);
}

static void input_writer_scroll_down(void *screen, uint32_t n, int32_t bg) {
    struct sessions_input_writer *wr = screen;
    sessions_screen_write_scroll_down(&wr->sw, &wr->h, n, bg);
}

static void input_writer_clear_end_of_screen(void *screen, int32_t bg) {
    struct sessions_input_writer *wr = screen;
    sessions_screen_write_clear_end_of_screen(&wr->sw, &wr->h, bg);
}

static void input_writer_clear_start_of_screen(void *screen, int32_t bg) {
    struct sessions_input_writer *wr = screen;
    sessions_screen_write_clear_start_of_screen(&wr->sw, &wr->h, bg);
}

static void input_writer_clear_screen(void *screen, int32_t bg) {
    struct sessions_input_writer *wr = screen;
    sessions_screen_write_clear_screen(&wr->sw, &wr->h, bg);
}

static void input_writer_clear_history(void *screen) {
    struct sessions_input_writer *wr = screen;
    sessions_screen_write_clear_history(&wr->sw, &wr->h);
}

static void input_writer_clear_end_of_line(void *screen, int32_t bg) {
    struct sessions_input_writer *wr = screen;
    sessions_screen_write_clear_end_of_line(&wr->sw, &wr->h, bg);
}

static void input_writer_clear_start_of_line(void *screen, int32_t bg) {
    struct sessions_input_writer *wr = screen;
    sessions_screen_write_clear_start_of_line(&wr->sw, &wr->h, bg);
}

static void input_writer_clear_line(void *screen, int32_t bg) {
    struct sessions_input_writer *wr = screen;
    sessions_screen_write_clear_line(&wr->sw, &wr->h, bg);
}

static void input_writer_alternate_on(void *screen, const struct sessions_grid_cell *gc, bool cursor) {
    struct sessions_input_writer *wr = screen;
    sessions_screen_write_alternate_on(&wr->sw, &wr->h, gc, cursor);
}

static void input_writer_alternate_off(void *screen, struct sessions_grid_cell *gc, bool cursor) {
    struct sessions_input_writer *wr = screen;
    sessions_screen_write_alternate_off(&wr->sw, &wr->h, gc, cursor);
}

static void input_writer_start_sync(void *screen) {
    struct sessions_input_writer *wr = screen;
    sessions_screen_write_start_sync(&wr->sw, &wr->h);
}

static void input_writer_stop_sync(void *screen) {
    struct sessions_input_writer *wr = screen;
    sessions_screen_write_stop_sync(&wr->sw, &wr->h);
}

static void input_writer_raw_string(void *screen, str data, bool allow_invisible_panes) {
    struct sessions_input_writer *wr = screen;
    sessions_screen_write_raw_string(&wr->sw, &wr->h, data, allow_invisible_panes);
}

static uint32_t input_writer_cx(void *screen) {
    return input_writer_screen(screen)->cx;
}

static uint32_t input_writer_cy(void *screen) {
    return input_writer_screen(screen)->cy;
}

static void input_writer_set_cx(void *screen, uint32_t x) {
    input_writer_screen(screen)->cx = x;
}

static uint32_t input_writer_size_x(void *screen) {
    return input_writer_screen(screen)->grid.sx;
}

static uint32_t input_writer_size_y(void *screen) {
    return input_writer_screen(screen)->grid.sy;
}

static uint32_t input_writer_mode(void *screen) {
    return input_writer_screen(screen)->mode;
}

static bool input_writer_tab_is_set(void *screen, uint32_t x) {
    const struct sessions_screen *s = input_writer_screen(screen);
    return x < s->ntabs && s->tabs[x];
}

static void input_writer_tab_set(void *screen, uint32_t x) {
    struct sessions_screen *s = input_writer_screen(screen);
    if (x < s->ntabs) {
        s->tabs[x] = true;
    }
}

static void input_writer_tab_clear(void *screen, uint32_t x) {
    struct sessions_screen *s = input_writer_screen(screen);
    if (x < s->ntabs) {
        s->tabs[x] = false;
    }
}

static void input_writer_tab_clear_all(void *screen) {
    struct sessions_screen *s = input_writer_screen(screen);
    for (size_t i = 0; i < s->ntabs && i < s->grid.sx; i++) {
        s->tabs[i] = false;
    }
}

static int32_t input_writer_cursor_style(void *screen) {
    return input_writer_screen(screen)->cstyle;
}

static void input_writer_set_cursor_style(void *screen, int32_t n) {
    struct sessions_screen *s = input_writer_screen(screen);
    sessions_screen_set_cursor_style((uint32_t)n, &s->cstyle, &s->mode);
}

static uint32_t input_writer_hsize(void *screen) {
    return input_writer_screen(screen)->grid.hsize;
}

static void input_writer_cell_at(void *screen, uint32_t x, uint32_t line, struct sessions_grid_cell *gc) {
    sessions_grid_get_cell(&input_writer_screen(screen)->grid, x, line, gc);
}

static void input_writer_line_flags_add(void *screen, uint32_t line, int32_t flags) {
    sessions_grid_get_line(&input_writer_screen(screen)->grid, line)->flags |= flags;
}

static void input_writer_push_title(void *screen) {
    sessions_screen_push_title(input_writer_screen(screen));
}

static void input_writer_pop_title(void *screen) {
    sessions_screen_pop_title(input_writer_screen(screen));
}

static bool input_writer_set_title(void *screen, str title) {
    return sessions_screen_set_title(input_writer_screen(screen), title);
}

static bool input_writer_path(void *screen, str *out) {
    const struct sessions_screen *s = input_writer_screen(screen);
    if (!s->has_path) {
        return false;
    }
    *out = buf_str(&s->path);
    return true;
}

static void input_writer_set_path(void *screen, str path) {
    sessions_screen_set_path(input_writer_screen(screen), path);
}

static int32_t input_writer_cursor_colour(void *screen) {
    return input_writer_screen(screen)->ccolour;
}

static int32_t input_writer_default_cursor_colour(void *screen) {
    return input_writer_screen(screen)->default_ccolour;
}

static void input_writer_set_cursor_colour(void *screen, int32_t colour) {
    sessions_screen_set_cursor_colour(input_writer_screen(screen), colour);
}

static uint32_t input_writer_hyperlink(void *screen, str uri, const str *id) {
    struct sessions_screen *s = input_writer_screen(screen);
    if (s->hyperlinks == nullptr) {
        s->hyperlinks = sessions_hyperlinks_new(s->a);
    }
    return sessions_hyperlinks_put(s->hyperlinks, uri, id == nullptr ? STR("") : *id);
}

const struct sessions_input_screen_ops sessions_input_writer_ops = {
    .collect_add = input_writer_collect_add,
    .collect_end = input_writer_collect_end,
    .backspace = input_writer_backspace,
    .linefeed = input_writer_linefeed,
    .carriage_return = input_writer_carriage_return,
    .reverse_index = input_writer_reverse_index,
    .mode_set = input_writer_mode_set,
    .mode_clear = input_writer_mode_clear,
    .cursor_move = input_writer_cursor_move,
    .cursor_left = input_writer_cursor_left,
    .cursor_right = input_writer_cursor_right,
    .cursor_up = input_writer_cursor_up,
    .cursor_down = input_writer_cursor_down,
    .reset = input_writer_reset,
    .full_redraw = input_writer_full_redraw,
    .alignment_test = input_writer_alignment_test,
    .line_size = input_writer_line_size,
    .clear_character = input_writer_clear_character,
    .delete_character = input_writer_delete_character,
    .insert_character = input_writer_insert_character,
    .delete_line = input_writer_delete_line,
    .insert_line = input_writer_insert_line,
    .scroll_region = input_writer_scroll_region,
    .scroll_up = input_writer_scroll_up,
    .scroll_down = input_writer_scroll_down,
    .clear_end_of_screen = input_writer_clear_end_of_screen,
    .clear_start_of_screen = input_writer_clear_start_of_screen,
    .clear_screen = input_writer_clear_screen,
    .clear_history = input_writer_clear_history,
    .clear_end_of_line = input_writer_clear_end_of_line,
    .clear_start_of_line = input_writer_clear_start_of_line,
    .clear_line = input_writer_clear_line,
    .alternate_on = input_writer_alternate_on,
    .alternate_off = input_writer_alternate_off,
    .start_sync = input_writer_start_sync,
    .stop_sync = input_writer_stop_sync,
    .raw_string = input_writer_raw_string,
    .cx = input_writer_cx,
    .cy = input_writer_cy,
    .set_cx = input_writer_set_cx,
    .size_x = input_writer_size_x,
    .size_y = input_writer_size_y,
    .mode = input_writer_mode,
    .tab_is_set = input_writer_tab_is_set,
    .tab_set = input_writer_tab_set,
    .tab_clear = input_writer_tab_clear,
    .tab_clear_all = input_writer_tab_clear_all,
    .cursor_style = input_writer_cursor_style,
    .set_cursor_style = input_writer_set_cursor_style,
    .hsize = input_writer_hsize,
    .cell_at = input_writer_cell_at,
    .line_flags_add = input_writer_line_flags_add,
    .push_title = input_writer_push_title,
    .pop_title = input_writer_pop_title,
    .set_title = input_writer_set_title,
    .path = input_writer_path,
    .set_path = input_writer_set_path,
    .cursor_colour = input_writer_cursor_colour,
    .default_cursor_colour = input_writer_default_cursor_colour,
    .set_cursor_colour = input_writer_set_cursor_colour,
    .hyperlink = input_writer_hyperlink,
};

// --- The pane's write target --------------------------------------------------------------------

// What the writer writes a pane's base screen for. to_tty is screen-write's ctx->wp: false while a
// mode or a held picture shows, so nothing reaches the terminals (then the write target has no
// ops, a screen written for nobody).
struct input_pane_write {
    struct sessions_core *core;
    uint32_t pane;
};

static struct sessions_pane *input_pane_wp(const struct sessions_core *core, uint32_t pane) {
    struct sessions_pane *wp = sessions_core_pane(core, pane);
    if (wp == nullptr) {
        fault("input: pane %%%u being written is gone", pane);
    }
    return wp;
}

static bool input_pane_write_is_pane(void *self) {
    (void)self;
    return true;
}

static bool input_pane_write_is_active_pane(void *self) {
    struct input_pane_write *pw = self;
    const struct sessions_tab *t = sessions_core_tab(pw->core, input_pane_wp(pw->core, pw->pane)->tab);
    return t != nullptr && t->has_active && t->active == pw->pane;
}

// screen_write_redraw_cb: the pane is drawn whole instead.
static void input_pane_redraw_cb(struct sessions_core *core, const struct sessions_tty_ctx *ctx) {
    if (ctx->target.kind != SESSIONS_CTX_TARGET_PANE) {
        return;
    }
    struct sessions_pane *wp = sessions_core_pane(core, ctx->target.id);
    if (wp != nullptr) {
        wp->flags |= SESSIONS_PANE_REDRAW;
    }
}

// screen_write_set_client_cb: whether a client draws this command for the pane, and where.
static int input_pane_set_client_cb(struct sessions_core *core, struct sessions_tty_ctx *ctx, uint32_t client) {
    if (ctx->target.kind != SESSIONS_CTX_TARGET_PANE) {
        return 0;
    }
    uint32_t p = ctx->target.id;
    struct sessions_pane *wp = sessions_core_pane(core, p);
    if (wp == nullptr) {
        return 0;
    }
    uint32_t t = wp->tab;
    const struct sessions_client *cl = sessions_core_client(core, client);
    if (cl == nullptr) {
        return 0;
    }
    uint32_t sid;
    const struct sessions_session *session = nullptr;
    if (sessions_client_session(cl, &sid)) {
        session = sessions_core_session(core, sid);
    }

    if (ctx->allow_invisible_panes) {
        return session != nullptr && sessions_session_has(core, sid, t) ? 1 : 0;
    }

    uint32_t current;
    if (session == nullptr || !sessions_session_current_tab(session, &current) || current != t) {
        return 0;
    }
    if (wp->layout_cell == SESSIONS_NO_CELL) {
        return 0;
    }
    if ((wp->flags & (SESSIONS_PANE_REDRAW | SESSIONS_PANE_DROP)) != 0) {
        return -1;
    }
    if ((sessions_client_flags(cl) & SESSIONS_CLIENT_REDRAWPANES) != 0) {
        // Redraw is already deferred to redraw another pane: redraw this one then too.
        wp->flags |= SESSIONS_PANE_REDRAW | SESSIONS_PANE_REDRAWSCROLLBAR;
        return -1;
    }

    ctx->bigger = sessions_tty_window_offset(core, client, &ctx->wox, &ctx->woy, &ctx->wsx, &ctx->wsy);
    ctx->xoff = wp->xoff;
    ctx->rxoff = wp->xoff;
    ctx->yoff = wp->yoff;
    ctx->ryoff = wp->yoff;
    int32_t at = sessions_status_at_line(core, client);
    uint32_t lines = sessions_status_line_size(core, client);
    if (at == 0) {
        ctx->yoff += lines;
    }
    return 1;
}

// screen_write_initctx's pane half, then tty_write.
static void input_pane_write_tty(void *self, enum sessions_tty_cmd cmd, struct sessions_tty_ctx *ctx) {
    struct input_pane_write *pw = self;
    ctx->redraw = input_pane_redraw_cb;
    sessions_tty_default_colours(pw->core, pw->pane, &ctx->defaults);
    ctx->target = (struct sessions_ctx_target){.kind = SESSIONS_CTX_TARGET_PANE, .id = pw->pane};
    ctx->set_client = input_pane_set_client_cb;
    sessions_tty_write(pw->core, cmd, ctx);
}

static void input_pane_write_redraw(void *self) {
    struct input_pane_write *pw = self;
    input_pane_wp(pw->core, pw->pane)->flags |= SESSIONS_PANE_REDRAW;
}

static void input_pane_write_redraw_scrollbar(void *self) {
    struct input_pane_write *pw = self;
    input_pane_wp(pw->core, pw->pane)->flags |= SESSIONS_PANE_REDRAWSCROLLBAR;
}

// The tab's 10 ms offset timer (screen_write_offset_timer), which calls tty_update_window_offset.
static void input_pane_write_cursor_moved(void *self) {
    struct input_pane_write *pw = self;
    sessions_objects_arm(pw->core, SESSIONS_TIMER_TAB_OFFSET, input_pane_wp(pw->core, pw->pane)->tab, 10);
}

static bool input_pane_write_scroll_on_clear(void *self) {
    struct input_pane_write *pw = self;
    return sessions_opts_pane_number(pw->core, pw->pane, STR("scroll-on-clear")) != 0;
}

static bool input_pane_write_alternate_screen(void *self) {
    struct input_pane_write *pw = self;
    return sessions_opts_pane_number(pw->core, pw->pane, STR("alternate-screen")) != 0;
}

static void input_pane_write_alternate_changed(void *self) {
    struct input_pane_write *pw = self;
    uint32_t t = input_pane_wp(pw->core, pw->pane)->tab;
    sessions_layout_fix_panes(pw->core, t, nullptr);
    sessions_server_redraw_window_borders(pw->core, t);
}

// A pane's write target's ops, when its writes reach the terminals.
static const struct sessions_write_target_ops input_pane_write_ops = {
    .is_pane = input_pane_write_is_pane,
    .is_active_pane = input_pane_write_is_active_pane,
    .tty = input_pane_write_tty,
    .redraw = input_pane_write_redraw,
    .redraw_scrollbar = input_pane_write_redraw_scrollbar,
    .cursor_moved = input_pane_write_cursor_moved,
    .scroll_on_clear = input_pane_write_scroll_on_clear,
    .alternate_screen = input_pane_write_alternate_screen,
    .alternate_changed = input_pane_write_alternate_changed,
};

// A write target on a screen of the pane's: its own ops when to_tty, none otherwise.
static struct sessions_write_target input_pane_write_target(struct input_pane_write *pw, struct sessions_screen *s,
                                                            bool to_tty) {
    return (struct sessions_write_target){
        .screen = s,
        .ops = to_tty ? &input_pane_write_ops : nullptr,
        .self = pw,
    };
}

// --- The pane's target --------------------------------------------------------------------------

// The parser's target for a pane: the writer on the pane's base screen, and the pane.
struct input_pane_target {
    struct sessions_input_writer wr;
    struct input_pane_write pw;
};

static struct sessions_pane *input_pane_target_wp(void *self) {
    struct input_pane_target *pt = self;
    return input_pane_wp(pt->pw.core, pt->pw.pane);
}

static void input_pane_pixel_size(void *self, uint32_t *x, uint32_t *y) {
    struct input_pane_target *pt = self;
    const struct sessions_tab *t = sessions_core_tab(pt->pw.core, input_pane_target_wp(self)->tab);
    *x = t == nullptr ? 0 : t->xpixel;
    *y = t == nullptr ? 0 : t->ypixel;
}

static void input_pane_sixel(void *self, str data, uint32_t p2, int32_t bg) {
    struct input_pane_target *pt = self;
    uint32_t xpixel;
    uint32_t ypixel;
    input_pane_pixel_size(self, &xpixel, &ypixel);
    struct sessions_sixel_image si;
    if (sessions_sixel_parse(input_pane_target_wp(self)->a, data, p2, xpixel, ypixel, &si)) {
        sessions_screen_write_sixel_image(&pt->wr.sw, &pt->wr.h, si, bg);
    }
}

static bool input_pane_kitty(void *self, str data, struct buf *reply) {
    struct input_pane_target *pt = self;
    uint32_t xpixel;
    uint32_t ypixel;
    input_pane_pixel_size(self, &xpixel, &ypixel);
    return sessions_image_kitty(&input_pane_target_wp(self)->kitty, &pt->wr.sw, &pt->wr.h, xpixel, ypixel, data,
                                reply);
}

void sessions_input_pane_set_clipboard(struct sessions_core *core, uint32_t pane, str flags, str data) {
    struct sessions_pane *wp = input_pane_wp(core, pane);
    struct input_pane_write pw = {.core = core, .pane = pane};
    bool mode_shows = wp->nmodes != 0;
    struct sessions_screen other;
    struct sessions_screen *s = &wp->base;
    if (mode_shows) {
        // A mode's screen holds nothing this write collected; only its size is read.
        const struct sessions_screen *ms = sessions_mode_screen(wp->modes[0]);
        sessions_screen_init(&other, wp->a, ms->grid.sx, ms->grid.sy, 0);
        s = &other;
    }
    struct sessions_write_target h = input_pane_write_target(&pw, s, true);
    struct sessions_screen_write sw;
    sessions_screen_write_start(&sw, &h);
    sessions_screen_write_set_selection(&sw, &h, flags, data);
    sessions_screen_write_stop(&sw, &h);
    if (mode_shows) {
        sessions_screen_drop(&other);
    }
}

// A pane's OSC 52: sessions_input_pane_set_clipboard, then pane-set-clipboard.
static bool input_pane_set_selection(void *self, str flags, str data) {
    struct input_pane_target *pt = self;
    sessions_input_pane_set_clipboard(pt->pw.core, pt->pw.pane, flags, data);
    sessions_notify_pane(pt->pw.core, "pane-set-clipboard", pt->pw.pane);
    return true;
}

static bool input_pane_is_pane(void *self) {
    (void)self;
    return true;
}

static int64_t input_pane_pane_option(void *self, str name) {
    struct input_pane_target *pt = self;
    return sessions_opts_pane_number(pt->pw.core, pt->pw.pane, name);
}

static int64_t input_pane_global_option(void *self, str name) {
    struct input_pane_target *pt = self;
    return sessions_opts_server_number(pt->pw.core, name);
}

// input_reply's write: to the pane's program, if its terminal is open.
static void input_pane_reply(void *self, str bytes) {
    struct input_pane_target *pt = self;
    if (input_pane_target_wp(self)->pty == nullptr) {
        return;
    }
    // input_send_reply's debug line, which win32-placed-images reads.
    sessions_log_debug("input_send_reply: %.*s", (int)bytes.len, bytes.ptr);
    sessions_pane_write(pt->pw.core, pt->pw.pane, bytes);
}

static void input_pane_bell(void *self) {
    struct input_pane_target *pt = self;
    sessions_alerts_queue(pt->pw.core, input_pane_target_wp(self)->tab, SESSIONS_TAB_BELL);
}

static void input_pane_title_changed(void *self) {
    struct input_pane_target *pt = self;
    uint32_t t = input_pane_target_wp(self)->tab;
    sessions_notify_pane(pt->pw.core, "pane-title-changed", pt->pw.pane);
    sessions_server_redraw_window_borders(pt->pw.core, t);
    sessions_server_status_window(pt->pw.core, t);
}

static void input_pane_path_changed(void *self, bool changed) {
    struct input_pane_target *pt = self;
    if (changed) {
        sessions_restore_set_changed(pt->pw.core);
    }
    uint32_t t = input_pane_target_wp(self)->tab;
    sessions_server_redraw_window_borders(pt->pw.core, t);
    sessions_server_status_window(pt->pw.core, t);
}

// input_exit_rename's tab part.
static void input_pane_rename_tab(void *self, const str *name) {
    struct input_pane_target *pt = self;
    struct sessions_core *core = pt->pw.core;
    uint32_t t = input_pane_target_wp(self)->tab;
    if (name == nullptr) {
        struct sessions_place place = {.kind = SESSIONS_PLACE_TAB, .id = t};
        if (sessions_opts_has_own(core, place, STR("automatic-rename"))) {
            struct error err;
            (void)sessions_options_remove_or_default(core, place, STR("automatic-rename"), nullptr, &err);
        }
        if (sessions_opts_tab_number(core, t, STR("automatic-rename")) == 0) {
            sessions_tab_set_name(core, t, STR(""));
        }
    } else {
        sessions_opts_set_tab_number(core, t, STR("automatic-rename"), 0);
        sessions_tab_set_name(core, t, *name);
    }
    sessions_server_redraw_window_borders(core, t);
    sessions_server_status_window(core, t);
}

static bool input_pane_has_palette(void *self) {
    (void)self;
    return true;
}

static int32_t input_pane_palette_get(void *self, int32_t n) {
    return sessions_colour_palette_get(&input_pane_target_wp(self)->palette, n);
}

static bool input_pane_palette_set(void *self, int32_t n, int32_t colour) {
    return sessions_colour_palette_set(&input_pane_target_wp(self)->palette, n, colour);
}

static void input_pane_palette_clear(void *self) {
    sessions_colour_palette_clear(&input_pane_target_wp(self)->palette);
}

static void input_pane_palette_set_fg(void *self, int32_t colour) {
    input_pane_target_wp(self)->palette.fg = colour;
}

static void input_pane_palette_set_bg(void *self, int32_t colour) {
    input_pane_target_wp(self)->palette.bg = colour;
}

static void input_pane_flags_set(void *self, uint32_t flags) {
    input_pane_target_wp(self)->flags |= flags;
}

static void input_pane_flags_clear(void *self, uint32_t flags) {
    input_pane_target_wp(self)->flags &= ~flags;
}

static enum sessions_theme input_pane_theme(void *self) {
    struct input_pane_target *pt = self;
    return sessions_pane_get_theme(pt->pw.core, &pt->pw.pane);
}

static void input_pane_set_last_theme(void *self, enum sessions_theme theme) {
    input_pane_target_wp(self)->last_theme = theme;
}

static int32_t input_pane_fg_control_client(void *self) {
    struct input_pane_target *pt = self;
    return sessions_pane_get_fg_control_client(pt->pw.core, pt->pw.pane);
}

static int32_t input_pane_default_fg(void *self) {
    struct input_pane_target *pt = self;
    struct sessions_grid_cell gc;
    sessions_tty_default_colours_now(pt->pw.core, pt->pw.pane, &gc);
    return gc.fg;
}

static int32_t input_pane_pane_fg(void *self) {
    struct input_pane_target *pt = self;
    return sessions_pane_get_fg(pt->pw.core, pt->pw.pane);
}

static int32_t input_pane_pane_bg(void *self) {
    struct input_pane_target *pt = self;
    return sessions_pane_get_bg(pt->pw.core, pt->pw.pane);
}

static void input_pane_paste_add(void *self, str data) {
    struct input_pane_target *pt = self;
    sessions_paste_add(pt->pw.core, nullptr, data);
}

static bool input_pane_paste_top(void *self, struct buf *out) {
    struct input_pane_target *pt = self;
    const struct sessions_paste_buffer *pb = sessions_paste_top(pt->pw.core->buffers);
    if (pb == nullptr) {
        return false;
    }
    buf_put(out, buf_str(&pb->data));
    return true;
}

// EVENT_PANE_MESSAGE: true once a listener takes it.
static bool input_pane_message(void *self, str data) {
    struct input_pane_target *pt = self;
    struct sessions_core *core = pt->pw.core;
    for (size_t i = 0; i < core->registry->pane_messages.len; i++) {
        if (core->registry->pane_messages.items[i](core, pt->pw.pane, data)) {
            return true;
        }
    }
    return false;
}

static str input_pane_version(void *self) {
    (void)self;
    return sessions_version();
}

// input_add_request's choice: of the attached clients whose session has the pane's tab and whose
// terminal has started, the most recently active (the first of equals).
static bool input_pane_request_client(void *self, uint32_t *client) {
    struct input_pane_target *pt = self;
    const struct sessions_core *core = pt->pw.core;
    uint32_t t = input_pane_target_wp(self)->tab;
    bool found = false;
    int64_t best = 0;
    for (size_t i = 0; i < sessions_map_count(&core->clients); i++) {
        const struct sessions_core_client_entry *e = sessions_map_at(&core->clients, i);
        const struct sessions_client *c = e->client;
        if ((sessions_client_flags(c) & SESSIONS_CLIENT_UNATTACHEDFLAGS) != 0) {
            continue;
        }
        uint32_t sid;
        if (!sessions_client_session(c, &sid) || sessions_core_session(core, sid) == nullptr) {
            continue;
        }
        if (!sessions_session_has(core, sid, t)) {
            continue;
        }
        if (!sessions_client_tty_started(c)) {
            continue;
        }
        int64_t activity = sessions_client_sort_key(c).activity;
        if (!found || activity > best) {
            found = true;
            best = activity;
            *client = e->id;
        }
    }
    return found;
}

// A window client's palette, -1 for unknown: stated difference until the window's backend answers,
// so a program's OSC 4 query is asked of its terminal.
static bool input_pane_client_palette(void *self, uint32_t client, int32_t index, int32_t *colour) {
    (void)self;
    (void)client;
    (void)index;
    (void)colour;
    return false;
}

static void input_pane_client_query_palette(void *self, uint32_t client, int32_t index) {
    struct input_pane_target *pt = self;
    sessions_tty_query_palette(pt->pw.core, client, index);
}

static void input_pane_client_query_clipboard(void *self, uint32_t client) {
    struct input_pane_target *pt = self;
    sessions_tty_query_clipboard(pt->pw.core, client);
}

static uint64_t input_pane_now_ms(void *self) {
    (void)self;
    return platform_timer_ms();
}

static const struct sessions_input_target_ops input_pane_target_ops = {
    .sixel = input_pane_sixel,
    .kitty = input_pane_kitty,
    .set_selection = input_pane_set_selection,
    .is_pane = input_pane_is_pane,
    .pane_option = input_pane_pane_option,
    .global_option = input_pane_global_option,
    .reply = input_pane_reply,
    .bell = input_pane_bell,
    .title_changed = input_pane_title_changed,
    .path_changed = input_pane_path_changed,
    .rename_tab = input_pane_rename_tab,
    .has_palette = input_pane_has_palette,
    .palette_get = input_pane_palette_get,
    .palette_set = input_pane_palette_set,
    .palette_clear = input_pane_palette_clear,
    .palette_set_fg = input_pane_palette_set_fg,
    .palette_set_bg = input_pane_palette_set_bg,
    .pane_flags_set = input_pane_flags_set,
    .pane_flags_clear = input_pane_flags_clear,
    .theme = input_pane_theme,
    .set_last_theme = input_pane_set_last_theme,
    .pixel_size = input_pane_pixel_size,
    .fg_control_client = input_pane_fg_control_client,
    .default_fg = input_pane_default_fg,
    .pane_fg = input_pane_pane_fg,
    .pane_bg = input_pane_pane_bg,
    .paste_add = input_pane_paste_add,
    .paste_top = input_pane_paste_top,
    .pane_message = input_pane_message,
    .version = input_pane_version,
    .request_client = input_pane_request_client,
    .client_palette = input_pane_client_palette,
    .client_query_palette = input_pane_client_query_palette,
    .client_query_clipboard = input_pane_client_query_clipboard,
    .now_ms = input_pane_now_ms,
};

// --- The pane's parser --------------------------------------------------------------------------

// What runs with a pane's parser and its target.
enum input_pane_job : uint8_t {
    INPUT_PANE_JOB_PARSE,
    INPUT_PANE_JOB_RESET,
    INPUT_PANE_JOB_TIMER,
    INPUT_PANE_JOB_ANSWER,
};

struct input_pane_args {
    enum input_pane_job job;
    str data;
    bool clear;
    uint64_t seq;
    const struct sessions_input_reply *reply;
};

// Runs a job with the pane's parser and its target, the parser put back after (unless the pane
// went meanwhile, when it is freed). Nothing when the pane or its parser is gone.
static void input_pane_with(struct sessions_core *core, uint32_t pane, bool to_tty,
                            const struct input_pane_args *args) {
    struct sessions_pane *wp = sessions_core_pane(core, pane);
    if (wp == nullptr || wp->input == nullptr) {
        return;
    }
    struct sessions_input_parser *ictx = wp->input;
    struct allocator *a = wp->a;
    wp->input = nullptr;

    struct input_pane_target pt = {.pw = {.core = core, .pane = pane}};
    pt.wr.h = input_pane_write_target(&pt.pw, &wp->base, to_tty);
    sessions_screen_write_start(&pt.wr.sw, &pt.wr.h);
    struct sessions_input_target t = {
        .screen_ops = &sessions_input_writer_ops,
        .screen = &pt.wr,
        .ops = &input_pane_target_ops,
        .self = &pt,
    };

    switch (args->job) {
    case INPUT_PANE_JOB_PARSE:
        sessions_input_parse_into(ictx, &t, args->data);
        break;
    case INPUT_PANE_JOB_RESET:
        sessions_input_reset(ictx, &t, args->clear);
        break;
    case INPUT_PANE_JOB_TIMER:
        sessions_input_timer(ictx, &t);
        break;
    case INPUT_PANE_JOB_ANSWER:
        sessions_input_answer(ictx, &t, args->seq, args->reply);
        break;
    }

    sessions_screen_write_stop(&pt.wr.sw, &pt.wr.h);
    wp = sessions_core_pane(core, pane);
    if (wp != nullptr) {
        wp->input = ictx;
    } else {
        sessions_input_parser_free(a, ictx);
    }
}

// Whether the pane's own writes reach the terminals: no mode and no held picture over it.
static bool input_pane_shows_base(const struct sessions_core *core, uint32_t pane) {
    const struct sessions_pane *wp = sessions_core_pane(core, pane);
    return wp != nullptr && wp->nmodes == 0 && wp->held == nullptr;
}

struct sessions_input_parser *sessions_input_parser_new(struct sessions_core *core, uint32_t pane) {
    const struct sessions_pane *wp = sessions_core_pane(core, pane);
    struct allocator *a = wp != nullptr ? wp->a : core->a;
    struct sessions_input_parser *p = ALLOC(a, struct sessions_input_parser, 1);
    sessions_input_parser_init(p, a);
    return p;
}

void sessions_input_parser_free(struct allocator *a, struct sessions_input_parser *parser) {
    if (parser == nullptr) {
        return;
    }
    sessions_input_parser_drop(parser);
    ALLOC_DROP(a, parser, 1);
}

void sessions_input_parse(struct sessions_core *core, uint32_t pane, str data) {
    if (data.len == 0) {
        return;
    }
    struct sessions_pane *wp = sessions_core_pane(core, pane);
    if (wp == nullptr) {
        return;
    }
    sessions_tab_update_activity(core, wp->tab);
    wp = sessions_core_pane(core, pane);
    if (wp == nullptr) {
        return;
    }
    wp->flags |= SESSIONS_PANE_CHANGED;
    // Flag new input while in a mode.
    if (wp->nmodes != 0) {
        wp->flags |= SESSIONS_PANE_UNSEENCHANGES;
    }
    // No pane for the writer while a mode or a held picture shows: the terminals aren't drawn.
    bool to_tty = input_pane_shows_base(core, pane);
    input_pane_with(core, pane, to_tty, &(struct input_pane_args){.job = INPUT_PANE_JOB_PARSE, .data = data});
    sessions_pane_release_drawn(core, pane);
    sessions_new_tab_draw_check(core, pane);
}

void sessions_input_pane_draw(struct sessions_core *core, uint32_t pane, const struct lang_draw *draw) {
    struct sessions_pane *wp = sessions_core_pane(core, pane);
    if (wp == nullptr) {
        return;
    }
    sessions_tab_update_activity(core, wp->tab);
    wp = sessions_core_pane(core, pane);
    if (wp == nullptr) {
        return;
    }
    wp->flags |= SESSIONS_PANE_CHANGED;
    if (wp->nmodes != 0) {
        wp->flags |= SESSIONS_PANE_UNSEENCHANGES;
    }
    bool to_tty = input_pane_shows_base(core, pane);
    struct input_pane_write pw = {.core = core, .pane = pane};
    struct sessions_write_target h = input_pane_write_target(&pw, &wp->base, to_tty);
    struct sessions_screen_write sw;
    sessions_screen_write_start(&sw, &h);
    sessions_typed_draw(&sw, &h, draw, sessions_native_place, wp);
    sessions_screen_write_stop(&sw, &h);
    sessions_pane_release_drawn(core, pane);
    sessions_new_tab_draw_check(core, pane);
}

void sessions_input_pane_drop_image(struct sessions_core *core, uint32_t pane, uint32_t id) {
    struct sessions_pane *wp = sessions_core_pane(core, pane);
    if (wp == nullptr) {
        return;
    }
    bool to_tty = input_pane_shows_base(core, pane);
    struct input_pane_write pw = {.core = core, .pane = pane};
    struct sessions_write_target h = input_pane_write_target(&pw, &wp->base, to_tty);
    struct sessions_screen_write sw;
    sessions_screen_write_start(&sw, &h);
    sessions_screen_write_delete_images(&sw, &h, false, id);
    sessions_screen_write_stop(&sw, &h);
}

void sessions_input_pane_title(struct sessions_core *core, uint32_t pane, str title) {
    struct sessions_pane *wp = sessions_core_pane(core, pane);
    if (wp == nullptr || !sessions_screen_set_title(&wp->base, title)) {
        return;
    }
    uint32_t t = wp->tab;
    sessions_notify_pane(core, "pane-title-changed", pane);
    sessions_server_redraw_window_borders(core, t);
    sessions_server_status_window(core, t);
}

void sessions_input_reset_pane(struct sessions_core *core, uint32_t pane, bool clear) {
    bool to_tty = input_pane_shows_base(core, pane);
    input_pane_with(core, pane, to_tty, &(struct input_pane_args){.job = INPUT_PANE_JOB_RESET, .clear = clear});
}

void sessions_input_timer_pane(struct sessions_core *core, uint32_t pane) {
    bool to_tty = input_pane_shows_base(core, pane);
    input_pane_with(core, pane, to_tty, &(struct input_pane_args){.job = INPUT_PANE_JOB_TIMER});
}

bool sessions_input_client_has_requests(const struct sessions_core *core, uint32_t client) {
    for (size_t i = 0; i < sessions_map_count(&core->panes); i++) {
        const struct sessions_core_pane_entry *e = sessions_map_at(&core->panes, i);
        if (e->pane->input != nullptr && sessions_input_has_client_requests(e->pane->input, client)) {
            return true;
        }
    }
    return false;
}

// The panes with parsers, in the panes' order, and their parsers (into arrays from core->a, n
// long).
static size_t input_pane_parsers(const struct sessions_core *core, uint32_t **panes,
                                 struct sessions_input_parser ***parsers) {
    size_t total = sessions_map_count(&core->panes);
    size_t n = 0;
    for (size_t i = 0; i < total; i++) {
        const struct sessions_core_pane_entry *e = sessions_map_at(&core->panes, i);
        if (e->pane->input != nullptr) {
            n++;
        }
    }
    *panes = nullptr;
    *parsers = nullptr;
    if (n == 0) {
        return 0;
    }
    *panes = ALLOC(core->a, uint32_t, n);
    *parsers = ALLOC(core->a, struct sessions_input_parser *, n);
    size_t k = 0;
    for (size_t i = 0; i < total; i++) {
        const struct sessions_core_pane_entry *e = sessions_map_at(&core->panes, i);
        if (e->pane->input != nullptr) {
            (*panes)[k] = e->id;
            (*parsers)[k] = e->pane->input;
            k++;
        }
    }
    return n;
}

void sessions_input_cancel_requests(struct sessions_core *core, uint32_t client) {
    uint32_t *panes;
    struct sessions_input_parser **parsers;
    size_t n = input_pane_parsers(core, &panes, &parsers);
    if (n == 0) {
        return;
    }
    sessions_input_request_cancel(parsers, n, client);
    ALLOC_DROP(core->a, panes, n);
    ALLOC_DROP(core->a, parsers, n);
}

void sessions_input_pane_request_reply(struct sessions_core *core, uint32_t client,
                                       const struct sessions_input_reply *reply) {
    uint32_t *panes;
    struct sessions_input_parser **parsers;
    size_t n = input_pane_parsers(core, &panes, &parsers);
    if (n == 0) {
        return;
    }
    size_t i;
    uint64_t seq;
    bool found = sessions_input_request_reply(parsers, n, client, reply, &i, &seq);
    uint32_t pane = found ? panes[i] : 0;
    ALLOC_DROP(core->a, panes, n);
    ALLOC_DROP(core->a, parsers, n);
    if (!found) {
        return;
    }
    bool to_tty = input_pane_shows_base(core, pane);
    input_pane_with(core, pane, to_tty,
                    &(struct input_pane_args){.job = INPUT_PANE_JOB_ANSWER, .seq = seq, .reply = reply});
}

// The key encoding's view of the world: the server's options, and a Unicode key's bytes.
static int64_t input_pane_key_global_option(void *self, str name) {
    return sessions_opts_server_number(self, name);
}

static void input_pane_key_unicode_bytes(void *self, uint32_t uc, struct buf *out) {
    (void)self;
    struct sessions_utf8_data ud = sessions_utf8_to_data(uc);
    buf_put(out, sessions_utf8_bytes(&ud));
}

STATUS enum status sessions_input_key_pane(struct sessions_core *core, uint32_t pane, platform_key_code key,
                                           const struct sessions_mouse *mouse) {
    const struct sessions_pane *wp = sessions_core_pane(core, pane);
    if (wp == nullptr) {
        return status_ok;
    }
    uint32_t mode = wp->nmodes != 0 ? sessions_mode_screen(wp->modes[0])->mode : wp->base.mode;

    struct buf out;
    buf_init(&out, core->a);
    enum status r = status_ok;
    if (platform_key_is_mouse(key)) {
        if (mouse == nullptr || !mouse->has_pane || mouse->pane != pane) {
            buf_drop(&out);
            return status_ok;
        }
        uint32_t x = 0;
        uint32_t y = 0;
        bool at = sessions_mouse_at(core, pane, mouse, false, &x, &y);
        bool visible = at && sessions_pane_visible(core, pane);
        if (!sessions_input_key_mouse(mode, mouse, at, x, y, visible, &out)) {
            buf_drop(&out);
            return status_ok;
        }
        // A native pane's program gets the click its mouse mode asked for typed, not the bytes.
        if (wp->native) {
            buf_drop(&out);
            sessions_native_mouse(core, pane, mouse, x, y);
            return status_ok;
        }
    } else if (wp->native) {
        sessions_native_key(core, pane, key);
    } else {
        struct sessions_input_key_env env = {
            .global_option = input_pane_key_global_option,
            .unicode_bytes = input_pane_key_unicode_bytes,
            .self = core,
        };
        r = sessions_input_key(mode, &env, &out, key);
    }
    if (out.len != 0) {
        sessions_pane_write(core, pane, buf_str(&out));
    }
    buf_drop(&out);
    return r;
}

void sessions_input_pane_puts_bottom(struct sessions_core *core, uint32_t pane, str text) {
    struct sessions_pane *wp = sessions_core_pane(core, pane);
    if (wp == nullptr) {
        return;
    }
    uint32_t sy = wp->base.grid.sy;
    // Its terminals see it only while nothing (a mode, a held picture) is over it.
    bool to_tty = wp->nmodes == 0 && wp->held == nullptr;
    struct input_pane_write pw = {.core = core, .pane = pane};
    struct sessions_write_target h = input_pane_write_target(&pw, &wp->base, to_tty);
    struct sessions_screen_write sw;
    sessions_screen_write_start(&sw, &h);
    sessions_screen_write_cursor_move(&sw, &h, 0, (int32_t)sy - 1, false);
    sessions_screen_write_puts(&sw, &h, &sessions_grid_default_cell, text);
    sessions_screen_write_stop(&sw, &h);
}

// Row y for the dead message, or the last row scrolled up one when y is past it.
static void input_pane_dead_row(struct sessions_screen_write *sw, struct sessions_write_target *h, uint32_t y,
                                uint32_t sy) {
    if (y < sy) {
        sessions_screen_write_cursor_move(sw, h, 0, (int32_t)y, false);
    } else {
        sessions_screen_write_cursor_move(sw, h, 0, (int32_t)sy - 1, false);
        sessions_screen_write_linefeed(sw, h, true, 8);
    }
}

void sessions_input_pane_draw_dead(struct sessions_core *core, uint32_t pane, str text, const str *then) {
    struct sessions_pane *wp = sessions_core_pane(core, pane);
    if (wp == nullptr) {
        return;
    }
    uint32_t sx = wp->base.grid.sx;
    uint32_t sy = wp->base.grid.sy;
    uint32_t hsize = wp->base.grid.hsize;
    uint32_t *lengths = ALLOC_ZEROED(core->a, uint32_t, sy == 0 ? 1 : sy);
    for (uint32_t i = 0; i < sy; i++) {
        lengths[i] = sessions_grid_line_length(&wp->base.grid, hsize + i);
    }
    uint32_t y = sessions_server_dead_line(lengths, sy);
    ALLOC_DROP(core->a, lengths, sy == 0 ? 1 : sy);
    bool to_tty = wp->nmodes == 0 && wp->held == nullptr;
    struct input_pane_write pw = {.core = core, .pane = pane};
    struct sessions_write_target h = input_pane_write_target(&pw, &wp->base, to_tty);
    struct sessions_screen_write sw;
    sessions_screen_write_start(&sw, &h);
    sessions_screen_write_scroll_region(&sw, &h, 0, sy - 1);
    input_pane_dead_row(&sw, &h, y, sy);
    sessions_format_draw_text(core->a, &sw, &h, &sessions_grid_default_cell, sx, text, nullptr);
    if (then != nullptr) {
        input_pane_dead_row(&sw, &h, y + 1, sy);
        sessions_format_draw_text(core->a, &sw, &h, &sessions_grid_default_cell, sx, *then, nullptr);
    }
    sessions_screen_write_stop(&sw, &h);
}
