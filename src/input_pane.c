// A pane's parser over the core: input_parse_buffer and the rest of input.c's entry points that
// take a pane, the pane's target (input.c's ictx->wp and ictx->ctx), and the pane's write target
// for the writer (screen-write.c's ctx->wp: screen_write_start_pane, screen_write_set_client_cb,
// screen_write_redraw_cb, the pane's options and timers).
//
// The parser lives in the pane (wp->input); while it runs it is taken out, so a pane gone
// meanwhile frees it.
//
// From tmux's input.c:
// Copyright (c) 2007 Nicholas Marriott <nicholas.marriott@gmail.com>
// ISC licence: see COPYING.
#include "sessions/input.h"

#include "sessions/command.h"
#include "sessions/commands.h"
#include "sessions/core.h"
#include "sessions/format_draw.h"
#include "vt/input_keys.h"
#include "vt/grid.h"
#include "sessions/ids.h"
#include "vt/image_kitty.h"
#include "vt/image_sixel.h"
#include "sessions/layout.h"
#include "vt/map.h"
#include "sessions/menus.h"
#include "sessions/native.h"
#include "sessions/notify.h"
#include "sessions/objects.h"
#include "sessions/options.h"
#include "sessions/pane.h"
#include "sessions/paste.h"
#include "sessions/registry.h"
#include "sessions/restore.h"
#include "vt/screen.h"
#include "sessions/server.h"
#include "sessions/session.h"
#include "sessions/tab.h"
#include "sessions/tty.h"
#include "sessions/typed.h"
#include "sessions/ui.h"
#include "platform/core.h"

// The parser's pane flags are the pane's.
static_assert(VT_INPUT_PANE_REDRAW == SESSIONS_PANE_REDRAW);
static_assert(VT_INPUT_PANE_STYLECHANGED == SESSIONS_PANE_STYLECHANGED);
static_assert(VT_INPUT_PANE_THEMECHANGED == SESSIONS_PANE_THEMECHANGED);

// --- The pane's write target --------------------------------------------------------------------

// What the writer writes a pane's base screen for. to_tty is screen-write's ctx->wp: false while a
// mode or a held picture shows, so nothing reaches the terminals (then the write target has no
// ops, a screen written for nobody).
struct input_pane_write {
    struct sessions_core *core;
    uint32_t pane;
};

static struct sessions_pane *input_pane_wp(const struct sessions_core *core, uint32_t pane) {
    struct sessions_pane *wp = sessions_core_pane(core, pane);
    if (wp == nullptr) {
        fault("input: pane %%%u being written is gone", pane);
    }
    return wp;
}

static bool input_pane_write_is_pane(void *self) {
    (void)self;
    return true;
}

static bool input_pane_write_is_active_pane(void *self) {
    struct input_pane_write *pw = self;
    const struct sessions_tab *t = sessions_core_tab(pw->core, input_pane_wp(pw->core, pw->pane)->tab);
    return t != nullptr && t->has_active && t->active == pw->pane;
}

// screen_write_redraw_cb: the pane is drawn whole instead.
static void input_pane_redraw_cb(void *owner, const struct vt_tty_ctx *ctx) {
    struct sessions_core *core = owner;
    if (ctx->target.kind != VT_CTX_TARGET_PANE) {
        return;
    }
    struct sessions_pane *wp = sessions_core_pane(core, ctx->target.id);
    if (wp != nullptr) {
        wp->flags |= SESSIONS_PANE_REDRAW;
    }
}

// screen_write_set_client_cb: whether a client draws this command for the pane, and where.
static int input_pane_set_client_cb(void *owner, struct vt_tty_ctx *ctx, uint32_t client) {
    struct sessions_core *core = owner;
    if (ctx->target.kind != VT_CTX_TARGET_PANE) {
        return 0;
    }
    uint32_t p = ctx->target.id;
    struct sessions_pane *wp = sessions_core_pane(core, p);
    if (wp == nullptr) {
        return 0;
    }
    uint32_t t = wp->tab;
    const struct sessions_client *cl = sessions_core_client(core, client);
    if (cl == nullptr) {
        return 0;
    }
    uint32_t sid;
    const struct sessions_session *session = nullptr;
    if (sessions_client_session(cl, &sid)) {
        session = sessions_core_session(core, sid);
    }

    if (ctx->allow_invisible_panes) {
        return session != nullptr && sessions_session_has(core, sid, t) ? 1 : 0;
    }

    uint32_t current;
    if (session == nullptr || !sessions_session_current_tab(session, &current) || current != t) {
        return 0;
    }
    if (wp->layout_cell == SESSIONS_NO_CELL) {
        return 0;
    }
    if ((wp->flags & SESSIONS_PANE_REDRAW) != 0) {
        return -1;
    }
    if ((sessions_client_flags(cl) & SESSIONS_CLIENT_REDRAWPANES) != 0) {
        // Redraw is already deferred to redraw another pane: redraw this one then too.
        wp->flags |= SESSIONS_PANE_REDRAW | SESSIONS_PANE_REDRAWSCROLLBAR;
        return -1;
    }

    ctx->bigger = sessions_tty_window_offset(core, client, &ctx->wox, &ctx->woy, &ctx->wsx, &ctx->wsy);
    ctx->xoff = wp->xoff;
    ctx->rxoff = wp->xoff;
    ctx->yoff = wp->yoff;
    ctx->ryoff = wp->yoff;
    int32_t at = sessions_status_at_line(core, client);
    uint32_t lines = sessions_status_line_size(core, client);
    if (at == 0) {
        ctx->yoff += lines;
    }
    return 1;
}

// screen_write_initctx's pane half, then tty_write.
static void input_pane_write_tty(void *self, enum vt_tty_cmd cmd, struct vt_tty_ctx *ctx) {
    struct input_pane_write *pw = self;
    ctx->redraw = input_pane_redraw_cb;
    sessions_tty_default_colours(pw->core, pw->pane, &ctx->defaults);
    ctx->target = (struct vt_ctx_target){.kind = VT_CTX_TARGET_PANE, .id = pw->pane};
    ctx->set_client = input_pane_set_client_cb;
    sessions_tty_write(pw->core, cmd, ctx);
}

static void input_pane_write_redraw(void *self) {
    struct input_pane_write *pw = self;
    input_pane_wp(pw->core, pw->pane)->flags |= SESSIONS_PANE_REDRAW;
}

static void input_pane_write_redraw_scrollbar(void *self) {
    struct input_pane_write *pw = self;
    input_pane_wp(pw->core, pw->pane)->flags |= SESSIONS_PANE_REDRAWSCROLLBAR;
}

// The tab's 10 ms offset timer (screen_write_offset_timer), which calls tty_update_window_offset.
static void input_pane_write_cursor_moved(void *self) {
    struct input_pane_write *pw = self;
    sessions_objects_arm(pw->core, SESSIONS_TIMER_TAB_OFFSET, input_pane_wp(pw->core, pw->pane)->tab, 10);
}

static bool input_pane_write_scroll_on_clear(void *self) {
    struct input_pane_write *pw = self;
    return sessions_opts_pane_number(pw->core, pw->pane, STR("scroll-on-clear")) != 0;
}

static bool input_pane_write_alternate_screen(void *self) {
    struct input_pane_write *pw = self;
    return sessions_opts_pane_number(pw->core, pw->pane, STR("alternate-screen")) != 0;
}

static void input_pane_write_alternate_changed(void *self) {
    struct input_pane_write *pw = self;
    uint32_t t = input_pane_wp(pw->core, pw->pane)->tab;
    sessions_layout_fix_panes(pw->core, t, nullptr);
    sessions_server_redraw_window_borders(pw->core, t);
}

// A pane's write target's ops, when its writes reach the terminals.
static const struct vt_write_target_ops input_pane_write_ops = {
    .is_pane = input_pane_write_is_pane,
    .is_active_pane = input_pane_write_is_active_pane,
    .tty = input_pane_write_tty,
    .redraw = input_pane_write_redraw,
    .redraw_scrollbar = input_pane_write_redraw_scrollbar,
    .cursor_moved = input_pane_write_cursor_moved,
    .scroll_on_clear = input_pane_write_scroll_on_clear,
    .alternate_screen = input_pane_write_alternate_screen,
    .alternate_changed = input_pane_write_alternate_changed,
};

// A write target on a screen of the pane's: its own ops when to_tty, none otherwise.
static struct vt_write_target input_pane_write_target(struct input_pane_write *pw, struct vt_screen *s,
                                                            bool to_tty) {
    return (struct vt_write_target){
        .screen = s,
        .ops = to_tty ? &input_pane_write_ops : nullptr,
        .self = pw,
    };
}

// --- The pane's target --------------------------------------------------------------------------

// The parser's target for a pane: the writer on the pane's base screen, and the pane.
struct input_pane_target {
    struct vt_input_writer wr;
    struct input_pane_write pw;
};

static struct sessions_pane *input_pane_target_wp(void *self) {
    struct input_pane_target *pt = self;
    return input_pane_wp(pt->pw.core, pt->pw.pane);
}

static void input_pane_pixel_size(void *self, uint32_t *x, uint32_t *y) {
    struct input_pane_target *pt = self;
    const struct sessions_tab *t = sessions_core_tab(pt->pw.core, input_pane_target_wp(self)->tab);
    *x = t == nullptr ? 0 : t->xpixel;
    *y = t == nullptr ? 0 : t->ypixel;
}

static void input_pane_sixel(void *self, str data, uint32_t p2, int32_t bg) {
    struct input_pane_target *pt = self;
    uint32_t xpixel;
    uint32_t ypixel;
    input_pane_pixel_size(self, &xpixel, &ypixel);
    struct vt_sixel_image si;
    if (vt_sixel_parse(input_pane_target_wp(self)->a, data, p2, xpixel, ypixel, &si)) {
        vt_screen_write_sixel_image(&pt->wr.sw, &pt->wr.h, si, bg);
    }
}

static bool input_pane_kitty(void *self, str data, struct buf *reply) {
    struct input_pane_target *pt = self;
    uint32_t xpixel;
    uint32_t ypixel;
    input_pane_pixel_size(self, &xpixel, &ypixel);
    return vt_image_kitty(&input_pane_target_wp(self)->kitty, &pt->wr.sw, &pt->wr.h, xpixel, ypixel, data,
                                reply);
}

// The windows that show the pane get the text at once, beside what is drawn there: a window or a pane that waits to be
// drawn again is no reason to lose it.
void sessions_input_pane_set_clipboard(struct sessions_core *core, uint32_t pane, str flags, str data) {
    const struct sessions_pane *wp = input_pane_wp(core, pane);
    if (wp->layout_cell == SESSIONS_NO_CELL) {
        return;
    }
    const uint32_t tab = wp->tab;
    struct sessions_id_list clients = {0};
    for (size_t i = 0; i < vt_map_count(&core->clients); i++) {
        const struct sessions_core_client_entry *e = vt_map_at(&core->clients, i);
        uint32_t s;
        const struct sessions_session *session =
            sessions_client_session(e->client, &s) ? sessions_core_session(core, s) : nullptr;
        uint32_t shown;
        if (session != nullptr && sessions_session_current_tab(session, &shown) && shown == tab &&
            (e->client->flags & SESSIONS_CLIENT_SUSPENDED) == 0) {
            sessions_id_list_push(core->a, &clients, e->id);
        }
    }
    for (size_t i = 0; i < clients.len; i++) {
        struct sessions_ttyw w;
        if (sessions_ttyw_get(core, clients.items[i], &w)) {
            sessions_ttyw_set_selection(&w, flags, data);
        }
    }
    sessions_id_list_drop(core->a, &clients);
}

// A pane's OSC 52: sessions_input_pane_set_clipboard, then pane-set-clipboard.
static bool input_pane_set_selection(void *self, str flags, str data) {
    struct input_pane_target *pt = self;
    sessions_input_pane_set_clipboard(pt->pw.core, pt->pw.pane, flags, data);
    sessions_notify_pane(pt->pw.core, "pane-set-clipboard", pt->pw.pane);
    return true;
}

static bool input_pane_is_pane(void *self) {
    (void)self;
    return true;
}

static int64_t input_pane_pane_option(void *self, str name) {
    struct input_pane_target *pt = self;
    return sessions_opts_pane_number(pt->pw.core, pt->pw.pane, name);
}

static int64_t input_pane_global_option(void *self, str name) {
    struct input_pane_target *pt = self;
    return sessions_opts_server_number(pt->pw.core, name);
}

// input_reply's write: to the pane's program, if its terminal is open.
static void input_pane_reply(void *self, str bytes) {
    struct input_pane_target *pt = self;
    if (input_pane_target_wp(self)->pty == nullptr) {
        return;
    }
    // input_send_reply's debug line, which win32-placed-images reads.
    sessions_log_debug("input_send_reply: %.*s", (int)bytes.len, bytes.ptr);
    sessions_pane_write(pt->pw.core, pt->pw.pane, bytes);
}

static void input_pane_bell(void *self) {
    struct input_pane_target *pt = self;
    sessions_alerts_queue(pt->pw.core, input_pane_target_wp(self)->tab, SESSIONS_TAB_BELL);
}

static void input_pane_title_changed(void *self) {
    struct input_pane_target *pt = self;
    uint32_t t = input_pane_target_wp(self)->tab;
    sessions_notify_pane(pt->pw.core, "pane-title-changed", pt->pw.pane);
    sessions_server_redraw_window_borders(pt->pw.core, t);
    sessions_server_status_window(pt->pw.core, t);
}

static void input_pane_path_changed(void *self, bool changed) {
    struct input_pane_target *pt = self;
    if (changed) {
        sessions_restore_set_changed(pt->pw.core);
    }
    uint32_t t = input_pane_target_wp(self)->tab;
    sessions_server_redraw_window_borders(pt->pw.core, t);
    sessions_server_status_window(pt->pw.core, t);
}

// input_exit_rename's tab part.
static void input_pane_rename_tab(void *self, const str *name) {
    struct input_pane_target *pt = self;
    struct sessions_core *core = pt->pw.core;
    uint32_t t = input_pane_target_wp(self)->tab;
    if (name == nullptr) {
        struct sessions_place place = {.kind = SESSIONS_PLACE_TAB, .id = t};
        if (sessions_opts_has_own(core, place, STR("automatic-rename"))) {
            struct error err;
            (void)sessions_options_remove_or_default(core, place, STR("automatic-rename"), nullptr, &err);
        }
        if (sessions_opts_tab_number(core, t, STR("automatic-rename")) == 0) {
            sessions_tab_set_name(core, t, STR(""));
        }
    } else {
        sessions_opts_set_tab_number(core, t, STR("automatic-rename"), 0);
        sessions_tab_set_name(core, t, *name);
    }
    sessions_server_redraw_window_borders(core, t);
    sessions_server_status_window(core, t);
}

static bool input_pane_has_palette(void *self) {
    (void)self;
    return true;
}

static int32_t input_pane_palette_get(void *self, int32_t n) {
    return vt_colour_palette_get(&input_pane_target_wp(self)->palette, n);
}

static bool input_pane_palette_set(void *self, int32_t n, int32_t colour) {
    return vt_colour_palette_set(&input_pane_target_wp(self)->palette, n, colour);
}

static void input_pane_palette_clear(void *self) {
    vt_colour_palette_clear(&input_pane_target_wp(self)->palette);
}

static void input_pane_palette_set_fg(void *self, int32_t colour) {
    input_pane_target_wp(self)->palette.fg = colour;
}

static void input_pane_palette_set_bg(void *self, int32_t colour) {
    input_pane_target_wp(self)->palette.bg = colour;
}

static void input_pane_flags_set(void *self, uint32_t flags) {
    input_pane_target_wp(self)->flags |= flags;
}

static void input_pane_flags_clear(void *self, uint32_t flags) {
    input_pane_target_wp(self)->flags &= ~flags;
}

static enum vt_theme input_pane_theme(void *self) {
    struct input_pane_target *pt = self;
    return sessions_pane_get_theme(pt->pw.core, &pt->pw.pane);
}

static void input_pane_set_last_theme(void *self, enum vt_theme theme) {
    input_pane_target_wp(self)->last_theme = theme;
}

static int32_t input_pane_default_fg(void *self) {
    struct input_pane_target *pt = self;
    struct vt_grid_cell gc;
    sessions_tty_default_colours_now(pt->pw.core, pt->pw.pane, &gc);
    return gc.fg;
}

static int32_t input_pane_pane_fg(void *self) {
    struct input_pane_target *pt = self;
    return sessions_pane_get_fg(pt->pw.core, pt->pw.pane);
}

static int32_t input_pane_pane_bg(void *self) {
    struct input_pane_target *pt = self;
    return sessions_pane_get_bg(pt->pw.core, pt->pw.pane);
}

static void input_pane_paste_add(void *self, str data) {
    struct input_pane_target *pt = self;
    sessions_paste_add(pt->pw.core, data);
}

static bool input_pane_paste_top(void *self, struct buf *out) {
    struct input_pane_target *pt = self;
    const struct sessions_paste_buffer *pb = sessions_paste_top(pt->pw.core->buffers);
    if (pb == nullptr) {
        return false;
    }
    buf_put(out, buf_str(&pb->data));
    return true;
}

// EVENT_PANE_MESSAGE: true once a listener takes it.
static bool input_pane_message(void *self, str data) {
    struct input_pane_target *pt = self;
    struct sessions_core *core = pt->pw.core;
    for (size_t i = 0; i < core->registry->pane_messages.len; i++) {
        if (core->registry->pane_messages.items[i](core, pt->pw.pane, data)) {
            return true;
        }
    }
    return false;
}

static str input_pane_version(void *self) {
    (void)self;
    return sessions_version();
}

// input_add_request's choice: of the attached clients whose session has the pane's tab and whose
// terminal has started, the most recently active (the first of equals).
static bool input_pane_request_client(void *self, uint32_t *client) {
    struct input_pane_target *pt = self;
    const struct sessions_core *core = pt->pw.core;
    uint32_t t = input_pane_target_wp(self)->tab;
    bool found = false;
    int64_t best = 0;
    for (size_t i = 0; i < vt_map_count(&core->clients); i++) {
        const struct sessions_core_client_entry *e = vt_map_at(&core->clients, i);
        const struct sessions_client *c = e->client;
        if ((sessions_client_flags(c) & SESSIONS_CLIENT_UNATTACHEDFLAGS) != 0) {
            continue;
        }
        uint32_t sid;
        if (!sessions_client_session(c, &sid) || sessions_core_session(core, sid) == nullptr) {
            continue;
        }
        if (!sessions_session_has(core, sid, t)) {
            continue;
        }
        if (!sessions_client_tty_started(c)) {
            continue;
        }
        int64_t activity = sessions_client_sort_key(c).activity;
        if (!found || activity > best) {
            found = true;
            best = activity;
            *client = e->id;
        }
    }
    return found;
}

// A window client's palette, -1 for unknown: stated difference until the window's backend answers.
static bool input_pane_client_palette(void *self, uint32_t client, int32_t index, int32_t *colour) {
    (void)self;
    (void)client;
    (void)index;
    (void)colour;
    return false;
}

// A window has no terminal to ask a palette colour of: the request waits out its time unanswered.
static void input_pane_client_query_palette(void *self, uint32_t client, int32_t index) {
    (void)self;
    (void)client;
    (void)index;
}

static void input_pane_client_query_clipboard(void *self, uint32_t client) {
    struct input_pane_target *pt = self;
    sessions_tty_query_clipboard(pt->pw.core, client);
}

static uint64_t input_pane_now_ms(void *self) {
    (void)self;
    return platform_timer_ms();
}

static const struct vt_input_target_ops input_pane_target_ops = {
    .sixel = input_pane_sixel,
    .kitty = input_pane_kitty,
    .set_selection = input_pane_set_selection,
    .is_pane = input_pane_is_pane,
    .pane_option = input_pane_pane_option,
    .global_option = input_pane_global_option,
    .reply = input_pane_reply,
    .bell = input_pane_bell,
    .title_changed = input_pane_title_changed,
    .path_changed = input_pane_path_changed,
    .rename_tab = input_pane_rename_tab,
    .has_palette = input_pane_has_palette,
    .palette_get = input_pane_palette_get,
    .palette_set = input_pane_palette_set,
    .palette_clear = input_pane_palette_clear,
    .palette_set_fg = input_pane_palette_set_fg,
    .palette_set_bg = input_pane_palette_set_bg,
    .pane_flags_set = input_pane_flags_set,
    .pane_flags_clear = input_pane_flags_clear,
    .theme = input_pane_theme,
    .set_last_theme = input_pane_set_last_theme,
    .pixel_size = input_pane_pixel_size,
    .default_fg = input_pane_default_fg,
    .pane_fg = input_pane_pane_fg,
    .pane_bg = input_pane_pane_bg,
    .paste_add = input_pane_paste_add,
    .paste_top = input_pane_paste_top,
    .pane_message = input_pane_message,
    .version = input_pane_version,
    .request_client = input_pane_request_client,
    .client_palette = input_pane_client_palette,
    .client_query_palette = input_pane_client_query_palette,
    .client_query_clipboard = input_pane_client_query_clipboard,
    .now_ms = input_pane_now_ms,
};

// --- The pane's parser --------------------------------------------------------------------------

// What runs with a pane's parser and its target.
enum input_pane_job : uint8_t {
    INPUT_PANE_JOB_PARSE,
    INPUT_PANE_JOB_RESET,
    INPUT_PANE_JOB_TIMER,
    INPUT_PANE_JOB_ANSWER,
};

struct input_pane_args {
    enum input_pane_job job;
    str data;
    bool clear;
    uint64_t seq;
    const struct vt_input_reply *reply;
};

// What a pane's parser still waits on is looked at again when it is due. One that ends sooner leaves its
// timer to fire on nothing.
static void input_pane_arm(struct sessions_core *core, uint32_t pane, const struct vt_input_parser *ictx) {
    uint64_t due;
    if (vt_input_deadline(ictx, &due)) {
        uint64_t now = platform_timer_ms();
        sessions_objects_arm(core, SESSIONS_TIMER_PANE_INPUT, pane, due > now ? due - now : 0);
    }
}

// Runs a job with the pane's parser and its target, the parser put back after (unless the pane
// went meanwhile, when it is freed). Nothing when the pane or its parser is gone.
static void input_pane_with(struct sessions_core *core, uint32_t pane, bool to_tty,
                            const struct input_pane_args *args) {
    struct sessions_pane *wp = sessions_core_pane(core, pane);
    if (wp == nullptr || wp->input == nullptr) {
        return;
    }
    struct vt_input_parser *ictx = wp->input;
    struct allocator *a = wp->a;
    wp->input = nullptr;

    struct input_pane_target pt = {.pw = {.core = core, .pane = pane}};
    pt.wr.h = input_pane_write_target(&pt.pw, &wp->base, to_tty);
    vt_screen_write_start(&pt.wr.sw, &pt.wr.h);
    struct vt_input_target t = {
        .screen_ops = &vt_input_writer_ops,
        .screen = &pt.wr,
        .ops = &input_pane_target_ops,
        .self = &pt,
    };

    switch (args->job) {
    case INPUT_PANE_JOB_PARSE:
        vt_input_parse_into(ictx, &t, args->data);
        break;
    case INPUT_PANE_JOB_RESET:
        vt_input_reset(ictx, &t, args->clear);
        break;
    case INPUT_PANE_JOB_TIMER:
        vt_input_timer(ictx, &t);
        break;
    case INPUT_PANE_JOB_ANSWER:
        vt_input_answer(ictx, &t, args->seq, args->reply);
        break;
    }

    vt_screen_write_stop(&pt.wr.sw, &pt.wr.h);
    wp = sessions_core_pane(core, pane);
    if (wp == nullptr) {
        sessions_input_parser_free(a, ictx);
        return;
    }
    wp->input = ictx;
    input_pane_arm(core, pane, ictx);
}

// Whether the pane's own writes reach the terminals: no mode and no held picture over it.
static bool input_pane_shows_base(const struct sessions_core *core, uint32_t pane) {
    const struct sessions_pane *wp = sessions_core_pane(core, pane);
    return wp != nullptr && wp->nmodes == 0 && wp->held == nullptr;
}

struct vt_input_parser *sessions_input_parser_new(struct sessions_core *core, uint32_t pane) {
    const struct sessions_pane *wp = sessions_core_pane(core, pane);
    struct allocator *a = wp != nullptr ? wp->a : core->a;
    struct vt_input_parser *p = ALLOC(a, struct vt_input_parser, 1);
    vt_input_parser_init(p, a);
    return p;
}

void sessions_input_parser_free(struct allocator *a, struct vt_input_parser *parser) {
    if (parser == nullptr) {
        return;
    }
    vt_input_parser_drop(parser);
    ALLOC_DROP(a, parser, 1);
}

void sessions_input_parse(struct sessions_core *core, uint32_t pane, str data) {
    if (data.len == 0) {
        return;
    }
    struct sessions_pane *wp = sessions_core_pane(core, pane);
    if (wp == nullptr) {
        return;
    }
    sessions_tab_update_activity(core, wp->tab);
    wp = sessions_core_pane(core, pane);
    if (wp == nullptr) {
        return;
    }
    wp->flags |= SESSIONS_PANE_CHANGED;
    // Flag new input while in a mode.
    if (wp->nmodes != 0) {
        wp->flags |= SESSIONS_PANE_UNSEENCHANGES;
    }
    // No pane for the writer while a mode or a held picture shows: the terminals aren't drawn.
    bool to_tty = input_pane_shows_base(core, pane);
    input_pane_with(core, pane, to_tty, &(struct input_pane_args){.job = INPUT_PANE_JOB_PARSE, .data = data});
    sessions_pane_release_drawn(core, pane);
    sessions_new_tab_draw_check(core, pane);
}

void sessions_input_pane_draw(struct sessions_core *core, uint32_t pane, const struct lang_draw *draw) {
    struct sessions_pane *wp = sessions_core_pane(core, pane);
    if (wp == nullptr) {
        return;
    }
    sessions_tab_update_activity(core, wp->tab);
    wp = sessions_core_pane(core, pane);
    if (wp == nullptr) {
        return;
    }
    wp->flags |= SESSIONS_PANE_CHANGED;
    if (wp->nmodes != 0) {
        wp->flags |= SESSIONS_PANE_UNSEENCHANGES;
    }
    bool to_tty = input_pane_shows_base(core, pane);
    struct input_pane_write pw = {.core = core, .pane = pane};
    struct vt_write_target h = input_pane_write_target(&pw, &wp->base, to_tty);
    struct vt_screen_write sw;
    vt_screen_write_start(&sw, &h);
    sessions_typed_draw(&sw, &h, draw, sessions_native_place, wp);
    vt_screen_write_stop(&sw, &h);
    sessions_menus_under(core, pane);
    sessions_pane_release_drawn(core, pane);
    sessions_new_tab_draw_check(core, pane);
}

void sessions_input_pane_drop_image(struct sessions_core *core, uint32_t pane, uint32_t id) {
    struct sessions_pane *wp = sessions_core_pane(core, pane);
    if (wp == nullptr) {
        return;
    }
    bool to_tty = input_pane_shows_base(core, pane);
    struct input_pane_write pw = {.core = core, .pane = pane};
    struct vt_write_target h = input_pane_write_target(&pw, &wp->base, to_tty);
    struct vt_screen_write sw;
    vt_screen_write_start(&sw, &h);
    vt_screen_write_delete_images(&sw, &h, false, id);
    vt_screen_write_stop(&sw, &h);
}

void sessions_input_pane_title(struct sessions_core *core, uint32_t pane, str title) {
    struct sessions_pane *wp = sessions_core_pane(core, pane);
    if (wp == nullptr || !vt_screen_set_title(&wp->base, title)) {
        return;
    }
    wp->flags |= SESSIONS_PANE_CHANGED; // the tab's name may be the title: a native pane's comes with nothing drawn
    uint32_t t = wp->tab;
    sessions_notify_pane(core, "pane-title-changed", pane);
    sessions_server_redraw_window_borders(core, t);
    sessions_server_status_window(core, t);
}

void sessions_input_pane_folder(struct sessions_core *core, uint32_t pane, str folder) {
    struct sessions_pane *wp = sessions_core_pane(core, pane);
    if (wp == nullptr) {
        return;
    }
    vt_screen_set_path(&wp->base, folder);
    sessions_restore_set_changed(core);
    sessions_server_redraw_window_borders(core, wp->tab);
    sessions_server_status_window(core, wp->tab);
}

void sessions_input_reset_pane(struct sessions_core *core, uint32_t pane, bool clear) {
    bool to_tty = input_pane_shows_base(core, pane);
    input_pane_with(core, pane, to_tty, &(struct input_pane_args){.job = INPUT_PANE_JOB_RESET, .clear = clear});
}

void sessions_input_pane_timer(struct sessions_core *core, uint32_t pane) {
    bool to_tty = input_pane_shows_base(core, pane);
    input_pane_with(core, pane, to_tty, &(struct input_pane_args){.job = INPUT_PANE_JOB_TIMER});
}

void sessions_input_pane_restored(struct sessions_core *core, uint32_t pane) {
    struct vt_input_parser *ictx = sessions_core_pane(core, pane)->input;
    vt_input_handover_open(ictx, platform_timer_ms());
    input_pane_arm(core, pane, ictx);
}

bool sessions_input_client_has_requests(const struct sessions_core *core, uint32_t client) {
    for (size_t i = 0; i < vt_map_count(&core->panes); i++) {
        const struct sessions_core_pane_entry *e = vt_map_at(&core->panes, i);
        if (e->pane->input != nullptr && vt_input_has_client_requests(e->pane->input, client)) {
            return true;
        }
    }
    return false;
}

// The panes with parsers, in the panes' order, and their parsers (into arrays from core->a, n
// long).
static size_t input_pane_parsers(const struct sessions_core *core, uint32_t **panes,
                                 struct vt_input_parser ***parsers) {
    size_t total = vt_map_count(&core->panes);
    size_t n = 0;
    for (size_t i = 0; i < total; i++) {
        const struct sessions_core_pane_entry *e = vt_map_at(&core->panes, i);
        if (e->pane->input != nullptr) {
            n++;
        }
    }
    *panes = nullptr;
    *parsers = nullptr;
    if (n == 0) {
        return 0;
    }
    *panes = ALLOC(core->a, uint32_t, n);
    *parsers = ALLOC(core->a, struct vt_input_parser *, n);
    size_t k = 0;
    for (size_t i = 0; i < total; i++) {
        const struct sessions_core_pane_entry *e = vt_map_at(&core->panes, i);
        if (e->pane->input != nullptr) {
            (*panes)[k] = e->id;
            (*parsers)[k] = e->pane->input;
            k++;
        }
    }
    return n;
}

void sessions_input_cancel_requests(struct sessions_core *core, uint32_t client) {
    uint32_t *panes;
    struct vt_input_parser **parsers;
    size_t n = input_pane_parsers(core, &panes, &parsers);
    if (n == 0) {
        return;
    }
    vt_input_request_cancel(parsers, n, client);
    ALLOC_DROP(core->a, panes, n);
    ALLOC_DROP(core->a, parsers, n);
}

void sessions_input_pane_request_reply(struct sessions_core *core, uint32_t client,
                                       const struct vt_input_reply *reply) {
    uint32_t *panes;
    struct vt_input_parser **parsers;
    size_t n = input_pane_parsers(core, &panes, &parsers);
    if (n == 0) {
        return;
    }
    size_t i;
    uint64_t seq;
    bool found = vt_input_request_reply(parsers, n, client, reply, &i, &seq);
    uint32_t pane = found ? panes[i] : 0;
    ALLOC_DROP(core->a, panes, n);
    ALLOC_DROP(core->a, parsers, n);
    if (!found) {
        return;
    }
    bool to_tty = input_pane_shows_base(core, pane);
    input_pane_with(core, pane, to_tty,
                    &(struct input_pane_args){.job = INPUT_PANE_JOB_ANSWER, .seq = seq, .reply = reply});
}

// The key encoding's view of the world: the server's options, and a Unicode key's bytes.
static int64_t input_pane_key_global_option(void *self, str name) {
    return sessions_opts_server_number(self, name);
}

static void input_pane_key_unicode_bytes(void *self, uint32_t uc, struct buf *out) {
    (void)self;
    struct vt_utf8_data ud = vt_utf8_to_data(uc);
    buf_put(out, vt_utf8_bytes(&ud));
}

STATUS enum status sessions_input_key_pane(struct sessions_core *core, uint32_t pane, platform_key_code key,
                                           const struct sessions_mouse *mouse) {
    const struct sessions_pane *wp = sessions_core_pane(core, pane);
    if (wp == nullptr) {
        return status_ok;
    }
    uint32_t mode = wp->nmodes != 0 ? sessions_mode_screen(wp->modes[0])->mode : wp->base.mode;

    struct buf out;
    buf_init(&out, core->a);
    enum status r = status_ok;
    if (platform_key_is_mouse(key)) {
        if (mouse == nullptr || !mouse->has_pane || mouse->pane != pane) {
            buf_drop(&out);
            return status_ok;
        }
        uint32_t x = 0;
        uint32_t y = 0;
        bool at = sessions_mouse_at(core, pane, mouse, false, &x, &y);
        bool visible = at && sessions_pane_visible(core, pane);
        if (!sessions_input_key_mouse(mode, mouse, at, x, y, visible, &out)) {
            buf_drop(&out);
            return status_ok;
        }
        // A native pane's program gets the click its mouse mode asked for typed, not the bytes.
        if (wp->native) {
            buf_drop(&out);
            sessions_native_mouse(core, pane, mouse, x, y);
            return status_ok;
        }
    } else if (wp->native) {
        sessions_native_key(core, pane, key);
    } else {
        struct vt_input_key_env env = {
            .global_option = input_pane_key_global_option,
            .unicode_bytes = input_pane_key_unicode_bytes,
            .self = core,
        };
        r = vt_input_key(mode, &env, &out, key);
    }
    if (out.len != 0) {
        sessions_pane_write(core, pane, buf_str(&out));
    }
    buf_drop(&out);
    return r;
}

void sessions_input_pane_puts_bottom(struct sessions_core *core, uint32_t pane, str text) {
    struct sessions_pane *wp = sessions_core_pane(core, pane);
    if (wp == nullptr) {
        return;
    }
    uint32_t sy = wp->base.grid.sy;
    // Its terminals see it only while nothing (a mode, a held picture) is over it.
    bool to_tty = wp->nmodes == 0 && wp->held == nullptr;
    struct input_pane_write pw = {.core = core, .pane = pane};
    struct vt_write_target h = input_pane_write_target(&pw, &wp->base, to_tty);
    struct vt_screen_write sw;
    vt_screen_write_start(&sw, &h);
    vt_screen_write_cursor_move(&sw, &h, 0, (int32_t)sy - 1, false);
    vt_screen_write_puts(&sw, &h, &vt_grid_default_cell, text);
    vt_screen_write_stop(&sw, &h);
}

// Row y for the dead message, or the last row scrolled up one when y is past it.
static void input_pane_dead_row(struct vt_screen_write *sw, struct vt_write_target *h, uint32_t y,
                                uint32_t sy) {
    if (y < sy) {
        vt_screen_write_cursor_move(sw, h, 0, (int32_t)y, false);
    } else {
        vt_screen_write_cursor_move(sw, h, 0, (int32_t)sy - 1, false);
        vt_screen_write_linefeed(sw, h, true, 8);
    }
}

void sessions_input_pane_draw_dead(struct sessions_core *core, uint32_t pane, str text, const str *then) {
    struct sessions_pane *wp = sessions_core_pane(core, pane);
    if (wp == nullptr) {
        return;
    }
    uint32_t sx = wp->base.grid.sx;
    uint32_t sy = wp->base.grid.sy;
    uint32_t hsize = wp->base.grid.hsize;
    uint32_t *lengths = ALLOC_ZEROED(core->a, uint32_t, sy == 0 ? 1 : sy);
    for (uint32_t i = 0; i < sy; i++) {
        lengths[i] = vt_grid_line_length(&wp->base.grid, hsize + i);
    }
    uint32_t y = sessions_server_dead_line(lengths, sy);
    ALLOC_DROP(core->a, lengths, sy == 0 ? 1 : sy);
    bool to_tty = wp->nmodes == 0 && wp->held == nullptr;
    struct input_pane_write pw = {.core = core, .pane = pane};
    struct vt_write_target h = input_pane_write_target(&pw, &wp->base, to_tty);
    struct vt_screen_write sw;
    vt_screen_write_start(&sw, &h);
    vt_screen_write_scroll_region(&sw, &h, 0, sy - 1);
    input_pane_dead_row(&sw, &h, y, sy);
    sessions_format_draw_text(core->a, &sw, &h, &vt_grid_default_cell, sx, text, nullptr);
    if (then != nullptr) {
        input_pane_dead_row(&sw, &h, y + 1, sy);
        sessions_format_draw_text(core->a, &sw, &h, &vt_grid_default_cell, sx, *then, nullptr);
    }
    vt_screen_write_stop(&sw, &h);
}
