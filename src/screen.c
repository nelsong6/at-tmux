// The screen: a grid with a cursor, a scroll region, modes, tab stops, a selection, titles,
// images and the alternate screen; resizing, reflowing and the hidden text.
//
// From tmux's screen.c:
// Copyright (c) 2007 Nicholas Marriott <nicholas.marriott@gmail.com>
// ISC licence: see COPYING.
#include "sessions/screen.h"

#include "sessions/colour.h"
#include "sessions/hyperlinks.h"
#include "sessions/screen_write.h"
#include "sessions/utf8.h"

#include "platform.h"

#include <string.h>

// The two global options the screen reads, as the options last mirrored them.
static struct platform_mutex screen_options_lock = PLATFORM_MUTEX_INIT;
static int64_t screen_extended_keys_value;
static bool screen_vs_always_wide;

void sessions_screen_set_extended_keys(int64_t v) {
    platform_mutex_lock(&screen_options_lock);
    screen_extended_keys_value = v;
    platform_mutex_unlock(&screen_options_lock);
}

int64_t sessions_screen_extended_keys(void) {
    platform_mutex_lock(&screen_options_lock);
    int64_t v = screen_extended_keys_value;
    platform_mutex_unlock(&screen_options_lock);
    return v;
}

void sessions_screen_set_variation_selector_always_wide(bool v) {
    platform_mutex_lock(&screen_options_lock);
    screen_vs_always_wide = v;
    platform_mutex_unlock(&screen_options_lock);
}

bool sessions_screen_variation_selector_always_wide(void) {
    platform_mutex_lock(&screen_options_lock);
    bool v = screen_vs_always_wide;
    platform_mutex_unlock(&screen_options_lock);
    return v;
}

void sessions_screen_init(struct sessions_screen *s, struct allocator *a, uint32_t sx, uint32_t sy, uint32_t hlimit) {
    *s = (struct sessions_screen){
        .a = a,
        .cstyle = SESSIONS_SCREEN_CURSOR_DEFAULT,
        .default_cstyle = SESSIONS_SCREEN_CURSOR_DEFAULT,
        .ccolour = -1,
        .default_ccolour = -1,
        .mode = SESSIONS_MODE_CURSOR,
        .saved_cx = UINT32_MAX,
        .saved_cy = UINT32_MAX,
        .saved_cell = sessions_grid_default_cell,
    };
    buf_init(&s->title, a);
    buf_init(&s->path, a);
    sessions_grid_init(&s->grid, a, sx, sy, hlimit);
    sessions_images_init(&s->images, a);
    sessions_screen_reinit(s);
}

static void screen_drop_saved_grid(struct sessions_screen *s) {
    if (s->saved_grid != nullptr) {
        sessions_grid_drop(s->saved_grid);
        ALLOC_DROP(s->a, s->saved_grid, 1);
        s->saved_grid = nullptr;
    }
}

static void screen_drop_titles(struct sessions_screen *s) {
    for (size_t i = 0; i < s->ntitles; i++) {
        buf_drop(&s->titles[i]);
    }
    s->ntitles = 0;
}

static void screen_drop_hidden_text(struct sessions_screen *s) {
    for (size_t i = 0; i < s->nhidden_text; i++) {
        buf_drop(&s->hidden_text[i]);
    }
    ALLOC_DROP(s->a, s->hidden_text, s->nhidden_text);
    s->hidden_text = nullptr;
    s->nhidden_text = 0;
}

static void screen_drop_write_list(struct sessions_screen *s) {
    if (s->write_list != nullptr) {
        sessions_screen_write_free_list(s->a, s->write_list, s->nwrite_list);
        s->write_list = nullptr;
        s->nwrite_list = 0;
    }
}

void sessions_screen_drop(struct sessions_screen *s) {
    buf_drop(&s->title);
    buf_drop(&s->path);
    screen_drop_titles(s);
    ALLOC_DROP(s->a, s->titles, s->titles_cap);
    s->titles = nullptr;
    s->titles_cap = 0;
    sessions_grid_drop(&s->grid);
    screen_drop_saved_grid(s);
    ALLOC_DROP(s->a, s->tabs, s->ntabs);
    s->tabs = nullptr;
    s->ntabs = 0;
    sessions_images_drop(&s->images);
    screen_drop_write_list(s);
    sessions_hyperlinks_drop(s->hyperlinks);
    s->hyperlinks = nullptr;
    screen_drop_hidden_text(s);
}

bool sessions_screen_is_alternate(const struct sessions_screen *s) {
    return s->saved_grid != nullptr;
}

void sessions_screen_reinit(struct sessions_screen *s) {
    s->cx = 0;
    s->cy = 0;
    s->rupper = 0;
    s->rlower = s->grid.sy - 1;
    s->mode = SESSIONS_MODE_CURSOR | SESSIONS_MODE_WRAP | (s->mode & SESSIONS_MODE_CRLF);
    if (sessions_screen_extended_keys() == 2) {
        s->mode = (s->mode & ~SESSIONS_EXTENDED_KEY_MODES) | SESSIONS_MODE_KEYS_EXTENDED;
    }
    if (sessions_screen_is_alternate(s)) {
        sessions_screen_alternate_off(s, nullptr, false);
    }
    s->saved_cx = UINT32_MAX;
    s->saved_cy = UINT32_MAX;
    sessions_screen_reset_tabs(s);
    sessions_grid_clear_lines(&s->grid, s->grid.hsize, s->grid.sy, 8);
    sessions_screen_clear_selection(s);
    screen_drop_titles(s);
    (void)sessions_images_free_all(&s->images);
    sessions_screen_reset_hyperlinks(s);
}

bool sessions_screen_is_blank(const struct sessions_screen *s) {
    const struct sessions_grid *gd = &s->grid;
    for (uint32_t y = 0; y < gd->sy; y++) {
        const struct sessions_grid_line *gl = sessions_grid_peek_line(gd, gd->hsize + y);
        uint32_t used = gl == nullptr ? 0 : gl->cellused;
        for (uint32_t x = 0; x < used; x++) {
            struct sessions_grid_cell gc;
            sessions_grid_get_cell(gd, x, gd->hsize + y, &gc);
            if (!sessions_grid_cells_equal(&gc, &sessions_grid_default_cell)) {
                return false;
            }
        }
    }
    return true;
}

void sessions_screen_reset_hyperlinks(struct sessions_screen *s) {
    if (s->hyperlinks == nullptr) {
        s->hyperlinks = sessions_hyperlinks_new(s->a);
    } else {
        sessions_hyperlinks_reset(s->hyperlinks);
    }
}

void sessions_screen_reset_tabs(struct sessions_screen *s) {
    size_t sx = s->grid.sx;
    ALLOC_DROP(s->a, s->tabs, s->ntabs);
    s->tabs = ALLOC(s->a, bool, sx);
    s->ntabs = sx;
    for (size_t i = 0; i < sx; i++) {
        s->tabs[i] = i != 0 && i % 8 == 0;
    }
}

void sessions_screen_set_default_cursor(struct sessions_screen *s, int32_t colour, uint32_t style) {
    s->default_ccolour = colour;
    s->default_mode = 0;
    sessions_screen_set_cursor_style(style, &s->default_cstyle, &s->default_mode);
}

void sessions_screen_set_cursor_colour(struct sessions_screen *s, int32_t colour) {
    s->ccolour = colour;
}

bool sessions_screen_set_title(struct sessions_screen *s, str title) {
    if (!sessions_utf8_isvalid(title)) {
        return false;
    }
    buf_clear(&s->title);
    buf_put(&s->title, title);
    return true;
}

uint32_t sessions_screen_line_size_x(const struct sessions_screen *s, uint32_t py) {
    uint32_t sx = s->grid.sx;
    uint32_t y = s->grid.hsize + py;
    int32_t flags = y < s->grid.lines ? s->grid.linedata[y].flags : 0;
    if ((flags & SESSIONS_GRID_LINE_SIZE) != 0 && sx > 1) {
        return sx / 2;
    }
    return sx;
}

void sessions_screen_set_hidden_text(struct sessions_screen *s, const str *items, size_t count) {
    screen_drop_hidden_text(s);
    if (count == 0) {
        return;
    }
    s->hidden_text = ALLOC(s->a, struct buf, count);
    for (size_t i = 0; i < count; i++) {
        buf_init(&s->hidden_text[i], s->a);
        buf_put(&s->hidden_text[i], items[i]);
    }
    s->nhidden_text = count;
}

bool sessions_screen_hides_text(const struct sessions_screen *s) {
    return s->nhidden_text > 0;
}

bool sessions_screen_hidden_text(struct sessions_screen *s, uint32_t py, uint32_t *start, uint32_t *end) {
    if (!sessions_screen_hides_text(s)) {
        return false;
    }
    struct sessions_grid *gd = &s->grid;
    uint32_t used = sessions_grid_get_line(gd, gd->hsize + py)->cellused;
    uint32_t first = 0;
    struct sessions_grid_cell gc;
    while (first < used) {
        sessions_grid_view_get_cell(gd, first, py, &gc);
        if (!str_eq(sessions_utf8_bytes(&gc.data), STR(" "))) {
            break;
        }
        first++;
    }
    for (size_t t = 0; t < s->nhidden_text; t++) {
        str text = buf_str(&s->hidden_text[t]);
        if (text.len == 0) {
            continue;
        }
        size_t off = 0;
        uint32_t x = first;
        while (x < used && off < text.len) {
            sessions_grid_view_get_cell(gd, x, py, &gc);
            if ((gc.flags & SESSIONS_GRID_FLAG_PADDING) != 0) {
                x++;
                continue;
            }
            str d = sessions_utf8_bytes(&gc.data);
            if (d.len > text.len - off || !str_eq(str_slice(text, off, d.len), d)) {
                break;
            }
            off += d.len;
            x++;
        }
        if (off != text.len) {
            continue;
        }
        while (x < used) {
            sessions_grid_view_get_cell(gd, x, py, &gc);
            if ((gc.flags & SESSIONS_GRID_FLAG_PADDING) == 0) {
                break;
            }
            x++;
        }
        sessions_grid_get_line(gd, gd->hsize + py)->flags |= SESSIONS_GRID_LINE_HIDDEN_TEXT;
        *start = first;
        *end = x;
        return true;
    }
    return false;
}

void sessions_screen_set_path(struct sessions_screen *s, str path) {
    buf_clear(&s->path);
    sessions_utf8_strvis(&s->path, path, SESSIONS_VIS_OCTAL | SESSIONS_VIS_CSTYLE | SESSIONS_VIS_TAB | SESSIONS_VIS_NL);
    s->has_path = true;
}

void sessions_screen_push_title(struct sessions_screen *s) {
    if (s->ntitles == s->titles_cap) {
        size_t cap = s->titles_cap == 0 ? 4 : s->titles_cap * 2;
        s->titles = s->titles == nullptr ? ALLOC(s->a, struct buf, cap) : ALLOC_RESIZE(s->a, s->titles, s->titles_cap, cap);
        s->titles_cap = cap;
    }
    struct buf *t = &s->titles[s->ntitles++];
    buf_init(t, s->a);
    buf_put(t, buf_str(&s->title));
}

void sessions_screen_pop_title(struct sessions_screen *s) {
    if (s->ntitles == 0) {
        return;
    }
    struct buf t = s->titles[--s->ntitles];
    (void)sessions_screen_set_title(s, buf_str(&t));
    buf_drop(&t);
}

// screen_resize_y: shrinking deletes empty lines below the cursor, then pushes lines into the
// history (or deletes them without one); growing pulls back scrolled history, then adds blanks.
static void screen_resize_y(struct sessions_screen *s, uint32_t sy, bool eat_empty, uint32_t *cy) {
    if (sy == 0) {
        fault("screen: zero size");
    }
    struct sessions_grid *gd = &s->grid;
    uint32_t oldy = gd->sy;
    if (sy < oldy) {
        uint32_t needed = oldy - sy;
        if (eat_empty) {
            uint32_t available = oldy - 1 - s->cy;
            if (available > 0) {
                if (available > needed) {
                    available = needed;
                }
                sessions_grid_view_delete_lines(gd, oldy - available, available, 8);
            }
            needed -= available;
        }
        uint32_t available = s->cy;
        if ((gd->flags & SESSIONS_GRID_HISTORY) != 0) {
            gd->hscrolled += needed;
            gd->hsize += needed;
        } else if (needed > 0 && available > 0) {
            if (available > needed) {
                available = needed;
            }
            sessions_grid_view_delete_lines(gd, 0, available, 8);
            *cy -= available;
        }
    }
    sessions_grid_adjust_lines(gd, gd->hsize + sy);
    if (sy > oldy) {
        uint32_t needed = sy - oldy;
        uint32_t available = gd->hscrolled;
        if ((gd->flags & SESSIONS_GRID_HISTORY) != 0 && available > 0) {
            if (available > needed) {
                available = needed;
            }
            gd->hscrolled -= available;
            gd->hsize -= available;
        } else {
            available = 0;
        }
        needed -= available;
        uint32_t h = gd->hsize;
        for (uint32_t i = h + sy - needed; i < h + sy; i++) {
            sessions_grid_empty_line(gd, i, 8);
        }
    }
    gd->sy = sy;
    s->rupper = 0;
    s->rlower = gd->sy - 1;
}

// Reflows to a width, the cursor following its character (screen_reflow).
static void screen_reflow(struct sessions_screen *s, uint32_t new_x, uint32_t *cx, uint32_t *cy, bool cursor) {
    uint32_t wx = 0;
    uint32_t wy = 0;
    if (cursor) {
        sessions_grid_wrap_position(&s->grid, *cx, *cy, &wx, &wy);
    }
    sessions_grid_reflow(&s->grid, new_x);
    if (cursor) {
        sessions_grid_unwrap_position(&s->grid, cx, cy, wx, wy);
    } else {
        *cx = 0;
        *cy = s->grid.hsize;
    }
}

void sessions_screen_resize_cursor(struct sessions_screen *s, uint32_t sx, uint32_t sy, bool reflow, bool eat_empty,
                                   bool cursor) {
    bool had_list = s->write_list != nullptr;
    screen_drop_write_list(s);
    uint32_t cx = s->cx;
    uint32_t cy = s->grid.hsize + s->cy;
    if (sx < 1) {
        sx = 1;
    }
    if (sy < 1) {
        sy = 1;
    }
    if (sx != s->grid.sx) {
        s->grid.sx = sx;
        sessions_screen_reset_tabs(s);
    } else {
        reflow = false;
    }
    if (sy != s->grid.sy) {
        screen_resize_y(s, sy, eat_empty, &cy);
    }
    (void)sessions_images_free_all(&s->images);
    if (reflow) {
        screen_reflow(s, sx, &cx, &cy, cursor);
    }
    if (cy >= s->grid.hsize) {
        s->cx = cx;
        s->cy = cy - s->grid.hsize;
    } else {
        s->cx = 0;
        s->cy = 0;
    }
    if (had_list) {
        s->write_list = sessions_screen_write_make_list(s->a, s->grid.sy);
        s->nwrite_list = s->grid.sy;
    }
}

void sessions_screen_resize(struct sessions_screen *s, uint32_t sx, uint32_t sy, bool reflow) {
    sessions_screen_resize_cursor(s, sx, sy, reflow, true, true);
}

void sessions_screen_set_selection(struct sessions_screen *s, uint32_t sx, uint32_t sy, uint32_t ex, uint32_t ey,
                                   bool rectangle, int32_t modekeys, const struct sessions_grid_cell *gc) {
    s->has_sel = true;
    s->sel = (struct sessions_selection){
        .hidden = false,
        .rectangle = rectangle,
        .modekeys = modekeys,
        .sx = sx,
        .sy = sy,
        .ex = ex,
        .ey = ey,
        .cell = *gc,
    };
}

void sessions_screen_clear_selection(struct sessions_screen *s) {
    s->has_sel = false;
}

void sessions_screen_hide_selection(struct sessions_screen *s) {
    if (s->has_sel) {
        s->sel.hidden = true;
    }
}

bool sessions_screen_check_selection(const struct sessions_screen *s, uint32_t px, uint32_t py) {
    if (!s->has_sel) {
        return false;
    }
    const struct sessions_selection *sel = &s->sel;
    if (sel->hidden) {
        return false;
    }
    bool emacs = sel->modekeys == SESSIONS_MODEKEY_EMACS;
    if (sel->rectangle) {
        if (sel->sy < sel->ey) {
            if (py < sel->sy || py > sel->ey) {
                return false;
            }
        } else if (sel->sy > sel->ey) {
            if (py > sel->sy || py < sel->ey) {
                return false;
            }
        } else if (py != sel->sy) {
            return false;
        }
        // The start row's column is included, the cursor's not, so which is on the left decides.
        if (sel->ex < sel->sx) {
            if (px < sel->ex || px > sel->sx) {
                return false;
            }
        } else if (px < sel->sx || px > sel->ex) {
            return false;
        }
    } else if (sel->sy < sel->ey) {
        // Downward: keep the top-left-most character, drop the bottom-right-most.
        if (py < sel->sy || py > sel->ey) {
            return false;
        }
        if (py == sel->sy && px < sel->sx) {
            return false;
        }
        uint32_t xx = emacs ? (sel->ex == 0 ? 0 : sel->ex - 1) : sel->ex;
        if (py == sel->ey && px > xx) {
            return false;
        }
    } else if (sel->sy > sel->ey) {
        // Upward.
        if (py > sel->sy || py < sel->ey) {
            return false;
        }
        if (py == sel->ey && px < sel->ex) {
            return false;
        }
        uint32_t xx = emacs ? sel->sx - 1 : sel->sx;
        if (py == sel->sy && (sel->sx == 0 || px > xx)) {
            return false;
        }
    } else {
        if (py != sel->sy) {
            return false;
        }
        if (sel->ex < sel->sx) {
            uint32_t xx = emacs ? sel->sx - 1 : sel->sx;
            if (px > xx || px < sel->ex) {
                return false;
            }
        } else {
            uint32_t xx = emacs ? (sel->ex == 0 ? 0 : sel->ex - 1) : sel->ex;
            if (px < sel->sx || px > xx) {
                return false;
            }
        }
    }
    return true;
}

bool sessions_screen_select_cell(const struct sessions_screen *s, const struct sessions_grid_cell *src,
                                 struct sessions_grid_cell *dst) {
    if (!s->has_sel || s->sel.hidden) {
        return false;
    }
    *dst = s->sel.cell;
    if (SESSIONS_COLOUR_DEFAULT(dst->fg)) {
        dst->fg = src->fg;
    }
    if (SESSIONS_COLOUR_DEFAULT(dst->bg)) {
        dst->bg = src->bg;
    }
    sessions_utf8_copy(&dst->data, &src->data);
    dst->flags = src->flags;
    if ((dst->attr & SESSIONS_ATTR_NOATTR) != 0) {
        dst->attr |= src->attr & SESSIONS_ATTR_CHARSET;
    } else {
        dst->attr |= src->attr;
    }
    return true;
}

void sessions_screen_alternate_on(struct sessions_screen *s, const struct sessions_grid_cell *gc, bool cursor) {
    if (sessions_screen_is_alternate(s)) {
        return;
    }
    uint32_t sx = s->grid.sx;
    uint32_t sy = s->grid.sy;
    s->saved_grid = ALLOC(s->a, struct sessions_grid, 1);
    sessions_grid_init(s->saved_grid, s->a, sx, sy, 0);
    sessions_grid_duplicate_lines(s->saved_grid, 0, &s->grid, s->grid.hsize, sy);
    if (cursor) {
        s->saved_cx = s->cx;
        s->saved_cy = s->cy;
    }
    s->saved_cell = *gc;
    sessions_images_save(&s->images);
    sessions_grid_view_clear(&s->grid, 0, 0, sx, sy, 8);
    s->saved_flags = s->grid.flags;
    s->grid.flags &= ~SESSIONS_GRID_HISTORY;
}

// The cursor in the screen.
static void screen_clamp_cursor(struct sessions_screen *s) {
    if (s->cx > s->grid.sx - 1) {
        s->cx = s->grid.sx - 1;
    }
    if (s->cy > s->grid.sy - 1) {
        s->cy = s->grid.sy - 1;
    }
}

void sessions_screen_alternate_off(struct sessions_screen *s, struct sessions_grid_cell *gc, bool cursor) {
    uint32_t sx = s->grid.sx;
    uint32_t sy = s->grid.sy;
    // At another size, go back to the old one before copying back.
    if (s->saved_grid != nullptr) {
        sessions_screen_resize(s, s->saved_grid->sx, s->saved_grid->sy, false);
    }
    // The cursor and cell come back even outside the alternate screen.
    if (cursor && s->saved_cx != UINT32_MAX && s->saved_cy != UINT32_MAX) {
        s->cx = s->saved_cx;
        s->cy = s->saved_cy;
        if (gc != nullptr) {
            *gc = s->saved_cell;
        }
    }
    if (s->saved_grid == nullptr) {
        screen_clamp_cursor(s);
        return;
    }
    struct sessions_grid *saved = s->saved_grid;
    s->saved_grid = nullptr;
    sessions_grid_duplicate_lines(&s->grid, s->grid.hsize, saved, 0, saved->sy);
    sessions_grid_drop(saved);
    ALLOC_DROP(s->a, saved, 1);
    // History back on, so the resize can use it, then back to the size now.
    if ((s->saved_flags & SESSIONS_GRID_HISTORY) != 0) {
        s->grid.flags |= SESSIONS_GRID_HISTORY;
    }
    sessions_screen_resize(s, sx, sy, true);
    sessions_images_restore(&s->images);
    screen_clamp_cursor(s);
}

bool sessions_screen_sync_expired(struct sessions_screen *s) {
    bool on = (s->mode & SESSIONS_MODE_SYNC) != 0;
    s->mode &= ~SESSIONS_MODE_SYNC;
    return on;
}

void sessions_screen_set_cursor_style(uint32_t style, int32_t *cstyle, uint32_t *mode) {
    int32_t c;
    bool blink;
    switch (style) {
    case 0:
        *cstyle = SESSIONS_SCREEN_CURSOR_DEFAULT;
        return;
    case 1:
        c = SESSIONS_SCREEN_CURSOR_BLOCK;
        blink = true;
        break;
    case 2:
        c = SESSIONS_SCREEN_CURSOR_BLOCK;
        blink = false;
        break;
    case 3:
        c = SESSIONS_SCREEN_CURSOR_UNDERLINE;
        blink = true;
        break;
    case 4:
        c = SESSIONS_SCREEN_CURSOR_UNDERLINE;
        blink = false;
        break;
    case 5:
        c = SESSIONS_SCREEN_CURSOR_BAR;
        blink = true;
        break;
    case 6:
        c = SESSIONS_SCREEN_CURSOR_BAR;
        blink = false;
        break;
    default:
        return;
    }
    *cstyle = c;
    if (blink) {
        *mode |= SESSIONS_MODE_CURSOR_BLINKING;
    } else {
        *mode &= ~SESSIONS_MODE_CURSOR_BLINKING;
    }
}

struct screen_mode_name {
    uint32_t bit;
    const char *name;
};

static const struct screen_mode_name screen_mode_names[] = {
    {SESSIONS_MODE_CURSOR, "CURSOR"},
    {SESSIONS_MODE_INSERT, "INSERT"},
    {SESSIONS_MODE_KCURSOR, "KCURSOR"},
    {SESSIONS_MODE_KKEYPAD, "KKEYPAD"},
    {SESSIONS_MODE_WRAP, "WRAP"},
    {SESSIONS_MODE_MOUSE_STANDARD, "MOUSE_STANDARD"},
    {SESSIONS_MODE_MOUSE_BUTTON, "MOUSE_BUTTON"},
    {SESSIONS_MODE_CURSOR_BLINKING, "CURSOR_BLINKING"},
    {SESSIONS_MODE_CURSOR_VERY_VISIBLE, "CURSOR_VERY_VISIBLE"},
    {SESSIONS_MODE_CURSOR_BLINKING_SET, "CURSOR_BLINKING_SET"},
    {SESSIONS_MODE_MOUSE_UTF8, "MOUSE_UTF8"},
    {SESSIONS_MODE_MOUSE_SGR, "MOUSE_SGR"},
    {SESSIONS_MODE_BRACKETPASTE, "BRACKETPASTE"},
    {SESSIONS_MODE_FOCUSON, "FOCUSON"},
    {SESSIONS_MODE_MOUSE_ALL, "MOUSE_ALL"},
    {SESSIONS_MODE_ORIGIN, "ORIGIN"},
    {SESSIONS_MODE_CRLF, "CRLF"},
    {SESSIONS_MODE_KEYS_EXTENDED, "KEYS_EXTENDED"},
    {SESSIONS_MODE_KEYS_EXTENDED_2, "KEYS_EXTENDED_2"},
    {SESSIONS_MODE_THEME_UPDATES, "THEME_UPDATES"},
    {SESSIONS_MODE_SYNC, "SYNC"},
};

void sessions_screen_mode_to_string(uint32_t mode, struct buf *out) {
    if (mode == 0) {
        buf_put(out, STR("NONE"));
        return;
    }
    if (mode == SESSIONS_ALL_MODES) {
        buf_put(out, STR("ALL"));
        return;
    }
    bool any = false;
    for (size_t i = 0; i < sizeof screen_mode_names / sizeof screen_mode_names[0]; i++) {
        if ((mode & screen_mode_names[i].bit) == 0) {
            continue;
        }
        if (any) {
            buf_put_byte(out, ',');
        }
        buf_put(out, str_from(screen_mode_names[i].name));
        any = true;
    }
    if (!any) {
        buf_put(out, STR("UNKNOWN"));
    }
}
