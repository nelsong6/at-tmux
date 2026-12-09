// house: counter
// Base64 as OSC 52 carries the clipboard: b64_ntop and b64_pton (compat/base64.c), whose rules
// decide which clipboard texts a program may set. A program's bytes are decoded here, so this file
// is counter code (kb c-world-zones-and-rules).
//
// From tmux's input.c:
// Copyright (c) 2007 Nicholas Marriott <nicholas.marriott@gmail.com>
// ISC licence: see COPYING.
#include "sessions/input.h"

#include <stdckdint.h>

static const char base64_alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
#define BASE64_PAD '='

static size_t base64_add(size_t a, size_t b) {
    size_t r;
    if (ckd_add(&r, a, b)) {
        fault("base64: %zu + %zu overflows", a, b);
    }
    return r;
}

static size_t base64_sub(size_t a, size_t b) {
    size_t r;
    if (ckd_sub(&r, a, b)) {
        fault("base64: %zu - %zu overflows", a, b);
    }
    return r;
}

// isspace in the C locale.
static bool base64_is_space(uint8_t c) {
    return c == ' ' || c == '\t' || c == '\n' || c == 0x0b || c == 0x0c || c == '\r';
}

// Where c is in the alphabet; 64 outside it.
static uint32_t base64_position(uint8_t c) {
    for (uint32_t i = 0; i < 64; i++) {
        if ((uint8_t)base64_alphabet[i] == c) {
            return i;
        }
    }
    return 64;
}

void sessions_base64_encode(str src, struct buf *out) {
    size_t i = 0;
    while (i < src.len) {
        size_t left = base64_sub(src.len, i);
        uint32_t b0 = (uint8_t)src.ptr[i];
        uint32_t b1 = left > 1 ? (uint8_t)src.ptr[base64_add(i, 1)] : 0u;
        uint32_t b2 = left > 2 ? (uint8_t)src.ptr[base64_add(i, 2)] : 0u;
        buf_put_byte(out, base64_alphabet[b0 >> 2u]);
        buf_put_byte(out, base64_alphabet[((b0 & 0x03u) << 4u) | (b1 >> 4u)]);
        if (left > 1) {
            buf_put_byte(out, base64_alphabet[((b1 & 0x0fu) << 2u) | (b2 >> 6u)]);
        } else {
            buf_put_byte(out, BASE64_PAD);
        }
        if (left > 2) {
            buf_put_byte(out, base64_alphabet[b2 & 0x3fu]);
        } else {
            buf_put_byte(out, BASE64_PAD);
        }
        i = base64_add(i, left > 3 ? 3 : left);
    }
}

// The next byte of src, NUL past its end (a C string's).
static uint8_t base64_next(str src, size_t *i) {
    uint8_t c = *i < src.len ? (uint8_t)src.ptr[*i] : 0;
    *i = base64_add(*i, 1);
    return c;
}

bool sessions_base64_decode(str src, size_t size, struct buf *out) {
    uint8_t *target = size == 0 ? nullptr : ALLOC_ZEROED(out->a, uint8_t, size);
    size_t tarindex = 0;
    int state = 0;
    size_t i = 0;
    uint8_t ch = 0;
    bool ok = false;

    while (i < src.len) {
        ch = base64_next(src, &i);
        if (ch == 0) {
            break;
        }
        if (base64_is_space(ch)) {
            continue;
        }
        if (ch == BASE64_PAD) {
            break;
        }
        uint32_t pos = base64_position(ch);
        if (pos == 64) {
            goto done;
        }
        if (tarindex >= size) {
            goto done;
        }
        switch (state) {
        case 0:
            target[tarindex] = (uint8_t)(pos << 2u);
            state = 1;
            break;
        case 1: {
            target[tarindex] = (uint8_t)((uint32_t)target[tarindex] | (pos >> 4u));
            uint8_t next = (uint8_t)((pos & 0x0fu) << 4u);
            size_t after = base64_add(tarindex, 1);
            if (after < size) {
                target[after] = next;
            } else if (next != 0) {
                goto done;
            }
            tarindex = after;
            state = 2;
            break;
        }
        case 2: {
            target[tarindex] = (uint8_t)((uint32_t)target[tarindex] | (pos >> 2u));
            uint8_t next = (uint8_t)((pos & 0x03u) << 6u);
            size_t after = base64_add(tarindex, 1);
            if (after < size) {
                target[after] = next;
            } else if (next != 0) {
                goto done;
            }
            tarindex = after;
            state = 3;
            break;
        }
        default:
            target[tarindex] = (uint8_t)((uint32_t)target[tarindex] | pos);
            tarindex = base64_add(tarindex, 1);
            state = 0;
            break;
        }
        ch = 0;
    }

    if (ch == BASE64_PAD) {
        uint8_t c = base64_next(src, &i);
        if (state == 0 || state == 1) {
            goto done;
        }
        if (state == 2) {
            // Any spaces, then a second =.
            while (c != 0 && base64_is_space(c)) {
                c = base64_next(src, &i);
            }
            if (c != BASE64_PAD) {
                goto done;
            }
            c = base64_next(src, &i);
        }
        while (c != 0) {
            if (!base64_is_space(c)) {
                goto done;
            }
            c = base64_next(src, &i);
        }
        // The bits past the last whole byte must be zero, or they would be a hidden channel.
        if (tarindex < size && target[tarindex] != 0) {
            goto done;
        }
    } else if (state != 0) {
        goto done;
    }
    buf_put(out, (str){(const char *)target, tarindex});
    ok = true;

done:
    if (target != nullptr) {
        ALLOC_DROP(out->a, target, size);
    }
    return ok;
}
