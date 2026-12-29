//! What screen-write asks of every client's terminal (tty.c's tty_write and tty_cmd_*): each
//! change to a pane or overlay drawn on each client showing it, with the cheapest codes its
//! terminal has, or by drawing the affected lines again where those can't be trusted (a pane
//! narrower than the terminal, an overlay, double-size rows, hidden text, no BCE).
//!
//! Positions are unsigned and wrap as the C's did: the arithmetic below wraps where it may.

use super::out::{ScreenCursor, T, UNKNOWN};
use super::{flags as tf, term::flags as termf, CtxData, CtxTarget, TtyCmd, TtyCtx};
use crate::draw::{DrawPicture, TermCode};
use crate::ids::{ClientId, ImageId, PaneId};
use crate::screen::colour::Palette;
use crate::screen::grid::{line_flag, Cell, DEFAULT_CELL};
use crate::screen::image::Image;
use crate::screen::{Hyperlinks, Screen};
use crate::server::client::flags as cf;
use crate::Core;

fn log_debug(text: &str) {
    ordos_platform::debug(text);
}

/// Where the screen a command draws comes from: a pane's (the core has it), or one its writer
/// holds (a popup's, whose overlay is out of the client while it writes).
#[derive(Clone, Copy)]
pub enum Src<'s> {
    Pane(PaneId),
    Given(&'s Screen),
}

impl<'s> Src<'s> {
    /// The screen: a pane's mode's while it has one, else what it shows.
    pub fn get<'a>(self, core: &'a Core) -> Option<&'a Screen>
    where
        's: 'a,
    {
        match self {
            Src::Given(s) => Some(s),
            Src::Pane(p) => {
                let wp = core.pane(p)?;
                Some(match wp.modes.first() {
                    Some(m) => m.screen(),
                    None => wp.shown_screen(),
                })
            }
        }
    }

    /// screen_hidden_text, which marks the line: on a pane's own screen; a given screen is
    /// asked through a copy.
    pub fn hidden_text(self, core: &mut Core, py: u32) -> Option<(u32, u32)> {
        match self {
            Src::Given(s) => {
                if !s.hides_text() {
                    return None;
                }
                let mut copy = Screen::new(s.grid.sx, s.grid.sy, 0);
                copy.grid = s.grid.clone();
                copy.hidden_text = s.hidden_text.clone();
                copy.hidden_text(py)
            }
            Src::Pane(p) => {
                let wp = core.panes.get_mut(&p)?;
                if !wp.modes.is_empty() || wp.held.is_some() {
                    return None;
                }
                wp.base.hidden_text(py)
            }
        }
    }
}

/// Runs a command on every client its context draws for (tty_write); the screen is the
/// target pane's.
pub fn write(core: &mut Core, cmd: TtyCmd, ctx: &mut TtyCtx) {
    let src = match ctx.target {
        CtxTarget::Pane(p) => Src::Pane(p),
        _ => {
            log_debug("tty_write: an overlay's command needs its screen (write_screen)");
            return;
        }
    };
    let palette = match ctx.target {
        CtxTarget::Pane(p) => super::seams::pane_palette(core, p),
        _ => None,
    };
    write_with(core, cmd, ctx, src, palette.as_ref());
}

/// tty_write for a screen its writer holds (a popup's or menu's), with its palette.
pub fn write_screen(
    core: &mut Core,
    cmd: TtyCmd,
    ctx: &mut TtyCtx,
    s: &Screen,
    palette: Option<&Palette>,
) {
    write_with(core, cmd, ctx, Src::Given(s), palette);
}

fn write_with(
    core: &mut Core,
    cmd: TtyCmd,
    ctx: &mut TtyCtx,
    src: Src<'_>,
    palette: Option<&Palette>,
) {
    let Some(set_client) = ctx.set_client else {
        return;
    };
    let ids: Vec<ClientId> = core.clients.keys().copied().collect();
    for c in ids {
        if !client_ready(core, ctx, c) {
            continue;
        }
        match set_client(core, ctx, c) {
            -1 => break,
            0 => continue,
            _ => {}
        }
        if let Some(mut t) = T::new(core, c) {
            t.run(cmd, ctx, src, palette);
        }
    }
}

/// Whether a client can be drawn on now (tty_client_ready).
fn client_ready(core: &Core, ctx: &TtyCtx, c: ClientId) -> bool {
    let Some(cl) = core.clients.get(&c) else {
        return false;
    };
    if cl.session.is_none() || cl.tty.term.is_none() {
        return false;
    }
    if cl.flags & cf::CLIENT_SUSPENDED != 0 {
        return false;
    }
    // A passthrough to invisible panes doesn't care about redraws or freezes.
    if ctx.allow_invisible_panes {
        return true;
    }
    if cl.flags & cf::CLIENT_REDRAWWINDOW != 0 {
        return false;
    }
    cl.tty.flags & tf::FREEZE == 0
}

/// The pieces of a command's context every handler reads, besides the TtyCtx itself.
struct Env<'s, 'p> {
    src: Src<'s>,
    palette: Option<&'p Palette>,
    hl: Option<Hyperlinks>,
}

impl<'a> T<'a> {
    /// One command for this client (the cmdfn tty_write calls).
    pub fn run(&mut self, cmd: TtyCmd, ctx: &TtyCtx, src: Src<'_>, palette: Option<&Palette>) {
        let hl = src
            .get(self.core)
            .and_then(|s| s.hyperlinks.as_ref().map(|h| h.share()));
        let e = Env { src, palette, hl };
        match cmd {
            TtyCmd::AlignmentTest => self.cmd_alignmenttest(ctx, &e),
            TtyCmd::Cell => self.cmd_cell(ctx, &e),
            TtyCmd::Cells => self.cmd_cells(ctx, &e),
            TtyCmd::ClearEndOfLine => self.cmd_clearendofline(ctx, &e),
            TtyCmd::ClearEndOfScreen => self.cmd_clearendofscreen(ctx, &e),
            TtyCmd::ClearLine => self.cmd_clearline(ctx, &e),
            TtyCmd::ClearScreen => self.cmd_clearscreen(ctx, &e),
            TtyCmd::ClearStartOfLine => self.cmd_clearstartofline(ctx, &e),
            TtyCmd::ClearStartOfScreen => self.cmd_clearstartofscreen(ctx, &e),
            TtyCmd::DeleteCharacter => self.cmd_character(ctx, &e, false),
            TtyCmd::ClearCharacter => self.cmd_clearcharacter(ctx, &e),
            TtyCmd::DeleteLine => self.cmd_line(ctx, &e, false),
            TtyCmd::InsertCharacter => self.cmd_character(ctx, &e, true),
            TtyCmd::InsertLine => self.cmd_line(ctx, &e, true),
            TtyCmd::Linefeed => self.cmd_linefeed(ctx, &e),
            TtyCmd::ScrollUp => self.cmd_scrollup(ctx, &e),
            TtyCmd::ScrollDown => self.cmd_scrolldown(ctx, &e),
            TtyCmd::ReverseIndex => self.cmd_reverseindex(ctx, &e),
            TtyCmd::SetSelection => {
                if let CtxData::Selection { flags, data } = &ctx.data {
                    let n = (ctx.num as usize).min(data.len());
                    self.set_selection(flags, &data[..n]);
                }
            }
            TtyCmd::RawString => self.cmd_rawstring(ctx),
            TtyCmd::SixelImage => self.cmd_sixelimage(ctx, &e),
            TtyCmd::SyncStart => self.cmd_syncstart(ctx),
        }
    }

    fn redraw(&mut self, ctx: &TtyCtx) {
        if let Some(r) = ctx.redraw {
            r(self.core, ctx);
        }
    }

    /// The pane covers the terminal's width (tty_full_width).
    fn full_width(&self, ctx: &TtyCtx) -> bool {
        ctx.xoff == 0 && ctx.sx >= self.tty_ref().sx
    }

    /// A window shifts and scrolls inside a pane's columns (tty_cells_margin).
    fn cells_margin(&self) -> bool {
        self.cells() && self.use_margin()
    }

    /// The region is more than half the pane: redraw once later (tty_large_region).
    fn large_region(ctx: &TtyCtx) -> bool {
        ctx.orlower.wrapping_sub(ctx.orupper) >= ctx.sy / 2
    }

    /// Any row of the region not known to be normal size (tty_region_line_sizes).
    fn region_line_sizes(&self, ctx: &TtyCtx) -> bool {
        let t = self.tty_ref();
        if t.line_sizes.is_none() {
            return false;
        }
        let mut y = ctx.orupper;
        while y <= ctx.orlower {
            if super::get_line_size(t, ctx.yoff.wrapping_add(y).wrapping_sub(ctx.woy)) != 0 {
                return true;
            }
            y += 1;
        }
        false
    }

    /// The pane's line is drawn at another size than the row has (tty_line_size_differs).
    fn line_size_differs(&mut self, ctx: &TtyCtx, e: &Env<'_, '_>, py: u32) -> bool {
        if ctx.bigger || !self.full_width(ctx) || self.has_overlay_check() {
            return false;
        }
        let Some(size) = e.src.get(self.core).map(|s| {
            let gd = &s.grid;
            gd.get_line(gd.hsize + py).flags & line_flag::SIZE
        }) else {
            return false;
        };
        super::get_line_size(self.tty_ref(), ctx.yoff.wrapping_add(py)) != size
    }

    /// A change to a line with hidden text, or that had some, redraws the line
    /// (tty_hidden_text_line).
    fn hidden_text_line(&mut self, e: &Env<'_, '_>, py: u32) -> bool {
        let Some(hides) = e.src.get(self.core).map(|s| s.hides_text()) else {
            return false;
        };
        if !hides {
            return false;
        }
        if e.src.hidden_text(self.core, py).is_some() {
            return true;
        }
        e.src.get(self.core).is_some_and(|s| {
            let gd = &s.grid;
            gd.get_line(gd.hsize + py).flags & line_flag::HIDDEN_TEXT != 0
        })
    }

    /// Rows a pane clears go back to normal size (tty_clear_line_sizes).
    fn clear_line_sizes(&mut self, ctx: &TtyCtx, py: u32, ny: u32) {
        if self.tty_ref().line_sizes.is_none() || ctx.bigger || !self.full_width(ctx) {
            return;
        }
        for y in py..py.wrapping_add(ny) {
            self.set_line_size(ctx.yoff.wrapping_add(y), 0);
        }
    }

    /// Draws the region again from the screen, or later whole if it is large
    /// (tty_redraw_region).
    fn redraw_region(&mut self, ctx: &TtyCtx, e: &Env<'_, '_>) {
        if Self::large_region(ctx) {
            log_debug(&format!("tty_redraw_region: {} large redraw", self.name()));
            self.redraw(ctx);
            return;
        }
        let mut i = ctx.orupper;
        while i <= ctx.orlower {
            self.draw_pane(ctx, e, i);
            i += 1;
        }
    }

    /// Whether part of the pane is visible (tty_is_visible).
    fn is_visible(ctx: &TtyCtx, px: u32, py: u32, nx: u32, ny: u32) -> bool {
        if !ctx.bigger {
            return true;
        }
        let xoff = ctx.rxoff.wrapping_add(px);
        let yoff = ctx.ryoff.wrapping_add(py);
        !(xoff.wrapping_add(nx) <= ctx.wox
            || xoff >= ctx.wox.wrapping_add(ctx.wsx)
            || yoff.wrapping_add(ny) <= ctx.woy
            || yoff >= ctx.woy.wrapping_add(ctx.wsy))
    }

    /// The visible part of a pane line: (i, x, rx, ry) (tty_clamp_line).
    fn clamp_line(ctx: &TtyCtx, px: u32, py: u32, nx: u32) -> Option<(u32, u32, u32, u32)> {
        if !Self::is_visible(ctx, px, py, nx, 1) {
            return None;
        }
        let xoff = ctx.rxoff.wrapping_add(px);
        let ry = ctx.yoff.wrapping_add(py).wrapping_sub(ctx.woy);
        let (i, x, rx) = clamp_x(ctx, px, nx, xoff);
        // The C stopped the server here; a cut that can't happen is clamped instead.
        Some((i, x, rx.min(nx), ry))
    }

    /// The visible part of a pane area: (i, j, x, y, rx, ry) (tty_clamp_area).
    #[allow(clippy::type_complexity)]
    fn clamp_area(
        ctx: &TtyCtx,
        px: u32,
        py: u32,
        nx: u32,
        ny: u32,
    ) -> Option<(u32, u32, u32, u32, u32, u32)> {
        if !Self::is_visible(ctx, px, py, nx, ny) {
            return None;
        }
        let xoff = ctx.rxoff.wrapping_add(px);
        let yoff = ctx.ryoff.wrapping_add(py);
        let (i, x, rx) = clamp_x(ctx, px, nx, xoff);

        let (j, y, ry);
        if yoff >= ctx.woy && yoff.wrapping_add(ny) <= ctx.woy.wrapping_add(ctx.wsy) {
            j = 0;
            y = ctx.yoff.wrapping_add(py).wrapping_sub(ctx.woy);
            ry = ny;
        } else if yoff < ctx.woy && yoff.wrapping_add(ny) > ctx.woy.wrapping_add(ctx.wsy) {
            j = ctx.woy;
            y = 0;
            ry = ctx.wsy;
        } else if yoff < ctx.woy {
            j = ctx.woy.wrapping_sub(ctx.yoff.wrapping_add(py));
            y = 0;
            ry = ny.wrapping_sub(j);
        } else {
            j = 0;
            y = ctx.yoff.wrapping_add(py).wrapping_sub(ctx.woy);
            ry = ctx.wsy.wrapping_sub(y);
        }
        Some((i, j, x, y, rx.min(nx), ry.min(ny)))
    }

    /// Clears part of a terminal row (tty_clear_line).
    fn clear_line(&mut self, defaults: &Cell, py: u32, px: u32, nx: u32, bg: u32) {
        let mut nx = nx;
        log_debug(&format!(
            "tty_clear_line: {}, {} at {},{}",
            self.name(),
            nx,
            px,
            py
        ));

        let mut lsx = self.tty_ref().sx;
        if super::get_line_size(self.tty_ref(), py) > 0 {
            lsx /= 2;
        }
        if px >= lsx {
            return;
        }
        if nx > lsx - px {
            nx = lsx - px;
        }
        if nx == 0 {
            return;
        }

        if !self.has_overlay_check() && !self.fake_bce(defaults, bg) {
            if px + nx >= lsx && self.has(TermCode::El) {
                self.cursor(px, py);
                self.putcode(TermCode::El);
                return;
            }
            if px == 0 && self.has(TermCode::El1) {
                self.cursor(px + nx - 1, py);
                self.putcode(TermCode::El1);
                return;
            }
            if self.has(TermCode::Ech) {
                self.cursor(px, py);
                self.putcode_i(TermCode::Ech, nx as i32);
                return;
            }
        }

        // Spaces, only where an overlay leaves it visible.
        for (rpx, rnx) in self.check_overlay_range(px, py, nx) {
            if rnx != 0 {
                self.cursor(rpx, py);
                self.repeat_space(rnx);
            }
        }
    }

    fn clear_pane_line(&mut self, ctx: &TtyCtx, py: u32, px: u32, nx: u32, bg: u32) {
        log_debug(&format!(
            "tty_clear_pane_line: {}, {} at {},{}",
            self.name(),
            nx,
            px,
            py
        ));
        if let Some((_, x, rx, ry)) = Self::clamp_line(ctx, px, py, nx) {
            self.clear_line(&ctx.defaults, ry, x, rx, bg);
        }
    }

    /// Clears an area (tty_clear_area): ED, DECFRA, scrolling it away, or line by line.
    fn clear_area(&mut self, defaults: &Cell, py: u32, ny: u32, px: u32, nx: u32, bg: u32) {
        log_debug(&format!(
            "tty_clear_area: {}, {},{} at {},{}",
            self.name(),
            nx,
            ny,
            px,
            py
        ));
        if nx == 0 || ny == 0 {
            return;
        }

        if !self.has_overlay_check() && !self.fake_bce(defaults, bg) {
            if self.cells() {
                super::draw(self.core, self.c, |be, dt| be.clear(dt, px, py, nx, ny));
                return;
            }
            let (sx, sy) = (self.tty_ref().sx, self.tty_ref().sy);
            if px == 0 && px + nx >= sx && py + ny >= sy && self.has(TermCode::Ed) {
                self.cursor(0, py);
                self.putcode(TermCode::Ed);
                return;
            }
            // DECFRA on VT420s, if the background isn't default (it fails after SGR 0).
            if self.term_flags() & termf::DECFRA != 0
                && !crate::screen::colour::colour_default(bg as i32)
            {
                let s = format!("\x1b[32;{};{};{};{}$x", py + 1, px + 1, py + ny, px + nx);
                self.puts(s.as_bytes());
                return;
            }
            // Full lines scroll away.
            if px == 0
                && px + nx >= sx
                && ny > 2
                && self.has(TermCode::Csr)
                && self.has(TermCode::Indn)
            {
                self.region(py, py + ny - 1);
                self.margin_off();
                self.putcode_i(TermCode::Indn, ny as i32);
                return;
            }
            // With margins any area scrolls away.
            if nx > 2
                && ny > 2
                && self.has(TermCode::Csr)
                && self.use_margin()
                && self.has(TermCode::Indn)
            {
                self.region(py, py + ny - 1);
                self.margin(px, px + nx - 1);
                self.putcode_i(TermCode::Indn, ny as i32);
                return;
            }
        }

        for yy in py..py + ny {
            self.clear_line(defaults, yy, px, nx, bg);
        }
    }

    fn clear_pane_area(&mut self, ctx: &TtyCtx, py: u32, ny: u32, px: u32, nx: u32, bg: u32) {
        if let Some((_, _, x, y, rx, ry)) = Self::clamp_area(ctx, px, py, nx, ny) {
            self.clear_area(&ctx.defaults, y, ry, x, rx, bg);
        }
    }

    /// Draws a pane line again from its screen (tty_draw_pane), and what images it has.
    fn draw_pane(&mut self, ctx: &TtyCtx, e: &Env<'_, '_>, py: u32) {
        log_debug(&format!(
            "tty_draw_pane: {} {} {}",
            self.name(),
            py,
            ctx.bigger as i32
        ));
        let nx = ctx.sx;
        let (i, x, rx, ry) = if !ctx.bigger {
            (0, ctx.xoff, nx, ctx.yoff.wrapping_add(py))
        } else {
            match Self::clamp_line(ctx, 0, py, nx) {
                Some(v) => v,
                None => return,
            }
        };
        for (rpx, rnx) in self.check_overlay_range(x, ry, rx) {
            if rnx != 0 {
                let from = i.wrapping_add(rpx).wrapping_sub(x);
                self.draw_line(e.src, from, py, rnx, rpx, ry, &ctx.defaults, e.palette);
                self.draw_placeholders(e.src, from, py, rnx, rpx, ry);
            }
        }
        self.draw_placed(ctx, e, py);
    }

    /// A line drawn again took the terminal's copy of its placed images: draw them again
    /// (tty_draw_placed).
    fn draw_placed(&mut self, ctx: &TtyCtx, e: &Env<'_, '_>, py: u32) {
        let placed: Vec<(u32, u32, u32)> = e.src.get(self.core).map_or(Vec::new(), |s| {
            s.images
                .images
                .iter()
                .filter(|im| im.placed && py >= im.py && py < im.py + im.sy)
                .map(|im| (im.px, im.py, im.serial))
                .collect()
        });
        for (px, ipy, serial) in placed {
            let mut ictx = ctx.clone();
            ictx.ocx = px;
            ictx.ocy = ipy;
            ictx.data = CtxData::Image(ImageId(serial));
            self.cmd_sixelimage(&ictx, e);
        }
    }

    fn region_pane(&mut self, ctx: &TtyCtx, rupper: u32, rlower: u32) {
        self.region(
            ctx.yoff.wrapping_add(rupper).wrapping_sub(ctx.woy),
            ctx.yoff.wrapping_add(rlower).wrapping_sub(ctx.woy),
        );
    }

    fn margin_pane(&mut self, ctx: &TtyCtx) {
        self.margin(
            ctx.xoff.wrapping_sub(ctx.wox),
            ctx.xoff
                .wrapping_add(ctx.sx)
                .wrapping_sub(1)
                .wrapping_sub(ctx.wox),
        );
    }

    fn cursor_pane(&mut self, ctx: &TtyCtx, cx: u32, cy: u32) {
        self.cursor(
            ctx.xoff.wrapping_add(cx).wrapping_sub(ctx.wox),
            ctx.yoff.wrapping_add(cy).wrapping_sub(ctx.woy),
        );
    }

    /// Moves the cursor unless the next character wraps it there itself
    /// (tty_cursor_pane_unless_wrap).
    fn cursor_pane_unless_wrap(&mut self, ctx: &TtyCtx, cx: u32, cy: u32) {
        let noam = self.term_flags() & termf::NOAM != 0;
        let full = self.full_width(ctx);
        let t = self.tty_ref();
        if !ctx.wrapped
            || !full
            || noam
            || ctx.xoff.wrapping_add(cx) != 0
            || ctx.yoff.wrapping_add(cy) != t.cy.wrapping_add(1)
            || t.cx < t.sx
            || t.cy == t.rlower
        {
            self.cursor_pane(ctx, cx, cy);
        } else {
            log_debug(&format!(
                "tty_cursor_pane_unless_wrap: will wrap at {},{}",
                t.cx, t.cy
            ));
        }
    }

    fn default_attrs(&mut self, ctx: &TtyCtx, e: &Env<'_, '_>) {
        self.default_attributes(&ctx.defaults, e.palette, ctx.bg, e.hl.as_ref());
    }

    // The commands.

    /// Insert or delete characters (tty_cmd_insertcharacter, tty_cmd_deletecharacter).
    fn cmd_character(&mut self, ctx: &TtyCtx, e: &Env<'_, '_>, insert: bool) {
        let (code, code1) = if insert {
            (TermCode::Ich, TermCode::Ich1)
        } else {
            (TermCode::Dch, TermCode::Dch1)
        };
        if ctx.bigger
            || (!self.full_width(ctx) && !self.cells_margin())
            || self.fake_bce(&ctx.defaults, ctx.bg)
            || (!self.has(code) && !self.has(code1))
            || self.has_overlay_check()
            || self.hidden_text_line(e, ctx.ocy)
        {
            self.draw_pane(ctx, e, ctx.ocy);
            return;
        }
        self.default_attrs(ctx, e);
        if self.cells_margin() {
            self.margin_pane(ctx);
        }
        self.cursor_pane(ctx, ctx.ocx, ctx.ocy);
        self.emulate_repeat(code, code1, ctx.num);
    }

    fn cmd_clearcharacter(&mut self, ctx: &TtyCtx, e: &Env<'_, '_>) {
        if self.hidden_text_line(e, ctx.ocy) {
            self.draw_pane(ctx, e, ctx.ocy);
            return;
        }
        self.default_attrs(ctx, e);
        self.clear_pane_line(ctx, ctx.ocy, ctx.ocx, ctx.num, ctx.bg);
    }

    /// Insert or delete lines (tty_cmd_insertline, tty_cmd_deleteline).
    fn cmd_line(&mut self, ctx: &TtyCtx, e: &Env<'_, '_>, insert: bool) {
        let (code, code1) = if insert {
            (TermCode::Il, TermCode::Il1)
        } else {
            (TermCode::Dl, TermCode::Dl1)
        };
        if ctx.bigger
            || (!self.full_width(ctx) && !self.cells_margin())
            || self.fake_bce(&ctx.defaults, ctx.bg)
            || !self.has(TermCode::Csr)
            || !self.has(code1)
            || ctx.sx == 1
            || ctx.sy == 1
            || self.has_overlay_check()
            || self.region_line_sizes(ctx)
        {
            self.redraw_region(ctx, e);
            return;
        }
        self.default_attrs(ctx, e);
        self.region_pane(ctx, ctx.orupper, ctx.orlower);
        if self.cells_margin() {
            self.margin_pane(ctx);
        } else {
            self.margin_off();
        }
        self.cursor_pane(ctx, ctx.ocx, ctx.ocy);
        self.emulate_repeat(code, code1, ctx.num);
        let t = self.tty();
        t.cx = UNKNOWN;
        t.cy = UNKNOWN;
    }

    fn cmd_clearline(&mut self, ctx: &TtyCtx, e: &Env<'_, '_>) {
        if self.hidden_text_line(e, ctx.ocy) {
            self.draw_pane(ctx, e, ctx.ocy);
            return;
        }
        self.default_attrs(ctx, e);
        self.clear_pane_line(ctx, ctx.ocy, 0, ctx.sx, ctx.bg);
    }

    fn cmd_clearendofline(&mut self, ctx: &TtyCtx, e: &Env<'_, '_>) {
        let nx = ctx.sx.wrapping_sub(ctx.ocx);
        if self.hidden_text_line(e, ctx.ocy) {
            self.draw_pane(ctx, e, ctx.ocy);
            return;
        }
        self.default_attrs(ctx, e);
        self.clear_pane_line(ctx, ctx.ocy, ctx.ocx, nx, ctx.bg);
    }

    fn cmd_clearstartofline(&mut self, ctx: &TtyCtx, e: &Env<'_, '_>) {
        if self.hidden_text_line(e, ctx.ocy) {
            self.draw_pane(ctx, e, ctx.ocy);
            return;
        }
        self.default_attrs(ctx, e);
        self.clear_pane_line(ctx, ctx.ocy, 0, ctx.ocx + 1, ctx.bg);
    }

    /// Whether a scroll must be drawn as lines instead (the shared test of linefeed, scrollup,
    /// scrolldown and reverseindex).
    fn scroll_by_redraw(&mut self, ctx: &TtyCtx, needs_ri: bool) -> bool {
        ctx.bigger
            || (!self.full_width(ctx) && !self.use_margin())
            || self.fake_bce(&ctx.defaults, 8)
            || !self.has(TermCode::Csr)
            || (needs_ri && !self.has(TermCode::Ri) && !self.has(TermCode::Rin))
            || ctx.sx == 1
            || ctx.sy == 1
            || self.has_overlay_check()
            || self.region_line_sizes(ctx)
    }

    fn cmd_reverseindex(&mut self, ctx: &TtyCtx, e: &Env<'_, '_>) {
        if ctx.ocy != ctx.orupper {
            return;
        }
        if self.scroll_by_redraw(ctx, true) {
            self.redraw_region(ctx, e);
            return;
        }
        self.default_attrs(ctx, e);
        self.region_pane(ctx, ctx.orupper, ctx.orlower);
        self.margin_pane(ctx);
        self.cursor_pane(ctx, ctx.ocx, ctx.orupper);
        if self.has(TermCode::Ri) {
            self.putcode(TermCode::Ri);
        } else {
            self.putcode_i(TermCode::Rin, 1);
        }
    }

    fn cmd_linefeed(&mut self, ctx: &TtyCtx, e: &Env<'_, '_>) {
        if ctx.ocy != ctx.orlower {
            return;
        }
        if self.scroll_by_redraw(ctx, false) {
            self.redraw_region(ctx, e);
            return;
        }
        self.default_attrs(ctx, e);
        self.region_pane(ctx, ctx.orupper, ctx.orlower);
        self.margin_pane(ctx);

        // Wrapping a pane with margins needs the cursor just right of the region; one off the
        // edge goes back to it (only with margins: some terminals add spaces).
        let rright = self.tty_ref().rright;
        if ctx.xoff.wrapping_add(ctx.ocx) > rright {
            if !self.use_margin() {
                self.cursor(0, ctx.yoff.wrapping_add(ctx.ocy));
            } else {
                self.cursor(rright, ctx.yoff.wrapping_add(ctx.ocy));
            }
        } else {
            self.cursor_pane(ctx, ctx.ocx, ctx.ocy);
        }
        self.putc(b'\n');
    }

    fn cmd_scrollup(&mut self, ctx: &TtyCtx, e: &Env<'_, '_>) {
        if self.scroll_by_redraw(ctx, false) {
            self.redraw_region(ctx, e);
            return;
        }
        self.default_attrs(ctx, e);
        self.region_pane(ctx, ctx.orupper, ctx.orlower);
        self.margin_pane(ctx);

        if ctx.num == 1 || !self.has(TermCode::Indn) {
            let (rright, rlower) = (self.tty_ref().rright, self.tty_ref().rlower);
            if !self.use_margin() {
                self.cursor(0, rlower);
            } else {
                self.cursor(rright, rlower);
            }
            for _ in 0..ctx.num {
                self.putc(b'\n');
            }
        } else {
            let cy = self.tty_ref().cy;
            if cy == UNKNOWN {
                self.cursor(0, 0);
            } else {
                self.cursor(0, cy);
            }
            self.putcode_i(TermCode::Indn, ctx.num as i32);
        }
    }

    fn cmd_scrolldown(&mut self, ctx: &TtyCtx, e: &Env<'_, '_>) {
        if self.scroll_by_redraw(ctx, true) {
            self.redraw_region(ctx, e);
            return;
        }
        self.default_attrs(ctx, e);
        self.region_pane(ctx, ctx.orupper, ctx.orlower);
        self.margin_pane(ctx);
        self.cursor_pane(ctx, ctx.ocx, ctx.orupper);
        if self.has(TermCode::Rin) {
            self.putcode_i(TermCode::Rin, ctx.num as i32);
        } else {
            for _ in 0..ctx.num {
                self.putcode(TermCode::Ri);
            }
        }
    }

    fn cmd_clearendofscreen(&mut self, ctx: &TtyCtx, e: &Env<'_, '_>) {
        self.default_attrs(ctx, e);
        self.region_pane(ctx, 0, ctx.sy.wrapping_sub(1));
        self.margin_off();

        let py = ctx.ocy + 1;
        let ny = ctx.sy.wrapping_sub(ctx.ocy).wrapping_sub(1);
        self.clear_line_sizes(ctx, py, ny);
        self.clear_pane_area(ctx, py, ny, 0, ctx.sx, ctx.bg);

        self.clear_pane_line(ctx, ctx.ocy, ctx.ocx, ctx.sx.wrapping_sub(ctx.ocx), ctx.bg);
    }

    fn cmd_clearstartofscreen(&mut self, ctx: &TtyCtx, e: &Env<'_, '_>) {
        self.default_attrs(ctx, e);
        self.region_pane(ctx, 0, ctx.sy.wrapping_sub(1));
        self.margin_off();

        self.clear_line_sizes(ctx, 0, ctx.ocy);
        self.clear_pane_area(ctx, 0, ctx.ocy, 0, ctx.sx, ctx.bg);

        self.clear_pane_line(ctx, ctx.ocy, 0, ctx.ocx + 1, ctx.bg);
    }

    fn cmd_clearscreen(&mut self, ctx: &TtyCtx, e: &Env<'_, '_>) {
        self.default_attrs(ctx, e);
        self.region_pane(ctx, 0, ctx.sy.wrapping_sub(1));
        self.margin_off();
        self.clear_line_sizes(ctx, 0, ctx.sy);
        self.clear_pane_area(ctx, 0, ctx.sy, 0, ctx.sx, ctx.bg);
    }

    fn cmd_alignmenttest(&mut self, ctx: &TtyCtx, e: &Env<'_, '_>) {
        if ctx.bigger {
            self.redraw(ctx);
            return;
        }
        self.attributes(&DEFAULT_CELL, &ctx.defaults, e.palette, e.hl.as_ref());
        self.region_pane(ctx, 0, ctx.sy.wrapping_sub(1));
        self.margin_off();
        self.clear_line_sizes(ctx, 0, ctx.sy);
        for j in 0..ctx.sy {
            self.cursor_pane(ctx, 0, j);
            for _ in 0..ctx.sx {
                self.putc(b'E');
            }
        }
    }

    fn cmd_cell(&mut self, ctx: &TtyCtx, e: &Env<'_, '_>) {
        let gcp = ctx.cell;
        let px = ctx.xoff.wrapping_add(ctx.ocx).wrapping_sub(ctx.wox);
        let py = ctx.yoff.wrapping_add(ctx.ocy).wrapping_sub(ctx.woy);
        if !Self::is_visible(ctx, ctx.ocx, ctx.ocy, 1, 1)
            || (gcp.data.width == 1 && !self.check_overlay(px, py))
        {
            return;
        }
        if self.hidden_text_line(e, ctx.ocy)
            || self.line_size_differs(ctx, e, ctx.ocy)
            || ctx.num == 2
        {
            self.draw_pane(ctx, e, ctx.ocy);
            return;
        }

        // A wide character an overlay partly covers.
        if gcp.data.width > 1 {
            let r = self.check_overlay_range(px, py, gcp.data.width as u32);
            let vis: u32 = r.iter().map(|&(_, nx)| nx).sum();
            if vis < gcp.data.width as u32 {
                for (rpx, rnx) in r {
                    if rnx == 0 {
                        continue;
                    }
                    let from = ctx.ocx.wrapping_add(rpx).wrapping_sub(px);
                    self.draw_line(e.src, from, ctx.ocy, rnx, rpx, py, &ctx.defaults, e.palette);
                }
                return;
            }
        }

        let tsx = self.tty_ref().sx;
        if ctx.xoff.wrapping_add(ctx.ocx).wrapping_sub(ctx.wox) > tsx.wrapping_sub(1)
            && ctx.ocy == ctx.orlower
            && self.full_width(ctx)
        {
            self.region_pane(ctx, ctx.orupper, ctx.orlower);
        }

        self.margin_off();
        self.cursor_pane_unless_wrap(ctx, ctx.ocx, ctx.ocy);
        self.cell(&ctx.cell, &ctx.defaults, e.palette, e.hl.as_ref());

        // A placeholder written is its image cell, drawn over the blank.
        if crate::screen::image::placeholder::placeholder_cell(&gcp).is_some_and(|p| p.complete) {
            self.draw_placeholders(e.src, ctx.ocx, ctx.ocy, 1, px, py);
        }

        if ctx.num == 1 {
            self.invalidate();
        }
    }

    fn cmd_cells(&mut self, ctx: &TtyCtx, e: &Env<'_, '_>) {
        let CtxData::Bytes(cp) = &ctx.data else {
            return;
        };
        if !Self::is_visible(ctx, ctx.ocx, ctx.ocy, ctx.num, 1) {
            return;
        }
        if self.hidden_text_line(e, ctx.ocy) || self.line_size_differs(ctx, e, ctx.ocy) {
            self.draw_pane(ctx, e, ctx.ocy);
            return;
        }

        if ctx.bigger
            && (ctx.xoff.wrapping_add(ctx.ocx) < ctx.wox
                || ctx.xoff.wrapping_add(ctx.ocx).wrapping_add(ctx.num)
                    > ctx.wox.wrapping_add(ctx.wsx))
        {
            let noam = self.term_flags() & termf::NOAM != 0;
            let full = self.full_width(ctx);
            let t = self.tty_ref();
            if !ctx.wrapped
                || !full
                || noam
                || ctx.xoff.wrapping_add(ctx.ocx) != 0
                || ctx.yoff.wrapping_add(ctx.ocy) != t.cy.wrapping_add(1)
                || t.cx < t.sx
                || t.cy == t.rlower
            {
                self.draw_pane(ctx, e, ctx.ocy);
            } else {
                self.redraw(ctx);
            }
            return;
        }

        self.margin_off();
        self.cursor_pane_unless_wrap(ctx, ctx.ocx, ctx.ocy);
        self.attributes(&ctx.cell, &ctx.defaults, e.palette, e.hl.as_ref());

        // The terminal position, for the overlay check.
        let px = ctx.xoff.wrapping_add(ctx.ocx).wrapping_sub(ctx.wox);
        let py = ctx.yoff.wrapping_add(ctx.ocy).wrapping_sub(ctx.woy);
        for (rpx, rnx) in self.check_overlay_range(px, py, ctx.num) {
            if rnx != 0 {
                let cx = rpx.wrapping_sub(ctx.xoff).wrapping_add(ctx.wox);
                self.cursor_pane_unless_wrap(ctx, cx, ctx.ocy);
                let from = rpx.wrapping_sub(px) as usize;
                let to = (from + rnx as usize).min(cp.len());
                if from < to {
                    self.putn(&cp[from..to], rnx);
                }
            }
        }
    }

    fn cmd_rawstring(&mut self, ctx: &TtyCtx) {
        // Passthrough is bytes for a parser; a window has none.
        if self.cells() {
            return;
        }
        let CtxData::Bytes(b) = &ctx.data else {
            return;
        };
        self.tty().flags |= tf::NOBLOCK;
        let n = (ctx.num as usize).min(b.len());
        self.add(&b[..n]);
        self.invalidate();
    }

    fn cmd_syncstart(&mut self, ctx: &TtyCtx) {
        if ctx.num == 0x11 {
            // An overlay, and a command that moves the cursor.
            self.sync_start();
        } else if ctx.num & 0x10 == 0 {
            // A pane: always with an overlay, else only if asked.
            if ctx.num != 0 || self.client().overlay.is_some() {
                self.sync_start();
            }
        }
    }

    // Images.

    /// The image a command names, from its screen (ctx->ptr).
    fn image_of(&self, e: &Env<'_, '_>, id: ImageId) -> Option<Image> {
        let s = e.src.get(self.core)?;
        s.images
            .images
            .iter()
            .chain(s.images.virtual_images.iter())
            .find(|im| im.serial == id.0)
            .cloned()
    }

    fn dialect_speaks(&self) -> bool {
        self.core
            .registry
            .dialect
            .as_ref()
            .is_some_and(|d| (d.speaks)(self.core, self.c))
    }

    /// Places cells of a picture through the dialect (draw_dialect_place).
    #[allow(clippy::too_many_arguments)]
    fn dialect_place(&mut self, im: &Image, x: u32, y: u32, sc: u32, sr: u32, nx: u32, ny: u32) {
        let Some(place) = self.core.registry.dialect.as_ref().map(|d| d.place) else {
            return;
        };
        let pic = DrawPicture {
            id: im.id,
            at_id: im.at_id,
            width: im.pwidth,
            height: im.pheight,
            cols: im.pcols,
            rows: im.prows,
            bpp: im.pbpp,
            pixels: im.pixels.clone().unwrap_or_default(),
        };
        place(self.core, self.c, &pic, x, y, sc, sr, nx, ny);
    }

    /// An image (tty_cmd_sixelimage): to a window as a picture by ID, once; to a terminal as
    /// sixel, or its text stand-in where it takes none or its cell size isn't known.
    fn cmd_sixelimage(&mut self, ctx: &TtyCtx, e: &Env<'_, '_>) {
        let CtxData::Image(id) = ctx.data else {
            return;
        };
        let Some(im) = self.image_of(e, id) else {
            return;
        };
        let (cx, cy) = (ctx.ocx, ctx.ocy);

        if self.cells() {
            if im.pixels.is_some() {
                if let Some((i, j, x, y, rx, ry)) =
                    Self::clamp_area(ctx, cx, cy, im.pcols, im.prows)
                {
                    self.dialect_place(&im, x, y, i, j, rx, ry);
                }
            }
            return;
        }

        let mut fallback = self.term_flags() & termf::SIXEL == 0 && !self.has(TermCode::Sxl);
        if self.tty_ref().xpixel == 0 || self.tty_ref().ypixel == 0 {
            fallback = true;
        }

        let (sx, sy) = im.data.size_in_cells();
        log_debug(&format!("tty_cmd_sixelimage: image is {}x{}", sx, sy));
        let Some((i, j, x, y, rx, ry)) = Self::clamp_area(ctx, cx, cy, sx, sy) else {
            return;
        };
        log_debug(&format!(
            "tty_cmd_sixelimage: clamping to {},{}-{},{}",
            i, j, rx, ry
        ));

        if fallback {
            let text = im.fallback.clone().unwrap_or_default();
            self.put_image(text.as_bytes(), x, y);
            return;
        }
        self.draw_sixel_part(&im.data, i, j, rx, ry, x, y);
    }

    /// An image's bytes at x,y (tty_put_image).
    fn put_image(&mut self, data: &[u8], x: u32, y: u32) {
        log_debug(&format!(
            "tty_put_image: {} bytes: {}",
            data.len(),
            String::from_utf8_lossy(data)
        ));
        self.region_off();
        self.margin_off();
        self.cursor(x, y);
        self.tty().flags |= tf::NOBLOCK;
        self.add(data);
        self.invalidate();
    }

    /// Cells ox,oy of sx by sy of an image as sixel at x,y (tty_draw_sixel_part).
    #[allow(clippy::too_many_arguments)]
    pub fn draw_sixel_part(
        &mut self,
        si: &crate::screen::image::SixelImage,
        ox: u32,
        oy: u32,
        sx: u32,
        sy: u32,
        x: u32,
        y: u32,
    ) {
        let (xp, yp) = (self.tty_ref().xpixel, self.tty_ref().ypixel);
        let Some(new) = si.scale(xp, yp, ox, oy, sx, sy, false) else {
            return;
        };
        if let Some(data) = new.print(Some(si)) {
            self.put_image(&data, x, y);
        }
    }

    /// The placeholders on part of a line, each run as its image's cells (tty_draw_placeholders).
    pub fn draw_placeholders(&mut self, s: Src<'_>, px: u32, py: u32, nx: u32, atx: u32, aty: u32) {
        let Some(runs) = s.get(self.core).map(|sc| {
            if sc.images.virtual_images.is_empty() {
                return Vec::new();
            }
            crate::screen::image::placeholder_runs(sc, px, py, nx)
                .into_iter()
                .filter_map(|r| sc.images.virtual_find(r.id).cloned().map(|im| (r, im)))
                .collect::<Vec<_>>()
        }) else {
            return;
        };
        if runs.is_empty() {
            return;
        }
        if self.tty_ref().xpixel == 0 || self.tty_ref().ypixel == 0 {
            return;
        }
        let speaks = self.dialect_speaks();
        let sixel = self.term_flags() & termf::SIXEL != 0 || self.has(TermCode::Sxl);
        if !speaks && !sixel {
            return;
        }
        for (r, im) in runs {
            log_debug(&format!(
                "tty_draw_placeholders: id={} row={} cols {}-{} at {},{}",
                r.id,
                r.row,
                r.col,
                r.col + r.len,
                atx + r.start,
                aty
            ));
            if speaks && im.pixels.is_some() {
                self.dialect_place(&im, atx + r.start, aty, r.col, r.row, r.len, 1);
                continue;
            }
            if !sixel {
                continue;
            }
            self.draw_sixel_part(&im.data, r.col, r.row, r.len, 1, atx + r.start, aty);
        }
    }
}

fn clamp_x(ctx: &TtyCtx, px: u32, nx: u32, xoff: u32) -> (u32, u32, u32) {
    if xoff >= ctx.wox && xoff.wrapping_add(nx) <= ctx.wox.wrapping_add(ctx.wsx) {
        // All visible.
        (0, ctx.xoff.wrapping_add(px).wrapping_sub(ctx.wox), nx)
    } else if xoff < ctx.wox && xoff.wrapping_add(nx) > ctx.wox.wrapping_add(ctx.wsx) {
        // Neither end visible.
        (ctx.wox, 0, ctx.wsx)
    } else if xoff < ctx.wox {
        // Left not visible.
        let i = ctx.wox.wrapping_sub(ctx.xoff.wrapping_add(px));
        (i, 0, nx.wrapping_sub(i))
    } else {
        // Right not visible.
        let x = ctx.xoff.wrapping_add(px).wrapping_sub(ctx.wox);
        (0, x, ctx.wsx.wrapping_sub(x))
    }
}

/// Every image of a pane's screen sent to one client (tty_draw_images), as the pane is drawn.
pub fn draw_images(core: &mut Core, c: ClientId, wp: PaneId) {
    let Some((serials, rlower, rupper, xoff, sx, sy)) = core.pane(wp).map(|p| {
        let s = Src::Pane(wp);
        let serials: Vec<(u32, u32, u32)> = s
            .get(core)
            .map(|sc| {
                sc.images
                    .images
                    .iter()
                    .map(|im| (im.px, im.py, im.serial))
                    .collect()
            })
            .unwrap_or_default();
        let sc = s.get(core);
        (
            serials,
            sc.map_or(0, |s| s.rlower),
            sc.map_or(0, |s| s.rupper),
            p.xoff,
            p.sx,
            p.sy,
        )
    }) else {
        return;
    };
    let palette = super::seams::pane_palette(core, wp);
    for (px, py, serial) in serials {
        let mut ctx = TtyCtx {
            target: CtxTarget::Pane(wp),
            redraw: None,
            set_client: Some(images_set_client),
            cell: DEFAULT_CELL,
            wrapped: false,
            num: 0,
            data: CtxData::Image(ImageId(serial)),
            allow_invisible_panes: true,
            ocx: px,
            ocy: py,
            orupper: rupper,
            orlower: rlower,
            xoff,
            yoff: 0,
            rxoff: xoff,
            ryoff: 0,
            sx,
            sy,
            bg: 0,
            defaults: DEFAULT_CELL,
            bigger: false,
            wox: 0,
            woy: 0,
            wsx: 0,
            wsy: 0,
        };
        // tty_write_one: this client only.
        if images_set_client(core, &mut ctx, c) == 1 {
            if let Some(mut t) = T::new(core, c) {
                t.run(TtyCmd::SixelImage, &ctx, Src::Pane(wp), palette.as_ref());
            }
        }
    }
}

/// tty_set_client_cb: the pane in the client's current tab, its offsets for that client.
fn images_set_client(core: &mut Core, ctx: &mut TtyCtx, c: ClientId) -> i32 {
    let CtxTarget::Pane(wp) = ctx.target else {
        return 0;
    };
    let Some(p) = core.pane(wp) else {
        return 0;
    };
    let (tab, yoff, has_cell) = (p.tab, p.yoff, p.layout_cell.is_some());
    let Some(s) = core.clients.get(&c).and_then(|cl| cl.session) else {
        return 0;
    };
    if crate::server::seams::session_current_tab(core, s) != Some(tab) || !has_cell {
        return 0;
    }
    let (bigger, wox, woy, wsx, wsy) = {
        let t = &core.clients.get(&c).expect("client").tty;
        (t.oflag, t.oox, t.ooy, t.osx, t.osy)
    };
    ctx.bigger = bigger;
    ctx.wox = wox;
    ctx.woy = woy;
    ctx.wsx = wsx;
    ctx.wsy = wsy;
    ctx.yoff = yoff;
    ctx.ryoff = yoff;
    if super::seams::status_at_line(core, c) == 0 {
        ctx.yoff += super::seams::status_line_size(core, c);
    }
    1
}

/// The screen's cursor of a command's source, for tty_update_mode.
pub fn screen_cursor(core: &Core, s: Src<'_>) -> Option<ScreenCursor> {
    s.get(core).map(ScreenCursor::of)
}
