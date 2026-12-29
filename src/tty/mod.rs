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
pub mod cmd;
mod draw_line;
pub mod features;
pub mod keys;
pub mod life;
pub mod out;
pub(crate) mod seams;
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
    pub line_sizes: Option<Vec<i32>>,

    /// [`flags`].
    pub flags: i32,
    pub term: Option<term::Term>,

    /// The key tree its keys are looked up in (tty-keys.c).
    pub key_tree: keys::KeyTree,
    /// The terminal's erase character, read as Backspace (tio.c_cc[VERASE]; 0 for none).
    pub verase: u8,
    /// What the terminal called itself in its XTVERSION reply (c->term_type).
    pub term_type: Option<String>,
    /// What was discarded for this client over its life (c->discarded, client_discarded).
    pub client_discarded: usize,
    /// The tab the client panned, and where to (c->pan_window, pan_ox, pan_oy).
    pub pan_tab: Option<crate::ids::TabId>,
    pub pan_ox: u32,
    pub pan_oy: u32,
    /// What was written to it over its life (c->written, client_written).
    pub written: usize,
    /// The ms the key timer was started with.
    pub key_delay: u32,
}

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
            line_sizes: None,
            flags: 0,
            term: None,
            key_tree: keys::KeyTree::default(),
            verase: 0x7f,
            term_type: None,
            client_discarded: 0,
            written: 0,
            pan_tab: None,
            pan_ox: 0,
            pan_oy: 0,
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
    cmd::write(core, cmd, ctx)
}

/// The timers a client's terminal owns, by their kind in Source::Timer (S9's range is
/// 0x70..0x7f); n is the client.
pub mod timers {
    /// The key timer: a partial sequence's wait (tty->key_timer).
    pub const KEY: u8 = 0x70;
    /// The start timer: what the terminal was asked at start has had its time (start_timer).
    pub const START: u8 = 0x71;
    /// The clipboard query's wait (clipboard_timer).
    pub const CLIPBOARD: u8 = 0x72;
    /// The block timer: output dropped while the terminal couldn't keep up (tty->timer).
    pub const BLOCK: u8 = 0x73;
}

/// How long after the last query or reply a terminal counts as answering (s).
pub const QUERY_TIMEOUT: u64 = 5;
/// The block timer's interval (us).
pub const BLOCK_INTERVAL: u32 = 100_000;

fn timer_id(c: ClientId, kind: u8) -> u64 {
    crate::ids::Source::Timer { kind, n: c.0 }.encode()
}

pub(crate) fn timer_add(core: &mut crate::Core, c: ClientId, kind: u8, after: std::time::Duration) {
    core.reactor.timer(timer_id(c, kind), after);
}

pub(crate) fn timer_del(core: &mut crate::Core, c: ClientId, kind: u8) {
    core.reactor.cancel_timer(timer_id(c, kind));
}

pub(crate) fn timer_pending(core: &crate::Core, c: ClientId, kind: u8) -> bool {
    core.reactor.timer_pending(timer_id(c, kind))
}

/// One of the terminal's timers fired (S6's loop calls this for kinds 0x70..0x7f).
pub fn timer(core: &mut crate::Core, kind: u8, n: u32) {
    let c = ClientId(n);
    match kind {
        timers::KEY => keys::timer(core, c),
        timers::START => start_timer(core, c),
        timers::CLIPBOARD => clipboard_timer(core, c),
        timers::BLOCK => block_timer(core, c),
        _ => {}
    }
}

/// A query went to the terminal, or a reply came from it (tty_exchanged). Over SSH to a
/// Windows PC a second copy of a reply can follow the first, in pieces or with its start lost
/// (TMUX-258), which the key reader watches for while the terminal is answering.
pub fn exchanged(tty: &mut Tty) {
    tty.last_exchange = ordos_platform::timer_ms().max(1);
}

/// Whether a query or a reply went either way in the last QUERY_TIMEOUT seconds
/// (tty_exchange_recent).
pub fn exchange_recent(tty: &Tty) -> bool {
    tty.last_exchange != 0
        && ordos_platform::timer_ms().saturating_sub(tty.last_exchange) < QUERY_TIMEOUT * 1000
}

/// Whether left and right margins are used: the terminal has DECSLRM and no row is double
/// size (tty_use_margin).
pub fn use_margin(tty: &Tty) -> bool {
    tty.term
        .as_ref()
        .is_some_and(|t| t.flags & term::flags::DECSLRM != 0)
        && tty.flags & flags::LINESIZED == 0
}

/// Sets the terminal's size (tty_set_size): its cells and a cell's pixels; each row's size is
/// forgotten until next drawn.
pub fn set_size(core: &mut crate::Core, c: ClientId, sx: u32, sy: u32, xpixel: u32, ypixel: u32) {
    let Some(cl) = core.clients.get_mut(&c) else {
        return;
    };
    let tty = &mut cl.tty;
    tty.sx = sx;
    tty.sy = sy;
    tty.xpixel = xpixel;
    tty.ypixel = ypixel;
    reset_line_sizes(tty);
}

/// Forgets the size of every row; the next full draw of each sets it (tty_reset_line_sizes).
fn reset_line_sizes(tty: &mut Tty) {
    if let Some(sizes) = tty.line_sizes.as_mut() {
        *sizes = vec![-1; tty.sy as usize];
    }
}

/// A row's line size, or -1 if not known (tty_get_line_size).
pub fn get_line_size(tty: &Tty, py: u32) -> i32 {
    match tty.line_sizes.as_ref() {
        None => 0,
        Some(sizes) => sizes.get(py as usize).copied().unwrap_or(-1),
    }
}

/// Stops holding a new client's size out of window sizing: its terminal has said how big its
/// cells are, or shown it won't (tty_cell_size_known).
pub fn cell_size_known(core: &mut crate::Core, c: ClientId) {
    let Some(cl) = core.clients.get_mut(&c) else {
        return;
    };
    if cl.tty.flags & flags::CELLWAIT == 0 {
        return;
    }
    cl.tty.flags &= !flags::CELLWAIT;
    crate::server::seams::recalculate_sizes(core);
}

/// Draws through the client's backend (the window's cells) with the terminal model filled and
/// read back, as draw.h's draw_terminal_* calls had it: what its connection hasn't sent yet
/// before; after, its frames sent as MSG_WINDOW and handed to the taps, a drawing it started
/// begun, and a block it asked for taken. None when the client has no backend.
pub fn draw<R>(
    core: &mut crate::Core,
    c: ClientId,
    f: impl FnOnce(&mut dyn DrawBackend, &mut crate::draw::DrawTerminal) -> R,
) -> Option<R> {
    let queued = seams::connection_queued(core, c);
    let cl = core.clients.get_mut(&c)?;
    let was_started = cl.tty.flags & flags::STARTED != 0;
    let margins = use_margin(&cl.tty);
    let mut block = None;
    let mut started = was_started;
    let mut frames = Vec::new();
    let result = cl.tty.with_backend(|backend, dt| {
        dt.queued = queued;
        dt.margins = margins;
        let r = f(backend, dt);
        block = dt.block;
        started = dt.started;
        frames = backend.outgoing();
        r
    })?;
    for frame in &frames {
        cl.send(crate::server::proto::MSG_WINDOW, frame);
    }
    seams::taps_sent_cells(core, c, &frames);
    if started && !was_started {
        // draw_terminal_begin: started, and nothing known of what it shows.
        if let Some(cl) = core.clients.get_mut(&c) {
            cl.tty.flags |= flags::STARTED;
        }
        invalidate(core, c);
    }
    if let Some((cells, usec)) = block {
        block_for(core, c, cells, usec);
    }
    Some(result)
}

/// It can't keep up: what was not sent is dropped (counted for the client), nothing more is
/// drawn for `usec`, then it is drawn again whole (draw_terminal_block).
pub fn block_for(core: &mut crate::Core, c: ClientId, discarded: usize, usec: u32) {
    let Some(cl) = core.clients.get_mut(&c) else {
        return;
    };
    cl.tty.client_discarded += discarded;
    cl.tty.flags |= flags::BLOCK;
    cl.tty.discarded = 0;
    timer_add(
        core,
        c,
        timers::BLOCK,
        std::time::Duration::from_micros(usec as u64),
    );
}

/// The client's window backend says why it leaves (S6's window_backend_exit).
pub fn backend_exit(core: &mut crate::Core, c: ClientId, leaving: crate::draw::Leaving) {
    draw(core, c, |b, dt| b.exit(dt, leaving));
}

// tty.c's other half, in life.rs; these are the names the rest of the module calls.

pub use life::{
    ask_theme, clipboard_query, close, cursor, free, init, input, margin_off, open, raw,
    region_off, repeat_requests, reset, resize, send_requests, set_path, set_selection, set_title,
    start_tty, stop_tty, sync_end, sync_start, update_client_offset, update_extended_keys,
    update_features, update_mode, update_term, update_window_offset, window_bigger, window_offset,
    write_all, write_out,
};

/// Nothing is known of what the terminal shows (tty_invalidate).
pub fn invalidate(core: &mut crate::Core, c: ClientId) {
    if let Some(mut t) = out::T::new(core, c) {
        t.invalidate();
    }
}

/// Text to the terminal (tty_puts).
pub fn puts(core: &mut crate::Core, c: ClientId, s: &[u8]) {
    if let Some(mut t) = out::T::new(core, c) {
        t.puts(s);
    }
}

/// Reads what is waiting before the key timer decides (tty_read_waiting).
pub fn read_waiting(core: &mut crate::Core, c: ClientId) {
    let bytes = seams::read_waiting(core, c);
    if bytes.is_empty() {
        return;
    }
    if let Some(cl) = core.clients.get_mut(&c) {
        ordos_platform::debug(&format!(
            "{}: read {} bytes waiting at the key timer",
            cl.name,
            bytes.len()
        ));
        cl.tty.input.extend_from_slice(&bytes);
    }
}

fn start_timer(core: &mut crate::Core, c: ClientId) {
    life::start_timer(core, c)
}
fn clipboard_timer(core: &mut crate::Core, c: ClientId) {
    life::clipboard_timer(core, c)
}
fn block_timer(core: &mut crate::Core, c: ClientId) {
    life::block_timer(core, c)
}

#[cfg(test)]
mod tests;
