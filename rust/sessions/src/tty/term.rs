//! A terminal's description (tty-term.c): its capabilities by [`TermCode`], from the built-in
//! terminfo or the window's own, with features and overrides applied.

use crate::draw::TermCode;

/// TERM_* flags.
pub mod flags {
    pub const COLOURS256: i32 = 0x1;
    pub const NOAM: i32 = 0x2;
    pub const DECSLRM: i32 = 0x4;
    pub const DECFRA: i32 = 0x8;
    pub const RGBCOLOURS: i32 = 0x10;
    pub const VT100LIKE: i32 = 0x20;
    pub const SIXEL: i32 = 0x40;
}

/// One capability's value (struct tty_code).
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub enum Code {
    #[default]
    None,
    String(String),
    Number(i32),
    Flag(bool),
}

/// A terminal's description (struct tty_term).
#[derive(Clone, Debug)]
pub struct Term {
    pub name: String,
    /// The features applied (tty-features.c's bits).
    pub features: i32,
    /// The ACS character each line-drawing key maps to, 0 where none.
    pub acs: [u8; 256],
    /// Indexed by [`TermCode`].
    pub codes: Vec<Code>,
    /// [`flags`].
    pub flags: i32,
}
