// What happens to every client and pane each pass (server_client_loop): tab resizes, clients
// exiting, redraws, the cursor and modes put back, pane resizes reaching their programs, and what
// was drawn for each client flushed.
//
// From tmux's server-client.c:
// Copyright (c) 2009 Nicholas Marriott <nicholas.marriott@gmail.com>
// ISC licence: see COPYING.
#include "sessions/client.h"

#include "sessions/core.h"
#include "sessions/events.h"
#include "sessions/file.h"
#include "sessions/format.h"
#include "sessions/names.h"
#include "sessions/objects.h"
#include "sessions/options.h"
#include "sessions/pane.h"
#include "sessions/proto.h"
#include "sessions/resize.h"
#include "sessions/screen.h"
#include "sessions/server.h"
#include "sessions/session.h"
#include "sessions/tab.h"
#include "sessions/tty.h"
#include "sessions/ui.h"

// The tab a client's session shows; false for none.
static bool loop_client_tab(const struct sessions_core *core, const struct sessions_client *c, uint32_t *tab) {
    if (c == nullptr || !c->has_session) {
        return false;
    }
    const struct sessions_session *s = sessions_core_session(core, c->session);
    return s != nullptr && sessions_session_current_tab(s, tab);
}

// The screen a pane's cursor and modes come from: its mode's, else the one it shows.
static const struct sessions_screen *loop_pane_screen(const struct sessions_core *core, uint32_t pane) {
    const struct sessions_pane *p = sessions_core_pane(core, pane);
    if (p == nullptr) {
        return nullptr;
    }
    if (p->nmodes != 0) {
        return sessions_mode_screen(p->modes[0]);
    }
    return sessions_pane_shown_screen(p);
}

static uint32_t loop_pane_mode(const struct sessions_core *core, uint32_t pane) {
    const struct sessions_screen *s = loop_pane_screen(core, pane);
    return s != nullptr ? s->mode : 0;
}

// A tab marked for resizing is resized while a session shows it
// (server_client_check_window_resize).
static void loop_check_window_resize(struct sessions_core *core, uint32_t w) {
    const struct sessions_tab *t = sessions_core_tab(core, w);
    if (t == nullptr || (t->flags & SESSIONS_TAB_RESIZE) == 0) {
        return;
    }
    bool shown = false;
    for (size_t i = 0; i < t->nwinlinks && !shown; i++) {
        const struct sessions_session *s = sessions_core_session(core, t->winlinks[i].session);
        shown = s != nullptr && s->attached != 0 && s->has_current && s->current == t->winlinks[i].idx;
    }
    if (!shown) {
        return;
    }
    sessions_log_debug("server_client_check_window_resize: resizing window @%u", w);
    sessions_resize_window(core, w, t->new_sx, t->new_sy, (int32_t)t->new_xpixel, (int32_t)t->new_ypixel);
}

void sessions_server_resize_timer(struct sessions_core *core, uint32_t pane) {
    sessions_log_debug("server_client_resize_timer: %%%u resize timer expired", pane);
    sessions_id_list_remove(&core->server->resize_pending, pane);
}

// Queued resizes reach the program, at most every 250 ms: one applied; several to a new size,
// the last; several back to where they began, the one before last and the last next time, so the
// program redraws (server_client_check_pane_resize).
static void loop_check_pane_resize(struct sessions_core *core, uint32_t pane) {
    struct sessions_pane *p = sessions_core_pane(core, pane);
    if (p == nullptr || p->nresize_queue == 0 || sessions_id_list_contains(&core->server->resize_pending, pane)) {
        return;
    }
    sessions_log_debug("server_client_check_pane_resize: %%%u needs to be resized", pane);
    for (size_t i = 0; i < p->nresize_queue; i++) {
        const struct sessions_pane_resize *r = &p->resize_queue[i];
        sessions_log_debug("queued resize: %ux%u -> %ux%u", r->osx, r->osy, r->sx, r->sy);
    }
    size_t n = p->nresize_queue;
    struct sessions_pane_resize first = p->resize_queue[0];
    struct sessions_pane_resize last = p->resize_queue[n - 1];
    uint64_t wait = 250;
    uint32_t sx;
    uint32_t sy;
    bool keep_last = false;
    if (n == 1) {
        sx = first.sx;
        sy = first.sy;
    } else if (last.sx != first.osx || last.sy != first.osy) {
        sx = last.sx;
        sy = last.sy;
    } else {
        struct sessions_pane_resize r = p->resize_queue[n - 2];
        sx = r.sx;
        sy = r.sy;
        wait = 10;
        keep_last = true;
    }
    sessions_pane_send_resize(core, pane, sx, sy);
    p = sessions_core_pane(core, pane);
    if (p != nullptr) {
        p->nresize_queue = 0;
        if (keep_last) {
            p->resize_queue[0] = last;
            p->nresize_queue = 1;
        }
    }
    if (!sessions_id_list_contains(&core->server->resize_pending, pane)) {
        sessions_id_list_push(core->a, &core->server->resize_pending, pane);
    }
    struct sessions_source source = {SESSIONS_SOURCE_TIMER, SESSIONS_TIMER_CLIENT_PANE_RESIZE, pane};
    uint64_t id = sessions_source_encode(source);
    platform_reactor_cancel_timer(core->reactor, id);
    platform_reactor_timer(core->reactor, id, wait);
}

// The cursor, mouse and terminal modes put back after drawing (server_client_reset_state).
static void loop_reset_state(struct sessions_core *core, uint32_t client) {
    const struct sessions_client *c = sessions_core_client(core, client);
    uint32_t w;
    if (c == nullptr || (c->flags & (SESSIONS_CLIENT_CONTROL | SESSIONS_CLIENT_SUSPENDED)) != 0 ||
        !loop_client_tab(core, c, &w)) {
        return;
    }
    uint32_t s = c->session;
    uint32_t wp;
    bool has_wp = sessions_client_get_pane(core, client, &wp);
    bool has_overlay = c->overlay != nullptr;
    bool prompt = sessions_status_prompt_active(core, client);
    bool block = sessions_tty_take_block(core, client);

    // The mode: an overlay's, else the pane's screen's, else the prompt's.
    uint32_t cx = 0;
    uint32_t cy = 0;
    uint32_t mode = 0;
    enum sessions_tty_cursor_screen screen = SESSIONS_TTY_CURSOR_NONE;
    if (has_overlay) {
        if (sessions_client_overlay_mode(core, client, &mode, &cx, &cy)) {
            screen = SESSIONS_TTY_CURSOR_OVERLAY;
        }
    } else if (!prompt) {
        if (has_wp) {
            mode = loop_pane_mode(core, wp);
            screen = SESSIONS_TTY_CURSOR_PANE;
        }
    } else {
        mode = sessions_status_prompt_mode(core, client);
        screen = SESSIONS_TTY_CURSOR_PROMPT;
    }
    if (sessions_log_enabled()) {
        struct buf text;
        buf_init(&text, core->a);
        sessions_screen_mode_to_string(mode, &text);
        sessions_log_debug("server_client_reset_state: client %u mode %.*s", client, (int)text.len, text.ptr);
        buf_drop(&text);
    }
    sessions_tty_region_off(core, client);
    sessions_tty_margin_off(core, client);

    // The cursor: the prompt's, or the pane's within the window's offset.
    if (prompt) {
        uint32_t tsx;
        uint32_t tsy;
        uint32_t xpixel;
        uint32_t ypixel;
        c = sessions_core_client(core, client);
        if (c != nullptr) {
            sessions_client_tty_size(c, &tsx, &tsy, &xpixel, &ypixel);
        } else {
            tsy = 24;
        }
        if (sessions_opts_session_number(core, &s, STR("status-position")) == 0) {
            cy = sessions_status_prompt_line_at(core, client);
        } else {
            uint32_t n = sessions_status_line_size(core, client) - sessions_status_prompt_line_at(core, client);
            cy = n <= tsy ? tsy - n : tsy - 1;
        }
        cx = sessions_status_prompt_cursor(core, client);
    } else if (!has_overlay) {
        bool cursor = false;
        const struct sessions_screen *ps = has_wp ? loop_pane_screen(core, wp) : nullptr;
        const struct sessions_pane *p = has_wp ? sessions_core_pane(core, wp) : nullptr;
        if (ps != nullptr && p != nullptr) {
            uint32_t ox;
            uint32_t oy;
            uint32_t sx;
            uint32_t sy;
            (void)sessions_tty_window_offset(core, client, &ox, &oy, &sx, &sy);
            uint32_t px = p->xoff + ps->cx;
            uint32_t py = p->yoff + ps->cy;
            if (px >= ox && px <= ox + sx && py >= oy && py <= oy + sy) {
                cursor = true;
                cx = px - ox;
                cy = py - oy;
                if (sessions_status_at_line(core, client) == 0) {
                    cy += sessions_status_line_size(core, client);
                }
            }
        }
        if (!cursor) {
            mode &= ~SESSIONS_MODE_CURSOR;
        }
    }
    sessions_log_debug("server_client_reset_state: cursor to %u,%u", cx, cy);
    sessions_tty_cursor(core, client, cx, cy);

    // The mouse: button mode for dragging, all-motion for focus-follows-mouse.
    if (sessions_opts_session_number(core, &s, STR("mouse")) != 0) {
        if (!has_overlay) {
            mode &= ~SESSIONS_ALL_MOUSE_MODES;
            const struct sessions_tab *t = sessions_core_tab(core, w);
            for (size_t i = 0; t != nullptr && i < t->panes.len; i++) {
                if ((loop_pane_mode(core, t->panes.items[i]) & SESSIONS_MODE_MOUSE_ALL) != 0) {
                    mode |= SESSIONS_MODE_MOUSE_ALL;
                }
            }
        }
        if (sessions_opts_session_number(core, &s, STR("focus-follows-mouse")) != 0) {
            mode |= SESSIONS_MODE_MOUSE_ALL;
        } else if ((mode & SESSIONS_MODE_MOUSE_ALL) == 0) {
            mode |= SESSIONS_MODE_MOUSE_BUTTON;
        }
    }
    // No bracketed paste at the prompt.
    if (!has_overlay && prompt) {
        mode &= ~SESSIONS_MODE_BRACKETPASTE;
    }
    sessions_tty_update_mode(core, client, mode, screen, screen == SESSIONS_TTY_CURSOR_PANE ? wp : 0);
    sessions_tty_reset(core, client);
    // All drawing done: a sync end, if it was started.
    sessions_tty_sync_end(core, client);
    sessions_tty_restore_block(core, client, block);
}

// What a client leaving was told, forgotten.
static void loop_forget_exit(struct sessions_client *c) {
    buf_clear(&c->exit_session);
    c->has_exit_session = false;
    buf_clear(&c->exit_message);
    c->has_exit_message = false;
}

// A client told to exit is sent why, once its files have gone (server_client_check_exit). Control
// mode is not ported, so a control client has nothing to discard first.
static void loop_check_exit(struct sessions_core *core, uint32_t client) {
    struct sessions_client *c = sessions_core_client(core, client);
    if (c == nullptr || (c->flags & (SESSIONS_CLIENT_DEAD | SESSIONS_CLIENT_EXITED)) != 0 ||
        (c->flags & SESSIONS_CLIENT_EXIT) == 0) {
        return;
    }
    if (sessions_file_unsent(core, client)) {
        return;
    }
    c->flags |= SESSIONS_CLIENT_EXITED;
    if ((c->flags & SESSIONS_CLIENT_CELLS) != 0) {
        // Its backend says why, and the client goes, backend or not.
        struct sessions_draw_leaving leaving = sessions_client_leaving(core, client);
        sessions_tty_backend_exit(core, client, &leaving);
        sessions_client_set_session(core, client, nullptr);
        sessions_resize_recalculate_sizes(core);
        sessions_tty_close(core, client);
        c = sessions_core_client(core, client);
        if (c != nullptr) {
            if (c->has_peer) {
                sessions_peer_kill(&c->peer);
            }
            loop_forget_exit(c);
        }
        return;
    }
    switch (c->exit_type) {
    case SESSIONS_CLIENT_EXIT_RETURN: {
        struct buf data;
        buf_init(&data, core->a);
        str message = buf_str(&c->exit_message);
        sessions_proto_exit_data(c->retval, c->has_exit_message ? &message : nullptr, &data);
        (void)sessions_client_send(c, SESSIONS_MSG_EXIT, buf_str(&data));
        buf_drop(&data);
        break;
    }
    case SESSIONS_CLIENT_EXIT_SHUTDOWN:
        (void)sessions_client_send(c, SESSIONS_MSG_SHUTDOWN, STR(""));
        break;
    case SESSIONS_CLIENT_EXIT_DETACH: {
        struct buf name;
        buf_init(&name, core->a);
        buf_put(&name, buf_str(&c->exit_session));
        buf_put_byte(&name, '\0');
        (void)sessions_client_send(c, c->exit_msgtype, buf_str(&name));
        buf_drop(&name);
        break;
    }
    case SESSIONS_CLIENT_EXIT_REPLACED:
        break;
    }
    loop_forget_exit(c);
}

// A pane's flags and number, for one pass of check_redraw.
struct loop_pane_flags {
    uint32_t pane;
    uint32_t flags;
};

// What a client's redraw is put off with while its terminal has output it hasn't taken: the
// panes it waits for, as bits, or the whole window past 64.
static void loop_defer_redraw(struct sessions_core *core, uint32_t client, const struct loop_pane_flags *pf,
                              size_t n, uint64_t client_flags, size_t left) {
    struct sessions_client *c = sessions_core_client(core, client);
    sessions_log_debug("%.*s: redraw deferred (%zu left)", (int)c->name.len, c->name.ptr, left);
    if (!core->server->redraw_deferred) {
        sessions_log_debug("redraw timer started");
        core->server->redraw_deferred = true;
        platform_reactor_timer(
            core->reactor,
            sessions_source_encode((struct sessions_source){SESSIONS_SOURCE_TIMER, SESSIONS_TIMER_CLIENT_REDRAW, 0}),
            1);
    }
    if ((c->flags & SESSIONS_CLIENT_REDRAWWINDOW) == 0) {
        for (size_t bit = 0; bit < n; bit++) {
            if (bit == 64) {
                // Past 64 panes, the whole window.
                client_flags &= ~(SESSIONS_CLIENT_REDRAWPANES | SESSIONS_CLIENT_REDRAWSCROLLBARS);
                client_flags |= SESSIONS_CLIENT_REDRAWWINDOW;
                break;
            }
            if ((pf[bit].flags & SESSIONS_PANE_REDRAW) != 0) {
                sessions_log_debug("%.*s: pane %%%u needs redraw", (int)c->name.len, c->name.ptr, pf[bit].pane);
                c->redraw_panes |= 1ull << bit;
            } else if ((pf[bit].flags & SESSIONS_PANE_REDRAWSCROLLBAR) != 0) {
                sessions_log_debug("%.*s: pane %%%u scrollbar needs redraw", (int)c->name.len, c->name.ptr,
                                   pf[bit].pane);
                c->redraw_scrollbars |= 1ull << bit;
            }
        }
        if (c->redraw_panes != 0) {
            c->flags |= SESSIONS_CLIENT_REDRAWPANES;
        }
        if (c->redraw_scrollbars != 0) {
            c->flags |= SESSIONS_CLIENT_REDRAWSCROLLBARS;
        }
    }
    c->flags |= client_flags;
}

// Each pane of a client's tab that needs it redrawn, when not the whole window.
static void loop_redraw_panes(struct sessions_core *core, uint32_t client, const struct loop_pane_flags *pf, size_t n) {
    struct sessions_client *c = sessions_core_client(core, client);
    uint64_t cflags = c->flags;
    uint64_t rp = c->redraw_panes;
    uint64_t rs = c->redraw_scrollbars;
    for (size_t bit = 0; bit < n; bit++) {
        uint64_t bitm = bit < 64 ? 1ull << bit : 0;
        bool redraw_pane = false;
        bool scrollbar_only = false;
        if ((pf[bit].flags & SESSIONS_PANE_REDRAW) != 0) {
            redraw_pane = true;
        } else if ((cflags & SESSIONS_CLIENT_REDRAWPANES) != 0) {
            redraw_pane = (rp & bitm) != 0;
        } else if ((cflags & SESSIONS_CLIENT_REDRAWSCROLLBARS) != 0) {
            scrollbar_only = (rs & bitm) != 0;
        }
        if (!redraw_pane && !scrollbar_only) {
            continue;
        }
        if (scrollbar_only) {
            sessions_log_debug("server_client_check_redraw: redrawing (scrollbar only) pane %%%u", pf[bit].pane);
        } else {
            sessions_log_debug("server_client_check_redraw: redrawing pane %%%u", pf[bit].pane);
        }
        sessions_screen_redraw_pane(core, client, pf[bit].pane, scrollbar_only);
    }
    c = sessions_core_client(core, client);
    if (c != nullptr) {
        c->redraw_panes = 0;
        c->redraw_scrollbars = 0;
        c->flags &= ~(SESSIONS_CLIENT_REDRAWPANES | SESSIONS_CLIENT_REDRAWSCROLLBARS);
    }
}

// The terminal's title from set-titles-string (server_client_set_title).
static void loop_set_title(struct sessions_core *core, uint32_t client) {
    struct sessions_client *c = sessions_core_client(core, client);
    if (c == nullptr || !c->has_session) {
        return;
    }
    uint32_t s = c->session;
    str template = sessions_opts_session_string(core, &s, STR("set-titles-string"));
    struct buf title;
    buf_init(&title, core->a);
    struct sessions_format_context ctx = {.has_client = true, .client = client};
    sessions_format_expand_time(core, &ctx, template, &title);
    c = sessions_core_client(core, client);
    if (c != nullptr && (!c->has_title || !str_eq(buf_str(&c->title), buf_str(&title)))) {
        buf_clear(&c->title);
        buf_put(&c->title, buf_str(&title));
        c->has_title = true;
        // tty_set_title: an escape-code terminal's title codes, or the window's backend.
        sessions_tty_set_title(core, client, buf_str(&title));
    }
    buf_drop(&title);
}

// The terminal's path from the active pane's (server_client_set_path).
static void loop_set_path(struct sessions_core *core, uint32_t client) {
    struct sessions_client *c = sessions_core_client(core, client);
    uint32_t w;
    if (!loop_client_tab(core, c, &w)) {
        return;
    }
    const struct sessions_tab *t = sessions_core_tab(core, w);
    uint32_t wp;
    str path = STR("");
    if (t != nullptr && sessions_tab_active_pane(t, &wp)) {
        const struct sessions_pane *p = sessions_core_pane(core, wp);
        if (p != nullptr && p->base.has_path) {
            path = buf_str(&p->base.path);
        }
    }
    if (c->has_path && str_eq(buf_str(&c->path), path)) {
        return;
    }
    buf_clear(&c->path);
    buf_put(&c->path, path);
    c->has_path = true;
    sessions_tty_set_path(core, client, buf_str(&c->path));
}

// Redraws what a client needs, unless its terminal hasn't taken the last redraw yet
// (server_client_check_redraw).
static void loop_check_redraw(struct sessions_core *core, uint32_t client) {
    const struct sessions_client *c = sessions_core_client(core, client);
    uint32_t w;
    if (c == nullptr || (c->flags & (SESSIONS_CLIENT_CONTROL | SESSIONS_CLIENT_SUSPENDED)) != 0 ||
        !loop_client_tab(core, c, &w)) {
        return;
    }
    uint32_t s = c->session;
    uint64_t flags = c->flags;
    if ((flags & SESSIONS_CLIENT_ALLREDRAWFLAGS) != 0) {
        sessions_log_debug("%.*s: redraw%s%s%s%s%s%s", (int)c->name.len, c->name.ptr,
                           (flags & SESSIONS_CLIENT_REDRAWWINDOW) != 0 ? " window" : "",
                           (flags & SESSIONS_CLIENT_REDRAWSTATUS) != 0 ? " status" : "",
                           (flags & SESSIONS_CLIENT_REDRAWBORDERS) != 0 ? " borders" : "",
                           (flags & SESSIONS_CLIENT_REDRAWOVERLAY) != 0 ? " overlay" : "",
                           (flags & SESSIONS_CLIENT_REDRAWPANES) != 0 ? " panes" : "",
                           (flags & SESSIONS_CLIENT_REDRAWSCROLLBARS) != 0 ? " scrollbars" : "");
    }
    const struct sessions_tab *t = sessions_core_tab(core, w);
    size_t cap = t != nullptr && t->panes.len != 0 ? t->panes.len : 1;
    struct loop_pane_flags *pf = ALLOC(core->a, struct loop_pane_flags, cap);
    size_t n = 0;
    for (size_t i = 0; t != nullptr && i < t->panes.len; i++) {
        const struct sessions_pane *p = sessions_core_pane(core, t->panes.items[i]);
        if (p != nullptr) {
            pf[n++] = (struct loop_pane_flags){.pane = t->panes.items[i], .flags = p->flags};
        }
    }

    // Put off a redraw while the terminal has output it hasn't taken.
    bool needed = (flags & SESSIONS_CLIENT_ALLREDRAWFLAGS) != 0;
    uint64_t client_flags = 0;
    for (size_t i = 0; !needed && i < n; i++) {
        if ((pf[i].flags & SESSIONS_PANE_REDRAW) != 0) {
            needed = true;
            client_flags |= SESSIONS_CLIENT_REDRAWPANES;
        } else if ((pf[i].flags & SESSIONS_PANE_REDRAWSCROLLBAR) != 0) {
            client_flags |= SESSIONS_CLIENT_REDRAWSCROLLBARS;
        }
    }
    needed = needed || client_flags != 0;
    size_t left = sessions_tty_output_left(core, client);
    if (needed && left != 0) {
        loop_defer_redraw(core, client, pf, n, client_flags, left);
        ALLOC_DROP(core->a, pf, cap);
        return;
    }
    if (needed) {
        c = sessions_core_client(core, client);
        sessions_log_debug("%.*s: redraw needed", (int)c->name.len, c->name.ptr);
    }
    core->server->redraw_deferred = false;

    uint32_t saved = sessions_tty_begin_redraw(core, client);
    c = sessions_core_client(core, client);
    if (c != nullptr && (c->flags & SESSIONS_CLIENT_REDRAWWINDOW) == 0) {
        loop_redraw_panes(core, client, pf, n);
    }
    ALLOC_DROP(core->a, pf, cap);
    c = sessions_core_client(core, client);
    if (c != nullptr && (c->flags & SESSIONS_CLIENT_ALLREDRAWFLAGS) != 0) {
        if (sessions_opts_session_number(core, &s, STR("set-titles")) != 0) {
            loop_set_title(core, client);
            loop_set_path(core, client);
        }
        sessions_screen_redraw_screen(core, client);
        // What it shows may have moved its spare space, or be another tab.
        sessions_core_raise(core, &(struct sessions_event){.kind = SESSIONS_EVENT_CLIENT_REDRAWN, .client = client});
    }
    sessions_tty_end_redraw(core, client, saved);
    struct sessions_client *mc = sessions_core_client(core, client);
    if (mc == nullptr) {
        return;
    }
    mc->flags &= ~(SESSIONS_CLIENT_ALLREDRAWFLAGS | SESSIONS_CLIENT_STATUSFORCE);
    if (needed) {
        // The output was empty before, so this is the redraw's size.
        mc->redraw = sessions_tty_output_left(core, client);
        sessions_log_debug("%.*s: redraw added %zu bytes", (int)mc->name.len, mc->name.ptr, mc->redraw);
    }
}

// A map's ids, in order.
static void loop_ids(struct sessions_core *core, const struct sessions_map *m, struct sessions_id_list *out) {
    for (size_t i = 0; i < sessions_map_count(m); i++) {
        sessions_id_list_push(core->a, out, *(const uint32_t *)sessions_map_at(m, i));
    }
}

void sessions_server_client_loop(struct sessions_core *core) {
    struct sessions_id_list tabs = {0};
    struct sessions_id_list panes = {0};
    struct sessions_id_list clients = {0};
    // Tab resizes, before redrawing.
    loop_ids(core, &core->tabs, &tabs);
    for (size_t i = 0; i < tabs.len; i++) {
        loop_check_window_resize(core, tabs.items[i]);
    }
    // Modes hear that pane styles may have changed.
    loop_ids(core, &core->panes, &panes);
    for (size_t i = 0; i < panes.len; i++) {
        const struct sessions_pane *p = sessions_core_pane(core, panes.items[i]);
        if (p != nullptr && (p->flags & SESSIONS_PANE_STYLECHANGED) != 0) {
            sessions_mode_style_changed(core, panes.items[i]);
        }
    }
    // The clients. No mode of this build updates with the status line, so check_modes has
    // nothing to do.
    loop_ids(core, &core->clients, &clients);
    for (size_t i = 0; i < clients.len; i++) {
        uint32_t client = clients.items[i];
        loop_check_exit(core, client);
        uint32_t w;
        if (loop_client_tab(core, sessions_core_client(core, client), &w)) {
            loop_check_redraw(core, client);
            loop_reset_state(core, client);
        }
    }
    // Clients have redrawn what they show, so the panes' flags clear.
    for (size_t i = 0; i < panes.len; i++) {
        struct sessions_pane *p = sessions_core_pane(core, panes.items[i]);
        if (p == nullptr) {
            continue;
        }
        if (sessions_pane_has_terminal(p)) {
            loop_check_pane_resize(core, panes.items[i]);
        }
        p = sessions_core_pane(core, panes.items[i]);
        if (p != nullptr) {
            p->flags &= ~(SESSIONS_PANE_REDRAW | SESSIONS_PANE_REDRAWSCROLLBAR);
        }
    }
    for (size_t i = 0; i < tabs.len; i++) {
        if (sessions_core_tab(core, tabs.items[i]) != nullptr) {
            sessions_names_check(core, tabs.items[i]);
        }
    }
    // Theme updates.
    panes.len = 0;
    loop_ids(core, &core->panes, &panes);
    for (size_t i = 0; i < panes.len; i++) {
        sessions_pane_send_theme_update(core, &panes.items[i]);
    }
    // Each client drawn through a backend gets what was drawn for it, whole.
    clients.len = 0;
    loop_ids(core, &core->clients, &clients);
    for (size_t i = 0; i < clients.len; i++) {
        const struct sessions_client *c = sessions_core_client(core, clients.items[i]);
        if (c != nullptr && (c->flags & SESSIONS_CLIENT_DEAD) == 0) {
            sessions_tty_flush(core, clients.items[i]);
        }
    }
    sessions_core_raise(core, &(struct sessions_event){.kind = SESSIONS_EVENT_DRAWN});
    sessions_id_list_drop(core->a, &tabs);
    sessions_id_list_drop(core->a, &panes);
    sessions_id_list_drop(core->a, &clients);
}
