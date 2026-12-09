// house: counter
// The kitty graphics protocol's subset: reading the keys and base64 a program sends, which reads
// bytes from a pane, so this file is counter code (kb c-world-zones-and-rules); decoding,
// placing and deleting.
//
// From tmux's image-kitty.c:
// Copyright (c) 2026 Nelson Grip
// ISC licence: see COPYING.
#include "sessions/image_kitty.h"

#include <stdckdint.h>

// Most a transmission may be once decoded: a 4096-pixel square of RGBA.
#define KITTY_DATA_LIMIT (4096ULL * 4096ULL * 4ULL)

static size_t kitty_add(size_t a, size_t b) {
    size_t r;
    if (ckd_add(&r, a, b)) {
        fault("kitty: %zu + %zu overflows", a, b);
    }
    return r;
}

static size_t kitty_sub(size_t a, size_t b) {
    size_t r;
    if (ckd_sub(&r, a, b)) {
        fault("kitty: %zu - %zu is below zero", a, b);
    }
    return r;
}

void sessions_kitty_state_init(struct sessions_kitty_state *st, struct allocator *a) {
    st->has_data = false;
    st->has_keys = false;
    buf_init(&st->data, a);
    buf_init(&st->keys, a);
}

void sessions_kitty_state_drop(struct sessions_kitty_state *st) {
    buf_drop(&st->data);
    buf_drop(&st->keys);
    st->has_data = false;
    st->has_keys = false;
}

void sessions_kitty_free(struct sessions_kitty_state *st) {
    buf_clear(&st->data);
    buf_clear(&st->keys);
    st->has_data = false;
    st->has_keys = false;
}

static bool kitty_digit(char c) {
    return c >= '0' && c <= '9';
}

bool sessions_kitty_parse_keys(str s, struct sessions_kitty_keys *out) {
    struct sessions_kitty_keys k = {.a = 't', .t = 'd', .f = 32};
    size_t cp = 0;
    while (cp < s.len) {
        if (kitty_sub(s.len, cp) < 3 || s.ptr[kitty_add(cp, 1)] != '=') {
            return false;
        }
        char key = s.ptr[cp];
        cp = kitty_add(cp, 2);
        uint64_t n;
        if (kitty_digit(s.ptr[cp])) {
            n = 0;
            while (cp < s.len && kitty_digit(s.ptr[cp])) {
                // A number past u32 is refused, however long.
                if (n <= UINT32_MAX) {
                    n = n * 10U + (uint64_t)(s.ptr[cp] - '0');
                }
                cp++;
            }
            if (n > UINT32_MAX) {
                return false;
            }
        } else {
            n = (uint8_t)s.ptr[cp];
            cp++;
        }
        uint32_t n32 = (uint32_t)n;
        switch (key) {
        case 'a':
            k.a = (uint8_t)n;
            break;
        case 'd':
            k.d = (uint8_t)n;
            break;
        case 't':
            k.t = (uint8_t)n;
            break;
        case 'o':
            k.o = (uint8_t)n;
            break;
        case 'f':
            k.f = n32;
            break;
        case 'i':
            k.i = n32;
            break;
        case 'p':
            k.p = n32;
            break;
        case 's':
            k.s = n32;
            break;
        case 'v':
            k.v = n32;
            break;
        case 'c':
            k.c = n32;
            break;
        case 'r':
            k.r = n32;
            break;
        case 'C':
            k.cc = n32;
            break;
        case 'q':
            k.q = n32;
            break;
        case 'm':
            k.m = n32;
            break;
        case 'U':
            k.u = n32;
            break;
        default:
            // X, Y, z and the rest change nothing here.
            break;
        }
        if (cp < s.len) {
            if (s.ptr[cp] != ',') {
                return false;
            }
            cp++;
        }
    }
    *out = k;
    return true;
}

// No error: success.
static const str kitty_ok = {0};

// The answer, if the program asked for one: none without an ID (kitty_reply).
static bool kitty_reply(const struct sessions_kitty_keys *k, str error, struct buf *out) {
    if (k->i == 0 || k->q >= 2 || (error.ptr == nullptr && k->q == 1)) {
        return false;
    }
    str e = error.ptr == nullptr ? STR("OK") : error;
    if (k->p != 0) {
        buf_format(out, "_Gi=%u,p=%u;%.*s\\", k->i, k->p, (int)e.len, e.ptr);
    } else {
        buf_format(out, "_Gi=%u;%.*s\\", k->i, (int)e.len, e.ptr);
    }
    return true;
}

// Whether keys describe an image the screen can take; why not if not (kitty_check).
static str kitty_check(const struct sessions_kitty_keys *k) {
    if (k->t != 'd') {
        return STR("ENOTSUP:only direct transmission (t=d)");
    }
    if (k->o != 0) {
        return STR("ENOTSUP:no compression");
    }
    if (k->f != 24 && k->f != 32) {
        return STR("ENOTSUP:only f=24 and f=32");
    }
    if (k->s == 0 || k->v == 0) {
        return STR("EINVAL:s and v are needed");
    }
    uint64_t n;
    if (ckd_mul(&n, (uint64_t)k->s, (uint64_t)k->v) || ckd_mul(&n, n, (uint64_t)(k->f / 8U)) ||
        n > KITTY_DATA_LIMIT) {
        return STR("EFBIG:image too large");
    }
    if (k->u == 1 && (k->i == 0 || k->c == 0 || k->r == 0)) {
        return STR("EINVAL:U=1 needs i, c and r");
    }
    return kitty_ok;
}

static bool kitty_space(uint8_t c) {
    return c == ' ' || (c >= 9 && c <= 13);
}

// A base64 character's value, or -1.
static int32_t kitty_b64_value(uint8_t c) {
    if (c >= 'A' && c <= 'Z') {
        return c - 'A';
    }
    if (c >= 'a' && c <= 'z') {
        return c - 'a' + 26;
    }
    if (c >= '0' && c <= '9') {
        return c - '0' + 52;
    }
    if (c == '+') {
        return 62;
    }
    if (c == '/') {
        return 63;
    }
    return -1;
}

bool sessions_kitty_b64_pton(str src, struct buf *out) {
    uint32_t state = 0;
    uint32_t acc = 0;
    size_t i = 0;
    while (i < src.len) {
        uint8_t c = (uint8_t)src.ptr[i];
        i++;
        if (kitty_space(c)) {
            continue;
        }
        if (c == '=') {
            // Padding: only after two or three characters of a group.
            if (state == 0 || state == 1) {
                return false;
            }
            if (state == 2) {
                while (i < src.len && kitty_space((uint8_t)src.ptr[i])) {
                    i++;
                }
                if (i >= src.len || src.ptr[i] != '=') {
                    return false;
                }
                i++;
                if ((acc & 0xfU) != 0) {
                    return false;
                }
            } else if ((acc & 0x3U) != 0) {
                return false;
            }
            for (; i < src.len; i++) {
                if (!kitty_space((uint8_t)src.ptr[i])) {
                    return false;
                }
            }
            return true;
        }
        int32_t v = kitty_b64_value(c);
        if (v < 0) {
            return false;
        }
        acc = (acc << 6U) | (uint32_t)v;
        state++;
        if (state == 2) {
            buf_put_byte(out, (char)(uint8_t)(acc >> 4U));
        } else if (state == 3) {
            buf_put_byte(out, (char)(uint8_t)(acc >> 2U));
        } else if (state == 4) {
            buf_put_byte(out, (char)(uint8_t)acc);
            state = 0;
            acc = 0;
        }
        acc &= 0xffU;
    }
    return state == 0;
}

// The pixels a cell is for this image: what makes it fill c by r cells (kitty_cell_size). As
// tmux's, the sums wrap; a cell size of 0 is refused by sessions_sixel_from_pixels.
static void kitty_cell_size(uint32_t wx, uint32_t wy, const struct sessions_kitty_keys *k, uint32_t *x, uint32_t *y) {
    *x = wx != 0 ? wx : SESSIONS_DEFAULT_XPIXEL;
    *y = wy != 0 ? wy : SESSIONS_DEFAULT_YPIXEL;
    if (k->c != 0) {
        *x = (k->s + k->c - 1U) / k->c;
    }
    if (k->r != 0) {
        *y = (k->v + k->r - 1U) / k->r;
    }
}

// Decodes a transmission and places it (kitty_place); the error, or kitty_ok.
static str kitty_place(struct sessions_screen_write *w, struct sessions_write_target *h, uint32_t wx,
                               uint32_t wy, const struct sessions_kitty_keys *k, str payload) {
    str e = kitty_check(k);
    if (e.ptr != nullptr) {
        return e;
    }
    uint32_t bpp = k->f / 8U;
    // kitty_check bounded s * v * bpp.
    size_t want = (size_t)((uint64_t)k->s * k->v * bpp);
    struct allocator *a = h->screen->a;
    struct buf pixels;
    buf_init(&pixels, a);
    if (!sessions_kitty_b64_pton(payload, &pixels) || pixels.len != want) {
        buf_drop(&pixels);
        return STR("EINVAL:the data is not s*v pixels");
    }
    uint32_t xpixel;
    uint32_t ypixel;
    kitty_cell_size(wx, wy, k, &xpixel, &ypixel);
    struct sessions_sixel_image si;
    const uint8_t *px = (const uint8_t *)pixels.ptr;
    if (!sessions_sixel_from_pixels(a, px, pixels.len, k->s, k->v, bpp, xpixel, ypixel, &si)) {
        buf_drop(&pixels);
        return STR("EINVAL:bad image");
    }
    if (k->u == 1) {
        // The pixels stay with the image, for an at-protocol client.
        sessions_screen_write_place_image_virtual(w, h, si, k->i, px, pixels.len, k->s, k->v, bpp, k->c, k->r);
    } else {
        sessions_screen_write_place_image(w, h, si, k->i, k->p, k->cc == 1, px, pixels.len, k->s, k->v, bpp);
    }
    buf_drop(&pixels);
    return kitty_ok;
}

// Runs one complete command (kitty_run); whether it answered.
static bool kitty_run(struct sessions_screen_write *w, struct sessions_write_target *h, uint32_t wx, uint32_t wy,
                      const struct sessions_kitty_keys *k, str payload, struct buf *reply) {
    str error;
    switch (k->a) {
    case 'T':
        error = kitty_place(w, h, wx, wy, k, payload);
        break;
    case 'q':
        error = kitty_check(k);
        break;
    case 'd':
        if (k->d == 0 || k->d == 'a' || k->d == 'A') {
            sessions_screen_write_delete_images(w, h, true, 0);
        } else if (k->d == 'i' || k->d == 'I') {
            sessions_screen_write_delete_images(w, h, false, k->i);
        }
        // Deleting answers nothing, as in kitty.
        return false;
    default:
        error = STR("ENOTSUP:only a=T, a=d and a=q");
        break;
    }
    return kitty_reply(k, error, reply);
}

bool sessions_image_kitty(struct sessions_kitty_state *st, struct sessions_screen_write *w,
                          struct sessions_write_target *h, uint32_t xpixel, uint32_t ypixel, str cmd,
                          struct buf *reply) {
    size_t semi = str_find(cmd, STR(";"));
    str keys = cmd;
    str payload = str_slice(cmd, cmd.len, 0);
    if (semi != cmd.len) {
        keys = str_slice(cmd, 0, semi);
        size_t after = kitty_add(semi, 1);
        payload = str_slice(cmd, after, kitty_sub(cmd.len, after));
    }
    struct sessions_kitty_keys k;
    if (!sessions_kitty_parse_keys(keys, &k)) {
        sessions_kitty_free(st);
        return false;
    }
    // A later chunk carries only m (and q); the first one's keys stand.
    if (!st->has_data && k.m == 1) {
        st->has_data = true;
        buf_clear(&st->data);
        st->has_keys = true;
        buf_clear(&st->keys);
        buf_put(&st->keys, keys);
    }
    if (st->has_data) {
        struct sessions_kitty_keys first = {0};
        if ((uint64_t)kitty_add(st->data.len, payload.len) > KITTY_DATA_LIMIT / 3U * 4U + 4U) {
            if (!st->has_keys || !sessions_kitty_parse_keys(buf_str(&st->keys), &first)) {
                first = (struct sessions_kitty_keys){0};
            }
            sessions_kitty_free(st);
            return kitty_reply(&first, STR("EFBIG:image too large"), reply);
        }
        buf_put(&st->data, payload);
        if (k.m == 1) {
            return false;
        }
        if (!st->has_keys || !sessions_kitty_parse_keys(buf_str(&st->keys), &first)) {
            sessions_kitty_free(st);
            return false;
        }
        // The data is taken, so a command the placing starts begins afresh.
        struct buf data = st->data;
        buf_init(&st->data, data.a);
        sessions_kitty_free(st);
        bool answered = kitty_run(w, h, xpixel, ypixel, &first, buf_str(&data), reply);
        buf_drop(&data);
        return answered;
    }
    return kitty_run(w, h, xpixel, ypixel, &k, payload, reply);
}
