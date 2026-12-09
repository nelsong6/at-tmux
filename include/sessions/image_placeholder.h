// Unicode placeholders (image-placeholder.c; kitty graphics, TMUX-215): a program transmits an image
// as a virtual placement (a=T with U=1, c and r the cells it fills), which draws nothing itself,
// then writes placeholder characters where it is to show: U+10EEEE, its foreground the image ID,
// then a diacritic for the row and one for the column of the image cell. The position is part of
// the text, so a resize, scroll, redraw or window switch carries it like any character. A
// placeholder is blank to the terminal, the image's cell drawn over it.
#ifndef SESSIONS_IMAGE_PLACEHOLDER_H
#define SESSIONS_IMAGE_PLACEHOLDER_H

#include "base.h"

#include "sessions/grid.h"

// The row and column diacritics in kitty's order: combining characters of class 230 without a
// decomposition, from Unicode 6.0.0 (kitty's gen/rowcolumn-diacritics.txt).
#define SESSIONS_IMAGE_DIACRITICS 297
extern const uint32_t sessions_image_diacritics[SESSIONS_IMAGE_DIACRITICS];

// The image cell a placeholder shows: the image ID from its foreground, the row and column from
// its first two diacritics, and whether it is complete (a placeholder missing a diacritic or an ID
// is blank but shows nothing).
struct sessions_image_placeholder {
    uint32_t id;
    uint32_t row;
    uint32_t col;
    bool complete;
};

// Whether a cell is a placeholder, and which image cell it shows in *out (image_placeholder_cell).
// out may be nullptr.
bool sessions_image_placeholder_cell(const struct sessions_grid_cell *gc, struct sessions_image_placeholder *out);
// The cell as the terminal gets it: a blank with the same background (image_placeholder_blank).
struct sessions_grid_cell sessions_image_placeholder_blank(const struct sessions_grid_cell *gc);

#endif
