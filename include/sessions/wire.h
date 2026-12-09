// The move's encoding of what the screen owns (server-upgrade.c's upw_* and upr_*), byte for byte:
// little-endian u32 and u64, data as a u32 length and its bytes, a string as data or UINT32_MAX for
// none, an object as data. A reader keeps tmux's error flag: a read past the end sets it and gives
// zeroes, and an object that ends early reads as zeroes without it.
//
// The grid's, the cell's and the images' records are written here; the move carries each as one
// object (sessions_wire_put_data of the bytes, which is upw_obj's encoding).
#ifndef SESSIONS_WIRE_H
#define SESSIONS_WIRE_H

#include "base.h"

#include "sessions/grid.h"
#include "sessions/utf8.h"

struct sessions_hyperlinks;

// Writing appends to a buf.
void sessions_wire_put_u32(struct buf *w, uint32_t v);
void sessions_wire_put_u64(struct buf *w, uint64_t v);
void sessions_wire_put_data(struct buf *w, str d);
// A string, or none when s is nullptr.
void sessions_wire_put_str(struct buf *w, const str *s);
// An object: another writer's bytes as data (upw_obj).
void sessions_wire_put_obj(struct buf *w, const struct buf *o);
// A character's bytes and width (upw_utf8).
void sessions_wire_put_utf8(struct buf *w, const struct sessions_utf8_data *ud);
// A hyperlink goes by its URI and ID, or two nones (upw_link).
void sessions_wire_put_link(struct buf *w, const struct sessions_hyperlinks *hl, uint32_t link);
// A cell (upw_cell).
void sessions_wire_put_cell(struct buf *w, const struct sessions_hyperlinks *hl, const struct sessions_grid_cell *gc);

// A reader over bytes someone else owns.
struct sessions_wire_reader {
    str p;
    bool error;
};

struct sessions_wire_reader sessions_wire_reader_init(str p);
// How many bytes are left.
size_t sessions_wire_left(const struct sessions_wire_reader *r);
uint32_t sessions_wire_get_u32(struct sessions_wire_reader *r);
uint64_t sessions_wire_get_u64(struct sessions_wire_reader *r);
// Data, empty when absent (upr_data): a view of the reader's bytes.
str sessions_wire_get_data(struct sessions_wire_reader *r);
// A string, a view of the reader's bytes; false for none (upr_str).
bool sessions_wire_get_str(struct sessions_wire_reader *r, str *out);
// An object's reader, carrying this one's error (upr_obj).
struct sessions_wire_reader sessions_wire_get_obj(struct sessions_wire_reader *r);
// A character (upr_utf8): more bytes than a character holds is an error.
struct sessions_utf8_data sessions_wire_get_utf8(struct sessions_wire_reader *r);
// A hyperlink, put into hl; 0 for none or with no set (upr_link).
uint32_t sessions_wire_get_link(struct sessions_wire_reader *r, struct sessions_hyperlinks *hl);
// A cell (upr_cell).
void sessions_wire_get_cell(struct sessions_wire_reader *r, struct sessions_hyperlinks *hl,
                            struct sessions_grid_cell *gc);

#endif
