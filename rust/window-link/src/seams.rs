//! What the link asks of the core (objects.c's client half, draw.h's terminal calls), read
//! from the core's own state where it is public, and the few calls another area still owes
//! (each `todo!` names its area). One place, so the assembly sees what the link needs.

use ordos_sessions::ids::*;
use ordos_sessions::server::client::flags::*;
use ordos_sessions::tty::flags as tty_flags;
use ordos_sessions::Core;

pub fn exists(core: &Core, c: ClientId) -> bool {
    core.clients.contains_key(&c)
}

fn has(core: &Core, c: ClientId, f: u64) -> bool {
    core.clients.get(&c).is_some_and(|cl| cl.flags & f != 0)
}

/// A window: its drawing is cells (client_is_window).
pub fn is_window(core: &Core, c: ClientId) -> bool {
    has(core, c, CLIENT_CELLS)
}
pub fn is_identified(core: &Core, c: ClientId) -> bool {
    has(core, c, CLIENT_IDENTIFIED)
}
pub fn is_exiting(core: &Core, c: ClientId) -> bool {
    has(core, c, CLIENT_EXIT)
}
pub fn is_dead(core: &Core, c: ClientId) -> bool {
    has(core, c, CLIENT_DEAD)
}
pub fn is_attached(core: &Core, c: ClientId) -> bool {
    has(core, c, CLIENT_ATTACHED)
}
/// Control mode is not ported (PLAN 1.7): no client is a control client.
pub fn is_control(_core: &Core, _c: ClientId) -> bool {
    false
}

/// The client leaves (client_exit).
pub fn exit(core: &mut Core, c: ClientId) {
    if let Some(cl) = core.clients.get_mut(&c) {
        cl.flags |= CLIENT_EXIT;
    }
}

pub fn name(core: &Core, c: ClientId) -> String {
    core.clients
        .get(&c)
        .map_or_else(|| format!("client {}", c.0), |cl| cl.name.clone())
}

pub fn pid(core: &Core, c: ClientId) -> u32 {
    core.clients.get(&c).and_then(|cl| cl.pid).unwrap_or(0)
}

pub fn session(core: &Core, c: ClientId) -> Option<SessionId> {
    core.clients.get(&c)?.session
}

/// The tab its session shows (client_tab).
pub fn tab(core: &Core, c: ClientId) -> Option<TabId> {
    ordos_sessions::server::seams::session_current_tab(core, session(core, c)?)
}

/// When it was last used (client_activity): later compares greater.
pub fn activity(core: &Core, c: ClientId) -> Option<std::time::Instant> {
    core.clients.get(&c).map(|cl| cl.activity_time)
}

/// Every client, by number.
pub fn clients(core: &Core) -> Vec<ClientId> {
    core.clients.keys().copied().collect()
}

/// Its terminal is open (draw_terminal_open).
pub fn terminal_open(core: &Core, c: ClientId) -> bool {
    core.clients
        .get(&c)
        .is_some_and(|cl| cl.tty.flags & tty_flags::OPENED != 0)
}

/// Its output is blocked (draw_terminal_blocked).
pub fn terminal_blocked(core: &Core, c: ClientId) -> bool {
    core.clients
        .get(&c)
        .is_some_and(|cl| cl.tty.flags & tty_flags::BLOCK != 0)
}

/// A pane's place in its tab: offset and size (pane_place).
pub fn pane_place(core: &Core, p: PaneId) -> Option<(u32, u32, u32, u32)> {
    let wp = core.pane(p)?;
    Some((wp.xoff, wp.yoff, wp.sx, wp.sy))
}

/// A pane shows: its tab isn't zoomed, or it is the zoomed one (window_pane_visible).
pub fn pane_visible(core: &Core, p: PaneId) -> bool {
    let Some(wp) = core.pane(p) else { return false };
    match core.tab(wp.tab) {
        Some(w) => !w.zoomed() || w.active == Some(p),
        None => false,
    }
}

/// A pane's spare-space request (ATT-37), u32::MAX for none.
pub fn pane_spare_row(core: &Core, p: PaneId) -> u32 {
    core.pane(p).map_or(u32::MAX, |wp| wp.at_spare_row)
}

pub fn pane_set_spare_row(core: &mut Core, p: PaneId, row: u32) {
    if let Some(wp) = core.panes.get_mut(&p) {
        wp.at_spare_row = row;
    }
}

pub fn pane_tab(core: &Core, p: PaneId) -> Option<TabId> {
    core.pane(p).map(|wp| wp.tab)
}

/// A tab's own value of a string option, if it holds one (option_tab_get).
pub fn tab_option(core: &Core, w: TabId, name: &str) -> Option<String> {
    use ordos_sessions::options::{self, Place};
    options::options_at(core, Place::Tab(w))?.get_only(name)?;
    Some(options::get_string(core, Place::Tab(w), name).to_string())
}

pub fn set_tab_option(core: &mut Core, w: TabId, name: &str, value: &str) {
    use ordos_sessions::options::{self, Place};
    if core.tabs.contains_key(&w) {
        options::set_string(core, Place::Tab(w), name, false, value);
    }
}

/// The window's offset and size in the client (client_tab_view, tty_window_offset).
pub fn tab_view(core: &Core, c: ClientId) -> (u32, u32, u32, u32) {
    if !exists(core, c) {
        return (0, 0, 0, 0);
    }
    ordos_sessions::server::seams::tty_window_offset(core, c)
}

/// The status lines drawn above the window (client_rows_above).
pub fn rows_above(core: &Core, c: ClientId) -> u32 {
    use ordos_sessions::server::seams;
    let Some(s) = session(core, c) else { return 0 };
    let (_, mut lines) = seams::status_at_line(core, c);
    if seams::status_message_active(core, c) || seams::status_prompt_active(core, c) {
        lines = lines.max(1);
    }
    if lines != 0 && seams::session_option_number(core, s, "status-position") == 0 {
        return lines;
    }
    0
}

/// Writes a string to an escape-code terminal whole: nothing is discarded until the output
/// has all gone (draw_terminal_write_whole).
pub fn write_whole(core: &mut Core, c: ClientId, bytes: &[u8]) {
    if !core.clients.contains_key(&c) {
        return;
    }
    ordos_sessions::tty::puts(core, c, bytes);
    if let Some(cl) = core.clients.get_mut(&c) {
        cl.tty.flags |= ordos_sessions::tty::flags::NOBLOCK;
    }
}

/// A status message, ignoring styles, not freezing (client_status_message(c, 0, 1, 0, 1)).
pub fn status_message(core: &mut Core, c: ClientId, text: &str) {
    if exists(core, c) {
        ordos_sessions::server::seams::status_message_set_with(core, c, 0, true, false, true, text);
    }
}

/// The session set has changed and should be saved (session_set_changed, S10).
pub fn session_set_changed(core: &mut Core) {
    ordos_sessions::server::seams::session_set_changed(core)
}

/// Redraw a client whole (client_redraw).
pub fn redraw(core: &mut Core, c: ClientId) {
    if exists(core, c) {
        ordos_sessions::server::fns::redraw_client(core, c);
    }
}

/// A window's cells, through its backend (tty_cells_find).
pub fn with_cells<R>(
    core: &mut Core,
    c: ClientId,
    f: impl FnOnce(&mut crate::cells::Cells, &mut ordos_sessions::draw::DrawTerminal) -> R,
) -> Option<R> {
    // Through the terminal model, so what the cells send goes at once (tty::draw).
    ordos_sessions::tty::draw(core, c, |b, dt| {
        b.as_any_mut()
            .downcast_mut::<crate::cells::Cells>()
            .map(|cells| f(cells, dt))
    })
    .flatten()
}

/// Whether a client is a window drawn by cells (tty_cells_has).
pub fn has_cells(core: &mut Core, c: ClientId) -> bool {
    with_cells(core, c, |_, _| ()).is_some()
}

/// A picture ID carried across a move is in use: no picture given an ID later gets the same
/// one (draw_picture_id_taken, image_at_id_taken).
pub fn picture_id_taken(_core: &mut Core, id: u32) {
    ordos_sessions::screen::image::at_id_taken(id);
}

// The started roles (R1's started.c), which `window raise` starts the window through.

/// Starts the world's window from this program's own file with `args`, as a role ready once
/// it connects, with the environment of no session (TERM, COLORTERM), taking the foreground
/// when `front` (started_start(argc, argv, 1, NULL, env, 0, STARTED_READY_CONNECTED, 0,
/// front)): its started instance.
pub fn start_window(core: &mut Core, args: &[String], front: bool) -> Result<u64, String> {
    ordos_roles::started::start_self(core, args, ordos_roles::started::Readiness::Connected, front)
}

/// Calls `ended` with how a started instance ended and what it printed, once it ends before
/// it is ready (started_watch(id, STARTED_WATCH_END, ...)).
pub fn watch_end(core: &mut Core, instance: u64, ended: fn(&mut Core, u64, &str, &str)) {
    ordos_roles::started::watch_end(core, instance, ended);
}

/// Whether a role is starting and not yet ready (started_role_coming).
pub fn role_coming(core: &Core, role: &str) -> bool {
    ordos_roles::started::role_coming(core, role)
}

/// A role ready once it connects has connected (started_connected).
pub fn role_connected(core: &mut Core, pid: u32) {
    ordos_roles::started::connected(core, pid)
}
