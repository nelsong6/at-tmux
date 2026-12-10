// house: counter
// A native pane's pictures (native.h): the pixels its program stores (ImageStore), which come from
// outside, so this file is counter code (kb c-world-zones-and-rules), and the part of one a
// placement shows (ImagePlace), cut from them.
#include "sessions/native.h"

#include <stdckdint.h>

#include "sessions/image_sixel.h"

// Most a stored picture may be: a 4096-pixel square of RGBA, as a kitty transmission.
#define NATIVE_IMAGE_LIMIT (4096ULL * 4096ULL * 4ULL)

static uint64_t native_image_mul(uint64_t a, uint64_t b) {
    uint64_t r;
    if (ckd_mul(&r, a, b)) {
        fault("native image: %llu * %llu overflows", (unsigned long long)a, (unsigned long long)b);
    }
    return r;
}

static uint32_t native_image_add(uint32_t a, uint32_t b) {
    uint32_t r;
    if (ckd_add(&r, a, b)) {
        fault("native image: %u + %u overflows", a, b);
    }
    return r;
}

static uint32_t native_image_sub(uint32_t a, uint32_t b) {
    uint32_t r;
    if (ckd_sub(&r, a, b)) {
        fault("native image: %u - %u is below zero", a, b);
    }
    return r;
}

static uint64_t native_image_add64(uint64_t a, uint64_t b) {
    uint64_t r;
    if (ckd_add(&r, a, b)) {
        fault("native image: %llu + %llu overflows", (unsigned long long)a, (unsigned long long)b);
    }
    return r;
}

static size_t native_image_less(size_t a, size_t b) {
    size_t r;
    if (ckd_sub(&r, a, b)) {
        fault("native image: %zu - %zu is below zero", a, b);
    }
    return r;
}

static uint32_t native_image_min(uint32_t a, uint32_t b) {
    return a < b ? a : b;
}

static size_t native_image_find(const struct sessions_native_images *s, uint32_t id) {
    for (size_t i = 0; i < s->len; i++) {
        if (s->items[i].id == id) {
            return i;
        }
    }
    return s->len;
}

bool sessions_native_image_store(struct allocator *a, struct sessions_native_images *s,
                                 const struct lang_image_store *store, str *why) {
    uint32_t bpp = 0;
    switch (store->format) {
    case lang_pixel_format_rgba:
        bpp = 4;
        break;
    case lang_pixel_format_rgb:
        bpp = 3;
        break;
    }
    if (bpp == 0) {
        *why = STR("its pixels are in no format this build reads");
        return false;
    }
    if (store->width == 0 || store->height == 0 || store->cols == 0 || store->rows == 0) {
        *why = STR("it is empty, or fills no cells");
        return false;
    }
    uint64_t want = native_image_mul(native_image_mul(store->width, store->height), bpp);
    if (want > NATIVE_IMAGE_LIMIT || want != (uint64_t)store->pixels.len) {
        *why = STR("its pixels aren't width by height of its format, or are past 4096 by 4096");
        return false;
    }
    if (store->cols > store->width || store->rows > store->height) {
        *why = STR("it fills more cells than it has pixels");
        return false;
    }
    size_t at = native_image_find(s, store->id);
    if (at == s->len) {
        if (s->len == s->cap) {
            size_t cap = s->cap == 0 ? 4 : (size_t)native_image_mul(s->cap, 2);
            s->items = s->items == nullptr ? ALLOC(a, struct sessions_native_image, cap)
                                           : ALLOC_RESIZE(a, s->items, s->cap, cap);
            s->cap = cap;
        }
        at = s->len;
        s->len++;
        s->items[at] = (struct sessions_native_image){.id = store->id};
        buf_init(&s->items[at].pixels, a);
    }
    struct sessions_native_image *im = &s->items[at];
    buf_clear(&im->pixels);
    buf_put(&im->pixels, store->pixels);
    im->width = store->width;
    im->height = store->height;
    im->bpp = bpp;
    im->cols = store->cols;
    im->rows = store->rows;
    return true;
}

void sessions_native_image_drop(struct sessions_native_images *s, uint32_t id) {
    size_t at = native_image_find(s, id);
    if (at == s->len) {
        return;
    }
    buf_drop(&s->items[at].pixels);
    // The last takes its place: the order is no one's.
    s->len = native_image_less(s->len, 1);
    s->items[at] = s->items[s->len];
}

void sessions_native_images_drop(struct allocator *a, struct sessions_native_images *s) {
    for (size_t i = 0; i < s->len; i++) {
        buf_drop(&s->items[i].pixels);
    }
    if (s->items != nullptr) {
        ALLOC_DROP(a, s->items, s->cap);
    }
    *s = (struct sessions_native_images){0};
}

bool sessions_native_image_cut(struct allocator *a, const struct sessions_native_images *s,
                               const struct lang_image_place *place, struct sessions_native_cut *out) {
    size_t at = native_image_find(s, place->id);
    if (at == s->len) {
        return false;
    }
    const struct sessions_native_image *im = &s->items[at];
    if (place->src_col >= im->cols || place->src_row >= im->rows) {
        return false;
    }
    // Each of its cells' pixels, and the cells shown: to its edge when none are said.
    uint32_t cw = im->width / im->cols;
    uint32_t ch = im->height / im->rows;
    uint32_t left = native_image_sub(im->cols, place->src_col);
    uint32_t down = native_image_sub(im->rows, place->src_row);
    uint32_t cols = place->cols == 0 ? left : native_image_min(place->cols, left);
    uint32_t rows = place->rows == 0 ? down : native_image_min(place->rows, down);
    uint32_t x0 = (uint32_t)native_image_mul(place->src_col, cw);
    uint32_t y0 = (uint32_t)native_image_mul(place->src_row, ch);
    // The last cell of the picture takes the pixels its division left over.
    uint32_t end_col = native_image_add(place->src_col, cols);
    uint32_t end_row = native_image_add(place->src_row, rows);
    uint32_t x1 = end_col == im->cols ? im->width : (uint32_t)native_image_mul(end_col, cw);
    uint32_t y1 = end_row == im->rows ? im->height : (uint32_t)native_image_mul(end_row, ch);
    uint32_t pw = native_image_sub(x1, x0);
    uint32_t ph = native_image_sub(y1, y0);
    if (pw == 0 || ph == 0) {
        return false;
    }
    buf_init(&out->pixels, a);
    size_t row_bytes = (size_t)native_image_mul(pw, im->bpp);
    for (uint32_t y = y0; y < y1; y++) {
        size_t from = (size_t)native_image_mul(native_image_add64(native_image_mul(y, im->width), x0), im->bpp);
        buf_put(&out->pixels, str_slice(buf_str(&im->pixels), from, row_bytes));
    }
    out->width = pw;
    out->height = ph;
    out->bpp = im->bpp;
    const uint8_t *px = (const uint8_t *)out->pixels.ptr;
    if (!sessions_sixel_from_pixels(a, px, out->pixels.len, pw, ph, im->bpp, cw, ch, &out->sixel)) {
        buf_drop(&out->pixels);
        return false;
    }
    return true;
}
