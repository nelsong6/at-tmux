//! How a client's screen is drawn (draw.h, interfaces.md 3.5).
//!
//! The core composes every client's screen through its terminal model ([`crate::tty::Tty`],
//! tty.c): cursor, scroll region, margins, pen and modes are worked out there for every
//! client, the window's included. Where the model would write escape codes, a client given a
//! [`DrawBackend`] (the window link's cells, R3) is handed the same operation instead, with the
//! model ([`DrawTerminal`]) it may read and, where draw.h lets it, move. A client with no
//! backend is the escape-code terminal (the mirror), written by tty.c itself.

/// The core's terminal model of one client, as a backend may read it (struct draw_terminal).
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct DrawTerminal {
    /// Size.
    pub sx: u32,
    pub sy: u32,
    /// Cell size in pixels, 0 if unknown.
    pub xpixel: u32,
    pub ypixel: u32,
    /// Cursor.
    pub cx: u32,
    pub cy: u32,
    /// Scroll region.
    pub rupper: u32,
    pub rlower: u32,
    /// Margins.
    pub rleft: u32,
    pub rright: u32,
    /// The core's [`mode`] bits.
    pub mode: i32,
    /// Cursor style.
    pub cstyle: CursorStyle,
    /// Cursor colour, -1 default.
    pub ccolour: i32,
    /// Left and right margins kept.
    pub margins: bool,
    /// Facts the core fills before each call and reads back after (draw.h's
    /// draw_terminal_* calls): started (TTY_STARTED), blocked (TTY_BLOCK, a backend may set it),
    /// bytes still unsent on the connection, inherited (TTY_INHERITED; a backend clearing it has
    /// taken it), cells discarded (the core adds them to tty.discarded) and a block asked for
    /// (cells, microseconds).
    pub started: bool,
    pub blocked: bool,
    pub queued: usize,
    pub inherited: bool,
    pub discarding: u32,
    pub block: Option<(usize, u32)>,
}

/// A cell's look: attributes and colours as the core keeps them (struct draw_pen).
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct DrawPen<'a> {
    pub attr: u16,
    pub fg: i32,
    pub bg: i32,
    pub us: i32,
    /// A hyperlink's URI and ID, or none.
    pub link_uri: Option<&'a str>,
    pub link_id: Option<&'a str>,
}

/// A client's drawing other than escape codes (struct draw_backend). Each method is draw.h's,
/// the client implied by the object; free is Drop.
/// Why a backend's client leaves (the window's exit message).
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum Leaving {
    ServerEnded,
    Replaced,
    Detached(Option<String>),
    SessionEnded(Option<String>),
}

pub trait DrawBackend {
    fn name(&self) -> &'static str;
    fn start(&mut self, dt: &mut DrawTerminal);
    fn stop(&mut self, dt: &mut DrawTerminal);
    /// A terminal code the core would send. This, put, putn and control may move the cursor in
    /// the model they are handed (cx, cy): the core keeps where they leave it.
    #[allow(clippy::too_many_arguments)]
    fn code(
        &mut self,
        dt: &mut DrawTerminal,
        code: TermCode,
        a: i32,
        b: i32,
        c: i32,
        s1: Option<&str>,
        s2: Option<&str>,
    );
    /// One character of `width` cells.
    fn put(&mut self, dt: &mut DrawTerminal, data: &[u8], width: u32);
    /// Bytes making `width` cells.
    fn putn(&mut self, dt: &mut DrawTerminal, data: &[u8], width: u32);
    fn control(&mut self, dt: &mut DrawTerminal, ch: u8);
    fn clear(&mut self, dt: &mut DrawTerminal, px: u32, py: u32, nx: u32, ny: u32);
    /// A row's size (grid line flags' SIZE bits).
    fn line_size(&mut self, dt: &mut DrawTerminal, py: u32, size: i32);
    fn attributes(&mut self, dt: &mut DrawTerminal, pen: &DrawPen<'_>);
    fn discard(&mut self, dt: &mut DrawTerminal);
    fn flush(&mut self, dt: &mut DrawTerminal);
    fn title(&mut self, dt: &mut DrawTerminal, title: &str);
    fn path(&mut self, dt: &mut DrawTerminal, path: &str);
    fn mouse_mode(&mut self, dt: &mut DrawTerminal, mode: i32);
    fn bell(&mut self, dt: &mut DrawTerminal);
    fn raise(&mut self, dt: &mut DrawTerminal);
    fn selection(&mut self, dt: &mut DrawTerminal, flags: &str, data: &[u8]);
    fn set_colours(&mut self, dt: &mut DrawTerminal, fg: i32, bg: i32, palette: &[u32]);
    /// A palette entry as the client knows it, -1 if it doesn't.
    fn palette(&mut self, dt: &mut DrawTerminal, idx: u32) -> i32;
    fn exit(&mut self, dt: &mut DrawTerminal, leaving: Leaving);
    /// Frames for the client's connection, in order, which the core sends and hands to the
    /// output taps after every call.
    fn outgoing(&mut self) -> Vec<Vec<u8>>;
    /// The backend as itself (tty_cells_find: the link reaching its own by client).
    fn as_any_mut(&mut self) -> &mut dyn std::any::Any;
}

/// A picture a pane placed, as the in-band dialect delivers it (draw.h's struct draw_picture).
#[derive(Clone, Debug, Default)]
pub struct DrawPicture {
    pub id: u32,
    pub at_id: u32,
    pub width: u32,
    pub height: u32,
    pub cols: u32,
    pub rows: u32,
    pub bpp: u32,
    pub pixels: Vec<u8>,
}

/// How a terminal reply is taken by the in-band dialect.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum DialectReply {
    /// Its first n bytes were the dialect's.
    Read(usize),
    NotMine,
    Partial,
}

/// The in-band dialect a piece adds to the escape-code terminal (terminal_dialect_register:
/// the window link's at-protocol for terminal clients), which tty.c calls.
pub struct TerminalDialect {
    pub hello: fn(&mut crate::Core, crate::ids::ClientId),
    pub reply: fn(&mut crate::Core, crate::ids::ClientId, &[u8]) -> DialectReply,
    pub reset: fn(&mut crate::Core, crate::ids::ClientId),
    pub speaks: fn(&crate::Core, crate::ids::ClientId) -> bool,
    #[allow(clippy::type_complexity)]
    pub place:
        fn(&mut crate::Core, crate::ids::ClientId, &DrawPicture, u32, u32, u32, u32, u32, u32),
    pub drop: fn(&mut crate::Core, u32),
}

/// Cursor style (enum screen_cursor_style).
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, Hash)]
pub enum CursorStyle {
    #[default]
    Default,
    Block,
    Underline,
    Bar,
}

/// Modes (MODE_*), the core's own values.
pub mod mode {
    pub const CURSOR: i32 = 0x1;
    pub const INSERT: i32 = 0x2;
    pub const KCURSOR: i32 = 0x4;
    pub const KKEYPAD: i32 = 0x8;
    pub const WRAP: i32 = 0x10;
    pub const MOUSE_STANDARD: i32 = 0x20;
    pub const MOUSE_BUTTON: i32 = 0x40;
    pub const CURSOR_BLINKING: i32 = 0x80;
    pub const MOUSE_UTF8: i32 = 0x100;
    pub const MOUSE_SGR: i32 = 0x200;
    pub const BRACKETPASTE: i32 = 0x400;
    pub const FOCUSON: i32 = 0x800;
    pub const MOUSE_ALL: i32 = 0x1000;
    pub const ORIGIN: i32 = 0x2000;
    pub const CRLF: i32 = 0x4000;
    pub const KEYS_EXTENDED: i32 = 0x8000;
    pub const CURSOR_VERY_VISIBLE: i32 = 0x10000;
    pub const CURSOR_BLINKING_SET: i32 = 0x20000;
    pub const KEYS_EXTENDED_2: i32 = 0x40000;
    pub const THEME_UPDATES: i32 = 0x80000;
    pub const SYNC: i32 = 0x100000;

    pub const ALL_MODES: i32 = 0xffffff;
    pub const ALL_MOUSE_MODES: i32 = MOUSE_STANDARD | MOUSE_BUTTON | MOUSE_ALL;
    pub const MOTION_MOUSE_MODES: i32 = MOUSE_BUTTON | MOUSE_ALL;
    pub const CURSOR_MODES: i32 = CURSOR | CURSOR_BLINKING | CURSOR_VERY_VISIBLE;
    pub const EXTENDED_KEY_MODES: i32 = KEYS_EXTENDED | KEYS_EXTENDED_2;
}

/// Termcap codes (enum tty_code_code), in the C's order: a backend is handed one, and
/// `tty::term` keeps each one's name and type.
#[derive(Clone, Copy, Debug, PartialEq, Eq, PartialOrd, Ord, Hash)]
#[repr(u16)]
pub enum TermCode {
    Acsc,
    Am,
    Ax,
    Bce,
    Bel,
    Bidi,
    Blink,
    Bold,
    Civis,
    Clear,
    Clmg,
    Cmg,
    Cnorm,
    Colors,
    Cr,
    Cs,
    Csr,
    Cub,
    Cub1,
    Cud,
    Cud1,
    Cuf,
    Cuf1,
    Cup,
    Cuu,
    Cuu1,
    Cvvis,
    Dch,
    Dch1,
    Dim,
    Dl,
    Dl1,
    Dsbp,
    Dseks,
    Dsfcs,
    Dsmg,
    E3,
    Ech,
    Ed,
    El,
    El1,
    Enacs,
    Enbp,
    Eneks,
    Enfcs,
    Enmg,
    Fsl,
    Hls,
    Home,
    Hpa,
    Ich,
    Ich1,
    Il,
    Il1,
    Indn,
    Invis,
    Kcbt,
    Kcub1,
    Kcud1,
    Kcuf1,
    Kcuu1,
    Kdc2,
    Kdc3,
    Kdc4,
    Kdc5,
    Kdc6,
    Kdc7,
    Kdch1,
    Kdn2,
    Kdn3,
    Kdn4,
    Kdn5,
    Kdn6,
    Kdn7,
    Kend,
    Kend2,
    Kend3,
    Kend4,
    Kend5,
    Kend6,
    Kend7,
    Kf1,
    Kf10,
    Kf11,
    Kf12,
    Kf13,
    Kf14,
    Kf15,
    Kf16,
    Kf17,
    Kf18,
    Kf19,
    Kf2,
    Kf20,
    Kf21,
    Kf22,
    Kf23,
    Kf24,
    Kf25,
    Kf26,
    Kf27,
    Kf28,
    Kf29,
    Kf3,
    Kf30,
    Kf31,
    Kf32,
    Kf33,
    Kf34,
    Kf35,
    Kf36,
    Kf37,
    Kf38,
    Kf39,
    Kf4,
    Kf40,
    Kf41,
    Kf42,
    Kf43,
    Kf44,
    Kf45,
    Kf46,
    Kf47,
    Kf48,
    Kf49,
    Kf5,
    Kf50,
    Kf51,
    Kf52,
    Kf53,
    Kf54,
    Kf55,
    Kf56,
    Kf57,
    Kf58,
    Kf59,
    Kf6,
    Kf60,
    Kf61,
    Kf62,
    Kf63,
    Kf7,
    Kf8,
    Kf9,
    Khom2,
    Khom3,
    Khom4,
    Khom5,
    Khom6,
    Khom7,
    Khome,
    Kic2,
    Kic3,
    Kic4,
    Kic5,
    Kic6,
    Kic7,
    Kich1,
    Kind,
    Klft2,
    Klft3,
    Klft4,
    Klft5,
    Klft6,
    Klft7,
    Kmous,
    Knp,
    Knxt2,
    Knxt3,
    Knxt4,
    Knxt5,
    Knxt6,
    Knxt7,
    Kpp,
    Kprv2,
    Kprv3,
    Kprv4,
    Kprv5,
    Kprv6,
    Kprv7,
    Kri,
    Krit2,
    Krit3,
    Krit4,
    Krit5,
    Krit6,
    Krit7,
    Kup2,
    Kup3,
    Kup4,
    Kup5,
    Kup6,
    Kup7,
    Ms,
    Nobr,
    Ol,
    Op,
    Rect,
    Rev,
    Rgb,
    Ri,
    Rin,
    Rmacs,
    Rmcup,
    Rmkx,
    Se,
    Setab,
    Setaf,
    Setal,
    Setrgbb,
    Setrgbf,
    Setulc,
    Setulc1,
    Sgr0,
    Sitm,
    Smacs,
    Smcup,
    Smkx,
    Smol,
    Smso,
    Smul,
    Smulx,
    Smxx,
    Sxl,
    Ss,
    Swd,
    Sync,
    Tc,
    Tsl,
    U8,
    Vpa,
    Xt,
}

impl TermCode {
    /// How many there are (tty_term_ncodes).
    pub const COUNT: usize = 232;

    /// The code at `index` in the C's order.
    pub fn from_index(index: usize) -> Option<TermCode> {
        TermCode::ALL.get(index).copied()
    }

    pub const ALL: [TermCode; TermCode::COUNT] = [
        TermCode::Acsc,
        TermCode::Am,
        TermCode::Ax,
        TermCode::Bce,
        TermCode::Bel,
        TermCode::Bidi,
        TermCode::Blink,
        TermCode::Bold,
        TermCode::Civis,
        TermCode::Clear,
        TermCode::Clmg,
        TermCode::Cmg,
        TermCode::Cnorm,
        TermCode::Colors,
        TermCode::Cr,
        TermCode::Cs,
        TermCode::Csr,
        TermCode::Cub,
        TermCode::Cub1,
        TermCode::Cud,
        TermCode::Cud1,
        TermCode::Cuf,
        TermCode::Cuf1,
        TermCode::Cup,
        TermCode::Cuu,
        TermCode::Cuu1,
        TermCode::Cvvis,
        TermCode::Dch,
        TermCode::Dch1,
        TermCode::Dim,
        TermCode::Dl,
        TermCode::Dl1,
        TermCode::Dsbp,
        TermCode::Dseks,
        TermCode::Dsfcs,
        TermCode::Dsmg,
        TermCode::E3,
        TermCode::Ech,
        TermCode::Ed,
        TermCode::El,
        TermCode::El1,
        TermCode::Enacs,
        TermCode::Enbp,
        TermCode::Eneks,
        TermCode::Enfcs,
        TermCode::Enmg,
        TermCode::Fsl,
        TermCode::Hls,
        TermCode::Home,
        TermCode::Hpa,
        TermCode::Ich,
        TermCode::Ich1,
        TermCode::Il,
        TermCode::Il1,
        TermCode::Indn,
        TermCode::Invis,
        TermCode::Kcbt,
        TermCode::Kcub1,
        TermCode::Kcud1,
        TermCode::Kcuf1,
        TermCode::Kcuu1,
        TermCode::Kdc2,
        TermCode::Kdc3,
        TermCode::Kdc4,
        TermCode::Kdc5,
        TermCode::Kdc6,
        TermCode::Kdc7,
        TermCode::Kdch1,
        TermCode::Kdn2,
        TermCode::Kdn3,
        TermCode::Kdn4,
        TermCode::Kdn5,
        TermCode::Kdn6,
        TermCode::Kdn7,
        TermCode::Kend,
        TermCode::Kend2,
        TermCode::Kend3,
        TermCode::Kend4,
        TermCode::Kend5,
        TermCode::Kend6,
        TermCode::Kend7,
        TermCode::Kf1,
        TermCode::Kf10,
        TermCode::Kf11,
        TermCode::Kf12,
        TermCode::Kf13,
        TermCode::Kf14,
        TermCode::Kf15,
        TermCode::Kf16,
        TermCode::Kf17,
        TermCode::Kf18,
        TermCode::Kf19,
        TermCode::Kf2,
        TermCode::Kf20,
        TermCode::Kf21,
        TermCode::Kf22,
        TermCode::Kf23,
        TermCode::Kf24,
        TermCode::Kf25,
        TermCode::Kf26,
        TermCode::Kf27,
        TermCode::Kf28,
        TermCode::Kf29,
        TermCode::Kf3,
        TermCode::Kf30,
        TermCode::Kf31,
        TermCode::Kf32,
        TermCode::Kf33,
        TermCode::Kf34,
        TermCode::Kf35,
        TermCode::Kf36,
        TermCode::Kf37,
        TermCode::Kf38,
        TermCode::Kf39,
        TermCode::Kf4,
        TermCode::Kf40,
        TermCode::Kf41,
        TermCode::Kf42,
        TermCode::Kf43,
        TermCode::Kf44,
        TermCode::Kf45,
        TermCode::Kf46,
        TermCode::Kf47,
        TermCode::Kf48,
        TermCode::Kf49,
        TermCode::Kf5,
        TermCode::Kf50,
        TermCode::Kf51,
        TermCode::Kf52,
        TermCode::Kf53,
        TermCode::Kf54,
        TermCode::Kf55,
        TermCode::Kf56,
        TermCode::Kf57,
        TermCode::Kf58,
        TermCode::Kf59,
        TermCode::Kf6,
        TermCode::Kf60,
        TermCode::Kf61,
        TermCode::Kf62,
        TermCode::Kf63,
        TermCode::Kf7,
        TermCode::Kf8,
        TermCode::Kf9,
        TermCode::Khom2,
        TermCode::Khom3,
        TermCode::Khom4,
        TermCode::Khom5,
        TermCode::Khom6,
        TermCode::Khom7,
        TermCode::Khome,
        TermCode::Kic2,
        TermCode::Kic3,
        TermCode::Kic4,
        TermCode::Kic5,
        TermCode::Kic6,
        TermCode::Kic7,
        TermCode::Kich1,
        TermCode::Kind,
        TermCode::Klft2,
        TermCode::Klft3,
        TermCode::Klft4,
        TermCode::Klft5,
        TermCode::Klft6,
        TermCode::Klft7,
        TermCode::Kmous,
        TermCode::Knp,
        TermCode::Knxt2,
        TermCode::Knxt3,
        TermCode::Knxt4,
        TermCode::Knxt5,
        TermCode::Knxt6,
        TermCode::Knxt7,
        TermCode::Kpp,
        TermCode::Kprv2,
        TermCode::Kprv3,
        TermCode::Kprv4,
        TermCode::Kprv5,
        TermCode::Kprv6,
        TermCode::Kprv7,
        TermCode::Kri,
        TermCode::Krit2,
        TermCode::Krit3,
        TermCode::Krit4,
        TermCode::Krit5,
        TermCode::Krit6,
        TermCode::Krit7,
        TermCode::Kup2,
        TermCode::Kup3,
        TermCode::Kup4,
        TermCode::Kup5,
        TermCode::Kup6,
        TermCode::Kup7,
        TermCode::Ms,
        TermCode::Nobr,
        TermCode::Ol,
        TermCode::Op,
        TermCode::Rect,
        TermCode::Rev,
        TermCode::Rgb,
        TermCode::Ri,
        TermCode::Rin,
        TermCode::Rmacs,
        TermCode::Rmcup,
        TermCode::Rmkx,
        TermCode::Se,
        TermCode::Setab,
        TermCode::Setaf,
        TermCode::Setal,
        TermCode::Setrgbb,
        TermCode::Setrgbf,
        TermCode::Setulc,
        TermCode::Setulc1,
        TermCode::Sgr0,
        TermCode::Sitm,
        TermCode::Smacs,
        TermCode::Smcup,
        TermCode::Smkx,
        TermCode::Smol,
        TermCode::Smso,
        TermCode::Smul,
        TermCode::Smulx,
        TermCode::Smxx,
        TermCode::Sxl,
        TermCode::Ss,
        TermCode::Swd,
        TermCode::Sync,
        TermCode::Tc,
        TermCode::Tsl,
        TermCode::U8,
        TermCode::Vpa,
        TermCode::Xt,
    ];
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn codes_keep_the_cs_numbers() {
        for (i, code) in TermCode::ALL.iter().enumerate() {
            assert_eq!(*code as usize, i);
        }
        assert_eq!(TermCode::Acsc as usize, 0);
        assert_eq!(TermCode::Xt as usize, TermCode::COUNT - 1);
    }
}
