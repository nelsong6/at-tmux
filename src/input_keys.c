// The mouse to a program (input-keys.c's half that needs the pane), as the pane's modes ask: mouse
// modes 1000/1002/1003 with the 1005 and 1006 encodings. A key's bytes are vt's (vt_input_key,
// vt/input_keys.h).
//
// From tmux's input-keys.c:
// Copyright (c) 2007 Nicholas Marriott <nicholas.marriott@gmail.com>
// ISC licence: see COPYING.
#include "sessions/input.h"

#include "sessions/keys.h"
#include "vt/screen.h"

// MOUSE_PARAM_*: the X10 encoding's offsets and limits.
#define INPUT_KEYS_MOUSE_MAX 0xffu
#define INPUT_KEYS_MOUSE_UTF8_MAX 0x7ffu
#define INPUT_KEYS_MOUSE_BTN_OFF 0x20u
#define INPUT_KEYS_MOUSE_POS_OFF 0x21u

static bool input_keys_mouse_drag(uint32_t b) {
    return (b & 32) != 0;
}

static bool input_keys_mouse_release(uint32_t b) {
    return (b & 195) == 3;
}

// input_key_split2: a character as at most two UTF-8 bytes (mode 1005).
static void input_keys_split2(uint32_t c, struct buf *out) {
    if (c > 0x7f) {
        buf_put_byte(out, (char)(uint8_t)((c >> 6) | 0xc0));
        buf_put_byte(out, (char)(uint8_t)((c & 0x3f) | 0x80));
    } else {
        buf_put_byte(out, (char)(uint8_t)c);
    }
}

// X10's position: past what it can carry is held at its last.
static uint8_t input_keys_x10_position(uint32_t v) {
    uint32_t p = v > UINT32_MAX - INPUT_KEYS_MOUSE_POS_OFF ? UINT32_MAX : v + INPUT_KEYS_MOUSE_POS_OFF;
    return (uint8_t)(p < INPUT_KEYS_MOUSE_MAX ? p : INPUT_KEYS_MOUSE_MAX);
}

bool sessions_input_key_get_mouse(uint32_t mode, const struct sessions_mouse *m, uint32_t x, uint32_t y,
                                  struct buf *out) {
    // Motion only in button or all mode, and nothing without a mouse mode.
    if (input_keys_mouse_drag(m->b) && (mode & VT_MOTION_MOUSE_MODES) == 0) {
        return false;
    }
    if ((mode & VT_ALL_MOUSE_MODES) == 0) {
        return false;
    }

    // A release, unless in all mode: SGR says it in its final byte; otherwise the last event was
    // a release too.
    if (m->sgr_type != ' ') {
        if (input_keys_mouse_drag(m->sgr_b) && input_keys_mouse_release(m->sgr_b) &&
            (mode & VT_MODE_MOUSE_ALL) == 0) {
            return false;
        }
    } else if (input_keys_mouse_drag(m->b) && input_keys_mouse_release(m->b) && input_keys_mouse_release(m->lb) &&
               (mode & VT_MODE_MOUSE_ALL) == 0) {
        return false;
    }

    // SGR (1006) only when the program asked and the terminal sent it (an old release can't say
    // which button); else UTF-8 (1005) if asked, else X10.
    if (m->sgr_type != ' ' && (mode & VT_MODE_MOUSE_SGR) != 0) {
        uint32_t type = m->sgr_type;
        struct vt_utf8_data ud;
        str t;
        if (type > 0x10ffff || (type >= 0xd800 && type <= 0xdfff) || !vt_utf8_from_codepoint(type, &ud)) {
            t = STR(" ");
        } else {
            t = vt_utf8_bytes(&ud);
        }
        buf_format(out, "\x1b[<%u;%u;%u%.*s", m->sgr_b, x + 1, y + 1, (int)t.len, t.ptr);
    } else if ((mode & VT_MODE_MOUSE_UTF8) != 0) {
        if (m->b > INPUT_KEYS_MOUSE_UTF8_MAX - INPUT_KEYS_MOUSE_BTN_OFF ||
            x > INPUT_KEYS_MOUSE_UTF8_MAX - INPUT_KEYS_MOUSE_POS_OFF ||
            y > INPUT_KEYS_MOUSE_UTF8_MAX - INPUT_KEYS_MOUSE_POS_OFF) {
            return false;
        }
        buf_put(out, STR("\x1b[M"));
        input_keys_split2(m->b + INPUT_KEYS_MOUSE_BTN_OFF, out);
        input_keys_split2(x + INPUT_KEYS_MOUSE_POS_OFF, out);
        input_keys_split2(y + INPUT_KEYS_MOUSE_POS_OFF, out);
    } else {
        if (m->b + INPUT_KEYS_MOUSE_BTN_OFF > INPUT_KEYS_MOUSE_MAX) {
            return false;
        }
        buf_put(out, STR("\x1b[M"));
        buf_put_byte(out, (char)(uint8_t)(m->b + INPUT_KEYS_MOUSE_BTN_OFF));
        buf_put_byte(out, (char)input_keys_x10_position(x));
        buf_put_byte(out, (char)input_keys_x10_position(y));
    }
    return true;
}

bool sessions_input_key_mouse(uint32_t mode, const struct sessions_mouse *m, bool at, uint32_t x, uint32_t y,
                              bool visible, struct buf *out) {
    if (m->ignore || (mode & VT_ALL_MOUSE_MODES) == 0) {
        return false;
    }
    if (!at) {
        return false;
    }
    if (!visible) {
        return false;
    }
    return sessions_input_key_get_mouse(mode, m, x, y, out);
}
