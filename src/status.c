// The status line (status.c; the Rust's ui/status.rs): each client's lines, the message shown over
// them, the timer that draws them again and where on the client they are; and the answer line, a
// question a key asks on a client's status line whose answer calls a function.
//
// From tmux's status.c:
// Copyright (c) 2007 Nicholas Marriott <nicholas.marriott@gmail.com>
// ISC licence: see COPYING.
#include "sessions/status.h"

#include "sessions/client.h"
#include "vt/colour.h"
#include "sessions/core.h"
#include "sessions/format.h"
#include "sessions/ids.h"
#include "sessions/keys.h"
#include "sessions/options.h"
#include "sessions/paste.h"
#include "sessions/resize.h"
#include "vt/screen_write.h"
#include "sessions/server.h"
#include "sessions/session.h"
#include "sessions/style.h"
#include "sessions/tab.h"
#include "sessions/popup.h"
#include "sessions/tty.h"
#include "sessions/ui.h"

#define STATUS_S(s) (int)(s).len, (s).ptr

// --- State --------------------------------------------------------------------------------------

struct sessions_ui_state *sessions_ui_state_new(struct allocator *a) {
    struct sessions_ui_state *ui = ALLOC_ZEROED(a, struct sessions_ui_state, 1);
    VT_MAP_INIT(&ui->clients, a, struct sessions_ui_client_entry, vt_map_compare_u32);
    VT_MAP_INIT(&ui->popups, a, struct sessions_ui_popup_entry, vt_map_compare_u64);
    return ui;
}

static void status_prompt_free(struct allocator *a, struct sessions_status_prompt *p) {
    buf_drop(&p->question);
    vt_utf8_list_drop(&p->line);
    buf_drop(&p->last);
    ALLOC_DROP(a, p, 1);
}

static void status_client_free(struct allocator *a, struct sessions_client_status *st) {
    if (st->has_screen) {
        vt_screen_drop(&st->screen);
    }
    if (st->has_active) {
        vt_screen_drop(&st->active);
    }
    for (size_t i = 0; i < SESSIONS_STATUS_LINES_LIMIT; i++) {
        buf_drop(&st->entries[i].expanded);
        sessions_style_ranges_drop(&st->entries[i].ranges);
    }
    buf_drop(&st->message);
    if (st->prompt != nullptr) {
        status_prompt_free(a, st->prompt);
    }
    ALLOC_DROP(a, st, 1);
}

void sessions_ui_state_free(struct sessions_core *core) {
    struct sessions_ui_state *ui = core->ui;
    if (ui == nullptr) {
        return;
    }
    while (vt_map_count(&ui->clients) != 0) {
        struct sessions_ui_client_entry e = *(struct sessions_ui_client_entry *)vt_map_at(&ui->clients, 0);
        vt_map_remove_at(&ui->clients, 0);
        status_client_free(core->a, e.status);
    }
    vt_map_drop(&ui->clients);
    sessions_popups_free_all(core);
    vt_map_drop(&ui->popups);
    ALLOC_DROP(core->a, ui, 1);
    core->ui = nullptr;
}

struct sessions_client_status *sessions_status_of(struct sessions_core *core, uint32_t client) {
    bool added;
    struct sessions_ui_client_entry *e = vt_map_put(&core->ui->clients, &client, &added);
    if (added) {
        e->client = client;
        e->status = ALLOC_ZEROED(core->a, struct sessions_client_status, 1);
        for (size_t i = 0; i < SESSIONS_STATUS_LINES_LIMIT; i++) {
            buf_init(&e->status->entries[i].expanded, core->a);
            sessions_style_ranges_init(&e->status->entries[i].ranges, core->a);
        }
        buf_init(&e->status->message, core->a);
        e->status->style = vt_grid_default_cell;
    }
    return e->status;
}

const struct sessions_client_status *sessions_status_get(const struct sessions_core *core, uint32_t client) {
    if (core->ui == nullptr) {
        return nullptr;
    }
    const struct sessions_ui_client_entry *e = vt_map_find(&core->ui->clients, &client);
    return e == nullptr ? nullptr : e->status;
}

void sessions_ui_arm(struct sessions_core *core, uint8_t kind, uint32_t n, uint64_t ms) {
    platform_reactor_timer(core->reactor,
                           sessions_source_encode((struct sessions_source){SESSIONS_SOURCE_TIMER, kind, n}), ms);
}

void sessions_ui_disarm(struct sessions_core *core, uint8_t kind, uint32_t n) {
    platform_reactor_cancel_timer(core->reactor,
                                  sessions_source_encode((struct sessions_source){SESSIONS_SOURCE_TIMER, kind, n}));
}

// --- Where it is --------------------------------------------------------------------------------

static void status_tty_size(const struct sessions_core *core, uint32_t client, uint32_t *sx, uint32_t *sy) {
    const struct sessions_client *c = sessions_core_client(core, client);
    *sx = c == nullptr ? 0 : c->tty->sx;
    *sy = c == nullptr ? 0 : c->tty->sy;
}

// The client's session; false for none.
static bool status_session(const struct sessions_core *core, uint32_t client, uint32_t *session) {
    const struct sessions_client *c = sessions_core_client(core, client);
    if (c == nullptr || !c->has_session) {
        return false;
    }
    *session = c->session;
    return true;
}

static int64_t status_number(const struct sessions_core *core, uint32_t session, str name) {
    return sessions_options_get_number(core, (struct sessions_place){SESSIONS_PLACE_SESSION, session}, name);
}

static void status_set_client_flags(struct sessions_core *core, uint32_t client, uint64_t flags) {
    struct sessions_client *c = sessions_core_client(core, client);
    if (c != nullptr) {
        c->flags |= flags;
    }
}

void sessions_status_free(struct sessions_core *core, uint32_t client) {
    sessions_ui_disarm(core, SESSIONS_TIMER_STATUS, client);
    sessions_ui_disarm(core, SESSIONS_TIMER_MESSAGE, client);
    struct sessions_ui_client_entry e;
    if (vt_map_remove(&core->ui->clients, &client, &e)) {
        status_client_free(core->a, e.status);
    }
}

void sessions_status_timer_fired(struct sessions_core *core, uint32_t client) {
    sessions_status_of(core, client)->timer = false;
    uint32_t s;
    if (!status_session(core, client, &s)) {
        return;
    }
    const struct sessions_client_status *st = sessions_status_get(core, client);
    bool covered = st != nullptr && (st->has_message || st->prompt != nullptr);
    if (!covered) {
        status_set_client_flags(core, client, SESSIONS_CLIENT_REDRAWSTATUS);
    }
    int64_t interval = status_number(core, s, STR("status-interval"));
    if (interval != 0) {
        sessions_ui_arm(core, SESSIONS_TIMER_STATUS, client, (uint64_t)interval * 1000);
        sessions_status_of(core, client)->timer = true;
    }
    sessions_log_debug("client %u, status interval %d", client, (int)interval);
}

void sessions_status_timer_start(struct sessions_core *core, uint32_t client) {
    sessions_ui_disarm(core, SESSIONS_TIMER_STATUS, client);
    sessions_status_of(core, client)->timer = false;
    uint32_t s;
    if (status_session(core, client, &s) && status_number(core, s, STR("status")) != 0) {
        sessions_status_timer_fired(core, client);
    }
}

void sessions_status_timer_start_all(struct sessions_core *core) {
    size_t n = vt_map_count(&core->clients);
    uint32_t *ids = ALLOC(core->a, uint32_t, n == 0 ? 1 : n);
    for (size_t i = 0; i < n; i++) {
        ids[i] = ((const struct sessions_core_client_entry *)vt_map_at(&core->clients, i))->id;
    }
    for (size_t i = 0; i < n; i++) {
        sessions_status_timer_start(core, ids[i]);
    }
    ALLOC_DROP(core->a, ids, n == 0 ? 1 : n);
}

bool sessions_status_sessions_row(const struct sessions_core *core, uint32_t session) {
    if (status_number(core, session, STR("status")) != 1 ||
        status_number(core, session, STR("status-session-bar")) == 0) {
        return false;
    }
    size_t visible = 0;
    for (size_t i = 0; i < vt_map_count(&core->sessions); i++) {
        const struct sessions_core_session_entry *e = vt_map_at(&core->sessions, i);
        if (!sessions_session_hidden(e->session)) {
            visible++;
        }
    }
    return visible > 1;
}

void sessions_status_sessions_changed(struct sessions_core *core) {
    if (!core->ui->sessions_relayout) {
        core->ui->sessions_relayout = true;
        sessions_ui_arm(core, SESSIONS_TIMER_SESSIONS_RELAYOUT, 0, 0);
    }
}

void sessions_status_sessions_relayout(struct sessions_core *core) {
    core->ui->sessions_relayout = false;
    sessions_resize_recalculate_sizes(core);
    size_t n = vt_map_count(&core->clients);
    uint32_t *ids = ALLOC(core->a, uint32_t, n == 0 ? 1 : n);
    size_t count = 0;
    for (size_t i = 0; i < n; i++) {
        const struct sessions_core_client_entry *e = vt_map_at(&core->clients, i);
        if (e->client->has_session) {
            ids[count++] = e->id;
        }
    }
    for (size_t i = 0; i < count; i++) {
        sessions_server_redraw_client(core, ids[i]);
    }
    ALLOC_DROP(core->a, ids, n == 0 ? 1 : n);
}

void sessions_status_update_cache(struct sessions_core *core, uint32_t session) {
    uint32_t lines = (uint32_t)status_number(core, session, STR("status"));
    if (lines == 1) {
        lines = (uint32_t)status_number(core, session, STR("status-tab-bar")) +
                (sessions_status_sessions_row(core, session) ? 1 : 0);
    }
    int32_t at;
    if (lines == 0) {
        at = -1;
    } else if (status_number(core, session, STR("status-position")) == 0) {
        at = 0;
    } else {
        at = 1;
    }
    struct sessions_session *s = sessions_core_session(core, session);
    if (s != nullptr) {
        s->statuslines = lines;
        s->statusat = at;
    }
}

int32_t sessions_status_at_line(const struct sessions_core *core, uint32_t client) {
    const struct sessions_client *c = sessions_core_client(core, client);
    if (c == nullptr || (c->flags & (SESSIONS_CLIENT_STATUSOFF | SESSIONS_CLIENT_CONTROL)) != 0) {
        return -1;
    }
    const struct sessions_session *s = c->has_session ? sessions_core_session(core, c->session) : nullptr;
    int32_t statusat = s == nullptr ? -1 : s->statusat;
    if (statusat != 1) {
        return statusat;
    }
    return (int32_t)c->tty->sy - (int32_t)sessions_status_line_size(core, client);
}

uint32_t sessions_status_line_size(const struct sessions_core *core, uint32_t client) {
    const struct sessions_client *c = sessions_core_client(core, client);
    if (c == nullptr || (c->flags & (SESSIONS_CLIENT_STATUSOFF | SESSIONS_CLIENT_CONTROL)) != 0) {
        return 0;
    }
    const struct sessions_session *s = c->has_session ? sessions_core_session(core, c->session) : nullptr;
    if (s == nullptr) {
        return (uint32_t)sessions_options_get_number(core, (struct sessions_place){SESSIONS_PLACE_GLOBAL_SESSION, 0},
                                                     STR("status"));
    }
    return s->statuslines;
}

uint32_t sessions_status_prompt_line_at(const struct sessions_core *core, uint32_t client) {
    uint32_t lines = sessions_status_line_size(core, client);
    if (lines == 0) {
        return 0;
    }
    uint32_t s;
    uint32_t line = status_session(core, client, &s) ? (uint32_t)status_number(core, s, STR("message-line")) : 0;
    if (line >= lines) {
        return lines - 1;
    }
    return line;
}

bool sessions_status_get_range(const struct sessions_core *core, uint32_t client, uint32_t x, uint32_t y,
                               struct sessions_style_range *out) {
    const struct sessions_client_status *st = sessions_status_get(core, client);
    if (st == nullptr || y >= SESSIONS_STATUS_LINES_LIMIT) {
        return false;
    }
    const struct sessions_style_ranges *r = &st->entries[y].ranges;
    for (size_t i = 0; i < r->len; i++) {
        if (x >= r->items[i].start && x < r->items[i].end) {
            *out = r->items[i];
            return true;
        }
    }
    return false;
}

void sessions_status_push_screen(struct sessions_core *core, uint32_t client) {
    uint32_t sx;
    uint32_t sy;
    status_tty_size(core, client, &sx, &sy);
    uint32_t lines = sessions_status_line_size(core, client);
    struct sessions_client_status *st = sessions_status_of(core, client);
    if (!st->has_active) {
        vt_screen_init(&st->active, core->a, sx, lines, 0);
        st->has_active = true;
    }
    st->references++;
}

void sessions_status_pop_screen(struct sessions_core *core, uint32_t client) {
    struct sessions_client_status *st = sessions_status_of(core, client);
    if (st->references != 0) {
        st->references--;
    }
    if (st->references == 0 && st->has_active) {
        vt_screen_drop(&st->active);
        st->has_active = false;
    }
}

// --- Messages -----------------------------------------------------------------------------------

void sessions_status_message_set_for(struct sessions_core *core, const uint32_t *client, int64_t delay,
                                     bool ignore_styles, bool ignore_keys, bool no_freeze, str text) {
    sessions_log_debug("status_message_set: %.*s", STATUS_S(text));
    struct buf line;
    buf_init(&line, core->a);
    if (client == nullptr) {
        buf_format(&line, "message: %.*s", STATUS_S(text));
        sessions_server_add_message(core, buf_str(&line));
        buf_drop(&line);
        return;
    }
    uint32_t c = *client;

    sessions_status_message_clear(core, c);
    sessions_status_push_screen(core, c);
    const struct sessions_client *cl = sessions_core_client(core, c);
    str name = cl == nullptr ? STR("") : buf_str(&cl->name);
    buf_format(&line, "%.*s message: %.*s", STATUS_S(name), STATUS_S(text));
    sessions_server_add_message(core, buf_str(&line));
    buf_drop(&line);

    if (delay == -1) {
        uint32_t s;
        delay = status_session(core, c, &s) ? status_number(core, s, STR("display-time")) : 0;
    }
    if (delay > 0) {
        sessions_ui_disarm(core, SESSIONS_TIMER_MESSAGE, c);
        sessions_ui_arm(core, SESSIONS_TIMER_MESSAGE, c, (uint64_t)delay);
    }

    struct sessions_client_status *st = sessions_status_of(core, c);
    buf_clear(&st->message);
    buf_put(&st->message, text);
    st->has_message = true;
    st->message_ignore_keys = delay != 0 && ignore_keys;
    st->message_ignore_styles = ignore_styles;

    struct sessions_client *cm = sessions_core_client(core, c);
    if (cm != nullptr) {
        if (!no_freeze) {
            cm->tty->flags |= SESSIONS_TTYF_FREEZE;
        }
        cm->tty->flags |= SESSIONS_TTYF_NOCURSOR;
        cm->flags |= SESSIONS_CLIENT_REDRAWSTATUS;
    }
}

void sessions_status_message_set_with(struct sessions_core *core, uint32_t client, int32_t delay, bool ignore_styles,
                                      bool ignore_keys, bool no_freeze, str text) {
    sessions_status_message_set_for(core, &client, delay, ignore_styles, ignore_keys, no_freeze, text);
}

void sessions_status_message_set(struct sessions_core *core, uint32_t client, str text) {
    sessions_status_message_set_for(core, &client, -1, true, false, false, text);
}

void sessions_status_message_clear(struct sessions_core *core, uint32_t client) {
    if (core->ui == nullptr) {
        return;
    }
    struct sessions_ui_client_entry *e = vt_map_find(&core->ui->clients, &client);
    if (e == nullptr || !e->status->has_message) {
        return;
    }
    e->status->has_message = false;
    buf_clear(&e->status->message);
    bool prompt = e->status->prompt != nullptr;
    sessions_ui_disarm(core, SESSIONS_TIMER_MESSAGE, client);
    struct sessions_client *c = sessions_core_client(core, client);
    if (c != nullptr) {
        if (!prompt) {
            c->tty->flags &= ~(SESSIONS_TTYF_NOCURSOR | SESSIONS_TTYF_FREEZE);
        }
        // It was frozen and may have changed.
        c->flags |= SESSIONS_CLIENT_ALLREDRAWFLAGS;
    }
    sessions_status_pop_screen(core, client);
}

bool sessions_status_message_active(const struct sessions_core *core, uint32_t client) {
    const struct sessions_client_status *st = sessions_status_get(core, client);
    return st != nullptr && st->has_message;
}

bool sessions_status_message_ignore_keys(const struct sessions_core *core, uint32_t client) {
    const struct sessions_client_status *st = sessions_status_get(core, client);
    return st != nullptr && st->has_message && st->message_ignore_keys;
}

bool sessions_status_message_text(const struct sessions_core *core, uint32_t client, str *out) {
    const struct sessions_client_status *st = sessions_status_get(core, client);
    if (st == nullptr || !st->has_message) {
        return false;
    }
    *out = buf_str(&st->message);
    return true;
}

// The cell an option's style makes (style_apply with an options tree): the default cell with the
// style's colours and attributes, a format in it expanded with ft.
static struct vt_grid_cell status_option_style(const struct sessions_core *core, struct sessions_place place,
                                                     str name, const struct sessions_format_tree *ft) {
    struct vt_grid_cell gc = vt_grid_default_cell;
    struct sessions_style sy;
    if (sessions_options_string_to_style(core, place, name, ft, &sy)) {
        gc.fg = sy.gc.fg;
        gc.bg = sy.gc.bg;
        gc.us = sy.gc.us;
        gc.attr |= sy.gc.attr;
    }
    return gc;
}

static void status_put_spaces(struct vt_screen_write *w, struct vt_write_target *h,
                              const struct vt_grid_cell *gc, uint32_t n) {
    for (uint32_t i = 0; i < n; i++) {
        vt_screen_write_putc(w, h, gc, ' ');
    }
}

bool sessions_status_redraw(struct sessions_core *core, uint32_t client) {
    uint32_t width;
    uint32_t sy;
    status_tty_size(core, client, &width, &sy);
    uint32_t lines = sessions_status_line_size(core, client);
    if (sy == 0 || lines == 0) {
        return true;
    }
    uint32_t s;
    if (!status_session(core, client, &s)) {
        return true;
    }
    if (lines > SESSIONS_STATUS_LINES_LIMIT) {
        lines = SESSIONS_STATUS_LINES_LIMIT;
    }
    bool sessions_row = sessions_status_sessions_row(core, s);
    const struct sessions_client *cl = sessions_core_client(core, client);
    uint32_t tree_flags =
        SESSIONS_FORMAT_TREE_STATUS | ((cl->flags & SESSIONS_CLIENT_STATUSFORCE) != 0 ? SESSIONS_FORMAT_TREE_FORCE : 0);

    // What each line shows (unset: the format isn't set), and the style.
    struct sessions_format_tree ft;
    sessions_format_tree_init(&ft, core, &client, nullptr, SESSIONS_FORMAT_TAG_NONE, tree_flags);
    sessions_format_defaults(&ft, &client, nullptr, nullptr, nullptr);
    struct sessions_place place = {SESSIONS_PLACE_SESSION, s};
    struct vt_grid_cell gc = status_option_style(core, place, STR("status-style"), &ft);
    int32_t fg = (int32_t)status_number(core, s, STR("status-fg"));
    if (!VT_COLOUR_DEFAULT(fg)) {
        gc.fg = fg;
    }
    int32_t bg = (int32_t)status_number(core, s, STR("status-bg"));
    if (!VT_COLOUR_DEFAULT(bg)) {
        gc.bg = bg;
    }
    const struct sessions_option_item *o = sessions_options_get_item(core, place, STR("status-format"), nullptr);
    bool has_formats = o != nullptr;
    struct buf formats[SESSIONS_STATUS_LINES_LIMIT];
    bool has_format[SESSIONS_STATUS_LINES_LIMIT] = {0};
    for (uint32_t i = 0; i < lines; i++) {
        buf_init(&formats[i], core->a);
        if (!has_formats) {
            continue;
        }
        if (sessions_row && i == 0) {
            sessions_format_tree_expand_time(&ft, sessions_options_get_string(core, place, STR("status-sessions-format")),
                                             &formats[i]);
            has_format[i] = true;
        } else {
            uint32_t idx = sessions_row ? i - 1 : i;
            const struct sessions_option_value *v = sessions_options_array_get(o, idx);
            if (v != nullptr && v->kind == SESSIONS_VALUE_STRING) {
                sessions_format_tree_expand_time(&ft, buf_str(&v->string), &formats[i]);
                has_format[i] = true;
            }
        }
    }
    sessions_format_tree_drop(&ft);

    struct sessions_client_status *st = sessions_status_of(core, client);
    bool force = false;
    bool changed = false;
    if (!vt_grid_cells_equal(&gc, &st->style)) {
        force = true;
        st->style = gc;
    }
    if (!st->has_screen) {
        vt_screen_init(&st->screen, core->a, width, lines, 0);
        st->has_screen = true;
    }
    if (st->screen.grid.sx != width || st->screen.grid.sy != lines) {
        vt_screen_resize(&st->screen, width, lines, false);
        changed = true;
        force = true;
    }

    struct vt_screen_write w;
    struct vt_write_target h = {.screen = &st->screen, .ops = nullptr, .self = nullptr};
    vt_screen_write_start(&w, &h);
    if (!has_formats) {
        status_put_spaces(&w, &h, &gc, width * lines);
    } else {
        for (uint32_t i = 0; i < lines; i++) {
            vt_screen_write_cursor_move(&w, &h, 0, (int32_t)i, false);
            if (!has_format[i]) {
                status_put_spaces(&w, &h, &gc, width);
                continue;
            }
            struct sessions_status_entry *sle = &st->entries[i];
            str expanded = buf_str(&formats[i]);
            if (!force && sle->has_expanded && str_eq(buf_str(&sle->expanded), expanded)) {
                continue;
            }
            changed = true;
            status_put_spaces(&w, &h, &gc, width);
            vt_screen_write_cursor_move(&w, &h, 0, (int32_t)i, false);
            sle->ranges.len = 0;
            sessions_format_draw_text(core->a, &w, &h, &gc, width, expanded, &sle->ranges);
            buf_clear(&sle->expanded);
            buf_put(&sle->expanded, expanded);
            sle->has_expanded = true;
        }
    }
    vt_screen_write_stop(&w, &h);
    for (uint32_t i = 0; i < lines; i++) {
        buf_drop(&formats[i]);
    }
    sessions_log_debug("status_redraw exit: force=%d, changed=%d", force ? 1 : 0, changed ? 1 : 0);
    return force || changed;
}

// The new active screen in place of the old: whether they differ (none before counts as a change).
static bool status_replace_active(struct sessions_client_status *st, struct vt_screen *screen) {
    bool changed = !st->has_active || vt_grid_differs(&screen->grid, &st->active.grid);
    if (st->has_active) {
        vt_screen_drop(&st->active);
    }
    st->active = *screen;
    st->has_active = true;
    return changed;
}

bool sessions_status_message_redraw(struct sessions_core *core, uint32_t client) {
    uint32_t sx;
    uint32_t sy;
    status_tty_size(core, client, &sx, &sy);
    if (sx == 0 || sy == 0) {
        return false;
    }
    const struct sessions_client_status *cst = sessions_status_get(core, client);
    if (cst == nullptr || !cst->has_message) {
        return false;
    }
    uint32_t lines = sessions_status_line_size(core, client);
    if (lines < 1) {
        lines = 1;
    }
    uint32_t messageline = sessions_status_prompt_line_at(core, client);
    if (messageline > lines - 1) {
        messageline = lines - 1;
    }
    struct buf text;
    buf_init(&text, core->a);
    buf_put(&text, buf_str(&cst->message));
    bool ignore_styles = cst->message_ignore_styles;
    uint32_t len = vt_screen_write_strlen(buf_str(&text));
    if (len > sx) {
        len = sx;
    }
    struct vt_grid_cell gc = vt_grid_default_cell;
    uint32_t s;
    if (status_session(core, client, &s)) {
        struct sessions_format_tree ft;
        sessions_format_tree_init_defaults(&ft, core, nullptr, &client, nullptr, nullptr, nullptr);
        gc = status_option_style(core, (struct sessions_place){SESSIONS_PLACE_SESSION, s}, STR("message-style"), &ft);
        sessions_format_tree_drop(&ft);
    }

    struct sessions_client_status *st = sessions_status_of(core, client);
    struct vt_screen screen;
    vt_screen_init(&screen, core->a, sx, lines, 0);
    struct vt_screen_write w;
    struct vt_write_target h = {.screen = &screen, .ops = nullptr, .self = nullptr};
    vt_screen_write_start(&w, &h);
    if (st->has_screen) {
        vt_screen_write_fast_copy(&w, &h, &st->screen, 0, 0, sx, lines);
    }
    vt_screen_write_cursor_move(&w, &h, 0, (int32_t)messageline, false);
    status_put_spaces(&w, &h, &gc, sx);
    vt_screen_write_cursor_move(&w, &h, 0, (int32_t)messageline, false);
    if (ignore_styles) {
        vt_screen_write_nputs(&w, &h, len, &gc, buf_str(&text));
    } else {
        sessions_format_draw_text(core->a, &w, &h, &gc, sx, buf_str(&text), nullptr);
    }
    vt_screen_write_stop(&w, &h);
    buf_drop(&text);
    return status_replace_active(st, &screen);
}

// --- The answer line ----------------------------------------------------------------------------
//
// A question a key asks (copy mode's search, jump and goto line, the repeat count, a new session's
// name, a tab's new name) and the line its answer is typed on. Each answer calls the function the
// asker gave, then and there (kb ix-is-functions-commands-only-in-the-shell). The line's keys are
// the emacs ones the prompt had; its history, vi keys and Tab completion of command words went with
// the typed `command prompt`.

static const struct sessions_status_prompt *status_prompt_get(const struct sessions_core *core, uint32_t client) {
    const struct sessions_client_status *st = sessions_status_get(core, client);
    return st == nullptr ? nullptr : st->prompt;
}

static struct sessions_status_prompt *status_prompt_mut(struct sessions_core *core, uint32_t client) {
    if (core->ui == nullptr) {
        return nullptr;
    }
    struct sessions_ui_client_entry *e = vt_map_find(&core->ui->clients, &client);
    return e == nullptr ? nullptr : e->status->prompt;
}

void sessions_status_prompt_clear(struct sessions_core *core, uint32_t client) {
    if (core->ui == nullptr) {
        return;
    }
    struct sessions_ui_client_entry *e = vt_map_find(&core->ui->clients, &client);
    if (e == nullptr || e->status->prompt == nullptr) {
        return;
    }
    struct sessions_status_prompt *p = e->status->prompt;
    e->status->prompt = nullptr;
    status_prompt_free(core->a, p);
    struct sessions_client *c = sessions_core_client(core, client);
    if (c != nullptr) {
        c->tty->flags &= ~(SESSIONS_TTYF_NOCURSOR | SESSIONS_TTYF_FREEZE);
        // It was frozen and may have changed.
        c->flags |= SESSIONS_CLIENT_ALLREDRAWFLAGS;
    }
    sessions_status_pop_screen(core, client);
}

bool sessions_status_prompt_active(const struct sessions_core *core, uint32_t client) {
    return status_prompt_get(core, client) != nullptr;
}

// The client's question is still question serial.
static bool status_prompt_is_current(const struct sessions_core *core, uint32_t client, uint64_t serial) {
    const struct sessions_status_prompt *p = status_prompt_get(core, client);
    return p != nullptr && p->serial == serial;
}

static void status_prompt_close(struct sessions_core *core, uint32_t client, uint64_t serial) {
    if (status_prompt_is_current(core, client, serial)) {
        sessions_status_prompt_clear(core, client);
    }
}

// Calls question serial's function with text (done: the line is finished; else an incremental
// question's change). A cancelled line, and an incremental question's Enter, call nothing. What the
// function does may close the question or ask another, so nothing of it is used afterwards.
static void status_prompt_answer(struct sessions_core *core, uint32_t client, uint64_t serial, str text, bool done) {
    struct sessions_status_prompt *p = status_prompt_mut(core, client);
    if (p == nullptr || p->serial != serial || p->answering || (done && p->how.incremental)) {
        return;
    }
    struct sessions_key_press press = p->press;
    sessions_prompt_answered *answered = p->answered;
    struct buf answer;
    buf_init(&answer, core->a);
    buf_put(&answer, text);
    p->answering = true;
    answered(core, &press, buf_str(&answer));
    p = status_prompt_mut(core, client);
    if (p != nullptr && p->serial == serial) {
        p->answering = false;
    }
    buf_drop(&answer);
}

// The line's text, appended to out.
static void status_prompt_text(const struct sessions_status_prompt *p, struct buf *out) {
    vt_utf8_tocstr(out, p->line.items, p->line.len);
}

// The line as finished: given to the function, then the question closes.
static void status_prompt_finish(struct sessions_core *core, uint32_t client, uint64_t serial) {
    struct buf text;
    buf_init(&text, core->a);
    status_prompt_text(status_prompt_get(core, client), &text);
    status_prompt_answer(core, client, serial, buf_str(&text), true);
    buf_drop(&text);
    status_prompt_close(core, client, serial);
}

// An incremental question's change: the line given with its prefix, = for a new search, - and +
// for the next match up and down.
static void status_prompt_changed(struct sessions_core *core, uint32_t client, uint64_t serial, char prefix) {
    const struct sessions_status_prompt *p = status_prompt_get(core, client);
    if (p == nullptr || !p->how.incremental) {
        return;
    }
    struct buf text;
    buf_init(&text, core->a);
    buf_put_byte(&text, prefix);
    status_prompt_text(p, &text);
    status_prompt_answer(core, client, serial, buf_str(&text), false);
    buf_drop(&text);
}

static void status_line_insert(struct vt_utf8_list *l, size_t at, const struct vt_utf8_data *ud) {
    vt_utf8_list_push(l, ud);
    for (size_t i = l->len - 1; i > at; i--) {
        l->items[i] = l->items[i - 1];
    }
    l->items[at] = *ud;
}

static void status_line_remove(struct vt_utf8_list *l, size_t from, size_t to) {
    size_t n = to - from;
    for (size_t i = to; i < l->len; i++) {
        l->items[i - n] = l->items[i];
    }
    l->len -= n;
}

// The character a key types: ASCII (a control character shown as ^X), or a Unicode key; false for
// a key that types none.
static bool status_key_typed(platform_key_code key, struct vt_utf8_data *ud) {
    if (key <= 0x7f) {
        *ud = vt_utf8_one((uint8_t)key);
        if (key <= 0x1f || key == 0x7f) {
            ud->width = 2;
        }
        return true;
    }
    if (platform_key_is_unicode(key)) {
        *ud = vt_utf8_to_data((vt_utf8_char)(key & PLATFORM_KEYC_MASK_KEY));
        return true;
    }
    return false;
}

static bool status_ud_is(const struct vt_utf8_data *ud, str chars) {
    if (ud->size != 1 || ud->width != 1) {
        return false;
    }
    for (size_t i = 0; i < chars.len; i++) {
        if ((uint8_t)chars.ptr[i] == ud->data[0]) {
            return true;
        }
    }
    return false;
}

// C-w: back over spaces, then over a word of separators or a word of the rest.
static void status_line_cut_word(struct sessions_status_prompt *p, str separators) {
    size_t idx = p->index;
    while (idx != 0) {
        idx--;
        if (!status_ud_is(&p->line.items[idx], STR(" "))) {
            break;
        }
    }
    bool seps = idx < p->line.len && status_ud_is(&p->line.items[idx], separators);
    while (idx != 0) {
        idx--;
        const struct vt_utf8_data *ud = &p->line.items[idx];
        if (status_ud_is(ud, STR(" ")) || seps != status_ud_is(ud, separators)) {
            idx++;
            break;
        }
    }
    status_line_remove(&p->line, idx, p->index);
    p->index = idx;
}

// C-y: the newest paste buffer's characters, up to the first control character, at the cursor.
static bool status_line_paste(struct sessions_core *core, struct sessions_status_prompt *p) {
    const struct sessions_paste_buffer *pb = sessions_paste_top(core->buffers);
    if (pb == nullptr) {
        return false;
    }
    str data = buf_str(&pb->data);
    const uint8_t *b = (const uint8_t *)data.ptr;
    size_t i = 0;
    while (i != data.len) {
        struct vt_utf8_data ud = {0};
        enum vt_utf8_state more = vt_utf8_open(&ud, b[i]);
        if (more == VT_UTF8_MORE) {
            for (;;) {
                i++;
                if (i == data.len || more != VT_UTF8_MORE) {
                    break;
                }
                more = vt_utf8_append(&ud, b[i]);
            }
            if (more == VT_UTF8_DONE) {
                status_line_insert(&p->line, p->index++, &ud);
                continue;
            }
            i -= ud.have;
        }
        if (b[i] <= 31 || b[i] >= 127) {
            break;
        }
        struct vt_utf8_data one = vt_utf8_one(b[i]);
        status_line_insert(&p->line, p->index++, &one);
        i++;
    }
    return true;
}

#define STATUS_CTRL(c) ((platform_key_code)(c) | PLATFORM_KEYC_CTRL)

int sessions_status_prompt_key(struct sessions_core *core, uint32_t client, platform_key_code key) {
    uint32_t s;
    if (!status_session(core, client, &s)) {
        return 0;
    }
    struct sessions_status_prompt *p = status_prompt_mut(core, client);
    if (p == nullptr) {
        return 0;
    }
    uint64_t serial = p->serial;
    struct vt_utf8_data ud;

    // A count: digits, and any other key answers with them and then goes on as a key.
    if (p->how.numeric) {
        if (key >= '0' && key <= '9' && status_key_typed(key, &ud)) {
            status_line_insert(&p->line, p->index++, &ud);
            status_set_client_flags(core, client, SESSIONS_CLIENT_REDRAWSTATUS);
            return 0;
        }
        status_prompt_finish(core, client, serial);
        return 1;
    }

    key &= ~PLATFORM_KEYC_MASK_FLAGS;

    // One key is the answer, as the character it types.
    if (p->how.one_key) {
        if ((key & PLATFORM_KEYC_MASK_KEY) == PLATFORM_KEYC_BSPACE) {
            key = 0x7f;
        } else if ((key & PLATFORM_KEYC_MASK_KEY) > 0x7f) {
            if (!platform_key_is_unicode(key)) {
                return 0;
            }
            key &= PLATFORM_KEYC_MASK_KEY;
        } else {
            key &= (key & PLATFORM_KEYC_CTRL) != 0 ? 0x1f : PLATFORM_KEYC_MASK_KEY;
        }
        if (!status_key_typed(key, &ud)) {
            return 0;
        }
        status_line_insert(&p->line, p->index++, &ud);
        status_set_client_flags(core, client, SESSIONS_CLIENT_REDRAWSTATUS);
        status_prompt_finish(core, client, serial);
        return 0;
    }

    size_t size = p->line.len;
    char prefix = '=';
    bool changed;
    if (key == PLATFORM_KEYC_LEFT || key == STATUS_CTRL('b')) {
        if (p->index > 0) {
            p->index--;
        }
        changed = false;
    } else if (key == PLATFORM_KEYC_RIGHT || key == STATUS_CTRL('f')) {
        if (p->index < size) {
            p->index++;
        }
        changed = false;
    } else if (key == PLATFORM_KEYC_HOME || key == STATUS_CTRL('a')) {
        p->index = 0;
        changed = false;
    } else if (key == PLATFORM_KEYC_END || key == STATUS_CTRL('e')) {
        p->index = size;
        changed = false;
    } else if (key == PLATFORM_KEYC_BSPACE || key == STATUS_CTRL('h')) {
        changed = p->index != 0;
        if (changed) {
            status_line_remove(&p->line, p->index - 1, p->index);
            p->index--;
        }
    } else if (key == PLATFORM_KEYC_DC || key == STATUS_CTRL('d')) {
        changed = p->index != size;
        if (changed) {
            status_line_remove(&p->line, p->index, p->index + 1);
        }
    } else if (key == STATUS_CTRL('u')) {
        p->line.len = 0;
        p->index = 0;
        changed = true;
    } else if (key == STATUS_CTRL('k')) {
        changed = p->index < size;
        if (changed) {
            p->line.len = p->index;
        }
    } else if (key == STATUS_CTRL('w')) {
        status_line_cut_word(p, sessions_options_get_string(core, (struct sessions_place){SESSIONS_PLACE_SESSION, s},
                                                            STR("word-separators")));
        changed = true;
    } else if (key == STATUS_CTRL('y')) {
        changed = status_line_paste(core, p);
    } else if (key == '\r' || key == '\n') {
        status_prompt_finish(core, client, serial);
        return 0;
    } else if (key == 0x1b || key == STATUS_CTRL('c') || key == STATUS_CTRL('g')) {
        status_prompt_close(core, client, serial);
        return 0;
    } else if (key == STATUS_CTRL('r') || key == STATUS_CTRL('s')) {
        // The next match up or down; on an empty line, the search the question started from.
        changed = p->how.incremental;
        if (changed && p->line.len == 0) {
            vt_utf8_fromcstr(buf_str(&p->last), &p->line);
            p->index = p->line.len;
        } else if (changed) {
            prefix = key == STATUS_CTRL('r') ? '-' : '+';
        }
    } else if (key == '\t') {
        changed = false;
    } else if (status_key_typed(key, &ud)) {
        status_line_insert(&p->line, p->index++, &ud);
        changed = true;
    } else {
        return 0;
    }
    status_set_client_flags(core, client, SESSIONS_CLIENT_REDRAWSTATUS);
    if (changed) {
        status_prompt_changed(core, client, serial, prefix);
    }
    return 0;
}

bool sessions_status_ask(struct sessions_core *core, const struct sessions_key_press *press, str question, str initial,
                         struct sessions_prompt_ask how, sessions_prompt_answered *answered) {
    if (!press->has_client || sessions_core_client(core, press->client) == nullptr) {
        return false;
    }
    uint32_t client = press->client;
    // A question already showing keeps the client.
    if (sessions_status_prompt_active(core, client)) {
        return false;
    }
    sessions_client_clear_overlay(core, client);
    sessions_status_message_clear(core, client);
    sessions_status_push_screen(core, client);

    core->ui->next_prompt++;
    uint64_t serial = core->ui->next_prompt;
    struct sessions_status_prompt *p = ALLOC_ZEROED(core->a, struct sessions_status_prompt, 1);
    buf_init(&p->question, core->a);
    buf_format(&p->question, "%.*s ", STATUS_S(question));
    vt_utf8_list_init(&p->line, core->a);
    buf_init(&p->last, core->a);
    // An incremental question starts empty, keeping its text for C-r and C-s.
    if (how.incremental) {
        buf_put(&p->last, initial);
    } else {
        vt_utf8_fromcstr(initial, &p->line);
    }
    p->index = p->line.len;
    p->how = how;
    p->press = *press;
    p->answered = answered;
    p->serial = serial;
    sessions_status_of(core, client)->prompt = p;

    struct sessions_client *c = sessions_core_client(core, client);
    if (!how.incremental) {
        c->tty->flags |= SESSIONS_TTYF_FREEZE;
    }
    c->flags |= SESSIONS_CLIENT_REDRAWSTATUS;
    if (how.incremental) {
        status_prompt_answer(core, client, serial, STR("="), false);
    }
    return true;
}

uint32_t sessions_status_prompt_cursor(const struct sessions_core *core, uint32_t client) {
    const struct sessions_client_status *st = sessions_status_get(core, client);
    return st == nullptr ? 0 : st->prompt_cursor;
}

uint32_t sessions_status_prompt_mode(const struct sessions_core *core, uint32_t client) {
    const struct sessions_client_status *st = sessions_status_get(core, client);
    return st == nullptr || !st->has_active ? 0 : st->active.mode;
}

// Draws one character of the line, if it is in the part shown: false once past it. A control
// character shows as ^X.
static bool status_prompt_draw_character(struct vt_screen_write *w, struct vt_write_target *h, uint32_t offset,
                                         uint32_t pwidth, uint32_t *width, struct vt_grid_cell *gc,
                                         const struct vt_utf8_data *ud) {
    if (*width < offset) {
        *width += ud->width;
        return true;
    }
    if (*width >= offset + pwidth) {
        return false;
    }
    *width += ud->width;
    if (*width > offset + pwidth) {
        return false;
    }
    uint8_t ch = ud->data[0];
    if (ud->size == 1 && (ch <= 0x1f || ch == 0x7f)) {
        struct vt_utf8_data c = vt_utf8_one('^');
        c.data[1] = ch == 0x7f ? '?' : (uint8_t)(ch | 0x40);
        c.size = 2;
        c.have = 2;
        c.width = 2;
        gc->data = c;
    } else {
        vt_utf8_copy(&gc->data, ud);
    }
    vt_screen_write_cell(w, h, gc);
    return true;
}

bool sessions_status_prompt_redraw(struct sessions_core *core, uint32_t client) {
    uint32_t sx;
    uint32_t sy;
    status_tty_size(core, client, &sx, &sy);
    if (sx == 0 || sy == 0) {
        return false;
    }
    uint32_t s;
    if (!status_session(core, client, &s)) {
        return false;
    }
    const struct sessions_status_prompt *p = status_prompt_get(core, client);
    if (p == nullptr) {
        return false;
    }
    uint32_t lines = sessions_status_line_size(core, client);
    if (lines < 1) {
        lines = 1;
    }
    uint32_t promptline = sessions_status_prompt_line_at(core, client);
    if (promptline > lines - 1) {
        promptline = lines - 1;
    }
    struct sessions_place place = {SESSIONS_PLACE_SESSION, s};
    int32_t ccolour = (int32_t)status_number(core, s, STR("prompt-cursor-colour"));
    uint32_t cstyle = (uint32_t)status_number(core, s, STR("prompt-cursor-style"));
    struct sessions_format_tree ft;
    sessions_format_tree_init_defaults(&ft, core, nullptr, &client, nullptr, nullptr, nullptr);
    struct vt_grid_cell gc = status_option_style(core, place, STR("message-style"), &ft);
    sessions_format_tree_drop(&ft);
    str question = buf_str(&p->question);
    uint32_t start = sessions_format_width(question);
    if (start > sx) {
        start = sx;
    }

    struct sessions_client_status *st = sessions_status_of(core, client);
    struct vt_screen screen;
    vt_screen_init(&screen, core->a, sx, lines, 0);
    vt_screen_set_default_cursor(&screen, ccolour, cstyle);
    uint32_t prompt_cursor = st->prompt_cursor;

    struct vt_screen_write w;
    struct vt_write_target h = {.screen = &screen, .ops = nullptr, .self = nullptr};
    vt_screen_write_start(&w, &h);
    if (st->has_screen) {
        vt_screen_write_fast_copy(&w, &h, &st->screen, 0, 0, sx, lines);
    }
    vt_screen_write_cursor_move(&w, &h, 0, (int32_t)promptline, false);
    status_put_spaces(&w, &h, &gc, sx);
    vt_screen_write_cursor_move(&w, &h, 0, (int32_t)promptline, false);
    sessions_format_draw_text(core->a, &w, &h, &gc, start, question, nullptr);
    vt_screen_write_cursor_move(&w, &h, (int32_t)start, (int32_t)promptline, false);

    uint32_t left = sx - start;
    if (left != 0) {
        uint32_t pcursor = vt_utf8_strwidth(p->line.items, p->index);
        uint32_t pwidth = vt_utf8_strwidth(p->line.items, p->line.len);
        uint32_t offset = 0;
        if (pcursor >= left) {
            // The cursor would be off the screen: draw with it at the right.
            pwidth = left;
            offset = pcursor - left + 1;
        }
        if (pwidth > left) {
            pwidth = left;
        }
        prompt_cursor = start + pcursor - offset;
        uint32_t width = 0;
        for (size_t i = 0; i < p->line.len; i++) {
            if (!status_prompt_draw_character(&w, &h, offset, pwidth, &width, &gc, &p->line.items[i])) {
                break;
            }
        }
    }
    vt_screen_write_stop(&w, &h);

    bool changed = status_replace_active(st, &screen);
    st->prompt_cursor = prompt_cursor;
    return changed;
}
