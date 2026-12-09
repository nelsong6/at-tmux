// Pictures a program places in its pane: a screen's three lists of images, what writing over
// them does, the at-protocol IDs and the queue of pictures gone, and the move's records.
//
// From tmux's image.c:
// Copyright (c) 2007 Nicholas Marriott <nicholas.marriott@gmail.com>
// ISC licence: see COPYING.
#include "sessions/image.h"

#include "sessions/grid.h"
#include "sessions/image_placeholder.h"
#include "sessions/screen.h"

#include "platform.h"

#include <stdckdint.h>
#include <string.h>

// The pictures gone, the last at-protocol ID and the last serial, for the whole process.
static struct platform_mutex image_lock = PLATFORM_MUTEX_INIT;
static uint32_t *image_dropped;
static size_t image_dropped_len;
static size_t image_dropped_cap;
static uint32_t image_at_id_last;
static uint32_t image_serial_last;

// A picture is going: every terminal that has it is to forget it (draw_dialect_drop).
static void image_drop_picture(uint32_t at_id) {
    platform_mutex_lock(&image_lock);
    if (image_dropped_len == image_dropped_cap) {
        size_t cap = image_dropped_cap == 0 ? 16 : image_dropped_cap * 2;
        image_dropped = image_dropped == nullptr ? ALLOC(alloc_process(), uint32_t, cap)
                                                 : ALLOC_RESIZE(alloc_process(), image_dropped, image_dropped_cap, cap);
        image_dropped_cap = cap;
    }
    image_dropped[image_dropped_len++] = at_id;
    platform_mutex_unlock(&image_lock);
}

size_t sessions_take_dropped_pictures(struct allocator *a, uint32_t **out) {
    platform_mutex_lock(&image_lock);
    size_t n = image_dropped_len;
    *out = nullptr;
    if (n > 0) {
        *out = ALLOC(a, uint32_t, n);
        memcpy(*out, image_dropped, n * sizeof(uint32_t));
    }
    image_dropped_len = 0;
    platform_mutex_unlock(&image_lock);
    return n;
}

uint32_t sessions_image_next_at_id(void) {
    platform_mutex_lock(&image_lock);
    uint32_t id = ++image_at_id_last;
    platform_mutex_unlock(&image_lock);
    return id;
}

void sessions_image_at_id_taken(uint32_t id) {
    platform_mutex_lock(&image_lock);
    if (id > image_at_id_last) {
        image_at_id_last = id;
    }
    platform_mutex_unlock(&image_lock);
}

static uint32_t image_next_serial(void) {
    platform_mutex_lock(&image_lock);
    uint32_t serial = ++image_serial_last;
    platform_mutex_unlock(&image_lock);
    return serial;
}

void sessions_image_fallback(uint32_t sx, uint32_t sy, struct buf *out) {
    struct buf label;
    buf_init(&label, out->a);
    buf_format(&label, "SIXEL IMAGE (%ux%u)\r\n", sx, sy);
    uint32_t lsize = (uint32_t)label.len + 1;
    if (sx < lsize - 3) {
        buf_put(out, buf_str(&label));
    } else {
        buf_put(out, str_slice(buf_str(&label), 0, lsize - 3));
        for (uint32_t i = 0; i < sx - lsize + 3; i++) {
            buf_put_byte(out, '+');
        }
        buf_put(out, STR("\r\n"));
    }
    for (uint32_t y = 1; y < sy; y++) {
        for (uint32_t i = 0; i < sx; i++) {
            buf_put_byte(out, '+');
        }
        buf_put(out, STR("\r\n"));
    }
    buf_drop(&label);
}

static struct sessions_image image_new(struct sessions_sixel_image data, uint32_t px, uint32_t py) {
    struct sessions_image im = {.data = data, .px = px, .py = py};
    buf_init(&im.fallback, data.a);
    sessions_sixel_size_in_cells(&im.data, &im.sx, &im.sy);
    im.serial = image_next_serial();
    return im;
}

static void image_set_fallback(struct sessions_image *im) {
    buf_clear(&im->fallback);
    sessions_image_fallback(im->sx, im->sy, &im->fallback);
    im->has_fallback = true;
}

static void image_drop_pixels(struct sessions_image *im) {
    if (im->has_pixels) {
        ALLOC_DROP(im->data.a, im->pixels, im->npixels);
    }
    im->has_pixels = false;
    im->pixels = nullptr;
    im->npixels = 0;
}

// Gives back what it owns.
static void image_drop(struct sessions_image *im) {
    image_drop_pixels(im);
    buf_drop(&im->fallback);
    sessions_sixel_drop(&im->data);
}

void sessions_image_set_pixels(struct sessions_image *im, str pixels, uint32_t w, uint32_t h, uint32_t bpp,
                             uint32_t cols, uint32_t rows) {
    image_drop_pixels(im);
    im->pixels = ALLOC(im->data.a, uint8_t, pixels.len);
    if (pixels.len > 0) {
        memcpy(im->pixels, pixels.ptr, pixels.len);
    }
    im->npixels = pixels.len;
    im->has_pixels = true;
    im->pwidth = w;
    im->pheight = h;
    im->pbpp = bpp;
    im->pcols = cols;
    im->prows = rows;
}

bool sessions_image_ensure_pixels(struct sessions_image *im) {
    if (im->at_id == 0) {
        im->at_id = sessions_image_next_at_id();
    }
    if (im->has_pixels) {
        return true;
    }
    uint8_t *px;
    size_t len;
    if (!sessions_sixel_to_pixels(&im->data, &px, &len)) {
        return false;
    }
    im->pixels = px;
    im->npixels = len;
    im->has_pixels = true;
    im->pwidth = im->data.x;
    im->pheight = im->data.y;
    im->pbpp = 4;
    sessions_sixel_size_in_cells(&im->data, &im->pcols, &im->prows);
    return true;
}

// Whether it covers any of an area's cells (image_covers).
static bool image_covers(const struct sessions_image *im, uint32_t px, uint32_t py, uint32_t nx, uint32_t ny) {
    return py < im->py + im->sy && py + ny > im->py && px < im->px + im->sx && px + nx > im->px;
}

static void image_list_push(struct allocator *a, struct sessions_image_list *l, struct sessions_image im) {
    if (l->len == l->cap) {
        size_t cap = l->cap == 0 ? 4 : l->cap * 2;
        l->items = l->items == nullptr ? ALLOC(a, struct sessions_image, cap)
                                       : ALLOC_RESIZE(a, l->items, l->cap, cap);
        l->cap = cap;
    }
    l->items[l->len++] = im;
}

// Takes item i out of the list.
static struct sessions_image image_list_remove(struct sessions_image_list *l, size_t i) {
    struct sessions_image im = l->items[i];
    if (i + 1 < l->len) {
        memmove(&l->items[i], &l->items[i + 1], (l->len - i - 1) * sizeof l->items[0]);
    }
    l->len--;
    return im;
}

static void image_list_drop(struct allocator *a, struct sessions_image_list *l) {
    ALLOC_DROP(a, l->items, l->cap);
    *l = (struct sessions_image_list){0};
}

void sessions_images_init(struct sessions_images *ims, struct allocator *a) {
    *ims = (struct sessions_images){.a = a};
}

static void images_drop_list(struct sessions_images *ims, struct sessions_image_list *l) {
    for (size_t i = 0; i < l->len; i++) {
        if (l->items[i].at_id != 0) {
            image_drop_picture(l->items[i].at_id);
        }
        image_drop(&l->items[i]);
    }
    image_list_drop(ims->a, l);
}

void sessions_images_drop(struct sessions_images *ims) {
    images_drop_list(ims, &ims->images);
    images_drop_list(ims, &ims->saved);
    images_drop_list(ims, &ims->virtual_images);
}

// Frees images[i] (image_free).
static void images_free(struct sessions_images *ims, size_t i) {
    struct sessions_image im = image_list_remove(&ims->images, i);
    if (im.at_id != 0) {
        image_drop_picture(im.at_id);
    }
    image_drop(&im);
}

// What free_where tests.
struct images_test {
    bool (*f)(const struct sessions_image *im, const struct images_test *t);
    bool all;
    uint32_t id;
    uint32_t placement;
};

// Frees the images a test picks; whether any went.
static bool images_free_where(struct sessions_images *ims, const struct images_test *t) {
    bool any = false;
    size_t i = 0;
    while (i < ims->images.len) {
        if (t->f(&ims->images.items[i], t)) {
            images_free(ims, i);
            any = true;
        } else {
            i++;
        }
    }
    return any;
}

// Room for another: the oldest sixel image goes, else the oldest (image_evict).
static void images_evict(struct sessions_images *ims) {
    size_t i = 0;
    for (size_t j = 0; j < ims->images.len; j++) {
        if (!ims->images.items[j].placed) {
            i = j;
            break;
        }
    }
    images_free(ims, i);
}

bool sessions_images_free_all(struct sessions_images *ims) {
    bool redraw = ims->images.len > 0;
    while (ims->images.len > 0) {
        images_free(ims, 0);
    }
    return redraw;
}

void sessions_images_save(struct sessions_images *ims) {
    for (size_t i = 0; i < ims->images.len; i++) {
        image_list_push(ims->a, &ims->saved, ims->images.items[i]);
    }
    ims->images.len = 0;
}

void sessions_images_restore(struct sessions_images *ims) {
    (void)sessions_images_free_all(ims);
    image_list_drop(ims->a, &ims->images);
    ims->images = ims->saved;
    ims->saved = (struct sessions_image_list){0};
}

void sessions_images_free_screen(struct sessions_images *ims) {
    sessions_images_restore(ims);
    (void)sessions_images_free_all(ims);
}

size_t sessions_images_store(struct sessions_images *ims, struct sessions_sixel_image si, uint32_t cx, uint32_t cy) {
    struct sessions_image im = image_new(si, cx, cy);
    image_set_fallback(&im);
    // Its at-protocol ID and pixels now (image_pixels): a window or an at-protocol terminal is sent
    // the picture by ID, and the terminal code reads screens it can't change.
    (void)sessions_image_ensure_pixels(&im);
    image_list_push(ims->a, &ims->images, im);
    if (ims->images.len > SESSIONS_MAX_IMAGE_COUNT) {
        images_evict(ims);
    }
    return ims->images.len - 1;
}

static bool images_test_placed_id(const struct sessions_image *im, const struct images_test *t) {
    return im->placed && im->id == t->id && (t->placement == 0 || im->placement == t->placement);
}

size_t sessions_images_place(struct sessions_images *ims, struct sessions_sixel_image si, uint32_t cx, uint32_t cy,
                             uint32_t id, uint32_t placement, bool *replaced) {
    bool gone = false;
    if (id != 0) {
        struct images_test t = {.f = images_test_placed_id, .id = id, .placement = placement};
        gone = images_free_where(ims, &t);
    }
    size_t i = sessions_images_store(ims, si, cx, cy);
    struct sessions_image *im = &ims->images.items[i];
    im->placed = true;
    im->id = id;
    im->placement = placement;
    if (replaced != nullptr) {
        *replaced = gone;
    }
    return i;
}

static bool images_test_delete(const struct sessions_image *im, const struct images_test *t) {
    return im->placed && (t->all || im->id == t->id);
}

bool sessions_images_delete(struct sessions_images *ims, bool all, uint32_t id) {
    struct images_test t = {.f = images_test_delete, .all = all, .id = id};
    return images_free_where(ims, &t);
}

bool sessions_images_check_line(struct sessions_images *ims, uint32_t py, uint32_t ny) {
    bool redraw = false;
    size_t i = 0;
    while (i < ims->images.len) {
        const struct sessions_image *im = &ims->images.items[i];
        if (py + ny > im->py && py < im->py + im->sy) {
            redraw = true;
            if (!im->placed) {
                images_free(ims, i);
                continue;
            }
        }
        i++;
    }
    return redraw;
}

bool sessions_images_check_area(struct sessions_images *ims, uint32_t px, uint32_t py, uint32_t nx, uint32_t ny) {
    bool redraw = false;
    size_t i = 0;
    while (i < ims->images.len) {
        const struct sessions_image *im = &ims->images.items[i];
        if (image_covers(im, px, py, nx, ny)) {
            redraw = true;
            if (!im->placed) {
                images_free(ims, i);
                continue;
            }
        }
        i++;
    }
    return redraw;
}

bool sessions_images_check_cells(struct sessions_images *ims, uint32_t px, uint32_t py, uint32_t nx, uint32_t ny) {
    bool redraw = false;
    size_t i = 0;
    while (i < ims->images.len) {
        const struct sessions_image *im = &ims->images.items[i];
        if (im->placed) {
            if (image_covers(im, px, py, nx, ny)) {
                redraw = true;
            }
        } else if (py + ny > im->py && py < im->py + im->sy) {
            images_free(ims, i);
            redraw = true;
            continue;
        }
        i++;
    }
    return redraw;
}

static bool images_test_sixel(const struct sessions_image *im, const struct images_test *t) {
    (void)t;
    return !im->placed;
}

bool sessions_images_clear(struct sessions_images *ims) {
    bool redraw = ims->images.len > 0;
    struct images_test t = {.f = images_test_sixel};
    (void)images_free_where(ims, &t);
    return redraw;
}

bool sessions_images_move_rows(struct sessions_images *ims, uint32_t upper, uint32_t lower, int32_t delta) {
    bool redraw = false;
    size_t i = 0;
    while (i < ims->images.len) {
        struct sessions_image *im = &ims->images.items[i];
        if (im->py > lower || im->py + im->sy <= upper) {
            i++;
            continue;
        }
        redraw = true;
        int32_t py = (int32_t)im->py + delta;
        if (!im->placed || im->py < upper || im->py + im->sy - 1 > lower || py < (int32_t)upper ||
            py + (int32_t)im->sy - 1 > (int32_t)lower) {
            images_free(ims, i);
            continue;
        }
        im->py = (uint32_t)py;
        i++;
    }
    return redraw;
}

bool sessions_images_scroll_up(struct sessions_images *ims, uint32_t lines) {
    bool redraw = false;
    size_t i = 0;
    while (i < ims->images.len) {
        struct sessions_image *im = &ims->images.items[i];
        if (im->py >= lines) {
            im->py -= lines;
            redraw = true;
            i++;
            continue;
        }
        if (im->py + im->sy <= lines) {
            images_free(ims, i);
            redraw = true;
            continue;
        }
        uint32_t sx = im->sx;
        uint32_t sy = (im->py + im->sy) - lines;
        struct sessions_sixel_image new;
        if (!sessions_sixel_scale(&im->data, 0, 0, 0, im->sy - sy, sx, sy, true, &new)) {
            images_free(ims, i);
            redraw = true;
            continue;
        }
        sessions_sixel_drop(&im->data);
        im->data = new;
        im->py = 0;
        sessions_sixel_size_in_cells(&im->data, &im->sx, &im->sy);
        image_set_fallback(im);
        redraw = true;
        i++;
    }
    return redraw;
}

// ---- Virtual placements (image-placeholder.c) ----

struct sessions_image *sessions_images_virtual_find(const struct sessions_images *ims, uint32_t id) {
    for (size_t i = 0; i < ims->virtual_images.len; i++) {
        if (ims->virtual_images.items[i].id == id) {
            return &ims->virtual_images.items[i];
        }
    }
    return nullptr;
}

static void images_virtual_free(struct sessions_images *ims, size_t i) {
    struct sessions_image im = image_list_remove(&ims->virtual_images, i);
    image_drop_picture(im.at_id);
    image_drop(&im);
}

bool sessions_images_virtual_place(struct sessions_images *ims, struct sessions_sixel_image si, uint32_t id,
                                   const uint8_t *pixels, size_t npixels, uint32_t w, uint32_t h, uint32_t bpp,
                                   uint32_t cols, uint32_t rows) {
    bool replaced = false;
    for (size_t i = 0; i < ims->virtual_images.len; i++) {
        if (ims->virtual_images.items[i].id == id) {
            images_virtual_free(ims, i);
            replaced = true;
            break;
        }
    }
    struct sessions_image im = image_new(si, 0, 0);
    im.id = id;
    im.at_id = sessions_image_next_at_id();
    if (pixels != nullptr) {
        size_t n;
        if (ckd_mul(&n, (size_t)w, (size_t)h) || ckd_mul(&n, n, (size_t)bpp) || n > npixels) {
            n = npixels;
        }
        sessions_image_set_pixels(&im, (str){(const char *)pixels, n}, w, h, bpp, cols, rows);
    }
    image_list_push(ims->a, &ims->virtual_images, im);
    if (ims->virtual_images.len > SESSIONS_MAX_VIRTUAL_IMAGE_COUNT) {
        images_virtual_free(ims, 0);
    }
    return replaced;
}

bool sessions_images_virtual_delete(struct sessions_images *ims, bool all, uint32_t id) {
    bool any = false;
    size_t i = 0;
    while (i < ims->virtual_images.len) {
        if (all || ims->virtual_images.items[i].id == id) {
            images_virtual_free(ims, i);
            any = true;
        } else {
            i++;
        }
    }
    return any;
}

void sessions_images_virtual_free_all(struct sessions_images *ims) {
    while (ims->virtual_images.len > 0) {
        images_virtual_free(ims, 0);
    }
}

// ---- The move ----

static void images_save_list(struct buf *o, struct buf *ids, const struct sessions_image_list *l, uint32_t which) {
    struct buf data;
    buf_init(&data, o->a);
    for (size_t i = 0; i < l->len; i++) {
        const struct sessions_image *im = &l->items[i];
        buf_clear(&data);
        if (!sessions_sixel_print(&im->data, nullptr, &data)) {
            continue;
        }
        sessions_wire_put_u32(o, which);
        sessions_wire_put_u32(o, im->px);
        sessions_wire_put_u32(o, im->py);
        sessions_wire_put_u32(o, im->placed ? 1 : 0);
        sessions_wire_put_u32(o, im->id);
        sessions_wire_put_u32(o, im->placement);
        sessions_wire_put_u32(o, im->data.xpixel);
        sessions_wire_put_u32(o, im->data.ypixel);
        sessions_wire_put_data(o, buf_str(&data));
        sessions_wire_put_u32(ids, im->at_id);
        sessions_wire_put_u32(ids, im->has_pixels ? 1 : 0);
        if (im->has_pixels) {
            sessions_wire_put_u32(ids, im->pwidth);
            sessions_wire_put_u32(ids, im->pheight);
            sessions_wire_put_u32(ids, im->pbpp);
            sessions_wire_put_u32(ids, im->pcols);
            sessions_wire_put_u32(ids, im->prows);
            sessions_wire_put_data(ids, (str){(const char *)im->pixels, im->npixels});
        }
    }
    buf_drop(&data);
}

void sessions_images_upgrade_save(const struct sessions_images *ims, struct buf *ids, struct buf *out) {
    images_save_list(out, ids, &ims->images, 0);
    images_save_list(out, ids, &ims->saved, 1);
    images_save_list(out, ids, &ims->virtual_images, 2);
}

// The p2 print wrote before the q, from "ESC P 0;<p2> q": 0 if it isn't there.
static uint32_t images_p2(str data, size_t q) {
    size_t p = str_find(data, STR(";"));
    if (p >= q) {
        return 0;
    }
    uint64_t v = 0;
    size_t n = 0;
    for (size_t i = p + 1; i < data.len && data.ptr[i] >= '0' && data.ptr[i] <= '9'; i++) {
        v = v * 10 + (uint64_t)(data.ptr[i] - '0');
        n++;
        if (v > UINT32_MAX) {
            return 0;
        }
    }
    return n == 0 ? 0 : (uint32_t)v;
}

size_t sessions_images_upgrade_restore(struct sessions_images *ims, struct sessions_wire_reader *r,
                                       struct sessions_image_slot **slots) {
    size_t n = 0;
    size_t cap = 0;
    *slots = nullptr;
    struct sessions_wire_reader o = sessions_wire_get_obj(r);
    while (sessions_wire_left(&o) > 0 && !o.error) {
        uint32_t saved = sessions_wire_get_u32(&o);
        uint32_t px = sessions_wire_get_u32(&o);
        uint32_t py = sessions_wire_get_u32(&o);
        uint32_t placed = sessions_wire_get_u32(&o);
        uint32_t id = sessions_wire_get_u32(&o);
        uint32_t placement = sessions_wire_get_u32(&o);
        uint32_t xpixel = sessions_wire_get_u32(&o);
        uint32_t ypixel = sessions_wire_get_u32(&o);
        str data = sessions_wire_get_data(&o);
        if (o.error) {
            break;
        }
        if (n == cap) {
            size_t next = cap == 0 ? 4 : cap * 2;
            *slots = *slots == nullptr ? ALLOC(ims->a, struct sessions_image_slot, next)
                                       : ALLOC_RESIZE(ims->a, *slots, cap, next);
            cap = next;
        }
        struct sessions_image_slot *slot = &(*slots)[n++];
        *slot = (struct sessions_image_slot){0};
        // print writes "ESC P 0;<p2> q ... ESC \".
        size_t q = str_find(data, STR("q"));
        if (q == data.len || data.len < 2 || q + 2 > data.len) {
            continue;
        }
        uint32_t p2 = images_p2(data, q);
        struct sessions_sixel_image si;
        if (!sessions_sixel_parse(ims->a, str_slice(data, q, data.len - 2 - q), p2, xpixel, ypixel, &si)) {
            continue;
        }
        struct sessions_image im = image_new(si, px, py);
        im.placed = placed != 0;
        im.id = id;
        im.placement = placement;
        slot->present = true;
        if (saved == 2) {
            image_list_push(ims->a, &ims->virtual_images, im);
            slot->which = 2;
            slot->index = ims->virtual_images.len - 1;
            continue;
        }
        image_set_fallback(&im);
        if (saved != 0) {
            image_list_push(ims->a, &ims->saved, im);
            slot->which = 1;
            slot->index = ims->saved.len - 1;
        } else {
            image_list_push(ims->a, &ims->images, im);
            slot->which = 0;
            slot->index = ims->images.len - 1;
        }
    }
    if (o.error) {
        r->error = true;
    }
    // The caller drops n slots: give back the room past them.
    if (*slots != nullptr && cap != n) {
        *slots = ALLOC_RESIZE(ims->a, *slots, cap, n);
    }
    return n;
}

static struct sessions_image_list *images_list(struct sessions_images *ims, uint8_t which) {
    if (which == 0) {
        return &ims->images;
    }
    if (which == 1) {
        return &ims->saved;
    }
    return &ims->virtual_images;
}

// Whether pixels read from the move have the size they say.
static bool images_pixels_fit(str data, uint32_t w, uint32_t h, uint32_t bpp, uint32_t cols, uint32_t rows) {
    size_t n;
    if (ckd_mul(&n, (size_t)w, (size_t)h) || ckd_mul(&n, n, (size_t)bpp)) {
        return false;
    }
    return w != 0 && h != 0 && (bpp == 3 || bpp == 4) && cols != 0 && rows != 0 && data.len == n;
}

void sessions_images_upgrade_restore_ids(struct sessions_images *ims, struct sessions_wire_reader *r,
                                         const struct sessions_image_slot *slots, size_t nslots) {
    struct sessions_wire_reader o = sessions_wire_get_obj(r);
    for (size_t k = 0; k < nslots; k++) {
        if (sessions_wire_left(&o) == 0 || o.error) {
            break;
        }
        uint32_t id = sessions_wire_get_u32(&o);
        bool has = false;
        str data = {0};
        uint32_t w = 0;
        uint32_t h = 0;
        uint32_t bpp = 0;
        uint32_t cols = 0;
        uint32_t rows = 0;
        if (sessions_wire_get_u32(&o) != 0) {
            w = sessions_wire_get_u32(&o);
            h = sessions_wire_get_u32(&o);
            bpp = sessions_wire_get_u32(&o);
            cols = sessions_wire_get_u32(&o);
            rows = sessions_wire_get_u32(&o);
            data = sessions_wire_get_data(&o);
            has = !o.error && images_pixels_fit(data, w, h, bpp, cols, rows);
        }
        if (!slots[k].present) {
            continue;
        }
        struct sessions_image_list *l = images_list(ims, slots[k].which);
        if (slots[k].index >= l->len) {
            continue;
        }
        struct sessions_image *im = &l->items[slots[k].index];
        if (has) {
            sessions_image_set_pixels(im, data, w, h, bpp, cols, rows);
        }
        if (id == 0) {
            continue;
        }
        im->at_id = id;
        sessions_image_at_id_taken(id);
    }
    if (o.error) {
        r->error = true;
    }
}

void sessions_images_upgrade_save_pixels(const struct sessions_images *ims, struct buf *out) {
    for (size_t i = 0; i < ims->virtual_images.len; i++) {
        const struct sessions_image *im = &ims->virtual_images.items[i];
        if (!im->has_pixels) {
            continue;
        }
        sessions_wire_put_u32(out, im->id);
        sessions_wire_put_u32(out, im->pwidth);
        sessions_wire_put_u32(out, im->pheight);
        sessions_wire_put_u32(out, im->pbpp);
        sessions_wire_put_u32(out, im->pcols);
        sessions_wire_put_u32(out, im->prows);
        sessions_wire_put_data(out, (str){(const char *)im->pixels, im->npixels});
    }
}

void sessions_images_upgrade_restore_pixels(struct sessions_images *ims, struct sessions_wire_reader *r) {
    struct sessions_wire_reader o = sessions_wire_get_obj(r);
    while (sessions_wire_left(&o) > 0 && !o.error) {
        uint32_t id = sessions_wire_get_u32(&o);
        uint32_t w = sessions_wire_get_u32(&o);
        uint32_t h = sessions_wire_get_u32(&o);
        uint32_t bpp = sessions_wire_get_u32(&o);
        uint32_t cols = sessions_wire_get_u32(&o);
        uint32_t rows = sessions_wire_get_u32(&o);
        str data = sessions_wire_get_data(&o);
        if (o.error) {
            break;
        }
        struct sessions_image *im = sessions_images_virtual_find(ims, id);
        if (im == nullptr || !images_pixels_fit(data, w, h, bpp, cols, rows)) {
            continue;
        }
        sessions_image_set_pixels(im, data, w, h, bpp, cols, rows);
    }
    if (o.error) {
        r->error = true;
    }
}

// A complete placeholder at x of the part of the line asked about, into *p.
static bool image_complete(const struct sessions_grid *gd, uint32_t px, uint32_t py, uint32_t x,
                           struct sessions_image_placeholder *p) {
    struct sessions_grid_cell gc;
    sessions_grid_view_get_cell(gd, px + x, py, &gc);
    if ((gc.flags & SESSIONS_GRID_FLAG_PADDING) != 0) {
        return false;
    }
    return sessions_image_placeholder_cell(&gc, p) && p->complete;
}

size_t sessions_placeholder_runs(struct allocator *a, const struct sessions_screen *s, uint32_t px, uint32_t py,
                                 uint32_t nx, struct sessions_placeholder_run **out) {
    *out = nullptr;
    size_t n = 0;
    size_t cap = 0;
    if (s->images.virtual_images.len == 0) {
        return 0;
    }
    const struct sessions_grid *gd = &s->grid;
    uint32_t i = 0;
    while (i < nx) {
        struct sessions_image_placeholder p;
        if (!image_complete(gd, px, py, i, &p)) {
            i++;
            continue;
        }
        uint32_t start = i;
        uint32_t run = 1;
        i++;
        while (i < nx) {
            struct sessions_image_placeholder next;
            if (!image_complete(gd, px, py, i, &next) || next.id != p.id || next.row != p.row ||
                next.col != p.col + run) {
                break;
            }
            i++;
            run++;
        }
        if (sessions_images_virtual_find(&s->images, p.id) != nullptr) {
            if (n == cap) {
                size_t next = cap == 0 ? 4 : cap * 2;
                *out = *out == nullptr ? ALLOC(a, struct sessions_placeholder_run, next)
                                       : ALLOC_RESIZE(a, *out, cap, next);
                cap = next;
            }
            (*out)[n++] = (struct sessions_placeholder_run){
                .start = start, .id = p.id, .row = p.row, .col = p.col, .len = run};
        }
    }
    if (*out != nullptr && cap != n) {
        *out = ALLOC_RESIZE(a, *out, cap, n);
    }
    return n;
}
