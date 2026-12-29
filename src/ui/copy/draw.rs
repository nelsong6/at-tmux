//! Drawing the view (window_copy_write_line and its callers): each line of `backing` the view
//! shows, with search matches, the current match and the mark in their styles, the position
//! indicator on the top line and a `$` where the cursor is past the line's end.

use super::*;
use crate::screen::grid::{flag, Cell};
use crate::screen::write::{OwnScreen, ScreenWrite};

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

    /// Row `py` of the view from line `fy` of `backing`, `nx` cells wide, as the cells to write
    /// (window_copy_write_one): a character that would run past the edge is left out.
    fn row(&self, fy: u32, nx: u32, styles: &Styles) -> Vec<Cell> {
        let mut row = Vec::with_capacity(nx as usize);
        for fx in 0..nx {
            let mut gc = self.gd().get_cell(fx, fy);
            if fx + gc.data.width as u32 <= nx {
                self.update_style(fx, fy, &mut gc, styles);
                row.push(gc);
            }
        }
        row
    }

    /// Draws the view if something changed, and tells the pane's clients to draw it
    /// (window_copy_redraw_screen with screen_write_start_pane).
    pub(crate) fn flush(&mut self, core: &mut Core) {
        if !self.dirty {
            return;
        }
        self.render(core);
        if let Some(p) = core.panes.get_mut(&self.pane) {
            p.flags |=
                crate::objects::pane::PANE_REDRAW | crate::objects::pane::PANE_REDRAWSCROLLBAR;
        }
    }

    /// Writes the whole view into the mode's screen (window_copy_write_line for each row, as
    /// window_copy_init and window_copy_size_changed write it): each row's cells, the position
    /// indicator over the top row, a `$` where the cursor is past its line's end.
    pub(crate) fn render(&mut self, core: &Core) {
        self.dirty = false;
        let styles = Styles::read(core, self.pane);
        if let Some(sel) = &mut self.screen.sel {
            sel.cell = styles.selection;
        }
        let position = if self.hide_position {
            None
        } else {
            let fields = self.formats(core);
            shim::position_format(core, self.pane, &fields)
        };
        let sx = self.sx();
        let hsize = self.hsize();
        let rows: Vec<Vec<Cell>> = (0..self.sy())
            .map(|py| self.row(hsize - self.oy + py, sx, &styles))
            .collect();
        let (cx, cy) = (self.cx, self.cy);
        ScreenWrite::with(&mut OwnScreen(&mut self.screen), |w, h| {
            for (py, row) in rows.iter().enumerate() {
                w.cursor_move(h, 0, py as i32, false);
                for gc in row {
                    w.cell(h, gc);
                }
            }
        });
        if self.screen.rupper < self.screen.rlower {
            if let Some(text) = position.as_deref() {
                shim::format_draw(&mut self.screen, 0, &styles.position, sx, text);
            }
        }
        ScreenWrite::with(&mut OwnScreen(&mut self.screen), |w, h| {
            if cx == sx {
                w.cursor_move(h, sx as i32 - 1, cy as i32, false);
                w.putc(h, &crate::screen::grid::DEFAULT_CELL, b'$');
            }
            w.cursor_move(h, cx as i32, cy as i32, false);
        });
    }
}
