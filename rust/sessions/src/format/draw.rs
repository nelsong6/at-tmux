//! Drawing a format's styled text into a screen (format-draw.c), with its ranges (where a
//! click on the status bar lands), and measuring and trimming expanded text with its #[...]
//! styles and ## escapes taken into account.
//!
//! format_draw itself writes cells through the screen's writer and parses styles (S1's
//! screen-write.c and style.c); it is ported once S1 lands. Measuring and trimming need only
//! each character's width.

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
