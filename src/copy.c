// Copy mode and view mode (window-copy.c; the Rust's ui/copy/mod.rs, shim.rs and upgrade.rs): the
// mode's data, starting and ending it, what other areas call, and the hand-over.
//
// From tmux's window-copy.c:
// Copyright (c) 2007 Nicholas Marriott <nicholas.marriott@gmail.com>
// ISC licence: see COPYING.
#include "sessions/copy.h"

#include <stdarg.h>

#include "sessions/command.h"
#include "sessions/core.h"
#include "sessions/format.h"
#include "vt/hyperlinks.h"
#include "sessions/input.h"
#include "sessions/objects.h"
#include "sessions/options.h"
#include "sessions/pane.h"
#include "vt/screen_write.h"
#include "sessions/server.h"
#include "sessions/session.h"
#include "sessions/status.h"
#include "sessions/tab.h"
#include "sessions/typed.h"
#include "vt/wire.h"

static const struct sessions_mode_ops copy_mode_ops;
static const struct sessions_mode_ops copy_view_mode_ops;

// --- Options -------------------------------------------------------------------------------------

int64_t sessions_copy_tab_number(const struct sessions_core *core, uint32_t pane, str name) {
    const struct sessions_pane *p = sessions_core_pane(core, pane);
    if (p == nullptr) {
        return sessions_options_get_number(core, (struct sessions_place){.kind = SESSIONS_PLACE_GLOBAL_TAB}, name);
    }
    return sessions_options_get_number(core, (struct sessions_place){.kind = SESSIONS_PLACE_TAB, .id = p->tab}, name);
}

enum sessions_mode_keys sessions_copy_mode_keys(const struct sessions_core *core, uint32_t pane) {
    return sessions_copy_tab_number(core, pane, STR("mode-keys")) == 1 ? SESSIONS_MODE_KEYS_VI
                                                                        : SESSIONS_MODE_KEYS_EMACS;
}

str sessions_copy_word_separators(const struct sessions_core *core, const uint32_t *session) {
    struct sessions_place place = {.kind = SESSIONS_PLACE_GLOBAL_SESSION};
    if (session != nullptr && sessions_core_session(core, *session) != nullptr) {
        place = (struct sessions_place){.kind = SESSIONS_PLACE_SESSION, .id = *session};
    }
    return sessions_options_get_string(core, place, STR("word-separators"));
}

// --- The mode's data -----------------------------------------------------------------------------

uint32_t sessions_copy_hsize(const struct sessions_copy_mode *c) {
    return c->backing.grid.hsize;
}

uint32_t sessions_copy_sx(const struct sessions_copy_mode *c) {
    return c->screen.grid.sx;
}

uint32_t sessions_copy_sy(const struct sessions_copy_mode *c) {
    return c->screen.grid.sy;
}

uint32_t sessions_copy_cursor_line(const struct sessions_copy_mode *c) {
    return sessions_copy_hsize(c) + c->cy - c->oy;
}

uint32_t sessions_copy_find_length(const struct sessions_copy_mode *c, uint32_t py) {
    return vt_grid_line_length(&c->backing.grid, py);
}

bool sessions_copy_in_set(const struct sessions_copy_mode *c, uint32_t px, uint32_t py, str set) {
    return vt_grid_in_set(&c->backing.grid, px, py, set) != 0;
}

void sessions_copy_set_searchstr(struct sessions_copy_mode *c, str s) {
    buf_clear(&c->searchstr);
    buf_put(&c->searchstr, s);
    c->has_searchstr = true;
}

// A copy of a screen for copy mode to keep (window_copy_clone_screen): every line, history kept on,
// sized to hint_sx by hint_sy with its cursor's place kept through the reflow. With trim, empty
// lines at the bottom are left out. With cursor, *cx and *cy are where the source's cursor is in
// the copy (absolute).
static void copy_clone_screen(struct allocator *a, const struct vt_screen *src, uint32_t hint_sx,
                              uint32_t hint_sy, bool cursor, bool trim, struct vt_screen *dst, uint32_t *cx,
                              uint32_t *cy) {
    uint32_t hsize = src->grid.hsize;
    uint32_t sy = hsize + src->grid.sy;
    if (trim) {
        while (sy > hsize) {
            const struct vt_grid_line *gl = vt_grid_peek_line(&src->grid, sy - 1);
            if (gl == nullptr || gl->cellused != 0) {
                break;
            }
            sy--;
        }
    }
    sessions_log_debug("window_copy_clone_screen: target screen is %ux%u, source %ux%u", src->grid.sx, sy, hint_sx,
                       hsize + src->grid.sy);
    vt_screen_init(dst, a, src->grid.sx, sy, src->grid.hlimit);
    // History on, so resizing deletes no lines.
    dst->grid.flags |= VT_GRID_HISTORY;
    vt_grid_adjust_lines(&dst->grid, sy);
    vt_grid_duplicate_lines(&dst->grid, 0, &src->grid, 0, sy);
    dst->grid.sy = sy - hsize;
    dst->grid.hsize = hsize;
    dst->grid.hscrolled = src->grid.hscrolled;
    if (src->cy > dst->grid.sy - 1) {
        dst->cx = 0;
        dst->cy = dst->grid.sy - 1;
    } else {
        dst->cx = src->cx;
        dst->cy = src->cy;
    }

    bool reflow = false;
    if (cursor) {
        *cx = dst->cx;
        *cy = dst->grid.hsize + dst->cy;
        reflow = hint_sx != dst->grid.sx;
    }
    uint32_t wx = 0;
    uint32_t wy = 0;
    if (reflow) {
        vt_grid_wrap_position(&dst->grid, *cx, *cy, &wx, &wy);
    }
    vt_screen_resize_cursor(dst, hint_sx, hint_sy, true, false, false);
    if (reflow) {
        vt_grid_unwrap_position(&dst->grid, cx, cy, wx, wy);
    }
}

// The fields every start shares (window_copy_common_init); takes backing.
static struct sessions_copy_mode *copy_common(const struct sessions_core *core, enum sessions_copy_kind kind,
                                              uint32_t pane, uint32_t source, const struct vt_screen *backing) {
    struct allocator *a = core->a;
    struct sessions_copy_mode *c = ALLOC_ZEROED(a, struct sessions_copy_mode, 1);
    c->a = a;
    const struct sessions_pane *p = sessions_core_pane(core, pane);
    uint32_t sx = p != nullptr ? p->base.grid.sx : backing->grid.sx;
    uint32_t sy = p != nullptr ? p->base.grid.sy : backing->grid.sy;
    vt_screen_init(&c->screen, a, sx, sy, 0);
    // screen_set_default_cursor(s, global_w_options).
    struct sessions_place gt = {.kind = SESSIONS_PLACE_GLOBAL_TAB};
    int64_t colour = sessions_options_get_number(core, gt, STR("cursor-colour"));
    int64_t style = sessions_options_get_number(core, gt, STR("cursor-style"));
    vt_screen_set_default_cursor(&c->screen, (int32_t)colour, (uint32_t)style);
    c->backing = *backing;
    buf_init(&c->separators, a);
    buf_init(&c->searchstr, a);
    buf_init(&c->pane_search, a);

    c->kind = kind;
    c->pane = pane;
    c->source = source;
    c->prefix = 1;
    c->viewmode = kind == SESSIONS_COPY_KIND_VIEW;
    c->cursordrag = SESSIONS_COPY_DRAG_NONE;
    c->modekeys = sessions_copy_mode_keys(core, pane);
    c->lineflag = SESSIONS_COPY_LINE_NONE;
    c->selflag = SESSIONS_COPY_SEL_CHAR;
    c->searchtype = SESSIONS_COPY_SEARCH_OFF;
    if (p != nullptr && p->has_searchstr) {
        c->has_pane_search = true;
        buf_put(&c->pane_search, buf_str(&p->searchstr));
        c->pane_search_regex = p->searchregex;
        c->searchtype = SESSIONS_COPY_SEARCH_UP;
        c->searchregex = p->searchregex;
        sessions_copy_set_searchstr(c, buf_str(&p->searchstr));
    }
    c->searchall = true;
    c->searchx = -1;
    c->searchy = -1;
    c->searcho = -1;
    c->jumptype = SESSIONS_COPY_JUMP_OFF;
    c->keys = c->modekeys;
    c->wrap_search = true;
    c->dirty = true;
    return c;
}

struct sessions_copy_mode *sessions_copy_init_copy(const struct sessions_core *core, uint32_t pane, uint32_t source,
                                                   bool scroll_exit, bool hide_position) {
    const struct sessions_pane *p = sessions_core_pane(core, pane);
    uint32_t base_sx = p != nullptr ? p->base.grid.sx : 80;
    uint32_t base_sy = p != nullptr ? p->base.grid.sy : 24;
    const struct sessions_pane *swp = sessions_core_pane(core, source);
    struct vt_screen backing;
    uint32_t cx = 0;
    uint32_t cy = 0;
    if (swp != nullptr) {
        copy_clone_screen(core->a, &swp->base, base_sx, base_sy, true, source != pane, &backing, &cx, &cy);
    } else {
        vt_screen_init(&backing, core->a, base_sx, base_sy, 0);
    }
    struct sessions_copy_mode *c = copy_common(core, SESSIONS_COPY_KIND_COPY, pane, source, &backing);
    c->cx = cx;
    uint32_t hsize = sessions_copy_hsize(c);
    if (cy < hsize) {
        c->cy = 0;
        c->oy = hsize - cy;
    } else {
        c->cy = cy - hsize;
        c->oy = 0;
    }
    c->scroll_exit = scroll_exit;
    c->hide_position = hide_position;
    if (swp != nullptr && swp->base.hyperlinks != nullptr) {
        if (c->screen.hyperlinks != nullptr) {
            vt_hyperlinks_drop(c->screen.hyperlinks);
        }
        c->screen.hyperlinks = vt_hyperlinks_share(swp->base.hyperlinks);
    }
    c->mx = c->cx;
    c->my = hsize + c->cy - c->oy;
    c->showmark = false;
    // The view drawn now, as window_copy_init writes it.
    sessions_copy_render(c, core);
    return c;
}

struct sessions_copy_mode *sessions_copy_init_view(const struct sessions_core *core, uint32_t pane) {
    const struct sessions_pane *p = sessions_core_pane(core, pane);
    uint32_t sx = p != nullptr ? p->base.grid.sx : 80;
    uint32_t sy = p != nullptr ? p->base.grid.sy : 24;
    struct vt_screen backing;
    vt_screen_init(&backing, core->a, sx, sy, UINT32_MAX);
    struct sessions_copy_mode *c = copy_common(core, SESSIONS_COPY_KIND_VIEW, pane, pane, &backing);
    c->mx = c->cx;
    c->my = sessions_copy_hsize(c) + c->cy - c->oy;
    c->showmark = false;
    // tmux wrote nothing until the first line came: an empty view.
    c->dirty = false;
    return c;
}

void sessions_copy_free(struct sessions_copy_mode *c) {
    struct allocator *a = c->a;
    vt_screen_drop(&c->screen);
    vt_screen_drop(&c->backing);
    buf_drop(&c->separators);
    buf_drop(&c->searchstr);
    buf_drop(&c->pane_search);
    if (c->searchmark != nullptr) {
        ALLOC_DROP(a, c->searchmark, c->nsearchmark);
    }
    ALLOC_DROP(a, c, 1);
}

// Reads the options a command acts on, as they are now.
static void copy_refresh_options(struct sessions_copy_mode *c, const struct sessions_core *core) {
    c->keys = sessions_copy_mode_keys(core, c->pane);
    c->wrap_search = sessions_copy_tab_number(core, c->pane, STR("wrap-search")) != 0;
}

// The pane's search string follows the mode's last search (wp->searchstr).
static void copy_write_back_search(const struct sessions_copy_mode *c, struct sessions_core *core) {
    struct sessions_pane *p = sessions_core_pane(core, c->pane);
    if (p == nullptr) {
        return;
    }
    if (c->has_pane_search) {
        buf_clear(&p->searchstr);
        buf_put(&p->searchstr, buf_str(&c->pane_search));
        p->has_searchstr = true;
        p->searchregex = c->pane_search_regex;
    } else {
        buf_clear(&p->searchstr);
        p->has_searchstr = false;
    }
}

// After a size change: no selection or marks, the view written again, the marks found again
// (window_copy_size_changed).
void sessions_copy_size_changed(struct sessions_copy_mode *c) {
    bool search = c->searchmark != nullptr;
    sessions_copy_clear_selection(c);
    sessions_copy_clear_marks(c);
    c->dirty = true;
    if (search && !c->timeout) {
        sessions_copy_search_marks(c, nullptr, c->searchregex, false);
    }
    c->searchx = (int32_t)c->cx;
    c->searchy = (int32_t)c->cy;
    c->searcho = (int32_t)c->oy;
}

// The pane changed size (window_copy_resize): the view takes the new size, the backing reflows to
// its width, the cursor keeps its place in the text.
static void copy_resize_to(struct sessions_copy_mode *c, uint32_t sx, uint32_t sy) {
    vt_screen_resize(&c->screen, sx, sy, false);
    uint32_t cx = c->cx;
    uint32_t cy = c->backing.grid.hsize + c->cy - c->oy;
    bool reflow = c->backing.grid.sx != sx;
    uint32_t wx = 0;
    uint32_t wy = 0;
    if (reflow) {
        vt_grid_wrap_position(&c->backing.grid, cx, cy, &wx, &wy);
    }
    vt_screen_resize_cursor(&c->backing, sx, sy, true, false, false);
    if (reflow) {
        vt_grid_unwrap_position(&c->backing.grid, &cx, &cy, wx, wy);
    }
    c->cx = cx;
    uint32_t hsize = c->backing.grid.hsize;
    if (cy < hsize) {
        c->cy = 0;
        c->oy = hsize - cy;
    } else {
        c->cy = cy - hsize;
        c->oy = 0;
    }
    sessions_copy_size_changed(c);
    c->dirty = true;
}

void sessions_copy_refresh_from(struct sessions_copy_mode *c, const struct sessions_core *core) {
    const struct sessions_pane *swp = sessions_core_pane(core, c->source);
    if (swp == nullptr) {
        return;
    }
    struct vt_screen backing;
    uint32_t cx;
    uint32_t cy;
    copy_clone_screen(c->a, &swp->base, sessions_copy_sx(c), sessions_copy_sy(c), false, c->source != c->pane,
                      &backing, &cx, &cy);
    vt_screen_drop(&c->backing);
    c->backing = backing;
    if (c->oy > sessions_copy_hsize(c)) {
        c->cy = 0;
        c->oy = sessions_copy_hsize(c);
    }
    sessions_copy_size_changed(c);
}

// --- View mode's writing -------------------------------------------------------------------------

// input.c's context with wp NULL over view mode's backing (screen_write_start_callback with no
// callback): what reaches a pane, a palette or a client is nobody's here.
static void copy_view_sixel(void *self, str data, uint32_t p2, int32_t bg) {
    // A sixel image is placed at a pane's tab's cell size: with no pane, none.
    (void)self;
    (void)data;
    (void)p2;
    (void)bg;
}

static bool copy_view_kitty(void *self, str data, struct buf *reply) {
    (void)self;
    (void)data;
    (void)reply;
    return false;
}

static bool copy_view_set_selection(void *self, str flags, str data) {
    (void)self;
    (void)flags;
    (void)data;
    return false;
}

static bool copy_view_false(void *self) {
    (void)self;
    return false;
}

static int64_t copy_view_pane_option(void *self, str name) {
    (void)self;
    (void)name;
    return 0;
}

// The option table's default: the backing has no core to read the global value from.
static int64_t copy_view_global_option(void *self, str name) {
    (void)self;
    for (size_t i = 0; i < sessions_options_builtin_count; i++) {
        if (str_eq(str_from(sessions_options_builtin[i].name), name)) {
            return sessions_options_builtin[i].default_num;
        }
    }
    return 0;
}

static void copy_view_reply(void *self, str bytes) {
    (void)self;
    (void)bytes;
}

static void copy_view_nothing(void *self) {
    (void)self;
}

static void copy_view_path_changed(void *self, bool changed) {
    (void)self;
    (void)changed;
}

static void copy_view_rename_tab(void *self, const str *name) {
    (void)self;
    (void)name;
}

static int32_t copy_view_palette_get(void *self, int32_t n) {
    (void)self;
    (void)n;
    return -1;
}

static bool copy_view_palette_set(void *self, int32_t n, int32_t colour) {
    (void)self;
    (void)n;
    (void)colour;
    return false;
}

static void copy_view_colour(void *self, int32_t colour) {
    (void)self;
    (void)colour;
}

static void copy_view_flags(void *self, uint32_t flags) {
    (void)self;
    (void)flags;
}

static enum vt_theme copy_view_theme(void *self) {
    (void)self;
    return VT_THEME_UNKNOWN;
}

static void copy_view_set_last_theme(void *self, enum vt_theme theme) {
    (void)self;
    (void)theme;
}

static void copy_view_pixel_size(void *self, uint32_t *x, uint32_t *y) {
    (void)self;
    *x = 0;
    *y = 0;
}

static int32_t copy_view_no_colour(void *self) {
    (void)self;
    return -1;
}

static int32_t copy_view_default_fg(void *self) {
    (void)self;
    return 8;
}

static void copy_view_paste_add(void *self, str data) {
    (void)self;
    (void)data;
}

static bool copy_view_paste_top(void *self, struct buf *out) {
    (void)self;
    (void)out;
    return false;
}

static bool copy_view_pane_message(void *self, str data) {
    (void)self;
    (void)data;
    return false;
}

static str copy_view_version(void *self) {
    (void)self;
    return sessions_version();
}

static bool copy_view_request_client(void *self, uint32_t *client) {
    (void)self;
    (void)client;
    return false;
}

static bool copy_view_client_palette(void *self, uint32_t client, int32_t index, int32_t *colour) {
    (void)self;
    (void)client;
    (void)index;
    (void)colour;
    return false;
}

static void copy_view_client_query_palette(void *self, uint32_t client, int32_t index) {
    (void)self;
    (void)client;
    (void)index;
}

static void copy_view_client_query_clipboard(void *self, uint32_t client) {
    (void)self;
    (void)client;
}

static uint64_t copy_view_now_ms(void *self) {
    (void)self;
    return platform_timer_ms();
}

static const struct vt_input_target_ops copy_view_target_ops = {
    .sixel = copy_view_sixel,
    .kitty = copy_view_kitty,
    .set_selection = copy_view_set_selection,
    .is_pane = copy_view_false,
    .pane_option = copy_view_pane_option,
    .global_option = copy_view_global_option,
    .reply = copy_view_reply,
    .bell = copy_view_nothing,
    .title_changed = copy_view_nothing,
    .path_changed = copy_view_path_changed,
    .rename_tab = copy_view_rename_tab,
    .has_palette = copy_view_false,
    .palette_get = copy_view_palette_get,
    .palette_set = copy_view_palette_set,
    .palette_clear = copy_view_nothing,
    .palette_set_fg = copy_view_colour,
    .palette_set_bg = copy_view_colour,
    .pane_flags_set = copy_view_flags,
    .pane_flags_clear = copy_view_flags,
    .theme = copy_view_theme,
    .set_last_theme = copy_view_set_last_theme,
    .pixel_size = copy_view_pixel_size,
    .fg_control_client = copy_view_no_colour,
    .default_fg = copy_view_default_fg,
    .pane_fg = copy_view_no_colour,
    .pane_bg = copy_view_no_colour,
    .paste_add = copy_view_paste_add,
    .paste_top = copy_view_paste_top,
    .pane_message = copy_view_pane_message,
    .version = copy_view_version,
    .request_client = copy_view_request_client,
    .client_palette = copy_view_client_palette,
    .client_query_palette = copy_view_client_query_palette,
    .client_query_clipboard = copy_view_client_query_clipboard,
    .now_ms = copy_view_now_ms,
};

// View mode's text as a terminal shows it (input_parse_screen): a parser of its own over the
// backing, with no pane, palette or client (input_init(NULL, NULL, NULL, NULL)).
static void copy_input_parse_screen(struct vt_screen *s, str bytes) {
    if (bytes.len == 0) {
        return;
    }
    struct vt_input_writer wr;
    wr.h = (struct vt_write_target){.screen = s, .ops = nullptr, .self = nullptr};
    vt_screen_write_start(&wr.sw, &wr.h);
    struct vt_input_target t = {
        .screen_ops = &vt_input_writer_ops,
        .screen = &wr,
        .ops = &copy_view_target_ops,
        .self = nullptr,
    };
    struct vt_input_parser p;
    vt_input_parser_init(&p, s->a);
    vt_input_parse_into(&p, &t, bytes);
    vt_input_parser_drop(&p);
    vt_screen_write_stop(&wr.sw, &wr.h);
}

// Writes a line of a command's output into view mode (window_copy_vadd): as text, or with parse as
// a terminal would show it (escape sequences and all).
static void copy_add_line(struct sessions_copy_mode *c, str text, bool parse) {
    uint32_t old_hsize = sessions_copy_hsize(c);
    struct vt_write_target h = {.screen = &c->backing, .ops = nullptr, .self = nullptr};
    struct vt_screen_write w;
    if (c->backing_written) {
        // A later line starts on a line of its own (screen_write_carriagereturn and _linefeed).
        vt_screen_write_start(&w, &h);
        vt_screen_write_carriage_return(&w, &h);
        vt_screen_write_linefeed(&w, &h, false, 8);
        vt_screen_write_stop(&w, &h);
    } else {
        c->backing_written = true;
    }
    if (parse) {
        copy_input_parse_screen(&c->backing, text);
    } else {
        vt_screen_write_start(&w, &h);
        vt_screen_write_nputs(&w, &h, 0, &vt_grid_default_cell, text);
        vt_screen_write_stop(&w, &h);
    }
    c->oy += sessions_copy_hsize(c) - old_hsize;
    c->dirty = true;
}

// --- The pane's mode -----------------------------------------------------------------------------

static bool copy_is_ours(const struct sessions_mode *m) {
    return m->ops == &copy_mode_ops || m->ops == &copy_view_mode_ops;
}

const struct sessions_copy_mode *sessions_copy_of(const struct sessions_core *core, uint32_t pane) {
    const struct sessions_pane *p = sessions_core_pane(core, pane);
    if (p == nullptr || p->nmodes == 0 || !copy_is_ours(p->modes[0])) {
        return nullptr;
    }
    return p->modes[0]->data;
}

static struct sessions_copy_mode *copy_of_mut(struct sessions_core *core, uint32_t pane) {
    struct sessions_pane *p = sessions_core_pane(core, pane);
    if (p == nullptr || p->nmodes == 0 || !copy_is_ours(p->modes[0])) {
        return nullptr;
    }
    return p->modes[0]->data;
}

// Before a pane-level call: the pane's copy or view mode with its options read, or nullptr.
static struct sessions_copy_mode *copy_begin(struct sessions_core *core, uint32_t pane) {
    struct sessions_copy_mode *c = copy_of_mut(core, pane);
    if (c != nullptr) {
        copy_refresh_options(c, core);
    }
    return c;
}

// After one: the mode drawn unless it is leaving, the pane's search string written back, and the
// mode reset if leaving. The mode stays in the pane meanwhile.
static void copy_end(struct sessions_core *core, struct sessions_copy_mode *c, bool leave) {
    uint32_t pane = c->pane;
    if (!leave) {
        sessions_copy_flush(c, core);
    }
    copy_write_back_search(c, core);
    if (leave) {
        sessions_pane_reset_mode(core, pane);
    }
}

bool sessions_copy_call(struct sessions_core *core, uint32_t pane, const struct sessions_copy_command *command,
                        const struct sessions_mode_command *cmd) {
    struct sessions_copy_mode *c = copy_begin(core, pane);
    if (c == nullptr) {
        return false;
    }
    if (sessions_copy_run_command(c, core, command, cmd) == SESSIONS_COPY_CANCEL) {
        sessions_pane_reset_mode(core, pane);
        return true;
    }
    copy_end(core, c, false);
    return true;
}

void sessions_copy_copy_after(struct sessions_core *core, uint32_t pane, uint64_t ms) {
    sessions_ui_arm(core, SESSIONS_TIMER_COPY_PAUSE, pane, ms);
}

void sessions_copy_pause_timer(struct sessions_core *core, uint32_t pane) {
    struct sessions_found at;
    sessions_find_from_pane(core, pane, &at);
    if (!at.has_session) {
        return;
    }
    uint32_t s = at.session;
    (void)sessions_copy_call(core, pane, sessions_copy_command_find(STR("copy-pipe-and-cancel")),
                             &(struct sessions_mode_command){.session = &s});
}

void sessions_view_mode_enter(struct sessions_core *core, uint32_t pane) {
    struct sessions_copy_mode *c = sessions_copy_init_view(core, pane);
    sessions_pane_set_mode(core, pane, sessions_copy_mode_entry(core->a, c));
}

void sessions_view_mode_add(struct sessions_core *core, uint32_t pane, bool parse, str line) {
    const struct sessions_copy_mode *m = sessions_copy_of(core, pane);
    if (m == nullptr || m->kind != SESSIONS_COPY_KIND_VIEW) {
        sessions_view_mode_enter(core, pane);
    }
    struct sessions_copy_mode *c = copy_begin(core, pane);
    if (c == nullptr) {
        return;
    }
    copy_add_line(c, line, parse);
    copy_end(core, c, false);
}

void sessions_copy_scroll(struct sessions_core *core, uint32_t pane, int32_t sl_mpos, uint32_t my, bool scroll_exit) {
    if (sessions_copy_of(core, pane) == nullptr) {
        return;
    }
    const struct sessions_pane *p = sessions_core_pane(core, pane);
    sessions_tab_set_active_pane(core, p->tab, pane, false);
    struct sessions_copy_mode *c = copy_begin(core, pane);
    if (c == nullptr) {
        return;
    }
    bool leave = sessions_copy_scroll1(c, core, sl_mpos, my, scroll_exit);
    copy_end(core, c, leave);
}

void sessions_copy_ask_lines(struct sessions_core *core, uint32_t pane) {
    struct sessions_copy_mode *c = copy_begin(core, pane);
    if (c != nullptr) {
        c->awaits_lines = sessions_native_ask_lines(core, pane);
    }
}

void sessions_copy_take_lines(struct sessions_core *core, uint32_t pane, const struct lang_lines *lines) {
    struct sessions_copy_mode *c = copy_begin(core, pane);
    const struct sessions_pane *p = sessions_core_pane(core, pane);
    if (c == nullptr || c->kind != SESSIONS_COPY_KIND_COPY || c->source != pane || lines->draw == nullptr) {
        return;
    }
    uint32_t sy = p->base.grid.sy;
    struct vt_screen backing;
    vt_screen_init(&backing, c->a, p->base.grid.sx, lines->above + sy, lines->above);
    struct vt_write_target h = {.screen = &backing};
    struct vt_screen_write w;
    vt_screen_write_start(&w, &h);
    sessions_typed_draw(&w, &h, lines->draw, nullptr, nullptr);
    vt_screen_write_stop(&w, &h);
    // The same rows, those above what the pane shows its history.
    backing.grid.flags |= VT_GRID_HISTORY;
    backing.grid.sy = sy;
    backing.grid.hsize = lines->above;
    backing.cx = p->base.cx;
    backing.cy = p->base.cy;
    backing.rupper = 0;
    backing.rlower = sy - 1;
    vt_screen_drop(&c->backing);
    c->backing = backing;
    if (c->awaits_lines) {
        // Until now the mode had the rows the pane shows alone: what it marked among them is below the rest.
        c->sely += lines->above;
        c->endsely += lines->above;
        c->selry += lines->above;
        c->endselry += lines->above;
        c->dy += lines->above;
        c->my += lines->above;
        if (c->screen.has_sel) {
            sessions_copy_set_selection(c, false, true);
        }
    }
    c->awaits_lines = false;
    if (c->oy > lines->above) {
        c->oy = lines->above;
    }
    if (c->awaits_page_up) {
        c->awaits_page_up = false;
        sessions_copy_pageup1(c, false);
    }
    c->dirty = true;
    copy_end(core, c, false);
}

void sessions_copy_pageup(struct sessions_core *core, uint32_t pane, bool half_page) {
    struct sessions_copy_mode *c = copy_begin(core, pane);
    if (c == nullptr) {
        return;
    }
    if (c->awaits_lines && !half_page) {
        c->awaits_page_up = true;
        return;
    }
    sessions_copy_pageup1(c, half_page);
    copy_end(core, c, false);
}

void sessions_copy_pagedown(struct sessions_core *core, uint32_t pane, bool half_page, bool scroll_exit) {
    struct sessions_copy_mode *c = copy_begin(core, pane);
    if (c == nullptr) {
        return;
    }
    bool leave = sessions_copy_pagedown1(c, half_page, scroll_exit);
    copy_end(core, c, leave);
}

bool sessions_copy_current_offset(const struct sessions_core *core, uint32_t pane, uint32_t *offset, uint32_t *size) {
    const struct sessions_copy_mode *c = sessions_copy_of(core, pane);
    if (c == nullptr) {
        return false;
    }
    uint32_t hsize = sessions_copy_hsize(c);
    *offset = hsize - c->oy;
    *size = hsize;
    return true;
}

bool sessions_copy_text_at(const struct sessions_core *core, uint32_t pane, uint32_t x, uint32_t y,
                           enum sessions_copy_text what, struct buf *out) {
    const struct sessions_copy_mode *c = sessions_copy_of(core, pane);
    if (c == nullptr) {
        return false;
    }
    switch (what) {
    case SESSIONS_COPY_TEXT_WORD:
        // window_copy_get_word: from the backing.
        return sessions_format_grid_text(core, &c->backing.grid, x, c->backing.grid.hsize + y - c->oy, what, nullptr,
                                         out);
    case SESSIONS_COPY_TEXT_LINE:
        return sessions_format_grid_text(core, &c->screen.grid, x, c->screen.grid.hsize + y, what, nullptr, out);
    case SESSIONS_COPY_TEXT_HYPERLINK: {
        // wp->screen's hyperlinks: the copy's screen shares the pane's set.
        const struct sessions_pane *p = sessions_core_pane(core, pane);
        return sessions_format_grid_text(core, &c->screen.grid, x, c->screen.grid.hsize + y, what,
                                         p->base.hyperlinks, out);
    }
    }
    return false;
}

// A field given to add with its value formatted.
[[gnu::format(printf, 5, 6)]] static void copy_format_field(struct buf *scratch, void (*add)(void *, str, str),
                                                            void *arg, str key, const char *format, ...) {
    buf_clear(scratch);
    va_list ap;
    va_start(ap, format);
    buf_vformat(scratch, format, ap);
    va_end(ap);
    add(arg, key, buf_str(scratch));
}

void sessions_copy_formats_each(const struct sessions_copy_mode *c, const struct sessions_core *core,
                                void (*add)(void *arg, str key, str value), void *arg) {
    struct buf v;
    buf_init(&v, core->a);
    uint32_t hsize = sessions_copy_hsize(c);
    const struct vt_grid_line *gl = vt_grid_peek_line(&c->backing.grid, hsize - c->oy);
    copy_format_field(&v, add, arg, STR("top_line_time"), "%lld", (long long)(gl != nullptr ? gl->time : 0));
    copy_format_field(&v, add, arg, STR("scroll_position"), "%u", c->oy);
    copy_format_field(&v, add, arg, STR("rectangle_toggle"), "%d", c->rectflag ? 1 : 0);
    copy_format_field(&v, add, arg, STR("copy_cursor_x"), "%u", c->cx);
    copy_format_field(&v, add, arg, STR("copy_cursor_y"), "%u", c->cy);
    if (c->screen.has_sel) {
        copy_format_field(&v, add, arg, STR("selection_start_x"), "%u", c->selx);
        copy_format_field(&v, add, arg, STR("selection_start_y"), "%u", c->sely);
        copy_format_field(&v, add, arg, STR("selection_end_x"), "%u", c->endselx);
        copy_format_field(&v, add, arg, STR("selection_end_y"), "%u", c->endsely);
        bool active = c->cursordrag != SESSIONS_COPY_DRAG_NONE;
        copy_format_field(&v, add, arg, STR("selection_active"), "%d", active ? 1 : 0);
        bool present = c->endselx != c->selx || c->endsely != c->sely;
        copy_format_field(&v, add, arg, STR("selection_present"), "%d", present ? 1 : 0);
    } else {
        add(arg, STR("selection_active"), STR("0"));
        add(arg, STR("selection_present"), STR("0"));
    }
    str mode = STR("char");
    switch (c->selflag) {
    case SESSIONS_COPY_SEL_CHAR:
        mode = STR("char");
        break;
    case SESSIONS_COPY_SEL_WORD:
        mode = STR("word");
        break;
    case SESSIONS_COPY_SEL_LINE:
        mode = STR("line");
        break;
    }
    add(arg, STR("selection_mode"), mode);
    copy_format_field(&v, add, arg, STR("search_present"), "%d", c->searchmark != nullptr ? 1 : 0);
    copy_format_field(&v, add, arg, STR("search_timed_out"), "%d", c->timeout ? 1 : 0);
    if (c->searchcount != -1) {
        copy_format_field(&v, add, arg, STR("search_count"), "%d", c->searchcount);
        copy_format_field(&v, add, arg, STR("search_count_partial"), "%d", c->searchmore ? 1 : 0);
    }
    buf_clear(&v);
    if (sessions_copy_match_at_cursor(c, &v)) {
        add(arg, STR("search_match"), buf_str(&v));
    }
    // window_copy_get_word, _line and _hyperlink at the cursor.
    buf_clear(&v);
    if (sessions_format_grid_text(core, &c->backing.grid, c->cx, c->backing.grid.hsize + c->cy - c->oy,
                                  SESSIONS_COPY_TEXT_WORD, nullptr, &v)) {
        add(arg, STR("copy_cursor_word"), buf_str(&v));
    }
    buf_clear(&v);
    if (sessions_format_grid_text(core, &c->screen.grid, c->cx, c->screen.grid.hsize + c->cy, SESSIONS_COPY_TEXT_LINE,
                                  nullptr, &v)) {
        add(arg, STR("copy_cursor_line"), buf_str(&v));
    }
    // wp->screen's hyperlinks: the copy's screen shares the pane's set.
    const struct sessions_pane *p = sessions_core_pane(core, c->pane);
    buf_clear(&v);
    if (sessions_format_grid_text(core, &c->screen.grid, c->cx, c->screen.grid.hsize + c->cy,
                                  SESSIONS_COPY_TEXT_HYPERLINK, p != nullptr ? p->base.hyperlinks : nullptr, &v)) {
        add(arg, STR("copy_cursor_hyperlink"), buf_str(&v));
    }
    buf_drop(&v);
}

void sessions_copy_arm_drag_timer(struct sessions_copy_mode *c, struct sessions_core *core) {
    c->drag_timer = true;
    sessions_ui_arm(core, SESSIONS_TIMER_COPY_DRAG, c->pane, SESSIONS_COPY_DRAG_REPEAT_MS);
}

void sessions_copy_disarm_drag_timer(struct sessions_copy_mode *c, struct sessions_core *core) {
    if (c->drag_timer) {
        c->drag_timer = false;
        sessions_ui_disarm(core, SESSIONS_TIMER_COPY_DRAG, c->pane);
    }
}

void sessions_copy_drag_timer(struct sessions_core *core, uint32_t pane) {
    struct sessions_copy_mode *c = copy_begin(core, pane);
    if (c == nullptr) {
        return;
    }
    c->drag_timer = false;
    if (c->cy == 0) {
        sessions_copy_arm_drag_timer(c, core);
        sessions_copy_cursor_up(c, true);
    } else if (c->cy == sessions_copy_sy(c) - 1) {
        sessions_copy_arm_drag_timer(c, core);
        sessions_copy_cursor_down(c, true);
    }
    copy_end(core, c, false);
}

// The mouse moved to a place of the view (or off the pane, has false).
static void copy_drag_update_at(struct sessions_copy_mode *c, struct sessions_core *core, bool has, uint32_t x,
                                uint32_t y) {
    sessions_copy_disarm_drag_timer(c, core);
    if (!has) {
        return;
    }
    uint32_t old_cx = c->cx;
    uint32_t old_cy = c->cy;
    sessions_copy_update_cursor(c, x, y);
    if (sessions_copy_update_selection(c, true, false)) {
        sessions_copy_redraw_selection(c, old_cy);
    }
    if (old_cy != c->cy || old_cx == c->cx) {
        if (y == 0) {
            sessions_copy_arm_drag_timer(c, core);
            sessions_copy_cursor_up(c, true);
        } else if (y == sessions_copy_sy(c) - 1) {
            sessions_copy_arm_drag_timer(c, core);
            sessions_copy_cursor_down(c, true);
        }
    }
}

static void copy_drag_update_cb(struct sessions_core *core, uint32_t client, const struct sessions_mouse *m) {
    sessions_copy_drag_update(core, client, m);
}

static void copy_drag_release_cb(struct sessions_core *core, uint32_t client, const struct sessions_mouse *m) {
    sessions_copy_drag_release(core, client, m);
}

// window_copy_start_drag on this mode, its pane under the mouse.
void sessions_copy_start_drag_here(struct sessions_copy_mode *c, struct sessions_core *core, const uint32_t *client,
                                   const struct sessions_mouse *m) {
    if (client == nullptr) {
        return;
    }
    uint32_t x;
    uint32_t y;
    if (!sessions_mouse_at(core, c->pane, m, true, &x, &y)) {
        return;
    }
    struct sessions_client *cl = sessions_core_client(core, *client);
    if (cl != nullptr) {
        cl->mouse.drag_update = copy_drag_update_cb;
        cl->mouse.drag_release = copy_drag_release_cb;
    }
    uint32_t yg = sessions_copy_hsize(c) + y - c->oy;
    if (x < c->selrx || x > c->endselrx || yg != c->selry) {
        c->selflag = SESSIONS_COPY_SEL_CHAR;
    }
    switch (c->selflag) {
    case SESSIONS_COPY_SEL_WORD:
        if (c->separators.len != 0) {
            sessions_copy_update_cursor(c, x, y);
            uint32_t px;
            uint32_t py;
            sessions_copy_previous_word_pos(c, buf_str(&c->separators), &px, &py);
            x = px;
            y = py - (sessions_copy_hsize(c) - c->oy);
        }
        sessions_copy_update_cursor(c, x, y);
        break;
    case SESSIONS_COPY_SEL_LINE:
        sessions_copy_update_cursor(c, 0, y);
        break;
    case SESSIONS_COPY_SEL_CHAR:
        sessions_copy_update_cursor(c, x, y);
        sessions_copy_start_selection(c);
        break;
    }
    c->dirty = true;
    bool has = sessions_mouse_at(core, c->pane, m, false, &x, &y);
    copy_drag_update_at(c, core, has, x, y);
}

void sessions_copy_start_drag(struct sessions_core *core, const uint32_t *client, const struct sessions_mouse *m) {
    uint32_t s;
    uint32_t idx;
    uint32_t pane;
    if (!sessions_mouse_pane(core, m, &s, &idx, &pane)) {
        return;
    }
    struct sessions_copy_mode *c = copy_begin(core, pane);
    if (c == nullptr) {
        return;
    }
    sessions_copy_start_drag_here(c, core, client, m);
    copy_end(core, c, false);
}

void sessions_copy_drag_update(struct sessions_core *core, uint32_t client, const struct sessions_mouse *m) {
    (void)client;
    uint32_t s;
    uint32_t idx;
    uint32_t pane;
    if (!sessions_mouse_pane(core, m, &s, &idx, &pane)) {
        return;
    }
    uint32_t x = 0;
    uint32_t y = 0;
    bool has = sessions_mouse_at(core, pane, m, false, &x, &y);
    struct sessions_copy_mode *c = copy_begin(core, pane);
    if (c == nullptr) {
        return;
    }
    copy_drag_update_at(c, core, has, x, y);
    copy_end(core, c, false);
}

void sessions_copy_drag_release(struct sessions_core *core, uint32_t client, const struct sessions_mouse *m) {
    (void)client;
    uint32_t s;
    uint32_t idx;
    uint32_t pane;
    if (!sessions_mouse_pane(core, m, &s, &idx, &pane)) {
        return;
    }
    struct sessions_copy_mode *c = copy_begin(core, pane);
    if (c == nullptr) {
        return;
    }
    sessions_copy_disarm_drag_timer(c, core);
    copy_end(core, c, false);
}

bool sessions_copy_set_prefix(struct sessions_core *core, uint32_t pane, uint32_t n) {
    struct sessions_copy_mode *c = copy_of_mut(core, pane);
    if (c == nullptr) {
        return false;
    }
    c->prefix = n;
    return true;
}

// --- The mode's functions (window_copy_mode, window_view_mode) -----------------------------------

// Copy mode takes keys through its table's bindings (send-keys -X), never directly.
static void copy_key(struct sessions_core *core, struct sessions_mode *mode, const struct sessions_mode_key *key) {
    (void)core;
    (void)mode;
    (void)key;
}

static void copy_resize(struct sessions_mode *mode, uint32_t sx, uint32_t sy) {
    copy_resize_to(mode->data, sx, sy);
}

static const struct vt_screen *copy_screen(const struct sessions_mode *mode) {
    const struct sessions_copy_mode *c = mode->data;
    return &c->screen;
}

static void copy_free(struct sessions_mode *mode) {
    // A drag timer armed for the pane finds no copy mode when it fires, and does nothing.
    sessions_copy_free(mode->data);
}

static bool copy_key_table(const struct sessions_core *core, const struct sessions_mode *mode, str *out) {
    const struct sessions_copy_mode *c = mode->data;
    *out = sessions_copy_mode_keys(core, c->pane) == SESSIONS_MODE_KEYS_VI ? STR("copy-mode-vi") : STR("copy-mode");
    return true;
}

static enum sessions_mode_action copy_command(struct sessions_core *core, struct sessions_mode *mode,
                                              const struct sessions_mode_command *cmd) {
    struct sessions_copy_mode *c = mode->data;
    copy_refresh_options(c, core);
    enum sessions_copy_outcome outcome = sessions_copy_run_words(c, core, cmd);
    if (outcome == SESSIONS_COPY_CANCEL) {
        return SESSIONS_MODE_LEAVE;
    }
    sessions_copy_flush(c, core);
    copy_write_back_search(c, core);
    return SESSIONS_MODE_STAY;
}

static void copy_formats_add(void *arg, str key, str value) {
    sessions_format_add(arg, key, value);
}

static void copy_formats(const struct sessions_mode *mode, const struct sessions_core *core,
                         struct sessions_format_tree *ft) {
    sessions_copy_formats_each(mode->data, core, copy_formats_add, ft);
}

// The pane's styles changed (window_copy_style_changed).
static void copy_style_changed(struct sessions_core *core, struct sessions_mode *mode) {
    struct sessions_copy_mode *c = mode->data;
    if (c->screen.has_sel) {
        sessions_copy_set_selection(c, false, true);
    }
    c->dirty = true;
    sessions_copy_flush(c, core);
}

static void copy_draw(struct sessions_core *core, struct sessions_mode *mode) {
    sessions_copy_flush(mode->data, core);
}

static const struct sessions_mode_ops copy_mode_ops = {
    .name = STR("copy-mode"),
    .key = copy_key,
    .resize = copy_resize,
    .screen = copy_screen,
    .free = copy_free,
    .key_table = copy_key_table,
    .command = copy_command,
    .formats = copy_formats,
    .style_changed = copy_style_changed,
    .draw = copy_draw,
};

static const struct sessions_mode_ops copy_view_mode_ops = {
    .name = STR("view-mode"),
    .key = copy_key,
    .resize = copy_resize,
    .screen = copy_screen,
    .free = copy_free,
    .key_table = copy_key_table,
    .command = copy_command,
    .formats = copy_formats,
    .style_changed = copy_style_changed,
    .draw = copy_draw,
};

struct sessions_mode *sessions_copy_mode_entry(struct allocator *a, struct sessions_copy_mode *c) {
    const struct sessions_mode_ops *ops = nullptr;
    switch (c->kind) {
    case SESSIONS_COPY_KIND_COPY:
        ops = &copy_mode_ops;
        break;
    case SESSIONS_COPY_KIND_VIEW:
        ops = &copy_view_mode_ops;
        break;
    }
    return sessions_mode_new(a, ops, c);
}

struct sessions_mode *sessions_copy_mode_new(const struct sessions_core *core, uint32_t pane, uint32_t source,
                                             bool scroll_exit, bool hide_position) {
    return sessions_copy_mode_entry(core->a, sessions_copy_init_copy(core, pane, source, scroll_exit, hide_position));
}

// --- The hand-over -------------------------------------------------------------------------------

struct sessions_copy_pending {
    bool view;
    bool selection;
    bool rectflag;
    bool scroll_exit;
    bool hide_position;
    bool showmark;
    uint32_t cursordrag;
    uint32_t lineflag;
    uint32_t selflag;
    uint32_t cx;
    uint32_t cy;
    uint32_t oy;
    uint32_t selx;
    uint32_t sely;
    uint32_t endselx;
    uint32_t endsely;
    uint32_t mx;
    uint32_t my;
    struct vt_screen backing;
};

bool sessions_copy_upgrade_carries(const struct sessions_core *core, uint32_t pane) {
    const struct sessions_pane *p = sessions_core_pane(core, pane);
    if (p == nullptr || p->nmodes == 0) {
        return true;
    }
    const struct sessions_copy_mode *c = sessions_copy_of(core, pane);
    return p->nmodes == 1 && c != nullptr && c->source == pane;
}

static uint32_t copy_cursordrag_number(enum sessions_copy_cursor_drag d) {
    switch (d) {
    case SESSIONS_COPY_DRAG_NONE:
        return 0;
    case SESSIONS_COPY_DRAG_ENDSEL:
        return 1;
    case SESSIONS_COPY_DRAG_SEL:
        return 2;
    }
    return 0;
}

static enum sessions_copy_cursor_drag copy_cursordrag_from(uint32_t n) {
    if (n == 1) {
        return SESSIONS_COPY_DRAG_ENDSEL;
    }
    if (n == 2) {
        return SESSIONS_COPY_DRAG_SEL;
    }
    return SESSIONS_COPY_DRAG_NONE;
}

static uint32_t copy_lineflag_number(enum sessions_copy_line_sel l) {
    switch (l) {
    case SESSIONS_COPY_LINE_NONE:
        return 0;
    case SESSIONS_COPY_LINE_LEFT_RIGHT:
        return 1;
    case SESSIONS_COPY_LINE_RIGHT_LEFT:
        return 2;
    }
    return 0;
}

static enum sessions_copy_line_sel copy_lineflag_from(uint32_t n) {
    if (n == 1) {
        return SESSIONS_COPY_LINE_LEFT_RIGHT;
    }
    if (n == 2) {
        return SESSIONS_COPY_LINE_RIGHT_LEFT;
    }
    return SESSIONS_COPY_LINE_NONE;
}

static uint32_t copy_selflag_number(enum sessions_copy_sel_mode s) {
    switch (s) {
    case SESSIONS_COPY_SEL_CHAR:
        return 0;
    case SESSIONS_COPY_SEL_WORD:
        return 1;
    case SESSIONS_COPY_SEL_LINE:
        return 2;
    }
    return 0;
}

static enum sessions_copy_sel_mode copy_selflag_from(uint32_t n) {
    if (n == 1) {
        return SESSIONS_COPY_SEL_WORD;
    }
    if (n == 2) {
        return SESSIONS_COPY_SEL_LINE;
    }
    return SESSIONS_COPY_SEL_CHAR;
}

void sessions_copy_upgrade_save(const struct sessions_core *core, struct buf *w, uint32_t pane) {
    const struct sessions_copy_mode *c = sessions_copy_of(core, pane);
    vt_wire_put_u32(w, c != nullptr);
    if (c == nullptr) {
        return;
    }
    vt_wire_put_u32(w, c->viewmode);
    vt_wire_put_u32(w, c->screen.has_sel);
    vt_wire_put_u32(w, c->rectflag);
    vt_wire_put_u32(w, c->scroll_exit);
    vt_wire_put_u32(w, c->hide_position);
    vt_wire_put_u32(w, c->showmark);
    vt_wire_put_u32(w, copy_cursordrag_number(c->cursordrag));
    vt_wire_put_u32(w, copy_lineflag_number(c->lineflag));
    vt_wire_put_u32(w, copy_selflag_number(c->selflag));
    vt_wire_put_u32(w, c->cx);
    vt_wire_put_u32(w, c->cy);
    vt_wire_put_u32(w, c->oy);
    vt_wire_put_u32(w, c->selx);
    vt_wire_put_u32(w, c->sely);
    vt_wire_put_u32(w, c->endselx);
    vt_wire_put_u32(w, c->endsely);
    vt_wire_put_u32(w, c->mx);
    vt_wire_put_u32(w, c->my);
    vt_wire_put_u32(w, c->backing.cx);
    vt_wire_put_u32(w, c->backing.cy);
    const struct sessions_pane *p = sessions_core_pane(core, pane);
    struct buf g;
    buf_init(&g, core->a);
    vt_grid_upgrade_save(&c->backing.grid, p->base.hyperlinks, &g);
    vt_wire_put_data(w, buf_str(&g));
    buf_drop(&g);
}

bool sessions_copy_upgrade_read(const struct sessions_core *core, struct vt_wire_reader *r, uint32_t pane,
                                struct sessions_copy_pending **out) {
    *out = nullptr;
    if (vt_wire_get_u32(r) == 0) {
        return !r->error;
    }
    struct sessions_copy_pending u;
    u.view = vt_wire_get_u32(r) != 0;
    u.selection = vt_wire_get_u32(r) != 0;
    u.rectflag = vt_wire_get_u32(r) != 0;
    u.scroll_exit = vt_wire_get_u32(r) != 0;
    u.hide_position = vt_wire_get_u32(r) != 0;
    u.showmark = vt_wire_get_u32(r) != 0;
    u.cursordrag = vt_wire_get_u32(r);
    u.lineflag = vt_wire_get_u32(r);
    u.selflag = vt_wire_get_u32(r);
    u.cx = vt_wire_get_u32(r);
    u.cy = vt_wire_get_u32(r);
    u.oy = vt_wire_get_u32(r);
    u.selx = vt_wire_get_u32(r);
    u.sely = vt_wire_get_u32(r);
    u.endselx = vt_wire_get_u32(r);
    u.endsely = vt_wire_get_u32(r);
    u.mx = vt_wire_get_u32(r);
    u.my = vt_wire_get_u32(r);
    uint32_t bcx = vt_wire_get_u32(r);
    uint32_t bcy = vt_wire_get_u32(r);
    str bytes = vt_wire_get_data(r);
    if (r->error) {
        return false;
    }
    const struct sessions_pane *p = sessions_core_pane(core, pane);
    uint32_t sx = p != nullptr ? p->base.grid.sx : 80;
    uint32_t sy = p != nullptr ? p->base.grid.sy : 24;
    struct vt_hyperlinks *hl = p != nullptr ? p->base.hyperlinks : nullptr;
    struct vt_wire_reader o = vt_wire_reader_init(bytes);
    struct vt_grid gd;
    if (!vt_grid_upgrade_restore(&o, hl, core->a, &gd)) {
        r->error = true;
        return false;
    }
    vt_screen_init(&u.backing, core->a, sx, sy, 0);
    u.backing.cx = bcx;
    u.backing.cy = bcy;
    vt_grid_drop(&u.backing.grid);
    u.backing.grid = gd;
    u.backing.rlower = gd.sy - 1;
    struct sessions_copy_pending *pu = ALLOC(core->a, struct sessions_copy_pending, 1);
    *pu = u;
    *out = pu;
    return true;
}

void sessions_copy_pending_free(struct allocator *a, struct sessions_copy_pending *u) {
    vt_screen_drop(&u->backing);
    ALLOC_DROP(a, u, 1);
}

void sessions_copy_upgrade_apply(struct sessions_core *core, uint32_t pane, struct sessions_copy_pending *u) {
    struct sessions_copy_mode *c = u->view ? sessions_copy_init_view(core, pane)
                                           : sessions_copy_init_copy(core, pane, pane, false, false);
    vt_screen_drop(&c->backing);
    c->backing = u->backing;
    c->rectflag = u->rectflag;
    c->scroll_exit = u->scroll_exit;
    c->hide_position = u->hide_position;
    c->showmark = u->showmark;
    c->cursordrag = copy_cursordrag_from(u->cursordrag);
    c->lineflag = copy_lineflag_from(u->lineflag);
    c->selflag = copy_selflag_from(u->selflag);
    c->cx = u->cx;
    c->cy = u->cy;
    c->oy = u->oy;
    c->selx = u->selx;
    c->sely = u->sely;
    c->endselx = u->endselx;
    c->endsely = u->endsely;
    c->mx = u->mx;
    c->my = u->my;
    c->screen.cx = c->cx;
    c->screen.cy = c->cy;
    if (u->selection) {
        sessions_copy_set_selection(c, false, false);
    }
    ALLOC_DROP(core->a, u, 1);
    c->dirty = true;
    sessions_copy_flush(c, core);
    sessions_pane_set_mode(core, pane, sessions_copy_mode_entry(core->a, c));
}
