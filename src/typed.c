// Typed programs: a Draw written onto a screen, and the person's keys and clicks as Key and Mouse
// (typed.h). Moved out of resident.c (ORD-454) when native panes came to need the same (ORD-490),
// and grown from a menu's Run, Clear and Cursor to every op a program draws with.
#include "sessions/typed.h"

#include <string.h>

#include "vt/colour.h"
#include "vt/grid.h"
#include "vt/hyperlinks.h"
#include "sessions/mouse.h"
#include "vt/screen.h"
#include "vt/utf8.h"

// --- Keys and clicks -----------------------------------------------------------------------------

struct typed_named {
    platform_key_code key;
    enum lang_named_key named;
};

static const struct typed_named typed_named_keys[] = {
    {PLATFORM_C0_CR, lang_key_enter},
    {PLATFORM_C0_HT, lang_key_tab},
    {PLATFORM_C0_ESC, lang_key_escape},
    {0x7f, lang_key_backspace},
    {PLATFORM_KEYC_BSPACE, lang_key_backspace},
    {PLATFORM_KEYC_IC, lang_key_insert},
    {PLATFORM_KEYC_DC, lang_key_delete},
    {PLATFORM_KEYC_HOME, lang_key_home},
    {PLATFORM_KEYC_END, lang_key_end},
    {PLATFORM_KEYC_NPAGE, lang_key_page_down},
    {PLATFORM_KEYC_PPAGE, lang_key_page_up},
    {PLATFORM_KEYC_BTAB, lang_key_back_tab},
    {PLATFORM_KEYC_UP, lang_key_up},
    {PLATFORM_KEYC_DOWN, lang_key_down},
    {PLATFORM_KEYC_LEFT, lang_key_left},
    {PLATFORM_KEYC_RIGHT, lang_key_right},
    {PLATFORM_KEYC_KP_SLASH, lang_key_kp_slash},
    {PLATFORM_KEYC_KP_STAR, lang_key_kp_star},
    {PLATFORM_KEYC_KP_MINUS, lang_key_kp_minus},
    {PLATFORM_KEYC_KP_SEVEN, lang_key_kp_seven},
    {PLATFORM_KEYC_KP_EIGHT, lang_key_kp_eight},
    {PLATFORM_KEYC_KP_NINE, lang_key_kp_nine},
    {PLATFORM_KEYC_KP_PLUS, lang_key_kp_plus},
    {PLATFORM_KEYC_KP_FOUR, lang_key_kp_four},
    {PLATFORM_KEYC_KP_FIVE, lang_key_kp_five},
    {PLATFORM_KEYC_KP_SIX, lang_key_kp_six},
    {PLATFORM_KEYC_KP_ONE, lang_key_kp_one},
    {PLATFORM_KEYC_KP_TWO, lang_key_kp_two},
    {PLATFORM_KEYC_KP_THREE, lang_key_kp_three},
    {PLATFORM_KEYC_KP_ENTER, lang_key_kp_enter},
    {PLATFORM_KEYC_KP_ZERO, lang_key_kp_zero},
    {PLATFORM_KEYC_KP_PERIOD, lang_key_kp_period},
    {PLATFORM_KEYC_WIN, lang_key_win},
};

// The key's name, or lang_key_none.
static enum lang_named_key typed_named(platform_key_code bare) {
    if (bare >= PLATFORM_KEYC_F1 && bare <= PLATFORM_KEYC_F12) {
        return (enum lang_named_key)(lang_key_f1 + (int32_t)(bare - PLATFORM_KEYC_F1));
    }
    for (size_t i = 0; i < sizeof typed_named_keys / sizeof typed_named_keys[0]; i++) {
        if (typed_named_keys[i].key == bare) {
            return typed_named_keys[i].named;
        }
    }
    return lang_key_none;
}

bool sessions_typed_key(struct allocator *a, platform_key_code key, struct lang_key **out) {
    platform_key_code bare = platform_key_key(key);
    bool ctrl = (key & PLATFORM_KEYC_CTRL) != 0;
    enum lang_named_key named = typed_named(bare);
    struct vt_utf8_data ud;
    str text = {0};
    char ascii[1];
    if (named == lang_key_none) {
        if (bare < 0x20) {
            // A C0 control is its letter with Ctrl (C-a is 1, C-Space and C-@ are 0).
            ascii[0] = bare == 0 ? ' ' : (char)(bare + 0x60);
            if (bare >= 0x1c) {
                ascii[0] = (char)(bare + 0x40);
            }
            text = (str){.ptr = ascii, .len = 1};
            ctrl = true;
        } else if (bare < 0x7f) {
            ascii[0] = (char)bare;
            text = (str){.ptr = ascii, .len = 1};
        } else if (platform_key_is_unicode(key) && bare <= 0x10ffff && vt_utf8_from_codepoint((uint32_t)bare, &ud)) {
            text = vt_utf8_bytes(&ud);
        } else {
            return false;
        }
    }
    struct lang_key *k = lang_new(a, &lang_key_desc);
    if (named != lang_key_none) {
        lang_key_set_named(k, named);
    } else {
        lang_key_set_text(k, lang_str_copy(a, text));
    }
    k->shift = (key & PLATFORM_KEYC_SHIFT) != 0;
    k->meta = (key & PLATFORM_KEYC_META) != 0;
    k->ctrl = ctrl;
    k->keypad = (key & PLATFORM_KEYC_KEYPAD) != 0 || (bare >= PLATFORM_KEYC_KP_SLASH && bare <= PLATFORM_KEYC_KP_PERIOD);
    *out = k;
    return true;
}

// A button byte's button (MOUSE_BUTTONS of it).
static enum lang_mouse_button typed_button(uint32_t b) {
    switch (sessions_mouse_buttons(b)) {
    case SESSIONS_MOUSE_BUTTON_1:
        return lang_mouse_button_left;
    case SESSIONS_MOUSE_BUTTON_2:
        return lang_mouse_button_middle;
    case SESSIONS_MOUSE_BUTTON_3:
        return lang_mouse_button_right;
    case SESSIONS_MOUSE_WHEEL_UP:
        return lang_mouse_button_wheel_up;
    case SESSIONS_MOUSE_WHEEL_DOWN:
        return lang_mouse_button_wheel_down;
    case SESSIONS_MOUSE_BUTTON_6:
        return lang_mouse_button_wheel_left;
    case SESSIONS_MOUSE_BUTTON_7:
        return lang_mouse_button_wheel_right;
    case SESSIONS_MOUSE_BUTTON_8:
        return lang_mouse_button_8;
    case SESSIONS_MOUSE_BUTTON_9:
        return lang_mouse_button_9;
    case SESSIONS_MOUSE_BUTTON_10:
        return lang_mouse_button_10;
    case SESSIONS_MOUSE_BUTTON_11:
        return lang_mouse_button_11;
    default:
        return lang_mouse_button_none;
    }
}

struct lang_mouse *sessions_typed_mouse(struct allocator *a, const struct sessions_mouse *m, uint32_t x, uint32_t y) {
    // SGR says a release in its final byte and keeps the button; otherwise a release names no
    // button, and the last event's is the one let go.
    bool sgr = m->sgr_type != ' ' && m->sgr_type != 0;
    uint32_t b = sgr ? m->sgr_b : m->b;
    bool release = sgr ? m->sgr_type == 'm' : sessions_mouse_release(b);
    struct lang_mouse *out = lang_new(a, &lang_mouse_desc);
    out->col = x;
    out->row = y;
    out->button = typed_button(release && !sgr ? m->lb : b);
    if (release) {
        out->action = lang_mouse_release;
    } else if ((b & SESSIONS_MOUSE_MASK_DRAG) != 0) {
        out->action = lang_mouse_motion;
    } else {
        out->action = lang_mouse_press;
    }
    out->shift = (b & SESSIONS_MOUSE_MASK_SHIFT) != 0;
    out->meta = (b & SESSIONS_MOUSE_MASK_META) != 0;
    out->ctrl = (b & SESSIONS_MOUSE_MASK_CTRL) != 0;
    return out;
}

// --- Cells ---------------------------------------------------------------------------------------

int32_t sessions_typed_colour(const struct lang_colour *c) {
    if (c == nullptr) {
        return 8;
    }
    switch (c->kind) {
    case lang_colour_indexed:
        return c->value < 256 ? (int32_t)(c->value | VT_COLOUR_FLAG_256) : 8;
    case lang_colour_rgb:
        return (int32_t)((c->value & 0xffffffU) | VT_COLOUR_FLAG_RGB);
    case lang_colour_default:
        return 8;
    }
    // A kind this build doesn't know.
    return 8;
}

static void typed_style(const struct lang_style *s, struct vt_grid_cell *gc) {
    *gc = vt_grid_default_cell;
    if (s == nullptr) {
        return;
    }
    gc->fg = sessions_typed_colour(s->fg);
    gc->bg = sessions_typed_colour(s->bg);
    if (s->underline_colour != nullptr) {
        gc->us = sessions_typed_colour(s->underline_colour);
    }
    uint16_t attr = 0;
    attr |= s->bright ? VT_ATTR_BRIGHT : 0;
    attr |= s->dim ? VT_ATTR_DIM : 0;
    attr |= s->italics ? VT_ATTR_ITALICS : 0;
    attr |= s->blink ? VT_ATTR_BLINK : 0;
    attr |= s->reverse ? VT_ATTR_REVERSE : 0;
    attr |= s->hidden ? VT_ATTR_HIDDEN : 0;
    attr |= s->strikethrough ? VT_ATTR_STRIKETHROUGH : 0;
    attr |= s->overline ? VT_ATTR_OVERLINE : 0;
    switch (s->underline) {
    case lang_underline_single:
        attr |= VT_ATTR_UNDERSCORE;
        break;
    case lang_underline_double:
        attr |= VT_ATTR_UNDERSCORE_2;
        break;
    case lang_underline_curly:
        attr |= VT_ATTR_UNDERSCORE_3;
        break;
    case lang_underline_dotted:
        attr |= VT_ATTR_UNDERSCORE_4;
        break;
    case lang_underline_dashed:
        attr |= VT_ATTR_UNDERSCORE_5;
        break;
    case lang_underline_none:
        break;
    }
    gc->attr = attr;
}

// Before run's cell at x, the row's last, is written: whether the row's text goes on in the next. A window hears of that with
// the cell (tty_cmd_cell), and a cell as it was isn't sent, so one is made to differ when the mark alone does.
static void typed_row_ends(struct vt_screen *s, const struct lang_run *run, uint32_t x, const struct vt_grid_cell *gc) {
    struct vt_grid_line *gl = vt_grid_get_line(&s->grid, s->grid.hsize + run->row);
    if (((gl->flags & VT_GRID_LINE_WRAPPED) != 0) == run->wraps) {
        return;
    }
    gl->flags ^= VT_GRID_LINE_WRAPPED;
    if (gc->data.width == 1) {
        struct vt_grid_cell other = *gc;
        other.attr ^= VT_ATTR_BRIGHT;
        vt_grid_view_set_cell(&s->grid, x, run->row, &other);
    }
}

static void typed_run(struct vt_screen_write *w, struct vt_write_target *h, const struct lang_run *run) {
    struct vt_screen *s = h->screen;
    if (run->row >= s->grid.sy) {
        return;
    }
    uint32_t sx = vt_screen_line_size_x(s, run->row);
    if (run->col >= sx) {
        return;
    }
    struct vt_grid_cell gc;
    typed_style(run->style, &gc);
    if (run->link != nullptr && run->link->uri.len > 0 && s->hyperlinks != nullptr) {
        gc.link = vt_hyperlinks_put(s->hyperlinks, run->link->uri, run->link->id);
    }
    vt_screen_write_cursor_move(w, h, (int32_t)run->col, (int32_t)run->row, false);
    uint32_t x = run->col;
    for (size_t i = 0; i < run->cells.len; i++) {
        const struct lang_cell *c = &run->cells.items[i];
        // A cell's text too long to keep, or of no width, shows as one blank.
        if (c->text.len == 0 || c->text.len > VT_UTF8_SIZE || c->width == 0 || c->width > 2) {
            gc.data = vt_utf8_one(' ');
        } else {
            gc.data = (struct vt_utf8_data){.have = (uint8_t)c->text.len,
                                                  .size = (uint8_t)c->text.len,
                                                  .width = (uint8_t)c->width};
            memcpy(gc.data.data, c->text.ptr, c->text.len);
        }
        // Cells past the row's end aren't drawn: a run never goes on to the next row.
        if (x + gc.data.width > sx) {
            break;
        }
        if (x + gc.data.width == sx) {
            typed_row_ends(s, run, x, &gc);
        }
        vt_screen_write_cell(w, h, &gc);
        x += gc.data.width;
    }
    vt_screen_write_collect_end(w, h);
    if (run->wraps) {
        // A row that goes on after a blank a wide character didn't fit in.
        vt_grid_get_line(&s->grid, s->grid.hsize + run->row)->flags |= VT_GRID_LINE_WRAPPED;
    }
}

static void typed_clear(struct vt_screen_write *w, struct vt_write_target *h, const struct lang_clear *c) {
    const struct vt_screen *s = h->screen;
    uint32_t sx = s->grid.sx;
    uint32_t sy = s->grid.sy;
    int32_t bg = sessions_typed_colour(c->bg);
    if (c->col == 0 && c->row == 0 && c->cols >= sx && c->rows >= sy) {
        vt_screen_write_clear_screen(w, h, bg);
        return;
    }
    if (c->col >= sx) {
        return;
    }
    uint32_t nx = c->cols < sx - c->col ? c->cols : sx - c->col;
    for (uint32_t y = c->row; y < sy && y - c->row < c->rows; y++) {
        vt_screen_write_cursor_move(w, h, (int32_t)c->col, (int32_t)y, false);
        vt_screen_write_clear_character(w, h, nx, bg);
    }
}

// A box's cells moved by (dx, dy) within it (dy positive is up, dx positive is right), those
// uncovered blank in bg, straight in the grid; the target is then drawn again whole. For a box
// narrower than the screen, which no terminal command moves.
static void typed_move_box(struct vt_screen_write *w, struct vt_write_target *h, uint32_t left,
                           uint32_t top, uint32_t right, uint32_t bottom, int32_t dx, int32_t dy, int32_t bg) {
    struct vt_grid *gd = &h->screen->grid;
    // What the write has collected reaches the grid first, so no cell moves out from under it.
    vt_screen_write_collect_end(w, h);
    uint32_t cols = right - left + 1;
    uint32_t rows = bottom - top + 1;
    struct vt_grid_cell blank = vt_grid_default_cell;
    blank.bg = bg;
    struct vt_grid_cell gc;
    // Walked so that no cell is read after it was written over.
    for (uint32_t j = 0; j < rows; j++) {
        uint32_t y = dy >= 0 ? top + j : bottom - j;
        for (uint32_t i = 0; i < cols; i++) {
            uint32_t x = dx > 0 ? right - i : left + i;
            int64_t fx = (int64_t)x - dx;
            int64_t fy = (int64_t)y + dy;
            if (fx >= left && fx <= right && fy >= top && fy <= bottom) {
                vt_grid_view_get_cell(gd, (uint32_t)fx, (uint32_t)fy, &gc);
                vt_grid_view_set_cell(gd, x, y, &gc);
            } else {
                vt_grid_view_set_cell(gd, x, y, &blank);
            }
        }
    }
    if (h->ops != nullptr && h->ops->redraw != nullptr) {
        h->ops->redraw(h->self);
    }
}

static void typed_scroll(struct vt_screen_write *w, struct vt_write_target *h,
                         const struct lang_scroll *c) {
    const struct vt_screen *s = h->screen;
    uint32_t sx = s->grid.sx;
    uint32_t sy = s->grid.sy;
    uint32_t bottom = c->bottom < sy ? c->bottom : sy - 1;
    uint32_t right = c->right < sx ? c->right : sx - 1;
    if (c->lines == 0 || c->top > bottom || c->left > right) {
        return;
    }
    int32_t bg = sessions_typed_colour(c->bg);
    uint32_t height = bottom - c->top + 1;
    uint32_t n = c->lines > 0 ? (uint32_t)c->lines : (uint32_t)(-(int64_t)c->lines);
    if (n > height) {
        n = height;
    }
    if (c->left != 0 || right != sx - 1) {
        typed_move_box(w, h, c->left, c->top, right, bottom, 0, c->lines > 0 ? (int32_t)n : -(int32_t)n, bg);
        return;
    }
    // The scroll region the program had, back as it was after.
    uint32_t upper = s->rupper;
    uint32_t lower = s->rlower;
    vt_screen_write_scroll_region(w, h, c->top, bottom);
    if (c->lines > 0) {
        vt_screen_write_scroll_up(w, h, n, bg);
    } else {
        vt_screen_write_scroll_down(w, h, n, bg);
    }
    vt_screen_write_scroll_region(w, h, upper, lower);
}

static void typed_shift(struct vt_screen_write *w, struct vt_write_target *h, const struct lang_shift *c) {
    const struct vt_screen *s = h->screen;
    uint32_t sx = s->grid.sx;
    uint32_t right = c->right < sx ? c->right : sx - 1;
    if (c->cells == 0 || c->row >= s->grid.sy || c->col > right) {
        return;
    }
    int32_t bg = sessions_typed_colour(c->bg);
    uint32_t width = right - c->col + 1;
    uint32_t n = c->cells > 0 ? (uint32_t)c->cells : (uint32_t)(-(int64_t)c->cells);
    if (n > width) {
        n = width;
    }
    if (right != sx - 1) {
        typed_move_box(w, h, c->col, c->row, right, c->row, c->cells > 0 ? (int32_t)n : -(int32_t)n, 0, bg);
        return;
    }
    vt_screen_write_cursor_move(w, h, (int32_t)c->col, (int32_t)c->row, false);
    if (c->cells > 0) {
        vt_screen_write_insert_character(w, h, n, bg);
    } else {
        vt_screen_write_delete_character(w, h, n, bg);
    }
}

static void typed_row_size(struct vt_screen_write *w, struct vt_write_target *h,
                           const struct lang_row_size *c) {
    if (c->row >= h->screen->grid.sy) {
        return;
    }
    uint32_t size = 0;
    switch (c->size) {
    case lang_line_size_double_width:
        size = VT_GRID_LINE_DOUBLE_WIDTH;
        break;
    case lang_line_size_double_top:
        size = VT_GRID_LINE_DOUBLE_TOP;
        break;
    case lang_line_size_double_bottom:
        size = VT_GRID_LINE_DOUBLE_BOTTOM;
        break;
    case lang_line_size_normal:
        break;
    }
    vt_screen_write_cursor_move(w, h, 0, (int32_t)c->row, false);
    vt_screen_write_line_size(w, h, size);
}

// Where the cursor is and how it looks.
static void typed_cursor(struct vt_screen_write *w, struct vt_write_target *h,
                         const struct lang_cursor *cursor) {
    struct vt_screen *s = h->screen;
    switch (cursor->shape) {
    case lang_cursor_block:
        s->cstyle = VT_SCREEN_CURSOR_BLOCK;
        break;
    case lang_cursor_underline:
        s->cstyle = VT_SCREEN_CURSOR_UNDERLINE;
        break;
    case lang_cursor_bar:
        s->cstyle = VT_SCREEN_CURSOR_BAR;
        break;
    case lang_cursor_default:
        s->cstyle = VT_SCREEN_CURSOR_DEFAULT;
        break;
    }
    bool coloured = cursor->colour != nullptr && cursor->colour->kind != lang_colour_default;
    vt_screen_set_cursor_colour(s, coloured ? sessions_typed_colour(cursor->colour) : -1);
    if (cursor->blinking) {
        vt_screen_write_mode_set(w, h, VT_MODE_CURSOR_BLINKING);
    } else {
        vt_screen_write_mode_clear(w, h, VT_MODE_CURSOR_BLINKING);
    }
    if (cursor->visible) {
        vt_screen_write_cursor_move(w, h, (int32_t)cursor->col, (int32_t)cursor->row, false);
        vt_screen_write_mode_set(w, h, VT_MODE_CURSOR);
    } else {
        vt_screen_write_mode_clear(w, h, VT_MODE_CURSOR);
    }
}

void sessions_typed_draw(struct vt_screen_write *w, struct vt_write_target *h, const struct lang_draw *draw,
                         sessions_typed_place_fn *place, void *data) {
    const struct lang_cursor *cursor = nullptr;
    uint32_t cx = h->screen->cx;
    uint32_t cy = h->screen->cy;
    for (size_t i = 0; i < draw->ops.len; i++) {
        const struct lang_draw_op *op = &draw->ops.items[i];
        const struct lang_run *run = lang_draw_op_get_run(op);
        const struct lang_clear *clear = lang_draw_op_get_clear(op);
        const struct lang_scroll *scroll = lang_draw_op_get_scroll(op);
        const struct lang_shift *shift = lang_draw_op_get_shift(op);
        const struct lang_row_size *size = lang_draw_op_get_line_size(op);
        const struct lang_sync *sync = lang_draw_op_get_sync(op);
        const struct lang_image_place *image = lang_draw_op_get_image_place(op);
        const struct lang_cursor *c = lang_draw_op_get_cursor(op);
        if (run != nullptr) {
            typed_run(w, h, run);
        } else if (clear != nullptr) {
            typed_clear(w, h, clear);
        } else if (scroll != nullptr) {
            typed_scroll(w, h, scroll);
        } else if (shift != nullptr) {
            typed_shift(w, h, shift);
        } else if (size != nullptr) {
            typed_row_size(w, h, size);
        } else if (sync != nullptr) {
            if (sync->begin) {
                vt_screen_write_start_sync(w, h);
            } else {
                vt_screen_write_stop_sync(w, h);
            }
        } else if (image != nullptr) {
            if (place != nullptr) {
                place(w, h, image, data);
            }
        } else if (c != nullptr) {
            // Applied last.
            cursor = c;
        }
    }
    // Writing moves the cursor: where the program put it goes last, or back where it was.
    if (cursor == nullptr) {
        vt_screen_write_cursor_move(w, h, (int32_t)cx, (int32_t)cy, false);
    } else {
        typed_cursor(w, h, cursor);
    }
}
