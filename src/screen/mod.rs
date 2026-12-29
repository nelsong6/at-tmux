//! The screen (S1): grid.c, grid-view.c, grid-reader.c, screen.c, screen-write.c, utf8.c,
//! utf8-combined.c, colour.c, attributes.c, style.c, hyperlinks.c, image*.c. Widths from
//! uniseg where tmux took them from utf8proc or Windows' tables; identical cells are the bar
//! (what programs draw and what the window shows).
//!
//! The screen reads two global options, `extended-keys` and `variation-selector-always-wide`;
//! S4 mirrors them here when they change ([`set_extended_keys`],
//! [`set_variation_selector_always_wide`]), so writing a screen never reaches for options.
//! The pane-scoped ones it reads (`scroll-on-clear`, `alternate-screen`, `pane-hidden-text`)
//! come from the writer's target or are set on the screen by its pane.

pub mod colour;
pub mod grid;
pub mod grid_reader;
pub mod grid_view;
pub mod hyperlinks;
pub mod image;
pub mod style;
pub mod utf8;
pub mod wire;
pub mod write;

pub use grid::{Cell, Grid};
pub use hyperlinks::Hyperlinks;
pub use image::sixel::SIXEL_COLOUR_REGISTERS;
pub use style::Style;
pub use utf8::Utf8Data;

use grid::{line_flag, GRID_HISTORY};
use std::sync::atomic::{AtomicBool, AtomicI64, Ordering};

/// A screen's modes (MODE_*, draw.h).
pub mod mode {
    pub const CURSOR: u32 = 0x1;
    pub const INSERT: u32 = 0x2;
    pub const KCURSOR: u32 = 0x4;
    pub const KKEYPAD: u32 = 0x8;
    pub const WRAP: u32 = 0x10;
    pub const MOUSE_STANDARD: u32 = 0x20;
    pub const MOUSE_BUTTON: u32 = 0x40;
    pub const CURSOR_BLINKING: u32 = 0x80;
    pub const MOUSE_UTF8: u32 = 0x100;
    pub const MOUSE_SGR: u32 = 0x200;
    pub const BRACKETPASTE: u32 = 0x400;
    pub const FOCUSON: u32 = 0x800;
    pub const MOUSE_ALL: u32 = 0x1000;
    pub const ORIGIN: u32 = 0x2000;
    pub const CRLF: u32 = 0x4000;
    pub const KEYS_EXTENDED: u32 = 0x8000;
    pub const CURSOR_VERY_VISIBLE: u32 = 0x10000;
    pub const CURSOR_BLINKING_SET: u32 = 0x20000;
    pub const KEYS_EXTENDED_2: u32 = 0x40000;
    pub const THEME_UPDATES: u32 = 0x80000;
    pub const SYNC: u32 = 0x100000;

    pub const ALL_MODES: u32 = 0xffffff;
    pub const ALL_MOUSE_MODES: u32 = MOUSE_STANDARD | MOUSE_BUTTON | MOUSE_ALL;
    pub const MOTION_MOUSE_MODES: u32 = MOUSE_BUTTON | MOUSE_ALL;
    pub const CURSOR_MODES: u32 = CURSOR | CURSOR_BLINKING | CURSOR_VERY_VISIBLE;
    pub const EXTENDED_KEY_MODES: u32 = KEYS_EXTENDED | KEYS_EXTENDED_2;
}

/// Cursor styles (enum screen_cursor_style).
pub const SCREEN_CURSOR_DEFAULT: i32 = 0;
pub const SCREEN_CURSOR_BLOCK: i32 = 1;
pub const SCREEN_CURSOR_UNDERLINE: i32 = 2;
pub const SCREEN_CURSOR_BAR: i32 = 3;

/// Mode keys (MODEKEY_*), for the selection.
pub const MODEKEY_EMACS: i32 = 0;
pub const MODEKEY_VI: i32 = 1;

static EXTENDED_KEYS: AtomicI64 = AtomicI64::new(0);
static VS_ALWAYS_WIDE: AtomicBool = AtomicBool::new(false);

/// The global `extended-keys` (0 off, 1 on, 2 always), mirrored by S4.
pub fn set_extended_keys(v: i64) {
    EXTENDED_KEYS.store(v, Ordering::Relaxed);
}
pub fn extended_keys() -> i64 {
    EXTENDED_KEYS.load(Ordering::Relaxed)
}
/// The global `variation-selector-always-wide`, mirrored by S4.
pub fn set_variation_selector_always_wide(v: bool) {
    VS_ALWAYS_WIDE.store(v, Ordering::Relaxed);
}
pub fn variation_selector_always_wide() -> bool {
    VS_ALWAYS_WIDE.load(Ordering::Relaxed)
}

/// The selected area (struct screen_sel).
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Selection {
    pub hidden: bool,
    pub rectangle: bool,
    pub modekeys: i32,
    pub sx: u32,
    pub sy: u32,
    pub ex: u32,
    pub ey: u32,
    pub cell: Cell,
}

/// A screen (struct screen).
#[derive(Debug)]
pub struct Screen {
    pub title: String,
    pub path: Option<String>,
    /// The title stack, the top last.
    pub titles: Vec<String>,

    pub grid: Grid,

    pub cx: u32,
    pub cy: u32,

    pub cstyle: i32,
    pub default_cstyle: i32,
    pub ccolour: i32,
    pub default_ccolour: i32,

    pub rupper: u32,
    pub rlower: u32,

    pub mode: u32,
    pub default_mode: u32,

    pub saved_cx: u32,
    pub saved_cy: u32,
    pub saved_grid: Option<Grid>,
    pub saved_cell: Cell,
    pub saved_flags: i32,

    /// Tab stops, one a column.
    pub tabs: Vec<bool>,
    pub sel: Option<Selection>,

    pub images: image::Images,

    /// What a writer has collected and not yet drawn (screen-write.c's write list).
    pub write_list: Option<Vec<write::CollectLine>>,

    pub hyperlinks: Option<Hyperlinks>,

    /// A pane's `pane-hidden-text` items, set by its pane; empty hides nothing.
    pub hidden_text: Vec<String>,
}

impl Screen {
    /// A new screen (screen_init).
    pub fn new(sx: u32, sy: u32, hlimit: u32) -> Self {
        let mut s = Screen {
            title: String::new(),
            path: None,
            titles: Vec::new(),
            grid: Grid::new(sx, sy, hlimit),
            cx: 0,
            cy: 0,
            cstyle: SCREEN_CURSOR_DEFAULT,
            default_cstyle: SCREEN_CURSOR_DEFAULT,
            ccolour: -1,
            default_ccolour: -1,
            rupper: 0,
            rlower: 0,
            mode: mode::CURSOR,
            default_mode: 0,
            saved_cx: u32::MAX,
            saved_cy: u32::MAX,
            saved_grid: None,
            saved_cell: Cell::default(),
            saved_flags: 0,
            tabs: Vec::new(),
            sel: None,
            images: image::Images::default(),
            write_list: None,
            hyperlinks: None,
            hidden_text: Vec::new(),
        };
        s.reinit();
        s
    }

    pub fn size_x(&self) -> u32 {
        self.grid.sx
    }
    pub fn size_y(&self) -> u32 {
        self.grid.sy
    }
    pub fn hsize(&self) -> u32 {
        self.grid.hsize
    }
    pub fn hlimit(&self) -> u32 {
        self.grid.hlimit
    }
    /// SCREEN_IS_ALTERNATE.
    pub fn is_alternate(&self) -> bool {
        self.saved_grid.is_some()
    }

    /// Back to a fresh screen, keeping its size and history (screen_reinit).
    pub fn reinit(&mut self) {
        self.cx = 0;
        self.cy = 0;
        self.rupper = 0;
        self.rlower = self.size_y().wrapping_sub(1);
        self.mode = mode::CURSOR | mode::WRAP | (self.mode & mode::CRLF);
        if extended_keys() == 2 {
            self.mode = (self.mode & !mode::EXTENDED_KEY_MODES) | mode::KEYS_EXTENDED;
        }
        if self.is_alternate() {
            self.alternate_off(None, false);
        }
        self.saved_cx = u32::MAX;
        self.saved_cy = u32::MAX;
        self.reset_tabs();
        let (h, sy) = (self.grid.hsize, self.grid.sy);
        self.grid.clear_lines(h, sy, 8);
        self.clear_selection();
        self.titles.clear();
        self.images.free_all();
        self.reset_hyperlinks();
    }

    /// Whether nothing shows: every visible cell a default space (screen_is_blank).
    pub fn is_blank(&self) -> bool {
        let gd = &self.grid;
        for y in 0..gd.sy {
            let gl = gd.get_line(gd.hsize + y);
            for x in 0..gl.cellused {
                if !gd.get_cell(x, gd.hsize + y).equals(&grid::DEFAULT_CELL) {
                    return false;
                }
            }
        }
        true
    }

    /// screen_reset_hyperlinks.
    pub fn reset_hyperlinks(&mut self) {
        match &self.hyperlinks {
            None => self.hyperlinks = Some(Hyperlinks::new()),
            Some(h) => h.reset(),
        }
    }

    /// Tab stops every eight columns (screen_reset_tabs).
    pub fn reset_tabs(&mut self) {
        let sx = self.size_x() as usize;
        self.tabs = (0..sx).map(|i| i != 0 && i % 8 == 0).collect();
    }

    /// The default cursor from `cursor-colour` and `cursor-style` as read
    /// (screen_set_default_cursor).
    pub fn set_default_cursor(&mut self, colour: i32, style: u32) {
        self.default_ccolour = colour;
        self.default_mode = 0;
        set_cursor_style(style, &mut self.default_cstyle, &mut self.default_mode);
    }

    /// screen_set_cursor_colour.
    pub fn set_cursor_colour(&mut self, colour: i32) {
        self.ccolour = colour;
    }

    /// Sets the title, unless it isn't valid UTF-8 (screen_set_title).
    pub fn set_title(&mut self, title: impl AsRef<[u8]>) -> bool {
        let t = title.as_ref();
        if !utf8::isvalid(t) {
            return false;
        }
        self.title = String::from_utf8_lossy(t).into_owned();
        true
    }

    /// The width of a visible line: half for a double-size one (screen_line_size_x).
    pub fn line_size_x(&self, py: u32) -> u32 {
        let sx = self.size_x();
        let flags = self
            .grid
            .linedata
            .get((self.grid.hsize + py) as usize)
            .map_or(0, |l| l.flags);
        if flags & line_flag::SIZE != 0 && sx > 1 {
            sx / 2
        } else {
            sx
        }
    }

    /// Whether it has `pane-hidden-text` to hide (screen_hides_text).
    pub fn hides_text(&self) -> bool {
        !self.hidden_text.is_empty()
    }

    /// The cells of a visible line drawn as blanks: the first hidden text the line starts with
    /// after any spaces, as (start, end). The line is marked as having had hidden text, so a
    /// later change redraws it whole (screen_hidden_text).
    pub fn hidden_text(&mut self, py: u32) -> Option<(u32, u32)> {
        if !self.hides_text() {
            return None;
        }
        let gd = &self.grid;
        let used = gd.get_line(gd.hsize + py).cellused;
        let mut first = 0;
        while first < used {
            let gc = gd.view_get_cell(first, py);
            if gc.data.bytes() != b" " {
                break;
            }
            first += 1;
        }
        for text in &self.hidden_text {
            let text = text.as_bytes();
            if text.is_empty() {
                continue;
            }
            let mut off = 0;
            let mut x = first;
            while x < used && off < text.len() {
                let gc = gd.view_get_cell(x, py);
                if gc.flags & grid::flag::PADDING != 0 {
                    x += 1;
                    continue;
                }
                let d = gc.data.bytes();
                if d.len() > text.len() - off || &text[off..off + d.len()] != d {
                    break;
                }
                off += d.len();
                x += 1;
            }
            if off != text.len() {
                continue;
            }
            while x < used {
                if gd.view_get_cell(x, py).flags & grid::flag::PADDING == 0 {
                    break;
                }
                x += 1;
            }
            let h = self.grid.hsize;
            self.grid.get_line_mut(h + py).flags |= line_flag::HIDDEN_TEXT;
            return Some((first, x));
        }
        None
    }

    /// Sets the path, made visible (screen_set_path).
    pub fn set_path(&mut self, path: impl AsRef<[u8]>) {
        use utf8::*;
        self.path = Some(strvis(
            path.as_ref(),
            VIS_OCTAL | VIS_CSTYLE | VIS_TAB | VIS_NL,
        ));
    }

    /// screen_push_title.
    pub fn push_title(&mut self) {
        self.titles.push(self.title.clone());
    }

    /// Pops a title into place; nothing if none (screen_pop_title).
    pub fn pop_title(&mut self) {
        if let Some(t) = self.titles.pop() {
            self.set_title(t);
        }
    }

    /// Resizes, keeping the cursor and reflowing if asked (screen_resize_cursor).
    pub fn resize_cursor(&mut self, sx: u32, sy: u32, reflow: bool, eat_empty: bool, cursor: bool) {
        let had_list = self.write_list.take().is_some();
        let mut cx = self.cx;
        let mut cy = self.grid.hsize + self.cy;
        let sx = sx.max(1);
        let sy = sy.max(1);
        let mut reflow = reflow;
        if sx != self.size_x() {
            self.grid.sx = sx;
            self.reset_tabs();
        } else {
            reflow = false;
        }
        if sy != self.size_y() {
            self.resize_y(sy, eat_empty, &mut cy);
        }
        self.images.free_all();
        if reflow {
            self.reflow(sx, &mut cx, &mut cy, cursor);
        }
        if cy >= self.grid.hsize {
            self.cx = cx;
            self.cy = cy - self.grid.hsize;
        } else {
            self.cx = 0;
            self.cy = 0;
        }
        if had_list {
            self.write_list = Some(write::make_list(self.size_y()));
        }
    }

    /// Resizes (screen_resize).
    pub fn resize(&mut self, sx: u32, sy: u32, reflow: bool) {
        self.resize_cursor(sx, sy, reflow, true, true);
    }

    /// screen_resize_y: shrinking deletes empty lines below the cursor, then pushes lines into
    /// the history (or deletes them without one); growing pulls back scrolled history, then
    /// adds blanks.
    fn resize_y(&mut self, sy: u32, eat_empty: bool, cy: &mut u32) {
        assert!(sy != 0, "zero size");
        let oldy = self.size_y();
        if sy < oldy {
            let mut needed = oldy - sy;
            if eat_empty {
                let mut available = oldy - 1 - self.cy;
                if available > 0 {
                    available = available.min(needed);
                    self.grid.view_delete_lines(oldy - available, available, 8);
                }
                needed -= available;
            }
            let available = self.cy;
            if self.grid.flags & GRID_HISTORY != 0 {
                self.grid.hscrolled += needed;
                self.grid.hsize += needed;
            } else if needed > 0 && available > 0 {
                let available = available.min(needed);
                self.grid.view_delete_lines(0, available, 8);
                *cy -= available;
            }
        }
        self.grid.adjust_lines(self.grid.hsize + sy);
        if sy > oldy {
            let mut needed = sy - oldy;
            let mut available = self.grid.hscrolled;
            if self.grid.flags & GRID_HISTORY != 0 && available > 0 {
                available = available.min(needed);
                self.grid.hscrolled -= available;
                self.grid.hsize -= available;
            } else {
                available = 0;
            }
            needed -= available;
            let h = self.grid.hsize;
            for i in h + sy - needed..h + sy {
                self.grid.empty_line(i, 8);
            }
        }
        self.grid.sy = sy;
        self.rupper = 0;
        self.rlower = self.size_y() - 1;
    }

    /// Sets the selection (screen_set_selection).
    #[allow(clippy::too_many_arguments)]
    pub fn set_selection(
        &mut self,
        sx: u32,
        sy: u32,
        ex: u32,
        ey: u32,
        rectangle: bool,
        modekeys: i32,
        gc: &Cell,
    ) {
        self.sel = Some(Selection {
            hidden: false,
            rectangle,
            modekeys,
            sx,
            sy,
            ex,
            ey,
            cell: *gc,
        });
    }

    /// screen_clear_selection.
    pub fn clear_selection(&mut self) {
        self.sel = None;
    }

    /// screen_hide_selection.
    pub fn hide_selection(&mut self) {
        if let Some(sel) = &mut self.sel {
            sel.hidden = true;
        }
    }

    /// Whether a cell is selected (screen_check_selection).
    pub fn check_selection(&self, px: u32, py: u32) -> bool {
        let Some(sel) = &self.sel else { return false };
        if sel.hidden {
            return false;
        }
        let emacs = sel.modekeys == MODEKEY_EMACS;
        if sel.rectangle {
            if sel.sy < sel.ey {
                if py < sel.sy || py > sel.ey {
                    return false;
                }
            } else if sel.sy > sel.ey {
                if py > sel.sy || py < sel.ey {
                    return false;
                }
            } else if py != sel.sy {
                return false;
            }
            // The start row's column is included, the cursor's not, so which is on the left
            // decides.
            if sel.ex < sel.sx {
                if px < sel.ex || px > sel.sx {
                    return false;
                }
            } else if px < sel.sx || px > sel.ex {
                return false;
            }
        } else if sel.sy < sel.ey {
            // Downward: keep the top-left-most character, drop the bottom-right-most.
            if py < sel.sy || py > sel.ey {
                return false;
            }
            if py == sel.sy && px < sel.sx {
                return false;
            }
            let xx = if emacs {
                sel.ex.saturating_sub(1)
            } else {
                sel.ex
            };
            if py == sel.ey && px > xx {
                return false;
            }
        } else if sel.sy > sel.ey {
            // Upward.
            if py > sel.sy || py < sel.ey {
                return false;
            }
            if py == sel.ey && px < sel.ex {
                return false;
            }
            let xx = if emacs {
                sel.sx.wrapping_sub(1)
            } else {
                sel.sx
            };
            if py == sel.sy && (sel.sx == 0 || px > xx) {
                return false;
            }
        } else {
            if py != sel.sy {
                return false;
            }
            if sel.ex < sel.sx {
                let xx = if emacs {
                    sel.sx.wrapping_sub(1)
                } else {
                    sel.sx
                };
                if px > xx || px < sel.ex {
                    return false;
                }
            } else {
                let xx = if emacs {
                    sel.ex.saturating_sub(1)
                } else {
                    sel.ex
                };
                if px < sel.sx || px > xx {
                    return false;
                }
            }
        }
        true
    }

    /// The cell as the selection draws it (screen_select_cell).
    pub fn select_cell(&self, src: &Cell) -> Option<Cell> {
        let sel = self.sel.as_ref().filter(|s| !s.hidden)?;
        let mut dst = sel.cell;
        if colour::colour_default(dst.fg) {
            dst.fg = src.fg;
        }
        if colour::colour_default(dst.bg) {
            dst.bg = src.bg;
        }
        dst.data.copy_from(&src.data);
        dst.flags = src.flags;
        if dst.attr & colour::attr::NOATTR != 0 {
            dst.attr |= src.attr & colour::attr::CHARSET;
        } else {
            dst.attr |= src.attr;
        }
        Some(dst)
    }

    /// Reflows to a width, the cursor following its character (screen_reflow).
    fn reflow(&mut self, new_x: u32, cx: &mut u32, cy: &mut u32, cursor: bool) {
        let w = cursor.then(|| self.grid.wrap_position(*cx, *cy));
        self.grid.reflow(new_x);
        match w {
            Some((wx, wy)) => {
                let (x, y) = self.grid.unwrap_position(wx, wy);
                *cx = x;
                *cy = y;
            }
            None => {
                *cx = 0;
                *cy = self.grid.hsize;
            }
        }
    }

    /// The alternate screen on: what shows is kept and the history not added to
    /// (screen_alternate_on).
    pub fn alternate_on(&mut self, gc: &Cell, cursor: bool) {
        if self.is_alternate() {
            return;
        }
        let (sx, sy) = (self.size_x(), self.size_y());
        let mut saved = Grid::new(sx, sy, 0);
        grid::duplicate_lines(&mut saved, 0, &self.grid, self.grid.hsize, sy);
        self.saved_grid = Some(saved);
        if cursor {
            self.saved_cx = self.cx;
            self.saved_cy = self.cy;
        }
        self.saved_cell = *gc;
        self.images.save();
        self.grid.view_clear(0, 0, sx, sy, 8);
        self.saved_flags = self.grid.flags;
        self.grid.flags &= !GRID_HISTORY;
    }

    /// The alternate screen off, the kept screen back (screen_alternate_off); the saved cell
    /// goes to `gc` with the cursor.
    pub fn alternate_off(&mut self, gc: Option<&mut Cell>, cursor: bool) {
        let (sx, sy) = (self.size_x(), self.size_y());
        // At another size, go back to the old one before copying back.
        if let Some(saved) = &self.saved_grid {
            let (osx, osy) = (saved.sx, saved.sy);
            self.resize(osx, osy, false);
        }
        // The cursor and cell come back even outside the alternate screen.
        if cursor && self.saved_cx != u32::MAX && self.saved_cy != u32::MAX {
            self.cx = self.saved_cx;
            self.cy = self.saved_cy;
            if let Some(gc) = gc {
                *gc = self.saved_cell;
            }
        }
        let Some(saved) = self.saved_grid.take() else {
            self.cx = self.cx.min(self.size_x().wrapping_sub(1));
            self.cy = self.cy.min(self.size_y().wrapping_sub(1));
            return;
        };
        let h = self.grid.hsize;
        grid::duplicate_lines(&mut self.grid, h, &saved, 0, saved.sy);
        // History back on, so the resize can use it, then back to the size now.
        if self.saved_flags & GRID_HISTORY != 0 {
            self.grid.flags |= GRID_HISTORY;
        }
        self.resize(sx, sy, true);
        self.images.restore();
        self.cx = self.cx.min(self.size_x().wrapping_sub(1));
        self.cy = self.cy.min(self.size_y().wrapping_sub(1));
    }

    /// Ends synchronized output when its timer expires; whether it was on, so the pane is to
    /// be redrawn (screen_write_sync_callback; the 1 s timer is the pane's).
    pub fn sync_expired(&mut self) -> bool {
        let on = self.mode & mode::SYNC != 0;
        self.mode &= !mode::SYNC;
        on
    }
}

/// Sets a cursor style and its blinking from DECSCUSR's number (screen_set_cursor_style).
pub fn set_cursor_style(style: u32, cstyle: &mut i32, m: &mut u32) {
    let (c, blink) = match style {
        0 => {
            *cstyle = SCREEN_CURSOR_DEFAULT;
            return;
        }
        1 => (SCREEN_CURSOR_BLOCK, true),
        2 => (SCREEN_CURSOR_BLOCK, false),
        3 => (SCREEN_CURSOR_UNDERLINE, true),
        4 => (SCREEN_CURSOR_UNDERLINE, false),
        5 => (SCREEN_CURSOR_BAR, true),
        6 => (SCREEN_CURSOR_BAR, false),
        _ => return,
    };
    *cstyle = c;
    if blink {
        *m |= mode::CURSOR_BLINKING;
    } else {
        *m &= !mode::CURSOR_BLINKING;
    }
}

/// Modes by name, comma separated (screen_mode_to_string).
pub fn mode_to_string(m: u32) -> String {
    use mode::*;
    if m == 0 {
        return "NONE".into();
    }
    if m == ALL_MODES {
        return "ALL".into();
    }
    const NAMES: [(u32, &str); 21] = [
        (CURSOR, "CURSOR"),
        (INSERT, "INSERT"),
        (KCURSOR, "KCURSOR"),
        (KKEYPAD, "KKEYPAD"),
        (WRAP, "WRAP"),
        (MOUSE_STANDARD, "MOUSE_STANDARD"),
        (MOUSE_BUTTON, "MOUSE_BUTTON"),
        (CURSOR_BLINKING, "CURSOR_BLINKING"),
        (CURSOR_VERY_VISIBLE, "CURSOR_VERY_VISIBLE"),
        (CURSOR_BLINKING_SET, "CURSOR_BLINKING_SET"),
        (MOUSE_UTF8, "MOUSE_UTF8"),
        (MOUSE_SGR, "MOUSE_SGR"),
        (BRACKETPASTE, "BRACKETPASTE"),
        (FOCUSON, "FOCUSON"),
        (MOUSE_ALL, "MOUSE_ALL"),
        (ORIGIN, "ORIGIN"),
        (CRLF, "CRLF"),
        (KEYS_EXTENDED, "KEYS_EXTENDED"),
        (KEYS_EXTENDED_2, "KEYS_EXTENDED_2"),
        (THEME_UPDATES, "THEME_UPDATES"),
        (SYNC, "SYNC"),
    ];
    let s: Vec<&str> = NAMES
        .iter()
        .filter(|(b, _)| m & b != 0)
        .map(|(_, n)| *n)
        .collect();
    if s.is_empty() {
        return "UNKNOWN".into();
    }
    s.join(",")
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::screen::utf8::Utf8Data;

    fn put(s: &mut Screen, x: u32, y: u32, text: &str) {
        for (i, b) in text.bytes().enumerate() {
            let mut gc = Cell::default();
            gc.data = Utf8Data::one(b);
            s.grid.view_set_cell(x + i as u32, y, &gc);
        }
    }

    fn row(s: &Screen, y: u32) -> String {
        s.grid
            .view_string_cells(0, y, s.size_x())
            .trim_end()
            .to_string()
    }

    #[test]
    fn new_screen() {
        let s = Screen::new(80, 24, 2000);
        assert_eq!((s.size_x(), s.size_y(), s.rlower), (80, 24, 23));
        assert_eq!(s.mode, mode::CURSOR | mode::WRAP);
        assert!(s.tabs[8] && s.tabs[16] && !s.tabs[0] && !s.tabs[9]);
        assert!(s.is_blank());
        assert!(s.hyperlinks.is_some());
    }

    #[test]
    fn resize_shrinks_into_history_and_back() {
        let mut s = Screen::new(10, 4, 100);
        for y in 0..4 {
            put(&mut s, 0, y, &format!("l{y}"));
        }
        s.cy = 3;
        s.resize(10, 2, false);
        assert_eq!(s.hsize(), 2);
        assert_eq!(row(&s, 0), "l2");
        assert_eq!(s.cy, 1);
        s.resize(10, 4, false);
        assert_eq!(s.hsize(), 0);
        assert_eq!(row(&s, 0), "l0");
        assert_eq!(s.cy, 3);
    }

    #[test]
    fn resize_eats_empty_lines_first() {
        let mut s = Screen::new(10, 4, 100);
        put(&mut s, 0, 0, "top");
        s.resize(10, 2, false);
        assert_eq!(s.hsize(), 0);
        assert_eq!(row(&s, 0), "top");
    }

    #[test]
    fn reflow_keeps_the_cursor_on_its_character() {
        let mut s = Screen::new(6, 2, 100);
        put(&mut s, 0, 0, "abcdef");
        s.grid.linedata[0].flags |= line_flag::WRAPPED;
        put(&mut s, 0, 1, "gh");
        s.cx = 1;
        s.cy = 1;
        s.resize(4, 2, true);
        assert_eq!(row(&s, 0), "abcd");
        assert_eq!(row(&s, 1), "efgh");
        assert_eq!((s.cx, s.cy), (3, 1));
    }

    #[test]
    fn alternate_screen() {
        let mut s = Screen::new(5, 2, 10);
        put(&mut s, 0, 0, "main");
        s.cx = 2;
        let mut gc = Cell::default();
        gc.fg = 3;
        s.alternate_on(&gc, true);
        assert!(s.is_alternate());
        assert!(s.is_blank());
        put(&mut s, 0, 0, "alt");
        s.cx = 0;
        let mut back = Cell::default();
        s.alternate_off(Some(&mut back), true);
        assert!(!s.is_alternate());
        assert_eq!(row(&s, 0), "main");
        assert_eq!(s.cx, 2);
        assert_eq!(back.fg, 3);
        assert_eq!(s.grid.flags & GRID_HISTORY, GRID_HISTORY);
    }

    #[test]
    fn selection_rules() {
        let mut s = Screen::new(10, 5, 0);
        s.set_selection(2, 1, 4, 3, false, MODEKEY_EMACS, &Cell::default());
        assert!(!s.check_selection(1, 1));
        assert!(s.check_selection(2, 1));
        assert!(s.check_selection(9, 2));
        assert!(s.check_selection(3, 3));
        assert!(!s.check_selection(4, 3));
        s.set_selection(2, 1, 4, 3, false, MODEKEY_VI, &Cell::default());
        assert!(s.check_selection(4, 3));
        s.set_selection(4, 1, 2, 3, true, MODEKEY_VI, &Cell::default());
        assert!(s.check_selection(2, 2) && s.check_selection(4, 2) && !s.check_selection(5, 2));
        s.hide_selection();
        assert!(!s.check_selection(3, 2));
        assert!(s.select_cell(&Cell::default()).is_none());
    }

    #[test]
    fn titles_and_paths() {
        let mut s = Screen::new(5, 1, 0);
        assert!(s.set_title("one"));
        s.push_title();
        assert!(s.set_title("two"));
        assert!(!s.set_title(b"bad\xff"));
        assert_eq!(s.title, "two");
        s.pop_title();
        assert_eq!(s.title, "one");
        s.set_path("/a\tb");
        assert_eq!(s.path.as_deref(), Some("/a\\tb"));
    }

    #[test]
    fn hidden_text() {
        let mut s = Screen::new(20, 2, 0);
        put(&mut s, 0, 0, "  secret rest");
        assert_eq!(s.hidden_text(0), None);
        s.hidden_text = vec!["nope".into(), "secret".into()];
        assert_eq!(s.hidden_text(0), Some((2, 8)));
        assert!(s.grid.get_line(0).flags & line_flag::HIDDEN_TEXT != 0);
        assert_eq!(s.hidden_text(1), None);
    }

    #[test]
    fn cursor_styles_and_modes() {
        let (mut c, mut m) = (0, 0);
        set_cursor_style(5, &mut c, &mut m);
        assert_eq!((c, m), (SCREEN_CURSOR_BAR, mode::CURSOR_BLINKING));
        set_cursor_style(2, &mut c, &mut m);
        assert_eq!((c, m), (SCREEN_CURSOR_BLOCK, 0));
        assert_eq!(mode_to_string(mode::CURSOR | mode::SYNC), "CURSOR,SYNC");
        assert_eq!(mode_to_string(0), "NONE");
    }
}
