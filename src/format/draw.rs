//! Drawing a format's styled text into a screen (format-draw.c), with its ranges (where a
//! click on the status bar lands), and measuring and trimming expanded text with its #[...]
//! styles and ## escapes taken into account.
//!
//! [`draw`] (format_draw) writes cells through S1's screen writer and parses styles with S1's
//! style.c: it builds a screen for each part (left, centre, right, the absolute centre, the
//! list, its markers, what follows the list), then copies them into place, trimming to fit and
//! keeping a list's focus in view. Measuring and trimming need only each character's width.

use super::seams::char_width;
use super::skip;

/// The width and count of leading #s, and where the text goes on (format_leading_hashes): an
/// odd count before [ is a style, so the text goes on at its last #; an even count is all
/// escaped #s.
fn leading_hashes(s: &str, at: usize) -> (usize, u32, usize) {
    let b = s.as_bytes();
    let n = b[at..].iter().take_while(|c| **c == b'#').count();
    if n == 0 {
        return (0, 0, at);
    }
    if b.get(at + n) != Some(&b'[') {
        let width = if n % 2 == 0 { n / 2 } else { n / 2 + 1 };
        return (n, width as u32, at + n);
    }
    let width = (n / 2) as u32;
    if n % 2 == 0 {
        // All escaped: not a style. The text goes on at the [.
        return (n, width, at + n);
    }
    // A style: the text goes on at its #.
    (n, width, at + n - 1)
}

/// The next character at a byte offset, and its width.
fn next_char(s: &str, at: usize) -> (char, usize) {
    let c = s[at..].chars().next().unwrap_or('\0');
    (c, c.len_utf8())
}

/// A character's width as the measures count it: printable ASCII one, other ASCII none, the
/// rest its Unicode width.
fn width_of(c: char) -> u32 {
    if c.is_ascii() {
        u32::from(c as u32 > 0x1f && (c as u32) < 0x7f)
    } else {
        char_width(c)
    }
}

/// The width of expanded text, #[...] taken out and ## counted as one (format_width).
pub fn width(expanded: &str) -> u32 {
    let b = expanded.as_bytes();
    let mut w = 0u32;
    let mut i = 0;
    while i < b.len() {
        if b[i] == b'#' {
            let (_, lw, end) = leading_hashes(expanded, i);
            w += lw;
            i = end;
            if b.get(i) == Some(&b'#') {
                let Some(e) = skip(&expanded[i + 2..], "]") else {
                    return 0;
                };
                i = i + 2 + e + 1;
            }
        } else {
            let (c, n) = next_char(expanded, i);
            w += width_of(c);
            i += n;
        }
    }
    w
}

/// Where a line of at most limit columns can end at a word (format_break): the column of
/// the last space at or before limit and after the first `after` columns, or 0.
pub fn break_at(expanded: &str, limit: u32, after: u32) -> u32 {
    let b = expanded.as_bytes();
    let mut w = 0u32;
    let mut at = 0u32;
    let mut i = 0;
    while i < b.len() && w <= limit {
        if b[i] == b'#' {
            let (_, lw, end) = leading_hashes(expanded, i);
            w += lw;
            i = end;
            if b.get(i) == Some(&b'#') {
                let Some(e) = skip(&expanded[i + 2..], "]") else {
                    return 0;
                };
                i = i + 2 + e + 1;
            }
        } else if b[i] == b' ' {
            if w > after {
                at = w;
            }
            w += 1;
            i += 1;
        } else {
            let (c, n) = next_char(expanded, i);
            w += width_of(c);
            i += n;
        }
    }
    at
}

/// The first `limit` columns of expanded text, its styles kept (format_trim_left). A run of
/// #s is copied whole but counts its escaped width, since drawing does the escaping.
pub fn trim_left(expanded: &str, limit: u32) -> String {
    let b = expanded.as_bytes();
    let mut out = String::with_capacity(expanded.len());
    let mut w = 0u32;
    let mut i = 0;
    while i < b.len() {
        if w >= limit {
            break;
        }
        if b[i] == b'#' {
            let (n, lw, end) = leading_hashes(expanded, i);
            let lw = lw.min(limit - w);
            if lw != 0 {
                if n == 1 {
                    out.push('#');
                } else {
                    out.extend(std::iter::repeat('#').take(2 * lw as usize));
                }
                w += lw;
            }
            i = end;
            if b.get(i) == Some(&b'#') {
                let Some(e) = skip(&expanded[i + 2..], "]") else {
                    break;
                };
                let stop = i + 2 + e + 1;
                out.push_str(&expanded[i..stop]);
                i = stop;
            }
        } else {
            let (c, n) = next_char(expanded, i);
            let cw = width_of(c);
            if c.is_ascii() {
                if cw == 1 && w + 1 <= limit {
                    out.push(c);
                }
            } else if w + cw <= limit {
                out.push(c);
            }
            w += cw;
            i += n;
        }
    }
    out
}

/// The last `limit` columns of expanded text, its styles kept (format_trim_right).
pub fn trim_right(expanded: &str, limit: u32) -> String {
    let total = width(expanded);
    if total <= limit {
        return expanded.to_string();
    }
    let skip_w = total - limit;
    let b = expanded.as_bytes();
    let mut out = String::with_capacity(expanded.len());
    let mut w = 0u32;
    let mut i = 0;
    while i < b.len() {
        if b[i] == b'#' {
            let (n, lw, end) = leading_hashes(expanded, i);
            let mut copy = lw;
            if w <= skip_w {
                if skip_w - w >= copy {
                    copy = 0;
                } else {
                    copy -= skip_w - w;
                }
            }
            if copy != 0 {
                if n == 1 {
                    out.push('#');
                } else {
                    out.extend(std::iter::repeat('#').take(2 * copy as usize));
                }
            }
            w += lw;
            i = end;
            if b.get(i) == Some(&b'#') {
                let Some(e) = skip(&expanded[i + 2..], "]") else {
                    break;
                };
                let stop = i + 2 + e + 1;
                out.push_str(&expanded[i..stop]);
                i = stop;
            }
        } else {
            let (c, n) = next_char(expanded, i);
            let cw = width_of(c);
            if (!c.is_ascii() || cw == 1) && w >= skip_w {
                out.push(c);
            }
            w += cw;
            i += n;
        }
    }
    out
}

/// Text's width as utf8_cstrwidth counts it: every character not a control one.
fn cstr_width(s: &str) -> u32 {
    s.chars()
        .map(|c| {
            if c.is_ascii() {
                u32::from(c as u32 > 0x1f && c as u32 != 0x7f)
            } else {
                char_width(c)
            }
        })
        .sum()
}

/// Pad text with spaces to a width, after it, or with `before` in front of it
/// (utf8_padcstr, utf8_rpadcstr).
pub fn pad(s: &str, w: u32, before: bool) -> String {
    let n = cstr_width(s);
    if n >= w {
        return s.to_string();
    }
    let spaces = " ".repeat((w - n) as usize);
    if before {
        format!("{spaces}{s}")
    } else {
        format!("{s}{spaces}")
    }
}

// ---------------------------------------------------------------------------------------------
// format_draw: drawing expanded text into a screen through S1's writer.
// ---------------------------------------------------------------------------------------------

use crate::screen::grid::{Cell, DEFAULT_CELL};
use crate::screen::style::{
    Style, StyleAlign, StyleDefaultType, StyleList, StyleRange, StyleRangeType,
};
use crate::screen::utf8::{Utf8Data, Utf8State};
use crate::screen::write::{OwnScreen, ScreenWrite, WriteTarget};
use crate::screen::Screen;

// The screens format_draw builds: left, centre and right alignment, the absolute centre, the
// list, its two markers, what follows the list, and the part a collapsed list keeps.
const LEFT: usize = 0;
const CENTRE: usize = 1;
const RIGHT: usize = 2;
const ABSOLUTE_CENTRE: usize = 3;
const LIST: usize = 4;
const LIST_LEFT: usize = 5;
const LIST_RIGHT: usize = 6;
const AFTER: usize = 7;
const FOCUS: usize = 8;
const TOTAL: usize = 9;

/// A range while drawing (struct format_range): which screen it is on, and where.
#[derive(Clone, Debug)]
struct Range {
    s: usize,
    start: u32,
    end: u32,
    kind: StyleRangeType,
    argument: u32,
    string: String,
}

/// Does this range match this style (format_is_type)?
fn is_type(fr: &Range, sy: &Style) -> bool {
    if fr.kind != sy.range_type {
        return false;
    }
    match fr.kind {
        StyleRangeType::None | StyleRangeType::Left | StyleRangeType::Right => true,
        StyleRangeType::Pane | StyleRangeType::Window | StyleRangeType::Session => {
            fr.argument == sy.range_argument
        }
        StyleRangeType::User => fr.string == sy.range_string,
    }
}

/// Fixes the ranges on screen `s` once its columns start..start+width are drawn at `offset`
/// (format_update_ranges): those outside go, the rest are cut to it and moved. Positions wrap
/// as the C's unsigned ones do.
fn update_ranges(frs: &mut Vec<Range>, s: usize, offset: u32, start: u32, width: u32) {
    let stop = start.wrapping_add(width);
    frs.retain_mut(|fr| {
        if fr.s != s {
            return true;
        }
        if fr.end <= start || fr.start >= stop {
            return false;
        }
        if fr.start < start {
            fr.start = start;
        }
        if fr.end > stop {
            fr.end = stop;
        }
        if fr.start == fr.end {
            return false;
        }
        fr.start = (fr.start - start).wrapping_add(offset);
        fr.end = (fr.end - start).wrapping_add(offset);
        true
    });
}

/// The screen drawn on and where format_draw started on it (octx, ocx, ocy).
struct Out<'a, 'b> {
    w: &'a mut ScreenWrite,
    h: &'a mut (dyn WriteTarget + 'b),
    ocx: u32,
    ocy: u32,
}

impl Out<'_, '_> {
    /// Moves `offset` columns from where drawing started (screen_write_cursormove). A column
    /// that wrapped below zero is a huge one, which the move clamps, as the C's int does.
    fn move_to(&mut self, offset: u32) {
        let px = self.ocx.wrapping_add(offset) as i32;
        self.w.cursor_move(self.h, px, self.ocy as i32, false);
    }

    /// Draws part of a screen (format_draw_put): `offset` is how far from where drawing
    /// started, `start` and `width` how much of the screen to copy.
    fn put(
        &mut self,
        scr: &[Screen],
        s: usize,
        frs: &mut Vec<Range>,
        offset: u32,
        start: u32,
        width: u32,
    ) {
        self.move_to(offset);
        self.w.fast_copy(self.h, &scr[s], start, 0, width, 1);
        update_ranges(frs, s, offset, start, width);
    }

    /// Draws the list (format_draw_put_list): all of it if it fits, otherwise the part around
    /// its focus, with a marker on each side where it is cut.
    #[allow(clippy::too_many_arguments)]
    fn put_list(
        &mut self,
        scr: &[Screen],
        list: usize,
        frs: &mut Vec<Range>,
        mut offset: u32,
        mut width: u32,
        focus_start: i32,
        focus_end: i32,
    ) {
        let list_cx = scr[list].cx;
        if width >= list_cx {
            self.put(scr, list, frs, offset, 0, width);
            return;
        }

        // The list is trimmed, keeping the focus visible.
        let (fs, fe) = (focus_start as u32, focus_end as u32);
        let focus_centre = fs.wrapping_add(fe.wrapping_sub(fs) / 2);
        let mut start = if focus_centre < width / 2 {
            0
        } else {
            focus_centre - width / 2
        };
        if start.wrapping_add(width) > list_cx {
            start = list_cx - width;
        }

        // The <> markers either side if needed.
        let (left_cx, right_cx) = (scr[LIST_LEFT].cx, scr[LIST_RIGHT].cx);
        if start != 0 && width > left_cx {
            self.move_to(offset);
            self.w.fast_copy(self.h, &scr[LIST_LEFT], 0, 0, left_cx, 1);
            offset += left_cx;
            start += left_cx;
            width -= left_cx;
        }
        if start + width < list_cx && width > right_cx {
            self.move_to(offset + width - right_cx);
            self.w
                .fast_copy(self.h, &scr[LIST_RIGHT], 0, 0, right_cx, 1);
            width -= right_cx;
        }

        self.put(scr, list, frs, offset, start, width);
    }
}

/// Two of the screens, one to write and one to read.
fn pair(scr: &mut [Screen], dst: usize, src: usize) -> (&mut Screen, &Screen) {
    assert_ne!(dst, src);
    if dst < src {
        let (a, b) = scr.split_at_mut(src);
        (&mut a[dst], &b[0])
    } else {
        let (a, b) = scr.split_at_mut(dst);
        (&mut b[0], &a[src])
    }
}

/// Copies the first `width` columns of screen `src` to screen `dst`'s cursor, as a write of
/// its own (screen_write_start, screen_write_fast_copy, screen_write_stop). The copy leaves
/// the cursor where it was, so what it adds is past the screen's width as later read: the
/// C's behaviour, kept.
fn copy_into(scr: &mut [Screen], dst: usize, src: usize, width: u32) {
    let (d, s) = pair(scr, dst, src);
    ScreenWrite::with(&mut OwnScreen(d), |w, h| w.fast_copy(h, s, 0, 0, width, 1));
}

/// The parts' widths, trimmed to fit.
struct Widths {
    left: u32,
    centre: u32,
    right: u32,
    abs_centre: u32,
    list: u32,
    after: u32,
}

impl Widths {
    fn of(scr: &[Screen], list: usize) -> Widths {
        Widths {
            left: scr[LEFT].cx,
            centre: scr[CENTRE].cx,
            right: scr[RIGHT].cx,
            abs_centre: scr[ABSOLUTE_CENTRE].cx,
            list: scr[list].cx,
            after: scr[AFTER].cx,
        }
    }

    fn total(&self) -> u32 {
        self.left + self.centre + self.right + self.list + self.after
    }
}

/// Draws with no list (format_draw_none), keeping as much of the left and right as possible
/// at the expense of the centre.
fn draw_none(o: &mut Out, scr: &[Screen], available: u32, frs: &mut Vec<Range>) {
    let mut wl = scr[LEFT].cx;
    let mut wc = scr[CENTRE].cx;
    let mut wr = scr[RIGHT].cx;
    let mut wa = scr[ABSOLUTE_CENTRE].cx;

    while wl + wc + wr > available {
        if wc > 0 {
            wc -= 1;
        } else if wr > 0 {
            wr -= 1;
        } else {
            wl -= 1;
        }
    }

    // Left at 0, right at available - width_right.
    o.put(scr, LEFT, frs, 0, 0, wl);
    o.put(scr, RIGHT, frs, available - wr, scr[RIGHT].cx - wr, wr);

    // Centre halfway between width_left and available - width_right.
    o.put(
        scr,
        CENTRE,
        frs,
        (wl + ((available - wr) - wl) / 2).wrapping_sub(wc / 2),
        scr[CENTRE].cx / 2 - wc / 2,
        wc,
    );

    // abs_centre in the centre of all the space.
    if wa > available {
        wa = available;
    }
    o.put(scr, ABSOLUTE_CENTRE, frs, (available - wa) / 2, 0, wa);
}

/// Draws with the list on the left (format_draw_left).
fn draw_left(
    o: &mut Out,
    scr: &mut [Screen],
    available: u32,
    list: usize,
    focus: (i32, i32),
    frs: &mut Vec<Range>,
) {
    let mut w = Widths::of(scr, list);

    // Trim first the centre, then the list, then the right, then after the list, then the
    // left.
    while w.total() > available {
        if w.centre > 0 {
            w.centre -= 1;
        } else if w.list > 0 {
            w.list -= 1;
        } else if w.right > 0 {
            w.right -= 1;
        } else if w.after > 0 {
            w.after -= 1;
        } else {
            w.left -= 1;
        }
    }

    // With no list left, this is drawing with no list.
    if w.list == 0 {
        copy_into(scr, LEFT, AFTER, w.after);
        draw_none(o, scr, available, frs);
        return;
    }

    o.put(scr, LEFT, frs, 0, 0, w.left);
    o.put(
        scr,
        RIGHT,
        frs,
        available - w.right,
        scr[RIGHT].cx - w.right,
        w.right,
    );
    o.put(scr, AFTER, frs, w.left + w.list, 0, w.after);

    // Centre halfway between the end of after and available - width_right.
    let before = w.left + w.list + w.after;
    o.put(
        scr,
        CENTRE,
        frs,
        (before + (available - w.right).wrapping_sub(before) / 2).wrapping_sub(w.centre / 2),
        scr[CENTRE].cx / 2 - w.centre / 2,
        w.centre,
    );

    // The list from width_left; with no focus, the left is kept in view.
    let (fs, fe) = if focus.0 == -1 || focus.1 == -1 {
        (0, 0)
    } else {
        focus
    };
    o.put_list(scr, list, frs, w.left, w.list, fs, fe);

    if w.abs_centre > available {
        w.abs_centre = available;
    }
    o.put(
        scr,
        ABSOLUTE_CENTRE,
        frs,
        (available - w.abs_centre) / 2,
        0,
        w.abs_centre,
    );
}

/// Draws with the list in the centre (format_draw_centre).
fn draw_centre(
    o: &mut Out,
    scr: &mut [Screen],
    available: u32,
    list: usize,
    focus: (i32, i32),
    frs: &mut Vec<Range>,
) {
    let mut w = Widths::of(scr, list);

    // Trim first the list, then after the list, then the centre, then the right, then the
    // left.
    while w.total() > available {
        if w.list > 0 {
            w.list -= 1;
        } else if w.after > 0 {
            w.after -= 1;
        } else if w.centre > 0 {
            w.centre -= 1;
        } else if w.right > 0 {
            w.right -= 1;
        } else {
            w.left -= 1;
        }
    }

    if w.list == 0 {
        copy_into(scr, CENTRE, AFTER, w.after);
        draw_none(o, scr, available, frs);
        return;
    }

    o.put(scr, LEFT, frs, 0, 0, w.left);
    o.put(
        scr,
        RIGHT,
        frs,
        available - w.right,
        scr[RIGHT].cx - w.right,
        w.right,
    );

    // The three centre parts are placed from the middle of the space.
    let middle = w.left + ((available - w.right) - w.left) / 2;
    let list_at = middle.wrapping_sub(w.list / 2);
    o.put(
        scr,
        CENTRE,
        frs,
        list_at.wrapping_sub(w.centre),
        0,
        w.centre,
    );
    o.put(scr, AFTER, frs, list_at.wrapping_add(w.list), 0, w.after);

    // With no focus, the list's centre is kept in view.
    let (fs, fe) = if focus.0 == -1 || focus.1 == -1 {
        let c = (scr[list].cx / 2) as i32;
        (c, c)
    } else {
        focus
    };
    o.put_list(scr, list, frs, list_at, w.list, fs, fe);

    if w.abs_centre > available {
        w.abs_centre = available;
    }
    o.put(
        scr,
        ABSOLUTE_CENTRE,
        frs,
        (available - w.abs_centre) / 2,
        0,
        w.abs_centre,
    );
}

/// Draws with the list on the right (format_draw_right).
fn draw_right(
    o: &mut Out,
    scr: &mut [Screen],
    available: u32,
    list: usize,
    focus: (i32, i32),
    frs: &mut Vec<Range>,
) {
    let mut w = Widths::of(scr, list);

    // Trim first the centre, then the list, then the right, then after the list, then the
    // left.
    while w.total() > available {
        if w.centre > 0 {
            w.centre -= 1;
        } else if w.list > 0 {
            w.list -= 1;
        } else if w.right > 0 {
            w.right -= 1;
        } else if w.after > 0 {
            w.after -= 1;
        } else {
            w.left -= 1;
        }
    }

    if w.list == 0 {
        copy_into(scr, RIGHT, AFTER, w.after);
        draw_none(o, scr, available, frs);
        return;
    }

    o.put(scr, LEFT, frs, 0, 0, w.left);
    o.put(
        scr,
        AFTER,
        frs,
        available - w.after,
        scr[AFTER].cx - w.after,
        w.after,
    );

    // Right before the list, the centre halfway between the left and the right.
    let right_at = available - w.right - w.list - w.after;
    o.put(scr, RIGHT, frs, right_at, 0, w.right);
    o.put(
        scr,
        CENTRE,
        frs,
        (w.left + (right_at - w.left) / 2).wrapping_sub(w.centre / 2),
        scr[CENTRE].cx / 2 - w.centre / 2,
        w.centre,
    );

    // With no focus, the list's start is kept in view.
    let (fs, fe) = if focus.0 == -1 || focus.1 == -1 {
        (0, 0)
    } else {
        focus
    };
    o.put_list(scr, list, frs, available - w.list - w.after, w.list, fs, fe);

    if w.abs_centre > available {
        w.abs_centre = available;
    }
    o.put(
        scr,
        ABSOLUTE_CENTRE,
        frs,
        (available - w.abs_centre) / 2,
        0,
        w.abs_centre,
    );
}

/// Draws with the list in the centre of all the space (format_draw_absolute_centre).
fn draw_absolute_centre(
    o: &mut Out,
    scr: &mut [Screen],
    available: u32,
    list: usize,
    focus: (i32, i32),
    frs: &mut Vec<Range>,
) {
    let mut w = Widths::of(scr, list);

    // Trim first the centre, then the right, then the left.
    while w.left + w.centre + w.right > available {
        if w.centre > 0 {
            w.centre -= 1;
        } else if w.right > 0 {
            w.right -= 1;
        } else {
            w.left -= 1;
        }
    }

    // The list, what follows it and abs_centre are drawn over the rest, so trimmed apart:
    // first the list, then after it, then abs_centre.
    while w.list + w.after + w.abs_centre > available {
        if w.list > 0 {
            w.list -= 1;
        } else if w.after > 0 {
            w.after -= 1;
        } else {
            w.abs_centre -= 1;
        }
    }

    o.put(scr, LEFT, frs, 0, 0, w.left);
    o.put(
        scr,
        RIGHT,
        frs,
        available - w.right,
        scr[RIGHT].cx - w.right,
        w.right,
    );

    // The centre stays at the relative centre; only the list is in the absolute one.
    let middle = w.left + ((available - w.right) - w.left) / 2;
    o.put(scr, CENTRE, frs, middle.wrapping_sub(w.centre), 0, w.centre);

    let (fs, fe) = if focus.0 == -1 || focus.1 == -1 {
        let c = (scr[list].cx / 2) as i32;
        (c, c)
    } else {
        focus
    };

    // abs_centre and the list are centred together.
    let mut at = (available - w.list - w.abs_centre) / 2;
    o.put(scr, ABSOLUTE_CENTRE, frs, at, 0, w.abs_centre);
    at += w.abs_centre;
    o.put_list(scr, list, frs, at, w.list, fs, fe);
    at += w.list;
    o.put(scr, AFTER, frs, at, 0, w.after);
}

/// The part of a list a collapsed list keeps (format_draw_keep): its focus, and with
/// `neighbours` the window either side too, with how many windows lie before and after that
/// part. A list drawn without ranges has no windows to count.
fn keep(frs: &[Range], neighbours: bool, start: &mut u32, end: &mut u32) -> (u32, u32) {
    let (focus_start, focus_end) = (*start, *end);
    let (mut before, mut after) = (0u32, 0u32);
    let mut prev: Option<&Range> = None;
    let mut next: Option<&Range> = None;
    for fr in frs {
        if fr.s != LIST || fr.kind != StyleRangeType::Window {
            continue;
        }
        if fr.end <= focus_start {
            before += 1;
            if prev.map_or(true, |p| fr.start > p.start) {
                prev = Some(fr);
            }
        } else if fr.start >= focus_end {
            after += 1;
            if next.map_or(true, |n| fr.start < n.start) {
                next = Some(fr);
            }
        }
    }
    if neighbours {
        if let Some(p) = prev {
            *start = p.start;
            before -= 1;
        }
        if let Some(n) = next {
            *end = n.end;
            after -= 1;
        }
    }
    (before, after)
}

/// How many columns a number takes printed.
fn digits(n: u32) -> u32 {
    n.to_string().len() as u32
}

/// How wide a kept part of a list is with its markers (format_draw_focus_width): the left
/// marker if the list has entries before it, the right if it has entries after, each with the
/// number of windows on its side.
fn focus_width(scr: &[Screen], start: u32, end: u32, before: u32, after: u32) -> u32 {
    let mut width = end - start;
    if start != 0 && scr[LIST_LEFT].cx != 0 {
        width += scr[LIST_LEFT].cx;
        if before != 0 {
            width += digits(before) + 1;
        }
    }
    if end < scr[LIST].cx && scr[LIST_RIGHT].cx != 0 {
        width += scr[LIST_RIGHT].cx;
        if after != 0 {
            width += digits(after) + 1;
        }
    }
    width
}

/// Copies the kept part of a list to the focus screen with its ranges (format_draw_focus),
/// laid out as focus_width measures it: the left marker and the number of windows before, the
/// part, then the number after and the right marker, each number in its marker's style. The
/// markers are then part of the focus screen, so they are emptied and drawn no second time.
/// Returns where the kept part starts.
fn focus_into(
    scr: &mut [Screen],
    start: u32,
    end: u32,
    before: u32,
    after: u32,
    frs: &mut Vec<Range>,
) -> u32 {
    let width = end - start;
    let mut offset = 0;
    let (left_cx, right_cx, list_cx) = (scr[LIST_LEFT].cx, scr[LIST_RIGHT].cx, scr[LIST].cx);
    let left_gc = scr[LIST_LEFT].grid.get_cell(0, 0);
    let right_gc = scr[LIST_RIGHT].grid.get_cell(0, 0);
    let (head, tail) = scr.split_at_mut(FOCUS);
    ScreenWrite::with(&mut OwnScreen(&mut tail[0]), |w, h| {
        if start != 0 && left_cx != 0 {
            w.fast_copy(h, &head[LIST_LEFT], 0, 0, left_cx, 1);
            w.cursor_move(h, left_cx as i32, 0, false);
            if before != 0 {
                w.nputs(h, -1, &left_gc, &format!("{before} "));
            }
            offset = h.screen().cx;
        }
        w.fast_copy(h, &head[LIST], start, 0, width, 1);
        w.cursor_move(h, (offset + width) as i32, 0, false);
        if end < list_cx && right_cx != 0 {
            if after != 0 {
                w.nputs(h, -1, &right_gc, &format!(" {after}"));
            }
            w.fast_copy(h, &head[LIST_RIGHT], 0, 0, right_cx, 1);
            let cx = h.screen().cx;
            w.cursor_move(h, (cx + right_cx) as i32, 0, false);
        }
    });
    scr[LIST_LEFT].cx = 0;
    scr[LIST_RIGHT].cx = 0;

    update_ranges(frs, LIST, offset, start, width);
    for fr in frs.iter_mut() {
        if fr.s == LIST {
            fr.s = FOCUS;
        }
    }
    offset
}

/// Draws expanded text from the cursor in `available` columns over `base`, adding where each
/// range (`#[range=...]`) landed to `ranges` if given, and leaves the cursor where it was
/// (format_draw). Text with a style missing its ] draws nothing.
///
/// format_draw's default_colours is left out: every caller passed 0.
pub fn draw(
    w: &mut ScreenWrite,
    h: &mut dyn WriteTarget,
    base: &Cell,
    available: u32,
    expanded: &str,
    ranges: Option<&mut Vec<StyleRange>>,
) {
    let (ocx, ocy) = {
        let s = h.screen();
        (s.cx, s.cy)
    };
    let mut o = Out { w, h, ocx, ocy };
    if let Some(walked) = walk(base, expanded, ranges.is_some()) {
        let frs = arrange(&mut o, available, walked);
        if let Some(srs) = ranges {
            srs.extend(frs.into_iter().map(|fr| StyleRange {
                kind: fr.kind,
                argument: fr.argument,
                string: fr.string,
                start: fr.start,
                end: fr.end,
            }));
        }
    }

    // Back to where the cursor was.
    o.w.cursor_move(o.h, ocx as i32, ocy as i32, false);
}

/// What walking the text built: the screens, the ranges, the list's place, kind and focus,
/// and the fill colour.
struct Walked {
    scr: Vec<Screen>,
    frs: Vec<Range>,
    list_align: StyleAlign,
    list_kind: StyleList,
    focus: (i32, i32),
    fill: i32,
}

/// Draws `n` of one character in a style (format_draw_many).
fn draw_many(w: &mut ScreenWrite, s: &mut Screen, sy: &Style, ch: u8, n: usize) {
    let mut gc = sy.gc;
    gc.data = Utf8Data::one(ch);
    let mut h = OwnScreen(s);
    for _ in 0..n {
        w.cell(&mut h, &gc);
    }
}

/// Walks the text, writing each part to its screen and parsing styles as it goes; None when a
/// style has no closing ].
fn walk(base: &Cell, expanded: &str, want_ranges: bool) -> Option<Walked> {
    let b = expanded.as_bytes();
    let at = |i: usize| b.get(i).copied().unwrap_or(0);
    // At least one column, so empty text still has its screens.
    let size = (b.len() as u32).max(1);

    let mut base_default = *base;
    let mut current_default = *base;
    let mut sy = Style::from_cell(&current_default);
    let mut frs: Vec<Range> = Vec::new();
    let mut fr: Option<Range> = None;

    let mut scr: Vec<Screen> = (0..TOTAL).map(|_| Screen::new(size, 1, 0)).collect();
    let mut ctx: Vec<ScreenWrite> = Vec::with_capacity(TOTAL);
    for s in scr.iter_mut() {
        let mut h = OwnScreen(s);
        let mut w = ScreenWrite::start(&mut h);
        w.clear_end_of_line(&mut h, current_default.bg);
        ctx.push(w);
    }

    let mut current = LEFT;
    let mut map = [LEFT, LEFT, CENTRE, RIGHT, ABSOLUTE_CENTRE];
    let (mut focus_start, mut focus_end) = (-1i32, -1i32);
    let mut list_state = -1i32;
    let mut fill = -1i32;
    let mut list_kind = StyleList::On;
    let mut list_align = StyleAlign::Default;

    let mut cp = 0usize;
    while cp < b.len() {
        // Runs of #.
        if at(cp) == b'#' && at(cp + 1) != b'[' && at(cp + 1) != 0 {
            let mut n = 1usize;
            while at(cp + n) == b'#' {
                n += 1;
            }
            let even = n % 2 == 0;
            if at(cp + n) != b'[' {
                cp += n;
                let n = if even { n / 2 } else { n / 2 + 1 };
                draw_many(&mut ctx[current], &mut scr[current], &sy, b'#', n);
                continue;
            }
            if even {
                cp += n + 1;
            } else {
                cp += n - 1;
            }
            if sy.ignore {
                continue;
            }
            draw_many(&mut ctx[current], &mut scr[current], &sy, b'#', n / 2);
            if even {
                draw_many(&mut ctx[current], &mut scr[current], &sy, b'[', 1);
            }
            continue;
        }

        // Not a style: a character.
        if at(cp) != b'#' || at(cp + 1) != b'[' || sy.ignore {
            let mut ud = Utf8Data::default();
            let mut more = ud.open(at(cp));
            if more == Utf8State::More {
                loop {
                    cp += 1;
                    if at(cp) == 0 || more != Utf8State::More {
                        break;
                    }
                    more = ud.append(at(cp));
                }
                if more != Utf8State::Done {
                    cp -= ud.have as usize;
                }
            }
            if more != Utf8State::Done {
                // ASCII or not valid; nonprintable characters are left out.
                let c = at(cp);
                cp += 1;
                if !(0x20..=0x7e).contains(&c) {
                    continue;
                }
                ud = Utf8Data::one(c);
            }
            let mut gc = sy.gc;
            gc.data = ud;
            ctx[current].cell(&mut OwnScreen(&mut scr[current]), &gc);
            continue;
        }

        // A style: find its end and parse it.
        let e = super::skip(&expanded[cp + 2..], "]")?;
        let end = cp + 2 + e;
        let saved = sy.clone();
        if sy.parse(&current_default, &expanded[cp + 2..end]).is_err() {
            cp = end + 1;
            continue;
        }

        // A fill colour is kept for later.
        if sy.fill != 8 {
            fill = sy.fill;
        }

        // A style that pushes, pops or sets the default.
        match sy.default_type {
            StyleDefaultType::Push => current_default = saved.gc,
            StyleDefaultType::Pop => current_default = base_default,
            StyleDefaultType::Set => {
                base_default = saved.gc;
                current_default = saved.gc;
            }
            StyleDefaultType::Base => {}
        }
        sy.default_type = StyleDefaultType::Base;

        // The list state.
        match sy.list {
            StyleList::On | StyleList::Collapse | StyleList::FocusOnly => {
                // Entering the list, leaving a marker, or leaving the focus.
                if list_state != 0 {
                    fr = None;
                    if list_state == -1 {
                        list_kind = sy.list;
                    }
                    list_state = 0;
                    list_align = sy.align;
                }
                if focus_start != -1 && focus_end == -1 {
                    focus_end = scr[LIST].cx as i32;
                }
                current = LIST;
            }
            StyleList::Focus => {
                // Entering the focus: inside the list, once.
                if list_state == 0 && focus_start == -1 {
                    focus_start = scr[LIST].cx as i32;
                }
            }
            StyleList::Off => {
                // Leaving the list, or outside it.
                if list_state == 0 {
                    fr = None;
                    if focus_start != -1 && focus_end == -1 {
                        focus_end = scr[LIST].cx as i32;
                    }
                    map[list_align as usize] = AFTER;
                    if list_align == StyleAlign::Left {
                        map[StyleAlign::Default as usize] = AFTER;
                    }
                    list_state = 1;
                }
                current = map[sy.align as usize];
            }
            StyleList::LeftMarker | StyleList::RightMarker => {
                // Entering a marker: inside the list, if it has none yet.
                let marker = if sy.list == StyleList::LeftMarker {
                    LIST_LEFT
                } else {
                    LIST_RIGHT
                };
                if list_state == 0 && scr[marker].cx == 0 {
                    fr = None;
                    if focus_start != -1 && focus_end == -1 {
                        focus_start = -1;
                    }
                    current = marker;
                }
            }
        }

        // A change of range ends the current one and starts a new one if needed.
        if want_ranges {
            if let Some(r) = fr.take_if(|r| !is_type(r, &sy)) {
                if scr[current].cx != r.start {
                    frs.push(Range {
                        end: scr[current].cx,
                        ..r
                    });
                }
            }
            if fr.is_none() && sy.range_type != StyleRangeType::None {
                fr = Some(Range {
                    s: current,
                    start: scr[current].cx,
                    end: 0,
                    kind: sy.range_type,
                    argument: sy.range_argument,
                    string: sy.range_string.clone(),
                });
            }
        }

        cp = end + 1;
    }

    for (w, s) in ctx.iter_mut().zip(scr.iter_mut()) {
        w.stop(&mut OwnScreen(s));
    }
    Some(Walked {
        scr,
        frs,
        list_align,
        list_kind,
        focus: (focus_start, focus_end),
        fill,
    })
}

/// Fills, keeps the part of a list that keeps only part of itself, and draws the screens in
/// place; returns where the ranges landed.
fn arrange(o: &mut Out, available: u32, walked: Walked) -> Vec<Range> {
    let Walked {
        mut scr,
        mut frs,
        list_align,
        list_kind,
        mut focus,
        fill,
    } = walked;

    // Clear the available area.
    if fill != -1 {
        let gc = Cell {
            bg: fill,
            ..DEFAULT_CELL
        };
        for _ in 0..available {
            o.w.putc(o.h, &gc, b' ');
        }
    }

    // list=focus-only keeps its focus, always; list=collapse, when everything will not fit,
    // keeps its focus with the window either side, or the focus alone if those will not fit
    // either. The kept part is drawn alone between markers counting the windows left out.
    let mut list = LIST;
    let others =
        scr[LEFT].cx + scr[CENTRE].cx + scr[RIGHT].cx + scr[ABSOLUTE_CENTRE].cx + scr[AFTER].cx;
    let (fs, fe) = focus;
    if list_align != StyleAlign::Default
        && fs != -1
        && fe > fs
        && (list_kind == StyleList::FocusOnly
            || (list_kind == StyleList::Collapse && others + scr[LIST].cx > available))
    {
        let (fs, fe) = (fs as u32, fe as u32);
        let (mut ks, mut ke) = (fs, fe);
        let (mut before, mut after) =
            keep(&frs, list_kind == StyleList::Collapse, &mut ks, &mut ke);
        if others + focus_width(&scr, ks, ke, before, after) > available {
            (ks, ke) = (fs, fe);
            (before, after) = keep(&frs, false, &mut ks, &mut ke);
        }
        let n = focus_into(&mut scr, ks, ke, before, after, &mut frs);
        list = FOCUS;
        focus = ((n + fs - ks) as i32, (n + fe - ks) as i32);
    }

    // How the screens are arranged depends on where the list is.
    match list_align {
        StyleAlign::Default => draw_none(o, &scr, available, &mut frs),
        StyleAlign::Left => draw_left(o, &mut scr, available, list, focus, &mut frs),
        StyleAlign::Centre => draw_centre(o, &mut scr, available, list, focus, &mut frs),
        StyleAlign::Right => draw_right(o, &mut scr, available, list, focus, &mut frs),
        StyleAlign::AbsoluteCentre => {
            draw_absolute_centre(o, &mut scr, available, list, focus, &mut frs)
        }
    }
    frs
}

#[cfg(test)]
mod draw_tests {
    //! format_draw's cases, each expectation worked through format-draw.c: escapes and
    //! characters, alignment and trimming, fill, styles and the default stack, ranges, and
    //! lists (whole, cut with markers, collapse, focus-only, centre and right).

    use super::*;

    /// Draws `text` over the default cell into a fresh one-row screen `width` wide, from
    /// column `at`; gives the screen and the ranges.
    fn drawn_at(width: u32, at: u32, text: &str) -> (Screen, Vec<StyleRange>) {
        let mut s = Screen::new(width + at, 1, 0);
        let mut ranges = Vec::new();
        ScreenWrite::with(&mut OwnScreen(&mut s), |w, h| {
            w.cursor_move(h, at as i32, 0, false);
            draw(w, h, &DEFAULT_CELL, width, text, Some(&mut ranges));
        });
        (s, ranges)
    }

    fn drawn(width: u32, text: &str) -> (String, Vec<StyleRange>) {
        let (s, ranges) = drawn_at(width, 0, text);
        (row(&s), ranges)
    }

    fn row(s: &Screen) -> String {
        s.grid
            .view_string_cells(0, 0, s.size_x())
            .trim_end()
            .to_string()
    }

    fn cell(s: &Screen, x: u32) -> Cell {
        s.grid.view_get_cell(x, 0)
    }

    /// Ranges as (kind, argument, start, end).
    fn spans(ranges: &[StyleRange]) -> Vec<(StyleRangeType, u32, u32, u32)> {
        ranges
            .iter()
            .map(|r| (r.kind, r.argument, r.start, r.end))
            .collect()
    }

    fn window(n: u32, start: u32, end: u32) -> (StyleRangeType, u32, u32, u32) {
        (StyleRangeType::Window, n, start, end)
    }

    #[test]
    fn escapes_and_characters() {
        // ## is one #, ### two; ##[ is a # and a [, not a style.
        let text = "a##b###c ##[x";
        let (r, _) = drawn(20, text);
        assert_eq!(r, "a#b##c #[x");
        assert_eq!(width(text), 10);

        // Control characters are left out; a wide character takes two columns.
        let (s, _) = drawn_at(10, 0, "a\x01\u{e9}\u{6f22}b");
        assert_eq!(cell(&s, 0).data.bytes(), b"a");
        assert_eq!(cell(&s, 1).data.bytes(), "\u{e9}".as_bytes());
        assert_eq!(cell(&s, 2).data.bytes(), "\u{6f22}".as_bytes());
        assert_eq!(cell(&s, 4).data.bytes(), b"b");
        assert_eq!(width("a\x01\u{e9}\u{6f22}b"), 5);

        // ignore draws later styles as text.
        assert_eq!(drawn(20, "#[ignore]#[fg=red]x").0, "#[fg=red]x");

        // A style with no closing ] draws nothing at all.
        let (r, ranges) = drawn(10, "ab#[fg=red");
        assert_eq!(r, "");
        assert!(ranges.is_empty());

        // Empty text draws nothing.
        assert_eq!(drawn(10, "").0, "");
    }

    #[test]
    fn alignment() {
        assert_eq!(
            drawn(9, "#[align=left]L#[align=centre]C#[align=right]R").0,
            "L   C   R"
        );
        // The centre is the middle of what the left and right leave; the absolute centre the
        // middle of all of it.
        assert_eq!(drawn(11, "#[align=left]LLL#[align=centre]C").0, "LLL    C");
        assert_eq!(
            drawn(11, "#[align=left]LLL#[align=absolute-centre]A").0,
            "LLL  A"
        );
    }

    #[test]
    fn drawing_starts_at_the_cursor_and_leaves_it() {
        let (s, _) = drawn_at(4, 3, "#[align=right]R");
        assert_eq!(row(&s), "      R");
        assert_eq!(s.cx, 3);
    }

    #[test]
    fn trimming_keeps_left_and_right_over_the_centre() {
        // The centre goes first, from both its ends.
        assert_eq!(
            drawn(8, "#[align=left]ab#[align=centre]cdefg#[align=right]yz").0,
            "abcdefyz"
        );
        // Then the right, from its start.
        assert_eq!(
            drawn(7, "#[align=left]abcdef#[align=right]XYZ").0,
            "abcdefZ"
        );
    }

    #[test]
    fn fill() {
        let (s, _) = drawn_at(5, 0, "#[fill=red]x");
        assert_eq!(row(&s), "x");
        assert_eq!(cell(&s, 0).bg, 8);
        for x in 1..5 {
            assert_eq!(cell(&s, x).bg, 1, "column {x}");
        }
        // No fill leaves the rest alone.
        let (s, _) = drawn_at(5, 0, "x");
        assert_eq!(cell(&s, 1).bg, 8);
    }

    #[test]
    fn styles_and_the_default_stack() {
        let (s, _) = drawn_at(10, 0, "#[fg=red]a#[default]b");
        assert_eq!((cell(&s, 0).fg, cell(&s, 1).fg), (1, 8));

        // push-default makes the current style what default means until pop-default.
        let (s, _) = drawn_at(
            10,
            0,
            "#[fg=blue]#[push-default]x#[default]y#[pop-default]#[default]z",
        );
        assert_eq!(row(&s), "xyz");
        assert_eq!((cell(&s, 0).fg, cell(&s, 1).fg, cell(&s, 2).fg), (4, 4, 8));

        // set-default changes the base too, so pop-default comes back to it.
        let (s, _) = drawn_at(
            10,
            0,
            "#[fg=green]#[set-default]#[fg=red]x#[pop-default]#[default]y",
        );
        assert_eq!((cell(&s, 0).fg, cell(&s, 1).fg), (1, 2));
    }

    #[test]
    fn ranges() {
        let (r, ranges) = drawn(
            20,
            "#[range=left]L#[norange]  #[range=window|3]w3#[norange]#[range=user|hi]U#[norange]",
        );
        assert_eq!(r, "L  w3U");
        assert_eq!(
            spans(&ranges),
            vec![
                (StyleRangeType::Left, 0, 0, 1),
                window(3, 3, 5),
                (StyleRangeType::User, 0, 5, 6)
            ]
        );
        assert_eq!(ranges[2].string, "hi");

        // A range is moved with its part.
        let (r, ranges) = drawn(10, "#[align=right range=right]R#[norange]");
        assert_eq!(r, "         R");
        assert_eq!(spans(&ranges), vec![(StyleRangeType::Right, 0, 9, 10)]);

        // One never ended is dropped, as is one with nothing in it.
        assert!(drawn(10, "#[range=left]L").1.is_empty());
        assert!(drawn(10, "#[range=left]#[norange]L").1.is_empty());

        // Without asking for ranges, none are kept.
        let mut s = Screen::new(10, 1, 0);
        ScreenWrite::with(&mut OwnScreen(&mut s), |w, h| {
            draw(w, h, &DEFAULT_CELL, 10, "#[range=left]L#[norange]", None)
        });
        assert_eq!(row(&s), "L");
    }

    #[test]
    fn a_list_that_fits_is_drawn_whole() {
        let text = "#[align=left]AB#[list=on]#[range=window|1]w1#[norange] \
                    #[range=window|2 list=focus]w2#[norange list=on]#[nolist]Z";
        let (r, ranges) = drawn(20, text);
        assert_eq!(r, "ABw1 w2Z");
        assert_eq!(spans(&ranges), vec![window(1, 2, 4), window(2, 5, 7)]);
    }

    #[test]
    fn a_list_too_long_is_cut_around_its_focus_with_markers() {
        let text = "#[list=on align=left]#[list=left-marker]<#[list=right-marker]>#[list=on]\
                    aaaa bbbb #[list=focus]cccc#[list=on] dddd";
        assert_eq!(drawn(8, text).0, "< cccc >");
        // Room for it all: no markers.
        assert_eq!(drawn(19, text).0, "aaaa bbbb cccc dddd");
    }

    /// The window bar's shape: markers, windows 1..=n each with its range, the current one the
    /// focus, and a right part after the list.
    fn bar(kind: &str, n: u32, current: u32) -> String {
        let mut s =
            format!("#[list={kind} align=left]#[list=left-marker]<#[list=right-marker]>#[list=on]");
        for i in 1..=n {
            if i == current {
                s += &format!("#[range=window|{i} list=focus]w{i}#[norange list=on]");
            } else {
                s += &format!("#[range=window|{i}]w{i}#[norange]");
            }
            if i != n {
                s += " ";
            }
        }
        s + "#[nolist align=right]R"
    }

    #[test]
    fn collapse_draws_everything_when_it_fits() {
        let (r, ranges) = drawn(30, &bar("collapse", 5, 3));
        assert_eq!(r, format!("w1 w2 w3 w4 w5{}R", " ".repeat(15)));
        assert_eq!(
            spans(&ranges),
            vec![
                window(1, 0, 2),
                window(2, 3, 5),
                window(3, 6, 8),
                window(4, 9, 11),
                window(5, 12, 14)
            ]
        );
    }

    #[test]
    fn collapse_keeps_the_focus_and_its_neighbours_counting_the_rest() {
        let (r, ranges) = drawn(16, &bar("collapse", 7, 4));
        assert_eq!(r, "<2 w3 w4 w5 2> R");
        assert_eq!(
            spans(&ranges),
            vec![window(3, 3, 5), window(4, 6, 8), window(5, 9, 11)]
        );
    }

    #[test]
    fn collapse_keeps_the_focus_alone_when_neighbours_will_not_fit() {
        let (r, ranges) = drawn(12, &bar("collapse", 5, 3));
        assert_eq!(r, "<2 w3 2>   R");
        assert_eq!(spans(&ranges), vec![window(3, 3, 5)]);
    }

    #[test]
    fn focus_only_keeps_the_focus_however_much_room() {
        let (r, ranges) = drawn(40, &bar("focus-only", 7, 4));
        assert_eq!(r, format!("<3 w4 3>{}R", " ".repeat(31)));
        assert_eq!(spans(&ranges), vec![window(4, 3, 5)]);

        // The first window has nothing before it: no left marker or count.
        let (r, _) = drawn(20, &bar("focus-only", 3, 1));
        assert_eq!(r, format!("w1 2>{}R", " ".repeat(14)));
    }

    #[test]
    fn a_list_in_the_centre_or_on_the_right() {
        assert_eq!(
            drawn(
                12,
                "#[align=left]L#[list=on align=centre]abcd#[nolist align=right]R"
            )
            .0,
            "L   abcd   R"
        );
        // On the right, what follows the list ends the line.
        assert_eq!(
            drawn(12, "#[align=left]L#[list=on align=right]abcd#[nolist]Z").0,
            "L      abcdZ"
        );
    }
}
