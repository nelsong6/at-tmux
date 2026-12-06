//! A client's drawing backend (draw.h, interfaces.md 3.5): the core's terminal code calls it
//! where it would write bytes. The escape-code terminal (tty) is one, the window link's cells
//! another.

pub trait DrawBackend {
    fn start(&mut self);
    fn stop(&mut self);
    fn flush(&mut self);
    fn put(&mut self, x: u32, y: u32, cells: &[crate::screen::Cell]);
    fn clear(&mut self, x: u32, y: u32, nx: u32, ny: u32, bg: i32);
    fn scroll(&mut self, upper: u32, lower: u32, n: i32);
    fn cursor(&mut self, x: u32, y: u32, visible: bool);
    fn title(&mut self, title: &str);
    fn mouse_mode(&mut self, mode: u32);
}
