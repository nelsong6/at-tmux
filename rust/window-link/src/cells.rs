//! The window's drawing (tty-cells.c, ATT-55): the screen the core composes, sent to the window
//! as cells over its connection, never as escape codes.
//!
//! The core's terminal model (tty.c, S9) keeps composing exactly as it does for a terminal, and
//! keeps the cursor, the scroll region and margins, and the pen. Where it would write bytes, a
//! window's terminal comes here instead: text becomes a Run at the model's cursor, the codes
//! that change the screen become Clear, Scroll, Shift, LineSize and Sync with the rectangle
//! they act on, and the rest (moves, regions, colours) change only the model. The operations
//! collect into a batch, sent as one Draw when the core flushes and the window has taken the
//! last one; the window applies each whole before it renders. The cursor goes with the batch
//! when it moved.
//!
//! [`Cells`] is pure: what it would send it packs into [`Cells::take_outgoing`]'s frames, and
//! what it asks of the core's model of its client (started, blocked, queued, inherited, a block)
//! it reads and writes in the [`DrawTerminal`] it is handed, so the core sends, taps and blocks
//! after each call.

use at_language::{
    draw_op::Op, from_sessions, to_window, Bell, Clear, ClipboardGet, ClipboardSet, Colour,
    ColourKind, Cursor, CursorShape, Draw, DrawOp, Exit, ExitReason, FromSessions, ImageDrop,
    ImagePlace, ImageStore, LineSize, Link, Mode, MouseMode, PixelFormat, Raise, RowSize, Run,
    Scroll, Shift, SpareSpace, Style, Sync, Title, ToWindow, Underline, WorkingDirectory,
};
use ordos_sessions::draw::{mode, CursorStyle, DrawPen, DrawTerminal, Leaving, TermCode};
use ordos_sessions::screen::colour::{attr, colour_default, COLOUR_FLAG_256, COLOUR_FLAG_RGB};
use ordos_sessions::screen::grid::line_flag;
use ordos_sessions::ClientId;
use prost::Message;

use crate::protocol::{self, Msg};

/// How long the window has to take a batch before the core stops drawing for it (µs).
pub const BLOCK_INTERVAL: u32 = 100_000;

/// The cells in a batch past which the window is behind: 1 + 8 screens.
fn block_start(dt: &DrawTerminal) -> usize {
    1 + (dt.sx as usize * dt.sy as usize) * 8
}

/// The pen's look: the attributes and colours the next cells are written with.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
struct Pen {
    attr: u16,
    fg: i32,
    bg: i32,
    us: i32,
}

/// One window's drawing state (struct tty_cells), by its client.
pub struct Cells {
    pub client: ClientId,

    /// The batch: operations in the order they apply, and the cells in its runs.
    ops: Vec<DrawOp>,
    ncells: usize,
    /// The run text is added to (its index in `ops`), while the next cell continues it.
    run: Option<usize>,
    run_end: u32,

    pen: Pen,
    link_uri: Option<String>,
    link_id: Option<String>,

    /// The cursor last put in a batch.
    cursor_sent: bool,
    cursor_x: u32,
    cursor_y: u32,
    cursor_visible: bool,
    cursor_style: CursorStyle,
    cursor_blinking: bool,
    cursor_colour: i32,

    /// The window's colours, from its Attach and Colours: -1 unknown.
    pub palette: [i32; 256],

    /// Clipboard requests asked of the window.
    clipboard_request: u32,

    /// The number of the last Draw sent (Draw.update, from 1, rising on the connection), and
    /// how far the window says it has shown (Shown), with its handle on the OS: what
    /// wait-shown answers.
    pub update: u64,
    pub shown: u64,
    pub native: u64,

    /// It has started since its terminal was last reset: a window speaks at-protocol as
    /// its own messages (tty_cells_start's at_speaks).
    pub speaks: bool,

    /// Frames for its connection (packed FromSessions), in order, not yet handed to the core.
    outgoing: Vec<Vec<u8>>,
}

impl Cells {
    /// A window's cell state (tty_cells_create): the default cell's look, no palette.
    pub fn new(client: ClientId) -> Cells {
        Cells {
            client,
            ops: Vec::new(),
            ncells: 0,
            run: None,
            run_end: 0,
            pen: Pen {
                attr: 0,
                fg: 8,
                bg: 8,
                us: 8,
            },
            link_uri: None,
            link_id: None,
            cursor_sent: false,
            cursor_x: 0,
            cursor_y: 0,
            cursor_visible: false,
            cursor_style: CursorStyle::Default,
            cursor_blinking: false,
            cursor_colour: 0,
            palette: [-1; 256],
            clipboard_request: 0,
            update: 0,
            shown: 0,
            native: 0,
            speaks: false,
            outgoing: Vec::new(),
        }
    }

    /// The frames to send on its connection, in order (the core sends and taps them).
    pub fn take_outgoing(&mut self) -> Vec<Vec<u8>> {
        std::mem::take(&mut self.outgoing)
    }

    /// The operations in the batch not yet sent.
    pub fn pending(&self) -> &[DrawOp] {
        &self.ops
    }

    /// Forget what was not sent (tty_cells_discard).
    pub fn discard(&mut self) {
        self.ops.clear();
        self.ncells = 0;
        self.run = None;
    }

    /// Send the window one message (tty_cells_send).
    fn send(&mut self, message: to_window::Message) {
        let fs = FromSessions {
            id: 0,
            message: Some(from_sessions::Message::Window(ToWindow {
                message: Some(message),
            })),
        };
        self.outgoing.push(fs.encode_to_vec());
    }

    /// Stop drawing for the window when it is far behind, as tty.c does for a terminal: what
    /// was not sent is dropped, and the timer redraws it all once the window has caught up
    /// (tty_cells_blocked).
    fn blocked(&mut self, dt: &mut DrawTerminal) -> bool {
        if dt.blocked {
            dt.discarding += 1;
            return true;
        }
        if self.ncells < block_start(dt) {
            return false;
        }
        ordos_sessions::log_debug!("client {}: can't keep up, {} cells discarded", self.client.0, self.ncells);
        dt.block = Some((self.ncells, BLOCK_INTERVAL));
        self.discard();
        dt.blocked = true;
        true
    }

    /// Add an operation to the batch; its index, or None while blocked (tty_cells_op).
    fn op(&mut self, dt: &mut DrawTerminal, op: Op) -> Option<usize> {
        if self.blocked(dt) {
            return None;
        }
        if !matches!(op, Op::Run(_)) {
            self.run = None;
        }
        self.ops.push(DrawOp { op: Some(op) });
        Some(self.ops.len() - 1)
    }

    fn run_mut(&mut self) -> Option<&mut Run> {
        match self.ops.get_mut(self.run?)?.op.as_mut()? {
            Op::Run(r) => Some(r),
            _ => None,
        }
    }

    /// A rectangle of blanks in the pen's background (tty_cells_clear).
    pub fn clear(&mut self, dt: &mut DrawTerminal, px: u32, py: u32, nx: u32, ny: u32) {
        if px >= dt.sx || py >= dt.sy || nx == 0 || ny == 0 {
            return;
        }
        let nx = if px as u64 + nx as u64 > dt.sx as u64 { dt.sx - px } else { nx };
        let ny = if py as u64 + ny as u64 > dt.sy as u64 { dt.sy - py } else { ny };
        let bg = Some(colour(self.pen.bg));
        self.op(
            dt,
            Op::Clear(Clear {
                col: px,
                row: py,
                cols: nx,
                rows: ny,
                bg,
            }),
        );
    }

    /// Rows top to bottom, columns left to right, moved up by lines (down if less)
    /// (tty_cells_scroll).
    #[allow(clippy::too_many_arguments)]
    fn scroll(
        &mut self,
        dt: &mut DrawTerminal,
        top: u32,
        bottom: u32,
        left: u32,
        right: u32,
        lines: i32,
    ) {
        if top > bottom || bottom >= dt.sy || left > right || right >= dt.sx || lines == 0 {
            return;
        }
        let bg = Some(colour(self.pen.bg));
        self.op(
            dt,
            Op::Scroll(Scroll {
                top,
                bottom,
                left,
                right,
                lines,
                bg,
            }),
        );
    }

    /// The scroll region moved up (or down), as a terminal's line feed does.
    fn scroll_region(&mut self, dt: &mut DrawTerminal, lines: i32) {
        let r = region(dt);
        self.scroll(dt, r.top, r.bottom, r.left, r.right, lines);
    }

    /// Lines inserted (positive) or deleted at the cursor's row.
    fn lines(&mut self, dt: &mut DrawTerminal, n: i32) {
        if dt.cy == u32::MAX {
            return;
        }
        let r = region(dt);
        if dt.cy < r.top || dt.cy > r.bottom {
            return;
        }
        self.scroll(dt, dt.cy, r.bottom, r.left, r.right, n.wrapping_neg());
    }

    /// Cells inserted (positive) or deleted at the cursor, up to the right margin.
    fn shift(&mut self, dt: &mut DrawTerminal, n: i32) {
        if dt.cx >= dt.sx || dt.cy >= dt.sy || n == 0 {
            return;
        }
        let r = region(dt);
        let right = if dt.cx < r.left || dt.cx > r.right {
            dt.sx.wrapping_sub(1)
        } else {
            r.right
        };
        let bg = Some(colour(self.pen.bg));
        self.op(
            dt,
            Op::Shift(Shift {
                row: dt.cy,
                col: dt.cx,
                right,
                cells: n,
                bg,
            }),
        );
    }

    /// A row's line size (tty_cells_line_size).
    pub fn line_size(&mut self, dt: &mut DrawTerminal, py: u32, size: i32) {
        let size = match size {
            line_flag::DOUBLE_WIDTH => LineSize::DoubleWidth,
            line_flag::DOUBLE_TOP => LineSize::DoubleTop,
            line_flag::DOUBLE_BOTTOM => LineSize::DoubleBottom,
            _ => LineSize::Normal,
        };
        self.op(
            dt,
            Op::LineSize(RowSize {
                row: py,
                size: size as i32,
            }),
        );
    }

    /// The start or end of an update the window shows whole.
    fn sync(&mut self, dt: &mut DrawTerminal, begin: bool) {
        self.op(dt, Op::Sync(Sync { begin }));
    }

    /// Keep the pen the next cells are written with (tty_cells_attributes).
    pub fn attributes(&mut self, gc: &DrawPen<'_>) {
        let same_link = match (gc.link_uri, &self.link_uri) {
            (None, None) => true,
            (Some(uri), Some(mine)) => {
                uri == mine && gc.link_id.unwrap_or("") == self.link_id.as_deref().unwrap_or("")
            }
            _ => false,
        };
        if self.pen.fg == gc.fg
            && self.pen.bg == gc.bg
            && self.pen.us == gc.us
            && self.pen.attr == gc.attr
            && same_link
        {
            return;
        }
        self.pen = Pen {
            attr: gc.attr,
            fg: gc.fg,
            bg: gc.bg,
            us: gc.us,
        };
        self.link_uri = gc.link_uri.map(str::to_string);
        self.link_id = gc.link_uri.map(|_| gc.link_id.unwrap_or("").to_string());
        self.run = None;
    }

    /// The pen as a run's style (tty_cells_style).
    fn style(&self) -> Style {
        let a = self.pen.attr;
        let underline = if a & attr::UNDERSCORE != 0 {
            Underline::Single
        } else if a & attr::UNDERSCORE_2 != 0 {
            Underline::Double
        } else if a & attr::UNDERSCORE_3 != 0 {
            Underline::Curly
        } else if a & attr::UNDERSCORE_4 != 0 {
            Underline::Dotted
        } else if a & attr::UNDERSCORE_5 != 0 {
            Underline::Dashed
        } else {
            Underline::None
        };
        Style {
            fg: Some(colour(self.pen.fg)),
            bg: Some(colour(self.pen.bg)),
            underline_colour: Some(colour(if self.pen.us == 0 { -1 } else { self.pen.us })),
            bright: a & attr::BRIGHT != 0,
            dim: a & attr::DIM != 0,
            italics: a & attr::ITALICS != 0,
            underline: underline as i32,
            blink: a & attr::BLINK != 0,
            reverse: a & attr::REVERSE != 0,
            hidden: a & attr::HIDDEN != 0,
            strikethrough: a & attr::STRIKETHROUGH != 0,
            overline: a & attr::OVERLINE != 0,
        }
    }

    /// The column a cell written at the cursor can't pass, and the left margin it wraps to:
    /// the right margin when the cursor is inside the margins (or just past the right one,
    /// after the cell written there), as a terminal with left and right margins wraps; the
    /// screen's edge otherwise (tty_cells_edge).
    fn edge(&mut self, dt: &DrawTerminal) -> (u32, u32) {
        let r = region(dt);
        if r.left == 0 && r.right == dt.sx.wrapping_sub(1) {
            return (dt.sx, r.left);
        }
        if dt.cx >= r.left && dt.cx <= r.right {
            return (r.right.wrapping_add(1), r.left);
        }
        let (run_end, left) = (self.run_end, r.left);
        if dt.cx == r.right.wrapping_add(1)
            && self
                .run_mut()
                .is_some_and(|run| run.row == dt.cy && run_end == dt.cx && run.col >= left)
        {
            return (r.right.wrapping_add(1), r.left);
        }
        (dt.sx, 0)
    }

    /// The cursor is past the edge and a cell is written: the row wraps onto the next at the
    /// left margin, scrolling the region (inside the margins) at its bottom, as a terminal's
    /// does (tty_cells_wrap).
    fn wrap(&mut self, dt: &mut DrawTerminal, edge: u32, left: u32) {
        let (cy, run_end) = (dt.cy, self.run_end);
        if let Some(run) = self.run_mut() {
            if run.row == cy && run_end >= edge {
                run.wraps = true;
            }
        }
        self.run = None;
        dt.cx = left;
        let r = region(dt);
        if dt.cy == r.bottom {
            self.scroll(dt, r.top, r.bottom, left, edge.wrapping_sub(1), 1);
        } else if dt.cy < dt.sy.wrapping_sub(1) {
            dt.cy += 1;
        }
    }

    /// One cell, a grapheme cluster of width columns, at the cursor (tty_cells_put).
    pub fn put(&mut self, dt: &mut DrawTerminal, data: &[u8], width: u32) {
        if dt.cx == u32::MAX || dt.cy == u32::MAX {
            ordos_sessions::log_debug!("client {}: a cell with no cursor", self.client.0);
            return;
        }
        let (edge, left) = self.edge(dt);
        if dt.cx >= edge || dt.cx as u64 + width as u64 > edge as u64 {
            self.wrap(dt, edge, left);
        }
        if dt.cy >= dt.sy {
            return;
        }
        if self.blocked(dt) {
            return;
        }

        let continues = {
            let (cy, cx, run_end) = (dt.cy, dt.cx, self.run_end);
            self.run_mut().is_some_and(|r| r.row == cy && run_end == cx)
        };
        if !continues {
            let run = Run {
                row: dt.cy,
                col: dt.cx,
                style: Some(self.style()),
                link: self.link_uri.as_ref().map(|uri| Link {
                    uri: uri.clone(),
                    id: self.link_id.clone().unwrap_or_default(),
                }),
                cells: Vec::new(),
                wraps: false,
            };
            let Some(i) = self.op(dt, Op::Run(run)) else {
                return;
            };
            self.run = Some(i);
        }
        let text = String::from_utf8_lossy(data).into_owned();
        if let Some(run) = self.run_mut() {
            run.cells.push(at_language::Cell { text, width });
        }
        self.ncells += 1;
        dt.cx = dt.cx.wrapping_add(width);
        self.run_end = dt.cx;
    }

    /// Text tty.c writes as one piece: one cell, unless it is plain ASCII of one column a
    /// byte (spaces, digits), which is a cell a byte (tty_cells_putn).
    pub fn putn(&mut self, dt: &mut DrawTerminal, buf: &[u8], width: u32) {
        if buf.is_empty() {
            return;
        }
        if buf.len() == width as usize && buf.is_ascii() {
            for b in buf {
                self.put(dt, std::slice::from_ref(b), 1);
            }
            return;
        }
        self.put(dt, buf, width);
    }

    /// A control character tty.c writes: only a line feed moves anything.
    pub fn control(&mut self, dt: &mut DrawTerminal, ch: u8) {
        if ch != b'\n' || dt.cy == u32::MAX {
            return;
        }
        let r = region(dt);
        if dt.cy == r.bottom {
            self.scroll(dt, r.top, r.bottom, r.left, r.right, 1);
        } else if dt.cy < dt.sy.wrapping_sub(1) {
            dt.cy += 1;
        }
    }

    /// Ask the window for its clipboard; Clipboard answers.
    fn clipboard_get(&mut self) {
        self.clipboard_request = self.clipboard_request.wrapping_add(1);
        let request = self.clipboard_request;
        self.send(to_window::Message::ClipboardGet(ClipboardGet { request }));
    }

    /// What a terminal code would do, done to the window's cells or the model
    /// (tty_cells_code).
    #[allow(clippy::too_many_arguments)]
    pub fn code(
        &mut self,
        dt: &mut DrawTerminal,
        code: TermCode,
        a: i32,
        _b: i32,
        _s1: Option<&str>,
        s2: Option<&str>,
    ) {
        let n = if a > 0 { a as u32 } else { 1 };
        let d = *dt;
        match code {
            TermCode::Ich | TermCode::Ich1 => self.shift(dt, n as i32),
            TermCode::Dch | TermCode::Dch1 => self.shift(dt, (n as i32).wrapping_neg()),
            TermCode::Ech => self.clear(dt, d.cx, d.cy, n, 1),
            TermCode::El => {
                if d.cx < d.sx {
                    self.clear(dt, d.cx, d.cy, d.sx - d.cx, 1);
                }
            }
            TermCode::El1 => {
                if d.cx != u32::MAX {
                    let nx = if d.cx >= d.sx { d.sx } else { d.cx + 1 };
                    self.clear(dt, 0, d.cy, nx, 1);
                }
            }
            TermCode::Ed => {
                if d.cy != u32::MAX {
                    if d.cx < d.sx {
                        self.clear(dt, d.cx, d.cy, d.sx - d.cx, 1);
                    }
                    if d.cy as u64 + 1 < d.sy as u64 {
                        self.clear(dt, 0, d.cy + 1, d.sx, d.sy - d.cy - 1);
                    }
                }
            }
            TermCode::Clear => {
                self.clear(dt, 0, 0, d.sx, d.sy);
                dt.cx = 0;
                dt.cy = 0;
            }
            TermCode::Il | TermCode::Il1 => self.lines(dt, n as i32),
            TermCode::Dl | TermCode::Dl1 => self.lines(dt, (n as i32).wrapping_neg()),
            TermCode::Indn => self.scroll_region(dt, n as i32),
            TermCode::Ri => {
                let top = if d.rupper == u32::MAX { 0 } else { d.rupper };
                if d.cy == top {
                    self.scroll_region(dt, -1);
                } else if d.cy != u32::MAX && d.cy > 0 {
                    dt.cy -= 1;
                }
            }
            TermCode::Rin => self.scroll_region(dt, (n as i32).wrapping_neg()),
            TermCode::Sync => self.sync(dt, a == 1),
            TermCode::Bel => self.bell(),
            TermCode::Ms => {
                if s2 == Some("?") {
                    self.clipboard_get();
                }
            }
            // Moves, regions, margins, colours: the model has them.
            _ => {}
        }
    }

    /// The cursor, appended to the batch when it changed (tty_cells_cursor).
    fn cursor(&mut self, dt: &mut DrawTerminal) {
        let (mut x, mut y) = (dt.cx, dt.cy);
        if x == u32::MAX || y == u32::MAX || dt.blocked {
            return;
        }
        if x >= dt.sx {
            x = dt.sx.wrapping_sub(1);
        }
        if y >= dt.sy {
            y = dt.sy.wrapping_sub(1);
        }
        let visible = dt.mode & mode::CURSOR != 0;
        let blinking = dt.mode & mode::CURSOR_BLINKING != 0;
        if self.cursor_sent
            && self.cursor_x == x
            && self.cursor_y == y
            && self.cursor_visible == visible
            && self.cursor_blinking == blinking
            && self.cursor_style == dt.cstyle
            && self.cursor_colour == dt.ccolour
        {
            return;
        }
        let shape = match dt.cstyle {
            CursorStyle::Block => CursorShape::CursorBlock,
            CursorStyle::Underline => CursorShape::CursorUnderline,
            CursorStyle::Bar => CursorShape::CursorBar,
            CursorStyle::Default => CursorShape::CursorDefault,
        };
        let op = Op::Cursor(Cursor {
            col: x,
            row: y,
            visible,
            shape: shape as i32,
            blinking,
            colour: Some(colour(dt.ccolour)),
        });
        if self.op(dt, op).is_none() {
            return;
        }
        self.cursor_sent = true;
        self.cursor_x = x;
        self.cursor_y = y;
        self.cursor_visible = visible;
        self.cursor_blinking = blinking;
        self.cursor_style = dt.cstyle;
        self.cursor_colour = dt.ccolour;
    }

    /// Send the batch, once the window has taken the last message: while it hasn't, the
    /// batch grows, and is sent when the connection drains (tty_cells_flush).
    pub fn flush(&mut self, dt: &mut DrawTerminal) {
        if !dt.started {
            return;
        }
        self.cursor(dt);
        if self.ops.is_empty() || dt.queued != 0 || !self.outgoing.is_empty() {
            return;
        }
        self.update += 1;
        ordos_sessions::log_debug!(
            "client {}: draw {} operations, {} cells",
            self.client.0,
            self.ops.len(),
            self.ncells
        );
        let draw = Draw {
            ops: std::mem::take(&mut self.ops),
            update: self.update,
        };
        self.send(to_window::Message::Draw(draw));
        self.discard();
    }

    /// The window is drawn on: a blank screen and nothing it was told (tty_cells_start). The
    /// core has begun its terminal (draw_terminal_begin) and handed the model.
    pub fn start(&mut self, dt: &mut DrawTerminal) {
        self.speaks = true;
        self.cursor_sent = false;
        // A window carried across a move shows what the build before drew; the redraw that
        // follows writes each cell over itself, so nothing on it moves. Any other starts
        // blank.
        if dt.inherited {
            dt.inherited = false;
        } else {
            self.clear(dt, 0, 0, dt.sx, dt.sy);
        }
    }

    /// The window is no longer drawn on.
    pub fn stop(&mut self) {
        self.discard();
    }

    pub fn title(&mut self, title: &str) {
        self.send(to_window::Message::Title(Title {
            text: title.to_string(),
        }));
    }

    /// The active pane's folder.
    pub fn path(&mut self, path: &str) {
        self.send(to_window::Message::WorkingDirectory(WorkingDirectory {
            path: path.to_string(),
        }));
    }

    /// Which mouse events are the core's.
    pub fn mouse_mode(&mut self, m: i32) {
        let mouse = if m & mode::MOUSE_ALL != 0 {
            MouseMode::Any
        } else if m & mode::MOUSE_BUTTON != 0 {
            MouseMode::Button
        } else if m & mode::MOUSE_STANDARD != 0 {
            MouseMode::Standard
        } else {
            MouseMode::None
        };
        self.send(to_window::Message::Mode(Mode {
            mouse: mouse as i32,
        }));
    }

    pub fn bell(&mut self) {
        self.send(to_window::Message::Bell(Bell {}));
    }

    /// Come to the front (window raise).
    pub fn raise(&mut self) {
        self.send(to_window::Message::Raise(Raise {}));
    }

    /// Text for the system clipboard.
    pub fn selection(&mut self, flags: &str, data: &[u8]) {
        self.send(to_window::Message::ClipboardSet(ClipboardSet {
            targets: flags.to_string(),
            text: data.to_vec(),
        }));
    }

    /// Ask the window for the frame holding every Draw up to `through`, written to `file`
    /// (server_window_picture_ask's message).
    pub fn picture(&mut self, through: u64, file: &str) {
        self.send(to_window::Message::Picture(at_language::Picture {
            through,
            file: file.to_string(),
        }));
    }

    /// An at-protocol message (tty-at.c) as the window's own: a picture placed goes in the
    /// batch, after the run that blanked its cells; the rest are messages of their own. A
    /// picture is sent before the batch that places it, and the batch is sent before a
    /// picture is dropped (tty_cells_at). Err for a kind that never goes to a window, or a
    /// placement while blocked.
    pub fn at(&mut self, dt: &mut DrawTerminal, msg: &Msg) -> Result<(), ()> {
        let message = match msg {
            Msg::ImageStore(s) => to_window::Message::ImageStore(ImageStore {
                id: s.id,
                width: s.width,
                height: s.height,
                cols: s.cols,
                rows: s.rows,
                format: match s.format {
                    protocol::Pixels::Rgb => PixelFormat::Rgb,
                    protocol::Pixels::Rgba => PixelFormat::Rgba,
                } as i32,
                pixels: s.pixels.clone(),
            }),
            Msg::ImagePlace(p) => {
                let op = Op::ImagePlace(ImagePlace {
                    id: p.id,
                    col: p.col,
                    row: p.row,
                    src_col: p.src_col,
                    src_row: p.src_row,
                    cols: p.cols,
                    rows: p.rows,
                });
                return self.op(dt, op).map(|_| ()).ok_or(());
            }
            Msg::ImageDrop(id) => {
                self.flush(dt);
                to_window::Message::ImageDrop(ImageDrop { id: *id })
            }
            Msg::SpareSpace(row) => to_window::Message::SpareSpace(SpareSpace {
                row: (*row != protocol::SPARE_NONE).then_some(*row),
            }),
            Msg::Background(effect) => to_window::Message::Background(at_language::Background {
                effect: effect.clone(),
            }),
            // Hello and effects come from a terminal, never go to one.
            Msg::Hello(_) | Msg::Effects(_) => return Err(()),
        };
        self.send(message);
        Ok(())
    }

    /// The window's attachment has ended: tell it why, with what was drawn first, and let it
    /// go, as a terminal client's MSG_EXITING does (tty_cells_exit). The connection closes
    /// once Exit has gone.
    pub fn exit(&mut self, dt: &mut DrawTerminal, leaving: &Leaving) {
        self.flush(dt);
        let (reason, message) = match leaving {
            Leaving::ServerEnded => (ExitReason::ExitServerEnded, None),
            Leaving::Replaced => (ExitReason::ExitReplaced, None),
            Leaving::Detached(m) => (ExitReason::ExitDetached, m.clone()),
            Leaving::SessionEnded(m) => (ExitReason::ExitSessionEnded, m.clone()),
        };
        self.send(to_window::Message::Exit(Exit {
            reason: reason as i32,
            message: message.unwrap_or_default(),
        }));
    }

    /// The window's palette (tty_cells_set_colours' half that is the backend's): the core
    /// keeps its foreground and background.
    pub fn set_palette(&mut self, palette: &[u32]) {
        for (i, p) in self.palette.iter_mut().enumerate() {
            *p = palette.get(i).map_or(-1, |&rgb| colour_rgb(rgb));
        }
    }

    /// A palette entry as the window shows it, or -1.
    pub fn palette(&self, idx: u32) -> i32 {
        self.palette.get(idx as usize).copied().unwrap_or(-1)
    }

    /// The Draw numbering a move carries.
    pub fn set_numbering(&mut self, update: u64, shown: u64, native: u64) {
        self.update = update;
        self.shown = shown;
        self.native = native;
    }

    /// The window has shown every Draw up to `through` (Shown): it never goes back.
    pub fn set_shown(&mut self, through: u64, native: u64) {
        if through > self.shown {
            self.shown = through;
        }
        self.native = native;
    }
}

/// The scroll region's rows and sides as screen cells (tty_cells_region).
#[derive(Clone, Copy, Debug)]
struct Region {
    top: u32,
    bottom: u32,
    left: u32,
    right: u32,
}

fn region(dt: &DrawTerminal) -> Region {
    let top = if dt.rupper == u32::MAX { 0 } else { dt.rupper };
    let bottom = if dt.rlower == u32::MAX {
        dt.sy.wrapping_sub(1)
    } else {
        dt.rlower
    };
    let (left, right) = if dt.margins && dt.rleft != u32::MAX && dt.rright != u32::MAX {
        (dt.rleft, dt.rright)
    } else {
        (0, dt.sx.wrapping_sub(1))
    };
    Region {
        top,
        bottom,
        left,
        right,
    }
}

/// A colour as the core holds it, for the window (tty_cells_colour).
pub fn colour(c: i32) -> Colour {
    let (kind, value) = if c == -1 || colour_default(c) {
        (ColourKind::ColourDefault, 0)
    } else if c & COLOUR_FLAG_RGB != 0 {
        (ColourKind::ColourRgb, (c & 0xff_ffff) as u32)
    } else if c & COLOUR_FLAG_256 != 0 {
        (ColourKind::ColourIndexed, (c & 0xff) as u32)
    } else if (0..=7).contains(&c) {
        (ColourKind::ColourIndexed, c as u32)
    } else if (90..=97).contains(&c) {
        (ColourKind::ColourIndexed, (8 + c - 90) as u32)
    } else if (100..=107).contains(&c) {
        (ColourKind::ColourIndexed, (8 + c - 100) as u32)
    } else {
        (ColourKind::ColourDefault, 0)
    };
    Colour {
        kind: kind as i32,
        value,
    }
}

/// A colour from 0xRRGGBB, as the core holds it (draw_colour_rgb).
pub fn colour_rgb(rgb: u32) -> i32 {
    (rgb & 0xff_ffff) as i32 | COLOUR_FLAG_RGB
}

/// A colour from a 256-colour index (draw_colour_indexed).
pub fn colour_indexed(idx: u32) -> i32 {
    (idx & 0xff) as i32 | COLOUR_FLAG_256
}

/// The drawing backend (draw.h, ORD-23): the core draws a window's client through these.
impl ordos_sessions::draw::DrawBackend for Cells {
    fn name(&self) -> &'static str {
        "cells"
    }
    fn start(&mut self, dt: &mut DrawTerminal) {
        Cells::start(self, dt)
    }
    fn stop(&mut self, _dt: &mut DrawTerminal) {
        Cells::stop(self)
    }
    fn code(
        &mut self,
        dt: &mut DrawTerminal,
        code: TermCode,
        a: i32,
        b: i32,
        _c: i32,
        s1: Option<&str>,
        s2: Option<&str>,
    ) {
        Cells::code(self, dt, code, a, b, s1, s2)
    }
    fn put(&mut self, dt: &mut DrawTerminal, data: &[u8], width: u32) {
        Cells::put(self, dt, data, width)
    }
    fn putn(&mut self, dt: &mut DrawTerminal, data: &[u8], width: u32) {
        Cells::putn(self, dt, data, width)
    }
    fn control(&mut self, dt: &mut DrawTerminal, ch: u8) {
        Cells::control(self, dt, ch)
    }
    fn clear(&mut self, dt: &mut DrawTerminal, px: u32, py: u32, nx: u32, ny: u32) {
        Cells::clear(self, dt, px, py, nx, ny)
    }
    fn line_size(&mut self, dt: &mut DrawTerminal, py: u32, size: i32) {
        Cells::line_size(self, dt, py, size)
    }
    fn attributes(&mut self, _dt: &mut DrawTerminal, pen: &DrawPen<'_>) {
        Cells::attributes(self, pen)
    }
    fn discard(&mut self, _dt: &mut DrawTerminal) {
        Cells::discard(self)
    }
    fn flush(&mut self, dt: &mut DrawTerminal) {
        Cells::flush(self, dt)
    }
    fn title(&mut self, _dt: &mut DrawTerminal, title: &str) {
        Cells::title(self, title)
    }
    fn path(&mut self, _dt: &mut DrawTerminal, path: &str) {
        Cells::path(self, path)
    }
    fn mouse_mode(&mut self, _dt: &mut DrawTerminal, mode: i32) {
        Cells::mouse_mode(self, mode)
    }
    fn bell(&mut self, _dt: &mut DrawTerminal) {
        Cells::bell(self)
    }
    fn raise(&mut self, _dt: &mut DrawTerminal) {
        Cells::raise(self)
    }
    fn selection(&mut self, _dt: &mut DrawTerminal, flags: &str, data: &[u8]) {
        Cells::selection(self, flags, data)
    }
    /// The palette; the foreground and background are the core's (tty.fg, tty.bg), which the
    /// link sets itself as it calls this (tty_cells_set_colours).
    fn set_colours(&mut self, _dt: &mut DrawTerminal, _fg: i32, _bg: i32, palette: &[u32]) {
        Cells::set_palette(self, palette)
    }
    fn palette(&mut self, _dt: &mut DrawTerminal, idx: u32) -> i32 {
        Cells::palette(self, idx)
    }
    fn exit(&mut self, dt: &mut DrawTerminal, leaving: Leaving) {
        Cells::exit(self, dt, &leaving)
    }
    fn outgoing(&mut self) -> Vec<Vec<u8>> {
        self.take_outgoing()
    }
    fn as_any_mut(&mut self) -> &mut dyn std::any::Any {
        self
    }
}

#[cfg(test)]
mod tests;
