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
    let _ = (core, t);
    todo!("S3: window_update_activity (objects::tab::update_activity on ord-45-s3-objects)")
}

/// window_pane_release_drawn: a respawned pane's held picture goes once its program drew.
pub fn release_drawn(core: &mut Core, p: PaneId) {
    let _ = (core, p);
    todo!("S3: window_pane_release_drawn (objects::pane::release_drawn on ord-45-s3-objects)")
}

/// `if (wp->draw_wait != NULL) new_window_draw_check(wp)`: new-window -W's wait.
pub fn draw_check(core: &mut Core, p: PaneId) {
    let _ = (core, p);
    todo!("S3/S7a: wp->draw_wait and new_window_draw_check (cmd-new-window.c)")
}

/// wp->palette.
pub fn palette(core: &Core, p: PaneId) -> &Palette {
    let _ = (core, p);
    todo!("S3: wp->palette (Pane::palette on ord-45-s3-objects)")
}
pub fn palette_mut(core: &mut Core, p: PaneId) -> &mut Palette {
    let _ = (core, p);
    todo!("S3: wp->palette (Pane::palette on ord-45-s3-objects)")
}

/// window_pane_get_theme.
pub fn theme(core: &Core, p: PaneId) -> Theme {
    let _ = (core, p);
    todo!("S3: window_pane_get_theme (objects::pane::get_theme on ord-45-s3-objects)")
}
/// window_pane_get_fg_control_client.
pub fn fg_control_client(core: &Core, p: PaneId) -> i32 {
    let _ = (core, p);
    todo!("S3: window_pane_get_fg_control_client (objects::pane::get_fg_control_client)")
}
/// window_pane_get_fg.
pub fn pane_fg(core: &Core, p: PaneId) -> i32 {
    let _ = (core, p);
    todo!("S3: window_pane_get_fg (objects::pane::get_fg)")
}
/// window_pane_get_bg.
pub fn pane_bg(core: &Core, p: PaneId) -> i32 {
    let _ = (core, p);
    todo!("S3: window_pane_get_bg (objects::pane::get_bg)")
}
/// window_pane_visible.
pub fn pane_visible(core: &Core, p: PaneId) -> bool {
    let _ = (core, p);
    todo!("S3: window_pane_visible")
}

/// alerts_queue(w, WINDOW_BELL).
pub fn bell(core: &mut Core, t: TabId) {
    let _ = (core, t);
    todo!("S3: alerts_queue(w, WINDOW_BELL)")
}

/// window_set_name.
pub fn set_tab_name(core: &mut Core, t: TabId, name: &str) {
    let _ = (core, t, name);
    todo!("S3: window_set_name (objects::tab::set_name on ord-45-s3-objects)")
}

/// layout_fix_panes(w, NULL): the alternate screen came or went.
pub fn layout_fix_panes(core: &mut Core, t: TabId) {
    let _ = (core, t);
    todo!("S3: layout_fix_panes(w, NULL)")
}

/// The cursor moved in a pane: the tab's 10 ms offset timer (screen_write_offset_timer),
/// which calls tty_update_window_offset.
pub fn offset_timer(core: &mut Core, t: TabId) {
    let _ = (core, t);
    todo!("S3/S9: w->offset_timer (10 ms) then tty_update_window_offset")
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
    todo!("S6: getversion")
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
    let _ = (core, p);
    todo!("S9: tty_default_colours")
}
/// tty_window_offset: whether the tab is bigger than the client, and its offset and size.
pub fn window_offset(core: &Core, c: ClientId) -> (bool, u32, u32, u32, u32) {
    let _ = (core, c);
    todo!("S9: tty_window_offset (server::seams::tty_window_offset lacks its return value)")
}
/// tty_puts(&c->tty, "\033]4;<idx>;?\033\\") then tty_exchanged.
pub fn client_query_palette(core: &mut Core, c: ClientId, idx: i32) {
    let _ = (core, c, idx);
    todo!("S9: tty_puts of OSC 4 ?, tty_exchanged")
}
/// tty_putcode_ss(&c->tty, TTYC_MS, "", "?") then tty_exchanged.
pub fn client_query_clipboard(core: &mut Core, c: ClientId) {
    let _ = (core, c);
    todo!("S9: tty_putcode_ss(TTYC_MS, \"\", \"?\"), tty_exchanged")
}

// --- R3: the window link ---

/// c->tty.backend->palette(c->id, idx): a window client's palette, -1 for unknown.
pub fn client_palette(core: &Core, c: ClientId, idx: i32) -> i32 {
    let _ = (core, c, idx);
    todo!("R3: the window backend's palette")
}

// --- S10: session-set.c ---

/// session_set_changed: the set is saved again soon.
pub fn session_set_changed(core: &mut Core) {
    let _ = core;
    todo!("S10: session_set_changed")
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
    let _ = (sw, h, pixels, data);
    todo!("S1: screen::image::kitty::image_kitty with the pane's KittyState (wp->kitty_data)")
}

// --- The loop's clock ---

/// get_timer(): milliseconds on the monotonic clock.
pub fn now_ms() -> u64 {
    static START: std::sync::OnceLock<std::time::Instant> = std::sync::OnceLock::new();
    START.get_or_init(std::time::Instant::now).elapsed().as_millis() as u64 + 1
}
