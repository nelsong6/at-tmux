//! Copy mode and view mode (window-copy.c): a pane's history shown as text the person moves
//! through, searches and selects, and the output a command prints into a pane (view mode).
//!
//! The mode keeps its own copy of what it shows (`backing`): the pane's screen as it was when
//! the mode started (copy mode), or the lines written into it (view mode). `screen` is what
//! the pane shows meanwhile: the visible part of `backing` with the search matches, the mark
//! and the position indicator drawn in, the selection on it for the drawers to paint.
//!
//! Positions: `cx`, `cy` are the cursor on the shown screen, `oy` how far the view is scrolled
//! up into the history; a line of `backing` is absolute (history first), so the cursor's line
//! is `hsize + cy - oy`.
//!
//! Where this differs from tmux, each one line (the bar: kb conversion-good-not-perfect):
//! - The view is drawn whole after each command; tmux rewrote only the lines it judged
//!   changed, through the pane's terminal. What shows is the same where tmux's choice of lines
//!   was right.
//! - `copy-pipe*` copies without running a command, and `pipe*` copies nothing: both handed the
//!   text to /bin/sh or cmd.exe, which the world never runs (kb ordos-shells-not-trusted); no
//!   world binding gives them a command. `copy-command` is not read.
//! - A buffer prefix and a search string are taken as written: tmux expanded them as formats
//!   (and `-F` on the searches), which the world keeps for drawing only (PLAN 1.6).
//! - Regular expressions are the regex crate's (leftmost-first, Perl classes), where tmux used
//!   POSIX extended ones (leftmost-longest).

mod commands;
mod cursor;
mod draw;
mod search;
mod select;
mod shim;
pub mod upgrade;

#[cfg(test)]
mod tests;

use crate::ids::{ClientId, PaneId, SessionId};
use crate::keys::Mouse;
use crate::screen::grid::Grid;
use crate::screen::utf8::Utf8Data;
use crate::screen::{Cell, Screen};
use crate::Core;

pub use commands::{Command, Outcome};

/// How long a search may look for its marks before giving up (WINDOW_COPY_SEARCH_TIMEOUT).
pub const SEARCH_TIMEOUT: std::time::Duration = std::time::Duration::from_millis(10000);
/// How long a search marks the whole history before marking only what shows
/// (WINDOW_COPY_SEARCH_ALL_TIMEOUT).
pub const SEARCH_ALL_TIMEOUT: std::time::Duration = std::time::Duration::from_millis(200);
/// The longest run of wrapped lines a regular expression is matched across
/// (WINDOW_COPY_SEARCH_MAX_LINE).
pub const SEARCH_MAX_LINE: u32 = 2000;
/// How often a drag held at the top or bottom edge scrolls (WINDOW_COPY_DRAG_REPEAT_TIME).
pub const DRAG_REPEAT: std::time::Duration = std::time::Duration::from_millis(50);

/// The two modes sharing this code (window_copy_mode, window_view_mode).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Kind {
    Copy,
    View,
}

impl Kind {
    pub fn name(self) -> &'static str {
        match self {
            Kind::Copy => "copy-mode",
            Kind::View => "view-mode",
        }
    }
}

/// `mode-keys` (MODEKEY_EMACS, MODEKEY_VI).
#[derive(Clone, Copy, Debug, PartialEq, Eq, Default)]
pub enum ModeKeys {
    #[default]
    Emacs,
    Vi,
}

impl ModeKeys {
    fn from_option(n: i64) -> Self {
        if n == 1 {
            ModeKeys::Vi
        } else {
            ModeKeys::Emacs
        }
    }
    pub fn number(self) -> u32 {
        match self {
            ModeKeys::Emacs => 0,
            ModeKeys::Vi => 1,
        }
    }
}

/// Which way the last search went (WINDOW_COPY_OFF, _SEARCHUP, _SEARCHDOWN).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub(crate) enum SearchType {
    Off,
    Up,
    Down,
}

/// The last jump to a character (WINDOW_COPY_JUMP*).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub(crate) enum JumpType {
    Off,
    Forward,
    Backward,
    ToForward,
    ToBackward,
}

/// Which end of the selection follows the cursor (CURSORDRAG_*).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub(crate) enum CursorDrag {
    /// The selection is apart from the cursor.
    None,
    /// The end follows the cursor.
    EndSel,
    /// The start follows the cursor.
    Sel,
}

/// Selecting whole lines (LINE_SEL_*).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub(crate) enum LineSel {
    None,
    LeftRight,
    RightLeft,
}

/// What one step of the selection takes (SEL_*).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub(crate) enum SelMode {
    Char,
    Word,
    Line,
}

/// The selection as the shown screen holds it for its drawers (struct screen_sel): its corners
/// on the shown screen, whether a rectangle, the key set, the cell it is drawn with, and
/// whether it is hidden (scrolled off).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Selection {
    pub sx: u32,
    pub sy: u32,
    pub ex: u32,
    pub ey: u32,
    pub rectangle: bool,
    pub modekeys: ModeKeys,
    pub cell: Cell,
    pub hidden: bool,
}

impl Selection {
    /// Whether a cell of the shown screen is selected (screen_check_selection).
    pub fn contains(&self, px: u32, py: u32) -> bool {
        if self.hidden {
            return false;
        }
        if self.rectangle {
            if self.sy < self.ey {
                if py < self.sy || py > self.ey {
                    return false;
                }
            } else if self.sy > self.ey {
                if py > self.sy || py < self.ey {
                    return false;
                }
            } else if py != self.sy {
                return false;
            }
            // The start's column is in, the cursor's not, so which is left matters.
            if self.ex < self.sx {
                if px < self.ex || px > self.sx {
                    return false;
                }
            } else if px < self.sx || px > self.ex {
                return false;
            }
            return true;
        }
        // Stream selection: from start to end in reading order, either way round.
        if self.sy < self.ey {
            if py < self.sy || py > self.ey {
                return false;
            }
            if py == self.sy && px < self.sx {
                return false;
            }
            let xx = if self.modekeys == ModeKeys::Emacs { self.ex.wrapping_sub(1) } else { self.ex };
            if py == self.ey && px > xx {
                return false;
            }
        } else if self.sy > self.ey {
            if py > self.sy || py < self.ey {
                return false;
            }
            if py == self.ey && px < self.ex {
                return false;
            }
            let xx = if self.modekeys == ModeKeys::Emacs { self.sx.wrapping_sub(1) } else { self.sx };
            if py == self.sy && (self.sx == 0 || px > xx) {
                return false;
            }
        } else {
            if py != self.sy {
                return false;
            }
            if self.ex < self.sx {
                let xx = if self.modekeys == ModeKeys::Emacs { self.sx.wrapping_sub(1) } else { self.sx };
                if px > xx || px < self.ex {
                    return false;
                }
            } else {
                let xx = if self.modekeys == ModeKeys::Emacs { self.ex.wrapping_sub(1) } else { self.ex };
                if px < self.sx || px > xx {
                    return false;
                }
            }
        }
        true
    }

    /// How a selected cell draws (screen_select_cell): the selection's colours where it has
    /// them, else the cell's; the cell's character and flags; the attributes added.
    pub fn paint(&self, src: &Cell) -> Cell {
        let mut dst = self.cell;
        if crate::screen::colour::colour_default(dst.fg) {
            dst.fg = src.fg;
        }
        if crate::screen::colour::colour_default(dst.bg) {
            dst.bg = src.bg;
        }
        dst.data = src.data;
        dst.flags = src.flags;
        if dst.attr & crate::screen::colour::attr::NOATTR != 0 {
            dst.attr |= src.attr & crate::screen::colour::attr::CHARSET;
        } else {
            dst.attr |= src.attr;
        }
        dst
    }
}

/// Copy or view mode over a pane (struct window_copy_mode_data with its window_mode_entry).
pub struct CopyMode {
    pub kind: Kind,
    /// The pane it is over (wme->wp) and the pane whose screen it copied (wme->swp).
    pub pane: PaneId,
    pub source: PaneId,
    /// A count given before the next command (wme->prefix, send-keys -N).
    pub prefix: u32,

    /// What the pane shows while the mode is on.
    pub(crate) screen: Screen,
    /// The selection on `screen` (screen->sel).
    pub(crate) sel: Option<Selection>,

    /// What the mode shows from.
    pub(crate) backing: Screen,
    /// View mode: a line has been written, so the next starts on a new one.
    backing_written: bool,

    pub(crate) viewmode: bool,
    pub(crate) oy: u32,

    pub(crate) selx: u32,
    pub(crate) sely: u32,
    pub(crate) endselx: u32,
    pub(crate) endsely: u32,
    pub(crate) cursordrag: CursorDrag,

    /// mode-keys when the mode started (the selection's).
    pub(crate) modekeys: ModeKeys,
    pub(crate) lineflag: LineSel,
    pub(crate) rectflag: bool,
    pub(crate) scroll_exit: bool,
    pub(crate) hide_position: bool,
    pub(crate) selflag: SelMode,
    pub(crate) separators: String,

    /// Where a drag or word or line selection started.
    pub(crate) dx: u32,
    pub(crate) dy: u32,
    /// Where the selection goes back to when a word or line selection changes direction.
    pub(crate) selrx: u32,
    pub(crate) selry: u32,
    pub(crate) endselrx: u32,
    pub(crate) endselry: u32,

    pub(crate) cx: u32,
    pub(crate) cy: u32,
    /// The column on the last line moved through with text, and that line's length.
    pub(crate) lastcx: u32,
    pub(crate) lastsx: u32,

    /// The mark.
    pub(crate) mx: u32,
    pub(crate) my: u32,
    pub(crate) showmark: bool,

    pub(crate) searchtype: SearchType,
    /// The last search went down.
    pub(crate) searchdirection: bool,
    pub(crate) searchregex: bool,
    pub(crate) searchstr: Option<String>,
    /// Each cell of the shown screen's match number, 0 for none (searchmark).
    pub(crate) searchmark: Option<Vec<u8>>,
    pub(crate) searchcount: i32,
    pub(crate) searchmore: bool,
    pub(crate) searchall: bool,
    pub(crate) searchx: i32,
    pub(crate) searchy: i32,
    pub(crate) searcho: i32,
    pub(crate) searchgen: u8,
    /// A search took too long, so marks stay off until the next search command.
    pub(crate) timeout: bool,

    pub(crate) jumptype: JumpType,
    pub(crate) jumpchar: Option<Utf8Data>,

    /// The options the commands read, as they are when a command starts (mode-keys and
    /// wrap-search live, where tmux read them each time).
    pub(crate) keys: ModeKeys,
    pub(crate) wrap_search: bool,
    /// The pane's search string and kind (wp->searchstr, wp->searchregex), which a search
    /// sets and the next copy mode starts from; written back to the pane after each command.
    pub(crate) pane_search: Option<(String, bool)>,

    /// Something changed what shows; drawn before the command returns.
    pub(crate) dirty: bool,
    /// A drag is held at an edge, so the drag timer repeats it.
    pub(crate) drag_timer: bool,
}

impl CopyMode {
    /// The fields every start shares (window_copy_common_init), over a pane of `sx` by `sy`.
    fn common(core: &Core, kind: Kind, pane: PaneId, source: PaneId, backing: Screen) -> CopyMode {
        let (sx, sy) = core
            .pane(pane)
            .map(|p| (p.base.grid.sx, p.base.grid.sy))
            .unwrap_or((backing.grid.sx, backing.grid.sy));
        let pane_search = core.pane(pane).and_then(|p| p.searchstr.clone().map(|s| (s, p.searchregex)));
        let mut screen = shim::screen_new(sx, sy, 0);
        shim::screen_set_default_cursor(core, &mut screen);
        let modekeys = mode_keys(core, pane);
        let (searchtype, searchregex, searchstr) = match &pane_search {
            Some((s, regex)) => (SearchType::Up, *regex, Some(s.clone())),
            None => (SearchType::Off, false, None),
        };
        CopyMode {
            kind,
            pane,
            source,
            prefix: 1,
            screen,
            sel: None,
            backing,
            backing_written: false,
            viewmode: kind == Kind::View,
            oy: 0,
            selx: 0,
            sely: 0,
            endselx: 0,
            endsely: 0,
            cursordrag: CursorDrag::None,
            modekeys,
            lineflag: LineSel::None,
            rectflag: false,
            scroll_exit: false,
            hide_position: false,
            selflag: SelMode::Char,
            separators: String::new(),
            dx: 0,
            dy: 0,
            selrx: 0,
            selry: 0,
            endselrx: 0,
            endselry: 0,
            cx: 0,
            cy: 0,
            lastcx: 0,
            lastsx: 0,
            mx: 0,
            my: 0,
            showmark: false,
            searchtype,
            searchdirection: false,
            searchregex,
            searchstr,
            searchmark: None,
            searchcount: 0,
            searchmore: false,
            searchall: true,
            searchx: -1,
            searchy: -1,
            searcho: -1,
            searchgen: 0,
            timeout: false,
            jumptype: JumpType::Off,
            jumpchar: None,
            keys: modekeys,
            wrap_search: true,
            pane_search,
            dirty: true,
            drag_timer: false,
        }
    }

    /// Copy mode over `pane`, showing `source`'s screen (window_copy_init): the cursor where the
    /// source's was, `scroll_exit` (-e) leaving the mode at the bottom, `hide_position` (-H)
    /// without the position indicator. A source other than the pane itself is trimmed of its
    /// empty last lines.
    pub fn init_copy(core: &Core, pane: PaneId, source: PaneId, scroll_exit: bool, hide_position: bool) -> CopyMode {
        let (base_sx, base_sy) = core.pane(pane).map(|p| (p.base.grid.sx, p.base.grid.sy)).unwrap_or((80, 24));
        let (backing, cx, cy) = match core.pane(source) {
            Some(swp) => clone_screen(&swp.base, base_sx, base_sy, true, source != pane),
            None => {
                let s = shim::screen_new(base_sx, base_sy, 0);
                (s, Some(0), Some(0))
            }
        };
        let (cx, cy) = (cx.unwrap_or(0), cy.unwrap_or(0));
        let mut data = CopyMode::common(core, Kind::Copy, pane, source, backing);
        data.cx = cx;
        let hsize = data.hsize();
        if cy < hsize {
            data.cy = 0;
            data.oy = hsize - cy;
        } else {
            data.cy = cy - hsize;
            data.oy = 0;
        }
        data.scroll_exit = scroll_exit;
        data.hide_position = hide_position;
        data.mx = data.cx;
        data.my = hsize + data.cy - data.oy;
        data.showmark = false;
        // The view drawn now, as window_copy_init writes it.
        data.render(core);
        data
    }

    /// View mode over `pane` (window_copy_view_init): empty, unlimited history, each line written
    /// by [`add`].
    pub fn init_view(core: &Core, pane: PaneId) -> CopyMode {
        let (sx, sy) = core.pane(pane).map(|p| (p.base.grid.sx, p.base.grid.sy)).unwrap_or((80, 24));
        let backing = shim::screen_new(sx, sy, u32::MAX);
        let mut data = CopyMode::common(core, Kind::View, pane, pane, backing);
        data.mx = data.cx;
        data.my = data.hsize() + data.cy - data.oy;
        data.showmark = false;
        // tmux wrote nothing until the first line came: an empty view.
        data.dirty = false;
        data
    }

    /// The history above what the view can show (screen_hsize(data->backing)).
    pub(crate) fn hsize(&self) -> u32 {
        self.backing.grid.hsize
    }
    /// The shown screen's size (screen_size_x, screen_size_y of data->screen).
    pub(crate) fn sx(&self) -> u32 {
        self.screen.grid.sx
    }
    pub(crate) fn sy(&self) -> u32 {
        self.screen.grid.sy
    }
    pub(crate) fn gd(&self) -> &Grid {
        &self.backing.grid
    }
    /// The cursor's line in `backing`.
    pub(crate) fn cursor_line(&self) -> u32 {
        self.hsize() + self.cy - self.oy
    }

    /// The length of a line of `backing` (window_copy_find_length).
    pub(crate) fn find_length(&self, py: u32) -> u32 {
        self.gd().line_length(py)
    }
    /// window_copy_in_set.
    pub(crate) fn in_set(&self, px: u32, py: u32, set: &str) -> bool {
        self.gd().in_set(px, py, set) != 0
    }

    /// Reads the options a command acts on, as they are now.
    pub(crate) fn refresh_options(&mut self, core: &Core) {
        self.keys = mode_keys(core, self.pane);
        self.wrap_search = tab_number(core, self.pane, "wrap-search") != 0;
    }

    /// The scroll offset and history size the scrollbar draws from
    /// (window_copy_get_current_offset).
    pub fn current_offset(&self) -> (u32, u32) {
        let hsize = self.hsize();
        (hsize - self.oy, hsize)
    }

    /// The table its keys are looked up in (window_copy_key_table).
    pub fn key_table(core: &Core, pane: PaneId) -> &'static str {
        if mode_keys(core, pane) == ModeKeys::Vi {
            "copy-mode-vi"
        } else {
            "copy-mode"
        }
    }

    /// The word at a cell of the view, for the mouse's word (window_copy_get_word).
    pub fn word_at(&self, x: u32, y: u32) -> Option<String> {
        let gd = self.gd();
        shim::format_grid_word(gd, x, gd.hsize + y - self.oy)
    }
    /// A line of the view (window_copy_get_line).
    pub fn line_at(&self, y: u32) -> Option<String> {
        let gd = &self.screen.grid;
        shim::format_grid_line(gd, gd.hsize + y)
    }
    /// The hyperlink at a cell of the view (window_copy_get_hyperlink).
    pub fn hyperlink_at(&self, core: &Core, x: u32, y: u32) -> Option<String> {
        let gd = &self.screen.grid;
        shim::format_grid_hyperlink(core, self.pane, gd, x, gd.hsize + y)
    }

    /// The fields copy mode adds to a format (window_copy_formats).
    pub fn formats(&self, core: &Core) -> Vec<(&'static str, String)> {
        let mut out = Vec::new();
        let hsize = self.hsize();
        let time = self.gd().get_line(hsize - self.oy).time;
        out.push(("top_line_time", time.to_string()));
        out.push(("scroll_position", self.oy.to_string()));
        out.push(("rectangle_toggle", (self.rectflag as u32).to_string()));
        out.push(("copy_cursor_x", self.cx.to_string()));
        out.push(("copy_cursor_y", self.cy.to_string()));
        if self.sel.is_some() {
            out.push(("selection_start_x", self.selx.to_string()));
            out.push(("selection_start_y", self.sely.to_string()));
            out.push(("selection_end_x", self.endselx.to_string()));
            out.push(("selection_end_y", self.endsely.to_string()));
            let active = self.cursordrag != CursorDrag::None;
            out.push(("selection_active", (active as u32).to_string()));
            let present = self.endselx != self.selx || self.endsely != self.sely;
            out.push(("selection_present", (present as u32).to_string()));
        } else {
            out.push(("selection_active", "0".into()));
            out.push(("selection_present", "0".into()));
        }
        out.push((
            "selection_mode",
            match self.selflag {
                SelMode::Char => "char",
                SelMode::Word => "word",
                SelMode::Line => "line",
            }
            .into(),
        ));
        out.push(("search_present", (self.searchmark.is_some() as u32).to_string()));
        out.push(("search_timed_out", (self.timeout as u32).to_string()));
        if self.searchcount != -1 {
            out.push(("search_count", self.searchcount.to_string()));
            out.push(("search_count_partial", (self.searchmore as u32).to_string()));
        }
        if let Some(m) = self.match_at_cursor() {
            out.push(("search_match", m));
        }
        if let Some(w) = self.word_at(self.cx, self.cy) {
            out.push(("copy_cursor_word", w));
        }
        if let Some(l) = self.line_at(self.cy) {
            out.push(("copy_cursor_line", l));
        }
        let gd = &self.screen.grid;
        if let Some(h) = shim::format_grid_hyperlink(core, self.pane, gd, self.cx, gd.hsize + self.cy) {
            out.push(("copy_cursor_hyperlink", h));
        }
        out
    }

    /// After a size change: no selection or marks, the view written again, the marks found
    /// again (window_copy_size_changed).
    pub(crate) fn size_changed(&mut self) {
        let search = self.searchmark.is_some();
        self.clear_selection();
        self.clear_marks();
        self.dirty = true;
        if search && !self.timeout {
            self.search_marks(None, self.searchregex, false);
        }
        self.searchx = self.cx as i32;
        self.searchy = self.cy as i32;
        self.searcho = self.oy as i32;
    }

    /// The pane changed size (window_copy_resize): the view takes the new size, the backing
    /// reflows to its width, the cursor keeps its place in the text.
    pub fn resize(&mut self, sx: u32, sy: u32) {
        shim::screen_resize(&mut self.screen, sx, sy, false);
        let mut cx = self.cx;
        let mut cy = self.gd().hsize + self.cy - self.oy;
        let reflow = self.gd().sx != sx;
        let mut wrapped = (0, 0);
        if reflow {
            wrapped = self.gd().wrap_position(cx, cy);
        }
        shim::screen_resize_cursor(&mut self.backing, sx, sy, true, false, false);
        if reflow {
            (cx, cy) = self.gd().unwrap_position(wrapped.0, wrapped.1);
        }
        self.cx = cx;
        let hsize = self.gd().hsize;
        if cy < hsize {
            self.cy = 0;
            self.oy = hsize - cy;
        } else {
            self.cy = cy - hsize;
            self.oy = 0;
        }
        self.size_changed();
        self.dirty = true;
    }

    /// The pane's styles changed (window_copy_style_changed).
    pub fn style_changed(&mut self, core: &Core) {
        if self.sel.is_some() {
            self.set_selection(false, true);
        }
        self.dirty = true;
    }

    /// Copy mode's new copy of the pane (refresh-from-pane): what the source shows now, the
    /// view where it was unless that is past the new history.
    pub(crate) fn refresh_from(&mut self, core: &Core) {
        let Some(swp) = core.pane(self.source) else {
            return;
        };
        let (backing, _, _) = clone_screen(&swp.base, self.sx(), self.sy(), false, self.source != self.pane);
        self.backing = backing;
        if self.oy > self.hsize() {
            self.cy = 0;
            self.oy = self.hsize();
        }
        self.size_changed();
    }

    /// Writes a line of a command's output into view mode (window_copy_vadd): as text, or with
    /// `parse` as a terminal would show it (escape sequences and all).
    pub(crate) fn add_line(&mut self, text: &str, parse: bool) {
        let old_hsize = self.hsize();
        if self.backing_written {
            // A later line starts on a line of its own.
            shim::backing_newline(&mut self.backing);
        } else {
            self.backing_written = true;
        }
        if parse {
            shim::input_parse_screen(&mut self.backing, text.as_bytes());
        } else {
            shim::backing_puts(&mut self.backing, text);
        }
        self.oy += self.hsize() - old_hsize;
        self.dirty = true;
    }
}

/// A copy of a screen for copy mode to keep (window_copy_clone_screen): every line, history
/// kept on, sized to `hint_sx` by `hint_sy` with its cursor's place kept through the reflow.
/// With `trim`, empty lines at the bottom are left out. With `cursor`, returns where the
/// source's cursor is in the copy (absolute).
fn clone_screen(src: &Screen, hint_sx: u32, hint_sy: u32, cursor: bool, trim: bool) -> (Screen, Option<u32>, Option<u32>) {
    let hsize = src.grid.hsize;
    let mut sy = hsize + src.grid.sy;
    if trim {
        while sy > hsize {
            match src.grid.peek_line(sy - 1) {
                Some(gl) if gl.cellused == 0 => sy -= 1,
                _ => break,
            }
        }
    }
    crate::objects::log_debug(&format!(
        "window_copy_clone_screen: target screen is {}x{}, source {}x{}",
        src.grid.sx,
        sy,
        hint_sx,
        hsize + src.grid.sy
    ));
    let mut dst = shim::screen_new(src.grid.sx, sy, shim::screen_hlimit(src));
    // History on, so resizing deletes no lines.
    dst.grid.flags |= crate::screen::grid::GRID_HISTORY;
    dst.grid.adjust_lines(sy);
    crate::screen::grid::duplicate_lines(&mut dst.grid, 0, &src.grid, 0, sy);
    dst.grid.sy = sy - hsize;
    dst.grid.hsize = hsize;
    dst.grid.hscrolled = src.grid.hscrolled;
    if src.cy > dst.grid.sy.wrapping_sub(1) {
        dst.cx = 0;
        dst.cy = dst.grid.sy.wrapping_sub(1);
    } else {
        dst.cx = src.cx;
        dst.cy = src.cy;
    }
    dst.rupper = 0;
    dst.rlower = dst.grid.sy.wrapping_sub(1);

    let (mut cx, mut cy) = (None, None);
    let mut reflow = false;
    if cursor {
        cx = Some(dst.cx);
        cy = Some(dst.grid.hsize + dst.cy);
        reflow = hint_sx != dst.grid.sx;
    }
    let mut wrapped = (0, 0);
    if reflow {
        wrapped = dst.grid.wrap_position(cx.unwrap(), cy.unwrap());
    }
    shim::screen_resize_cursor(&mut dst, hint_sx, hint_sy, true, false, false);
    if reflow {
        let (x, y) = dst.grid.unwrap_position(wrapped.0, wrapped.1);
        cx = Some(x);
        cy = Some(y);
    }
    (dst, cx, cy)
}

/// mode-keys for a pane's tab.
pub(crate) fn mode_keys(core: &Core, pane: PaneId) -> ModeKeys {
    ModeKeys::from_option(tab_number(core, pane, "mode-keys"))
}

/// A tab option of the pane's tab (wp->window->options).
pub(crate) fn tab_number(core: &Core, pane: PaneId, name: &str) -> i64 {
    match core.pane(pane) {
        Some(p) => crate::options::get_number(core, crate::options::Place::Tab(p.tab), name),
        None => crate::options::get_number(core, crate::options::Place::GlobalTab, name),
    }
}

/// A session's word-separators (the global one with no session).
pub(crate) fn word_separators(core: &Core, session: Option<SessionId>) -> String {
    let place = match session {
        Some(s) if core.session(s).is_some() => crate::options::Place::Session(s),
        _ => crate::options::Place::GlobalSession,
    };
    crate::options::get_string(core, place, "word-separators").to_string()
}

/// The current mode of a pane, if it is copy or view mode.
pub fn of(core: &Core, pane: PaneId) -> Option<&CopyMode> {
    let m = core.pane(pane)?.modes.first()?;
    let any: &dyn std::any::Any = &**m;
    any.downcast_ref::<CopyMode>()
}

/// Runs `f` on a pane's copy or view mode, the mode taken out of the pane meanwhile so `f` has
/// the whole core; the mode is drawn after. None if the pane is in neither. With `f` asking
/// to leave the mode (`true` as its second result), the mode is reset after.
pub fn with<R>(core: &mut Core, pane: PaneId, f: impl FnOnce(&mut CopyMode, &mut Core) -> (R, bool)) -> Option<R> {
    let p = core.panes.get_mut(&pane)?;
    let is_copy = p.modes.first().is_some_and(|m| {
        let any: &dyn std::any::Any = &**m;
        any.is::<CopyMode>()
    });
    if !is_copy {
        return None;
    }
    let mut boxed = p.modes.remove(0);
    let (r, leave) = {
        let any: &mut dyn std::any::Any = &mut *boxed;
        let data = any.downcast_mut::<CopyMode>().expect("checked above");
        data.refresh_options(core);
        let (r, leave) = f(data, core);
        if !leave {
            data.flush(core);
        }
        data.write_back_search(core);
        (r, leave)
    };
    match core.panes.get_mut(&pane) {
        Some(p) => p.modes.insert(0, boxed),
        None => return Some(r),
    }
    if leave {
        shim::reset_mode(core, pane);
    }
    Some(r)
}

impl CopyMode {
    /// The pane's search string follows the mode's last search (wp->searchstr).
    fn write_back_search(&self, core: &mut Core) {
        if let Some(p) = core.panes.get_mut(&self.pane) {
            match &self.pane_search {
                Some((s, regex)) => {
                    p.searchstr = Some(s.clone());
                    p.searchregex = *regex;
                }
                None => p.searchstr = None,
            }
        }
    }
}

/// Writes a line of output into a pane's view mode, starting view mode if the pane isn't in it
/// (cfg.c's causes, a command's output into a pane: window_copy_add after
/// window_pane_set_mode(window_view_mode)).
pub fn add(core: &mut Core, pane: PaneId, parse: bool, text: &str) {
    let in_view = of(core, pane).is_some_and(|m| m.kind == Kind::View);
    if !in_view {
        let mode = CopyMode::init_view(core, pane);
        shim::set_mode(core, pane, Box::new(mode));
    }
    with(core, pane, |data, _| {
        data.add_line(text, parse);
        ((), false)
    });
}

/// The scrollbar dragged to `my`, `sl_mpos` rows into its slider (window_copy_scroll): the
/// pane made active and its view moved to match.
pub fn scroll(core: &mut Core, pane: PaneId, sl_mpos: i32, my: u32, scroll_exit: bool) {
    if of(core, pane).is_none() {
        return;
    }
    shim::set_active_pane(core, pane);
    with(core, pane, |data, core| {
        let leave = data.scroll1(core, sl_mpos, my, scroll_exit);
        ((), leave)
    });
}

/// Up a page or half a page (window_copy_pageup).
pub fn pageup(core: &mut Core, pane: PaneId, half_page: bool) {
    with(core, pane, |data, _| {
        data.pageup1(half_page);
        ((), false)
    });
}

/// Down a page or half a page, leaving the mode at the bottom with `scroll_exit`
/// (window_copy_pagedown).
pub fn pagedown(core: &mut Core, pane: PaneId, half_page: bool, scroll_exit: bool) {
    with(core, pane, |data, _| {
        let leave = data.pagedown1(half_page, scroll_exit);
        ((), leave)
    });
}

/// The scroll offset and history size of a pane in copy or view mode, for its scrollbar.
pub fn current_offset(core: &Core, pane: PaneId) -> Option<(u32, u32)> {
    of(core, pane).map(CopyMode::current_offset)
}

/// The drag timer fired (window_copy_scroll_timer): a drag held at the top or bottom edge
/// scrolls another line and waits again.
pub fn drag_timer(core: &mut Core, pane: PaneId) {
    with(core, pane, |data, core| {
        data.drag_timer = false;
        if data.cy == 0 {
            data.arm_drag_timer(core);
            data.cursor_up(true);
        } else if data.cy == data.sy() - 1 {
            data.arm_drag_timer(core);
            data.cursor_down(true);
        }
        ((), false)
    });
}

impl CopyMode {
    pub(crate) fn arm_drag_timer(&mut self, core: &mut Core) {
        self.drag_timer = true;
        shim::arm_drag_timer(core, self.pane, DRAG_REPEAT);
    }
    pub(crate) fn disarm_drag_timer(&mut self, core: &mut Core) {
        if self.drag_timer {
            self.drag_timer = false;
            shim::disarm_drag_timer(core, self.pane);
        }
    }
}

/// The mouse pressed in a pane in copy mode to start a selection (window_copy_start_drag): the
/// client's drag goes to [`drag_update`] and [`drag_release`] from here.
pub fn start_drag(core: &mut Core, client: Option<ClientId>, m: &Mouse) {
    let Some((_, _, pane)) = crate::command::mouse_pane(core, m) else {
        return;
    };
    with(core, pane, |data, core| {
        data.start_drag_here(core, client, m);
        ((), false)
    });
}

/// The mouse moved with the button down (window_copy_drag_update).
pub fn drag_update(core: &mut Core, client: ClientId, m: &Mouse) {
    let _ = client;
    let Some((_, _, pane)) = crate::command::mouse_pane(core, m) else {
        return;
    };
    let at = crate::command::mouse_at(core, pane, m, false);
    with(core, pane, |data, core| {
        data.drag_update_at(core, at);
        ((), false)
    });
}

/// The button let go (window_copy_drag_release): no more scrolling at the edges.
pub fn drag_release(core: &mut Core, client: ClientId, m: &Mouse) {
    let _ = client;
    let Some((_, _, pane)) = crate::command::mouse_pane(core, m) else {
        return;
    };
    with(core, pane, |data, core| {
        data.disarm_drag_timer(core);
        ((), false)
    });
}

impl CopyMode {
    /// window_copy_start_drag on this mode, its pane under the mouse.
    pub(crate) fn start_drag_here(&mut self, core: &mut Core, client: Option<ClientId>, m: &Mouse) {
        let Some(client) = client else {
            return;
        };
        let Some((x, y)) = crate::command::mouse_at(core, self.pane, m, true) else {
            return;
        };
        if let Some(c) = core.clients.get_mut(&client) {
            c.tty.mouse_drag_update = Some(drag_update);
            c.tty.mouse_drag_release = Some(drag_release);
        }
        let yg = self.hsize() + y - self.oy;
        if x < self.selrx || x > self.endselrx || yg != self.selry {
            self.selflag = SelMode::Char;
        }
        match self.selflag {
            SelMode::Word => {
                let (mut x, mut y) = (x, y);
                if !self.separators.is_empty() {
                    self.update_cursor(x, y);
                    let separators = self.separators.clone();
                    let (px, py) = self.previous_word_pos(&separators);
                    x = px;
                    y = py - (self.hsize() - self.oy);
                }
                self.update_cursor(x, y);
            }
            SelMode::Line => self.update_cursor(0, y),
            SelMode::Char => {
                self.update_cursor(x, y);
                self.start_selection();
            }
        }
        self.dirty = true;
        let at = crate::command::mouse_at(core, self.pane, m, false);
        self.drag_update_at(core, at);
    }
}

impl CopyMode {
    fn drag_update_at(&mut self, core: &mut Core, at: Option<(u32, u32)>) {
        self.disarm_drag_timer(core);
        let Some((x, y)) = at else {
            return;
        };
        let old_cx = self.cx;
        let old_cy = self.cy;
        self.update_cursor(x, y);
        if self.update_selection(true, false) {
            self.redraw_selection(old_cy);
        }
        if old_cy != self.cy || old_cx == self.cx {
            if y == 0 {
                self.arm_drag_timer(core);
                self.cursor_up(true);
            } else if y == self.sy() - 1 {
                self.arm_drag_timer(core);
                self.cursor_down(true);
            }
        }
    }
}

impl super::Mode for CopyMode {
    fn name(&self) -> &'static str {
        self.kind.name()
    }
    fn key(&mut self, _core: &mut Core, _key: &crate::keys::KeyEvent) {
        // Copy mode takes keys through its table's bindings (send-keys -X), never directly.
    }
    fn resize(&mut self, sx: u32, sy: u32) {
        CopyMode::resize(self, sx, sy);
    }
    fn screen(&self) -> &Screen {
        &self.screen
    }
    fn key_table(&self, core: &Core) -> Option<&'static str> {
        Some(CopyMode::key_table(core, self.pane))
    }
    fn command(&mut self, core: &mut Core, cmd: &super::ModeCommand) -> super::ModeAction {
        self.refresh_options(core);
        let outcome = self.run_words(core, cmd);
        if outcome == Outcome::Cancel {
            return super::ModeAction::Leave;
        }
        self.flush(core);
        self.write_back_search(core);
        super::ModeAction::Stay
    }
    fn formats(&self, core: &Core) -> Vec<(&'static str, String)> {
        CopyMode::formats(self, core)
    }
    fn style_changed(&mut self, core: &mut Core) {
        CopyMode::style_changed(self, core);
        self.flush(core);
    }
    fn selection(&self) -> Option<&Selection> {
        self.sel.as_ref()
    }
    fn draw(&mut self, core: &mut Core) {
        self.flush(core);
    }
}
