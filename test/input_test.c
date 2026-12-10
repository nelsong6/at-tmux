// The parser and key encoder against a recording target (input/tests.rs): what input.c does for
// each sequence, read from the C.
#include <ammon_test.h>

#include "sessions/colour.h"
#include "sessions/hyperlinks.h"
#include "sessions/image_sixel.h"
#include "sessions/input.h"
#include "sessions/keys.h"
#include "sessions/pane.h"
#include "sessions/screen.h"
#include "sessions/wire.h"

#define REC_CELLS 256
#define REC_SX 80
#define REC_PASTES 8
#define REC_LINKS 8
#define REC_OPTIONS 16

struct rec_option {
    const char *name;
    int64_t value;
};

struct rec_link {
    struct buf uri;
    bool has_id;
    struct buf id;
};

// A target that records what the parser asks of it, with just enough screen to answer.
struct rec {
    // Each call on a line of its own.
    struct buf calls;
    struct sessions_grid_cell cells[REC_CELLS];
    size_t ncells;
    struct buf replies;
    uint32_t cx;
    uint32_t cy;
    uint32_t sx;
    uint32_t sy;
    uint32_t mode;
    bool tabs[REC_SX];
    int32_t cstyle;
    struct buf title;
    bool has_path;
    struct buf path;
    bool pane;
    struct rec_option options[REC_OPTIONS];
    size_t noptions;
    bool has_palette;
    int32_t palette[256];
    uint32_t flags;
    enum sessions_theme theme;
    struct buf pastes[REC_PASTES];
    size_t npastes;
    bool has_client;
    uint32_t client;
    uint64_t now;
    struct rec_link links[REC_LINKS];
    size_t nlinks;
    struct sessions_input_target t;
};

static const struct sessions_input_screen_ops rec_screen_ops;
static const struct sessions_input_target_ops rec_target_ops;

static void rec_option_set(struct rec *r, const char *name, int64_t value) {
    for (size_t i = 0; i < r->noptions; i++) {
        if (str_eq(str_from(r->options[i].name), str_from(name))) {
            r->options[i].value = value;
            return;
        }
    }
    if (r->noptions == REC_OPTIONS) {
        fault("rec: too many options");
    }
    r->options[r->noptions++] = (struct rec_option){name, value};
}

static int64_t rec_option(const struct rec *r, str name) {
    for (size_t i = 0; i < r->noptions; i++) {
        if (str_eq(str_from(r->options[i].name), name)) {
            return r->options[i].value;
        }
    }
    fault("rec: no option %.*s", (int)name.len, name.ptr);
}

static void rec_init(struct rec *r) {
    struct allocator *a = alloc_heap();
    *r = (struct rec){
        .sx = REC_SX,
        .sy = 24,
        .mode = SESSIONS_MODE_CURSOR | SESSIONS_MODE_WRAP,
        .cstyle = SESSIONS_SCREEN_CURSOR_DEFAULT,
        .pane = true,
        .has_palette = true,
        .theme = SESSIONS_THEME_UNKNOWN,
        .now = 1000000,
    };
    buf_init(&r->calls, a);
    buf_init(&r->replies, a);
    buf_init(&r->title, a);
    buf_init(&r->path, a);
    for (uint32_t x = 0; x < REC_SX; x++) {
        r->tabs[x] = x % 8 == 0 && x != 0;
    }
    rec_option_set(r, "allow-set-title", 1);
    rec_option_set(r, "allow-rename", 1);
    rec_option_set(r, "allow-passthrough", 0);
    rec_option_set(r, "cursor-style", 0);
    rec_option_set(r, "extended-keys", 1);
    rec_option_set(r, "get-clipboard", 1);
    rec_option_set(r, "set-clipboard", 2);
    rec_option_set(r, "input-buffer-size", SESSIONS_INPUT_BUF_DEFAULT_SIZE);
    for (size_t i = 0; i < 256; i++) {
        r->palette[i] = -1;
    }
    r->t = (struct sessions_input_target){
        .screen_ops = &rec_screen_ops,
        .screen = r,
        .ops = &rec_target_ops,
        .self = r,
    };
}

static void rec_drop(struct rec *r) {
    buf_drop(&r->calls);
    buf_drop(&r->replies);
    buf_drop(&r->title);
    buf_drop(&r->path);
    for (size_t i = 0; i < r->npastes; i++) {
        buf_drop(&r->pastes[i]);
    }
    for (size_t i = 0; i < r->nlinks; i++) {
        buf_drop(&r->links[i].uri);
        buf_drop(&r->links[i].id);
    }
}

static void rec_feed(struct rec *r, struct sessions_input_parser *p, str bytes) {
    sessions_input_parse_into(p, &r->t, bytes);
}

[[gnu::format(printf, 2, 3)]] static void rec_call(struct rec *r, const char *format, ...) {
    va_list args;
    va_start(args, format);
    buf_vformat(&r->calls, format, args);
    va_end(args);
    buf_put_byte(&r->calls, '\n');
}

// The cells' characters, appended to out.
static void rec_text(const struct rec *r, struct buf *out) {
    for (size_t i = 0; i < r->ncells; i++) {
        buf_put(out, (str){(const char *)r->cells[i].data.data, r->cells[i].data.size});
    }
}

// The calls but collect_end, each ended by a newline, appended to out.
static void rec_calls_without_collect_end(const struct rec *r, struct buf *out) {
    str rest = buf_str(&r->calls);
    while (rest.len != 0) {
        size_t end = str_find(rest, STR("\n"));
        str line = str_slice(rest, 0, end);
        if (!str_eq(line, STR("collect_end"))) {
            buf_put(out, line);
            buf_put_byte(out, '\n');
        }
        rest = str_slice(rest, end + 1, rest.len);
    }
}

static bool rec_has_call(const struct rec *r, str call) {
    str rest = buf_str(&r->calls);
    while (rest.len != 0) {
        size_t end = str_find(rest, STR("\n"));
        if (str_eq(str_slice(rest, 0, end), call)) {
            return true;
        }
        rest = str_slice(rest, end + 1, rest.len);
    }
    return false;
}

static const char *rec_bool(bool b) {
    return b ? "true" : "false";
}

static void rec_collect_add(void *screen, const struct sessions_grid_cell *gc) {
    struct rec *r = screen;
    if (r->ncells == REC_CELLS) {
        fault("rec: too many cells");
    }
    r->cells[r->ncells++] = *gc;
    uint32_t cx = r->cx + gc->data.width;
    r->cx = cx < r->sx ? cx : r->sx;
}

static void rec_collect_end(void *screen) {
    rec_call(screen, "collect_end");
}

static void rec_backspace(void *screen) {
    rec_call(screen, "backspace");
}

static void rec_linefeed(void *screen, bool wrapped, int32_t bg) {
    rec_call(screen, "linefeed %s %d", rec_bool(wrapped), bg);
}

static void rec_carriage_return(void *screen) {
    struct rec *r = screen;
    r->cx = 0;
    rec_call(r, "cr");
}

static void rec_reverse_index(void *screen, int32_t bg) {
    rec_call(screen, "ri %d", bg);
}

static void rec_mode_set(void *screen, uint32_t mode) {
    struct rec *r = screen;
    r->mode |= mode;
    rec_call(r, "mode_set %#x", mode);
}

static void rec_mode_clear(void *screen, uint32_t mode) {
    struct rec *r = screen;
    r->mode &= ~mode;
    rec_call(r, "mode_clear %#x", mode);
}

static void rec_cursor_move(void *screen, int32_t x, int32_t y, bool origin) {
    struct rec *r = screen;
    if (x >= 0) {
        r->cx = (uint32_t)x;
    }
    if (y >= 0) {
        r->cy = (uint32_t)y;
    }
    rec_call(r, "cursor_move %d %d %s", x, y, rec_bool(origin));
}

static void rec_cursor_left(void *screen, uint32_t n) {
    rec_call(screen, "left %u", n);
}

static void rec_cursor_right(void *screen, uint32_t n) {
    rec_call(screen, "right %u", n);
}

static void rec_cursor_up(void *screen, uint32_t n) {
    rec_call(screen, "up %u", n);
}

static void rec_cursor_down(void *screen, uint32_t n) {
    rec_call(screen, "down %u", n);
}

static void rec_reset(void *screen) {
    rec_call(screen, "reset");
}

static void rec_full_redraw(void *screen) {
    rec_call(screen, "full_redraw");
}

static void rec_alignment_test(void *screen) {
    rec_call(screen, "decaln");
}

static void rec_line_size(void *screen, uint32_t size) {
    rec_call(screen, "line_size %#x", size);
}

static void rec_clear_character(void *screen, uint32_t n, int32_t bg) {
    rec_call(screen, "ech %u %d", n, bg);
}

static void rec_delete_character(void *screen, uint32_t n, int32_t bg) {
    rec_call(screen, "dch %u %d", n, bg);
}

static void rec_insert_character(void *screen, uint32_t n, int32_t bg) {
    rec_call(screen, "ich %u %d", n, bg);
}

static void rec_delete_line(void *screen, uint32_t n, int32_t bg) {
    rec_call(screen, "dl %u %d", n, bg);
}

static void rec_insert_line(void *screen, uint32_t n, int32_t bg) {
    rec_call(screen, "il %u %d", n, bg);
}

static void rec_scroll_region(void *screen, uint32_t upper, uint32_t lower) {
    rec_call(screen, "region %u %u", upper, lower);
}

static void rec_scroll_up(void *screen, uint32_t n, int32_t bg) {
    rec_call(screen, "su %u %d", n, bg);
}

static void rec_scroll_down(void *screen, uint32_t n, int32_t bg) {
    rec_call(screen, "sd %u %d", n, bg);
}

static void rec_clear_end_of_screen(void *screen, int32_t bg) {
    rec_call(screen, "ed0 %d", bg);
}

static void rec_clear_start_of_screen(void *screen, int32_t bg) {
    rec_call(screen, "ed1 %d", bg);
}

static void rec_clear_screen(void *screen, int32_t bg) {
    rec_call(screen, "ed2 %d", bg);
}

static void rec_clear_history(void *screen) {
    rec_call(screen, "ed3");
}

static void rec_clear_end_of_line(void *screen, int32_t bg) {
    rec_call(screen, "el0 %d", bg);
}

static void rec_clear_start_of_line(void *screen, int32_t bg) {
    rec_call(screen, "el1 %d", bg);
}

static void rec_clear_line(void *screen, int32_t bg) {
    rec_call(screen, "el2 %d", bg);
}

static void rec_alternate_on(void *screen, const struct sessions_grid_cell *gc, bool cursor) {
    (void)gc;
    rec_call(screen, "alt_on %s", rec_bool(cursor));
}

static void rec_alternate_off(void *screen, struct sessions_grid_cell *gc, bool cursor) {
    (void)gc;
    rec_call(screen, "alt_off %s", rec_bool(cursor));
}

static void rec_start_sync(void *screen) {
    rec_call(screen, "start_sync");
}

static void rec_stop_sync(void *screen) {
    rec_call(screen, "stop_sync");
}

static void rec_raw_string(void *screen, str data, bool allow) {
    rec_call(screen, "raw %.*s %s", (int)data.len, data.ptr, rec_bool(allow));
}

static uint32_t rec_cx(void *screen) {
    return ((struct rec *)screen)->cx;
}

static uint32_t rec_cy(void *screen) {
    return ((struct rec *)screen)->cy;
}

static void rec_set_cx(void *screen, uint32_t x) {
    ((struct rec *)screen)->cx = x;
}

static uint32_t rec_size_x(void *screen) {
    return ((struct rec *)screen)->sx;
}

static uint32_t rec_size_y(void *screen) {
    return ((struct rec *)screen)->sy;
}

static uint32_t rec_mode(void *screen) {
    return ((struct rec *)screen)->mode;
}

static bool rec_tab_is_set(void *screen, uint32_t x) {
    struct rec *r = screen;
    return x < REC_SX && r->tabs[x];
}

static void rec_tab_set(void *screen, uint32_t x) {
    if (x >= REC_SX) {
        fault("rec: tab %u", x);
    }
    ((struct rec *)screen)->tabs[x] = true;
}

static void rec_tab_clear(void *screen, uint32_t x) {
    if (x >= REC_SX) {
        fault("rec: tab %u", x);
    }
    ((struct rec *)screen)->tabs[x] = false;
}

static void rec_tab_clear_all(void *screen) {
    struct rec *r = screen;
    for (size_t x = 0; x < REC_SX; x++) {
        r->tabs[x] = false;
    }
}

static int32_t rec_cursor_style(void *screen) {
    return ((struct rec *)screen)->cstyle;
}

static void rec_set_cursor_style(void *screen, int32_t n) {
    struct rec *r = screen;
    rec_call(r, "cstyle %d", n);
    switch (n) {
    case 1:
    case 2:
        r->cstyle = SESSIONS_SCREEN_CURSOR_BLOCK;
        break;
    case 3:
    case 4:
        r->cstyle = SESSIONS_SCREEN_CURSOR_UNDERLINE;
        break;
    case 5:
    case 6:
        r->cstyle = SESSIONS_SCREEN_CURSOR_BAR;
        break;
    default:
        r->cstyle = SESSIONS_SCREEN_CURSOR_DEFAULT;
        break;
    }
}

static uint32_t rec_hsize(void *screen) {
    (void)screen;
    return 0;
}

static void rec_cell_at(void *screen, uint32_t x, uint32_t line, struct sessions_grid_cell *gc) {
    (void)screen;
    (void)x;
    (void)line;
    *gc = sessions_grid_default_cell;
}

static void rec_line_flags_add(void *screen, uint32_t line, int32_t flags) {
    rec_call(screen, "line_flags %u %#x", line, (uint32_t)flags);
}

static void rec_push_title(void *screen) {
    rec_call(screen, "push_title");
}

static void rec_pop_title(void *screen) {
    rec_call(screen, "pop_title");
}

static bool rec_set_title(void *screen, str title) {
    struct rec *r = screen;
    buf_clear(&r->title);
    buf_put(&r->title, title);
    return true;
}

static bool rec_path(void *screen, str *out) {
    struct rec *r = screen;
    if (!r->has_path) {
        return false;
    }
    *out = buf_str(&r->path);
    return true;
}

static void rec_set_path(void *screen, str path) {
    struct rec *r = screen;
    r->has_path = true;
    buf_clear(&r->path);
    buf_put(&r->path, path);
}

static int32_t rec_cursor_colour(void *screen) {
    (void)screen;
    return -1;
}

static int32_t rec_default_cursor_colour(void *screen) {
    (void)screen;
    return sessions_colour_join_rgb(1, 2, 3);
}

static void rec_set_cursor_colour(void *screen, int32_t colour) {
    rec_call(screen, "ccolour %d", colour);
}

static uint32_t rec_hyperlink(void *screen, str uri, const str *id) {
    struct rec *r = screen;
    if (r->nlinks == REC_LINKS) {
        fault("rec: too many links");
    }
    struct rec_link *l = &r->links[r->nlinks++];
    buf_init(&l->uri, alloc_heap());
    buf_init(&l->id, alloc_heap());
    buf_put(&l->uri, uri);
    l->has_id = id != nullptr;
    if (id != nullptr) {
        buf_put(&l->id, *id);
    }
    return (uint32_t)r->nlinks;
}

static const struct sessions_input_screen_ops rec_screen_ops = {
    .collect_add = rec_collect_add,
    .collect_end = rec_collect_end,
    .backspace = rec_backspace,
    .linefeed = rec_linefeed,
    .carriage_return = rec_carriage_return,
    .reverse_index = rec_reverse_index,
    .mode_set = rec_mode_set,
    .mode_clear = rec_mode_clear,
    .cursor_move = rec_cursor_move,
    .cursor_left = rec_cursor_left,
    .cursor_right = rec_cursor_right,
    .cursor_up = rec_cursor_up,
    .cursor_down = rec_cursor_down,
    .reset = rec_reset,
    .full_redraw = rec_full_redraw,
    .alignment_test = rec_alignment_test,
    .line_size = rec_line_size,
    .clear_character = rec_clear_character,
    .delete_character = rec_delete_character,
    .insert_character = rec_insert_character,
    .delete_line = rec_delete_line,
    .insert_line = rec_insert_line,
    .scroll_region = rec_scroll_region,
    .scroll_up = rec_scroll_up,
    .scroll_down = rec_scroll_down,
    .clear_end_of_screen = rec_clear_end_of_screen,
    .clear_start_of_screen = rec_clear_start_of_screen,
    .clear_screen = rec_clear_screen,
    .clear_history = rec_clear_history,
    .clear_end_of_line = rec_clear_end_of_line,
    .clear_start_of_line = rec_clear_start_of_line,
    .clear_line = rec_clear_line,
    .alternate_on = rec_alternate_on,
    .alternate_off = rec_alternate_off,
    .start_sync = rec_start_sync,
    .stop_sync = rec_stop_sync,
    .raw_string = rec_raw_string,
    .cx = rec_cx,
    .cy = rec_cy,
    .set_cx = rec_set_cx,
    .size_x = rec_size_x,
    .size_y = rec_size_y,
    .mode = rec_mode,
    .tab_is_set = rec_tab_is_set,
    .tab_set = rec_tab_set,
    .tab_clear = rec_tab_clear,
    .tab_clear_all = rec_tab_clear_all,
    .cursor_style = rec_cursor_style,
    .set_cursor_style = rec_set_cursor_style,
    .hsize = rec_hsize,
    .cell_at = rec_cell_at,
    .line_flags_add = rec_line_flags_add,
    .push_title = rec_push_title,
    .pop_title = rec_pop_title,
    .set_title = rec_set_title,
    .path = rec_path,
    .set_path = rec_set_path,
    .cursor_colour = rec_cursor_colour,
    .default_cursor_colour = rec_default_cursor_colour,
    .set_cursor_colour = rec_set_cursor_colour,
    .hyperlink = rec_hyperlink,
};

static void rec_sixel(void *self, str data, uint32_t p2, int32_t bg) {
    rec_call(self, "sixel %zu %u %d", data.len, p2, bg);
}

static bool rec_kitty(void *self, str data, struct buf *reply) {
    rec_call(self, "kitty %.*s", (int)data.len, data.ptr);
    buf_put(reply, STR("\x1b_Gi=1;OK\x1b\\"));
    return true;
}

static bool rec_set_selection(void *self, str flags, str data) {
    rec_call(self, "selection %.*s %.*s", (int)flags.len, flags.ptr, (int)data.len, data.ptr);
    return true;
}

static bool rec_is_pane(void *self) {
    return ((struct rec *)self)->pane;
}

static int64_t rec_pane_option(void *self, str name) {
    struct rec *r = self;
    if (!r->pane) {
        fault("rec: a popup asked its pane's %.*s", (int)name.len, name.ptr);
    }
    return rec_option(r, name);
}

static int64_t rec_global_option(void *self, str name) {
    return rec_option(self, name);
}

static void rec_reply(void *self, str bytes) {
    buf_put(&((struct rec *)self)->replies, bytes);
}

static void rec_bell(void *self) {
    rec_call(self, "bell");
}

static void rec_title_changed(void *self) {
    rec_call(self, "title_changed");
}

static void rec_path_changed(void *self, bool changed) {
    rec_call(self, "path_changed %s", rec_bool(changed));
}

static void rec_rename_tab(void *self, const str *name) {
    if (name == nullptr) {
        rec_call(self, "rename None");
    } else {
        rec_call(self, "rename Some(\"%.*s\")", (int)name->len, name->ptr);
    }
}

static bool rec_has_palette(void *self) {
    return ((struct rec *)self)->has_palette;
}

static int32_t rec_palette_get(void *self, int32_t n) {
    struct rec *r = self;
    return r->has_palette ? r->palette[n & 0xff] : -1;
}

static bool rec_palette_set(void *self, int32_t n, int32_t colour) {
    struct rec *r = self;
    if (!r->has_palette) {
        return false;
    }
    if (n < 0 || n > 255) {
        fault("rec: palette entry %d", n);
    }
    r->palette[n] = colour;
    return true;
}

static void rec_palette_clear(void *self) {
    rec_call(self, "palette_clear");
}

static void rec_palette_set_fg(void *self, int32_t colour) {
    rec_call(self, "palette_fg %d", colour);
}

static void rec_palette_set_bg(void *self, int32_t colour) {
    rec_call(self, "palette_bg %d", colour);
}

static void rec_pane_flags_set(void *self, uint32_t flags) {
    ((struct rec *)self)->flags |= flags;
}

static void rec_pane_flags_clear(void *self, uint32_t flags) {
    ((struct rec *)self)->flags &= ~flags;
}

static enum sessions_theme rec_theme(void *self) {
    return ((struct rec *)self)->theme;
}

static void rec_set_last_theme(void *self, enum sessions_theme theme) {
    const char *name = "Unknown";
    switch (theme) {
    case SESSIONS_THEME_UNKNOWN:
        break;
    case SESSIONS_THEME_LIGHT:
        name = "Light";
        break;
    case SESSIONS_THEME_DARK:
        name = "Dark";
        break;
    }
    rec_call(self, "last_theme %s", name);
}

static void rec_pixel_size(void *self, uint32_t *x, uint32_t *y) {
    (void)self;
    *x = 10;
    *y = 20;
}

static int32_t rec_fg_control_client(void *self) {
    (void)self;
    return -1;
}

static int32_t rec_default_fg(void *self) {
    (void)self;
    return 8;
}

static int32_t rec_pane_fg(void *self) {
    (void)self;
    return sessions_colour_join_rgb(0xaa, 0xbb, 0xcc);
}

static int32_t rec_pane_bg(void *self) {
    (void)self;
    return sessions_colour_join_rgb(0, 0, 0);
}

static void rec_paste_add(void *self, str data) {
    struct rec *r = self;
    if (r->npastes == REC_PASTES) {
        fault("rec: too many pastes");
    }
    struct buf *b = &r->pastes[r->npastes++];
    buf_init(b, alloc_heap());
    buf_put(b, data);
}

static bool rec_paste_top(void *self, struct buf *out) {
    struct rec *r = self;
    if (r->npastes == 0) {
        return false;
    }
    buf_put(out, buf_str(&r->pastes[r->npastes - 1]));
    return true;
}

static bool rec_pane_message(void *self, str data) {
    (void)self;
    return str_starts_with(data, STR("at;"));
}

static str rec_version(void *self) {
    (void)self;
    return STR("3.6a");
}

static bool rec_request_client(void *self, uint32_t *client) {
    struct rec *r = self;
    *client = r->client;
    return r->has_client;
}

static bool rec_client_palette(void *self, uint32_t client, int32_t index, int32_t *colour) {
    (void)self;
    (void)client;
    (void)index;
    (void)colour;
    return false;
}

static void rec_client_query_palette(void *self, uint32_t client, int32_t index) {
    rec_call(self, "query_palette %u %d", client, index);
}

static void rec_client_query_clipboard(void *self, uint32_t client) {
    rec_call(self, "query_clipboard %u", client);
}

static uint64_t rec_now_ms(void *self) {
    return ((struct rec *)self)->now;
}

static const struct sessions_input_target_ops rec_target_ops = {
    .sixel = rec_sixel,
    .kitty = rec_kitty,
    .set_selection = rec_set_selection,
    .is_pane = rec_is_pane,
    .pane_option = rec_pane_option,
    .global_option = rec_global_option,
    .reply = rec_reply,
    .bell = rec_bell,
    .title_changed = rec_title_changed,
    .path_changed = rec_path_changed,
    .rename_tab = rec_rename_tab,
    .has_palette = rec_has_palette,
    .palette_get = rec_palette_get,
    .palette_set = rec_palette_set,
    .palette_clear = rec_palette_clear,
    .palette_set_fg = rec_palette_set_fg,
    .palette_set_bg = rec_palette_set_bg,
    .pane_flags_set = rec_pane_flags_set,
    .pane_flags_clear = rec_pane_flags_clear,
    .theme = rec_theme,
    .set_last_theme = rec_set_last_theme,
    .pixel_size = rec_pixel_size,
    .fg_control_client = rec_fg_control_client,
    .default_fg = rec_default_fg,
    .pane_fg = rec_pane_fg,
    .pane_bg = rec_pane_bg,
    .paste_add = rec_paste_add,
    .paste_top = rec_paste_top,
    .pane_message = rec_pane_message,
    .version = rec_version,
    .request_client = rec_request_client,
    .client_palette = rec_client_palette,
    .client_query_palette = rec_client_query_palette,
    .client_query_clipboard = rec_client_query_clipboard,
    .now_ms = rec_now_ms,
};

// A parser and a recording target, the bytes fed through.
static void run(struct sessions_input_parser *p, struct rec *r, str bytes) {
    sessions_input_parser_init(p, alloc_heap());
    rec_init(r);
    rec_feed(r, p, bytes);
}

static void done(struct sessions_input_parser *p, struct rec *r) {
    sessions_input_parser_drop(p);
    rec_drop(r);
}

// Whether two cells are equal in every field.
static bool cells_same(const struct sessions_grid_cell *a, const struct sessions_grid_cell *b) {
    return a->attr == b->attr && a->flags == b->flags && a->fg == b->fg && a->bg == b->bg && a->us == b->us &&
           a->link == b->link && a->data.size == b->data.size && a->data.width == b->data.width &&
           a->data.have == b->data.have &&
           str_eq((str){(const char *)a->data.data, a->data.size}, (str){(const char *)b->data.data, b->data.size});
}

#define CHECK_TEXT(r, want)                                                                                            \
    do {                                                                                                               \
        struct buf text_;                                                                                              \
        buf_init(&text_, alloc_heap());                                                                                \
        rec_text(r, &text_);                                                                                           \
        bool same_ = str_eq(buf_str(&text_), want);                                                                    \
        EXPECT_STR_EQ(buf_str(&text_), want);                                                                          \
        buf_drop(&text_);                                                                                              \
        CHECK(same_);                                                                                                  \
    } while (0)

#define CHECK_CALLS(r, want)                                                                                           \
    do {                                                                                                               \
        struct buf calls_;                                                                                             \
        buf_init(&calls_, alloc_heap());                                                                               \
        rec_calls_without_collect_end(r, &calls_);                                                                     \
        bool same_ = str_eq(buf_str(&calls_), want);                                                                   \
        EXPECT_STR_EQ(buf_str(&calls_), want);                                                                         \
        buf_drop(&calls_);                                                                                             \
        CHECK(same_);                                                                                                  \
    } while (0)

#define REPLACEMENT "\xef\xbf\xbd"

TEST(prints_ascii_and_utf8) {
    struct sessions_input_parser p;
    struct rec t;
    run(&p, &t, STR("ab\xc3\xa9\xe1\x84\x80\xf0\x9f\x98\x80"));
    CHECK_TEXT(&t, STR("ab\xc3\xa9\xe1\x84\x80\xf0\x9f\x98\x80"));
    CHECK_EQ(t.ncells, 5);
    const uint8_t widths[] = {1, 1, 1, 2, 2};
    for (size_t i = 0; i < 5; i++) {
        CHECK_EQ(t.cells[i].data.width, widths[i]);
    }
    done(&p, &t);
}

TEST(bad_utf8_is_one_replacement_each) {
    // A stray continuation, an invalid lead, a sequence cut by ASCII, one with a bad middle.
    struct sessions_input_parser p;
    struct rec t;
    run(&p, &t, STR("\x80|\xff|\xe2\x82x|\xe2x\x82\xac|\xe2\xc3\xac"));
    CHECK_TEXT(&t, STR(REPLACEMENT "|" REPLACEMENT "|" REPLACEMENT "x|" REPLACEMENT "x" REPLACEMENT REPLACEMENT
                       "|" REPLACEMENT));
    done(&p, &t);
}

TEST(escape_mid_utf8_keeps_it_open) {
    // ESC has no handler, so the character stays started: the next continuation completes it.
    struct sessions_input_parser p;
    struct rec t;
    run(&p, &t, STR("\xe2\x82\x1b[m\xac"));
    CHECK_TEXT(&t, STR("\xe2\x82\xac"));
    done(&p, &t);
}

TEST(sgr_sets_the_cell) {
    struct sessions_input_parser p;
    struct rec t;
    run(&p, &t, STR("\x1b[1;4;31;48;5;200;58;2;1;2;3m"));
    const struct sessions_grid_cell *c = &p.cell.cell;
    CHECK_EQ(c->attr, SESSIONS_ATTR_BRIGHT | SESSIONS_ATTR_UNDERSCORE);
    CHECK_EQ(c->fg, 1);
    CHECK_EQ(c->bg, 200 | SESSIONS_COLOUR_FLAG_256);
    CHECK_EQ(c->us, sessions_colour_join_rgb(1, 2, 3));
    done(&p, &t);

    // A missing parameter is 0, a reset; 0 keeps the link.
    run(&p, &t, STR("\x1b]8;;http://x\x1b\\\x1b[1;;3m"));
    CHECK_EQ(p.cell.cell.attr, SESSIONS_ATTR_ITALICS);
    CHECK_EQ(p.cell.cell.link, 1);
    rec_feed(&t, &p, STR("\x1b[m"));
    CHECK(cells_same(&p.cell.cell, &sessions_grid_default_cell));
    done(&p, &t);
}

TEST(sgr_colon_forms) {
    struct sessions_input_parser p;
    struct rec t;
    run(&p, &t, STR("\x1b[4:3m"));
    CHECK_EQ(p.cell.cell.attr, SESSIONS_ATTR_UNDERSCORE_3);
    done(&p, &t);
    run(&p, &t, STR("\x1b[38:2::10:20:30;48:2:1:2:3;58:5:9m"));
    CHECK_EQ(p.cell.cell.fg, sessions_colour_join_rgb(10, 20, 30));
    CHECK_EQ(p.cell.cell.bg, sessions_colour_join_rgb(1, 2, 3));
    CHECK_EQ(p.cell.cell.us, 9 | SESSIONS_COLOUR_FLAG_256);
    done(&p, &t);
    // Bad RGB leaves the colour and reads the values as SGR codes: 300 nothing, 1 bright.
    run(&p, &t, STR("\x1b[38;2;300;1;4m"));
    CHECK_EQ(p.cell.cell.fg, 8);
    CHECK_EQ(p.cell.cell.attr, SESSIONS_ATTR_BRIGHT | SESSIONS_ATTR_UNDERSCORE);
    done(&p, &t);
    // 256 with a missing index is the default.
    run(&p, &t, STR("\x1b[31;38;5m"));
    CHECK_EQ(p.cell.cell.fg, 8);
    done(&p, &t);
}

// CSI with n parameters of 1, then m.
static void sgr_ones(struct buf *b, size_t n) {
    buf_put(b, STR("\x1b["));
    for (size_t i = 0; i < n; i++) {
        buf_put(b, i == 0 ? STR("1") : STR(";1"));
    }
    buf_put_byte(b, 'm');
}

TEST(too_many_or_too_large_parameters_drop_the_sequence) {
    struct sessions_input_parser p;
    struct rec t;
    struct buf b;
    buf_init(&b, alloc_heap());
    sgr_ones(&b, 24);
    run(&p, &t, buf_str(&b));
    CHECK_EQ(p.cell.cell.attr, 0);
    done(&p, &t);
    buf_clear(&b);
    sgr_ones(&b, 23);
    run(&p, &t, buf_str(&b));
    CHECK_EQ(p.cell.cell.attr, SESSIONS_ATTR_BRIGHT);
    done(&p, &t);
    buf_drop(&b);
    run(&p, &t, STR("\x1b[1;2147483648m"));
    CHECK_EQ(p.cell.cell.attr, 0);
    done(&p, &t);
}

TEST(cursor_and_erase) {
    struct sessions_input_parser p;
    struct rec t;
    run(&p, &t, STR("\x1b[5;10H\x1b[3A\x1b[B\x1b[2C\x1b[D\x1b[0K\x1b[2J\x1b[3J\x1b[3;1J\x1b[2;20r"));
    CHECK_CALLS(&t, STR("cursor_move 9 4 true\n"
                        "up 3\n"
                        "down 1\n"
                        "right 2\n"
                        "left 1\n"
                        "el0 8\n"
                        "ed2 8\n"
                        "ed3\n"
                        "region 1 19\n"));
    done(&p, &t);
}

TEST(modes) {
    struct sessions_input_parser p;
    struct rec t;
    run(&p, &t, STR("\x1b[?1;1000;1006;2004h\x1b[?1002h\x1b[4h\x1b[?25l\x1b[?1049h\x1b[?1049l"));
    CHECK_EQ(t.mode, SESSIONS_MODE_WRAP | SESSIONS_MODE_KCURSOR | SESSIONS_MODE_MOUSE_BUTTON | SESSIONS_MODE_MOUSE_SGR |
                         SESSIONS_MODE_BRACKETPASTE | SESSIONS_MODE_INSERT);
    CHECK(rec_has_call(&t, STR("alt_on true")));
    CHECK(rec_has_call(&t, STR("alt_off true")));
    done(&p, &t);
}

TEST(replies_to_queries) {
    struct sessions_input_parser p;
    struct rec t;
    run(&p, &t, STR("\x1b[c\x1b[>c\x1b[5n\x1b[6n\x1b[>q\x1b[18t\x1b[14t\x1b[16t\x1b[?2004$p"));
    CHECK_STR_EQ(buf_str(&t.replies), STR("\x1b[?1;2;4c\x1b[>84;0;0c\x1b[0n\x1b[1;1R\x1bP>|ix 3.6a\x1b\\"
                                          "\x1b[8;24;80t\x1b[4;480;800t\x1b[6;20;10t\x1b[?2004;2$y"));

    // A popup has no tab to give a pixel size from.
    buf_clear(&t.replies);
    t.pane = false;
    sessions_input_parser_drop(&p);
    sessions_input_parser_init(&p, alloc_heap());
    rec_feed(&t, &p, STR("\x1b[14t\x1b[18t"));
    CHECK_STR_EQ(buf_str(&t.replies), STR("\x1b[8;24;80t"));
    done(&p, &t);
}

TEST(decrqss_cursor_style) {
    struct sessions_input_parser p;
    struct rec t;
    run(&p, &t, STR("\x1bP$q q\x1b\\\x1b[3 q\x1bP$q q\x1b\\\x1bP$qm\x1b\\"));
    CHECK_STR_EQ(buf_str(&t.replies), STR("\x1bP1$r q0 q\x1b\\\x1bP1$r q4 q\x1b\\\x1bP0$r\x1b\\"));
    done(&p, &t);
}

TEST(osc_titles_path_and_rename) {
    struct sessions_input_parser p;
    struct rec t;
    run(&p, &t, STR("\x1b]2;hello\x07\x1b]7;file://h/p\x1b\\\x1bkname\x1b\\\x1bk\x1b\\"));
    CHECK_STR_EQ(buf_str(&t.title), STR("hello"));
    CHECK(t.has_path);
    CHECK_STR_EQ(buf_str(&t.path), STR("file://h/p"));
    CHECK_CALLS(&t, STR("title_changed\n"
                        "path_changed true\n"
                        "rename Some(\"name\")\n"
                        "rename None\n"));
    done(&p, &t);

    // A path that isn't printable is ignored; a title isn't set with allow-set-title off.
    sessions_input_parser_init(&p, alloc_heap());
    rec_init(&t);
    rec_option_set(&t, "allow-set-title", 0);
    rec_feed(&t, &p, STR("\x1b]0;x\x07\x1b]7;a\xff"
                         "b\x07"));
    CHECK(t.title.len == 0 && !t.has_path);
    done(&p, &t);
}

TEST(osc_colours) {
    struct sessions_input_parser p;
    struct rec t;
    run(&p, &t, STR("\x1b]10;?\x07\x1b]11;?\x1b\\\x1b]12;?\x07\x1b]4;1;red;2;?\x07"));
    CHECK_STR_EQ(buf_str(&t.replies),
                 STR("\x1b]10;rgb:aaaa/bbbb/cccc\x07\x1b]11;rgb:0000/0000/0000\x1b\\\x1b]12;rgb:0101/0202/0303\x07"));
    CHECK_EQ(t.palette[1], sessions_colour_join_rgb(255, 0, 0));
    CHECK(rec_has_call(&t, STR("full_redraw")));
    done(&p, &t);

    run(&p, &t, STR("\x1b]11;red\x07\x1b]111\x07"));
    CHECK_EQ(t.flags, SESSIONS_PANE_STYLECHANGED | SESSIONS_PANE_THEMECHANGED);
    struct buf want;
    buf_init(&want, alloc_heap());
    buf_format(&want, "palette_bg %d\nfull_redraw\npalette_bg 8\nfull_redraw\n", sessions_colour_join_rgb(255, 0, 0));
    struct buf got;
    buf_init(&got, alloc_heap());
    rec_calls_without_collect_end(&t, &got);
    bool same = str_eq(buf_str(&got), buf_str(&want));
    EXPECT_STR_EQ(buf_str(&got), buf_str(&want));
    buf_drop(&got);
    buf_drop(&want);
    CHECK(same);
    done(&p, &t);
}

TEST(osc_palette_query_asks_the_client) {
    struct sessions_input_parser p;
    struct rec t;
    sessions_input_parser_init(&p, alloc_heap());
    rec_init(&t);
    t.has_client = true;
    t.client = 3;
    // Entry 5 unknown: asked of client 3; DA queued behind it.
    rec_feed(&t, &p, STR("\x1b]4;5;?\x07\x1b[c"));
    CHECK(rec_has_call(&t, STR("query_palette 3 5")));
    CHECK_EQ(t.replies.len, 0);

    struct sessions_input_reply reply = {
        .kind = SESSIONS_INPUT_REQUEST_PALETTE,
        .idx = 5,
        .colour = sessions_colour_join_rgb(1, 2, 3),
    };
    struct sessions_input_parser *parsers[] = {&p};
    size_t i;
    uint64_t seq;
    CHECK(sessions_input_request_reply(parsers, 1, 3, &reply, &i, &seq));
    CHECK_EQ(i, 0);
    sessions_input_answer(&p, &t.t, seq, &reply);
    CHECK_STR_EQ(buf_str(&t.replies), STR("\x1b]4;5;rgb:0101/0202/0303\x07\x1b[?1;2;4c"));
    CHECK_EQ(p.nrequests, 0);
    done(&p, &t);
}

TEST(requests_time_out_and_send_what_queued) {
    struct sessions_input_parser p;
    struct rec t;
    sessions_input_parser_init(&p, alloc_heap());
    rec_init(&t);
    t.has_client = true;
    t.client = 1;
    rec_option_set(&t, "get-clipboard", 2);
    rec_feed(&t, &p, STR("\x1b]52;c;?\x07\x1b[5n"));
    CHECK(rec_has_call(&t, STR("query_clipboard 1")));
    uint64_t deadline;
    CHECK(sessions_input_deadline(&p, &deadline));
    CHECK_EQ(deadline, t.now + 100);

    t.now += 100;
    sessions_input_timer(&p, &t.t);
    CHECK_EQ(t.replies.len, 0);
    CHECK(sessions_input_deadline(&p, &deadline));
    CHECK_EQ(deadline, t.now + 100);
    t.now += 401;
    sessions_input_timer(&p, &t.t);
    CHECK_STR_EQ(buf_str(&t.replies), STR("\x1b[0n"));
    CHECK(!sessions_input_deadline(&p, &deadline));
    done(&p, &t);
}

TEST(osc_52_sets_and_answers_the_clipboard) {
    struct sessions_input_parser p;
    struct rec t;
    run(&p, &t, STR("\x1b]52;cx;aGVsbG8=\x07"));
    CHECK_CALLS(&t, STR("selection c hello\n"));
    CHECK_EQ(t.npastes, 1);
    CHECK_STR_EQ(buf_str(&t.pastes[0]), STR("hello"));
    done(&p, &t);

    run(&p, &t, STR("\x1b]52;c;aGVsbG8=\x07\x1b]52;c;?\x1b\\"));
    CHECK_STR_EQ(buf_str(&t.replies), STR("\x1b]52;;aGVsbG8=\x1b\\"));
    done(&p, &t);

    // set-clipboard other than on, and bad base64, set nothing.
    sessions_input_parser_init(&p, alloc_heap());
    rec_init(&t);
    rec_option_set(&t, "set-clipboard", 1);
    rec_feed(&t, &p, STR("\x1b]52;c;aGVsbG8=\x07"));
    CHECK_EQ(t.npastes, 0);
    done(&p, &t);
    run(&p, &t, STR("\x1b]52;c;a!==\x07"));
    CHECK_EQ(t.npastes, 0);
    done(&p, &t);
}

TEST(osc_8_hyperlinks) {
    struct sessions_input_parser p;
    struct rec t;
    run(&p, &t, STR("\x1b]8;id=x:foo=1;http://a\x1b\\"));
    CHECK_EQ(p.cell.cell.link, 1);
    CHECK_EQ(t.nlinks, 1);
    CHECK_STR_EQ(buf_str(&t.links[0].uri), STR("http://a"));
    CHECK(t.links[0].has_id);
    CHECK_STR_EQ(buf_str(&t.links[0].id), STR("x"));
    done(&p, &t);
    run(&p, &t, STR("\x1b]8;;http://a\x1b\\\x1b]8;;\x1b\\"));
    CHECK_EQ(p.cell.cell.link, 0);
    done(&p, &t);
    // Two ids: a bad sequence, no link.
    run(&p, &t, STR("\x1b]8;id=a:id=b;http://a\x1b\\"));
    CHECK_EQ(p.cell.cell.link, 0);
    done(&p, &t);
}

TEST(osc_133_and_104) {
    struct sessions_input_parser p;
    struct rec t;
    run(&p, &t, STR("\x1b]133;A\x07\x1b]133;C\x07"));
    CHECK_CALLS(&t, STR("line_flags 0 0x8\nline_flags 0 0x10\n"));
    done(&p, &t);
    run(&p, &t, STR("\x1b]4;3;red\x07\x1b]104;3;x\x07"));
    CHECK_EQ(t.palette[3], -1);
    done(&p, &t);
    run(&p, &t, STR("\x1b]104\x07"));
    CHECK_CALLS(&t, STR("palette_clear\nfull_redraw\n"));
    done(&p, &t);
}

TEST(dcs_passthrough_and_sixel) {
    struct sessions_input_parser p;
    struct rec t;
    run(&p, &t, STR("\x1bPtmux;\x1b\x1b]0;x\x07\x1b\\"));
    CHECK_CALLS(&t, STR(""));
    done(&p, &t);
    sessions_input_parser_init(&p, alloc_heap());
    rec_init(&t);
    rec_option_set(&t, "allow-passthrough", 2);
    rec_feed(&t, &p, STR("\x1bPtmux;\x1b\x1b]0;x\x07\x1b\\\x1bP0;1;0q#0~\x1b\\"));
    CHECK_CALLS(&t, STR("raw \x1b]0;x\x07 true\nsixel 4 1 8\n"));
    done(&p, &t);
}

TEST(apc_kitty_at_protocol_and_title) {
    struct sessions_input_parser p;
    struct rec t;
    run(&p, &t, STR("\x1b_Ga=q\x1b\\\x1b_at;spare\x1b\\\x1b_title\x1b\\"));
    CHECK_STR_EQ(buf_str(&t.replies), STR("\x1b_Gi=1;OK\x1b\\"));
    CHECK_STR_EQ(buf_str(&t.title), STR("title"));
    CHECK_CALLS(&t, STR("kitty a=q\ntitle_changed\n"));
    done(&p, &t);
}

// The text with the spaces either side taken off (str::trim).
static str trimmed(str s) {
    size_t start = 0;
    while (start < s.len && s.ptr[start] == ' ') {
        start++;
    }
    size_t end = s.len;
    while (end > start && s.ptr[end - 1] == ' ') {
        end--;
    }
    return str_slice(s, start, end - start);
}

TEST(rep_repeats_the_last_character) {
    struct sessions_input_parser p;
    struct rec t;
    run(&p, &t, STR("x\x1b[3b"));
    CHECK_TEXT(&t, STR("xxxx"));
    done(&p, &t);
    // Not after a control.
    run(&p, &t, STR("x\r\x1b[3b"));
    CHECK_TEXT(&t, STR("x"));
    done(&p, &t);
    // Clipped at the end of the line.
    struct buf b;
    buf_init(&b, alloc_heap());
    for (size_t i = 0; i < 77; i++) {
        buf_put_byte(&b, ' ');
    }
    buf_put(&b, STR("x\x1b[9b"));
    run(&p, &t, buf_str(&b));
    buf_drop(&b);
    struct buf text;
    buf_init(&text, alloc_heap());
    rec_text(&t, &text);
    bool same = str_eq(trimmed(buf_str(&text)), STR("xxx"));
    EXPECT_STR_EQ(trimmed(buf_str(&text)), STR("xxx"));
    buf_drop(&text);
    CHECK(same);
    done(&p, &t);
}

TEST(charset_and_tabs) {
    struct sessions_input_parser p;
    struct rec t;
    run(&p, &t, STR("\x1b(0q\x0eq\x0fq\x1b)0\x0eq"));
    CHECK_EQ(t.ncells, 4);
    const bool charset[] = {true, false, true, true};
    for (size_t i = 0; i < 4; i++) {
        CHECK_EQ((t.cells[i].attr & SESSIONS_ATTR_CHARSET) != 0, charset[i]);
    }
    done(&p, &t);

    // A tab over blanks is one tab cell; with a stop set by HTS and cleared by TBC.
    run(&p, &t, STR("ab\t"));
    CHECK_EQ(t.ncells, 3);
    CHECK_EQ(t.cells[2].data.width, 6);
    done(&p, &t);
    // With no stops the tab is to the last column, wider than a tab cell holds: the cursor moves
    // and nothing is written.
    run(&p, &t, STR("\x1b[3g\t"));
    CHECK_EQ(t.ncells, 0);
    CHECK_EQ(t.cx, 79);
    done(&p, &t);
}

TEST(save_and_restore_cursor) {
    struct sessions_input_parser p;
    struct rec t;
    run(&p, &t,
        STR("\x1b[4;5H\x1b[31m\x1b"
            "7\x1b[m\x1b[H\x1b"
            "8"));
    CHECK_EQ(p.cell.cell.fg, 1);
    struct buf calls;
    buf_init(&calls, alloc_heap());
    rec_calls_without_collect_end(&t, &calls);
    bool last = str_ends_with(buf_str(&calls), STR("\ncursor_move 4 3 false\n"));
    if (!last) {
        // Shows the calls.
        EXPECT_STR_EQ(buf_str(&calls), STR("...\ncursor_move 4 3 false\n"));
    }
    buf_drop(&calls);
    CHECK(last);
    done(&p, &t);
}

TEST(extended_keys_modes) {
    struct sessions_input_parser p;
    struct rec t;
    run(&p, &t, STR("\x1b[>4;2m"));
    CHECK_EQ(t.mode & SESSIONS_EXTENDED_KEY_MODES, SESSIONS_MODE_KEYS_EXTENDED_2);
    done(&p, &t);
    run(&p, &t, STR("\x1b[>4;2m\x1b[>4n"));
    CHECK_EQ(t.mode & SESSIONS_EXTENDED_KEY_MODES, 0);
    done(&p, &t);
    sessions_input_parser_init(&p, alloc_heap());
    rec_init(&t);
    rec_option_set(&t, "extended-keys", 2);
    rec_feed(&t, &p, STR("\x1b[>4n"));
    CHECK_EQ(t.mode & SESSIONS_EXTENDED_KEY_MODES, SESSIONS_MODE_KEYS_EXTENDED);
    done(&p, &t);
}

TEST(theme_and_sync) {
    struct sessions_input_parser p;
    struct rec t;
    sessions_input_parser_init(&p, alloc_heap());
    rec_init(&t);
    t.theme = SESSIONS_THEME_DARK;
    t.flags = SESSIONS_PANE_THEMECHANGED;
    rec_feed(&t, &p, STR("\x1b[?996n\x1b[?2026h\x1b[?2026l"));
    CHECK_STR_EQ(buf_str(&t.replies), STR("\x1b[?997;1n"));
    CHECK_EQ(t.flags, SESSIONS_PANE_REDRAW);
    CHECK(rec_has_call(&t, STR("start_sync")));
    done(&p, &t);
}

TEST(strings_time_out_to_ground) {
    struct sessions_input_parser p;
    struct rec t;
    run(&p, &t, STR("\x1b]0;never ended"));
    CHECK_EQ(sessions_input_state(&p), SESSIONS_INPUT_OSC_STRING);
    CHECK_STR_EQ(sessions_input_pending(&p), STR("\x1b]0;never ended"));
    uint64_t deadline;
    CHECK(sessions_input_deadline(&p, &deadline));
    CHECK_EQ(deadline, t.now + 5000);
    t.now += 5000;
    sessions_input_timer(&p, &t.t);
    CHECK_EQ(sessions_input_state(&p), SESSIONS_INPUT_GROUND);
    CHECK_EQ(t.title.len, 0);
    rec_feed(&t, &p, STR("ok"));
    CHECK_TEXT(&t, STR("ok"));
    // input_reset doesn't enter ground, so what was read stays pending until the next sequence's
    // end, as in input.c.
    CHECK_STR_EQ(sessions_input_pending(&p), STR("\x1b]0;never ended"));
    rec_feed(&t, &p, STR("\x1b[m"));
    CHECK_EQ(sessions_input_pending(&p).len, 0);
    done(&p, &t);
}

TEST(ground_from_can_and_sub) {
    struct sessions_input_parser p;
    struct rec t;
    run(&p, &t, STR("\x1b[31\x18m"));
    CHECK_EQ(p.cell.cell.fg, 8);
    CHECK_TEXT(&t, STR("m"));
    done(&p, &t);
}

TEST(string_past_the_buffer_size_is_discarded) {
    struct sessions_input_parser p;
    struct rec t;
    sessions_input_parser_init(&p, alloc_heap());
    rec_init(&t);
    rec_option_set(&t, "input-buffer-size", 64);
    struct buf b;
    buf_init(&b, alloc_heap());
    buf_put(&b, STR("\x1b]0;"));
    for (size_t i = 0; i < 80; i++) {
        buf_put_byte(&b, 'x');
    }
    buf_put_byte(&b, '\x07');
    rec_feed(&t, &p, buf_str(&b));
    CHECK_EQ(t.title.len, 0);
    buf_clear(&b);
    buf_put(&b, STR("\x1b]0;"));
    for (size_t i = 0; i < 50; i++) {
        buf_put_byte(&b, 'y');
    }
    buf_put_byte(&b, '\x07');
    rec_feed(&t, &p, buf_str(&b));
    buf_drop(&b);
    CHECK_EQ(t.title.len, 50);
    done(&p, &t);
}

TEST(handover_round_trip_mid_sequence) {
    struct sessions_hyperlinks *hl = sessions_hyperlinks_new(alloc_heap());
    struct sessions_input_parser p;
    struct rec t;
    run(&p, &t,
        STR("\x1b[1;32m\x1b"
            "7\x1b[4;2"));
    p.cell.cell.link = sessions_hyperlinks_put(hl, STR("http://l"), STR("k"));
    struct buf w;
    buf_init(&w, alloc_heap());
    sessions_input_handover_save(&p, &w, hl);
    done(&p, &t);
    sessions_hyperlinks_drop(hl);

    // One object: its length, then the cell's character as data.
    CHECK_GE(w.len, 9);
    const uint8_t *bytes = (const uint8_t *)w.ptr;
    size_t len = (size_t)bytes[0] | (size_t)bytes[1] << 8 | (size_t)bytes[2] << 16 | (size_t)bytes[3] << 24;
    CHECK_EQ(len, w.len - 4);
    CHECK_STR_EQ(str_slice(buf_str(&w), 4, 5), STR("\x01\x00\x00\x00 "));

    struct sessions_hyperlinks *hl2 = sessions_hyperlinks_new(alloc_heap());
    struct sessions_input_parser q;
    sessions_input_parser_init(&q, alloc_heap());
    struct sessions_wire_reader r = sessions_wire_reader_init(buf_str(&w));
    sessions_input_handover_restore(&q, &r, hl2);
    CHECK(!r.error);
    buf_drop(&w);
    CHECK_EQ(sessions_input_state(&q), SESSIONS_INPUT_CSI_PARAMETER);
    CHECK_EQ(q.cell.cell.attr, SESSIONS_ATTR_BRIGHT);
    CHECK_EQ(q.cell.cell.fg, 2);
    struct sessions_hyperlink h;
    sessions_hyperlink_init(&h, alloc_heap());
    CHECK(sessions_hyperlinks_get(hl2, q.cell.cell.link, &h));
    CHECK_STR_EQ(buf_str(&h.uri), STR("http://l"));
    sessions_hyperlink_drop(&h);
    sessions_hyperlinks_drop(hl2);

    // The rest of the sequence finishes in the restored parser.
    rec_init(&t);
    rec_feed(&t, &q, STR("H"));
    CHECK_CALLS(&t, STR("cursor_move 1 3 true\n"));
    done(&q, &t);
}

TEST(handover_mid_utf8_continues) {
    struct sessions_input_parser p;
    struct rec t;
    run(&p, &t, STR("\xe2\x82"));
    struct buf w;
    buf_init(&w, alloc_heap());
    sessions_input_handover_save(&p, &w, nullptr);
    done(&p, &t);
    struct sessions_input_parser q;
    sessions_input_parser_init(&q, alloc_heap());
    struct sessions_wire_reader r = sessions_wire_reader_init(buf_str(&w));
    sessions_input_handover_restore(&q, &r, nullptr);
    buf_drop(&w);
    rec_init(&t);
    rec_feed(&t, &q, STR("\xac"));
    CHECK_TEXT(&t, STR("\xe2\x82\xac"));
    done(&q, &t);
}

// The key encoding's world in the tests: backspace is DEL, extended-keys-format as given.
static int64_t keys_env_option(void *self, str name) {
    const int64_t *format = self;
    if (str_eq(name, STR("backspace"))) {
        return 0x7f;
    }
    if (str_eq(name, STR("extended-keys-format"))) {
        return *format;
    }
    return 0;
}

static void keys_env_unicode(void *self, uint32_t uc, struct buf *out) {
    (void)self;
    struct sessions_utf8_data ud = sessions_utf8_to_data(uc);
    buf_put(out, sessions_utf8_bytes(&ud));
}

// A key's bytes in mode, with extended-keys-format fmt, and whether it could be sent.
static bool key_bytes(uint32_t mode, platform_key_code key, int64_t fmt, struct buf *out) {
    struct sessions_input_key_env env = {
        .global_option = keys_env_option,
        .unicode_bytes = keys_env_unicode,
        .self = &fmt,
    };
    buf_clear(out);
    return sessions_input_key(mode, &env, out, key) == status_ok;
}

#define CHECK_KEY(mode, key, fmt, ok, want)                                                                            \
    do {                                                                                                               \
        bool ok_ = key_bytes(mode, key, fmt, &out);                                                                    \
        bool same_ = ok_ == (ok) && str_eq(buf_str(&out), want);                                                       \
        EXPECT_EQ(ok_, ok);                                                                                            \
        EXPECT_STR_EQ(buf_str(&out), want);                                                                            \
        if (!same_) {                                                                                                  \
            buf_drop(&out);                                                                                            \
        }                                                                                                              \
        CHECK(same_);                                                                                                  \
    } while (0)

TEST(keys_standard_and_extended) {
    struct buf out;
    buf_init(&out, alloc_heap());
    CHECK_KEY(0, 'a', 0, true, STR("a"));
    CHECK_KEY(0, 'a' | PLATFORM_KEYC_CTRL, 0, true, STR("\x01"));
    CHECK_KEY(0, 'a' | PLATFORM_KEYC_META, 0, true, STR("\x1b"
                                                         "a"));
    CHECK_KEY(0, ' ' | PLATFORM_KEYC_CTRL, 0, true, STR("\0"));
    CHECK_KEY(0, '2' | PLATFORM_KEYC_CTRL, 0, true, STR("\0"));
    CHECK_KEY(0, '/' | PLATFORM_KEYC_CTRL, 0, true, STR("\x1f"));
    CHECK_KEY(0, PLATFORM_KEYC_BSPACE, 0, true, STR("\x7f"));
    CHECK_KEY(0, PLATFORM_KEYC_UP, 0, true, STR("\x1b[A"));
    CHECK_KEY(SESSIONS_MODE_KCURSOR, PLATFORM_KEYC_UP | PLATFORM_KEYC_CURSOR, 0, true, STR("\x1bOA"));
    CHECK_KEY(0, PLATFORM_KEYC_UP | PLATFORM_KEYC_CURSOR, 0, true, STR("\x1b[A"));
    CHECK_KEY(0, PLATFORM_KEYC_UP | PLATFORM_KEYC_CTRL, 0, true, STR("\x1b[1;5A"));
    CHECK_KEY(0, PLATFORM_KEYC_F5 | PLATFORM_KEYC_SHIFT | PLATFORM_KEYC_META | PLATFORM_KEYC_IMPLIED_META, 0, true,
              STR("\x1b[15;4~"));
    CHECK_KEY(0, PLATFORM_KEYC_KP_ENTER | PLATFORM_KEYC_KEYPAD, 0, true, STR("\r"));
    CHECK_KEY(SESSIONS_MODE_KKEYPAD, PLATFORM_KEYC_KP_ENTER | PLATFORM_KEYC_KEYPAD, 0, true, STR("\x1bOM"));
    CHECK_KEY(0, PLATFORM_KEYC_PASTE_START, 0, true, STR(""));
    CHECK_KEY(SESSIONS_MODE_BRACKETPASTE, PLATFORM_KEYC_PASTE_START, 0, true, STR("\x1b[200~"));
    CHECK_KEY(0, PLATFORM_KEYC_BTAB | PLATFORM_KEYC_SHIFT, 0, true, STR("\x1b[Z"));
    CHECK_KEY(SESSIONS_MODE_KEYS_EXTENDED_2, PLATFORM_KEYC_BTAB, 1, true, STR("\x1b[27;2;9~"));
    CHECK_KEY(SESSIONS_MODE_KEYS_EXTENDED_2, 'a' | PLATFORM_KEYC_CTRL, 0, true, STR("\x1b[97;5u"));
    CHECK_KEY(SESSIONS_MODE_KEYS_EXTENDED_2, 'a' | PLATFORM_KEYC_CTRL, 1, true, STR("\x1b[27;5;97~"));
    // Mode 1 keeps Ctrl+a standard and extends Ctrl+Enter.
    CHECK_KEY(SESSIONS_MODE_KEYS_EXTENDED, 'a' | PLATFORM_KEYC_CTRL, 0, true, STR("\x01"));
    CHECK_KEY(SESSIONS_MODE_KEYS_EXTENDED, '\r' | PLATFORM_KEYC_CTRL, 0, true, STR("\x1b[13;5u"));
    // Standard mode can't send Ctrl+!; the world's own keys send nothing.
    CHECK_KEY(0, '!' | PLATFORM_KEYC_CTRL, 0, true, STR("1"));
    CHECK_KEY(0, '#' | PLATFORM_KEYC_CTRL, 0, false, STR(""));
    CHECK_KEY(0, PLATFORM_KEYC_FOCUS_IN, 0, true, STR(""));
    // Literal and Unicode keys.
    struct sessions_utf8_data ud;
    CHECK(sessions_utf8_from_codepoint(0x20ac, &ud));
    sessions_utf8_char euro;
    CHECK(sessions_utf8_from_data(&ud, &euro));
    CHECK_KEY(0, euro, 0, true, STR("\xe2\x82\xac"));
    CHECK_KEY(SESSIONS_MODE_KEYS_EXTENDED_2, euro | PLATFORM_KEYC_CTRL, 0, true, STR("\x1b[8364;5u"));
    buf_drop(&out);
}

static int64_t literal_env_option(void *self, str name) {
    (void)self;
    (void)name;
    return 0;
}

static void literal_env_unicode(void *self, uint32_t uc, struct buf *out) {
    (void)self;
    (void)uc;
    (void)out;
}

TEST(literal_key_is_one_byte) {
    struct sessions_input_key_env env = {
        .global_option = literal_env_option,
        .unicode_bytes = literal_env_unicode,
    };
    struct buf out;
    buf_init(&out, alloc_heap());
    bool ok = sessions_input_key(0, &env, &out, 0xe9 | PLATFORM_KEYC_LITERAL) == status_ok;
    bool same = str_eq(buf_str(&out), STR("\xe9"));
    buf_drop(&out);
    CHECK(ok);
    CHECK(same);
}

#define CHECK_MOUSE(mode, m, x, y, want)                                                                               \
    do {                                                                                                               \
        buf_clear(&out);                                                                                               \
        bool some_ = sessions_input_key_get_mouse(mode, m, x, y, &out);                                                \
        bool same_ = some_ && str_eq(buf_str(&out), want);                                                             \
        EXPECT(some_);                                                                                                 \
        EXPECT_STR_EQ(buf_str(&out), want);                                                                            \
        if (!same_) {                                                                                                  \
            buf_drop(&out);                                                                                            \
        }                                                                                                              \
        CHECK(same_);                                                                                                  \
    } while (0)

#define CHECK_MOUSE_NONE(mode, m, x, y)                                                                                \
    do {                                                                                                               \
        buf_clear(&out);                                                                                               \
        bool some_ = sessions_input_key_get_mouse(mode, m, x, y, &out);                                                \
        if (some_) {                                                                                                   \
            buf_drop(&out);                                                                                            \
        }                                                                                                              \
        CHECK(!some_);                                                                                                 \
    } while (0)

#define CHECK_MOUSE_SOME(mode, m, x, y)                                                                                \
    do {                                                                                                               \
        buf_clear(&out);                                                                                               \
        bool some_ = sessions_input_key_get_mouse(mode, m, x, y, &out);                                                \
        if (!some_) {                                                                                                  \
            buf_drop(&out);                                                                                            \
        }                                                                                                              \
        CHECK(some_);                                                                                                  \
    } while (0)

TEST(mouse_encodings) {
    struct buf out;
    buf_init(&out, alloc_heap());
    struct sessions_mouse m = {.b = 0, .lb = 3, .sgr_b = 0, .sgr_type = 'M'};
    CHECK_MOUSE_NONE(0, &m, 1, 2);
    CHECK_MOUSE(SESSIONS_MODE_MOUSE_STANDARD, &m, 1, 2, STR("\x1b[M \"#"));
    CHECK_MOUSE(SESSIONS_MODE_MOUSE_STANDARD | SESSIONS_MODE_MOUSE_SGR, &m, 1, 2, STR("\x1b[<0;2;3M"));
    // Not SGR from the terminal: X10 even in 1006.
    struct sessions_mouse x10 = m;
    x10.sgr_type = ' ';
    CHECK_MOUSE(SESSIONS_MODE_MOUSE_STANDARD | SESSIONS_MODE_MOUSE_SGR, &x10, 1, 2, STR("\x1b[M \"#"));
    // Clamped past 223 in X10; UTF-8 in 1005.
    CHECK_MOUSE(SESSIONS_MODE_MOUSE_STANDARD, &x10, 300, 0, STR("\x1b[M \xff!"));
    CHECK_MOUSE(SESSIONS_MODE_MOUSE_STANDARD | SESSIONS_MODE_MOUSE_UTF8, &x10, 300, 0, STR("\x1b[M \xc5\x8d!"));
    // A drag needs button or all mode; a drag release needs all mode.
    struct sessions_mouse drag = x10;
    drag.b = 32;
    CHECK_MOUSE_NONE(SESSIONS_MODE_MOUSE_STANDARD, &drag, 0, 0);
    CHECK_MOUSE_SOME(SESSIONS_MODE_MOUSE_BUTTON, &drag, 0, 0);
    struct sessions_mouse up = {.b = 35, .lb = 3, .sgr_b = 35, .sgr_type = 'm'};
    CHECK_MOUSE_NONE(SESSIONS_MODE_MOUSE_BUTTON, &up, 0, 0);
    CHECK_MOUSE_SOME(SESSIONS_MODE_MOUSE_ALL, &up, 0, 0);
    buf_drop(&out);
}

TEST(a_synchronized_updates_end_alone_draws_nothing) {
    CHECK(sessions_input_is_sync_end(STR("\x1b[?2026l")));
    CHECK(!sessions_input_is_sync_end(STR("\x1b[?2026h")));
    CHECK(!sessions_input_is_sync_end(STR("\x1b[?2026lx")));
    CHECK(!sessions_input_is_sync_end(STR("")));
}
