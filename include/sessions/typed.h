// Typed programs (typed.c): what sessions says with a world program that draws cells rather than
// writing terminal bytes. A resident's menus in their popups (resident.h) and a native pane's
// program (ORD-157 item 1) both speak it: their cells arrive as roles.proto's Draw, the same words
// the window receives, and are written onto a screen here; the person's keys and clicks leave as
// roles.proto's Key and Mouse. One copy for both, so a pane draws what it's told exactly as a
// popup does.
#ifndef SESSIONS_TYPED_H
#define SESSIONS_TYPED_H

#include "base.h"
#include "language.h"
#include "platform.h"

#include "sessions/keys.h"
#include "sessions/screen_write.h"

struct sessions_mouse;

// A key as a typed program reads it (a new Key from a), false for one it is given none of: focus,
// a paste's start and end, the mouse, a key of the user's.
bool sessions_typed_key(struct allocator *a, platform_key_code key, struct lang_key **out);
// A click, drag, release or wheel at (x, y) in the program's screen as it reads it (a new Mouse
// from a).
struct lang_mouse *sessions_typed_mouse(struct allocator *a, const struct sessions_mouse *m, uint32_t x, uint32_t y);
// A colour as sessions holds it (8 for the default).
int32_t sessions_typed_colour(const struct lang_colour *c);

// Writes a Draw onto the target's screen, its ops in order:
// - Run: its cells from (col, row) in its style and link, as far as the row goes; wraps marks the
//   row as continuing on the next (a wrapped line), and a run reaching the row's end without it
//   marks it as not.
// - Clear: its box blanked in its background.
// - Scroll: the box's rows moved up (positive) or down, those uncovered blank; a box as wide as
//   the screen scrolls as a scroll region does.
// - Shift: one row's cells from col to right moved right (insert, positive) or left, those
//   uncovered blank.
// - RowSize: the row's line size.
// - Cursor: where it is, whether it shows, its shape, blinking and colour, applied last.
// - Sync: a synchronized update's start or end, as the terminals see it.
// ImagePlace is the caller's (a native pane's pictures, typed_images): it is passed to place, or
// passed over when place is nullptr. Without a Cursor the cursor goes back where it was.
typedef void sessions_typed_place_fn(struct sessions_screen_write *w, struct sessions_write_target *h,
                                     const struct lang_image_place *place, void *data);
void sessions_typed_draw(struct sessions_screen_write *w, struct sessions_write_target *h, const struct lang_draw *draw,
                         sessions_typed_place_fn *place, void *data);

#endif
