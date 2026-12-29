//! Writing into a screen (screen-write.c): what input.c and the core draw through.
//!
//! A [`ScreenWrite`] is a write in progress: what it has collected and whether it has started
//! the terminals' synchronized update. Each call takes the [`WriteTarget`] the screen is
//! written for, which lends the screen and is told each terminal command the change needs, as
//! tmux's tty_write: S9's [`TtyCtx`] with what the writer knows (the cursor and region before
//! the change, the screen's size, the cell, the numbers and data); the target adds who it is
//! for (a pane, a popup's or menu's client) and calls `tty::write`, which reads the screen
//! through the core. The target also answers what the writer asks of a pane: whether it is its
//! window's active pane, its `scroll-on-clear` and `alternate-screen`, and takes PANE_REDRAW and
//! the rest as calls. A screen written for nobody uses [`OwnScreen`] (screen_write_start).
//!
//! Plain characters are collected a line at a time and drawn as runs (tty_cmd_cells) when the
//! collection is flushed: by anything that isn't a plain character, and at
//! [`ScreenWrite::stop`].

use super::colour::{attr, colour_default};
use super::grid::{self, flag, line_flag, Cell, DEFAULT_CELL, GRID_HISTORY};
use super::image::SixelImage;
use super::utf8::{self, HangulJamoState, Utf8Data, Utf8State};
use super::{mode, Screen};
use crate::ids::ImageId;
pub use crate::tty::{CtxData, CtxTarget, TtyCmd, TtyCtx};

/// What a screen is written for (screen-write.c's `ctx->wp`, `init_ctx_cb` and tty_write).
pub trait WriteTarget {
    /// The screen being written.
    fn screen(&mut self) -> &mut Screen;
    /// Whether it is a pane (`ctx->wp != NULL`).
    fn is_pane(&self) -> bool {
        false
    }
    /// Whether the pane is its window's active one.
    fn is_active_pane(&self) -> bool {
        false
    }
    /// A terminal command (tty_write): the target sets `ctx.target`, its callbacks and
    /// defaults, and sends it to every client showing it, or none.
    fn tty(&mut self, cmd: TtyCmd, ctx: &mut TtyCtx) {
        let _ = (cmd, ctx);
    }
    /// The pane must be drawn again whole (PANE_REDRAW, the redraw callback).
    fn redraw(&mut self) {}
    /// Its scrollbar must be drawn again (PANE_REDRAWSCROLLBAR).
    fn redraw_scrollbar(&mut self) {}
    /// The cursor moved: the window's offset is updated soon (the 10 ms offset timer).
    fn cursor_moved(&mut self) {}
    /// The pane's `scroll-on-clear`.
    fn scroll_on_clear(&self) -> bool {
        false
    }
    /// The pane's `alternate-screen`.
    fn alternate_screen(&self) -> bool {
        true
    }
    /// The pane's screen went to or from the alternate screen: its window's layout is fixed
    /// and borders drawn again (layout_fix_panes, server_redraw_window_borders).
    fn alternate_changed(&mut self) {}
}

/// A screen written for nobody: nothing reaches a terminal (screen_write_start).
pub struct OwnScreen<'s>(pub &'s mut Screen);
impl WriteTarget for OwnScreen<'_> {
    fn screen(&mut self) -> &mut Screen {
        self.0
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq, Default)]
enum ItemKind {
    #[default]
    Text,
    Clear,
}

/// A collected run (struct screen_write_citem).
#[derive(Clone, Copy, Debug, Default)]
pub struct CollectItem {
    x: u32,
    wrapped: bool,
    kind: ItemKind,
    used: u32,
    bg: i32,
    gc: Cell,
}

/// A line's collected runs (struct screen_write_cline).
#[derive(Clone, Debug, Default)]
pub struct CollectLine {
    data: Vec<u8>,
    items: Vec<CollectItem>,
}

/// screen_write_make_list.
pub fn make_list(sy: u32) -> Vec<CollectLine> {
    vec![CollectLine::default(); sy as usize]
}

/// How box and menu borders are drawn (enum box_lines).
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub enum BoxLines {
    #[default]
    Default,
    Single,
    Double,
    Heavy,
    Simple,
    Rounded,
    Padded,
    None,
}

/// Cell positions in a border (CELL_*).
pub mod cell_type {
    pub const INSIDE: usize = 0;
    pub const TOPBOTTOM: usize = 1;
    pub const LEFTRIGHT: usize = 2;
    pub const TOPLEFT: usize = 3;
    pub const TOPRIGHT: usize = 4;
    pub const BOTTOMLEFT: usize = 5;
    pub const BOTTOMRIGHT: usize = 6;
    pub const TOPJOIN: usize = 7;
    pub const BOTTOMJOIN: usize = 8;
    pub const LEFTJOIN: usize = 9;
    pub const RIGHTJOIN: usize = 10;
    pub const JOIN: usize = 11;
    pub const OUTSIDE: usize = 12;
    pub const SCROLLBAR: usize = 13;
}

/// The ACS, simple and padded border characters by cell position (CELL_BORDERS,
/// SIMPLE_BORDERS, PADDED_BORDERS).
pub const CELL_BORDERS: &[u8; 13] = b" xqlkmjwvtun~";
pub const SIMPLE_BORDERS: &[u8; 13] = b" |-+++++++++.";
pub const PADDED_BORDERS: &[u8; 13] = b"             ";

/// UTF-8 border characters by cell position (tty-acs.c's double, heavy and rounded lists).
pub const DOUBLE_BORDERS: [&str; 13] = [
    "", "║", "═", "╔", "╗", "╚", "╝", "╦", "╩", "╠", "╣", "╬", "·",
];
pub const HEAVY_BORDERS: [&str; 13] = [
    "", "┃", "━", "┏", "┓", "┗", "┛", "┳", "┻", "┣", "┫", "╋", "·",
];
pub const ROUNDED_BORDERS: [&str; 13] = [
    "", "│", "─", "╭", "╮", "╰", "╯", "┳", "┻", "┤", "├", "╋", "·",
];

fn utf8_str(s: &str) -> Utf8Data {
    let mut ud = Utf8Data::default();
    ud.data[..s.len()].copy_from_slice(s.as_bytes());
    ud.size = s.len() as u8;
    ud.have = 0;
    ud.width = if s.is_empty() { 0 } else { 1 };
    ud
}

/// The border character for a cell position (screen_write_box_border_set).
pub fn box_border_set(lines: BoxLines, cell: usize, gc: &mut Cell) {
    match lines {
        BoxLines::None => {}
        BoxLines::Double | BoxLines::Heavy | BoxLines::Rounded => {
            gc.attr &= !attr::CHARSET;
            let table = match lines {
                BoxLines::Double => &DOUBLE_BORDERS,
                BoxLines::Heavy => &HEAVY_BORDERS,
                _ => &ROUNDED_BORDERS,
            };
            gc.data
                .copy_from(&utf8_str(table.get(cell).copied().unwrap_or("")));
        }
        BoxLines::Simple => {
            gc.attr &= !attr::CHARSET;
            gc.data = Utf8Data::one(SIMPLE_BORDERS.get(cell).copied().unwrap_or(b' '));
        }
        BoxLines::Padded => {
            gc.attr &= !attr::CHARSET;
            gc.data = Utf8Data::one(PADDED_BORDERS.get(cell).copied().unwrap_or(b' '));
        }
        BoxLines::Single | BoxLines::Default => {
            gc.attr |= attr::CHARSET;
            gc.data = Utf8Data::one(CELL_BORDERS.get(cell).copied().unwrap_or(b' '));
        }
    }
}

/// format_draw as the writer's box and menu titles call it (S4's): writes text in a cell's
/// style, at most `width` columns.
pub type FormatDraw<'f> =
    &'f mut dyn FnMut(&mut ScreenWrite, &mut dyn WriteTarget, &Cell, u32, &str);

/// The width a string takes as screen_write_nputs writes it (screen_write_strlen).
pub fn strlen(msg: &str) -> u32 {
    let b = msg.as_bytes();
    let mut size = 0;
    let mut i = 0;
    while i < b.len() {
        let mut ud = Utf8Data::default();
        if b[i] > 0x7f && ud.open(b[i]) == Utf8State::More {
            i += 1;
            if b.len() - i < ud.size as usize - 1 {
                break;
            }
            let mut more;
            loop {
                more = ud.append(b[i]);
                if more != Utf8State::More {
                    break;
                }
                i += 1;
            }
            i += 1;
            if more == Utf8State::Done {
                size += ud.width as u32;
            }
        } else {
            if b[i] == b'\t' || (b[i] > 0x1f && b[i] < 0x7f) {
                size += 1;
            }
            i += 1;
        }
    }
    size
}

/// The numbers a command applies at, taken before the change (screen_write_initctx).
#[derive(Clone, Copy)]
struct Base {
    ocx: u32,
    ocy: u32,
    orupper: u32,
    orlower: u32,
    sx: u32,
    sy: u32,
}

/// What a command's data is, found in the screen when it is sent.
enum DataRef<'d> {
    None,
    Cells { y: u32, x: u32, n: u32 },
    Selection { flags: &'d str, data: &'d [u8] },
    Raw(&'d [u8]),
    Image(usize),
}

/// A write in progress (struct screen_write_ctx, less its screen and pane, which the target
/// given to each call holds).
#[derive(Debug, Default)]
pub struct ScreenWrite {
    synced: bool,
    item: CollectItem,
    scrolled: u32,
    bg: i32,
}

impl ScreenWrite {
    /// Starts writing a screen (screen_write_start, _start_pane, _start_callback: the target
    /// is which).
    pub fn start(h: &mut dyn WriteTarget) -> Self {
        let s = h.screen();
        if s.write_list.is_none() {
            s.write_list = Some(make_list(s.size_y()));
        }
        ScreenWrite {
            synced: false,
            item: CollectItem::default(),
            scrolled: 0,
            bg: 8,
        }
    }

    /// Finishes writing: what is collected is drawn (screen_write_stop).
    pub fn stop(&mut self, h: &mut dyn WriteTarget) {
        self.collect_end(h);
        self.collect_flush(h, false);
    }

    /// Writes with a target from start to stop.
    pub fn with<R>(
        h: &mut dyn WriteTarget,
        f: impl FnOnce(&mut ScreenWrite, &mut dyn WriteTarget) -> R,
    ) -> R {
        let mut w = ScreenWrite::start(h);
        let r = f(&mut w, h);
        w.stop(h);
        r
    }

    fn lines<'h>(&mut self, h: &'h mut dyn WriteTarget) -> &'h mut Vec<CollectLine> {
        let s = h.screen();
        let sy = s.size_y();
        s.write_list.get_or_insert_with(|| make_list(sy))
    }

    fn redraw(&mut self, h: &mut dyn WriteTarget) {
        if h.is_pane() {
            h.redraw();
        }
    }

    /// Sets the cursor, -1 leaving a coordinate (screen_write_set_cursor).
    fn set_cursor(&mut self, h: &mut dyn WriteTarget, cx: i32, cy: i32) {
        let s = h.screen();
        if cx != -1 && cx as u32 == s.cx && cy != -1 && cy as u32 == s.cy {
            return;
        }
        if cx != -1 {
            let mut cx = cx as u32;
            if cx > s.size_x() {
                // The last column is allowed.
                cx = s.size_x() - 1;
            }
            s.cx = cx;
        }
        if cy != -1 {
            s.cy = (cy as u32).min(s.size_y() - 1);
        }
        let lsx = s.line_size_x(s.cy);
        if s.cx > lsx {
            s.cx = lsx - 1;
        }
        if h.is_pane() {
            h.cursor_moved();
        }
    }

    /// Takes the numbers for a command, starting the client's synchronized update first if
    /// this write hasn't (screen_write_initctx).
    fn initctx(&mut self, h: &mut dyn WriteTarget, sync: u32) -> Base {
        let s = h.screen();
        let base = Base {
            ocx: s.cx,
            ocy: s.cy,
            orupper: s.rupper,
            orlower: s.rlower,
            sx: s.size_x(),
            sy: s.size_y(),
        };
        if !self.synced {
            // The active pane or an overlay uses a synchronized update only when asked (a
            // command moving the cursor); another pane always, since the cursor must move.
            let num = if h.is_pane() {
                if !h.is_active_pane() {
                    1
                } else {
                    sync
                }
            } else {
                0x10 | sync
            };
            self.emit(
                h,
                TtyCmd::SyncStart,
                base,
                None,
                false,
                num,
                0,
                DataRef::None,
                false,
            );
            self.synced = true;
        }
        base
    }

    #[allow(clippy::too_many_arguments)]
    fn emit(
        &mut self,
        h: &mut dyn WriteTarget,
        cmd: TtyCmd,
        b: Base,
        cell: Option<Cell>,
        wrapped: bool,
        num: u32,
        bg: i32,
        data: DataRef<'_>,
        allow_invisible_panes: bool,
    ) {
        let s = h.screen();
        let data = match data {
            DataRef::None => CtxData::None,
            DataRef::Cells { y, x, n } => {
                let line = &s.write_list.as_ref().unwrap()[y as usize].data;
                CtxData::Bytes(line[x as usize..(x + n) as usize].to_vec())
            }
            DataRef::Selection { flags, data } => CtxData::Selection {
                flags: flags.to_string(),
                data: data.to_vec(),
            },
            DataRef::Raw(r) => CtxData::Bytes(r.to_vec()),
            DataRef::Image(i) => CtxData::Image(ImageId(s.images.images[i].serial)),
        };
        let mut ctx = TtyCtx {
            target: CtxTarget::None,
            redraw: None,
            set_client: None,
            cell: cell.unwrap_or(DEFAULT_CELL),
            wrapped,
            num,
            data,
            allow_invisible_panes,
            ocx: b.ocx,
            ocy: b.ocy,
            orupper: b.orupper,
            orlower: b.orlower,
            xoff: 0,
            yoff: 0,
            rxoff: 0,
            ryoff: 0,
            sx: b.sx,
            sy: b.sy,
            bg: bg as u32,
            defaults: DEFAULT_CELL,
            bigger: false,
            wox: 0,
            woy: 0,
            wsx: 0,
            wsy: 0,
        };
        h.tty(cmd, &mut ctx);
    }

    fn send(&mut self, h: &mut dyn WriteTarget, cmd: TtyCmd, b: Base, num: u32, bg: i32) {
        self.emit(h, cmd, b, None, false, num, bg, DataRef::None, false);
    }

    /// Resets the screen's state (screen_write_reset).
    pub fn reset(&mut self, h: &mut dyn WriteTarget) {
        h.screen().reset_tabs();
        let sy = h.screen().size_y();
        self.scroll_region(h, 0, sy - 1);
        h.screen().mode = mode::CURSOR | mode::WRAP;
        if super::extended_keys() == 2 {
            h.screen().mode = (h.screen().mode & !mode::EXTENDED_KEY_MODES) | mode::KEYS_EXTENDED;
        }
        self.clear_screen(h, 8);
        self.set_cursor(h, 0, 0);
    }

    /// Writes one byte as a character in a cell's style (screen_write_putc).
    pub fn putc(&mut self, h: &mut dyn WriteTarget, gcp: &Cell, ch: u8) {
        let mut gc = *gcp;
        gc.data = Utf8Data::one(ch);
        self.cell(h, &gc);
    }

    /// Writes text wrapped over at most `lines` lines between columns cx and cx+width; false
    /// if it didn't all fit (screen_write_text).
    pub fn text(
        &mut self,
        h: &mut dyn WriteTarget,
        cx: u32,
        width: u32,
        lines: u32,
        more: bool,
        gcp: &Cell,
        msg: &str,
    ) -> bool {
        let cy = h.screen().cy;
        let mut gc = *gcp;
        let text = utf8::fromcstr(msg);
        let at_end = |i: usize| i >= text.len();
        let is = |i: usize, c: u8| !at_end(i) && text[i].size == 1 && text[i].data[0] == c;
        let mut idx = 0usize;
        let mut left = (cx + width).wrapping_sub(h.screen().cx);
        loop {
            // The end of what fits on the line.
            let mut at = 0;
            let mut end = idx;
            while !at_end(end) {
                if is(end, b'\n') {
                    break;
                }
                if at + text[end].width as u32 > left {
                    break;
                }
                at += text[end].width as u32;
                end += 1;
            }
            // On a space that's the end; if not, walk back to one.
            let next;
            if at_end(end) {
                next = end;
            } else if is(end, b'\n') || is(end, b' ') {
                next = end + 1;
            } else {
                let mut i = end;
                while i > idx {
                    if is(i, b' ') {
                        break;
                    }
                    i -= 1;
                }
                if i != idx {
                    next = i + 1;
                    end = i;
                } else {
                    next = end;
                }
            }
            for ud in &text[idx..end] {
                gc.data.copy_from(ud);
                self.cell(h, &gc);
            }
            idx = next;
            if h.screen().cy == cy + lines - 1 || at_end(idx) {
                break;
            }
            let y = h.screen().cy + 1;
            self.cursor_move(h, cx as i32, y as i32, false);
            left = width;
        }
        // Fail on the last line with more to come or at the end, or if not all was written.
        if (h.screen().cy == cy + lines - 1 && (!more || h.screen().cx == cx + width))
            || !at_end(idx)
        {
            return false;
        }
        // Nothing more to come: to the next line. Otherwise stay, unless at the end.
        if !more || h.screen().cx == cx + width {
            let y = h.screen().cy + 1;
            self.cursor_move(h, cx as i32, y as i32, false);
        }
        true
    }

    /// Writes a string with no limit (screen_write_puts).
    pub fn puts(&mut self, h: &mut dyn WriteTarget, gcp: &Cell, msg: &str) {
        self.nputs(h, -1, gcp, msg);
    }

    /// Writes a string, at most `maxlen` columns (-1 none): \001 toggles the line drawing set,
    /// a newline goes to the next line, control characters are left out (screen_write_nputs).
    pub fn nputs(&mut self, h: &mut dyn WriteTarget, maxlen: i64, gcp: &Cell, msg: &str) {
        let mut gc = *gcp;
        let b = msg.as_bytes();
        let mut size: u64 = 0;
        let mut i = 0;
        while i < b.len() {
            if b[i] > 0x7f && gc.data.open(b[i]) == Utf8State::More {
                i += 1;
                if b.len() - i < gc.data.size as usize - 1 {
                    break;
                }
                let mut more;
                loop {
                    more = gc.data.append(b[i]);
                    if more != Utf8State::More {
                        break;
                    }
                    i += 1;
                }
                i += 1;
                if more != Utf8State::Done {
                    continue;
                }
                if maxlen > 0 && size + gc.data.width as u64 > maxlen as u64 {
                    while size < maxlen as u64 {
                        self.putc(h, &gc, b' ');
                        size += 1;
                    }
                    break;
                }
                size += gc.data.width as u64;
                self.cell(h, &gc);
            } else {
                if maxlen > 0 && size + 1 > maxlen as u64 {
                    break;
                }
                match b[i] {
                    1 => gc.attr ^= attr::CHARSET,
                    b'\n' => {
                        self.linefeed(h, false, 8);
                        self.carriage_return(h);
                    }
                    c if c == b'\t' || (c > 0x1f && c < 0x7f) => {
                        size += 1;
                        self.putc(h, &gc, c);
                    }
                    _ => {}
                }
                i += 1;
            }
        }
    }

    /// Copies part of another screen, no selection, into a big enough area
    /// (screen_write_fast_copy).
    pub fn fast_copy(
        &mut self,
        h: &mut dyn WriteTarget,
        src: &Screen,
        px: u32,
        py: u32,
        nx: u32,
        ny: u32,
    ) {
        if nx == 0 || ny == 0 {
            return;
        }
        let (cx, cy) = (h.screen().cx, h.screen().cy);
        let gd = &src.grid;
        let pane = h.is_pane();
        for yy in py..py + ny {
            if yy >= gd.hsize + gd.sy {
                break;
            }
            h.screen().cx = cx;
            let mut base = if pane { Some(self.initctx(h, 0)) } else { None };
            for xx in px..px + nx {
                let own = {
                    let s = h.screen();
                    s.grid.get_line(s.grid.hsize + s.cy).cellsize()
                };
                if xx >= gd.get_line(yy).cellsize() && h.screen().cx >= own {
                    break;
                }
                let gc = gd.get_cell(xx, yy);
                if xx + gc.data.width as u32 > px + nx {
                    break;
                }
                let (x, y) = (h.screen().cx, h.screen().cy);
                h.screen().grid.view_set_cell(x, y, &gc);
                if let Some(b) = &mut base {
                    let bb = *b;
                    self.emit(
                        h,
                        TtyCmd::Cell,
                        bb,
                        Some(gc),
                        false,
                        0,
                        -1,
                        DataRef::None,
                        false,
                    );
                    b.ocx += 1;
                }
                h.screen().cx += 1;
            }
            h.screen().cy += 1;
        }
        h.screen().cx = cx;
        h.screen().cy = cy;
    }

    /// A horizontal line, joined at either end if asked (screen_write_hline).
    pub fn hline(
        &mut self,
        h: &mut dyn WriteTarget,
        nx: u32,
        left: bool,
        right: bool,
        lines: BoxLines,
        border_gc: Option<&Cell>,
    ) {
        let (cx, cy) = (h.screen().cx, h.screen().cy);
        let mut gc = border_gc.copied().unwrap_or(DEFAULT_CELL);
        gc.attr |= attr::CHARSET;
        box_border_set(
            lines,
            if left {
                cell_type::LEFTJOIN
            } else {
                cell_type::LEFTRIGHT
            },
            &mut gc,
        );
        self.cell(h, &gc);
        box_border_set(lines, cell_type::LEFTRIGHT, &mut gc);
        for _ in 1..nx.saturating_sub(1) {
            self.cell(h, &gc);
        }
        box_border_set(
            lines,
            if right {
                cell_type::RIGHTJOIN
            } else {
                cell_type::LEFTRIGHT
            },
            &mut gc,
        );
        self.cell(h, &gc);
        self.set_cursor(h, cx as i32, cy as i32);
    }

    /// A vertical line, joined at either end if asked (screen_write_vline).
    pub fn vline(&mut self, h: &mut dyn WriteTarget, ny: u32, top: bool, bottom: bool) {
        let (cx, cy) = (h.screen().cx, h.screen().cy);
        let mut gc = DEFAULT_CELL;
        gc.attr |= attr::CHARSET;
        self.putc(h, &gc, if top { b'w' } else { b'x' });
        for i in 1..ny.saturating_sub(1) {
            self.set_cursor(h, cx as i32, (cy + i) as i32);
            self.putc(h, &gc, b'x');
        }
        self.set_cursor(h, cx as i32, (cy + ny - 1) as i32);
        self.putc(h, &gc, if bottom { b'v' } else { b'x' });
        self.set_cursor(h, cx as i32, cy as i32);
    }

    /// A menu: its box and title, its items (None a separator, a leading `-` dims one) and
    /// the choice highlighted (screen_write_menu; the menu's items and width given).
    #[allow(clippy::too_many_arguments)]
    pub fn menu(
        &mut self,
        h: &mut dyn WriteTarget,
        items: &[Option<&str>],
        width: u32,
        title: Option<&str>,
        choice: i32,
        lines: BoxLines,
        menu_gc: &Cell,
        border_gc: Option<&Cell>,
        choice_gc: &Cell,
        format_draw: FormatDraw<'_>,
    ) {
        let (cx, cy) = (h.screen().cx, h.screen().cy);
        let mut default_gc = *menu_gc;
        self.draw_box(
            h,
            width + 4,
            items.len() as u32 + 2,
            lines,
            border_gc,
            title,
            Some(&mut *format_draw),
        );
        for (i, name) in items.iter().enumerate() {
            let i = i as u32;
            let Some(name) = name else {
                self.cursor_move(h, cx as i32, (cy + 1 + i) as i32, false);
                self.hline(h, width + 4, true, true, lines, border_gc);
                continue;
            };
            let chosen = choice >= 0 && i == choice as u32 && !name.starts_with('-');
            let gc = if chosen { *choice_gc } else { default_gc };
            self.cursor_move(h, (cx + 1) as i32, (cy + 1 + i) as i32, false);
            for _ in 0..width + 2 {
                self.putc(h, &gc, b' ');
            }
            self.cursor_move(h, (cx + 2) as i32, (cy + 1 + i) as i32, false);
            if let Some(rest) = name.strip_prefix('-') {
                default_gc.attr |= attr::DIM;
                let g = if chosen { gc } else { default_gc };
                format_draw(self, h, &g, width, rest);
                default_gc.attr &= !attr::DIM;
                continue;
            }
            format_draw(self, h, &gc, width, name);
        }
        self.set_cursor(h, cx as i32, cy as i32);
    }

    /// A box, with a title in its top border if given (screen_write_box).
    pub fn draw_box(
        &mut self,
        h: &mut dyn WriteTarget,
        nx: u32,
        ny: u32,
        lines: BoxLines,
        gcp: Option<&Cell>,
        title: Option<&str>,
        format_draw: Option<FormatDraw<'_>>,
    ) {
        use cell_type::*;
        let (cx, cy) = (h.screen().cx, h.screen().cy);
        let mut gc = gcp.copied().unwrap_or(DEFAULT_CELL);
        gc.attr |= attr::CHARSET;
        gc.flags |= flag::NOPALETTE;

        let edge =
            |w: &mut Self, h: &mut dyn WriteTarget, l: usize, m: usize, r: usize, gc: &mut Cell| {
                box_border_set(lines, l, gc);
                w.cell(h, gc);
                box_border_set(lines, m, gc);
                for _ in 1..nx.saturating_sub(1) {
                    w.cell(h, gc);
                }
                box_border_set(lines, r, gc);
                w.cell(h, gc);
            };
        edge(self, h, TOPLEFT, LEFTRIGHT, TOPRIGHT, &mut gc);
        self.set_cursor(h, cx as i32, (cy + ny - 1) as i32);
        edge(self, h, BOTTOMLEFT, LEFTRIGHT, BOTTOMRIGHT, &mut gc);

        box_border_set(lines, TOPBOTTOM, &mut gc);
        for i in 1..ny.saturating_sub(1) {
            self.set_cursor(h, cx as i32, (cy + i) as i32);
            self.cell(h, &gc);
            self.set_cursor(h, (cx + nx - 1) as i32, (cy + i) as i32);
            self.cell(h, &gc);
        }

        if let (Some(title), Some(draw)) = (title, format_draw) {
            gc.attr &= !attr::CHARSET;
            self.cursor_move(h, (cx + 2) as i32, cy as i32, false);
            draw(self, h, &gc, nx.saturating_sub(4), title);
        }
        self.set_cursor(h, cx as i32, cy as i32);
    }

    /// A preview of another screen around its cursor, into a big enough cleared area
    /// (screen_write_preview).
    pub fn preview(&mut self, h: &mut dyn WriteTarget, src: &Screen, nx: u32, ny: u32) {
        let (cx, cy) = (h.screen().cx, h.screen().cy);
        let (mut px, mut py) = (0, 0);
        if src.mode & mode::CURSOR != 0 {
            px = src.cx.saturating_sub(nx / 3);
            if src.cx < nx / 3 {
                px = 0;
            }
            if px + nx > src.size_x() {
                px = if nx > src.size_x() {
                    0
                } else {
                    src.size_x() - nx
                };
            }
            py = if src.cy < ny / 3 { 0 } else { src.cy - ny / 3 };
            if py + ny > src.size_y() {
                py = if ny > src.size_y() {
                    0
                } else {
                    src.size_y() - ny
                };
            }
        }
        self.fast_copy(h, src, px, src.grid.hsize + py, nx, ny);
        if src.mode & mode::CURSOR != 0 {
            let mut gc = src.grid.view_get_cell(src.cx, src.cy);
            gc.attr |= attr::REVERSE;
            self.set_cursor(h, (cx + (src.cx - px)) as i32, (cy + (src.cy - py)) as i32);
            self.cell(h, &gc);
        }
    }

    /// screen_write_mode_set.
    pub fn mode_set(&mut self, h: &mut dyn WriteTarget, m: u32) {
        h.screen().mode |= m;
    }

    /// screen_write_mode_clear.
    pub fn mode_clear(&mut self, h: &mut dyn WriteTarget, m: u32) {
        h.screen().mode &= !m;
    }

    /// Starts synchronized output (screen_write_start_sync's screen part; the pane arms its
    /// 1 s timer, ending it with [`Screen::sync_expired`]).
    pub fn start_sync(&mut self, h: &mut dyn WriteTarget) {
        h.screen().mode |= mode::SYNC;
    }

    /// Stops synchronized output (screen_write_stop_sync's screen part; the pane stops its
    /// timer).
    pub fn stop_sync(&mut self, h: &mut dyn WriteTarget) {
        h.screen().mode &= !mode::SYNC;
    }

    /// screen_write_cursorup.
    pub fn cursor_up(&mut self, h: &mut dyn WriteTarget, ny: u32) {
        let s = h.screen();
        let (mut cx, mut cy) = (s.cx, s.cy);
        let mut ny = ny.max(1);
        if cy < s.rupper {
            ny = ny.min(cy);
        } else {
            ny = ny.min(cy - s.rupper);
        }
        if cx == s.size_x() {
            cx -= 1;
        }
        cy -= ny;
        self.set_cursor(h, cx as i32, cy as i32);
    }

    /// screen_write_cursordown.
    pub fn cursor_down(&mut self, h: &mut dyn WriteTarget, ny: u32) {
        let s = h.screen();
        let (mut cx, mut cy) = (s.cx, s.cy);
        let mut ny = ny.max(1);
        if cy > s.rlower {
            ny = ny.min(s.size_y() - 1 - cy);
        } else {
            ny = ny.min(s.rlower.wrapping_sub(cy));
        }
        if cx == s.size_x() {
            cx -= 1;
        } else if ny == 0 {
            return;
        }
        cy += ny;
        self.set_cursor(h, cx as i32, cy as i32);
    }

    /// screen_write_cursorright.
    pub fn cursor_right(&mut self, h: &mut dyn WriteTarget, nx: u32) {
        let s = h.screen();
        let (mut cx, cy) = (s.cx, s.cy);
        let lsx = s.line_size_x(cy);
        if cx > lsx - 1 {
            return;
        }
        let nx = nx.max(1).min(lsx - 1 - cx);
        if nx == 0 {
            return;
        }
        cx += nx;
        self.set_cursor(h, cx as i32, cy as i32);
    }

    /// screen_write_cursorleft.
    pub fn cursor_left(&mut self, h: &mut dyn WriteTarget, nx: u32) {
        let (cx, cy) = (h.screen().cx, h.screen().cy);
        let nx = nx.max(1).min(cx);
        if nx == 0 {
            return;
        }
        self.set_cursor(h, (cx - nx) as i32, cy as i32);
    }

    /// Back one, up to the end of the line above if this one wrapped there
    /// (screen_write_backspace).
    pub fn backspace(&mut self, h: &mut dyn WriteTarget) {
        let s = h.screen();
        let (mut cx, mut cy) = (s.cx, s.cy);
        if cx == 0 {
            if cy == 0 {
                return;
            }
            if s.grid.get_line(s.grid.hsize + cy - 1).flags & line_flag::WRAPPED != 0 {
                cy -= 1;
                cx = s.line_size_x(cy) - 1;
            }
        } else {
            cx -= 1;
        }
        self.set_cursor(h, cx as i32, cy as i32);
    }

    /// The VT100 alignment test: the screen filled with E (screen_write_alignmenttest).
    pub fn alignment_test(&mut self, h: &mut dyn WriteTarget) {
        let mut gc = DEFAULT_CELL;
        gc.data = Utf8Data::one(b'E');
        if h.screen().images.clear() {
            self.redraw(h);
        }
        let (sx, sy) = (h.screen().size_x(), h.screen().size_y());
        for yy in 0..sy {
            let hs = h.screen().grid.hsize;
            h.screen().grid.get_line_mut(hs + yy).flags &= !line_flag::SIZE;
            for xx in 0..sx {
                h.screen().grid.view_set_cell(xx, yy, &gc);
            }
        }
        self.set_cursor(h, 0, 0);
        h.screen().rupper = 0;
        h.screen().rlower = sy - 1;
        let b = self.initctx(h, 1);
        self.collect_clear(h, 0, sy - 1);
        self.send(h, TtyCmd::AlignmentTest, b, 0, -1);
    }

    /// The cursor line's size (DECDHL, DECDWL, DECSWL): a double line holds half the cells,
    /// those past the half lost (screen_write_linesize).
    pub fn line_size(&mut self, h: &mut dyn WriteTarget, size: u32) {
        let size = size as i32;
        let sx = h.screen().size_x();
        let y = h.screen().grid.hsize + h.screen().cy;
        if h.screen().grid.get_line(y).flags & line_flag::SIZE == size {
            return;
        }
        self.collect_flush(h, false);
        let gl = h.screen().grid.get_line_mut(y);
        gl.flags = (gl.flags & !line_flag::SIZE) | size;
        let half = {
            let s = h.screen();
            s.line_size_x(s.cy)
        };
        if half < sx {
            let cy = h.screen().cy;
            h.screen().grid.view_clear(half, cy, sx - half, 1, 8);
        }
        if h.screen().cx > half - 1 {
            self.set_cursor(h, (half - 1) as i32, -1);
        }
        self.redraw(h);
    }

    fn character_op(&mut self, h: &mut dyn WriteTarget, nx: u32, bg: i32, kind: TtyCmd) {
        let s = h.screen();
        let sx = s.size_x();
        let nx = nx.max(1).min(sx.saturating_sub(s.cx));
        if nx == 0 || s.cx > sx - 1 {
            return;
        }
        let (cx, cy) = (s.cx, s.cy);
        let area = if kind == TtyCmd::ClearCharacter {
            nx
        } else {
            sx - cx
        };
        if h.screen().images.check_cells(cx, cy, area, 1) {
            self.redraw(h);
        }
        let b = self.initctx(h, 0);
        match kind {
            TtyCmd::InsertCharacter => h.screen().grid.view_insert_cells(cx, cy, nx, bg),
            TtyCmd::DeleteCharacter => h.screen().grid.view_delete_cells(cx, cy, nx, bg),
            _ => h.screen().grid.view_clear(cx, cy, nx, 1, bg),
        }
        self.collect_flush(h, false);
        self.send(h, kind, b, nx, bg);
    }

    /// screen_write_insertcharacter.
    pub fn insert_character(&mut self, h: &mut dyn WriteTarget, nx: u32, bg: i32) {
        self.character_op(h, nx, bg, TtyCmd::InsertCharacter);
    }

    /// screen_write_deletecharacter.
    pub fn delete_character(&mut self, h: &mut dyn WriteTarget, nx: u32, bg: i32) {
        self.character_op(h, nx, bg, TtyCmd::DeleteCharacter);
    }

    /// screen_write_clearcharacter.
    pub fn clear_character(&mut self, h: &mut dyn WriteTarget, nx: u32, bg: i32) {
        self.character_op(h, nx, bg, TtyCmd::ClearCharacter);
    }

    fn line_op(&mut self, h: &mut dyn WriteTarget, ny: u32, bg: i32, insert: bool) {
        let s = h.screen();
        let sy = s.size_y();
        let ny = ny.max(1);
        let outside = s.cy < s.rupper || s.cy > s.rlower;
        let lower = if outside { sy - 1 } else { s.rlower };
        let delta = if insert { ny as i32 } else { -(ny as i32) };
        let cy = s.cy;
        if h.screen().images.move_rows(cy, lower, delta) {
            self.redraw(h);
        }
        let s = h.screen();
        let cmd = if insert {
            TtyCmd::InsertLine
        } else {
            TtyCmd::DeleteLine
        };
        if outside {
            let ny = ny.min(sy - s.cy);
            if ny == 0 {
                return;
            }
            let b = self.initctx(h, 1);
            if insert {
                h.screen().grid.view_insert_lines(cy, ny, bg);
            } else {
                h.screen().grid.view_delete_lines(cy, ny, bg);
            }
            self.collect_flush(h, false);
            self.send(h, cmd, b, ny, bg);
            return;
        }
        let ny = ny.min(s.rlower + 1 - s.cy);
        if ny == 0 {
            return;
        }
        let rlower = s.rlower;
        let b = self.initctx(h, 1);
        if insert {
            h.screen().grid.view_insert_lines_region(rlower, cy, ny, bg);
        } else {
            h.screen().grid.view_delete_lines_region(rlower, cy, ny, bg);
        }
        self.collect_flush(h, false);
        self.send(h, cmd, b, ny, bg);
    }

    /// screen_write_insertline.
    pub fn insert_line(&mut self, h: &mut dyn WriteTarget, ny: u32, bg: i32) {
        self.line_op(h, ny, bg, true);
    }

    /// screen_write_deleteline.
    pub fn delete_line(&mut self, h: &mut dyn WriteTarget, ny: u32, bg: i32) {
        self.line_op(h, ny, bg, false);
    }

    /// Clears the cursor line (screen_write_clearline).
    pub fn clear_line(&mut self, h: &mut dyn WriteTarget, bg: i32) {
        let sx = h.screen().size_x();
        let cy = h.screen().cy;
        let y = h.screen().grid.hsize + cy;
        let gl = h.screen().grid.get_line(y);
        if gl.cellsize() == 0 && colour_default(bg) {
            return;
        }
        if h.screen().images.check_line(cy, 1) {
            self.redraw(h);
        }
        let size = h.screen().grid.get_line(y).flags & line_flag::SIZE;
        h.screen().grid.view_clear(0, cy, sx, 1, bg);
        h.screen().grid.get_line_mut(y).flags |= size;
        self.collect_clear(h, cy, 1);
        let ci = CollectItem {
            x: 0,
            used: sx,
            kind: ItemKind::Clear,
            bg,
            ..std::mem::take(&mut self.item)
        };
        self.lines(h)[cy as usize].items.push(ci);
    }

    /// Clears from the cursor to the end of the line (screen_write_clearendofline).
    pub fn clear_end_of_line(&mut self, h: &mut dyn WriteTarget, bg: i32) {
        if h.screen().cx == 0 {
            self.clear_line(h, bg);
            return;
        }
        let sx = h.screen().size_x();
        let (cx, cy) = (h.screen().cx, h.screen().cy);
        let s = h.screen();
        let gl = s.grid.get_line(s.grid.hsize + cy);
        if cx > sx - 1 || (cx >= gl.cellsize() && colour_default(bg)) {
            return;
        }
        if h.screen().images.check_cells(cx, cy, sx - cx, 1) {
            self.redraw(h);
        }
        h.screen().grid.view_clear(cx, cy, sx - cx, 1, bg);
        let ci = CollectItem {
            x: cx,
            used: sx - cx,
            kind: ItemKind::Clear,
            bg,
            ..std::mem::take(&mut self.item)
        };
        self.collect_insert(h, ci);
    }

    /// Clears from the start of the line to the cursor (screen_write_clearstartofline).
    pub fn clear_start_of_line(&mut self, h: &mut dyn WriteTarget, bg: i32) {
        let sx = h.screen().size_x();
        let (cx, cy) = (h.screen().cx, h.screen().cy);
        if cx >= sx - 1 {
            self.clear_line(h, bg);
            return;
        }
        if h.screen().images.check_cells(0, cy, cx + 1, 1) {
            self.redraw(h);
        }
        if cx > sx - 1 {
            h.screen().grid.view_clear(0, cy, sx, 1, bg);
        } else {
            h.screen().grid.view_clear(0, cy, cx + 1, 1, bg);
        }
        let ci = CollectItem {
            x: 0,
            used: cx + 1,
            kind: ItemKind::Clear,
            bg,
            ..std::mem::take(&mut self.item)
        };
        self.collect_insert(h, ci);
    }

    /// Moves the cursor, -1 leaving a coordinate, inside the region if origin mode asks
    /// (screen_write_cursormove).
    pub fn cursor_move(&mut self, h: &mut dyn WriteTarget, px: i32, py: i32, origin: bool) {
        let s = h.screen();
        let mut py = py;
        let mut px = px;
        if origin && py != -1 && s.mode & mode::ORIGIN != 0 {
            if py as u32 > s.rlower - s.rupper {
                py = s.rlower as i32;
            } else {
                py += s.rupper as i32;
            }
        }
        if py != -1 && py as u32 > s.size_y() - 1 {
            py = (s.size_y() - 1) as i32;
        }
        let sx = s.line_size_x(if py == -1 { s.cy } else { py as u32 });
        if px != -1 && px as u32 > sx - 1 {
            px = (sx - 1) as i32;
        }
        self.set_cursor(h, px, py);
    }

    /// Up one, scrolling the region down at its top (screen_write_reverseindex).
    pub fn reverse_index(&mut self, h: &mut dyn WriteTarget, bg: i32) {
        let s = h.screen();
        if s.cy == s.rupper {
            let (u, l) = (s.rupper, s.rlower);
            if h.screen().images.move_rows(u, l, 1) {
                self.redraw(h);
            }
            h.screen().grid.view_scroll_region_down(u, l, bg);
            self.collect_flush(h, false);
            let b = self.initctx(h, 1);
            self.send(h, TtyCmd::ReverseIndex, b, 0, bg);
        } else if s.cy > 0 {
            let y = s.cy - 1;
            self.set_cursor(h, -1, y as i32);
        }
    }

    /// Sets the scroll region, the cursor to the top left (screen_write_scrollregion).
    pub fn scroll_region(&mut self, h: &mut dyn WriteTarget, rupper: u32, rlower: u32) {
        let last = h.screen().size_y() - 1;
        let (rupper, rlower) = (rupper.min(last), rlower.min(last));
        // It cannot be one line.
        if rupper >= rlower {
            return;
        }
        self.collect_flush(h, false);
        self.set_cursor(h, 0, 0);
        h.screen().rupper = rupper;
        h.screen().rlower = rlower;
    }

    /// A line feed, scrolling at the region's bottom (screen_write_linefeed).
    pub fn linefeed(&mut self, h: &mut dyn WriteTarget, wrapped: bool, bg: i32) {
        let y = h.screen().grid.hsize + h.screen().cy;
        if wrapped {
            h.screen().grid.get_line_mut(y).flags |= line_flag::WRAPPED;
        }
        if bg != self.bg {
            self.collect_flush(h, true);
            self.bg = bg;
        }
        let s = h.screen();
        let (rupper, rlower) = (s.rupper, s.rlower);
        if s.cy == s.rlower {
            let redraw = if rupper == 0 && rlower == s.size_y() - 1 {
                h.screen().images.scroll_up(1)
            } else {
                h.screen().images.move_rows(rupper, rlower, -1)
            };
            if redraw {
                self.redraw(h);
            }
            h.screen().grid.view_scroll_region_up(rupper, rlower, bg);
            self.collect_scroll(h, bg);
            self.scrolled += 1;
        } else if s.cy < s.size_y() - 1 {
            let y = s.cy + 1;
            self.set_cursor(h, -1, y as i32);
        }
    }

    /// Scrolls the region up (screen_write_scrollup).
    pub fn scroll_up(&mut self, h: &mut dyn WriteTarget, lines: u32, bg: i32) {
        let s = h.screen();
        let lines = if lines == 0 {
            1
        } else {
            lines.min(s.rlower - s.rupper + 1)
        };
        if bg != self.bg {
            self.collect_flush(h, true);
            self.bg = bg;
        }
        let s = h.screen();
        let (u, l) = (s.rupper, s.rlower);
        let redraw = if u == 0 && l == s.size_y() - 1 {
            h.screen().images.scroll_up(lines)
        } else {
            h.screen().images.move_rows(u, l, -(lines as i32))
        };
        if redraw {
            self.redraw(h);
        }
        for _ in 0..lines {
            h.screen().grid.view_scroll_region_up(u, l, bg);
            self.collect_scroll(h, bg);
        }
        self.scrolled += lines;
    }

    /// Scrolls the region down (screen_write_scrolldown).
    pub fn scroll_down(&mut self, h: &mut dyn WriteTarget, lines: u32, bg: i32) {
        let b = self.initctx(h, 1);
        let s = h.screen();
        let lines = if lines == 0 {
            1
        } else {
            lines.min(s.rlower - s.rupper + 1)
        };
        let (u, l) = (s.rupper, s.rlower);
        if h.screen().images.move_rows(u, l, lines as i32) {
            self.redraw(h);
        }
        for _ in 0..lines {
            h.screen().grid.view_scroll_region_down(u, l, bg);
        }
        self.collect_flush(h, false);
        self.send(h, TtyCmd::ScrollDown, b, lines, bg);
    }

    /// The cursor to the start of the line (screen_write_carriagereturn).
    pub fn carriage_return(&mut self, h: &mut dyn WriteTarget) {
        self.set_cursor(h, 0, -1);
    }

    /// Clears from the cursor to the end of the screen (screen_write_clearendofscreen).
    pub fn clear_end_of_screen(&mut self, h: &mut dyn WriteTarget, bg: i32) {
        let (sx, sy) = (h.screen().size_x(), h.screen().size_y());
        let (cx, cy) = (h.screen().cx, h.screen().cy);
        if h.screen().images.check_line(cy, sy - cy) {
            self.redraw(h);
        }
        let b = self.initctx(h, 1);
        // Into the history if it is on and the whole screen is cleared.
        if cx == 0
            && cy == 0
            && h.screen().grid.flags & GRID_HISTORY != 0
            && h.is_pane()
            && h.scroll_on_clear()
        {
            h.screen().grid.view_clear_history(bg);
        } else {
            if cx <= sx - 1 {
                h.screen().grid.view_clear(cx, cy, sx - cx, 1, bg);
            }
            h.screen().grid.view_clear(0, cy + 1, sx, sy - (cy + 1), bg);
        }
        self.collect_clear(h, cy + 1, sy - (cy + 1));
        self.collect_flush(h, false);
        self.send(h, TtyCmd::ClearEndOfScreen, b, 0, bg);
    }

    /// Clears from the start of the screen to the cursor (screen_write_clearstartofscreen).
    pub fn clear_start_of_screen(&mut self, h: &mut dyn WriteTarget, bg: i32) {
        let sx = h.screen().size_x();
        let (cx, cy) = (h.screen().cx, h.screen().cy);
        if h.screen().images.check_line(0, cy.wrapping_sub(1)) {
            self.redraw(h);
        }
        let b = self.initctx(h, 1);
        if cy > 0 {
            h.screen().grid.view_clear(0, 0, sx, cy, bg);
        }
        if cx > sx - 1 {
            h.screen().grid.view_clear(0, cy, sx, 1, bg);
        } else {
            h.screen().grid.view_clear(0, cy, cx + 1, 1, bg);
        }
        self.collect_clear(h, 0, cy);
        self.collect_flush(h, false);
        self.send(h, TtyCmd::ClearStartOfScreen, b, 0, bg);
    }

    /// Clears the screen, into the history if asked (screen_write_clearscreen).
    pub fn clear_screen(&mut self, h: &mut dyn WriteTarget, bg: i32) {
        let (sx, sy) = (h.screen().size_x(), h.screen().size_y());
        if h.screen().images.clear() {
            self.redraw(h);
        }
        let b = self.initctx(h, 1);
        if h.screen().grid.flags & GRID_HISTORY != 0 && h.is_pane() && h.scroll_on_clear() {
            h.screen().grid.view_clear_history(bg);
        } else {
            h.screen().grid.view_clear(0, 0, sx, sy, bg);
        }
        self.collect_clear(h, 0, sy);
        self.send(h, TtyCmd::ClearScreen, b, 0, bg);
    }

    /// screen_write_clearhistory.
    pub fn clear_history(&mut self, h: &mut dyn WriteTarget) {
        h.screen().grid.clear_history();
    }

    /// Asks for a full redraw (screen_write_fullredraw).
    pub fn full_redraw(&mut self, h: &mut dyn WriteTarget) {
        self.collect_flush(h, false);
        self.initctx(h, 1);
        h.redraw();
    }

    /// Trims a line's runs where a new one goes; the index to insert before
    /// (screen_write_collect_trim).
    fn collect_trim(
        &mut self,
        h: &mut dyn WriteTarget,
        y: u32,
        x: u32,
        used: u32,
        wrapped: &mut bool,
    ) -> Option<usize> {
        let items = &mut self.lines(h)[y as usize].items;
        let (sx, ex) = (x, (x + used).wrapping_sub(1));
        let mut i = 0;
        while i < items.len() {
            let ci = &mut items[i];
            let (csx, cex) = (ci.x, (ci.x + ci.used).wrapping_sub(1));
            if cex < sx {
                // Entirely before.
                i += 1;
                continue;
            }
            if csx > ex {
                // Entirely after.
                return Some(i);
            }
            if csx >= sx && cex <= ex {
                // Entirely inside.
                let ci = items.remove(i);
                if csx == 0 && ci.wrapped {
                    *wrapped = true;
                }
                continue;
            }
            if csx < sx && cex >= sx && cex <= ex {
                // Under the start.
                ci.used = sx - csx;
                i += 1;
                continue;
            }
            if cex > ex && csx >= sx && csx <= ex {
                // Covers the end.
                ci.x = ex + 1;
                ci.used = cex - ex;
                return Some(i);
            }
            // Covers both sides.
            let ci2 = CollectItem {
                kind: ci.kind,
                bg: ci.bg,
                gc: ci.gc,
                x: ex + 1,
                used: cex - ex,
                wrapped: false,
            };
            ci.used = sx - csx;
            items.insert(i + 1, ci2);
            return Some(i + 1);
        }
        None
    }

    /// Clears the runs of lines y to y+n (screen_write_collect_clear).
    fn collect_clear(&mut self, h: &mut dyn WriteTarget, y: u32, n: u32) {
        let lines = self.lines(h);
        for i in y..y.wrapping_add(n) {
            if let Some(l) = lines.get_mut(i as usize) {
                l.items.clear();
            }
        }
    }

    /// Scrolls the collected lines up (screen_write_collect_scroll).
    fn collect_scroll(&mut self, h: &mut dyn WriteTarget, bg: i32) {
        let (u, l, sx) = (
            h.screen().rupper as usize,
            h.screen().rlower as usize,
            h.screen().size_x(),
        );
        let lines = self.lines(h);
        lines[u].items.clear();
        lines[u..=l].rotate_left(1);
        lines[l].items = vec![CollectItem {
            x: 0,
            used: sx,
            kind: ItemKind::Clear,
            bg,
            ..Default::default()
        }];
    }

    /// Draws what is collected: the scroll first, then each line's runs
    /// (screen_write_collect_flush).
    fn collect_flush(&mut self, h: &mut dyn WriteTarget, scroll_only: bool) {
        if h.screen().mode & mode::SYNC != 0 {
            for l in self.lines(h) {
                l.items.clear();
            }
            return;
        }
        if self.scrolled != 0 {
            let s = h.screen();
            self.scrolled = self.scrolled.min(s.rlower - s.rupper + 1);
            let b = self.initctx(h, 1);
            let (n, bg) = (self.scrolled, self.bg);
            self.send(h, TtyCmd::ScrollUp, b, n, bg);
            if h.is_pane() {
                h.redraw_scrollbar();
            }
        }
        self.scrolled = 0;
        self.bg = 8;
        if scroll_only {
            return;
        }
        let (cx, cy) = (h.screen().cx, h.screen().cy);
        for y in 0..h.screen().size_y() {
            let items = std::mem::take(&mut self.lines(h)[y as usize].items);
            let mut last = u32::MAX;
            for ci in items {
                if last != u32::MAX && ci.x <= last {
                    panic!("collect list not in order: {} <= {}", ci.x, last);
                }
                self.set_cursor(h, ci.x as i32, y as i32);
                if ci.kind == ItemKind::Clear {
                    let b = self.initctx(h, 1);
                    self.send(h, TtyCmd::ClearCharacter, b, ci.used, ci.bg);
                } else {
                    let b = self.initctx(h, 0);
                    let data = DataRef::Cells {
                        y,
                        x: ci.x,
                        n: ci.used,
                    };
                    self.emit(
                        h,
                        TtyCmd::Cells,
                        b,
                        Some(ci.gc),
                        ci.wrapped,
                        ci.used,
                        -1,
                        data,
                        false,
                    );
                }
                last = ci.x;
            }
        }
        h.screen().cx = cx;
        h.screen().cy = cy;
    }

    /// Inserts a run on the cursor line (screen_write_collect_insert).
    fn collect_insert(&mut self, h: &mut dyn WriteTarget, mut ci: CollectItem) {
        let cy = h.screen().cy;
        let before = self.collect_trim(h, cy, ci.x, ci.used, &mut ci.wrapped);
        let items = &mut self.lines(h)[cy as usize].items;
        match before {
            None => items.push(ci),
            Some(i) => items.insert(i, ci),
        }
    }

    /// Finishes the run being collected: stores it in the grid, erasing any wide character it
    /// cuts in half (screen_write_collect_end).
    pub fn collect_end(&mut self, h: &mut dyn WriteTarget) {
        if self.item.used == 0 {
            return;
        }
        let mut ci = std::mem::take(&mut self.item);
        let (cx, cy) = (h.screen().cx, h.screen().cy);
        ci.x = cx;
        let (used, cgc) = (ci.used, ci.gc);
        self.collect_insert(h, ci);

        let mut bci = None;
        if cx != 0 {
            let mut xx = cx;
            let mut gc = DEFAULT_CELL;
            while xx > 0 {
                gc = h.screen().grid.view_get_cell(xx, cy);
                if gc.flags & flag::PADDING == 0 {
                    break;
                }
                h.screen().grid.view_set_cell(xx, cy, &DEFAULT_CELL);
                xx -= 1;
            }
            if xx != cx {
                if xx == 0 {
                    gc = h.screen().grid.view_get_cell(0, cy);
                }
                if gc.data.width > 1 || gc.flags & flag::PADDING != 0 {
                    h.screen().grid.view_set_cell(xx, cy, &DEFAULT_CELL);
                }
                bci = Some(CollectItem {
                    kind: ItemKind::Clear,
                    x: xx,
                    bg: 8,
                    used: cx - xx,
                    ..Default::default()
                });
            }
        }

        if h.screen().images.check_area(cx, cy, used, 1) {
            self.redraw(h);
        }
        let data: Vec<u8> =
            self.lines(h)[cy as usize].data[cx as usize..(cx + used) as usize].to_vec();
        h.screen().grid.view_set_cells(cx, cy, &cgc, &data);
        if let Some(b) = bci {
            self.collect_insert(h, b);
        }
        self.set_cursor(h, (cx + used) as i32, -1);

        let ncx = h.screen().cx;
        let mut xx = ncx;
        while xx < h.screen().size_x() {
            if h.screen().grid.view_get_cell(xx, cy).flags & flag::PADDING == 0 {
                break;
            }
            h.screen().grid.view_set_cell(xx, cy, &DEFAULT_CELL);
            xx += 1;
        }
        if xx != ncx {
            let aci = CollectItem {
                kind: ItemKind::Clear,
                x: ncx,
                bg: 8,
                used: xx - ncx,
                ..Default::default()
            };
            self.collect_insert(h, aci);
        }
    }

    /// Writes a character, collecting it if plain (screen_write_collect_add).
    pub fn collect_add(&mut self, h: &mut dyn WriteTarget, gc: &Cell) {
        let s = h.screen();
        let sx = s.line_size_x(s.cy);
        // input.c ends the collection at anything not a plain character, so the style needn't
        // be checked.
        let collect = !(gc.data.width != 1
            || gc.data.size != 1
            || gc.data.data[0] >= 0x7f
            || gc.flags & flag::TAB != 0
            || gc.attr & attr::CHARSET != 0
            || s.mode & mode::WRAP == 0
            || s.mode & mode::INSERT != 0
            || s.sel.is_some());
        if !collect {
            self.collect_end(h);
            self.collect_flush(h, false);
            self.cell(h, gc);
            return;
        }
        if s.cx > sx - 1 || self.item.used > sx - 1 - s.cx {
            self.collect_end(h);
        }
        if h.screen().cx > sx - 1 {
            self.item.wrapped = true;
            self.linefeed(h, true, 8);
            self.set_cursor(h, 0, -1);
        }
        if self.item.used == 0 {
            self.item.gc = *gc;
        }
        let (cx, cy, used) = (h.screen().cx, h.screen().cy, self.item.used);
        let size_x = h.screen().size_x() as usize;
        let line = &mut self.lines(h)[cy as usize];
        if line.data.len() < size_x {
            line.data.resize(size_x, 0);
        }
        line.data[(cx + used) as usize] = gc.data.data[0];
        self.item.used += 1;
    }

    /// Writes a cell (screen_write_cell).
    pub fn cell(&mut self, h: &mut dyn WriteTarget, gc: &Cell) {
        // Padding cells are ignored.
        if gc.flags & flag::PADDING != 0 {
            return;
        }
        // Combining with the cell before.
        if self.combine(h, gc) {
            return;
        }
        // Any scrolling first.
        self.collect_flush(h, true);

        let width = gc.data.width as u32;
        let s = h.screen();
        let mut sx = s.line_size_x(s.cy);
        let sy = s.size_y();
        let mut skip = true;
        let mut redraw = false;

        // A character that doesn't fit is ignored.
        if s.mode & mode::WRAP == 0
            && width > 1
            && (width > sx || (s.cx != sx && s.cx > sx - width))
        {
            return;
        }
        // In insert mode, room for the cells.
        if s.mode & mode::INSERT != 0 {
            let (cx, cy) = (s.cx, s.cy);
            h.screen().grid.view_insert_cells(cx, cy, width, 8);
            skip = false;
        }
        // Wrap if it doesn't fit on the line.
        if h.screen().mode & mode::WRAP != 0 && h.screen().cx > sx.wrapping_sub(width) {
            self.linefeed(h, true, 8);
            self.set_cursor(h, 0, -1);
            self.collect_flush(h, false);
            sx = {
                let s = h.screen();
                s.line_size_x(s.cy)
            };
        }
        // The cursor must be in range.
        if h.screen().cx > sx.wrapping_sub(width) || h.screen().cy > sy - 1 {
            return;
        }
        let mut b = self.initctx(h, 0);

        // Overwriting UTF-8 characters.
        let (cx, cy) = (h.screen().cx, h.screen().cy);
        let y = h.screen().grid.hsize + cy;
        if h.screen().grid.get_line(y).flags & line_flag::EXTENDED != 0 {
            let now = h.screen().grid.view_get_cell(cx, cy);
            if self.overwrite(h, &now, width) {
                redraw = true;
                skip = false;
            }
        }
        // A wide character's padding: there is room already.
        for xx in cx + 1..cx + width {
            h.screen().grid.view_set_padding(xx, cy);
            skip = false;
        }
        // No change, no draw.
        if skip {
            let gl = h.screen().grid.get_line(y);
            if cx >= gl.cellsize() {
                skip = gc.equals(&DEFAULT_CELL);
            } else {
                let gce = gl.celldata[cx as usize];
                skip = !(gce.flags & flag::EXTENDED != 0
                    || gc.flags != gce.flags
                    || gc.attr != gce.attr() as u16
                    || gc.fg != gce.fg() as i32
                    || gc.bg != gce.bg() as i32
                    || gc.data.width != 1
                    || gc.data.size != 1
                    || gce.ch() != gc.data.data[0]);
            }
        }
        // The selected flag, and the cell.
        let selected = h.screen().check_selection(cx, cy);
        if selected && gc.flags & flag::SELECTED == 0 {
            let mut t = *gc;
            t.flags |= flag::SELECTED;
            h.screen().grid.view_set_cell(cx, cy, &t);
        } else if !selected && gc.flags & flag::SELECTED != 0 {
            let mut t = *gc;
            t.flags &= !flag::SELECTED;
            h.screen().grid.view_set_cell(cx, cy, &t);
        } else if !skip {
            h.screen().grid.view_set_cell(cx, cy, gc);
        }
        if selected {
            skip = false;
        }
        // The cursor: not wrapping, it stays on the last character to replace it.
        let not_wrap = u32::from(h.screen().mode & mode::WRAP == 0);
        if cx <= sx.wrapping_sub(not_wrap).wrapping_sub(width) && sx >= not_wrap + width {
            self.set_cursor(h, (cx + width) as i32, -1);
        } else {
            self.set_cursor(h, (sx - not_wrap) as i32, -1);
        }
        // Room for it in insert mode.
        if h.screen().mode & mode::INSERT != 0 {
            self.collect_flush(h, false);
            self.send(h, TtyCmd::InsertCharacter, b, width, -1);
        }
        // To the terminal.
        if !skip && h.screen().mode & mode::SYNC == 0 {
            let cell = if selected {
                h.screen().select_cell(gc).unwrap_or(*gc)
            } else {
                *gc
            };
            b.ocx = b.ocx.min(u32::MAX);
            self.emit(
                h,
                TtyCmd::Cell,
                b,
                Some(cell),
                false,
                if redraw { 2 } else { 0 },
                -1,
                DataRef::None,
                false,
            );
        }
    }

    /// Combines a zero-width character, a modifier or the like onto the cell before; whether
    /// it was taken (screen_write_combine).
    fn combine(&mut self, h: &mut dyn WriteTarget, gc: &Cell) -> bool {
        let ud = &gc.data;
        let (mut cx, cy) = (h.screen().cx, h.screen().cy);
        // U+3164 HANGUL FILLER is ignored entirely.
        if ud.is_hangul_filler() {
            return true;
        }
        // A character that makes no sense alone is dropped if it can't combine.
        let mut force_wide = false;
        let zero_width = if ud.is_zwj() {
            true
        } else if ud.is_vs() {
            if super::variation_selector_always_wide() {
                force_wide = true;
            }
            true
        } else {
            ud.width == 0
        };
        // Nothing combines an empty character or at the left.
        if ud.size < 2 || cx == 0 {
            return zero_width;
        }
        let gd = &h.screen().grid;
        let mut n = 1;
        let mut last = gd.view_get_cell(cx - n, cy);
        if cx != 1 && last.flags & flag::PADDING != 0 {
            n = 2;
            last = gd.view_get_cell(cx - n, cy);
        }
        if n != last.data.width as u32 || last.flags & flag::PADDING != 0 {
            return zero_width;
        }
        // Combine a Hangul Jamo, a zero width character, a modifier, or after a ZWJ.
        if !zero_width {
            match utf8::hanguljamo_check_state(&last.data, ud) {
                HangulJamoState::NotComposable => return true,
                HangulJamoState::Choseong => return false,
                HangulJamoState::Composable => {}
                HangulJamoState::NotHangulJamo => {
                    if utf8::should_combine(&last.data, ud) || utf8::should_combine(ud, &last.data)
                    {
                        force_wide = true;
                    } else if !last.data.has_zwj() {
                        return false;
                    }
                }
            }
        }
        // Too long once combined.
        if last.data.size as usize + ud.size as usize > utf8::UTF8_SIZE {
            return false;
        }
        self.collect_flush(h, false);

        let at = last.data.size as usize;
        last.data.data[at..at + ud.size as usize].copy_from_slice(ud.bytes());
        last.data.size += ud.size;

        // Modifiers and the variation selector make it two wide.
        if last.data.width == 1 && force_wide {
            last.data.width = 2;
            n = 2;
            cx += 1;
        } else {
            force_wide = false;
        }
        h.screen().grid.view_set_cell(cx - n, cy, &last);
        if force_wide {
            h.screen().grid.view_set_padding(cx - 1, cy);
        }
        // Redraw it; made two wide, the terminal's cursor is reset too, since whether it took
        // the character as one or two wide is unknown.
        self.set_cursor(h, (cx - n) as i32, cy as i32);
        let b = self.initctx(h, 0);
        self.emit(
            h,
            TtyCmd::Cell,
            b,
            Some(last),
            false,
            force_wide as u32,
            -1,
            DataRef::None,
            false,
        );
        self.set_cursor(h, cx as i32, cy as i32);
        true
    }

    /// Overwriting a wide character or its padding clears every cell it covered
    /// (screen_write_overwrite); whether any was.
    fn overwrite(&mut self, h: &mut dyn WriteTarget, gc: &Cell, width: u32) -> bool {
        let (cx, cy, sx) = (h.screen().cx, h.screen().cy, h.screen().size_x());
        let gd = &mut h.screen().grid;
        let mut done = false;
        if gc.flags & flag::PADDING != 0 {
            // Padding: clear back to its character (this cell is written later anyway).
            let mut xx = cx + 1;
            loop {
                xx -= 1;
                if xx == 0 {
                    break;
                }
                if gd.view_get_cell(xx, cy).flags & flag::PADDING == 0 {
                    break;
                }
                gd.view_set_cell(xx, cy, &DEFAULT_CELL);
            }
            gd.view_set_cell(xx, cy, &DEFAULT_CELL);
            done = true;
        }
        // The padding of characters the new one covers.
        if width != 1 || gc.data.width != 1 || gc.flags & flag::PADDING != 0 {
            let mut xx = cx + width - 1;
            loop {
                xx += 1;
                if xx >= sx {
                    break;
                }
                if gd.view_get_cell(xx, cy).flags & flag::PADDING == 0 {
                    break;
                }
                if gc.flags & flag::TAB != 0 {
                    let mut t = *gc;
                    t.data = Utf8Data::one(b' ');
                    gd.view_set_cell(xx, cy, &t);
                } else {
                    gd.view_set_cell(xx, cy, &DEFAULT_CELL);
                }
                done = true;
            }
        }
        done
    }

    /// Sets the terminal's clipboard (screen_write_setselection).
    pub fn set_selection(&mut self, h: &mut dyn WriteTarget, flags: &str, data: &[u8]) {
        let b = self.initctx(h, 0);
        let len = data.len() as u32;
        self.emit(
            h,
            TtyCmd::SetSelection,
            b,
            None,
            false,
            len,
            -1,
            DataRef::Selection { flags, data },
            false,
        );
    }

    /// Sends bytes to the terminal as they are (screen_write_rawstring).
    pub fn raw_string(
        &mut self,
        h: &mut dyn WriteTarget,
        data: &[u8],
        allow_invisible_panes: bool,
    ) {
        let b = self.initctx(h, 0);
        let len = data.len() as u32;
        self.emit(
            h,
            TtyCmd::RawString,
            b,
            None,
            false,
            len,
            -1,
            DataRef::Raw(data),
            allow_invisible_panes,
        );
    }

    /// Places an image at the cursor for the program to keep (kitty graphics): cut to the
    /// screen, never scrolling it, and drawn now. The cursor moves just right of its last row
    /// unless told to stay. The program's pixels stay with it unless it was cut
    /// (screen_write_placeimage).
    #[allow(clippy::too_many_arguments)]
    pub fn place_image(
        &mut self,
        h: &mut dyn WriteTarget,
        si: SixelImage,
        id: u32,
        placement: u32,
        stay: bool,
        pixels: Option<&[u8]>,
        pw: u32,
        ph: u32,
        bpp: u32,
    ) {
        let (cx, cy) = (h.screen().cx, h.screen().cy);
        let (mut x, mut y) = si.size_in_cells();
        let sx = h.screen().size_x() - cx;
        let sy = h.screen().size_y() - cy;
        let mut si = si;
        let mut pixels = pixels;
        if x > sx || y > sy {
            let Some(new) = si.scale(0, 0, 0, 0, x.min(sx), y.min(sy), true) else {
                return;
            };
            si = new;
            (x, y) = si.size_in_cells();
            pixels = None;
        }
        self.collect_flush(h, false);
        let b = self.initctx(h, 0);
        let (i, replaced) = h.screen().images.place(si, cx, cy, id, placement);
        if let Some(p) = pixels {
            let n = (pw as usize * ph as usize * bpp as usize).min(p.len());
            let im = &mut h.screen().images.images[i];
            im.pixels = Some(p[..n].to_vec());
            im.pwidth = pw;
            im.pheight = ph;
            im.pbpp = bpp;
            im.pcols = x;
            im.prows = y;
        }
        if replaced {
            self.redraw(h);
        }
        self.emit(
            h,
            TtyCmd::SixelImage,
            b,
            None,
            false,
            0,
            -1,
            DataRef::Image(i),
            false,
        );
        if !stay {
            self.cursor_move(h, (cx + x) as i32, (cy + y - 1) as i32, false);
        }
    }

    /// Keeps an image as a virtual placement, shown where the program writes placeholders
    /// (screen_write_placeimage_virtual).
    #[allow(clippy::too_many_arguments)]
    pub fn place_image_virtual(
        &mut self,
        h: &mut dyn WriteTarget,
        si: SixelImage,
        id: u32,
        pixels: Option<&[u8]>,
        pw: u32,
        ph: u32,
        bpp: u32,
        cols: u32,
        rows: u32,
    ) {
        h.screen()
            .images
            .virtual_place(si, id, pixels, pw, ph, bpp, cols, rows);
        self.redraw(h);
    }

    /// Deletes placed images, those with an ID or all, virtual ones too
    /// (screen_write_deleteimages).
    pub fn delete_images(&mut self, h: &mut dyn WriteTarget, all: bool, id: u32) {
        let mut redraw = h.screen().images.delete(all, id);
        redraw |= h.screen().images.virtual_delete(all, id);
        if redraw {
            self.redraw(h);
        }
    }

    /// Writes a sixel image at the cursor, scrolling to make room (screen_write_sixelimage).
    pub fn sixel_image(&mut self, h: &mut dyn WriteTarget, si: SixelImage, bg: i32) {
        let (sx_s, sy_s) = (h.screen().size_x(), h.screen().size_y());
        let cy = h.screen().cy;
        let cx = h.screen().cx;
        if sy_s == 1 {
            return;
        }
        let (mut x, mut y) = si.size_in_cells();
        let mut si = si;
        if x > sx_s || y > sy_s - 1 {
            let sx = if x > sx_s - cx { sx_s - cx } else { x };
            let sy = y.min(sy_s - 1);
            let Some(new) = si.scale(0, 0, 0, y - sy, sx, sy, true) else {
                return;
            };
            (x, y) = new.size_in_cells();
            si = new;
        }
        let _ = x;
        let sy = sy_s - cy;
        if sy <= y {
            let lines = y - sy + 1;
            if h.screen().images.scroll_up(lines) {
                self.redraw(h);
            }
            for _ in 0..lines {
                h.screen().grid.view_scroll_region_up(0, sy_s - 1, bg);
                self.collect_scroll(h, bg);
            }
            self.scrolled += lines;
            if lines > cy {
                self.cursor_move(h, -1, 0, false);
            } else {
                self.cursor_move(h, -1, (cy - lines) as i32, false);
            }
        }
        self.collect_flush(h, false);
        let b = self.initctx(h, 0);
        let (ncx, ncy) = (h.screen().cx, h.screen().cy);
        let i = h.screen().images.store(si, ncx, ncy);
        self.emit(
            h,
            TtyCmd::SixelImage,
            b,
            None,
            false,
            0,
            -1,
            DataRef::Image(i),
            false,
        );
        self.cursor_move(h, 0, (cy + y) as i32, false);
    }

    /// The alternate screen on (screen_write_alternateon).
    pub fn alternate_on(&mut self, h: &mut dyn WriteTarget, gc: &Cell, cursor: bool) {
        if h.is_pane() && !h.alternate_screen() {
            return;
        }
        self.collect_flush(h, false);
        h.screen().alternate_on(gc, cursor);
        if h.is_pane() {
            h.alternate_changed();
        }
        self.initctx(h, 1);
        h.redraw();
    }

    /// The alternate screen off (screen_write_alternateoff); the saved cell to `gc`.
    pub fn alternate_off(&mut self, h: &mut dyn WriteTarget, gc: Option<&mut Cell>, cursor: bool) {
        if h.is_pane() && !h.alternate_screen() {
            return;
        }
        self.collect_flush(h, false);
        h.screen().alternate_off(gc, cursor);
        if h.is_pane() {
            h.alternate_changed();
        }
        self.initctx(h, 1);
        h.redraw();
    }
}

/// A screen of an image's fallback: a box of `~` in the line drawing set
/// (sixel_to_screen).
pub fn sixel_to_screen(si: &SixelImage) -> Screen {
    let (sx, sy) = si.size_in_cells();
    let mut s = Screen::new(sx, sy, 0);
    let mut gc = DEFAULT_CELL;
    gc.attr |= attr::CHARSET | attr::DIM;
    gc.data = Utf8Data::one(b'~');
    {
        let h: &mut dyn WriteTarget = &mut OwnScreen(&mut s);
        let mut w = ScreenWrite::start(h);
        if sx == 1 || sy == 1 {
            for y in 0..sy {
                for x in 0..sx {
                    h.screen().grid.view_set_cell(x, y, &gc);
                }
            }
        } else {
            w.draw_box(h, sx, sy, BoxLines::Default, None, None, None);
            for y in 1..sy - 1 {
                for x in 1..sx - 1 {
                    h.screen().grid.view_set_cell(x, y, &gc);
                }
            }
        }
        w.stop(h);
    }
    s
}

/// Copies lines within a grid, used where a writer moves lines it owns.
pub fn duplicate_within(gd: &mut grid::Grid, dy: u32, sy: u32, ny: u32) {
    grid::duplicate_lines_within(gd, dy, sy, ny);
}

#[cfg(test)]
mod tests {
    use super::*;

    /// A pane that records what reaches its terminals.
    struct Rec {
        s: Screen,
        cmds: Vec<(TtyCmd, u32, u32, u32, String)>,
        redraws: u32,
    }
    impl Rec {
        fn new(s: Screen) -> Self {
            Rec {
                s,
                cmds: Vec::new(),
                redraws: 0,
            }
        }
    }
    impl WriteTarget for Rec {
        fn screen(&mut self) -> &mut Screen {
            &mut self.s
        }
        fn is_pane(&self) -> bool {
            true
        }
        fn is_active_pane(&self) -> bool {
            true
        }
        fn tty(&mut self, cmd: TtyCmd, ctx: &mut TtyCtx) {
            let text = match &ctx.data {
                CtxData::Bytes(c) => String::from_utf8_lossy(c).into_owned(),
                _ => String::from_utf8_lossy(ctx.cell.data.bytes()).into_owned(),
            };
            self.cmds.push((cmd, ctx.ocx, ctx.ocy, ctx.num, text));
        }
        fn redraw(&mut self) {
            self.redraws += 1;
        }
    }

    fn plain(s: &str) -> Vec<Cell> {
        utf8::fromcstr(s)
            .into_iter()
            .map(|ud| Cell {
                data: ud,
                ..DEFAULT_CELL
            })
            .collect()
    }

    fn row(s: &Screen, y: u32) -> String {
        s.grid
            .view_string_cells(0, y, s.size_x())
            .trim_end()
            .to_string()
    }

    fn write(s: &mut Screen, f: impl FnOnce(&mut ScreenWrite, &mut dyn WriteTarget)) {
        ScreenWrite::with(&mut OwnScreen(s), f);
    }

    #[test]
    fn collected_text_is_one_run() {
        let mut rec = Rec::new(Screen::new(10, 3, 0));
        ScreenWrite::with(&mut rec, |w, h| {
            for gc in plain("hello") {
                w.collect_add(h, &gc);
            }
        });
        assert_eq!(row(&rec.s, 0), "hello");
        assert_eq!(rec.s.cx, 5);
        let cells: Vec<_> = rec.cmds.iter().filter(|c| c.0 == TtyCmd::Cells).collect();
        assert_eq!(cells.len(), 1);
        assert_eq!(
            (cells[0].1, cells[0].2, cells[0].3, cells[0].4.as_str()),
            (0, 0, 5, "hello")
        );
        assert_eq!(rec.cmds[0].0, TtyCmd::SyncStart);
    }

    #[test]
    fn wrapping_and_scrolling() {
        let mut rec = Rec::new(Screen::new(4, 2, 10));
        ScreenWrite::with(&mut rec, |w, h| {
            for gc in plain("abcdefghij") {
                w.collect_add(h, &gc);
            }
        });
        let s = &rec.s;
        assert_eq!(s.hsize(), 1);
        assert_eq!(s.grid.string_cells(0, 0, 4, &mut None, 0, None), "abcd");
        assert_eq!(row(s, 0), "efgh");
        assert_eq!(row(s, 1), "ij");
        assert!(s.grid.get_line(0).flags & line_flag::WRAPPED != 0);
        assert!(rec.cmds.iter().any(|c| c.0 == TtyCmd::ScrollUp && c.3 == 1));
    }

    #[test]
    fn wide_characters_and_overwrite() {
        let mut s = Screen::new(6, 1, 0);
        write(&mut s, |w, h| {
            for gc in plain("a世b") {
                w.cell(h, &gc);
            }
            assert_eq!(h.screen().cx, 4);
            w.cursor_move(h, 2, 0, false);
            w.cell(h, &plain("x")[0]);
        });
        // Writing over the padding clears the character it belonged to.
        assert_eq!(row(&s, 0), "a xb");
    }

    #[test]
    fn combining_marks_join_their_cell() {
        let mut s = Screen::new(6, 1, 0);
        write(&mut s, |w, h| {
            for gc in plain("e\u{301}x") {
                w.cell(h, &gc);
            }
        });
        assert_eq!(
            s.grid.view_get_cell(0, 0).data.bytes(),
            "e\u{301}".as_bytes()
        );
        assert_eq!(row(&s, 0), "e\u{301}x");
        assert_eq!(s.cx, 2);
    }

    #[test]
    fn regional_flags_become_two_wide() {
        let mut s = Screen::new(6, 1, 0);
        write(&mut s, |w, h| {
            for gc in plain("\u{1F1EC}\u{1F1E7}z") {
                w.cell(h, &gc);
            }
        });
        let c = s.grid.view_get_cell(0, 0);
        assert_eq!(c.data.width, 2);
        assert_eq!(c.data.bytes(), "\u{1F1EC}\u{1F1E7}".as_bytes());
        assert_eq!(s.grid.view_get_cell(2, 0).data.bytes(), b"z");
    }

    #[test]
    fn clears_and_lines() {
        let mut rec = Rec::new(Screen::new(5, 3, 0));
        ScreenWrite::with(&mut rec, |w, h| {
            for (y, t) in ["abcde", "fghij", "klmno"].iter().enumerate() {
                w.cursor_move(h, 0, y as i32, false);
                for gc in plain(t) {
                    w.collect_add(h, &gc);
                }
                w.collect_end(h);
            }
            w.cursor_move(h, 2, 1, false);
            w.clear_end_of_line(h, 8);
            w.cursor_move(h, 0, 0, false);
            w.delete_line(h, 1, 8);
            w.cursor_move(h, 1, 0, false);
            w.insert_character(h, 2, 8);
        });
        assert_eq!(row(&rec.s, 0), "f  g");
        assert_eq!(row(&rec.s, 1), "klmno");
        assert_eq!(row(&rec.s, 2), "");
        assert!(rec
            .cmds
            .iter()
            .any(|c| c.0 == TtyCmd::DeleteLine && c.3 == 1));
        assert!(rec
            .cmds
            .iter()
            .any(|c| c.0 == TtyCmd::InsertCharacter && c.3 == 2 && c.1 == 1));
    }

    #[test]
    fn region_scroll_and_reverse_index() {
        let mut s = Screen::new(3, 4, 0);
        write(&mut s, |w, h| {
            for y in 0..4 {
                w.cursor_move(h, 0, y, false);
                w.putc(h, &DEFAULT_CELL, b'0' + y as u8);
            }
            w.scroll_region(h, 1, 2);
            w.cursor_move(h, 0, 2, false);
            w.linefeed(h, false, 8);
            w.cursor_move(h, 0, 1, false);
            w.reverse_index(h, 8);
        });
        let rows: Vec<String> = (0..4).map(|y| row(&s, y)).collect();
        assert_eq!(rows, ["0", "", "2", "3"]);
    }

    #[test]
    fn nputs_limits_and_text_wraps() {
        let mut s = Screen::new(10, 3, 0);
        write(&mut s, |w, h| {
            w.nputs(h, 4, &DEFAULT_CELL, "ab世c");
            w.cursor_move(h, 0, 1, false);
            // "three" is left over, so it fails, having written what fits.
            assert!(!w.text(h, 0, 6, 2, false, &DEFAULT_CELL, "one two three"));
        });
        assert_eq!(row(&s, 0), "ab世");
        assert_eq!(row(&s, 1), "one");
        assert_eq!(row(&s, 2), "two");
        assert_eq!(strlen("a\tb世\x01"), 5);
    }

    #[test]
    fn boxes() {
        let mut s = Screen::new(5, 3, 0);
        write(&mut s, |w, h| {
            w.draw_box(h, 5, 3, BoxLines::Rounded, None, None, None)
        });
        assert_eq!(row(&s, 0), "╭───╮");
        assert_eq!(row(&s, 1), "│   │");
        assert_eq!(row(&s, 2), "╰───╯");
    }

    #[test]
    fn menus_draw_their_items() {
        let mut s = Screen::new(10, 5, 0);
        let mut fd =
            |w: &mut ScreenWrite, h: &mut dyn WriteTarget, gc: &Cell, width: u32, t: &str| {
                w.nputs(h, width as i64, gc, t);
            };
        write(&mut s, |w, h| {
            w.menu(
                h,
                &[Some("one"), None, Some("-two")],
                4,
                Some("T"),
                0,
                BoxLines::Simple,
                &DEFAULT_CELL,
                None,
                &DEFAULT_CELL,
                &mut fd,
            )
        });
        assert_eq!(row(&s, 0), "+-T----+");
        assert_eq!(row(&s, 1), "| one  |");
        assert_eq!(row(&s, 2), "+------+");
        assert_eq!(row(&s, 3), "| two  |");
        assert!(s.grid.view_get_cell(2, 3).attr & attr::DIM != 0);
    }

    #[test]
    fn alternate_screen_redraws() {
        let mut rec = Rec::new(Screen::new(3, 2, 10));
        ScreenWrite::with(&mut rec, |w, h| {
            w.putc(h, &DEFAULT_CELL, b'm');
            w.alternate_on(h, &DEFAULT_CELL, true);
            w.putc(h, &DEFAULT_CELL, b'a');
            w.alternate_off(h, None, true);
        });
        assert_eq!(row(&rec.s, 0), "m");
        assert_eq!(rec.redraws, 2);
    }

    #[test]
    fn sync_mode_draws_nothing() {
        let mut rec = Rec::new(Screen::new(5, 1, 0));
        ScreenWrite::with(&mut rec, |w, h| {
            w.start_sync(h);
            for gc in plain("abc") {
                w.collect_add(h, &gc);
            }
            // input.c ends a collection before anything that isn't a plain character.
            w.collect_end(h);
            w.cell(h, &plain("d")[0]);
        });
        assert_eq!(row(&rec.s, 0), "abcd");
        assert!(!rec
            .cmds
            .iter()
            .any(|c| c.0 == TtyCmd::Cells || c.0 == TtyCmd::Cell));
        assert!(rec.s.sync_expired());
    }

    #[test]
    fn sixel_scrolls_to_fit() {
        let mut rec = Rec::new(Screen::new(4, 3, 10));
        let si = SixelImage::parse(b"q#0;2;100;0;0!2~-!2~", 0, 1, 6).unwrap();
        ScreenWrite::with(&mut rec, |w, h| {
            w.cursor_move(h, 0, 2, false);
            w.sixel_image(h, si, 8);
        });
        let ims = &rec.s.images.images;
        assert_eq!(ims.len(), 1);
        assert_eq!((ims[0].px, ims[0].py), (0, 0));
        assert_eq!(rec.s.cy, 2);
        assert!(rec.cmds.iter().any(|c| c.0 == TtyCmd::SixelImage));
    }

    #[test]
    fn fallback_screen() {
        let si = SixelImage::parse(b"q#0;2;100;0;0!3~-!3~-!3~", 0, 1, 6).unwrap();
        let s = sixel_to_screen(&si);
        assert_eq!((s.size_x(), s.size_y()), (3, 3));
        assert_eq!(s.grid.view_get_cell(1, 1).data.bytes(), b"~");
        assert_eq!(s.grid.view_get_cell(0, 0).data.bytes(), b"l");
    }
}
