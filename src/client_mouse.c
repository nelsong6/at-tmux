// A mouse event to its key (mouse.h, server.h's sessions_client_check_mouse): what it is (a move,
// press, release, drag, wheel, second, double or triple click), where (a pane, its border or
// scrollbar, the status line and its ranges), and the key that names both.
//
// From tmux's server-client.c:
// Copyright (c) 2009 Nicholas Marriott <nicholas.marriott@gmail.com>
// ISC licence: see COPYING.
#include "sessions/mouse.h"

#include "sessions/client.h"
#include "sessions/core.h"
#include "sessions/ids.h"
#include "sessions/native.h"
#include "sessions/objects.h"
#include "sessions/pane.h"
#include "sessions/server.h"
#include "sessions/session.h"
#include "sessions/style.h"
#include "sessions/tab.h"
#include "sessions/tty.h"
#include "sessions/ui.h"

#include "platform/reactor.h"

uint32_t sessions_mouse_buttons(uint32_t b) {
    return b & SESSIONS_MOUSE_MASK_BUTTONS;
}

bool sessions_mouse_wheel(uint32_t b) {
    uint32_t button = sessions_mouse_buttons(b);
    return button == SESSIONS_MOUSE_WHEEL_UP || button == SESSIONS_MOUSE_WHEEL_DOWN;
}

bool sessions_mouse_drag(uint32_t b) {
    return (b & SESSIONS_MOUSE_MASK_DRAG) != 0;
}

bool sessions_mouse_release(uint32_t b) {
    return (b & SESSIONS_MOUSE_MASK_BUTTONS) == 3;
}

// Its place in each key's group of nine (KEYC_MOUSE_KEY's order); false for nowhere.
static bool mouse_slot(enum sessions_mouse_where w, uint64_t *slot) {
    switch (w) {
    case SESSIONS_MOUSE_NOWHERE:
        return false;
    case SESSIONS_MOUSE_PANE:
        *slot = 0;
        return true;
    case SESSIONS_MOUSE_STATUS:
        *slot = 1;
        return true;
    case SESSIONS_MOUSE_STATUS_LEFT:
        *slot = 2;
        return true;
    case SESSIONS_MOUSE_STATUS_RIGHT:
        *slot = 3;
        return true;
    case SESSIONS_MOUSE_STATUS_DEFAULT:
        *slot = 4;
        return true;
    case SESSIONS_MOUSE_SCROLLBAR_UP:
        *slot = 5;
        return true;
    case SESSIONS_MOUSE_SCROLLBAR_SLIDER:
        *slot = 6;
        return true;
    case SESSIONS_MOUSE_SCROLLBAR_DOWN:
        *slot = 7;
        return true;
    case SESSIONS_MOUSE_BORDER:
        *slot = 8;
        return true;
    }
    return false;
}

static bool mouse_on_scrollbar(enum sessions_mouse_where w) {
    return w == SESSIONS_MOUSE_SCROLLBAR_UP || w == SESSIONS_MOUSE_SCROLLBAR_SLIDER ||
           w == SESSIONS_MOUSE_SCROLLBAR_DOWN;
}

// The buttons a per-button key has, in keys.h's order.
static const uint32_t mouse_key_buttons[] = {
    SESSIONS_MOUSE_BUTTON_1, SESSIONS_MOUSE_BUTTON_2, SESSIONS_MOUSE_BUTTON_3,
    SESSIONS_MOUSE_BUTTON_6, SESSIONS_MOUSE_BUTTON_7, SESSIONS_MOUSE_BUTTON_8,
    SESSIONS_MOUSE_BUTTON_9, SESSIONS_MOUSE_BUTTON_10, SESSIONS_MOUSE_BUTTON_11,
};

// The key for a button in the groups from group (one per button); false for a button with none.
static bool mouse_per_button(uint64_t group, uint32_t button, uint64_t slot, platform_key_code *key) {
    for (size_t i = 0; i < sizeof mouse_key_buttons / sizeof mouse_key_buttons[0]; i++) {
        if (mouse_key_buttons[i] == button) {
            *key = group + (uint64_t)i * 9 + slot;
            return true;
        }
    }
    return false;
}

bool sessions_mouse_key(enum sessions_mouse_name name, uint32_t button, enum sessions_mouse_where where,
                        platform_key_code *key) {
    uint64_t slot;
    if (!mouse_slot(where, &slot)) {
        return false;
    }
    // The first group (MOUSEMOVE) follows KEYC_DOUBLECLICK.
    uint64_t start = PLATFORM_KEYC_DOUBLECLICK + 1;
    switch (name) {
    case SESSIONS_MOUSE_NAME_MOVE:
        *key = start + slot;
        return true;
    case SESSIONS_MOUSE_NAME_DOWN:
        return mouse_per_button(start + (uint64_t)1 * 9, button, slot, key);
    case SESSIONS_MOUSE_NAME_UP:
        return mouse_per_button(start + (uint64_t)10 * 9, button, slot, key);
    case SESSIONS_MOUSE_NAME_DRAG:
        return mouse_per_button(start + (uint64_t)19 * 9, button, slot, key);
    case SESSIONS_MOUSE_NAME_DRAG_END:
        return mouse_per_button(start + (uint64_t)28 * 9, button, slot, key);
    case SESSIONS_MOUSE_NAME_WHEEL_UP:
        *key = start + (uint64_t)37 * 9 + slot;
        return true;
    case SESSIONS_MOUSE_NAME_WHEEL_DOWN:
        *key = start + (uint64_t)38 * 9 + slot;
        return true;
    case SESSIONS_MOUSE_NAME_SECOND:
        return mouse_per_button(start + (uint64_t)39 * 9, button, slot, key);
    case SESSIONS_MOUSE_NAME_DOUBLE:
        return mouse_per_button(start + (uint64_t)48 * 9, button, slot, key);
    case SESSIONS_MOUSE_NAME_TRIPLE:
        return mouse_per_button(start + (uint64_t)57 * 9, button, slot, key);
    }
    return false;
}

platform_key_code sessions_mouse_with_modifiers(platform_key_code key, uint32_t b) {
    if ((b & SESSIONS_MOUSE_MASK_META) != 0) {
        key |= PLATFORM_KEYC_META;
    }
    if ((b & SESSIONS_MOUSE_MASK_CTRL) != 0) {
        key |= PLATFORM_KEYC_CTRL;
    }
    if ((b & SESSIONS_MOUSE_MASK_SHIFT) != 0) {
        key |= PLATFORM_KEYC_SHIFT;
    }
    sessions_log_debug("mouse key is %#llx", (unsigned long long)key);
    return key;
}

// The type of event (server_client_check_mouse's enum of types).
enum mouse_type : uint8_t {
    MOUSE_TYPE_NONE,
    MOUSE_TYPE_MOVE,
    MOUSE_TYPE_DOWN,
    MOUSE_TYPE_UP,
    MOUSE_TYPE_DRAG,
    MOUSE_TYPE_WHEEL,
    MOUSE_TYPE_SECOND,
    MOUSE_TYPE_DOUBLE,
    MOUSE_TYPE_TRIPLE,
};

// Where in a pane a point is: the pane, its scrollbar or a border
// (server_client_check_mouse_in_pane); with the slider's grab position.
static enum sessions_mouse_where mouse_in_pane(const struct sessions_core *core, uint32_t wp, uint32_t px,
                                               uint32_t py, uint32_t *sl_mpos) {
    *sl_mpos = 0;
    const struct sessions_pane *p = sessions_core_pane(core, wp);
    if (p == nullptr) {
        return SESSIONS_MOUSE_NOWHERE;
    }
    uint32_t w = p->tab;
    int64_t sb = sessions_opts_tab_number(core, w, STR("pane-scrollbars"));
    int64_t sb_pos = sessions_opts_tab_number(core, w, STR("pane-scrollbars-position"));
    int64_t pane_status = sessions_opts_tab_number(core, w, STR("pane-border-status"));
    uint32_t sb_w = 0;
    uint32_t sb_pad = 0;
    if (sessions_pane_show_scrollbar(core, wp, sb)) {
        sb_w = p->scrollbar_style.width > 0 ? (uint32_t)p->scrollbar_style.width : 0;
        sb_pad = p->scrollbar_style.pad > 0 ? (uint32_t)p->scrollbar_style.pad : 0;
    }
    uint32_t line = UINT32_MAX;
    if (pane_status == SESSIONS_PANE_STATUS_TOP) {
        line = p->yoff - 1;
    } else if (pane_status == SESSIONS_PANE_STATUS_BOTTOM) {
        line = p->yoff + p->sy;
    }
    bool right = sb_pos == SESSIONS_PANE_SCROLLBARS_RIGHT;
    bool left = sb_pos == SESSIONS_PANE_SCROLLBARS_LEFT;
    bool in_rows = (pane_status != SESSIONS_PANE_STATUS_OFF && py != line && py != p->yoff + p->sy) ||
                   (p->yoff == 0 && py < p->sy) || (py >= p->yoff && py < p->yoff + p->sy);
    bool in_cols = (right && px < p->xoff + p->sx + sb_pad + sb_w) || (left && px < p->xoff + p->sx - sb_pad - sb_w);
    if (in_rows && in_cols) {
        bool in_bar = (right && px >= p->xoff + p->sx + sb_pad && px < p->xoff + p->sx + sb_pad + sb_w) ||
                      (left && px >= p->xoff - sb_pad - sb_w && px < p->xoff - sb_pad);
        if (in_bar) {
            uint32_t sl_top = p->yoff + p->sb_slider_y;
            uint32_t sl_bottom = p->yoff + p->sb_slider_y + p->sb_slider_h - 1;
            if (py < sl_top) {
                return SESSIONS_MOUSE_SCROLLBAR_UP;
            }
            if (py <= sl_bottom) {
                *sl_mpos = py - p->sb_slider_y - p->yoff;
                return SESSIONS_MOUSE_SCROLLBAR_SLIDER;
            }
            return SESSIONS_MOUSE_SCROLLBAR_DOWN;
        }
        return SESSIONS_MOUSE_PANE;
    }
    const struct sessions_tab *t = sessions_core_tab(core, w);
    if (t != nullptr && !sessions_tab_zoomed(t)) {
        // Try the borders.
        for (size_t i = 0; i < t->panes.len; i++) {
            const struct sessions_pane *f = sessions_core_pane(core, t->panes.items[i]);
            if (f == nullptr) {
                continue;
            }
            bool vertical = ((right && f->xoff + f->sx + sb_pad + sb_w == px) || (left && f->xoff + f->sx == px)) &&
                            f->yoff <= 1 + py && f->yoff + f->sy >= py;
            bool horizontal = f->yoff + f->sy == py && f->xoff <= 1 + px && f->xoff + f->sx >= px;
            if (vertical || horizontal) {
                return SESSIONS_MOUSE_BORDER;
            }
        }
    }
    return SESSIONS_MOUSE_NOWHERE;
}

static uint64_t mouse_click_timer(uint32_t client) {
    return sessions_source_encode((struct sessions_source){SESSIONS_SOURCE_TIMER, SESSIONS_TIMER_CLIENT_CLICK, client});
}

// Where on the status line an event is, from its range (status_get_range); false for a range that
// names nothing (no key).
static bool mouse_status_range(struct sessions_core *core, uint32_t client, uint32_t s, uint32_t x, uint32_t y,
                               struct sessions_mouse *m, enum sessions_mouse_where *wh) {
    struct sessions_style_range r;
    if (!sessions_status_get_range(core, client, x, y, &r)) {
        *wh = SESSIONS_MOUSE_STATUS_DEFAULT;
        return true;
    }
    switch (r.type) {
    case SESSIONS_STYLE_RANGE_NONE:
        return false;
    case SESSIONS_STYLE_RANGE_LEFT:
        sessions_log_debug("mouse range: left");
        *wh = SESSIONS_MOUSE_STATUS_LEFT;
        return true;
    case SESSIONS_STYLE_RANGE_RIGHT:
        sessions_log_debug("mouse range: right");
        *wh = SESSIONS_MOUSE_STATUS_RIGHT;
        return true;
    case SESSIONS_STYLE_RANGE_PANE:
        if (sessions_core_pane(core, r.argument) == nullptr) {
            return false;
        }
        m->has_pane = true;
        m->pane = r.argument;
        sessions_log_debug("mouse range: pane %%%u", r.argument);
        *wh = SESSIONS_MOUSE_STATUS;
        return true;
    case SESSIONS_STYLE_RANGE_WINDOW: {
        const struct sessions_session *ss = sessions_core_session(core, s);
        const struct sessions_winlink *wl = ss != nullptr ? sessions_session_winlink(ss, r.argument) : nullptr;
        if (wl == nullptr) {
            return false;
        }
        m->has_tab = true;
        m->tab = wl->tab;
        sessions_log_debug("mouse range: window @%u", wl->tab);
        *wh = SESSIONS_MOUSE_STATUS;
        return true;
    }
    case SESSIONS_STYLE_RANGE_SESSION:
        if (sessions_core_session(core, r.argument) == nullptr) {
            return false;
        }
        m->has_session = true;
        m->session = r.argument;
        sessions_log_debug("mouse range: session $%u", r.argument);
        *wh = SESSIONS_MOUSE_STATUS;
        return true;
    case SESSIONS_STYLE_RANGE_USER:
        *wh = SESSIONS_MOUSE_STATUS;
        return true;
    }
    return false;
}

// Whether it is the mouse going somewhere with no button down.
static bool mouse_is_move(const struct sessions_mouse *m) {
    return (m->sgr_type != ' ' && sessions_mouse_drag(m->sgr_b) && sessions_mouse_release(m->sgr_b)) ||
           (m->sgr_type == ' ' && sessions_mouse_drag(m->b) && sessions_mouse_release(m->b) &&
            sessions_mouse_release(m->lb));
}

// What type of event this is, and the point and button it is for; the client's click flags
// follow. False for a drag that hasn't moved (no key).
static bool mouse_type_of(struct sessions_core *core, struct sessions_client *cl,
                          const struct sessions_client_key *event, enum mouse_type *ty, uint32_t *x, uint32_t *y,
                          uint32_t *b, bool *ignore) {
    const struct sessions_mouse *m = &event->m;
    *ignore = false;
    if (event->key == PLATFORM_KEYC_DOUBLECLICK) {
        *ty = MOUSE_TYPE_DOUBLE;
        *x = m->x;
        *y = m->y;
        *b = m->b;
        *ignore = true;
        sessions_log_debug("double-click at %u,%u", *x, *y);
    } else if (mouse_is_move(m)) {
        *ty = MOUSE_TYPE_MOVE;
        *x = m->x;
        *y = m->y;
        *b = 0;
        sessions_log_debug("move at %u,%u", *x, *y);
    } else if (sessions_mouse_drag(m->b)) {
        *ty = MOUSE_TYPE_DRAG;
        if (cl->mouse.drag_flag != 0) {
            *x = m->x;
            *y = m->y;
            *b = m->b;
            if (*x == m->lx && *y == m->ly) {
                return false;
            }
            sessions_log_debug("drag update at %u,%u", *x, *y);
        } else {
            *x = m->lx;
            *y = m->ly;
            *b = m->lb;
            sessions_log_debug("drag start at %u,%u", *x, *y);
        }
    } else if (sessions_mouse_wheel(m->b)) {
        *ty = MOUSE_TYPE_WHEEL;
        *x = m->x;
        *y = m->y;
        *b = m->b;
        sessions_log_debug("wheel at %u,%u", *x, *y);
    } else if (sessions_mouse_release(m->b)) {
        *ty = MOUSE_TYPE_UP;
        *x = m->x;
        *y = m->y;
        *b = m->sgr_type == 'm' ? m->sgr_b : m->lb;
        sessions_log_debug("up at %u,%u", *x, *y);
    } else {
        *ty = MOUSE_TYPE_NONE;
        *x = m->x;
        *y = m->y;
        *b = m->b;
        if ((cl->flags & SESSIONS_CLIENT_DOUBLECLICK) != 0) {
            platform_reactor_cancel_timer(core->reactor, mouse_click_timer(cl->id));
            cl->flags &= ~SESSIONS_CLIENT_DOUBLECLICK;
            *ty = MOUSE_TYPE_SECOND;
            sessions_log_debug("second-click at %u,%u", *x, *y);
            cl->flags |= SESSIONS_CLIENT_TRIPLECLICK;
        } else if ((cl->flags & SESSIONS_CLIENT_TRIPLECLICK) != 0) {
            platform_reactor_cancel_timer(core->reactor, mouse_click_timer(cl->id));
            cl->flags &= ~SESSIONS_CLIENT_TRIPLECLICK;
            *ty = MOUSE_TYPE_TRIPLE;
            sessions_log_debug("triple-click at %u,%u", *x, *y);
        }
        if (*ty == MOUSE_TYPE_NONE) {
            *ty = MOUSE_TYPE_DOWN;
            sessions_log_debug("down at %u,%u", *x, *y);
            cl->flags |= SESSIONS_CLIENT_DOUBLECLICK;
        }
    }
    return true;
}

// The pane a drag of the client's selects in, while it is in the tab shown: the drag and its end are that pane's
// wherever the mouse is, so a selection let go over another pane, a border or the status line is still copied.
static bool mouse_drag_pane(const struct sessions_core *core, const struct sessions_client *cl, uint32_t w,
                            enum mouse_type ty, uint32_t *wp) {
    if (cl->mouse.drag_flag == 0 || !cl->mouse.has_drag_pane || ty == MOUSE_TYPE_WHEEL || ty == MOUSE_TYPE_DOUBLE ||
        ty == MOUSE_TYPE_TRIPLE) {
        return false;
    }
    const struct sessions_pane *p = sessions_core_pane(core, cl->mouse.drag_pane);
    if (p == nullptr || p->tab != w) {
        return false;
    }
    *wp = cl->mouse.drag_pane;
    return true;
}

// The key a move is: focus follows the mouse into a pane first.
static bool mouse_move_key(struct sessions_core *core, uint32_t s, uint32_t w, enum sessions_mouse_where wh,
                           bool has_wp, uint32_t wp, platform_key_code *key) {
    if (wh == SESSIONS_MOUSE_PANE && has_wp) {
        const struct sessions_tab *t = sessions_core_tab(core, w);
        uint32_t active;
        bool has_active = t != nullptr && sessions_tab_active_pane(t, &active);
        if ((!has_active || active != wp) && sessions_opts_session_number(core, &s, STR("focus-follows-mouse")) != 0) {
            (void)sessions_tab_set_active_pane(core, w, wp, true);
            sessions_server_redraw_window_borders(core, w);
            sessions_server_status_window(core, w);
        }
    }
    if (mouse_on_scrollbar(wh)) {
        return false;
    }
    return sessions_mouse_key(SESSIONS_MOUSE_NAME_MOVE, 0, wh, key);
}

static platform_key_code mouse_key_of(struct sessions_core *core, uint32_t client, struct sessions_client_key *event) {
    struct sessions_client *cl = sessions_core_client(core, client);
    if (cl == nullptr || !cl->has_session) {
        return PLATFORM_KEYC_UNKNOWN;
    }
    uint32_t s = cl->session;
    const struct sessions_session *ss = sessions_core_session(core, s);
    uint32_t w;
    if (ss == nullptr || !sessions_session_current_tab(ss, &w)) {
        return PLATFORM_KEYC_UNKNOWN;
    }
    struct sessions_mouse *m = &event->m;
    sessions_log_debug("%.*s mouse %02x at %u,%u (last %u,%u) (%u)", (int)cl->name.len, (const char *)cl->name.ptr,
                       m->b, m->x, m->y, m->lx, m->ly, cl->mouse.drag_flag);

    // What type of event is this?
    enum mouse_type ty;
    uint32_t x;
    uint32_t y;
    uint32_t b;
    bool ignore;
    if (!mouse_type_of(core, cl, event, &ty, &x, &y, &b, &ignore)) {
        return PLATFORM_KEYC_UNKNOWN;
    }

    // Save the session.
    m->has_session = true;
    m->session = s;
    m->has_tab = false;
    m->has_pane = false;
    m->ignore = ignore;

    // On the status line?
    int32_t statusat = sessions_status_at_line(core, client);
    uint32_t statuslines = sessions_status_line_size(core, client);
    m->has_status_at = statusat >= 0;
    m->status_at = statusat >= 0 ? (uint32_t)statusat : 0;
    m->status_lines = statuslines;
    enum sessions_mouse_where wh = SESSIONS_MOUSE_NOWHERE;
    uint32_t sl_mpos = 0;
    bool has_wp = false;
    uint32_t wp = 0;
    if (mouse_drag_pane(core, cl, w, ty, &wp)) {
        uint32_t sx;
        uint32_t sy;
        (void)sessions_tty_window_offset(core, client, &m->ox, &m->oy, &sx, &sy);
        wh = SESSIONS_MOUSE_PANE;
        m->has_pane = true;
        m->pane = wp;
        m->has_tab = true;
        m->tab = w;
        has_wp = true;
    } else if (statusat != -1 && y >= (uint32_t)statusat && y < (uint32_t)statusat + statuslines) {
        if (!mouse_status_range(core, client, s, x, y - (uint32_t)statusat, m, &wh)) {
            return PLATFORM_KEYC_UNKNOWN;
        }
    }

    // Not on the status line: a border, pane or scrollbar.
    if (wh == SESSIONS_MOUSE_NOWHERE) {
        cl = sessions_core_client(core, client);
        if (cl != nullptr && cl->mouse.scrolling_flag) {
            wh = SESSIONS_MOUSE_SCROLLBAR_SLIDER;
        } else {
            uint32_t px = x;
            uint32_t py = y;
            if (statusat == 0 && y >= statuslines) {
                py = y - statuslines;
            } else if (statusat > 0 && y >= (uint32_t)statusat) {
                py = (uint32_t)statusat - 1;
            }
            uint32_t ox;
            uint32_t oy;
            uint32_t sx;
            uint32_t sy;
            (void)sessions_tty_window_offset(core, client, &ox, &oy, &sx, &sy);
            m->ox = ox;
            m->oy = oy;
            sessions_log_debug("mouse window @%u at %u,%u (%ux%u)", w, ox, oy, sx, sy);
            if (px > sx || py > sy) {
                return PLATFORM_KEYC_UNKNOWN;
            }
            px += ox;
            py += oy;
            if (!sessions_tab_get_active_at(core, w, px, py, &wp)) {
                return PLATFORM_KEYC_UNKNOWN;
            }
            wh = mouse_in_pane(core, wp, px, py, &sl_mpos);
            if (wh == SESSIONS_MOUSE_PANE) {
                sessions_log_debug("mouse %u,%u on pane %%%u", x, y, wp);
            } else if (wh == SESSIONS_MOUSE_BORDER) {
                sessions_log_debug("mouse on pane %%%u border", wp);
            } else if (mouse_on_scrollbar(wh)) {
                sessions_log_debug("mouse on pane %%%u scrollbar", wp);
            }
            m->has_pane = true;
            m->pane = wp;
            const struct sessions_pane *p = sessions_core_pane(core, wp);
            m->has_tab = p != nullptr;
            m->tab = p != nullptr ? p->tab : 0;
            has_wp = true;
        }
    }

    // Reset the click type, or start a click timer.
    cl = sessions_core_client(core, client);
    if (cl == nullptr) {
        return PLATFORM_KEYC_UNKNOWN;
    }
    if (ty == MOUSE_TYPE_DOWN || ty == MOUSE_TYPE_SECOND || ty == MOUSE_TYPE_TRIPLE) {
        bool same_wp = cl->has_click_wp == m->has_pane && (!m->has_pane || cl->click_wp == m->pane);
        // Two tabs clicked one after the other are two clicks.
        bool same_tab = cl->has_click_tab == m->has_tab && (!m->has_tab || cl->click_tab == m->tab);
        if (ty != MOUSE_TYPE_DOWN &&
            (m->b != cl->click_button || (int32_t)wh != cl->click_where || !same_wp || !same_tab)) {
            ty = MOUSE_TYPE_DOWN;
            sessions_log_debug("click sequence reset at %u,%u", x, y);
            cl->flags &= ~SESSIONS_CLIENT_TRIPLECLICK;
            cl->flags |= SESSIONS_CLIENT_DOUBLECLICK;
        }
        if (ty != MOUSE_TYPE_TRIPLE) {
            cl->click_event = *m;
            cl->click_button = m->b;
            cl->click_where = (int32_t)wh;
            cl->has_click_wp = m->has_pane;
            cl->click_wp = m->has_pane ? m->pane : 0;
            cl->has_click_tab = m->has_tab;
            cl->click_tab = m->has_tab ? m->tab : 0;
            sessions_log_debug("click timer started");
            uint64_t id = mouse_click_timer(client);
            platform_reactor_cancel_timer(core->reactor, id);
            platform_reactor_timer(core->reactor, id, SESSIONS_MOUSE_CLICK_TIMEOUT);
        }
    }

    // Stop dragging.
    uint32_t drag_flag = cl->mouse.drag_flag;
    if (ty != MOUSE_TYPE_DRAG && ty != MOUSE_TYPE_WHEEL && ty != MOUSE_TYPE_DOUBLE && ty != MOUSE_TYPE_TRIPLE &&
        drag_flag != 0) {
        sessions_client_drag *release = cl->mouse.drag_release;
        if (release != nullptr) {
            release(core, client, m);
        }
        cl = sessions_core_client(core, client);
        if (cl == nullptr) {
            return PLATFORM_KEYC_UNKNOWN;
        }
        cl->mouse.drag_update = nullptr;
        cl->mouse.drag_release = nullptr;
        cl->mouse.scrolling_flag = false;
        cl->mouse.has_drag_pane = false;
        // End the drag with a MouseDragEnd key for the button that started it, where tmux spells
        // one; KEYC_MOUSE otherwise.
        bool ends = wh == SESSIONS_MOUSE_PANE || wh == SESSIONS_MOUSE_STATUS || wh == SESSIONS_MOUSE_STATUS_LEFT ||
                    wh == SESSIONS_MOUSE_STATUS_RIGHT || wh == SESSIONS_MOUSE_STATUS_DEFAULT ||
                    wh == SESSIONS_MOUSE_SCROLLBAR_SLIDER || wh == SESSIONS_MOUSE_BORDER;
        platform_key_code key = PLATFORM_KEYC_MOUSE;
        if (ends && !sessions_mouse_key(SESSIONS_MOUSE_NAME_DRAG_END, drag_flag - 1, wh, &key)) {
            key = PLATFORM_KEYC_MOUSE;
        }
        cl->mouse.drag_flag = 0;
        cl->mouse.slider_mpos = -1;
        return sessions_mouse_with_modifiers(key, b);
    }

    // Convert to a key binding.
    uint32_t button = sessions_mouse_buttons(b);
    platform_key_code key = PLATFORM_KEYC_UNKNOWN;
    bool found = false;
    switch (ty) {
    case MOUSE_TYPE_NONE:
        break;
    case MOUSE_TYPE_MOVE:
        found = mouse_move_key(core, s, w, wh, has_wp, wp, &key);
        break;
    case MOUSE_TYPE_DRAG:
        if (cl->mouse.drag_update != nullptr) {
            key = PLATFORM_KEYC_DRAGGING;
            found = true;
        } else {
            found = sessions_mouse_key(SESSIONS_MOUSE_NAME_DRAG, button, wh, &key);
        }
        // Begin the drag: the flag is the button plus one; grabbing the slider keeps where in it.
        cl->mouse.drag_flag = button + 1;
        if (!cl->mouse.scrolling_flag && wh == SESSIONS_MOUSE_SCROLLBAR_SLIDER) {
            cl->mouse.scrolling_flag = true;
            cl->mouse.slider_mpos = statusat == 0 ? (int32_t)(sl_mpos + statuslines) : (int32_t)sl_mpos;
        }
        break;
    case MOUSE_TYPE_WHEEL:
        if (!mouse_on_scrollbar(wh)) {
            found = sessions_mouse_key(button == SESSIONS_MOUSE_WHEEL_UP ? SESSIONS_MOUSE_NAME_WHEEL_UP
                                                                         : SESSIONS_MOUSE_NAME_WHEEL_DOWN,
                                       0, wh, &key);
        }
        break;
    case MOUSE_TYPE_UP:
        found = sessions_mouse_key(SESSIONS_MOUSE_NAME_UP, button, wh, &key);
        break;
    case MOUSE_TYPE_DOWN:
        found = sessions_mouse_key(SESSIONS_MOUSE_NAME_DOWN, button, wh, &key);
        break;
    case MOUSE_TYPE_SECOND:
        found = sessions_mouse_key(SESSIONS_MOUSE_NAME_SECOND, button, wh, &key);
        break;
    case MOUSE_TYPE_DOUBLE:
        found = sessions_mouse_key(SESSIONS_MOUSE_NAME_DOUBLE, button, wh, &key);
        break;
    case MOUSE_TYPE_TRIPLE:
        found = sessions_mouse_key(SESSIONS_MOUSE_NAME_TRIPLE, button, wh, &key);
        break;
    }
    return found ? sessions_mouse_with_modifiers(key, b) : PLATFORM_KEYC_UNKNOWN;
}

void sessions_client_mouse_over(struct sessions_core *core, uint32_t client, const uint32_t *pane) {
    struct sessions_client *cl = sessions_core_client(core, client);
    if (cl == nullptr) {
        return;
    }
    const bool had = cl->mouse.has_over;
    const uint32_t was = cl->mouse.over;
    cl->mouse.has_over = pane != nullptr;
    cl->mouse.over = pane != nullptr ? *pane : 0;
    if (had && (pane == nullptr || *pane != was)) {
        sessions_native_mouse_left(core, was);
    }
}

platform_key_code sessions_client_check_mouse(struct sessions_core *core, uint32_t client,
                                              struct sessions_client_key *event) {
    const platform_key_code key = mouse_key_of(core, client, event);
    if (event->key == PLATFORM_KEYC_MOUSE && mouse_is_move(&event->m)) {
        const bool in = (key & PLATFORM_KEYC_MASK_KEY) == PLATFORM_KEYC_MOUSEMOVE_PANE && event->m.has_pane;
        sessions_client_mouse_over(core, client, in ? &event->m.pane : nullptr);
    }
    return key;
}
