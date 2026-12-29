//! The grid (grid.c): lines of cells with history, the extended-cell table, reflow.
//!
//! A grid is lines of cells. A line holds no cells until one is written. Lines 0 to hsize-1
//! are the history and hsize to hsize+sy-1 what shows; every function here takes absolute
//! line numbers, grid_view.rs the visible ones.
//!
//! A cell is stored in five bytes (attr, fg, bg and one ASCII byte, and flags) unless it needs
//! more (a wider or longer character, RGB colours, an attribute above 0xff, an underscore
//! colour, a hyperlink, a tab), when it names an entry in its line's extended table. The
//! layout is tmux's, since the move carries lines' cells as their bytes.

use super::colour::{colour_default, split_rgb, COLOUR_FLAG_256, COLOUR_FLAG_RGB};
use super::hyperlinks::Hyperlinks;
use super::utf8::{self, Utf8Char, Utf8Data, UTF8_SIZE};
use super::wire::{R, W};

/// A cell's flags (GRID_FLAG_*).
pub mod flag {
    pub const FG256: u8 = 0x1;
    pub const BG256: u8 = 0x2;
    pub const PADDING: u8 = 0x4;
    pub const EXTENDED: u8 = 0x8;
    pub const SELECTED: u8 = 0x10;
    pub const NOPALETTE: u8 = 0x20;
    pub const CLEARED: u8 = 0x40;
    pub const TAB: u8 = 0x80;
}

/// A line's flags (GRID_LINE_*).
pub mod line_flag {
    pub const WRAPPED: i32 = 0x1;
    pub const EXTENDED: i32 = 0x2;
    pub const DEAD: i32 = 0x4;
    pub const START_PROMPT: i32 = 0x8;
    pub const START_OUTPUT: i32 = 0x10;
    pub const DOUBLE_WIDTH: i32 = 0x20;
    pub const DOUBLE_TOP: i32 = 0x40;
    pub const DOUBLE_BOTTOM: i32 = 0x80;
    pub const HIDDEN_TEXT: i32 = 0x100;
    pub const SIZE: i32 = DOUBLE_WIDTH | DOUBLE_TOP | DOUBLE_BOTTOM;
}

/// What grid_string_cells writes (GRID_STRING_*).
pub mod string_flag {
    pub const WITH_SEQUENCES: i32 = 0x1;
    pub const ESCAPE_SEQUENCES: i32 = 0x2;
    pub const TRIM_SPACES: i32 = 0x4;
    pub const USED_ONLY: i32 = 0x8;
    pub const EMPTY_CELLS: i32 = 0x10;
}

/// The grid keeps lines scrolled off the top (GRID_HISTORY).
pub const GRID_HISTORY: i32 = 0x1;

/// A cell as it is read and written (struct grid_cell).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Cell {
    pub data: Utf8Data,
    pub attr: u16,
    pub flags: u8,
    pub fg: i32,
    pub bg: i32,
    pub us: i32,
    pub link: u32,
}

const fn utf8_const(ch: u8, have: u8, size: u8, width: u8) -> Utf8Data {
    let mut data = [0u8; UTF8_SIZE];
    data[0] = ch;
    Utf8Data {
        data,
        have,
        size,
        width,
    }
}

/// The default cell (grid_default_cell).
pub const DEFAULT_CELL: Cell = Cell {
    data: utf8_const(b' ', 0, 1, 1),
    attr: 0,
    flags: 0,
    fg: 8,
    bg: 8,
    us: 8,
    link: 0,
};

/// The padding after a wide character: the only zero-width cell in a grid, so always extended
/// (grid_padding_cell).
pub const PADDING_CELL: Cell = Cell {
    data: utf8_const(b'!', 0, 0, 0),
    attr: 0,
    flags: flag::PADDING,
    fg: 8,
    bg: 8,
    us: 8,
    link: 0,
};

/// A cleared cell (grid_cleared_cell).
pub const CLEARED_CELL: Cell = Cell {
    data: utf8_const(b' ', 0, 1, 1),
    attr: 0,
    flags: flag::CLEARED,
    fg: 8,
    bg: 8,
    us: 8,
    link: 0,
};

impl Default for Cell {
    fn default() -> Self {
        DEFAULT_CELL
    }
}

impl Cell {
    /// Whether two cells look the same, characters aside (grid_cells_look_equal).
    pub fn looks_equal(&self, other: &Cell) -> bool {
        self.fg == other.fg
            && self.bg == other.bg
            && self.attr == other.attr
            && (self.flags & !flag::CLEARED) == (other.flags & !flag::CLEARED)
            && self.link == other.link
    }

    /// Whether two cells are the same (grid_cells_equal).
    pub fn equals(&self, other: &Cell) -> bool {
        self.looks_equal(other)
            && self.data.width == other.data.width
            && self.data.size == other.data.size
            && self.data.bytes() == other.data.bytes()
    }

    /// Makes it a tab `width` columns wide (grid_set_tab).
    pub fn set_tab(&mut self, width: u32) {
        self.data.data = [0; UTF8_SIZE];
        self.flags |= flag::TAB;
        self.flags &= !flag::PADDING;
        let w = width as u8;
        self.data.width = w;
        self.data.size = w;
        self.data.have = w;
        self.data.data[..(w as usize).min(UTF8_SIZE)].fill(b' ');
    }
}

/// grid_cells_look_equal.
pub fn cells_look_equal(a: &Cell, b: &Cell) -> bool {
    a.looks_equal(b)
}

/// grid_cells_equal.
pub fn cells_equal(a: &Cell, b: &Cell) -> bool {
    a.equals(b)
}

/// A stored cell (struct grid_cell_entry), five bytes as tmux packs it: either the offset of
/// an extended entry, or attr, fg, bg and one character byte; then flags.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
#[repr(C)]
pub struct CellEntry {
    pub data: [u8; 4],
    pub flags: u8,
}

impl CellEntry {
    pub fn offset(&self) -> u32 {
        u32::from_le_bytes(self.data)
    }
    pub fn set_offset(&mut self, o: u32) {
        self.data = o.to_le_bytes();
    }
    pub fn attr(&self) -> u8 {
        self.data[0]
    }
    pub fn fg(&self) -> u8 {
        self.data[1]
    }
    pub fn bg(&self) -> u8 {
        self.data[2]
    }
    pub fn ch(&self) -> u8 {
        self.data[3]
    }
}

const CLEARED_ENTRY: CellEntry = CellEntry {
    data: [0, 8, 8, b' '],
    flags: flag::CLEARED,
};

/// An extended cell (struct grid_extd_entry).
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct ExtdEntry {
    pub data: Utf8Char,
    pub attr: u16,
    pub flags: u8,
    pub fg: i32,
    pub bg: i32,
    pub us: i32,
    pub link: u32,
}

/// A line (struct grid_line): `celldata.len()` is tmux's cellsize.
#[derive(Clone, Debug, Default)]
pub struct Line {
    pub celldata: Vec<CellEntry>,
    pub cellused: u32,
    pub extddata: Vec<ExtdEntry>,
    pub flags: i32,
    pub time: i64,
}

/// The time a line went into the history (tmux's current_time).
fn now() -> i64 {
    std::time::SystemTime::now()
        .duration_since(std::time::UNIX_EPOCH)
        .map(|d| d.as_secs() as i64)
        .unwrap_or(0)
}

impl Line {
    /// tmux's cellsize.
    pub fn cellsize(&self) -> u32 {
        self.celldata.len() as u32
    }

    /// Stores a cell in its compact form (grid_store_cell).
    fn store_cell(&mut self, px: usize, gc: &Cell, c: u8) {
        let gce = &mut self.celldata[px];
        gce.flags = gc.flags & !flag::CLEARED;
        let mut d = [0u8; 4];
        d[1] = (gc.fg & 0xff) as u8;
        if gc.fg & COLOUR_FLAG_256 != 0 {
            gce.flags |= flag::FG256;
        }
        d[2] = (gc.bg & 0xff) as u8;
        if gc.bg & COLOUR_FLAG_256 != 0 {
            gce.flags |= flag::BG256;
        }
        d[0] = gc.attr as u8;
        d[3] = c;
        gce.data = d;
    }

    /// Whether a cell must be extended (grid_need_extended_cell).
    fn need_extended_cell(&self, px: usize, gc: &Cell) -> bool {
        self.celldata[px].flags & flag::EXTENDED != 0
            || gc.attr > 0xff
            || gc.data.size > 1
            || gc.data.width > 1
            || gc.fg & COLOUR_FLAG_RGB != 0
            || gc.bg & COLOUR_FLAG_RGB != 0
            || gc.us != 8
            || gc.link != 0
            || gc.flags & flag::TAB != 0
    }

    /// Gives a cell a new extended entry (grid_get_extended_cell).
    fn get_extended_cell(&mut self, px: usize, flags: u8) {
        self.extddata.push(ExtdEntry::default());
        let at = self.extddata.len() as u32;
        let gce = &mut self.celldata[px];
        gce.set_offset(at - 1);
        gce.flags = flags | flag::EXTENDED;
    }

    /// Stores a cell as extended (grid_extended_cell).
    fn extended_cell(&mut self, px: usize, gc: &Cell) -> &mut ExtdEntry {
        let flags = gc.flags & !flag::CLEARED;
        if self.celldata[px].flags & flag::EXTENDED == 0 {
            self.get_extended_cell(px, flags);
        } else if self.celldata[px].offset() as usize >= self.extddata.len() {
            panic!("offset too big");
        }
        self.flags |= line_flag::EXTENDED;

        let uc = if gc.flags & flag::TAB != 0 {
            gc.data.width as u32
        } else {
            utf8::from_data(&gc.data).unwrap_or_else(|e| e)
        };
        let off = self.celldata[px].offset() as usize;
        let gee = &mut self.extddata[off];
        gee.data = uc;
        gee.attr = gc.attr;
        gee.flags = flags;
        gee.fg = gc.fg;
        gee.bg = gc.bg;
        gee.us = gc.us;
        gee.link = gc.link;
        gee
    }

    /// Frees the extended entries no cell names (grid_compact_line).
    fn compact(&mut self) {
        if self.extddata.is_empty() {
            return;
        }
        let mut new = Vec::new();
        for gce in self.celldata.iter_mut() {
            if gce.flags & flag::EXTENDED != 0 {
                new.push(self.extddata[gce.offset() as usize]);
                gce.set_offset(new.len() as u32 - 1);
            }
        }
        self.extddata = new;
    }

    /// Clears a cell to the default, with a background (grid_clear_cell).
    fn clear_cell(&mut self, px: usize, bg: i32) {
        let old_offset = self.celldata[px].offset();
        let had_extd = self.celldata[px].flags & flag::EXTENDED != 0;
        self.celldata[px] = CLEARED_ENTRY;
        if bg == 8 {
            return;
        }
        if bg & COLOUR_FLAG_RGB != 0 {
            if had_extd && (old_offset as usize) < self.extddata.len() {
                self.celldata[px].flags |= flag::EXTENDED;
                self.celldata[px].set_offset(old_offset);
            } else {
                let f = self.celldata[px].flags;
                self.get_extended_cell(px, f);
            }
            self.extended_cell(px, &CLEARED_CELL).bg = bg;
        } else {
            if bg & COLOUR_FLAG_256 != 0 {
                self.celldata[px].flags |= flag::BG256;
            }
            self.celldata[px].data[2] = bg as u8;
        }
    }

    /// The cell at a position, which must exist (grid_get_cell1).
    pub fn get_cell(&self, px: u32) -> Cell {
        let gce = &self.celldata[px as usize];
        if gce.flags & flag::EXTENDED != 0 {
            let Some(gee) = self.extddata.get(gce.offset() as usize) else {
                return DEFAULT_CELL;
            };
            let mut gc = Cell {
                data: Utf8Data::default(),
                attr: gee.attr,
                flags: gee.flags,
                fg: gee.fg,
                bg: gee.bg,
                us: gee.us,
                link: gee.link,
            };
            if gc.flags & flag::TAB != 0 {
                gc.set_tab(gee.data);
            } else {
                gc.data = utf8::to_data(gee.data);
            }
            return gc;
        }
        let mut gc = Cell {
            data: Utf8Data::one(gce.ch()),
            attr: gce.attr() as u16,
            flags: gce.flags & !(flag::FG256 | flag::BG256),
            fg: gce.fg() as i32,
            bg: gce.bg() as i32,
            us: 8,
            link: 0,
        };
        if gce.flags & flag::FG256 != 0 {
            gc.fg |= COLOUR_FLAG_256;
        }
        if gce.flags & flag::BG256 != 0 {
            gc.bg |= COLOUR_FLAG_256;
        }
        gc
    }

    /// Marks it dead, holding nothing (grid_reflow_dead).
    fn make_dead(&mut self) {
        *self = Line {
            flags: line_flag::DEAD,
            ..Default::default()
        };
    }
}

/// A grid (struct grid): `linedata` holds hsize + sy lines.
#[derive(Clone, Debug, Default)]
pub struct Grid {
    pub flags: i32,
    pub sx: u32,
    pub sy: u32,
    pub hscrolled: u32,
    pub hsize: u32,
    pub hlimit: u32,
    pub linedata: Vec<Line>,
}

impl Grid {
    /// A new grid, keeping history if `hlimit` isn't 0 (grid_create).
    pub fn new(sx: u32, sy: u32, hlimit: u32) -> Self {
        Grid {
            flags: if hlimit != 0 { GRID_HISTORY } else { 0 },
            sx,
            sy,
            hscrolled: 0,
            hsize: 0,
            hlimit,
            linedata: vec![Line::default(); sy as usize],
        }
    }

    fn check_y(&self, py: u32) -> bool {
        py < self.hsize + self.sy
    }

    /// A line (grid_get_line).
    pub fn get_line(&self, line: u32) -> &Line {
        &self.linedata[line as usize]
    }
    pub fn get_line_mut(&mut self, line: u32) -> &mut Line {
        &mut self.linedata[line as usize]
    }

    /// Sets how many lines it holds (grid_adjust_lines); new ones are empty.
    pub fn adjust_lines(&mut self, lines: u32) {
        self.linedata.resize_with(lines as usize, Line::default);
    }

    /// Whether two grids' visible cells differ (grid_compare: true where tmux returns 1).
    pub fn differs(&self, other: &Grid) -> bool {
        if self.sx != other.sx || self.sy != other.sy {
            return true;
        }
        for yy in 0..self.sy {
            let (la, lb) = (&self.linedata[yy as usize], &other.linedata[yy as usize]);
            if la.cellsize() != lb.cellsize() {
                return true;
            }
            for xx in 0..la.cellsize() {
                if !self.get_cell(xx, yy).equals(&other.get_cell(xx, yy)) {
                    return true;
                }
            }
        }
        false
    }

    /// Frees the oldest history when at the limit: the top 10%, or with `all` everything
    /// over it (grid_collect_history).
    pub fn collect_history(&mut self, all: bool) {
        if self.hsize == 0 || self.hsize < self.hlimit {
            return;
        }
        let mut ny = if all {
            self.hsize - self.hlimit
        } else {
            self.hlimit / 10
        };
        ny = ny.max(1).min(self.hsize);
        self.linedata.drain(..ny as usize);
        self.hsize -= ny;
        if self.hscrolled > self.hsize {
            self.hscrolled = self.hsize;
        }
    }

    /// Removes lines from the bottom, taking them from the history (grid_remove_history).
    pub fn remove_history(&mut self, ny: u32) {
        if ny > self.hsize {
            return;
        }
        let len = self.linedata.len() - ny as usize;
        self.linedata.truncate(len);
        self.hsize -= ny;
    }

    /// Scrolls the whole visible grid up, its top line into the history (grid_scroll_history).
    pub fn scroll_history(&mut self, bg: i32) {
        let yy = self.hsize + self.sy;
        self.linedata.push(Line::default());
        self.empty_line(yy, bg);
        self.hscrolled += 1;
        let h = self.hsize as usize;
        self.linedata[h].compact();
        self.linedata[h].time = now();
        self.hsize += 1;
    }

    /// Clears the history (grid_clear_history).
    pub fn clear_history(&mut self) {
        self.linedata.drain(..self.hsize as usize);
        self.hscrolled = 0;
        self.hsize = 0;
        self.linedata.truncate(self.sy as usize);
    }

    /// Scrolls a region up, its top line into the history (grid_scroll_history_region);
    /// `upper` and `lower` are absolute.
    pub fn scroll_history_region(&mut self, upper: u32, lower: u32, bg: i32) {
        let (upper, lower) = (upper as usize, lower as usize);
        let mut line = self.linedata.remove(upper);
        line.time = now();
        self.linedata.insert(lower, Line::default());
        self.linedata.insert(self.hsize as usize, line);
        self.empty_line(lower as u32 + 1, bg);
        self.hscrolled += 1;
        self.hsize += 1;
    }

    /// Makes a line hold at least `sx` cells, growing it in steps (grid_expand_line).
    fn expand_line(&mut self, py: u32, sx: u32, bg: i32) {
        let gsx = self.sx;
        let gl = &mut self.linedata[py as usize];
        if sx <= gl.cellsize() {
            return;
        }
        let sx = if sx < gsx / 4 {
            gsx / 4
        } else if sx < gsx / 2 {
            gsx / 2
        } else if gsx > sx {
            gsx
        } else {
            sx
        };
        let from = gl.cellsize() as usize;
        gl.celldata.resize(sx as usize, CellEntry::default());
        for xx in from..sx as usize {
            gl.clear_cell(xx, bg);
        }
    }

    /// Empties a line, giving it a background if not the default (grid_empty_line).
    pub fn empty_line(&mut self, py: u32, bg: i32) {
        self.linedata[py as usize] = Line::default();
        if !colour_default(bg) {
            self.expand_line(py, self.sx, bg);
        }
    }

    /// A line if it exists (grid_peek_line).
    pub fn peek_line(&self, py: u32) -> Option<&Line> {
        self.check_y(py).then(|| &self.linedata[py as usize])
    }

    /// The cell at a position, the default past a line's end (grid_get_cell).
    pub fn get_cell(&self, px: u32, py: u32) -> Cell {
        if !self.check_y(py) || px >= self.linedata[py as usize].cellsize() {
            return DEFAULT_CELL;
        }
        self.linedata[py as usize].get_cell(px)
    }

    /// Sets the cell at a position (grid_set_cell).
    pub fn set_cell(&mut self, px: u32, py: u32, gc: &Cell) {
        if !self.check_y(py) {
            return;
        }
        self.expand_line(py, px + 1, 8);
        let gl = &mut self.linedata[py as usize];
        if px + 1 > gl.cellused {
            gl.cellused = px + 1;
        }
        let p = px as usize;
        if gl.need_extended_cell(p, gc) {
            gl.extended_cell(p, gc);
        } else {
            gl.store_cell(p, gc, gc.data.data[0]);
        }
    }

    /// Sets padding at a position (grid_set_padding).
    pub fn set_padding(&mut self, px: u32, py: u32) {
        self.set_cell(px, py, &PADDING_CELL);
    }

    /// Sets a run of one-byte characters in one style (grid_set_cells).
    pub fn set_cells(&mut self, px: u32, py: u32, gc: &Cell, s: &[u8]) {
        if !self.check_y(py) {
            return;
        }
        let slen = s.len() as u32;
        self.expand_line(py, px + slen, 8);
        let gl = &mut self.linedata[py as usize];
        if px + slen > gl.cellused {
            gl.cellused = px + slen;
        }
        for (i, ch) in s.iter().enumerate() {
            let p = px as usize + i;
            if gl.need_extended_cell(p, gc) {
                gl.extended_cell(p, gc).data = utf8::build_one(*ch);
            } else {
                gl.store_cell(p, gc, *ch);
            }
        }
    }

    /// Clears an area (grid_clear).
    pub fn clear(&mut self, px: u32, py: u32, nx: u32, ny: u32, bg: i32) {
        if nx == 0 || ny == 0 {
            return;
        }
        if px == 0 && nx == self.sx {
            self.clear_lines(py, ny, bg);
            return;
        }
        if !self.check_y(py) || !self.check_y(py.wrapping_add(ny).wrapping_sub(1)) {
            return;
        }
        for yy in py..py.wrapping_add(ny) {
            let sx = self.sx.min(self.linedata[yy as usize].cellsize());
            let mut ox = nx;
            if colour_default(bg) {
                if px > sx {
                    continue;
                }
                if px + nx > sx {
                    ox = sx - px;
                }
            }
            self.expand_line(yy, px + ox, 8);
            let gl = &mut self.linedata[yy as usize];
            for xx in px..px + ox {
                gl.clear_cell(xx as usize, bg);
            }
        }
    }

    /// Clears whole lines (grid_clear_lines).
    pub fn clear_lines(&mut self, py: u32, ny: u32, bg: i32) {
        if ny == 0 || !self.check_y(py) || !self.check_y(py.wrapping_add(ny).wrapping_sub(1)) {
            return;
        }
        for yy in py..py.wrapping_add(ny) {
            self.empty_line(yy, bg);
        }
        if py != 0 {
            self.linedata[py as usize - 1].flags &= !line_flag::WRAPPED;
        }
    }

    /// Moves lines (grid_move_lines).
    pub fn move_lines(&mut self, dy: u32, py: u32, ny: u32, bg: i32) {
        if ny == 0 || py == dy {
            return;
        }
        if !self.check_y(py)
            || !self.check_y(py.wrapping_add(ny).wrapping_sub(1))
            || !self.check_y(dy)
            || !self.check_y(dy.wrapping_add(ny).wrapping_sub(1))
        {
            return;
        }
        if dy != 0 {
            self.linedata[dy as usize - 1].flags &= !line_flag::WRAPPED;
        }
        let moved: Vec<Line> = (py..py + ny)
            .map(|yy| std::mem::take(&mut self.linedata[yy as usize]))
            .collect();
        for (i, line) in moved.into_iter().enumerate() {
            self.linedata[dy as usize + i] = line;
        }
        for yy in py..py.wrapping_add(ny) {
            if yy < dy || yy >= dy + ny {
                self.empty_line(yy, bg);
            }
        }
        if py != 0 && (py < dy || py >= dy + ny) {
            self.linedata[py as usize - 1].flags &= !line_flag::WRAPPED;
        }
    }

    /// Moves cells along a line (grid_move_cells).
    pub fn move_cells(&mut self, dx: u32, px: u32, py: u32, nx: u32, bg: i32) {
        if nx == 0 || px == dx || !self.check_y(py) {
            return;
        }
        self.expand_line(py, px + nx, 8);
        self.expand_line(py, dx + nx, 8);
        let gl = &mut self.linedata[py as usize];
        gl.celldata
            .copy_within(px as usize..(px + nx) as usize, dx as usize);
        if dx + nx > gl.cellused {
            gl.cellused = dx + nx;
        }
        for xx in px..px + nx {
            if xx >= dx && xx < dx + nx {
                continue;
            }
            gl.clear_cell(xx as usize, bg);
        }
    }

    /// Cells as a string, with the escape sequences that set their style if asked, `last`
    /// keeping the style written so far across calls (grid_string_cells).
    pub fn string_cells(
        &self,
        px: u32,
        py: u32,
        nx: u32,
        last: &mut Option<Cell>,
        flags: i32,
        hl: Option<&Hyperlinks>,
    ) -> String {
        use string_flag::*;
        let mut buf: Vec<u8> = Vec::with_capacity(128);
        let mut has_link = false;
        let Some(gl) = self.peek_line(py) else {
            return String::new();
        };
        let end = if flags & EMPTY_CELLS != 0 {
            gl.cellsize()
        } else {
            gl.cellused
        };
        if flags & WITH_SEQUENCES != 0 && last.is_none() {
            *last = Some(DEFAULT_CELL);
        }
        for xx in px..px.saturating_add(nx) {
            if xx >= end {
                break;
            }
            let gc = self.get_cell(xx, py);
            if gc.flags & flag::PADDING != 0 {
                continue;
            }
            if flags & WITH_SEQUENCES != 0 {
                let lastgc = last.get_or_insert(DEFAULT_CELL);
                string_cells_code(lastgc, &gc, &mut buf, flags, hl, &mut has_link);
                *lastgc = gc;
            }
            if gc.flags & flag::TAB != 0 {
                buf.push(b'\t');
            } else if super::image::placeholder_cell(&gc).is_some() {
                // An image placeholder is a blank in text.
                buf.push(b' ');
            } else if flags & ESCAPE_SEQUENCES != 0 && gc.data.bytes() == b"\\" {
                buf.extend_from_slice(b"\\\\");
            } else {
                buf.extend_from_slice(gc.data.bytes());
            }
        }
        if has_link {
            add_hyperlink(&mut buf, "", "", flags);
        }
        if flags & TRIM_SPACES != 0 {
            while buf.last() == Some(&b' ') {
                buf.pop();
            }
        }
        String::from_utf8(buf)
            .unwrap_or_else(|e| String::from_utf8_lossy(e.as_bytes()).into_owned())
    }

    /// Reflows every line to a new width (grid_reflow).
    pub fn reflow(&mut self, sx: u32) {
        // The destination: only a container for the line data.
        let mut target = Grid::new(self.sx, 0, 0);
        let mut yy = 0;
        while yy < self.hsize + self.sy {
            let gl = &self.linedata[yy as usize];
            if gl.flags & line_flag::DEAD != 0 {
                yy += 1;
                continue;
            }
            // A double-size line is never split or joined.
            if gl.flags & line_flag::SIZE != 0 {
                reflow_move(&mut target, &mut self.linedata[yy as usize]);
                yy += 1;
                continue;
            }
            // at is where the width is reached, width the line's full width.
            let (mut at, mut width) = (0u32, 0u32);
            if gl.flags & line_flag::EXTENDED == 0 {
                width = gl.cellused;
                at = width.min(sx);
                if width <= sx {
                    at = width;
                }
            } else {
                for i in 0..gl.cellused {
                    let w = gl.get_cell(i).data.width as u32;
                    if at == 0 && width + w > sx {
                        at = i;
                    }
                    width += w;
                }
            }
            if width == sx {
                reflow_move(&mut target, &mut self.linedata[yy as usize]);
            } else if width > sx {
                self.reflow_split(&mut target, sx, yy, at);
            } else if gl.flags & line_flag::WRAPPED != 0 {
                self.reflow_join(&mut target, sx, yy, width, false);
            } else {
                reflow_move(&mut target, &mut self.linedata[yy as usize]);
            }
            yy += 1;
        }
        if target.sy < self.sy {
            let n = self.sy - target.sy;
            reflow_add(&mut target, n);
        }
        self.hsize = target.sy - self.sy;
        if self.hscrolled > self.hsize {
            self.hscrolled = self.hsize;
        }
        self.linedata = target.linedata;
    }

    /// Joins the lines below onto this one (grid_reflow_join).
    fn reflow_join(&mut self, target: &mut Grid, sx: u32, yy: u32, mut width: u32, already: bool) {
        let to = if !already {
            let to = target.sy;
            reflow_move(target, &mut self.linedata[yy as usize]);
            to
        } else {
            target.sy - 1
        };
        let mut at = target.linedata[to as usize].cellused;

        let mut lines = 0u32;
        let mut wrapped = true;
        let mut from: Option<u32> = None;
        let mut want = 0u32;
        loop {
            // If this is now the last line, there is nothing more to be done.
            if yy + 1 + lines == self.hsize + self.sy {
                break;
            }
            let line = yy + 1 + lines;
            let next = &self.linedata[line as usize];

            // If the next line is empty, skip it.
            if next.flags & line_flag::WRAPPED == 0 {
                wrapped = false;
            }
            if next.cellused == 0 {
                if !wrapped {
                    break;
                }
                lines += 1;
                continue;
            }

            // Is the destination now full? The first character goes separately, so "from"
            // stays the last line if this one is full.
            let gc = next.get_cell(0);
            if width + gc.data.width as u32 > sx {
                break;
            }
            width += gc.data.width as u32;
            target.set_cell(at, to, &gc);
            at += 1;

            // Join as much more as possible onto the current line.
            from = Some(line);
            let fl = &self.linedata[line as usize];
            want = 1;
            while want < fl.cellused {
                let gc = fl.get_cell(want);
                if width + gc.data.width as u32 > sx {
                    break;
                }
                width += gc.data.width as u32;
                target.set_cell(at, to, &gc);
                at += 1;
                want += 1;
            }
            lines += 1;

            // Unless the line was wrapped and wholly consumed, join no more.
            if !wrapped || want != fl.cellused || width == sx {
                break;
            }
        }
        let Some(from) = from else { return };
        if lines == 0 {
            return;
        }

        // Remove what was consumed of a final line not wholly taken; if it was wholly taken
        // and not wrapped, this line is no longer wrapped.
        let left = self.linedata[from as usize].cellused - want;
        if left != 0 {
            self.move_cells(0, want, yy + lines, left, 8);
            let fl = &mut self.linedata[from as usize];
            fl.celldata.truncate(left as usize);
            fl.cellused = left;
            lines -= 1;
        } else if !wrapped {
            target.linedata[to as usize].flags &= !line_flag::WRAPPED;
        }

        // Remove the lines wholly consumed.
        for i in yy + 1..yy + 1 + lines {
            self.linedata[i as usize].make_dead();
        }

        // Adjust the scroll position.
        if self.hscrolled > to + lines {
            self.hscrolled -= lines;
        } else if self.hscrolled > to {
            self.hscrolled = to;
        }
    }

    /// Splits this line into several (grid_reflow_split).
    fn reflow_split(&mut self, target: &mut Grid, sx: u32, yy: u32, at: u32) {
        let gl = &self.linedata[yy as usize];
        let used = gl.cellused;
        let flags = gl.flags;

        // How many lines are needed? At least two.
        let lines = if gl.flags & line_flag::EXTENDED == 0 {
            1 + (gl.cellused - 1) / sx
        } else {
            let mut lines = 2;
            let mut width = 0;
            for i in at..used {
                let w = gl.get_cell(i).data.width as u32;
                if width + w > sx {
                    lines += 1;
                    width = 0;
                }
                width += w;
            }
            lines
        };

        // Insert the new lines.
        let mut line = target.sy + 1;
        let first = target.sy;
        reflow_add(target, lines);

        // Copy sections of the original line.
        let mut width = 0;
        let mut xx = 0;
        for i in at..used {
            let gc = self.linedata[yy as usize].get_cell(i);
            if width + gc.data.width as u32 > sx {
                target.linedata[line as usize].flags |= line_flag::WRAPPED;
                line += 1;
                width = 0;
                xx = 0;
            }
            width += gc.data.width as u32;
            target.set_cell(xx, line, &gc);
            xx += 1;
        }
        if flags & line_flag::WRAPPED != 0 {
            target.linedata[line as usize].flags |= line_flag::WRAPPED;
        }

        // Move what remains of the original line.
        let gl = &mut self.linedata[yy as usize];
        gl.celldata.truncate(at as usize);
        gl.celldata.resize(at as usize, CellEntry::default());
        gl.cellused = at;
        gl.flags |= line_flag::WRAPPED;
        target.linedata[first as usize] = std::mem::take(gl);
        gl.make_dead();

        // Adjust the scroll position.
        if yy <= self.hscrolled {
            self.hscrolled += lines - 1;
        }

        // If the line was wrapped and the last new line has room, join the next lines on.
        if width < sx && flags & line_flag::WRAPPED != 0 {
            self.reflow_join(target, sx, yy, width, true);
        }
    }

    /// A position counted along wrapped lines (grid_wrap_position): x is u32::MAX past a
    /// line's end.
    pub fn wrap_position(&self, px: u32, py: u32) -> (u32, u32) {
        let (mut ax, mut ay) = (0u32, 0u32);
        for yy in 0..py {
            let gl = &self.linedata[yy as usize];
            if gl.flags & line_flag::WRAPPED != 0 {
                ax = ax.wrapping_add(gl.cellused);
            } else {
                ax = 0;
                ay += 1;
            }
        }
        let used = self.linedata.get(py as usize).map_or(0, |l| l.cellused);
        if px >= used {
            ax = u32::MAX;
        } else {
            ax = ax.wrapping_add(px);
        }
        (ax, ay)
    }

    /// The position a wrapped one names (grid_unwrap_position).
    pub fn unwrap_position(&self, mut wx: u32, wy: u32) -> (u32, u32) {
        let mut yy = 0u32;
        let mut ay = 0u32;
        let last = (self.hsize + self.sy).saturating_sub(1);
        while yy < last {
            if ay == wy {
                break;
            }
            if self.linedata[yy as usize].flags & line_flag::WRAPPED == 0 {
                ay += 1;
            }
            yy += 1;
        }
        // yy is the first line of the unwrapped line holding wx: walk on to the end, or to
        // the line now holding it.
        let wrapped = |yy: u32| {
            self.linedata
                .get(yy as usize)
                .is_some_and(|l| l.flags & line_flag::WRAPPED != 0)
        };
        let used = |yy: u32| self.linedata.get(yy as usize).map_or(0, |l| l.cellused);
        if wx == u32::MAX {
            while wrapped(yy) {
                yy += 1;
            }
            wx = used(yy);
        } else {
            while wrapped(yy) {
                if wx < used(yy) {
                    break;
                }
                wx -= used(yy);
                yy += 1;
            }
        }
        (wx, yy)
    }

    /// A line's length less its trailing spaces (grid_line_length).
    pub fn line_length(&self, py: u32) -> u32 {
        let mut px = self.get_line(py).cellsize().min(self.sx);
        while px > 0 {
            let gc = self.get_cell(px - 1, py);
            if gc.flags & flag::PADDING != 0 || gc.data.size != 1 || gc.data.data[0] != b' ' {
                break;
            }
            px -= 1;
        }
        px
    }

    /// Whether the character at a position is in a set (grid_in_set): for a tab, when the
    /// set holds one, the columns left of it; otherwise 1 or 0.
    pub fn in_set(&self, px: u32, py: u32, set: &str) -> u32 {
        let gc = self.get_cell(px, py);
        if set.contains('\t') {
            if gc.flags & flag::PADDING != 0 {
                let mut pxx = px;
                let mut tmp;
                loop {
                    pxx = pxx.wrapping_sub(1);
                    tmp = self.get_cell(pxx, py);
                    if !(pxx > 0 && tmp.flags & flag::PADDING != 0) {
                        break;
                    }
                }
                if tmp.flags & flag::TAB != 0 {
                    return (tmp.data.width as u32).wrapping_sub(px.wrapping_sub(pxx));
                }
            } else if gc.flags & flag::TAB != 0 {
                return gc.data.width as u32;
            }
        }
        if gc.flags & flag::PADDING != 0 {
            return 0;
        }
        utf8::cstrhas(set, &gc.data) as u32
    }

    /// The grid for the server's replacement: every line's cells as stored, each extended
    /// cell's character and hyperlink written out, since both index tables of this process
    /// (grid_upgrade_save). The bytes are one object's (S10 writes them as one).
    pub fn upgrade_save(&self, hl: Option<&Hyperlinks>) -> W {
        let mut o = W::new();
        o.u32(self.flags as u32);
        o.u32(self.sx);
        o.u32(self.sy);
        o.u32(self.hscrolled);
        o.u32(self.hsize);
        o.u32(self.hlimit);
        for y in 0..(self.hsize + self.sy) as usize {
            let gl = &self.linedata[y];
            let mut lo = W::new();
            lo.u32(gl.flags as u32);
            lo.u64(gl.time as u64);
            lo.u32(gl.cellused);
            lo.data(&entries_bytes(&gl.celldata[..gl.cellused as usize]));
            lo.u32(gl.extddata.len() as u32);
            for gee in &gl.extddata {
                let ud = if gee.flags & flag::TAB != 0 {
                    Utf8Data {
                        width: gee.data as u8,
                        ..Default::default()
                    }
                } else {
                    utf8::to_data(gee.data)
                };
                lo.utf8(&ud);
                lo.u32(gee.attr as u32);
                lo.u32(gee.flags as u32);
                lo.u32(gee.fg as u32);
                lo.u32(gee.bg as u32);
                lo.u32(gee.us as u32);
                lo.link(hl, gee.link);
            }
            // Erased cells may carry backgrounds past cellused: they go after the line's
            // record, where older readers stop.
            if gl.cellsize() > gl.cellused {
                lo.data(&entries_bytes(&gl.celldata[gl.cellused as usize..]));
            }
            o.obj(&lo);
        }
        o
    }

    /// A grid saved by [`Grid::upgrade_save`], from its object's reader (grid_upgrade_restore);
    /// None sets the reader's error.
    pub fn upgrade_restore(o: &mut R<'_>, hl: Option<&Hyperlinks>) -> Option<Grid> {
        let flags = o.u32() as i32;
        let sx = o.u32();
        let sy = o.u32();
        let hscrolled = o.u32();
        let hsize = o.u32();
        let hlimit = o.u32();
        if o.error || sx == 0 || sy == 0 || hsize as u64 > hlimit as u64 + sy as u64 {
            o.error = true;
            return None;
        }
        let mut gd = Grid::new(sx, sy, hlimit);
        gd.flags = flags;
        gd.hscrolled = hscrolled;
        gd.hsize = hsize;
        gd.linedata = vec![Line::default(); (hsize + sy) as usize];
        for y in 0..(hsize + sy) as usize {
            let mut lo = o.obj();
            let gl = &mut gd.linedata[y];
            gl.flags = lo.u32() as i32;
            gl.time = lo.u64() as i64;
            gl.cellused = lo.u32();
            let data = lo.data();
            if data.len() != gl.cellused as usize * ENTRY_BYTES {
                lo.error = true;
                gl.cellused = 0;
            } else {
                gl.celldata = bytes_entries(data);
            }
            let extdsize = lo.u32();
            if extdsize as usize > lo.left() {
                lo.error = true;
            } else {
                gl.extddata = vec![ExtdEntry::default(); extdsize as usize];
            }
            for i in 0..gl.extddata.len() {
                if lo.error {
                    break;
                }
                let ud = lo.utf8();
                let gee = &mut gl.extddata[i];
                gee.attr = lo.u32() as u16;
                gee.flags = lo.u32() as u8;
                gee.data = if gee.flags & flag::TAB != 0 {
                    ud.width as u32
                } else if ud.width <= 2 {
                    utf8::from_data(&ud).unwrap_or(utf8::build_one(b' '))
                } else {
                    utf8::build_one(b' ')
                };
                gee.fg = lo.u32() as i32;
                gee.bg = lo.u32() as i32;
                gee.us = lo.u32() as i32;
                gee.link = lo.link(hl);
            }
            // Older senders have no cells after the text.
            if !lo.error && lo.left() != 0 {
                let data = lo.data();
                if data.len() % ENTRY_BYTES != 0 {
                    lo.error = true;
                } else if !lo.error && !data.is_empty() {
                    gl.celldata.extend(bytes_entries(data));
                }
            }
            if !lo.error
                && gl.celldata.iter().any(|e| {
                    e.flags & flag::EXTENDED != 0 && e.offset() as usize >= gl.extddata.len()
                })
            {
                lo.error = true;
            }
            if lo.error {
                o.error = true;
                return None;
            }
        }
        if o.error {
            return None;
        }
        Some(gd)
    }
}

/// A cell entry as the C build of this OS lays it out in the hand-over (sizeof struct
/// grid_cell_entry): its four bytes and flags, five where `__packed` packs it (gcc, clang),
/// eight on Windows, where MSVC ignores `__packed` and pads it to the union's alignment. The
/// live C release writes it so, and the move reads what it wrote (ORD-45, v5 bridge).
const ENTRY_BYTES: usize = if cfg!(windows) { 8 } else { 5 };

fn entries_bytes(e: &[CellEntry]) -> Vec<u8> {
    let mut v = Vec::with_capacity(e.len() * ENTRY_BYTES);
    for c in e {
        v.extend_from_slice(&c.data);
        v.push(c.flags);
        v.extend_from_slice(&[0; ENTRY_BYTES - 5]);
    }
    v
}

fn bytes_entries(b: &[u8]) -> Vec<CellEntry> {
    b.chunks_exact(ENTRY_BYTES)
        .map(|c| CellEntry {
            data: [c[0], c[1], c[2], c[3]],
            flags: c[4],
        })
        .collect()
}

/// Copies lines between grids, as far as both have them (grid_duplicate_lines).
pub fn duplicate_lines(dst: &mut Grid, dy: u32, src: &Grid, sy: u32, ny: u32) {
    let mut ny = ny;
    if dy + ny > dst.hsize + dst.sy {
        ny = (dst.hsize + dst.sy).saturating_sub(dy);
    }
    if sy + ny > src.hsize + src.sy {
        ny = (src.hsize + src.sy).saturating_sub(sy);
    }
    for i in 0..ny {
        dst.linedata[(dy + i) as usize] = src.linedata[(sy + i) as usize].clone();
    }
}

/// Copies lines within one grid (grid_duplicate_lines with the same grid both sides).
pub fn duplicate_lines_within(gd: &mut Grid, dy: u32, sy: u32, ny: u32) {
    let total = gd.hsize + gd.sy;
    let mut ny = ny;
    if dy + ny > total {
        ny = total.saturating_sub(dy);
    }
    if sy + ny > total {
        ny = total.saturating_sub(sy);
    }
    for i in 0..ny {
        gd.linedata[(dy + i) as usize] = gd.linedata[(sy + i) as usize].clone();
    }
}

/// Adds empty lines to a reflow's target (grid_reflow_add).
fn reflow_add(gd: &mut Grid, n: u32) {
    gd.linedata
        .extend(std::iter::repeat_with(Line::default).take(n as usize));
    gd.sy += n;
}

/// Moves a line across to a reflow's target, leaving it dead (grid_reflow_move).
fn reflow_move(target: &mut Grid, from: &mut Line) {
    let line = std::mem::take(from);
    from.make_dead();
    target.linedata.push(line);
    target.sy += 1;
}

/// A colour's SGR parameters, as the foreground, background or underscore (base 30/40/58).
fn colour_codes(c: i32, base: i32, values: &mut Vec<i32>) {
    if c & COLOUR_FLAG_256 != 0 {
        values.extend([base + 8, 5, c & 0xff]);
    } else if c & COLOUR_FLAG_RGB != 0 {
        let (r, g, b) = split_rgb(c);
        values.extend([base + 8, 2, r as i32, g as i32, b as i32]);
    } else if base != 50 {
        match c {
            0..=7 => values.push(c + base),
            8 => values.push(base + 9),
            90..=97 => values.push(if base == 30 { c } else { c + 10 }),
            _ => {}
        }
    }
}

fn escape(buf: &mut Vec<u8>, flags: i32) {
    if flags & string_flag::ESCAPE_SEQUENCES != 0 {
        buf.extend_from_slice(b"\\033");
    } else {
        buf.push(0x1b);
    }
}

/// Adds a colour's SGR if it changed (grid_string_cells_add_code).
fn add_code(buf: &mut Vec<u8>, s: &[i32], newc: &[i32], oldc: &[i32], flags: i32) {
    let reset = !s.is_empty() && s[0] == 0;
    if newc.is_empty() {
        return;
    }
    if !reset && newc == oldc {
        return;
    }
    if reset && (newc[0] == 49 || newc[0] == 39) {
        return;
    }
    escape(buf, flags);
    buf.push(b'[');
    let parts: Vec<String> = newc.iter().map(|v| v.to_string()).collect();
    buf.extend_from_slice(parts.join(";").as_bytes());
    buf.push(b'm');
}

/// Adds an OSC 8 hyperlink, unless too long (grid_string_cells_add_hyperlink).
fn add_hyperlink(buf: &mut Vec<u8>, id: &str, uri: &str, flags: i32) -> bool {
    if uri.len() + id.len() + 17 >= 8192 {
        return false;
    }
    escape(buf, flags);
    buf.extend_from_slice(b"]8;");
    if !id.is_empty() {
        buf.extend_from_slice(format!("id={id};").as_bytes());
    } else {
        buf.push(b';');
    }
    buf.extend_from_slice(uri.as_bytes());
    if flags & string_flag::ESCAPE_SEQUENCES != 0 {
        buf.extend_from_slice(b"\\033\\\\");
    } else {
        buf.extend_from_slice(b"\x1b\\");
    }
    true
}

/// The escape sequences that take the style from `lastgc` to `gc` (grid_string_cells_code).
fn string_cells_code(
    lastgc: &Cell,
    gc: &Cell,
    buf: &mut Vec<u8>,
    flags: i32,
    hl: Option<&Hyperlinks>,
    has_link: &mut bool,
) {
    use super::colour::attr::*;
    const ATTRS: [(u16, i32); 13] = [
        (BRIGHT, 1),
        (DIM, 2),
        (ITALICS, 3),
        (UNDERSCORE, 4),
        (BLINK, 5),
        (REVERSE, 7),
        (HIDDEN, 8),
        (STRIKETHROUGH, 9),
        (UNDERSCORE_2, 42),
        (UNDERSCORE_3, 43),
        (UNDERSCORE_4, 44),
        (UNDERSCORE_5, 45),
        (OVERLINE, 53),
    ];
    let attr = gc.attr;
    let mut lastattr = lastgc.attr;
    let mut s: Vec<i32> = Vec::new();

    // If any attribute is removed, begin with 0.
    for (mask, _) in ATTRS {
        if (!attr & mask != 0 && lastattr & mask != 0) || (lastgc.us != 8 && gc.us == 8) {
            s.push(0);
            lastattr &= CHARSET;
            break;
        }
    }
    // Each attribute newly set.
    for (mask, code) in ATTRS {
        if attr & mask != 0 && lastattr & mask == 0 {
            s.push(code);
        }
    }
    if !s.is_empty() {
        escape(buf, flags);
        buf.push(b'[');
        for (i, v) in s.iter().enumerate() {
            if *v < 10 {
                buf.extend_from_slice(v.to_string().as_bytes());
            } else {
                buf.extend_from_slice(format!("{}:{}", v / 10, v % 10).as_bytes());
            }
            if i + 1 < s.len() {
                buf.push(b';');
            }
        }
        buf.push(b'm');
    }

    for base in [30, 40, 50] {
        let (mut newc, mut oldc) = (Vec::new(), Vec::new());
        let (n, o) = match base {
            30 => (gc.fg, lastgc.fg),
            40 => (gc.bg, lastgc.bg),
            _ => (gc.us, lastgc.us),
        };
        colour_codes(n, base, &mut newc);
        colour_codes(o, base, &mut oldc);
        add_code(buf, &s, &newc, &oldc, flags);
    }

    // Shift in or out.
    if attr & CHARSET != 0 && lastattr & CHARSET == 0 {
        if flags & string_flag::ESCAPE_SEQUENCES != 0 {
            buf.extend_from_slice(b"\\016");
        } else {
            buf.push(0x0e);
        }
    }
    if attr & CHARSET == 0 && lastattr & CHARSET != 0 {
        if flags & string_flag::ESCAPE_SEQUENCES != 0 {
            buf.extend_from_slice(b"\\017");
        } else {
            buf.push(0x0f);
        }
    }

    // The hyperlink, if changed.
    if let Some(hl) = hl {
        if lastgc.link != gc.link {
            if let Some(h) = hl.get(gc.link) {
                *has_link = add_hyperlink(buf, &h.internal_id, &h.uri, flags);
            } else if *has_link {
                add_hyperlink(buf, "", "", flags);
                *has_link = false;
            }
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::screen::utf8::fromcstr;

    fn text(gd: &Grid, y: u32) -> String {
        gd.string_cells(0, y, gd.sx, &mut None, 0, None)
    }

    fn put(gd: &mut Grid, y: u32, s: &str) {
        let mut x = 0;
        for ud in fromcstr(s) {
            let mut gc = DEFAULT_CELL;
            gc.data = ud;
            gd.set_cell(x, y, &gc);
            for _ in 1..ud.width {
                x += 1;
                gd.set_padding(x, y);
            }
            x += 1;
        }
    }

    #[test]
    fn compact_and_extended_cells() {
        let mut gd = Grid::new(10, 2, 100);
        let mut gc = DEFAULT_CELL;
        gc.data = Utf8Data::one(b'a');
        gc.fg = 3;
        gc.bg = 200 | COLOUR_FLAG_256;
        gd.set_cell(1, 0, &gc);
        assert_eq!(gd.get_line(0).extddata.len(), 0);
        let back = gd.get_cell(1, 0);
        assert!(back.equals(&gc));
        gc.fg = super::super::colour::join_rgb(1, 2, 3);
        gc.data = fromcstr("é")[0];
        gd.set_cell(2, 0, &gc);
        assert_eq!(gd.get_line(0).extddata.len(), 1);
        assert!(gd.get_cell(2, 0).equals(&gc));
        assert!(gd.get_cell(9, 0).equals(&DEFAULT_CELL));
        assert!(gd.get_cell(0, 5).equals(&DEFAULT_CELL));
        // A line grows by a quarter of the width at a time.
        assert_eq!(gd.get_line(0).cellsize(), 5);
        assert_eq!(gd.get_line(0).cellused, 3);
    }

    #[test]
    fn history_and_scrolling() {
        let mut gd = Grid::new(5, 3, 10);
        for y in 0..3 {
            put(&mut gd, y, &format!("l{y}"));
        }
        gd.scroll_history(8);
        assert_eq!(gd.hsize, 1);
        assert_eq!(text(&gd, 0), "l0");
        assert_eq!(text(&gd, 1), "l1");
        assert_eq!(text(&gd, 3), "");
        // Region scroll of the bottom two visible lines (absolute 2..3).
        put(&mut gd, 3, "l3");
        gd.scroll_history_region(2, 3, 8);
        assert_eq!(gd.hsize, 2);
        assert_eq!(text(&gd, 1), "l2");
        assert_eq!(text(&gd, 2), "l1");
        assert_eq!(text(&gd, 3), "l3");
        assert_eq!(text(&gd, 4), "");
        assert_eq!(gd.linedata.len(), 5);
        gd.clear_history();
        assert_eq!(gd.hsize, 0);
        assert_eq!(gd.linedata.len(), 3);
        assert_eq!(text(&gd, 0), "l1");
    }

    #[test]
    fn collect_history_trims_a_tenth() {
        let mut gd = Grid::new(5, 2, 20);
        for i in 0..20 {
            put(&mut gd, 1, &format!("{i}"));
            gd.scroll_history(8);
        }
        assert_eq!(gd.hsize, 20);
        gd.collect_history(false);
        assert_eq!(gd.hsize, 18);
        assert_eq!(gd.linedata.len(), 20);
    }

    #[test]
    fn move_and_clear() {
        let mut gd = Grid::new(10, 4, 0);
        put(&mut gd, 0, "abcdef");
        gd.move_cells(1, 3, 0, 3, 8);
        assert_eq!(text(&gd, 0), "adef  ");
        gd.clear(1, 0, 2, 1, 8);
        assert_eq!(
            gd.string_cells(0, 0, 10, &mut None, string_flag::TRIM_SPACES, None),
            "a  f"
        );
        put(&mut gd, 1, "one");
        gd.move_lines(2, 1, 1, 8);
        assert_eq!(text(&gd, 2), "one");
        assert_eq!(text(&gd, 1), "");
    }

    #[test]
    fn sequences() {
        let mut gd = Grid::new(10, 1, 0);
        let mut gc = DEFAULT_CELL;
        gc.data = Utf8Data::one(b'x');
        gc.attr = super::super::colour::attr::BRIGHT;
        gc.fg = 1;
        gd.set_cell(0, 0, &gc);
        gc.attr = 0;
        gc.fg = 8;
        gc.data = Utf8Data::one(b'y');
        gd.set_cell(1, 0, &gc);
        let s = gd.string_cells(0, 0, 10, &mut None, string_flag::WITH_SEQUENCES, None);
        assert_eq!(s, "\x1b[1m\x1b[31mx\x1b[0my");
        let e = gd.string_cells(
            0,
            0,
            10,
            &mut None,
            string_flag::WITH_SEQUENCES | string_flag::ESCAPE_SEQUENCES,
            None,
        );
        assert_eq!(e, "\\033[1m\\033[31mx\\033[0my");
    }

    #[test]
    fn reflow_wraps_and_joins() {
        let mut gd = Grid::new(6, 2, 100);
        put(&mut gd, 0, "abcdef");
        gd.linedata[0].flags |= line_flag::WRAPPED;
        put(&mut gd, 1, "gh");
        gd.reflow(4);
        gd.sx = 4;
        let all: Vec<String> = (0..gd.hsize + gd.sy).map(|y| text(&gd, y)).collect();
        assert_eq!(all, vec!["abcd", "efgh"]);
        gd.reflow(8);
        gd.sx = 8;
        let all: Vec<String> = (0..gd.hsize + gd.sy).map(|y| text(&gd, y)).collect();
        assert_eq!(all[..1], ["abcdefgh"]);
    }

    #[test]
    fn wide_characters_reflow_whole() {
        let mut gd = Grid::new(5, 1, 100);
        put(&mut gd, 0, "ab世界");
        gd.reflow(3);
        let all: Vec<String> = (0..gd.hsize + gd.sy).map(|y| text(&gd, y)).collect();
        assert_eq!(all, vec!["ab", "世", "界"]);
    }

    #[test]
    fn wrap_positions() {
        let mut gd = Grid::new(4, 3, 0);
        put(&mut gd, 0, "abcd");
        gd.linedata[0].flags |= line_flag::WRAPPED;
        put(&mut gd, 1, "ef");
        put(&mut gd, 2, "gh");
        assert_eq!(gd.wrap_position(1, 1), (5, 0));
        assert_eq!(gd.unwrap_position(5, 0), (1, 1));
        assert_eq!(gd.wrap_position(1, 2), (1, 1));
        assert_eq!(gd.unwrap_position(u32::MAX, 0), (2, 1));
    }

    #[test]
    fn line_length_and_sets() {
        let mut gd = Grid::new(10, 1, 0);
        put(&mut gd, 0, "ab  ");
        assert_eq!(gd.line_length(0), 2);
        assert_eq!(gd.in_set(0, 0, "xa"), 1);
        assert_eq!(gd.in_set(1, 0, "xa"), 0);
        let mut tab = DEFAULT_CELL;
        tab.set_tab(3);
        gd.set_cell(4, 0, &tab);
        gd.set_padding(5, 0);
        gd.set_padding(6, 0);
        assert_eq!(gd.in_set(4, 0, "\t"), 3);
        assert_eq!(gd.in_set(6, 0, "\t"), 1);
    }

    #[test]
    fn upgrade_round_trip() {
        let hl = Hyperlinks::new();
        let mut gd = Grid::new(8, 2, 10);
        put(&mut gd, 0, "a世😀");
        let mut gc = DEFAULT_CELL;
        gc.data = Utf8Data::one(b'L');
        gc.link = hl.put("https://example.com", None);
        gd.set_cell(6, 0, &gc);
        gd.clear(0, 1, 3, 1, 4);
        gd.scroll_history(8);
        let w = gd.upgrade_save(Some(&hl));
        let hl2 = Hyperlinks::new();
        let mut r = R::new(&w.0);
        let back = Grid::upgrade_restore(&mut r, Some(&hl2)).unwrap();
        assert!(!r.error);
        assert_eq!(back.hsize, 1);
        assert_eq!(text(&back, 0), text(&gd, 0));
        assert_eq!(back.get_line(1).cellsize(), gd.get_line(1).cellsize());
        assert_eq!(back.get_cell(1, 1).bg, 4);
        assert_eq!(
            hl2.get(back.get_cell(6, 0).link).unwrap().uri,
            "https://example.com"
        );
        let mut bad = R::new(&w.0[..10]);
        assert!(Grid::upgrade_restore(&mut bad, None).is_none());
    }
}
