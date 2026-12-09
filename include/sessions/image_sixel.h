// Sixel images (image-sixel.c): parsing what a program sends, scaling to a terminal's cell size,
// printing back as sixel, and converting to and from pixels.
//
// A pixel holds its colour register plus one (0 is unset). Parsing keeps tmux's byte rules, a
// char being signed: a byte above 0x7f is skipped as a control would be.
#ifndef SESSIONS_IMAGE_SIXEL_H
#define SESSIONS_IMAGE_SIXEL_H

#include "base.h"

#define SESSIONS_SIXEL_WIDTH_LIMIT 10000U
#define SESSIONS_SIXEL_HEIGHT_LIMIT 10000U
#define SESSIONS_SIXEL_COLOUR_REGISTERS 1024U

// A row of pixels; len is tmux's x for the row.
struct sessions_sixel_line {
    uint16_t *data;
    size_t len;
};

// A sixel image (struct sixel_image). Its arrays are from a, and sessions_sixel_drop frees them.
struct sessions_sixel_image {
    struct allocator *a;
    uint32_t x;
    uint32_t y;
    uint32_t xpixel;
    uint32_t ypixel;
    bool set_ra;
    uint32_t ra_x;
    uint32_t ra_y;
    // Its colour registers; ncolours is tmux's ncolours.
    uint32_t *colours;
    size_t ncolours;
    uint32_t used_colours;
    uint32_t p2;
    uint32_t dx;
    uint32_t dy;
    uint32_t dc;
    // y lines.
    struct sessions_sixel_line *lines;
};

// An empty image with nothing allocated.
void sessions_sixel_init(struct sessions_sixel_image *si, struct allocator *a);
void sessions_sixel_drop(struct sessions_sixel_image *si);
// A deep copy into out, from a.
void sessions_sixel_copy(struct sessions_sixel_image *out, const struct sessions_sixel_image *si);
// Whether two images hold the same lines and colours.
bool sessions_sixel_lines_eq(const struct sessions_sixel_image *a, const struct sessions_sixel_image *b);
bool sessions_sixel_colours_eq(const struct sessions_sixel_image *a, const struct sessions_sixel_image *b);

// Parses a sixel image from its data after the DCS parameters, q... without the ST, into out;
// false (and nothing in out) if it isn't one (sixel_parse).
bool sessions_sixel_parse(struct allocator *a, str buf, uint32_t p2, uint32_t xpixel, uint32_t ypixel,
                          struct sessions_sixel_image *out);
// Its size in cells (sixel_size_in_cells).
void sessions_sixel_size_in_cells(const struct sessions_sixel_image *si, uint32_t *x, uint32_t *y);
// The register plus one at a pixel, 0 outside it.
uint16_t sessions_sixel_get_pixel(const struct sessions_sixel_image *si, uint32_t x, uint32_t y);
// The part at ox,oy, sx by sy cells, made for cells xpixel by ypixel (0 keeps its own), with its
// colours if asked, into out; false if ox,oy is outside it (sixel_scale).
bool sessions_sixel_scale(const struct sessions_sixel_image *si, uint32_t xpixel, uint32_t ypixel, uint32_t ox,
                          uint32_t oy, uint32_t sx, uint32_t sy, bool colours, struct sessions_sixel_image *out);
// Appends the image as sixel, ESC P 0;<p2> q ... ESC \, with another image's registers if map isn't
// nullptr; false, appending nothing, if it uses no colour (sixel_print).
bool sessions_sixel_print(const struct sessions_sixel_image *si, const struct sessions_sixel_image *map,
                          struct buf *out);
// The image as RGBA a row at a time, a pixel no sixel set transparent, into out (x * y * 4 bytes,
// from si's allocator; the caller drops it with ALLOC_DROP); false if it is empty
// (sixel_to_pixels).
bool sessions_sixel_to_pixels(const struct sessions_sixel_image *si, uint8_t **out, size_t *len);
// A register as 8-bit RGB (sixel_register_rgb).
void sessions_sixel_register_rgb(const struct sessions_sixel_image *si, uint32_t c, uint8_t rgb[3]);
// An image from RGB (bpp 3) or RGBA (bpp 4) pixels a row at a time, for cells xpixel by ypixel,
// into out; false if the pixels can't make one (sixel_from_pixels). A pixel less than half opaque
// is left out. Colours go in bins of 5 bits a channel; the 256 fullest become the palette, each
// its pixels' average, and every other bin takes the nearest.
bool sessions_sixel_from_pixels(struct allocator *a, const uint8_t *pixels, size_t len, uint32_t w, uint32_t h,
                                uint32_t bpp, uint32_t xpixel, uint32_t ypixel, struct sessions_sixel_image *out);

#endif
