// Drawing a format's styled text into a screen (format_draw.c, tmux's format-draw.c), with its
// ranges (where a click on the status bar lands), and measuring and trimming expanded text with its
// #[...] styles and ## escapes taken into account.
//
// sessions_format_draw writes cells through the screen writer and parses styles with style.c: it
// builds a screen for each part (left, centre, right, the absolute centre, the list, its markers,
// what follows the list), then copies them into place, trimming to fit and keeping a list's focus
// in view. Measuring and trimming need only each character's width.
#ifndef SESSIONS_FORMAT_DRAW_H
#define SESSIONS_FORMAT_DRAW_H

#include "base.h"

#include "sessions/grid.h"
#include "sessions/screen_write.h"
#include "sessions/style.h"

// The width of expanded text, #[...] taken out and ## counted as one (format_width).
uint32_t sessions_format_width(str expanded);
// Where a line of at most limit columns can end at a word (format_break): the column of the last
// space at or before limit and after the first `after` columns, or 0.
uint32_t sessions_format_break(str expanded, uint32_t limit, uint32_t after);
// The first limit columns of expanded text, its styles kept (format_trim_left), appended to out. A
// run of #s is copied whole but counts its escaped width, since drawing does the escaping.
void sessions_format_trim_left(str expanded, uint32_t limit, struct buf *out);
// The last limit columns of expanded text, its styles kept (format_trim_right), appended to out.
void sessions_format_trim_right(str expanded, uint32_t limit, struct buf *out);
// Text padded with spaces to a width, after it, or with before in front of it (utf8_padcstr,
// utf8_rpadcstr), appended to out.
void sessions_format_pad(str s, uint32_t width, bool before, struct buf *out);

// Where format_draw's ranges landed: a list of style ranges from a.
struct sessions_style_ranges {
    struct allocator *a;
    struct sessions_style_range *items;
    size_t len;
    size_t cap;
};

void sessions_style_ranges_init(struct sessions_style_ranges *r, struct allocator *a);
void sessions_style_ranges_drop(struct sessions_style_ranges *r);

// Draws expanded text from the cursor in available columns over base, adding where each range
// (`#[range=...]`) landed to ranges if given (nullptr for none), and leaves the cursor where it was
// (format_draw). Text with a style missing its ] draws nothing. Its screens are from a.
//
// format_draw's default_colours is left out: every caller passed 0.
void sessions_format_draw_text(struct allocator *a, struct sessions_screen_write *w, struct sessions_write_target *h,
                               const struct sessions_grid_cell *base, uint32_t available, str expanded,
                               struct sessions_style_ranges *ranges);

#endif
