//! Every call the pane's parser makes outside S1's screen and the input module: real where
//! the area's code is on ord-45-rust, `todo!` naming its owner and the C otherwise. Each is
//! one line for the integrator to point at the area's function once it lands.

use crate::ids::*;
use crate::objects::pane::Theme;
use crate::screen::colour::Palette;
use crate::screen::write::ScreenWrite;
use crate::screen::Cell;
use crate::Core;

// --- S3: window.c, alerts.c, notify.c, layout.c ---

/// window_update_activity(wp->window).
pub fn tab_update_activity(core: &mut Core, t: TabId) {
    crate::objects::tab::update_activity(core, t)
}

/// window_pane_release_drawn: a respawned pane's held picture goes once its program drew.
pub fn release_drawn(core: &mut Core, p: PaneId) {
    crate::objects::pane::release_drawn(core, p)
}

/// `if (wp->draw_wait != NULL) new_window_draw_check(wp)`: new-window -W's wait.
pub fn draw_check(core: &mut Core, p: PaneId) {
    if crate::commands::tab::new_tab_draw_waiting(core, p) {
        crate::commands::tab::new_tab_draw_check(core, p);
    }
}

/// wp->palette.
pub fn palette(core: &Core, p: PaneId) -> &Palette {
    &core.panes.get(&p).expect("the pane exists").palette
}
pub fn palette_mut(core: &mut Core, p: PaneId) -> &mut Palette {
    &mut core.panes.get_mut(&p).expect("the pane exists").palette
}

/// window_pane_get_theme.
pub fn theme(core: &Core, p: PaneId) -> Theme {
    crate::objects::pane::get_theme(core, Some(p))
}
/// window_pane_get_fg_control_client.
pub fn fg_control_client(core: &Core, p: PaneId) -> i32 {
    crate::objects::pane::get_fg_control_client(core, p)
}
/// window_pane_get_fg.
pub fn pane_fg(core: &Core, p: PaneId) -> i32 {
    crate::objects::pane::get_fg(core, p)
}
/// window_pane_get_bg.
pub fn pane_bg(core: &Core, p: PaneId) -> i32 {
    crate::objects::pane::get_bg(core, p)
}
/// window_pane_visible.
pub fn pane_visible(core: &Core, p: PaneId) -> bool {
    crate::objects::pane::visible(core, p)
}

/// alerts_queue(w, WINDOW_BELL).
pub fn bell(core: &mut Core, t: TabId) {
    crate::objects::alerts::queue(core, t, crate::objects::tab::TAB_BELL)
}

/// window_set_name.
pub fn set_tab_name(core: &mut Core, t: TabId, name: &str) {
    crate::objects::tab::set_name(core, t, name)
}

/// layout_fix_panes(w, NULL): the alternate screen came or went.
pub fn layout_fix_panes(core: &mut Core, t: TabId) {
    crate::objects::layout::fix_panes(core, t, None)
}

/// The cursor moved in a pane: the tab's 10 ms offset timer (screen_write_offset_timer),
/// which calls tty_update_window_offset.
pub fn offset_timer(core: &mut Core, t: TabId) {
    crate::ui::arm(
        core,
        crate::ui::timers::TAB_OFFSET,
        t.0,
        std::time::Duration::from_millis(10),
    );
}

/// notify_pane.
pub fn notify_pane(core: &mut Core, name: &str, p: PaneId) {
    crate::server::seams::notify_pane(core, name, p)
}

// --- S6: server-fn.c, tmux.c ---

pub fn redraw_window_borders(core: &mut Core, t: TabId) {
    crate::server::fns::redraw_window_borders(core, t)
}
pub fn status_window(core: &mut Core, t: TabId) {
    crate::server::fns::status_window(core, t)
}
/// getversion().
pub fn version() -> String {
    crate::server::start::VERSION.to_string()
}

// --- S8b: status.c ---

/// status_at_line and status_line_size.
pub fn status_at_line(core: &Core, c: ClientId) -> (i32, u32) {
    crate::server::seams::status_at_line(core, c)
}

// --- S9: tty.c ---

/// tty_write.
pub fn tty_write(core: &mut Core, cmd: crate::tty::TtyCmd, ctx: &mut crate::tty::TtyCtx) {
    crate::tty::write(core, cmd, ctx)
}
/// tty_default_colours(&defaults, wp).
pub fn default_colours(core: &Core, p: PaneId) -> Cell {
    crate::tty::life::default_colours_now(core, p)
}
/// tty_window_offset: whether the tab is bigger than the client, and its offset and size.
pub fn window_offset(core: &Core, c: ClientId) -> (bool, u32, u32, u32, u32) {
    crate::tty::life::window_offset(core, c)
}
/// tty_puts(&c->tty, "\033]4;<idx>;?\033\\") then tty_exchanged.
pub fn client_query_palette(core: &mut Core, c: ClientId, idx: i32) {
    crate::tty::puts(core, c, format!("\x1b]4;{idx};?\x1b\\").as_bytes());
    if let Some(cl) = core.clients.get_mut(&c) {
        crate::tty::exchanged(&mut cl.tty);
    }
}
/// tty_putcode_ss(&c->tty, TTYC_MS, "", "?") then tty_exchanged.
pub fn client_query_clipboard(core: &mut Core, c: ClientId) {
    if let Some(mut t) = crate::tty::out::T::new(core, c) {
        t.putcode_ss(crate::draw::TermCode::Ms, "", "?");
        crate::tty::exchanged(t.tty());
    }
}

// --- R3: the window link ---

/// c->tty.backend->palette(c->id, idx): a window client's palette, -1 for unknown.
pub fn client_palette(core: &Core, c: ClientId, idx: i32) -> i32 {
    // Stated difference until the window's backend answers without &mut: a window client's
    // palette counts as unknown, so a program's OSC 4 query is asked of its terminal.
    let _ = (core, c, idx);
    -1
}

// --- S10: session-set.c ---

/// session_set_changed: the set is saved again soon.
pub fn session_set_changed(core: &mut Core) {
    crate::restore::set::changed(core)
}

// --- S1: image-kitty.c (on ord-45-s1-screen b4ae25a2, not yet on ord-45-rust) ---

/// image_kitty(wp, sctx, data): screen::image::kitty::image_kitty(&mut <the pane's
/// KittyState>, sw, h, (xpixel, ypixel), data), the state reached through one accessor
/// until the integrator places it.
pub fn kitty(
    sw: &mut ScreenWrite,
    h: &mut super::pane::PaneWrite<'_>,
    pixels: (u32, u32),
    data: &[u8],
) -> Option<Vec<u8>> {
    // The state is lent out of the pane while the writer holds the pane's target.
    let mut state = h
        .core
        .panes
        .get_mut(&h.pane)
        .map(|p| std::mem::take(&mut p.kitty))
        .unwrap_or_default();
    let answer = crate::screen::image::kitty::image_kitty(&mut state, sw, h, pixels, data);
    if let Some(p) = h.core.panes.get_mut(&h.pane) {
        p.kitty = state;
    }
    answer
}

// --- The loop's clock ---

/// get_timer(): milliseconds on the monotonic clock.
pub fn now_ms() -> u64 {
    static START: std::sync::OnceLock<std::time::Instant> = std::sync::OnceLock::new();
    START
        .get_or_init(std::time::Instant::now)
        .elapsed()
        .as_millis() as u64
        + 1
}
