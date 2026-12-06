//! The screen (S1): grid.c, grid-view.c, grid-reader.c, screen.c, screen-write.c, utf8.c,
//! utf8-combined.c, colour.c, attributes.c, style.c, hyperlinks.c, image*.c. Widths from
//! uniseg where tmux took them from utf8proc or Windows' tables; identical cells are the bar
//! (what programs draw and what the window shows).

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
pub use style::Style;
pub use utf8::Utf8Data;

pub struct Screen {
    pub grid: Grid,
    pub saved_grid: Option<Grid>,
    pub cx: u32,
    pub cy: u32,
    pub title: String,
    pub path: String,
    pub mode: u32,
    pub rupper: u32,
    pub rlower: u32,
}

impl Screen {
    pub fn new(sx: u32, sy: u32, history: u32) -> Self {
        todo!("S1: screen_init")
    }
    pub fn resize(&mut self, sx: u32, sy: u32, reflow: bool) {
        todo!("S1: screen_resize")
    }
}
