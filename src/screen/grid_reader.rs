//! A virtual cursor moving over a grid by characters, words and lines (grid-reader.c), for
//! copy mode. Positions are absolute lines.

use super::grid::{flag, line_flag, Cell, Grid};
use super::utf8::Utf8Data;

/// Whitespace for word movement (WHITESPACE).
pub const WHITESPACE: &str = "\t ";

/// struct grid_reader.
#[derive(Clone, Copy, Debug)]
pub struct GridReader<'a> {
    pub gd: &'a Grid,
    pub cx: u32,
    pub cy: u32,
}

impl<'a> GridReader<'a> {
    /// grid_reader_start.
    pub fn start(gd: &'a Grid, cx: u32, cy: u32) -> Self {
        GridReader { gd, cx, cy }
    }

    /// grid_reader_get_cursor.
    pub fn cursor(&self) -> (u32, u32) {
        (self.cx, self.cy)
    }

    fn last_line(&self) -> u32 {
        (self.gd.hsize + self.gd.sy).wrapping_sub(1)
    }

    fn padding(&self) -> bool {
        self.gd.get_cell(self.cx, self.cy).flags & flag::PADDING != 0
    }

    fn wrapped(&self, y: u32) -> bool {
        self.gd.get_line(y).flags & line_flag::WRAPPED != 0
    }

    /// The length of the cursor's line (grid_reader_line_length).
    pub fn line_length(&self) -> u32 {
        self.gd.line_length(self.cy)
    }

    /// One position forward (grid_reader_cursor_right).
    pub fn cursor_right(&mut self, wrap: bool, all: bool) {
        let px = if all { self.gd.sx } else { self.line_length() };
        if wrap && self.cx >= px && self.cy < self.last_line() {
            self.cursor_start_of_line(false);
            self.cursor_down();
        } else if self.cx < px {
            self.cx += 1;
            while self.cx < px {
                if !self.padding() {
                    break;
                }
                self.cx += 1;
            }
        }
    }

    /// One position back (grid_reader_cursor_left).
    pub fn cursor_left(&mut self, wrap: bool) {
        while self.cx > 0 {
            if !self.padding() {
                break;
            }
            self.cx -= 1;
        }
        if self.cx == 0 && self.cy > 0 && (wrap || self.wrapped(self.cy - 1)) {
            self.cursor_up();
            self.cursor_end_of_line(false, false);
        } else if self.cx > 0 {
            self.cx -= 1;
        }
    }

    fn off_padding(&mut self) {
        while self.cx > 0 {
            if !self.padding() {
                break;
            }
            self.cx -= 1;
        }
    }

    /// grid_reader_cursor_down.
    pub fn cursor_down(&mut self) {
        if self.cy < self.last_line() {
            self.cy += 1;
        }
        self.off_padding();
    }

    /// grid_reader_cursor_up.
    pub fn cursor_up(&mut self) {
        if self.cy > 0 {
            self.cy -= 1;
        }
        self.off_padding();
    }

    /// grid_reader_cursor_start_of_line.
    pub fn cursor_start_of_line(&mut self, wrap: bool) {
        if wrap {
            while self.cy > 0 && self.wrapped(self.cy - 1) {
                self.cy -= 1;
            }
        }
        self.cx = 0;
    }

    /// grid_reader_cursor_end_of_line.
    pub fn cursor_end_of_line(&mut self, wrap: bool, all: bool) {
        if wrap {
            let yy = self.last_line();
            while self.cy < yy && self.wrapped(self.cy) {
                self.cy += 1;
            }
        }
        self.cx = if all { self.gd.sx } else { self.line_length() };
    }

    /// Keeps the cursor inside the area, wrapping to the next line; false if it would wrap
    /// past the bottom (grid_reader_handle_wrap).
    fn handle_wrap(&mut self, xx: &mut u32, yy: &mut u32) -> bool {
        while self.cx > *xx {
            if self.cy == *yy {
                return false;
            }
            self.cursor_start_of_line(false);
            self.cursor_down();
            *xx = if self.wrapped(self.cy) {
                self.gd.sx.wrapping_sub(1)
            } else {
                self.line_length()
            };
        }
        true
    }

    /// Whether the character under the cursor is in a set; a tab's width when the set holds
    /// a tab (grid_reader_in_set).
    pub fn in_set(&self, set: &str) -> u32 {
        self.gd.in_set(self.cx, self.cy, set)
    }

    fn word_bounds(&self) -> (u32, u32) {
        // Wrapped words are not broken up.
        let xx = if self.wrapped(self.cy) {
            self.gd.sx.wrapping_sub(1)
        } else {
            self.line_length()
        };
        (xx, self.last_line())
    }

    /// The start of the next word (grid_reader_cursor_next_word).
    pub fn cursor_next_word(&mut self, separators: &str) {
        let (mut xx, mut yy) = self.word_bounds();
        if !self.handle_wrap(&mut xx, &mut yy) {
            return;
        }
        if self.in_set(WHITESPACE) == 0 {
            if self.in_set(separators) != 0 {
                loop {
                    self.cx += 1;
                    if !(self.handle_wrap(&mut xx, &mut yy)
                        && self.in_set(separators) != 0
                        && self.in_set(WHITESPACE) == 0)
                    {
                        break;
                    }
                }
            } else {
                loop {
                    self.cx += 1;
                    if !(self.handle_wrap(&mut xx, &mut yy)
                        && !(self.in_set(separators) != 0 || self.in_set(WHITESPACE) != 0))
                    {
                        break;
                    }
                }
            }
        }
        while self.handle_wrap(&mut xx, &mut yy) {
            let width = self.in_set(WHITESPACE);
            if width == 0 {
                break;
            }
            self.cx += width;
        }
    }

    /// The end of the next word (grid_reader_cursor_next_word_end).
    pub fn cursor_next_word_end(&mut self, separators: &str) {
        let (mut xx, mut yy) = self.word_bounds();
        while self.handle_wrap(&mut xx, &mut yy) {
            if self.in_set(WHITESPACE) != 0 {
                self.cx += 1;
            } else if self.in_set(separators) != 0 {
                loop {
                    self.cx += 1;
                    if !(self.handle_wrap(&mut xx, &mut yy)
                        && self.in_set(separators) != 0
                        && self.in_set(WHITESPACE) == 0)
                    {
                        break;
                    }
                }
                return;
            } else {
                loop {
                    self.cx += 1;
                    if !(self.handle_wrap(&mut xx, &mut yy)
                        && !(self.in_set(WHITESPACE) != 0 || self.in_set(separators) != 0))
                    {
                        break;
                    }
                }
                return;
            }
        }
    }

    /// Back to where the previous word begins (grid_reader_cursor_previous_word).
    pub fn cursor_previous_word(&mut self, separators: &str, already: bool, stop_at_eol: bool) {
        let word_is_letters;
        if already || self.in_set(WHITESPACE) != 0 {
            loop {
                if self.cx > 0 {
                    self.cx -= 1;
                    if self.in_set(WHITESPACE) == 0 {
                        word_is_letters = self.in_set(separators) == 0;
                        break;
                    }
                } else {
                    if self.cy == 0 {
                        return;
                    }
                    self.cursor_up();
                    self.cursor_end_of_line(false, false);

                    // Stop at a separator at the end of the line.
                    if stop_at_eol && self.cx > 0 {
                        let oldx = self.cx;
                        self.cx -= 1;
                        let at_eol = self.in_set(WHITESPACE) != 0;
                        self.cx = oldx;
                        if at_eol {
                            word_is_letters = false;
                            break;
                        }
                    }
                }
            }
        } else {
            word_is_letters = self.in_set(separators) == 0;
        }

        // Back to the beginning of this word.
        let (mut oldx, mut oldy);
        loop {
            oldx = self.cx;
            oldy = self.cy;
            if self.cx == 0 {
                if self.cy == 0 || !self.wrapped(self.cy - 1) {
                    break;
                }
                self.cursor_up();
                self.cursor_end_of_line(false, true);
            }
            if self.cx > 0 {
                self.cx -= 1;
            }
            if !(self.in_set(WHITESPACE) == 0 && word_is_letters != (self.in_set(separators) != 0))
            {
                break;
            }
        }
        self.cx = oldx;
        self.cy = oldy;
    }

    /// Forward to a character; whether found (grid_reader_cursor_jump).
    pub fn cursor_jump(&mut self, jc: &Utf8Data) -> bool {
        let mut px = self.cx;
        let yy = self.last_line();
        let mut py = self.cy;
        while py <= yy {
            let xx = self.gd.line_length(py);
            while px < xx {
                if cell_equals_data(&self.gd.get_cell(px, py), jc) {
                    self.cx = px;
                    self.cy = py;
                    return true;
                }
                px += 1;
            }
            if py == yy || !self.wrapped(py) {
                return false;
            }
            px = 0;
            py += 1;
        }
        false
    }

    /// Back to a character; whether found (grid_reader_cursor_jump_back).
    pub fn cursor_jump_back(&mut self, jc: &Utf8Data) -> bool {
        let mut xx = self.cx + 1;
        let mut py = self.cy + 1;
        while py > 0 {
            let mut px = xx;
            while px > 0 {
                if cell_equals_data(&self.gd.get_cell(px - 1, py - 1), jc) {
                    self.cx = px - 1;
                    self.cy = py - 1;
                    return true;
                }
                px -= 1;
            }
            if py == 1 || !self.wrapped(py - 2) {
                return false;
            }
            xx = self.gd.line_length(py - 2);
            py -= 1;
        }
        false
    }

    /// Back to the line's first non-blank character (grid_reader_cursor_back_to_indentation).
    pub fn cursor_back_to_indentation(&mut self) {
        let yy = self.last_line();
        let (oldx, oldy) = (self.cx, self.cy);
        self.cursor_start_of_line(true);
        let mut py = self.cy;
        while py <= yy {
            let xx = self.gd.line_length(py);
            for px in 0..xx {
                let gc = self.gd.get_cell(px, py);
                if (gc.data.size != 1 || gc.data.data[0] != b' ')
                    && gc.flags & flag::TAB == 0
                    && gc.flags & flag::PADDING == 0
                {
                    self.cx = px;
                    self.cy = py;
                    return;
                }
            }
            if !self.wrapped(py) {
                break;
            }
            py += 1;
        }
        self.cx = oldx;
        self.cy = oldy;
    }
}

/// Whether a cell holds a character (grid_reader_cell_equals_data).
fn cell_equals_data(gc: &Cell, ud: &Utf8Data) -> bool {
    if gc.flags & flag::PADDING != 0 {
        return false;
    }
    if gc.flags & flag::TAB != 0 && ud.bytes() == b"\t" {
        return true;
    }
    gc.data.size == ud.size && gc.data.bytes() == ud.bytes()
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::screen::grid::DEFAULT_CELL;

    fn grid(lines: &[&str], sx: u32) -> Grid {
        let mut gd = Grid::new(sx, lines.len() as u32, 0);
        for (y, s) in lines.iter().enumerate() {
            for (x, b) in s.bytes().enumerate() {
                let mut gc = DEFAULT_CELL;
                gc.data = Utf8Data::one(b);
                gd.set_cell(x as u32, y as u32, &gc);
            }
        }
        gd
    }

    #[test]
    fn words() {
        let gd = grid(&["foo bar-baz  qux"], 20);
        let mut gr = GridReader::start(&gd, 0, 0);
        gr.cursor_next_word("-");
        assert_eq!(gr.cursor(), (4, 0));
        gr.cursor_next_word("-");
        assert_eq!(gr.cursor(), (7, 0));
        gr.cursor_next_word("-");
        assert_eq!(gr.cursor(), (8, 0));
        gr.cursor_next_word_end("-");
        assert_eq!(gr.cursor(), (11, 0));
        gr.cursor_previous_word("-", false, false);
        assert_eq!(gr.cursor(), (8, 0));
        // From a word's start it stays unless told it is already there.
        gr.cursor_previous_word("-", false, false);
        assert_eq!(gr.cursor(), (8, 0));
        gr.cursor_previous_word("-", true, false);
        assert_eq!(gr.cursor(), (7, 0));
    }

    #[test]
    fn wrapped_lines_and_jumps() {
        let mut gd = grid(&["abcd", "ef", "  gh"], 4);
        gd.linedata[0].flags |= line_flag::WRAPPED;
        let mut gr = GridReader::start(&gd, 3, 0);
        gr.cursor_right(false, true);
        gr.cursor_right(true, true);
        assert_eq!(gr.cursor(), (0, 1));
        gr.cursor_left(false);
        assert_eq!(gr.cursor(), (4, 0));
        let mut gr = GridReader::start(&gd, 0, 0);
        assert!(gr.cursor_jump(&Utf8Data::one(b'f')));
        assert_eq!(gr.cursor(), (1, 1));
        assert!(!gr.cursor_jump(&Utf8Data::one(b'g')));
        assert!(gr.cursor_jump_back(&Utf8Data::one(b'b')));
        assert_eq!(gr.cursor(), (1, 0));
        let mut gr = GridReader::start(&gd, 3, 2);
        gr.cursor_back_to_indentation();
        assert_eq!(gr.cursor(), (2, 2));
        gr.cursor_start_of_line(true);
        gr.cy = 1;
        gr.cursor_start_of_line(true);
        assert_eq!(gr.cursor(), (0, 0));
        gr.cursor_end_of_line(true, false);
        assert_eq!(gr.cursor(), (2, 1));
    }
}
