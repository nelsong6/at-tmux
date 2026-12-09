// The grid: lines of cells with history, the extended-cell table, reflow, the text and escape
// sequences of a run of cells, and the grid's record for the move.
//
// From tmux's grid.c:
// Copyright (c) 2008 Nicholas Marriott <nicholas.marriott@gmail.com>
// ISC licence: see COPYING.
#include "sessions/grid.h"

#include "sessions/colour.h"
#include "sessions/hyperlinks.h"
#include "sessions/image_placeholder.h"
#include "sessions/wire.h"

#include "platform.h"

#include <stdckdint.h>
#include <string.h>

const struct sessions_grid_cell sessions_grid_default_cell = {
    .data = {.data = {' '}, .have = 0, .size = 1, .width = 1}, .fg = 8, .bg = 8, .us = 8};
const struct sessions_grid_cell sessions_grid_padding_cell = {.data = {.data = {'!'}, .have = 0, .size = 0, .width = 0},
                                                              .flags = SESSIONS_GRID_FLAG_PADDING,
                                                              .fg = 8,
                                                              .bg = 8,
                                                              .us = 8};
const struct sessions_grid_cell sessions_grid_cleared_cell = {.data = {.data = {' '}, .have = 0, .size = 1, .width = 1},
                                                              .flags = SESSIONS_GRID_FLAG_CLEARED,
                                                              .fg = 8,
                                                              .bg = 8,
                                                              .us = 8};

static const struct sessions_grid_cell_entry grid_cleared_entry = {{0, 8, 8, ' '}, SESSIONS_GRID_FLAG_CLEARED};

// A cell entry as the C build of this OS lays it out in the hand-over (sizeof struct
// grid_cell_entry): its four bytes and flags, five where __packed packs it (gcc, clang), eight on
// Windows, where MSVC ignores __packed and pads it to the union's alignment. The live C release
// writes it so, and the move reads what it wrote (ORD-45, v5 bridge).
#ifdef _WIN32
#define GRID_ENTRY_BYTES 8
#else
#define GRID_ENTRY_BYTES 5
#endif

bool sessions_grid_cells_look_equal(const struct sessions_grid_cell *a, const struct sessions_grid_cell *b) {
    return a->fg == b->fg && a->bg == b->bg && a->attr == b->attr &&
           (a->flags & ~SESSIONS_GRID_FLAG_CLEARED) == (b->flags & ~SESSIONS_GRID_FLAG_CLEARED) && a->link == b->link;
}

bool sessions_grid_cells_equal(const struct sessions_grid_cell *a, const struct sessions_grid_cell *b) {
    return sessions_grid_cells_look_equal(a, b) && a->data.width == b->data.width && a->data.size == b->data.size &&
           str_eq(sessions_utf8_bytes(&a->data), sessions_utf8_bytes(&b->data));
}

void sessions_grid_set_tab(struct sessions_grid_cell *gc, uint32_t width) {
    memset(gc->data.data, 0, sizeof gc->data.data);
    gc->flags |= SESSIONS_GRID_FLAG_TAB;
    gc->flags &= ~SESSIONS_GRID_FLAG_PADDING;
    uint8_t w = (uint8_t)width;
    gc->data.width = w;
    gc->data.size = w;
    gc->data.have = w;
    memset(gc->data.data, ' ', w < SESSIONS_UTF8_SIZE ? w : SESSIONS_UTF8_SIZE);
}

static uint32_t grid_entry_offset(const struct sessions_grid_cell_entry *gce) {
    return (uint32_t)gce->data[0] | (uint32_t)gce->data[1] << 8 | (uint32_t)gce->data[2] << 16 |
           (uint32_t)gce->data[3] << 24;
}

static void grid_entry_set_offset(struct sessions_grid_cell_entry *gce, uint32_t o) {
    for (unsigned i = 0; i < 4; i++) {
        gce->data[i] = (uint8_t)(o >> (8 * i));
    }
}

// The time a line went into the history (tmux's current_time).
static int64_t grid_now(void) {
    return platform_unix_ms() / 1000;
}

// --- Lines --------------------------------------------------------------------------------------

static void grid_line_free(struct allocator *a, struct sessions_grid_line *gl) {
    ALLOC_DROP(a, gl->celldata, gl->cellsize);
    ALLOC_DROP(a, gl->extddata, gl->extdsize);
    *gl = (struct sessions_grid_line){0};
}

// Gives a line n cells, new ones zeroed.
static void grid_line_resize_cells(struct allocator *a, struct sessions_grid_line *gl, uint32_t n) {
    if (n == gl->cellsize) {
        return;
    }
    if (n == 0) {
        ALLOC_DROP(a, gl->celldata, gl->cellsize);
        gl->celldata = nullptr;
    } else if (gl->celldata == nullptr) {
        gl->celldata = ALLOC_ZEROED(a, struct sessions_grid_cell_entry, n);
    } else {
        gl->celldata = ALLOC_RESIZE(a, gl->celldata, gl->cellsize, n);
        if (n > gl->cellsize) {
            memset(&gl->celldata[gl->cellsize], 0, (n - gl->cellsize) * sizeof gl->celldata[0]);
        }
    }
    gl->cellsize = n;
}

static struct sessions_grid_line grid_line_dup(struct allocator *a, const struct sessions_grid_line *from) {
    struct sessions_grid_line gl = *from;
    gl.celldata = nullptr;
    gl.extddata = nullptr;
    if (from->celldata != nullptr) {
        gl.celldata = ALLOC(a, struct sessions_grid_cell_entry, from->cellsize);
        memcpy(gl.celldata, from->celldata, from->cellsize * sizeof gl.celldata[0]);
    }
    if (from->extddata != nullptr) {
        gl.extddata = ALLOC(a, struct sessions_grid_extd_entry, from->extdsize);
        memcpy(gl.extddata, from->extddata, from->extdsize * sizeof gl.extddata[0]);
    }
    return gl;
}

// Stores a cell in its compact form (grid_store_cell).
static void grid_store_cell(struct sessions_grid_line *gl, uint32_t px, const struct sessions_grid_cell *gc,
                            uint8_t c) {
    struct sessions_grid_cell_entry *gce = &gl->celldata[px];
    gce->flags = gc->flags & ~SESSIONS_GRID_FLAG_CLEARED;
    gce->data[1] = (uint8_t)(gc->fg & 0xff);
    if (gc->fg & SESSIONS_COLOUR_FLAG_256) {
        gce->flags |= SESSIONS_GRID_FLAG_FG256;
    }
    gce->data[2] = (uint8_t)(gc->bg & 0xff);
    if (gc->bg & SESSIONS_COLOUR_FLAG_256) {
        gce->flags |= SESSIONS_GRID_FLAG_BG256;
    }
    gce->data[0] = (uint8_t)gc->attr;
    gce->data[3] = c;
}

// Whether a cell must be extended (grid_need_extended_cell).
static bool grid_need_extended_cell(const struct sessions_grid_line *gl, uint32_t px,
                                    const struct sessions_grid_cell *gc) {
    return (gl->celldata[px].flags & SESSIONS_GRID_FLAG_EXTENDED) || gc->attr > 0xff || gc->data.size > 1 ||
           gc->data.width > 1 || (gc->fg & SESSIONS_COLOUR_FLAG_RGB) || (gc->bg & SESSIONS_COLOUR_FLAG_RGB) ||
           gc->us != 8 || gc->link != 0 || (gc->flags & SESSIONS_GRID_FLAG_TAB);
}

// Gives a cell a new extended entry (grid_get_extended_cell).
static void grid_get_extended_cell(struct allocator *a, struct sessions_grid_line *gl, uint32_t px, uint8_t flags) {
    uint32_t at = gl->extdsize + 1;
    gl->extddata = gl->extddata == nullptr ? ALLOC(a, struct sessions_grid_extd_entry, at)
                                           : ALLOC_RESIZE(a, gl->extddata, gl->extdsize, at);
    gl->extddata[at - 1] = (struct sessions_grid_extd_entry){0};
    gl->extdsize = at;
    struct sessions_grid_cell_entry *gce = &gl->celldata[px];
    grid_entry_set_offset(gce, at - 1);
    gce->flags = flags | SESSIONS_GRID_FLAG_EXTENDED;
}

// Stores a cell as extended (grid_extended_cell).
static struct sessions_grid_extd_entry *grid_extended_cell(struct allocator *a, struct sessions_grid_line *gl,
                                                           uint32_t px, const struct sessions_grid_cell *gc) {
    uint8_t flags = gc->flags & ~SESSIONS_GRID_FLAG_CLEARED;
    if (!(gl->celldata[px].flags & SESSIONS_GRID_FLAG_EXTENDED)) {
        grid_get_extended_cell(a, gl, px, flags);
    } else if (grid_entry_offset(&gl->celldata[px]) >= gl->extdsize) {
        fault("grid: offset too big");
    }
    gl->flags |= SESSIONS_GRID_LINE_EXTENDED;

    sessions_utf8_char uc;
    if (gc->flags & SESSIONS_GRID_FLAG_TAB) {
        uc = gc->data.width;
    } else {
        // A character that can't be kept stores its stand-in.
        (void)sessions_utf8_from_data(&gc->data, &uc);
    }
    struct sessions_grid_extd_entry *gee = &gl->extddata[grid_entry_offset(&gl->celldata[px])];
    gee->data = uc;
    gee->attr = gc->attr;
    gee->flags = flags;
    gee->fg = gc->fg;
    gee->bg = gc->bg;
    gee->us = gc->us;
    gee->link = gc->link;
    return gee;
}

// Frees the extended entries no cell names (grid_compact_line).
static void grid_compact_line(struct allocator *a, struct sessions_grid_line *gl) {
    if (gl->extdsize == 0) {
        return;
    }
    uint32_t count = 0;
    for (uint32_t px = 0; px < gl->cellsize; px++) {
        if (gl->celldata[px].flags & SESSIONS_GRID_FLAG_EXTENDED) {
            count++;
        }
    }
    if (count == 0) {
        ALLOC_DROP(a, gl->extddata, gl->extdsize);
        gl->extddata = nullptr;
        gl->extdsize = 0;
        return;
    }
    struct sessions_grid_extd_entry *new = ALLOC(a, struct sessions_grid_extd_entry, count);
    uint32_t at = 0;
    for (uint32_t px = 0; px < gl->cellsize; px++) {
        struct sessions_grid_cell_entry *gce = &gl->celldata[px];
        if (gce->flags & SESSIONS_GRID_FLAG_EXTENDED) {
            new[at] = gl->extddata[grid_entry_offset(gce)];
            grid_entry_set_offset(gce, at);
            at++;
        }
    }
    ALLOC_DROP(a, gl->extddata, gl->extdsize);
    gl->extddata = new;
    gl->extdsize = count;
}

// Clears a cell to the default, with a background (grid_clear_cell).
static void grid_clear_cell(struct allocator *a, struct sessions_grid_line *gl, uint32_t px, int32_t bg) {
    uint32_t old_offset = grid_entry_offset(&gl->celldata[px]);
    bool had_extd = gl->celldata[px].flags & SESSIONS_GRID_FLAG_EXTENDED;
    gl->celldata[px] = grid_cleared_entry;
    if (bg == 8) {
        return;
    }
    if (bg & SESSIONS_COLOUR_FLAG_RGB) {
        if (had_extd && old_offset < gl->extdsize) {
            gl->celldata[px].flags |= SESSIONS_GRID_FLAG_EXTENDED;
            grid_entry_set_offset(&gl->celldata[px], old_offset);
        } else {
            grid_get_extended_cell(a, gl, px, gl->celldata[px].flags);
        }
        grid_extended_cell(a, gl, px, &sessions_grid_cleared_cell)->bg = bg;
    } else {
        if (bg & SESSIONS_COLOUR_FLAG_256) {
            gl->celldata[px].flags |= SESSIONS_GRID_FLAG_BG256;
        }
        gl->celldata[px].data[2] = (uint8_t)bg;
    }
}

void sessions_grid_line_get_cell(const struct sessions_grid_line *gl, uint32_t px, struct sessions_grid_cell *gc) {
    const struct sessions_grid_cell_entry *gce = &gl->celldata[px];
    if (gce->flags & SESSIONS_GRID_FLAG_EXTENDED) {
        uint32_t offset = grid_entry_offset(gce);
        if (offset >= gl->extdsize) {
            *gc = sessions_grid_default_cell;
            return;
        }
        const struct sessions_grid_extd_entry *gee = &gl->extddata[offset];
        *gc = (struct sessions_grid_cell){
            .attr = gee->attr, .flags = gee->flags, .fg = gee->fg, .bg = gee->bg, .us = gee->us, .link = gee->link};
        if (gc->flags & SESSIONS_GRID_FLAG_TAB) {
            sessions_grid_set_tab(gc, gee->data);
        } else {
            gc->data = sessions_utf8_to_data(gee->data);
        }
        return;
    }
    *gc = (struct sessions_grid_cell){
        .data = sessions_utf8_one(gce->data[3]),
        .attr = gce->data[0],
        .flags = gce->flags & ~(SESSIONS_GRID_FLAG_FG256 | SESSIONS_GRID_FLAG_BG256),
        .fg = gce->data[1],
        .bg = gce->data[2],
        .us = 8,
    };
    if (gce->flags & SESSIONS_GRID_FLAG_FG256) {
        gc->fg |= SESSIONS_COLOUR_FLAG_256;
    }
    if (gce->flags & SESSIONS_GRID_FLAG_BG256) {
        gc->bg |= SESSIONS_COLOUR_FLAG_256;
    }
}

// Marks it dead, holding nothing (grid_reflow_dead).
static void grid_line_make_dead(struct allocator *a, struct sessions_grid_line *gl) {
    grid_line_free(a, gl);
    gl->flags = SESSIONS_GRID_LINE_DEAD;
}

// --- The grid's lines ---------------------------------------------------------------------------

void sessions_grid_init(struct sessions_grid *gd, struct allocator *a, uint32_t sx, uint32_t sy, uint32_t hlimit) {
    *gd = (struct sessions_grid){
        .a = a,
        .flags = hlimit != 0 ? SESSIONS_GRID_HISTORY : 0,
        .sx = sx,
        .sy = sy,
        .hlimit = hlimit,
        .linedata = ALLOC_ZEROED(a, struct sessions_grid_line, sy),
        .lines = sy,
    };
}

void sessions_grid_drop(struct sessions_grid *gd) {
    for (uint32_t i = 0; i < gd->lines; i++) {
        grid_line_free(gd->a, &gd->linedata[i]);
    }
    ALLOC_DROP(gd->a, gd->linedata, gd->lines);
    gd->linedata = nullptr;
    gd->lines = 0;
}

// Makes room for n lines at at, empty, moving those from at down.
static void grid_open_lines(struct sessions_grid *gd, uint32_t at, uint32_t n) {
    if (n == 0) {
        return;
    }
    gd->linedata = ALLOC_RESIZE(gd->a, gd->linedata, gd->lines, gd->lines + n);
    memmove(&gd->linedata[at + n], &gd->linedata[at], (gd->lines - at) * sizeof gd->linedata[0]);
    memset(&gd->linedata[at], 0, n * sizeof gd->linedata[0]);
    gd->lines += n;
}

// Closes up n lines at at, which hold nothing or have been taken.
static void grid_close_lines(struct sessions_grid *gd, uint32_t at, uint32_t n) {
    if (n == 0) {
        return;
    }
    memmove(&gd->linedata[at], &gd->linedata[at + n], (gd->lines - at - n) * sizeof gd->linedata[0]);
    gd->linedata = ALLOC_RESIZE(gd->a, gd->linedata, gd->lines, gd->lines - n);
    gd->lines -= n;
}

// Frees n lines at at and closes them up (Vec::drain).
static void grid_free_lines(struct sessions_grid *gd, uint32_t at, uint32_t n) {
    for (uint32_t i = at; i < at + n; i++) {
        grid_line_free(gd->a, &gd->linedata[i]);
    }
    grid_close_lines(gd, at, n);
}

struct sessions_grid_line *sessions_grid_get_line(struct sessions_grid *gd, uint32_t line) {
    if (line >= gd->lines) {
        fault("grid: line %u of %u", line, gd->lines);
    }
    return &gd->linedata[line];
}

void sessions_grid_adjust_lines(struct sessions_grid *gd, uint32_t lines) {
    if (lines < gd->lines) {
        grid_free_lines(gd, lines, gd->lines - lines);
    } else {
        grid_open_lines(gd, gd->lines, lines - gd->lines);
    }
}

static bool grid_check_y(const struct sessions_grid *gd, uint32_t py) {
    return py < gd->hsize + gd->sy;
}

bool sessions_grid_differs(const struct sessions_grid *a, const struct sessions_grid *b) {
    if (a->sx != b->sx || a->sy != b->sy) {
        return true;
    }
    for (uint32_t yy = 0; yy < a->sy; yy++) {
        const struct sessions_grid_line *la = &a->linedata[yy];
        const struct sessions_grid_line *lb = &b->linedata[yy];
        if (la->cellsize != lb->cellsize) {
            return true;
        }
        for (uint32_t xx = 0; xx < la->cellsize; xx++) {
            struct sessions_grid_cell ga;
            struct sessions_grid_cell gb;
            sessions_grid_get_cell(a, xx, yy, &ga);
            sessions_grid_get_cell(b, xx, yy, &gb);
            if (!sessions_grid_cells_equal(&ga, &gb)) {
                return true;
            }
        }
    }
    return false;
}

void sessions_grid_collect_history(struct sessions_grid *gd, bool all) {
    if (gd->hsize == 0 || gd->hsize < gd->hlimit) {
        return;
    }
    uint32_t ny = all ? gd->hsize - gd->hlimit : gd->hlimit / 10;
    if (ny < 1) {
        ny = 1;
    }
    if (ny > gd->hsize) {
        ny = gd->hsize;
    }
    grid_free_lines(gd, 0, ny);
    gd->hsize -= ny;
    if (gd->hscrolled > gd->hsize) {
        gd->hscrolled = gd->hsize;
    }
}

void sessions_grid_remove_history(struct sessions_grid *gd, uint32_t ny) {
    if (ny > gd->hsize) {
        return;
    }
    grid_free_lines(gd, gd->lines - ny, ny);
    gd->hsize -= ny;
}

void sessions_grid_scroll_history(struct sessions_grid *gd, int32_t bg) {
    uint32_t yy = gd->hsize + gd->sy;
    grid_open_lines(gd, gd->lines, 1);
    sessions_grid_empty_line(gd, yy, bg);
    gd->hscrolled++;
    grid_compact_line(gd->a, &gd->linedata[gd->hsize]);
    gd->linedata[gd->hsize].time = grid_now();
    gd->hsize++;
}

void sessions_grid_clear_history(struct sessions_grid *gd) {
    grid_free_lines(gd, 0, gd->hsize);
    gd->hscrolled = 0;
    gd->hsize = 0;
    if (gd->lines > gd->sy) {
        grid_free_lines(gd, gd->sy, gd->lines - gd->sy);
    }
}

void sessions_grid_scroll_history_region(struct sessions_grid *gd, uint32_t upper, uint32_t lower, int32_t bg) {
    struct sessions_grid_line line = gd->linedata[upper];
    grid_close_lines(gd, upper, 1);
    line.time = grid_now();
    grid_open_lines(gd, lower, 1);
    grid_open_lines(gd, gd->hsize, 1);
    gd->linedata[gd->hsize] = line;
    sessions_grid_empty_line(gd, lower + 1, bg);
    gd->hscrolled++;
    gd->hsize++;
}

// Makes a line hold at least sx cells, growing it in steps (grid_expand_line).
static void grid_expand_line(struct sessions_grid *gd, uint32_t py, uint32_t sx, int32_t bg) {
    uint32_t gsx = gd->sx;
    struct sessions_grid_line *gl = &gd->linedata[py];
    if (sx <= gl->cellsize) {
        return;
    }
    if (sx < gsx / 4) {
        sx = gsx / 4;
    } else if (sx < gsx / 2) {
        sx = gsx / 2;
    } else if (gsx > sx) {
        sx = gsx;
    }
    uint32_t from = gl->cellsize;
    grid_line_resize_cells(gd->a, gl, sx);
    for (uint32_t xx = from; xx < sx; xx++) {
        grid_clear_cell(gd->a, gl, xx, bg);
    }
}

void sessions_grid_empty_line(struct sessions_grid *gd, uint32_t py, int32_t bg) {
    grid_line_free(gd->a, &gd->linedata[py]);
    if (!SESSIONS_COLOUR_DEFAULT(bg)) {
        grid_expand_line(gd, py, gd->sx, bg);
    }
}

const struct sessions_grid_line *sessions_grid_peek_line(const struct sessions_grid *gd, uint32_t py) {
    return grid_check_y(gd, py) ? &gd->linedata[py] : nullptr;
}

void sessions_grid_get_cell(const struct sessions_grid *gd, uint32_t px, uint32_t py, struct sessions_grid_cell *gc) {
    if (!grid_check_y(gd, py) || px >= gd->linedata[py].cellsize) {
        *gc = sessions_grid_default_cell;
        return;
    }
    sessions_grid_line_get_cell(&gd->linedata[py], px, gc);
}

void sessions_grid_set_cell(struct sessions_grid *gd, uint32_t px, uint32_t py, const struct sessions_grid_cell *gc) {
    if (!grid_check_y(gd, py)) {
        return;
    }
    grid_expand_line(gd, py, px + 1, 8);
    struct sessions_grid_line *gl = &gd->linedata[py];
    if (px + 1 > gl->cellused) {
        gl->cellused = px + 1;
    }
    if (grid_need_extended_cell(gl, px, gc)) {
        grid_extended_cell(gd->a, gl, px, gc);
    } else {
        grid_store_cell(gl, px, gc, gc->data.data[0]);
    }
}

void sessions_grid_set_padding(struct sessions_grid *gd, uint32_t px, uint32_t py) {
    sessions_grid_set_cell(gd, px, py, &sessions_grid_padding_cell);
}

void sessions_grid_set_cells(struct sessions_grid *gd, uint32_t px, uint32_t py, const struct sessions_grid_cell *gc,
                             str s) {
    if (!grid_check_y(gd, py)) {
        return;
    }
    uint32_t slen = (uint32_t)s.len;
    grid_expand_line(gd, py, px + slen, 8);
    struct sessions_grid_line *gl = &gd->linedata[py];
    if (px + slen > gl->cellused) {
        gl->cellused = px + slen;
    }
    for (uint32_t i = 0; i < slen; i++) {
        uint32_t p = px + i;
        uint8_t ch = (uint8_t)s.ptr[i];
        if (grid_need_extended_cell(gl, p, gc)) {
            grid_extended_cell(gd->a, gl, p, gc)->data = SESSIONS_UTF8_BUILD_ONE(ch);
        } else {
            grid_store_cell(gl, p, gc, ch);
        }
    }
}

void sessions_grid_clear(struct sessions_grid *gd, uint32_t px, uint32_t py, uint32_t nx, uint32_t ny, int32_t bg) {
    if (nx == 0 || ny == 0) {
        return;
    }
    if (px == 0 && nx == gd->sx) {
        sessions_grid_clear_lines(gd, py, ny, bg);
        return;
    }
    if (!grid_check_y(gd, py) || !grid_check_y(gd, py + ny - 1)) {
        return;
    }
    for (uint32_t yy = py; yy < py + ny; yy++) {
        uint32_t cellsize = gd->linedata[yy].cellsize;
        uint32_t sx = gd->sx < cellsize ? gd->sx : cellsize;
        uint32_t ox = nx;
        if (SESSIONS_COLOUR_DEFAULT(bg)) {
            if (px > sx) {
                continue;
            }
            if (px + nx > sx) {
                ox = sx - px;
            }
        }
        grid_expand_line(gd, yy, px + ox, 8);
        for (uint32_t xx = px; xx < px + ox; xx++) {
            grid_clear_cell(gd->a, &gd->linedata[yy], xx, bg);
        }
    }
}

void sessions_grid_clear_lines(struct sessions_grid *gd, uint32_t py, uint32_t ny, int32_t bg) {
    if (ny == 0 || !grid_check_y(gd, py) || !grid_check_y(gd, py + ny - 1)) {
        return;
    }
    for (uint32_t yy = py; yy < py + ny; yy++) {
        sessions_grid_empty_line(gd, yy, bg);
    }
    if (py != 0) {
        gd->linedata[py - 1].flags &= ~SESSIONS_GRID_LINE_WRAPPED;
    }
}

void sessions_grid_move_lines(struct sessions_grid *gd, uint32_t dy, uint32_t py, uint32_t ny, int32_t bg) {
    if (ny == 0 || py == dy) {
        return;
    }
    if (!grid_check_y(gd, py) || !grid_check_y(gd, py + ny - 1) || !grid_check_y(gd, dy) ||
        !grid_check_y(gd, dy + ny - 1)) {
        return;
    }
    if (dy != 0) {
        gd->linedata[dy - 1].flags &= ~SESSIONS_GRID_LINE_WRAPPED;
    }
    struct sessions_grid_line *moved = ALLOC(gd->a, struct sessions_grid_line, ny);
    for (uint32_t i = 0; i < ny; i++) {
        moved[i] = gd->linedata[py + i];
        gd->linedata[py + i] = (struct sessions_grid_line){0};
    }
    for (uint32_t i = 0; i < ny; i++) {
        grid_line_free(gd->a, &gd->linedata[dy + i]);
        gd->linedata[dy + i] = moved[i];
    }
    ALLOC_DROP(gd->a, moved, ny);
    for (uint32_t yy = py; yy < py + ny; yy++) {
        if (yy < dy || yy >= dy + ny) {
            sessions_grid_empty_line(gd, yy, bg);
        }
    }
    if (py != 0 && (py < dy || py >= dy + ny)) {
        gd->linedata[py - 1].flags &= ~SESSIONS_GRID_LINE_WRAPPED;
    }
}

void sessions_grid_move_cells(struct sessions_grid *gd, uint32_t dx, uint32_t px, uint32_t py, uint32_t nx,
                              int32_t bg) {
    if (nx == 0 || px == dx || !grid_check_y(gd, py)) {
        return;
    }
    grid_expand_line(gd, py, px + nx, 8);
    grid_expand_line(gd, py, dx + nx, 8);
    struct sessions_grid_line *gl = &gd->linedata[py];
    memmove(&gl->celldata[dx], &gl->celldata[px], nx * sizeof gl->celldata[0]);
    if (dx + nx > gl->cellused) {
        gl->cellused = dx + nx;
    }
    for (uint32_t xx = px; xx < px + nx; xx++) {
        if (xx >= dx && xx < dx + nx) {
            continue;
        }
        grid_clear_cell(gd->a, gl, xx, bg);
    }
}

// --- Text and escape sequences ------------------------------------------------------------------

// A colour's SGR parameters, as the foreground, background or underscore (base 30/40/50), into
// values (at most 5); how many.
static size_t grid_colour_codes(int32_t c, int32_t base, int32_t values[5]) {
    if (c & SESSIONS_COLOUR_FLAG_256) {
        values[0] = base + 8;
        values[1] = 5;
        values[2] = c & 0xff;
        return 3;
    }
    if (c & SESSIONS_COLOUR_FLAG_RGB) {
        uint8_t r;
        uint8_t g;
        uint8_t b;
        sessions_colour_split_rgb(c, &r, &g, &b);
        values[0] = base + 8;
        values[1] = 2;
        values[2] = r;
        values[3] = g;
        values[4] = b;
        return 5;
    }
    if (base == 50) {
        return 0;
    }
    if (c >= 0 && c <= 7) {
        values[0] = c + base;
        return 1;
    }
    if (c == 8) {
        values[0] = base + 9;
        return 1;
    }
    if (c >= 90 && c <= 97) {
        values[0] = base == 30 ? c : c + 10;
        return 1;
    }
    return 0;
}

static void grid_escape(struct buf *b, int flags) {
    if (flags & SESSIONS_GRID_STRING_ESCAPE_SEQUENCES) {
        buf_put(b, STR("\\033"));
    } else {
        buf_put_byte(b, 0x1b);
    }
}

// Adds a colour's SGR if it changed (grid_string_cells_add_code).
static void grid_add_code(struct buf *b, const int32_t *s, size_t slen, const int32_t *newc, size_t nlen,
                          const int32_t *oldc, size_t olen, int flags) {
    bool reset = slen != 0 && s[0] == 0;
    if (nlen == 0) {
        return;
    }
    if (!reset && nlen == olen && memcmp(newc, oldc, nlen * sizeof newc[0]) == 0) {
        return;
    }
    if (reset && (newc[0] == 49 || newc[0] == 39)) {
        return;
    }
    grid_escape(b, flags);
    buf_put_byte(b, '[');
    for (size_t i = 0; i < nlen; i++) {
        buf_format(b, i == 0 ? "%d" : ";%d", (int)newc[i]);
    }
    buf_put_byte(b, 'm');
}

// Adds an OSC 8 hyperlink, unless too long (grid_string_cells_add_hyperlink).
static bool grid_add_hyperlink(struct buf *b, str id, str uri, int flags) {
    if (uri.len + id.len + 17 >= 8192) {
        return false;
    }
    grid_escape(b, flags);
    buf_put(b, STR("]8;"));
    if (id.len != 0) {
        buf_put(b, STR("id="));
        buf_put(b, id);
        buf_put_byte(b, ';');
    } else {
        buf_put_byte(b, ';');
    }
    buf_put(b, uri);
    if (flags & SESSIONS_GRID_STRING_ESCAPE_SEQUENCES) {
        buf_put(b, STR("\\033\\\\"));
    } else {
        buf_put(b, STR("\x1b\\"));
    }
    return true;
}

// The escape sequences that take the style from lastgc to gc (grid_string_cells_code).
static void grid_string_cells_code(const struct sessions_grid_cell *lastgc, const struct sessions_grid_cell *gc,
                                   struct buf *b, int flags, const struct sessions_hyperlinks *hl, bool *has_link) {
    static const struct {
        uint16_t mask;
        int32_t code;
    } attrs[] = {
        {SESSIONS_ATTR_BRIGHT, 1},
        {SESSIONS_ATTR_DIM, 2},
        {SESSIONS_ATTR_ITALICS, 3},
        {SESSIONS_ATTR_UNDERSCORE, 4},
        {SESSIONS_ATTR_BLINK, 5},
        {SESSIONS_ATTR_REVERSE, 7},
        {SESSIONS_ATTR_HIDDEN, 8},
        {SESSIONS_ATTR_STRIKETHROUGH, 9},
        {SESSIONS_ATTR_UNDERSCORE_2, 42},
        {SESSIONS_ATTR_UNDERSCORE_3, 43},
        {SESSIONS_ATTR_UNDERSCORE_4, 44},
        {SESSIONS_ATTR_UNDERSCORE_5, 45},
        {SESSIONS_ATTR_OVERLINE, 53},
    };
    constexpr size_t nattrs = sizeof attrs / sizeof attrs[0];
    uint16_t attr = gc->attr;
    uint16_t lastattr = lastgc->attr;
    int32_t s[nattrs + 1];
    size_t n = 0;

    // If any attribute is removed, begin with 0.
    for (size_t i = 0; i < nattrs; i++) {
        if (((~attr & attrs[i].mask) && (lastattr & attrs[i].mask)) || (lastgc->us != 8 && gc->us == 8)) {
            s[n++] = 0;
            lastattr &= SESSIONS_ATTR_CHARSET;
            break;
        }
    }
    // Each attribute newly set.
    for (size_t i = 0; i < nattrs; i++) {
        if ((attr & attrs[i].mask) && !(lastattr & attrs[i].mask)) {
            s[n++] = attrs[i].code;
        }
    }
    if (n != 0) {
        grid_escape(b, flags);
        buf_put_byte(b, '[');
        for (size_t i = 0; i < n; i++) {
            if (s[i] < 10) {
                buf_format(b, "%d", (int)s[i]);
            } else {
                buf_format(b, "%d:%d", (int)(s[i] / 10), (int)(s[i] % 10));
            }
            if (i + 1 < n) {
                buf_put_byte(b, ';');
            }
        }
        buf_put_byte(b, 'm');
    }

    static const int32_t bases[] = {30, 40, 50};
    for (size_t i = 0; i < 3; i++) {
        int32_t nc = i == 0 ? gc->fg : i == 1 ? gc->bg : gc->us;
        int32_t oc = i == 0 ? lastgc->fg : i == 1 ? lastgc->bg : lastgc->us;
        int32_t newc[5];
        int32_t oldc[5];
        size_t nlen = grid_colour_codes(nc, bases[i], newc);
        size_t olen = grid_colour_codes(oc, bases[i], oldc);
        grid_add_code(b, s, n, newc, nlen, oldc, olen, flags);
    }

    // Shift in or out.
    if ((attr & SESSIONS_ATTR_CHARSET) && !(lastattr & SESSIONS_ATTR_CHARSET)) {
        if (flags & SESSIONS_GRID_STRING_ESCAPE_SEQUENCES) {
            buf_put(b, STR("\\016"));
        } else {
            buf_put_byte(b, 0x0e);
        }
    }
    if (!(attr & SESSIONS_ATTR_CHARSET) && (lastattr & SESSIONS_ATTR_CHARSET)) {
        if (flags & SESSIONS_GRID_STRING_ESCAPE_SEQUENCES) {
            buf_put(b, STR("\\017"));
        } else {
            buf_put_byte(b, 0x0f);
        }
    }

    // The hyperlink, if changed.
    if (hl != nullptr && lastgc->link != gc->link) {
        struct sessions_hyperlink h;
        sessions_hyperlink_init(&h, alloc_heap());
        if (sessions_hyperlinks_get(hl, gc->link, &h)) {
            *has_link = grid_add_hyperlink(b, buf_str(&h.internal_id), buf_str(&h.uri), flags);
        } else if (*has_link) {
            grid_add_hyperlink(b, STR(""), STR(""), flags);
            *has_link = false;
        }
        sessions_hyperlink_drop(&h);
    }
}

void sessions_grid_string_cells(const struct sessions_grid *gd, uint32_t px, uint32_t py, uint32_t nx,
                                struct sessions_grid_last_cell *last, int flags, const struct sessions_hyperlinks *hl,
                                struct buf *out) {
    const struct sessions_grid_line *gl = sessions_grid_peek_line(gd, py);
    if (gl == nullptr) {
        return;
    }
    struct sessions_grid_last_cell none = {0};
    if (last == nullptr) {
        last = &none;
    }
    uint32_t end = (flags & SESSIONS_GRID_STRING_EMPTY_CELLS) ? gl->cellsize : gl->cellused;
    if ((flags & SESSIONS_GRID_STRING_WITH_SEQUENCES) && !last->set) {
        last->set = true;
        last->gc = sessions_grid_default_cell;
    }
    struct buf b;
    buf_init(&b, out->a);
    bool has_link = false;
    uint32_t stop = nx > UINT32_MAX - px ? UINT32_MAX : px + nx;
    for (uint32_t xx = px; xx < stop; xx++) {
        if (xx >= end) {
            break;
        }
        struct sessions_grid_cell gc;
        sessions_grid_get_cell(gd, xx, py, &gc);
        if (gc.flags & SESSIONS_GRID_FLAG_PADDING) {
            continue;
        }
        if (flags & SESSIONS_GRID_STRING_WITH_SEQUENCES) {
            grid_string_cells_code(&last->gc, &gc, &b, flags, hl, &has_link);
            last->gc = gc;
        }
        str bytes = sessions_utf8_bytes(&gc.data);
        if (gc.flags & SESSIONS_GRID_FLAG_TAB) {
            buf_put_byte(&b, '\t');
        } else if (sessions_image_placeholder_cell(&gc, nullptr)) {
            // An image placeholder is a blank in text.
            buf_put_byte(&b, ' ');
        } else if ((flags & SESSIONS_GRID_STRING_ESCAPE_SEQUENCES) && str_eq(bytes, STR("\\"))) {
            buf_put(&b, STR("\\\\"));
        } else {
            buf_put(&b, bytes);
        }
    }
    if (has_link) {
        grid_add_hyperlink(&b, STR(""), STR(""), flags);
    }
    size_t len = b.len;
    if (flags & SESSIONS_GRID_STRING_TRIM_SPACES) {
        while (len > 0 && b.ptr[len - 1] == ' ') {
            len--;
        }
    }
    buf_put(out, str_slice(buf_str(&b), 0, len));
    buf_drop(&b);
}

// --- Reflow -------------------------------------------------------------------------------------

// Adds empty lines to a reflow's target (grid_reflow_add).
static void grid_reflow_add(struct sessions_grid *gd, uint32_t n) {
    grid_open_lines(gd, gd->lines, n);
    gd->sy += n;
}

// Moves a line across to a reflow's target, leaving it dead (grid_reflow_move).
static void grid_reflow_move(struct sessions_grid *target, struct sessions_grid_line *from) {
    struct sessions_grid_line line = *from;
    *from = (struct sessions_grid_line){.flags = SESSIONS_GRID_LINE_DEAD};
    grid_open_lines(target, target->lines, 1);
    target->linedata[target->lines - 1] = line;
    target->sy++;
}

// Joins the lines below onto this one (grid_reflow_join).
static void grid_reflow_join(struct sessions_grid *gd, struct sessions_grid *target, uint32_t sx, uint32_t yy,
                             uint32_t width, bool already) {
    uint32_t to;
    if (!already) {
        to = target->sy;
        grid_reflow_move(target, &gd->linedata[yy]);
    } else {
        to = target->sy - 1;
    }
    uint32_t at = target->linedata[to].cellused;

    uint32_t lines = 0;
    bool wrapped = true;
    bool have_from = false;
    uint32_t from = 0;
    uint32_t want = 0;
    for (;;) {
        // If this is now the last line, there is nothing more to be done.
        if (yy + 1 + lines == gd->hsize + gd->sy) {
            break;
        }
        uint32_t line = yy + 1 + lines;
        const struct sessions_grid_line *next = &gd->linedata[line];

        // If the next line is empty, skip it.
        if (!(next->flags & SESSIONS_GRID_LINE_WRAPPED)) {
            wrapped = false;
        }
        if (next->cellused == 0) {
            if (!wrapped) {
                break;
            }
            lines++;
            continue;
        }

        // Is the destination now full? The first character goes separately, so "from" stays the
        // last line if this one is full.
        struct sessions_grid_cell gc;
        sessions_grid_line_get_cell(next, 0, &gc);
        if (width + gc.data.width > sx) {
            break;
        }
        width += gc.data.width;
        sessions_grid_set_cell(target, at, to, &gc);
        at++;

        // Join as much more as possible onto the current line.
        have_from = true;
        from = line;
        const struct sessions_grid_line *fl = &gd->linedata[line];
        want = 1;
        while (want < fl->cellused) {
            sessions_grid_line_get_cell(fl, want, &gc);
            if (width + gc.data.width > sx) {
                break;
            }
            width += gc.data.width;
            sessions_grid_set_cell(target, at, to, &gc);
            at++;
            want++;
        }
        lines++;

        // Unless the line was wrapped and wholly consumed, join no more.
        if (!wrapped || want != fl->cellused || width == sx) {
            break;
        }
    }
    if (!have_from || lines == 0) {
        return;
    }

    // Remove what was consumed of a final line not wholly taken; if it was wholly taken and not
    // wrapped, this line is no longer wrapped.
    uint32_t left = gd->linedata[from].cellused - want;
    if (left != 0) {
        sessions_grid_move_cells(gd, 0, want, yy + lines, left, 8);
        struct sessions_grid_line *fl = &gd->linedata[from];
        grid_line_resize_cells(gd->a, fl, left);
        fl->cellused = left;
        lines--;
    } else if (!wrapped) {
        target->linedata[to].flags &= ~SESSIONS_GRID_LINE_WRAPPED;
    }

    // Remove the lines wholly consumed.
    for (uint32_t i = yy + 1; i < yy + 1 + lines; i++) {
        grid_line_make_dead(gd->a, &gd->linedata[i]);
    }

    // Adjust the scroll position.
    if (gd->hscrolled > to + lines) {
        gd->hscrolled -= lines;
    } else if (gd->hscrolled > to) {
        gd->hscrolled = to;
    }
}

// Splits this line into several (grid_reflow_split).
static void grid_reflow_split(struct sessions_grid *gd, struct sessions_grid *target, uint32_t sx, uint32_t yy,
                              uint32_t at) {
    struct sessions_grid_line *gl = &gd->linedata[yy];
    uint32_t used = gl->cellused;
    int32_t flags = gl->flags;
    struct sessions_grid_cell gc;

    // How many lines are needed? At least two.
    uint32_t lines;
    if (!(gl->flags & SESSIONS_GRID_LINE_EXTENDED)) {
        lines = 1 + (gl->cellused - 1) / sx;
    } else {
        lines = 2;
        uint32_t width = 0;
        for (uint32_t i = at; i < used; i++) {
            sessions_grid_line_get_cell(gl, i, &gc);
            if (width + gc.data.width > sx) {
                lines++;
                width = 0;
            }
            width += gc.data.width;
        }
    }

    // Insert the new lines.
    uint32_t line = target->sy + 1;
    uint32_t first = target->sy;
    grid_reflow_add(target, lines);

    // Copy sections of the original line.
    uint32_t width = 0;
    uint32_t xx = 0;
    for (uint32_t i = at; i < used; i++) {
        sessions_grid_line_get_cell(&gd->linedata[yy], i, &gc);
        if (width + gc.data.width > sx) {
            target->linedata[line].flags |= SESSIONS_GRID_LINE_WRAPPED;
            line++;
            width = 0;
            xx = 0;
        }
        width += gc.data.width;
        sessions_grid_set_cell(target, xx, line, &gc);
        xx++;
    }
    if (flags & SESSIONS_GRID_LINE_WRAPPED) {
        target->linedata[line].flags |= SESSIONS_GRID_LINE_WRAPPED;
    }

    // Move what remains of the original line.
    gl = &gd->linedata[yy];
    grid_line_resize_cells(gd->a, gl, at);
    gl->cellused = at;
    gl->flags |= SESSIONS_GRID_LINE_WRAPPED;
    grid_line_free(target->a, &target->linedata[first]);
    target->linedata[first] = *gl;
    *gl = (struct sessions_grid_line){.flags = SESSIONS_GRID_LINE_DEAD};

    // Adjust the scroll position.
    if (yy <= gd->hscrolled) {
        gd->hscrolled += lines - 1;
    }

    // If the line was wrapped and the last new line has room, join the next lines on.
    if (width < sx && (flags & SESSIONS_GRID_LINE_WRAPPED)) {
        grid_reflow_join(gd, target, sx, yy, width, true);
    }
}

void sessions_grid_reflow(struct sessions_grid *gd, uint32_t sx) {
    if (sx == 0) {
        fault("grid: reflow to width 0");
    }
    // The destination: only a container for the line data.
    struct sessions_grid target;
    sessions_grid_init(&target, gd->a, gd->sx, 0, 0);
    for (uint32_t yy = 0; yy < gd->hsize + gd->sy; yy++) {
        struct sessions_grid_line *gl = &gd->linedata[yy];
        if (gl->flags & SESSIONS_GRID_LINE_DEAD) {
            continue;
        }
        // A double-size line is never split or joined.
        if (gl->flags & SESSIONS_GRID_LINE_SIZE) {
            grid_reflow_move(&target, gl);
            continue;
        }
        // at is where the width is reached, width the line's full width.
        uint32_t at = 0;
        uint32_t width = 0;
        if (!(gl->flags & SESSIONS_GRID_LINE_EXTENDED)) {
            width = gl->cellused;
            at = width < sx ? width : sx;
            if (width <= sx) {
                at = width;
            }
        } else {
            for (uint32_t i = 0; i < gl->cellused; i++) {
                struct sessions_grid_cell gc;
                sessions_grid_line_get_cell(gl, i, &gc);
                if (at == 0 && width + gc.data.width > sx) {
                    at = i;
                }
                width += gc.data.width;
            }
        }
        if (width > sx) {
            grid_reflow_split(gd, &target, sx, yy, at);
        } else if (width < sx && (gl->flags & SESSIONS_GRID_LINE_WRAPPED)) {
            grid_reflow_join(gd, &target, sx, yy, width, false);
        } else {
            grid_reflow_move(&target, gl);
        }
    }
    if (target.sy < gd->sy) {
        grid_reflow_add(&target, gd->sy - target.sy);
    }
    gd->hsize = target.sy - gd->sy;
    if (gd->hscrolled > gd->hsize) {
        gd->hscrolled = gd->hsize;
    }
    sessions_grid_drop(gd);
    gd->linedata = target.linedata;
    gd->lines = target.lines;
}

// --- Positions ----------------------------------------------------------------------------------

void sessions_grid_wrap_position(const struct sessions_grid *gd, uint32_t px, uint32_t py, uint32_t *wx,
                                 uint32_t *wy) {
    uint32_t ax = 0;
    uint32_t ay = 0;
    for (uint32_t yy = 0; yy < py; yy++) {
        const struct sessions_grid_line *gl = &gd->linedata[yy];
        if (gl->flags & SESSIONS_GRID_LINE_WRAPPED) {
            ax += gl->cellused;
        } else {
            ax = 0;
            ay++;
        }
    }
    uint32_t used = py < gd->lines ? gd->linedata[py].cellused : 0;
    if (px >= used) {
        ax = UINT32_MAX;
    } else {
        ax += px;
    }
    *wx = ax;
    *wy = ay;
}

static bool grid_wrapped(const struct sessions_grid *gd, uint32_t yy) {
    return yy < gd->lines && (gd->linedata[yy].flags & SESSIONS_GRID_LINE_WRAPPED);
}

static uint32_t grid_used(const struct sessions_grid *gd, uint32_t yy) {
    return yy < gd->lines ? gd->linedata[yy].cellused : 0;
}

void sessions_grid_unwrap_position(const struct sessions_grid *gd, uint32_t *px, uint32_t *py, uint32_t wx,
                                   uint32_t wy) {
    uint32_t yy = 0;
    uint32_t ay = 0;
    uint32_t total = gd->hsize + gd->sy;
    uint32_t last = total == 0 ? 0 : total - 1;
    while (yy < last) {
        if (ay == wy) {
            break;
        }
        if (!(gd->linedata[yy].flags & SESSIONS_GRID_LINE_WRAPPED)) {
            ay++;
        }
        yy++;
    }
    // yy is the first line of the unwrapped line holding wx: walk on to the end, or to the line now
    // holding it.
    if (wx == UINT32_MAX) {
        while (grid_wrapped(gd, yy)) {
            yy++;
        }
        wx = grid_used(gd, yy);
    } else {
        while (grid_wrapped(gd, yy)) {
            if (wx < grid_used(gd, yy)) {
                break;
            }
            wx -= grid_used(gd, yy);
            yy++;
        }
    }
    *px = wx;
    *py = yy;
}

uint32_t sessions_grid_line_length(const struct sessions_grid *gd, uint32_t py) {
    if (py >= gd->lines) {
        fault("grid: line %u of %u", py, gd->lines);
    }
    uint32_t cellsize = gd->linedata[py].cellsize;
    uint32_t px = cellsize < gd->sx ? cellsize : gd->sx;
    while (px > 0) {
        struct sessions_grid_cell gc;
        sessions_grid_get_cell(gd, px - 1, py, &gc);
        if ((gc.flags & SESSIONS_GRID_FLAG_PADDING) || gc.data.size != 1 || gc.data.data[0] != ' ') {
            break;
        }
        px--;
    }
    return px;
}

uint32_t sessions_grid_in_set(const struct sessions_grid *gd, uint32_t px, uint32_t py, str set) {
    struct sessions_grid_cell gc;
    sessions_grid_get_cell(gd, px, py, &gc);
    if (str_find(set, STR("\t")) != set.len) {
        if (gc.flags & SESSIONS_GRID_FLAG_PADDING) {
            uint32_t pxx = px;
            struct sessions_grid_cell tmp;
            do {
                pxx--;
                sessions_grid_get_cell(gd, pxx, py, &tmp);
            } while (pxx > 0 && (tmp.flags & SESSIONS_GRID_FLAG_PADDING));
            if (tmp.flags & SESSIONS_GRID_FLAG_TAB) {
                return tmp.data.width - (px - pxx);
            }
        } else if (gc.flags & SESSIONS_GRID_FLAG_TAB) {
            return gc.data.width;
        }
    }
    if (gc.flags & SESSIONS_GRID_FLAG_PADDING) {
        return 0;
    }
    return sessions_utf8_cstrhas(set, &gc.data) ? 1 : 0;
}

// --- The move -----------------------------------------------------------------------------------

static void grid_put_entries(struct buf *b, const struct sessions_grid_cell_entry *e, uint32_t from, uint32_t to) {
    struct buf bytes;
    buf_init(&bytes, b->a);
    for (uint32_t i = from; i < to; i++) {
        buf_put(&bytes, (str){(const char *)e[i].data, 4});
        buf_put_byte(&bytes, (char)e[i].flags);
        for (int pad = 5; pad < GRID_ENTRY_BYTES; pad++) {
            buf_put_byte(&bytes, 0);
        }
    }
    sessions_wire_put_data(b, buf_str(&bytes));
    buf_drop(&bytes);
}

void sessions_grid_upgrade_save(const struct sessions_grid *gd, const struct sessions_hyperlinks *hl,
                                struct buf *out) {
    sessions_wire_put_u32(out, (uint32_t)gd->flags);
    sessions_wire_put_u32(out, gd->sx);
    sessions_wire_put_u32(out, gd->sy);
    sessions_wire_put_u32(out, gd->hscrolled);
    sessions_wire_put_u32(out, gd->hsize);
    sessions_wire_put_u32(out, gd->hlimit);
    struct buf lo;
    buf_init(&lo, out->a);
    for (uint32_t y = 0; y < gd->hsize + gd->sy; y++) {
        const struct sessions_grid_line *gl = &gd->linedata[y];
        buf_clear(&lo);
        sessions_wire_put_u32(&lo, (uint32_t)gl->flags);
        sessions_wire_put_u64(&lo, (uint64_t)gl->time);
        sessions_wire_put_u32(&lo, gl->cellused);
        grid_put_entries(&lo, gl->celldata, 0, gl->cellused);
        sessions_wire_put_u32(&lo, gl->extdsize);
        for (uint32_t i = 0; i < gl->extdsize; i++) {
            const struct sessions_grid_extd_entry *gee = &gl->extddata[i];
            struct sessions_utf8_data ud;
            if (gee->flags & SESSIONS_GRID_FLAG_TAB) {
                ud = (struct sessions_utf8_data){.width = (uint8_t)gee->data};
            } else {
                ud = sessions_utf8_to_data(gee->data);
            }
            sessions_wire_put_utf8(&lo, &ud);
            sessions_wire_put_u32(&lo, gee->attr);
            sessions_wire_put_u32(&lo, gee->flags);
            sessions_wire_put_u32(&lo, (uint32_t)gee->fg);
            sessions_wire_put_u32(&lo, (uint32_t)gee->bg);
            sessions_wire_put_u32(&lo, (uint32_t)gee->us);
            sessions_wire_put_link(&lo, hl, gee->link);
        }
        // Erased cells may carry backgrounds past cellused: they go after the line's record, where
        // older readers stop.
        if (gl->cellsize > gl->cellused) {
            grid_put_entries(&lo, gl->celldata, gl->cellused, gl->cellsize);
        }
        sessions_wire_put_obj(out, &lo);
    }
    buf_drop(&lo);
}

// Appends entries' bytes (a whole number of them) to a line's cells; false if the line would hold
// more than a uint32_t counts.
static bool grid_append_entries(struct allocator *a, struct sessions_grid_line *gl, str data) {
    uint32_t from = gl->cellsize;
    size_t n = data.len / GRID_ENTRY_BYTES;
    uint32_t total;
    if (n > UINT32_MAX || ckd_add(&total, from, (uint32_t)n)) {
        return false;
    }
    grid_line_resize_cells(a, gl, total);
    for (uint32_t x = from; x < total; x++) {
        size_t at = (size_t)(x - from) * GRID_ENTRY_BYTES;
        struct sessions_grid_cell_entry *gce = &gl->celldata[x];
        for (size_t k = 0; k < sizeof gce->data; k++) {
            gce->data[k] = (uint8_t)data.ptr[at + k];
        }
        gce->flags = (uint8_t)data.ptr[at + 4];
    }
    return true;
}

bool sessions_grid_upgrade_restore(struct sessions_wire_reader *o, struct sessions_hyperlinks *hl,
                                   struct allocator *a, struct sessions_grid *gd) {
    *gd = (struct sessions_grid){.a = a};
    int32_t flags = (int32_t)sessions_wire_get_u32(o);
    uint32_t sx = sessions_wire_get_u32(o);
    uint32_t sy = sessions_wire_get_u32(o);
    uint32_t hscrolled = sessions_wire_get_u32(o);
    uint32_t hsize = sessions_wire_get_u32(o);
    uint32_t hlimit = sessions_wire_get_u32(o);
    if (o->error || sx == 0 || sy == 0 || (uint64_t)hsize > (uint64_t)hlimit + sy) {
        o->error = true;
        return false;
    }
    sessions_grid_init(gd, a, sx, sy, hlimit);
    gd->flags = flags;
    gd->hscrolled = hscrolled;
    gd->hsize = hsize;
    sessions_grid_adjust_lines(gd, hsize + sy);
    for (uint32_t y = 0; y < hsize + sy; y++) {
        struct sessions_wire_reader lo = sessions_wire_get_obj(o);
        struct sessions_grid_line *gl = &gd->linedata[y];
        gl->flags = (int32_t)sessions_wire_get_u32(&lo);
        gl->time = (int64_t)sessions_wire_get_u64(&lo);
        gl->cellused = sessions_wire_get_u32(&lo);
        str data = sessions_wire_get_data(&lo);
        if (data.len != (size_t)gl->cellused * GRID_ENTRY_BYTES) {
            lo.error = true;
            gl->cellused = 0;
        } else if (!grid_append_entries(a, gl, data)) {
            lo.error = true;
        }
        uint32_t extdsize = sessions_wire_get_u32(&lo);
        if (extdsize > sessions_wire_left(&lo)) {
            lo.error = true;
        } else if (extdsize != 0) {
            gl->extddata = ALLOC_ZEROED(a, struct sessions_grid_extd_entry, extdsize);
            gl->extdsize = extdsize;
        }
        for (uint32_t i = 0; i < gl->extdsize; i++) {
            if (lo.error) {
                break;
            }
            struct sessions_utf8_data ud = sessions_wire_get_utf8(&lo);
            struct sessions_grid_extd_entry *gee = &gl->extddata[i];
            gee->attr = (uint16_t)sessions_wire_get_u32(&lo);
            gee->flags = (uint8_t)sessions_wire_get_u32(&lo);
            if (gee->flags & SESSIONS_GRID_FLAG_TAB) {
                gee->data = ud.width;
            } else if (ud.width > 2 || !sessions_utf8_from_data(&ud, &gee->data)) {
                gee->data = SESSIONS_UTF8_BUILD_ONE(' ');
            }
            gee->fg = (int32_t)sessions_wire_get_u32(&lo);
            gee->bg = (int32_t)sessions_wire_get_u32(&lo);
            gee->us = (int32_t)sessions_wire_get_u32(&lo);
            gee->link = sessions_wire_get_link(&lo, hl);
        }
        // Older senders have no cells after the text.
        if (!lo.error && sessions_wire_left(&lo) != 0) {
            data = sessions_wire_get_data(&lo);
            if (data.len % GRID_ENTRY_BYTES != 0 || !grid_append_entries(a, gl, data)) {
                lo.error = true;
            }
        }
        if (!lo.error) {
            for (uint32_t x = 0; x < gl->cellsize; x++) {
                const struct sessions_grid_cell_entry *gce = &gl->celldata[x];
                if ((gce->flags & SESSIONS_GRID_FLAG_EXTENDED) && grid_entry_offset(gce) >= gl->extdsize) {
                    lo.error = true;
                    break;
                }
            }
        }
        if (lo.error) {
            o->error = true;
            sessions_grid_drop(gd);
            return false;
        }
    }
    if (o->error) {
        sessions_grid_drop(gd);
        return false;
    }
    return true;
}

void sessions_grid_duplicate_lines(struct sessions_grid *dst, uint32_t dy, const struct sessions_grid *src,
                                   uint32_t sy, uint32_t ny) {
    uint32_t dtotal = dst->hsize + dst->sy;
    uint32_t stotal = src->hsize + src->sy;
    if (dy + ny > dtotal) {
        ny = dtotal > dy ? dtotal - dy : 0;
    }
    if (sy + ny > stotal) {
        ny = stotal > sy ? stotal - sy : 0;
    }
    for (uint32_t i = 0; i < ny; i++) {
        // Copied before the old line goes, as the source may be the same grid.
        struct sessions_grid_line copy = grid_line_dup(dst->a, &src->linedata[sy + i]);
        grid_line_free(dst->a, &dst->linedata[dy + i]);
        dst->linedata[dy + i] = copy;
    }
}
