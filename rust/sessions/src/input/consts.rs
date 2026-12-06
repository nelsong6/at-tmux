//! The screen's numbers input.c reads and writes that sessions::screen doesn't export yet
//! (draw.h): mode bits, cursor styles, sixel's colour registers. They go when S1's screen has
//! them; the cell attributes, flags, line flags and colours are screen's own.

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

/// SCREEN_CURSOR_*: the cursor style a program set (DECSCUSR).
pub const SCREEN_CURSOR_DEFAULT: i32 = 0;
pub const SCREEN_CURSOR_BLOCK: i32 = 1;
pub const SCREEN_CURSOR_UNDERLINE: i32 = 2;
pub const SCREEN_CURSOR_BAR: i32 = 3;

/// SIXEL_COLOUR_REGISTERS (image-sixel.c), answered to XTSMGRAPHICS.
pub const SIXEL_COLOUR_REGISTERS: u32 = 1024;
