// menu open, popup open, picker open.
//
// Stated differences from the C (nothing reads them):
// - A menu item's action is typed (a request or a handler), never command text.
// - A picker's program is named by the capability the build's role table gives it, not a format
//   naming an option (`#{@fzt-automate}`); a tool's picker rows and pick are read here, typed.
// - The positions' arithmetic is the C's on Linux (`long` 64 bits).
// - A picker runs in a resident (popup_display_resident), given its rows typed (resident.proto's
//   MenuStart): rows a command-line client pipes in are read as the picker's text rows (depth,
//   name, description, hint, id, tags, tab separated), a line that isn't one read as best it can
//   be. Its pick is the menu's typed one, else what it gave as its output is read as before.
//
// From tmux's cmd-display-menu.c:
// Copyright (c) 2019 Nicholas Marriott <nicholas.marriott@gmail.com>
// From tmux's cmd-display-picker.c (no copyright line).
// ISC licence: see COPYING.
#include "sessions/commands.h"

#include <inttypes.h>
#include <stdio.h>

#include "sessions/answer.h"
#include "sessions/client.h"
#include "sessions/core.h"
#include "sessions/environment.h"
#include "sessions/file.h"
#include "sessions/format.h"
#include "sessions/key_bindings.h"
#include "sessions/keys.h"
#include "sessions/menu.h"
#include "sessions/options.h"
#include "sessions/pane.h"
#include "sessions/popup.h"
#include "sessions/registry.h"
#include "sessions/server.h"
#include "sessions/status.h"
#include "sessions/tty.h"
#include "sessions/ui.h"
#include "sessions/world_shell.h"

// --- Where it opens ------------------------------------------------------------------------------

static void menu_cmd_var(struct sessions_menu_pos_vars *v, const char *key, int64_t n) {
    size_t i = v->n++;
    int len = snprintf(v->text[i], sizeof v->text[i], "%" PRId64, n);
    v->v[i] = (struct sessions_format_extra){.key = str_from(key), .value = {v->text[i], (size_t)len}};
}

void sessions_menu_cmd_pos_vars(const struct sessions_menu_pos_facts *f, uint32_t w, uint32_t h,
                                struct sessions_menu_pos_vars *v) {
    uint32_t sx = f->tty_sx;
    uint32_t sy = f->tty_sy;
    v->n = 0;
    if (f->has_mouse) {
        menu_cmd_var(v, "popup_mouse_x", f->mouse_x);
        menu_cmd_var(v, "popup_mouse_y", f->mouse_y);
    }
    int32_t top = f->status_at;
    if (top != -1) {
        uint32_t lines = f->status_lines;
        top = top == 0 ? (int32_t)lines : 0;
        if (f->has_tab_range) {
            menu_cmd_var(v, "popup_tab_status_line_x", f->tab_range_start);
            if (f->status_position == 0) {
                menu_cmd_var(v, "popup_tab_status_line_y", (uint32_t)(f->tab_range_line + 1 + h));
            } else {
                menu_cmd_var(v, "popup_tab_status_line_y", (uint32_t)(sy - lines + f->tab_range_line));
            }
        }
        if (f->status_position == 0) {
            menu_cmd_var(v, "popup_status_line_y", (uint32_t)(lines + h));
        } else {
            menu_cmd_var(v, "popup_status_line_y", (uint32_t)(sy - lines));
        }
    } else {
        top = 0;
    }
    menu_cmd_var(v, "popup_width", w);
    menu_cmd_var(v, "popup_height", h);

    int64_t n = (int64_t)(uint32_t)(sx - 1) / 2 - (int64_t)(w / 2);
    menu_cmd_var(v, "popup_centre_x", n < 0 ? 0 : n);
    n = (uint32_t)((uint32_t)(sy - 1) / 2 + h / 2);
    menu_cmd_var(v, "popup_centre_y", n >= (int64_t)sy ? (int64_t)(uint32_t)(sy - h) : n);

    if (f->has_mouse) {
        uint32_t mx = f->mouse_x;
        uint32_t my = f->mouse_y;
        n = (int64_t)mx - (int64_t)(w / 2);
        menu_cmd_var(v, "popup_mouse_centre_x", n < 0 ? 0 : n);
        n = (uint32_t)(my - h / 2);
        menu_cmd_var(v, "popup_mouse_centre_y", n + (int64_t)h >= (int64_t)sy ? (int64_t)(uint32_t)(sy - h) : n);
        n = (int64_t)my + (int64_t)h;
        menu_cmd_var(v, "popup_mouse_top", n >= (int64_t)sy ? (int64_t)sy - 1 : n);
        n = (uint32_t)(my - h);
        menu_cmd_var(v, "popup_mouse_bottom", n);
    }

    n = (uint32_t)((uint32_t)top + f->pane_yoff - f->oy + h);
    menu_cmd_var(v, "popup_pane_top", n >= (int64_t)sy ? (int64_t)(uint32_t)(sy - h) : n);
    menu_cmd_var(v, "popup_pane_bottom", (uint32_t)((uint32_t)top + f->pane_yoff + f->pane_sy - f->oy));
    menu_cmd_var(v, "popup_pane_left", (uint32_t)(f->pane_xoff - f->ox));
    n = (int64_t)f->pane_xoff + (int64_t)f->pane_sx - (int64_t)f->ox - (int64_t)w;
    menu_cmd_var(v, "popup_pane_right", n < 0 ? 0 : n);
}

static bool menu_cmd_space(char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f';
}

int64_t sessions_menu_cmd_strtol(str s) {
    size_t i = 0;
    while (i < s.len && menu_cmd_space(s.ptr[i])) {
        i++;
    }
    bool neg = false;
    if (i < s.len && (s.ptr[i] == '-' || s.ptr[i] == '+')) {
        neg = s.ptr[i] == '-';
        i++;
    }
    int64_t n = 0;
    bool over = false;
    for (; i < s.len && s.ptr[i] >= '0' && s.ptr[i] <= '9'; i++) {
        int64_t d = s.ptr[i] - '0';
        if (n > (INT64_MAX - d) / 10) {
            over = true;
        } else {
            n = n * 10 + d;
        }
    }
    if (over) {
        n = INT64_MAX;
    }
    return neg ? -n : n;
}

str sessions_menu_cmd_x_template(const str *x) {
    if (x == nullptr || str_eq(*x, STR("C"))) {
        return STR("#{popup_centre_x}");
    }
    if (str_eq(*x, STR("R"))) {
        return STR("#{popup_pane_right}");
    }
    if (str_eq(*x, STR("P"))) {
        return STR("#{popup_pane_left}");
    }
    if (str_eq(*x, STR("M"))) {
        return STR("#{popup_mouse_centre_x}");
    }
    if (str_eq(*x, STR("W"))) {
        return STR("#{popup_tab_status_line_x}");
    }
    return *x;
}

str sessions_menu_cmd_y_template(const str *y) {
    if (y == nullptr || str_eq(*y, STR("C"))) {
        return STR("#{popup_centre_y}");
    }
    if (str_eq(*y, STR("P"))) {
        return STR("#{popup_pane_bottom}");
    }
    if (str_eq(*y, STR("M"))) {
        return STR("#{popup_mouse_top}");
    }
    if (str_eq(*y, STR("S"))) {
        return STR("#{popup_status_line_y}");
    }
    if (str_eq(*y, STR("W"))) {
        return STR("#{popup_tab_status_line_y}");
    }
    return *y;
}

static bool menu_cmd_name_char(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
}

void sessions_menu_cmd_expand_pos(const struct sessions_core *core, const struct sessions_format_context *ctx,
                                  const struct sessions_menu_pos_vars *v, str template, struct buf *out) {
    if (str_starts_with(template, STR("#{")) && template.len >= 3 && template.ptr[template.len - 1] == '}') {
        str name = str_slice(template, 2, template.len - 3);
        bool plain = true;
        for (size_t i = 0; i < name.len; i++) {
            plain = plain && menu_cmd_name_char(name.ptr[i]);
        }
        if (plain) {
            for (size_t i = 0; i < v->n; i++) {
                if (str_eq(v->v[i].key, name)) {
                    buf_put(out, v->v[i].value);
                    break;
                }
            }
            return;
        }
    }
    if (str_find(template, STR("#")) == template.len || core == nullptr) {
        buf_put(out, template);
        return;
    }
    sessions_commands_expand(core, ctx, v->v, v->n, template, false, false, out);
}

void sessions_menu_cmd_place(str x, str y, uint32_t sx, uint32_t sy, uint32_t w, uint32_t h, uint32_t *px,
                             uint32_t *py) {
    int64_t n = sessions_menu_cmd_strtol(x);
    if (n + (int64_t)w >= (int64_t)sx) {
        n = (int64_t)sx - (int64_t)w;
    } else if (n < 0) {
        n = 0;
    }
    *px = (uint32_t)n;
    n = sessions_menu_cmd_strtol(y);
    if (n < (int64_t)h) {
        n = 0;
    } else {
        n -= h;
    }
    if (n + (int64_t)h >= (int64_t)sy) {
        n = (int64_t)sy - (int64_t)h;
    } else if (n < 0) {
        n = 0;
    }
    *py = (uint32_t)n;
}

// The status bar line and start column of the tab idx's range (STYLE_RANGE_WINDOW).
static bool menu_cmd_tab_range(const struct sessions_core *core, uint32_t client, uint32_t idx, uint32_t *line,
                               uint32_t *start) {
    const struct sessions_client_status *st = sessions_status_get(core, client);
    if (st == nullptr) {
        return false;
    }
    uint32_t lines = sessions_status_line_size(core, client);
    for (uint32_t l = 0; l < lines && l < SESSIONS_STATUS_LINES_LIMIT; l++) {
        const struct sessions_style_ranges *ranges = &st->entries[l].ranges;
        for (size_t i = 0; i < ranges->len; i++) {
            const struct sessions_style_range *sr = &ranges->items[i];
            if (sr->type == SESSIONS_STYLE_RANGE_WINDOW && sr->argument == idx) {
                *line = l;
                *start = sr->start;
                return true;
            }
        }
    }
    return false;
}

// The format context of the item's target (format_create_from_target).
static struct sessions_format_context menu_cmd_target_context(const struct sessions_item *item) {
    const struct sessions_found *t = &item->target;
    return (struct sessions_format_context){.has_client = item->has_target_client,
                                            .client = item->target_client,
                                            .has_session = t->has_session,
                                            .session = t->session,
                                            .has_tab = t->has_tab,
                                            .tab = t->tab,
                                            .has_pane = t->has_pane,
                                            .pane = t->pane};
}

// Where a box of w by h opens on the target client, or false if it is too big
// (cmd_display_menu_get_pos).
static bool menu_cmd_get_pos(const struct sessions_core *core, const struct sessions_item *item, uint32_t tc,
                             const str *x, const str *y, uint32_t w, uint32_t h, uint32_t *px, uint32_t *py) {
    const struct sessions_client *client = sessions_core_client(core, tc);
    if (client == nullptr) {
        return false;
    }
    struct sessions_menu_pos_facts f = {.tty_sx = client->tty->sx, .tty_sy = client->tty->sy};
    if (w > f.tty_sx || h > f.tty_sy) {
        return false;
    }
    if (item->has_event && item->event.has_mouse && item->event.mouse.valid) {
        f.has_mouse = true;
        f.mouse_x = item->event.mouse.x;
        f.mouse_y = item->event.mouse.y;
    }
    f.status_at = sessions_status_at_line(core, tc);
    uint32_t osx;
    uint32_t osy;
    sessions_tty_window_offset(core, tc, &f.ox, &f.oy, &osx, &osy);
    const struct sessions_pane *wp = item->target.has_pane ? sessions_core_pane(core, item->target.pane) : nullptr;
    if (wp != nullptr) {
        f.pane_xoff = wp->xoff;
        f.pane_yoff = wp->yoff;
        f.pane_sx = wp->sx;
        f.pane_sy = wp->sy;
    }
    if (f.status_at != -1) {
        f.status_lines = sessions_status_line_size(core, tc);
        if (item->target.has_tab_index) {
            f.has_tab_range = menu_cmd_tab_range(core, tc, item->target.tab_index, &f.tab_range_line,
                                                 &f.tab_range_start);
        }
    }
    if (client->has_session) {
        struct sessions_place place = {SESSIONS_PLACE_SESSION, client->session};
        f.status_position = sessions_options_get_number(core, place, STR("status-position"));
    }
    struct sessions_menu_pos_vars *v = ALLOC_ZEROED(core->a, struct sessions_menu_pos_vars, 1);
    sessions_menu_cmd_pos_vars(&f, w, h, v);
    struct sessions_format_context ctx = menu_cmd_target_context(item);
    struct buf ex;
    struct buf ey;
    buf_init(&ex, core->a);
    buf_init(&ey, core->a);
    sessions_menu_cmd_expand_pos(core, &ctx, v, sessions_menu_cmd_x_template(x), &ex);
    sessions_menu_cmd_expand_pos(core, &ctx, v, sessions_menu_cmd_y_template(y), &ey);
    sessions_menu_cmd_place(buf_str(&ex), buf_str(&ey), f.tty_sx, f.tty_sy, w, h, px, py);
    buf_drop(&ex);
    buf_drop(&ey);
    ALLOC_DROP(core->a, v, 1);
    return true;
}

// A border's lines from -b, by the option's choices; false (the item told why) for a bad one.
bool sessions_menu_cmd_border_lines(const struct sessions_core *core, struct sessions_item *item, const char *option,
                                  bool has, str value, enum vt_box_lines *out) {
    if (!has) {
        *out = VT_BOX_LINES_DEFAULT;
        return true;
    }
    const struct sessions_option_entry *entry = sessions_options_table_find(core, str_from(option));
    if (entry == nullptr) {
        sessions_item_errorf(item, "%s unknown option", option);
        return false;
    }
    int64_t n;
    struct error err;
    if (sessions_options_find_choice(entry, value, &n, &err) != status_ok) {
        str why = error_text(&err);
        sessions_item_errorf(item, "%s %.*s", option, (int)why.len, why.ptr);
        return false;
    }
    // The choices in the table's order follow the default.
    *out = (enum vt_box_lines)(VT_BOX_LINES_SINGLE + n);
    return true;
}

// A size from -w or -h (args_string_percentage) within min and the terminal's size; false (the
// item told "<what> <why>") for a bad one.
bool sessions_menu_cmd_size(struct sessions_item *item, const char *what, str value, int64_t min, uint32_t total,
                          uint32_t *out) {
    int64_t n;
    struct error err;
    if (sessions_string_percentage(value, min, total, total, &n, &err) != status_ok) {
        str why = error_text(&err);
        sessions_item_errorf(item, "%s %.*s", what, (int)why.len, why.ptr);
        return false;
    }
    *out = (uint32_t)n;
    return true;
}

// --- menu open ------------------------------------------------------------------------------------

// The menu's lines once its items are added as menu_add_item adds them: a name expanded against
// the item's target, one expanding to nothing left out, a separator for an empty name. The actions
// are taken.
static void menu_cmd_build(const struct sessions_core *core, const struct sessions_item *item, str title,
                           const struct lang_menu_item_list *items, struct sessions_action *actions, uint32_t sx,
                           struct sessions_menu *m) {
    sessions_menu_init(m, core->a, title);
    struct buf label;
    buf_init(&label, core->a);
    for (size_t i = 0; i < items->len; i++) {
        const struct lang_menu_item *mi = &items->items[i];
        if (mi->name.len == 0) {
            sessions_menu_add(m, nullptr, PLATFORM_KEYC_NONE, nullptr, sx);
            continue;
        }
        buf_clear(&label);
        sessions_commands_expand_from_target(core, item, mi->name, &label);
        if (label.len == 0) {
            sessions_action_drop(core->a, &actions[i]);
            continue;
        }
        platform_key_code key = PLATFORM_KEYC_NONE;
        if (mi->key.len != 0 && !sessions_key_from_name(mi->key, &key)) {
            key = PLATFORM_KEYC_NONE;
        }
        str name = buf_str(&label);
        sessions_menu_add(m, &name, key, &actions[i], sx);
    }
    buf_drop(&label);
}

static enum sessions_cmd_result menu_cmd_open(struct sessions_core *core, struct sessions_item *item) {
    const struct lang_menu_open *r = lang_request_get_menu_open(item->request);
    if (r == nullptr) {
        return sessions_commands_wrong(item);
    }
    struct sessions_found target;
    if (!sessions_commands_find(core, item, r->target, SESSIONS_TARGET_PANE, 0, &target)) {
        return SESSIONS_CMD_ERROR;
    }
    bool has_tc;
    uint32_t tc;
    if (!sessions_commands_target_client(core, item, r->client, false, &has_tc, &tc) || !has_tc) {
        return SESSIONS_CMD_ERROR;
    }
    const struct sessions_client *cl = sessions_core_client(core, tc);
    if (cl == nullptr || cl->overlay != nullptr) {
        return SESSIONS_CMD_NORMAL;
    }
    int32_t starting_choice = 0;
    if (r->has_starting_choice) {
        if (str_eq(r->starting_choice, STR("-"))) {
            starting_choice = -1;
        } else {
            int64_t n;
            struct error err;
            if (vt_strtonum(r->starting_choice, 0, UINT32_MAX, &n, &err) != status_ok) {
                str why = error_text(&err);
                sessions_item_errorf(item, "starting choice %.*s", (int)why.len, why.ptr);
                return SESSIONS_CMD_ERROR;
            }
            starting_choice = (int32_t)(uint32_t)n;
        }
    }

    // Each item's action, checked before anything is shown.
    size_t count = r->items.len;
    struct sessions_action *actions = count == 0 ? nullptr : ALLOC(core->a, struct sessions_action, count);
    for (size_t i = 0; i < count; i++) {
        actions[i] = sessions_action_handler("");
    }
    struct buf why;
    buf_init(&why, core->a);
    bool ok = true;
    for (size_t i = 0; i < count && ok; i++) {
        const struct lang_menu_item *mi = &r->items.items[i];
        if (mi->name.len == 0) {
            continue;
        }
        if (mi->action == nullptr) {
            sessions_item_error(item, STR("not enough arguments"));
            ok = false;
        } else if (!sessions_commands_action(core, mi->action, &actions[i], &why)) {
            sessions_item_error(item, buf_str(&why));
            ok = false;
        }
    }
    buf_drop(&why);
    enum vt_box_lines lines = VT_BOX_LINES_DEFAULT;
    ok = ok && sessions_menu_cmd_border_lines(core, item, "menu-border-lines", r->has_border_lines, r->border_lines, &lines);
    if (!ok) {
        for (size_t i = 0; i < count; i++) {
            sessions_action_drop(core->a, &actions[i]);
        }
        if (actions != nullptr) {
            ALLOC_DROP(core->a, actions, count);
        }
        return SESSIONS_CMD_ERROR;
    }

    struct buf title;
    buf_init(&title, core->a);
    if (r->has_title) {
        sessions_commands_expand_from_target(core, item, r->title, &title);
    }
    struct sessions_menu menu;
    menu_cmd_build(core, item, buf_str(&title), &r->items, actions, cl->tty->sx, &menu);
    buf_drop(&title);
    if (actions != nullptr) {
        ALLOC_DROP(core->a, actions, count);
    }

    uint32_t flags = 0;
    if (r->stay_open) {
        flags |= SESSIONS_MENU_STAYOPEN;
    }
    bool mouse = item->has_event && item->event.has_mouse && item->event.mouse.valid;
    if (!mouse && !r->mouse_click) {
        flags |= SESSIONS_MENU_NOMOUSE;
    }
    if (menu.count == 0) {
        sessions_menu_drop(&menu);
        return SESSIONS_CMD_NORMAL;
    }
    uint32_t px;
    uint32_t py;
    if (!menu_cmd_get_pos(core, item, tc, r->has_x ? &r->x : nullptr, r->has_y ? &r->y : nullptr, menu.width + 4,
                          (uint32_t)menu.count + 2, &px, &py)) {
        sessions_menu_drop(&menu);
        return SESSIONS_CMD_NORMAL;
    }

    struct sessions_menu_styles styles = {0};
    if (r->has_style) {
        styles.has_style = true;
        buf_init(&styles.style, core->a);
        buf_put(&styles.style, r->style);
    }
    if (r->has_selected_style) {
        styles.has_selected = true;
        buf_init(&styles.selected, core->a);
        buf_put(&styles.selected, r->selected_style);
    }
    if (r->has_border_style) {
        styles.has_border = true;
        buf_init(&styles.border, core->a);
        buf_put(&styles.border, r->border_style);
    }
    struct sessions_origin origin;
    sessions_item_origin(item, &origin);
    if (item->target.has_session) {
        origin.current = item->target;
    }
    uint64_t id = item->id;
    if (sessions_menu_display(core, tc, &menu, flags, starting_choice, &id, px, py, lines, &styles, &origin, nullptr,
                              nullptr, nullptr)) {
        return SESSIONS_CMD_WAIT;
    }
    return SESSIONS_CMD_NORMAL;
}

// --- popup open -----------------------------------------------------------------------------------

int32_t sessions_popup_cmd_close_flags(enum lang_popup_close close, bool any_key, bool clear, bool modify) {
    int32_t flags = -1;
    if (clear || !modify) {
        flags = 0;
    }
    int32_t add = 0;
    if (close == lang_popup_close_on_success) {
        add |= (int32_t)SESSIONS_POPUP_CLOSEEXITZERO;
    } else if (close == lang_popup_close_on_exit) {
        add |= (int32_t)SESSIONS_POPUP_CLOSEEXIT;
    }
    if (any_key) {
        add |= (int32_t)SESSIONS_POPUP_CLOSEANYKEY;
    }
    if (add != 0) {
        flags = flags == -1 ? add : flags | add;
    }
    return flags;
}

static enum sessions_cmd_result menu_cmd_popup_modify(struct sessions_core *core, struct sessions_item *item,
                                                      const struct lang_popup_open *r, uint32_t tc,
                                                      enum vt_box_lines lines, str title, int32_t flags) {
    (void)item;
    uint32_t f = (uint32_t)flags;
    (void)sessions_popup_modify(core, tc, &title, r->has_style ? &r->style : nullptr,
                                r->has_border_style ? &r->border_style : nullptr, lines, flags >= 0 ? &f : nullptr);
    return SESSIONS_CMD_NORMAL;
}

static enum sessions_cmd_result menu_cmd_popup(struct sessions_core *core, struct sessions_item *item) {
    const struct lang_popup_open *r = lang_request_get_popup_open(item->request);
    if (r == nullptr) {
        return sessions_commands_wrong(item);
    }
    struct sessions_found target;
    if (!sessions_commands_find(core, item, r->target, SESSIONS_TARGET_PANE, 0, &target)) {
        return SESSIONS_CMD_ERROR;
    }
    bool has_tc;
    uint32_t tc;
    if (!sessions_commands_target_client(core, item, r->client, false, &has_tc, &tc) || !has_tc) {
        return SESSIONS_CMD_ERROR;
    }
    if (!target.has_session) {
        return SESSIONS_CMD_ERROR;
    }
    uint32_t s = target.session;
    if (r->close_existing) {
        sessions_client_clear_overlay(core, tc);
        return SESSIONS_CMD_NORMAL;
    }
    bool modify = sessions_popup_present(core, tc);
    const struct sessions_client *cl = sessions_core_client(core, tc);
    if (!modify && cl != nullptr && cl->overlay != nullptr) {
        return SESSIONS_CMD_NORMAL;
    }
    uint32_t tty_sx = cl == nullptr ? 0 : cl->tty->sx;
    uint32_t tty_sy = cl == nullptr ? 0 : cl->tty->sy;

    uint32_t w = 0;
    uint32_t h = 0;
    uint32_t px = 0;
    uint32_t py = 0;
    if (!modify) {
        h = tty_sy / 2;
        if (r->has_height && !sessions_menu_cmd_size(item, "height", r->height, 1, tty_sy, &h)) {
            return SESSIONS_CMD_ERROR;
        }
        w = tty_sx / 2;
        if (r->has_width && !sessions_menu_cmd_size(item, "width", r->width, 1, tty_sx, &w)) {
            return SESSIONS_CMD_ERROR;
        }
        w = w < tty_sx ? w : tty_sx;
        h = h < tty_sy ? h : tty_sy;
        if (!menu_cmd_get_pos(core, item, tc, r->has_x ? &r->x : nullptr, r->has_y ? &r->y : nullptr, w, h, &px,
                              &py)) {
            return SESSIONS_CMD_NORMAL;
        }
    }

    enum vt_box_lines lines = VT_BOX_LINES_NONE;
    if (!r->no_border &&
        !sessions_menu_cmd_border_lines(core, item, "popup-border-lines", r->has_border_lines, r->border_lines, &lines)) {
        return SESSIONS_CMD_ERROR;
    }
    struct buf title;
    buf_init(&title, core->a);
    if (r->has_title) {
        sessions_commands_expand_from_target(core, item, r->title, &title);
    }
    int32_t flags = sessions_popup_cmd_close_flags(r->close, r->any_key_closes, r->clear_close_options, modify);
    if (modify) {
        enum sessions_cmd_result result = menu_cmd_popup_modify(core, item, r, tc, lines, buf_str(&title), flags);
        buf_drop(&title);
        return result;
    }

    // The program: a command line for the world's shell (the one word given, or default-command),
    // or its words; the world's shell itself when there is no line.
    const struct lang_program *prog = r->program;
    size_t count = prog == nullptr ? 0 : prog->argv.len;
    struct buf cwd;
    buf_init(&cwd, core->a);
    if (prog == nullptr || prog->working_directory.len == 0) {
        sessions_client_cwd(core, &tc, &s, &cwd);
    } else {
        sessions_commands_expand_from_target(core, item, prog->working_directory, &cwd);
    }
    bool has_shell = count <= 1;
    str shell = {0};
    if (count == 0) {
        struct sessions_place place = {SESSIONS_PLACE_SESSION, s};
        shell = sessions_options_get_string(core, place, STR("default-command"));
    } else if (count == 1) {
        shell = prog->argv.items[0];
    }
    struct sessions_words words = {0};
    const str *argv = nullptr;
    str *own_argv = nullptr;
    size_t argc = 0;
    if (count <= 1 && shell.len == 0) {
        has_shell = false;
        sessions_shell_words(core->a, &words);
        own_argv = ALLOC(core->a, str, words.count);
        for (size_t i = 0; i < words.count; i++) {
            own_argv[i] = buf_str(&words.words[i]);
        }
        argv = own_argv;
        argc = words.count;
    } else if (count != 0) {
        argv = prog->argv.items;
        argc = count;
    }
    struct sessions_environment *env = nullptr;
    if (prog != nullptr && prog->environment.len != 0) {
        env = sessions_environment_new(core->a);
        struct buf var;
        buf_init(&var, core->a);
        for (size_t i = 0; i < prog->environment.len; i++) {
            const struct lang_pair *p = &prog->environment.items[i];
            buf_clear(&var);
            buf_format(&var, "%.*s=%.*s", (int)p->key.len, p->key.ptr, (int)p->value.len, p->value.ptr);
            sessions_environment_put(env, buf_str(&var), 0);
        }
        buf_drop(&var);
    }

    str title_text = buf_str(&title);
    str cwd_text = buf_str(&cwd);
    uint64_t id = item->id;
    struct sessions_popup_spec spec = {
        .flags = (uint32_t)flags,
        .lines = lines,
        .item = &id,
        .px = px,
        .py = py,
        .sx = w,
        .sy = h,
        .title = &title_text,
        .session = &s,
        .style = r->has_style ? &r->style : nullptr,
        .border_style = r->has_border_style ? &r->border_style : nullptr,
    };
    struct sessions_popup_run run = {
        .shell = has_shell ? &shell : nullptr,
        .argv = argv,
        .argc = argc,
        .environment = env,
        .cwd = &cwd_text,
    };
    uint64_t popup;
    bool shown = sessions_popup_display(core, tc, &spec, &run, nullptr, &popup);
    if (env != nullptr) {
        sessions_environment_free(core->a, env);
    }
    if (own_argv != nullptr) {
        ALLOC_DROP(core->a, own_argv, words.count);
    }
    sessions_words_drop(&words);
    buf_drop(&cwd);
    buf_drop(&title);
    return shown ? SESSIONS_CMD_WAIT : SESSIONS_CMD_NORMAL;
}

// --- picker open ----------------------------------------------------------------------------------

bool sessions_commands_program_for_capability(const struct sessions_core *core, str capability,
                                              const struct lang_strs *args, struct sessions_words *out) {
    // A program named by its path (a test's stand-in) runs as it is; a bare name is a role of the
    // world, run as this build's own file with the role first, never a name looked up on PATH. It
    // may name options, as #{@fzt-automate} (cmd-display-picker.c expanded it).
    struct buf expanded;
    buf_init(&expanded, core->a);
    if (str_find(capability, STR("#{")) != capability.len) {
        struct sessions_format_context ctx = {0};
        sessions_format_expand(core, &ctx, capability, &expanded);
    } else {
        buf_put(&expanded, capability);
    }
    if (expanded.len == 0) {
        buf_drop(&expanded);
        return false;
    }
    str cap = buf_str(&expanded);
    bool path = str_find(cap, STR("/")) != cap.len || str_find(cap, STR("\\")) != cap.len;
    size_t n = (path ? 1 : 2) + args->len;
    out->count = n;
    out->words = ALLOC(core->a, struct buf, n);
    size_t at = 0;
    if (!path) {
        buf_init(&out->words[at], core->a);
        sessions_shell_file(&out->words[at]);
        at++;
    }
    buf_init(&out->words[at], core->a);
    buf_put(&out->words[at], cap);
    at++;
    for (size_t i = 0; i < args->len; i++, at++) {
        buf_init(&out->words[at], core->a);
        buf_put(&out->words[at], args->items[i]);
    }
    buf_drop(&expanded);
    return true;
}

// An open picker's facts (struct picker).
struct menu_cmd_picker {
    uint64_t item;
    // The client that asked, whose standard input the rows were.
    bool has_c;
    uint32_t c;
    uint32_t tc;
    uint32_t s;
    enum vt_box_lines lines;
    uint32_t px;
    uint32_t py;
    uint32_t sx;
    uint32_t sy;
    struct sessions_words argv;
    struct buf cwd;
};

static void menu_cmd_picker_drop(struct allocator *a, void *data) {
    struct menu_cmd_picker *pk = data;
    sessions_words_drop(&pk->argv);
    buf_drop(&pk->cwd);
    ALLOC_DROP(a, pk, 1);
}

// What the picker's popup answers with as it closes: its item and the client to print to.
struct menu_cmd_picked {
    uint64_t item;
    bool has_c;
    uint32_t c;
};

static void menu_cmd_picked_drop(struct allocator *a, void *data) {
    struct menu_cmd_picked *p = data;
    ALLOC_DROP(a, p, 1);
}

// The picker's popup closed: a tool's picker is answered with the pick, typed (the menu's own, else
// read from its output), and a command-line client is printed its output.
static void menu_cmd_picker_closed(struct sessions_core *core, int32_t status, const struct lang_picker_answer *pick,
                                   str out, void *data) {
    struct menu_cmd_picked *p = data;
    struct sessions_item *item = sessions_queue_find(core, p->item);
    if (item != nullptr) {
        uint32_t row = 0;
        struct buf text;
        buf_init(&text, core->a);
        bool picked;
        if (pick != nullptr) {
            const uint32_t *r = lang_picker_answer_get_row(pick);
            picked = status == 0 && r != nullptr;
            row = r != nullptr ? *r : 0;
            buf_put(&text, pick->text);
        } else {
            picked = sessions_answer_picker_output(status, out, &row, &text);
        }
        sessions_item_answer(item, sessions_answer_picked(core->a, picked ? &row : nullptr, buf_str(&text)));
        buf_drop(&text);
    }
    if (p->has_c) {
        const struct sessions_client *c = sessions_core_client(core, p->c);
        bool alive = c != nullptr && (c->flags & SESSIONS_CLIENT_DEAD) == 0;
        if (status == 0 && alive && out.len != 0) {
            sessions_file_print(core, &p->c, out);
        }
    }
}

// Opens the popup with the rows; the item waits until it closes. False with why on failure.
static bool menu_cmd_picker_open(struct sessions_core *core, const struct menu_cmd_picker *pk,
                                 const struct lang_row *rows, size_t row_count, struct buf *why) {
    const struct sessions_client *tcl = sessions_core_client(core, pk->tc);
    if (tcl == nullptr || (tcl->flags & SESSIONS_CLIENT_DEAD) != 0) {
        buf_put(why, STR("the client to show the picker on has gone"));
        return false;
    }
    if (tcl->overlay != nullptr) {
        buf_put(why, STR("a popup or menu is already open"));
        return false;
    }
    str first = pk->argv.count == 0 ? STR("") : buf_str(&pk->argv.words[0]);
    size_t argc = pk->argv.count;
    str *argv = ALLOC(core->a, str, argc == 0 ? 1 : argc);
    for (size_t i = 0; i < argc; i++) {
        argv[i] = buf_str(&pk->argv.words[i]);
    }
    // A role of the world is called by this build's file and its name: the menu is its name's.
    struct buf file;
    buf_init(&file, core->a);
    sessions_shell_file(&file);
    size_t role = argc > 1 && str_eq(first, buf_str(&file)) ? 1 : 0;
    buf_drop(&file);
    str cwd = buf_str(&pk->cwd);
    uint64_t id = pk->item;
    str title = STR("");
    uint32_t s = pk->s;
    // A picker that fails (not 0, nor 130 for a cancel) leaves the popup open on what it printed
    // until a key, as the palette's does.
    struct sessions_popup_spec spec = {
        .flags = SESSIONS_POPUP_CLOSEEXITCANCEL | SESSIONS_POPUP_CLOSEANYKEY,
        .lines = pk->lines,
        .item = &id,
        .px = pk->px,
        .py = pk->py,
        .sx = pk->sx,
        .sy = pk->sy,
        .title = &title,
        .session = &s,
    };
    struct menu_cmd_picked *p = ALLOC_ZEROED(core->a, struct menu_cmd_picked, 1);
    *p = (struct menu_cmd_picked){.item = pk->item, .has_c = pk->has_c, .c = pk->c};
    struct sessions_popup_callback cb = {
        .closed = menu_cmd_picker_closed, .drop = menu_cmd_picked_drop, .data = p, .answers = true};
    uint64_t popup;
    bool shown =
        sessions_popup_display_resident(core, pk->tc, &spec, &argv[role], argc - role, &cwd, rows, row_count, &cb, &popup);
    ALLOC_DROP(core->a, argv, argc == 0 ? 1 : argc);
    if (!shown) {
        buf_format(why, "can't open a %" PRIu32 "x%" PRIu32 " popup running %.*s", pk->sx, pk->sy, (int)first.len,
                   first.ptr);
    }
    return shown;
}

// The rows read from the client's standard input: the picker opens with them, or the item is told
// why not and goes on.
static void menu_cmd_picker_rows(struct sessions_core *core, const struct sessions_file_done *done, void *data) {
    const struct menu_cmd_picker *pk = data;
    if (!done->closed) {
        return;
    }
    struct buf why;
    buf_init(&why, core->a);
    if (done->error != 0) {
        struct buf cause;
        buf_init(&cause, core->a);
        sessions_file_strerror(done->error, &cause);
        buf_format(&why, "reading the rows: %.*s: %.*s", (int)done->path.len, done->path.ptr, (int)cause.len,
                   cause.ptr);
        buf_drop(&cause);
    } else {
        struct lang_picker_open *rows = lang_new(core->a, &lang_picker_open_desc);
        sessions_answer_picker_parse_rows(core->a, buf_str(done->buffer), rows);
        (void)menu_cmd_picker_open(core, pk, rows->rows.items, rows->rows.len, &why);
        lang_free(core->a, &lang_picker_open_desc, rows);
    }
    if (why.len != 0) {
        struct sessions_item *item = sessions_queue_find(core, pk->item);
        if (item != nullptr) {
            sessions_item_error(item, buf_str(&why));
        }
        sessions_queue_continue(core, pk->item);
    }
    buf_drop(&why);
}

static enum sessions_cmd_result menu_cmd_picker(struct sessions_core *core, struct sessions_item *item) {
    const struct lang_picker_open *r = lang_request_get_picker_open(item->request);
    if (r == nullptr) {
        return sessions_commands_wrong(item);
    }
    struct sessions_found target;
    if (!sessions_commands_find(core, item, r->target, SESSIONS_TARGET_PANE, 0, &target)) {
        return SESSIONS_CMD_ERROR;
    }
    bool has_tc;
    uint32_t tc;
    if (!sessions_commands_target_client(core, item, r->client, false, &has_tc, &tc) || !has_tc) {
        return SESSIONS_CMD_ERROR;
    }
    if (!target.has_session) {
        return SESSIONS_CMD_ERROR;
    }
    uint32_t s = target.session;
    const struct sessions_client *tcl = sessions_core_client(core, tc);
    if (tcl != nullptr && tcl->overlay != nullptr) {
        sessions_item_error(item, STR("a popup or menu is already open"));
        return SESSIONS_CMD_ERROR;
    }
    uint32_t tty_sx = tcl == nullptr ? 0 : tcl->tty->sx;
    uint32_t tty_sy = tcl == nullptr ? 0 : tcl->tty->sy;
    uint32_t h = tty_sy * 6 / 10;
    if (r->has_height && !sessions_menu_cmd_size(item, "height", r->height, 3, tty_sy, &h)) {
        return SESSIONS_CMD_ERROR;
    }
    uint32_t w = tty_sx * 8 / 10;
    if (r->has_width && !sessions_menu_cmd_size(item, "width", r->width, 3, tty_sx, &w)) {
        return SESSIONS_CMD_ERROR;
    }
    enum vt_box_lines lines;
    if (!sessions_menu_cmd_border_lines(core, item, "popup-border-lines", r->has_border_lines, r->border_lines, &lines)) {
        return SESSIONS_CMD_ERROR;
    }
    struct menu_cmd_picker *pk = ALLOC_ZEROED(core->a, struct menu_cmd_picker, 1);
    if (!sessions_commands_program_for_capability(core, r->capability, &r->args, &pk->argv)) {
        ALLOC_DROP(core->a, pk, 1);
        sessions_item_errorf(item, "no program has the capability %.*s", (int)r->capability.len, r->capability.ptr);
        return SESSIONS_CMD_ERROR;
    }
    pk->item = item->id;
    pk->tc = tc;
    pk->s = s;
    pk->lines = lines;
    pk->px = (uint32_t)(tty_sx - w) / 2;
    pk->py = (uint32_t)(tty_sy - h) / 2;
    pk->sx = w;
    pk->sy = h;
    buf_init(&pk->cwd, core->a);
    sessions_client_cwd(core, item->has_client ? &item->client : &tc, &s, &pk->cwd);

    struct buf why;
    buf_init(&why, core->a);
    enum sessions_cmd_result result = SESSIONS_CMD_WAIT;
    const struct sessions_client *c = item->has_client ? sessions_core_client(core, item->client) : nullptr;
    if (r->rows.len != 0) {
        // A tool's picker gives its rows typed.
        if (!menu_cmd_picker_open(core, pk, r->rows.items, r->rows.len, &why)) {
            sessions_item_error(item, buf_str(&why));
            result = SESSIONS_CMD_ERROR;
        }
        menu_cmd_picker_drop(core->a, pk);
    } else if (c != nullptr && !c->has_session && (c->flags & SESSIONS_CLIENT_CONTROL) == 0) {
        // A command-line client's standard input is the rows; a client showing a session (a key
        // binding) has none, and the picker gets none.
        pk->has_c = true;
        pk->c = item->client;
        struct sessions_file_key key;
        (void)sessions_file_read(core, &item->client, STR("-"), menu_cmd_picker_rows, pk, menu_cmd_picker_drop, &key);
    } else {
        if (!menu_cmd_picker_open(core, pk, nullptr, 0, &why)) {
            sessions_item_error(item, buf_str(&why));
            result = SESSIONS_CMD_ERROR;
        }
        menu_cmd_picker_drop(core->a, pk);
    }
    buf_drop(&why);
    return result;
}

// --- The entries ---------------------------------------------------------------------------------

const struct sessions_command_entry sessions_cmd_menu_open = {
    .piece = "sessions",
    .noun = "menu",
    .verb = "open",
    .old_name = "display-menu",
    .alias = "menu",
    .usage = "[-MO] [-b border-lines] [-c target-client] [-C starting-choice] [-H selected-style] [-s style] [-S "
             "border-style] [-t target-pane] [-T title] [-x position] [-y position] name [key] [command] ...",
    .target = SESSIONS_TARGET_PANE,
    .flags = SESSIONS_COMMAND_AFTER_HOOK,
    .exec = menu_cmd_open,
};

const struct sessions_command_entry sessions_cmd_popup_open = {
    .piece = "sessions",
    .noun = "popup",
    .verb = "open",
    .old_name = "display-popup",
    .alias = "popup",
    .usage = "[-BCEkN] [-b border-lines] [-c target-client] [-d start-directory] [-e environment] [-h height] [-s "
             "style] [-S border-style] [-t target-pane] [-T title] [-w width] [-x position] [-y position] "
             "[shell-command [argument ...]]",
    .target = SESSIONS_TARGET_PANE,
    .flags = SESSIONS_COMMAND_AFTER_HOOK,
    .exec = menu_cmd_popup,
};

const struct sessions_command_entry sessions_cmd_picker_open = {
    .piece = "sessions",
    .noun = "picker",
    .verb = "open",
    .old_name = "display-picker",
    .usage = "[-b border-lines] [-c target-client] [-h height] [-t target-pane] [-w width] program [argument ...]",
    .target = SESSIONS_TARGET_PANE,
    .flags = SESSIONS_COMMAND_AFTER_HOOK,
    .exec = menu_cmd_picker,
};

const struct sessions_command_entry *const sessions_cmd_menu_entries[] = {
    &sessions_cmd_menu_open,
    &sessions_cmd_popup_open,
    &sessions_cmd_picker_open,
};
const size_t sessions_cmd_menu_entries_count = sizeof sessions_cmd_menu_entries / sizeof sessions_cmd_menu_entries[0];
