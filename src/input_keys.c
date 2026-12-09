// Keys and mouse to a program (input-keys.c), as the pane's modes ask: application cursor and
// keypad keys, bracketed paste, extended keys (modifyOtherKeys 1 and 2, in xterm's or the CSI u
// form), and mouse modes 1000/1002/1003 with the 1005 and 1006 encodings.
//
// From tmux's input-keys.c:
// Copyright (c) 2007 Nicholas Marriott <nicholas.marriott@gmail.com>
// ISC licence: see COPYING.
#include "sessions/input.h"

#include "sessions/keys.h"
#include "sessions/screen.h"

// The keys with fixed sequences (input_key_defaults). A key with KEYC_BUILD_MODIFIERS stands for
// its seven modified forms, `_` replaced by the modifier's number.
struct input_keys_default {
    platform_key_code key;
    const char *data;
};

static const struct input_keys_default input_keys_defaults[] = {
    // Paste keys.
    {PLATFORM_KEYC_PASTE_START, "\x1b[200~"},
    {PLATFORM_KEYC_PASTE_START | PLATFORM_KEYC_IMPLIED_META, "\x1b[200~"},
    {PLATFORM_KEYC_PASTE_END, "\x1b[201~"},
    {PLATFORM_KEYC_PASTE_END | PLATFORM_KEYC_IMPLIED_META, "\x1b[201~"},
    // Function keys.
    {PLATFORM_KEYC_F1, "\x1bOP"},
    {PLATFORM_KEYC_F2, "\x1bOQ"},
    {PLATFORM_KEYC_F3, "\x1bOR"},
    {PLATFORM_KEYC_F4, "\x1bOS"},
    {PLATFORM_KEYC_F5, "\x1b[15~"},
    {PLATFORM_KEYC_F6, "\x1b[17~"},
    {PLATFORM_KEYC_F7, "\x1b[18~"},
    {PLATFORM_KEYC_F8, "\x1b[19~"},
    {PLATFORM_KEYC_F9, "\x1b[20~"},
    {PLATFORM_KEYC_F10, "\x1b[21~"},
    {PLATFORM_KEYC_F11, "\x1b[23~"},
    {PLATFORM_KEYC_F12, "\x1b[24~"},
    {PLATFORM_KEYC_IC, "\x1b[2~"},
    {PLATFORM_KEYC_DC, "\x1b[3~"},
    {PLATFORM_KEYC_HOME, "\x1b[1~"},
    {PLATFORM_KEYC_END, "\x1b[4~"},
    {PLATFORM_KEYC_NPAGE, "\x1b[6~"},
    {PLATFORM_KEYC_PPAGE, "\x1b[5~"},
    {PLATFORM_KEYC_BTAB, "\x1b[Z"},
    // Arrow keys.
    {PLATFORM_KEYC_UP | PLATFORM_KEYC_CURSOR, "\x1bOA"},
    {PLATFORM_KEYC_DOWN | PLATFORM_KEYC_CURSOR, "\x1bOB"},
    {PLATFORM_KEYC_RIGHT | PLATFORM_KEYC_CURSOR, "\x1bOC"},
    {PLATFORM_KEYC_LEFT | PLATFORM_KEYC_CURSOR, "\x1bOD"},
    {PLATFORM_KEYC_UP, "\x1b[A"},
    {PLATFORM_KEYC_DOWN, "\x1b[B"},
    {PLATFORM_KEYC_RIGHT, "\x1b[C"},
    {PLATFORM_KEYC_LEFT, "\x1b[D"},
    // Keypad keys.
    {PLATFORM_KEYC_KP_SLASH | PLATFORM_KEYC_KEYPAD, "\x1bOo"},
    {PLATFORM_KEYC_KP_STAR | PLATFORM_KEYC_KEYPAD, "\x1bOj"},
    {PLATFORM_KEYC_KP_MINUS | PLATFORM_KEYC_KEYPAD, "\x1bOm"},
    {PLATFORM_KEYC_KP_SEVEN | PLATFORM_KEYC_KEYPAD, "\x1bOw"},
    {PLATFORM_KEYC_KP_EIGHT | PLATFORM_KEYC_KEYPAD, "\x1bOx"},
    {PLATFORM_KEYC_KP_NINE | PLATFORM_KEYC_KEYPAD, "\x1bOy"},
    {PLATFORM_KEYC_KP_PLUS | PLATFORM_KEYC_KEYPAD, "\x1bOk"},
    {PLATFORM_KEYC_KP_FOUR | PLATFORM_KEYC_KEYPAD, "\x1bOt"},
    {PLATFORM_KEYC_KP_FIVE | PLATFORM_KEYC_KEYPAD, "\x1bOu"},
    {PLATFORM_KEYC_KP_SIX | PLATFORM_KEYC_KEYPAD, "\x1bOv"},
    {PLATFORM_KEYC_KP_ONE | PLATFORM_KEYC_KEYPAD, "\x1bOq"},
    {PLATFORM_KEYC_KP_TWO | PLATFORM_KEYC_KEYPAD, "\x1bOr"},
    {PLATFORM_KEYC_KP_THREE | PLATFORM_KEYC_KEYPAD, "\x1bOs"},
    {PLATFORM_KEYC_KP_ENTER | PLATFORM_KEYC_KEYPAD, "\x1bOM"},
    {PLATFORM_KEYC_KP_ZERO | PLATFORM_KEYC_KEYPAD, "\x1bOp"},
    {PLATFORM_KEYC_KP_PERIOD | PLATFORM_KEYC_KEYPAD, "\x1bOn"},
    {PLATFORM_KEYC_KP_SLASH, "/"},
    {PLATFORM_KEYC_KP_STAR, "*"},
    {PLATFORM_KEYC_KP_MINUS, "-"},
    {PLATFORM_KEYC_KP_SEVEN, "7"},
    {PLATFORM_KEYC_KP_EIGHT, "8"},
    {PLATFORM_KEYC_KP_NINE, "9"},
    {PLATFORM_KEYC_KP_PLUS, "+"},
    {PLATFORM_KEYC_KP_FOUR, "4"},
    {PLATFORM_KEYC_KP_FIVE, "5"},
    {PLATFORM_KEYC_KP_SIX, "6"},
    {PLATFORM_KEYC_KP_ONE, "1"},
    {PLATFORM_KEYC_KP_TWO, "2"},
    {PLATFORM_KEYC_KP_THREE, "3"},
    {PLATFORM_KEYC_KP_ENTER, "\r"},
    {PLATFORM_KEYC_KP_ZERO, "0"},
    {PLATFORM_KEYC_KP_PERIOD, "."},
    // Keys with an embedded modifier.
    {PLATFORM_KEYC_F1 | PLATFORM_KEYC_BUILD_MODIFIERS, "\x1b[1;_P"},
    {PLATFORM_KEYC_F2 | PLATFORM_KEYC_BUILD_MODIFIERS, "\x1b[1;_Q"},
    {PLATFORM_KEYC_F3 | PLATFORM_KEYC_BUILD_MODIFIERS, "\x1b[1;_R"},
    {PLATFORM_KEYC_F4 | PLATFORM_KEYC_BUILD_MODIFIERS, "\x1b[1;_S"},
    {PLATFORM_KEYC_F5 | PLATFORM_KEYC_BUILD_MODIFIERS, "\x1b[15;_~"},
    {PLATFORM_KEYC_F6 | PLATFORM_KEYC_BUILD_MODIFIERS, "\x1b[17;_~"},
    {PLATFORM_KEYC_F7 | PLATFORM_KEYC_BUILD_MODIFIERS, "\x1b[18;_~"},
    {PLATFORM_KEYC_F8 | PLATFORM_KEYC_BUILD_MODIFIERS, "\x1b[19;_~"},
    {PLATFORM_KEYC_F9 | PLATFORM_KEYC_BUILD_MODIFIERS, "\x1b[20;_~"},
    {PLATFORM_KEYC_F10 | PLATFORM_KEYC_BUILD_MODIFIERS, "\x1b[21;_~"},
    {PLATFORM_KEYC_F11 | PLATFORM_KEYC_BUILD_MODIFIERS, "\x1b[23;_~"},
    {PLATFORM_KEYC_F12 | PLATFORM_KEYC_BUILD_MODIFIERS, "\x1b[24;_~"},
    {PLATFORM_KEYC_UP | PLATFORM_KEYC_BUILD_MODIFIERS, "\x1b[1;_A"},
    {PLATFORM_KEYC_DOWN | PLATFORM_KEYC_BUILD_MODIFIERS, "\x1b[1;_B"},
    {PLATFORM_KEYC_RIGHT | PLATFORM_KEYC_BUILD_MODIFIERS, "\x1b[1;_C"},
    {PLATFORM_KEYC_LEFT | PLATFORM_KEYC_BUILD_MODIFIERS, "\x1b[1;_D"},
    {PLATFORM_KEYC_HOME | PLATFORM_KEYC_BUILD_MODIFIERS, "\x1b[1;_H"},
    {PLATFORM_KEYC_END | PLATFORM_KEYC_BUILD_MODIFIERS, "\x1b[1;_F"},
    {PLATFORM_KEYC_PPAGE | PLATFORM_KEYC_BUILD_MODIFIERS, "\x1b[5;_~"},
    {PLATFORM_KEYC_NPAGE | PLATFORM_KEYC_BUILD_MODIFIERS, "\x1b[6;_~"},
    {PLATFORM_KEYC_IC | PLATFORM_KEYC_BUILD_MODIFIERS, "\x1b[2;_~"},
    {PLATFORM_KEYC_DC | PLATFORM_KEYC_BUILD_MODIFIERS, "\x1b[3;_~"},
};

// input_key_modifiers: the modifiers each xterm modifier number (2 to 8) means.
static const platform_key_code input_keys_modifiers[9] = {
    0,
    0,
    PLATFORM_KEYC_SHIFT,
    PLATFORM_KEYC_META | PLATFORM_KEYC_IMPLIED_META,
    PLATFORM_KEYC_SHIFT | PLATFORM_KEYC_META | PLATFORM_KEYC_IMPLIED_META,
    PLATFORM_KEYC_CTRL,
    PLATFORM_KEYC_SHIFT | PLATFORM_KEYC_CTRL,
    PLATFORM_KEYC_META | PLATFORM_KEYC_IMPLIED_META | PLATFORM_KEYC_CTRL,
    PLATFORM_KEYC_SHIFT | PLATFORM_KEYC_META | PLATFORM_KEYC_IMPLIED_META | PLATFORM_KEYC_CTRL,
};

// input_key_get from input_key_build's tree: the first entry for a key wins (RB_INSERT keeps the
// first of two equal keys). *digit is the modifier number for a built entry, 0 for a plain one.
static bool input_keys_lookup(platform_key_code key, const char **data, char *digit) {
    for (size_t i = 0; i < sizeof input_keys_defaults / sizeof input_keys_defaults[0]; i++) {
        const struct input_keys_default *ike = &input_keys_defaults[i];
        if ((ike->key & PLATFORM_KEYC_BUILD_MODIFIERS) == 0) {
            if (ike->key == key) {
                *data = ike->data;
                *digit = 0;
                return true;
            }
            continue;
        }
        platform_key_code base = ike->key & ~PLATFORM_KEYC_BUILD_MODIFIERS;
        for (uint8_t j = 2; j < 9; j++) {
            if ((base | input_keys_modifiers[j]) == key) {
                *data = ike->data;
                *digit = (char)('0' + j);
                return true;
            }
        }
    }
    return false;
}

// An entry's bytes, its first `_` the modifier number when built.
static void input_keys_put(struct buf *out, const char *data, char digit) {
    bool replaced = digit == 0;
    for (size_t i = 0; data[i] != 0; i++) {
        if (!replaced && data[i] == '_') {
            buf_put_byte(out, digit);
            replaced = true;
        } else {
            buf_put_byte(out, data[i]);
        }
    }
}

// The first character of bytes that are all valid UTF-8 (str::from_utf8, then its first char).
static bool input_keys_first_char(str s, uint32_t *out) {
    bool have_first = false;
    size_t i = 0;
    while (i < s.len) {
        uint8_t c = (uint8_t)s.ptr[i];
        uint32_t cp;
        size_t n;
        uint32_t min;
        if (c < 0x80) {
            cp = c;
            n = 1;
            min = 0;
        } else if ((c & 0xe0) == 0xc0) {
            cp = c & 0x1fu;
            n = 2;
            min = 0x80;
        } else if ((c & 0xf0) == 0xe0) {
            cp = c & 0x0fu;
            n = 3;
            min = 0x800;
        } else if ((c & 0xf8) == 0xf0) {
            cp = c & 0x07u;
            n = 4;
            min = 0x10000;
        } else {
            return false;
        }
        if (s.len - i < n) {
            return false;
        }
        for (size_t k = 1; k < n; k++) {
            uint8_t cc = (uint8_t)s.ptr[i + k];
            if ((cc & 0xc0) != 0x80) {
                return false;
            }
            cp = (cp << 6) | (cc & 0x3fu);
        }
        if (cp < min || cp > 0x10ffff || (cp >= 0xd800 && cp <= 0xdfff)) {
            return false;
        }
        if (!have_first) {
            *out = cp;
            have_first = true;
        }
        i += n;
    }
    return have_first;
}

// input_key_extended: a modified key as CSI 27 ; m ; k ~ (extended-keys-format xterm) or CSI k ; m
// u (csi-u).
STATUS static enum status input_keys_extended(const struct sessions_input_key_env *env, struct buf *out,
                                              platform_key_code key) {
    platform_key_code m = key & PLATFORM_KEYC_MASK_MODIFIERS;
    char modifier;
    if (m == PLATFORM_KEYC_SHIFT) {
        modifier = '2';
    } else if (m == PLATFORM_KEYC_META) {
        modifier = '3';
    } else if (m == (PLATFORM_KEYC_SHIFT | PLATFORM_KEYC_META)) {
        modifier = '4';
    } else if (m == PLATFORM_KEYC_CTRL) {
        modifier = '5';
    } else if (m == (PLATFORM_KEYC_SHIFT | PLATFORM_KEYC_CTRL)) {
        modifier = '6';
    } else if (m == (PLATFORM_KEYC_META | PLATFORM_KEYC_CTRL)) {
        modifier = '7';
    } else if (m == (PLATFORM_KEYC_SHIFT | PLATFORM_KEYC_META | PLATFORM_KEYC_CTRL)) {
        modifier = '8';
    } else {
        return status_failed;
    }

    uint64_t k;
    if (platform_key_is_unicode(key)) {
        struct buf bytes;
        buf_init(&bytes, out->a);
        env->unicode_bytes(env->self, (uint32_t)(key & PLATFORM_KEYC_MASK_KEY), &bytes);
        uint32_t c;
        bool ok = input_keys_first_char(buf_str(&bytes), &c);
        buf_drop(&bytes);
        if (!ok) {
            return status_failed;
        }
        k = c;
    } else {
        k = key & PLATFORM_KEYC_MASK_KEY;
    }

    if (env->global_option(env->self, STR("extended-keys-format")) == 1) {
        buf_format(out, "\x1b[27;%c;%llu~", modifier, (unsigned long long)k);
    } else {
        buf_format(out, "\x1b[%llu;%cu", (unsigned long long)k, modifier);
    }
    return status_ok;
}

// input_key_vt10x: the standard mode, Ctrl+key as a C0 control (a few as printable characters, as
// the terminals in museums did), Meta as a leading Escape.
STATUS static enum status input_keys_vt10x(const struct sessions_input_key_env *env, struct buf *out,
                                           platform_key_code key) {
    static const char standard_map0[] = "1!9(0)=+;:'\",<.>/-8? 2";
    static const char standard_map1[] = "119900=+;;'',,..\x1f\x1f\x7f\x7f\0\0";
    // The maps' lengths, without the literal's NUL (the second holds NULs of its own).
    const size_t map0_len = sizeof standard_map0 - 1;
    const size_t map1_len = sizeof standard_map1 - 1;

    if ((key & PLATFORM_KEYC_META) != 0) {
        buf_put_byte(out, 0x1b);
    }

    // Standard mode has no way to give a Unicode key's modifiers, so they go.
    if (platform_key_is_unicode(key)) {
        env->unicode_bytes(env->self, (uint32_t)key, out);
        return status_ok;
    }

    // Tab, CR and LF aren't taken by the C0 mapping.
    platform_key_code onlykey = key & PLATFORM_KEYC_MASK_KEY;
    if (onlykey == '\r' || onlykey == '\n' || onlykey == '\t') {
        key &= ~PLATFORM_KEYC_CTRL;
    }

    // Ctrl+key to a C0 control, except some, remapped to printable ASCII. Shift needs nothing: no
    // terminal sends the base key with Shift, only the shifted key.
    if ((key & PLATFORM_KEYC_CTRL) != 0) {
        // strchr takes the key as a char, so only its low byte counts, and NUL finds the map's
        // end, whose counterpart is NUL.
        uint8_t c = (uint8_t)onlykey;
        bool found = false;
        size_t p = 0;
        if (c == 0) {
            found = true;
            p = map0_len;
        } else {
            for (size_t i = 0; i < map0_len; i++) {
                if ((uint8_t)standard_map0[i] == c) {
                    found = true;
                    p = i;
                    break;
                }
            }
        }
        if (found) {
            key = p < map1_len ? (uint8_t)standard_map1[p] : 0;
        } else if (onlykey >= '3' && onlykey <= '7') {
            key = onlykey - 0x18;
        } else if (onlykey >= '@' && onlykey <= '~') {
            key = onlykey & 0x1f;
        } else {
            return status_failed;
        }
    }

    buf_put_byte(out, (char)(key & 0x7f));
    return status_ok;
}

// input_key_mode1: the keys modifyOtherKeys 1 still sends in the standard mode.
STATUS static enum status input_keys_mode1(const struct sessions_input_key_env *env, struct buf *out,
                                           platform_key_code key) {
    // A plain or shifted key with Meta.
    if ((key & (PLATFORM_KEYC_CTRL | PLATFORM_KEYC_META)) == PLATFORM_KEYC_META) {
        return input_keys_vt10x(env, out, key);
    }

    // As https://invisible-island.net/xterm/modified-keys-us-pc105.html has it.
    platform_key_code onlykey = key & PLATFORM_KEYC_MASK_KEY;
    if ((key & PLATFORM_KEYC_CTRL) != 0 &&
        (onlykey == ' ' || onlykey == '/' || onlykey == '@' || onlykey == '^' || (onlykey >= '2' && onlykey <= '8') ||
         (onlykey >= '@' && onlykey <= '~'))) {
        return input_keys_vt10x(env, out, key);
    }
    return status_failed;
}

STATUS enum status sessions_input_key(uint32_t mode, const struct sessions_input_key_env *env, struct buf *out,
                                      platform_key_code key) {
    // Mouse keys need a pane.
    if (platform_key_is_mouse(key)) {
        return status_ok;
    }

    // Literal keys go as themselves (eight bits at most).
    if ((key & PLATFORM_KEYC_LITERAL) != 0) {
        buf_put_byte(out, (char)(uint8_t)key);
        return status_ok;
    }

    // Backspace is what the backspace option says.
    if ((key & PLATFORM_KEYC_MASK_KEY) == PLATFORM_KEYC_BSPACE) {
        platform_key_code newkey = (platform_key_code)env->global_option(env->self, STR("backspace"));
        if ((key & PLATFORM_KEYC_MASK_MODIFIERS) == 0) {
            bool has_byte = false;
            uint8_t byte = 0;
            if ((newkey & PLATFORM_KEYC_MASK_MODIFIERS) == 0) {
                has_byte = true;
                byte = (uint8_t)newkey;
            } else if ((newkey & PLATFORM_KEYC_MASK_MODIFIERS) == PLATFORM_KEYC_CTRL) {
                newkey &= PLATFORM_KEYC_MASK_KEY;
                if (newkey == '?') {
                    has_byte = true;
                    byte = 0x7f;
                } else if (newkey >= '@' && newkey <= '_') {
                    has_byte = true;
                    byte = (uint8_t)(newkey - 0x40);
                } else if (newkey >= 'a' && newkey <= 'z') {
                    has_byte = true;
                    byte = (uint8_t)(newkey - 0x60);
                }
            }
            // 255 was input-keys.c's "none".
            if (has_byte && byte != 255) {
                buf_put_byte(out, (char)byte);
            }
            return status_ok;
        }
        key = newkey | (key & (PLATFORM_KEYC_MASK_FLAGS | PLATFORM_KEYC_MASK_MODIFIERS));
    }

    // Backtab: Shift+Tab in xterm's extended mode, else no modifiers.
    if ((key & PLATFORM_KEYC_MASK_KEY) == PLATFORM_KEYC_BTAB) {
        if ((mode & SESSIONS_MODE_KEYS_EXTENDED_2) != 0) {
            key = 0x09 | (key & ~PLATFORM_KEYC_MASK_KEY) | PLATFORM_KEYC_SHIFT;
        } else {
            key &= ~PLATFORM_KEYC_MASK_MODIFIERS;
        }
    }

    // A 7-bit key that isn't a C0 control the keyboard can't type, or a Unicode key, with no
    // modifiers.
    if ((key & ~PLATFORM_KEYC_MASK_KEY) == 0) {
        if (key == PLATFORM_C0_HT || key == PLATFORM_C0_CR || key == PLATFORM_C0_ESC || (key >= 0x20 && key <= 0x7f)) {
            buf_put_byte(out, (char)(uint8_t)key);
            return status_ok;
        }
        if (platform_key_is_unicode(key)) {
            env->unicode_bytes(env->self, (uint32_t)key, out);
            return status_ok;
        }
    }

    // The VT10x keys, in application keypad or cursor mode only when the pane is.
    if ((mode & SESSIONS_MODE_KKEYPAD) == 0) {
        key &= ~PLATFORM_KEYC_KEYPAD;
    }
    if ((mode & SESSIONS_MODE_KCURSOR) == 0) {
        key &= ~PLATFORM_KEYC_CURSOR;
    }
    const char *data = nullptr;
    char digit = 0;
    bool found = input_keys_lookup(key, &data, &digit);
    if (!found && (key & PLATFORM_KEYC_META) != 0 && (key & PLATFORM_KEYC_IMPLIED_META) == 0) {
        found = input_keys_lookup(key & ~PLATFORM_KEYC_META, &data, &digit);
    }
    if (!found && (key & PLATFORM_KEYC_CURSOR) != 0) {
        found = input_keys_lookup(key & ~PLATFORM_KEYC_CURSOR, &data, &digit);
    }
    if (!found && (key & PLATFORM_KEYC_KEYPAD) != 0) {
        found = input_keys_lookup(key & ~PLATFORM_KEYC_KEYPAD, &data, &digit);
    }
    if (found) {
        if (platform_key_is_paste(key) && (mode & SESSIONS_MODE_BRACKETPASTE) == 0) {
            return status_ok;
        }
        if ((key & PLATFORM_KEYC_META) != 0 && (key & PLATFORM_KEYC_IMPLIED_META) == 0) {
            buf_put_byte(out, 0x1b);
        }
        input_keys_put(out, data, digit);
        return status_ok;
    }

    // The world's own key codes go nowhere.
    if ((key >= PLATFORM_KEYC_BASE && key < PLATFORM_KEYC_BASE_END) ||
        (key >= PLATFORM_KEYC_USER && key < PLATFORM_KEYC_USER_END)) {
        return status_ok;
    }

    // No fixed sequence: an extended key as the pane's mode asks. Something that can't be typed
    // (Ctrl+Shift+2 rather than Ctrl+Shift+@) may come out wrong.
    switch (mode & SESSIONS_EXTENDED_KEY_MODES) {
    case SESSIONS_MODE_KEYS_EXTENDED_2:
        // Every modified key in the extended form.
        return input_keys_extended(env, out, key);
    case SESSIONS_MODE_KEYS_EXTENDED:
        // Some still in the standard form, for programs that don't know extended keys.
        if (input_keys_mode1(env, out, key) != status_ok) {
            return input_keys_extended(env, out, key);
        }
        return status_ok;
    default:
        return input_keys_vt10x(env, out, key);
    }
}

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
    if (input_keys_mouse_drag(m->b) && (mode & SESSIONS_MOTION_MOUSE_MODES) == 0) {
        return false;
    }
    if ((mode & SESSIONS_ALL_MOUSE_MODES) == 0) {
        return false;
    }

    // A release, unless in all mode: SGR says it in its final byte; otherwise the last event was
    // a release too.
    if (m->sgr_type != ' ') {
        if (input_keys_mouse_drag(m->sgr_b) && input_keys_mouse_release(m->sgr_b) &&
            (mode & SESSIONS_MODE_MOUSE_ALL) == 0) {
            return false;
        }
    } else if (input_keys_mouse_drag(m->b) && input_keys_mouse_release(m->b) && input_keys_mouse_release(m->lb) &&
               (mode & SESSIONS_MODE_MOUSE_ALL) == 0) {
        return false;
    }

    // SGR (1006) only when the program asked and the terminal sent it (an old release can't say
    // which button); else UTF-8 (1005) if asked, else X10.
    if (m->sgr_type != ' ' && (mode & SESSIONS_MODE_MOUSE_SGR) != 0) {
        uint32_t type = m->sgr_type;
        struct sessions_utf8_data ud;
        str t;
        if (type > 0x10ffff || (type >= 0xd800 && type <= 0xdfff) || !sessions_utf8_from_codepoint(type, &ud)) {
            t = STR(" ");
        } else {
            t = sessions_utf8_bytes(&ud);
        }
        buf_format(out, "\x1b[<%u;%u;%u%.*s", m->sgr_b, x + 1, y + 1, (int)t.len, t.ptr);
    } else if ((mode & SESSIONS_MODE_MOUSE_UTF8) != 0) {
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
    if (m->ignore || (mode & SESSIONS_ALL_MOUSE_MODES) == 0) {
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
