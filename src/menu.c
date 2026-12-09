// Menus (menu.c; the Rust's ui/menu.rs): a list of entries drawn over a client as an overlay, each
// with a label, a key and an action; and display-menu's placing of one (cmd-display-menu.c).
//
// From tmux's menu.c:
// Copyright (c) 2019 Nicholas Marriott <nicholas.marriott@gmail.com>
// ISC licence: see COPYING.
#include "sessions/menu.h"

#include "sessions/client.h"
#include "sessions/client_input.h"
#include "sessions/core.h"
#include "sessions/format.h"
#include "sessions/format_draw.h"
#include "sessions/mouse.h"
#include "sessions/options.h"
#include "sessions/pane.h"
#include "sessions/server.h"
#include "sessions/session.h"
#include "sessions/status.h"
#include "sessions/style.h"
#include "sessions/tty.h"
#include "sessions/ui.h"

// --- Menus --------------------------------------------------------------------------------------

void sessions_menu_init(struct sessions_menu *m, struct allocator *a, str title) {
    *m = (struct sessions_menu){.a = a};
    buf_init(&m->title, a);
    buf_put(&m->title, title);
    m->width = sessions_format_width(title);
}

void sessions_menu_drop(struct sessions_menu *m) {
    for (size_t i = 0; i < m->count; i++) {
        struct sessions_menu_item *it = &m->items[i];
        if (it->has_name) {
            buf_drop(&it->name);
        }
        if (it->has_action) {
            sessions_action_drop(m->a, &it->action);
        }
    }
    if (m->cap != 0) {
        ALLOC_DROP(m->a, m->items, m->cap);
    }
    buf_drop(&m->title);
    *m = (struct sessions_menu){0};
}

static void menu_push(struct sessions_menu *m, struct sessions_menu_item item) {
    if (m->count == m->cap) {
        size_t cap = m->cap == 0 ? 8 : m->cap * 2;
        m->items = m->cap == 0 ? ALLOC(m->a, struct sessions_menu_item, cap)
                               : ALLOC_RESIZE(m->a, m->items, m->cap, cap);
        m->cap = cap;
    }
    m->items[m->count++] = item;
}

void sessions_menu_add(struct sessions_menu *m, const str *name, platform_key_code key, struct sessions_action *action,
                       uint32_t client_sx) {
    bool line = name == nullptr || name->len == 0;
    if (line && (m->count == 0 || !m->items[m->count - 1].has_name)) {
        if (action != nullptr) {
            sessions_action_drop(m->a, action);
        }
        return;
    }
    if (line) {
        if (action != nullptr) {
            sessions_action_drop(m->a, action);
        }
        menu_push(m, (struct sessions_menu_item){.key = PLATFORM_KEYC_NONE});
        return;
    }
    str s = *name;

    uint32_t max_width = client_sx - 4;
    uint32_t slen = (uint32_t)s.len;
    bool has_keyname = false;
    struct buf keyname;
    buf_init(&keyname, m->a);
    if (!str_starts_with(s, STR("-")) && key != PLATFORM_KEYC_UNKNOWN && key != PLATFORM_KEYC_NONE) {
        sessions_key_name(&keyname, key);
        uint32_t keylen = (uint32_t)keyname.len + 3;
        // The key goes in if it is shorter than a quarter of the space, or the whole label and the
        // key fit.
        if (keylen <= max_width / 4) {
            max_width -= keylen;
            has_keyname = true;
        } else if (!(keylen >= max_width || slen >= max_width - keylen)) {
            has_keyname = true;
        }
    }
    str suffix = STR("");
    if (slen > max_width) {
        max_width--;
        suffix = STR(">");
    }
    struct buf label;
    buf_init(&label, m->a);
    sessions_format_trim_right(s, max_width, &label);
    buf_put(&label, suffix);
    if (has_keyname) {
        buf_put(&label, STR("#[default] #[align=right]("));
        buf_put(&label, buf_str(&keyname));
        buf_put_byte(&label, ')');
    }
    buf_drop(&keyname);

    uint32_t width = sessions_format_width(buf_str(&label));
    if (str_starts_with(buf_str(&label), STR("-")) && width > 0) {
        width--;
    }
    if (width > m->width) {
        m->width = width;
    }
    struct sessions_menu_item item = {.has_name = true, .name = label, .key = key};
    if (action != nullptr) {
        item.has_action = true;
        item.action = *action;
        *action = sessions_action_sequence();
    }
    menu_push(m, item);
}

// The line at i, if it has a name.
static bool menu_name_at(const struct sessions_menu *m, int32_t i, str *out) {
    if (i < 0 || (size_t)i >= m->count || !m->items[i].has_name) {
        return false;
    }
    *out = buf_str(&m->items[i].name);
    return true;
}

static bool menu_pickable_at(const struct sessions_menu *m, int32_t i) {
    str name;
    return menu_name_at(m, i, &name) && !str_starts_with(name, STR("-"));
}

void sessions_menu_styles_drop(struct sessions_menu_styles *s) {
    if (s->has_style) {
        buf_drop(&s->style);
    }
    if (s->has_selected) {
        buf_drop(&s->selected);
    }
    if (s->has_border) {
        buf_drop(&s->border);
    }
    *s = (struct sessions_menu_styles){0};
}

// --- An open menu -------------------------------------------------------------------------------

// Without the mouse the cursor starts on a line: the first that can be picked from starting_choice
// on, or back from the last if it is past the end.
static void menu_start_at(struct sessions_menu_data *md, int32_t starting_choice) {
    if ((md->flags & SESSIONS_MENU_NOMOUSE) == 0) {
        return;
    }
    int32_t count = (int32_t)md->menu.count;
    if (starting_choice >= count) {
        starting_choice = count - 1;
        int32_t choice = starting_choice + 1;
        for (;;) {
            if (menu_pickable_at(&md->menu, choice - 1)) {
                md->choice = choice - 1;
                break;
            }
            choice--;
            if (choice == 0) {
                choice = count;
            }
            if (choice == starting_choice + 1) {
                break;
            }
        }
    } else if (starting_choice >= 0) {
        int32_t choice = starting_choice;
        for (;;) {
            if (menu_pickable_at(&md->menu, choice)) {
                md->choice = choice;
                break;
            }
            choice++;
            if (choice == count) {
                choice = 0;
            }
            if (choice == starting_choice) {
                break;
            }
        }
    }
}

bool sessions_menu_data_init(struct sessions_menu_data *md, struct sessions_menu *menu, uint32_t flags,
                             int32_t starting_choice, uint32_t px, uint32_t py, uint32_t sx, uint32_t sy,
                             enum sessions_box_lines lines) {
    uint32_t w = menu->width + 4;
    uint32_t h = (uint32_t)menu->count + 2;
    if (sx < w || sy < h) {
        sessions_menu_drop(menu);
        return false;
    }
    if (px + w > sx) {
        px = sx - w;
    }
    if (py + h > sy) {
        py = sy - h;
    }
    *md = (struct sessions_menu_data){
        .a = menu->a,
        .flags = flags,
        .style_gc = sessions_grid_default_cell,
        .border_style_gc = sessions_grid_default_cell,
        .selected_style_gc = sessions_grid_default_cell,
        .border_lines = lines,
        .px = px,
        .py = py,
        .menu = *menu,
        .choice = -1,
    };
    *menu = (struct sessions_menu){0};
    menu_start_at(md, starting_choice);
    return true;
}

void sessions_menu_data_drop(struct sessions_menu_data *md) {
    sessions_menu_styles_drop(&md->styles);
    if (md->has_origin) {
        sessions_origin_drop(md->a, &md->origin);
    }
    if (md->has_screen) {
        sessions_screen_drop(&md->screen);
    }
    sessions_menu_drop(&md->menu);
    if (md->cb_drop != nullptr) {
        md->cb_drop(md->a, md->cb_data);
    }
    *md = (struct sessions_menu_data){0};
}

void sessions_menu_data_cursor(const struct sessions_menu_data *md, uint32_t *mode, uint32_t *cx, uint32_t *cy) {
    *cx = md->px + 2;
    *cy = md->choice == -1 ? md->py : md->py + 1 + (uint32_t)md->choice;
    *mode = md->has_screen ? md->screen.mode : 0;
}

// The cursor up or down a line, past those that can't be picked (menu_key_cb's KEYC_UP and
// KEYC_DOWN).
static enum sessions_menu_key_result menu_up(struct sessions_menu_data *md, int32_t old, int32_t count) {
    if (old == -1) {
        old = 0;
    }
    do {
        if (md->choice == -1 || md->choice == 0) {
            md->choice = count - 1;
        } else {
            md->choice--;
        }
    } while (!menu_pickable_at(&md->menu, md->choice) && md->choice != old);
    return SESSIONS_MENU_KEEP_REDRAW;
}

static enum sessions_menu_key_result menu_down(struct sessions_menu_data *md, int32_t old, int32_t count) {
    if (old == -1) {
        old = 0;
    }
    do {
        if (md->choice == -1 || md->choice == count - 1) {
            md->choice = 0;
        } else {
            md->choice++;
        }
    } while (!menu_pickable_at(&md->menu, md->choice) && md->choice != old);
    return SESSIONS_MENU_KEEP_REDRAW;
}

static enum sessions_menu_key_result menu_mouse(struct sessions_menu_data *md, const struct sessions_mouse *m,
                                                int32_t count) {
    if ((md->flags & SESSIONS_MENU_NOMOUSE) != 0) {
        if (sessions_mouse_buttons(m->b) != SESSIONS_MOUSE_BUTTON_1) {
            return SESSIONS_MENU_CLOSE;
        }
        return SESSIONS_MENU_KEEP;
    }
    bool outside = m->x < md->px || m->x > md->px + 4 + md->menu.width || m->y < md->py + 1 ||
                   (int64_t)m->y > (int64_t)md->py + 1 + count - 1;
    bool release = sessions_mouse_release(m->b);
    bool drag = sessions_mouse_drag(m->b);
    bool wheel = sessions_mouse_wheel(m->b);
    if (outside) {
        if ((md->flags & SESSIONS_MENU_STAYOPEN) == 0) {
            // A move with no button held is not a release.
            if (release && !drag) {
                return SESSIONS_MENU_CLOSE;
            }
        } else if (!release && !wheel && !drag) {
            return SESSIONS_MENU_CLOSE;
        }
        if (md->choice != -1) {
            md->choice = -1;
            return SESSIONS_MENU_KEEP_REDRAW;
        }
        return SESSIONS_MENU_KEEP;
    }
    if ((md->flags & SESSIONS_MENU_STAYOPEN) == 0) {
        if (release && !drag) {
            return SESSIONS_MENU_CHOSEN;
        }
    } else if (!wheel && !drag) {
        return SESSIONS_MENU_CHOSEN;
    }
    int32_t old = md->choice;
    md->choice = (int32_t)(m->y - (md->py + 1));
    return md->choice != old ? SESSIONS_MENU_KEEP_REDRAW : SESSIONS_MENU_KEEP;
}

#define MENU_CTRL(c) ((platform_key_code)(c) | PLATFORM_KEYC_CTRL)

enum sessions_menu_key_result sessions_menu_data_key(struct sessions_menu_data *md, platform_key_code key,
                                                     const struct sessions_mouse *m) {
    int32_t count = (int32_t)md->menu.count;
    int32_t old = md->choice;

    if (sessions_input_is_mouse_key(key)) {
        return menu_mouse(md, m, count);
    }

    platform_key_code bare = key & ~PLATFORM_KEYC_MASK_FLAGS;
    for (size_t i = 0; i < md->menu.count; i++) {
        if (!menu_pickable_at(&md->menu, (int32_t)i)) {
            continue;
        }
        if (bare == md->menu.items[i].key) {
            md->choice = (int32_t)i;
            return SESSIONS_MENU_CHOSEN;
        }
    }

    bool tab = (md->flags & SESSIONS_MENU_TAB) != 0;
    if (bare == PLATFORM_KEYC_BTAB || bare == PLATFORM_KEYC_UP || bare == 'k') {
        return menu_up(md, old, count);
    }
    if (bare == PLATFORM_KEYC_BSPACE && tab) {
        return SESSIONS_MENU_CLOSE;
    }
    if (bare == 0x09 && tab) {
        if (md->choice == count - 1) {
            return SESSIONS_MENU_CLOSE;
        }
        return menu_down(md, old, count);
    }
    if (bare == PLATFORM_KEYC_DOWN || bare == 'j') {
        return menu_down(md, old, count);
    }
    if (bare == PLATFORM_KEYC_PPAGE || bare == MENU_CTRL('b')) {
        if (md->choice < 6) {
            md->choice = 0;
        } else {
            int32_t i = 5;
            while (i > 0) {
                md->choice--;
                if (md->choice != 0 && menu_pickable_at(&md->menu, md->choice)) {
                    i--;
                } else if (md->choice == 0) {
                    break;
                }
            }
        }
        return SESSIONS_MENU_KEEP_REDRAW;
    }
    if (bare == PLATFORM_KEYC_NPAGE) {
        if (md->choice > count - 6) {
            md->choice = count - 1;
        } else {
            int32_t i = 5;
            while (i > 0) {
                md->choice++;
                if (md->choice != count - 1 && menu_pickable_at(&md->menu, md->choice)) {
                    i--;
                } else if (md->choice == count - 1) {
                    break;
                }
            }
        }
        while (md->choice > 0 && !menu_pickable_at(&md->menu, md->choice)) {
            md->choice--;
        }
        return SESSIONS_MENU_KEEP_REDRAW;
    }
    if (bare == 'g' || bare == PLATFORM_KEYC_HOME) {
        md->choice = 0;
        while (md->choice < count - 1 && !menu_pickable_at(&md->menu, md->choice)) {
            md->choice++;
        }
        return SESSIONS_MENU_KEEP_REDRAW;
    }
    if (bare == 'G' || bare == PLATFORM_KEYC_END) {
        md->choice = count - 1;
        while (md->choice > 0 && !menu_pickable_at(&md->menu, md->choice)) {
            md->choice--;
        }
        return SESSIONS_MENU_KEEP_REDRAW;
    }
    if (bare == 0x0d) {
        return SESSIONS_MENU_CHOSEN;
    }
    if (bare == 0x1b || bare == MENU_CTRL('c') || bare == MENU_CTRL('g') || bare == 'q') {
        return SESSIONS_MENU_CLOSE;
    }
    return SESSIONS_MENU_KEEP;
}

void sessions_menu_data_follow_resize(struct sessions_menu_data *md, uint32_t sx, uint32_t sy) {
    uint32_t w = md->menu.width + 4;
    uint32_t h = (uint32_t)md->menu.count + 2;
    if (md->px + w > sx) {
        md->px = sx > w ? sx - w : 0;
    }
    if (md->py + h > sy) {
        md->py = sy > h ? sy - h : 0;
    }
}

// The cell an option's style makes, a custom style's colours over it (menu_reapply_styles' one
// style).
static void menu_style(const struct sessions_core *core, struct sessions_place place, str name,
                       const struct sessions_format_tree *ft, bool has_custom, const struct buf *custom,
                       struct sessions_grid_cell *gc) {
    *gc = sessions_grid_default_cell;
    struct sessions_style sy;
    if (sessions_options_string_to_style(core, place, name, ft, &sy)) {
        gc->fg = sy.gc.fg;
        gc->bg = sy.gc.bg;
        gc->us = sy.gc.us;
        gc->attr |= sy.gc.attr;
    }
    if (has_custom) {
        struct sessions_style own = sessions_style_from_cell(&sessions_grid_default_cell);
        struct error err;
        if (sessions_style_parse(&own, gc, buf_str(custom), &err) == status_ok) {
            gc->fg = own.gc.fg;
            gc->bg = own.gc.bg;
        }
    }
}

// The menu's styles from the client's current tab's options, the menu's own colours over them
// (menu_reapply_styles).
static void menu_reapply_styles(const struct sessions_core *core, uint32_t client, struct sessions_menu_data *md) {
    const struct sessions_client *c = sessions_core_client(core, client);
    if (c == nullptr || !c->has_session) {
        return;
    }
    const struct sessions_session *s = sessions_core_session(core, c->session);
    uint32_t tab;
    if (s == nullptr || !sessions_session_current_tab(s, &tab)) {
        return;
    }
    struct sessions_place place = {SESSIONS_PLACE_TAB, tab};
    struct sessions_winlink_ref wl = {c->session, s->current};
    struct sessions_format_tree ft;
    sessions_format_tree_init_defaults(&ft, core, nullptr, &client, &c->session, s->has_current ? &wl : nullptr,
                                       nullptr);
    menu_style(core, place, STR("menu-style"), &ft, md->styles.has_style, &md->styles.style, &md->style_gc);
    menu_style(core, place, STR("menu-selected-style"), &ft, md->styles.has_selected, &md->styles.selected,
               &md->selected_style_gc);
    menu_style(core, place, STR("menu-border-style"), &ft, md->styles.has_border, &md->styles.border,
               &md->border_style_gc);
    sessions_format_tree_drop(&ft);
}

// A copy of an origin, from a.
static void menu_origin_clone(struct allocator *a, const struct sessions_origin *from, struct sessions_origin *to) {
    *to = *from;
    to->hook = sessions_hook_facts_clone(a, from->hook);
    if (from->has_file) {
        buf_init(&to->file, a);
        buf_put(&to->file, buf_str(&from->file));
    }
}

// Runs the pick (menu_key_cb's chosen): whether the menu closes.
static bool menu_chosen(struct sessions_core *core, uint32_t client, struct sessions_menu_data *md) {
    if (md->choice == -1 || (size_t)md->choice >= md->menu.count) {
        return true;
    }
    const struct sessions_menu_item *item = &md->menu.items[md->choice];
    if (!menu_pickable_at(&md->menu, md->choice)) {
        return (md->flags & SESSIONS_MENU_STAYOPEN) == 0;
    }
    if (md->cb != nullptr) {
        sessions_menu_choice *cb = md->cb;
        md->cb = nullptr;
        cb(core, client, md->cb_data, true, (uint32_t)md->choice, item->key);
        return true;
    }
    if (item->has_action) {
        struct sessions_origin origin = {0};
        if (md->has_origin) {
            menu_origin_clone(core->a, &md->origin, &origin);
        }
        struct sessions_actions actions;
        sessions_actions_init(&actions);
        struct sessions_action action;
        sessions_action_clone(core->a, &action, &item->action);
        sessions_actions_push(core->a, &actions, action);
        sessions_queue_run_actions(core, &client, &origin, &actions);
    }
    return true;
}

// --- As an overlay ------------------------------------------------------------------------------

// The parts of a row the menu leaves visible (menu_check_cb).
static void menu_check(const struct sessions_core *core, uint32_t client, const void *data, uint32_t px, uint32_t py,
                       uint32_t nx, struct sessions_visible_ranges *out) {
    (void)core;
    (void)client;
    sessions_menu_data_check(data, px, py, nx, out);
}

void sessions_menu_data_check(const struct sessions_menu_data *md, uint32_t px, uint32_t py, uint32_t nx,
                              struct sessions_visible_ranges *out) {
    sessions_overlay_range(md->px, md->py, md->menu.width + 4, (uint32_t)md->menu.count + 2, px, py, nx, out);
}

// The menu's cursor, on its line (menu_mode_cb).
static bool menu_mode(struct sessions_core *core, uint32_t client, void *data, uint32_t *mode, uint32_t *cx,
                      uint32_t *cy) {
    (void)core;
    (void)client;
    sessions_menu_data_cursor(data, mode, cx, cy);
    return true;
}

// The format_draw the writer's box and menu titles call.
static void menu_format_draw(void *arg, struct sessions_screen_write *w, struct sessions_write_target *h,
                             const struct sessions_grid_cell *gc, uint32_t width, str text) {
    struct allocator *a = arg;
    sessions_format_draw_text(a, w, h, gc, width, text, nullptr);
}

// Draws it (menu_draw_cb).
static void menu_draw(struct sessions_core *core, uint32_t client, void *data) {
    sessions_menu_data_draw(core, client, data);
}

void sessions_menu_data_draw(struct sessions_core *core, uint32_t client, struct sessions_menu_data *md) {
    menu_reapply_styles(core, client, md);
    if (!md->has_screen) {
        return;
    }
    uint32_t w = md->menu.width + 4;
    uint32_t h = (uint32_t)md->menu.count + 2;
    str *items = md->menu.count == 0 ? nullptr : ALLOC(md->a, str, md->menu.count);
    for (size_t i = 0; i < md->menu.count; i++) {
        items[i] = md->menu.items[i].has_name ? buf_str(&md->menu.items[i].name) : (str){0};
    }
    str title = buf_str(&md->menu.title);
    const str *titlep = title.len != 0 ? &title : nullptr;
    struct sessions_format_draw draw = {.draw = menu_format_draw, .arg = md->a};

    struct sessions_screen_write wr;
    struct sessions_write_target t = {.screen = &md->screen, .ops = nullptr, .self = nullptr};
    sessions_screen_write_start(&wr, &t);
    sessions_screen_write_clear_screen(&wr, &t, 8);
    if (md->border_lines != SESSIONS_BOX_LINES_NONE) {
        sessions_screen_write_box(&wr, &t, w, h, md->border_lines, &md->border_style_gc, titlep, &draw);
    }
    sessions_screen_write_menu(&wr, &t, items, md->menu.count, md->menu.width, titlep, md->choice, md->border_lines,
                               &md->style_gc, &md->border_style_gc, &md->selected_style_gc, &draw);
    sessions_screen_write_stop(&wr, &t);
    if (items != nullptr) {
        ALLOC_DROP(md->a, items, md->menu.count);
    }

    struct sessions_ttyw tw;
    if (!sessions_ttyw_get(core, client, &tw)) {
        return;
    }
    struct sessions_tty_src src = {.given = &md->screen};
    for (uint32_t i = 0; i < h; i++) {
        sessions_ttyw_draw_line(&tw, src, 0, i, w, md->px, md->py + i, &sessions_grid_default_cell, nullptr);
    }
}

static int menu_key(struct sessions_core *core, uint32_t client, void *data, const struct sessions_client_key *event) {
    struct sessions_menu_data *md = data;
    switch (sessions_menu_data_key(md, event->key, &event->m)) {
    case SESSIONS_MENU_KEEP:
        return 0;
    case SESSIONS_MENU_KEEP_REDRAW: {
        struct sessions_client *c = sessions_core_client(core, client);
        if (c != nullptr) {
            c->flags |= SESSIONS_CLIENT_REDRAWOVERLAY;
        }
        return 0;
    }
    case SESSIONS_MENU_CLOSE:
        return 1;
    case SESSIONS_MENU_CHOSEN:
        return menu_chosen(core, client, md) ? 1 : 0;
    }
    return 0;
}

static void menu_resize(struct sessions_core *core, uint32_t client, void *data) {
    const struct sessions_client *c = sessions_core_client(core, client);
    uint32_t sx = c == nullptr ? 0 : c->tty->sx;
    uint32_t sy = c == nullptr ? 0 : c->tty->sy;
    sessions_menu_data_follow_resize(data, sx, sy);
}

// It closed (menu_free_cb): the waiting item goes on, and an answer that wasn't given is told
// there was none.
static void menu_free(struct sessions_core *core, uint32_t client, void *data) {
    struct sessions_menu_data *md = data;
    if (md->has_item) {
        md->has_item = false;
        sessions_queue_continue(core, md->item);
    }
    if (md->cb != nullptr) {
        sessions_menu_choice *cb = md->cb;
        md->cb = nullptr;
        cb(core, client, md->cb_data, false, 0, PLATFORM_KEYC_NONE);
    }
}

static void menu_overlay_drop(struct allocator *a, void *data) {
    struct sessions_menu_data *md = data;
    sessions_menu_data_drop(md);
    ALLOC_DROP(a, md, 1);
}

static const struct sessions_overlay_ops menu_overlay_ops = {
    .check = menu_check,
    .mode = menu_mode,
    .draw = menu_draw,
    .key = menu_key,
    .resize = menu_resize,
    .free = menu_free,
    .drop = menu_overlay_drop,
};

// The border lines a menu on the client takes: menu-border-lines of its current tab, for default.
static enum sessions_box_lines menu_border_lines(const struct sessions_core *core, uint32_t client,
                                                 enum sessions_box_lines lines) {
    if (lines != SESSIONS_BOX_LINES_DEFAULT) {
        return lines;
    }
    const struct sessions_client *c = sessions_core_client(core, client);
    if (c == nullptr || !c->has_session) {
        return lines;
    }
    const struct sessions_session *s = sessions_core_session(core, c->session);
    uint32_t tab;
    if (s == nullptr || !sessions_session_current_tab(s, &tab)) {
        return lines;
    }
    struct sessions_place place = {SESSIONS_PLACE_TAB, tab};
    switch (sessions_options_get_number(core, place, STR("menu-border-lines"))) {
    case 0:
        return SESSIONS_BOX_LINES_SINGLE;
    case 1:
        return SESSIONS_BOX_LINES_DOUBLE;
    case 2:
        return SESSIONS_BOX_LINES_HEAVY;
    case 3:
        return SESSIONS_BOX_LINES_SIMPLE;
    case 4:
        return SESSIONS_BOX_LINES_ROUNDED;
    case 5:
        return SESSIONS_BOX_LINES_PADDED;
    case 6:
        return SESSIONS_BOX_LINES_NONE;
    default:
        return SESSIONS_BOX_LINES_DEFAULT;
    }
}

bool sessions_menu_prepare(struct sessions_core *core, uint32_t client, struct sessions_menu_data *md,
                           struct sessions_menu *menu, uint32_t flags, int32_t starting_choice, uint32_t px,
                           uint32_t py, enum sessions_box_lines lines) {
    const struct sessions_client *c = sessions_core_client(core, client);
    uint32_t sx = c == nullptr ? 0 : c->tty->sx;
    uint32_t sy = c == nullptr ? 0 : c->tty->sy;
    lines = menu_border_lines(core, client, lines);
    if (!sessions_menu_data_init(md, menu, flags, starting_choice, px, py, sx, sy, lines)) {
        return false;
    }
    uint32_t w = md->menu.width + 4;
    uint32_t h = (uint32_t)md->menu.count + 2;
    sessions_screen_init(&md->screen, core->a, w, h, 0);
    if ((flags & SESSIONS_MENU_NOMOUSE) == 0) {
        md->screen.mode |= SESSIONS_MODE_MOUSE_ALL | SESSIONS_MODE_MOUSE_BUTTON;
    }
    md->screen.mode &= ~SESSIONS_MODE_CURSOR;
    md->has_screen = true;
    return true;
}

bool sessions_menu_display(struct sessions_core *core, uint32_t client, struct sessions_menu *menu, uint32_t flags,
                           int32_t starting_choice, const uint64_t *item, uint32_t px, uint32_t py,
                           enum sessions_box_lines lines, struct sessions_menu_styles *styles,
                           struct sessions_origin *origin, sessions_menu_choice *cb, void *cb_data,
                           sessions_menu_choice_drop *cb_drop) {
    struct sessions_menu_data *md = ALLOC(core->a, struct sessions_menu_data, 1);
    if (!sessions_menu_prepare(core, client, md, menu, flags, starting_choice, px, py, lines)) {
        ALLOC_DROP(core->a, md, 1);
        if (styles != nullptr) {
            sessions_menu_styles_drop(styles);
        }
        if (origin != nullptr) {
            sessions_origin_drop(core->a, origin);
        }
        if (cb_drop != nullptr) {
            cb_drop(core->a, cb_data);
        }
        return false;
    }
    if (item != nullptr) {
        md->has_item = true;
        md->item = *item;
    }
    if (styles != nullptr) {
        md->styles = *styles;
        *styles = (struct sessions_menu_styles){0};
    }
    if (origin != nullptr) {
        md->has_origin = true;
        md->origin = *origin;
        *origin = (struct sessions_origin){0};
    }
    md->cb = cb;
    md->cb_data = cb_data;
    md->cb_drop = cb_drop;
    struct sessions_overlay overlay = {.ops = &menu_overlay_ops, .data = md};
    sessions_client_set_overlay(core, client, 0, &overlay);
    return true;
}

// --- Placing one ---------------------------------------------------------------------------------

bool sessions_menu_position(const struct sessions_core *core, uint32_t client, const uint32_t *pane,
                            const uint32_t *tab_index, const struct sessions_mouse *mouse,
                            struct sessions_menu_place x, struct sessions_menu_place y, uint32_t w, uint32_t h,
                            uint32_t *px, uint32_t *py) {
    const struct sessions_client *cl = sessions_core_client(core, client);
    if (cl == nullptr) {
        return false;
    }
    int64_t tsx = cl->tty->sx;
    int64_t tsy = cl->tty->sy;
    int64_t ww = w;
    int64_t hh = h;
    if (ww > tsx || hh > tsy) {
        return false;
    }
    if (mouse != nullptr && !mouse->valid) {
        mouse = nullptr;
    }

    int64_t top = sessions_status_at_line(core, client);
    bool has_tab_status = false;
    int64_t tab_status_x = 0;
    int64_t tab_status_y = 0;
    bool has_status_line = false;
    int64_t status_line_y = 0;
    if (top != -1) {
        int64_t lines = sessions_status_line_size(core, client);
        top = top == 0 ? lines : 0;
        int64_t position = 0;
        if (cl->has_session) {
            struct sessions_place place = {SESSIONS_PLACE_SESSION, cl->session};
            position = sessions_options_get_number(core, place, STR("status-position"));
        }
        const struct sessions_client_status *st = sessions_status_get(core, client);
        if (st != nullptr && tab_index != nullptr) {
            for (size_t line = 0; line < SESSIONS_STATUS_LINES_LIMIT && (int64_t)line < lines && !has_tab_status;
                 line++) {
                const struct sessions_style_ranges *ranges = &st->entries[line].ranges;
                for (size_t i = 0; i < ranges->len; i++) {
                    const struct sessions_style_range *sr = &ranges->items[i];
                    if (sr->type == SESSIONS_STYLE_RANGE_WINDOW && sr->argument == *tab_index) {
                        has_tab_status = true;
                        tab_status_x = sr->start;
                        tab_status_y = position == 0 ? (int64_t)line + 1 + hh : tsy - lines + (int64_t)line;
                        break;
                    }
                }
            }
        }
        has_status_line = true;
        status_line_y = position == 0 ? lines + hh : tsy - lines;
    } else {
        top = 0;
    }

    int64_t centre_x = (tsx - 1) / 2 - ww / 2;
    if (centre_x < 0) {
        centre_x = 0;
    }
    int64_t centre_y = (tsy - 1) / 2 + hh / 2;
    if (centre_y >= tsy) {
        centre_y = tsy - hh;
    }

    int64_t mouse_centre_x = 0;
    int64_t mouse_top = 0;
    if (mouse != nullptr) {
        mouse_centre_x = (int64_t)mouse->x - ww / 2;
        if (mouse_centre_x < 0) {
            mouse_centre_x = 0;
        }
        mouse_top = (int64_t)mouse->y + hh;
        if (mouse_top >= tsy) {
            mouse_top = tsy - 1;
        }
    }

    const struct sessions_pane *wp = pane == nullptr ? nullptr : sessions_core_pane(core, *pane);
    int64_t pane_left = 0;
    int64_t pane_right = 0;
    int64_t pane_bottom = 0;
    if (wp != nullptr) {
        uint32_t ox;
        uint32_t oy;
        uint32_t osx;
        uint32_t osy;
        sessions_tty_window_offset(core, client, &ox, &oy, &osx, &osy);
        pane_left = (int64_t)wp->xoff - ox;
        pane_right = (int64_t)wp->xoff + wp->sx - ox - ww;
        if (pane_right < 0) {
            pane_right = 0;
        }
        pane_bottom = top + wp->yoff + wp->sy - oy;
    }

    // A value the C's format had no number for expands empty, which strtol reads as 0.
    int64_t n = 0;
    switch (x.kind) {
    case SESSIONS_MENU_PLACE_CENTRE:
    case SESSIONS_MENU_PLACE_STATUS_LINE:
        n = centre_x;
        break;
    case SESSIONS_MENU_PLACE_PANE_RIGHT:
        n = pane_right;
        break;
    case SESSIONS_MENU_PLACE_PANE:
        n = pane_left;
        break;
    case SESSIONS_MENU_PLACE_MOUSE:
        n = mouse_centre_x;
        break;
    case SESSIONS_MENU_PLACE_STATUS_TAB:
        n = has_tab_status ? tab_status_x : 0;
        break;
    case SESSIONS_MENU_PLACE_AT:
        n = x.x;
        break;
    }
    if (n + ww >= tsx) {
        n = tsx - ww;
    } else if (n < 0) {
        n = 0;
    }
    *px = (uint32_t)n;

    switch (y.kind) {
    case SESSIONS_MENU_PLACE_CENTRE:
        n = centre_y;
        break;
    case SESSIONS_MENU_PLACE_PANE:
    case SESSIONS_MENU_PLACE_PANE_RIGHT:
        n = pane_bottom;
        break;
    case SESSIONS_MENU_PLACE_MOUSE:
        n = mouse_top;
        break;
    case SESSIONS_MENU_PLACE_STATUS_LINE:
        n = has_status_line ? status_line_y : 0;
        break;
    case SESSIONS_MENU_PLACE_STATUS_TAB:
        n = has_tab_status ? tab_status_y : 0;
        break;
    case SESSIONS_MENU_PLACE_AT:
        n = y.y;
        break;
    }
    if (n < hh) {
        n = 0;
    } else {
        n -= hh;
    }
    if (n + hh >= tsy) {
        n = tsy - hh;
    } else if (n < 0) {
        n = 0;
    }
    *py = (uint32_t)n;
    return true;
}

// --- Built-in menus -----------------------------------------------------------------------------

static void menu_entries_drop(struct allocator *a, struct sessions_menu_entry *entries, size_t count) {
    for (size_t i = 0; i < count; i++) {
        if (entries[i].has_action) {
            sessions_action_drop(a, &entries[i].action);
            entries[i].has_action = false;
        }
    }
}

// A key by its name, KEYC_NONE for none.
static platform_key_code menu_key_of(bool has_key, str key) {
    platform_key_code k;
    if (!has_key || !sessions_key_from_name(key, &k)) {
        return PLATFORM_KEYC_NONE;
    }
    return k;
}

// The lines of a built-in menu, for a client sx wide: a separator for an empty label, a dimmed
// line for one with no action. The entries' actions are taken.
static void menu_build(struct allocator *a, str title, struct sessions_menu_entry *entries, size_t count, uint32_t sx,
                       struct sessions_menu *m) {
    sessions_menu_init(m, a, title);
    for (size_t i = 0; i < count; i++) {
        struct sessions_menu_entry *e = &entries[i];
        struct sessions_action *action = e->has_action ? &e->action : nullptr;
        if (e->label.len == 0) {
            sessions_menu_add(m, nullptr, PLATFORM_KEYC_NONE, action, sx);
            e->has_action = false;
            continue;
        }
        platform_key_code key = menu_key_of(e->has_key, e->key);
        struct buf label;
        buf_init(&label, a);
        if (!e->has_action && !str_starts_with(e->label, STR("-"))) {
            buf_put_byte(&label, '-');
        }
        buf_put(&label, e->label);
        str name = buf_str(&label);
        sessions_menu_add(m, &name, key, action, sx);
        e->has_action = false;
        buf_drop(&label);
    }
}

enum sessions_cmd_result sessions_menu_open(struct sessions_core *core, const struct sessions_item *item, str title,
                                            struct sessions_menu_place x, struct sessions_menu_place y,
                                            struct sessions_menu_entry *entries, size_t count) {
    uint32_t client;
    if (item->has_target_client) {
        client = item->target_client;
    } else if (item->has_client) {
        client = item->client;
    } else {
        menu_entries_drop(core->a, entries, count);
        return SESSIONS_CMD_ERROR;
    }
    const struct sessions_client *cl = sessions_core_client(core, client);
    if (cl == nullptr) {
        menu_entries_drop(core->a, entries, count);
        return SESSIONS_CMD_ERROR;
    }
    if (cl->overlay != nullptr) {
        menu_entries_drop(core->a, entries, count);
        return SESSIONS_CMD_NORMAL;
    }
    struct sessions_menu menu;
    menu_build(core->a, title, entries, count, cl->tty->sx, &menu);
    if (menu.count == 0) {
        sessions_menu_drop(&menu);
        return SESSIONS_CMD_NORMAL;
    }

    const struct sessions_mouse *mouse = item->has_event && item->event.has_mouse ? &item->event.mouse : nullptr;
    const struct sessions_found *target = &item->target;
    const uint32_t *tab_index = target->has_idx ? &target->idx : target->has_tab_index ? &target->tab_index : nullptr;
    const uint32_t *pane = target->has_pane ? &target->pane : item->current.has_pane ? &item->current.pane : nullptr;
    uint32_t px;
    uint32_t py;
    if (!sessions_menu_position(core, client, pane, tab_index, mouse, x, y, menu.width + 4, (uint32_t)menu.count + 2,
                                &px, &py)) {
        sessions_menu_drop(&menu);
        return SESSIONS_CMD_NORMAL;
    }

    uint32_t flags = mouse != nullptr && mouse->valid ? 0 : SESSIONS_MENU_NOMOUSE;
    struct sessions_origin origin;
    sessions_item_origin(item, &origin);
    if (target->has_session) {
        origin.current = *target;
    }
    uint64_t id = item->id;
    if (sessions_menu_display(core, client, &menu, flags, 0, &id, px, py, SESSIONS_BOX_LINES_DEFAULT, nullptr,
                              &origin, nullptr, nullptr, nullptr)) {
        return SESSIONS_CMD_WAIT;
    }
    return SESSIONS_CMD_NORMAL;
}

// A menu centred on a client whose answer goes to cb.
static bool menu_centred_with(struct sessions_core *core, uint32_t client, struct sessions_menu *m,
                              sessions_menu_choice *cb, void *data, sessions_menu_choice_drop *drop) {
    const struct sessions_client *cl = sessions_core_client(core, client);
    uint32_t sx = cl->tty->sx;
    uint32_t sy = cl->tty->sy;
    uint32_t w = m->width + 4;
    uint32_t h = (uint32_t)m->count + 2;
    uint32_t px = sx > w ? (sx - w) / 2 : 0;
    uint32_t py = sy > h ? (sy - h) / 2 : 0;
    return sessions_menu_display(core, client, m, 0, 0, nullptr, px, py, SESSIONS_BOX_LINES_DEFAULT, nullptr, nullptr,
                                 cb, data, drop);
}

// sessions_menu_centred's answer, passed on.
struct menu_centred_answer {
    sessions_client_menu_choice *choice;
    void *data;
};

static void menu_centred_choice(struct sessions_core *core, uint32_t client, void *data, bool picked, uint32_t line,
                                platform_key_code key) {
    (void)client;
    const struct menu_centred_answer *ans = data;
    ans->choice(core, ans->data, picked, line, picked ? key : PLATFORM_KEYC_NONE);
}

static void menu_centred_answer_drop(struct allocator *a, void *data) {
    struct menu_centred_answer *ans = data;
    ALLOC_DROP(a, ans, 1);
}

bool sessions_menu_centred(struct sessions_core *core, uint32_t client, str title,
                           const struct sessions_client_menu_line *lines, size_t count,
                           sessions_client_menu_choice *choice, void *data) {
    const struct sessions_client *cl = sessions_core_client(core, client);
    if (cl == nullptr) {
        return false;
    }
    struct sessions_menu m;
    sessions_menu_init(&m, core->a, title);
    for (size_t i = 0; i < count; i++) {
        platform_key_code key = menu_key_of(lines[i].has_key, lines[i].key);
        sessions_menu_add(&m, lines[i].has_name ? &lines[i].name : nullptr, key, nullptr, cl->tty->sx);
    }
    struct menu_centred_answer *ans = ALLOC(core->a, struct menu_centred_answer, 1);
    *ans = (struct menu_centred_answer){.choice = choice, .data = data};
    return menu_centred_with(core, client, &m, menu_centred_choice, ans, menu_centred_answer_drop);
}

// sessions_menu_ask's answer: the line picked is the entry's number, as the Rust's ask passes it.
struct menu_ask_answer {
    sessions_menu_answer *on_answer;
};

static void menu_ask_choice(struct sessions_core *core, uint32_t client, void *data, bool picked, uint32_t line,
                            platform_key_code key) {
    (void)client;
    const struct menu_ask_answer *ans = data;
    ans->on_answer(core, picked, picked ? line : 0, picked ? key : PLATFORM_KEYC_NONE);
}

static void menu_ask_answer_drop(struct allocator *a, void *data) {
    struct menu_ask_answer *ans = data;
    ALLOC_DROP(a, ans, 1);
}

bool sessions_menu_ask(struct sessions_core *core, uint32_t client, str title, struct sessions_menu_entry *entries,
                       size_t count, sessions_menu_answer *on_answer) {
    menu_entries_drop(core->a, entries, count);
    const struct sessions_client *cl = sessions_core_client(core, client);
    if (cl == nullptr) {
        return false;
    }
    struct sessions_menu m;
    sessions_menu_init(&m, core->a, title);
    for (size_t i = 0; i < count; i++) {
        platform_key_code key = menu_key_of(entries[i].has_key, entries[i].key);
        sessions_menu_add(&m, entries[i].label.len == 0 ? nullptr : &entries[i].label, key, nullptr, cl->tty->sx);
    }
    struct menu_ask_answer *ans = ALLOC(core->a, struct menu_ask_answer, 1);
    *ans = (struct menu_ask_answer){.on_answer = on_answer};
    return menu_centred_with(core, client, &m, menu_ask_choice, ans, menu_ask_answer_drop);
}

// sessions_menu_show's answer: each line's action, and what a close with no pick calls.
struct menu_show_answer {
    struct sessions_menu_item *lines;
    size_t count;
    sessions_menu_closed *closed;
};

static void menu_show_choice(struct sessions_core *core, uint32_t client, void *data, bool picked, uint32_t line,
                             platform_key_code key) {
    (void)key;
    const struct menu_show_answer *ans = data;
    if (!picked) {
        ans->closed(core, client);
        return;
    }
    if (line >= ans->count || !ans->lines[line].has_action) {
        return;
    }
    struct sessions_origin origin = {0};
    struct sessions_actions actions;
    sessions_actions_init(&actions);
    struct sessions_action action;
    sessions_action_clone(core->a, &action, &ans->lines[line].action);
    sessions_actions_push(core->a, &actions, action);
    sessions_queue_run_actions(core, &client, &origin, &actions);
}

static void menu_show_answer_drop(struct allocator *a, void *data) {
    struct menu_show_answer *ans = data;
    for (size_t i = 0; i < ans->count; i++) {
        if (ans->lines[i].has_action) {
            sessions_action_drop(a, &ans->lines[i].action);
        }
    }
    if (ans->count != 0) {
        ALLOC_DROP(a, ans->lines, ans->count);
    }
    ALLOC_DROP(a, ans, 1);
}

bool sessions_menu_show(struct sessions_core *core, uint32_t client, str title, struct sessions_menu_entry *entries,
                        size_t count, sessions_menu_closed *closed) {
    const struct sessions_client *cl = sessions_core_client(core, client);
    if (cl == nullptr) {
        menu_entries_drop(core->a, entries, count);
        return false;
    }
    struct sessions_menu m;
    menu_build(core->a, title, entries, count, cl->tty->sx, &m);
    struct menu_show_answer *ans = ALLOC_ZEROED(core->a, struct menu_show_answer, 1);
    ans->closed = closed;
    ans->count = m.count;
    if (m.count != 0) {
        ans->lines = ALLOC_ZEROED(core->a, struct sessions_menu_item, m.count);
    }
    for (size_t i = 0; i < m.count; i++) {
        if (m.items[i].has_action) {
            ans->lines[i].has_action = true;
            sessions_action_clone(core->a, &ans->lines[i].action, &m.items[i].action);
        }
    }
    return menu_centred_with(core, client, &m, menu_show_choice, ans, menu_show_answer_drop);
}
