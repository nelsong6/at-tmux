//! The grid by visible position (grid-view.c): y 0 is the first line that shows. Unsigned
//! arithmetic wraps as tmux's does, where a caller's numbers can run past the screen (the
//! grid then refuses the line).

use super::grid::{Cell, Grid, GRID_HISTORY};

impl Grid {
    fn view_y(&self, y: u32) -> u32 {
        self.hsize.wrapping_add(y)
    }

    /// grid_view_get_cell.
    pub fn view_get_cell(&self, px: u32, py: u32) -> Cell {
        self.get_cell(px, self.view_y(py))
    }

    /// grid_view_set_cell.
    pub fn view_set_cell(&mut self, px: u32, py: u32, gc: &Cell) {
        self.set_cell(px, self.view_y(py), gc);
    }

    /// grid_view_set_padding.
    pub fn view_set_padding(&mut self, px: u32, py: u32) {
        self.set_padding(px, self.view_y(py));
    }

    /// grid_view_set_cells.
    pub fn view_set_cells(&mut self, px: u32, py: u32, gc: &Cell, s: &[u8]) {
        self.set_cells(px, self.view_y(py), gc, s);
    }

    /// Clears the screen into the history: the lines down to the last used one scroll into
    /// it, the rest are cleared (grid_view_clear_history).
    pub fn view_clear_history(&mut self, bg: i32) {
        let mut last = 0;
        for yy in 0..self.sy {
            if self.get_line(self.view_y(yy)).cellused != 0 {
                last = yy + 1;
            }
        }
        if last == 0 {
            self.view_clear(0, 0, self.sx, self.sy, bg);
            return;
        }
        for _ in 0..last {
            self.collect_history(false);
            self.scroll_history(bg);
        }
        if last < self.sy {
            self.view_clear(0, 0, self.sx, self.sy - last, bg);
        }
        self.hscrolled = 0;
    }

    /// grid_view_clear.
    pub fn view_clear(&mut self, px: u32, py: u32, nx: u32, ny: u32, bg: i32) {
        self.clear(px, self.view_y(py), nx, ny, bg);
    }

    /// Scrolls a region up, into the history if the grid keeps one (grid_view_scroll_region_up).
    pub fn view_scroll_region_up(&mut self, rupper: u32, rlower: u32, bg: i32) {
        if self.flags & GRID_HISTORY != 0 {
            self.collect_history(false);
            if rupper == 0 && rlower == self.sy.wrapping_sub(1) {
                self.scroll_history(bg);
            } else {
                let (u, l) = (self.view_y(rupper), self.view_y(rlower));
                self.scroll_history_region(u, l, bg);
            }
        } else {
            let (u, l) = (self.view_y(rupper), self.view_y(rlower));
            self.move_lines(u, u + 1, l.wrapping_sub(u), bg);
        }
    }

    /// grid_view_scroll_region_down.
    pub fn view_scroll_region_down(&mut self, rupper: u32, rlower: u32, bg: i32) {
        let (u, l) = (self.view_y(rupper), self.view_y(rlower));
        self.move_lines(u + 1, u, l.wrapping_sub(u), bg);
    }

    /// grid_view_insert_lines.
    pub fn view_insert_lines(&mut self, py: u32, ny: u32, bg: i32) {
        let py = self.view_y(py);
        let sy = self.view_y(self.sy);
        self.move_lines(
            py.wrapping_add(ny),
            py,
            sy.wrapping_sub(py).wrapping_sub(ny),
            bg,
        );
    }

    /// grid_view_insert_lines_region.
    pub fn view_insert_lines_region(&mut self, rlower: u32, py: u32, ny: u32, bg: i32) {
        let rlower = self.view_y(rlower);
        let py = self.view_y(py);
        let ny2 = (rlower + 1).wrapping_sub(py).wrapping_sub(ny);
        self.move_lines((rlower + 1).wrapping_sub(ny2), py, ny2, bg);
        self.clear(0, py.wrapping_add(ny2), self.sx, ny.wrapping_sub(ny2), bg);
    }

    /// grid_view_delete_lines.
    pub fn view_delete_lines(&mut self, py: u32, ny: u32, bg: i32) {
        let py = self.view_y(py);
        let sy = self.view_y(self.sy);
        self.move_lines(
            py,
            py.wrapping_add(ny),
            sy.wrapping_sub(py).wrapping_sub(ny),
            bg,
        );
        self.clear(0, sy.wrapping_sub(ny), self.sx, ny, bg);
    }

    /// grid_view_delete_lines_region.
    pub fn view_delete_lines_region(&mut self, rlower: u32, py: u32, ny: u32, bg: i32) {
        let rlower = self.view_y(rlower);
        let py = self.view_y(py);
        let ny2 = (rlower + 1).wrapping_sub(py).wrapping_sub(ny);
        self.move_lines(py, py.wrapping_add(ny), ny2, bg);
        self.clear(0, py.wrapping_add(ny2), self.sx, ny.wrapping_sub(ny2), bg);
    }

    /// grid_view_insert_cells.
    pub fn view_insert_cells(&mut self, px: u32, py: u32, nx: u32, bg: i32) {
        let py = self.view_y(py);
        let sx = self.sx;
        if px >= sx.wrapping_sub(1) {
            self.clear(px, py, 1, 1, bg);
        } else {
            self.move_cells(
                px.wrapping_add(nx),
                px,
                py,
                sx.wrapping_sub(px).wrapping_sub(nx),
                bg,
            );
        }
    }

    /// grid_view_delete_cells.
    pub fn view_delete_cells(&mut self, px: u32, py: u32, nx: u32, bg: i32) {
        let py = self.view_y(py);
        let sx = self.sx;
        self.move_cells(
            px,
            px.wrapping_add(nx),
            py,
            sx.wrapping_sub(px).wrapping_sub(nx),
            bg,
        );
        self.clear(sx.wrapping_sub(nx), py, nx, 1, bg);
    }

    /// grid_view_string_cells.
    pub fn view_string_cells(&self, px: u32, py: u32, nx: u32) -> String {
        self.string_cells(px, self.view_y(py), nx, &mut None, 0, None)
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::screen::utf8::Utf8Data;

    fn row(gd: &mut Grid, y: u32, s: &str) {
        for (x, b) in s.bytes().enumerate() {
            let mut gc = crate::screen::grid::DEFAULT_CELL;
            gc.data = Utf8Data::one(b);
            gd.view_set_cell(x as u32, y, &gc);
        }
    }

    fn rows(gd: &Grid) -> Vec<String> {
        (0..gd.sy)
            .map(|y| gd.view_string_cells(0, y, gd.sx).trim_end().to_string())
            .collect()
    }

    #[test]
    fn lines_insert_delete_scroll() {
        let mut gd = Grid::new(4, 4, 0);
        for (y, s) in ["a", "b", "c", "d"].iter().enumerate() {
            row(&mut gd, y as u32, s);
        }
        gd.view_insert_lines(1, 1, 8);
        assert_eq!(rows(&gd), ["a", "", "b", "c"]);
        gd.view_delete_lines(0, 2, 8);
        assert_eq!(rows(&gd), ["b", "c", "", ""]);
        gd.view_scroll_region_down(0, 1, 8);
        assert_eq!(rows(&gd), ["", "b", "", ""]);
        gd.view_scroll_region_up(0, 3, 8);
        assert_eq!(rows(&gd), ["b", "", "", ""]);
    }

    #[test]
    fn region_insert_delete() {
        let mut gd = Grid::new(4, 4, 0);
        for (y, s) in ["a", "b", "c", "d"].iter().enumerate() {
            row(&mut gd, y as u32, s);
        }
        gd.view_insert_lines_region(2, 0, 1, 8);
        assert_eq!(rows(&gd), ["", "a", "b", "d"]);
        gd.view_delete_lines_region(2, 0, 2, 8);
        assert_eq!(rows(&gd), ["b", "", "", "d"]);
    }

    #[test]
    fn cells_and_history() {
        let mut gd = Grid::new(5, 2, 10);
        row(&mut gd, 0, "abcde");
        gd.view_insert_cells(1, 0, 2, 8);
        assert_eq!(gd.view_string_cells(0, 0, 5), "a  bc");
        gd.view_delete_cells(0, 0, 3, 8);
        assert_eq!(gd.view_string_cells(0, 0, 5).trim_end(), "bc");
        gd.view_clear_history(8);
        assert_eq!(gd.hsize, 1);
        assert_eq!(rows(&gd), ["", ""]);
        row(&mut gd, 1, "z");
        gd.view_scroll_region_up(0, 1, 8);
        assert_eq!(gd.hsize, 2);
        assert_eq!(rows(&gd), ["z", ""]);
    }
}
