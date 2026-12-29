//! The selection (window-copy.c's selection functions): where it starts and ends in `backing`,
//! how a word or line selection follows the cursor, the text it holds, and copying it.

use super::*;
use crate::screen::colour::attr;
use crate::screen::grid::{flag, line_flag};
use crate::screen::grid_reader::WHITESPACE;

/// Where a selection corner is against the view (WINDOW_COPY_REL_POS_*).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum RelPos {
    Above,
    OnScreen,
    Below,
}

impl CopyMode {
    /// The end of the selection the cursor drags follows it, a word or line selection
    /// growing by words or lines and turning round at where it started
    /// (window_copy_synchronize_cursor_end).
    fn synchronize_cursor_end(&mut self, mut begin: bool, no_reset: bool) {
        let mut xx = self.cx;
        let mut yy = self.cursor_line();
        match self.selflag {
            SelMode::Word => {
                if !no_reset {
                    begin = false;
                    let separators = self.separators.clone();
                    if self.dy > yy || (self.dy == yy && self.dx > xx) {
                        // Right to left.
                        (xx, yy) = self.previous_word_pos(&separators);
                        begin = true;
                        // The end goes back.
                        self.endselx = self.endselrx;
                        self.endsely = self.endselry;
                    } else {
                        // Left to right.
                        if xx >= self.find_length(yy) || !self.in_set(xx + 1, yy, WHITESPACE) {
                            (xx, yy) = self.next_word_end_pos(&separators);
                        }
                        // The start goes back.
                        self.selx = self.selrx;
                        self.sely = self.selry;
                    }
                }
            }
            SelMode::Line => {
                if !no_reset {
                    begin = false;
                    if self.dy > yy {
                        // Right to left.
                        xx = 0;
                        begin = true;
                        self.endselx = self.endselrx;
                        self.endsely = self.endselry;
                    } else {
                        // Left to right.
                        if yy < self.endselry {
                            yy = self.endselry;
                        }
                        xx = self.find_length(yy);
                        self.selx = self.selrx;
                        self.sely = self.selry;
                    }
                }
            }
            SelMode::Char => {}
        }
        if begin {
            self.selx = xx;
            self.sely = yy;
        } else {
            self.endselx = xx;
            self.endsely = yy;
        }
    }

    /// window_copy_synchronize_cursor.
    fn synchronize_cursor(&mut self, no_reset: bool) {
        match self.cursordrag {
            CursorDrag::EndSel => self.synchronize_cursor_end(false, no_reset),
            CursorDrag::Sel => self.synchronize_cursor_end(true, no_reset),
            CursorDrag::None => {}
        }
    }

    /// A selection starting at the cursor, its end following it (window_copy_start_selection).
    pub(crate) fn start_selection(&mut self) {
        self.selx = self.cx;
        self.sely = self.cursor_line();
        self.endselx = self.selx;
        self.endsely = self.sely;
        self.cursordrag = CursorDrag::EndSel;
        self.set_selection(true, false);
    }

    /// A corner of the selection on the view: clamped to the view's edge when off it
    /// (window_copy_adjust_selection).
    fn adjust_selection(&self, selx: &mut u32, sely: &mut u32) -> RelPos {
        let mut sx = *selx;
        let mut sy = *sely;
        let ty = self.hsize() - self.oy;
        let relpos;
        if sy < ty {
            relpos = RelPos::Above;
            if !self.rectflag {
                sx = 0;
            }
            sy = 0;
        } else if sy > ty + self.sy() - 1 {
            relpos = RelPos::Below;
            if !self.rectflag {
                sx = self.sx() - 1;
            }
            sy = self.sy() - 1;
        } else {
            relpos = RelPos::OnScreen;
            sy -= ty;
        }
        *selx = sx;
        *sely = sy;
        relpos
    }

    /// The selection moved with the cursor, if there is one (window_copy_update_selection);
    /// true if it shows.
    pub(crate) fn update_selection(&mut self, may_redraw: bool, no_reset: bool) -> bool {
        if self.screen.sel.is_none() && self.lineflag == LineSel::None {
            return false;
        }
        self.set_selection(may_redraw, no_reset)
    }

    /// The selection put on the view (window_copy_set_selection): hidden when both ends are
    /// off the same side; its style is copy-mode-selection-style, read when the view draws.
    pub(crate) fn set_selection(&mut self, may_redraw: bool, no_reset: bool) -> bool {
        self.synchronize_cursor(no_reset);

        let (mut sx, mut sy) = (self.selx, self.sely);
        let startrelpos = self.adjust_selection(&mut sx, &mut sy);
        let (mut endsx, mut endsy) = (self.endselx, self.endsely);
        let endrelpos = self.adjust_selection(&mut endsx, &mut endsy);

        // Off the view altogether.
        if startrelpos == endrelpos && startrelpos != RelPos::OnScreen {
            self.screen.hide_selection();
            return false;
        }

        // Its cell is copy-mode-selection-style, set when the view draws.
        let cell = self
            .screen
            .sel
            .as_ref()
            .map_or(crate::screen::grid::DEFAULT_CELL, |s| s.cell);
        let modekeys = self.modekeys.number() as i32;
        self.screen
            .set_selection(sx, sy, endsx, endsy, self.rectflag, modekeys, &cell);
        if self.rectflag && may_redraw {
            self.dirty = true;
        }
        true
    }

    /// No selection (window_copy_clear_selection): the cursor back to the end of its line's
    /// text if it was past it.
    pub(crate) fn clear_selection(&mut self) {
        self.screen.clear_selection();
        self.cursordrag = CursorDrag::None;
        self.lineflag = LineSel::None;
        self.selflag = SelMode::Char;
        let py = self.cursor_line();
        let px = self.find_length(py);
        if self.cx > px {
            self.update_cursor(px, self.cy);
        }
    }

    /// The lines between the cursor's old and new row draw again (window_copy_redraw_selection).
    pub(crate) fn redraw_selection(&mut self, old_y: u32) {
        let _ = old_y;
        self.dirty = true;
    }

    /// The selected text (window_copy_get_selection): with no selection, the search match
    /// under the cursor. Lines end in newlines but the last (unless vi and at its end); a
    /// wrapped line runs on into the next; a rectangle takes its columns of each line.
    pub(crate) fn get_selection(&self) -> Option<Vec<u8>> {
        if self.screen.sel.is_none() && self.lineflag == LineSel::None {
            return self.match_at_cursor().map(String::into_bytes);
        }

        let mut buf = Vec::new();
        // From selx,sely to the (adjusted) end, in reading order.
        let (xx, yy) = (self.endselx, self.endsely);
        let (sx, sy, mut ex, ey) = if yy < self.sely || (yy == self.sely && xx < self.selx) {
            (xx, yy, self.selx, self.sely)
        } else {
            (self.selx, self.sely, xx, yy)
        };

        // The end no further than its line's text.
        let ey_last = self.find_length(ey);
        if ex > ey_last {
            ex = ey_last;
        }

        // A rectangle: the first line's start (firstsx), the last's end (lastex), and the rest's
        // (restsx, restex). emacs keeps the top left character and drops the bottom right,
        // whichever way it was made; vi keeps both.
        let xx = self.sx();
        let keys = self.keys;
        let (firstsx, lastex, restsx, restex);
        if self.rectflag {
            // Leave out the cursor's column, so which side it is on matters.
            let selx = if self.cursordrag == CursorDrag::EndSel {
                self.selx
            } else {
                self.endselx
            };
            if selx < self.cx {
                // The start on the left.
                if keys == ModeKeys::Emacs {
                    lastex = self.cx;
                    restex = self.cx;
                } else {
                    lastex = self.cx + 1;
                    restex = self.cx + 1;
                }
                firstsx = selx;
                restsx = selx;
            } else {
                // The cursor on the left.
                lastex = selx + 1;
                restex = selx + 1;
                firstsx = self.cx;
                restsx = self.cx;
            }
        } else {
            lastex = if keys == ModeKeys::Emacs { ex } else { ex + 1 };
            restex = xx;
            firstsx = sx;
            restsx = 0;
        }

        for i in sy..=ey {
            let s = if i == sy { firstsx } else { restsx };
            let e = if i == ey { lastex } else { restex };
            self.copy_line(&mut buf, i, s, e);
        }

        if buf.is_empty() {
            return None;
        }
        // The last newline goes (unless vi at the end of its line).
        if (keys == ModeKeys::Emacs || lastex <= ey_last)
            && (self.gd().get_line(ey).flags & line_flag::WRAPPED == 0 || lastex != ey_last)
        {
            buf.pop();
        }
        Some(buf)
    }

    /// The text of line `sy` of `backing` from `sx` to `ex`, then a newline unless it wraps
    /// whole onto the next (window_copy_copy_line). Line-drawing characters are written as
    /// their Unicode forms.
    pub(crate) fn copy_line(&self, buf: &mut Vec<u8>, sy: u32, mut sx: u32, mut ex: u32) {
        if sx > ex {
            return;
        }
        let gd = self.gd();
        // Wrapped at the edge, and all of it on screen.
        let gl = gd.get_line(sy);
        let wrapped = gl.flags & line_flag::WRAPPED != 0 && gl.cellsize() <= gd.sx;

        // A wrapped line keeps its spaces (its whole length).
        let xx = if wrapped {
            gl.cellsize()
        } else {
            self.find_length(sy)
        };
        if ex > xx {
            ex = xx;
        }
        if sx > xx {
            sx = xx;
        }

        if sx < ex {
            for i in sx..ex {
                let gc = gd.get_cell(i, sy);
                if gc.flags & flag::PADDING != 0 {
                    continue;
                }
                let mut ud = if gc.flags & flag::TAB != 0 {
                    Utf8Data::one(b'\t')
                } else {
                    gc.data
                };
                if ud.size == 1 && gc.attr & attr::CHARSET != 0 {
                    if let Some(s) = crate::tty::acs::get(None, true, ud.data[0]) {
                        if s.len() <= ud.data.len() {
                            let mut u = Utf8Data::default();
                            u.data[..s.len()].copy_from_slice(&s);
                            u.size = s.len() as u8;
                            u.have = u.size;
                            u.width = ud.width;
                            ud = u;
                        }
                    }
                }
                buf.extend_from_slice(&ud.data[..ud.size as usize]);
            }
        }

        // A newline unless the line wrapped.
        if !wrapped || ex != xx {
            buf.push(b'\n');
        }
    }

    /// Puts copied text in a new paste buffer and, with set-clipboard on, the terminals'
    /// clipboards (window_copy_copy_buffer).
    pub(crate) fn copy_buffer(
        &self,
        core: &mut Core,
        prefix: Option<&str>,
        buf: Vec<u8>,
        set_paste: bool,
        set_clip: bool,
    ) {
        if set_clip && crate::objects::opts::server_number(core, "set-clipboard") != 0 {
            shim::set_clipboard(core, self.pane, &buf);
            shim::notify_pane(core, "pane-set-clipboard", self.pane);
        }
        if set_paste {
            crate::objects::paste::add(core, prefix, buf);
        }
    }

    /// The selection copied (window_copy_copy_selection).
    pub(crate) fn copy_selection(
        &self,
        core: &mut Core,
        prefix: Option<&str>,
        set_paste: bool,
        set_clip: bool,
    ) {
        if let Some(buf) = self.get_selection() {
            self.copy_buffer(core, prefix, buf, set_paste, set_clip);
        }
    }

    /// The selection added to the end of the newest paste buffer (window_copy_append_selection).
    pub(crate) fn append_selection(&self, core: &mut Core) {
        let Some(buf) = self.get_selection() else {
            return;
        };
        if crate::objects::opts::server_number(core, "set-clipboard") != 0 {
            shim::set_clipboard(core, self.pane, &buf);
            shim::notify_pane(core, "pane-set-clipboard", self.pane);
        }
        let (name, data) = match core.buffers.top() {
            Some(pb) => {
                let mut data = pb.data.clone();
                data.extend_from_slice(&buf);
                (Some(pb.name.clone()), data)
            }
            None => (None, buf),
        };
        let _ = crate::objects::paste::set(core, data, name.as_deref());
    }
}
