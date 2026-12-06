//! Drawing the view (window_copy_write_line and its callers): each line of `backing` the view
//! shows, with search matches, the current match and the mark in their styles, the position
//! indicator on the top line and a `$` where the cursor is past the line's end.

use super::*;
use crate::screen::grid::flag;

/// The cells a line is drawn with (style_apply of copy mode's styles, with NOPALETTE).
pub(crate) struct Styles {
    pub position: Cell,
    pub matched: Cell,
    pub current: Cell,
    pub mark: Cell,
    pub selection: Cell,
}

impl Styles {
    pub(crate) fn read(core: &Core, pane: PaneId) -> Styles {
        let get = |name: &str| {
            let mut gc = shim::style_option(core, pane, name);
            gc.flags |= flag::NOPALETTE;
            gc
        };
        Styles {
            position: get("copy-mode-position-style"),
            matched: get("copy-mode-match-style"),
            current: get("copy-mode-current-match-style"),
            mark: get("copy-mode-mark-style"),
            selection: get("copy-mode-selection-style"),
        }
    }
}

impl CopyMode {
    /// A cell's look from the mark and the search marks (window_copy_update_style): the mark's
    /// line in the mark style (its cell reversed), a match in the match style, the match at
    /// the cursor in the current match style.
    fn update_style(&self, fx: u32, fy: u32, gc: &mut Cell, styles: &Styles) {
        let (mgc, cgc, mkgc) = (&styles.matched, &styles.current, &styles.mark);
        let mut inv = false;
        if self.showmark && fy == self.my {
            gc.attr = mkgc.attr;
            if fx == self.mx {
                inv = true;
            }
            if inv {
                gc.fg = mkgc.bg;
                gc.bg = mkgc.fg;
            } else {
                gc.fg = mkgc.fg;
                gc.bg = mkgc.bg;
            }
        }

        let Some(marks) = &self.searchmark else {
            return;
        };
        let Some(current) = self.search_mark_at(fx, fy) else {
            return;
        };
        let mark = marks[current];
        if mark == 0 {
            return;
        }

        let cy = self.hsize() - self.oy + self.cy;
        if let Some(mut cursor) = self.search_mark_at(self.cx, cy) {
            let mut found = false;
            if cursor != 0 && self.keys == ModeKeys::Emacs && self.searchdirection {
                if marks[cursor - 1] == mark {
                    cursor -= 1;
                    found = true;
                }
            } else if marks[cursor] == mark {
                found = true;
            }
            if found {
                let (start, end) = self.match_start_end(cursor);
                if current >= start && current <= end {
                    gc.attr = cgc.attr;
                    if inv {
                        gc.fg = cgc.bg;
                        gc.bg = cgc.fg;
                    } else {
                        gc.fg = cgc.fg;
                        gc.bg = cgc.bg;
                    }
                    return;
                }
            }
        }

        gc.attr = mgc.attr;
        if inv {
            gc.fg = mgc.bg;
            gc.bg = mgc.fg;
        } else {
            gc.fg = mgc.fg;
            gc.bg = mgc.bg;
        }
    }

    /// Row `py` of the view from line `fy` of `backing`, `nx` cells wide
    /// (window_copy_write_one): a character that would run past the edge is left out.
    fn write_one(&mut self, py: u32, fy: u32, nx: u32, styles: &Styles) {
        let mut row: Vec<(u32, Cell)> = Vec::with_capacity(nx as usize);
        for fx in 0..nx {
            let mut gc = self.gd().get_cell(fx, fy);
            if fx + gc.data.width as u32 <= nx {
                self.update_style(fx, fy, &mut gc, styles);
                row.push((fx, gc));
            }
        }
        shim::write_row(&mut self.screen, py, nx, &row);
    }

    /// One row of the view (window_copy_write_line).
    fn write_line(&mut self, py: u32, styles: &Styles, position: Option<&str>) {
        let sx = self.sx();
        let hsize = self.hsize();
        self.write_one(py, hsize - self.oy + py, sx, styles);

        if py == 0 && self.screen.rupper < self.screen.rlower && !self.hide_position {
            if let Some(text) = position {
                if !text.is_empty() {
                    shim::format_draw(&mut self.screen, 0, &styles.position, sx, text);
                }
            }
        }

        if py == self.cy && self.cx == sx {
            let mut gc = crate::screen::grid::DEFAULT_CELL;
            gc.data = Utf8Data::one(b'$');
            shim::write_row(&mut self.screen, py, sx, &[(sx - 1, gc)]);
        }
    }

    /// Draws the view if something changed, and tells the pane's clients to draw it
    /// (window_copy_redraw_screen with screen_write_start_pane).
    pub(crate) fn flush(&mut self, core: &mut Core) {
        if !self.dirty {
            return;
        }
        self.render(core);
        if let Some(p) = core.panes.get_mut(&self.pane) {
            p.flags |= crate::objects::pane::PANE_REDRAW | crate::objects::pane::PANE_REDRAWSCROLLBAR;
        }
    }

    /// Writes the whole view into the mode's screen (window_copy_write_line for each row, as
    /// window_copy_init and window_copy_size_changed write it).
    pub(crate) fn render(&mut self, core: &Core) {
        self.dirty = false;
        let styles = Styles::read(core, self.pane);
        if let Some(sel) = &mut self.sel {
            sel.cell = styles.selection;
        }
        let position = if self.hide_position {
            None
        } else {
            let fields = self.formats(core);
            shim::position_format(core, self.pane, &fields)
        };
        for py in 0..self.sy() {
            self.write_line(py, &styles, position.as_deref());
        }
        self.screen.cx = self.cx;
        self.screen.cy = self.cy;
        shim::screen_set_selection(&mut self.screen, self.sel.as_ref());
    }
}
