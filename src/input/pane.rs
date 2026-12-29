//! A pane's parser over the core: input_parse_buffer and the rest of input.c's entry points
//! that take a pane, the pane's [`Target`] (input.c's `ictx->wp` and `ictx->ctx`), and the
//! pane's [`WriteTarget`] for S1's writer (screen-write.c's `ctx->wp`: screen_write_start_pane,
//! screen_write_set_client_cb, screen_write_redraw_cb, the pane's options and timers).
//!
//! The parser lives in the pane (`Pane::input`); while it runs it is taken out, so the target
//! can lend the rest of the core to the writer and to the pane's callbacks.

use super::seams;
use super::{InputParser, RequestReply, Target};
use crate::ids::*;
use crate::objects::pane::{
    Pane, Theme, PANE_CHANGED, PANE_DROP, PANE_REDRAW, PANE_REDRAWSCROLLBAR, PANE_UNSEENCHANGES,
};
use crate::options::{self, Place};
use crate::screen::image::sixel::SixelImage;
use crate::screen::write::{ScreenWrite, WriteTarget};
use crate::screen::{set_cursor_style, Cell, Screen};
use crate::server::client::flags::{CLIENT_REDRAWPANES, CLIENT_UNATTACHEDFLAGS};
use crate::tty::{CtxTarget, TtyCmd, TtyCtx};
use crate::Core;

/// What S1's writer writes a pane's base screen for. `to_tty` is screen-write's `ctx->wp`:
/// false while a mode or a held picture shows, so nothing reaches the terminals
/// (input_parse_buffer's screen_write_start on the base screen alone).
pub struct PaneWrite<'c> {
    pub core: &'c mut Core,
    pub pane: PaneId,
    pub to_tty: bool,
    /// A screen written in place of the pane's (a mode's, which the pane's writes never
    /// reach): set_selection's own write while a mode shows.
    other: Option<Screen>,
}

impl<'c> PaneWrite<'c> {
    pub fn new(core: &'c mut Core, pane: PaneId, to_tty: bool) -> Self {
        PaneWrite {
            core,
            pane,
            to_tty,
            other: None,
        }
    }

    fn wp(&self) -> &Pane {
        self.core
            .panes
            .get(&self.pane)
            .expect("the pane being written exists")
    }

    fn wp_mut(&mut self) -> &mut Pane {
        self.core
            .panes
            .get_mut(&self.pane)
            .expect("the pane being written exists")
    }

    fn tab(&self) -> TabId {
        self.wp().tab
    }

    fn option(&self, name: &str) -> i64 {
        options::get_number(self.core, Place::Pane(self.pane), name)
    }
}

impl WriteTarget for PaneWrite<'_> {
    fn screen(&mut self) -> &mut Screen {
        match self.other {
            Some(ref mut s) => s,
            None => {
                &mut self
                    .core
                    .panes
                    .get_mut(&self.pane)
                    .expect("the pane being written exists")
                    .base
            }
        }
    }

    fn is_pane(&self) -> bool {
        self.to_tty
    }

    fn is_active_pane(&self) -> bool {
        self.to_tty
            && self
                .core
                .tabs
                .get(&self.tab())
                .is_some_and(|t| t.active == Some(self.pane))
    }

    /// screen_write_initctx's pane half, then tty_write.
    fn tty(&mut self, cmd: TtyCmd, ctx: &mut TtyCtx) {
        ctx.redraw = Some(redraw_cb);
        if !self.to_tty {
            // No pane: the screen is written for nobody, and tty_write sends nothing.
            return;
        }
        ctx.defaults = crate::tty::life::default_colours(self.core, self.pane);
        ctx.target = CtxTarget::Pane(self.pane);
        ctx.set_client = Some(set_client_cb);
        seams::tty_write(self.core, cmd, ctx);
    }

    fn redraw(&mut self) {
        if self.to_tty {
            self.wp_mut().flags |= PANE_REDRAW;
        }
    }

    fn redraw_scrollbar(&mut self) {
        if self.to_tty {
            self.wp_mut().flags |= PANE_REDRAWSCROLLBAR;
        }
    }

    fn cursor_moved(&mut self) {
        if self.to_tty {
            let t = self.tab();
            seams::offset_timer(self.core, t);
        }
    }

    fn scroll_on_clear(&self) -> bool {
        self.to_tty && self.option("scroll-on-clear") != 0
    }

    fn alternate_screen(&self) -> bool {
        !self.to_tty || self.option("alternate-screen") != 0
    }

    fn alternate_changed(&mut self) {
        if self.to_tty {
            let t = self.tab();
            seams::layout_fix_panes(self.core, t);
            seams::redraw_window_borders(self.core, t);
        }
    }
}

/// screen_write_redraw_cb: the pane is drawn whole instead.
fn redraw_cb(core: &mut Core, ctx: &TtyCtx) {
    if let CtxTarget::Pane(p) = ctx.target {
        if let Some(wp) = core.panes.get_mut(&p) {
            wp.flags |= PANE_REDRAW;
        }
    }
}

/// screen_write_set_client_cb: whether a client draws this command for the pane, and where.
fn set_client_cb(core: &mut Core, ctx: &mut TtyCtx, c: ClientId) -> i32 {
    let CtxTarget::Pane(p) = ctx.target else {
        return 0;
    };
    let Some(wp) = core.panes.get(&p) else {
        return 0;
    };
    let (t, layout_cell, flags, xoff, yoff) = (wp.tab, wp.layout_cell, wp.flags, wp.xoff, wp.yoff);
    let Some(cl) = core.clients.get(&c) else {
        return 0;
    };
    let session = cl.session.and_then(|s| core.sessions.get(&s));

    if ctx.allow_invisible_panes {
        return session.is_some_and(|s| s.tabs.values().any(|wl| wl.tab == t)) as i32;
    }

    if session.and_then(|s| s.current_tab()) != Some(t) {
        return 0;
    }
    if layout_cell.is_none() {
        return 0;
    }
    if flags & (PANE_REDRAW | PANE_DROP) != 0 {
        return -1;
    }
    if cl.flags & CLIENT_REDRAWPANES != 0 {
        // Redraw is already deferred to redraw another pane: redraw this one then too.
        if let Some(wp) = core.panes.get_mut(&p) {
            wp.flags |= PANE_REDRAW | PANE_REDRAWSCROLLBAR;
        }
        return -1;
    }

    let (bigger, wox, woy, wsx, wsy) = seams::window_offset(core, c);
    ctx.bigger = bigger;
    (ctx.wox, ctx.woy, ctx.wsx, ctx.wsy) = (wox, woy, wsx, wsy);
    ctx.xoff = xoff;
    ctx.rxoff = xoff;
    ctx.yoff = yoff;
    ctx.ryoff = yoff;
    let (at, lines) = seams::status_at_line(core, c);
    if at == 0 {
        ctx.yoff += lines;
    }
    1
}

/// The screen half of a [`Target`] written through S1's writer: every write delegated to
/// `self.sw` (a [`ScreenWrite`]) with `self.w` (the [`WriteTarget`]), every read from
/// `self.s()` / `self.s_mut()` (the screen being written). A pane's target, a popup's and
/// copy mode's use it inside their `impl Target`, adding their own half.
macro_rules! screen_half {
    () => {
        fn collect_add(&mut self, cell: &Cell) {
            self.sw.collect_add(&mut self.w, cell);
        }
        fn collect_end(&mut self) {
            self.sw.collect_end(&mut self.w);
        }
        fn backspace(&mut self) {
            self.sw.backspace(&mut self.w);
        }
        fn linefeed(&mut self, wrapped: bool, bg: i32) {
            self.sw.linefeed(&mut self.w, wrapped, bg);
        }
        fn carriage_return(&mut self) {
            self.sw.carriage_return(&mut self.w);
        }
        fn reverse_index(&mut self, bg: i32) {
            self.sw.reverse_index(&mut self.w, bg);
        }
        fn mode_set(&mut self, mode: u32) {
            self.sw.mode_set(&mut self.w, mode);
        }
        fn mode_clear(&mut self, mode: u32) {
            self.sw.mode_clear(&mut self.w, mode);
        }
        fn cursor_move(&mut self, x: i32, y: i32, origin: bool) {
            self.sw.cursor_move(&mut self.w, x, y, origin);
        }
        fn cursor_left(&mut self, n: u32) {
            self.sw.cursor_left(&mut self.w, n);
        }
        fn cursor_right(&mut self, n: u32) {
            self.sw.cursor_right(&mut self.w, n);
        }
        fn cursor_up(&mut self, n: u32) {
            self.sw.cursor_up(&mut self.w, n);
        }
        fn cursor_down(&mut self, n: u32) {
            self.sw.cursor_down(&mut self.w, n);
        }
        fn reset(&mut self) {
            self.sw.reset(&mut self.w);
        }
        fn full_redraw(&mut self) {
            self.sw.full_redraw(&mut self.w);
        }
        fn alignment_test(&mut self) {
            self.sw.alignment_test(&mut self.w);
        }
        fn line_size(&mut self, size: u32) {
            self.sw.line_size(&mut self.w, size);
        }
        fn clear_character(&mut self, n: u32, bg: i32) {
            self.sw.clear_character(&mut self.w, n, bg);
        }
        fn delete_character(&mut self, n: u32, bg: i32) {
            self.sw.delete_character(&mut self.w, n, bg);
        }
        fn insert_character(&mut self, n: u32, bg: i32) {
            self.sw.insert_character(&mut self.w, n, bg);
        }
        fn delete_line(&mut self, n: u32, bg: i32) {
            self.sw.delete_line(&mut self.w, n, bg);
        }
        fn insert_line(&mut self, n: u32, bg: i32) {
            self.sw.insert_line(&mut self.w, n, bg);
        }
        fn scroll_region(&mut self, upper: u32, lower: u32) {
            self.sw.scroll_region(&mut self.w, upper, lower);
        }
        fn scroll_up(&mut self, n: u32, bg: i32) {
            self.sw.scroll_up(&mut self.w, n, bg);
        }
        fn scroll_down(&mut self, n: u32, bg: i32) {
            self.sw.scroll_down(&mut self.w, n, bg);
        }
        fn clear_end_of_screen(&mut self, bg: i32) {
            self.sw.clear_end_of_screen(&mut self.w, bg);
        }
        fn clear_start_of_screen(&mut self, bg: i32) {
            self.sw.clear_start_of_screen(&mut self.w, bg);
        }
        fn clear_screen(&mut self, bg: i32) {
            self.sw.clear_screen(&mut self.w, bg);
        }
        fn clear_history(&mut self) {
            self.sw.clear_history(&mut self.w);
        }
        fn clear_end_of_line(&mut self, bg: i32) {
            self.sw.clear_end_of_line(&mut self.w, bg);
        }
        fn clear_start_of_line(&mut self, bg: i32) {
            self.sw.clear_start_of_line(&mut self.w, bg);
        }
        fn clear_line(&mut self, bg: i32) {
            self.sw.clear_line(&mut self.w, bg);
        }
        fn alternate_on(&mut self, cell: &Cell, cursor: bool) {
            self.sw.alternate_on(&mut self.w, cell, cursor);
        }
        fn alternate_off(&mut self, cell: &mut Cell, cursor: bool) {
            self.sw.alternate_off(&mut self.w, Some(cell), cursor);
        }
        fn start_sync(&mut self) {
            self.sw.start_sync(&mut self.w);
        }
        fn stop_sync(&mut self) {
            self.sw.stop_sync(&mut self.w);
        }
        fn raw_string(&mut self, data: &[u8], allow_invisible_panes: bool) {
            self.sw.raw_string(&mut self.w, data, allow_invisible_panes);
        }
        fn cx(&self) -> u32 {
            self.s().cx
        }
        fn cy(&self) -> u32 {
            self.s().cy
        }
        fn set_cx(&mut self, x: u32) {
            self.s_mut().cx = x;
        }
        fn size_x(&self) -> u32 {
            self.s().size_x()
        }
        fn size_y(&self) -> u32 {
            self.s().size_y()
        }
        fn mode(&self) -> u32 {
            self.s().mode
        }
        fn tab_is_set(&self, x: u32) -> bool {
            self.s().tabs.get(x as usize).copied().unwrap_or(false)
        }
        fn tab_set(&mut self, x: u32) {
            if let Some(t) = self.s_mut().tabs.get_mut(x as usize) {
                *t = true;
            }
        }
        fn tab_clear(&mut self, x: u32) {
            if let Some(t) = self.s_mut().tabs.get_mut(x as usize) {
                *t = false;
            }
        }
        fn tab_clear_all(&mut self) {
            let s = self.s_mut();
            let sx = s.size_x() as usize;
            s.tabs.iter_mut().take(sx).for_each(|t| *t = false);
        }
        fn cursor_style(&self) -> i32 {
            self.s().cstyle
        }
        fn set_cursor_style(&mut self, n: i32) {
            let s = self.s_mut();
            set_cursor_style(n as u32, &mut s.cstyle, &mut s.mode);
        }
        fn hsize(&self) -> u32 {
            self.s().hsize()
        }
        fn cell_at(&self, x: u32, line: u32) -> Cell {
            self.s().grid.get_cell(x, line)
        }
        fn line_flags_add(&mut self, line: u32, flags: i32) {
            self.s_mut().grid.get_line_mut(line).flags |= flags;
        }
        fn push_title(&mut self) {
            self.s_mut().push_title();
        }
        fn pop_title(&mut self) {
            self.s_mut().pop_title();
        }
        fn set_title(&mut self, title: &[u8]) -> bool {
            self.s_mut().set_title(title)
        }
        fn path(&self) -> Option<String> {
            self.s().path.clone()
        }
        fn set_path(&mut self, path: &str) {
            self.s_mut().set_path(path);
        }
        fn cursor_colour(&self) -> i32 {
            self.s().ccolour
        }
        fn default_cursor_colour(&self) -> i32 {
            self.s().default_ccolour
        }
        fn set_cursor_colour(&mut self, colour: i32) {
            self.s_mut().set_cursor_colour(colour);
        }
        fn hyperlink(&mut self, uri: &str, id: Option<&str>) -> u32 {
            let s = self.s_mut();
            s.hyperlinks
                .get_or_insert_with(Default::default)
                .put(uri, id)
        }
    };
}
pub(crate) use screen_half;

/// The parser's target for a pane: S1's writer on the pane's base screen, and the pane.
pub struct PaneTarget<'c> {
    sw: ScreenWrite,
    w: PaneWrite<'c>,
}

impl<'c> PaneTarget<'c> {
    /// Starts writing the pane's base screen (screen_write_start_pane, or screen_write_start
    /// when `to_tty` is false).
    pub fn start(core: &'c mut Core, pane: PaneId, to_tty: bool) -> Self {
        let mut w = PaneWrite::new(core, pane, to_tty);
        let sw = ScreenWrite::start(&mut w);
        PaneTarget { sw, w }
    }

    /// screen_write_stop.
    pub fn stop(mut self) {
        self.sw.stop(&mut self.w);
    }

    fn s(&self) -> &Screen {
        &self.w.wp().base
    }

    fn s_mut(&mut self) -> &mut Screen {
        &mut self.w.wp_mut().base
    }

    fn tab(&self) -> TabId {
        self.w.tab()
    }
}

impl Target for PaneTarget<'_> {
    screen_half!();

    fn sixel(&mut self, data: &[u8], p2: u32, bg: i32) {
        let (xpixel, ypixel) = self.pixel_size();
        if let Some(si) = SixelImage::parse(data, p2, xpixel, ypixel) {
            self.sw.sixel_image(&mut self.w, si, bg);
        }
    }
    fn kitty(&mut self, data: &[u8]) -> Option<Vec<u8>> {
        let pixels = self.pixel_size();
        seams::kitty(&mut self.sw, &mut self.w, pixels, data)
    }
    /// A pane's OSC 52: screen_write_setselection in a write of its own on the pane's
    /// current screen (wp->screen: its base, or a mode's), then pane-set-clipboard.
    fn set_selection(&mut self, flags: &str, data: &[u8]) -> bool {
        let pane = self.w.pane;
        let mode_shows = !self.w.wp().modes.is_empty();
        let mut w = PaneWrite::new(self.w.core, pane, true);
        if mode_shows {
            // A mode's screen holds nothing this write collected; only its size is read.
            let s = w.wp().modes[0].screen();
            w.other = Some(Screen::new(s.size_x(), s.size_y(), 0));
        }
        ScreenWrite::with(&mut w, |sw, h| sw.set_selection(h, flags, data));
        seams::notify_pane(self.w.core, "pane-set-clipboard", pane);
        true
    }

    fn is_pane(&self) -> bool {
        true
    }
    fn pane_option(&self, name: &str) -> i64 {
        self.w.option(name)
    }
    fn global_option(&self, name: &str) -> i64 {
        options::get_number(self.w.core, Place::Server, name)
    }
    /// input_reply's write: to the pane's program, if its terminal is open.
    fn reply(&mut self, bytes: &[u8]) {
        if let Some(pty) = self.w.wp_mut().pty.as_mut() {
            // input_send_reply's debug line, which win32-placed-images reads.
            crate::log_debug!("input_send_reply: {}", String::from_utf8_lossy(bytes));
            let _ = pty.write(bytes);
        }
    }
    fn bell(&mut self) {
        let t = self.tab();
        seams::bell(self.w.core, t);
    }
    fn title_changed(&mut self) {
        let (p, t) = (self.w.pane, self.tab());
        seams::notify_pane(self.w.core, "pane-title-changed", p);
        seams::redraw_window_borders(self.w.core, t);
        seams::status_window(self.w.core, t);
    }
    fn path_changed(&mut self, changed: bool) {
        if changed {
            seams::session_set_changed(self.w.core);
        }
        let t = self.tab();
        seams::redraw_window_borders(self.w.core, t);
        seams::status_window(self.w.core, t);
    }
    /// input_exit_rename's tab part.
    fn rename_tab(&mut self, name: Option<&str>) {
        let t = self.tab();
        let core = &mut *self.w.core;
        match name {
            None => {
                let set = options::options_at(core, Place::Tab(t))
                    .is_some_and(|oo| oo.get_only("automatic-rename").is_some());
                if set {
                    let _ =
                        options::remove_or_default(core, Place::Tab(t), "automatic-rename", None);
                }
                if options::get_number(core, Place::Tab(t), "automatic-rename") == 0 {
                    seams::set_tab_name(core, t, "");
                }
            }
            Some(name) => {
                options::set_number(core, Place::Tab(t), "automatic-rename", 0);
                seams::set_tab_name(core, t, name);
            }
        }
        seams::redraw_window_borders(core, t);
        seams::status_window(core, t);
    }
    fn has_palette(&self) -> bool {
        true
    }
    fn palette_get(&self, n: i32) -> i32 {
        seams::palette(self.w.core, self.w.pane).get(n)
    }
    fn palette_set(&mut self, n: i32, colour: i32) -> bool {
        seams::palette_mut(self.w.core, self.w.pane).set(n, colour)
    }
    fn palette_clear(&mut self) {
        seams::palette_mut(self.w.core, self.w.pane).clear();
    }
    fn palette_set_fg(&mut self, colour: i32) {
        seams::palette_mut(self.w.core, self.w.pane).fg = colour;
    }
    fn palette_set_bg(&mut self, colour: i32) {
        seams::palette_mut(self.w.core, self.w.pane).bg = colour;
    }
    fn pane_flags_set(&mut self, flags: u32) {
        self.w.wp_mut().flags |= flags;
    }
    fn pane_flags_clear(&mut self, flags: u32) {
        self.w.wp_mut().flags &= !flags;
    }
    fn theme(&self) -> Theme {
        seams::theme(self.w.core, self.w.pane)
    }
    fn set_last_theme(&mut self, theme: Theme) {
        self.w.wp_mut().last_theme = theme;
    }
    fn pixel_size(&self) -> (u32, u32) {
        self.w
            .core
            .tabs
            .get(&self.tab())
            .map_or((0, 0), |t| (t.xpixel, t.ypixel))
    }
    fn fg_control_client(&self) -> i32 {
        seams::fg_control_client(self.w.core, self.w.pane)
    }
    fn default_fg(&self) -> i32 {
        seams::default_colours(self.w.core, self.w.pane).fg
    }
    fn pane_fg(&self) -> i32 {
        seams::pane_fg(self.w.core, self.w.pane)
    }
    fn pane_bg(&self) -> i32 {
        seams::pane_bg(self.w.core, self.w.pane)
    }
    fn paste_add(&mut self, data: Vec<u8>) {
        crate::objects::paste::add(self.w.core, None, data);
    }
    fn paste_top(&self) -> Option<Vec<u8>> {
        self.w.core.buffers.top().map(|pb| pb.data.clone())
    }
    /// EVENT_PANE_MESSAGE: true once a listener takes it.
    fn pane_message(&mut self, data: &[u8]) -> bool {
        let pane = self.w.pane;
        let listeners = self.w.core.registry.pane_messages.clone();
        listeners.iter().any(|f| f(self.w.core, pane, data))
    }
    fn version(&self) -> String {
        seams::version()
    }

    /// input_add_request's choice: of the attached clients whose session has the pane's tab
    /// and whose terminal has started, the most recently active (the first of equals).
    fn request_client(&self) -> Option<ClientId> {
        let t = self.tab();
        let core = &*self.w.core;
        let mut best: Option<(ClientId, std::time::Instant)> = None;
        for (&id, c) in &core.clients {
            if c.flags & CLIENT_UNATTACHEDFLAGS != 0 {
                continue;
            }
            let Some(s) = c.session.and_then(|s| core.sessions.get(&s)) else {
                continue;
            };
            if !s.tabs.values().any(|wl| wl.tab == t) {
                continue;
            }
            if c.tty.flags & crate::tty::flags::STARTED == 0 {
                continue;
            }
            if best.is_none_or(|(_, at)| c.activity_time > at) {
                best = Some((id, c.activity_time));
            }
        }
        best.map(|(id, _)| id)
    }
    fn client_palette(&self, client: ClientId, index: i32) -> Option<i32> {
        let c = seams::client_palette(self.w.core, client, index);
        (c != -1).then_some(c)
    }
    fn client_query_palette(&mut self, client: ClientId, index: i32) {
        seams::client_query_palette(self.w.core, client, index);
    }
    fn client_query_clipboard(&mut self, client: ClientId) {
        seams::client_query_clipboard(self.w.core, client);
    }
    fn now_ms(&self) -> u64 {
        seams::now_ms()
    }
}

/// Runs `f` with the pane's parser and its target, the parser put back after (unless the
/// pane went meanwhile). Nothing when the pane or its parser is gone.
fn with_parser(
    core: &mut Core,
    pane: PaneId,
    to_tty: bool,
    f: impl FnOnce(&mut InputParser, &mut PaneTarget<'_>),
) {
    let Some(mut ictx) = core.panes.get_mut(&pane).and_then(|wp| wp.input.take()) else {
        return;
    };
    let mut t = PaneTarget::start(core, pane, to_tty);
    f(&mut ictx, &mut t);
    t.stop();
    if let Some(wp) = core.panes.get_mut(&pane) {
        wp.input = Some(ictx);
    }
}

/// Whether the pane's own writes reach the terminals: no mode and no held picture over it.
fn shows_base(core: &Core, pane: PaneId) -> bool {
    core.panes
        .get(&pane)
        .is_some_and(|wp| wp.modes.is_empty() && wp.held.is_none())
}

impl InputParser {
    /// Parses a pane's output into its screen (input_parse_buffer).
    pub fn parse(core: &mut Core, pane: PaneId, bytes: &[u8]) {
        if bytes.is_empty() {
            return;
        }
        let Some(t) = core.panes.get(&pane).map(|wp| wp.tab) else {
            return;
        };
        seams::tab_update_activity(core, t);
        let Some(wp) = core.panes.get_mut(&pane) else {
            return;
        };
        wp.flags |= PANE_CHANGED;
        // Flag new input while in a mode.
        if !wp.modes.is_empty() {
            wp.flags |= PANE_UNSEENCHANGES;
        }
        // No pane for the writer while a mode or a held picture shows: the terminals aren't
        // drawn.
        let to_tty = shows_base(core, pane);
        with_parser(core, pane, to_tty, |ictx, t| ictx.parse_into(t, bytes));
        seams::release_drawn(core, pane);
        seams::draw_check(core, pane);
    }
}

/// input_reset for a pane (send-keys -R, a respawn): with `clear`, its screen reset too.
pub fn reset_pane(core: &mut Core, pane: PaneId, clear: bool) {
    let to_tty = shows_base(core, pane);
    with_parser(core, pane, to_tty, |ictx, t| ictx.reset(t, clear));
}

/// The pane's parser's timers, when its [`InputParser::deadline`] has come
/// (input_ground_timer_callback, input_request_timer_callback).
pub fn timer_pane(core: &mut Core, pane: PaneId) {
    let to_tty = shows_base(core, pane);
    with_parser(core, pane, to_tty, |ictx, t| ictx.timer(t));
}

/// Whether any pane's parser waits on this client's terminal (c->input_requests not empty).
pub fn client_has_requests(core: &Core, client: ClientId) -> bool {
    core.panes
        .values()
        .filter_map(|wp| wp.input.as_ref())
        .any(|ictx| ictx.client_requests(client).next().is_some())
}

/// input_cancel_requests: a client going takes its requests with it.
pub fn cancel_requests(core: &mut Core, client: ClientId) {
    let mut parsers: Vec<&mut InputParser> = core
        .panes
        .values_mut()
        .filter_map(|wp| wp.input.as_mut())
        .collect();
    super::request_cancel(&mut parsers, client);
}

/// input_request_reply: a client's terminal answered OSC 4 ? or OSC 52 ?; the pane whose
/// request it answers gets it.
pub fn request_reply(core: &mut Core, client: ClientId, reply: &RequestReply) {
    let panes: Vec<PaneId> = core
        .panes
        .iter()
        .filter(|(_, wp)| wp.input.is_some())
        .map(|(&id, _)| id)
        .collect();
    let found = {
        let mut parsers: Vec<&mut InputParser> = core
            .panes
            .values_mut()
            .filter_map(|wp| wp.input.as_mut())
            .collect();
        super::request_reply(&mut parsers, client, reply)
    };
    let Some((i, seq)) = found else { return };
    let pane = panes[i];
    let to_tty = shows_base(core, pane);
    with_parser(core, pane, to_tty, |ictx, t| ictx.answer(t, seq, reply));
}

/// input_key_pane: a key for the pane's program, encoded for the screen it shows (a mode's
/// or its own), written to its terminal. A mouse key reaches it only if the event was over it.
pub fn key_pane(
    core: &mut Core,
    pane: PaneId,
    key: crate::keys::KeyCode,
    m: Option<&crate::keys::Mouse>,
) -> Result<(), ()> {
    let Some(wp) = core.panes.get(&pane) else {
        return Ok(());
    };
    let mode = wp.modes.first().map_or(wp.base.mode, |md| md.screen().mode);
    let bytes = if key.is_mouse() {
        let Some(m) = m.filter(|m| m.pane == Some(pane)) else {
            return Ok(());
        };
        let at = crate::command::mouse_at(core, pane, m, false);
        let visible = at.is_some() && seams::pane_visible(core, pane);
        match super::keys::input_key_mouse(mode, m, at, visible) {
            Some(b) => b,
            None => return Ok(()),
        }
    } else {
        let env = PaneKeys { core };
        let mut out = Vec::new();
        let r = super::keys::input_key(mode, &env, &mut out, key);
        write_pane(core, pane, &out);
        return r;
    };
    write_pane(core, pane, &bytes);
    Ok(())
}

fn write_pane(core: &mut Core, pane: PaneId, bytes: &[u8]) {
    if bytes.is_empty() {
        return;
    }
    if let Some(pty) = core.panes.get_mut(&pane).and_then(|wp| wp.pty.as_mut()) {
        let _ = pty.write(bytes);
    }
}

struct PaneKeys<'c> {
    core: &'c Core,
}

impl super::keys::KeyEnv for PaneKeys<'_> {
    fn global_option(&self, name: &str) -> i64 {
        options::get_number(self.core, Place::Server, name)
    }
    fn unicode_bytes(&self, uc: u32) -> Vec<u8> {
        crate::screen::utf8::to_data(uc).bytes().to_vec()
    }
}
