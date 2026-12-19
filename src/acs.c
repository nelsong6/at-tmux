// Line drawing (acs.h; the Rust's tty/acs.rs): the VT100 line-drawing characters as UTF-8, and the
// double, heavy and rounded border sets.
//
// From tmux's tty-acs.c:
// Copyright (c) 2010 Nicholas Marriott <nicholas.marriott@gmail.com>
// ISC licence: see COPYING.
#include "sessions/acs.h"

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

static struct vt_utf8_data acs_border(const str *set, size_t cell_type) {
    str s = set[cell_type];
    struct vt_utf8_data ud = {0};
    for (size_t i = 0; i < s.len; i++) {
        ud.data[i] = (uint8_t)s.ptr[i];
    }
    ud.size = (uint8_t)s.len;
    ud.have = 0;
    ud.width = s.len == 0 ? 0 : 1;
    return ud;
}

struct vt_utf8_data sessions_acs_double_borders(size_t cell_type) {
    return acs_border(acs_double, cell_type);
}

struct vt_utf8_data sessions_acs_heavy_borders(size_t cell_type) {
    return acs_border(acs_heavy, cell_type);
}

struct vt_utf8_data sessions_acs_rounded_borders(size_t cell_type) {
    return acs_border(acs_rounded, cell_type);
}

bool sessions_acs_get(uint8_t ch, str *out) {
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
