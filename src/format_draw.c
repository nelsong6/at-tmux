// Drawing a format's styled text into a screen, with its ranges (where a click on the status bar
// lands), and measuring and trimming expanded text with its #[...] styles and ## escapes taken
// into account. Drawing builds a screen for each part (left, centre, right, the absolute centre,
// the list, its markers, what follows the list), then copies them into place, trimming to fit and
// keeping a list's focus in view.
//
// From tmux's format-draw.c:
// Copyright (c) 2019 Nicholas Marriott <nicholas.marriott@gmail.com>
// ISC licence: see COPYING.
#include "sessions/format_draw.h"

#include "sessions/format.h"
#include "sessions/screen.h"
#include "sessions/utf8.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

// ---------------------------------------------------------------------------------------------
// Measuring and trimming.
// ---------------------------------------------------------------------------------------------

// The byte at i, 0 past the end.
static uint8_t format_draw_at(str s, size_t i) {
    return i < s.len ? (uint8_t)s.ptr[i] : 0;
}

// The width and count of leading #s, and where the text goes on (format_leading_hashes): an odd
// count before [ is a style, so the text goes on at its last #; an even count is all escaped #s.
static void format_draw_leading_hashes(str s, size_t at, size_t *n_out, uint32_t *width_out, size_t *next) {
    size_t n = 0;
    while (format_draw_at(s, at + n) == '#') {
        n++;
    }
    *n_out = n;
    if (n == 0) {
        *width_out = 0;
        *next = at;
        return;
    }
    if (format_draw_at(s, at + n) != '[') {
        *width_out = (uint32_t)(n % 2 == 0 ? n / 2 : n / 2 + 1);
        *next = at + n;
        return;
    }
    *width_out = (uint32_t)(n / 2);
    // All escaped: not a style, the text goes on at the [. A style: it goes on at its #.
    *next = n % 2 == 0 ? at + n : at + n - 1;
}

// The character at a byte offset: its codepoint, its length and whether it is ASCII. A byte that
// starts no valid UTF-8 sequence is a character of its own, not ASCII, of no width.
struct format_draw_char {
    bool ascii;
    bool valid;
    uint32_t cp;
    size_t len;
};

static struct format_draw_char format_draw_next(str s, size_t at) {
    uint8_t c = format_draw_at(s, at);
    if (c < 0x80) {
        return (struct format_draw_char){.ascii = true, .valid = true, .cp = c, .len = 1};
    }
    size_t need;
    uint32_t cp;
    uint32_t min;
    if (c >= 0xc2 && c <= 0xdf) {
        need = 1;
        cp = c & 0x1fu;
        min = 0x80;
    } else if (c >= 0xe0 && c <= 0xef) {
        need = 2;
        cp = c & 0x0fu;
        min = 0x800;
    } else if (c >= 0xf0 && c <= 0xf4) {
        need = 3;
        cp = c & 0x07u;
        min = 0x10000;
    } else {
        return (struct format_draw_char){.ascii = false, .valid = false, .cp = c, .len = 1};
    }
    for (size_t i = 1; i <= need; i++) {
        uint8_t cc = format_draw_at(s, at + i);
        if (at + i >= s.len || (cc & 0xc0u) != 0x80) {
            return (struct format_draw_char){.ascii = false, .valid = false, .cp = c, .len = 1};
        }
        cp = (cp << 6) | (cc & 0x3fu);
    }
    if (cp < min || cp > 0x10ffff || (cp >= 0xd800 && cp <= 0xdfff)) {
        return (struct format_draw_char){.ascii = false, .valid = false, .cp = c, .len = 1};
    }
    return (struct format_draw_char){.ascii = false, .valid = true, .cp = cp, .len = need + 1};
}

// A character's width as the measures count it: printable ASCII one, other ASCII none, the rest
// its Unicode width.
static uint32_t format_draw_width_of(struct format_draw_char c) {
    if (c.ascii) {
        return c.cp > 0x1f && c.cp < 0x7f ? 1 : 0;
    }
    if (!c.valid) {
        return 0;
    }
    return sessions_utf8_codepoint_width(c.cp);
}

// Past a #[...] style starting at i: false for one with no closing ].
static bool format_draw_past_style(str s, size_t i, size_t *stop) {
    size_t e;
    if (!sessions_format_skip(str_slice(s, i + 2, s.len - (i + 2)), STR("]"), &e)) {
        return false;
    }
    *stop = i + 2 + e + 1;
    return true;
}

uint32_t sessions_format_width(str expanded) {
    uint32_t w = 0;
    size_t i = 0;
    while (i < expanded.len) {
        if (expanded.ptr[i] == '#') {
            size_t n;
            uint32_t lw;
            format_draw_leading_hashes(expanded, i, &n, &lw, &i);
            w += lw;
            if (format_draw_at(expanded, i) == '#') {
                if (!format_draw_past_style(expanded, i, &i)) {
                    return 0;
                }
            }
        } else {
            struct format_draw_char c = format_draw_next(expanded, i);
            w += format_draw_width_of(c);
            i += c.len;
        }
    }
    return w;
}

uint32_t sessions_format_break(str expanded, uint32_t limit, uint32_t after) {
    uint32_t w = 0;
    uint32_t at = 0;
    size_t i = 0;
    while (i < expanded.len && w <= limit) {
        if (expanded.ptr[i] == '#') {
            size_t n;
            uint32_t lw;
            format_draw_leading_hashes(expanded, i, &n, &lw, &i);
            w += lw;
            if (format_draw_at(expanded, i) == '#') {
                if (!format_draw_past_style(expanded, i, &i)) {
                    return 0;
                }
            }
        } else if (expanded.ptr[i] == ' ') {
            if (w > after) {
                at = w;
            }
            w++;
            i++;
        } else {
            struct format_draw_char c = format_draw_next(expanded, i);
            w += format_draw_width_of(c);
            i += c.len;
        }
    }
    return at;
}

static void format_draw_hashes(struct buf *out, size_t n, uint32_t width) {
    if (n == 1) {
        buf_put_byte(out, '#');
        return;
    }
    for (uint32_t k = 0; k < 2 * width; k++) {
        buf_put_byte(out, '#');
    }
}

void sessions_format_trim_left(str expanded, uint32_t limit, struct buf *out) {
    uint32_t w = 0;
    size_t i = 0;
    while (i < expanded.len) {
        if (w >= limit) {
            break;
        }
        if (expanded.ptr[i] == '#') {
            size_t n;
            uint32_t lw;
            format_draw_leading_hashes(expanded, i, &n, &lw, &i);
            if (lw > limit - w) {
                lw = limit - w;
            }
            if (lw != 0) {
                format_draw_hashes(out, n, lw);
                w += lw;
            }
            if (format_draw_at(expanded, i) == '#') {
                size_t stop;
                if (!format_draw_past_style(expanded, i, &stop)) {
                    break;
                }
                buf_put(out, str_slice(expanded, i, stop - i));
                i = stop;
            }
        } else {
            struct format_draw_char c = format_draw_next(expanded, i);
            uint32_t cw = format_draw_width_of(c);
            if (c.ascii) {
                if (cw == 1 && w + 1 <= limit) {
                    buf_put(out, str_slice(expanded, i, c.len));
                }
            } else if (w + cw <= limit) {
                buf_put(out, str_slice(expanded, i, c.len));
            }
            w += cw;
            i += c.len;
        }
    }
}

void sessions_format_trim_right(str expanded, uint32_t limit, struct buf *out) {
    uint32_t total = sessions_format_width(expanded);
    if (total <= limit) {
        buf_put(out, expanded);
        return;
    }
    uint32_t skip_w = total - limit;
    uint32_t w = 0;
    size_t i = 0;
    while (i < expanded.len) {
        if (expanded.ptr[i] == '#') {
            size_t n;
            uint32_t lw;
            format_draw_leading_hashes(expanded, i, &n, &lw, &i);
            uint32_t copy = lw;
            if (w <= skip_w) {
                if (skip_w - w >= copy) {
                    copy = 0;
                } else {
                    copy -= skip_w - w;
                }
            }
            if (copy != 0) {
                format_draw_hashes(out, n, copy);
            }
            w += lw;
            if (format_draw_at(expanded, i) == '#') {
                size_t stop;
                if (!format_draw_past_style(expanded, i, &stop)) {
                    break;
                }
                buf_put(out, str_slice(expanded, i, stop - i));
                i = stop;
            }
        } else {
            struct format_draw_char c = format_draw_next(expanded, i);
            uint32_t cw = format_draw_width_of(c);
            if ((!c.ascii || cw == 1) && w >= skip_w) {
                buf_put(out, str_slice(expanded, i, c.len));
            }
            w += cw;
            i += c.len;
        }
    }
}

// Text's width as utf8_cstrwidth counts it: every character not a control one.
static uint32_t format_draw_cstr_width(str s) {
    uint32_t w = 0;
    size_t i = 0;
    while (i < s.len) {
        struct format_draw_char c = format_draw_next(s, i);
        if (c.ascii) {
            w += c.cp > 0x1f && c.cp != 0x7f ? 1 : 0;
        } else if (c.valid) {
            w += sessions_utf8_codepoint_width(c.cp);
        }
        i += c.len;
    }
    return w;
}

void sessions_format_pad(str s, uint32_t width, bool before, struct buf *out) {
    uint32_t n = format_draw_cstr_width(s);
    if (n >= width) {
        buf_put(out, s);
        return;
    }
    if (!before) {
        buf_put(out, s);
    }
    for (uint32_t k = n; k < width; k++) {
        buf_put_byte(out, ' ');
    }
    if (before) {
        buf_put(out, s);
    }
}

// ---------------------------------------------------------------------------------------------
// Style ranges.
// ---------------------------------------------------------------------------------------------

void sessions_style_ranges_init(struct sessions_style_ranges *r, struct allocator *a) {
    *r = (struct sessions_style_ranges){.a = a};
}

void sessions_style_ranges_drop(struct sessions_style_ranges *r) {
    if (r->items != nullptr) {
        ALLOC_DROP(r->a, r->items, r->cap);
    }
    r->items = nullptr;
    r->len = 0;
    r->cap = 0;
}

static void format_draw_ranges_push(struct sessions_style_ranges *r, const struct sessions_style_range *sr) {
    if (r->len == r->cap) {
        size_t cap = r->cap == 0 ? 8 : r->cap * 2;
        r->items = r->items == nullptr ? ALLOC(r->a, struct sessions_style_range, cap)
                                       : ALLOC_RESIZE(r->a, r->items, r->cap, cap);
        r->cap = cap;
    }
    r->items[r->len++] = *sr;
}

// ---------------------------------------------------------------------------------------------
// format_draw: drawing expanded text into a screen through the screen writer.
// ---------------------------------------------------------------------------------------------

// The screens format_draw builds: left, centre and right alignment, the absolute centre, the list,
// its two markers, what follows the list, and the part a collapsed list keeps.
#define FORMAT_DRAW_LEFT 0u
#define FORMAT_DRAW_CENTRE 1u
#define FORMAT_DRAW_RIGHT 2u
#define FORMAT_DRAW_ABSOLUTE_CENTRE 3u
#define FORMAT_DRAW_LIST 4u
#define FORMAT_DRAW_LIST_LEFT 5u
#define FORMAT_DRAW_LIST_RIGHT 6u
#define FORMAT_DRAW_AFTER 7u
#define FORMAT_DRAW_FOCUS 8u
#define FORMAT_DRAW_TOTAL 9u

// A range while drawing (struct format_range): which screen it is on, and where.
struct format_draw_range {
    uint32_t s;
    uint32_t start;
    uint32_t end;
    enum sessions_style_range_type kind;
    uint32_t argument;
    char string[SESSIONS_STYLE_RANGE_STRING];
    uint8_t string_len;
};

struct format_draw_frs {
    struct allocator *a;
    struct format_draw_range *items;
    size_t len;
    size_t cap;
};

static void format_draw_frs_push(struct format_draw_frs *frs, const struct format_draw_range *fr) {
    if (frs->len == frs->cap) {
        size_t cap = frs->cap == 0 ? 8 : frs->cap * 2;
        frs->items = frs->items == nullptr ? ALLOC(frs->a, struct format_draw_range, cap)
                                           : ALLOC_RESIZE(frs->a, frs->items, frs->cap, cap);
        frs->cap = cap;
    }
    frs->items[frs->len++] = *fr;
}

static void format_draw_frs_drop(struct format_draw_frs *frs) {
    if (frs->items != nullptr) {
        ALLOC_DROP(frs->a, frs->items, frs->cap);
    }
    frs->items = nullptr;
    frs->len = 0;
    frs->cap = 0;
}

// Does this range match this style (format_is_type)?
static bool format_draw_is_type(const struct format_draw_range *fr, const struct sessions_style *sy) {
    if (fr->kind != sy->range_type) {
        return false;
    }
    switch (fr->kind) {
    case SESSIONS_STYLE_RANGE_NONE:
    case SESSIONS_STYLE_RANGE_LEFT:
    case SESSIONS_STYLE_RANGE_RIGHT:
        return true;
    case SESSIONS_STYLE_RANGE_PANE:
    case SESSIONS_STYLE_RANGE_WINDOW:
    case SESSIONS_STYLE_RANGE_SESSION:
        return fr->argument == sy->range_argument;
    case SESSIONS_STYLE_RANGE_USER:
        return fr->string_len == sy->range_string_len &&
               memcmp(fr->string, sy->range_string, fr->string_len) == 0;
    }
    return false;
}

// Fixes the ranges on screen s once its columns start..start+width are drawn at offset
// (format_update_ranges): those outside go, the rest are cut to it and moved. Positions wrap as
// the C's unsigned ones do.
static void format_draw_update_ranges(struct format_draw_frs *frs, uint32_t s, uint32_t offset, uint32_t start,
                                      uint32_t width) {
    uint32_t stop = start + width;
    size_t kept = 0;
    for (size_t i = 0; i < frs->len; i++) {
        struct format_draw_range fr = frs->items[i];
        if (fr.s == s) {
            if (fr.end <= start || fr.start >= stop) {
                continue;
            }
            if (fr.start < start) {
                fr.start = start;
            }
            if (fr.end > stop) {
                fr.end = stop;
            }
            if (fr.start == fr.end) {
                continue;
            }
            fr.start = (fr.start - start) + offset;
            fr.end = (fr.end - start) + offset;
        }
        frs->items[kept++] = fr;
    }
    frs->len = kept;
}

// The screen drawn on and where format_draw started on it (octx, ocx, ocy).
struct format_draw_out {
    struct sessions_screen_write *w;
    struct sessions_write_target *h;
    uint32_t ocx;
    uint32_t ocy;
};

// Moves offset columns from where drawing started (screen_write_cursormove). A column that
// wrapped below zero is a huge one, which the move clamps, as the C's int does.
static void format_draw_move_to(struct format_draw_out *o, uint32_t offset) {
    uint32_t px = o->ocx + offset;
    sessions_screen_write_cursor_move(o->w, o->h, (int32_t)px, (int32_t)o->ocy, false);
}

// Draws part of a screen (format_draw_put): offset is how far from where drawing started, start
// and width how much of the screen to copy.
static void format_draw_put(struct format_draw_out *o, const struct sessions_screen *scr, uint32_t s,
                            struct format_draw_frs *frs, uint32_t offset, uint32_t start, uint32_t width) {
    format_draw_move_to(o, offset);
    sessions_screen_write_fast_copy(o->w, o->h, &scr[s], start, 0, width, 1);
    format_draw_update_ranges(frs, s, offset, start, width);
}

// Draws the list (format_draw_put_list): all of it if it fits, otherwise the part around its focus,
// with a marker on each side where it is cut.
static void format_draw_put_list(struct format_draw_out *o, const struct sessions_screen *scr, uint32_t list,
                                 struct format_draw_frs *frs, uint32_t offset, uint32_t width, int32_t focus_start,
                                 int32_t focus_end) {
    uint32_t list_cx = scr[list].cx;
    if (width >= list_cx) {
        format_draw_put(o, scr, list, frs, offset, 0, width);
        return;
    }

    // The list is trimmed, keeping the focus visible.
    uint32_t fs = (uint32_t)focus_start;
    uint32_t fe = (uint32_t)focus_end;
    uint32_t focus_centre = fs + (fe - fs) / 2;
    uint32_t start = focus_centre < width / 2 ? 0 : focus_centre - width / 2;
    if (start + width > list_cx) {
        start = list_cx - width;
    }

    // The <> markers either side if needed.
    uint32_t left_cx = scr[FORMAT_DRAW_LIST_LEFT].cx;
    uint32_t right_cx = scr[FORMAT_DRAW_LIST_RIGHT].cx;
    if (start != 0 && width > left_cx) {
        format_draw_move_to(o, offset);
        sessions_screen_write_fast_copy(o->w, o->h, &scr[FORMAT_DRAW_LIST_LEFT], 0, 0, left_cx, 1);
        offset += left_cx;
        start += left_cx;
        width -= left_cx;
    }
    if (start + width < list_cx && width > right_cx) {
        format_draw_move_to(o, offset + width - right_cx);
        sessions_screen_write_fast_copy(o->w, o->h, &scr[FORMAT_DRAW_LIST_RIGHT], 0, 0, right_cx, 1);
        width -= right_cx;
    }

    format_draw_put(o, scr, list, frs, offset, start, width);
}

// Copies the first width columns of screen src to screen dst's cursor, as a write of its own
// (screen_write_start, screen_write_fast_copy, screen_write_stop). The copy leaves the cursor where
// it was, so what it adds is past the screen's width as later read: the C's behaviour, kept.
static void format_draw_copy_into(struct sessions_screen *scr, uint32_t dst, uint32_t src, uint32_t width) {
    struct sessions_write_target h = {.screen = &scr[dst], .ops = nullptr, .self = nullptr};
    struct sessions_screen_write w;
    sessions_screen_write_start(&w, &h);
    sessions_screen_write_fast_copy(&w, &h, &scr[src], 0, 0, width, 1);
    sessions_screen_write_stop(&w, &h);
}

// The parts' widths, trimmed to fit.
struct format_draw_widths {
    uint32_t left;
    uint32_t centre;
    uint32_t right;
    uint32_t abs_centre;
    uint32_t list;
    uint32_t after;
};

static struct format_draw_widths format_draw_widths_of(const struct sessions_screen *scr, uint32_t list) {
    return (struct format_draw_widths){
        .left = scr[FORMAT_DRAW_LEFT].cx,
        .centre = scr[FORMAT_DRAW_CENTRE].cx,
        .right = scr[FORMAT_DRAW_RIGHT].cx,
        .abs_centre = scr[FORMAT_DRAW_ABSOLUTE_CENTRE].cx,
        .list = scr[list].cx,
        .after = scr[FORMAT_DRAW_AFTER].cx,
    };
}

static uint32_t format_draw_widths_total(const struct format_draw_widths *w) {
    return w->left + w->centre + w->right + w->list + w->after;
}

// Draws with no list (format_draw_none), keeping as much of the left and right as possible at the
// expense of the centre.
static void format_draw_none(struct format_draw_out *o, const struct sessions_screen *scr, uint32_t available,
                             struct format_draw_frs *frs) {
    uint32_t wl = scr[FORMAT_DRAW_LEFT].cx;
    uint32_t wc = scr[FORMAT_DRAW_CENTRE].cx;
    uint32_t wr = scr[FORMAT_DRAW_RIGHT].cx;
    uint32_t wa = scr[FORMAT_DRAW_ABSOLUTE_CENTRE].cx;

    while (wl + wc + wr > available) {
        if (wc > 0) {
            wc--;
        } else if (wr > 0) {
            wr--;
        } else {
            wl--;
        }
    }

    // Left at 0, right at available - width_right.
    format_draw_put(o, scr, FORMAT_DRAW_LEFT, frs, 0, 0, wl);
    format_draw_put(o, scr, FORMAT_DRAW_RIGHT, frs, available - wr, scr[FORMAT_DRAW_RIGHT].cx - wr, wr);

    // Centre halfway between width_left and available - width_right.
    format_draw_put(o, scr, FORMAT_DRAW_CENTRE, frs, (wl + ((available - wr) - wl) / 2) - wc / 2,
                    scr[FORMAT_DRAW_CENTRE].cx / 2 - wc / 2, wc);

    // abs_centre in the centre of all the space.
    if (wa > available) {
        wa = available;
    }
    format_draw_put(o, scr, FORMAT_DRAW_ABSOLUTE_CENTRE, frs, (available - wa) / 2, 0, wa);
}

// Draws with the list on the left (format_draw_left).
static void format_draw_left(struct format_draw_out *o, struct sessions_screen *scr, uint32_t available,
                             uint32_t list, int32_t focus_start, int32_t focus_end, struct format_draw_frs *frs) {
    struct format_draw_widths w = format_draw_widths_of(scr, list);

    // Trim first the centre, then the list, then the right, then after the list, then the left.
    while (format_draw_widths_total(&w) > available) {
        if (w.centre > 0) {
            w.centre--;
        } else if (w.list > 0) {
            w.list--;
        } else if (w.right > 0) {
            w.right--;
        } else if (w.after > 0) {
            w.after--;
        } else {
            w.left--;
        }
    }

    // With no list left, this is drawing with no list.
    if (w.list == 0) {
        format_draw_copy_into(scr, FORMAT_DRAW_LEFT, FORMAT_DRAW_AFTER, w.after);
        format_draw_none(o, scr, available, frs);
        return;
    }

    format_draw_put(o, scr, FORMAT_DRAW_LEFT, frs, 0, 0, w.left);
    format_draw_put(o, scr, FORMAT_DRAW_RIGHT, frs, available - w.right, scr[FORMAT_DRAW_RIGHT].cx - w.right,
                    w.right);
    format_draw_put(o, scr, FORMAT_DRAW_AFTER, frs, w.left + w.list, 0, w.after);

    // Centre halfway between the end of after and available - width_right.
    uint32_t before = w.left + w.list + w.after;
    format_draw_put(o, scr, FORMAT_DRAW_CENTRE, frs, (before + ((available - w.right) - before) / 2) - w.centre / 2,
                    scr[FORMAT_DRAW_CENTRE].cx / 2 - w.centre / 2, w.centre);

    // The list from width_left; with no focus, the left is kept in view.
    if (focus_start == -1 || focus_end == -1) {
        focus_start = 0;
        focus_end = 0;
    }
    format_draw_put_list(o, scr, list, frs, w.left, w.list, focus_start, focus_end);

    if (w.abs_centre > available) {
        w.abs_centre = available;
    }
    format_draw_put(o, scr, FORMAT_DRAW_ABSOLUTE_CENTRE, frs, (available - w.abs_centre) / 2, 0, w.abs_centre);
}

// Draws with the list in the centre (format_draw_centre).
static void format_draw_centre(struct format_draw_out *o, struct sessions_screen *scr, uint32_t available,
                               uint32_t list, int32_t focus_start, int32_t focus_end, struct format_draw_frs *frs) {
    struct format_draw_widths w = format_draw_widths_of(scr, list);

    // Trim first the list, then after the list, then the centre, then the right, then the left.
    while (format_draw_widths_total(&w) > available) {
        if (w.list > 0) {
            w.list--;
        } else if (w.after > 0) {
            w.after--;
        } else if (w.centre > 0) {
            w.centre--;
        } else if (w.right > 0) {
            w.right--;
        } else {
            w.left--;
        }
    }

    if (w.list == 0) {
        format_draw_copy_into(scr, FORMAT_DRAW_CENTRE, FORMAT_DRAW_AFTER, w.after);
        format_draw_none(o, scr, available, frs);
        return;
    }

    format_draw_put(o, scr, FORMAT_DRAW_LEFT, frs, 0, 0, w.left);
    format_draw_put(o, scr, FORMAT_DRAW_RIGHT, frs, available - w.right, scr[FORMAT_DRAW_RIGHT].cx - w.right,
                    w.right);

    // The three centre parts are placed from the middle of the space.
    uint32_t middle = w.left + ((available - w.right) - w.left) / 2;
    uint32_t list_at = middle - w.list / 2;
    format_draw_put(o, scr, FORMAT_DRAW_CENTRE, frs, list_at - w.centre, 0, w.centre);
    format_draw_put(o, scr, FORMAT_DRAW_AFTER, frs, list_at + w.list, 0, w.after);

    // With no focus, the list's centre is kept in view.
    if (focus_start == -1 || focus_end == -1) {
        focus_start = (int32_t)(scr[list].cx / 2);
        focus_end = focus_start;
    }
    format_draw_put_list(o, scr, list, frs, list_at, w.list, focus_start, focus_end);

    if (w.abs_centre > available) {
        w.abs_centre = available;
    }
    format_draw_put(o, scr, FORMAT_DRAW_ABSOLUTE_CENTRE, frs, (available - w.abs_centre) / 2, 0, w.abs_centre);
}

// Draws with the list on the right (format_draw_right).
static void format_draw_right(struct format_draw_out *o, struct sessions_screen *scr, uint32_t available,
                              uint32_t list, int32_t focus_start, int32_t focus_end, struct format_draw_frs *frs) {
    struct format_draw_widths w = format_draw_widths_of(scr, list);

    // Trim first the centre, then the list, then the right, then after the list, then the left.
    while (format_draw_widths_total(&w) > available) {
        if (w.centre > 0) {
            w.centre--;
        } else if (w.list > 0) {
            w.list--;
        } else if (w.right > 0) {
            w.right--;
        } else if (w.after > 0) {
            w.after--;
        } else {
            w.left--;
        }
    }

    if (w.list == 0) {
        format_draw_copy_into(scr, FORMAT_DRAW_RIGHT, FORMAT_DRAW_AFTER, w.after);
        format_draw_none(o, scr, available, frs);
        return;
    }

    format_draw_put(o, scr, FORMAT_DRAW_LEFT, frs, 0, 0, w.left);
    format_draw_put(o, scr, FORMAT_DRAW_AFTER, frs, available - w.after, scr[FORMAT_DRAW_AFTER].cx - w.after,
                    w.after);

    // Right before the list, the centre halfway between the left and the right.
    uint32_t right_at = available - w.right - w.list - w.after;
    format_draw_put(o, scr, FORMAT_DRAW_RIGHT, frs, right_at, 0, w.right);
    format_draw_put(o, scr, FORMAT_DRAW_CENTRE, frs, (w.left + (right_at - w.left) / 2) - w.centre / 2,
                    scr[FORMAT_DRAW_CENTRE].cx / 2 - w.centre / 2, w.centre);

    // With no focus, the list's start is kept in view.
    if (focus_start == -1 || focus_end == -1) {
        focus_start = 0;
        focus_end = 0;
    }
    format_draw_put_list(o, scr, list, frs, available - w.list - w.after, w.list, focus_start, focus_end);

    if (w.abs_centre > available) {
        w.abs_centre = available;
    }
    format_draw_put(o, scr, FORMAT_DRAW_ABSOLUTE_CENTRE, frs, (available - w.abs_centre) / 2, 0, w.abs_centre);
}

// Draws with the list in the centre of all the space (format_draw_absolute_centre).
static void format_draw_absolute_centre(struct format_draw_out *o, struct sessions_screen *scr, uint32_t available,
                                        uint32_t list, int32_t focus_start, int32_t focus_end,
                                        struct format_draw_frs *frs) {
    struct format_draw_widths w = format_draw_widths_of(scr, list);

    // Trim first the centre, then the right, then the left.
    while (w.left + w.centre + w.right > available) {
        if (w.centre > 0) {
            w.centre--;
        } else if (w.right > 0) {
            w.right--;
        } else {
            w.left--;
        }
    }

    // The list, what follows it and abs_centre are drawn over the rest, so trimmed apart: first
    // the list, then after it, then abs_centre.
    while (w.list + w.after + w.abs_centre > available) {
        if (w.list > 0) {
            w.list--;
        } else if (w.after > 0) {
            w.after--;
        } else {
            w.abs_centre--;
        }
    }

    format_draw_put(o, scr, FORMAT_DRAW_LEFT, frs, 0, 0, w.left);
    format_draw_put(o, scr, FORMAT_DRAW_RIGHT, frs, available - w.right, scr[FORMAT_DRAW_RIGHT].cx - w.right,
                    w.right);

    // The centre stays at the relative centre; only the list is in the absolute one.
    uint32_t middle = w.left + ((available - w.right) - w.left) / 2;
    format_draw_put(o, scr, FORMAT_DRAW_CENTRE, frs, middle - w.centre, 0, w.centre);

    if (focus_start == -1 || focus_end == -1) {
        focus_start = (int32_t)(scr[list].cx / 2);
        focus_end = focus_start;
    }

    // abs_centre and the list are centred together.
    uint32_t at = (available - w.list - w.abs_centre) / 2;
    format_draw_put(o, scr, FORMAT_DRAW_ABSOLUTE_CENTRE, frs, at, 0, w.abs_centre);
    at += w.abs_centre;
    format_draw_put_list(o, scr, list, frs, at, w.list, focus_start, focus_end);
    at += w.list;
    format_draw_put(o, scr, FORMAT_DRAW_AFTER, frs, at, 0, w.after);
}

// The part of a list a collapsed list keeps (format_draw_keep): its focus, and with neighbours the
// window either side too, with how many windows lie before and after that part. A list drawn
// without ranges has no windows to count.
static void format_draw_keep(const struct format_draw_frs *frs, bool neighbours, uint32_t *start, uint32_t *end,
                             uint32_t *before_out, uint32_t *after_out) {
    uint32_t focus_start = *start;
    uint32_t focus_end = *end;
    uint32_t before = 0;
    uint32_t after = 0;
    bool has_prev = false;
    bool has_next = false;
    size_t prev = 0;
    size_t next = 0;
    for (size_t i = 0; i < frs->len; i++) {
        const struct format_draw_range *fr = &frs->items[i];
        if (fr->s != FORMAT_DRAW_LIST || fr->kind != SESSIONS_STYLE_RANGE_WINDOW) {
            continue;
        }
        if (fr->end <= focus_start) {
            before++;
            if (!has_prev || fr->start > frs->items[prev].start) {
                has_prev = true;
                prev = i;
            }
        } else if (fr->start >= focus_end) {
            after++;
            if (!has_next || fr->start < frs->items[next].start) {
                has_next = true;
                next = i;
            }
        }
    }
    if (neighbours) {
        if (has_prev) {
            *start = frs->items[prev].start;
            before--;
        }
        if (has_next) {
            *end = frs->items[next].end;
            after--;
        }
    }
    *before_out = before;
    *after_out = after;
}

// How many columns a number takes printed.
static uint32_t format_draw_digits(uint32_t n) {
    uint32_t d = 1;
    while (n >= 10) {
        n /= 10;
        d++;
    }
    return d;
}

// How wide a kept part of a list is with its markers (format_draw_focus_width): the left marker if
// the list has entries before it, the right if it has entries after, each with the number of
// windows on its side.
static uint32_t format_draw_focus_width(const struct sessions_screen *scr, uint32_t start, uint32_t end,
                                        uint32_t before, uint32_t after) {
    uint32_t width = end - start;
    if (start != 0 && scr[FORMAT_DRAW_LIST_LEFT].cx != 0) {
        width += scr[FORMAT_DRAW_LIST_LEFT].cx;
        if (before != 0) {
            width += format_draw_digits(before) + 1;
        }
    }
    if (end < scr[FORMAT_DRAW_LIST].cx && scr[FORMAT_DRAW_LIST_RIGHT].cx != 0) {
        width += scr[FORMAT_DRAW_LIST_RIGHT].cx;
        if (after != 0) {
            width += format_draw_digits(after) + 1;
        }
    }
    return width;
}

// Copies the kept part of a list to the focus screen with its ranges (format_draw_focus), laid out
// as focus_width measures it: the left marker and the number of windows before, the part, then the
// number after and the right marker, each number in its marker's style. The markers are then part
// of the focus screen, so they are emptied and drawn no second time. Returns where the kept part
// starts.
static uint32_t format_draw_focus_into(struct sessions_screen *scr, uint32_t start, uint32_t end, uint32_t before,
                                       uint32_t after, struct format_draw_frs *frs) {
    uint32_t width = end - start;
    uint32_t offset = 0;
    uint32_t left_cx = scr[FORMAT_DRAW_LIST_LEFT].cx;
    uint32_t right_cx = scr[FORMAT_DRAW_LIST_RIGHT].cx;
    uint32_t list_cx = scr[FORMAT_DRAW_LIST].cx;
    struct sessions_grid_cell left_gc;
    struct sessions_grid_cell right_gc;
    sessions_grid_get_cell(&scr[FORMAT_DRAW_LIST_LEFT].grid, 0, 0, &left_gc);
    sessions_grid_get_cell(&scr[FORMAT_DRAW_LIST_RIGHT].grid, 0, 0, &right_gc);

    struct sessions_screen *focus = &scr[FORMAT_DRAW_FOCUS];
    struct sessions_write_target h = {.screen = focus, .ops = nullptr, .self = nullptr};
    struct sessions_screen_write w;
    char number[16];
    sessions_screen_write_start(&w, &h);
    if (start != 0 && left_cx != 0) {
        sessions_screen_write_fast_copy(&w, &h, &scr[FORMAT_DRAW_LIST_LEFT], 0, 0, left_cx, 1);
        sessions_screen_write_cursor_move(&w, &h, (int32_t)left_cx, 0, false);
        if (before != 0) {
            int n = snprintf(number, sizeof number, "%" PRIu32 " ", before);
            sessions_screen_write_nputs(&w, &h, -1, &left_gc, str_slice(str_from(number), 0, (size_t)n));
        }
        offset = focus->cx;
    }
    sessions_screen_write_fast_copy(&w, &h, &scr[FORMAT_DRAW_LIST], start, 0, width, 1);
    sessions_screen_write_cursor_move(&w, &h, (int32_t)(offset + width), 0, false);
    if (end < list_cx && right_cx != 0) {
        if (after != 0) {
            int n = snprintf(number, sizeof number, " %" PRIu32, after);
            sessions_screen_write_nputs(&w, &h, -1, &right_gc, str_slice(str_from(number), 0, (size_t)n));
        }
        sessions_screen_write_fast_copy(&w, &h, &scr[FORMAT_DRAW_LIST_RIGHT], 0, 0, right_cx, 1);
        sessions_screen_write_cursor_move(&w, &h, (int32_t)(focus->cx + right_cx), 0, false);
    }
    sessions_screen_write_stop(&w, &h);
    scr[FORMAT_DRAW_LIST_LEFT].cx = 0;
    scr[FORMAT_DRAW_LIST_RIGHT].cx = 0;

    format_draw_update_ranges(frs, FORMAT_DRAW_LIST, offset, start, width);
    for (size_t i = 0; i < frs->len; i++) {
        if (frs->items[i].s == FORMAT_DRAW_LIST) {
            frs->items[i].s = FORMAT_DRAW_FOCUS;
        }
    }
    return offset;
}

// What walking the text built: the screens, the ranges, the list's place, kind and focus, and the
// fill colour.
struct format_draw_walked {
    struct sessions_screen scr[FORMAT_DRAW_TOTAL];
    struct format_draw_frs frs;
    enum sessions_style_align list_align;
    enum sessions_style_list list_kind;
    int32_t focus_start;
    int32_t focus_end;
    int32_t fill;
};

// Draws n of one character in a style (format_draw_many).
static void format_draw_many(struct sessions_screen_write *w, struct sessions_write_target *h,
                             const struct sessions_style *sy, uint8_t ch, size_t n) {
    struct sessions_grid_cell gc = sy->gc;
    gc.data = sessions_utf8_one(ch);
    for (size_t k = 0; k < n; k++) {
        sessions_screen_write_cell(w, h, &gc);
    }
}

static void format_draw_walked_drop(struct format_draw_walked *wk) {
    for (uint32_t i = 0; i < FORMAT_DRAW_TOTAL; i++) {
        sessions_screen_drop(&wk->scr[i]);
    }
    format_draw_frs_drop(&wk->frs);
}

// Walks the text, writing each part to its screen and parsing styles as it goes; false (and nothing
// kept) when a style has no closing ].
static bool format_draw_walk(struct allocator *a, const struct sessions_grid_cell *base, str expanded,
                             bool want_ranges, struct format_draw_walked *wk) {
    // At least one column, so empty text still has its screens.
    uint32_t size = expanded.len > 1 ? (uint32_t)expanded.len : 1;

    struct sessions_grid_cell base_default = *base;
    struct sessions_grid_cell current_default = *base;
    struct sessions_style sy = sessions_style_from_cell(&current_default);
    wk->frs = (struct format_draw_frs){.a = a};
    bool has_fr = false;
    struct format_draw_range fr = {0};

    struct sessions_write_target targets[FORMAT_DRAW_TOTAL];
    struct sessions_screen_write ctx[FORMAT_DRAW_TOTAL];
    for (uint32_t i = 0; i < FORMAT_DRAW_TOTAL; i++) {
        sessions_screen_init(&wk->scr[i], a, size, 1, 0);
        targets[i] = (struct sessions_write_target){.screen = &wk->scr[i], .ops = nullptr, .self = nullptr};
        sessions_screen_write_start(&ctx[i], &targets[i]);
        sessions_screen_write_clear_end_of_line(&ctx[i], &targets[i], current_default.bg);
    }

    uint32_t current = FORMAT_DRAW_LEFT;
    uint32_t map[5] = {FORMAT_DRAW_LEFT, FORMAT_DRAW_LEFT, FORMAT_DRAW_CENTRE, FORMAT_DRAW_RIGHT,
                       FORMAT_DRAW_ABSOLUTE_CENTRE};
    int32_t focus_start = -1;
    int32_t focus_end = -1;
    int32_t list_state = -1;
    int32_t fill = -1;
    enum sessions_style_list list_kind = SESSIONS_STYLE_LIST_ON;
    enum sessions_style_align list_align = SESSIONS_STYLE_ALIGN_DEFAULT;
    bool closed = true;

    size_t cp = 0;
    while (cp < expanded.len) {
        // Runs of #.
        if (format_draw_at(expanded, cp) == '#' && format_draw_at(expanded, cp + 1) != '[' &&
            format_draw_at(expanded, cp + 1) != 0) {
            size_t n = 1;
            while (format_draw_at(expanded, cp + n) == '#') {
                n++;
            }
            bool even = n % 2 == 0;
            if (format_draw_at(expanded, cp + n) != '[') {
                cp += n;
                format_draw_many(&ctx[current], &targets[current], &sy, '#', even ? n / 2 : n / 2 + 1);
                continue;
            }
            if (even) {
                cp += n + 1;
            } else {
                cp += n - 1;
            }
            if (sy.ignore) {
                continue;
            }
            format_draw_many(&ctx[current], &targets[current], &sy, '#', n / 2);
            if (even) {
                format_draw_many(&ctx[current], &targets[current], &sy, '[', 1);
            }
            continue;
        }

        // Not a style: a character.
        if (format_draw_at(expanded, cp) != '#' || format_draw_at(expanded, cp + 1) != '[' || sy.ignore) {
            struct sessions_utf8_data ud = {0};
            enum sessions_utf8_state more = sessions_utf8_open(&ud, format_draw_at(expanded, cp));
            if (more == SESSIONS_UTF8_MORE) {
                for (;;) {
                    cp++;
                    if (format_draw_at(expanded, cp) == 0 || more != SESSIONS_UTF8_MORE) {
                        break;
                    }
                    more = sessions_utf8_append(&ud, format_draw_at(expanded, cp));
                }
                if (more != SESSIONS_UTF8_DONE) {
                    cp -= ud.have;
                }
            }
            if (more != SESSIONS_UTF8_DONE) {
                // ASCII or not valid; nonprintable characters are left out.
                uint8_t c = format_draw_at(expanded, cp);
                cp++;
                if (c < 0x20 || c > 0x7e) {
                    continue;
                }
                ud = sessions_utf8_one(c);
            }
            struct sessions_grid_cell gc = sy.gc;
            gc.data = ud;
            sessions_screen_write_cell(&ctx[current], &targets[current], &gc);
            continue;
        }

        // A style: find its end and parse it.
        size_t e;
        if (!sessions_format_skip(str_slice(expanded, cp + 2, expanded.len - (cp + 2)), STR("]"), &e)) {
            closed = false;
            break;
        }
        size_t end = cp + 2 + e;
        struct sessions_style saved = sy;
        struct error err;
        if (sessions_style_parse(&sy, &current_default, str_slice(expanded, cp + 2, e), &err) != status_ok) {
            cp = end + 1;
            continue;
        }

        // A fill colour is kept for later.
        if (sy.fill != 8) {
            fill = sy.fill;
        }

        // A style that pushes, pops or sets the default.
        switch (sy.default_type) {
        case SESSIONS_STYLE_DEFAULT_PUSH:
            current_default = saved.gc;
            break;
        case SESSIONS_STYLE_DEFAULT_POP:
            current_default = base_default;
            break;
        case SESSIONS_STYLE_DEFAULT_SET:
            base_default = saved.gc;
            current_default = saved.gc;
            break;
        case SESSIONS_STYLE_DEFAULT_BASE:
            break;
        }
        sy.default_type = SESSIONS_STYLE_DEFAULT_BASE;

        // The list state.
        switch (sy.list) {
        case SESSIONS_STYLE_LIST_ON:
        case SESSIONS_STYLE_LIST_COLLAPSE:
        case SESSIONS_STYLE_LIST_FOCUS_ONLY:
            // Entering the list, leaving a marker, or leaving the focus.
            if (list_state != 0) {
                has_fr = false;
                if (list_state == -1) {
                    list_kind = sy.list;
                }
                list_state = 0;
                list_align = sy.align;
            }
            if (focus_start != -1 && focus_end == -1) {
                focus_end = (int32_t)wk->scr[FORMAT_DRAW_LIST].cx;
            }
            current = FORMAT_DRAW_LIST;
            break;
        case SESSIONS_STYLE_LIST_FOCUS:
            // Entering the focus: inside the list, once.
            if (list_state == 0 && focus_start == -1) {
                focus_start = (int32_t)wk->scr[FORMAT_DRAW_LIST].cx;
            }
            break;
        case SESSIONS_STYLE_LIST_OFF:
            // Leaving the list, or outside it.
            if (list_state == 0) {
                has_fr = false;
                if (focus_start != -1 && focus_end == -1) {
                    focus_end = (int32_t)wk->scr[FORMAT_DRAW_LIST].cx;
                }
                map[list_align] = FORMAT_DRAW_AFTER;
                if (list_align == SESSIONS_STYLE_ALIGN_LEFT) {
                    map[SESSIONS_STYLE_ALIGN_DEFAULT] = FORMAT_DRAW_AFTER;
                }
                list_state = 1;
            }
            current = map[sy.align];
            break;
        case SESSIONS_STYLE_LIST_LEFT_MARKER:
        case SESSIONS_STYLE_LIST_RIGHT_MARKER: {
            // Entering a marker: inside the list, if it has none yet.
            uint32_t marker =
                sy.list == SESSIONS_STYLE_LIST_LEFT_MARKER ? FORMAT_DRAW_LIST_LEFT : FORMAT_DRAW_LIST_RIGHT;
            if (list_state == 0 && wk->scr[marker].cx == 0) {
                has_fr = false;
                if (focus_start != -1 && focus_end == -1) {
                    focus_start = -1;
                }
                current = marker;
            }
            break;
        }
        }

        // A change of range ends the current one and starts a new one if needed.
        if (want_ranges) {
            if (has_fr && !format_draw_is_type(&fr, &sy)) {
                has_fr = false;
                if (wk->scr[current].cx != fr.start) {
                    fr.end = wk->scr[current].cx;
                    format_draw_frs_push(&wk->frs, &fr);
                }
            }
            if (!has_fr && sy.range_type != SESSIONS_STYLE_RANGE_NONE) {
                has_fr = true;
                fr = (struct format_draw_range){
                    .s = current,
                    .start = wk->scr[current].cx,
                    .end = 0,
                    .kind = sy.range_type,
                    .argument = sy.range_argument,
                    .string_len = sy.range_string_len,
                };
                memcpy(fr.string, sy.range_string, sizeof fr.string);
            }
        }

        cp = end + 1;
    }

    for (uint32_t i = 0; i < FORMAT_DRAW_TOTAL; i++) {
        sessions_screen_write_stop(&ctx[i], &targets[i]);
    }
    if (!closed) {
        format_draw_walked_drop(wk);
        return false;
    }
    wk->list_align = list_align;
    wk->list_kind = list_kind;
    wk->focus_start = focus_start;
    wk->focus_end = focus_end;
    wk->fill = fill;
    return true;
}

// Fills, keeps the part of a list that keeps only part of itself, and draws the screens in place;
// the ranges are left where they landed.
static void format_draw_arrange(struct format_draw_out *o, uint32_t available, struct format_draw_walked *wk) {
    struct sessions_screen *scr = wk->scr;
    struct format_draw_frs *frs = &wk->frs;

    // Clear the available area.
    if (wk->fill != -1) {
        struct sessions_grid_cell gc = sessions_grid_default_cell;
        gc.bg = wk->fill;
        for (uint32_t k = 0; k < available; k++) {
            sessions_screen_write_putc(o->w, o->h, &gc, ' ');
        }
    }

    // list=focus-only keeps its focus, always; list=collapse, when everything will not fit, keeps
    // its focus with the window either side, or the focus alone if those will not fit either. The
    // kept part is drawn alone between markers counting the windows left out.
    uint32_t list = FORMAT_DRAW_LIST;
    uint32_t others = scr[FORMAT_DRAW_LEFT].cx + scr[FORMAT_DRAW_CENTRE].cx + scr[FORMAT_DRAW_RIGHT].cx +
                      scr[FORMAT_DRAW_ABSOLUTE_CENTRE].cx + scr[FORMAT_DRAW_AFTER].cx;
    int32_t focus_start = wk->focus_start;
    int32_t focus_end = wk->focus_end;
    if (wk->list_align != SESSIONS_STYLE_ALIGN_DEFAULT && focus_start != -1 && focus_end > focus_start &&
        (wk->list_kind == SESSIONS_STYLE_LIST_FOCUS_ONLY ||
         (wk->list_kind == SESSIONS_STYLE_LIST_COLLAPSE && others + scr[FORMAT_DRAW_LIST].cx > available))) {
        uint32_t fs = (uint32_t)focus_start;
        uint32_t fe = (uint32_t)focus_end;
        uint32_t ks = fs;
        uint32_t ke = fe;
        uint32_t before;
        uint32_t after;
        format_draw_keep(frs, wk->list_kind == SESSIONS_STYLE_LIST_COLLAPSE, &ks, &ke, &before, &after);
        if (others + format_draw_focus_width(scr, ks, ke, before, after) > available) {
            ks = fs;
            ke = fe;
            format_draw_keep(frs, false, &ks, &ke, &before, &after);
        }
        uint32_t n = format_draw_focus_into(scr, ks, ke, before, after, frs);
        list = FORMAT_DRAW_FOCUS;
        focus_start = (int32_t)(n + fs - ks);
        focus_end = (int32_t)(n + fe - ks);
    }

    // How the screens are arranged depends on where the list is.
    switch (wk->list_align) {
    case SESSIONS_STYLE_ALIGN_DEFAULT:
        format_draw_none(o, scr, available, frs);
        break;
    case SESSIONS_STYLE_ALIGN_LEFT:
        format_draw_left(o, scr, available, list, focus_start, focus_end, frs);
        break;
    case SESSIONS_STYLE_ALIGN_CENTRE:
        format_draw_centre(o, scr, available, list, focus_start, focus_end, frs);
        break;
    case SESSIONS_STYLE_ALIGN_RIGHT:
        format_draw_right(o, scr, available, list, focus_start, focus_end, frs);
        break;
    case SESSIONS_STYLE_ALIGN_ABSOLUTE_CENTRE:
        format_draw_absolute_centre(o, scr, available, list, focus_start, focus_end, frs);
        break;
    }
}

void sessions_format_draw_text(struct allocator *a, struct sessions_screen_write *w, struct sessions_write_target *h,
                               const struct sessions_grid_cell *base, uint32_t available, str expanded,
                               struct sessions_style_ranges *ranges) {
    struct format_draw_out o = {.w = w, .h = h, .ocx = h->screen->cx, .ocy = h->screen->cy};
    struct format_draw_walked *wk = ALLOC(a, struct format_draw_walked, 1);
    if (format_draw_walk(a, base, expanded, ranges != nullptr, wk)) {
        format_draw_arrange(&o, available, wk);
        if (ranges != nullptr) {
            for (size_t i = 0; i < wk->frs.len; i++) {
                const struct format_draw_range *fr = &wk->frs.items[i];
                struct sessions_style_range sr = {
                    .type = fr->kind,
                    .argument = fr->argument,
                    .string_len = fr->string_len,
                    .start = fr->start,
                    .end = fr->end,
                };
                memcpy(sr.string, fr->string, sizeof sr.string);
                format_draw_ranges_push(ranges, &sr);
            }
        }
        format_draw_walked_drop(wk);
    }
    ALLOC_DROP(a, wk, 1);

    // Back to where the cursor was.
    sessions_screen_write_cursor_move(w, h, (int32_t)o.ocx, (int32_t)o.ocy, false);
}
