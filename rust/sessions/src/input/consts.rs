//! The screen's numbers input.c reads and writes (draw.h, tmux.h): mode bits, cell attributes
//! and flags, line flags, colour flags, cursor styles. They are S1's (the screen's); they stay
//! here only until sessions::screen exports them, then this file goes and input uses those.

pub const MODE_CURSOR: u32 = 0x1;
pub const MODE_INSERT: u32 = 0x2;
pub const MODE_KCURSOR: u32 = 0x4;
pub const MODE_KKEYPAD: u32 = 0x8;
pub const MODE_WRAP: u32 = 0x10;
pub const MODE_MOUSE_STANDARD: u32 = 0x20;
pub const MODE_MOUSE_BUTTON: u32 = 0x40;
pub const MODE_CURSOR_BLINKING: u32 = 0x80;
pub const MODE_MOUSE_UTF8: u32 = 0x100;
pub const MODE_MOUSE_SGR: u32 = 0x200;
pub const MODE_BRACKETPASTE: u32 = 0x400;
pub const MODE_FOCUSON: u32 = 0x800;
pub const MODE_MOUSE_ALL: u32 = 0x1000;
pub const MODE_ORIGIN: u32 = 0x2000;
pub const MODE_CRLF: u32 = 0x4000;
pub const MODE_KEYS_EXTENDED: u32 = 0x8000;
pub const MODE_CURSOR_VERY_VISIBLE: u32 = 0x10000;
pub const MODE_CURSOR_BLINKING_SET: u32 = 0x20000;
pub const MODE_KEYS_EXTENDED_2: u32 = 0x40000;
pub const MODE_THEME_UPDATES: u32 = 0x80000;
pub const MODE_SYNC: u32 = 0x100000;

pub const ALL_MOUSE_MODES: u32 = MODE_MOUSE_STANDARD | MODE_MOUSE_BUTTON | MODE_MOUSE_ALL;
pub const MOTION_MOUSE_MODES: u32 = MODE_MOUSE_BUTTON | MODE_MOUSE_ALL;
pub const EXTENDED_KEY_MODES: u32 = MODE_KEYS_EXTENDED | MODE_KEYS_EXTENDED_2;

pub const COLOUR_FLAG_256: i32 = 0x0100_0000;
pub const COLOUR_FLAG_RGB: i32 = 0x0200_0000;

pub const GRID_ATTR_BRIGHT: u16 = 0x1;
pub const GRID_ATTR_DIM: u16 = 0x2;
pub const GRID_ATTR_UNDERSCORE: u16 = 0x4;
pub const GRID_ATTR_BLINK: u16 = 0x8;
pub const GRID_ATTR_REVERSE: u16 = 0x10;
pub const GRID_ATTR_HIDDEN: u16 = 0x20;
pub const GRID_ATTR_ITALICS: u16 = 0x40;
pub const GRID_ATTR_CHARSET: u16 = 0x80;
pub const GRID_ATTR_STRIKETHROUGH: u16 = 0x100;
pub const GRID_ATTR_UNDERSCORE_2: u16 = 0x200;
pub const GRID_ATTR_UNDERSCORE_3: u16 = 0x400;
pub const GRID_ATTR_UNDERSCORE_4: u16 = 0x800;
pub const GRID_ATTR_UNDERSCORE_5: u16 = 0x1000;
pub const GRID_ATTR_OVERLINE: u16 = 0x2000;
pub const GRID_ATTR_ALL_UNDERSCORE: u16 = GRID_ATTR_UNDERSCORE
    | GRID_ATTR_UNDERSCORE_2
    | GRID_ATTR_UNDERSCORE_3
    | GRID_ATTR_UNDERSCORE_4
    | GRID_ATTR_UNDERSCORE_5;

pub const GRID_LINE_START_PROMPT: u32 = 0x8;
pub const GRID_LINE_START_OUTPUT: u32 = 0x10;
pub const GRID_LINE_DOUBLE_WIDTH: u32 = 0x20;
pub const GRID_LINE_DOUBLE_TOP: u32 = 0x40;
pub const GRID_LINE_DOUBLE_BOTTOM: u32 = 0x80;

/// SCREEN_CURSOR_*: the cursor style a program set (DECSCUSR).
pub const SCREEN_CURSOR_DEFAULT: i32 = 0;
pub const SCREEN_CURSOR_BLOCK: i32 = 1;
pub const SCREEN_CURSOR_UNDERLINE: i32 = 2;
pub const SCREEN_CURSOR_BAR: i32 = 3;

/// SIXEL_COLOUR_REGISTERS (image-sixel.c), answered to XTSMGRAPHICS.
pub const SIXEL_COLOUR_REGISTERS: u32 = 1024;

/// grid_default_cell: a space, width 1, default colours.
pub const DEFAULT_CELL: crate::screen::Cell = crate::screen::Cell {
    data: b' ' as u32,
    width: 1,
    attr: 0,
    flags: 0,
    fg: 8,
    bg: 8,
    us: 8,
    link: 0,
};

/// colour_join_rgb.
pub fn colour_join_rgb(r: u8, g: u8, b: u8) -> i32 {
    ((r as i32) << 16) | ((g as i32) << 8) | (b as i32) | COLOUR_FLAG_RGB
}

/// colour_split_rgb.
pub fn colour_split_rgb(c: i32) -> (u8, u8, u8) {
    (((c >> 16) & 0xff) as u8, ((c >> 8) & 0xff) as u8, (c & 0xff) as u8)
}
