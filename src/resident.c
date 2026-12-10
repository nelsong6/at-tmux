// Residents' menus: the provider's registration, what a resident answers, and how a popup's keys
// and a menu's cells cross as resident.proto's messages (resident.h).
#include "sessions/resident.h"

#include <string.h>

#include "sessions/colour.h"
#include "sessions/core.h"
#include "sessions/job.h"
#include "sessions/mouse.h"
#include "sessions/registry.h"
#include "sessions/screen.h"
#include "sessions/server.h"
#include "sessions/utf8.h"

void sessions_popup_provider_register(struct sessions_core *core, struct sessions_popup_provider *provider) {
    core->registry->popup_provider = provider;
}

void sessions_resident_answer(struct sessions_core *core, struct lang_from_resident *from) {
    const struct lang_menu_draw *draw = lang_from_resident_get_draw(from);
    if (draw != nullptr && draw->draw != nullptr) {
        sessions_job_resident_draw(core, draw->menu, draw->draw);
    }
    struct lang_menu_exit *exit = lang_take(&lang_from_resident_desc, from, lang_from_resident_is_exit);
    if (exit != nullptr) {
        sessions_job_resident_exited(core, exit->menu, exit);
    }
    lang_free(core->a, &lang_from_resident_desc, from);
}

void sessions_resident_lost(struct sessions_core *core, uint32_t menu, str text) {
    struct allocator *a = core->a;
    struct lang_draw *draw = lang_new(a, &lang_draw_desc);
    uint32_t row = 0;
    while (text.len > 0) {
        size_t nl = str_find(text, STR("\n"));
        str line = str_slice(text, 0, nl);
        if (line.len > 0 && line.ptr[line.len - 1] == '\r') {
            line.len--;
        }
        struct lang_run *run = lang_new(a, &lang_run_desc);
        run->row = row++;
        // A cell a character: its first byte and those that continue it.
        for (size_t i = 0; i < line.len;) {
            size_t n = 1;
            while (i + n < line.len && ((uint8_t)line.ptr[i + n] & 0xc0U) == 0x80U) {
                n++;
            }
            struct lang_cell *c = lang_list_push(a, &lang_cell_desc, &run->cells);
            c->text = lang_str_copy(a, str_slice(line, i, n));
            c->width = 1;
            i += n;
        }
        lang_draw_op_set_run(lang_list_push(a, &lang_draw_op_desc, &draw->ops), run);
        text = nl < text.len ? str_slice(text, nl + 1, text.len - nl - 1) : STR("");
    }
    sessions_job_resident_draw(core, menu, draw);
    lang_free(a, &lang_draw_desc, draw);
    struct lang_menu_exit *exit = lang_new(a, &lang_menu_exit_desc);
    exit->menu = menu;
    exit->code = 1;
    sessions_job_resident_exited(core, menu, exit);
}

// --- Keys and clicks -----------------------------------------------------------------------------

struct resident_named {
    platform_key_code key;
    enum lang_named_key named;
};

static const struct resident_named resident_named_keys[] = {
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
static enum lang_named_key resident_named(platform_key_code bare) {
    if (bare >= PLATFORM_KEYC_F1 && bare <= PLATFORM_KEYC_F12) {
        return (enum lang_named_key)(lang_key_f1 + (int32_t)(bare - PLATFORM_KEYC_F1));
    }
    for (size_t i = 0; i < sizeof resident_named_keys / sizeof resident_named_keys[0]; i++) {
        if (resident_named_keys[i].key == bare) {
            return resident_named_keys[i].named;
        }
    }
    return lang_key_none;
}

bool sessions_resident_key(struct allocator *a, platform_key_code key, struct lang_key **out) {
    platform_key_code bare = platform_key_key(key);
    bool ctrl = (key & PLATFORM_KEYC_CTRL) != 0;
    enum lang_named_key named = resident_named(bare);
    struct sessions_utf8_data ud;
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
        } else if (platform_key_is_unicode(key) && bare <= 0x10ffff && sessions_utf8_from_codepoint((uint32_t)bare, &ud)) {
            text = sessions_utf8_bytes(&ud);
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
static enum lang_mouse_button resident_button(uint32_t b) {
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

struct lang_mouse *sessions_resident_mouse(struct allocator *a, const struct sessions_mouse *m, uint32_t x, uint32_t y) {
    // SGR says a release in its final byte and keeps the button; otherwise a release names no
    // button, and the last event's is the one let go.
    bool sgr = m->sgr_type != ' ' && m->sgr_type != 0;
    uint32_t b = sgr ? m->sgr_b : m->b;
    bool release = sgr ? m->sgr_type == 'm' : sessions_mouse_release(b);
    struct lang_mouse *out = lang_new(a, &lang_mouse_desc);
    out->col = x;
    out->row = y;
    out->button = resident_button(release && !sgr ? m->lb : b);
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

static int32_t resident_colour(const struct lang_colour *c) {
    if (c == nullptr) {
        return 8;
    }
    switch (c->kind) {
    case lang_colour_indexed:
        return c->value < 256 ? (int32_t)(c->value | SESSIONS_COLOUR_FLAG_256) : 8;
    case lang_colour_rgb:
        return (int32_t)((c->value & 0xffffffU) | SESSIONS_COLOUR_FLAG_RGB);
    case lang_colour_default:
        return 8;
    }
    // A kind this build doesn't know.
    return 8;
}

static void resident_style(const struct lang_style *s, struct sessions_grid_cell *gc) {
    *gc = sessions_grid_default_cell;
    if (s == nullptr) {
        return;
    }
    gc->fg = resident_colour(s->fg);
    gc->bg = resident_colour(s->bg);
    if (s->underline_colour != nullptr) {
        gc->us = resident_colour(s->underline_colour);
    }
    uint16_t attr = 0;
    attr |= s->bright ? SESSIONS_ATTR_BRIGHT : 0;
    attr |= s->dim ? SESSIONS_ATTR_DIM : 0;
    attr |= s->italics ? SESSIONS_ATTR_ITALICS : 0;
    attr |= s->blink ? SESSIONS_ATTR_BLINK : 0;
    attr |= s->reverse ? SESSIONS_ATTR_REVERSE : 0;
    attr |= s->hidden ? SESSIONS_ATTR_HIDDEN : 0;
    attr |= s->strikethrough ? SESSIONS_ATTR_STRIKETHROUGH : 0;
    attr |= s->overline ? SESSIONS_ATTR_OVERLINE : 0;
    switch (s->underline) {
    case lang_underline_single:
        attr |= SESSIONS_ATTR_UNDERSCORE;
        break;
    case lang_underline_double:
        attr |= SESSIONS_ATTR_UNDERSCORE_2;
        break;
    case lang_underline_curly:
        attr |= SESSIONS_ATTR_UNDERSCORE_3;
        break;
    case lang_underline_dotted:
        attr |= SESSIONS_ATTR_UNDERSCORE_4;
        break;
    case lang_underline_dashed:
        attr |= SESSIONS_ATTR_UNDERSCORE_5;
        break;
    case lang_underline_none:
        break;
    }
    gc->attr = attr;
}

static void resident_run(struct sessions_screen_write *w, struct sessions_write_target *h, const struct lang_run *run) {
    struct sessions_grid_cell gc;
    resident_style(run->style, &gc);
    sessions_screen_write_cursor_move(w, h, (int32_t)run->col, (int32_t)run->row, false);
    for (size_t i = 0; i < run->cells.len; i++) {
        const struct lang_cell *c = &run->cells.items[i];
        // A cell's text too long to keep, or of no width, shows as one blank.
        if (c->text.len == 0 || c->text.len > SESSIONS_UTF8_SIZE || c->width == 0 || c->width > 2) {
            gc.data = sessions_utf8_one(' ');
        } else {
            gc.data = (struct sessions_utf8_data){.have = (uint8_t)c->text.len,
                                                  .size = (uint8_t)c->text.len,
                                                  .width = (uint8_t)c->width};
            memcpy(gc.data.data, c->text.ptr, c->text.len);
        }
        sessions_screen_write_cell(w, h, &gc);
    }
}

static void resident_clear(struct sessions_screen_write *w, struct sessions_write_target *h,
                           const struct lang_clear *c) {
    const struct sessions_screen *s = h->screen;
    uint32_t sx = s->grid.sx;
    uint32_t sy = s->grid.sy;
    int32_t bg = resident_colour(c->bg);
    if (c->col == 0 && c->row == 0 && c->cols >= sx && c->rows >= sy) {
        sessions_screen_write_clear_screen(w, h, bg);
        return;
    }
    if (c->col >= sx) {
        return;
    }
    uint32_t nx = c->cols < sx - c->col ? c->cols : sx - c->col;
    for (uint32_t y = c->row; y < sy && y - c->row < c->rows; y++) {
        sessions_screen_write_cursor_move(w, h, (int32_t)c->col, (int32_t)y, false);
        sessions_screen_write_clear_character(w, h, nx, bg);
    }
}

void sessions_resident_draw(struct sessions_screen_write *w, struct sessions_write_target *h,
                            const struct lang_draw *draw) {
    const struct lang_cursor *cursor = nullptr;
    uint32_t cx = h->screen->cx;
    uint32_t cy = h->screen->cy;
    for (size_t i = 0; i < draw->ops.len; i++) {
        const struct lang_draw_op *op = &draw->ops.items[i];
        const struct lang_run *run = lang_draw_op_get_run(op);
        const struct lang_clear *clear = lang_draw_op_get_clear(op);
        const struct lang_cursor *c = lang_draw_op_get_cursor(op);
        if (run != nullptr) {
            resident_run(w, h, run);
        } else if (clear != nullptr) {
            resident_clear(w, h, clear);
        } else if (c != nullptr) {
            cursor = c;
        }
    }
    // Writing moves the cursor: where the menu put it goes last, or back where it was.
    if (cursor == nullptr) {
        sessions_screen_write_cursor_move(w, h, (int32_t)cx, (int32_t)cy, false);
    } else {
        if (cursor->visible) {
            sessions_screen_write_cursor_move(w, h, (int32_t)cursor->col, (int32_t)cursor->row, false);
            sessions_screen_write_mode_set(w, h, SESSIONS_MODE_CURSOR);
        } else {
            sessions_screen_write_mode_clear(w, h, SESSIONS_MODE_CURSOR);
        }
    }
}
