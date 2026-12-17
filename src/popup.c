// Popups (popup.c; the Rust's ui/popup.rs and the popup parts of ui/seams.rs): a program run in a
// box over a client, its output drawn there and the client's keys sent to it.
//
// From tmux's popup.c:
// Copyright (c) 2020 Nicholas Marriott <nicholas.marriott@gmail.com>
// ISC licence: see COPYING.
#include "sessions/popup.h"

#include "sessions/answer.h"
#include "sessions/client.h"
#include "sessions/command.h"
#include "sessions/core.h"
#include "sessions/format.h"
#include "sessions/format_draw.h"
#include "sessions/job.h"
#include "sessions/keys.h"
#include "sessions/layout.h"
#include "sessions/mouse.h"
#include "sessions/objects.h"
#include "sessions/options.h"
#include "sessions/pane.h"
#include "sessions/paste.h"
#include "sessions/resident.h"
#include "sessions/typed.h"
#include "sessions/server.h"
#include "sessions/session.h"
#include "sessions/status.h"
#include "sessions/style.h"
#include "sessions/tab.h"
#include "sessions/tty.h"
#include "vt/input_keys.h"
#include "vt/utf8.h"
#include "sessions/world_shell.h"

// --- The popups by number -----------------------------------------------------------------------

static struct sessions_popup *popup_find(const struct sessions_core *core, uint64_t id) {
    const struct sessions_ui_popup_entry *e = vt_map_find(&core->ui->popups, &id);
    return e == nullptr ? nullptr : e->popup;
}

static void popup_callback_drop(struct allocator *a, struct sessions_popup_callback *cb) {
    if (cb->drop != nullptr) {
        cb->drop(a, cb->data);
    }
    *cb = (struct sessions_popup_callback){0};
}

// Frees a popup and what it holds; its program is left alone.
static void popup_destroy(struct sessions_popup *pd) {
    struct allocator *a = pd->a;
    buf_drop(&pd->title);
    buf_drop(&pd->style);
    buf_drop(&pd->border_style);
    vt_screen_drop(&pd->screen);
    if (pd->ictx != nullptr) {
        vt_input_parser_drop(pd->ictx);
        ALLOC_DROP(a, pd->ictx, 1);
    }
    vt_colour_palette_drop(&pd->palette);
    buf_drop(&pd->paste);
    buf_drop(&pd->output);
    lang_free(a, &lang_picker_answer_desc, pd->pick);
    if (pd->has_md) {
        sessions_menu_data_drop(&pd->md);
    }
    popup_callback_drop(a, &pd->cb);
    ALLOC_DROP(a, pd, 1);
}

void sessions_popups_free_all(struct sessions_core *core) {
    struct vt_map *popups = &core->ui->popups;
    while (vt_map_count(popups) != 0) {
        struct sessions_ui_popup_entry e = *(struct sessions_ui_popup_entry *)vt_map_at(popups, 0);
        vt_map_remove_at(popups, 0);
        popup_destroy(e.popup);
    }
}

// --- Its styles ---------------------------------------------------------------------------------

// A colour style's colours over gc (style_set then style_parse): unchanged if it doesn't parse.
static void popup_apply_colours(struct vt_grid_cell *gc, str style) {
    struct sessions_style sy = sessions_style_from_cell(&vt_grid_default_cell);
    struct error err;
    if (sessions_style_parse(&sy, gc, style, &err) == status_ok) {
        gc->fg = sy.gc.fg;
        gc->bg = sy.gc.bg;
    }
}

// The cell an option's style makes (style_apply), a custom style's colours over it, and no
// attributes.
static void popup_style(const struct sessions_core *core, struct sessions_place place, str name,
                        const struct sessions_format_tree *ft, bool has_custom, const struct buf *custom,
                        struct vt_grid_cell *gc) {
    *gc = vt_grid_default_cell;
    struct sessions_style sy;
    if (sessions_options_string_to_style(core, place, name, ft, &sy)) {
        gc->fg = sy.gc.fg;
        gc->bg = sy.gc.bg;
        gc->us = sy.gc.us;
        gc->attr |= sy.gc.attr;
    }
    if (has_custom) {
        popup_apply_colours(gc, buf_str(custom));
    }
    gc->attr = 0;
}

// The options place a popup takes its styles from: the session's current tab (session nullptr for
// the client's).
static bool popup_tab_place(const struct sessions_core *core, const uint32_t *session, uint32_t client,
                            struct sessions_place *place) {
    uint32_t s;
    if (session != nullptr) {
        s = *session;
    } else {
        const struct sessions_client *c = sessions_core_client(core, client);
        if (c == nullptr || !c->has_session) {
            return false;
        }
        s = c->session;
    }
    const struct sessions_session *sess = sessions_core_session(core, s);
    uint32_t tab;
    if (sess == nullptr || !sessions_session_current_tab(sess, &tab)) {
        return false;
    }
    *place = (struct sessions_place){SESSIONS_PLACE_TAB, tab};
    return true;
}

// Its styles from the options again (popup_reapply_styles).
static void popup_reapply_styles(const struct sessions_core *core, struct sessions_popup *pd) {
    const struct sessions_client *c = sessions_core_client(core, pd->client);
    if (c == nullptr || !c->has_session) {
        return;
    }
    struct sessions_place place;
    if (!popup_tab_place(core, &c->session, pd->client, &place)) {
        return;
    }
    const struct sessions_session *s = sessions_core_session(core, c->session);
    struct sessions_winlink_ref wl = {c->session, s->current};
    struct sessions_format_tree ft;
    sessions_format_tree_init_defaults(&ft, core, nullptr, &pd->client, &c->session, s->has_current ? &wl : nullptr,
                                       nullptr);
    popup_style(core, place, STR("popup-style"), &ft, pd->has_style, &pd->style, &pd->defaults);
    popup_style(core, place, STR("popup-border-style"), &ft, pd->has_border_style, &pd->border_style,
                &pd->border_cell);
    sessions_format_tree_drop(&ft);
}

// The menu-border-lines / popup-border-lines choice as box lines (the table's order).
static enum vt_box_lines popup_box_lines(int64_t n) {
    switch (n) {
    case 0:
        return VT_BOX_LINES_SINGLE;
    case 1:
        return VT_BOX_LINES_DOUBLE;
    case 2:
        return VT_BOX_LINES_HEAVY;
    case 3:
        return VT_BOX_LINES_SIMPLE;
    case 4:
        return VT_BOX_LINES_ROUNDED;
    case 5:
        return VT_BOX_LINES_PADDED;
    case 6:
        return VT_BOX_LINES_NONE;
    default:
        return VT_BOX_LINES_DEFAULT;
    }
}

// --- Its program --------------------------------------------------------------------------------

// The size of the program's screen inside the border.
static void popup_inner(const struct sessions_popup *pd, uint32_t *sx, uint32_t *sy) {
    if (pd->border_lines == VT_BOX_LINES_NONE) {
        *sx = pd->sx;
        *sy = pd->sy;
        return;
    }
    *sx = pd->sx > 2 ? pd->sx - 2 : 0;
    *sy = pd->sy > 2 ? pd->sy - 2 : 0;
}

// Sends the program bytes.
static void popup_send(struct sessions_core *core, const struct sessions_popup *pd, str bytes) {
    if (pd->has_job) {
        sessions_job_write(core, pd->job, bytes);
    }
}

// Sends a resident's menu what it was given (taken).
static void popup_send_input(struct sessions_core *core, const struct sessions_popup *pd,
                             struct lang_menu_input *input) {
    if (pd->has_job) {
        sessions_job_resident_input(core, pd->job, input);
    } else {
        lang_free(core->a, &lang_menu_input_desc, input);
    }
}

// The floating pane a popup's app runs in (ORD-856); false for a program on a terminal or a
// resident's menu.
static bool popup_floating(const struct sessions_core *core, const struct sessions_popup *pd, uint32_t *pane) {
    return pd->has_job && sessions_job_floating(core, pd->job, pane);
}

// Sends the program pasted text: a resident's menu or an app as a paste, any other as bytes.
static void popup_send_paste(struct sessions_core *core, const struct sessions_popup *pd, str text) {
    uint32_t floating;
    if (popup_floating(core, pd, &floating)) {
        sessions_native_paste(core, floating, text);
        return;
    }
    if (!pd->resident) {
        popup_send(core, pd, text);
        return;
    }
    struct lang_paste *paste = lang_new(core->a, &lang_paste_desc);
    paste->text = lang_str_copy(core->a, text);
    struct lang_menu_input *input = lang_new(core->a, &lang_menu_input_desc);
    lang_menu_input_set_paste(input, paste);
    popup_send_input(core, pd, input);
}

// Tells the program its screen's new size.
static void popup_resize_program(struct sessions_core *core, const struct sessions_popup *pd, uint32_t sx,
                                 uint32_t sy) {
    if (pd->has_job) {
        sessions_job_resize(core, pd->job, sx, sy);
    }
}

// Resizes the program's screen to the popup's inside, and tells the program; a size with no inside
// (a bordered popup under 3 by 3) is left as it was.
static void popup_fit_screen(struct sessions_core *core, struct sessions_popup *pd, bool reflow) {
    if (pd->border_lines != VT_BOX_LINES_NONE && (pd->sx <= 2 || pd->sy <= 2)) {
        return;
    }
    uint32_t jx;
    uint32_t jy;
    popup_inner(pd, &jx, &jy);
    vt_screen_resize(&pd->screen, jx, jy, reflow);
    popup_resize_program(core, pd, jx, jy);
}

static void popup_close_menu(struct sessions_popup *pd) {
    if (pd->has_md) {
        sessions_menu_data_drop(&pd->md);
        pd->has_md = false;
    }
}

// The client's terminal size, 0 by 0 for none.
static void popup_client_size(const struct sessions_core *core, uint32_t client, uint32_t *sx, uint32_t *sy) {
    const struct sessions_client *c = sessions_core_client(core, client);
    *sx = c == nullptr ? 0 : c->tty->sx;
    *sy = c == nullptr ? 0 : c->tty->sy;
}

static void popup_redraw_overlay(struct sessions_core *core, uint32_t client) {
    struct sessions_client *c = sessions_core_client(core, client);
    if (c != nullptr) {
        c->flags |= SESSIONS_CLIENT_REDRAWOVERLAY;
    }
}

// Follows the client's new size (popup_resize_cb): as big as asked, but no bigger than the client,
// moved back onto it.
static void popup_follow_resize(struct sessions_core *core, struct sessions_popup *pd, uint32_t tsx, uint32_t tsy) {
    popup_close_menu(pd);
    pd->sy = pd->psy < tsy ? pd->psy : tsy;
    pd->sx = pd->psx < tsx ? pd->psx : tsx;
    pd->py = pd->ppy + pd->sy > tsy ? tsy - pd->sy : pd->ppy;
    pd->px = pd->ppx + pd->sx > tsx ? tsx - pd->sx : pd->ppx;
    popup_fit_screen(core, pd, false);
}

// A drag of the popup's border or with Meta: move it or size it (popup_handle_drag).
static void popup_handle_drag(struct sessions_core *core, struct sessions_popup *pd, const struct sessions_mouse *m) {
    uint32_t tsx;
    uint32_t tsy;
    popup_client_size(core, pd->client, &tsx, &tsy);
    if (!sessions_mouse_drag(m->b)) {
        pd->dragging = SESSIONS_POPUP_DRAG_OFF;
        return;
    }
    switch (pd->dragging) {
    case SESSIONS_POPUP_DRAG_OFF:
        return;
    case SESSIONS_POPUP_DRAG_MOVE: {
        uint32_t px;
        if (m->x < pd->dx) {
            px = 0;
        } else if (m->x - pd->dx + pd->sx > tsx) {
            px = tsx - pd->sx;
        } else {
            px = m->x - pd->dx;
        }
        uint32_t py;
        if (m->y < pd->dy) {
            py = 0;
        } else if (m->y - pd->dy + pd->sy > tsy) {
            py = tsy - pd->sy;
        } else {
            py = m->y - pd->dy;
        }
        pd->px = px;
        pd->py = py;
        pd->dx = m->x - pd->px;
        pd->dy = m->y - pd->py;
        pd->ppx = px;
        pd->ppy = py;
        sessions_server_redraw_client(core, pd->client);
        return;
    }
    case SESSIONS_POPUP_DRAG_SIZE: {
        uint32_t least = pd->border_lines == VT_BOX_LINES_NONE ? 1 : 3;
        if (m->x < pd->px + least || m->y < pd->py + least) {
            return;
        }
        pd->sx = m->x - pd->px;
        pd->sy = m->y - pd->py;
        pd->psx = pd->sx;
        pd->psy = pd->sy;
        uint32_t jx;
        uint32_t jy;
        popup_inner(pd, &jx, &jy);
        vt_screen_resize(&pd->screen, jx, jy, false);
        popup_resize_program(core, pd, jx, jy);
        sessions_server_redraw_client(core, pd->client);
        return;
    }
    }
}

// The popup's menu (popup_menu_items): close, paste, fill, centre, and into a pane; an internal
// popup's only close, fill and centre.
static void popup_open_menu(struct sessions_core *core, struct sessions_popup *pd, const struct sessions_mouse *m) {
    uint32_t sx;
    uint32_t sy;
    popup_client_size(core, pd->client, &sx, &sy);
    struct sessions_menu menu;
    sessions_menu_init(&menu, core->a, STR(""));
    str close = STR("Close");
    sessions_menu_add(&menu, &close, 'q', nullptr, sx);
    if ((pd->flags & SESSIONS_POPUP_INTERNAL) == 0) {
        const struct sessions_paste_buffer *pb = sessions_paste_top(core->buffers);
        if (pb != nullptr) {
            struct buf paste;
            buf_init(&paste, core->a);
            buf_format(&paste, "Paste #[underscore]%.*s", (int)pb->name.len, pb->name.ptr);
            str label = buf_str(&paste);
            sessions_menu_add(&menu, &label, 'p', nullptr, sx);
            buf_drop(&paste);
        }
    }
    sessions_menu_add(&menu, nullptr, PLATFORM_KEYC_NONE, nullptr, sx);
    str fill = STR("Fill Space");
    sessions_menu_add(&menu, &fill, 'F', nullptr, sx);
    str centre = STR("Centre");
    sessions_menu_add(&menu, &centre, 'C', nullptr, sx);
    if ((pd->flags & SESSIONS_POPUP_INTERNAL) == 0) {
        sessions_menu_add(&menu, nullptr, PLATFORM_KEYC_NONE, nullptr, sx);
        str horizontal = STR("To Horizontal Pane");
        sessions_menu_add(&menu, &horizontal, 'h', nullptr, sx);
        str vertical = STR("To Vertical Pane");
        sessions_menu_add(&menu, &vertical, 'v', nullptr, sx);
    }
    uint32_t half = (menu.width + 4) / 2;
    uint32_t x = m->x >= half ? m->x - half : 0;
    popup_close_menu(pd);
    pd->has_md = sessions_menu_prepare(core, pd->client, &pd->md, &menu, 0, 0, x, m->y, VT_BOX_LINES_DEFAULT);
}

// A popup's app made into a pane: its floating pane joins the layout beside the active pane, in
// the cell lc of tab t, with the popup's screen, and floats no more.
static bool popup_floating_to_pane(struct sessions_core *core, struct sessions_popup *pd, uint32_t t,
                                   sessions_cell_id lc) {
    uint32_t pane;
    if (!sessions_job_floating_release(core, pd->job, &pane)) {
        return false;
    }
    sessions_tab_adopt_pane(core, t, pane, nullptr, 0);
    sessions_layout_assign_pane(core, t, lc, pane, false);
    struct sessions_pane *p = sessions_core_pane(core, pane);
    vt_screen_set_title(&pd->screen, buf_str(&p->base.title));
    vt_screen_drop(&p->base);
    p->base = pd->screen;
    vt_screen_init(&pd->screen, pd->a, 1, 1, 0);
    vt_screen_resize(&p->base, p->sx, p->sy, true);
    sessions_native_resize(core, pane, p->sx, p->sy, 0, 0);
    buf_clear(&p->shell);
    buf_put(&p->shell, STR(SESSIONS_SHELL_ROLE));
    p->has_shell = true;
    sessions_tab_set_active_pane(core, t, pane, true);
    p = sessions_core_pane(core, pane);
    if (p != nullptr) {
        p->flags |= SESSIONS_PANE_CHANGED;
    }
    return true;
}

// Moves the popup's program into a new pane beside the client's active one (popup_make_pane's
// window_unzoom, layout_split_pane, window_add_pane, layout_assign_pane, job_transfer, the screen
// and title moved, the world's shell, window_set_active_pane): false when it can't.
static bool popup_to_pane(struct sessions_core *core, struct sessions_popup *pd, bool left_right) {
    const struct sessions_client *c = sessions_core_client(core, pd->client);
    if (c == nullptr || !c->has_session) {
        return false;
    }
    uint32_t s = c->session;
    const struct sessions_session *sess = sessions_core_session(core, s);
    uint32_t t;
    if (sess == nullptr || !sessions_session_current_tab(sess, &t)) {
        return false;
    }
    sessions_tab_unzoom(core, t, true);
    const struct sessions_tab *tab = sessions_core_tab(core, t);
    uint32_t wp;
    if (tab == nullptr || !sessions_tab_active_pane(tab, &wp)) {
        return false;
    }
    enum sessions_layout_type kind = left_right ? SESSIONS_LAYOUT_LEFTRIGHT : SESSIONS_LAYOUT_TOPBOTTOM;
    sessions_cell_id lc = sessions_layout_split_pane(core, wp, kind, false, 0, 0);
    if (lc == SESSIONS_NO_CELL) {
        return false;
    }
    uint32_t floating;
    if (popup_floating(core, pd, &floating)) {
        return popup_floating_to_pane(core, pd, t, lc);
    }
    uint32_t hlimit = (uint32_t)sessions_opts_session_number(core, &s, STR("history-limit"));
    uint32_t new_wp = sessions_tab_add_pane(core, t, nullptr, hlimit, 0);
    sessions_layout_assign_pane(core, t, lc, new_wp, false);

    // job_transfer, and window_pane_set_event: the terminal's output is the new pane's now.
    bool has_pid = false;
    uint32_t pid = 0;
    struct buf tty;
    buf_init(&tty, core->a);
    struct platform_pty *pty = nullptr;
    if (!sessions_job_transfer(core, pd->job, &has_pid, &pid, &tty, &pty)) {
        has_pid = false;
        pty = nullptr;
    }
    if (pty != nullptr) {
        platform_pty_retag(pty, sessions_source_encode((struct sessions_source){.kind = SESSIONS_SOURCE_PANE,
                                                                                .n = new_wp}));
    }
    struct sessions_pane *p = sessions_core_pane(core, new_wp);
    if (p == nullptr) {
        if (pty != nullptr) {
            platform_pty_close(pty);
        }
        buf_drop(&tty);
        return false;
    }
    p->has_pid = has_pid;
    p->pid = pid;
    buf_clear(&p->tty);
    buf_put(&p->tty, buf_str(&tty));
    buf_drop(&tty);
    p->pty = pty;
    // The popup's screen, under the new pane's title, at the pane's size; the popup keeps an empty
    // one.
    vt_screen_set_title(&pd->screen, buf_str(&p->base.title));
    vt_screen_drop(&p->base);
    p->base = pd->screen;
    vt_screen_init(&pd->screen, pd->a, 1, 1, 0);
    vt_screen_resize(&p->base, p->sx, p->sy, true);
    buf_clear(&p->shell);
    buf_put(&p->shell, STR(SESSIONS_SHELL_ROLE));
    p->has_shell = true;
    sessions_tab_set_active_pane(core, t, new_wp, true);
    p = sessions_core_pane(core, new_wp);
    if (p != nullptr) {
        p->flags |= SESSIONS_PANE_CHANGED;
    }
    return true;
}

// Moves the program into a pane (popup_make_pane): its terminal, screen and title go with it and
// the popup closes. A resident's menu has no terminal to move.
static void popup_make_pane(struct sessions_core *core, struct sessions_popup *pd, bool left_right) {
    if (!pd->has_job || pd->resident) {
        return;
    }
    if (popup_to_pane(core, pd, left_right)) {
        pd->has_job = false;
        pd->close = true;
    }
}

// A pick from the popup's menu (popup_menu_done).
static void popup_menu_done(struct sessions_core *core, struct sessions_popup *pd, platform_key_code key) {
    uint32_t client = pd->client;
    sessions_server_redraw_client(core, client);
    uint32_t tsx;
    uint32_t tsy;
    popup_client_size(core, client, &tsx, &tsy);
    switch (key) {
    case 'p': {
        const struct sessions_paste_buffer *pb = sessions_paste_top(core->buffers);
        if (pb != nullptr) {
            popup_send_paste(core, pd, buf_str(&pb->data));
        }
        break;
    }
    case 'F':
        pd->sx = tsx;
        pd->sy = tsy;
        pd->px = 0;
        pd->py = 0;
        sessions_server_redraw_client(core, client);
        break;
    case 'C':
        pd->px = tsx / 2 > pd->sx / 2 ? tsx / 2 - pd->sx / 2 : 0;
        pd->py = tsy / 2 > pd->sy / 2 ? tsy / 2 - pd->sy / 2 : 0;
        sessions_server_redraw_client(core, client);
        break;
    case 'h':
        popup_make_pane(core, pd, true);
        break;
    case 'v':
        popup_make_pane(core, pd, false);
        break;
    case 'q':
        pd->close = true;
        break;
    default:
        break;
    }
}

// Keeps the mouse's last place and button (popup_key_cb's `out`).
static int popup_remember(struct sessions_popup *pd, const struct sessions_mouse *m) {
    pd->lx = m->x;
    pd->ly = m->y;
    pd->lb = m->b;
    return 0;
}

// The key encoding's view of the world: the server's options, and a Unicode key's bytes.
static int64_t popup_key_global_option(void *self, str name) {
    return sessions_opts_server_number(self, name);
}

static void popup_key_unicode_bytes(void *self, uint32_t uc, struct buf *out) {
    (void)self;
    struct vt_utf8_data ud = vt_utf8_to_data(uc);
    buf_put(out, vt_utf8_bytes(&ud));
}

// What edge of the popup a click is on.
enum popup_edge : uint8_t {
    POPUP_EDGE_NONE,
    POPUP_EDGE_LEFT,
    POPUP_EDGE_RIGHT,
    POPUP_EDGE_TOP,
    POPUP_EDGE_BOTTOM,
};

// A key to the popup's menu (popup_key_cb's menu part): 1 closes the popup.
static int popup_menu_key(struct sessions_core *core, struct sessions_popup *pd,
                          const struct sessions_client_key *event) {
    bool picked = false;
    platform_key_code key = PLATFORM_KEYC_NONE;
    switch (sessions_menu_data_key(&pd->md, event->key, &event->m)) {
    case SESSIONS_MENU_KEEP:
        return 0;
    case SESSIONS_MENU_KEEP_REDRAW:
        popup_redraw_overlay(core, pd->client);
        return 0;
    case SESSIONS_MENU_CLOSE:
        break;
    case SESSIONS_MENU_CHOSEN: {
        int32_t choice = pd->md.choice;
        if (choice >= 0 && (size_t)choice < pd->md.menu.count) {
            const struct sessions_menu_item *item = &pd->md.menu.items[choice];
            str name = buf_str(&item->name);
            if (item->has_name && !(name.len != 0 && name.ptr[0] == '-')) {
                picked = true;
                key = item->key;
            }
        }
        break;
    }
    }
    popup_close_menu(pd);
    if (picked) {
        popup_menu_done(core, pd, key);
    }
    if (pd->close) {
        return 1;
    }
    sessions_server_redraw_client(core, pd->client);
    return 0;
}

// A key, click or paste given a resident's menu, typed (resident.h): a paste's keys are gathered
// until it ends and go as one Paste; a click is told where in the menu it was.
static void popup_resident_key(struct sessions_core *core, struct sessions_popup *pd, platform_key_code key,
                               const struct sessions_mouse *m, bool is_mouse) {
    struct allocator *a = core->a;
    platform_key_code bare = platform_key_key(key);
    if (bare == PLATFORM_KEYC_PASTE_START) {
        pd->pasting = true;
        buf_clear(&pd->paste);
        return;
    }
    if (bare == PLATFORM_KEYC_PASTE_END) {
        if (pd->pasting) {
            pd->pasting = false;
            popup_send_paste(core, pd, buf_str(&pd->paste));
            buf_clear(&pd->paste);
        }
        return;
    }
    if (pd->pasting && !is_mouse) {
        struct vt_utf8_data ud;
        if (bare < 0x80) {
            buf_put_byte(&pd->paste, (char)bare);
        } else if (platform_key_is_unicode(key) && bare <= 0x10ffff &&
                   vt_utf8_from_codepoint((uint32_t)bare, &ud)) {
            buf_put(&pd->paste, vt_utf8_bytes(&ud));
        }
        return;
    }
    struct lang_menu_input *input = nullptr;
    if (is_mouse) {
        // Inside, checked already.
        uint32_t d = pd->border_lines == VT_BOX_LINES_NONE ? 0 : 1;
        input = lang_new(a, &lang_menu_input_desc);
        lang_menu_input_set_mouse(input, sessions_typed_mouse(a, m, m->x - pd->px - d, m->y - pd->py - d));
    } else {
        struct lang_key *k;
        if (!sessions_typed_key(a, key, &k)) {
            return;
        }
        input = lang_new(a, &lang_menu_input_desc);
        lang_menu_input_set_key(input, k);
    }
    popup_send_input(core, pd, input);
}

// A key or mouse event (popup_key_cb): 1 closes the popup.
static int popup_key_event(struct sessions_core *core, struct sessions_popup *pd,
                           const struct sessions_client_key *event) {
    const struct sessions_mouse *m = &event->m;
    if (pd->has_md) {
        return popup_menu_key(core, pd, event);
    }

    bool is_mouse = platform_key_is_mouse(event->key);
    if (is_mouse) {
        if (pd->dragging != SESSIONS_POPUP_DRAG_OFF) {
            popup_handle_drag(core, pd, m);
            return popup_remember(pd, m);
        }
        if (m->x < pd->px || m->x > pd->px + pd->sx - 1 || m->y < pd->py || m->y > pd->py + pd->sy - 1) {
            if (sessions_mouse_buttons(m->b) == SESSIONS_MOUSE_BUTTON_3) {
                popup_open_menu(core, pd, m);
                popup_redraw_overlay(core, pd->client);
                return popup_remember(pd, m);
            }
            return 0;
        }
        enum popup_edge border = POPUP_EDGE_NONE;
        if (pd->border_lines != VT_BOX_LINES_NONE) {
            if (m->x == pd->px) {
                border = POPUP_EDGE_LEFT;
            } else if (m->x == pd->px + pd->sx - 1) {
                border = POPUP_EDGE_RIGHT;
            } else if (m->y == pd->py) {
                border = POPUP_EDGE_TOP;
            } else if (m->y == pd->py + pd->sy - 1) {
                border = POPUP_EDGE_BOTTOM;
            }
        }
        if ((m->b & SESSIONS_MOUSE_MASK_MODIFIERS) == 0 && sessions_mouse_buttons(m->b) == SESSIONS_MOUSE_BUTTON_3 &&
            (border == POPUP_EDGE_LEFT || border == POPUP_EDGE_TOP)) {
            popup_open_menu(core, pd, m);
            popup_redraw_overlay(core, pd->client);
            return popup_remember(pd, m);
        }
        if ((m->b & SESSIONS_MOUSE_MASK_MODIFIERS) == SESSIONS_MOUSE_MASK_META ||
            (border != POPUP_EDGE_NONE && !sessions_mouse_drag(m->lb))) {
            if (!sessions_mouse_drag(m->b)) {
                return popup_remember(pd, m);
            }
            if (sessions_mouse_buttons(m->lb) == SESSIONS_MOUSE_BUTTON_1) {
                pd->dragging = SESSIONS_POPUP_DRAG_MOVE;
            } else if (sessions_mouse_buttons(m->lb) == SESSIONS_MOUSE_BUTTON_3) {
                pd->dragging = SESSIONS_POPUP_DRAG_SIZE;
            }
            pd->dx = m->lx - pd->px;
            pd->dy = m->ly - pd->py;
            return popup_remember(pd, m);
        }
    }

    uint32_t closing = SESSIONS_POPUP_CLOSEEXIT | SESSIONS_POPUP_CLOSEEXITZERO | SESSIONS_POPUP_CLOSEEXITCANCEL;
    bool closes_on_exit = (pd->flags & closing) != 0;
    if ((!closes_on_exit || !pd->has_job) && (event->key == 0x1b || event->key == ('c' | PLATFORM_KEYC_CTRL))) {
        return 1;
    }
    if (!pd->has_job && (pd->flags & SESSIONS_POPUP_CLOSEANYKEY) != 0 && !is_mouse &&
        !platform_key_is_paste(event->key)) {
        return 1;
    }
    if (!pd->has_job) {
        return 0;
    }
    if (pd->resident) {
        popup_resident_key(core, pd, event->key, m, is_mouse);
        return 0;
    }
    struct buf out;
    buf_init(&out, core->a);
    uint32_t floating;
    if (popup_floating(core, pd, &floating)) {
        // A popup's app is sent what was typed, as a native pane's is: a click only as its mouse
        // mode asks.
        const struct sessions_pane *fp = sessions_core_pane(core, floating);
        uint32_t d = pd->border_lines == VT_BOX_LINES_NONE ? 0 : 1;
        if (!is_mouse) {
            sessions_native_key(core, floating, event->key);
        } else if (fp != nullptr && sessions_input_key_get_mouse(fp->base.mode, m, m->x - pd->px - d,
                                                                 m->y - pd->py - d, &out)) {
            sessions_native_mouse(core, floating, m, m->x - pd->px - d, m->y - pd->py - d);
        }
        buf_drop(&out);
        return 0;
    }
    if (is_mouse) {
        // Inside, checked already.
        uint32_t d = pd->border_lines == VT_BOX_LINES_NONE ? 0 : 1;
        if (sessions_input_key_get_mouse(pd->screen.mode, m, m->x - pd->px - d, m->y - pd->py - d, &out)) {
            popup_send(core, pd, buf_str(&out));
        }
        buf_drop(&out);
        return 0;
    }
    struct vt_input_key_env env = {
        .global_option = popup_key_global_option,
        .unicode_bytes = popup_key_unicode_bytes,
        .self = core,
    };
    if (vt_input_key(pd->screen.mode, &env, &out, event->key) == status_ok) {
        popup_send(core, pd, buf_str(&out));
    }
    buf_drop(&out);
    return 0;
}

// --- As an overlay ------------------------------------------------------------------------------
//
// The overlay's data is the popup's number.

// The parts of a row the popup, and its menu, leave visible (popup_check_cb).
static void popup_check(const struct sessions_core *core, uint32_t client, const void *data, uint32_t px, uint32_t py,
                        uint32_t nx, struct sessions_visible_ranges *out) {
    (void)client;
    const uint64_t *id = data;
    const struct sessions_popup *pd = popup_find(core, *id);
    out->count = 0;
    if (pd == nullptr) {
        sessions_visible_ranges_push(out, px, nx);
        return;
    }
    if (!pd->has_md) {
        sessions_overlay_range(pd->px, pd->py, pd->sx, pd->sy, px, py, nx, out);
        return;
    }
    // What the menu leaves, then what the popup leaves of each part.
    struct sessions_visible_ranges mr;
    sessions_menu_data_check(&pd->md, px, py, nx, &mr);
    for (size_t i = 0; i < mr.count; i++) {
        struct sessions_visible_ranges r;
        sessions_overlay_range(pd->px, pd->py, pd->sx, pd->sy, mr.ranges[i].px, py, mr.ranges[i].nx, &r);
        for (size_t j = 0; j < r.count; j++) {
            if (r.ranges[j].nx != 0) {
                sessions_visible_ranges_push(out, r.ranges[j].px, r.ranges[j].nx);
            }
        }
    }
}

// The program's cursor, or the menu's (popup_mode_cb).
static bool popup_mode(struct sessions_core *core, uint32_t client, void *data, uint32_t *mode, uint32_t *cx,
                       uint32_t *cy) {
    (void)client;
    const uint64_t *id = data;
    const struct sessions_popup *pd = popup_find(core, *id);
    if (pd == nullptr) {
        return false;
    }
    if (pd->has_md) {
        sessions_menu_data_cursor(&pd->md, mode, cx, cy);
        return true;
    }
    uint32_t d = pd->border_lines == VT_BOX_LINES_NONE ? 0 : 1;
    *mode = pd->screen.mode;
    *cx = pd->px + d + pd->screen.cx;
    *cy = pd->py + d + pd->screen.cy;
    return true;
}

// The format_draw the box's title calls.
static void popup_format_draw(void *arg, struct vt_screen_write *w, struct vt_write_target *h,
                              const struct vt_grid_cell *gc, uint32_t width, str text) {
    struct allocator *a = arg;
    sessions_format_draw_text(a, w, h, gc, width, text, nullptr);
}

// Draws the box, the program's screen in it, and its menu over (popup_draw_cb).
static void popup_draw(struct sessions_core *core, uint32_t client, void *data) {
    const uint64_t *id = data;
    struct sessions_popup *pd = popup_find(core, *id);
    if (pd == nullptr) {
        return;
    }
    popup_reapply_styles(core, pd);

    struct vt_screen s;
    vt_screen_init(&s, core->a, pd->sx, pd->sy, 0);
    struct vt_write_target t = {.screen = &s, .ops = nullptr, .self = nullptr};
    struct vt_screen_write w;
    vt_screen_write_start(&w, &t);
    vt_screen_write_clear_screen(&w, &t, 8);
    if (pd->border_lines == VT_BOX_LINES_NONE) {
        vt_screen_write_cursor_move(&w, &t, 0, 0, false);
        vt_screen_write_fast_copy(&w, &t, &pd->screen, 0, 0, pd->sx, pd->sy);
    } else if (pd->sx > 2 && pd->sy > 2) {
        str title = buf_str(&pd->title);
        struct vt_format_draw draw = {.draw = popup_format_draw, .arg = core->a};
        vt_screen_write_box(&w, &t, pd->sx, pd->sy, pd->border_lines, &pd->border_cell,
                                  pd->has_title ? &title : nullptr, &draw);
        vt_screen_write_cursor_move(&w, &t, 1, 1, false);
        vt_screen_write_fast_copy(&w, &t, &pd->screen, 0, 0, pd->sx - 2, pd->sy - 2);
    }
    vt_screen_write_stop(&w, &t);

    struct vt_grid_cell defaults = pd->defaults;
    if (defaults.fg == 8) {
        defaults.fg = pd->palette.fg;
    }
    if (defaults.bg == 8) {
        defaults.bg = pd->palette.bg;
    }
    struct sessions_ttyw tw;
    if (sessions_ttyw_get(core, client, &tw)) {
        struct sessions_tty_src src = {.given = &s};
        for (uint32_t i = 0; i < pd->sy; i++) {
            sessions_ttyw_draw_line(&tw, src, 0, i, pd->sx, pd->px, pd->py + i, &defaults, &pd->palette);
        }
    }
    vt_screen_drop(&s);
    if (pd->has_md) {
        sessions_menu_data_draw(core, client, &pd->md);
    }
}

static int popup_key(struct sessions_core *core, uint32_t client, void *data, const struct sessions_client_key *event) {
    (void)client;
    const uint64_t *id = data;
    struct sessions_popup *pd = popup_find(core, *id);
    if (pd == nullptr) {
        return 1;
    }
    return popup_key_event(core, pd, event);
}

static void popup_resize(struct sessions_core *core, uint32_t client, void *data) {
    const uint64_t *id = data;
    struct sessions_popup *pd = popup_find(core, *id);
    if (pd == nullptr) {
        return;
    }
    uint32_t tsx;
    uint32_t tsy;
    popup_client_size(core, client, &tsx, &tsy);
    popup_follow_resize(core, pd, tsx, tsy);
}

// A tool's popup is answered as it closes, with its program's exit and what a resident's menu gave
// as its output, and a command-line client without a session exits with its status
// (answer_popup_closed, the client's retval).
static void popup_answer_closed(struct sessions_core *core, uint64_t item, int32_t status, str output) {
    struct sessions_item *it = sessions_queue_find(core, item);
    if (it == nullptr) {
        return;
    }
    sessions_item_answer(it, sessions_answer_popup(core->a, status, output));
    if (it->has_client) {
        struct sessions_client *c = sessions_core_client(core, it->client);
        if (c != nullptr && !c->has_session) {
            c->retval = status;
        }
    }
}

// It closed (popup_free_cb): its answer is given, the waiting item goes on, and its program ends.
static void popup_free(struct sessions_core *core, uint32_t client, void *data) {
    (void)client;
    const uint64_t *id = data;
    struct sessions_ui_popup_entry e;
    if (!vt_map_remove(&core->ui->popups, id, &e)) {
        return;
    }
    struct sessions_popup *pd = e.popup;
    if (pd->cb.closed != nullptr) {
        sessions_popup_closed *closed = pd->cb.closed;
        pd->cb.closed = nullptr;
        closed(core, pd->status, pd->pick, buf_str(&pd->output), pd->cb.data);
    }
    bool answered = pd->cb.answers;
    popup_callback_drop(pd->a, &pd->cb);
    if (pd->has_item) {
        pd->has_item = false;
        // A tool's popup is answered as it closes, with its status.
        if (!answered) {
            popup_answer_closed(core, pd->item, pd->status, buf_str(&pd->output));
        }
        sessions_queue_continue(core, pd->item);
    }
    if (pd->has_job) {
        pd->has_job = false;
        sessions_job_free(core, pd->job);
    }
    popup_destroy(pd);
}

static void popup_overlay_drop(struct allocator *a, void *data) {
    uint64_t *id = data;
    ALLOC_DROP(a, id, 1);
}

static const struct sessions_overlay_ops popup_overlay_ops = {
    .check = popup_check,
    .mode = popup_mode,
    .draw = popup_draw,
    .key = popup_key,
    .resize = popup_resize,
    .free = popup_free,
    .drop = popup_overlay_drop,
};

// --- Finding and changing one -------------------------------------------------------------------

static bool popup_client_has_overlay(const struct sessions_core *core, uint32_t client) {
    const struct sessions_client *c = sessions_core_client(core, client);
    return c != nullptr && c->overlay != nullptr;
}

// The first popup on a client, whatever its overlay; nullptr for none.
static struct sessions_popup *popup_on_client(const struct sessions_core *core, uint32_t client) {
    size_t n = vt_map_count(&core->ui->popups);
    for (size_t i = 0; i < n; i++) {
        const struct sessions_ui_popup_entry *e = vt_map_at(&core->ui->popups, i);
        if (e->popup->client == client) {
            return e->popup;
        }
    }
    return nullptr;
}

bool sessions_popup_present(const struct sessions_core *core, uint32_t client) {
    return popup_on_client(core, client) != nullptr && popup_client_has_overlay(core, client);
}

bool sessions_popup_of_client(const struct sessions_core *core, uint32_t client, uint64_t *id) {
    if (!popup_client_has_overlay(core, client)) {
        return false;
    }
    const struct sessions_popup *pd = popup_on_client(core, client);
    if (pd == nullptr) {
        return false;
    }
    *id = pd->id;
    return true;
}

bool sessions_popup_take_item(struct sessions_core *core, uint32_t client, uint64_t *item) {
    uint64_t id;
    if (!sessions_popup_of_client(core, client, &id)) {
        return false;
    }
    struct sessions_popup *pd = popup_find(core, id);
    if (pd == nullptr || !pd->has_item) {
        return false;
    }
    pd->has_item = false;
    *item = pd->item;
    return true;
}

// A style's colours over a cell, parsed over the cell itself (popup_modify's style_parse).
static void popup_modify_colours(struct vt_grid_cell *gc, str style) {
    struct vt_grid_cell base = *gc;
    struct sessions_style sy = sessions_style_from_cell(&base);
    struct error err;
    if (sessions_style_parse(&sy, &base, style, &err) == status_ok) {
        gc->fg = sy.gc.fg;
        gc->bg = sy.gc.bg;
    }
}

static void popup_set_buf(struct buf *b, bool *has, str value) {
    buf_clear(b);
    buf_put(b, value);
    *has = true;
}

bool sessions_popup_modify(struct sessions_core *core, uint32_t client, const str *title, const str *style,
                           const str *border_style, enum vt_box_lines lines, const uint32_t *flags) {
    uint64_t id;
    if (!sessions_popup_of_client(core, client, &id)) {
        return false;
    }
    struct sessions_popup *pd = popup_find(core, id);
    if (pd == nullptr) {
        return false;
    }
    if (title != nullptr) {
        popup_set_buf(&pd->title, &pd->has_title, *title);
    }
    if (border_style != nullptr) {
        popup_set_buf(&pd->border_style, &pd->has_border_style, *border_style);
        popup_modify_colours(&pd->border_cell, *border_style);
    }
    if (style != nullptr) {
        popup_set_buf(&pd->style, &pd->has_style, *style);
        popup_modify_colours(&pd->defaults, *style);
    }
    if (lines != VT_BOX_LINES_DEFAULT) {
        if (lines == VT_BOX_LINES_NONE && pd->border_lines != lines) {
            vt_screen_resize(&pd->screen, pd->sx, pd->sy, true);
            popup_resize_program(core, pd, pd->sx, pd->sy);
        } else if (pd->border_lines == VT_BOX_LINES_NONE && pd->border_lines != lines) {
            uint32_t jx = pd->sx > 2 ? pd->sx - 2 : 0;
            uint32_t jy = pd->sy > 2 ? pd->sy - 2 : 0;
            vt_screen_resize(&pd->screen, jx, jy, true);
            popup_resize_program(core, pd, jx, jy);
        }
        pd->border_lines = lines;
        sessions_tty_resize(core, client);
    }
    if (flags != nullptr) {
        pd->flags = *flags;
    }
    sessions_server_redraw_client(core, client);
    return true;
}

// --- Making one ---------------------------------------------------------------------------------

// A palette from the global tab options' pane-colours (colour_palette_from_option).
static void popup_palette_from_options(const struct sessions_core *core, struct vt_colour_palette *p) {
    struct sessions_place place = {SESSIONS_PLACE_GLOBAL_TAB, 0};
    const struct sessions_option_item *o = sessions_options_get_item(core, place, STR("pane-colours"), nullptr);
    struct vt_colour_item *items = nullptr;
    size_t count = 0;
    size_t n = 0;
    if (o != nullptr && o->value.kind == SESSIONS_VALUE_ARRAY) {
        n = vt_map_count(&o->value.array);
    }
    if (n != 0) {
        items = ALLOC(core->a, struct vt_colour_item, n);
        for (size_t i = 0; i < n; i++) {
            const struct sessions_option_array_item *item = vt_map_at(&o->value.array, i);
            if (item->value.kind == SESSIONS_VALUE_NUMBER) {
                items[count] = (struct vt_colour_item){.n = item->idx, .c = (int32_t)item->value.number};
                count++;
            }
        }
    }
    vt_colour_palette_from_option(p, items, count);
    if (items != nullptr) {
        ALLOC_DROP(core->a, items, n);
    }
}

// A popup on a client, its program not yet started (popup_new): nullptr if it doesn't fit, cb then
// dropped. cb is taken.
static struct sessions_popup *popup_new(struct sessions_core *core, uint32_t client,
                                        const struct sessions_popup_spec *spec, const struct sessions_popup_callback *cb) {
    struct sessions_popup_callback own = cb == nullptr ? (struct sessions_popup_callback){0} : *cb;
    struct sessions_place place;
    if (!popup_tab_place(core, spec->session, client, &place)) {
        popup_callback_drop(core->a, &own);
        return nullptr;
    }
    enum vt_box_lines lines = spec->lines;
    if (lines == VT_BOX_LINES_DEFAULT) {
        lines = popup_box_lines(sessions_options_get_number(core, place, STR("popup-border-lines")));
    }
    uint32_t sx = spec->sx;
    uint32_t sy = spec->sy;
    uint32_t jx = sx;
    uint32_t jy = sy;
    bool fits;
    if (lines == VT_BOX_LINES_NONE) {
        fits = sx >= 1 && sy >= 1;
    } else {
        fits = sx >= 3 && sy >= 3;
        jx = sx - 2;
        jy = sy - 2;
    }
    uint32_t tsx;
    uint32_t tsy;
    popup_client_size(core, client, &tsx, &tsy);
    if (!fits || tsx < sx || tsy < sy) {
        popup_callback_drop(core->a, &own);
        return nullptr;
    }

    struct sessions_popup *pd = ALLOC_ZEROED(core->a, struct sessions_popup, 1);
    pd->a = core->a;
    pd->client = client;
    pd->flags = spec->flags;
    buf_init(&pd->title, core->a);
    buf_init(&pd->style, core->a);
    buf_init(&pd->border_style, core->a);
    buf_init(&pd->paste, core->a);
    buf_init(&pd->output, core->a);
    if (spec->title != nullptr) {
        popup_set_buf(&pd->title, &pd->has_title, *spec->title);
    }
    if (spec->style != nullptr) {
        popup_set_buf(&pd->style, &pd->has_style, *spec->style);
    }
    if (spec->border_style != nullptr) {
        popup_set_buf(&pd->border_style, &pd->has_border_style, *spec->border_style);
    }
    if (spec->item != nullptr) {
        pd->has_item = true;
        pd->item = *spec->item;
    }
    popup_style(core, place, STR("popup-border-style"), nullptr, pd->has_border_style, &pd->border_style,
                &pd->border_cell);
    popup_style(core, place, STR("popup-style"), nullptr, pd->has_style, &pd->style, &pd->defaults);
    pd->border_lines = lines;

    vt_screen_init(&pd->screen, core->a, jx, jy, 0);
    struct sessions_place global = {SESSIONS_PLACE_GLOBAL_TAB, 0};
    int32_t colour = (int32_t)sessions_options_get_number(core, global, STR("cursor-colour"));
    uint32_t style = (uint32_t)sessions_options_get_number(core, global, STR("cursor-style"));
    vt_screen_set_default_cursor(&pd->screen, colour, style);
    vt_colour_palette_init(&pd->palette, core->a);
    popup_palette_from_options(core, &pd->palette);

    core->ui->next_popup++;
    pd->id = core->ui->next_popup;
    // The status of a program that never said: hung up.
    pd->status = 128 + 1;
    pd->cb = own;
    pd->px = spec->px;
    pd->py = spec->py;
    pd->sx = sx;
    pd->sy = sy;
    pd->ppx = spec->px;
    pd->ppy = spec->py;
    pd->psx = sx;
    pd->psy = sy;
    pd->dragging = SESSIONS_POPUP_DRAG_OFF;
    return pd;
}

// The pane the client's popup is over, plus one: what its program's programs answer as
// (which-world).
static uint32_t popup_over_pane(const struct sessions_core *core, uint32_t client) {
    uint32_t pane;
    return sessions_client_get_pane(core, client, &pane) ? pane + 1 : 0;
}

// Shows a popup whose program has started (popup_show), with a parser for its output.
static uint64_t popup_show(struct sessions_core *core, struct sessions_popup *pd) {
    uint64_t id = pd->id;
    uint32_t client = pd->client;
    pd->ictx = ALLOC(core->a, struct vt_input_parser, 1);
    vt_input_parser_init(pd->ictx, core->a);
    bool added;
    struct sessions_ui_popup_entry *e = vt_map_put(&core->ui->popups, &id, &added);
    e->id = id;
    e->popup = pd;
    uint64_t *handle = ALLOC(core->a, uint64_t, 1);
    *handle = id;
    struct sessions_overlay overlay = {.ops = &popup_overlay_ops, .data = handle};
    sessions_client_set_overlay(core, client, 0, &overlay);
    return id;
}

// The job's answers, given the popup's number.
static void popup_job_update(struct sessions_core *core, uint32_t job, void *data) {
    const uint64_t *id = data;
    struct buf bytes;
    buf_init(&bytes, core->a);
    sessions_job_take_input(core, job, &bytes);
    sessions_popup_program_output(core, *id, buf_str(&bytes));
    buf_drop(&bytes);
}

static void popup_draw_cells(struct sessions_core *core, struct sessions_popup *pd, const struct lang_draw *draw);

static void popup_job_draw(struct sessions_core *core, uint32_t job, const struct lang_draw *draw, void *data) {
    (void)job;
    const uint64_t *id = data;
    struct sessions_popup *pd = popup_find(core, *id);
    if (pd != nullptr) {
        popup_draw_cells(core, pd, draw);
    }
}

static void popup_job_complete(struct sessions_core *core, uint32_t job, void *data) {
    const uint64_t *id = data;
    struct platform_exit_status st;
    int32_t status = 0;
    if (sessions_job_status(core, job, &st)) {
        status = st.code;
    }
    // A resident's menu's output and pick are its end's: the popup keeps them for its answer.
    struct sessions_popup *pd = popup_find(core, *id);
    if (pd != nullptr && pd->resident) {
        sessions_job_take_input(core, job, &pd->output);
        lang_free(core->a, &lang_picker_answer_desc, pd->pick);
        pd->pick = sessions_job_resident_take_pick(core, job);
    }
    sessions_popup_program_ended(core, *id, status);
}

static void popup_job_data_free(struct allocator *a, void *data) {
    uint64_t *id = data;
    ALLOC_DROP(a, id, 1);
}

static struct sessions_job_callbacks popup_job_callbacks(struct sessions_core *core, uint64_t id) {
    uint64_t *data = ALLOC(core->a, uint64_t, 1);
    *data = id;
    return (struct sessions_job_callbacks){
        .update = popup_job_update,
        .complete = popup_job_complete,
        .draw = popup_job_draw,
        .free = popup_job_data_free,
        .data = data,
    };
}

// The item was queued for no client (a hook's or config file's).
static bool popup_item_has_no_client(struct sessions_core *core, uint64_t item) {
    const struct sessions_item *it = sessions_queue_find(core, item);
    return it != nullptr && !it->has_client;
}

bool sessions_popup_display(struct sessions_core *core, uint32_t client, const struct sessions_popup_spec *spec,
                            const struct sessions_popup_run *run, const struct sessions_popup_callback *cb,
                            uint64_t *id) {
    struct sessions_popup *pd = popup_new(core, client, spec, cb);
    if (pd == nullptr) {
        return false;
    }
    uint32_t jx;
    uint32_t jy;
    popup_inner(pd, &jx, &jy);
    uint32_t flags = SESSIONS_JOB_NOWAIT | SESSIONS_JOB_PTY | SESSIONS_JOB_KEEPWRITE | SESSIONS_JOB_DEFAULTSHELL;
    // A hook's or config file's: the global queue waits for it.
    if (spec->item != nullptr && popup_item_has_no_client(core, *spec->item)) {
        flags |= SESSIONS_JOB_HOLDSQUEUE;
    }
    struct sessions_job_run r = {
        .cmd = run->shell,
        .argv = run->argv,
        .argc = run->argc,
        .environment = run->environment,
        .session = spec->session,
        .cwd = run->cwd,
        .flags = flags,
        .sx = jx,
        .sy = jy,
    };
    struct sessions_job_callbacks jcb = popup_job_callbacks(core, pd->id);
    uint32_t job;
    if (!sessions_job_run(core, &r, &jcb, &job)) {
        popup_destroy(pd);
        return false;
    }
    pd->has_job = true;
    pd->job = job;
    uint32_t over = popup_over_pane(core, client);
    if (over != 0) {
        sessions_job_set_pane(core, job, over);
    }
    *id = popup_show(core, pd);
    return true;
}

bool sessions_popup_display_resident(struct sessions_core *core, uint32_t client,
                                     const struct sessions_popup_spec *spec, const str *argv, size_t argc,
                                     const str *cwd, const struct lang_row *rows, size_t row_count,
                                     const struct sessions_popup_callback *cb, uint64_t *id) {
    if (argc == 0) {
        struct sessions_popup_callback own = cb == nullptr ? (struct sessions_popup_callback){0} : *cb;
        popup_callback_drop(core->a, &own);
        return false;
    }
    struct sessions_popup_spec bare = *spec;
    bare.title = nullptr;
    bare.style = nullptr;
    bare.border_style = nullptr;
    struct sessions_popup *pd = popup_new(core, client, &bare, cb);
    if (pd == nullptr) {
        return false;
    }
    uint32_t jx;
    uint32_t jy;
    popup_inner(pd, &jx, &jy);
    struct sessions_job_callbacks jcb = popup_job_callbacks(core, pd->id);
    uint32_t job;
    if (!sessions_job_run_resident(core, argv[0], &argv[1], argc - 1, cwd, &jcb, jx, jy, rows, row_count, &job)) {
        popup_destroy(pd);
        return false;
    }
    pd->resident = true;
    pd->has_job = true;
    pd->job = job;
    uint32_t over = popup_over_pane(core, client);
    if (over != 0) {
        sessions_job_set_pane(core, job, over);
    }
    *id = popup_show(core, pd);
    return true;
}

// --- Its program's output -----------------------------------------------------------------------

// The client's overlay while a popup's program output is parsed: only the popup's menu, if it has
// one, covers anything (c->overlay_check = menu_check_cb or NULL). Its data is the popup.
static void popup_parsing_check(const struct sessions_core *core, uint32_t client, const void *data, uint32_t px,
                                uint32_t py, uint32_t nx, struct sessions_visible_ranges *out) {
    (void)core;
    (void)client;
    const struct sessions_popup *pd = data;
    out->count = 0;
    if (pd->has_md) {
        sessions_menu_data_check(&pd->md, px, py, nx, out);
        return;
    }
    sessions_visible_ranges_push(out, px, nx);
}

static void popup_parsing_draw(struct sessions_core *core, uint32_t client, void *data) {
    (void)core;
    (void)client;
    (void)data;
}

static const struct sessions_overlay_ops popup_parsing_ops = {
    .check = popup_parsing_check,
    .draw = popup_parsing_draw,
};

// What a popup's parser writes and asks: the popup's screen, with each terminal command drawn for
// the popup's client (screen_write_start_callback with popup_init_ctx_cb), and the popup.
struct popup_target {
    struct vt_input_writer wr;
    struct sessions_core *core;
    struct sessions_popup *pd;
};

// popup_redraw_cb: the popup is drawn again whole.
static void popup_redraw_cb(void *owner, const struct vt_tty_ctx *ctx) {
    struct sessions_core *core = owner;
    if (ctx->target.kind == VT_CTX_TARGET_OVERLAY) {
        popup_redraw_overlay(core, ctx->target.id);
    }
}

// popup_set_client_cb: only the popup's client, unless it redraws the overlay anyway, at the
// popup's place inside its border.
static int popup_set_client_cb(void *owner, struct vt_tty_ctx *ctx, uint32_t client) {
    struct sessions_core *core = owner;
    if (ctx->target.kind != VT_CTX_TARGET_OVERLAY || client != ctx->target.id) {
        return 0;
    }
    const struct sessions_client *c = sessions_core_client(core, client);
    if (c == nullptr || (c->flags & SESSIONS_CLIENT_REDRAWOVERLAY) != 0) {
        return 0;
    }
    uint64_t id;
    if (!sessions_popup_of_client(core, client, &id)) {
        return 0;
    }
    const struct sessions_popup *pd = popup_find(core, id);
    if (pd == nullptr) {
        return 0;
    }
    ctx->bigger = false;
    ctx->wox = 0;
    ctx->woy = 0;
    ctx->wsx = c->tty->sx;
    ctx->wsy = c->tty->sy;
    uint32_t d = pd->border_lines == VT_BOX_LINES_NONE ? 0 : 1;
    ctx->xoff = pd->px + d;
    ctx->rxoff = pd->px + d;
    ctx->yoff = pd->py + d;
    ctx->ryoff = pd->py + d;
    return 1;
}

// popup_init_ctx_cb, then tty_write with the popup's screen and palette.
static void popup_write_tty(void *self, enum vt_tty_cmd cmd, struct vt_tty_ctx *ctx) {
    struct popup_target *pt = self;
    ctx->defaults = pt->pd->defaults;
    ctx->redraw = popup_redraw_cb;
    ctx->set_client = popup_set_client_cb;
    ctx->target = (struct vt_ctx_target){.kind = VT_CTX_TARGET_OVERLAY, .id = pt->pd->client};
    sessions_tty_write_screen(pt->core, cmd, ctx, &pt->pd->screen, &pt->pd->palette);
}

static const struct vt_write_target_ops popup_write_ops = {
    .tty = popup_write_tty,
};

// input.c's context for a popup (input_init(NULL, the job's event, &pd->palette, c)): no pane;
// replies go to its program.
static void popup_sixel(void *self, str data, uint32_t p2, int32_t bg) {
    // A sixel image is placed at a pane's tab's cell size: a popup has none.
    (void)self;
    (void)data;
    (void)p2;
    (void)bg;
}

static bool popup_kitty(void *self, str data, struct buf *reply) {
    (void)self;
    (void)data;
    (void)reply;
    return false;
}

// The popup's client's tty_set_selection.
static bool popup_set_selection(void *self, str flags, str data) {
    struct popup_target *pt = self;
    if (sessions_core_client(pt->core, pt->pd->client) == nullptr) {
        return false;
    }
    struct sessions_ttyw tw;
    if (sessions_ttyw_get(pt->core, pt->pd->client, &tw)) {
        sessions_ttyw_set_selection(&tw, flags, data);
    }
    return true;
}

static bool popup_is_pane(void *self) {
    (void)self;
    return false;
}

static int64_t popup_pane_option(void *self, str name) {
    (void)self;
    (void)name;
    return 0;
}

static int64_t popup_global_option(void *self, str name) {
    struct popup_target *pt = self;
    return sessions_opts_server_number(pt->core, name);
}

// input_reply: to the popup's program.
static void popup_reply(void *self, str bytes) {
    struct popup_target *pt = self;
    popup_send(pt->core, pt->pd, bytes);
}

static void popup_bell(void *self) {
    (void)self;
}

static void popup_title_changed(void *self) {
    (void)self;
}

static void popup_path_changed(void *self, bool changed) {
    (void)self;
    (void)changed;
}

static void popup_rename_tab(void *self, const str *name) {
    (void)self;
    (void)name;
}

static bool popup_has_palette(void *self) {
    (void)self;
    return true;
}

static int32_t popup_palette_get(void *self, int32_t n) {
    struct popup_target *pt = self;
    return vt_colour_palette_get(&pt->pd->palette, n);
}

static bool popup_palette_set(void *self, int32_t n, int32_t colour) {
    struct popup_target *pt = self;
    return vt_colour_palette_set(&pt->pd->palette, n, colour);
}

static void popup_palette_clear(void *self) {
    struct popup_target *pt = self;
    vt_colour_palette_clear(&pt->pd->palette);
}

static void popup_palette_set_fg(void *self, int32_t colour) {
    struct popup_target *pt = self;
    pt->pd->palette.fg = colour;
}

static void popup_palette_set_bg(void *self, int32_t colour) {
    struct popup_target *pt = self;
    pt->pd->palette.bg = colour;
}

static void popup_pane_flags(void *self, uint32_t flags) {
    (void)self;
    (void)flags;
}

static enum vt_theme popup_theme(void *self) {
    struct popup_target *pt = self;
    return sessions_pane_get_theme(pt->core, nullptr);
}

static void popup_set_last_theme(void *self, enum vt_theme theme) {
    (void)self;
    (void)theme;
}

static void popup_pixel_size(void *self, uint32_t *x, uint32_t *y) {
    (void)self;
    *x = 0;
    *y = 0;
}

static int32_t popup_no_colour(void *self) {
    (void)self;
    return -1;
}

static int32_t popup_default_fg(void *self) {
    struct popup_target *pt = self;
    return pt->pd->defaults.fg;
}

static void popup_paste_add(void *self, str data) {
    struct popup_target *pt = self;
    sessions_paste_add(pt->core, nullptr, data);
}

static bool popup_paste_top(void *self, struct buf *out) {
    struct popup_target *pt = self;
    const struct sessions_paste_buffer *pb = sessions_paste_top(pt->core->buffers);
    if (pb == nullptr) {
        return false;
    }
    buf_put(out, buf_str(&pb->data));
    return true;
}

static bool popup_pane_message(void *self, str data) {
    (void)self;
    (void)data;
    return false;
}

static str popup_version(void *self) {
    (void)self;
    return sessions_version();
}

static bool popup_request_client(void *self, uint32_t *client) {
    (void)self;
    (void)client;
    return false;
}

static bool popup_client_palette(void *self, uint32_t client, int32_t index, int32_t *colour) {
    (void)self;
    (void)client;
    (void)index;
    (void)colour;
    return false;
}

static void popup_client_query_palette(void *self, uint32_t client, int32_t index) {
    (void)self;
    (void)client;
    (void)index;
}

static void popup_client_query_clipboard(void *self, uint32_t client) {
    (void)self;
    (void)client;
}

static uint64_t popup_now_ms(void *self) {
    (void)self;
    return platform_timer_ms();
}

static const struct vt_input_target_ops popup_target_ops = {
    .sixel = popup_sixel,
    .kitty = popup_kitty,
    .set_selection = popup_set_selection,
    .is_pane = popup_is_pane,
    .pane_option = popup_pane_option,
    .global_option = popup_global_option,
    .reply = popup_reply,
    .bell = popup_bell,
    .title_changed = popup_title_changed,
    .path_changed = popup_path_changed,
    .rename_tab = popup_rename_tab,
    .has_palette = popup_has_palette,
    .palette_get = popup_palette_get,
    .palette_set = popup_palette_set,
    .palette_clear = popup_palette_clear,
    .palette_set_fg = popup_palette_set_fg,
    .palette_set_bg = popup_palette_set_bg,
    .pane_flags_set = popup_pane_flags,
    .pane_flags_clear = popup_pane_flags,
    .theme = popup_theme,
    .set_last_theme = popup_set_last_theme,
    .pixel_size = popup_pixel_size,
    .fg_control_client = popup_no_colour,
    .default_fg = popup_default_fg,
    .pane_fg = popup_no_colour,
    .pane_bg = popup_no_colour,
    .paste_add = popup_paste_add,
    .paste_top = popup_paste_top,
    .pane_message = popup_pane_message,
    .version = popup_version,
    .request_client = popup_request_client,
    .client_palette = popup_client_palette,
    .client_query_palette = popup_client_query_palette,
    .client_query_clipboard = popup_client_query_clipboard,
    .now_ms = popup_now_ms,
};

// Writes into a popup's screen as its client's terminal shows it: apply gets the writer with the
// popup's target (its client, palette and defaults). While it writes, the client's overlay hides
// only the popup's menu, so the program's own cells reach the terminal (popup_job_update_cb).
// The popup may be gone after.
static void popup_write(struct sessions_core *core, struct sessions_popup *pd,
                        void (*apply)(struct popup_target *pt, const void *arg), const void *arg) {
    uint32_t client = pd->client;
    struct sessions_client *c = sessions_core_client(core, client);
    struct sessions_overlay *saved = nullptr;
    struct sessions_overlay *parsing = nullptr;
    if (c != nullptr) {
        saved = c->overlay;
        parsing = ALLOC(core->a, struct sessions_overlay, 1);
        *parsing = (struct sessions_overlay){.ops = &popup_parsing_ops, .data = pd};
        c->overlay = parsing;
    }

    struct popup_target pt = {.core = core, .pd = pd};
    pt.wr.h = (struct vt_write_target){.screen = &pd->screen, .ops = &popup_write_ops, .self = &pt};
    vt_screen_write_start(&pt.wr.sw, &pt.wr.h);
    apply(&pt, arg);
    vt_screen_write_stop(&pt.wr.sw, &pt.wr.h);

    if (parsing != nullptr) {
        c = sessions_core_client(core, client);
        if (c != nullptr && c->overlay == parsing) {
            c->overlay = saved;
            ALLOC_DROP(core->a, parsing, 1);
        } else if (saved != nullptr) {
            // The parsing overlay went meanwhile, freed with it: the popup's goes too.
            if (saved->ops->drop != nullptr) {
                saved->ops->drop(core->a, saved->data);
            }
            ALLOC_DROP(core->a, saved, 1);
        }
    }
}

struct popup_parse_arg {
    struct vt_input_parser *ictx;
    str bytes;
};

static void popup_parse_apply(struct popup_target *pt, const void *arg) {
    const struct popup_parse_arg *pa = arg;
    struct vt_input_target t = {
        .screen_ops = &vt_input_writer_ops,
        .screen = &pt->wr,
        .ops = &popup_target_ops,
        .self = pt,
    };
    vt_input_parse_into(pa->ictx, &t, pa->bytes);
}

// Parses a popup's program output into its screen (input_parse_screen with the popup's target).
static void popup_parse(struct sessions_core *core, struct sessions_popup *pd, str bytes) {
    if (pd->ictx == nullptr) {
        return;
    }
    struct vt_input_parser *ictx = pd->ictx;
    pd->ictx = nullptr;
    uint64_t id = pd->id;
    struct popup_parse_arg pa = {.ictx = ictx, .bytes = bytes};
    popup_write(core, pd, popup_parse_apply, &pa);
    pd = popup_find(core, id);
    if (pd != nullptr) {
        pd->ictx = ictx;
    } else {
        vt_input_parser_drop(ictx);
        ALLOC_DROP(core->a, ictx, 1);
    }
}

static void popup_draw_apply(struct popup_target *pt, const void *arg) {
    sessions_typed_draw(&pt->wr.sw, &pt->wr.h, arg, nullptr, nullptr);
}

// Draws a resident's menu's cells into its popup's screen.
static void popup_draw_cells(struct sessions_core *core, struct sessions_popup *pd, const struct lang_draw *draw) {
    popup_write(core, pd, popup_draw_apply, draw);
}

void sessions_popup_program_output(struct sessions_core *core, uint64_t popup, str bytes) {
    struct sessions_popup *pd = popup_find(core, popup);
    if (bytes.len == 0 || pd == nullptr) {
        return;
    }
    popup_parse(core, pd, bytes);
}

int32_t sessions_popup_exit_status(int32_t wait_status) {
    int32_t sig = wait_status & 0x7f;
    if (sig == 0) {
        return (wait_status >> 8) & 0xff;
    }
    if (sig != 0x7f) {
        return sig;
    }
    return 0;
}

void sessions_popup_program_ended(struct sessions_core *core, uint64_t popup, int32_t status) {
    struct sessions_popup *pd = popup_find(core, popup);
    if (pd == nullptr) {
        return;
    }
    pd->status = status;
    // A resident's menu that ended is gone with its job (resident_close): the popup holds no
    // program now.
    if (pd->has_job && pd->resident) {
        pd->has_job = false;
    }
    bool close = (pd->flags & SESSIONS_POPUP_CLOSEEXIT) != 0 ||
                 ((pd->flags & SESSIONS_POPUP_CLOSEEXITZERO) != 0 && pd->status == 0) ||
                 ((pd->flags & SESSIONS_POPUP_CLOSEEXITCANCEL) != 0 && (pd->status == 0 || pd->status == 130));
    if (close) {
        sessions_client_clear_overlay(core, pd->client);
    }
}

// --- The editor ---------------------------------------------------------------------------------

// What the editor's popup keeps: its file, and whom to tell.
struct popup_editor {
    struct buf path;
    sessions_popup_edited *done;
    void *data;
    sessions_popup_closed_drop *drop;
};

// A failed editor, or a file empty or unreadable, gives nothing.
static void popup_editor_closed(struct sessions_core *core, int32_t status, const struct lang_picker_answer *pick,
                                str output, void *data) {
    (void)pick;
    (void)output;
    struct popup_editor *pe = data;
    struct buf saved;
    buf_init(&saved, core->a);
    struct error err;
    bool has = status == 0 && platform_file_read(buf_str(&pe->path), &saved, &err) == status_ok && saved.len != 0;
    (void)platform_file_remove(buf_str(&pe->path), &err);
    sessions_popup_edited *done = pe->done;
    pe->done = nullptr;
    done(core, has, has ? buf_str(&saved) : (str){0}, pe->data);
    buf_drop(&saved);
}

static void popup_editor_drop(struct allocator *a, void *data) {
    struct popup_editor *pe = data;
    if (pe->drop != nullptr) {
        pe->drop(a, pe->data);
    }
    buf_drop(&pe->path);
    ALLOC_DROP(a, pe, 1);
}

// A new file in the temporary folder, tmux.<pid><nn>, made here (create_new): false if none of 100
// could be.
static bool popup_editor_file(struct allocator *a, str dir, struct buf *path) {
    for (uint32_t n = 0; n < 100; n++) {
        struct buf name;
        buf_init(&name, a);
        buf_format(&name, "tmux.%u%02u", platform_process_id(), n);
        buf_clear(path);
        platform_path_join(path, dir, buf_str(&name));
        buf_drop(&name);
        struct platform_file f;
        struct error err;
        if (platform_file_open(buf_str(path), platform_open_new, &f, &err) == status_ok) {
            platform_file_close(&f);
            return true;
        }
    }
    return false;
}

// The editor's file made with text in the temporary folder (dir appended to *dir): false if it
// can't be.
static bool popup_editor_prepare(struct allocator *a, str text, struct buf *dir, struct buf *path) {
    platform_temp_dir(dir);
    if (!popup_editor_file(a, buf_str(dir), path)) {
        return false;
    }
    struct error err;
    if (platform_file_write(buf_str(path), text, &err) != status_ok) {
        (void)platform_file_remove(buf_str(path), &err);
        return false;
    }
    return true;
}

bool sessions_popup_editor(struct sessions_core *core, uint32_t client, str text, sessions_popup_edited *done,
                           void *data, sessions_popup_closed_drop *drop) {
    str editor = sessions_options_get_string(core, (struct sessions_place){SESSIONS_PLACE_SERVER, 0}, STR("editor"));
    struct popup_editor *pe = ALLOC_ZEROED(core->a, struct popup_editor, 1);
    buf_init(&pe->path, core->a);
    pe->done = done;
    pe->data = data;
    pe->drop = drop;
    struct buf dir;
    buf_init(&dir, core->a);
    if (editor.len == 0 || !popup_editor_prepare(core->a, text, &dir, &pe->path)) {
        buf_drop(&dir);
        popup_editor_drop(core->a, pe);
        return false;
    }

    uint32_t tsx;
    uint32_t tsy;
    popup_client_size(core, client, &tsx, &tsy);
    uint32_t sx = tsx * 9 / 10;
    uint32_t sy = tsy * 9 / 10;
    struct sessions_popup_spec spec = {
        .flags = SESSIONS_POPUP_INTERNAL | SESSIONS_POPUP_CLOSEEXIT,
        .lines = VT_BOX_LINES_DEFAULT,
        .px = tsx / 2 - sx / 2,
        .py = tsy / 2 - sy / 2,
        .sx = sx,
        .sy = sy,
    };
    // The editor runs in the world's shell, as `<editor> <file>`.
    struct buf line;
    buf_init(&line, core->a);
    buf_format(&line, "%.*s %.*s", (int)editor.len, editor.ptr, (int)pe->path.len, pe->path.ptr);
    str shell = buf_str(&line);
    str cwd = buf_str(&dir);
    struct sessions_popup_run run = {.shell = &shell, .cwd = &cwd};
    struct buf path;
    buf_init(&path, core->a);
    buf_put(&path, buf_str(&pe->path));
    struct sessions_popup_callback cb = {.closed = popup_editor_closed, .drop = popup_editor_drop, .data = pe};
    uint64_t id;
    bool ok = sessions_popup_display(core, client, &spec, &run, &cb, &id);
    if (!ok) {
        struct error err;
        (void)platform_file_remove(buf_str(&path), &err);
    }
    buf_drop(&line);
    buf_drop(&path);
    buf_drop(&dir);
    return ok;
}
