// A pane (struct window_pane, window.c): its program, terminal, screens, modes and options.
//
// From tmux's window.c:
// Copyright (c) 2007 Nicholas Marriott <nicholas.marriott@gmail.com>
// ISC licence: see COPYING.
#include "sessions/pane.h"

#include "pcre2_world.h"

#include "sessions/command.h"
#include "sessions/commands.h"
#include "sessions/core.h"
#include "sessions/environment.h"
#include "sessions/fnmatch.h"
#include "sessions/input.h"
#include "sessions/job.h"
#include "sessions/menus.h"
#include "sessions/native.h"
#include "sessions/notify.h"
#include "sessions/objects.h"
#include "sessions/restore.h"
#include "sessions/server.h"
#include "sessions/spawn.h"
#include "sessions/tab.h"
#include "sessions/tty.h"
#include "sessions/ui.h"
#include "vt/utf8.h"

// --- The pane as the core holds it --------------------------------------------------------------

struct sessions_pane *sessions_pane_new(struct sessions_core *core, uint32_t id, uint32_t tab, uint32_t sx,
                                        uint32_t sy, uint32_t hlimit) {
    struct allocator *a = core->a;
    struct sessions_pane *p = ALLOC_ZEROED(a, struct sessions_pane, 1);
    p->a = a;
    p->id = id;
    p->tab = tab;
    sessions_options_init(&p->options, a);
    p->layout_cell = SESSIONS_NO_CELL;
    p->saved_layout_cell = SESSIONS_NO_CELL;
    p->sx = sx;
    p->sy = sy;
    buf_init(&p->shell, a);
    buf_init(&p->cwd, a);
    buf_init(&p->session_set_command, a);
    buf_init(&p->tty, a);
    p->status = (struct platform_exit_status){.kind = platform_exit_code, .code = 0};
    vt_kitty_state_init(&p->kitty, a);
    p->at_spare_row = UINT32_MAX;
    vt_screen_init(&p->base, a, sx, sy, hlimit);
    vt_screen_init(&p->status_screen, a, 1, 1, 0);
    p->cached_cell = vt_grid_default_cell;
    p->cached_active_cell = vt_grid_default_cell;
    p->last_theme = VT_THEME_UNKNOWN;
    buf_init(&p->searchstr, a);
    p->border_cell = vt_grid_default_cell;
    p->control_bg = -1;
    p->control_fg = -1;
    p->scrollbar_style = sessions_style_scrollbar(nullptr);
    vt_colour_palette_init(&p->palette, a);
    return p;
}

void sessions_pane_free(struct sessions_core *core, struct sessions_pane *p) {
    (void)core;
    struct allocator *a = p->a;
    sessions_options_drop(&p->options);
    for (size_t i = 0; i < p->nwords; i++) {
        buf_drop(&p->words[i]);
    }
    if (p->words_cap != 0) {
        ALLOC_DROP(a, p->words, p->words_cap);
    }
    buf_drop(&p->shell);
    buf_drop(&p->cwd);
    if (p->start_environment != nullptr) {
        sessions_environment_free(a, p->start_environment);
    }
    buf_drop(&p->session_set_command);
    buf_drop(&p->tty);
    if (p->pty != nullptr) {
        platform_pty_free(p->pty);
    }
    if (p->resize_queue_cap != 0) {
        ALLOC_DROP(a, p->resize_queue, p->resize_queue_cap);
    }
    if (p->input != nullptr) {
        sessions_input_parser_free(p->a, p->input);
    }
    vt_kitty_state_drop(&p->kitty);
    sessions_native_images_drop(a, &p->native_images);
    lang_outlet_free(p->native_outlet);
    vt_screen_drop(&p->base);
    if (p->held != nullptr) {
        vt_screen_drop(p->held);
        ALLOC_DROP(a, p->held, 1);
    }
    vt_screen_drop(&p->status_screen);
    for (size_t i = 0; i < p->nmodes; i++) {
        sessions_mode_free(p->modes[i]);
    }
    if (p->modes_cap != 0) {
        ALLOC_DROP(a, p->modes, p->modes_cap);
    }
    buf_drop(&p->searchstr);
    vt_colour_palette_drop(&p->palette);
    ALLOC_DROP(a, p, 1);
}

bool sessions_pane_has_terminal(const struct sessions_pane *p) {
    return p->pty != nullptr || p->native_running;
}

// window_pane_exited.
static bool pane_exited(const struct sessions_pane *p) {
    return !sessions_pane_has_terminal(p) || (p->flags & SESSIONS_PANE_EXITED) != 0;
}

const struct vt_screen *sessions_pane_shown_screen(const struct sessions_pane *p) {
    return p->held != nullptr ? p->held : &p->base;
}

struct sessions_options *sessions_pane_options(struct sessions_pane *p) {
    return &p->options;
}

uint32_t sessions_pane_tab_id(const struct sessions_pane *p) {
    return p->tab;
}

void sessions_pane_add_flags(struct sessions_pane *p, uint32_t flags) {
    p->flags |= flags;
}

bool sessions_pane_has_modes(const struct sessions_pane *p) {
    return p->nmodes != 0;
}

struct vt_colour_palette *sessions_pane_palette(struct sessions_pane *p) {
    return &p->palette;
}

struct vt_screen *sessions_pane_base(struct sessions_pane *p) {
    return &p->base;
}

// --- window.c: panes -----------------------------------------------------------------------------

bool sessions_pane_find_by_id_str(const struct sessions_core *core, str s, uint32_t *pane) {
    uint32_t id;
    if (!sessions_parse_id(s, '%', &id) || sessions_core_pane(core, id) == nullptr) {
        return false;
    }
    *pane = id;
    return true;
}

// style_set_scrollbar_style_from_option: pane-scrollbars-style as the pane reads it.
void sessions_needs_pane_style_from_options(struct sessions_core *core, uint32_t pane) {
    str text = sessions_opts_pane_string(core, pane, STR("pane-scrollbars-style"));
    struct sessions_style sy = sessions_style_default();
    struct error err;
    bool parsed = sessions_style_parse(&sy, &vt_grid_default_cell, text, &err) == status_ok;
    struct sessions_style style = sessions_style_scrollbar(parsed ? &sy : nullptr);
    struct sessions_pane *p = sessions_core_pane(core, pane);
    if (p != nullptr) {
        p->scrollbar_style = style;
    }
}

// colour_palette_init and colour_palette_from_option(pane-colours): a string item is a colour's
// name, a number the colour; one naming none is left out.
void sessions_pane_palette_init(struct sessions_core *core, uint32_t pane) {
    const struct sessions_option_item *o = sessions_options_get_item(
        core, (struct sessions_place){.kind = SESSIONS_PLACE_PANE, .id = pane}, STR("pane-colours"), nullptr);
    size_t n = o != nullptr && o->value.kind == SESSIONS_VALUE_ARRAY ? vt_map_count(&o->value.array) : 0;
    struct vt_colour_item *items = n == 0 ? nullptr : ALLOC(core->a, struct vt_colour_item, n);
    size_t count = 0;
    for (size_t i = 0; i < n; i++) {
        const struct sessions_option_array_item *item = vt_map_at(&o->value.array, i);
        int32_t c;
        if (item->value.kind == SESSIONS_VALUE_STRING) {
            c = vt_colour_fromstring(buf_str(&item->value.string));
        } else if (item->value.kind == SESSIONS_VALUE_NUMBER) {
            c = (int32_t)item->value.number;
        } else {
            continue;
        }
        if (c != -1) {
            items[count] = (struct vt_colour_item){.n = item->idx, .c = c};
            count++;
        }
    }
    struct sessions_pane *p = sessions_core_pane(core, pane);
    if (p != nullptr) {
        vt_colour_palette_drop(&p->palette);
        vt_colour_palette_init(&p->palette, p->a);
        vt_colour_palette_from_option(&p->palette, items, count);
    }
    if (n != 0) {
        ALLOC_DROP(core->a, items, n);
    }
}

uint32_t sessions_pane_create(struct sessions_core *core, uint32_t tab, uint32_t sx, uint32_t sy, uint32_t hlimit) {
    uint32_t id = core->next.pane;
    core->next.pane = id + 1;
    struct sessions_pane *p = sessions_pane_new(core, id, tab, sx, sy, hlimit);
    p->flags = SESSIONS_PANE_STYLECHANGED;
    struct buf host;
    buf_init(&host, core->a);
    platform_hostname(&host);
    if (host.len != 0) {
        vt_screen_set_title(&p->base, buf_str(&host));
    }
    buf_drop(&host);
    bool added;
    struct sessions_core_pane_entry *e = vt_map_put(&core->panes, &id, &added);
    *e = (struct sessions_core_pane_entry){.id = id, .pane = p};

    // The scrollbar's style, palette, hidden text and cursor come from its options.
    sessions_needs_pane_style_from_options(core, id);
    sessions_pane_palette_init(core, id);
    sessions_options_pane_hidden_text(core, id);
    sessions_pane_default_cursor(core, id);
    return id;
}

void sessions_pane_destroy(struct sessions_core *core, uint32_t pane) {
    if (sessions_core_pane(core, pane) == nullptr) {
        return;
    }
    struct sessions_event event = {.kind = SESSIONS_EVENT_PANE_GONE};
    event.pane = pane;
    sessions_core_raise(core, &event);
    sessions_pane_reset_mode_all(core, pane);
    sessions_pane_release(core, pane);
    sessions_new_tab_draw_end(core, pane, "closed before drawing");

    struct sessions_core_pane_entry e;
    if (!vt_map_remove(&core->panes, &pane, &e)) {
        return;
    }
    struct sessions_pane *p = e.pane;
    sessions_native_stop(core, p, true);
    if (p->pty != nullptr) {
        platform_pty_close(p->pty);
        platform_pty_free(p->pty);
        p->pty = nullptr;
    }
    if (p->input != nullptr) {
        sessions_input_parser_free(p->a, p->input);
        p->input = nullptr;
    }
    if (p->has_pipe) {
        p->has_pipe = false;
        sessions_job_free(core, p->pipe);
    }
    p->nresize_queue = 0;
    sessions_pane_free(core, p);
}

bool sessions_pane_destroy_ready(const struct sessions_core *core, uint32_t pane) {
    const struct sessions_pane *p = sessions_core_pane(core, pane);
    if (p == nullptr) {
        return false;
    }
    if (p->has_pipe && sessions_job_output_pending(core, p->pipe)) {
        return false;
    }
    return (p->flags & SESSIONS_PANE_EXITED) != 0;
}

void sessions_pane_write(struct sessions_core *core, uint32_t pane, str bytes) {
    struct sessions_pane *p = sessions_core_pane(core, pane);
    if (p == nullptr || p->pty == nullptr) {
        return;
    }
    struct error err;
    if (platform_pty_write(p->pty, bytes, &err) != status_ok) {
        str why = error_text(&err);
        sessions_log_debug("%%%u write failed: %.*s", pane, (int)why.len, why.ptr);
    }
}

void sessions_pane_pipe_output(struct sessions_core *core, uint32_t pane, str data) {
    const struct sessions_pane *p = sessions_core_pane(core, pane);
    if (p == nullptr) {
        return;
    }
    if (p->has_pipe && p->pipe_output) {
        sessions_job_write(core, p->pipe, data);
    }
}

void sessions_pane_output(struct sessions_core *core, uint32_t pane, const str *data) {
    if (sessions_core_pane(core, pane) == nullptr) {
        return;
    }
    if (data != nullptr) {
        sessions_pane_pipe_output(core, pane, *data);
        sessions_log_debug("%%%u has %zu bytes", pane, data->len);
        struct sessions_event event = {.kind = SESSIONS_EVENT_KEY_ANSWERED};
        event.pane = pane;
        sessions_core_raise(core, &event);
        sessions_restore_set_output(core);
        sessions_input_parse(core, pane, *data);
        return;
    }
    sessions_log_debug("%%%u error", pane);
    struct sessions_pane *p = sessions_core_pane(core, pane);
    if (p != nullptr) {
        p->flags |= SESSIONS_PANE_EXITED;
    }
    if (sessions_pane_destroy_ready(core, pane)) {
        sessions_server_destroy_pane(core, pane, true);
    }
}

static uint16_t pane_u16(uint32_t v) {
    return v > UINT16_MAX ? UINT16_MAX : (uint16_t)v;
}

void sessions_pane_send_resize(struct sessions_core *core, uint32_t pane, uint32_t sx, uint32_t sy) {
    struct sessions_pane *p = sessions_core_pane(core, pane);
    if (p == nullptr) {
        return;
    }
    const struct sessions_tab *t = sessions_core_tab(core, p->tab);
    uint32_t xp = t == nullptr ? 0 : t->xpixel;
    uint32_t yp = t == nullptr ? 0 : t->ypixel;
    if (p->native && (p->native_running || p->native_outlet != nullptr)) {
        sessions_native_resize(core, pane, sx, sy, xp, yp);
        return;
    }
    if (p->pty == nullptr) {
        return;
    }
    sessions_log_debug("window_pane_send_resize: %%%u resize to %u,%u", pane, sx, sy);
    uint16_t xpixel = pane_u16((uint32_t)((uint64_t)xp * sx > UINT16_MAX ? UINT16_MAX : xp * sx));
    uint16_t ypixel = pane_u16((uint32_t)((uint64_t)yp * sy > UINT16_MAX ? UINT16_MAX : yp * sy));
    struct error err;
    if (platform_pty_resize(p->pty, pane_u16(sx), pane_u16(sy), xpixel, ypixel, &err) != status_ok) {
        str why = error_text(&err);
        // A console that is closing (close's event sent, its program still ending) can't be
        // resized: the C's win32_pty_resize ignored it; only Unix's TIOCSWINSZ was fatal.
#ifdef _WIN32
        sessions_log_debug("window_pane_send_resize: %%%u not resized: %.*s", pane, (int)why.len, why.ptr);
#else
        fault("ioctl failed: %.*s", (int)why.len, why.ptr);
#endif
    }
}

void sessions_pane_resize(struct sessions_core *core, uint32_t pane, uint32_t sx, uint32_t sy) {
    struct sessions_pane *p = sessions_core_pane(core, pane);
    if (p == nullptr || (sx == p->sx && sy == p->sy)) {
        return;
    }
    // screen_write_stop_sync: the base screen leaves sync mode; its 1 s timer is the pane's.
    if (vt_screen_sync_expired(&p->base)) {
        sessions_log_debug("screen_write_stop_sync: %%%u stopped sync mode", pane);
    }
    if (p->nresize_queue == p->resize_queue_cap) {
        size_t cap = p->resize_queue_cap == 0 ? 4 : p->resize_queue_cap * 2;
        p->resize_queue = p->resize_queue_cap == 0
                              ? ALLOC(p->a, struct sessions_pane_resize, cap)
                              : ALLOC_RESIZE(p->a, p->resize_queue, p->resize_queue_cap, cap);
        p->resize_queue_cap = cap;
    }
    p->resize_queue[p->nresize_queue] = (struct sessions_pane_resize){.sx = sx, .sy = sy, .osx = p->sx, .osy = p->sy};
    p->nresize_queue++;
    p->sx = sx;
    p->sy = sy;
    sessions_log_debug("window_pane_resize: %%%u resize %ux%u", pane, sx, sy);
    sessions_pane_release(core, pane);
    bool reflow = p->base.saved_grid == nullptr;
    vt_screen_resize(&p->base, sx, sy, reflow);
    if (p->nmodes != 0) {
        sessions_mode_resize(p->modes[0], sx, sy);
    }
}

void sessions_pane_hold(struct sessions_core *core, uint32_t pane) {
    struct sessions_pane *p = sessions_core_pane(core, pane);
    if (p == nullptr || p->held != nullptr || vt_screen_is_blank(&p->base)) {
        return;
    }
    // What the screen shows, no history, no cursor.
    uint32_t sx = p->base.grid.sx;
    uint32_t sy = p->base.grid.sy;
    struct vt_screen *held = ALLOC(p->a, struct vt_screen, 1);
    vt_screen_init(held, p->a, sx, sy, 0);
    vt_grid_duplicate_lines(&held->grid, 0, &p->base.grid, p->base.grid.hsize, sy);
    held->mode &= ~VT_MODE_CURSOR;
    p->held = held;
}

void sessions_pane_release(struct sessions_core *core, uint32_t pane) {
    struct sessions_pane *p = sessions_core_pane(core, pane);
    if (p == nullptr || p->held == nullptr) {
        return;
    }
    vt_screen_drop(p->held);
    ALLOC_DROP(p->a, p->held, 1);
    p->held = nullptr;
    p->flags |= SESSIONS_PANE_REDRAW | SESSIONS_PANE_CHANGED;
}

void sessions_pane_release_drawn(struct sessions_core *core, uint32_t pane) {
    struct sessions_pane *p = sessions_core_pane(core, pane);
    if (p == nullptr) {
        return;
    }
    if ((p->flags & SESSIONS_PANE_DREW) != 0 && p->held == nullptr) {
        return;
    }
    if (vt_screen_is_blank(&p->base)) {
        return;
    }
    p->flags |= SESSIONS_PANE_DREW;
    sessions_pane_release(core, pane);
}

static void pane_modes_insert_front(struct sessions_pane *p, struct sessions_mode *mode) {
    if (p->nmodes == p->modes_cap) {
        size_t cap = p->modes_cap == 0 ? 4 : p->modes_cap * 2;
        p->modes = p->modes_cap == 0 ? ALLOC(p->a, struct sessions_mode *, cap)
                                     : ALLOC_RESIZE(p->a, p->modes, p->modes_cap, cap);
        p->modes_cap = cap;
    }
    for (size_t i = p->nmodes; i > 0; i--) {
        p->modes[i] = p->modes[i - 1];
    }
    p->modes[0] = mode;
    p->nmodes++;
}

static void pane_modes_remove_at(struct sessions_pane *p, size_t at) {
    for (size_t i = at; i + 1 < p->nmodes; i++) {
        p->modes[i] = p->modes[i + 1];
    }
    p->nmodes--;
}

bool sessions_pane_set_mode(struct sessions_core *core, uint32_t pane, struct sessions_mode *mode) {
    struct sessions_pane *p = sessions_core_pane(core, pane);
    if (p == nullptr) {
        sessions_mode_free(mode);
        return false;
    }
    str name = sessions_mode_name(mode);
    if (p->nmodes != 0 && str_eq(sessions_mode_name(p->modes[0]), name)) {
        sessions_mode_free(mode);
        return false;
    }
    // A mode works on the pane's own screen.
    sessions_pane_release(core, pane);
    size_t at = p->nmodes;
    for (size_t i = 0; i < p->nmodes; i++) {
        if (str_eq(sessions_mode_name(p->modes[i]), name)) {
            at = i;
            break;
        }
    }
    if (at != p->nmodes) {
        struct sessions_mode *m = p->modes[at];
        pane_modes_remove_at(p, at);
        pane_modes_insert_front(p, m);
        sessions_mode_free(mode);
    } else {
        pane_modes_insert_front(p, mode);
    }
    p->flags |= SESSIONS_PANE_REDRAW | SESSIONS_PANE_REDRAWSCROLLBAR | SESSIONS_PANE_CHANGED;
    uint32_t tab = p->tab;
    sessions_layout_fix_panes(core, tab, nullptr);
    sessions_server_redraw_window_borders(core, tab);
    sessions_server_status_window(core, tab);
    sessions_notify_pane(core, "pane-mode-changed", pane);
    return true;
}

void sessions_pane_reset_mode(struct sessions_core *core, uint32_t pane) {
    struct sessions_pane *p = sessions_core_pane(core, pane);
    if (p == nullptr || p->nmodes == 0) {
        return;
    }
    struct sessions_mode *old = p->modes[0];
    pane_modes_remove_at(p, 0);
    sessions_mode_free(old);
    if (p->nmodes == 0) {
        p->flags &= ~SESSIONS_PANE_UNSEENCHANGES;
        sessions_log_debug("window_pane_reset_mode: no next mode");
    } else {
        str name = sessions_mode_name(p->modes[0]);
        sessions_log_debug("window_pane_reset_mode: next mode is %.*s", (int)name.len, name.ptr);
        sessions_mode_resize(p->modes[0], p->sx, p->sy);
    }
    p->flags |= SESSIONS_PANE_REDRAW | SESSIONS_PANE_REDRAWSCROLLBAR | SESSIONS_PANE_CHANGED;
    uint32_t tab = p->tab;
    sessions_layout_fix_panes(core, tab, nullptr);
    sessions_server_redraw_window_borders(core, tab);
    sessions_server_status_window(core, tab);
    sessions_notify_pane(core, "pane-mode-changed", pane);
}

void sessions_pane_reset_mode_all(struct sessions_core *core, uint32_t pane) {
    for (;;) {
        const struct sessions_pane *p = sessions_core_pane(core, pane);
        if (p == nullptr || p->nmodes == 0) {
            return;
        }
        sessions_pane_reset_mode(core, pane);
    }
}

// The other panes of its tab that synchronize-panes copies input to (new, from core->a).
static struct sessions_id_list pane_sync_targets(const struct sessions_core *core, uint32_t pane) {
    struct sessions_id_list out = {0};
    const struct sessions_pane *p = sessions_core_pane(core, pane);
    const struct sessions_tab *t = p == nullptr ? nullptr : sessions_core_tab(core, p->tab);
    if (t == nullptr) {
        return out;
    }
    for (size_t i = 0; i < t->panes.len; i++) {
        uint32_t q = t->panes.items[i];
        if (q == pane) {
            continue;
        }
        const struct sessions_pane *lp = sessions_core_pane(core, q);
        if (lp->nmodes == 0 && sessions_pane_has_terminal(lp) && (lp->flags & SESSIONS_PANE_INPUTOFF) == 0 &&
            sessions_pane_visible(core, q) && sessions_opts_pane_number(core, q, STR("synchronize-panes")) != 0) {
            sessions_id_list_push(core->a, &out, q);
        }
    }
    return out;
}

void sessions_pane_paste(struct sessions_core *core, uint32_t pane, platform_key_code key, str buf) {
    if (sessions_menus_paste(core, pane, platform_key_is_paste(key), buf)) {
        return;
    }
    const struct sessions_pane *p = sessions_core_pane(core, pane);
    if (p == nullptr || p->nmodes != 0 || !sessions_pane_has_terminal(p) || (p->flags & SESSIONS_PANE_INPUTOFF) != 0) {
        return;
    }
    if (platform_key_is_paste(key) && (p->base.mode & VT_MODE_BRACKETPASTE) == 0) {
        return;
    }
    sessions_log_debug("window_pane_paste: %.*s", (int)buf.len, buf.ptr);
    if (p->native) {
        // A native pane's program takes the paste whole, its keys aside.
        if (platform_key_is_paste(key)) {
            return;
        }
        sessions_native_paste(core, pane, buf);
        return;
    }
    sessions_pane_write(core, pane, buf);
    if (sessions_opts_pane_number(core, pane, STR("synchronize-panes")) != 0) {
        struct sessions_id_list targets = pane_sync_targets(core, pane);
        for (size_t i = 0; i < targets.len; i++) {
            sessions_log_debug("window_pane_copy_paste: %.*s", (int)buf.len, buf.ptr);
            sessions_pane_write(core, targets.items[i], buf);
        }
        sessions_id_list_drop(core->a, &targets);
    }
}

static void pane_key_taken(struct sessions_core *core, uint32_t client, platform_key_code key, str reason) {
    struct sessions_event event = {.kind = SESSIONS_EVENT_KEY_TAKEN};
    event.key_taken.client = client;
    event.key_taken.key = key;
    event.key_taken.reason = reason;
    sessions_core_raise(core, &event);
}

STATUS enum status sessions_pane_key(struct sessions_core *core, uint32_t pane, const uint32_t *client,
                                     const uint32_t *session, const uint32_t *winlink, platform_key_code key,
                                     const struct sessions_mouse *mouse) {
    if (platform_key_is_mouse(key) && mouse == nullptr) {
        return status_failed;
    }
    const struct sessions_pane *p = sessions_core_pane(core, pane);
    if (p == nullptr) {
        return status_failed;
    }
    platform_key_code stripped = key & ~PLATFORM_KEYC_MASK_FLAGS;

    if (p->nmodes != 0) {
        if (client != nullptr) {
            struct buf name;
            buf_init(&name, core->a);
            buf_put(&name, sessions_mode_name(p->modes[0]));
            pane_key_taken(core, *client, key, buf_str(&name));
            buf_drop(&name);
            sessions_needs_mode_key(core, pane, *client, session, winlink, stripped, mouse);
        }
        return status_ok;
    }

    if (sessions_pane_relaunches(core, pane) && session != nullptr && winlink != nullptr && stripped == '\r') {
        if (client != nullptr) {
            pane_key_taken(core, *client, key, STR("relaunching a dead pane"));
        }
        struct error err;
        if (sessions_spawn_relaunch(core, nullptr, *session, *winlink, pane, &err) != status_ok) {
            str cause = error_text(&err);
            sessions_log_debug("window_pane_key: %%%u: %.*s", pane, (int)cause.len, cause.ptr);
        }
        return status_ok;
    }

    p = sessions_core_pane(core, pane);
    if (stripped == '\r' && (p->flags & SESSIONS_PANE_STATUSDRAWN) != 0 && !sessions_pane_has_terminal(p) &&
        sessions_opts_pane_number(core, pane, STR("remain-on-exit")) == SESSIONS_REMAIN_ON_EXIT_ON) {
        if (client != nullptr) {
            pane_key_taken(core, *client, key, STR("closing a dead pane"));
        }
        sessions_server_kill_pane(core, pane);
        return status_ok;
    }
    if (!sessions_pane_has_terminal(p) || (p->flags & SESSIONS_PANE_INPUTOFF) != 0) {
        if (client != nullptr) {
            pane_key_taken(core, *client, key, STR("a pane with input off"));
        }
        return status_ok;
    }

    if (sessions_input_key_pane(core, pane, key, mouse) != status_ok) {
        return status_failed;
    }
    if (platform_key_is_mouse(key)) {
        return status_ok;
    }
    struct sessions_event event = {.kind = SESSIONS_EVENT_KEY_SENT};
    event.pane = pane;
    sessions_core_raise(core, &event);
    if (sessions_opts_pane_number(core, pane, STR("synchronize-panes")) != 0) {
        struct sessions_id_list targets = pane_sync_targets(core, pane);
        for (size_t i = 0; i < targets.len; i++) {
            (void)sessions_input_key_pane(core, targets.items[i], key, nullptr);
        }
        sessions_id_list_drop(core->a, &targets);
    }
    return status_ok;
}

bool sessions_pane_visible(const struct sessions_core *core, uint32_t pane) {
    const struct sessions_pane *p = sessions_core_pane(core, pane);
    const struct sessions_tab *t = p == nullptr ? nullptr : sessions_core_tab(core, p->tab);
    if (t == nullptr) {
        return false;
    }
    return !sessions_tab_zoomed(t) || (t->has_active && t->active == pane);
}

bool sessions_pane_exited(const struct sessions_core *core, uint32_t pane) {
    const struct sessions_pane *p = sessions_core_pane(core, pane);
    return p == nullptr || pane_exited(p);
}

bool sessions_pane_relaunches(const struct sessions_core *core, uint32_t pane) {
    const struct sessions_pane *p = sessions_core_pane(core, pane);
    if (p == nullptr) {
        return false;
    }
    return !sessions_pane_has_terminal(p) && (p->flags & SESSIONS_PANE_STATUSDRAWN) != 0 &&
           sessions_opts_pane_number(core, pane, STR("remain-on-exit")) == SESSIONS_REMAIN_ON_EXIT_RELAUNCH;
}

bool sessions_pane_asks_relaunch(const struct sessions_core *core, uint32_t pane) {
    const struct sessions_pane *p = sessions_core_pane(core, pane);
    if (p == nullptr) {
        return false;
    }
    if ((p->flags & SESSIONS_PANE_CLOSING) != 0 || (p->flags & SESSIONS_PANE_STATUSREADY) == 0) {
        return false;
    }
    if (p->status.kind != platform_exit_code || p->status.code != SESSIONS_REMAIN_ON_EXIT_AGAIN) {
        return false;
    }
    return sessions_opts_pane_number(core, pane, STR("remain-on-exit")) == SESSIONS_REMAIN_ON_EXIT_RELAUNCH;
}

// A compiled search pattern and what matching it needs, all from one general context.
struct pane_regex {
    pcre2_general_context *gc;
    pcre2_compile_context *cc;
    pcre2_code *code;
    pcre2_match_data *md;
};

static bool pane_regex_compile(struct allocator *a, str term, bool ignore, struct pane_regex *re) {
    re->gc = pcre2_world_context(a);
    re->cc = pcre2_compile_context_create(re->gc);
    int errcode;
    PCRE2_SIZE erroff;
    uint32_t options = PCRE2_UTF | PCRE2_UCP | (ignore ? PCRE2_CASELESS : 0);
    re->code = pcre2_compile((PCRE2_SPTR)term.ptr, term.len, options, &errcode, &erroff, re->cc);
    re->md = re->code == nullptr ? nullptr : pcre2_match_data_create_from_pattern(re->code, nullptr);
    return re->code != nullptr;
}

static void pane_regex_free(struct pane_regex *re) {
    if (re->md != nullptr) {
        pcre2_match_data_free(re->md);
    }
    if (re->code != nullptr) {
        pcre2_code_free(re->code);
    }
    pcre2_compile_context_free(re->cc);
    pcre2_general_context_free(re->gc);
}

uint32_t sessions_pane_search(const struct sessions_core *core, uint32_t pane, str term, bool regex, bool ignore) {
    const struct sessions_pane *p = sessions_core_pane(core, pane);
    if (p == nullptr) {
        return 0;
    }
    struct pane_regex re = {0};
    if (regex && !pane_regex_compile(core->a, term, ignore, &re)) {
        pane_regex_free(&re);
        return 0;
    }
    struct buf glob;
    buf_init(&glob, core->a);
    buf_put_byte(&glob, '*');
    buf_put(&glob, term);
    buf_put_byte(&glob, '*');
    const struct vt_grid *gd = &p->base.grid;
    struct buf line;
    buf_init(&line, core->a);
    uint32_t found = 0;
    for (uint32_t i = 0; i < gd->sy && found == 0; i++) {
        buf_clear(&line);
        vt_grid_view_string_cells(gd, 0, i, gd->sx, &line);
        str s = buf_str(&line);
        while (s.len != 0) {
            char c = s.ptr[s.len - 1];
            if (c != ' ' && c != '\t' && c != '\n' && c != '\r' && c != '\f') {
                break;
            }
            s.len--;
        }
        sessions_log_debug("window_pane_search: %.*s", (int)s.len, s.ptr);
        bool match;
        if (regex) {
            match = pcre2_match(re.code, (PCRE2_SPTR)s.ptr, s.len, 0, 0, re.md, nullptr) >= 0;
        } else {
            match = sessions_fnmatch(buf_str(&glob), s, ignore);
        }
        if (match) {
            found = i + 1;
        }
    }
    buf_drop(&line);
    buf_drop(&glob);
    if (regex) {
        pane_regex_free(&re);
    }
    return found;
}

void sessions_pane_full_size_offset(const struct sessions_core *core, uint32_t pane, uint32_t *xoff, uint32_t *yoff,
                                    uint32_t *sx, uint32_t *sy) {
    const struct sessions_pane *p = sessions_core_pane(core, pane);
    if (p == nullptr) {
        *xoff = 0;
        *yoff = 0;
        *sx = 0;
        *sy = 0;
        return;
    }
    int64_t sb = sessions_opts_tab_number(core, p->tab, STR("pane-scrollbars"));
    int64_t pos = sessions_opts_tab_number(core, p->tab, STR("pane-scrollbars-position"));
    uint32_t sb_w = 0;
    if (sessions_pane_show_scrollbar(core, pane, sb)) {
        sb_w = (uint32_t)(p->scrollbar_style.width + p->scrollbar_style.pad);
    }
    *xoff = pos == SESSIONS_PANE_SCROLLBARS_LEFT ? p->xoff - sb_w : p->xoff;
    *yoff = p->yoff;
    *sx = p->sx + sb_w;
    *sy = p->sy;
}

void sessions_pane_default_cursor(struct sessions_core *core, uint32_t pane) {
    // On the pane's own screen: a mode's screen is the mode's to keep.
    int32_t colour = (int32_t)sessions_opts_pane_number(core, pane, STR("cursor-colour"));
    uint32_t style = (uint32_t)sessions_opts_pane_number(core, pane, STR("cursor-style"));
    struct sessions_pane *p = sessions_core_pane(core, pane);
    if (p != nullptr) {
        vt_screen_set_default_cursor(&p->base, colour, style);
    }
}

enum sessions_pane_mode sessions_pane_mode(const struct sessions_core *core, uint32_t pane) {
    const struct sessions_pane *p = sessions_core_pane(core, pane);
    if (p == nullptr || p->nmodes == 0) {
        return SESSIONS_PANE_MODE_NONE;
    }
    str name = sessions_mode_name(p->modes[0]);
    if (str_eq(name, STR("copy-mode"))) {
        return SESSIONS_PANE_MODE_COPY;
    }
    if (str_eq(name, STR("view-mode"))) {
        return SESSIONS_PANE_MODE_VIEW;
    }
    return SESSIONS_PANE_MODE_NONE;
}

bool sessions_pane_show_scrollbar(const struct sessions_core *core, uint32_t pane, int64_t sb_option) {
    const struct sessions_pane *p = sessions_core_pane(core, pane);
    if (p == nullptr || p->base.saved_grid != nullptr) {
        return false;
    }
    return sb_option == SESSIONS_PANE_SCROLLBARS_ALWAYS ||
           (sb_option == SESSIONS_PANE_SCROLLBARS_MODAL && sessions_pane_mode(core, pane) != SESSIONS_PANE_MODE_NONE);
}

// tty_default_colours' background for a pane, read without keeping the worked-out styles.
static int32_t pane_tty_default_bg(const struct sessions_core *core, uint32_t pane) {
    const struct sessions_pane *p = sessions_core_pane(core, pane);
    if (p == nullptr) {
        return 8;
    }
    const struct sessions_tab *t = sessions_core_tab(core, p->tab);
    bool active = t != nullptr && t->has_active && t->active == pane;
    struct vt_grid_cell normal = p->cached_cell;
    struct vt_grid_cell act = p->cached_active_cell;
    if ((p->flags & SESSIONS_PANE_STYLECHANGED) != 0) {
        sessions_tty_pane_styles(core, pane, &normal, &act);
    }
    return active && act.bg != 8 ? act.bg : normal.bg;
}

// Attached clients on a session showing the tab (window_get_bg_client's loop), new from core->a.
static struct sessions_id_list pane_clients_showing(const struct sessions_core *core, uint32_t tab) {
    struct sessions_id_list out = {0};
    for (size_t i = 0; i < vt_map_count(&core->clients); i++) {
        const struct sessions_core_client_entry *e = vt_map_at(&core->clients, i);
        if ((sessions_client_flags(e->client) & SESSIONS_CLIENT_UNATTACHEDFLAGS) != 0) {
            continue;
        }
        uint32_t s;
        if (sessions_client_session(e->client, &s) && sessions_session_has(core, s, tab)) {
            sessions_id_list_push(core->a, &out, e->id);
        }
    }
    return out;
}

static bool pane_any_control_client(const struct sessions_core *core) {
    for (size_t i = 0; i < vt_map_count(&core->clients); i++) {
        const struct sessions_core_client_entry *e = vt_map_at(&core->clients, i);
        if ((sessions_client_flags(e->client) & SESSIONS_CLIENT_CONTROL) != 0) {
            return true;
        }
    }
    return false;
}

int32_t sessions_pane_get_bg(const struct sessions_core *core, uint32_t pane) {
    int32_t c = sessions_pane_get_bg_control_client(core, pane);
    if (c != -1) {
        return c;
    }
    int32_t bg = pane_tty_default_bg(core, pane);
    if (VT_COLOUR_DEFAULT(bg)) {
        return sessions_pane_get_bg_client(core, pane);
    }
    return bg;
}

// The first of the clients showing the pane's tab that knows its terminal's colour (fg or bg).
static int32_t pane_client_colour(const struct sessions_core *core, uint32_t pane, bool fg) {
    const struct sessions_pane *p = sessions_core_pane(core, pane);
    if (p == nullptr) {
        return -1;
    }
    struct sessions_id_list clients = pane_clients_showing(core, p->tab);
    int32_t found = -1;
    for (size_t i = 0; i < clients.len && found == -1; i++) {
        const struct sessions_client *c = sessions_core_client(core, clients.items[i]);
        found = fg ? sessions_client_tty_fg(c) : sessions_client_tty_bg(c);
    }
    sessions_id_list_drop(core->a, &clients);
    return found;
}

int32_t sessions_pane_get_bg_client(const struct sessions_core *core, uint32_t pane) {
    return pane_client_colour(core, pane, false);
}

int32_t sessions_pane_get_bg_control_client(const struct sessions_core *core, uint32_t pane) {
    const struct sessions_pane *p = sessions_core_pane(core, pane);
    if (p == nullptr || p->control_bg == -1 || !pane_any_control_client(core)) {
        return -1;
    }
    return p->control_bg;
}

int32_t sessions_pane_get_fg(const struct sessions_core *core, uint32_t pane) {
    return pane_client_colour(core, pane, true);
}

int32_t sessions_pane_get_fg_control_client(const struct sessions_core *core, uint32_t pane) {
    const struct sessions_pane *p = sessions_core_pane(core, pane);
    if (p == nullptr || p->control_fg == -1 || !pane_any_control_client(core)) {
        return -1;
    }
    return p->control_fg;
}

enum vt_theme sessions_pane_get_theme(const struct sessions_core *core, const uint32_t *pane) {
    if (pane == nullptr || sessions_core_pane(core, *pane) == nullptr) {
        return VT_THEME_UNKNOWN;
    }
    enum vt_theme theme = vt_colour_totheme(sessions_pane_get_bg(core, *pane));
    if (theme != VT_THEME_UNKNOWN) {
        return theme;
    }
    struct sessions_id_list clients = pane_clients_showing(core, sessions_core_pane(core, *pane)->tab);
    bool light = false;
    bool dark = false;
    for (size_t i = 0; i < clients.len; i++) {
        switch (sessions_client_theme(sessions_core_client(core, clients.items[i]))) {
        case VT_THEME_LIGHT:
            light = true;
            break;
        case VT_THEME_DARK:
            dark = true;
            break;
        case VT_THEME_UNKNOWN:
            break;
        }
    }
    sessions_id_list_drop(core->a, &clients);
    if (dark && !light) {
        return VT_THEME_DARK;
    }
    if (light && !dark) {
        return VT_THEME_LIGHT;
    }
    return VT_THEME_UNKNOWN;
}

void sessions_pane_send_theme_update(struct sessions_core *core, const uint32_t *pane) {
    if (pane == nullptr || sessions_pane_exited(core, *pane)) {
        return;
    }
    uint32_t id = *pane;
    struct sessions_pane *p = sessions_core_pane(core, id);
    if ((p->flags & SESSIONS_PANE_THEMECHANGED) == 0 || (p->base.mode & VT_MODE_THEME_UPDATES) == 0) {
        return;
    }
    enum vt_theme theme = sessions_pane_get_theme(core, &id);
    if (theme == p->last_theme) {
        return;
    }
    p->last_theme = theme;
    p->flags &= ~SESSIONS_PANE_THEMECHANGED;
    switch (theme) {
    case VT_THEME_LIGHT:
        sessions_log_debug("window_pane_send_theme_update: %%%u light theme", id);
        sessions_pane_write(core, id, STR("\x1b[?997;2n"));
        break;
    case VT_THEME_DARK:
        sessions_log_debug("window_pane_send_theme_update: %%%u dark theme", id);
        sessions_pane_write(core, id, STR("\x1b[?997;1n"));
        break;
    case VT_THEME_UNKNOWN:
        sessions_log_debug("window_pane_send_theme_update: %%%u unknown theme", id);
        break;
    }
}

// Some attached, focused client with no overlay shows the tab as its session's current.
static bool pane_focused_client_shows(const struct sessions_core *core, uint32_t tab) {
    for (size_t i = 0; i < vt_map_count(&core->clients); i++) {
        const struct sessions_core_client_entry *e = vt_map_at(&core->clients, i);
        uint32_t sid;
        if (!sessions_client_session(e->client, &sid)) {
            continue;
        }
        const struct sessions_session *s = sessions_core_session(core, sid);
        uint32_t current;
        if (s != nullptr && s->attached != 0 && (sessions_client_flags(e->client) & SESSIONS_CLIENT_FOCUSED) != 0 &&
            sessions_session_current_tab(s, &current) && current == tab && !sessions_client_has_overlay(e->client)) {
            return true;
        }
    }
    return false;
}

void sessions_pane_update_focus(struct sessions_core *core, uint32_t pane) {
    if (sessions_restore_handing_over(core)) {
        return;
    }
    struct sessions_pane *p = sessions_core_pane(core, pane);
    if (p == nullptr || (p->flags & SESSIONS_PANE_EXITED) != 0) {
        return;
    }
    uint32_t tab = p->tab;
    const struct sessions_tab *t = sessions_core_tab(core, tab);
    bool is_active = t != nullptr && t->has_active && t->active == pane;
    bool focused = is_active && pane_focused_client_shows(core, tab);
    bool focuson = (p->base.mode & VT_MODE_FOCUSON) != 0;
    if (!focused && (p->flags & SESSIONS_PANE_FOCUSED) != 0) {
        sessions_log_debug("window_pane_update_focus: %%%u focus out", pane);
        if (p->native) {
            sessions_native_focus(core, pane, false);
        } else if (focuson) {
            sessions_pane_write(core, pane, STR("\x1b[O"));
        }
        sessions_notify_pane(core, "pane-focus-out", pane);
        p = sessions_core_pane(core, pane);
        if (p != nullptr) {
            p->flags &= ~SESSIONS_PANE_FOCUSED;
        }
    } else if (focused && (p->flags & SESSIONS_PANE_FOCUSED) == 0) {
        sessions_log_debug("window_pane_update_focus: %%%u focus in", pane);
        if (p->native) {
            sessions_native_focus(core, pane, true);
        } else if (focuson) {
            sessions_pane_write(core, pane, STR("\x1b[I"));
        }
        sessions_notify_pane(core, "pane-focus-in", pane);
        p = sessions_core_pane(core, pane);
        if (p != nullptr) {
            p->flags |= SESSIONS_PANE_FOCUSED;
        }
    } else {
        sessions_log_debug("window_pane_update_focus: %%%u focus unchanged", pane);
    }
}

void sessions_pane_upgrade_feed(struct sessions_core *core, uint32_t pane, str bytes) {
    if (bytes.len == 0) {
        return;
    }
    sessions_pane_output(core, pane, &bytes);
}

void sessions_pane_next_ids(const struct sessions_core *core, uint32_t *tab, uint32_t *pane) {
    *tab = core->next.tab;
    *pane = core->next.pane;
}

void sessions_pane_set_next_ids(struct sessions_core *core, uint32_t tab, uint32_t pane) {
    core->next.tab = tab;
    core->next.pane = pane;
}

STATUS enum status sessions_pane_start_input(struct sessions_core *core, uint32_t pane, struct sessions_item *item,
                                             bool *reading, struct error *err) {
    const struct sessions_pane *p = sessions_core_pane(core, pane);
    if (p == nullptr || (p->flags & SESSIONS_PANE_EMPTY) == 0) {
        error_set(err, "pane is not empty");
        return status_failed;
    }
    return sessions_needs_pane_read_client_stdin(core, pane, item, reading, err);
}
