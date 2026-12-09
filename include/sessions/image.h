// Pictures a program places in its pane (image.c, image-sixel.c, image-kitty.c,
// image-placeholder.c): part of the screen, carried with it by the move.
//
// A screen keeps three lists: its images (sixel, which go when their rows are written over, and
// placed kitty images, which stay until the program deletes them), those put aside while the
// alternate screen is on, and virtual placements shown where placeholders are. Each list keeps its
// 20 newest.
//
// An image that goes while a terminal speaking at-protocol may hold its picture is told to the
// dialect (draw_dialect_drop in tmux): here its ID is queued process-wide, and whoever owns the
// dialect drains the queue each loop pass (sessions_take_dropped_pictures). A screen dropped drops
// its images the same way.
#ifndef SESSIONS_IMAGE_H
#define SESSIONS_IMAGE_H

#include "base.h"

#include "sessions/image_sixel.h"
#include "sessions/wire.h"

// The images one screen keeps: storing another frees that screen's oldest.
#define SESSIONS_MAX_IMAGE_COUNT 20
// The virtual placements one screen keeps.
#define SESSIONS_MAX_VIRTUAL_IMAGE_COUNT 20

// The pictures gone since the last call, for the at-protocol dialect to drop: their IDs in *out,
// from a (the caller drops them with ALLOC_DROP and the count returned; nullptr when none).
size_t sessions_take_dropped_pictures(struct allocator *a, uint32_t **out);
// An at-protocol ID no other image in the server has (image_virtual_next_at_id).
uint32_t sessions_image_next_at_id(void);
// An ID carried by the move is in use: none given later is the same (image_at_id_taken,
// draw_picture_id_taken).
void sessions_image_at_id_taken(uint32_t id);

// struct image. It owns its sixel, its fallback and its pixels.
struct sessions_image {
    struct sessions_sixel_image data;
    // The text drawn for a terminal that takes no images; none for a virtual placement.
    bool has_fallback;
    struct buf fallback;
    uint32_t px;
    uint32_t py;
    uint32_t sx;
    uint32_t sy;
    // A placed image (kitty graphics) is the program's until it deletes it: text written or
    // cleared over it draws it again rather than freeing it. A sixel image goes with its rows.
    bool placed;
    uint32_t id;
    uint32_t placement;
    // Its pixels as the program sent them, for a client speaking at-protocol (npixels bytes, from
    // the sixel's allocator): width, height, bytes a pixel, and the cells they fill.
    bool has_pixels;
    uint8_t *pixels;
    size_t npixels;
    uint32_t pwidth;
    uint32_t pheight;
    uint32_t pbpp;
    uint32_t pcols;
    uint32_t prows;
    // The ID at-protocol terminals know it by, unique in the server; 0 until one is needed.
    uint32_t at_id;
    // The number the core names it by (ImageId, what a terminal command carries for it), unique in
    // the process; not carried by the move.
    uint32_t serial;
};

// Gives it the program's pixels (w by h, bpp bytes each, filling cols by rows), replacing any it
// had.
void sessions_image_set_pixels(struct sessions_image *im, str pixels, uint32_t w, uint32_t h, uint32_t bpp,
                               uint32_t cols, uint32_t rows);
// Gives it an at-protocol ID and its pixels from its sixel if it lacks them (a placed or sixel
// image, or a virtual one from a build that didn't keep them); false if it has no pixels to give
// (image_pixels).
bool sessions_image_ensure_pixels(struct sessions_image *im);

// One of a screen's lists of images.
struct sessions_image_list {
    struct sessions_image *items;
    size_t len;
    size_t cap;
};

// A screen's images. Each image's picture is dropped once, when it goes.
struct sessions_images {
    struct allocator *a;
    struct sessions_image_list images;
    struct sessions_image_list saved;
    struct sessions_image_list virtual_images;
};

void sessions_images_init(struct sessions_images *ims, struct allocator *a);
// Frees every image, queueing each picture's drop (image_free_screen and
// image_virtual_free_all).
void sessions_images_drop(struct sessions_images *ims);

// Frees the screen's images; whether there were any (image_free_all).
bool sessions_images_free_all(struct sessions_images *ims);
// Puts the images aside while the alternate screen is on (image_save).
void sessions_images_save(struct sessions_images *ims);
// Frees the alternate screen's images and brings back those put aside (image_restore).
void sessions_images_restore(struct sessions_images *ims);
// Frees every image, those put aside too (image_free_screen).
void sessions_images_free_screen(struct sessions_images *ims);
// Keeps a sixel image at the cursor, taking si (image_store); its index.
size_t sessions_images_store(struct sessions_images *ims, struct sessions_sixel_image si, uint32_t cx, uint32_t cy);
// Places an image at the cursor for the program to keep (kitty graphics), taking si: any with the
// same ID go first, all its placements or only the one with the same placement ID. Its index, and
// in *replaced whether one went (image_place).
size_t sessions_images_place(struct sessions_images *ims, struct sessions_sixel_image si, uint32_t cx, uint32_t cy,
                             uint32_t id, uint32_t placement, bool *replaced);
// Deletes the placed images with an ID, or all; whether any went (image_delete).
bool sessions_images_delete(struct sessions_images *ims, bool all, uint32_t id);
// Rows written over or cleared: a sixel image on them goes, a placed one stays to be drawn again;
// whether to redraw (image_check_line).
bool sessions_images_check_line(struct sessions_images *ims, uint32_t py, uint32_t ny);
// Cells written over: as check_line for those cells (image_check_area).
bool sessions_images_check_area(struct sessions_images *ims, uint32_t px, uint32_t py, uint32_t nx, uint32_t ny);
// Part of rows cleared, inserted into or deleted from: a sixel image on those rows goes; a placed
// one is drawn again only if the cells were its own (image_check_cells).
bool sessions_images_check_cells(struct sessions_images *ims, uint32_t px, uint32_t py, uint32_t nx, uint32_t ny);
// The screen cleared: sixel images go, placed ones stay (image_clear).
bool sessions_images_clear(struct sessions_images *ims);
// Rows upper to lower moved by delta: a placed image wholly inside moves with them and goes if
// they take it out; one partly inside goes, as does a sixel image on any of them
// (image_move_rows).
bool sessions_images_move_rows(struct sessions_images *ims, uint32_t upper, uint32_t lower, int32_t delta);
// The screen scrolled up lines: images move up, those wholly off go, one partly off is cut to what
// remains (image_scroll_up).
bool sessions_images_scroll_up(struct sessions_images *ims, uint32_t lines);

// The virtual image with an ID, or nullptr (image_virtual_find).
struct sessions_image *sessions_images_virtual_find(const struct sessions_images *ims, uint32_t id);
// Keeps an image as a virtual placement, taking si, replacing one with the same ID; the pixels (w
// by h, bpp bytes each, filling cols by rows; none when pixels is nullptr) are kept for
// at-protocol. Whether one was replaced (image_virtual_place).
bool sessions_images_virtual_place(struct sessions_images *ims, struct sessions_sixel_image si, uint32_t id,
                                   const uint8_t *pixels, size_t npixels, uint32_t w, uint32_t h, uint32_t bpp,
                                   uint32_t cols, uint32_t rows);
// Deletes the virtual image with an ID, or all; whether any went (image_virtual_delete).
bool sessions_images_virtual_delete(struct sessions_images *ims, bool all, uint32_t id);
// Frees every virtual image (image_virtual_free_all).
void sessions_images_virtual_free_all(struct sessions_images *ims);

// Where a restored image went: its list (0 images, 1 saved, 2 virtual) and index, or not present
// if its record couldn't be read.
struct sessions_image_slot {
    bool present;
    uint8_t which;
    size_t index;
};

// The images for the move, each as the sixel it is drawn with, appended to out as one object's
// bytes; the IDs and pixels go to ids, one record an image written (image_upgrade_save).
void sessions_images_upgrade_save(const struct sessions_images *ims, struct buf *ids, struct buf *out);
// The images from the move's object (image_upgrade_restore): for each record, where it went, in
// *slots (from ims's allocator; the count returned, and the caller drops them), for
// sessions_images_upgrade_restore_ids.
size_t sessions_images_upgrade_restore(struct sessions_images *ims, struct sessions_wire_reader *r,
                                       struct sessions_image_slot **slots);
// The IDs and pixels the restored images had, in the order written (image_upgrade_restore_ids).
void sessions_images_upgrade_restore_ids(struct sessions_images *ims, struct sessions_wire_reader *r,
                                         const struct sessions_image_slot *slots, size_t nslots);
// Virtual images' pixels for the move, after the screen's other state, appended to out as one
// object's bytes (image_upgrade_save_pixels).
void sessions_images_upgrade_save_pixels(const struct sessions_images *ims, struct buf *out);
// image_upgrade_restore_pixels.
void sessions_images_upgrade_restore_pixels(struct sessions_images *ims, struct sessions_wire_reader *r);

// A run of neighbouring complete placeholders of one image row on a line, to draw as one image
// (tty_draw_placeholders' search; the drawing is the terminal's).
struct sessions_placeholder_run {
    // Its first cell's offset from the part of the line asked about.
    uint32_t start;
    uint32_t id;
    uint32_t row;
    uint32_t col;
    uint32_t len;
};

struct sessions_screen;

// The runs of placeholders on part of a visible line, px,py and nx cells, whose image the screen
// has, in *out (from a; the count returned, and the caller drops them; nullptr when none).
size_t sessions_placeholder_runs(struct allocator *a, const struct sessions_screen *s, uint32_t px, uint32_t py,
                                 uint32_t nx, struct sessions_placeholder_run **out);

// The text placeholder for an image sx by sy cells, appended to out (image_fallback).
void sessions_image_fallback(uint32_t sx, uint32_t sy, struct buf *out);

#endif
