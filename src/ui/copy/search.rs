//! Searching (window-copy.c's search functions): text or a regular expression, up or down
//! through `backing` across wrapped lines, jumping to the next match and marking every match
//! on the view.

use super::*;
use crate::screen::grid::{flag, line_flag, Line, DEFAULT_CELL};
use crate::screen::utf8::Utf8State;
use regex::bytes::{Regex, RegexBuilder};
use std::time::Instant;

/// The search string as cells, laid out as tmux writes it into a one-line screen
/// (screen_write_strlen and screen_write_nputs): a character of each UTF-8 sequence with its
/// width, a wide one followed by padding; tabs and printable ASCII as themselves; other
/// control characters left out. None if it is no cells wide.
pub(crate) fn search_grid(s: &str) -> Option<Grid> {
    let chars = string_cells(s.as_bytes());
    let width: u32 = chars.iter().map(|u| u.width as u32).sum();
    if width == 0 {
        return None;
    }
    let mut gd = Grid::new(width, 1, 0);
    let mut x = 0;
    for ud in chars {
        if ud.width == 0 {
            continue;
        }
        let mut gc = DEFAULT_CELL;
        gc.data = ud;
        gd.set_cell(x, 0, &gc);
        for i in 1..ud.width as u32 {
            gd.set_padding(x + i, 0);
        }
        x += ud.width as u32;
    }
    Some(gd)
}

/// The characters screen_write_nputs would write for `s`.
fn string_cells(s: &[u8]) -> Vec<Utf8Data> {
    let mut out = Vec::new();
    let mut i = 0;
    while i < s.len() {
        let ch = s[i];
        let mut ud = Utf8Data::default();
        if ch > 0x7f && ud.open(ch) == Utf8State::More {
            i += 1;
            let left = s.len() - i;
            if left < ud.size as usize - 1 {
                break;
            }
            let mut more;
            loop {
                more = ud.append(s[i]);
                if more != Utf8State::More {
                    break;
                }
                i += 1;
            }
            i += 1;
            if more == Utf8State::Done {
                out.push(ud);
            }
        } else {
            if ch == b'\t' || (ch > 0x1f && ch < 0x7f) {
                out.push(Utf8Data::one(ch));
            }
            i += 1;
        }
    }
    out
}

/// Whether a string has no upper case ASCII, so the search ignores case
/// (window_copy_is_lowercase).
pub(crate) fn is_lowercase(s: &str) -> bool {
    !s.bytes().any(|b| b.is_ascii_uppercase())
}

/// Compiles a search's regular expression (regcomp with REG_EXTENDED, REG_ICASE for `cis`).
pub(crate) fn compile(pattern: &[u8], cis: bool) -> Option<Regex> {
    let pattern = std::str::from_utf8(pattern).ok()?;
    RegexBuilder::new(pattern)
        .case_insensitive(cis)
        .build()
        .ok()
}

/// One match of `re` in `hay` (regexec with one regmatch): its start and end. `notbol` is
/// REG_NOTBOL: the start of `hay` is not the start of a line, so `^` can't match there.
fn exec(re: &Regex, hay: &[u8], notbol: bool) -> Option<(usize, usize)> {
    if notbol {
        let mut h = Vec::with_capacity(hay.len() + 1);
        h.push(b'\n');
        h.extend_from_slice(hay);
        re.find_at(&h, 1).map(|m| (m.start() - 1, m.end() - 1))
    } else {
        re.find(hay).map(|m| (m.start(), m.end()))
    }
}

/// Whether a cell of `gd` is the search string's cell `spx` (window_copy_search_compare): a
/// tab in the string matches a tab cell; case is ignored for ASCII with `cis`.
fn search_compare(gd: &Grid, px: u32, py: u32, sgd: &Grid, spx: u32, cis: bool) -> bool {
    let gc = gd.get_cell(px, py);
    let sgc = sgd.get_cell(spx, 0);
    let (ud, sud) = (&gc.data, &sgc.data);
    if sud.data[0] == b'\t' && sud.size == 1 && gc.flags & flag::TAB != 0 {
        return true;
    }
    if ud.size != sud.size || ud.width != sud.width {
        return false;
    }
    if cis && ud.size == 1 {
        return ud.data[0].to_ascii_lowercase() == sud.data[0];
    }
    ud.data[..ud.size as usize] == sud.data[..sud.size as usize]
}

/// The first match of `sgd` on line `py` starting from a column in `first..last`, reading on
/// into the lines it wraps into (window_copy_search_lr).
pub(crate) fn search_lr(
    gd: &Grid,
    sgd: &Grid,
    py: u32,
    first: u32,
    last: u32,
    cis: bool,
) -> Option<u32> {
    let endline = gd.hsize + gd.sy - 1;
    for ax in first..last {
        let mut padding = 0u32;
        let mut bx = 0;
        while bx < sgd.sx {
            let mut px = ax + bx + padding;
            let mut pywrap = py;
            // Into the wrapped line.
            while px >= gd.sx && pywrap < endline {
                if gd.get_line(pywrap).flags & line_flag::WRAPPED == 0 {
                    break;
                }
                px -= gd.sx;
                pywrap += 1;
            }
            // Off the end of the grid.
            if px.wrapping_sub(padding) >= gd.sx {
                break;
            }
            let gc = gd.get_cell(px, pywrap);
            if gc.flags & flag::TAB != 0 {
                padding += gc.data.width as u32 - 1;
            }
            if !search_compare(gd, px, pywrap, sgd, bx, cis) {
                break;
            }
            bx += 1;
        }
        if bx == sgd.sx {
            return Some(ax);
        }
    }
    None
}

/// The last match starting from a column in `first..last` (window_copy_search_rl).
pub(crate) fn search_rl(
    gd: &Grid,
    sgd: &Grid,
    py: u32,
    first: u32,
    last: u32,
    cis: bool,
) -> Option<u32> {
    let endline = gd.hsize + gd.sy - 1;
    let mut ax = last;
    while ax > first {
        let mut padding = 0u32;
        let mut bx = 0;
        while bx < sgd.sx {
            let mut px = ax - 1 + bx + padding;
            let mut pywrap = py;
            while px >= gd.sx && pywrap < endline {
                if gd.get_line(pywrap).flags & line_flag::WRAPPED == 0 {
                    break;
                }
                px -= gd.sx;
                pywrap += 1;
            }
            if px.wrapping_sub(padding) >= gd.sx {
                break;
            }
            let gc = gd.get_cell(px, pywrap);
            if gc.flags & flag::TAB != 0 {
                padding += gc.data.width as u32 - 1;
            }
            if !search_compare(gd, px, pywrap, sgd, bx, cis) {
                break;
            }
            bx += 1;
        }
        if bx == sgd.sx {
            return Some(ax - 1);
        }
        ax -= 1;
    }
    None
}

/// A cell's text for matching (window_copy_cellstring): a space past the line's cells,
/// nothing for padding, a tab for a tab.
fn cellstring(gl: &Line, px: u32) -> CellStr {
    if px >= gl.cellsize() {
        return CellStr::one(b' ');
    }
    let gc = gl.get_cell(px);
    if gc.flags & flag::PADDING != 0 {
        return CellStr::empty();
    }
    if gc.flags & flag::TAB != 0 {
        return CellStr::one(b'\t');
    }
    CellStr {
        data: gc.data.data,
        len: gc.data.size as usize,
    }
}

#[derive(Clone, Copy)]
struct CellStr {
    data: [u8; crate::screen::utf8::UTF8_SIZE],
    len: usize,
}

impl CellStr {
    fn one(b: u8) -> Self {
        let mut data = [0; crate::screen::utf8::UTF8_SIZE];
        data[0] = b;
        CellStr { data, len: 1 }
    }
    fn empty() -> Self {
        CellStr {
            data: [0; crate::screen::utf8::UTF8_SIZE],
            len: 0,
        }
    }
    fn bytes(&self) -> &[u8] {
        &self.data[..self.len]
    }
}

/// Appends the text of columns `first..last` of line `py` (window_copy_stringify); a line the
/// grid doesn't have adds nothing.
pub(crate) fn stringify(gd: &Grid, py: u32, first: u32, last: u32, buf: &mut Vec<u8>) {
    let Some(gl) = gd.peek_line(py) else {
        return;
    };
    for ax in first..last {
        buf.extend_from_slice(cellstring(gl, ax).bytes());
    }
}

/// The cell where `s` starts, counting `ncells` cells from (px, py) on through the lines they
/// wrap into: the first from which the cells' text runs on as `s` does; one past the end if
/// none (window_copy_cstrtocellpos).
fn cstrtocellpos(gd: &Grid, ncells: u32, px: &mut u32, py: &mut u32, s: &[u8]) {
    let mut cells: Vec<CellStr> = Vec::with_capacity(ncells as usize);
    let mut x = *px;
    let mut pywrap = *py;
    let Some(mut gl) = gd.peek_line(pywrap) else {
        return;
    };
    while (cells.len() as u32) < ncells {
        cells.push(cellstring(gl, x));
        x += 1;
        if x == gd.sx {
            x = 0;
            pywrap += 1;
            match gd.peek_line(pywrap) {
                Some(l) => gl = l,
                None => break,
            }
        }
    }
    // tmux read past what it filled here; a cell it never filled is nothing.
    cells.resize(ncells as usize, CellStr::empty());

    // The starting cell.
    let len = s.len();
    let mut cell = 0usize;
    while cell < ncells as usize {
        let mut ccell = cell;
        let mut pos = 0usize;
        let mut matched = true;
        while ccell < ncells as usize {
            if pos >= len {
                matched = false;
                break;
            }
            let d = cells[ccell].bytes();
            if d.len() == 1 {
                if s[pos] != d[0] {
                    matched = false;
                    break;
                }
                pos += 1;
            } else {
                let dlen = d.len().min(len - pos);
                if s[pos..pos + dlen] != d[..dlen] {
                    matched = false;
                    break;
                }
                pos += dlen;
            }
            ccell += 1;
        }
        if matched {
            break;
        }
        cell += 1;
    }

    // One past the end if not found.
    let mut x = *px + cell as u32;
    let mut y = *py;
    while x >= gd.sx {
        x -= gd.sx;
        y += 1;
    }
    *px = x;
    *py = y;
}

/// Line `py` from `first` and the lines it wraps into, as text, and how many cells that is.
fn wrapped_text(gd: &Grid, py: u32, first: u32) -> (Vec<u8>, u32) {
    let mut buf = Vec::new();
    stringify(gd, py, first, gd.sx, &mut buf);
    let mut len = gd.sx - first;
    let endline = gd.hsize + gd.sy - 1;
    let mut pywrap = py;
    while pywrap <= endline && len < SEARCH_MAX_LINE {
        if gd.get_line(pywrap).flags & line_flag::WRAPPED == 0 {
            break;
        }
        pywrap += 1;
        stringify(gd, pywrap, 0, gd.sx, &mut buf);
        len += gd.sx;
    }
    (buf, len)
}

/// The first match of `re` on line `py` starting in `first..last`: its column and width in
/// cells (window_copy_search_lr_regex).
pub(crate) fn search_lr_regex(
    gd: &Grid,
    py: u32,
    first: u32,
    last: u32,
    re: &Regex,
) -> Option<(u32, u32)> {
    // The last match may have ended a line.
    if first >= last {
        return None;
    }
    let (buf, mut len) = wrapped_text(gd, py, first);
    if let Some((so, eo)) = exec(re, &buf, first != 0) {
        if so != eo {
            let mut foundx = first;
            let mut foundy = py;
            cstrtocellpos(gd, len, &mut foundx, &mut foundy, &buf[so..]);
            if foundy == py && foundx < last {
                let ppx = foundx;
                len -= foundx - first;
                cstrtocellpos(gd, len, &mut foundx, &mut foundy, &buf[eo..]);
                let mut psx = foundx;
                while foundy > py {
                    psx += gd.sx;
                    foundy -= 1;
                }
                return Some((ppx, psx - ppx));
            }
        }
    }
    None
}

/// The last match of `re` on line `py` starting in `first..last` (window_copy_search_rl_regex).
pub(crate) fn search_rl_regex(
    gd: &Grid,
    py: u32,
    first: u32,
    last: u32,
    re: &Regex,
) -> Option<(u32, u32)> {
    let (buf, len) = wrapped_text(gd, py, first);
    last_regex(gd, py, first, last, len, &buf, re, first != 0)
}

/// The last match in a range (window_copy_last_regex): each match in turn until one starts
/// past `last` or on a later line.
#[allow(clippy::too_many_arguments)]
fn last_regex(
    gd: &Grid,
    py: u32,
    first: u32,
    last: u32,
    mut len: u32,
    buf: &[u8],
    re: &Regex,
    notbol: bool,
) -> Option<(u32, u32)> {
    let mut foundx = first;
    let mut foundy = py;
    let mut oldx = first;
    let mut px = 0usize;
    let mut savepx = 0;
    let mut savesx = 0;
    while let Some((so, eo)) = exec(re, &buf[px..], notbol) {
        if so == eo {
            break;
        }
        cstrtocellpos(gd, len, &mut foundx, &mut foundy, &buf[px + so..]);
        if foundy > py || foundx >= last {
            break;
        }
        len -= foundx - oldx;
        savepx = foundx;
        cstrtocellpos(gd, len, &mut foundx, &mut foundy, &buf[px + eo..]);
        if foundy > py || foundx >= last {
            let mut psx = foundx;
            while foundy > py {
                psx += gd.sx;
                foundy -= 1;
            }
            return Some((savepx, psx - savepx));
        } else {
            savesx = foundx - savepx;
            len -= savesx;
            oldx = foundx;
        }
        px += eo;
    }
    if savesx > 0 {
        Some((savepx, savesx))
    } else {
        None
    }
}

/// A backward match at the start of a line that a wrapped line above runs into: the
/// longest match ending at the same place, from the lines above (window_copy_search_back_overlap).
fn search_back_overlap(
    gd: &Grid,
    re: &Regex,
    ppx: &mut u32,
    psx: &mut u32,
    ppy: &mut u32,
    endline: u32,
) {
    let mut oldendx = *ppx + *psx;
    let mut oldendy = *ppy - 1;
    while oldendx > gd.sx - 1 {
        oldendx -= gd.sx;
        oldendy += 1;
    }
    let mut endx = oldendx;
    let mut endy = oldendy;
    let mut px = *ppx;
    let mut py = *ppy;
    let mut found = true;
    while found
        && px == 0
        && py.wrapping_sub(1) > endline
        && py >= 2
        && gd.get_line(py - 2).flags & line_flag::WRAPPED != 0
        && endx == oldendx
        && endy == oldendy
    {
        py -= 1;
        match search_rl_regex(gd, py - 1, 0, gd.sx, re) {
            Some((x, sx)) => {
                px = x;
                endx = px + sx;
                endy = py - 1;
                while endx > gd.sx - 1 {
                    endx -= gd.sx;
                    endy += 1;
                }
                if endx == oldendx && endy == oldendy {
                    *ppx = px;
                    *ppy = py;
                }
            }
            None => found = false,
        }
    }
}

impl CopyMode {
    /// Searches for `sgd` (or its text as a regular expression) from (fx, fy) to `endline`,
    /// down if `down`, wrapping round once with `wrap`; jumps to the match (window_copy_search_jump).
    #[allow(clippy::too_many_arguments)]
    fn search_jump(
        &mut self,
        sgd: &Grid,
        mut fx: u32,
        fy: u32,
        endline: u32,
        cis: bool,
        wrap: bool,
        down: bool,
        regex: bool,
    ) -> bool {
        let gd = &self.backing.grid;
        let re = if regex {
            let mut sbuf = Vec::new();
            stringify(sgd, 0, 0, sgd.sx, &mut sbuf);
            match compile(&sbuf, cis) {
                Some(re) => Some(re),
                None => return false,
            }
        } else {
            None
        };

        let mut found = None;
        if down {
            let mut i = fy;
            while i <= endline {
                let r = match &re {
                    Some(re) => search_lr_regex(gd, i, fx, gd.sx, re).map(|(x, _)| x),
                    None => search_lr(gd, sgd, i, fx, gd.sx, cis),
                };
                if let Some(px) = r {
                    found = Some((px, i));
                    break;
                }
                fx = 0;
                i += 1;
            }
        } else {
            let mut i = fy + 1;
            while endline < i {
                let r = match &re {
                    Some(re) => {
                        search_rl_regex(gd, i - 1, 0, fx + 1, re).map(|(mut px, mut sx)| {
                            search_back_overlap(gd, re, &mut px, &mut sx, &mut i, endline);
                            px
                        })
                    }
                    None => search_rl(gd, sgd, i - 1, 0, fx + 1, cis),
                };
                if let Some(px) = r {
                    found = Some((px, i - 1));
                    break;
                }
                fx = gd.sx - 1;
                i -= 1;
            }
        }

        if let Some((px, py)) = found {
            self.scroll_to(px, py, true);
            return true;
        }
        if wrap {
            let (hsize, sy, sx) = (gd.hsize, gd.sy, gd.sx);
            return self.search_jump(
                sgd,
                if down { 0 } else { sx - 1 },
                if down { 0 } else { hsize + sy - 1 },
                fy,
                cis,
                false,
                down,
                regex,
            );
        }
        false
    }

    /// One position left of (fx, fy) in `backing`, back to the end of the grid at its start
    /// with `wrapflag` (window_copy_move_left).
    fn move_left(&self, fx: &mut u32, fy: &mut u32, wrapflag: bool) {
        let s = &self.backing.grid;
        if *fx == 0 {
            if *fy == 0 {
                if wrapflag {
                    *fx = s.sx - 1;
                    *fy = s.hsize + s.sy - 1;
                }
                return;
            }
            *fx = s.sx - 1;
            *fy -= 1;
        } else {
            *fx -= 1;
        }
    }

    /// One position right (window_copy_move_right).
    fn move_right(&self, fx: &mut u32, fy: &mut u32, wrapflag: bool) {
        let s = &self.backing.grid;
        if *fx == s.sx - 1 {
            if *fy == s.hsize + s.sy - 1 {
                if wrapflag {
                    *fx = 0;
                    *fy = 0;
                }
                return;
            }
            *fx = 0;
            *fy += 1;
        } else {
            *fx += 1;
        }
    }

    /// Past the match (fx, fy) is in (window_copy_move_after_search_mark).
    fn move_after_search_mark(&self, fx: &mut u32, fy: &mut u32, wrapflag: bool) {
        let Some(marks) = &self.searchmark else {
            return;
        };
        let s = &self.backing.grid;
        if let Some(start) = self.search_mark_at(*fx, *fy) {
            if marks[start] != 0 {
                while let Some(at) = self.search_mark_at(*fx, *fy) {
                    if marks[at] != marks[start] {
                        break;
                    }
                    // Not wrapping and at the end of the grid.
                    if !wrapflag && *fx == s.sx - 1 && *fy == s.hsize + s.sy - 1 {
                        break;
                    }
                    self.move_right(fx, fy, wrapflag);
                }
            }
        }
    }

    /// Searches for the search string, down if `down` (window_copy_search): jumps to the next
    /// match, marks every match on the view, and leaves the cursor at the match's start (vi,
    /// or up) or just after it (emacs, down). A regular expression with none of its special
    /// characters is searched as text.
    pub(crate) fn search(&mut self, down: bool, mut regex: bool) -> bool {
        let Some(str_) = self.searchstr.clone() else {
            return false;
        };
        if regex && !str_.bytes().any(|b| b"^$*+()?[].\\".contains(&b)) {
            regex = false;
        }
        self.searchdirection = down;
        if self.timeout {
            return false;
        }

        let visible_only =
            if self.searchall || self.pane_search.as_ref().is_none_or(|(_, r)| *r != regex) {
                self.searchall = false;
                false
            } else {
                self.pane_search.as_ref().is_some_and(|(s, _)| *s == str_)
            };
        if !visible_only && self.searchmark.is_some() {
            self.clear_marks();
        }
        self.pane_search = Some((str_.clone(), regex));

        let mut fx = self.cx;
        let mut fy = self.hsize() - self.oy + self.cy;

        let Some(ss) = search_grid(&str_) else {
            return false;
        };
        let wrapflag = self.wrap_search;
        let cis = is_lowercase(&str_);
        let keys = self.keys;

        let endline = if down {
            // emacs leaves the cursor after the match going down; vi at its start either way,
            // so a vi search down starts after the match the cursor is on.
            if keys == ModeKeys::Vi {
                if self.searchmark.is_some() {
                    self.move_after_search_mark(&mut fx, &mut fy, wrapflag);
                } else {
                    // No marks: after the cursor.
                    self.move_right(&mut fx, &mut fy, wrapflag);
                }
            }
            self.gd().hsize + self.gd().sy - 1
        } else {
            self.move_left(&mut fx, &mut fy, wrapflag);
            0
        };

        let found = self.search_jump(&ss, fx, fy, endline, cis, wrapflag, down, regex);
        if found {
            self.search_marks(Some(&ss), regex, visible_only);
            fx = self.cx;
            fy = self.hsize() - self.oy + self.cy;

            // Down: if the cursor isn't at the match's start, search again.
            if down {
                if let (Some(at), Some(marks)) = (self.search_mark_at(fx, fy), &self.searchmark) {
                    if at > 0 && marks[at] == marks[at - 1] {
                        self.move_after_search_mark(&mut fx, &mut fy, wrapflag);
                        self.search_jump(&ss, fx, fy, endline, cis, wrapflag, down, regex);
                        fx = self.cx;
                        fy = self.hsize() - self.oy + self.cy;
                    }
                }
            }

            if down {
                // emacs: just after the match.
                if keys == ModeKeys::Emacs {
                    self.move_after_search_mark(&mut fx, &mut fy, wrapflag);
                    self.cx = fx;
                    self.cy = fy - self.hsize() + self.oy;
                }
            } else if let Some(start) = self.search_mark_at(fx, fy) {
                // Up: at the match's start.
                while let Some(at) = self.search_mark_at(fx, fy) {
                    let same = self.searchmark.as_ref().is_some_and(|m| m[at] == m[start]);
                    if !same {
                        break;
                    }
                    self.cx = fx;
                    self.cy = fy - self.hsize() + self.oy;
                    if at == 0 {
                        break;
                    }
                    self.move_left(&mut fx, &mut fy, false);
                }
            }
        }
        self.dirty = true;
        found
    }

    /// The lines the view shows, from the start of the wrapped line at its top
    /// (window_copy_visible_lines).
    fn visible_lines(&self) -> (u32, u32) {
        let gd = self.gd();
        let mut start = gd.hsize - self.oy;
        while start > 0 {
            match gd.peek_line(start - 1) {
                Some(gl) if gl.flags & line_flag::WRAPPED != 0 => start -= 1,
                _ => break,
            }
        }
        (start, gd.hsize - self.oy + gd.sy)
    }

    /// The index in `searchmark` of a position of `backing`, if it is on the view
    /// (window_copy_search_mark_at).
    pub(crate) fn search_mark_at(&self, px: u32, py: u32) -> Option<usize> {
        let gd = self.gd();
        let top = gd.hsize - self.oy;
        if py < top || py > top + gd.sy - 1 {
            return None;
        }
        Some(((py - top) * gd.sx + px) as usize)
    }

    /// Marks a match of `width` cells at (px, py) with the next match number; returns how far
    /// it reaches (window_copy_search_mark_match).
    fn search_mark_match(&mut self, px: u32, py: u32, width: u32, regex: bool) -> u32 {
        let (sx, sy) = (self.gd().sx, self.gd().sy);
        let clip = |width: u32, b: u32| {
            if b + width > sx * sy {
                sx * sy - b
            } else {
                width
            }
        };
        let mut w = width;
        if let Some(b) = self.search_mark_at(px, py) {
            let b = b as u32;
            w = clip(width, b);
            let mut i = b;
            while i < b + w {
                if !regex {
                    let gc = self.gd().get_cell(px + (i - b), py);
                    if gc.flags & flag::TAB != 0 {
                        w += gc.data.width as u32 - 1;
                    }
                    w = clip(w, b);
                }
                let gen = self.searchgen;
                if let Some(m) = &mut self.searchmark {
                    if m[i as usize] == 0 {
                        m[i as usize] = gen;
                    }
                }
                i += 1;
            }
            self.searchgen = if self.searchgen == u8::MAX {
                1
            } else {
                self.searchgen + 1
            };
        }
        w
    }

    /// Marks every match of the search string (window_copy_search_marks): on the view alone,
    /// or through all of `backing` while that takes under 200 ms, then the view, counting
    /// them. Over 10 s gives up until the next search (the timeout).
    pub(crate) fn search_marks(
        &mut self,
        ssp: Option<&Grid>,
        regex: bool,
        visible_only: bool,
    ) -> bool {
        let Some(searchstr) = self.searchstr.clone() else {
            return false;
        };
        let owned;
        let ssp = match ssp {
            Some(g) => g,
            None => {
                owned = match search_grid(&searchstr) {
                    Some(g) => g,
                    None => Grid::new(0, 1, 0),
                };
                &owned
            }
        };
        let mut width = ssp.sx;
        let cis = is_lowercase(&searchstr);

        let re = if regex {
            let mut sbuf = Vec::new();
            stringify(ssp, 0, 0, ssp.sx, &mut sbuf);
            match compile(&sbuf, cis) {
                Some(re) => Some(re),
                None => return false,
            }
        } else {
            None
        };
        let tstart = Instant::now();

        let (mut start, mut end, mut stop) = if visible_only {
            let (start, end) = self.visible_lines();
            (start, end, None)
        } else {
            (
                0,
                self.gd().hsize + self.gd().sy,
                Some(Instant::now() + SEARCH_ALL_TIMEOUT),
            )
        };

        let (sx, sy) = (self.gd().sx, self.gd().sy);
        let mut nfound = 0u32;
        let mut stopped;
        loop {
            stopped = false;
            self.searchmark = Some(vec![0; (sx * sy) as usize]);
            self.searchgen = 1;

            for py in start..end {
                let mut px = 0;
                loop {
                    match &re {
                        Some(re) => {
                            let r = search_lr_regex(self.gd(), py, px, sx, re);
                            let (x, w) = r.unwrap_or((0, 0));
                            px = x;
                            width = w;
                            let gc = self.gd().get_cell((px + width).wrapping_sub(1), py);
                            if gc.data.width > 2 {
                                width += gc.data.width as u32 - 1;
                            }
                            if r.is_none() {
                                break;
                            }
                        }
                        None => match search_lr(self.gd(), ssp, py, px, sx, cis) {
                            Some(x) => px = x,
                            None => break,
                        },
                    }
                    nfound += 1;
                    px += self.search_mark_match(px, py, width, regex);
                }

                let t = Instant::now();
                if t - tstart > SEARCH_TIMEOUT {
                    self.timeout = true;
                    break;
                }
                if stop.is_some_and(|s| t > s) {
                    stopped = true;
                    break;
                }
            }
            if self.timeout {
                self.clear_marks();
                return true;
            }
            if stopped && stop.is_some() {
                // Again, the view alone.
                (start, end) = self.visible_lines();
                stop = None;
                continue;
            }
            break;
        }

        if !visible_only {
            if stopped {
                self.searchcount = if nfound > 1000 {
                    1000
                } else if nfound > 100 {
                    100
                } else if nfound > 10 {
                    10
                } else {
                    -1
                };
                self.searchmore = true;
            } else {
                self.searchcount = nfound as i32;
                self.searchmore = false;
            }
        }
        true
    }

    /// No marks (window_copy_clear_marks).
    pub(crate) fn clear_marks(&mut self) {
        self.searchcount = -1;
        self.searchmore = false;
        self.searchmark = None;
    }

    /// window_copy_search_up.
    pub(crate) fn search_up(&mut self, regex: bool) -> bool {
        self.search(false, regex)
    }

    /// window_copy_search_down.
    pub(crate) fn search_down(&mut self, regex: bool) -> bool {
        self.search(true, regex)
    }

    /// The first and last index of the match `at` is in (window_copy_match_start_end).
    pub(crate) fn match_start_end(&self, at: usize) -> (usize, usize) {
        let gd = self.gd();
        let last = (gd.sy * gd.sx) as usize - 1;
        let marks = self.searchmark.as_ref().expect("marks");
        let mark = marks[at];
        let (mut start, mut end) = (at, at);
        while start != 0 && marks[start] == mark {
            start -= 1;
        }
        if marks[start] != mark {
            start += 1;
        }
        while end != last && marks[end] == mark {
            end += 1;
        }
        if marks[end] != mark {
            end -= 1;
        }
        (start, end)
    }

    /// The text of the match at the cursor, or just before it (window_copy_match_at_cursor).
    pub(crate) fn match_at_cursor(&self) -> Option<String> {
        let marks = self.searchmark.as_ref()?;
        let cy = self.hsize() - self.oy + self.cy;
        let mut at = self.search_mark_at(self.cx, cy)?;
        if marks[at] == 0 {
            // One past the match will do.
            if at == 0 {
                return None;
            }
            at -= 1;
            if marks[at] == 0 {
                return None;
            }
        }
        let (start, end) = self.match_start_end(at);

        // Only valid text is marked and wrapping is done, so the cells copy as they are.
        let gd = self.gd();
        let sx = self.backing.grid.sx as usize;
        let mut buf = Vec::new();
        for at in start..=end {
            let py = (at / sx) as u32;
            let px = (at - py as usize * sx) as u32;
            let gc = gd.get_cell(px, gd.hsize + py - self.oy);
            if gc.flags & flag::TAB != 0 {
                buf.push(b'\t');
            } else if gc.flags & flag::PADDING == 0 {
                buf.extend_from_slice(&gc.data.data[..gc.data.size as usize]);
            }
        }
        if buf.is_empty() {
            return None;
        }
        Some(String::from_utf8_lossy(&buf).into_owned())
    }
}
