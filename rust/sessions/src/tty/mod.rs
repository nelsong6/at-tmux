//! Every client's terminal model (S9): tty.c, tty-keys.c, tty-term.c, tty-features.c,
//! tty-acs.c, tty-draw.c.
//!
//! A [`Tty`] is what the core knows of one client's terminal: size, cursor, scroll region,
//! margins, pen, modes, the terminal's description ([`term::Term`]) and what it answered. The
//! screen-write layer (S1) draws through [`write`], which works out each client's moves; a
//! client with a [`DrawBackend`] (the window's cells, R3) is handed those moves, and one
//! without is the escape-code terminal, the laptop mirror's `ordos -T sixel ... session new
//! -A` over SSH, written here as bytes. Keys and replies the terminal sends are read by the
//! key reader (tty-keys.c).

use crate::draw::{CursorStyle, DrawBackend};
use crate::ids::{ClientId, ImageId, PaneId};
use crate::screen::Cell;

pub mod acs;
pub mod features;
pub mod term;

/// TTY_* flags.
pub mod flags {
    pub const NOCURSOR: i32 = 0x1;
    pub const FREEZE: i32 = 0x2;
    pub const TIMER: i32 = 0x4;
    pub const NOBLOCK: i32 = 0x8;
    pub const STARTED: i32 = 0x10;
    pub const OPENED: i32 = 0x20;
    pub const OSC52QUERY: i32 = 0x40;
    pub const BLOCK: i32 = 0x80;
    pub const HAVEDA: i32 = 0x100;
    pub const HAVEXDA: i32 = 0x200;
    pub const SYNCING: i32 = 0x400;
    pub const HAVEDA2: i32 = 0x800;
    pub const WINSIZEQUERY: i32 = 0x1000;
    pub const WAITFG: i32 = 0x2000;
    pub const WAITBG: i32 = 0x4000;
    pub const LINESIZED: i32 = 0x8000;
    pub const INHERITED: i32 = 0x10000;
    pub const EXTKEYS: i32 = 0x20000;
    pub const CELLWAIT: i32 = 0x40000;
    pub const THEMEASKED: i32 = 0x80000;
    /// A window: cells, not escape codes (the client has a backend).
    pub const CELLS: i32 = 0x100000;
    pub const ALL_REQUEST_FLAGS: i32 = HAVEDA | HAVEDA2 | HAVEXDA;
}

/// A client's terminal (struct tty). The timers are the reactor's, by `Source::Timer` of the
/// tty's kinds; the input and output buffers are plain bytes.
pub struct Tty {
    pub client: ClientId,
    /// A piece's drawing (draw.h), or none: escape codes.
    pub backend: Option<Box<dyn DrawBackend>>,
    /// When the requests were last sent (seconds), and the last query or reply (get_timer, ms).
    pub last_requests: i64,
    pub last_exchange: u64,

    pub sx: u32,
    pub sy: u32,
    /// Cell size in pixels.
    pub xpixel: u32,
    pub ypixel: u32,

    pub cx: u32,
    pub cy: u32,
    pub cstyle: CursorStyle,
    pub ccolour: i32,

    /// The drawing area is bigger than the terminal (oflag), and its offset and size.
    pub oflag: bool,
    pub oox: u32,
    pub ooy: u32,
    pub osx: u32,
    pub osy: u32,

    pub mode: i32,
    pub fg: i32,
    pub bg: i32,

    pub rlower: u32,
    pub rupper: u32,
    pub rleft: u32,
    pub rright: u32,

    /// What the terminal sent, not yet read as keys or replies.
    pub input: Vec<u8>,
    /// What is waiting to be written to it.
    pub output: Vec<u8>,
    /// Bytes dropped while it couldn't keep up.
    pub discarded: usize,

    /// The pen the terminal has, and the last one asked for.
    pub cell: Cell,
    pub last_cell: Cell,

    /// Line size (grid line flags' SIZE bits) of each terminal row, once one is used.
    pub line_sizes: Vec<i32>,

    /// [`flags`].
    pub flags: i32,
    pub term: Option<term::Term>,

    pub mouse_last_x: u32,
    pub mouse_last_y: u32,
    pub mouse_last_b: u32,
    pub mouse_drag_flag: i32,
    pub mouse_scrolling_flag: bool,
    pub mouse_slider_mpos: i32,
    pub mouse_drag_update: Option<MouseDragFn>,
    pub mouse_drag_release: Option<MouseDragFn>,

    /// The ms the key timer was started with.
    pub key_delay: u32,
}

/// A drag's update or release (tty->mouse_drag_update, mouse_drag_release).
pub type MouseDragFn = fn(&mut crate::Core, ClientId, &crate::keys::Mouse);

impl Tty {
    /// Calls the client's backend, if it has one, with the terminal model filled from this tty
    /// and what the backend changed read back (draw.h's draw_terminal_* facts): the cursor,
    /// started, blocked, inherited, cells discarded. S9's tty functions draw through it.
    pub fn with_backend<R>(
        &mut self,
        f: impl FnOnce(&mut dyn DrawBackend, &mut crate::draw::DrawTerminal) -> R,
    ) -> Option<R> {
        let mut backend = self.backend.take()?;
        let mut dt = crate::draw::DrawTerminal {
            sx: self.sx,
            sy: self.sy,
            xpixel: self.xpixel,
            ypixel: self.ypixel,
            cx: self.cx,
            cy: self.cy,
            rupper: self.rupper,
            rlower: self.rlower,
            rleft: self.rleft,
            rright: self.rright,
            mode: self.mode,
            cstyle: self.cstyle,
            ccolour: self.ccolour,
            started: self.flags & flags::STARTED != 0,
            blocked: self.flags & flags::BLOCK != 0,
            inherited: self.flags & flags::INHERITED != 0,
            ..Default::default()
        };
        let result = f(backend.as_mut(), &mut dt);
        self.cx = dt.cx;
        self.cy = dt.cy;
        self.discarded += dt.discarding as usize;
        if dt.blocked {
            self.flags |= flags::BLOCK;
        }
        if !dt.inherited {
            self.flags &= !flags::INHERITED;
        }
        self.backend = Some(backend);
        Some(result)
    }

    /// A closed terminal for a client (tty_init's state before tty_open).
    pub fn new(client: ClientId) -> Self {
        // tty_init's state: zeroed, the default cursor, no cursor colour, default colours.
        // (The terminal's own settings, tcgetattr, are tty_open's, S9's.)
        Tty {
            client,
            backend: None,
            last_requests: 0,
            last_exchange: 0,
            sx: 0,
            sy: 0,
            xpixel: 0,
            ypixel: 0,
            cx: 0,
            cy: 0,
            cstyle: CursorStyle::Default,
            ccolour: -1,
            oflag: false,
            oox: 0,
            ooy: 0,
            osx: 0,
            osy: 0,
            mode: 0,
            fg: -1,
            bg: -1,
            rlower: 0,
            rupper: 0,
            rleft: 0,
            rright: 0,
            input: Vec::new(),
            output: Vec::new(),
            discarded: 0,
            cell: Cell::default(),
            last_cell: Cell::default(),
            line_sizes: Vec::new(),
            flags: 0,
            term: None,
            mouse_last_x: 0,
            mouse_last_y: 0,
            mouse_last_b: 0,
            mouse_drag_flag: 0,
            mouse_scrolling_flag: false,
            mouse_slider_mpos: 0,
            mouse_drag_update: None,
            mouse_drag_release: None,
            key_delay: 0,
        }
    }
}

/// What screen-write asks every client's terminal to do (the tty_cmd_* functions).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum TtyCmd {
    AlignmentTest,
    Cell,
    Cells,
    ClearEndOfLine,
    ClearEndOfScreen,
    ClearLine,
    ClearScreen,
    ClearStartOfLine,
    ClearStartOfScreen,
    DeleteCharacter,
    ClearCharacter,
    DeleteLine,
    InsertCharacter,
    InsertLine,
    Linefeed,
    ScrollUp,
    ScrollDown,
    ReverseIndex,
    SetSelection,
    RawString,
    SixelImage,
    SyncStart,
}

/// Whose screen a command applies to (tty_ctx's `s` and `arg`): a pane's, or a client's
/// overlay (a popup, S8b).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum CtxTarget {
    None,
    Pane(PaneId),
    Overlay(ClientId),
}

/// What a command carries beside its cell (tty_ctx's ptr, ptr2 and num): the bytes of
/// `Cells` and `RawString`, a selection's flags and data, a sixel image.
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub enum CtxData {
    #[default]
    None,
    Bytes(Vec<u8>),
    Selection {
        flags: String,
        data: Vec<u8>,
    },
    Image(ImageId),
}

/// For each client: draw for it (1), not for it (0), or stop and redraw instead (-1)
/// (tty_ctx_set_client_cb). It fills the offsets of `ctx` for that client.
pub type SetClientFn = fn(&mut crate::Core, &mut TtyCtx, ClientId) -> i32;
/// Redraw what the command was for instead (tty_ctx_redraw_cb).
pub type RedrawFn = fn(&mut crate::Core, &TtyCtx);

/// A command's context (struct tty_ctx), built by screen-write.
#[derive(Clone, Debug)]
pub struct TtyCtx {
    pub target: CtxTarget,
    pub redraw: Option<RedrawFn>,
    pub set_client: Option<SetClientFn>,

    pub cell: Cell,
    pub wrapped: bool,

    pub num: u32,
    pub data: CtxData,

    /// Sent even when the pane is not visible (a passthrough with allow-passthrough "all").
    pub allow_invisible_panes: bool,

    /// Cursor and region before the screen was updated: where the command applies.
    pub ocx: u32,
    pub ocy: u32,
    pub orupper: u32,
    pub orlower: u32,

    /// The target region's (usually the pane's) offset and size.
    pub xoff: u32,
    pub yoff: u32,
    pub rxoff: u32,
    pub ryoff: u32,
    pub sx: u32,
    pub sy: u32,

    /// The background colour clearing uses.
    pub bg: u32,

    /// The default colours, and the palette (the target's).
    pub defaults: Cell,

    /// The containing region (usually the tab) is bigger than the terminal, and its offset and
    /// size.
    pub bigger: bool,
    pub wox: u32,
    pub woy: u32,
    pub wsx: u32,
    pub wsy: u32,
}

/// Runs a command on every client its context's callback draws for (tty_write).
pub fn write(core: &mut crate::Core, cmd: TtyCmd, ctx: &mut TtyCtx) {
    todo!("S9: tty_write and tty_cmd_*")
}
