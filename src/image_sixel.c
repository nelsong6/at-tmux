// house: counter
// Sixel images: parsing what a program sends, which reads bytes from a pane, so this file is
// counter code (kb c-world-zones-and-rules); scaling, printing back as sixel, and converting to
// and from pixels.
//
// From tmux's image-sixel.c:
// Copyright (c) 2019 Nicholas Marriott <nicholas.marriott@gmail.com>
// ISC licence: see COPYING.
#include "sessions/image_sixel.h"

#include "sessions/colour.h"

#include <stdckdint.h>
#include <stdlib.h>
#include <string.h>

static size_t sixel_add(size_t a, size_t b) {
    size_t r;
    if (ckd_add(&r, a, b)) {
        fault("sixel: %zu + %zu overflows", a, b);
    }
    return r;
}

static size_t sixel_sub(size_t a, size_t b) {
    size_t r;
    if (ckd_sub(&r, a, b)) {
        fault("sixel: %zu - %zu is below zero", a, b);
    }
    return r;
}

static size_t sixel_mul(size_t a, size_t b) {
    size_t r;
    if (ckd_mul(&r, a, b)) {
        fault("sixel: %zu * %zu overflows", a, b);
    }
    return r;
}

// A double as Rust's `as u32` takes it: saturating, NaN 0.
static uint32_t sixel_u32(double v) {
    if (!(v > 0.0)) {
        return 0;
    }
    if (v >= 4294967295.0) {
        return UINT32_MAX;
    }
    return (uint32_t)v;
}

// count elements, grown from old to new, the new ones zero.
static uint16_t *sixel_grow_u16(struct allocator *a, uint16_t *p, size_t old, size_t new) {
    uint16_t *q = p == nullptr ? ALLOC(a, uint16_t, new) : ALLOC_RESIZE(a, p, old, new);
    for (size_t i = old; i < new; i++) {
        q[i] = 0;
    }
    return q;
}

static uint32_t *sixel_grow_u32(struct allocator *a, uint32_t *p, size_t old, size_t new) {
    uint32_t *q = p == nullptr ? ALLOC(a, uint32_t, new) : ALLOC_RESIZE(a, p, old, new);
    for (size_t i = old; i < new; i++) {
        q[i] = 0;
    }
    return q;
}

void sessions_sixel_init(struct sessions_sixel_image *si, struct allocator *a) {
    *si = (struct sessions_sixel_image){.a = a};
}

void sessions_sixel_drop(struct sessions_sixel_image *si) {
    for (size_t i = 0; i < si->y; i++) {
        ALLOC_DROP(si->a, si->lines[i].data, si->lines[i].len);
    }
    ALLOC_DROP(si->a, si->lines, si->y);
    ALLOC_DROP(si->a, si->colours, si->ncolours);
    sessions_sixel_init(si, si->a);
}

void sessions_sixel_copy(struct sessions_sixel_image *out, const struct sessions_sixel_image *si) {
    *out = *si;
    out->lines = nullptr;
    out->colours = nullptr;
    if (si->y > 0) {
        out->lines = ALLOC(si->a, struct sessions_sixel_line, si->y);
        for (size_t i = 0; i < si->y; i++) {
            size_t n = si->lines[i].len;
            out->lines[i] = (struct sessions_sixel_line){.data = nullptr, .len = n};
            if (n > 0) {
                out->lines[i].data = ALLOC(si->a, uint16_t, n);
                memcpy(out->lines[i].data, si->lines[i].data, sixel_mul(n, sizeof(uint16_t)));
            }
        }
    }
    if (si->ncolours > 0) {
        out->colours = ALLOC(si->a, uint32_t, si->ncolours);
        memcpy(out->colours, si->colours, sixel_mul(si->ncolours, sizeof(uint32_t)));
    }
}

bool sessions_sixel_lines_eq(const struct sessions_sixel_image *a, const struct sessions_sixel_image *b) {
    if (a->y != b->y) {
        return false;
    }
    for (size_t i = 0; i < a->y; i++) {
        if (a->lines[i].len != b->lines[i].len) {
            return false;
        }
        for (size_t j = 0; j < a->lines[i].len; j++) {
            if (a->lines[i].data[j] != b->lines[i].data[j]) {
                return false;
            }
        }
    }
    return true;
}

bool sessions_sixel_colours_eq(const struct sessions_sixel_image *a, const struct sessions_sixel_image *b) {
    if (a->ncolours != b->ncolours) {
        return false;
    }
    for (size_t i = 0; i < a->ncolours; i++) {
        if (a->colours[i] != b->colours[i]) {
            return false;
        }
    }
    return true;
}

static bool sixel_space(char c) {
    return c == ' ' || (c >= 9 && c <= 13);
}

static bool sixel_digit(char c) {
    return c >= '0' && c <= '9';
}

// strtoul from i: white space, a sign, digits; the value, and where it ended in *end. No digits
// leaves end at i.
static uint32_t sixel_strtoul(str b, size_t i, size_t *end) {
    size_t j = i;
    while (j < b.len && sixel_space(b.ptr[j])) {
        j++;
    }
    bool neg = false;
    if (j < b.len && (b.ptr[j] == '+' || b.ptr[j] == '-')) {
        neg = b.ptr[j] == '-';
        j++;
    }
    size_t start = j;
    uint64_t v = 0;
    while (j < b.len && sixel_digit(b.ptr[j])) {
        // Saturating: past u32's range it stays past it.
        if (v <= UINT32_MAX) {
            v = v * 10 + (uint64_t)(b.ptr[j] - '0');
        }
        j++;
    }
    if (j == start) {
        *end = i;
        return 0;
    }
    uint32_t r = v > UINT32_MAX ? UINT32_MAX : (uint32_t)v;
    *end = j;
    return neg ? 0U - r : r;
}

static bool sixel_at(str b, size_t i, char c) {
    return i < b.len && b.ptr[i] == c;
}

static bool sixel_expand_lines(struct sessions_sixel_image *si, uint32_t y) {
    if (y <= si->y) {
        return true;
    }
    if (y > SESSIONS_SIXEL_HEIGHT_LIMIT) {
        return false;
    }
    si->lines = si->lines == nullptr ? ALLOC(si->a, struct sessions_sixel_line, y)
                                     : ALLOC_RESIZE(si->a, si->lines, si->y, y);
    for (size_t i = si->y; i < y; i++) {
        si->lines[i] = (struct sessions_sixel_line){0};
    }
    si->y = y;
    return true;
}

static bool sixel_expand_line(struct sessions_sixel_image *si, size_t line, uint32_t x) {
    struct sessions_sixel_line *sl = &si->lines[line];
    if (x <= sl->len) {
        return true;
    }
    if (x > SESSIONS_SIXEL_WIDTH_LIMIT) {
        return false;
    }
    if (x > si->x) {
        si->x = x;
    }
    sl->data = sixel_grow_u16(si->a, sl->data, sl->len, si->x);
    sl->len = si->x;
    return true;
}

uint16_t sessions_sixel_get_pixel(const struct sessions_sixel_image *si, uint32_t x, uint32_t y) {
    if (y >= si->y || x >= si->lines[y].len) {
        return 0;
    }
    return si->lines[y].data[x];
}

static bool sixel_set_pixel(struct sessions_sixel_image *si, uint32_t x, uint32_t y, uint16_t c) {
    if (!sixel_expand_lines(si, y + 1) || !sixel_expand_line(si, y, x + 1)) {
        return false;
    }
    si->lines[y].data[x] = c;
    return true;
}

// One sixel: six pixels down at the cursor (sixel_parse_write).
static bool sixel_write(struct sessions_sixel_image *si, uint32_t ch) {
    if (!sixel_expand_lines(si, si->dy + 6)) {
        return false;
    }
    for (uint32_t i = 0; i < 6; i++) {
        uint32_t line = si->dy + i;
        if (!sixel_expand_line(si, line, si->dx + 1)) {
            return false;
        }
        if ((ch & (1U << i)) != 0) {
            si->lines[line].data[si->dx] = (uint16_t)si->dc;
        }
    }
    return true;
}

// The end of a run of digits and semicolons from cp.
static size_t sixel_run_end(str b, size_t cp, bool semicolons) {
    size_t last = cp;
    while (last < b.len && (sixel_digit(b.ptr[last]) || (semicolons && b.ptr[last] == ';'))) {
        last++;
    }
    return last;
}

// Raster attributes, "Pan;Pad;Ph;Pv (sixel_parse_attributes); where it ended in *next.
static bool sixel_parse_attributes(struct sessions_sixel_image *si, str b, size_t cp, size_t *next) {
    size_t last = sixel_run_end(b, cp, true);
    *next = last;
    size_t e;
    (void)sixel_strtoul(b, cp, &e);
    if (e == last || !sixel_at(b, e, ';')) {
        return true;
    }
    (void)sixel_strtoul(b, sixel_add(e, 1), &e);
    if (e == last) {
        return true;
    }
    if (!sixel_at(b, e, ';')) {
        return false;
    }
    uint32_t x = sixel_strtoul(b, sixel_add(e, 1), &e);
    if (e == last || !sixel_at(b, e, ';')) {
        return false;
    }
    if (x > SESSIONS_SIXEL_WIDTH_LIMIT) {
        return false;
    }
    uint32_t y = sixel_strtoul(b, sixel_add(e, 1), &e);
    if (e != last || y > SESSIONS_SIXEL_HEIGHT_LIMIT) {
        return false;
    }
    si->x = x;
    (void)sixel_expand_lines(si, y);
    si->set_ra = true;
    si->ra_x = x;
    si->ra_y = y;
    return true;
}

// A colour introducer, #Pc or #Pc;Pu;Px;Py;Pz (sixel_parse_colour).
static bool sixel_parse_colour(struct sessions_sixel_image *si, str b, size_t cp, size_t *next) {
    size_t last = sixel_run_end(b, cp, true);
    *next = last;
    size_t e;
    uint32_t c = sixel_strtoul(b, cp, &e);
    if (c > SESSIONS_SIXEL_COLOUR_REGISTERS) {
        return false;
    }
    if (si->used_colours <= c) {
        si->used_colours = c + 1;
    }
    si->dc = c + 1;
    if (e == last || !sixel_at(b, e, ';')) {
        return true;
    }
    uint32_t vals[4] = {0};
    for (size_t n = 0; n < 4; n++) {
        vals[n] = sixel_strtoul(b, sixel_add(e, 1), &e);
        if (n < 3 && (e == last || !sixel_at(b, e, ';'))) {
            return false;
        }
    }
    if (e != last) {
        return false;
    }
    uint32_t kind = vals[0];
    uint32_t c1 = vals[1];
    uint32_t c2 = vals[2];
    uint32_t c3 = vals[3];
    if ((kind != 1 && kind != 2) || (kind == 1 && (c1 > 360 || c2 > 100 || c3 > 100)) ||
        (kind == 2 && (c1 > 100 || c2 > 100 || c3 > 100))) {
        return false;
    }
    size_t want = sixel_add(c, 1);
    if (want > si->ncolours) {
        si->colours = sixel_grow_u32(si->a, si->colours, si->ncolours, want);
        si->ncolours = want;
    }
    si->colours[c] = (kind << 25U) | (c1 << 16U) | (c2 << 8U) | c3;
    return true;
}

// A repeat, !Pn and the sixel (sixel_parse_repeat).
static bool sixel_parse_repeat(struct sessions_sixel_image *si, str b, size_t cp, size_t *next) {
    size_t last = cp;
    uint32_t digits = 0;
    while (last < b.len && sixel_digit(b.ptr[last])) {
        last++;
        digits++;
        if (digits == 31) {
            return false;
        }
    }
    if (last == cp || last == b.len) {
        return false;
    }
    int64_t n;
    struct error err;
    if (sessions_strtonum(str_slice(b, cp, digits), 1, SESSIONS_SIXEL_WIDTH_LIMIT, &n, &err) != status_ok) {
        return false;
    }
    // tmux keeps the sixel in a signed char.
    uint32_t ch = (uint32_t)(int32_t)(int8_t)((int32_t)(int8_t)b.ptr[last] - 0x3f);
    last++;
    for (int64_t i = 0; i < n; i++) {
        if (!sixel_write(si, ch)) {
            return false;
        }
        si->dx++;
    }
    *next = last;
    return true;
}

static bool sixel_parse_body(struct sessions_sixel_image *si, str buf) {
    size_t cp = 1;
    while (cp < buf.len) {
        char ch = buf.ptr[cp];
        cp++;
        bool ok = true;
        switch (ch) {
        case '"':
            ok = sixel_parse_attributes(si, buf, cp, &cp);
            break;
        case '#':
            ok = sixel_parse_colour(si, buf, cp, &cp);
            break;
        case '!':
            ok = sixel_parse_repeat(si, buf, cp, &cp);
            break;
        case '-':
            si->dx = 0;
            si->dy += 6;
            break;
        case '$':
            si->dx = 0;
            break;
        default: {
            uint8_t u = (uint8_t)ch;
            // A control, or a byte above 0x7f (a negative char), is skipped.
            if (u < 0x20 || u >= 0x80) {
                break;
            }
            if (u < 0x3f || u > 0x7e) {
                return false;
            }
            ok = sixel_write(si, (uint32_t)u - 0x3f);
            si->dx++;
            break;
        }
        }
        if (!ok) {
            return false;
        }
    }
    return si->x != 0 && si->y != 0;
}

bool sessions_sixel_parse(struct allocator *a, str buf, uint32_t p2, uint32_t xpixel, uint32_t ypixel,
                          struct sessions_sixel_image *out) {
    if (buf.len < 2 || buf.ptr[0] != 'q') {
        return false;
    }
    struct sessions_sixel_image si;
    sessions_sixel_init(&si, a);
    si.xpixel = xpixel;
    si.ypixel = ypixel;
    si.p2 = p2;
    if (!sixel_parse_body(&si, buf)) {
        sessions_sixel_drop(&si);
        return false;
    }
    *out = si;
    return true;
}

void sessions_sixel_size_in_cells(const struct sessions_sixel_image *si, uint32_t *x, uint32_t *y) {
    if (si->xpixel == 0 || si->ypixel == 0) {
        fault("sixel: an image with no cell size");
    }
    *x = si->x / si->xpixel + (si->x % si->xpixel != 0 ? 1U : 0U);
    *y = si->y / si->ypixel + (si->y % si->ypixel != 0 ? 1U : 0U);
}

bool sessions_sixel_scale(const struct sessions_sixel_image *si, uint32_t xpixel, uint32_t ypixel, uint32_t ox,
                          uint32_t oy, uint32_t sx, uint32_t sy, bool colours, struct sessions_sixel_image *out) {
    uint32_t cx;
    uint32_t cy;
    sessions_sixel_size_in_cells(si, &cx, &cy);
    if (ox >= cx || oy >= cy) {
        return false;
    }
    if (ox + sx >= cx) {
        sx = cx - ox;
    }
    if (oy + sy >= cy) {
        sy = cy - oy;
    }
    if (xpixel == 0) {
        xpixel = si->xpixel;
    }
    if (ypixel == 0) {
        ypixel = si->ypixel;
    }
    uint32_t pox = ox * si->xpixel;
    uint32_t poy = oy * si->ypixel;
    uint32_t psx = sx * si->xpixel;
    uint32_t psy = sy * si->ypixel;
    uint32_t tsx = sx * xpixel;
    uint32_t tsy = sy * ypixel;

    struct sessions_sixel_image new;
    sessions_sixel_init(&new, si->a);
    new.xpixel = xpixel;
    new.ypixel = ypixel;
    new.p2 = si->p2;
    new.set_ra = si->set_ra;
    new.ra_x = (si->ra_x < psx ? si->ra_x : psx) * xpixel / si->xpixel;
    new.ra_y = (si->ra_y < psy ? si->ra_y : psy) * ypixel / si->ypixel;
    new.used_colours = si->used_colours;
    for (uint32_t y = 0; y < tsy; y++) {
        uint32_t py = poy + sixel_u32((double)y * (double)psy / (double)tsy);
        for (uint32_t x = 0; x < tsx; x++) {
            uint32_t px = pox + sixel_u32((double)x * (double)psx / (double)tsx);
            (void)sixel_set_pixel(&new, x, y, sessions_sixel_get_pixel(si, px, py));
        }
    }
    if (colours && si->ncolours > 0) {
        new.colours = ALLOC(si->a, uint32_t, si->ncolours);
        memcpy(new.colours, si->colours, sixel_mul(si->ncolours, sizeof(uint32_t)));
        new.ncolours = si->ncolours;
    }
    *out = new;
    return true;
}

// One colour's run through a band (the Rust's Chunk).
struct sixel_chunk {
    uint32_t next_x;
    uint32_t next_y;
    uint32_t count;
    uint8_t pattern;
    uint8_t next_pattern;
    struct buf data;
};

// A run of one sixel (sixel_print_repeat).
static void sixel_print_repeat(struct buf *b, uint32_t count, char ch) {
    if (count == 0) {
        return;
    }
    if (count <= 3) {
        for (uint32_t i = 0; i < count; i++) {
            buf_put_byte(b, ch);
        }
        return;
    }
    buf_format(b, "!%u", count);
    buf_put_byte(b, ch);
}

// One band of six rows, into each colour's chunk (sixel_print_compress_colors).
static void sixel_compress_colours(const struct sessions_sixel_image *si, struct sixel_chunk *chunks, size_t nchunks,
                                   uint32_t y, size_t *active, size_t *nactive) {
    for (uint32_t x = 0; x < si->x; x++) {
        uint16_t colors[6] = {0};
        for (uint32_t i = 0; i < 6; i++) {
            uint16_t v = sessions_sixel_get_pixel(si, x, y + i);
            if (y + i < si->y && v != 0) {
                colors[i] = v;
                if (sixel_sub(v, 1) < nchunks) {
                    chunks[v - 1].next_pattern = (uint8_t)(chunks[v - 1].next_pattern | (1U << i));
                }
            }
        }
        for (size_t i = 0; i < 6; i++) {
            uint16_t v = colors[i];
            if (v == 0) {
                continue;
            }
            size_t c = sixel_sub(v, 1);
            if (c >= nchunks) {
                continue;
            }
            struct sixel_chunk *chunk = &chunks[c];
            if (chunk->next_x == x + 1) {
                continue;
            }
            if (chunk->next_y < y + 1) {
                chunk->next_y = y + 1;
                active[*nactive] = c;
                (*nactive)++;
            }
            uint32_t dx = x - chunk->next_x;
            if (chunk->pattern != chunk->next_pattern || dx != 0) {
                char p = (char)(uint8_t)(chunk->pattern + 0x3fU);
                sixel_print_repeat(&chunk->data, chunk->count, p);
                sixel_print_repeat(&chunk->data, dx, '?');
                chunk->pattern = chunk->next_pattern;
                chunk->count = 0;
            }
            chunk->count++;
            chunk->next_pattern = 0;
            chunk->next_x = x + 1;
        }
    }
}

// Takes c off the end of b if it ends with it.
static void sixel_unput(struct buf *b, char c) {
    if (b->len > 0 && b->ptr[sixel_sub(b->len, 1)] == c) {
        b->len--;
    }
}

bool sessions_sixel_print(const struct sessions_sixel_image *si, const struct sessions_sixel_image *map,
                          struct buf *out) {
    const uint32_t *colours = map == nullptr ? si->colours : map->colours;
    size_t ncolours = map == nullptr ? si->ncolours : map->ncolours;
    size_t used_colours = si->used_colours;
    if (used_colours == 0) {
        return false;
    }
    struct allocator *a = out->a;
    buf_reserve(out, 8192);
    buf_format(out, "\x1bP0;%uq", si->p2);
    if (si->set_ra) {
        buf_format(out, "\"1;1;%u;%u", si->ra_x, si->ra_y);
    }
    for (size_t i = 0; i < ncolours; i++) {
        uint32_t c = colours[i];
        // A register never set is left out: "#i;0;0;0;0" is no colour, and parsing refuses it,
        // so the image would be lost across the move.
        if (c == 0) {
            continue;
        }
        buf_format(out, "#%zu;%u;%u;%u;%u", i, c >> 25U, (c >> 16U) & 0x1ffU, (c >> 8U) & 0xffU, c & 0xffU);
    }
    struct sixel_chunk *chunks = ALLOC(a, struct sixel_chunk, used_colours);
    for (size_t i = 0; i < used_colours; i++) {
        chunks[i] = (struct sixel_chunk){0};
        buf_init(&chunks[i].data, a);
    }
    size_t *active = ALLOC(a, size_t, used_colours);
    for (uint32_t y = 0; y < si->y; y += 6) {
        size_t nactive = 0;
        sixel_compress_colours(si, chunks, used_colours, y, active, &nactive);
        for (size_t k = 0; k < nactive; k++) {
            size_t c = active[k];
            struct sixel_chunk *chunk = &chunks[c];
            buf_format(out, "#%zu", c);
            buf_put(out, buf_str(&chunk->data));
            sixel_print_repeat(out, chunk->count, (char)(uint8_t)(chunk->pattern + 0x3fU));
            buf_put_byte(out, '$');
            buf_clear(&chunk->data);
            chunk->next_x = 0;
            chunk->count = 0;
        }
        sixel_unput(out, '$');
        buf_put_byte(out, '-');
    }
    sixel_unput(out, '-');
    buf_put(out, STR("\x1b\\"));
    for (size_t i = 0; i < used_colours; i++) {
        buf_drop(&chunks[i].data);
    }
    ALLOC_DROP(a, chunks, used_colours);
    ALLOC_DROP(a, active, used_colours);
    return true;
}

// The VT340's registers before a program sets them, RGB 0 to 100.
static const uint8_t sixel_default_colours[16][3] = {
    {0, 0, 0},    {20, 20, 80}, {80, 13, 13}, {20, 80, 20}, {80, 20, 80}, {20, 80, 80},
    {80, 80, 20}, {53, 53, 53}, {26, 26, 26}, {33, 33, 60}, {60, 26, 26}, {33, 60, 33},
    {60, 33, 60}, {33, 60, 60}, {60, 60, 33}, {80, 80, 80},
};

static uint8_t sixel_pct(uint32_t v) {
    return (uint8_t)((v * 255 + 50) / 100);
}

// One HLS channel (sixel_hls_channel).
static uint8_t sixel_hls_channel(double m1, double m2, double hue) {
    if (hue < 0.0) {
        hue += 360.0;
    }
    if (hue >= 360.0) {
        hue -= 360.0;
    }
    double v;
    if (hue < 60.0) {
        v = m1 + (m2 - m1) * hue / 60.0;
    } else if (hue < 180.0) {
        v = m2;
    } else if (hue < 240.0) {
        v = m1 + (m2 - m1) * (240.0 - hue) / 60.0;
    } else {
        v = m1;
    }
    return (uint8_t)sixel_u32(v * 255.0 + 0.5);
}

void sessions_sixel_register_rgb(const struct sessions_sixel_image *si, uint32_t c, uint8_t rgb[3]) {
    uint32_t reg = c < si->ncolours ? si->colours[c] : 0;
    if (reg == 0) {
        const uint8_t *d = sixel_default_colours[c % 16];
        for (size_t i = 0; i < 3; i++) {
            rgb[i] = sixel_pct(d[i]);
        }
        return;
    }
    uint32_t kind = reg >> 25U;
    uint32_t c1 = (reg >> 16U) & 0x1ffU;
    uint32_t c2 = (reg >> 8U) & 0xffU;
    uint32_t c3 = reg & 0xffU;
    if (kind == 2) {
        rgb[0] = sixel_pct(c1);
        rgb[1] = sixel_pct(c2);
        rgb[2] = sixel_pct(c3);
        return;
    }
    // HLS, sixel's hue (0 blue) turned to the usual (0 red).
    double h = (double)((c1 + 240) % 360);
    double l = (double)c2 / 100.0;
    double s = (double)c3 / 100.0;
    if (s == 0.0) {
        uint8_t v = (uint8_t)sixel_u32(l * 255.0 + 0.5);
        rgb[0] = rgb[1] = rgb[2] = v;
        return;
    }
    double m2 = l <= 0.5 ? l * (1.0 + s) : l + s - l * s;
    double m1 = 2.0 * l - m2;
    rgb[0] = sixel_hls_channel(m1, m2, h + 120.0);
    rgb[1] = sixel_hls_channel(m1, m2, h);
    rgb[2] = sixel_hls_channel(m1, m2, h - 120.0);
}

struct sixel_rgb8 {
    uint8_t c[3];
};

bool sessions_sixel_to_pixels(const struct sessions_sixel_image *si, uint8_t **out, size_t *len) {
    if (si->x == 0 || si->y == 0) {
        return false;
    }
    size_t total = sixel_mul(sixel_mul(si->x, si->y), 4);
    uint8_t *pixels = ALLOC_ZEROED(si->a, uint8_t, total);
    size_t n = si->ncolours;
    if (n < si->used_colours) {
        n = si->used_colours;
    }
    if (n < 16) {
        n = 16;
    }
    struct sixel_rgb8 *rgb = ALLOC(si->a, struct sixel_rgb8, n);
    for (size_t c = 0; c < n; c++) {
        sessions_sixel_register_rgb(si, (uint32_t)c, rgb[c].c);
    }
    for (size_t y = 0; y < si->y; y++) {
        const struct sessions_sixel_line *sl = &si->lines[y];
        for (size_t x = 0; x < sl->len && x < si->x; x++) {
            uint16_t c = sl->data[x];
            if (c == 0) {
                continue;
            }
            size_t p = sixel_mul(sixel_add(sixel_mul(y, si->x), x), 4);
            size_t r = sixel_sub(c, 1);
            if (r < n) {
                for (size_t j = 0; j < 3; j++) {
                    pixels[sixel_add(p, j)] = rgb[r].c[j];
                }
            }
            pixels[sixel_add(p, 3)] = 255;
        }
    }
    ALLOC_DROP(si->a, rgb, n);
    *out = pixels;
    *len = total;
    return true;
}

// A colour as a register holds it: RGB, each 0 to 100 (sixel_rgb).
static uint32_t sixel_rgb(uint32_t r, uint32_t g, uint32_t b) {
    return (2U << 25U) | (((r * 100 + 127) / 255) << 16U) | (((g * 100 + 127) / 255) << 8U) | ((b * 100 + 127) / 255);
}

#define SIXEL_BITS 5U
#define SIXEL_BINS ((size_t)1 << (3 * SIXEL_BITS))
#define SIXEL_PALETTE 256

static size_t sixel_bin_of(const uint8_t *pixels, size_t o) {
    uint32_t shift = 8 - SIXEL_BITS;
    uint32_t r = (uint32_t)pixels[o] >> shift;
    uint32_t g = (uint32_t)pixels[sixel_add(o, 1)] >> shift;
    uint32_t b = (uint32_t)pixels[sixel_add(o, 2)] >> shift;
    return (size_t)((r << (2 * SIXEL_BITS)) | (g << SIXEL_BITS) | b);
}

// Where pixel x,y starts.
static size_t sixel_pixel_at(uint32_t w, uint32_t bpp, uint32_t x, uint32_t y) {
    return sixel_mul(sixel_add(sixel_mul(y, w), x), bpp);
}

// A palette entry: its pixels' average.
struct sixel_mean {
    uint32_t c[3];
};

struct sixel_bin {
    size_t bin;
    uint64_t count;
};

// The fullest first, then by bin.
static int sixel_bin_order(const void *pa, const void *pb) {
    const struct sixel_bin *a = pa;
    const struct sixel_bin *b = pb;
    if (a->count != b->count) {
        return a->count > b->count ? -1 : 1;
    }
    return a->bin < b->bin ? -1 : a->bin > b->bin ? 1 : 0;
}

bool sessions_sixel_from_pixels(struct allocator *a, const uint8_t *pixels, size_t len, uint32_t w, uint32_t h,
                                uint32_t bpp, uint32_t xpixel, uint32_t ypixel, struct sessions_sixel_image *out) {
    if (w == 0 || h == 0 || w > SESSIONS_SIXEL_WIDTH_LIMIT || h > SESSIONS_SIXEL_HEIGHT_LIMIT ||
        (bpp != 3 && bpp != 4) || xpixel == 0 || ypixel == 0 || len < sixel_mul(sixel_mul(w, h), bpp)) {
        return false;
    }
    uint64_t *count = ALLOC_ZEROED(a, uint64_t, SIXEL_BINS);
    uint64_t *sum = ALLOC_ZEROED(a, uint64_t, SIXEL_BINS * 3);
    for (uint32_t y = 0; y < h; y++) {
        for (uint32_t x = 0; x < w; x++) {
            size_t o = sixel_pixel_at(w, bpp, x, y);
            if (bpp == 4 && pixels[sixel_add(o, 3)] < 128) {
                continue;
            }
            size_t bin = sixel_bin_of(pixels, o);
            count[bin]++;
            for (size_t j = 0; j < 3; j++) {
                sum[sixel_add(sixel_mul(bin, 3), j)] += pixels[sixel_add(o, j)];
            }
        }
    }
    size_t used = 0;
    for (size_t i = 0; i < SIXEL_BINS; i++) {
        if (count[i] != 0) {
            used++;
        }
    }
    struct sixel_bin *order = ALLOC(a, struct sixel_bin, used == 0 ? 1 : used);
    size_t k = 0;
    for (size_t i = 0; i < SIXEL_BINS; i++) {
        if (count[i] != 0) {
            order[k] = (struct sixel_bin){.bin = i, .count = count[i]};
            k++;
        }
    }
    qsort(order, used, sizeof order[0], sixel_bin_order);
    size_t n = used < SIXEL_PALETTE ? used : SIXEL_PALETTE;

    struct sessions_sixel_image si;
    sessions_sixel_init(&si, a);
    si.xpixel = xpixel;
    si.ypixel = ypixel;
    si.p2 = 1;
    si.set_ra = true;
    si.ra_x = w;
    si.ra_y = h;
    size_t nc = n == 0 ? 1 : n;
    si.used_colours = (uint32_t)nc;
    si.colours = ALLOC_ZEROED(a, uint32_t, nc);
    si.ncolours = nc;

    uint32_t *map = ALLOC_ZEROED(a, uint32_t, SIXEL_BINS);
    struct sixel_mean *pal = ALLOC(a, struct sixel_mean, n == 0 ? 1 : n);
    for (size_t i = 0; i < n; i++) {
        size_t bin = order[i].bin;
        for (size_t j = 0; j < 3; j++) {
            pal[i].c[j] = (uint32_t)(sum[sixel_add(sixel_mul(bin, 3), j)] / count[bin]);
        }
        si.colours[i] = sixel_rgb(pal[i].c[0], pal[i].c[1], pal[i].c[2]);
        map[bin] = (uint32_t)sixel_add(i, 1);
    }
    for (size_t bin = 0; bin < SIXEL_BINS; bin++) {
        if (count[bin] == 0 || map[bin] != 0) {
            continue;
        }
        int64_t mean[3];
        for (size_t j = 0; j < 3; j++) {
            mean[j] = (int64_t)(sum[sixel_add(sixel_mul(bin, 3), j)] / count[bin]);
        }
        size_t best = 0;
        uint64_t bestd = UINT64_MAX;
        for (size_t i = 0; i < n; i++) {
            int64_t dr = mean[0] - (int64_t)pal[i].c[0];
            int64_t dg = mean[1] - (int64_t)pal[i].c[1];
            int64_t db = mean[2] - (int64_t)pal[i].c[2];
            uint64_t d = (uint64_t)(dr * dr + dg * dg + db * db);
            if (d < bestd) {
                bestd = d;
                best = i;
            }
        }
        map[bin] = (uint32_t)sixel_add(best, 1);
    }

    si.x = w;
    si.y = h;
    si.lines = ALLOC(a, struct sessions_sixel_line, h);
    for (uint32_t y = 0; y < h; y++) {
        uint16_t *data = ALLOC(a, uint16_t, w);
        for (uint32_t x = 0; x < w; x++) {
            size_t o = sixel_pixel_at(w, bpp, x, y);
            if (bpp == 4 && pixels[sixel_add(o, 3)] < 128) {
                data[x] = 0;
            } else {
                data[x] = (uint16_t)map[sixel_bin_of(pixels, o)];
            }
        }
        si.lines[y] = (struct sessions_sixel_line){.data = data, .len = w};
    }
    ALLOC_DROP(a, count, SIXEL_BINS);
    ALLOC_DROP(a, sum, SIXEL_BINS * 3);
    ALLOC_DROP(a, order, used == 0 ? 1 : used);
    ALLOC_DROP(a, map, SIXEL_BINS);
    ALLOC_DROP(a, pal, n == 0 ? 1 : n);
    *out = si;
    return true;
}
