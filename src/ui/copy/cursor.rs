//! Moving the cursor and the view (window-copy.c's cursor, page, paragraph, jump, word,
//! prompt and scroll functions), the grid reader doing the walking over `backing`.

use super::*;
use crate::screen::grid::line_flag;
use crate::screen::grid_reader::{GridReader, WHITESPACE};

impl CopyMode {
    /// The view moved to follow a scrollbar drag (window_copy_scroll1); true if the mode
    /// should end (scroll_exit at the bottom).
    pub(crate) fn scroll1(
        &mut self,
        core: &mut Core,
        sl_mpos: i32,
        my: u32,
        scroll_exit: bool,
    ) -> bool {
        let Some(p) = core.pane(self.pane) else {
            return false;
        };
        let slider_height = p.sb_slider_h as i64;
        let sb_height = p.sy as i64;
        let sb_top = p.yoff as i64;
        let yoff = p.yoff as i64;
        let sy = self.backing.grid.sy;
        let my = my as i64;
        let sl_mpos = sl_mpos as i64;

        // sl_mpos is where in the slider the mouse holds it, from the slider's top.
        let new_slider_y = if my <= sb_top + sl_mpos {
            // At the top.
            sb_top - yoff
        } else if my - sl_mpos > sb_top + sb_height - slider_height {
            // At the bottom.
            sb_top - yoff + (sb_height - slider_height)
        } else {
            my - yoff - sl_mpos
        };

        let (offset, size) = self.current_offset();

        // The inverse of the scrollbar's drawing (screen_redraw_draw_pane_scrollbar).
        let new_offset = (new_slider_y as f32
            * ((size as f32 + sb_height as f32) / sb_height as f32)) as i64
            as u32;
        let delta = offset as i64 - new_offset as i64;

        // Move the view by delta, keeping the selection.
        let oy = self.cursor_line();
        let ox = self.find_length(oy);
        if self.cx != ox {
            self.lastcx = self.cx;
            self.lastsx = ox;
        }
        self.cx = self.lastcx;

        if delta >= 0 {
            let n = delta as u32;
            if self.oy + n > self.hsize() {
                self.oy = self.hsize();
                if self.cy < n {
                    self.cy = 0;
                } else {
                    self.cy -= n;
                }
            } else {
                self.oy += n;
            }
        } else {
            let n = (-delta) as u32;
            if self.oy < n {
                self.oy = 0;
                if self.cy + (n - self.oy) >= sy {
                    self.cy = sy - 1;
                } else {
                    self.cy += n - self.oy;
                }
            } else {
                self.oy -= n;
            }
        }

        // The selection's tail doesn't follow a scrollbar drag.
        self.cursordrag = CursorDrag::None;

        if self.screen.sel.is_none() || !self.rectflag {
            let py = self.cursor_line();
            let px = self.find_length(py);
            if (self.cx >= self.lastsx && self.cx != px) || self.cx > px {
                self.cursor_end_of_line();
            }
        }

        if scroll_exit && self.oy == 0 {
            return true;
        }
        if self.searchmark.is_some() && !self.timeout {
            self.search_marks(None, self.searchregex, true);
        }
        self.update_selection(true, false);
        self.dirty = true;
        false
    }

    /// How far a page moves: the view less two lines, half of it, or one on a small view.
    fn page_lines(&self, half_page: bool) -> u32 {
        let sy = self.sy();
        if sy > 2 {
            if half_page {
                sy / 2
            } else {
                sy - 2
            }
        } else {
            1
        }
    }

    /// Remembers the column before a vertical move (lastcx, lastsx).
    fn note_column(&mut self) {
        let oy = self.cursor_line();
        let ox = self.find_length(oy);
        if self.cx != ox {
            self.lastcx = self.cx;
            self.lastsx = ox;
        }
        self.cx = self.lastcx;
    }

    /// window_copy_pageup1.
    pub(crate) fn pageup1(&mut self, half_page: bool) {
        self.note_column();
        let n = self.page_lines(half_page);
        if self.oy + n > self.hsize() {
            self.oy = self.hsize();
            if self.cy < n {
                self.cy = 0;
            } else {
                self.cy -= n;
            }
        } else {
            self.oy += n;
        }
        self.keep_end_of_line();
        if self.searchmark.is_some() && !self.timeout {
            self.search_marks(None, self.searchregex, true);
        }
        self.update_selection(true, false);
        self.dirty = true;
    }

    /// window_copy_pagedown1; true if the mode should end (scroll_exit at the bottom).
    pub(crate) fn pagedown1(&mut self, half_page: bool, scroll_exit: bool) -> bool {
        self.note_column();
        let n = self.page_lines(half_page);
        if self.oy < n {
            self.oy = 0;
            if self.cy + (n - self.oy) >= self.backing.grid.sy {
                self.cy = self.backing.grid.sy - 1;
            } else {
                self.cy += n - self.oy;
            }
        } else {
            self.oy -= n;
        }
        self.keep_end_of_line();
        if scroll_exit && self.oy == 0 {
            return true;
        }
        if self.searchmark.is_some() && !self.timeout {
            self.search_marks(None, self.searchregex, true);
        }
        self.update_selection(true, false);
        self.dirty = true;
        false
    }

    /// Keeps the cursor at the end of a shorter line it lands on, when it was at the end of its
    /// line before (the lastcx, lastsx check every vertical move makes).
    fn keep_end_of_line(&mut self) {
        if self.screen.sel.is_none() || !self.rectflag {
            let py = self.cursor_line();
            let px = self.find_length(py);
            if (self.cx >= self.lastsx && self.cx != px) || self.cx > px {
                self.cursor_end_of_line();
            }
        }
    }

    /// window_copy_previous_paragraph.
    pub(crate) fn previous_paragraph(&mut self) {
        let mut oy = self.cursor_line();
        while oy > 0 && self.find_length(oy) == 0 {
            oy -= 1;
        }
        while oy > 0 && self.find_length(oy) > 0 {
            oy -= 1;
        }
        self.scroll_to(0, oy, false);
    }

    /// window_copy_next_paragraph.
    pub(crate) fn next_paragraph(&mut self) {
        let mut oy = self.cursor_line();
        let maxy = self.hsize() + self.sy() - 1;
        while oy < maxy && self.find_length(oy) == 0 {
            oy += 1;
        }
        while oy < maxy && self.find_length(oy) > 0 {
            oy += 1;
        }
        let ox = self.find_length(oy);
        self.scroll_to(ox, oy, false);
    }

    /// Puts the cursor on a line of `backing`, scrolling it into view with a quarter of the
    /// view's height around it where it was off the view (window_copy_scroll_to).
    pub(crate) fn scroll_to(&mut self, px: u32, py: u32, no_redraw: bool) {
        let gd = &self.backing.grid;
        let (hsize, sy) = (gd.hsize, gd.sy);
        self.cx = px;
        if py >= hsize - self.oy && py < hsize - self.oy + sy {
            self.cy = py - (hsize - self.oy);
        } else {
            let gap = sy / 4;
            let offset;
            if py < sy {
                offset = 0;
                self.cy = py;
            } else if py > hsize + sy - gap {
                offset = hsize;
                self.cy = py - hsize;
            } else {
                offset = py + gap - sy;
                self.cy = py - offset;
            }
            self.oy = hsize - offset;
        }
        if !no_redraw && self.searchmark.is_some() && !self.timeout {
            self.search_marks(None, self.searchregex, true);
        }
        self.update_selection(true, false);
        if !no_redraw {
            self.dirty = true;
        }
    }

    /// Moves the view to a line counted from the bottom of the history (window_copy_goto_line);
    /// a number that doesn't parse does nothing.
    pub(crate) fn goto_line(&mut self, linestr: &str) {
        let Ok(mut lineno) = crate::options::strtonum(linestr, -1, i32::MAX as i64) else {
            return;
        };
        if lineno < 0 || lineno as u32 > self.hsize() {
            lineno = self.hsize() as i64;
        }
        self.oy = lineno as u32;
        self.update_selection(true, false);
        self.dirty = true;
    }

    /// Moves the cursor on the view (window_copy_update_cursor).
    pub(crate) fn update_cursor(&mut self, cx: u32, cy: u32) {
        self.cx = cx;
        self.cy = cy;
        self.dirty = true;
    }

    /// window_copy_cursor_start_of_line.
    pub(crate) fn cursor_start_of_line(&mut self) {
        let hsize = self.hsize();
        let oldy = self.cy;
        let mut gr = GridReader::start(&self.backing.grid, self.cx, hsize + self.cy - self.oy);
        gr.cursor_start_of_line(true);
        let (px, py) = gr.cursor();
        self.acquire_cursor_up(hsize, self.oy, oldy, px, py);
    }

    /// window_copy_cursor_back_to_indentation.
    pub(crate) fn cursor_back_to_indentation(&mut self) {
        let hsize = self.hsize();
        let oldy = self.cy;
        let mut gr = GridReader::start(&self.backing.grid, self.cx, hsize + self.cy - self.oy);
        gr.cursor_back_to_indentation();
        let (px, py) = gr.cursor();
        self.acquire_cursor_up(hsize, self.oy, oldy, px, py);
    }

    /// window_copy_cursor_end_of_line.
    pub(crate) fn cursor_end_of_line(&mut self) {
        let hsize = self.hsize();
        let oldy = self.cy;
        let all = self.screen.sel.is_some() && self.rectflag;
        let mut gr = GridReader::start(&self.backing.grid, self.cx, hsize + self.cy - self.oy);
        gr.cursor_end_of_line(true, all);
        let (px, py) = gr.cursor();
        let sy = self.backing.grid.sy;
        self.acquire_cursor_down(hsize, sy, self.oy, oldy, px, py, false);
    }

    /// The cursor to the other end of the selection (window_copy_other_end).
    pub(crate) fn other_end(&mut self) {
        if self.screen.sel.is_none() && self.lineflag == LineSel::None {
            return;
        }
        self.lineflag = match self.lineflag {
            LineSel::LeftRight => LineSel::RightLeft,
            LineSel::RightLeft => LineSel::LeftRight,
            LineSel::None => LineSel::None,
        };
        self.cursordrag = match self.cursordrag {
            CursorDrag::None | CursorDrag::Sel => CursorDrag::EndSel,
            CursorDrag::EndSel => CursorDrag::Sel,
        };

        let (selx, sely) = if self.cursordrag == CursorDrag::Sel {
            (self.selx, self.sely)
        } else {
            (self.endselx, self.endsely)
        };

        let cy = self.cy;
        let yy = self.cursor_line();
        self.cx = selx;
        let hsize = self.hsize();
        let sy = self.sy();
        if sely < hsize - self.oy {
            // Above.
            self.oy = hsize - sely;
            self.cy = 0;
        } else if sely > hsize - self.oy + sy {
            // Below.
            self.oy = hsize - sely + sy - 1;
            self.cy = sy - 1;
        } else {
            self.cy = (cy + sely).wrapping_sub(yy);
        }
        self.update_selection(true, true);
        self.dirty = true;
    }

    /// window_copy_cursor_left.
    pub(crate) fn cursor_left(&mut self) {
        let hsize = self.hsize();
        let oldy = self.cy;
        let mut gr = GridReader::start(&self.backing.grid, self.cx, hsize + self.cy - self.oy);
        gr.cursor_left(true);
        let (px, py) = gr.cursor();
        self.acquire_cursor_up(hsize, self.oy, oldy, px, py);
    }

    /// window_copy_cursor_right; `all` goes past the line's text (a rectangle).
    pub(crate) fn cursor_right(&mut self, all: bool) {
        let hsize = self.hsize();
        let oldy = self.cy;
        let mut gr = GridReader::start(&self.backing.grid, self.cx, hsize + self.cy - self.oy);
        gr.cursor_right(true, all);
        let (px, py) = gr.cursor();
        let sy = self.backing.grid.sy;
        self.acquire_cursor_down(hsize, sy, self.oy, oldy, px, py, false);
    }

    /// Up a line, scrolling at the top; with `scroll_only` the view scrolls and the cursor
    /// stays on its row (window_copy_cursor_up).
    pub(crate) fn cursor_up(&mut self, scroll_only: bool) {
        let norectsel = self.screen.sel.is_none() || !self.rectflag;
        let oy = self.cursor_line();
        let ox = self.find_length(oy);
        if norectsel && self.cx != ox {
            self.lastcx = self.cx;
            self.lastsx = ox;
        }

        if self.lineflag == LineSel::LeftRight && oy == self.sely {
            self.other_end();
        }

        if scroll_only || self.cy == 0 {
            if norectsel {
                self.cx = self.lastcx;
            }
            self.scroll_down(1);
        } else {
            if norectsel {
                self.update_cursor(self.lastcx, self.cy - 1);
            } else {
                self.update_cursor(self.cx, self.cy - 1);
            }
            self.update_selection(true, false);
        }

        if norectsel {
            let py = self.cursor_line();
            let px = self.find_length(py);
            if (self.cx >= self.lastsx && self.cx != px) || self.cx > px {
                self.update_cursor(px, self.cy);
                self.update_selection(true, false);
            }
        }

        match self.lineflag {
            LineSel::LeftRight => {
                let py = self.cursor_line();
                let px = if self.rectflag {
                    self.backing.grid.sx
                } else {
                    self.find_length(py)
                };
                self.update_cursor(px, self.cy);
                self.update_selection(true, false);
            }
            LineSel::RightLeft => {
                self.update_cursor(0, self.cy);
                self.update_selection(true, false);
            }
            LineSel::None => {}
        }
    }

    /// Down a line, scrolling at the bottom (window_copy_cursor_down).
    pub(crate) fn cursor_down(&mut self, scroll_only: bool) {
        let norectsel = self.screen.sel.is_none() || !self.rectflag;
        let oy = self.cursor_line();
        let ox = self.find_length(oy);
        if norectsel && self.cx != ox {
            self.lastcx = self.cx;
            self.lastsx = ox;
        }

        if self.lineflag == LineSel::RightLeft && oy == self.endsely {
            self.other_end();
        }

        if scroll_only || self.cy == self.sy() - 1 {
            if norectsel {
                self.cx = self.lastcx;
            }
            self.scroll_up(1);
        } else {
            if norectsel {
                self.update_cursor(self.lastcx, self.cy + 1);
            } else {
                self.update_cursor(self.cx, self.cy + 1);
            }
            self.update_selection(true, false);
        }

        if norectsel {
            let py = self.cursor_line();
            let px = self.find_length(py);
            if (self.cx >= self.lastsx && self.cx != px) || self.cx > px {
                self.update_cursor(px, self.cy);
                self.update_selection(true, false);
            }
        }

        match self.lineflag {
            LineSel::LeftRight => {
                let py = self.cursor_line();
                let px = if self.rectflag {
                    self.backing.grid.sx
                } else {
                    self.find_length(py)
                };
                self.update_cursor(px, self.cy);
                self.update_selection(true, false);
            }
            LineSel::RightLeft => {
                self.update_cursor(0, self.cy);
                self.update_selection(true, false);
            }
            LineSel::None => {}
        }
    }

    /// Forward to the jump character (window_copy_cursor_jump).
    pub(crate) fn cursor_jump(&mut self) {
        let Some(jc) = self.jumpchar else {
            return;
        };
        let hsize = self.hsize();
        let oldy = self.cy;
        let mut gr = GridReader::start(&self.backing.grid, self.cx + 1, hsize + self.cy - self.oy);
        if gr.cursor_jump(&jc) {
            let (px, py) = gr.cursor();
            let sy = self.backing.grid.sy;
            self.acquire_cursor_down(hsize, sy, self.oy, oldy, px, py, false);
        }
    }

    /// Back to the jump character (window_copy_cursor_jump_back).
    pub(crate) fn cursor_jump_back(&mut self) {
        let Some(jc) = self.jumpchar else {
            return;
        };
        let hsize = self.hsize();
        let oldy = self.cy;
        let mut gr = GridReader::start(&self.backing.grid, self.cx, hsize + self.cy - self.oy);
        gr.cursor_left(false);
        if gr.cursor_jump_back(&jc) {
            let (px, py) = gr.cursor();
            self.acquire_cursor_up(hsize, self.oy, oldy, px, py);
        }
    }

    /// Forward to just before the jump character (window_copy_cursor_jump_to).
    pub(crate) fn cursor_jump_to(&mut self) {
        let Some(jc) = self.jumpchar else {
            return;
        };
        let hsize = self.hsize();
        let oldy = self.cy;
        let mut gr = GridReader::start(&self.backing.grid, self.cx + 2, hsize + self.cy - self.oy);
        if gr.cursor_jump(&jc) {
            gr.cursor_left(true);
            let (px, py) = gr.cursor();
            let sy = self.backing.grid.sy;
            self.acquire_cursor_down(hsize, sy, self.oy, oldy, px, py, false);
        }
    }

    /// Back to just after the jump character (window_copy_cursor_jump_to_back).
    pub(crate) fn cursor_jump_to_back(&mut self) {
        let Some(jc) = self.jumpchar else {
            return;
        };
        let hsize = self.hsize();
        let oldy = self.cy;
        let mut gr = GridReader::start(&self.backing.grid, self.cx, hsize + self.cy - self.oy);
        gr.cursor_left(false);
        gr.cursor_left(false);
        if gr.cursor_jump_back(&jc) {
            gr.cursor_right(true, false);
            let (px, py) = gr.cursor();
            self.acquire_cursor_up(hsize, self.oy, oldy, px, py);
        }
    }

    /// window_copy_cursor_next_word.
    pub(crate) fn cursor_next_word(&mut self, separators: &str) {
        let hsize = self.hsize();
        let oldy = self.cy;
        let mut gr = GridReader::start(&self.backing.grid, self.cx, hsize + self.cy - self.oy);
        gr.cursor_next_word(separators);
        let (px, py) = gr.cursor();
        let sy = self.backing.grid.sy;
        self.acquire_cursor_down(hsize, sy, self.oy, oldy, px, py, false);
    }

    /// Where the next word ends (window_copy_cursor_next_word_end_pos): in vi on its last
    /// character, in emacs just after it.
    pub(crate) fn next_word_end_pos(&self, separators: &str) -> (u32, u32) {
        let hsize = self.hsize();
        let mut gr = GridReader::start(&self.backing.grid, self.cx, hsize + self.cy - self.oy);
        if self.keys == ModeKeys::Vi {
            if gr.in_set(WHITESPACE) == 0 {
                gr.cursor_right(false, false);
            }
            gr.cursor_next_word_end(separators);
            gr.cursor_left(true);
        } else {
            gr.cursor_next_word_end(separators);
        }
        gr.cursor()
    }

    /// window_copy_cursor_next_word_end.
    pub(crate) fn cursor_next_word_end(&mut self, separators: &str, no_reset: bool) {
        let hsize = self.hsize();
        let oldy = self.cy;
        let (px, py) = self.next_word_end_pos(separators);
        let sy = self.backing.grid.sy;
        self.acquire_cursor_down(hsize, sy, self.oy, oldy, px, py, no_reset);
    }

    /// Where the previous word starts (window_copy_cursor_previous_word_pos).
    pub(crate) fn previous_word_pos(&self, separators: &str) -> (u32, u32) {
        let hsize = self.hsize();
        let mut gr = GridReader::start(&self.backing.grid, self.cx, hsize + self.cy - self.oy);
        gr.cursor_previous_word(separators, false, true);
        gr.cursor()
    }

    /// window_copy_cursor_previous_word; `already` when the cursor may be inside the word.
    pub(crate) fn cursor_previous_word(&mut self, separators: &str, already: bool) {
        let stop_at_eol = self.keys == ModeKeys::Emacs;
        let hsize = self.hsize();
        let oldy = self.cy;
        let mut gr = GridReader::start(&self.backing.grid, self.cx, hsize + self.cy - self.oy);
        gr.cursor_previous_word(separators, already, stop_at_eol);
        let (px, py) = gr.cursor();
        self.acquire_cursor_up(hsize, self.oy, oldy, px, py);
    }

    /// To the next or previous line a shell marked as a prompt (or, with `start_output`, where
    /// a command's output started) (window_copy_cursor_prompt).
    pub(crate) fn cursor_prompt(&mut self, down: bool, start_output: bool) {
        let gd = &self.backing.grid;
        let mut line = gd.hsize - self.oy + self.cy;
        let flag = if start_output {
            line_flag::START_OUTPUT
        } else {
            line_flag::START_PROMPT
        };
        let end_line = if down { gd.hsize + gd.sy - 1 } else { 0 };
        if line == end_line {
            return;
        }
        loop {
            if line == end_line {
                return;
            }
            if down {
                line += 1;
            } else {
                line -= 1;
            }
            if gd.get_line(line).flags & flag != 0 {
                break;
            }
        }
        let hsize = gd.hsize;
        self.cx = 0;
        if line > hsize {
            self.cy = line - hsize;
            self.oy = 0;
        } else {
            self.cy = 0;
            self.oy = hsize - line;
        }
        self.update_selection(true, false);
        self.dirty = true;
    }

    /// The view down `ny` lines, the text moving up (window_copy_scroll_up).
    pub(crate) fn scroll_up(&mut self, ny: u32) {
        let ny = ny.min(self.oy);
        if ny == 0 {
            return;
        }
        self.oy -= ny;
        if self.searchmark.is_some() && !self.timeout {
            self.search_marks(None, self.searchregex, true);
        }
        self.update_selection(false, false);
        self.dirty = true;
    }

    /// The view up `ny` lines into the history (window_copy_scroll_down).
    pub(crate) fn scroll_down(&mut self, ny: u32) {
        let hsize = self.hsize();
        if ny > hsize {
            return;
        }
        let ny = if self.oy > hsize - ny {
            hsize - self.oy
        } else {
            ny
        };
        if ny == 0 {
            return;
        }
        self.oy += ny;
        if self.searchmark.is_some() && !self.timeout {
            self.search_marks(None, self.searchregex, true);
        }
        self.update_selection(false, false);
        self.dirty = true;
    }

    /// Rectangle selection on or off (window_copy_rectangle_set).
    pub(crate) fn rectangle_set(&mut self, rectflag: bool) {
        self.rectflag = rectflag;
        let py = self.cursor_line();
        let px = self.find_length(py);
        if self.cx > px {
            self.update_cursor(px, self.cy);
        }
        self.update_selection(true, false);
        self.dirty = true;
    }

    /// Swaps the cursor and the mark (window_copy_jump_to_mark).
    pub(crate) fn jump_to_mark(&mut self) {
        let tmx = self.cx;
        let tmy = self.cursor_line();
        self.cx = self.mx;
        let hsize = self.hsize();
        if self.my < hsize {
            self.cy = 0;
            self.oy = hsize - self.my;
        } else {
            self.cy = self.my - hsize;
            self.oy = 0;
        }
        self.mx = tmx;
        self.my = tmy;
        self.showmark = true;
        self.update_selection(false, false);
        self.dirty = true;
    }

    /// The cursor to a position the reader found above, scrolling up to it if it left the
    /// view (window_copy_acquire_cursor_up).
    pub(crate) fn acquire_cursor_up(&mut self, hsize: u32, oy: u32, oldy: u32, px: u32, py: u32) {
        let _ = oldy;
        let yy = hsize - oy;
        let (mut ny, cy) = if py < yy { (yy - py, 0) } else { (0, py - yy) };
        while ny > 0 {
            self.cursor_up(true);
            ny -= 1;
        }
        self.update_cursor(px, cy);
        self.update_selection(true, false);
    }

    /// The same below (window_copy_acquire_cursor_down).
    #[allow(clippy::too_many_arguments)]
    pub(crate) fn acquire_cursor_down(
        &mut self,
        hsize: u32,
        sy: u32,
        oy: u32,
        oldy: u32,
        px: u32,
        py: u32,
        no_reset: bool,
    ) {
        let _ = oldy;
        let cy = py - hsize + oy;
        let yy = sy - 1;
        let mut ny = cy.saturating_sub(yy);
        while ny > 0 {
            self.cursor_down(true);
            ny -= 1;
        }
        if cy > yy {
            self.update_cursor(px, yy);
        } else {
            self.update_cursor(px, cy);
        }
        self.update_selection(true, no_reset);
    }
}
