// Keys: their names, and a character's key code.
//
// From tmux's key-string.c and utf8.c:
// Copyright (c) 2007 Nicholas Marriott <nicholas.marriott@gmail.com>
// Copyright (c) 2008 Nicholas Marriott <nicholas.marriott@gmail.com>
// ISC licence: see COPYING.
#include "sessions/keys.h"

#include "base/ascii.h"
#include "base/utf8.h"
#include "uniseg.h"

struct sessions_key_event sessions_key_event_of_key(platform_key_code key) {
    return (struct sessions_key_event){.key = key};
}

// --- UTF-8 ----------------------------------------------------------------------------------------

// A code point as UTF-8 into out (4 bytes), its size returned. ch is a Unicode scalar value. Kept
// beside ix/base's utf8_encode, which appends to a buf: a key's code is packed from these bytes on
// every key pressed, with no allocation.
static size_t keys_encode_utf8(uint32_t ch, uint8_t out[4]) {
    if (ch < 0x80) {
        out[0] = (uint8_t)ch;
        return 1;
    }
    if (ch < 0x800) {
        out[0] = (uint8_t)(0xc0 | (ch >> 6));
        out[1] = (uint8_t)(0x80 | (ch & 0x3f));
        return 2;
    }
    if (ch < 0x10000) {
        out[0] = (uint8_t)(0xe0 | (ch >> 12));
        out[1] = (uint8_t)(0x80 | ((ch >> 6) & 0x3f));
        out[2] = (uint8_t)(0x80 | (ch & 0x3f));
        return 3;
    }
    out[0] = (uint8_t)(0xf0 | (ch >> 18));
    out[1] = (uint8_t)(0x80 | ((ch >> 12) & 0x3f));
    out[2] = (uint8_t)(0x80 | ((ch >> 6) & 0x3f));
    out[3] = (uint8_t)(0x80 | (ch & 0x3f));
    return 4;
}

static bool keys_is_scalar(uint32_t ch) {
    return ch <= 0x10ffff && !(ch >= 0xd800 && ch <= 0xdfff);
}

// The character s starts with, strictly (no overlong form, surrogate or code point past
// U+10FFFF), and its size; false when s is empty or doesn't start with one. ix/base reads it: a bad
// byte reads as U+FFFD one byte wide, which a well-formed U+FFFD (three bytes) never is.
static bool keys_decode_utf8(str s, uint32_t *ch, size_t *size) {
    size_t width;
    uint32_t r = utf8_decode(s, 0, &width);
    if (width == 0 || (r == UTF8_REPLACEMENT && width == 1)) {
        return false;
    }
    *ch = r;
    *size = width;
    return true;
}

platform_key_code sessions_key_unicode(uint32_t ch) {
    uint8_t bytes[4];
    size_t n = keys_encode_utf8(ch, bytes);
    uint64_t width = uniseg_string_width((str){(const char *)bytes, n});
    if (width > 2) {
        width = 2;
    }
    uint64_t low = 0;
    if (n <= 3) {
        for (size_t i = 0; i < n; i++) {
            low |= (uint64_t)bytes[i] << (8 * i);
        }
    } else {
        low = ch;
    }
    return ((uint64_t)n << 24) | ((width + 1) << 29) | low;
}

bool sessions_key_unicode_char(platform_key_code key, uint32_t *ch) {
    uint64_t k = key & PLATFORM_KEYC_MASK_KEY;
    size_t size = (size_t)((k >> 24) & 0x1f);
    if (size >= 1 && size <= 3) {
        char bytes[3];
        for (size_t i = 0; i < size; i++) {
            bytes[i] = (char)((k >> (8 * i)) & 0xff);
        }
        size_t used;
        if (!keys_decode_utf8((str){bytes, size}, ch, &used)) {
            return false;
        }
        return used == size;
    }
    if (size == 4) {
        uint32_t v = (uint32_t)(k & 0xffffff);
        if (!keys_is_scalar(v)) {
            return false;
        }
        *ch = v;
        return true;
    }
    return false;
}

// --- Names ----------------------------------------------------------------------------------------

#define KEYS_IM PLATFORM_KEYC_IMPLIED_META

// The names keys are known by (key_string_table), in the table's order: a key prints as the first
// name it has here.
static const struct {
    const char *name;
    platform_key_code key;
} keys_names[] = {
    {"F1", PLATFORM_KEYC_F1 | KEYS_IM},
    {"F2", PLATFORM_KEYC_F2 | KEYS_IM},
    {"F3", PLATFORM_KEYC_F3 | KEYS_IM},
    {"F4", PLATFORM_KEYC_F4 | KEYS_IM},
    {"F5", PLATFORM_KEYC_F5 | KEYS_IM},
    {"F6", PLATFORM_KEYC_F6 | KEYS_IM},
    {"F7", PLATFORM_KEYC_F7 | KEYS_IM},
    {"F8", PLATFORM_KEYC_F8 | KEYS_IM},
    {"F9", PLATFORM_KEYC_F9 | KEYS_IM},
    {"F10", PLATFORM_KEYC_F10 | KEYS_IM},
    {"F11", PLATFORM_KEYC_F11 | KEYS_IM},
    {"F12", PLATFORM_KEYC_F12 | KEYS_IM},
    {"IC", PLATFORM_KEYC_IC | KEYS_IM},
    {"Insert", PLATFORM_KEYC_IC | KEYS_IM},
    {"DC", PLATFORM_KEYC_DC | KEYS_IM},
    {"Delete", PLATFORM_KEYC_DC | KEYS_IM},
    {"Home", PLATFORM_KEYC_HOME | KEYS_IM},
    {"End", PLATFORM_KEYC_END | KEYS_IM},
    {"NPage", PLATFORM_KEYC_NPAGE | KEYS_IM},
    {"PageDown", PLATFORM_KEYC_NPAGE | KEYS_IM},
    {"PgDn", PLATFORM_KEYC_NPAGE | KEYS_IM},
    {"PPage", PLATFORM_KEYC_PPAGE | KEYS_IM},
    {"PageUp", PLATFORM_KEYC_PPAGE | KEYS_IM},
    {"PgUp", PLATFORM_KEYC_PPAGE | KEYS_IM},
    {"BTab", PLATFORM_KEYC_BTAB},
    {"Win", PLATFORM_KEYC_WIN},
    {"Space", ' '},
    {"BSpace", PLATFORM_KEYC_BSPACE},
    // C0 control characters other than Tab, Enter and Escape are never keys, but are named so one
    // shows in a log.
    {"[NUL]", 0x00},
    {"[SOH]", 0x01},
    {"[STX]", 0x02},
    {"[ETX]", 0x03},
    {"[EOT]", 0x04},
    {"[ENQ]", 0x05},
    {"[ASC]", 0x06},
    {"[BEL]", 0x07},
    {"[BS]", 0x08},
    {"Tab", 0x09},
    {"[LF]", 0x0a},
    {"[VT]", 0x0b},
    {"[FF]", 0x0c},
    {"Enter", 0x0d},
    {"[SO]", 0x0e},
    {"[SI]", 0x0f},
    {"[DLE]", 0x10},
    {"[DC1]", 0x11},
    {"[DC2]", 0x12},
    {"[DC3]", 0x13},
    {"[DC4]", 0x14},
    {"[NAK]", 0x15},
    {"[SYN]", 0x16},
    {"[ETB]", 0x17},
    {"[CAN]", 0x18},
    {"[EM]", 0x19},
    {"[SUB]", 0x1a},
    {"Escape", 0x1b},
    {"[FS]", 0x1c},
    {"[GS]", 0x1d},
    {"[RS]", 0x1e},
    {"[US]", 0x1f},
    {"Up", PLATFORM_KEYC_UP | PLATFORM_KEYC_CURSOR | KEYS_IM},
    {"Down", PLATFORM_KEYC_DOWN | PLATFORM_KEYC_CURSOR | KEYS_IM},
    {"Left", PLATFORM_KEYC_LEFT | PLATFORM_KEYC_CURSOR | KEYS_IM},
    {"Right", PLATFORM_KEYC_RIGHT | PLATFORM_KEYC_CURSOR | KEYS_IM},
    {"KP/", PLATFORM_KEYC_KP_SLASH | PLATFORM_KEYC_KEYPAD},
    {"KP*", PLATFORM_KEYC_KP_STAR | PLATFORM_KEYC_KEYPAD},
    {"KP-", PLATFORM_KEYC_KP_MINUS | PLATFORM_KEYC_KEYPAD},
    {"KP7", PLATFORM_KEYC_KP_SEVEN | PLATFORM_KEYC_KEYPAD},
    {"KP8", PLATFORM_KEYC_KP_EIGHT | PLATFORM_KEYC_KEYPAD},
    {"KP9", PLATFORM_KEYC_KP_NINE | PLATFORM_KEYC_KEYPAD},
    {"KP+", PLATFORM_KEYC_KP_PLUS | PLATFORM_KEYC_KEYPAD},
    {"KP4", PLATFORM_KEYC_KP_FOUR | PLATFORM_KEYC_KEYPAD},
    {"KP5", PLATFORM_KEYC_KP_FIVE | PLATFORM_KEYC_KEYPAD},
    {"KP6", PLATFORM_KEYC_KP_SIX | PLATFORM_KEYC_KEYPAD},
    {"KP1", PLATFORM_KEYC_KP_ONE | PLATFORM_KEYC_KEYPAD},
    {"KP2", PLATFORM_KEYC_KP_TWO | PLATFORM_KEYC_KEYPAD},
    {"KP3", PLATFORM_KEYC_KP_THREE | PLATFORM_KEYC_KEYPAD},
    {"KPEnter", PLATFORM_KEYC_KP_ENTER | PLATFORM_KEYC_KEYPAD},
    {"KP0", PLATFORM_KEYC_KP_ZERO | PLATFORM_KEYC_KEYPAD},
    {"KP.", PLATFORM_KEYC_KP_PERIOD | PLATFORM_KEYC_KEYPAD},
};

static char keys_lower(char c) {
    return c >= 'A' && c <= 'Z' ? (char)(c - 'A' + 'a') : c;
}

static int keys_digit(char c, unsigned radix) {
    int d;
    if (c >= '0' && c <= '9') {
        d = c - '0';
    } else if (c >= 'a' && c <= 'z') {
        d = c - 'a' + 10;
    } else if (c >= 'A' && c <= 'Z') {
        d = c - 'A' + 10;
    } else {
        return -1;
    }
    return d < (int)radix ? d : -1;
}

// sscanf's %u or %x: leading white space, an optional sign, then the longest run of digits; false
// with no digits. A minus wraps, as C's does (to a number too large for any table).
static bool keys_scan_unsigned(str s, unsigned radix, uint64_t *out) {
    size_t i = 0;
    while (i < s.len && (s.ptr[i] == ' ' || s.ptr[i] == '\t' || s.ptr[i] == '\n' || s.ptr[i] == '\r' ||
                         s.ptr[i] == '\x0b' || s.ptr[i] == '\x0c')) {
        i++;
    }
    bool negative = false;
    if (i < s.len && (s.ptr[i] == '-' || s.ptr[i] == '+')) {
        negative = s.ptr[i] == '-';
        i++;
    }
    if (radix == 16 && i + 1 < s.len && s.ptr[i] == '0' && (s.ptr[i + 1] == 'x' || s.ptr[i + 1] == 'X')) {
        i += 2;
    }
    size_t start = i;
    uint64_t n = 0;
    bool over = false;
    while (i < s.len && keys_digit(s.ptr[i], radix) >= 0) {
        if (n > (UINT64_MAX - 35) / radix) {
            over = true;
        } else {
            n = n * radix + (uint64_t)keys_digit(s.ptr[i], radix);
        }
        i++;
    }
    if (i == start) {
        return false;
    }
    if (over || n > UINT32_MAX) {
        n = UINT32_MAX;
    }
    *out = negative ? (((uint64_t)UINT32_MAX + 1 - n) & UINT32_MAX) : n;
    return true;
}

// A name in the table, or a mouse key's (the table's KEYC_MOUSE_STRING rows), or UserN.
static platform_key_code keys_search_table(str name) {
    for (size_t i = 0; i < sizeof keys_names / sizeof keys_names[0]; i++) {
        if (ascii_same_fold(str_from(keys_names[i].name), name)) {
            return keys_names[i].key;
        }
    }
    for (size_t i = 0; i < platform_mouse_key_name_count; i++) {
        if (ascii_same_fold(platform_mouse_key_names[i].name, name)) {
            return platform_mouse_key_names[i].key;
        }
    }
    // sscanf("User%u"): the digits after it, anything after them ignored.
    if (str_starts_with(name, STR("User"))) {
        uint64_t n;
        if (keys_scan_unsigned(str_slice(name, 4, name.len), 10, &n) && n < PLATFORM_KEYC_NUSER) {
            return PLATFORM_KEYC_USER + n;
        }
    }
    return PLATFORM_KEYC_UNKNOWN;
}

platform_key_code sessions_key_lookup_string(str name) {
    if (ascii_same_fold(name, STR("None"))) {
        return PLATFORM_KEYC_NONE;
    }
    if (ascii_same_fold(name, STR("Any"))) {
        return PLATFORM_KEYC_ANY;
    }

    // A hexadecimal value.
    if (str_starts_with(name, STR("0x"))) {
        uint64_t u;
        if (!keys_scan_unsigned(str_slice(name, 2, name.len), 16, &u)) {
            return PLATFORM_KEYC_UNKNOWN;
        }
        if (u < 32) {
            return u;
        }
        if (!keys_is_scalar((uint32_t)u)) {
            return PLATFORM_KEYC_UNKNOWN;
        }
        return sessions_key_unicode((uint32_t)u);
    }

    // A short Ctrl key: ^a.
    platform_key_code modifiers = 0;
    if (name.len > 1 && name.ptr[0] == '^') {
        if (name.len == 2) {
            return (platform_key_code)(uint8_t)keys_lower(name.ptr[1]) | PLATFORM_KEYC_CTRL;
        }
        modifiers |= PLATFORM_KEYC_CTRL;
        name = str_slice(name, 1, name.len);
    }

    // Modifiers at the start (C-, M-, S-, W-, either case); another letter before a dash is no key.
    while (name.len >= 2 && name.ptr[1] == '-') {
        switch (name.ptr[0]) {
        case 'C':
        case 'c':
            modifiers |= PLATFORM_KEYC_CTRL;
            break;
        case 'M':
        case 'm':
            modifiers |= PLATFORM_KEYC_META;
            break;
        case 'S':
        case 's':
            modifiers |= PLATFORM_KEYC_SHIFT;
            break;
        case 'W':
        case 'w':
            modifiers |= PLATFORM_KEYC_SUPER;
            break;
        default:
            return PLATFORM_KEYC_UNKNOWN;
        }
        name = str_slice(name, 2, name.len);
    }
    if (name.len == 0) {
        return PLATFORM_KEYC_UNKNOWN;
    }

    uint32_t first;
    size_t size;
    if (!keys_decode_utf8(name, &first, &size)) {
        return PLATFORM_KEYC_UNKNOWN;
    }
    if (size == name.len) {
        if (first < 0x80) {
            // A standard ASCII key.
            if (first < 32) {
                return PLATFORM_KEYC_UNKNOWN;
            }
            return first | modifiers;
        }
        // One UTF-8 character.
        return sessions_key_unicode(first) | modifiers;
    }

    platform_key_code key = keys_search_table(name);
    if (key == PLATFORM_KEYC_UNKNOWN) {
        return PLATFORM_KEYC_UNKNOWN;
    }
    if ((modifiers & PLATFORM_KEYC_META) == 0) {
        key &= ~PLATFORM_KEYC_IMPLIED_META;
    }
    return key | modifiers;
}

bool sessions_key_from_name(str name, platform_key_code *out) {
    platform_key_code key = sessions_key_lookup_string(name);
    if (key == PLATFORM_KEYC_UNKNOWN) {
        return false;
    }
    *out = key;
    return true;
}

static void keys_name_into(struct buf *out, platform_key_code saved) {
    size_t start = out->len;

    // Literal keys are themselves.
    if ((saved & PLATFORM_KEYC_LITERAL) != 0) {
        utf8_encode(out, (uint32_t)(saved & 0xff));
        return;
    }

    if ((saved & PLATFORM_KEYC_CTRL) != 0) {
        buf_put(out, STR("C-"));
    }
    if ((saved & PLATFORM_KEYC_META) != 0) {
        buf_put(out, STR("M-"));
    }
    if ((saved & PLATFORM_KEYC_SHIFT) != 0) {
        buf_put(out, STR("S-"));
    }
    if ((saved & PLATFORM_KEYC_SUPER) != 0) {
        buf_put(out, STR("W-"));
    }
    platform_key_code key = saved & PLATFORM_KEYC_MASK_KEY;

    static const struct {
        platform_key_code key;
        const char *name;
    } special[] = {
        {PLATFORM_KEYC_NONE, "None"},
        {PLATFORM_KEYC_UNKNOWN, "Unknown"},
        {PLATFORM_KEYC_ANY, "Any"},
        {PLATFORM_KEYC_FOCUS_IN, "FocusIn"},
        {PLATFORM_KEYC_FOCUS_OUT, "FocusOut"},
        {PLATFORM_KEYC_PASTE_START, "PasteStart"},
        {PLATFORM_KEYC_PASTE_END, "PasteEnd"},
        {PLATFORM_KEYC_REPORT_DARK_THEME, "ReportDarkTheme"},
        {PLATFORM_KEYC_REPORT_LIGHT_THEME, "ReportLightTheme"},
        {PLATFORM_KEYC_MOUSE, "Mouse"},
        {PLATFORM_KEYC_DRAGGING, "Dragging"},
    };
    for (size_t i = 0; i < sizeof special / sizeof special[0]; i++) {
        if (special[i].key == key) {
            buf_put(out, str_from(special[i].name));
            return;
        }
    }
    if (key >= PLATFORM_KEYC_USER && key < PLATFORM_KEYC_USER_END) {
        buf_format(out, "User%llu", (unsigned long long)(key - PLATFORM_KEYC_USER));
        return;
    }

    for (size_t i = 0; i < sizeof keys_names / sizeof keys_names[0]; i++) {
        if ((keys_names[i].key & PLATFORM_KEYC_MASK_KEY) == key) {
            buf_put(out, str_from(keys_names[i].name));
            return;
        }
    }
    for (size_t i = 0; i < platform_mouse_key_name_count; i++) {
        if (platform_mouse_key_names[i].key == key) {
            buf_put(out, platform_mouse_key_names[i].name);
            return;
        }
    }

    if (platform_key_is_unicode(key)) {
        // A key with no UTF-8 size (one never packed) adds nothing, as utf8_to_data's empty data
        // does.
        uint32_t ch;
        if (sessions_key_unicode_char(key, &ch)) {
            utf8_encode(out, ch);
        }
        return;
    }

    // Invalid keys are errors, the whole code shown and the modifiers dropped.
    if (key > 255) {
        out->len = start;
        buf_format(out, "Invalid#%llx", (unsigned long long)saved);
        return;
    }

    if (key > 32 && key <= 126) {
        buf_put_byte(out, (char)key);
    } else if (key == 127) {
        buf_put(out, STR("C-?"));
    } else if (key >= 128) {
        buf_format(out, "\\%llo", (unsigned long long)key);
    }
}

void sessions_key_lookup_key(struct buf *out, platform_key_code key, bool with_flags) {
    keys_name_into(out, key);
    if (with_flags && (key & PLATFORM_KEYC_MASK_FLAGS) != 0) {
        static const struct {
            platform_key_code flag;
            char letter;
        } flags[] = {
            {PLATFORM_KEYC_LITERAL, 'L'},      {PLATFORM_KEYC_KEYPAD, 'K'},
            {PLATFORM_KEYC_CURSOR, 'C'},       {PLATFORM_KEYC_IMPLIED_META, 'I'},
            {PLATFORM_KEYC_BUILD_MODIFIERS, 'B'}, {PLATFORM_KEYC_SENT, 'S'},
        };
        buf_put_byte(out, '[');
        for (size_t i = 0; i < sizeof flags / sizeof flags[0]; i++) {
            if ((key & flags[i].flag) != 0) {
                buf_put_byte(out, flags[i].letter);
            }
        }
        buf_put_byte(out, ']');
    }
}

void sessions_key_name(struct buf *out, platform_key_code key) {
    sessions_key_lookup_key(out, key, false);
}

void sessions_key_words(struct buf *out, platform_key_code key) {
    static const struct {
        platform_key_code key;
        const char *words;
    } own[] = {
        {PLATFORM_KEYC_BTAB, "Tab"},        {PLATFORM_KEYC_PPAGE, "PgUp"}, {PLATFORM_KEYC_NPAGE, "PgDn"},
        {PLATFORM_KEYC_IC, "Insert"},       {PLATFORM_KEYC_DC, "Delete"},  {PLATFORM_KEYC_BSPACE, "Backspace"},
    };
    platform_key_code base = key & PLATFORM_KEYC_MASK_KEY;
    bool held = (key & (PLATFORM_KEYC_CTRL | PLATFORM_KEYC_META | PLATFORM_KEYC_SUPER)) != 0;
    if ((key & PLATFORM_KEYC_CTRL) != 0) {
        buf_put(out, STR("Ctrl+"));
    }
    if ((key & PLATFORM_KEYC_META) != 0) {
        buf_put(out, STR("Alt+"));
    }
    if ((key & PLATFORM_KEYC_SUPER) != 0) {
        buf_put(out, STR("Win+"));
    }
    // A letter held with Ctrl, Alt or Win is written as its key says it: M-T is Alt+Shift+T, M-t Alt+T.
    if ((key & PLATFORM_KEYC_SHIFT) != 0 || base == PLATFORM_KEYC_BTAB || (held && base >= 'A' && base <= 'Z')) {
        buf_put(out, STR("Shift+"));
    }
    for (size_t i = 0; i < sizeof own / sizeof own[0]; i++) {
        if (own[i].key == base) {
            buf_put(out, str_from(own[i].words));
            return;
        }
    }
    bool letter = base >= 'a' && base <= 'z' && (held || (key & PLATFORM_KEYC_SHIFT) != 0);
    sessions_key_name(out, letter ? base - 'a' + 'A' : base);
}
