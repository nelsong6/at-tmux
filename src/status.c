// The status line (status.c; the Rust's ui/status.rs and ui/prompt/mod.rs): each client's lines,
// the message shown over them, the timer that draws them again and where on the client they are;
// and the command prompt and confirm-before (cmd-confirm-before.c), a question on a client's status
// line whose answer runs an action. A built-in asks with a typed action, never command text.
//
// From tmux's status.c:
// Copyright (c) 2007 Nicholas Marriott <nicholas.marriott@gmail.com>
// ISC licence: see COPYING.
#include "sessions/status.h"

#include "sessions/client.h"
#include "sessions/colour.h"
#include "sessions/core.h"
#include "sessions/format.h"
#include "sessions/ids.h"
#include "sessions/keys.h"
#include "sessions/options.h"
#include "sessions/paste.h"
#include "sessions/resize.h"
#include "sessions/screen_write.h"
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
    sessions_prompt_history_init(&ui->history, a);
    SESSIONS_MAP_INIT(&ui->clients, a, struct sessions_ui_client_entry, sessions_map_compare_u32);
    SESSIONS_MAP_INIT(&ui->popups, a, struct sessions_ui_popup_entry, sessions_map_compare_u64);
    return ui;
}

static void status_prompt_free(struct allocator *a, struct sessions_status_prompt *p) {
    buf_drop(&p->text);
    sessions_prompt_editor_drop(&p->editor);
    if (p->drop != nullptr) {
        p->drop(a, p->data);
    }
    ALLOC_DROP(a, p, 1);
}

static void status_client_free(struct allocator *a, struct sessions_client_status *st) {
    if (st->has_screen) {
        sessions_screen_drop(&st->screen);
    }
    if (st->has_active) {
        sessions_screen_drop(&st->active);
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
    while (sessions_map_count(&ui->clients) != 0) {
        struct sessions_ui_client_entry e = *(struct sessions_ui_client_entry *)sessions_map_at(&ui->clients, 0);
        sessions_map_remove_at(&ui->clients, 0);
        status_client_free(core->a, e.status);
    }
    sessions_map_drop(&ui->clients);
    sessions_popups_free_all(core);
    sessions_map_drop(&ui->popups);
    sessions_prompt_history_drop(&ui->history);
    ALLOC_DROP(core->a, ui, 1);
    core->ui = nullptr;
}

struct sessions_client_status *sessions_status_of(struct sessions_core *core, uint32_t client) {
    bool added;
    struct sessions_ui_client_entry *e = sessions_map_put(&core->ui->clients, &client, &added);
    if (added) {
        e->client = client;
        e->status = ALLOC_ZEROED(core->a, struct sessions_client_status, 1);
        for (size_t i = 0; i < SESSIONS_STATUS_LINES_LIMIT; i++) {
            buf_init(&e->status->entries[i].expanded, core->a);
            sessions_style_ranges_init(&e->status->entries[i].ranges, core->a);
        }
        buf_init(&e->status->message, core->a);
        e->status->style = sessions_grid_default_cell;
    }
    return e->status;
}

const struct sessions_client_status *sessions_status_get(const struct sessions_core *core, uint32_t client) {
    if (core->ui == nullptr) {
        return nullptr;
    }
    const struct sessions_ui_client_entry *e = sessions_map_find(&core->ui->clients, &client);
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
    if (sessions_map_remove(&core->ui->clients, &client, &e)) {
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
    size_t n = sessions_map_count(&core->clients);
    uint32_t *ids = ALLOC(core->a, uint32_t, n == 0 ? 1 : n);
    for (size_t i = 0; i < n; i++) {
        ids[i] = ((const struct sessions_core_client_entry *)sessions_map_at(&core->clients, i))->id;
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
    for (size_t i = 0; i < sessions_map_count(&core->sessions); i++) {
        const struct sessions_core_session_entry *e = sessions_map_at(&core->sessions, i);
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
    size_t n = sessions_map_count(&core->clients);
    uint32_t *ids = ALLOC(core->a, uint32_t, n == 0 ? 1 : n);
    size_t count = 0;
    for (size_t i = 0; i < n; i++) {
        const struct sessions_core_client_entry *e = sessions_map_at(&core->clients, i);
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
        sessions_screen_init(&st->active, core->a, sx, lines, 0);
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
        sessions_screen_drop(&st->active);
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
    struct sessions_ui_client_entry *e = sessions_map_find(&core->ui->clients, &client);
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
static struct sessions_grid_cell status_option_style(const struct sessions_core *core, struct sessions_place place,
                                                     str name, const struct sessions_format_tree *ft) {
    struct sessions_grid_cell gc = sessions_grid_default_cell;
    struct sessions_style sy;
    if (sessions_options_string_to_style(core, place, name, ft, &sy)) {
        gc.fg = sy.gc.fg;
        gc.bg = sy.gc.bg;
        gc.us = sy.gc.us;
        gc.attr |= sy.gc.attr;
    }
    return gc;
}

static void status_put_spaces(struct sessions_screen_write *w, struct sessions_write_target *h,
                              const struct sessions_grid_cell *gc, uint32_t n) {
    for (uint32_t i = 0; i < n; i++) {
        sessions_screen_write_putc(w, h, gc, ' ');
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
    struct sessions_grid_cell gc = status_option_style(core, place, STR("status-style"), &ft);
    int32_t fg = (int32_t)status_number(core, s, STR("status-fg"));
    if (!SESSIONS_COLOUR_DEFAULT(fg)) {
        gc.fg = fg;
    }
    int32_t bg = (int32_t)status_number(core, s, STR("status-bg"));
    if (!SESSIONS_COLOUR_DEFAULT(bg)) {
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
    if (!sessions_grid_cells_equal(&gc, &st->style)) {
        force = true;
        st->style = gc;
    }
    if (!st->has_screen) {
        sessions_screen_init(&st->screen, core->a, width, lines, 0);
        st->has_screen = true;
    }
    if (st->screen.grid.sx != width || st->screen.grid.sy != lines) {
        sessions_screen_resize(&st->screen, width, lines, false);
        changed = true;
        force = true;
    }

    struct sessions_screen_write w;
    struct sessions_write_target h = {.screen = &st->screen, .ops = nullptr, .self = nullptr};
    sessions_screen_write_start(&w, &h);
    if (!has_formats) {
        status_put_spaces(&w, &h, &gc, width * lines);
    } else {
        for (uint32_t i = 0; i < lines; i++) {
            sessions_screen_write_cursor_move(&w, &h, 0, (int32_t)i, false);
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
            sessions_screen_write_cursor_move(&w, &h, 0, (int32_t)i, false);
            sle->ranges.len = 0;
            sessions_format_draw_text(core->a, &w, &h, &gc, width, expanded, &sle->ranges);
            buf_clear(&sle->expanded);
            buf_put(&sle->expanded, expanded);
            sle->has_expanded = true;
        }
    }
    sessions_screen_write_stop(&w, &h);
    for (uint32_t i = 0; i < lines; i++) {
        buf_drop(&formats[i]);
    }
    sessions_log_debug("status_redraw exit: force=%d, changed=%d", force ? 1 : 0, changed ? 1 : 0);
    return force || changed;
}

// The new active screen in place of the old: whether they differ (none before counts as a change).
static bool status_replace_active(struct sessions_client_status *st, struct sessions_screen *screen) {
    bool changed = !st->has_active || sessions_grid_differs(&screen->grid, &st->active.grid);
    if (st->has_active) {
        sessions_screen_drop(&st->active);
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
    uint32_t len = sessions_screen_write_strlen(buf_str(&text));
    if (len > sx) {
        len = sx;
    }
    struct sessions_grid_cell gc = sessions_grid_default_cell;
    uint32_t s;
    if (status_session(core, client, &s)) {
        struct sessions_format_tree ft;
        sessions_format_tree_init_defaults(&ft, core, nullptr, &client, nullptr, nullptr, nullptr);
        gc = status_option_style(core, (struct sessions_place){SESSIONS_PLACE_SESSION, s}, STR("message-style"), &ft);
        sessions_format_tree_drop(&ft);
    }

    struct sessions_client_status *st = sessions_status_of(core, client);
    struct sessions_screen screen;
    sessions_screen_init(&screen, core->a, sx, lines, 0);
    struct sessions_screen_write w;
    struct sessions_write_target h = {.screen = &screen, .ops = nullptr, .self = nullptr};
    sessions_screen_write_start(&w, &h);
    if (st->has_screen) {
        sessions_screen_write_fast_copy(&w, &h, &st->screen, 0, 0, sx, lines);
    }
    sessions_screen_write_cursor_move(&w, &h, 0, (int32_t)messageline, false);
    status_put_spaces(&w, &h, &gc, sx);
    sessions_screen_write_cursor_move(&w, &h, 0, (int32_t)messageline, false);
    if (ignore_styles) {
        sessions_screen_write_nputs(&w, &h, len, &gc, buf_str(&text));
    } else {
        sessions_format_draw_text(core->a, &w, &h, &gc, sx, buf_str(&text), nullptr);
    }
    sessions_screen_write_stop(&w, &h);
    buf_drop(&text);
    return status_replace_active(st, &screen);
}

// --- The prompt ---------------------------------------------------------------------------------

static const struct sessions_status_prompt *status_prompt_get(const struct sessions_core *core, uint32_t client) {
    const struct sessions_client_status *st = sessions_status_get(core, client);
    return st == nullptr ? nullptr : st->prompt;
}

static struct sessions_status_prompt *status_prompt_mut(struct sessions_core *core, uint32_t client) {
    if (core->ui == nullptr) {
        return nullptr;
    }
    struct sessions_ui_client_entry *e = sessions_map_find(&core->ui->clients, &client);
    return e == nullptr ? nullptr : e->status->prompt;
}

static void status_prompt_answer_now(struct sessions_core *core, uint32_t client, uint64_t serial, const str *text,
                                     bool done, enum sessions_prompt_next *next);

void sessions_status_prompt_set(struct sessions_core *core, uint32_t client, const struct sessions_found *target,
                                str prompt, str input, uint32_t flags, enum sessions_prompt_kind kind,
                                sessions_prompt_input *on_input, void *data, sessions_prompt_data_drop *drop) {
    sessions_client_clear_overlay(core, client);
    sessions_status_message_clear(core, client);
    sessions_status_prompt_clear(core, client);
    sessions_status_push_screen(core, client);

    core->ui->next_prompt++;
    uint64_t serial = core->ui->next_prompt;
    struct sessions_status_prompt *p = ALLOC_ZEROED(core->a, struct sessions_status_prompt, 1);
    buf_init(&p->text, core->a);
    buf_put(&p->text, prompt);
    sessions_prompt_editor_init(&p->editor, core->a, input, flags, kind);
    p->target = *target;
    p->on_input = on_input;
    p->data = data;
    p->drop = drop;
    p->serial = serial;
    sessions_status_of(core, client)->prompt = p;

    bool incremental = (flags & SESSIONS_PROMPT_INCREMENTAL) != 0;
    struct sessions_client *c = sessions_core_client(core, client);
    if (c != nullptr) {
        if (!incremental) {
            c->tty->flags |= SESSIONS_TTYF_FREEZE;
        }
        c->flags |= SESSIONS_CLIENT_REDRAWSTATUS;
    }

    if (incremental) {
        str first = STR("=");
        enum sessions_prompt_next next;
        status_prompt_answer_now(core, client, serial, &first, false, &next);
    }
}

void sessions_status_prompt_clear(struct sessions_core *core, uint32_t client) {
    if (core->ui == nullptr) {
        return;
    }
    struct sessions_ui_client_entry *e = sessions_map_find(&core->ui->clients, &client);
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

void sessions_status_prompt_update(struct sessions_core *core, uint32_t client, str prompt, str input) {
    struct sessions_status_prompt *p = status_prompt_mut(core, client);
    if (p == nullptr) {
        return;
    }
    buf_clear(&p->text);
    buf_put(&p->text, prompt);
    sessions_prompt_editor_set_text(&p->editor, input);
    status_set_client_flags(core, client, SESSIONS_CLIENT_REDRAWSTATUS);
}

bool sessions_status_prompt_active(const struct sessions_core *core, uint32_t client) {
    return status_prompt_get(core, client) != nullptr;
}

bool sessions_status_prompt_command_mode(const struct sessions_core *core, uint32_t client) {
    const struct sessions_status_prompt *p = status_prompt_get(core, client);
    return p != nullptr && p->editor.mode == SESSIONS_PROMPT_MODE_COMMAND;
}

const struct sessions_prompt_lines *sessions_status_prompt_history(const struct sessions_core *core,
                                                                   enum sessions_prompt_kind kind) {
    return &core->ui->history.lists[kind];
}

void sessions_status_prompt_clear_history(struct sessions_core *core, const enum sessions_prompt_kind *kind) {
    struct sessions_prompt_history *h = &core->ui->history;
    if (kind == nullptr) {
        sessions_prompt_history_drop(h);
        sessions_prompt_history_init(h, core->a);
        return;
    }
    struct sessions_prompt_lines *l = &h->lists[*kind];
    for (size_t i = 0; i < l->len; i++) {
        buf_drop(&l->items[i]);
    }
    l->len = 0;
}

static size_t status_history_limit(const struct sessions_core *core) {
    int64_t n = sessions_options_get_number(core, (struct sessions_place){SESSIONS_PLACE_SERVER, 0},
                                            STR("prompt-history-limit"));
    return n < 0 ? 0 : (size_t)n;
}

// The history file's path, appended to out; false for none.
static bool status_history_file(const struct sessions_core *core, struct buf *out) {
    str option = sessions_options_get_string(core, (struct sessions_place){SESSIONS_PLACE_SERVER, 0},
                                             STR("history-file"));
    struct buf home;
    buf_init(&home, core->a);
    str h = {0};
    bool has_home = platform_home(&home);
    if (has_home) {
        h = buf_str(&home);
    }
    bool found = sessions_prompt_history_path(option, has_home ? &h : nullptr, out);
    buf_drop(&home);
    return found;
}

void sessions_status_prompt_load_history(struct sessions_core *core) {
    struct buf path;
    buf_init(&path, core->a);
    if (!status_history_file(core, &path)) {
        buf_drop(&path);
        return;
    }
    sessions_log_debug("loading history from %.*s", STATUS_S(buf_str(&path)));
    struct buf text;
    buf_init(&text, core->a);
    struct error err;
    if (platform_file_read(buf_str(&path), &text, &err) == status_ok) {
        sessions_prompt_history_load_text(&core->ui->history, buf_str(&text), status_history_limit(core));
    } else {
        sessions_log_debug("%.*s: %s", STATUS_S(buf_str(&path)), err.text);
    }
    buf_drop(&text);
    buf_drop(&path);
}

void sessions_status_prompt_save_history(struct sessions_core *core) {
    struct buf path;
    buf_init(&path, core->a);
    if (!status_history_file(core, &path)) {
        buf_drop(&path);
        return;
    }
    sessions_log_debug("saving history to %.*s", STATUS_S(buf_str(&path)));
    struct buf text;
    buf_init(&text, core->a);
    sessions_prompt_history_file_text(&core->ui->history, &text);
    struct error err;
    if (platform_file_write(buf_str(&path), buf_str(&text), &err) != status_ok) {
        sessions_log_debug("%.*s: %s", STATUS_S(buf_str(&path)), err.text);
    }
    buf_drop(&text);
    buf_drop(&path);
}

// The client's prompt is still prompt serial.
static bool status_prompt_is_current(const struct sessions_core *core, uint32_t client, uint64_t serial) {
    const struct sessions_status_prompt *p = status_prompt_get(core, client);
    return p != nullptr && p->serial == serial;
}

// Gives prompt serial an answer: what it said in next, false if the prompt has gone (or went while
// it ran, or its answer asked another question). The answer is out of the prompt while it runs.
static bool status_prompt_answer(struct sessions_core *core, uint32_t client, uint64_t serial, const str *text,
                                 bool done, enum sessions_prompt_next *next) {
    if (!status_prompt_is_current(core, client, serial)) {
        return false;
    }
    struct sessions_status_prompt *p = status_prompt_mut(core, client);
    if (p->on_input == nullptr) {
        return false;
    }
    sessions_prompt_input *on_input = p->on_input;
    void *data = p->data;
    sessions_prompt_data_drop *drop = p->drop;
    p->on_input = nullptr;
    p->data = nullptr;
    p->drop = nullptr;
    struct buf next_prompt;
    struct buf next_input;
    buf_init(&next_prompt, core->a);
    buf_init(&next_input, core->a);
    *next = on_input(core, client, data, text, done, &next_prompt, &next_input);
    p = status_prompt_mut(core, client);
    if (p == nullptr || p->serial != serial) {
        // The answer asked another question, or the prompt went meanwhile: it is not ours to
        // close.
        if (drop != nullptr) {
            drop(core->a, data);
        }
        buf_drop(&next_prompt);
        buf_drop(&next_input);
        return false;
    }
    p->on_input = on_input;
    p->data = data;
    p->drop = drop;
    if (*next == SESSIONS_PROMPT_NEXT_UPDATE) {
        sessions_status_prompt_update(core, client, buf_str(&next_prompt), buf_str(&next_input));
    }
    buf_drop(&next_prompt);
    buf_drop(&next_input);
    return true;
}

static void status_prompt_answer_now(struct sessions_core *core, uint32_t client, uint64_t serial, const str *text,
                                     bool done, enum sessions_prompt_next *next) {
    (void)status_prompt_answer(core, client, serial, text, done, next);
}

// What a key at the prompt reads of the core (status_prompt_key's paste buffer, key names and
// completion).
struct status_prompt_host {
    struct sessions_core *core;
    uint32_t client;
    str prompt;
};

static bool status_host_paste_top(void *self, struct buf *out) {
    struct status_prompt_host *h = self;
    const struct sessions_paste_buffer *pb = sessions_paste_top(h->core->buffers);
    if (pb == nullptr) {
        return false;
    }
    buf_put(out, buf_str(&pb->data));
    return true;
}

static void status_host_key_name(void *self, platform_key_code key, struct buf *out) {
    (void)self;
    sessions_key_name(out, key);
}

static bool status_host_complete(void *self, const struct sessions_prompt_editor *e, str word, size_t offset,
                                 struct buf *out) {
    struct status_prompt_host *h = self;
    return sessions_prompt_complete(h->core, h->client, h->prompt, e, word, offset, out);
}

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

    struct buf separators;
    buf_init(&separators, core->a);
    buf_put(&separators, sessions_options_get_string(core, (struct sessions_place){SESSIONS_PLACE_SESSION, s},
                                                     STR("word-separators")));
    struct buf prompt_text;
    buf_init(&prompt_text, core->a);
    buf_put(&prompt_text, buf_str(&p->text));
    struct status_prompt_host hs = {core, client, buf_str(&prompt_text)};
    struct sessions_prompt_host host = {&hs, status_host_paste_top, status_host_key_name, status_host_complete};
    struct sessions_prompt_env env = {
        .vi = status_number(core, s, STR("status-keys")) == 1,
        .separators = buf_str(&separators),
        .history_limit = status_history_limit(core),
        .history = &core->ui->history,
        .host = &host,
    };
    struct sessions_prompt_outcome out;
    // Completion only opens a menu (an overlay), so the prompt stays where it is while it runs.
    sessions_prompt_editor_key(&p->editor, key, &env, &out);
    buf_drop(&separators);
    buf_drop(&prompt_text);

    if (out.redraw) {
        status_set_client_flags(core, client, SESSIONS_CLIENT_REDRAWSTATUS);
    }
    for (size_t i = 0; i < out.nsteps; i++) {
        const struct sessions_prompt_step *step = &out.steps[i];
        switch (step->kind) {
        case SESSIONS_PROMPT_STEP_CLEAR:
            if (status_prompt_is_current(core, client, serial)) {
                sessions_status_prompt_clear(core, client);
            }
            break;
        case SESSIONS_PROMPT_STEP_ANSWER: {
            str text = buf_str(&step->text);
            enum sessions_prompt_next next;
            bool answered =
                status_prompt_answer(core, client, serial, step->has_text ? &text : nullptr, step->done, &next);
            bool closes;
            switch (step->close) {
            case SESSIONS_PROMPT_CLOSE_ALWAYS:
                closes = true;
                break;
            case SESSIONS_PROMPT_CLOSE_UNLESS_KEPT:
                closes = answered && next == SESSIONS_PROMPT_NEXT_CLOSE;
                break;
            case SESSIONS_PROMPT_CLOSE_NEVER:
                closes = false;
                break;
            }
            if (closes && status_prompt_is_current(core, client, serial)) {
                sessions_status_prompt_clear(core, client);
            }
            break;
        }
        }
    }
    bool pass_on = out.pass_on;
    sessions_prompt_outcome_drop(&out);
    return pass_on ? 1 : 0;
}

// A copy of an origin, from a.
static void status_origin_clone(struct allocator *a, const struct sessions_origin *from, struct sessions_origin *to) {
    *to = *from;
    to->hook = sessions_hook_facts_clone(a, from->hook);
    if (from->has_file) {
        buf_init(&to->file, a);
        buf_put(&to->file, buf_str(&from->file));
    }
}

// What the prompt's answer runs with: the item's state, its target as the current target.
static void status_origin_of(const struct sessions_item *item, struct sessions_origin *out) {
    sessions_item_origin(item, out);
    // The target, where the item found one: cmd-confirm-before passes its target state.
    if (item->target.has_session) {
        out->current = item->target;
    }
}

// The client an item asks on: its target client, else its own; false for none.
static bool status_asking_client(const struct sessions_item *item, uint32_t *client) {
    if (item->has_target_client) {
        *client = item->target_client;
        return true;
    }
    if (item->has_client) {
        *client = item->client;
        return true;
    }
    return false;
}

struct status_confirm {
    struct sessions_origin origin;
    struct sessions_action action;
    bool default_yes;
};

static void status_confirm_drop(struct allocator *a, void *data) {
    struct status_confirm *cf = data;
    sessions_origin_drop(a, &cf->origin);
    sessions_action_drop(a, &cf->action);
    ALLOC_DROP(a, cf, 1);
}

static enum sessions_prompt_next status_confirm_input(struct sessions_core *core, uint32_t client, void *data,
                                                      const str *text, bool done, struct buf *next_prompt,
                                                      struct buf *next_input) {
    (void)done;
    (void)next_prompt;
    (void)next_input;
    struct status_confirm *cf = data;
    const struct sessions_client *c = sessions_core_client(core, client);
    bool dead = c == nullptr || (c->flags & SESSIONS_CLIENT_DEAD) != 0;
    if (!dead && text != nullptr && text->len != 0) {
        char first = text->ptr[0];
        if (first == 'y' || (first == '\r' && cf->default_yes)) {
            struct sessions_origin origin;
            status_origin_clone(core->a, &cf->origin, &origin);
            struct sessions_actions actions;
            sessions_actions_init(&actions);
            struct sessions_action action;
            sessions_action_clone(core->a, &action, &cf->action);
            sessions_actions_push(core->a, &actions, action);
            sessions_queue_run_actions(core, &client, &origin, &actions);
        }
    }
    return SESSIONS_PROMPT_NEXT_CLOSE;
}

enum sessions_cmd_result sessions_status_confirm(struct sessions_core *core, const struct sessions_item *item,
                                                 str prompt, bool default_yes, struct sessions_action *action) {
    uint32_t client;
    if (!status_asking_client(item, &client)) {
        sessions_action_drop(core->a, action);
        return SESSIONS_CMD_ERROR;
    }
    struct status_confirm *cf = ALLOC_ZEROED(core->a, struct status_confirm, 1);
    status_origin_of(item, &cf->origin);
    cf->action = *action;
    *action = sessions_action_sequence();
    cf->default_yes = default_yes;
    struct sessions_found target = cf->origin.current;
    struct buf text;
    buf_init(&text, core->a);
    buf_format(&text, "%.*s ", STATUS_S(prompt));
    sessions_status_prompt_set(core, client, &target, buf_str(&text), STR(""), SESSIONS_PROMPT_SINGLE,
                               SESSIONS_PROMPT_COMMAND, status_confirm_input, cf, status_confirm_drop);
    buf_drop(&text);
    return SESSIONS_CMD_NORMAL;
}

struct status_ask {
    struct sessions_origin origin;
    bool incremental;
    sessions_prompt_answered *answered;
};

static void status_ask_drop(struct allocator *a, void *data) {
    struct status_ask *ask = data;
    sessions_origin_drop(a, &ask->origin);
    ALLOC_DROP(a, ask, 1);
}

// A prompt-answer item's data: the answer and its code.
struct status_answer {
    struct buf text;
    sessions_prompt_answered *answered;
};

static void status_answer_drop(struct allocator *a, void *data) {
    struct status_answer *an = data;
    buf_drop(&an->text);
    ALLOC_DROP(a, an, 1);
}

static enum sessions_cmd_result status_answer_run(struct sessions_core *core, struct sessions_item *item, void *data) {
    struct status_answer *an = data;
    struct sessions_actions actions;
    sessions_actions_init(&actions);
    an->answered(core, item, buf_str(&an->text), &actions);
    sessions_queue_insert_actions_after(core, item, &actions);
    return SESSIONS_CMD_NORMAL;
}

static enum sessions_prompt_next status_ask_input(struct sessions_core *core, uint32_t client, void *data,
                                                  const str *text, bool done, struct buf *next_prompt,
                                                  struct buf *next_input) {
    (void)next_prompt;
    (void)next_input;
    struct status_ask *ask = data;
    if (text == nullptr) {
        return SESSIONS_PROMPT_NEXT_CLOSE;
    }
    if (done && ask->incremental) {
        return SESSIONS_PROMPT_NEXT_CLOSE;
    }
    struct status_answer *an = ALLOC_ZEROED(core->a, struct status_answer, 1);
    buf_init(&an->text, core->a);
    buf_put(&an->text, *text);
    an->answered = ask->answered;
    struct sessions_item *run =
        sessions_item_callback_new(core, "prompt-answer", status_answer_run, an, status_answer_drop);
    struct sessions_origin origin;
    status_origin_clone(core->a, &ask->origin, &origin);
    sessions_queue_append_with(core, &client, &client, &origin, &run, 1);
    return done ? SESSIONS_PROMPT_NEXT_CLOSE : SESSIONS_PROMPT_NEXT_KEEP;
}

enum sessions_cmd_result sessions_status_ask(struct sessions_core *core, const struct sessions_item *item, str prompt,
                                             str initial, str kind_name, struct sessions_prompt_ask how,
                                             sessions_prompt_answered *answered) {
    uint32_t client;
    if (!status_asking_client(item, &client)) {
        return SESSIONS_CMD_ERROR;
    }
    enum sessions_prompt_kind kind;
    if (!sessions_prompt_kind_from_name(kind_name, &kind)) {
        return SESSIONS_CMD_ERROR;
    }
    // A prompt already showing keeps the client (cmd_command_prompt_exec).
    if (sessions_status_prompt_active(core, client)) {
        return SESSIONS_CMD_NORMAL;
    }
    struct status_ask *ask = ALLOC_ZEROED(core->a, struct status_ask, 1);
    status_origin_of(item, &ask->origin);
    ask->incremental = how.incremental;
    ask->answered = answered;
    uint32_t flags = (how.one_key ? SESSIONS_PROMPT_SINGLE : 0) | (how.numeric ? SESSIONS_PROMPT_NUMERIC : 0) |
                     (how.incremental ? SESSIONS_PROMPT_INCREMENTAL : 0);
    struct sessions_found target = ask->origin.current;
    // command-prompt puts a space after a prompt it is given (cmd_command_prompt_exec).
    struct buf text;
    buf_init(&text, core->a);
    buf_format(&text, "%.*s ", STATUS_S(prompt));
    sessions_status_prompt_set(core, client, &target, buf_str(&text), initial, flags, kind, status_ask_input, ask,
                               status_ask_drop);
    buf_drop(&text);
    return SESSIONS_CMD_NORMAL;
}

uint32_t sessions_status_prompt_cursor(const struct sessions_core *core, uint32_t client) {
    const struct sessions_client_status *st = sessions_status_get(core, client);
    return st == nullptr ? 0 : st->prompt_cursor;
}

uint32_t sessions_status_prompt_mode(const struct sessions_core *core, uint32_t client) {
    const struct sessions_client_status *st = sessions_status_get(core, client);
    return st == nullptr || !st->has_active ? 0 : st->active.mode;
}

// What draws the prompt's line: where it is cut and how wide it is.
struct status_prompt_draw {
    uint32_t offset;
    uint32_t pwidth;
    uint32_t width;
    struct sessions_grid_cell gc;
};

// Draws one character of the line, if it is in the part shown
// (status_prompt_redraw_character): false once past it. A control character shows as ^X.
static bool status_prompt_draw_character(struct sessions_screen_write *w, struct sessions_write_target *h,
                                         struct status_prompt_draw *d, const struct sessions_utf8_data *ud) {
    if (d->width < d->offset) {
        d->width += ud->width;
        return true;
    }
    if (d->width >= d->offset + d->pwidth) {
        return false;
    }
    d->width += ud->width;
    if (d->width > d->offset + d->pwidth) {
        return false;
    }
    uint8_t ch = ud->data[0];
    if (ud->size == 1 && (ch <= 0x1f || ch == 0x7f)) {
        struct sessions_utf8_data c = sessions_utf8_one('^');
        c.data[1] = ch == 0x7f ? '?' : (uint8_t)(ch | 0x40);
        c.size = 2;
        c.have = 2;
        c.width = 2;
        d->gc.data = c;
    } else {
        sessions_utf8_copy(&d->gc.data, ud);
    }
    sessions_screen_write_cell(w, h, &d->gc);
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
    bool command = p->editor.mode == SESSIONS_PROMPT_MODE_COMMAND;
    int32_t ccolour = (int32_t)status_number(core, s, STR("prompt-cursor-colour"));
    uint32_t cstyle = (uint32_t)status_number(
        core, s, command ? STR("prompt-command-cursor-style") : STR("prompt-cursor-style"));

    struct buf input;
    buf_init(&input, core->a);
    sessions_prompt_editor_text(&p->editor, &input);
    struct sessions_format_tree ft;
    const struct sessions_found *target = &p->target;
    struct sessions_winlink_ref wl;
    bool has_wl = false;
    if (target->has_session && (target->has_idx || target->has_tab_index)) {
        wl = (struct sessions_winlink_ref){target->session, target->has_idx ? target->idx : target->tab_index};
        has_wl = true;
    }
    sessions_format_tree_init_defaults(&ft, core, nullptr, &client, target->has_session ? &target->session : nullptr,
                                       has_wl ? &wl : nullptr, target->has_pane ? &target->pane : nullptr);
    struct sessions_grid_cell gc =
        status_option_style(core, place, command ? STR("message-command-style") : STR("message-style"), &ft);
    sessions_format_add(&ft, STR("prompt-input"), buf_str(&input));
    struct buf prompt;
    buf_init(&prompt, core->a);
    sessions_format_tree_expand_time(&ft, buf_str(&p->text), &prompt);
    sessions_format_tree_drop(&ft);
    buf_drop(&input);
    uint32_t start = sessions_format_width(buf_str(&prompt));
    if (start > sx) {
        start = sx;
    }

    struct sessions_client_status *st = sessions_status_of(core, client);
    struct sessions_screen screen;
    sessions_screen_init(&screen, core->a, sx, lines, 0);
    sessions_screen_set_default_cursor(&screen, ccolour, cstyle);
    uint32_t prompt_cursor = st->prompt_cursor;

    struct sessions_screen_write w;
    struct sessions_write_target h = {.screen = &screen, .ops = nullptr, .self = nullptr};
    sessions_screen_write_start(&w, &h);
    if (st->has_screen) {
        sessions_screen_write_fast_copy(&w, &h, &st->screen, 0, 0, sx, lines);
    }
    sessions_screen_write_cursor_move(&w, &h, 0, (int32_t)promptline, false);
    status_put_spaces(&w, &h, &gc, sx);
    sessions_screen_write_cursor_move(&w, &h, 0, (int32_t)promptline, false);
    sessions_format_draw_text(core->a, &w, &h, &gc, start, buf_str(&prompt), nullptr);
    sessions_screen_write_cursor_move(&w, &h, (int32_t)start, (int32_t)promptline, false);

    uint32_t left = sx - start;
    if (left != 0) {
        const struct sessions_prompt_editor *e = &p->editor;
        bool quote = (e->flags & SESSIONS_PROMPT_QUOTENEXT) != 0;
        uint32_t pcursor;
        uint32_t pwidth;
        sessions_prompt_editor_cursor_width(e, &pcursor, &pwidth);
        if (quote) {
            pwidth++;
        }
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

        struct status_prompt_draw d = {.offset = offset, .pwidth = pwidth, .width = 0, .gc = gc};
        // The ^ that marks C-v waiting for its key, where the cursor is.
        struct sessions_utf8_data caret = sessions_utf8_one('^');
        for (size_t i = 0; i < e->buffer.len; i++) {
            if (quote && screen.cx == pcursor + 1 && !status_prompt_draw_character(&w, &h, &d, &caret)) {
                break;
            }
            if (!status_prompt_draw_character(&w, &h, &d, &e->buffer.items[i])) {
                break;
            }
        }
        if (quote && screen.cx == pcursor + 1) {
            (void)status_prompt_draw_character(&w, &h, &d, &caret);
        }
    }
    sessions_screen_write_stop(&w, &h);
    buf_drop(&prompt);

    bool changed = status_replace_active(st, &screen);
    st->prompt_cursor = prompt_cursor;
    return changed;
}
