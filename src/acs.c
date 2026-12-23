// The double and heavy border sets (acs.h; the Rust's tty/acs.rs).
//
// From tmux's tty-acs.c:
// Copyright (c) 2010 Nicholas Marriott <nicholas.marriott@gmail.com>
// ISC licence: see COPYING.
#include "sessions/acs.h"

// The border sets by cell type (CELL_*): none, then the 12 kinds a border cell can be.
static const str acs_double[13] = {
    STR(""),       STR("║"), STR("═"), STR("╔"), STR("╗"), STR("╚"), STR("╝"),
    STR("╦"), STR("╩"), STR("╠"), STR("╣"), STR("╬"), STR("·"),
};
static const str acs_heavy[13] = {
    STR(""),       STR("┃"), STR("━"), STR("┏"), STR("┓"), STR("┗"), STR("┛"),
    STR("┳"), STR("┻"), STR("┣"), STR("┫"), STR("╋"), STR("·"),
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
