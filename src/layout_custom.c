// Layouts as text (layout-custom.c): `checksum,WxH,X,Y{...}` with `,pane` on leaves, `{}` for
// left-right and `[]` for top-bottom. Dumped for `#{tab_layout}` and the session set, parsed by
// `layout select` with a layout string.
//
// From tmux's layout-custom.c:
// Copyright (c) 2010 Nicholas Marriott <nicholas.marriott@gmail.com>
// ISC licence: see COPYING.
#include "sessions/layout.h"

#include <stdckdint.h>

#include "sessions/core.h"
#include "sessions/notify.h"
#include "sessions/objects.h"
#include "sessions/server.h"

// The C's buffer for a dump.
#define LAYOUT_TEXT_LIMIT 8192

// layout_find_bottomright.
static sessions_cell_id layout_find_bottomright(const struct sessions_layout *l, sessions_cell_id lc) {
    while (sessions_layout_get(l, lc)->kind != SESSIONS_LAYOUT_PANE) {
        lc = sessions_layout_last(l, lc);
        if (lc == SESSIONS_NO_CELL) {
            fault("a node has cells");
        }
    }
    return lc;
}

uint16_t sessions_layout_checksum(str layout) {
    uint16_t csum = 0;
    for (size_t i = 0; i < layout.len; i++) {
        csum = (uint16_t)((csum >> 1) + ((csum & 1) << 15));
        csum = (uint16_t)(csum + (uint16_t)(int16_t)(int8_t)layout.ptr[i]);
    }
    return csum;
}

bool sessions_layout_append_text(const struct sessions_layout *l, sessions_cell_id lc, struct buf *buf) {
    const struct sessions_layout_cell *c = sessions_layout_get(l, lc);
    size_t before = buf->len;
    if (c->has_pane) {
        buf_format(buf, "%ux%u,%u,%u,%u", c->sx, c->sy, c->xoff, c->yoff, c->pane);
    } else {
        buf_format(buf, "%ux%u,%u,%u", c->sx, c->sy, c->xoff, c->yoff);
    }
    if (buf->len - before > 63 || buf->len >= LAYOUT_TEXT_LIMIT) {
        return false;
    }
    char open;
    char close;
    switch (c->kind) {
    case SESSIONS_LAYOUT_LEFTRIGHT:
        open = '{';
        close = '}';
        break;
    case SESSIONS_LAYOUT_TOPBOTTOM:
        open = '[';
        close = ']';
        break;
    case SESSIONS_LAYOUT_PANE:
        return true;
    }
    buf_put_byte(buf, open);
    if (buf->len >= LAYOUT_TEXT_LIMIT) {
        return false;
    }
    for (size_t i = 0; i < c->ncells; i++) {
        if (!sessions_layout_append_text(l, c->cells[i], buf)) {
            return false;
        }
        buf_put_byte(buf, ',');
        if (buf->len >= LAYOUT_TEXT_LIMIT) {
            return false;
        }
    }
    if (buf->len != 0) {
        buf->len--;
    }
    buf_put_byte(buf, close);
    return true;
}

bool sessions_layout_dump(const struct sessions_core *core, uint32_t tab, sessions_cell_id root, struct buf *out) {
    const struct sessions_tab *t = sessions_core_tab(core, tab);
    if (t == nullptr) {
        return false;
    }
    struct buf body;
    buf_init(&body, core->a);
    bool ok = sessions_layout_append_text(&t->layout, root, &body);
    if (ok) {
        str b = buf_str(&body);
        buf_format(out, "%04x,%.*s", sessions_layout_checksum(b), (int)b.len, b.ptr);
    }
    buf_drop(&body);
    return ok;
}

bool sessions_layout_check(const struct sessions_layout *l, sessions_cell_id lc) {
    const struct sessions_layout_cell *c = sessions_layout_get(l, lc);
    uint32_t n = 0;
    switch (c->kind) {
    case SESSIONS_LAYOUT_PANE:
        break;
    case SESSIONS_LAYOUT_LEFTRIGHT:
        for (size_t i = 0; i < c->ncells; i++) {
            const struct sessions_layout_cell *cc = sessions_layout_get(l, c->cells[i]);
            if (cc->sy != c->sy || !sessions_layout_check(l, c->cells[i])) {
                return false;
            }
            n += cc->sx + 1;
        }
        if (n - 1 != c->sx) {
            return false;
        }
        break;
    case SESSIONS_LAYOUT_TOPBOTTOM:
        for (size_t i = 0; i < c->ncells; i++) {
            const struct sessions_layout_cell *cc = sessions_layout_get(l, c->cells[i]);
            if (cc->sx != c->sx || !sessions_layout_check(l, c->cells[i])) {
                return false;
            }
            n += cc->sy + 1;
        }
        if (n - 1 != c->sy) {
            return false;
        }
        break;
    }
    return true;
}

static bool layout_is_digit(str s, size_t at) {
    return at < s.len && s.ptr[at] >= '0' && s.ptr[at] <= '9';
}

static bool layout_byte_is(str s, size_t at, char c) {
    return at < s.len && s.ptr[at] == c;
}

// A run of digits at *at as sscanf's %u reads it (as the Rust did: past u64 is none).
static bool layout_digits(str s, size_t *at, uint32_t *out) {
    size_t start = *at;
    uint64_t v = 0;
    bool overflow = false;
    while (layout_is_digit(s, *at)) {
        uint64_t d = (uint64_t)(s.ptr[*at] - '0');
        if (ckd_mul(&v, v, 10) || ckd_add(&v, v, d)) {
            overflow = true;
        }
        (*at)++;
    }
    if (*at == start || overflow) {
        return false;
    }
    *out = (uint32_t)v;
    return true;
}

sessions_cell_id sessions_layout_construct(struct sessions_layout *l, sessions_cell_id parent, str s, size_t *at) {
    if (!layout_is_digit(s, *at)) {
        return SESSIONS_NO_CELL;
    }
    uint32_t sx;
    uint32_t sy;
    uint32_t xoff;
    uint32_t yoff;
    if (!layout_digits(s, at, &sx) || !layout_byte_is(s, *at, 'x')) {
        return SESSIONS_NO_CELL;
    }
    (*at)++;
    if (!layout_digits(s, at, &sy) || !layout_byte_is(s, *at, ',')) {
        return SESSIONS_NO_CELL;
    }
    (*at)++;
    if (!layout_digits(s, at, &xoff) || !layout_byte_is(s, *at, ',')) {
        return SESSIONS_NO_CELL;
    }
    (*at)++;
    if (!layout_digits(s, at, &yoff)) {
        return SESSIONS_NO_CELL;
    }
    // A pane number, unless what follows the comma is the next cell's size.
    if (layout_byte_is(s, *at, ',')) {
        size_t saved = *at;
        (*at)++;
        while (layout_is_digit(s, *at)) {
            (*at)++;
        }
        if (layout_byte_is(s, *at, 'x')) {
            *at = saved;
        }
    }

    sessions_cell_id lc = sessions_layout_create(l, parent);
    struct sessions_layout_cell *c = sessions_layout_get(l, lc);
    c->sx = sx;
    c->sy = sy;
    c->xoff = xoff;
    c->yoff = yoff;
    if (*at >= s.len) {
        return lc;
    }
    switch (s.ptr[*at]) {
    case ',':
    case '}':
    case ']':
        return lc;
    case '{':
        c->kind = SESSIONS_LAYOUT_LEFTRIGHT;
        break;
    case '[':
        c->kind = SESSIONS_LAYOUT_TOPBOTTOM;
        break;
    default:
        sessions_layout_free_cell_of(l, lc, nullptr);
        return SESSIONS_NO_CELL;
    }
    for (;;) {
        (*at)++;
        sessions_cell_id child = sessions_layout_construct(l, lc, s, at);
        if (child == SESSIONS_NO_CELL) {
            sessions_layout_free_cell_of(l, lc, nullptr);
            return SESSIONS_NO_CELL;
        }
        sessions_layout_append(l, lc, child);
        if (!layout_byte_is(s, *at, ',')) {
            break;
        }
    }
    char close = sessions_layout_get(l, lc)->kind == SESSIONS_LAYOUT_LEFTRIGHT ? '}' : ']';
    if (!layout_byte_is(s, *at, close)) {
        sessions_layout_free_cell_of(l, lc, nullptr);
        return SESSIONS_NO_CELL;
    }
    (*at)++;
    return lc;
}

// layout_assign: the tab's panes into the tree's leaves in order.
static void layout_assign(struct sessions_core *core, uint32_t tab, const struct sessions_id_list *panes, size_t *next,
                          sessions_cell_id lc) {
    const struct sessions_layout *l = &sessions_core_tab(core, tab)->layout;
    const struct sessions_layout_cell *c = sessions_layout_get(l, lc);
    switch (c->kind) {
    case SESSIONS_LAYOUT_PANE:
        if (*next < panes->len) {
            sessions_layout_make_leaf(core, tab, lc, panes->items[*next]);
        }
        (*next)++;
        return;
    case SESSIONS_LAYOUT_LEFTRIGHT:
    case SESSIONS_LAYOUT_TOPBOTTOM:
        break;
    }
    for (size_t i = 0; i < l->cells[lc].ncells; i++) {
        layout_assign(core, tab, panes, next, l->cells[lc].cells[i]);
    }
}

static bool layout_is_hex(char c) {
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}

static uint32_t layout_hex_value(char c) {
    if (c >= '0' && c <= '9') {
        return (uint32_t)(c - '0');
    }
    if (c >= 'a' && c <= 'f') {
        return (uint32_t)(c - 'a' + 10);
    }
    return (uint32_t)(c - 'A' + 10);
}

// The parse failed: the tree built from the text goes.
STATUS static enum status layout_parse_fail(struct sessions_core *core, uint32_t tab, sessions_cell_id lc) {
    sessions_layout_free_cell_of(&sessions_core_tab(core, tab)->layout, lc, nullptr);
    return status_failed;
}

STATUS enum status sessions_layout_parse(struct sessions_core *core, uint32_t tab, str text, struct error *err) {
    // sscanf("%hx,"): hex digits then a comma.
    size_t hex_end = 0;
    while (hex_end < text.len && layout_is_hex(text.ptr[hex_end])) {
        hex_end++;
    }
    // Past eight digits the Rust's u32 overflowed and refused it.
    if (hex_end == 0 || hex_end > 8 || !layout_byte_is(text, hex_end, ',')) {
        error_set(err, "invalid layout");
        return status_failed;
    }
    uint32_t value = 0;
    for (size_t i = 0; i < hex_end; i++) {
        value = value * 16 + layout_hex_value(text.ptr[i]);
    }
    uint16_t csum = (uint16_t)value;
    // The C steps over five characters whatever the digits were (inside a character is none).
    if (text.len < 5 || (text.len > 5 && ((unsigned char)text.ptr[5] & 0xc0) == 0x80)) {
        error_set(err, "invalid layout");
        return status_failed;
    }
    str body = str_slice(text, 5, text.len);
    if (csum != sessions_layout_checksum(body)) {
        error_set(err, "invalid layout");
        return status_failed;
    }

    struct sessions_tab *t = sessions_core_tab(core, tab);
    if (t == nullptr) {
        error_set(err, "invalid layout");
        return status_failed;
    }
    size_t at = 0;
    sessions_cell_id lc = sessions_layout_construct(&t->layout, SESSIONS_NO_CELL, body, &at);
    if (lc == SESSIONS_NO_CELL) {
        error_set(err, "invalid layout");
        return status_failed;
    }
    if (at != body.len) {
        error_set(err, "invalid layout");
        return layout_parse_fail(core, tab, lc);
    }

    // Fewer panes than cells: close the bottom right until they match.
    for (;;) {
        uint32_t npanes = sessions_tab_count_panes(core, tab);
        uint32_t ncells = sessions_layout_count_cells(&sessions_core_tab(core, tab)->layout, lc);
        if (npanes > ncells) {
            error_set(err, "have %u panes but need %u", npanes, ncells);
            return layout_parse_fail(core, tab, lc);
        }
        if (npanes == ncells) {
            break;
        }
        sessions_cell_id child = layout_find_bottomright(&sessions_core_tab(core, tab)->layout, lc);
        sessions_cell_id root = lc;
        sessions_layout_destroy_cell(core, tab, child, &root);
        if (root == SESSIONS_NO_CELL) {
            fault("cells remain");
        }
        lc = root;
    }

    // Older tmux could write a top cell larger than its children: correct it.
    struct sessions_layout *l = &sessions_core_tab(core, tab)->layout;
    const struct sessions_layout_cell *c = sessions_layout_get(l, lc);
    uint32_t sx = 0;
    uint32_t sy = 0;
    switch (c->kind) {
    case SESSIONS_LAYOUT_PANE:
        break;
    case SESSIONS_LAYOUT_LEFTRIGHT:
        for (size_t i = 0; i < c->ncells; i++) {
            const struct sessions_layout_cell *cc = sessions_layout_get(l, c->cells[i]);
            sy = cc->sy + 1;
            sx += cc->sx + 1;
        }
        break;
    case SESSIONS_LAYOUT_TOPBOTTOM:
        for (size_t i = 0; i < c->ncells; i++) {
            const struct sessions_layout_cell *cc = sessions_layout_get(l, c->cells[i]);
            sx = cc->sx + 1;
            sy += cc->sy + 1;
        }
        break;
    }
    if (c->kind != SESSIONS_LAYOUT_PANE && (c->sx != sx || c->sy != sy)) {
        sessions_log_debug("fix layout %u,%u to %u,%u", c->sx, c->sy, sx, sy);
        struct sessions_layout_cell *cm = sessions_layout_get(l, lc);
        cm->sx = sx - 1;
        cm->sy = sy - 1;
    }

    if (!sessions_layout_check(l, lc)) {
        error_set(err, "size mismatch after applying layout");
        return layout_parse_fail(core, tab, lc);
    }

    uint32_t lsx = l->cells[lc].sx;
    uint32_t lsy = l->cells[lc].sy;
    sessions_tab_resize(core, tab, lsx, lsy, -1, -1);

    // The old tree goes and the new one takes its place.
    sessions_layout_free(core, tab);
    t = sessions_core_tab(core, tab);
    t->layout.root = lc;
    struct sessions_id_list panes = sessions_id_list_copy(core->a, &t->panes);
    size_t next = 0;
    layout_assign(core, tab, &panes, &next, lc);
    sessions_id_list_drop(core->a, &panes);

    sessions_layout_fix_offsets(core, tab);
    sessions_layout_fix_panes(core, tab, nullptr);
    sessions_resize_recalculate_sizes(core);
    sessions_layout_print_cell(core, tab, lc, STR("layout_parse"), 0);
    sessions_notify_tab(core, "window-layout-changed", tab);
    return status_ok;
}
