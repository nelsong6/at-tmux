// A client's terminal from open to close (tty.h; the Rust's tty/life.rs; tty.c's other half):
// opening, starting and stopping it on the window's backend, the window's clipboard asked, its
// drawing dropped while it can't keep up, the tab's offset when it is bigger than the terminal, a
// pane's default colours, and its timers.
//
// From tmux's tty.c:
// Copyright (c) 2007 Nicholas Marriott <nicholas.marriott@gmail.com>
// ISC licence: see COPYING.
#include "sessions/tty.h"

#include "sessions/client.h"
#include "sessions/core.h"
#include "sessions/format.h"
#include "sessions/format_time.h"
#include "sessions/options.h"
#include "sessions/pane.h"
#include "sessions/paste.h"
#include "sessions/registry.h"
#include "vt/screen.h"
#include "sessions/server.h"
#include "sessions/session.h"
#include "sessions/style.h"
#include "sessions/tab.h"
#include "sessions/ui.h"

static struct sessions_tty *tty_life_of(const struct sessions_core *core, uint32_t client) {
    struct sessions_client *c = sessions_core_client(core, client);
    return c == nullptr ? nullptr : c->tty;
}

enum status sessions_tty_open(struct sessions_core *core, uint32_t client, struct error *err) {
    struct sessions_client *c = sessions_core_client(core, client);
    if (c == nullptr || c->tty == nullptr) {
        error_set(err, "no client");
        return status_failed;
    }
    struct sessions_tty *t = c->tty;
    t->flags |= SESSIONS_TTYF_OPENED;
    t->flags &= ~(SESSIONS_TTYF_NOCURSOR | SESSIONS_TTYF_FREEZE | SESSIONS_TTYF_BLOCK);
    sessions_tty_start_tty(core, client);
    return status_ok;
}

// Starts the terminal (tty_start_tty): the core begins it (draw_terminal_begin: started, its model
// invalidated), then the window's backend starts on it (tty_cells_start).
void sessions_tty_start_tty(struct sessions_core *core, uint32_t client) {
    struct sessions_client *c = sessions_core_client(core, client);
    if (c == nullptr || c->tty == nullptr) {
        return;
    }
    c->mouse.drag_flag = 0;
    c->mouse.drag_update = nullptr;
    c->mouse.drag_release = nullptr;
    c->tty->flags |= SESSIONS_TTYF_STARTED;
    sessions_tty_invalidate(core, client);
    struct sessions_ttyw w;
    struct sessions_draw_terminal dt;
    if (sessions_ttyw_get(core, client, &w) && sessions_ttyw_draw_begin(&w, &dt)) {
        w.tty->backend.ops->start(w.tty->backend.data, &dt);
        sessions_ttyw_draw_end(&w, &dt);
    }
}

// Stops the terminal (tty_stop_tty): its timers ended and the window's backend stopped, with the
// model as it was while started (STARTED is off now, as the C's).
void sessions_tty_stop_tty(struct sessions_core *core, uint32_t client) {
    struct sessions_tty *t = tty_life_of(core, client);
    if (t == nullptr || (t->flags & SESSIONS_TTYF_STARTED) == 0) {
        return;
    }
    t->flags &= ~(SESSIONS_TTYF_STARTED | SESSIONS_TTYF_BLOCK);
    sessions_tty_timer_del(core, client, SESSIONS_TIMER_TTY_CLIPBOARD);
    sessions_tty_timer_del(core, client, SESSIONS_TIMER_TTY_BLOCK);
    struct sessions_ttyw w;
    struct sessions_draw_terminal dt;
    if (sessions_ttyw_get(core, client, &w) && sessions_ttyw_draw_begin(&w, &dt)) {
        w.tty->backend.ops->stop(w.tty->backend.data, &dt);
        sessions_ttyw_draw_end(&w, &dt);
    }
}

// Closes the terminal (tty_close): stopped, and the dialect told.
void sessions_tty_close(struct sessions_core *core, uint32_t client) {
    sessions_tty_stop_tty(core, client);
    struct sessions_tty *t = tty_life_of(core, client);
    if (t == nullptr || (t->flags & SESSIONS_TTYF_OPENED) == 0) {
        return;
    }
    t->flags &= ~SESSIONS_TTYF_OPENED;
    const struct sessions_terminal_dialect *d = core->registry->dialect;
    if (d != nullptr) {
        d->reset(core, client);
    }
}

// Frees it (tty_free): closed, its backend dropped.
void sessions_tty_free(struct sessions_core *core, uint32_t client) {
    sessions_tty_close(core, client);
    struct sessions_tty *t = tty_life_of(core, client);
    if (t == nullptr) {
        return;
    }
    if (t->backend.ops != nullptr && t->backend.ops->free != nullptr) {
        t->backend.ops->free(t->backend.data);
    }
    t->backend = (struct sessions_draw_backend){0};
    if (t->line_sizes != nullptr) {
        ALLOC_DROP(t->a, t->line_sizes, t->line_sizes_len == 0 ? 1 : t->line_sizes_len);
        t->line_sizes = nullptr;
        t->line_sizes_len = 0;
    }
}

static void tty_life_taps_discarded(struct sessions_core *core, uint32_t client, size_t n) {
    const struct sessions_registry *r = core->registry;
    for (size_t i = 0; i < r->draw_taps.len; i++) {
        if (r->draw_taps.items[i].discarded != nullptr) {
            r->draw_taps.items[i].discarded(core, client, n);
        }
    }
}

// The clients as they are now: a callback may change the map. Freed by the caller from core->a.
static uint32_t *tty_life_client_ids(const struct sessions_core *core, size_t *n) {
    *n = core->clients.len;
    if (*n == 0) {
        return nullptr;
    }
    uint32_t *ids = ALLOC(core->a, uint32_t, *n);
    for (size_t k = 0; k < *n; k++) {
        ids[k] = ((const struct sessions_core_client_entry *)vt_map_at(&core->clients, k))->id;
    }
    return ids;
}

// The block timer (tty_timer_callback): the client is drawn again whole; the block ends once little
// enough was dropped meanwhile.
static void tty_life_block_timer(struct sessions_core *core, uint32_t client) {
    struct sessions_client *c = sessions_core_client(core, client);
    if (c == nullptr || c->tty == nullptr) {
        return;
    }
    size_t discarded = c->tty->discarded;
    sessions_log_debug("%.*s: %zu discarded", (int)c->name.len, c->name.ptr, discarded);
    c->flags |= SESSIONS_CLIENT_ALLREDRAWFLAGS;
    c->tty->client_discarded += discarded;
    size_t stop = 1 + ((size_t)c->tty->sx * c->tty->sy / 8);
    tty_life_taps_discarded(core, client, discarded);
    struct sessions_tty *t = tty_life_of(core, client);
    if (t == nullptr) {
        return;
    }
    if (discarded < stop) {
        t->flags &= ~SESSIONS_TTYF_BLOCK;
        sessions_tty_invalidate(core, client);
        return;
    }
    t->discarded = 0;
    sessions_tty_timer_add(core, client, SESSIONS_TIMER_TTY_BLOCK, SESSIONS_TTY_BLOCK_INTERVAL / 1000);
}

// The clipboard query's wait ran out (tty_clipboard_query_callback).
static void tty_life_clipboard_timer(struct sessions_core *core, uint32_t client) {
    struct sessions_tty *t = tty_life_of(core, client);
    if (t != nullptr) {
        t->flags &= ~SESSIONS_TTYF_OSC52QUERY;
    }
}

void sessions_tty_clipboard_query(struct sessions_core *core, uint32_t client) {
    struct sessions_tty *t = tty_life_of(core, client);
    if (t == nullptr || (t->flags & SESSIONS_TTYF_STARTED) == 0 || (t->flags & SESSIONS_TTYF_OSC52QUERY) != 0) {
        return;
    }
    struct sessions_ttyw w;
    if (sessions_ttyw_get(core, client, &w)) {
        sessions_ttyw_putcode_ss(&w, SESSIONS_TTYC_MS, STR(""), STR("?"));
        t->flags |= SESSIONS_TTYF_OSC52QUERY;
    }
    sessions_tty_timer_add(core, client, SESSIONS_TIMER_TTY_CLIPBOARD, (uint64_t)SESSIONS_TTY_QUERY_TIMEOUT * 1000);
}

// One of the terminal's timers fired (kinds 0x70 to 0x7f); n is the client.
void sessions_tty_timer(struct sessions_core *core, uint8_t kind, uint32_t n) {
    if (kind == SESSIONS_TIMER_TTY_CLIPBOARD) {
        tty_life_clipboard_timer(core, n);
    } else if (kind == SESSIONS_TIMER_TTY_BLOCK) {
        tty_life_block_timer(core, n);
    }
}

// --- The tab's offset in a terminal smaller than it -------------------------------------------------

static bool tty_life_current_tab(const struct sessions_core *core, const struct sessions_client *c, uint32_t *tab) {
    if (!c->has_session) {
        return false;
    }
    const struct sessions_session *s = sessions_core_session(core, c->session);
    return s != nullptr && sessions_session_current_tab(s, tab);
}

// The offset and size the tab is drawn at, and whether it is bigger (tty_window_offset).
bool sessions_tty_window_offset(const struct sessions_core *core, uint32_t client, uint32_t *ox, uint32_t *oy,
                                uint32_t *sx, uint32_t *sy) {
    const struct sessions_tty *t = tty_life_of(core, client);
    *ox = t == nullptr ? 0 : t->oox;
    *oy = t == nullptr ? 0 : t->ooy;
    *sx = t == nullptr ? 0 : t->osx;
    *sy = t == nullptr ? 0 : t->osy;
    return t != nullptr && t->oflag;
}

struct tty_life_offset {
    bool oflag;
    uint32_t ox;
    uint32_t oy;
    uint32_t sx;
    uint32_t sy;
};

// Where the view goes around a cursor at cx,cy in a tab wsx wide, the view vx wide.
static uint32_t tty_life_around(uint32_t cx, uint32_t vx, uint32_t wsx) {
    if (cx < vx) {
        return 0;
    }
    if (cx > wsx - vx) {
        return wsx - vx;
    }
    return cx - (vx / 2);
}

// Works the offset out (tty_window_offset1): panned where the client panned, else around the active
// pane's cursor. False when there is none to work out.
static bool tty_life_offset1(struct sessions_core *core, uint32_t client, struct tty_life_offset *out) {
    struct sessions_client *c = sessions_core_client(core, client);
    uint32_t wid;
    if (c == nullptr || c->tty == nullptr || !tty_life_current_tab(core, c, &wid)) {
        return false;
    }
    const struct sessions_tab *tab = sessions_core_tab(core, wid);
    if (tab == nullptr) {
        return false;
    }
    uint32_t wsx = tab->sx;
    uint32_t wsy = tab->sy;
    uint32_t lines = sessions_status_line_size(core, client);
    uint32_t wp;
    bool has_wp = sessions_client_get_pane(core, client, &wp);
    struct sessions_tty *t = c->tty;

    if (t->sx >= wsx && t->sy - lines >= wsy) {
        t->has_pan_tab = false;
        *out = (struct tty_life_offset){.sx = wsx, .sy = wsy};
        return true;
    }
    uint32_t vx = t->sx;
    uint32_t vy = t->sy - lines;

    if (t->has_pan_tab && t->pan_tab == wid) {
        if (vx >= wsx) {
            t->pan_ox = 0;
        } else if (t->pan_ox + vx > wsx) {
            t->pan_ox = wsx - vx;
        }
        if (vy >= wsy) {
            t->pan_oy = 0;
        } else if (t->pan_oy + vy > wsy) {
            t->pan_oy = wsy - vy;
        }
        *out = (struct tty_life_offset){.oflag = true, .ox = t->pan_ox, .oy = t->pan_oy, .sx = vx, .sy = vy};
        return true;
    }

    *out = (struct tty_life_offset){.oflag = true, .sx = vx, .sy = vy};
    const struct sessions_pane *p = has_wp ? sessions_core_pane(core, wp) : nullptr;
    const struct vt_screen *s =
        p == nullptr ? nullptr : sessions_tty_src_get(core, (struct sessions_tty_src){.pane = wp});
    if (s != nullptr && (s->mode & VT_MODE_CURSOR) != 0) {
        out->ox = tty_life_around(p->xoff + s->cx, vx, wsx);
        out->oy = tty_life_around(p->yoff + s->cy, vy, wsy);
    }
    t->has_pan_tab = false;
    return true;
}

// Keeps a client's tab offset, redrawing it when it changes (tty_update_client_offset).
void sessions_tty_update_client_offset(struct sessions_core *core, uint32_t client) {
    struct sessions_client *c = sessions_core_client(core, client);
    if (c == nullptr || (c->flags & SESSIONS_CLIENT_TERMINAL) == 0) {
        return;
    }
    struct tty_life_offset o;
    if (!tty_life_offset1(core, client, &o)) {
        return;
    }
    struct sessions_tty *t = c->tty;
    t->oflag = o.oflag;
    if (o.ox == t->oox && o.oy == t->ooy && o.sx == t->osx && o.sy == t->osy) {
        return;
    }
    sessions_log_debug("tty_update_client_offset: %.*s offset has changed (%u,%u %ux%u -> %u,%u %ux%u)",
                       (int)c->name.len, c->name.ptr, t->oox, t->ooy, t->osx, t->osy, o.ox, o.oy, o.sx, o.sy);
    t->oox = o.ox;
    t->ooy = o.oy;
    t->osx = o.sx;
    t->osy = o.sy;
    c->flags |= SESSIONS_CLIENT_REDRAWWINDOW | SESSIONS_CLIENT_REDRAWSTATUS;
}

// Every client showing a tab keeps its offset (tty_update_window_offset).
void sessions_tty_update_window_offset(struct sessions_core *core, uint32_t tab) {
    size_t n;
    uint32_t *ids = tty_life_client_ids(core, &n);
    for (size_t k = 0; k < n; k++) {
        const struct sessions_client *c = sessions_core_client(core, ids[k]);
        uint32_t wid;
        if (c != nullptr && tty_life_current_tab(core, c, &wid) && wid == tab) {
            sessions_tty_update_client_offset(core, ids[k]);
        }
    }
    if (ids != nullptr) {
        ALLOC_DROP(core->a, ids, n);
    }
}

// --- A pane's default colours ------------------------------------------------------------------------

// A pane's tab-style and tab-active-style as cells, expanded as formats of the pane
// (tty_window_pane_styles: style_add of each over its palette's colours).
void sessions_tty_pane_styles(const struct sessions_core *core, uint32_t pane, struct vt_grid_cell *normal,
                              struct vt_grid_cell *active) {
    *normal = vt_grid_default_cell;
    *active = vt_grid_default_cell;
    const struct sessions_pane *p = sessions_core_pane(core, pane);
    if (p == nullptr) {
        return;
    }
    struct sessions_format_tree ft;
    sessions_format_tree_init(&ft, core, nullptr, nullptr, SESSIONS_FORMAT_TAG_PANE | pane,
                              SESSIONS_FORMAT_TREE_NOJOBS);
    sessions_format_defaults(&ft, nullptr, nullptr, nullptr, &pane);
    // tty_window_default_style: the default cell in the pane's palette's colours.
    struct vt_grid_cell base = vt_grid_default_cell;
    base.fg = p->palette.fg;
    base.bg = p->palette.bg;
    struct sessions_place place = {SESSIONS_PLACE_PANE, pane};
    struct sessions_style sy;
    *active = base;
    if (sessions_options_string_to_style(core, place, STR("tab-active-style"), &ft, &sy)) {
        sessions_style_add(active, &sy);
    }
    *normal = base;
    if (sessions_options_string_to_style(core, place, STR("tab-style"), &ft, &sy)) {
        sessions_style_add(normal, &sy);
    }
    sessions_format_tree_drop(&ft);
}

static bool tty_life_pane_active(const struct sessions_core *core, const struct sessions_pane *p, uint32_t pane) {
    const struct sessions_tab *t = sessions_core_tab(core, p->tab);
    return t != nullptr && t->has_active && t->active == pane;
}

static void tty_life_pick_colours(struct vt_grid_cell *gc, bool active, const struct vt_grid_cell *normal,
                                  const struct vt_grid_cell *act) {
    if (gc->fg == 8) {
        gc->fg = active && act->fg != 8 ? act->fg : normal->fg;
    }
    if (gc->bg == 8) {
        gc->bg = active && act->bg != 8 ? act->bg : normal->bg;
    }
}

// A pane's default colours (tty_default_colours): its tab-style, or tab-active-style while it is
// its tab's active pane, worked out again after a style change.
void sessions_tty_default_colours(struct sessions_core *core, uint32_t pane, struct vt_grid_cell *gc) {
    *gc = vt_grid_default_cell;
    struct sessions_pane *p = sessions_core_pane(core, pane);
    if (p == nullptr) {
        return;
    }
    if ((p->flags & SESSIONS_PANE_STYLECHANGED) != 0) {
        sessions_log_debug("%%%u: style changed", pane);
        struct vt_grid_cell normal;
        struct vt_grid_cell active;
        sessions_tty_pane_styles(core, pane, &normal, &active);
        p->flags &= ~SESSIONS_PANE_STYLECHANGED;
        p->cached_cell = normal;
        p->cached_active_cell = active;
    }
    tty_life_pick_colours(gc, tty_life_pane_active(core, p, pane), &p->cached_cell, &p->cached_active_cell);
}

// default_colours read without keeping the worked-out styles.
void sessions_tty_default_colours_now(const struct sessions_core *core, uint32_t pane,
                                      struct vt_grid_cell *gc) {
    *gc = vt_grid_default_cell;
    const struct sessions_pane *p = sessions_core_pane(core, pane);
    if (p == nullptr) {
        return;
    }
    struct vt_grid_cell normal = p->cached_cell;
    struct vt_grid_cell active = p->cached_active_cell;
    if ((p->flags & SESSIONS_PANE_STYLECHANGED) != 0) {
        sessions_tty_pane_styles(core, pane, &normal, &active);
    }
    tty_life_pick_colours(gc, tty_life_pane_active(core, p, pane), &normal, &active);
}

// Works a pane's colours out again after an option a format reads changed: whether they differ
// from what it was drawn with (tty_window_pane_styles_changed).
bool sessions_tty_window_pane_styles_changed(struct sessions_core *core, uint32_t pane) {
    struct sessions_pane *p = sessions_core_pane(core, pane);
    if (p == nullptr) {
        return false;
    }
    struct sessions_place place = {SESSIONS_PLACE_PANE, pane};
    if (!sessions_options_is_format(core, place, STR("tab-style")) &&
        !sessions_options_is_format(core, place, STR("tab-active-style"))) {
        return false;
    }
    if ((p->flags & SESSIONS_PANE_STYLECHANGED) != 0) {
        return true;
    }
    struct vt_grid_cell normal;
    struct vt_grid_cell active;
    sessions_tty_pane_styles(core, pane, &normal, &active);
    if (vt_grid_cells_equal(&normal, &p->cached_cell) && vt_grid_cells_equal(&active, &p->cached_active_cell)) {
        return false;
    }
    p->cached_cell = normal;
    p->cached_active_cell = active;
    return true;
}

// --- What the server's redraw, lock and window answer ask of the terminal -------------------------

void sessions_tty_update_mode(struct sessions_core *core, uint32_t client, uint32_t mode,
                              enum sessions_tty_cursor_screen screen, uint32_t pane) {
    // The cursor's style and colour come from the screen the mode is (a pane's, its mode's while it
    // has one). An overlay's screen is the overlay's own, out of reach here, so its cursor keeps the
    // style it has; so, until the status line is ported (chunk 12), does the prompt's.
    struct sessions_tty_screen_cursor cursor;
    bool has_cursor = false;
    switch (screen) {
    case SESSIONS_TTY_CURSOR_PANE: {
        const struct vt_screen *s = sessions_tty_src_get(core, (struct sessions_tty_src){.pane = pane});
        if (s != nullptr) {
            cursor = sessions_tty_screen_cursor(s);
            has_cursor = true;
        }
        break;
    }
    case SESSIONS_TTY_CURSOR_PROMPT:
    case SESSIONS_TTY_CURSOR_NONE:
    case SESSIONS_TTY_CURSOR_OVERLAY:
        break;
    }
    struct sessions_ttyw w;
    if (sessions_ttyw_get(core, client, &w)) {
        sessions_ttyw_update_mode(&w, mode, has_cursor ? &cursor : nullptr);
    }
}

void sessions_tty_cursor(struct sessions_core *core, uint32_t client, uint32_t cx, uint32_t cy) {
    struct sessions_ttyw w;
    if (sessions_ttyw_get(core, client, &w)) {
        sessions_ttyw_cursor(&w, cx, cy);
    }
}

void sessions_tty_region_off(struct sessions_core *core, uint32_t client) {
    struct sessions_ttyw w;
    if (sessions_ttyw_get(core, client, &w)) {
        sessions_ttyw_region_off(&w);
    }
}

void sessions_tty_margin_off(struct sessions_core *core, uint32_t client) {
    struct sessions_ttyw w;
    if (sessions_ttyw_get(core, client, &w)) {
        sessions_ttyw_margin_off(&w);
    }
}

void sessions_tty_reset(struct sessions_core *core, uint32_t client) {
    struct sessions_ttyw w;
    if (sessions_ttyw_get(core, client, &w)) {
        sessions_ttyw_reset(&w);
    }
}

void sessions_tty_sync_end(struct sessions_core *core, uint32_t client) {
    struct sessions_ttyw w;
    if (sessions_ttyw_get(core, client, &w)) {
        sessions_ttyw_sync_end(&w);
    }
}

void sessions_tty_set_title(struct sessions_core *core, uint32_t client, str title) {
    struct sessions_ttyw w;
    if (sessions_ttyw_get(core, client, &w)) {
        sessions_ttyw_set_title(&w, title);
    }
}

void sessions_tty_set_path(struct sessions_core *core, uint32_t client, str path) {
    struct sessions_ttyw w;
    if (sessions_ttyw_get(core, client, &w)) {
        sessions_ttyw_set_path(&w, path);
    }
}

// TTY_BLOCK taken off for a reset and whether it was on (server_client_reset_state).
bool sessions_tty_take_block(struct sessions_core *core, uint32_t client) {
    struct sessions_tty *t = tty_life_of(core, client);
    if (t == nullptr) {
        return false;
    }
    bool was = (t->flags & SESSIONS_TTYF_BLOCK) != 0;
    t->flags &= ~SESSIONS_TTYF_BLOCK;
    return was;
}

void sessions_tty_restore_block(struct sessions_core *core, uint32_t client, bool block) {
    struct sessions_tty *t = tty_life_of(core, client);
    if (t != nullptr && block) {
        t->flags |= SESSIONS_TTYF_BLOCK;
    }
}

// A redraw starts (server_client_check_redraw): not blocked or frozen, no cursor; the flags to put
// back.
uint32_t sessions_tty_begin_redraw(struct sessions_core *core, uint32_t client) {
    struct sessions_tty *t = tty_life_of(core, client);
    if (t == nullptr) {
        return 0;
    }
    int32_t saved = t->flags & (SESSIONS_TTYF_BLOCK | SESSIONS_TTYF_FREEZE | SESSIONS_TTYF_NOCURSOR);
    t->flags = (t->flags & ~(SESSIONS_TTYF_BLOCK | SESSIONS_TTYF_FREEZE)) | SESSIONS_TTYF_NOCURSOR;
    return (uint32_t)saved;
}

// The redraw ends: the cursor as it was, the mode set again, the flags put back.
void sessions_tty_end_redraw(struct sessions_core *core, uint32_t client, uint32_t saved) {
    int32_t s = (int32_t)saved;
    struct sessions_tty *t = tty_life_of(core, client);
    if (t == nullptr) {
        return;
    }
    t->flags = (t->flags & ~SESSIONS_TTYF_NOCURSOR) | (s & SESSIONS_TTYF_NOCURSOR);
    struct sessions_ttyw w;
    if (sessions_ttyw_get(core, client, &w)) {
        sessions_ttyw_update_mode(&w, t->mode, nullptr);
    }
    t->flags = (t->flags & ~(SESSIONS_TTYF_BLOCK | SESSIONS_TTYF_FREEZE | SESSIONS_TTYF_NOCURSOR)) | s;
}

// A window answered the clipboard query: a paste buffer, and the query over
// (client_clipboard_answer's tty part).
void sessions_tty_clipboard_answered(struct sessions_core *core, uint32_t client, str data) {
    struct sessions_tty *t = tty_life_of(core, client);
    if (t == nullptr || (t->flags & SESSIONS_TTYF_OSC52QUERY) == 0) {
        return;
    }
    sessions_paste_add(core, nullptr, data);
    sessions_tty_timer_del(core, client, SESSIONS_TIMER_TTY_CLIPBOARD);
    t = tty_life_of(core, client);
    if (t != nullptr) {
        t->flags &= ~SESSIONS_TTYF_OSC52QUERY;
    }
}

// What was drawn for a client drawn through a backend, flushed to it whole (the redraw's flush).
void sessions_tty_flush(struct sessions_core *core, uint32_t client) {
    struct sessions_ttyw w;
    struct sessions_draw_terminal dt;
    if (sessions_ttyw_get(core, client, &w) && sessions_ttyw_draw_begin(&w, &dt)) {
        w.tty->backend.ops->flush(w.tty->backend.data, &dt);
        sessions_ttyw_draw_end(&w, &dt);
    }
}

// A window's terminal made blank (client_window_tty's terminal part): 80 by 24, no cell size, its
// colours unknown.
void sessions_tty_window_blank(struct sessions_core *core, uint32_t client) {
    struct sessions_tty *t = tty_life_of(core, client);
    if (t == nullptr) {
        return;
    }
    t->sx = 80;
    t->sy = 24;
    t->xpixel = 0;
    t->ypixel = 0;
    t->fg = -1;
    t->bg = -1;
}

// A bell to a client's terminal (tty_putcode(TTYC_BEL)).
void sessions_client_bell(struct sessions_core *core, uint32_t client) {
    struct sessions_ttyw w;
    if (sessions_ttyw_get(core, client, &w)) {
        sessions_ttyw_putcode(&w, SESSIONS_TTYC_BEL);
    }
}

// A pane's OSC 52 ? asked of a client's window.
void sessions_tty_query_clipboard(struct sessions_core *core, uint32_t client) {
    struct sessions_ttyw w;
    if (sessions_ttyw_get(core, client, &w)) {
        sessions_ttyw_putcode_ss(&w, SESSIONS_TTYC_MS, STR(""), STR("?"));
    }
}
