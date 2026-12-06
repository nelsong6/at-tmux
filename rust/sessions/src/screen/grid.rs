//! The grid (grid.c): lines of cells with history, the extended-cell table, reflow.

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct Cell {
    /// The character, or a combined sequence's index in the extended table.
    pub data: u32,
    pub width: u8,
    pub attr: u16,
    pub flags: u8,
    pub fg: i32,
    pub bg: i32,
    pub us: i32,
    pub link: u32,
}

#[derive(Default, Clone)]
pub struct Line {
    pub cells: Vec<Cell>,
    pub flags: u8,
}

#[derive(Default, Clone)]
pub struct Grid {
    pub sx: u32,
    pub sy: u32,
    pub hsize: u32,
    pub hlimit: u32,
    pub lines: Vec<Line>,
}
