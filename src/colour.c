// Colours, the pane's palette and attributes by name.
//
// From tmux's colour.c and attributes.c:
// Copyright (c) 2008 Nicholas Marriott <nicholas.marriott@gmail.com>
// Copyright (c) 2016 Avi Halachmi <avihpit@yahoo.com>
// Copyright (c) 2009 Joshua Elsasser <josh@elsasser.org>
// ISC licence: see COPYING.
#include "sessions/colour.h"

#include <stdlib.h>
#include <string.h>

static int32_t colour_dist_sq(int32_t rr, int32_t gg, int32_t bb, int32_t r, int32_t g, int32_t b) {
    return (rr - r) * (rr - r) + (gg - g) * (gg - g) + (bb - b) * (bb - b);
}

static int32_t colour_to_6cube(int32_t v) {
    if (v < 48) {
        return 0;
    }
    if (v < 114) {
        return 1;
    }
    return (v - 35) / 40;
}

static const int32_t colour_q2c[6] = {0x00, 0x5f, 0x87, 0xaf, 0xd7, 0xff};

int32_t sessions_colour_find_rgb(uint8_t r8, uint8_t g8, uint8_t b8) {
    int32_t r = r8;
    int32_t g = g8;
    int32_t b = b8;
    int32_t qr = colour_to_6cube(r);
    int32_t qg = colour_to_6cube(g);
    int32_t qb = colour_to_6cube(b);
    int32_t cr = colour_q2c[qr];
    int32_t cg = colour_q2c[qg];
    int32_t cb = colour_q2c[qb];
    if (cr == r && cg == g && cb == b) {
        return (16 + 36 * qr + 6 * qg + qb) | SESSIONS_COLOUR_FLAG_256;
    }
    int32_t grey_avg = (r + g + b) / 3;
    int32_t grey_idx = grey_avg > 238 ? 23 : (grey_avg - 3) / 10;
    int32_t grey = 8 + 10 * grey_idx;
    int32_t d = colour_dist_sq(cr, cg, cb, r, g, b);
    int32_t idx = colour_dist_sq(grey, grey, grey, r, g, b) < d ? 232 + grey_idx : 16 + 36 * qr + 6 * qg + qb;
    return idx | SESSIONS_COLOUR_FLAG_256;
}

int32_t sessions_colour_join_rgb(uint8_t r, uint8_t g, uint8_t b) {
    return (int32_t)r << 16 | (int32_t)g << 8 | (int32_t)b | SESSIONS_COLOUR_FLAG_RGB;
}

void sessions_colour_split_rgb(int32_t c, uint8_t *r, uint8_t *g, uint8_t *b) {
    *r = (uint8_t)(c >> 16);
    *g = (uint8_t)(c >> 8);
    *b = (uint8_t)c;
}

int32_t sessions_colour_force_rgb(int32_t c) {
    if ((c & SESSIONS_COLOUR_FLAG_RGB) != 0) {
        return c;
    }
    if ((c & SESSIONS_COLOUR_FLAG_256) != 0 || (c >= 0 && c <= 7)) {
        return sessions_colour_rgb_of_256(c);
    }
    if (c >= 90 && c <= 97) {
        return sessions_colour_rgb_of_256(8 + c - 90);
    }
    return -1;
}

void sessions_colour_tostring(struct buf *out, int32_t c) {
    if (c == -1) {
        buf_put(out, STR("none"));
        return;
    }
    if ((c & SESSIONS_COLOUR_FLAG_RGB) != 0) {
        uint8_t r;
        uint8_t g;
        uint8_t b;
        sessions_colour_split_rgb(c, &r, &g, &b);
        buf_format(out, "#%02x%02x%02x", r, g, b);
        return;
    }
    if ((c & SESSIONS_COLOUR_FLAG_256) != 0) {
        buf_format(out, "colour%d", (int)(c & 0xff));
        return;
    }
    static const char *const low[] = {"black", "red", "green", "yellow", "blue", "magenta", "cyan", "white",
                                      "default", "terminal"};
    static const char *const bright[] = {"brightblack", "brightred",     "brightgreen", "brightyellow",
                                         "brightblue",  "brightmagenta", "brightcyan",  "brightwhite"};
    if (c >= 0 && c <= 9) {
        buf_put(out, str_from(low[c]));
    } else if (c >= 90 && c <= 97) {
        buf_put(out, str_from(bright[c - 90]));
    } else {
        buf_put(out, STR("invalid"));
    }
}

enum sessions_theme sessions_colour_totheme(int32_t c) {
    if (c == -1) {
        return SESSIONS_THEME_UNKNOWN;
    }
    if ((c & SESSIONS_COLOUR_FLAG_RGB) != 0) {
        uint8_t r;
        uint8_t g;
        uint8_t b;
        sessions_colour_split_rgb(c, &r, &g, &b);
        return r + g + b > 382 ? SESSIONS_THEME_LIGHT : SESSIONS_THEME_DARK;
    }
    if ((c & SESSIONS_COLOUR_FLAG_256) != 0) {
        return sessions_colour_totheme(sessions_colour_rgb_of_256(c));
    }
    if (c == 0 || c == 90) {
        return SESSIONS_THEME_DARK;
    }
    if (c == 7 || c == 97) {
        return SESSIONS_THEME_LIGHT;
    }
    if (c >= 0 && c <= 7) {
        return sessions_colour_totheme(sessions_colour_rgb_of_256(c));
    }
    if (c >= 90 && c <= 97) {
        return sessions_colour_totheme(sessions_colour_rgb_of_256(8 + c - 90));
    }
    return SESSIONS_THEME_UNKNOWN;
}

static bool colour_is_space(char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\x0b' || c == '\x0c';
}

static bool colour_is_digit(char c) {
    return c >= '0' && c <= '9';
}

STATUS enum status sessions_strtonum(str s, int64_t min, int64_t max, int64_t *out, struct error *err) {
    if (min > max) {
        error_set(err, "invalid");
        return status_failed;
    }
    size_t i = 0;
    while (i < s.len && colour_is_space(s.ptr[i])) {
        i++;
    }
    bool neg = false;
    if (i < s.len && (s.ptr[i] == '-' || s.ptr[i] == '+')) {
        neg = s.ptr[i] == '-';
        i++;
    }
    if (i == s.len) {
        error_set(err, "invalid");
        return status_failed;
    }
    uint64_t n = 0;
    bool overflow = false;
    for (; i < s.len; i++) {
        if (!colour_is_digit(s.ptr[i])) {
            error_set(err, "invalid");
            return status_failed;
        }
        uint64_t d = (uint64_t)(s.ptr[i] - '0');
        if (n > ((uint64_t)INT64_MAX - d) / 10) {
            overflow = true;
        } else {
            n = n * 10 + d;
        }
    }
    if (overflow) {
        error_set(err, neg ? "too small" : "too large");
        return status_failed;
    }
    int64_t v = neg ? -(int64_t)n : (int64_t)n;
    if (v < min) {
        error_set(err, "too small");
        return status_failed;
    }
    if (v > max) {
        error_set(err, "too large");
        return status_failed;
    }
    *out = v;
    return status_ok;
}

static char colour_lower(char c) {
    return c >= 'A' && c <= 'Z' ? (char)(c - 'A' + 'a') : c;
}

static bool colour_eq_ci(str a, str b) {
    if (a.len != b.len) {
        return false;
    }
    for (size_t i = 0; i < a.len; i++) {
        if (colour_lower(a.ptr[i]) != colour_lower(b.ptr[i])) {
            return false;
        }
    }
    return true;
}

static bool colour_starts_with_ci(str s, str prefix) {
    return s.len >= prefix.len && colour_eq_ci(str_slice(s, 0, prefix.len), prefix);
}

static int colour_hex(char c) {
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
        return c - 'a' + 10;
    }
    if (c >= 'A' && c <= 'F') {
        return c - 'A' + 10;
    }
    return -1;
}

int32_t sessions_colour_fromstring(str s) {
    if (s.len == 7 && s.ptr[0] == '#') {
        uint8_t v[3];
        for (size_t i = 0; i < 3; i++) {
            int hi = colour_hex(s.ptr[1 + 2 * i]);
            int lo = colour_hex(s.ptr[2 + 2 * i]);
            if (hi < 0 || lo < 0) {
                return -1;
            }
            v[i] = (uint8_t)(hi << 4 | lo);
        }
        return sessions_colour_join_rgb(v[0], v[1], v[2]);
    }
    str prefixes[] = {STR("colour"), STR("color")};
    for (size_t i = 0; i < 2; i++) {
        if (colour_starts_with_ci(s, prefixes[i])) {
            int64_t n;
            struct error err;
            if (sessions_strtonum(str_slice(s, prefixes[i].len, s.len), 0, 255, &n, &err) != status_ok) {
                return -1;
            }
            return (int32_t)n | SESSIONS_COLOUR_FLAG_256;
        }
    }
    if (colour_eq_ci(s, STR("default"))) {
        return 8;
    }
    if (colour_eq_ci(s, STR("terminal"))) {
        return 9;
    }
    static const struct {
        const char *name;
        const char *number;
        int32_t c;
    } named[16] = {
        {"black", "0", 0},          {"red", "1", 1},           {"green", "2", 2},           {"yellow", "3", 3},
        {"blue", "4", 4},           {"magenta", "5", 5},       {"cyan", "6", 6},            {"white", "7", 7},
        {"brightblack", "90", 90},  {"brightred", "91", 91},   {"brightgreen", "92", 92},   {"brightyellow", "93", 93},
        {"brightblue", "94", 94},   {"brightmagenta", "95", 95}, {"brightcyan", "96", 96},  {"brightwhite", "97", 97},
    };
    for (size_t i = 0; i < 16; i++) {
        if (colour_eq_ci(s, str_from(named[i].name)) || str_eq(s, str_from(named[i].number))) {
            return named[i].c;
        }
    }
    return sessions_colour_byname(s);
}

int32_t sessions_colour_rgb_of_256(int32_t c) {
    static const int32_t low[16] = {0x000000, 0x800000, 0x008000, 0x808000, 0x000080, 0x800080, 0x008080, 0xc0c0c0,
                                    0x808080, 0xff0000, 0x00ff00, 0xffff00, 0x0000ff, 0xff00ff, 0x00ffff, 0xffffff};
    int32_t i = c & 0xff;
    int32_t rgb;
    if (i < 16) {
        rgb = low[i];
    } else if (i < 232) {
        int32_t n = i - 16;
        rgb = colour_q2c[n / 36] << 16 | colour_q2c[n / 6 % 6] << 8 | colour_q2c[n % 6];
    } else {
        int32_t g = 8 + 10 * (i - 232);
        rgb = g << 16 | g << 8 | g;
    }
    return rgb | SESSIONS_COLOUR_FLAG_RGB;
}

int32_t sessions_colour_to_16_of_256(int32_t c) {
    static const uint8_t table[256] = {
        0,  1,  2,  3,  4,  5,  6,  7,  8,  9,  10, 11, 12, 13, 14, 15, //
        0,  4,  4,  4,  12, 12, 2,  6,  4,  4,  12, 12, 2,  2,  6,  4,  //
        12, 12, 2,  2,  2,  6,  12, 12, 10, 10, 10, 10, 14, 12, 10, 10, //
        10, 10, 10, 14, 1,  5,  4,  4,  12, 12, 3,  8,  4,  4,  12, 12, //
        2,  2,  6,  4,  12, 12, 2,  2,  2,  6,  12, 12, 10, 10, 10, 10, //
        14, 12, 10, 10, 10, 10, 10, 14, 1,  1,  5,  4,  12, 12, 1,  1,  //
        5,  4,  12, 12, 3,  3,  8,  4,  12, 12, 2,  2,  2,  6,  12, 12, //
        10, 10, 10, 10, 14, 12, 10, 10, 10, 10, 10, 14, 1,  1,  1,  5,  //
        12, 12, 1,  1,  1,  5,  12, 12, 1,  1,  1,  5,  12, 12, 3,  3,  //
        3,  7,  12, 12, 10, 10, 10, 10, 14, 12, 10, 10, 10, 10, 10, 14, //
        9,  9,  9,  9,  13, 12, 9,  9,  9,  9,  13, 12, 9,  9,  9,  9,  //
        13, 12, 9,  9,  9,  9,  13, 12, 11, 11, 11, 11, 7,  12, 10, 10, //
        10, 10, 10, 14, 9,  9,  9,  9,  9,  13, 9,  9,  9,  9,  9,  13, //
        9,  9,  9,  9,  9,  13, 9,  9,  9,  9,  9,  13, 9,  9,  9,  9,  //
        9,  13, 11, 11, 11, 11, 11, 15, 0,  0,  0,  0,  0,  0,  8,  8,  //
        8,  8,  8,  8,  7,  7,  7,  7,  7,  7,  15, 15, 15, 15, 15, 15, //
    };
    return table[c & 0xff];
}

// X11's colour names (colour_byname's table).
static const struct {
    const char *name;
    int32_t c;
} colour_x11[] = {
    {"AliceBlue", 0xf0f8ff},
    {"AntiqueWhite", 0xfaebd7},
    {"AntiqueWhite1", 0xffefdb},
    {"AntiqueWhite2", 0xeedfcc},
    {"AntiqueWhite3", 0xcdc0b0},
    {"AntiqueWhite4", 0x8b8378},
    {"BlanchedAlmond", 0xffebcd},
    {"BlueViolet", 0x8a2be2},
    {"CadetBlue", 0x5f9ea0},
    {"CadetBlue1", 0x98f5ff},
    {"CadetBlue2", 0x8ee5ee},
    {"CadetBlue3", 0x7ac5cd},
    {"CadetBlue4", 0x53868b},
    {"CornflowerBlue", 0x6495ed},
    {"DarkBlue", 0x00008b},
    {"DarkCyan", 0x008b8b},
    {"DarkGoldenrod", 0xb8860b},
    {"DarkGoldenrod1", 0xffb90f},
    {"DarkGoldenrod2", 0xeead0e},
    {"DarkGoldenrod3", 0xcd950c},
    {"DarkGoldenrod4", 0x8b6508},
    {"DarkGray", 0xa9a9a9},
    {"DarkGreen", 0x006400},
    {"DarkGrey", 0xa9a9a9},
    {"DarkKhaki", 0xbdb76b},
    {"DarkMagenta", 0x8b008b},
    {"DarkOliveGreen", 0x556b2f},
    {"DarkOliveGreen1", 0xcaff70},
    {"DarkOliveGreen2", 0xbcee68},
    {"DarkOliveGreen3", 0xa2cd5a},
    {"DarkOliveGreen4", 0x6e8b3d},
    {"DarkOrange", 0xff8c00},
    {"DarkOrange1", 0xff7f00},
    {"DarkOrange2", 0xee7600},
    {"DarkOrange3", 0xcd6600},
    {"DarkOrange4", 0x8b4500},
    {"DarkOrchid", 0x9932cc},
    {"DarkOrchid1", 0xbf3eff},
    {"DarkOrchid2", 0xb23aee},
    {"DarkOrchid3", 0x9a32cd},
    {"DarkOrchid4", 0x68228b},
    {"DarkRed", 0x8b0000},
    {"DarkSalmon", 0xe9967a},
    {"DarkSeaGreen", 0x8fbc8f},
    {"DarkSeaGreen1", 0xc1ffc1},
    {"DarkSeaGreen2", 0xb4eeb4},
    {"DarkSeaGreen3", 0x9bcd9b},
    {"DarkSeaGreen4", 0x698b69},
    {"DarkSlateBlue", 0x483d8b},
    {"DarkSlateGray", 0x2f4f4f},
    {"DarkSlateGray1", 0x97ffff},
    {"DarkSlateGray2", 0x8deeee},
    {"DarkSlateGray3", 0x79cdcd},
    {"DarkSlateGray4", 0x528b8b},
    {"DarkSlateGrey", 0x2f4f4f},
    {"DarkTurquoise", 0x00ced1},
    {"DarkViolet", 0x9400d3},
    {"DeepPink", 0xff1493},
    {"DeepPink1", 0xff1493},
    {"DeepPink2", 0xee1289},
    {"DeepPink3", 0xcd1076},
    {"DeepPink4", 0x8b0a50},
    {"DeepSkyBlue", 0x00bfff},
    {"DeepSkyBlue1", 0x00bfff},
    {"DeepSkyBlue2", 0x00b2ee},
    {"DeepSkyBlue3", 0x009acd},
    {"DeepSkyBlue4", 0x00688b},
    {"DimGray", 0x696969},
    {"DimGrey", 0x696969},
    {"DodgerBlue", 0x1e90ff},
    {"DodgerBlue1", 0x1e90ff},
    {"DodgerBlue2", 0x1c86ee},
    {"DodgerBlue3", 0x1874cd},
    {"DodgerBlue4", 0x104e8b},
    {"FloralWhite", 0xfffaf0},
    {"ForestGreen", 0x228b22},
    {"GhostWhite", 0xf8f8ff},
    {"GreenYellow", 0xadff2f},
    {"HotPink", 0xff69b4},
    {"HotPink1", 0xff6eb4},
    {"HotPink2", 0xee6aa7},
    {"HotPink3", 0xcd6090},
    {"HotPink4", 0x8b3a62},
    {"IndianRed", 0xcd5c5c},
    {"IndianRed1", 0xff6a6a},
    {"IndianRed2", 0xee6363},
    {"IndianRed3", 0xcd5555},
    {"IndianRed4", 0x8b3a3a},
    {"LavenderBlush", 0xfff0f5},
    {"LavenderBlush1", 0xfff0f5},
    {"LavenderBlush2", 0xeee0e5},
    {"LavenderBlush3", 0xcdc1c5},
    {"LavenderBlush4", 0x8b8386},
    {"LawnGreen", 0x7cfc00},
    {"LemonChiffon", 0xfffacd},
    {"LemonChiffon1", 0xfffacd},
    {"LemonChiffon2", 0xeee9bf},
    {"LemonChiffon3", 0xcdc9a5},
    {"LemonChiffon4", 0x8b8970},
    {"LightBlue", 0xadd8e6},
    {"LightBlue1", 0xbfefff},
    {"LightBlue2", 0xb2dfee},
    {"LightBlue3", 0x9ac0cd},
    {"LightBlue4", 0x68838b},
    {"LightCoral", 0xf08080},
    {"LightCyan", 0xe0ffff},
    {"LightCyan1", 0xe0ffff},
    {"LightCyan2", 0xd1eeee},
    {"LightCyan3", 0xb4cdcd},
    {"LightCyan4", 0x7a8b8b},
    {"LightGoldenrod", 0xeedd82},
    {"LightGoldenrod1", 0xffec8b},
    {"LightGoldenrod2", 0xeedc82},
    {"LightGoldenrod3", 0xcdbe70},
    {"LightGoldenrod4", 0x8b814c},
    {"LightGoldenrodYellow", 0xfafad2},
    {"LightGray", 0xd3d3d3},
    {"LightGreen", 0x90ee90},
    {"LightGrey", 0xd3d3d3},
    {"LightPink", 0xffb6c1},
    {"LightPink1", 0xffaeb9},
    {"LightPink2", 0xeea2ad},
    {"LightPink3", 0xcd8c95},
    {"LightPink4", 0x8b5f65},
    {"LightSalmon", 0xffa07a},
    {"LightSalmon1", 0xffa07a},
    {"LightSalmon2", 0xee9572},
    {"LightSalmon3", 0xcd8162},
    {"LightSalmon4", 0x8b5742},
    {"LightSeaGreen", 0x20b2aa},
    {"LightSkyBlue", 0x87cefa},
    {"LightSkyBlue1", 0xb0e2ff},
    {"LightSkyBlue2", 0xa4d3ee},
    {"LightSkyBlue3", 0x8db6cd},
    {"LightSkyBlue4", 0x607b8b},
    {"LightSlateBlue", 0x8470ff},
    {"LightSlateGray", 0x778899},
    {"LightSlateGrey", 0x778899},
    {"LightSteelBlue", 0xb0c4de},
    {"LightSteelBlue1", 0xcae1ff},
    {"LightSteelBlue2", 0xbcd2ee},
    {"LightSteelBlue3", 0xa2b5cd},
    {"LightSteelBlue4", 0x6e7b8b},
    {"LightYellow", 0xffffe0},
    {"LightYellow1", 0xffffe0},
    {"LightYellow2", 0xeeeed1},
    {"LightYellow3", 0xcdcdb4},
    {"LightYellow4", 0x8b8b7a},
    {"LimeGreen", 0x32cd32},
    {"MediumAquamarine", 0x66cdaa},
    {"MediumBlue", 0x0000cd},
    {"MediumOrchid", 0xba55d3},
    {"MediumOrchid1", 0xe066ff},
    {"MediumOrchid2", 0xd15fee},
    {"MediumOrchid3", 0xb452cd},
    {"MediumOrchid4", 0x7a378b},
    {"MediumPurple", 0x9370db},
    {"MediumPurple1", 0xab82ff},
    {"MediumPurple2", 0x9f79ee},
    {"MediumPurple3", 0x8968cd},
    {"MediumPurple4", 0x5d478b},
    {"MediumSeaGreen", 0x3cb371},
    {"MediumSlateBlue", 0x7b68ee},
    {"MediumSpringGreen", 0x00fa9a},
    {"MediumTurquoise", 0x48d1cc},
    {"MediumVioletRed", 0xc71585},
    {"MidnightBlue", 0x191970},
    {"MintCream", 0xf5fffa},
    {"MistyRose", 0xffe4e1},
    {"MistyRose1", 0xffe4e1},
    {"MistyRose2", 0xeed5d2},
    {"MistyRose3", 0xcdb7b5},
    {"MistyRose4", 0x8b7d7b},
    {"NavajoWhite", 0xffdead},
    {"NavajoWhite1", 0xffdead},
    {"NavajoWhite2", 0xeecfa1},
    {"NavajoWhite3", 0xcdb38b},
    {"NavajoWhite4", 0x8b795e},
    {"NavyBlue", 0x000080},
    {"OldLace", 0xfdf5e6},
    {"OliveDrab", 0x6b8e23},
    {"OliveDrab1", 0xc0ff3e},
    {"OliveDrab2", 0xb3ee3a},
    {"OliveDrab3", 0x9acd32},
    {"OliveDrab4", 0x698b22},
    {"OrangeRed", 0xff4500},
    {"OrangeRed1", 0xff4500},
    {"OrangeRed2", 0xee4000},
    {"OrangeRed3", 0xcd3700},
    {"OrangeRed4", 0x8b2500},
    {"PaleGoldenrod", 0xeee8aa},
    {"PaleGreen", 0x98fb98},
    {"PaleGreen1", 0x9aff9a},
    {"PaleGreen2", 0x90ee90},
    {"PaleGreen3", 0x7ccd7c},
    {"PaleGreen4", 0x548b54},
    {"PaleTurquoise", 0xafeeee},
    {"PaleTurquoise1", 0xbbffff},
    {"PaleTurquoise2", 0xaeeeee},
    {"PaleTurquoise3", 0x96cdcd},
    {"PaleTurquoise4", 0x668b8b},
    {"PaleVioletRed", 0xdb7093},
    {"PaleVioletRed1", 0xff82ab},
    {"PaleVioletRed2", 0xee799f},
    {"PaleVioletRed3", 0xcd6889},
    {"PaleVioletRed4", 0x8b475d},
    {"PapayaWhip", 0xffefd5},
    {"PeachPuff", 0xffdab9},
    {"PeachPuff1", 0xffdab9},
    {"PeachPuff2", 0xeecbad},
    {"PeachPuff3", 0xcdaf95},
    {"PeachPuff4", 0x8b7765},
    {"PowderBlue", 0xb0e0e6},
    {"RebeccaPurple", 0x663399},
    {"RosyBrown", 0xbc8f8f},
    {"RosyBrown1", 0xffc1c1},
    {"RosyBrown2", 0xeeb4b4},
    {"RosyBrown3", 0xcd9b9b},
    {"RosyBrown4", 0x8b6969},
    {"RoyalBlue", 0x4169e1},
    {"RoyalBlue1", 0x4876ff},
    {"RoyalBlue2", 0x436eee},
    {"RoyalBlue3", 0x3a5fcd},
    {"RoyalBlue4", 0x27408b},
    {"SaddleBrown", 0x8b4513},
    {"SandyBrown", 0xf4a460},
    {"SeaGreen", 0x2e8b57},
    {"SeaGreen1", 0x54ff9f},
    {"SeaGreen2", 0x4eee94},
    {"SeaGreen3", 0x43cd80},
    {"SeaGreen4", 0x2e8b57},
    {"SkyBlue", 0x87ceeb},
    {"SkyBlue1", 0x87ceff},
    {"SkyBlue2", 0x7ec0ee},
    {"SkyBlue3", 0x6ca6cd},
    {"SkyBlue4", 0x4a708b},
    {"SlateBlue", 0x6a5acd},
    {"SlateBlue1", 0x836fff},
    {"SlateBlue2", 0x7a67ee},
    {"SlateBlue3", 0x6959cd},
    {"SlateBlue4", 0x473c8b},
    {"SlateGray", 0x708090},
    {"SlateGray1", 0xc6e2ff},
    {"SlateGray2", 0xb9d3ee},
    {"SlateGray3", 0x9fb6cd},
    {"SlateGray4", 0x6c7b8b},
    {"SlateGrey", 0x708090},
    {"SpringGreen", 0x00ff7f},
    {"SpringGreen1", 0x00ff7f},
    {"SpringGreen2", 0x00ee76},
    {"SpringGreen3", 0x00cd66},
    {"SpringGreen4", 0x008b45},
    {"SteelBlue", 0x4682b4},
    {"SteelBlue1", 0x63b8ff},
    {"SteelBlue2", 0x5cacee},
    {"SteelBlue3", 0x4f94cd},
    {"SteelBlue4", 0x36648b},
    {"VioletRed", 0xd02090},
    {"VioletRed1", 0xff3e96},
    {"VioletRed2", 0xee3a8c},
    {"VioletRed3", 0xcd3278},
    {"VioletRed4", 0x8b2252},
    {"WebGray", 0x808080},
    {"WebGreen", 0x008000},
    {"WebGrey", 0x808080},
    {"WebMaroon", 0x800000},
    {"WebPurple", 0x800080},
    {"WhiteSmoke", 0xf5f5f5},
    {"X11Gray", 0xbebebe},
    {"X11Green", 0x00ff00},
    {"X11Grey", 0xbebebe},
    {"X11Maroon", 0xb03060},
    {"X11Purple", 0xa020f0},
    {"YellowGreen", 0x9acd32},
    {"alice blue", 0xf0f8ff},
    {"antique white", 0xfaebd7},
    {"aqua", 0x00ffff},
    {"aquamarine", 0x7fffd4},
    {"aquamarine1", 0x7fffd4},
    {"aquamarine2", 0x76eec6},
    {"aquamarine3", 0x66cdaa},
    {"aquamarine4", 0x458b74},
    {"azure", 0xf0ffff},
    {"azure1", 0xf0ffff},
    {"azure2", 0xe0eeee},
    {"azure3", 0xc1cdcd},
    {"azure4", 0x838b8b},
    {"beige", 0xf5f5dc},
    {"bisque", 0xffe4c4},
    {"bisque1", 0xffe4c4},
    {"bisque2", 0xeed5b7},
    {"bisque3", 0xcdb79e},
    {"bisque4", 0x8b7d6b},
    {"black", 0x000000},
    {"blanched almond", 0xffebcd},
    {"blue violet", 0x8a2be2},
    {"blue", 0x0000ff},
    {"blue1", 0x0000ff},
    {"blue2", 0x0000ee},
    {"blue3", 0x0000cd},
    {"blue4", 0x00008b},
    {"brown", 0xa52a2a},
    {"brown1", 0xff4040},
    {"brown2", 0xee3b3b},
    {"brown3", 0xcd3333},
    {"brown4", 0x8b2323},
    {"burlywood", 0xdeb887},
    {"burlywood1", 0xffd39b},
    {"burlywood2", 0xeec591},
    {"burlywood3", 0xcdaa7d},
    {"burlywood4", 0x8b7355},
    {"cadet blue", 0x5f9ea0},
    {"chartreuse", 0x7fff00},
    {"chartreuse1", 0x7fff00},
    {"chartreuse2", 0x76ee00},
    {"chartreuse3", 0x66cd00},
    {"chartreuse4", 0x458b00},
    {"chocolate", 0xd2691e},
    {"chocolate1", 0xff7f24},
    {"chocolate2", 0xee7621},
    {"chocolate3", 0xcd661d},
    {"chocolate4", 0x8b4513},
    {"coral", 0xff7f50},
    {"coral1", 0xff7256},
    {"coral2", 0xee6a50},
    {"coral3", 0xcd5b45},
    {"coral4", 0x8b3e2f},
    {"cornflower blue", 0x6495ed},
    {"cornsilk", 0xfff8dc},
    {"cornsilk1", 0xfff8dc},
    {"cornsilk2", 0xeee8cd},
    {"cornsilk3", 0xcdc8b1},
    {"cornsilk4", 0x8b8878},
    {"crimson", 0xdc143c},
    {"cyan", 0x00ffff},
    {"cyan1", 0x00ffff},
    {"cyan2", 0x00eeee},
    {"cyan3", 0x00cdcd},
    {"cyan4", 0x008b8b},
    {"dark blue", 0x00008b},
    {"dark cyan", 0x008b8b},
    {"dark goldenrod", 0xb8860b},
    {"dark gray", 0xa9a9a9},
    {"dark green", 0x006400},
    {"dark grey", 0xa9a9a9},
    {"dark khaki", 0xbdb76b},
    {"dark magenta", 0x8b008b},
    {"dark olive green", 0x556b2f},
    {"dark orange", 0xff8c00},
    {"dark orchid", 0x9932cc},
    {"dark red", 0x8b0000},
    {"dark salmon", 0xe9967a},
    {"dark sea green", 0x8fbc8f},
    {"dark slate blue", 0x483d8b},
    {"dark slate gray", 0x2f4f4f},
    {"dark slate grey", 0x2f4f4f},
    {"dark turquoise", 0x00ced1},
    {"dark violet", 0x9400d3},
    {"deep pink", 0xff1493},
    {"deep sky blue", 0x00bfff},
    {"dim gray", 0x696969},
    {"dim grey", 0x696969},
    {"dodger blue", 0x1e90ff},
    {"firebrick", 0xb22222},
    {"firebrick1", 0xff3030},
    {"firebrick2", 0xee2c2c},
    {"firebrick3", 0xcd2626},
    {"firebrick4", 0x8b1a1a},
    {"floral white", 0xfffaf0},
    {"forest green", 0x228b22},
    {"fuchsia", 0xff00ff},
    {"gainsboro", 0xdcdcdc},
    {"ghost white", 0xf8f8ff},
    {"gold", 0xffd700},
    {"gold1", 0xffd700},
    {"gold2", 0xeec900},
    {"gold3", 0xcdad00},
    {"gold4", 0x8b7500},
    {"goldenrod", 0xdaa520},
    {"goldenrod1", 0xffc125},
    {"goldenrod2", 0xeeb422},
    {"goldenrod3", 0xcd9b1d},
    {"goldenrod4", 0x8b6914},
    {"green yellow", 0xadff2f},
    {"green", 0x00ff00},
    {"green1", 0x00ff00},
    {"green2", 0x00ee00},
    {"green3", 0x00cd00},
    {"green4", 0x008b00},
    {"honeydew", 0xf0fff0},
    {"honeydew1", 0xf0fff0},
    {"honeydew2", 0xe0eee0},
    {"honeydew3", 0xc1cdc1},
    {"honeydew4", 0x838b83},
    {"hot pink", 0xff69b4},
    {"indian red", 0xcd5c5c},
    {"indigo", 0x4b0082},
    {"ivory", 0xfffff0},
    {"ivory1", 0xfffff0},
    {"ivory2", 0xeeeee0},
    {"ivory3", 0xcdcdc1},
    {"ivory4", 0x8b8b83},
    {"khaki", 0xf0e68c},
    {"khaki1", 0xfff68f},
    {"khaki2", 0xeee685},
    {"khaki3", 0xcdc673},
    {"khaki4", 0x8b864e},
    {"lavender blush", 0xfff0f5},
    {"lavender", 0xe6e6fa},
    {"lawn green", 0x7cfc00},
    {"lemon chiffon", 0xfffacd},
    {"light blue", 0xadd8e6},
    {"light coral", 0xf08080},
    {"light cyan", 0xe0ffff},
    {"light goldenrod yellow", 0xfafad2},
    {"light goldenrod", 0xeedd82},
    {"light gray", 0xd3d3d3},
    {"light green", 0x90ee90},
    {"light grey", 0xd3d3d3},
    {"light pink", 0xffb6c1},
    {"light salmon", 0xffa07a},
    {"light sea green", 0x20b2aa},
    {"light sky blue", 0x87cefa},
    {"light slate blue", 0x8470ff},
    {"light slate gray", 0x778899},
    {"light slate grey", 0x778899},
    {"light steel blue", 0xb0c4de},
    {"light yellow", 0xffffe0},
    {"lime green", 0x32cd32},
    {"lime", 0x00ff00},
    {"linen", 0xfaf0e6},
    {"magenta", 0xff00ff},
    {"magenta1", 0xff00ff},
    {"magenta2", 0xee00ee},
    {"magenta3", 0xcd00cd},
    {"magenta4", 0x8b008b},
    {"maroon", 0xb03060},
    {"maroon1", 0xff34b3},
    {"maroon2", 0xee30a7},
    {"maroon3", 0xcd2990},
    {"maroon4", 0x8b1c62},
    {"medium aquamarine", 0x66cdaa},
    {"medium blue", 0x0000cd},
    {"medium orchid", 0xba55d3},
    {"medium purple", 0x9370db},
    {"medium sea green", 0x3cb371},
    {"medium slate blue", 0x7b68ee},
    {"medium spring green", 0x00fa9a},
    {"medium turquoise", 0x48d1cc},
    {"medium violet red", 0xc71585},
    {"midnight blue", 0x191970},
    {"mint cream", 0xf5fffa},
    {"misty rose", 0xffe4e1},
    {"moccasin", 0xffe4b5},
    {"navajo white", 0xffdead},
    {"navy blue", 0x000080},
    {"navy", 0x000080},
    {"old lace", 0xfdf5e6},
    {"olive drab", 0x6b8e23},
    {"olive", 0x808000},
    {"orange red", 0xff4500},
    {"orange", 0xffa500},
    {"orange1", 0xffa500},
    {"orange2", 0xee9a00},
    {"orange3", 0xcd8500},
    {"orange4", 0x8b5a00},
    {"orchid", 0xda70d6},
    {"orchid1", 0xff83fa},
    {"orchid2", 0xee7ae9},
    {"orchid3", 0xcd69c9},
    {"orchid4", 0x8b4789},
    {"pale goldenrod", 0xeee8aa},
    {"pale green", 0x98fb98},
    {"pale turquoise", 0xafeeee},
    {"pale violet red", 0xdb7093},
    {"papaya whip", 0xffefd5},
    {"peach puff", 0xffdab9},
    {"peru", 0xcd853f},
    {"pink", 0xffc0cb},
    {"pink1", 0xffb5c5},
    {"pink2", 0xeea9b8},
    {"pink3", 0xcd919e},
    {"pink4", 0x8b636c},
    {"plum", 0xdda0dd},
    {"plum1", 0xffbbff},
    {"plum2", 0xeeaeee},
    {"plum3", 0xcd96cd},
    {"plum4", 0x8b668b},
    {"powder blue", 0xb0e0e6},
    {"purple", 0xa020f0},
    {"purple1", 0x9b30ff},
    {"purple2", 0x912cee},
    {"purple3", 0x7d26cd},
    {"purple4", 0x551a8b},
    {"rebecca purple", 0x663399},
    {"red", 0xff0000},
    {"red1", 0xff0000},
    {"red2", 0xee0000},
    {"red3", 0xcd0000},
    {"red4", 0x8b0000},
    {"rosy brown", 0xbc8f8f},
    {"royal blue", 0x4169e1},
    {"saddle brown", 0x8b4513},
    {"salmon", 0xfa8072},
    {"salmon1", 0xff8c69},
    {"salmon2", 0xee8262},
    {"salmon3", 0xcd7054},
    {"salmon4", 0x8b4c39},
    {"sandy brown", 0xf4a460},
    {"sea green", 0x2e8b57},
    {"seashell", 0xfff5ee},
    {"seashell1", 0xfff5ee},
    {"seashell2", 0xeee5de},
    {"seashell3", 0xcdc5bf},
    {"seashell4", 0x8b8682},
    {"sienna", 0xa0522d},
    {"sienna1", 0xff8247},
    {"sienna2", 0xee7942},
    {"sienna3", 0xcd6839},
    {"sienna4", 0x8b4726},
    {"silver", 0xc0c0c0},
    {"sky blue", 0x87ceeb},
    {"slate blue", 0x6a5acd},
    {"slate gray", 0x708090},
    {"slate grey", 0x708090},
    {"snow", 0xfffafa},
    {"snow1", 0xfffafa},
    {"snow2", 0xeee9e9},
    {"snow3", 0xcdc9c9},
    {"snow4", 0x8b8989},
    {"spring green", 0x00ff7f},
    {"steel blue", 0x4682b4},
    {"tan", 0xd2b48c},
    {"tan1", 0xffa54f},
    {"tan2", 0xee9a49},
    {"tan3", 0xcd853f},
    {"tan4", 0x8b5a2b},
    {"teal", 0x008080},
    {"thistle", 0xd8bfd8},
    {"thistle1", 0xffe1ff},
    {"thistle2", 0xeed2ee},
    {"thistle3", 0xcdb5cd},
    {"thistle4", 0x8b7b8b},
    {"tomato", 0xff6347},
    {"tomato1", 0xff6347},
    {"tomato2", 0xee5c42},
    {"tomato3", 0xcd4f39},
    {"tomato4", 0x8b3626},
    {"turquoise", 0x40e0d0},
    {"turquoise1", 0x00f5ff},
    {"turquoise2", 0x00e5ee},
    {"turquoise3", 0x00c5cd},
    {"turquoise4", 0x00868b},
    {"violet red", 0xd02090},
    {"violet", 0xee82ee},
    {"web gray", 0x808080},
    {"web green", 0x008000},
    {"web grey", 0x808080},
    {"web maroon", 0x800000},
    {"web purple", 0x800080},
    {"wheat", 0xf5deb3},
    {"wheat1", 0xffe7ba},
    {"wheat2", 0xeed8ae},
    {"wheat3", 0xcdba96},
    {"wheat4", 0x8b7e66},
    {"white smoke", 0xf5f5f5},
    {"white", 0xffffff},
    {"x11 gray", 0xbebebe},
    {"x11 green", 0x00ff00},
    {"x11 grey", 0xbebebe},
    {"x11 maroon", 0xb03060},
    {"x11 purple", 0xa020f0},
    {"yellow green", 0x9acd32},
    {"yellow", 0xffff00},
    {"yellow1", 0xffff00},
    {"yellow2", 0xeeee00},
    {"yellow3", 0xcdcd00},
    {"yellow4", 0x8b8b00},
};

int32_t sessions_colour_byname(str name) {
    if (colour_starts_with_ci(name, STR("grey")) || colour_starts_with_ci(name, STR("gray"))) {
        str rest = str_slice(name, 4, name.len);
        if (rest.len == 0) {
            return 0xbebebe | SESSIONS_COLOUR_FLAG_RGB;
        }
        int64_t n;
        struct error err;
        if (sessions_strtonum(rest, 0, 100, &n, &err) != status_ok) {
            return -1;
        }
        // round(), half away from zero, of a value that is never negative.
        int32_t c = (int32_t)(2.55 * (double)n + 0.5);
        if (c < 0 || c > 255) {
            return -1;
        }
        return sessions_colour_join_rgb((uint8_t)c, (uint8_t)c, (uint8_t)c);
    }
    for (size_t i = 0; i < sizeof colour_x11 / sizeof colour_x11[0]; i++) {
        if (colour_eq_ci(str_from(colour_x11[i].name), name)) {
            return colour_x11[i].c | SESSIONS_COLOUR_FLAG_RGB;
        }
    }
    return -1;
}

static bool colour_is_ascii_space(char c) {
    // Rust's u8::is_ascii_whitespace: no vertical tab.
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\x0c';
}

// A decimal float as Rust's f64 parse reads the run scan collected: [+-]digits and dots, an
// exponent. False when it isn't one.
static bool colour_parse_float(str s, double *out) {
    char text[64];
    if (s.len == 0 || s.len >= sizeof text) {
        return false;
    }
    size_t i = 0;
    if (s.ptr[0] == '+' || s.ptr[0] == '-') {
        i++;
    }
    size_t dots = 0;
    size_t digits = 0;
    for (; i < s.len && s.ptr[i] != 'e' && s.ptr[i] != 'E'; i++) {
        if (s.ptr[i] == '.') {
            dots++;
        } else {
            digits++;
        }
    }
    if (dots > 1 || digits == 0) {
        return false;
    }
    memcpy(text, s.ptr, s.len);
    text[s.len] = 0;
    char *end;
    double v = strtod(text, &end);
    if (end != &text[s.len]) {
        return false;
    }
    *out = v;
    return true;
}

// A tiny sscanf: literals match exactly, %Nx reads up to N hex digits, %d a decimal integer, %f a
// float; numbers skip leading white space. The numbers read before the first mismatch go in out;
// their count.
static size_t colour_scan(str s, const char *pattern, double out[4]) {
    size_t count = 0;
    size_t i = 0;
    for (size_t p = 0; pattern[p] != 0;) {
        if (pattern[p] != '%') {
            if (i >= s.len || s.ptr[i] != pattern[p]) {
                break;
            }
            i++;
            p++;
            continue;
        }
        p++;
        size_t width = 0;
        while (colour_is_digit(pattern[p])) {
            width = width * 10 + (size_t)(pattern[p] - '0');
            p++;
        }
        char conv = pattern[p];
        p++;
        while (i < s.len && colour_is_ascii_space(s.ptr[i])) {
            i++;
        }
        size_t start = i;
        size_t limit = width == 0 ? SIZE_MAX : width;
        if (conv == 'x') {
            uint64_t v = 0;
            while (i < s.len && i - start < limit && colour_hex(s.ptr[i]) >= 0) {
                v = v * 16 + (uint64_t)colour_hex(s.ptr[i]);
                i++;
            }
            if (i == start) {
                break;
            }
            out[count++] = (double)v;
        } else if (conv == 'd') {
            bool neg = false;
            if (i < s.len && (s.ptr[i] == '-' || s.ptr[i] == '+')) {
                neg = s.ptr[i] == '-';
                i++;
            }
            size_t d = i;
            uint64_t v = 0;
            bool overflow = false;
            while (i < s.len && colour_is_digit(s.ptr[i])) {
                uint64_t digit = (uint64_t)(s.ptr[i] - '0');
                if (v > ((uint64_t)INT64_MAX - digit) / 10) {
                    overflow = true;
                }
                v = v * 10 + digit;
                i++;
            }
            if (i == d) {
                break;
            }
            // Rust's parse::<i64>().unwrap_or(0).
            out[count++] = overflow ? 0.0 : (double)(neg ? -(int64_t)v : (int64_t)v);
        } else {
            if (i < s.len && (s.ptr[i] == '-' || s.ptr[i] == '+')) {
                i++;
            }
            size_t d = i;
            while (i < s.len && (colour_is_digit(s.ptr[i]) || s.ptr[i] == '.')) {
                i++;
            }
            if (i < s.len && i > d && (s.ptr[i] == 'e' || s.ptr[i] == 'E')) {
                size_t save = i;
                i++;
                if (i < s.len && (s.ptr[i] == '-' || s.ptr[i] == '+')) {
                    i++;
                }
                size_t e = i;
                while (i < s.len && colour_is_digit(s.ptr[i])) {
                    i++;
                }
                if (i == e) {
                    i = save;
                }
            }
            double f;
            if (i <= d || !colour_parse_float(str_slice(s, start, i - start), &f)) {
                break;
            }
            out[count++] = f;
        }
    }
    return count;
}

static int32_t colour_x11_rgb(const double v[3], unsigned shift) {
    return sessions_colour_join_rgb((uint8_t)((uint32_t)v[0] >> shift), (uint8_t)((uint32_t)v[1] >> shift),
                                    (uint8_t)((uint32_t)v[2] >> shift));
}

static bool colour_unit(double x) {
    return x >= 0.0 && x <= 1.0;
}

int32_t sessions_colour_parse_x11(str p) {
    double v[4];
    if (p.len == 12 && colour_scan(p, "rgb:%2x/%2x/%2x", v) == 3) {
        return colour_x11_rgb(v, 0);
    }
    if (p.len == 7 && colour_scan(p, "#%2x%2x%2x", v) == 3) {
        return colour_x11_rgb(v, 0);
    }
    if (colour_scan(p, "%d,%d,%d", v) == 3) {
        return sessions_colour_join_rgb((uint8_t)(int64_t)v[0], (uint8_t)(int64_t)v[1], (uint8_t)(int64_t)v[2]);
    }
    if (p.len == 18 && colour_scan(p, "rgb:%4x/%4x/%4x", v) == 3) {
        return colour_x11_rgb(v, 8);
    }
    if (p.len == 13 && colour_scan(p, "#%4x%4x%4x", v) == 3) {
        return colour_x11_rgb(v, 8);
    }
    double cmyk[4];
    double cmy[4];
    size_t ncmyk = colour_scan(p, "cmyk:%f/%f/%f/%f", cmyk);
    size_t ncmy = colour_scan(p, "cmy:%f/%f/%f", cmy);
    bool parsed = true;
    double c = 0;
    double m = 0;
    double y = 0;
    double k = 0;
    if (ncmyk == 4) {
        c = cmyk[0];
        m = cmyk[1];
        y = cmyk[2];
        k = cmyk[3];
    } else if (ncmy == 3) {
        c = cmy[0];
        m = cmy[1];
        y = cmy[2];
    } else {
        parsed = false;
    }
    if (parsed && colour_unit(c) && colour_unit(m) && colour_unit(y) && colour_unit(k)) {
        return sessions_colour_join_rgb((uint8_t)((1.0 - c) * (1.0 - k) * 255.0),
                                        (uint8_t)((1.0 - m) * (1.0 - k) * 255.0),
                                        (uint8_t)((1.0 - y) * (1.0 - k) * 255.0));
    }
    size_t start = 0;
    size_t end = p.len;
    while (start < end && p.ptr[start] == ' ') {
        start++;
    }
    while (end > start && p.ptr[end - 1] == ' ') {
        end--;
    }
    return sessions_colour_byname(str_slice(p, start, end - start));
}

void sessions_colour_palette_init(struct sessions_colour_palette *p, struct allocator *a) {
    *p = (struct sessions_colour_palette){.a = a, .fg = 8, .bg = 8};
}

void sessions_colour_palette_drop(struct sessions_colour_palette *p) {
    ALLOC_DROP(p->a, p->palette, 256);
    ALLOC_DROP(p->a, p->default_palette, 256);
    p->palette = nullptr;
    p->default_palette = nullptr;
}

void sessions_colour_palette_clear(struct sessions_colour_palette *p) {
    p->fg = 8;
    p->bg = 8;
    ALLOC_DROP(p->a, p->palette, 256);
    p->palette = nullptr;
}

int32_t sessions_colour_palette_get(const struct sessions_colour_palette *p, int32_t n) {
    if (n >= 90 && n <= 97) {
        n = 8 + n - 90;
    } else if ((n & SESSIONS_COLOUR_FLAG_256) != 0) {
        n &= ~SESSIONS_COLOUR_FLAG_256;
    } else if (n >= 8) {
        return -1;
    }
    if (n < 0 || n > 255) {
        return -1;
    }
    if (p->palette != nullptr && p->palette[n] != -1) {
        return p->palette[n];
    }
    if (p->default_palette != nullptr && p->default_palette[n] != -1) {
        return p->default_palette[n];
    }
    return -1;
}

static int32_t *colour_new_table(struct allocator *a) {
    int32_t *t = ALLOC(a, int32_t, 256);
    for (size_t i = 0; i < 256; i++) {
        t[i] = -1;
    }
    return t;
}

bool sessions_colour_palette_set(struct sessions_colour_palette *p, int32_t n, int32_t c) {
    if (n < 0 || n > 255) {
        return false;
    }
    if (c == -1 && p->palette == nullptr) {
        return false;
    }
    if (p->palette == nullptr) {
        p->palette = colour_new_table(p->a);
    }
    p->palette[n] = c;
    return true;
}

void sessions_colour_palette_from_option(struct sessions_colour_palette *p, const struct sessions_colour_item *items,
                                         size_t count) {
    if (count == 0) {
        ALLOC_DROP(p->a, p->default_palette, 256);
        p->default_palette = nullptr;
        return;
    }
    if (p->default_palette == nullptr) {
        p->default_palette = colour_new_table(p->a);
    }
    for (size_t i = 0; i < 256; i++) {
        p->default_palette[i] = -1;
    }
    for (size_t i = 0; i < count; i++) {
        if (items[i].n < 256) {
            p->default_palette[items[i].n] = items[i].c;
        }
    }
}

int32_t sessions_draw_colour_rgb(uint32_t rgb) {
    return sessions_colour_join_rgb((uint8_t)(rgb >> 16), (uint8_t)(rgb >> 8), (uint8_t)rgb);
}

int32_t sessions_draw_colour_indexed(uint32_t idx) {
    return (int32_t)(idx & 0xff) | SESSIONS_COLOUR_FLAG_256;
}

void sessions_attributes_tostring(struct buf *out, uint16_t a) {
    if (a == 0) {
        buf_put(out, STR("none"));
        return;
    }
    static const struct {
        uint16_t bit;
        const char *name;
    } names[] = {
        {SESSIONS_ATTR_CHARSET, "acs"},
        {SESSIONS_ATTR_BRIGHT, "bright"},
        {SESSIONS_ATTR_DIM, "dim"},
        {SESSIONS_ATTR_UNDERSCORE, "underscore"},
        {SESSIONS_ATTR_BLINK, "blink"},
        {SESSIONS_ATTR_REVERSE, "reverse"},
        {SESSIONS_ATTR_HIDDEN, "hidden"},
        {SESSIONS_ATTR_ITALICS, "italics"},
        {SESSIONS_ATTR_STRIKETHROUGH, "strikethrough"},
        {SESSIONS_ATTR_UNDERSCORE_2, "double-underscore"},
        {SESSIONS_ATTR_UNDERSCORE_3, "curly-underscore"},
        {SESSIONS_ATTR_UNDERSCORE_4, "dotted-underscore"},
        {SESSIONS_ATTR_UNDERSCORE_5, "dashed-underscore"},
        {SESSIONS_ATTR_OVERLINE, "overline"},
        {SESSIONS_ATTR_NOATTR, "noattr"},
    };
    bool first = true;
    for (size_t i = 0; i < sizeof names / sizeof names[0]; i++) {
        if ((a & names[i].bit) != 0) {
            if (!first) {
                buf_put_byte(out, ',');
            }
            buf_put(out, str_from(names[i].name));
            first = false;
        }
    }
}

static bool colour_is_delim(char c) {
    return c == ' ' || c == ',' || c == '|';
}

bool sessions_attributes_fromstring(str s, uint16_t *out) {
    static const struct {
        const char *name;
        uint16_t bit;
    } table[15] = {
        {"acs", SESSIONS_ATTR_CHARSET},
        {"bright", SESSIONS_ATTR_BRIGHT},
        {"bold", SESSIONS_ATTR_BRIGHT},
        {"dim", SESSIONS_ATTR_DIM},
        {"underscore", SESSIONS_ATTR_UNDERSCORE},
        {"blink", SESSIONS_ATTR_BLINK},
        {"reverse", SESSIONS_ATTR_REVERSE},
        {"hidden", SESSIONS_ATTR_HIDDEN},
        {"italics", SESSIONS_ATTR_ITALICS},
        {"strikethrough", SESSIONS_ATTR_STRIKETHROUGH},
        {"double-underscore", SESSIONS_ATTR_UNDERSCORE_2},
        {"curly-underscore", SESSIONS_ATTR_UNDERSCORE_3},
        {"dotted-underscore", SESSIONS_ATTR_UNDERSCORE_4},
        {"dashed-underscore", SESSIONS_ATTR_UNDERSCORE_5},
        {"overline", SESSIONS_ATTR_OVERLINE},
    };
    if (s.len == 0 || colour_is_delim(s.ptr[0]) || colour_is_delim(s.ptr[s.len - 1])) {
        return false;
    }
    if (colour_eq_ci(s, STR("default")) || colour_eq_ci(s, STR("none"))) {
        *out = 0;
        return true;
    }
    uint16_t a = 0;
    size_t i = 0;
    while (i < s.len) {
        size_t start = i;
        while (i < s.len && !colour_is_delim(s.ptr[i])) {
            i++;
        }
        str word = str_slice(s, start, i - start);
        i++;
        if (word.len == 0) {
            continue;
        }
        bool found = false;
        for (size_t j = 0; j < 15 && !found; j++) {
            if (colour_eq_ci(str_from(table[j].name), word)) {
                a |= table[j].bit;
                found = true;
            }
        }
        if (!found) {
            return false;
        }
    }
    *out = a;
    return true;
}
