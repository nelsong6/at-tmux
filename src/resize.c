// Tab sizes from the clients showing them (resize.c): largest, smallest, latest or manual
// (tab-size), aggressive-resize, per-client tab sizes, and the cell size in pixels.
//
// From tmux's resize.c:
// Copyright (c) 2007 Nicholas Marriott <nicholas.marriott@gmail.com>
// ISC licence: see COPYING.
#include "sessions/resize.h"

#include "sessions/core.h"
#include "sessions/notify.h"
#include "sessions/objects.h"
#include "sessions/server.h"
#include "sessions/tty.h"
#include "sessions/ui.h"

static uint32_t resize_clamp(uint32_t v) {
    if (v < SESSIONS_WINDOW_MINIMUM) {
        return SESSIONS_WINDOW_MINIMUM;
    }
    return v > SESSIONS_WINDOW_MAXIMUM ? SESSIONS_WINDOW_MAXIMUM : v;
}

void sessions_resize_window(struct sessions_core *core, uint32_t tab, uint32_t sx, uint32_t sy, int32_t xpixel,
                            int32_t ypixel) {
    sx = resize_clamp(sx);
    sy = resize_clamp(sy);
    const struct sessions_tab *w = sessions_core_tab(core, tab);
    if (w == nullptr) {
        return;
    }
    bool zoomed = sessions_tab_zoomed(w);
    if (zoomed) {
        sessions_tab_unzoom(core, tab, true);
    }

    sessions_layout_resize(core, tab, sx, sy);
    w = sessions_core_tab(core, tab);
    uint32_t lsx = sx;
    uint32_t lsy = sy;
    if (w->layout.root != SESSIONS_NO_CELL) {
        const struct sessions_layout_cell *c = sessions_layout_get(&w->layout, w->layout.root);
        lsx = c->sx;
        lsy = c->sy;
    }
    sx = sx > lsx ? sx : lsx;
    sy = sy > lsy ? sy : lsy;
    sessions_tab_resize(core, tab, sx, sy, xpixel, ypixel);
    sessions_log_debug("resize_window: @%u resized to %ux%u; layout %ux%u", tab, sx, sy, lsx, lsy);

    w = sessions_core_tab(core, tab);
    if (zoomed && w->has_active) {
        (void)sessions_tab_zoom(core, w->active);
    }

    sessions_tty_update_window_offset(core, tab);
    sessions_server_redraw_window(core, tab);
    sessions_notify_tab(core, "window-layout-changed", tab);
    sessions_notify_tab(core, "window-resized", tab);
    struct sessions_tab *wm = sessions_core_tab(core, tab);
    if (wm != nullptr) {
        wm->flags &= ~SESSIONS_TAB_RESIZE;
    }
}

static const struct sessions_core_client_entry *resize_client_at(const struct sessions_core *core, size_t i) {
    return sessions_map_at(&core->clients, i);
}

// ignore_client_size: a client whose size counts for nothing: no session, a size-less kind, still
// waiting for its cell size, ignore-size while another doesn't, or a control client that hasn't set
// one.
static bool resize_ignore_client_size(const struct sessions_core *core, const struct sessions_client *c) {
    uint32_t s;
    if (!sessions_client_session(c, &s)) {
        return true;
    }
    uint64_t flags = sessions_client_flags(c);
    if ((flags & SESSIONS_CLIENT_NOSIZEFLAGS) != 0 || sessions_client_cell_wait(c)) {
        return true;
    }
    if ((flags & SESSIONS_CLIENT_IGNORESIZE) != 0) {
        for (size_t i = 0; i < sessions_map_count(&core->clients); i++) {
            const struct sessions_client *lc = resize_client_at(core, i)->client;
            if (!sessions_client_session(lc, &s)) {
                continue;
            }
            uint64_t lf = sessions_client_flags(lc);
            if ((lf & SESSIONS_CLIENT_NOSIZEFLAGS) != 0) {
                continue;
            }
            if ((lf & SESSIONS_CLIENT_IGNORESIZE) == 0) {
                return true;
            }
        }
    }
    return (flags & SESSIONS_CLIENT_CONTROL) != 0 && (flags & SESSIONS_CLIENT_SIZECHANGED) == 0 &&
           (flags & SESSIONS_CLIENT_WINDOWSIZECHANGED) == 0;
}

// Whether the client's session shows the tab.
static bool resize_client_shows(const struct sessions_core *core, const struct sessions_client *c, uint32_t tab) {
    uint32_t s;
    return sessions_client_session(c, &s) && sessions_session_has(core, s, tab);
}

// clients_with_window: 0, 1 or 2 (more than one).
static uint32_t resize_clients_with_window(const struct sessions_core *core, uint32_t tab) {
    uint32_t n = 0;
    for (size_t i = 0; i < sessions_map_count(&core->clients); i++) {
        const struct sessions_client *c = resize_client_at(core, i)->client;
        if (resize_ignore_client_size(core, c) || !resize_client_shows(core, c, tab)) {
            continue;
        }
        n++;
        if (n > 1) {
            break;
        }
    }
    return n;
}

// Whether a client is passed over when working out a size (the C's skip_client callbacks).
typedef bool resize_skip_fn(const struct sessions_core *core, const struct sessions_client *c, bool current,
                            const uint32_t *session, const uint32_t *tab);

// The result of clients_calculate_size: the size, the cell size, and whether one was found.
struct resize_calc {
    uint32_t sx;
    uint32_t sy;
    uint32_t xpixel;
    uint32_t ypixel;
    bool found;
};

// The size a client gives the tab: its own size for it, else its terminal's less its status lines.
static void resize_client_size(const struct sessions_core *core, uint32_t id, const struct sessions_client *c,
                               const uint32_t *tab, uint32_t *cx, uint32_t *cy) {
    uint32_t wx;
    uint32_t wy;
    if (tab != nullptr && sessions_client_tab_size(c, *tab, &wx, &wy) && wx != 0 && wy != 0) {
        *cx = wx;
        *cy = wy;
        return;
    }
    uint32_t tsx;
    uint32_t tsy;
    uint32_t tx;
    uint32_t ty;
    sessions_client_tty_size(c, &tsx, &tsy, &tx, &ty);
    *cx = tsx;
    *cy = tsy - sessions_status_line_size(core, id);
}

// clients_calculate_size.
static struct resize_calc resize_calculate_size(const struct sessions_core *core, int64_t kind, bool current,
                                                const uint32_t *client, const uint32_t *session, const uint32_t *tab,
                                                resize_skip_fn *skip) {
    const struct sessions_tab *w = tab == nullptr ? nullptr : sessions_core_tab(core, *tab);
    uint32_t sx;
    uint32_t sy;
    if (kind == SESSIONS_SIZE_LARGEST) {
        sx = 0;
        sy = 0;
    } else if (kind == SESSIONS_SIZE_MANUAL && w != nullptr) {
        sessions_log_debug("clients_calculate_size: manual size %ux%u", w->manual_sx, w->manual_sy);
        sx = w->manual_sx;
        sy = w->manual_sy;
    } else {
        sx = UINT32_MAX;
        sy = UINT32_MAX;
    }
    uint32_t xpixel = 0;
    uint32_t ypixel = 0;

    uint32_t n = kind == SESSIONS_SIZE_LATEST && tab != nullptr ? resize_clients_with_window(core, *tab) : 0;

    if (kind != SESSIONS_SIZE_MANUAL) {
        for (size_t i = 0; i < sessions_map_count(&core->clients); i++) {
            const struct sessions_core_client_entry *e = resize_client_at(core, i);
            bool is_c = client != nullptr && *client == e->id;
            if (!is_c && resize_ignore_client_size(core, e->client)) {
                continue;
            }
            if (!is_c && skip(core, e->client, current, session, tab)) {
                continue;
            }
            // With several clients on it, only the latest counts.
            if (kind == SESSIONS_SIZE_LATEST && n > 1 && !(w != nullptr && w->has_latest && w->latest == e->id)) {
                continue;
            }
            uint32_t cx;
            uint32_t cy;
            resize_client_size(core, e->id, e->client, tab, &cx, &cy);
            if (kind == SESSIONS_SIZE_LARGEST) {
                sx = sx > cx ? sx : cx;
                sy = sy > cy ? sy : cy;
            } else {
                sx = sx < cx ? sx : cx;
                sy = sy < cy ? sy : cy;
            }
            uint32_t tsx;
            uint32_t tsy;
            uint32_t lx;
            uint32_t ly;
            sessions_client_tty_size(e->client, &tsx, &tsy, &lx, &ly);
            if (lx > xpixel && ly > ypixel) {
                xpixel = lx;
                ypixel = ly;
            }
            sessions_log_debug("clients_calculate_size: after ClientId(%u) (%ux%u), size is %ux%u", e->id, cx, cy, sx,
                               sy);
        }
    }

    // No size larger than a client's own size for this tab.
    if (w != nullptr) {
        for (size_t i = 0; i < sessions_map_count(&core->clients); i++) {
            const struct sessions_core_client_entry *e = resize_client_at(core, i);
            bool is_c = client != nullptr && *client == e->id;
            if (!is_c && resize_ignore_client_size(core, e->client)) {
                continue;
            }
            if (!is_c && skip(core, e->client, current, session, tab)) {
                continue;
            }
            if ((sessions_client_flags(e->client) & SESSIONS_CLIENT_WINDOWSIZECHANGED) == 0) {
                continue;
            }
            uint32_t wx;
            uint32_t wy;
            if (!sessions_client_tab_size(e->client, *tab, &wx, &wy)) {
                continue;
            }
            if (wx != 0 && sx > wx) {
                sx = wx;
            }
            if (wy != 0 && sy > wy) {
                sy = wy;
            }
        }
    }

    bool found;
    if (kind == SESSIONS_SIZE_MANUAL) {
        found = w != nullptr;
    } else if (kind == SESSIONS_SIZE_LARGEST) {
        found = sx != 0 && sy != 0;
    } else {
        found = sx != UINT32_MAX && sy != UINT32_MAX;
    }
    return (struct resize_calc){.sx = sx, .sy = sy, .xpixel = xpixel, .ypixel = ypixel, .found = found};
}

static bool resize_default_skip(const struct sessions_core *core, const struct sessions_client *c, bool current,
                                const uint32_t *session, const uint32_t *tab) {
    (void)current;
    uint32_t ls;
    bool has = sessions_client_session(c, &ls);
    if (tab != nullptr) {
        return !(has && sessions_session_has(core, ls, *tab));
    }
    if (session == nullptr) {
        return has;
    }
    return !has || ls != *session;
}

void sessions_resize_default_window_size(const struct sessions_core *core, const uint32_t *client, uint32_t session,
                                         const uint32_t *tab, const int64_t *kind_in, uint32_t *sx_out,
                                         uint32_t *sy_out, uint32_t *xpixel_out, uint32_t *ypixel_out) {
    int64_t kind = kind_in != nullptr ? *kind_in : sessions_opts_global_tab_number(core, STR("tab-size"));
    const struct sessions_client *cp = client == nullptr ? nullptr : sessions_core_client(core, *client);
    uint32_t sx;
    uint32_t sy;
    uint32_t xpixel;
    uint32_t ypixel;
    if (kind == SESSIONS_SIZE_LATEST && cp != nullptr && !resize_ignore_client_size(core, cp)) {
        uint32_t tsy;
        sessions_client_tty_size(cp, &sx, &tsy, &xpixel, &ypixel);
        sy = tsy - sessions_status_line_size(core, *client);
        sessions_log_debug("default_window_size: using %ux%u from ClientId(%u)", sx, sy, *client);
    } else {
        // The creating client counts only if it isn't a control client.
        const uint32_t *c = client;
        if (cp != nullptr && (sessions_client_flags(cp) & SESSIONS_CLIENT_CONTROL) != 0) {
            c = nullptr;
        }
        struct resize_calc calc = resize_calculate_size(core, kind, false, c, &session, tab, resize_default_skip);
        sx = calc.sx;
        sy = calc.sy;
        xpixel = calc.xpixel;
        ypixel = calc.ypixel;
        if (!calc.found) {
            str value = sessions_opts_session_string(core, &session, STR("default-size"));
            if (!sessions_resize_parse_size(value, &sx, &sy)) {
                sx = 80;
                sy = 24;
            }
            sessions_log_debug("default_window_size: using %ux%u from default-size", sx, sy);
        }
    }
    sx = resize_clamp(sx);
    sy = resize_clamp(sy);
    sessions_log_debug("default_window_size: resulting size is %ux%u", sx, sy);
    *sx_out = sx;
    *sy_out = sy;
    *xpixel_out = xpixel;
    *ypixel_out = ypixel;
}

static bool resize_is_space(char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v';
}

// One side of "%ux%u" as the Rust read it: spaces, then digits (none is no number).
static bool resize_number(str s, uint32_t *out) {
    size_t at = 0;
    while (at < s.len && resize_is_space(s.ptr[at])) {
        at++;
    }
    size_t start = at;
    uint64_t v = 0;
    bool overflow = false;
    while (at < s.len && s.ptr[at] >= '0' && s.ptr[at] <= '9') {
        uint64_t d = (uint64_t)(s.ptr[at] - '0');
        if (v > (UINT64_MAX - d) / 10) {
            overflow = true;
        }
        v = v * 10 + d;
        at++;
    }
    if (at == start || overflow) {
        return false;
    }
    *out = (uint32_t)v;
    return true;
}

bool sessions_resize_parse_size(str v, uint32_t *sx, uint32_t *sy) {
    size_t x = 0;
    while (x < v.len && v.ptr[x] != 'x') {
        x++;
    }
    if (x == v.len) {
        return false;
    }
    str a = str_slice(v, 0, x);
    str b = str_slice(v, x + 1, v.len);
    // What is before the x is digits alone once leading spaces are passed.
    size_t at = 0;
    while (at < a.len && resize_is_space(a.ptr[at])) {
        at++;
    }
    for (; at < a.len; at++) {
        if (a.ptr[at] < '0' || a.ptr[at] > '9') {
            return false;
        }
    }
    uint32_t w;
    uint32_t h;
    if (!resize_number(a, &w) || !resize_number(b, &h)) {
        return false;
    }
    *sx = w;
    *sy = h;
    return true;
}

static bool resize_recalculate_skip(const struct sessions_core *core, const struct sessions_client *c, bool current,
                                    const uint32_t *session, const uint32_t *tab) {
    (void)session;
    uint32_t ls;
    if (!sessions_client_session(c, &ls)) {
        return true;
    }
    const struct sessions_session *s = sessions_core_session(core, ls);
    uint32_t cur;
    if (s == nullptr || !sessions_session_current_tab(s, &cur)) {
        return true;
    }
    if (tab == nullptr) {
        return true;
    }
    if (current) {
        return cur != *tab;
    }
    return !sessions_session_has(core, ls, *tab);
}

bool sessions_resize_cell_changed(uint32_t wx, uint32_t wy, uint32_t x, uint32_t y) {
    if (x == 0 || y == 0) {
        return false;
    }
    if (wx == 0) {
        wx = SESSIONS_DEFAULT_XPIXEL;
    }
    if (wy == 0) {
        wy = SESSIONS_DEFAULT_YPIXEL;
    }
    return wx != x || wy != y;
}

void sessions_resize_recalculate_size(struct sessions_core *core, uint32_t tab, bool now) {
    const struct sessions_tab *w = sessions_core_tab(core, tab);
    // A tab with no pane is on its way out.
    if (w == nullptr || !w->has_active) {
        return;
    }
    sessions_log_debug("recalculate_size: @%u is %ux%u", tab, w->sx, w->sy);
    int64_t kind = sessions_opts_tab_number(core, tab, STR("tab-size"));
    bool current = sessions_opts_tab_number(core, tab, STR("aggressive-resize")) != 0;
    struct resize_calc calc =
        resize_calculate_size(core, kind, current, nullptr, nullptr, &tab, resize_recalculate_skip);
    bool changed = calc.found;
    if ((w->flags & SESSIONS_TAB_RESIZE) != 0) {
        if (!now && changed && w->new_sx == calc.sx && w->new_sy == calc.sy &&
            !sessions_resize_cell_changed(w->new_xpixel, w->new_ypixel, calc.xpixel, calc.ypixel)) {
            changed = false;
        }
    } else if (!now && changed && w->sx == calc.sx && w->sy == calc.sy &&
               !sessions_resize_cell_changed(w->xpixel, w->ypixel, calc.xpixel, calc.ypixel)) {
        changed = false;
    }

    if (!changed) {
        sessions_log_debug("recalculate_size: @%u no size change", tab);
        sessions_tty_update_window_offset(core, tab);
        return;
    }
    sessions_log_debug("recalculate_size: @%u new size %ux%u", tab, calc.sx, calc.sy);
    if (now || kind == SESSIONS_SIZE_MANUAL) {
        sessions_resize_window(core, tab, calc.sx, calc.sy, (int32_t)calc.xpixel, (int32_t)calc.ypixel);
    } else {
        struct sessions_tab *wm = sessions_core_tab(core, tab);
        wm->new_sx = calc.sx;
        wm->new_sy = calc.sy;
        wm->new_xpixel = calc.xpixel;
        wm->new_ypixel = calc.ypixel;
        wm->flags |= SESSIONS_TAB_RESIZE;
        sessions_tty_update_window_offset(core, tab);
    }
}

void sessions_resize_recalculate_sizes(struct sessions_core *core) {
    sessions_resize_recalculate_sizes_now(core, false);
}

void sessions_resize_recalculate_sizes_now(struct sessions_core *core, bool now) {
    struct sessions_id_list sessions = sessions_session_by_name(core);
    for (size_t i = 0; i < sessions.len; i++) {
        struct sessions_session *s = sessions_core_session(core, sessions.items[i]);
        s->attached = 0;
        sessions_status_update_cache(core, sessions.items[i]);
    }
    sessions_id_list_drop(core->a, &sessions);
    for (size_t i = 0; i < sessions_map_count(&core->clients); i++) {
        const struct sessions_core_client_entry *e = resize_client_at(core, i);
        uint32_t sid;
        bool has = sessions_client_session(e->client, &sid);
        if (has && (sessions_client_flags(e->client) & SESSIONS_CLIENT_UNATTACHEDFLAGS) == 0) {
            struct sessions_session *s = sessions_core_session(core, sid);
            if (s != nullptr) {
                s->attached++;
            }
        }
        if (resize_ignore_client_size(core, e->client)) {
            continue;
        }
        const struct sessions_session *s = has ? sessions_core_session(core, sid) : nullptr;
        uint32_t statuslines = s == nullptr ? 0 : s->statuslines;
        uint32_t tsx;
        uint32_t tsy;
        uint32_t tx;
        uint32_t ty;
        sessions_client_tty_size(e->client, &tsx, &tsy, &tx, &ty);
        bool off = tsy <= statuslines || (sessions_client_flags(e->client) & SESSIONS_CLIENT_CONTROL) != 0;
        sessions_client_set_status_off(e->client, off);
    }
    size_t ntabs = sessions_map_count(&core->tabs);
    if (ntabs == 0) {
        return;
    }
    uint32_t *tabs = ALLOC(core->a, uint32_t, ntabs);
    for (size_t i = 0; i < ntabs; i++) {
        tabs[i] = ((const struct sessions_core_tab_entry *)sessions_map_at(&core->tabs, i))->id;
    }
    for (size_t i = 0; i < ntabs; i++) {
        sessions_resize_recalculate_size(core, tabs[i], now);
    }
    ALLOC_DROP(core->a, tabs, ntabs);
}
