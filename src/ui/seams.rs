//! What S8b calls in areas that haven't landed in ord-45-rust yet, each in one place so the
//! switch to the real call is one line when that area merges. Constants are the C's numbers.

use crate::ids::ClientId;
use crate::Core;

/// The client flags (S6's).
pub use crate::server::client::flags as client_flags;

/// Takes a menu or popup off a client (server_client_clear_overlay).
pub fn clear_overlay(core: &mut Core, c: ClientId) {
    crate::server::client::clear_overlay(core, c);
}

/// Records a line in the server's message log (server_add_message).
pub fn add_message(core: &mut Core, text: &str) {
    crate::server::add_message(core, text);
}

/// Takes a pane out of its mode (window_pane_reset_mode, S3).
pub fn reset_mode(core: &mut Core, wp: crate::ids::PaneId) {
    crate::objects::pane::reset_mode(core, wp)
}

/// Sizes every tab again for its clients (recalculate_sizes, S3).
pub fn recalculate_sizes(core: &mut Core) {
    crate::objects::resize::recalculate_sizes(core)
}

/// Draws a client again in full (server_redraw_client).
pub fn redraw_client(core: &mut Core, c: ClientId) {
    crate::server::fns::redraw_client(core, c);
}

/// The user's home folder (find_home, tmux.c): USERPROFILE then HOME on Windows, HOME on
/// other systems.
pub fn find_home() -> Option<String> {
    let get = |name: &str| std::env::var(name).ok().filter(|v| !v.is_empty());
    if cfg!(windows) {
        Some(
            get("USERPROFILE")
                .or_else(|| get("HOME"))
                .unwrap_or_else(|| "C:\\".into()),
        )
    } else {
        get("HOME")
    }
}

// Drawing: screen-write.c is S1's ScreenWrite; format-draw.c's format_draw (S4) and
// tty-draw.c's tty_draw_line (S9) are still to land.

use crate::screen::grid::DEFAULT_CELL;
use crate::screen::style::StyleRange;
use crate::screen::utf8::Utf8Data;
pub use crate::screen::write::BoxLines;
use crate::screen::write::{ScreenWrite, WriteTarget};
use crate::screen::{set_cursor_style, Cell, Screen};

/// The `menu-border-lines` / `popup-border-lines` choice as box lines (the table's order).
pub fn box_lines_from(n: i64) -> BoxLines {
    match n {
        0 => BoxLines::Single,
        1 => BoxLines::Double,
        2 => BoxLines::Heavy,
        3 => BoxLines::Simple,
        4 => BoxLines::Rounded,
        5 => BoxLines::Padded,
        6 => BoxLines::None,
        _ => BoxLines::Default,
    }
}

/// format_draw: `expanded` drawn from the cursor in `width` columns over `base`, its ranges
/// kept if asked.
pub fn format_draw(
    w: &mut ScreenWrite,
    h: &mut dyn WriteTarget,
    base: &Cell,
    width: u32,
    expanded: &str,
    ranges: Option<&mut Vec<StyleRange>>,
) {
    crate::format::draw::draw(w, h, base, width, expanded, ranges)
}

/// format_width.
pub fn format_width(expanded: &str) -> u32 {
    crate::format::draw::width(expanded)
}

/// format_trim_right.
pub fn format_trim_right(expanded: &str, limit: u32) -> String {
    crate::format::draw::trim_right(expanded, limit)
}

/// The cell an option's style makes (style_apply with an options tree): the default cell
/// with the style's colours and attributes, a format in it expanded with `ft`.
pub fn option_style(
    core: &Core,
    place: crate::options::Place,
    name: &str,
    ft: Option<&crate::format::Tree<'_>>,
) -> Cell {
    let mut gc = DEFAULT_CELL;
    if let Some(sy) = crate::options::string_to_style(core, place, name, ft) {
        gc.fg = sy.gc.fg;
        gc.bg = sy.gc.bg;
        gc.us = sy.gc.us;
        gc.attr |= sy.gc.attr;
    }
    gc
}

/// A double-line border's character (tty_acs_double_borders).
pub fn double_borders(cell_type: usize) -> Utf8Data {
    border_char(crate::screen::write::DOUBLE_BORDERS[cell_type])
}
/// A heavy-line border's character (tty_acs_heavy_borders).
pub fn heavy_borders(cell_type: usize) -> Utf8Data {
    border_char(crate::screen::write::HEAVY_BORDERS[cell_type])
}
fn border_char(s: &str) -> Utf8Data {
    crate::screen::utf8::fromcstr(s)
        .first()
        .copied()
        .unwrap_or_else(|| Utf8Data::one(b' '))
}

/// Whether two screens' grids differ (grid_compare).
pub fn screens_differ(a: &Screen, b: &Screen) -> bool {
    a.grid.differs(&b.grid)
}

// The terminal (tty.c and tty-draw.c, S9). A screen S8b owns (a status line, a menu) is
// lent whole; a pane's is named, so the terminal reads it from the core itself.

/// tty_draw_line: `nx` cells of `s`'s row `py` from `px`, at the client's `x`,`y`, over the
/// default cell.
#[allow(clippy::too_many_arguments)]
pub fn draw_line(
    core: &mut Core,
    c: ClientId,
    s: &Screen,
    px: u32,
    py: u32,
    nx: u32,
    x: u32,
    y: u32,
) {
    if let Some(mut t) = crate::tty::out::T::new(core, c) {
        t.draw_line(
            crate::tty::cmd::Src::Given(s),
            px,
            py,
            nx,
            x,
            y,
            &DEFAULT_CELL,
            None,
        );
    }
}
/// tty_draw_line of a pane's screen (the one it shows, a mode's included), over `defaults`
/// and with the pane's palette.
#[allow(clippy::too_many_arguments)]
pub fn draw_pane_line(
    core: &mut Core,
    c: ClientId,
    wp: crate::ids::PaneId,
    px: u32,
    py: u32,
    nx: u32,
    x: u32,
    y: u32,
    defaults: &Cell,
) {
    let palette = core.pane(wp).map(|p| p.palette.clone());
    if let Some(mut t) = crate::tty::out::T::new(core, c) {
        t.draw_line(
            crate::tty::cmd::Src::Pane(wp),
            px,
            py,
            nx,
            x,
            y,
            defaults,
            palette.as_ref(),
        );
    }
}
/// tty_draw_placeholders: the image placeholders of that pane line.
#[allow(clippy::too_many_arguments)]
pub fn draw_placeholders(
    core: &mut Core,
    c: ClientId,
    wp: crate::ids::PaneId,
    px: u32,
    py: u32,
    nx: u32,
    x: u32,
    y: u32,
) {
    if let Some(mut t) = crate::tty::out::T::new(core, c) {
        t.draw_placeholders(crate::tty::cmd::Src::Pane(wp), px, py, nx, x, y);
    }
}
/// tty_draw_images: a pane's images.
pub fn draw_images(core: &mut Core, c: ClientId, wp: crate::ids::PaneId) {
    crate::tty::cmd::draw_images(core, c, wp)
}
/// tty_default_colours: a pane's default cell (its window-style and window-active-style).
pub fn default_colours(core: &mut Core, wp: crate::ids::PaneId) -> Cell {
    crate::tty::life::default_colours(core, wp)
}
/// tty_cursor.
pub fn tty_cursor(core: &mut Core, c: ClientId, x: u32, y: u32) {
    crate::tty::life::cursor(core, c, x, y)
}
/// tty_set_line_size.
pub fn tty_set_line_size(core: &mut Core, c: ClientId, py: u32, size: i32) {
    if let Some(mut t) = crate::tty::out::T::new(core, c) {
        t.set_line_size(py, size);
    }
}
/// tty_cell over the default cell.
pub fn tty_cell(core: &mut Core, c: ClientId, gc: &Cell) {
    if let Some(mut t) = crate::tty::out::T::new(core, c) {
        t.cell(gc, &DEFAULT_CELL, None, None);
    }
}
/// tty_puts.
pub fn tty_puts(core: &mut Core, c: ClientId, s: &[u8]) {
    crate::tty::puts(core, c, s)
}
/// tty_sync_start.
pub fn tty_sync_start(core: &mut Core, c: ClientId) {
    crate::tty::life::sync_start(core, c)
}
/// tty_update_mode with the terminal's own mode and no screen.
pub fn tty_update_mode(core: &mut Core, c: ClientId) {
    let Some(mode) = core.clients.get(&c).map(|cl| cl.tty.mode) else {
        return;
    };
    crate::tty::life::update_mode(core, c, mode, None)
}
/// tty_reset.
pub fn tty_reset(core: &mut Core, c: ClientId) {
    crate::tty::life::reset(core, c)
}
/// tty_term_has(tty->term, TTYC_BIDI).
pub fn term_has_bidi(core: &Core, c: ClientId) -> bool {
    core.clients
        .get(&c)
        .and_then(|cl| cl.tty.term.as_ref())
        .is_some_and(|t| t.has(crate::draw::TermCode::Bidi))
}
/// screen_write_stop_sync for a pane whose program asked for a synchronized update.
pub fn pane_stop_sync(core: &mut Core, wp: crate::ids::PaneId) {
    // screen_write_stop_sync's screen part on the pane's base screen.
    if let Some(p) = core.panes.get_mut(&wp) {
        ScreenWrite::with(&mut crate::screen::write::OwnScreen(&mut p.base), |w, h| {
            w.stop_sync(h)
        });
    }
}
/// window_copy_get_current_offset: copy mode's place in its history, (offset, size).
pub fn copy_offset(core: &Core, wp: crate::ids::PaneId) -> Option<(i32, i32)> {
    super::copy::current_offset(core, wp).map(|(offset, size)| (offset as i32, size as i32))
}

/// tty_draw_line of a screen S8b owns over `defaults`, with `palette` (a popup's).
#[allow(clippy::too_many_arguments)]
pub fn draw_line_with(
    core: &mut Core,
    c: ClientId,
    s: &Screen,
    px: u32,
    py: u32,
    nx: u32,
    x: u32,
    y: u32,
    defaults: &Cell,
    palette: &crate::screen::colour::Palette,
) {
    if let Some(mut t) = crate::tty::out::T::new(core, c) {
        t.draw_line(
            crate::tty::cmd::Src::Given(s),
            px,
            py,
            nx,
            x,
            y,
            defaults,
            Some(palette),
        );
    }
}

/// tty_resize.
pub fn tty_resize(core: &mut Core, c: ClientId) {
    crate::tty::life::resize(core, c)
}

// A popup's program (S3's jobs) and its input (S2's parser and key encoding).

/// Runs a popup's program in a pseudo-console `sx` by `sy` (job_run with JOB_NOWAIT|JOB_PTY|
/// JOB_KEEPWRITE|JOB_DEFAULTSHELL, and JOB_HOLDSQUEUE when `holds_queue`): its output goes
/// to ui::popup::program_output(popup) and its end to ui::popup::program_exited(popup, wait
/// status, empty).
pub fn job_run_popup(
    core: &mut Core,
    popup: u64,
    run: &super::popup::Run,
    session: Option<crate::ids::SessionId>,
    holds_queue: bool,
    sx: u32,
    sy: u32,
    stdio: Option<ordos_platform::pty::PtyStdio>,
) -> Option<u32> {
    use crate::objects::job::{
        self, JOB_DEFAULTSHELL, JOB_HOLDSQUEUE, JOB_KEEPWRITE, JOB_NOWAIT, JOB_PTY,
    };
    let environment = (!run.environment.is_empty()).then(|| {
        let mut env = crate::objects::Environment::default();
        for (name, value) in &run.environment {
            env.set(name, 0, value);
        }
        env
    });
    let mut flags = JOB_NOWAIT | JOB_PTY | JOB_KEEPWRITE | JOB_DEFAULTSHELL;
    if holds_queue {
        flags |= JOB_HOLDSQUEUE;
    }
    let r = job::Run {
        cmd: run.shell.clone(),
        argv: run.argv.clone(),
        environment,
        session,
        cwd: run.cwd.clone(),
        flags,
        sx,
        sy,
        stdio,
    };
    // Its output goes into the popup as it comes (popup_job_update_cb); its end closes it as
    // its flags say (popup_job_complete_cb).
    let update: job::JobCallback = Box::new(move |core, id| {
        let bytes = job::take_input(core, id);
        super::popup::program_output(core, popup, &bytes);
    });
    let complete: job::JobCallback = Box::new(move |core, id| {
        let status = match job::status(core, id) {
            Some(ordos_platform::process::ExitStatus::Exited(c)) => c,
            Some(ordos_platform::process::ExitStatus::Signalled(s)) => s,
            None => 0,
        };
        super::popup::program_ended(core, popup, status, &[]);
    });
    job::run(core, r, Some(update), Some(complete))
}
/// Writes to a job's input.
pub fn job_write(core: &mut Core, job: u32, bytes: &[u8]) {
    crate::objects::job::write(core, job, bytes)
}
/// Resizes a job's pseudo-console.
pub fn job_resize(core: &mut Core, job: u32, sx: u32, sy: u32) {
    crate::objects::job::resize(core, job, sx, sy)
}
/// Ends and forgets a job.
pub fn job_free(core: &mut Core, job: u32) {
    crate::objects::job::free(core, job)
}
/// The pane a job's programs answer as, plus one (job_set_pane).
pub fn job_set_pane(core: &mut Core, job: u32, pane_plus_one: u32) {
    crate::objects::job::set_pane(core, job, pane_plus_one)
}
/// Moves a popup's program into a new pane beside the client's active one
/// (popup_make_pane's window_unzoom, layout_split_pane, window_add_pane,
/// layout_assign_pane, job_transfer, the screen and title moved, the world's shell,
/// window_set_active_pane): Err gives the screen back when it can't.
pub fn popup_to_pane(
    core: &mut Core,
    c: ClientId,
    job: u32,
    screen: Screen,
    left_right: bool,
) -> Result<(), Screen> {
    use crate::objects::{layout, needs, opts, pane, tab};
    // popup_make_pane: the client's current tab, unzoomed, split at its active pane.
    let Some(s) = core.clients.get(&c).and_then(|cl| cl.session) else {
        return Err(screen);
    };
    let Some(t) = core.sessions.get(&s).and_then(|sess| sess.current_tab()) else {
        return Err(screen);
    };
    tab::unzoom(core, t, true);
    let Some(wp) = core.tabs.get(&t).and_then(|w| w.active) else {
        return Err(screen);
    };
    let kind = if left_right {
        layout::LayoutType::LeftRight
    } else {
        layout::LayoutType::TopBottom
    };
    let Some(lc) = layout::split_pane(core, wp, kind, None, 0) else {
        return Err(screen);
    };
    let hlimit = opts::session_number(core, Some(s), "history-limit") as u32;
    let new_wp = tab::add_pane(core, t, None, hlimit, 0);
    layout::assign_pane(core, t, lc, new_wp, false);

    // job_transfer, and window_pane_set_event: the console's output is the new pane's now.
    let (pid, tty, mut pty) =
        crate::objects::job::transfer(core, job).unwrap_or((None, String::new(), None));
    if let Some(pty) = pty.as_mut() {
        pty.retag(crate::ids::Source::Pane(new_wp).encode());
    }
    let Some(p) = core.panes.get_mut(&new_wp) else {
        return Err(screen);
    };
    p.pid = pid;
    p.tty = tty;
    p.pty = pty;
    // The popup's screen, under the new pane's title, at the pane's size.
    let mut screen = screen;
    screen.set_title(p.base.title.clone());
    let (sx, sy) = (p.sx, p.sy);
    p.base = screen;
    p.base.resize(sx, sy, true);
    p.shell = Some(crate::world_shell::ROLE.to_string());
    tab::set_active_pane(core, t, new_wp, true);
    if let Some(p) = core.panes.get_mut(&new_wp) {
        p.flags |= pane::PANE_CHANGED;
    }
    Ok(())
}
/// A new input parser for a popup (input_init), kept by S2 for the popup's number.
pub fn input_popup_start(core: &mut Core, popup: u64) {
    core.piece_or_default::<PopupParsers>()
        .0
        .insert(popup, crate::input::InputParser::new());
    // input_free for popups that have gone since.
    let live: Vec<u64> = core.ui.popups.keys().copied().collect();
    core.piece_or_default::<PopupParsers>()
        .0
        .retain(|id, _| live.contains(id) || *id == popup);
}
/// Parses a popup's program output into its screen (input_parse_screen with the popup's
/// target: its client, palette and defaults).
pub fn input_parse_popup(core: &mut Core, popup: u64, bytes: &[u8]) {
    let Some(mut ictx) = core
        .piece_mut::<PopupParsers>()
        .and_then(|p| p.0.remove(&popup))
    else {
        return;
    };
    let Some(pd) = core.ui.popups.get_mut(&popup) else {
        return;
    };
    let c = pd.c;
    let screen = std::mem::replace(&mut pd.screen, Screen::new(1, 1, 0));
    let (defaults, palette) = (pd.defaults, pd.palette.clone());

    // popup_job_update_cb: while it parses, the client's overlay hides only the popup's menu,
    // so the program's own cells reach the terminal.
    let saved = core
        .clients
        .get_mut(&c)
        .map(|cl| cl.overlay.replace(Box::new(PopupParsing(popup))));

    let mut w = PopupWrite {
        core,
        c,
        screen,
        defaults,
        palette,
    };
    let sw = ScreenWrite::start(&mut w);
    let mut t = PopupTarget { sw, w, popup };
    ictx.parse_into(&mut t, bytes);
    let PopupTarget { mut sw, mut w, .. } = t;
    sw.stop(&mut w);
    let PopupWrite {
        core,
        screen,
        palette,
        ..
    } = w;

    if let (Some(saved), Some(cl)) = (saved, core.clients.get_mut(&c)) {
        cl.overlay = saved;
    }
    if let Some(pd) = core.ui.popups.get_mut(&popup) {
        pd.screen = screen;
        pd.palette = palette;
        core.piece_or_default::<PopupParsers>()
            .0
            .insert(popup, ictx);
    }
}

/// The popups' parsers by popup number (pd->ictx).
#[derive(Default)]
struct PopupParsers(std::collections::BTreeMap<u64, crate::input::InputParser>);

/// The client's overlay while a popup's program output is parsed: only the popup's menu, if
/// it has one, covers anything (c->overlay_check = menu_check_cb or NULL).
struct PopupParsing(u64);

impl crate::server::client::Overlay for PopupParsing {
    fn has_check(&self) -> bool {
        true
    }
    fn check(
        &self,
        core: &Core,
        c: ClientId,
        px: u32,
        py: u32,
        nx: u32,
    ) -> crate::server::client::VisibleRanges {
        match core.ui.popups.get(&self.0).and_then(|pd| pd.md.as_ref()) {
            Some(md) => crate::server::client::Overlay::check(md, core, c, px, py, nx),
            None => crate::server::client::VisibleRanges {
                ranges: vec![(px, nx)],
            },
        }
    }
    fn draw(&mut self, _core: &mut Core, _c: ClientId) {}
}

/// What a popup's parser writes: the popup's screen, lent out of it while it parses, with
/// each terminal command drawn for the popup's client (screen_write_start_callback with
/// popup_init_ctx_cb).
struct PopupWrite<'c> {
    core: &'c mut Core,
    c: ClientId,
    screen: Screen,
    defaults: Cell,
    palette: crate::screen::colour::Palette,
}

impl WriteTarget for PopupWrite<'_> {
    fn screen(&mut self) -> &mut Screen {
        &mut self.screen
    }
    /// popup_init_ctx_cb, then tty_write with the popup's screen and palette.
    fn tty(&mut self, cmd: crate::tty::TtyCmd, ctx: &mut crate::tty::TtyCtx) {
        ctx.defaults = self.defaults;
        ctx.redraw = Some(popup_redraw_cb);
        ctx.set_client = Some(popup_set_client_cb);
        ctx.target = crate::tty::CtxTarget::Overlay(self.c);
        crate::tty::cmd::write_screen(self.core, cmd, ctx, &self.screen, Some(&self.palette));
    }
}

/// popup_redraw_cb: the popup is drawn again whole.
fn popup_redraw_cb(core: &mut Core, ctx: &crate::tty::TtyCtx) {
    if let crate::tty::CtxTarget::Overlay(c) = ctx.target {
        if let Some(cl) = core.clients.get_mut(&c) {
            cl.flags |= client_flags::CLIENT_REDRAWOVERLAY;
        }
    }
}

/// popup_set_client_cb: only the popup's client, unless it redraws the overlay anyway, at
/// the popup's place inside its border.
fn popup_set_client_cb(core: &mut Core, ctx: &mut crate::tty::TtyCtx, c: ClientId) -> i32 {
    let crate::tty::CtxTarget::Overlay(pc) = ctx.target else {
        return 0;
    };
    if c != pc {
        return 0;
    }
    let Some(cl) = core.clients.get(&c) else {
        return 0;
    };
    if cl.flags & client_flags::CLIENT_REDRAWOVERLAY != 0 {
        return 0;
    }
    let Some(pd) = super::popup::of_client(core, c).and_then(|id| core.ui.popups.get(&id)) else {
        return 0;
    };
    ctx.bigger = false;
    ctx.wox = 0;
    ctx.woy = 0;
    ctx.wsx = cl.tty.sx;
    ctx.wsy = cl.tty.sy;
    let d = if pd.border_lines == BoxLines::None {
        0
    } else {
        1
    };
    ctx.xoff = pd.px + d;
    ctx.rxoff = pd.px + d;
    ctx.yoff = pd.py + d;
    ctx.ryoff = pd.py + d;
    1
}

/// input.c's context for a popup (input_init(NULL, the job's event, &pd->palette, c)): no
/// pane; replies go to its program.
struct PopupTarget<'c> {
    sw: ScreenWrite,
    w: PopupWrite<'c>,
    popup: u64,
}

impl PopupTarget<'_> {
    fn s(&self) -> &Screen {
        &self.w.screen
    }
    fn s_mut(&mut self) -> &mut Screen {
        &mut self.w.screen
    }
}

impl crate::input::Target for PopupTarget<'_> {
    crate::input::pane::screen_half!();

    /// A sixel image is placed at a pane's tab's cell size: a popup has none.
    fn sixel(&mut self, _data: &[u8], _p2: u32, _bg: i32) {}
    fn kitty(&mut self, _data: &[u8]) -> Option<Vec<u8>> {
        None
    }
    /// The popup's client's tty_set_selection.
    fn set_selection(&mut self, flags: &str, data: &[u8]) -> bool {
        if !self.w.core.clients.contains_key(&self.w.c) {
            return false;
        }
        crate::tty::life::set_selection(self.w.core, self.w.c, flags, data);
        true
    }
    fn is_pane(&self) -> bool {
        false
    }
    fn pane_option(&self, _name: &str) -> i64 {
        0
    }
    fn global_option(&self, name: &str) -> i64 {
        crate::options::get_number(self.w.core, crate::options::Place::Server, name)
    }
    /// input_reply: to the popup's program.
    fn reply(&mut self, bytes: &[u8]) {
        let core = &mut *self.w.core;
        if let Some(pd) = core.ui.popups.remove(&self.popup) {
            pd.send(core, bytes);
            core.ui.popups.insert(self.popup, pd);
        }
    }
    fn bell(&mut self) {}
    fn title_changed(&mut self) {}
    fn path_changed(&mut self, _changed: bool) {}
    fn rename_tab(&mut self, _name: Option<&str>) {}
    fn has_palette(&self) -> bool {
        true
    }
    fn palette_get(&self, n: i32) -> i32 {
        self.w.palette.get(n)
    }
    fn palette_set(&mut self, n: i32, colour: i32) -> bool {
        self.w.palette.set(n, colour)
    }
    fn palette_clear(&mut self) {
        self.w.palette.clear();
    }
    fn palette_set_fg(&mut self, colour: i32) {
        self.w.palette.fg = colour;
    }
    fn palette_set_bg(&mut self, colour: i32) {
        self.w.palette.bg = colour;
    }
    fn pane_flags_set(&mut self, _flags: u32) {}
    fn pane_flags_clear(&mut self, _flags: u32) {}
    fn theme(&self) -> crate::objects::pane::Theme {
        crate::objects::pane::get_theme(self.w.core, None)
    }
    fn set_last_theme(&mut self, _theme: crate::objects::pane::Theme) {}
    fn pixel_size(&self) -> (u32, u32) {
        (0, 0)
    }
    fn fg_control_client(&self) -> i32 {
        -1
    }
    fn default_fg(&self) -> i32 {
        self.w.defaults.fg
    }
    fn pane_fg(&self) -> i32 {
        -1
    }
    fn pane_bg(&self) -> i32 {
        -1
    }
    fn paste_add(&mut self, data: Vec<u8>) {
        crate::objects::paste::add(self.w.core, None, data);
    }
    fn paste_top(&self) -> Option<Vec<u8>> {
        self.w.core.buffers.top().map(|pb| pb.data.clone())
    }
    fn pane_message(&mut self, _data: &[u8]) -> bool {
        false
    }
    fn version(&self) -> String {
        crate::server::start::VERSION.to_string()
    }
    fn request_client(&self) -> Option<ClientId> {
        None
    }
    fn client_palette(&self, _client: ClientId, _index: i32) -> Option<i32> {
        None
    }
    fn client_query_palette(&mut self, _client: ClientId, _index: i32) {}
    fn client_query_clipboard(&mut self, _client: ClientId) {}
    fn now_ms(&self) -> u64 {
        ordos_platform::timer_ms()
    }
}

/// What input_key reads of the server: its global options and a Unicode key's bytes.
struct PopupKeys<'c>(&'c Core);

impl crate::input::keys::KeyEnv for PopupKeys<'_> {
    fn global_option(&self, name: &str) -> i64 {
        crate::options::get_number(self.0, crate::options::Place::Server, name)
    }
    fn unicode_bytes(&self, uc: u32) -> Vec<u8> {
        crate::screen::utf8::to_data(uc).bytes().to_vec()
    }
}
/// A key as the program in a screen of `mode` reads it (input_key).
pub fn input_key(core: &Core, mode: u32, key: u64) -> Option<Vec<u8>> {
    let mut out = Vec::new();
    crate::input::keys::input_key(
        mode,
        &PopupKeys(core),
        &mut out,
        ordos_platform::keys::KeyCode(key),
    )
    .ok()?;
    Some(out)
}
/// A mouse event at `x`,`y` of a screen of `mode` (input_key_get_mouse).
pub fn input_key_get_mouse(mode: u32, m: &crate::keys::Mouse, x: u32, y: u32) -> Option<Vec<u8>> {
    crate::input::keys::input_key_get_mouse(mode, m, x, y)
}
/// The global tab options' cursor style and colour on a screen (screen_set_default_cursor).
pub fn set_default_cursor_from_options(core: &Core, s: &mut Screen) {
    let place = crate::options::Place::GlobalTab;
    let colour = crate::options::get_number(core, place, "cursor-colour") as i32;
    let style = crate::options::get_number(core, place, "cursor-style") as u32;
    s.set_default_cursor(colour, style);
}
/// A palette from the global tab options (colour_palette_from_option).
pub fn palette_from_options(core: &Core) -> crate::screen::colour::Palette {
    let mut p = crate::screen::colour::Palette::default();
    let items: Vec<(u32, i32)> =
        match crate::options::get_item(core, crate::options::Place::GlobalTab, "pane-colours") {
            Some((_, o)) => match &o.value {
                crate::options::Value::Array(items) => items
                    .iter()
                    .filter_map(|(n, v)| match v {
                        crate::options::Value::Number(c) => Some((*n, *c as i32)),
                        _ => None,
                    })
                    .collect(),
                _ => Vec::new(),
            },
            None => Vec::new(),
        };
    p.from_option(items);
    p
}
/// A tool's popup is answered as it closes, with its program's exit and what it wrote, and
/// a command-line client without a session exits with its status (answer_popup_closed, the
/// client's retval). A popup no tool asked for answers nobody.
pub fn answer_popup_closed(core: &mut Core, item: u64, status: i32, output: &[u8]) {
    let mut client = None;
    let answer = crate::command::answer::popup(status, output.to_vec());
    crate::command::queue::Queue::with_item(core, item, |it| {
        client = it.client;
        it.answer(answer);
    });
    if let Some(cl) = client.and_then(|c| core.clients.get_mut(&c)) {
        if cl.session.is_none() {
            cl.retval = status;
        }
    }
}
/// The item was queued for no client (a hook's or config file's).
pub fn item_has_no_client(core: &mut Core, item: u64) -> bool {
    let mut none = false;
    crate::command::queue::Queue::with_item(core, item, |it| none = it.client.is_none());
    none
}

/// tty_window_offset: the client's view of its tab, (ox, oy, sx, sy).
pub fn window_offset(core: &Core, c: ClientId) -> (u32, u32, u32, u32) {
    let (_, ox, oy, sx, sy) = crate::tty::life::window_offset(core, c);
    (ox, oy, sx, sy)
}
