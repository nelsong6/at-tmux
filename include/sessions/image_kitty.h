// A subset of the kitty graphics protocol (image-kitty.c; APC G ... ST): a program places an image
// by ID and deletes it by ID, and the screen keeps it, drawing it again over whatever is written
// under it (image.h). Supported:
//
// - a=T transmit and place at the cursor: f=24 (RGB) or f=32 (RGBA), s and v its size in pixels,
//   sent directly (t=d) and uncompressed, in chunks with m=1 on all but the last; c and r the
//   cells it fills; i the image ID, p a placement ID; C=1 leaves the cursor. With U=1 it is a
//   virtual placement instead, kept with c by r cells and shown only where the program writes
//   placeholders (image_placeholder.h).
// - a=d delete: d=i or d=I those with ID i, d=a or d=A (or none) all, virtual ones included.
// - a=q ask whether a=T would take these keys, without placing.
//
// q=1 answers only failures and q=2 nothing; nothing is answered without i. The images reach the
// client's terminal as sixel.
#ifndef SESSIONS_IMAGE_KITTY_H
#define SESSIONS_IMAGE_KITTY_H

#include "base.h"

#include "sessions/screen_write.h"

// The cell size in pixels when the window doesn't know its own (DEFAULT_XPIXEL, DEFAULT_YPIXEL).
#define SESSIONS_DEFAULT_XPIXEL 16U
#define SESSIONS_DEFAULT_YPIXEL 32U

// A transmission still arriving in chunks, a pane's (wp->kitty_data, wp->kitty_keys): its data
// so far and its first chunk's keys, while has_data.
struct sessions_kitty_state {
    bool has_data;
    struct buf data;
    bool has_keys;
    struct buf keys;
};

void sessions_kitty_state_init(struct sessions_kitty_state *st, struct allocator *a);
void sessions_kitty_state_drop(struct sessions_kitty_state *st);
// Drops a transmission still arriving (image_kitty_free).
void sessions_kitty_free(struct sessions_kitty_state *st);

// A command's keys, each the letter it is sent as (C is cc, U is u).
struct sessions_kitty_keys {
    uint8_t a;
    uint8_t d;
    uint8_t t;
    uint8_t o;
    uint32_t f;
    uint32_t i;
    uint32_t p;
    uint32_t s;
    uint32_t v;
    uint32_t c;
    uint32_t r;
    uint32_t cc;
    uint32_t q;
    uint32_t m;
    uint32_t u;
};

// Reads k=v,k=v: a key is one letter, a value a number or one letter (kitty_parse_keys).
// Unknown keys are read and ignored; false if malformed or a number is past u32.
bool sessions_kitty_parse_keys(str s, struct sessions_kitty_keys *out);

// Base64 as OpenBSD's b64_pton reads it, appended to out: white space skipped, = padding
// required to end a partial group, and the bits after the last byte zero; false otherwise.
bool sessions_kitty_b64_pton(str src, struct buf *out);

// A kitty graphics command, the APC string after its G, written to the screen (image_kitty).
// xpixel and ypixel are the window's cell size in pixels, 0 if unknown. The answer for the
// program, if any, is appended to reply; whether there is one.
bool sessions_image_kitty(struct sessions_kitty_state *st, struct sessions_screen_write *w,
                          struct sessions_write_target *h, uint32_t xpixel, uint32_t ypixel, str cmd,
                          struct buf *reply);

#endif
