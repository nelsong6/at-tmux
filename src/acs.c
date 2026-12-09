// Line drawing (term.h; the Rust's tty/acs.rs): the VT100 alternate character set as UTF-8, back
// again, and the double, heavy and rounded border sets.
//
// From tmux's tty-acs.c:
// Copyright (c) 2010 Nicholas Marriott <nicholas.marriott@gmail.com>
// ISC licence: see COPYING.
#include "sessions/term.h"

struct acs_entry {
    uint8_t key;
    str string;
};

// ACS keys to UTF-8, sorted by key (tty_acs_table).
static const struct acs_entry acs_table[] = {
    {'+', STR("→")}, // arrow pointing right
    {',', STR("←")}, // arrow pointing left
    {'-', STR("↑")}, // arrow pointing up
    {'.', STR("↓")}, // arrow pointing down
    {'0', STR("▮")}, // solid square block
    {'`', STR("◆")}, // diamond
    {'a', STR("▒")}, // checker board (stipple)
    {'b', STR("␉")},
    {'c', STR("␌")},
    {'d', STR("␍")},
    {'e', STR("␊")},
    {'f', STR("°")}, // degree symbol
    {'g', STR("±")}, // plus/minus
    {'h', STR("␤")},
    {'i', STR("␋")},
    {'j', STR("┘")}, // lower right corner
    {'k', STR("┐")}, // upper right corner
    {'l', STR("┌")}, // upper left corner
    {'m', STR("└")}, // lower left corner
    {'n', STR("┼")}, // large plus or crossover
    {'o', STR("⎺")}, // scan line 1
    {'p', STR("⎻")}, // scan line 3
    {'q', STR("─")}, // horizontal line
    {'r', STR("⎼")}, // scan line 7
    {'s', STR("⎽")}, // scan line 9
    {'t', STR("├")}, // tee pointing right
    {'u', STR("┤")}, // tee pointing left
    {'v', STR("┴")}, // tee pointing up
    {'w', STR("┬")}, // tee pointing down
    {'x', STR("│")}, // vertical line
    {'y', STR("≤")}, // less-than-or-equal-to
    {'z', STR("≥")}, // greater-than-or-equal-to
    {'{', STR("π")}, // greek pi
    {'|', STR("≠")}, // not-equal
    {'}', STR("£")}, // UK pound sign
    {'~', STR("·")}, // bullet
};

// UTF-8 to ACS keys, two-byte and three-byte, sorted by bytes (tty_acs_reverse2, 3).
static const struct acs_entry acs_reverse2[] = {{'~', STR("·")}};
static const struct acs_entry acs_reverse3[] = {
    {'q', STR("─")}, {'q', STR("━")}, {'x', STR("│")}, {'x', STR("┃")}, {'l', STR("┌")},
    {'k', STR("┏")}, {'k', STR("┐")}, {'l', STR("┓")}, {'m', STR("└")}, {'m', STR("┗")},
    {'j', STR("┘")}, {'j', STR("┛")}, {'t', STR("├")}, {'t', STR("┣")}, {'u', STR("┤")},
    {'u', STR("┫")}, {'w', STR("┳")}, {'v', STR("┴")}, {'v', STR("┻")}, {'n', STR("┼")},
    {'n', STR("╋")}, {'q', STR("═")}, {'x', STR("║")}, {'l', STR("╔")}, {'k', STR("╗")},
    {'m', STR("╚")}, {'j', STR("╝")}, {'t', STR("╠")}, {'u', STR("╣")}, {'w', STR("╦")},
    {'v', STR("╩")}, {'n', STR("╬")},
};

// The border sets by cell type (CELL_*): none, then the 12 kinds a border cell can be.
static const str acs_double[13] = {
    STR(""),       STR("║"), STR("═"), STR("╔"), STR("╗"), STR("╚"), STR("╝"),
    STR("╦"), STR("╩"), STR("╠"), STR("╣"), STR("╬"), STR("·"),
};
static const str acs_heavy[13] = {
    STR(""),       STR("┃"), STR("━"), STR("┏"), STR("┓"), STR("┗"), STR("┛"),
    STR("┳"), STR("┻"), STR("┣"), STR("┫"), STR("╋"), STR("·"),
};
// As the C has them: the rounded set's top and bottom tees and cross are the heavy ones.
static const str acs_rounded[13] = {
    STR(""),       STR("│"), STR("─"), STR("╭"), STR("╮"), STR("╰"), STR("╯"),
    STR("┳"), STR("┻"), STR("├"), STR("┤"), STR("╋"), STR("·"),
};

static struct sessions_utf8_data acs_border(const str *set, size_t cell_type) {
    str s = set[cell_type];
    struct sessions_utf8_data ud = {0};
    for (size_t i = 0; i < s.len; i++) {
        ud.data[i] = (uint8_t)s.ptr[i];
    }
    ud.size = (uint8_t)s.len;
    ud.have = 0;
    ud.width = s.len == 0 ? 0 : 1;
    return ud;
}

struct sessions_utf8_data sessions_acs_double_borders(size_t cell_type) {
    return acs_border(acs_double, cell_type);
}

struct sessions_utf8_data sessions_acs_heavy_borders(size_t cell_type) {
    return acs_border(acs_heavy, cell_type);
}

struct sessions_utf8_data sessions_acs_rounded_borders(size_t cell_type) {
    return acs_border(acs_rounded, cell_type);
}

bool sessions_acs_needed(const struct sessions_term *term, bool client_utf8) {
    if (term == nullptr) {
        return false;
    }
    if (sessions_term_has(term, SESSIONS_TTYC_U8) && sessions_term_number(term, SESSIONS_TTYC_U8) == 0) {
        return true;
    }
    return !client_utf8;
}

bool sessions_acs_get(const struct sessions_term *term, bool client_utf8, uint8_t ch, str *out) {
    if (sessions_acs_needed(term, client_utf8)) {
        if (term->acs[ch] == 0) {
            return false;
        }
        *out = (str){(const char *)&term->acs[ch], 1};
        return true;
    }
    size_t lo = 0;
    size_t hi = sizeof acs_table / sizeof acs_table[0];
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (acs_table[mid].key == ch) {
            *out = acs_table[mid].string;
            return true;
        }
        if (acs_table[mid].key < ch) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    return false;
}

bool sessions_acs_reverse_get(str s, uint8_t *key) {
    const struct acs_entry *table = nullptr;
    size_t count = 0;
    if (s.len == 2) {
        table = acs_reverse2;
        count = sizeof acs_reverse2 / sizeof acs_reverse2[0];
    } else if (s.len == 3) {
        table = acs_reverse3;
        count = sizeof acs_reverse3 / sizeof acs_reverse3[0];
    } else {
        return false;
    }
    size_t lo = 0;
    size_t hi = count;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        int c = str_compare(table[mid].string, s);
        if (c == 0) {
            *key = table[mid].key;
            return true;
        }
        if (c < 0) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    return false;
}
