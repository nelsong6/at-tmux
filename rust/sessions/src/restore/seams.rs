//! Every call S10 makes into another area, in one place (as options/seams.rs is for S4): what
//! session-set.c and server-upgrade.c reached directly in server.c, server-client.c and log.c
//! (S6), window.c, layout-custom.c and job.c (S3), cmd-wait-for.c (S7c), menu.c and status.c
//! (S8b), registry.c's ending questions (R4) and the OS (P1). One still `todo!` is an area
//! that hasn't landed on ord-45-rust yet, switched to that area's function when it does.

use crate::ids::*;

/// log_debug (S6).
pub fn log_debug(text: &str) {
    crate::objects::log_debug(text);
}

/// log_message: a line in the world's log, with its fields (S6).
pub fn log_message(message: &str, fields: &[(&str, &str)]) {
    crate::options::seams::log_message(message, fields);
}

/// server_add_message: a line in the server's message log (S6, through the queue's outlet).
pub fn add_message(core: &mut crate::Core, text: &str) {
    match core.queue.outlet {
        Some(outlet) => (outlet.message)(core, text),
        None => core
            .queue
            .undelivered
            .push(crate::command::queue::Undelivered::Message(text.to_string())),
    }
}

/// The server's socket path (S6: socket_path).
pub fn socket_path(core: &crate::Core) -> String {
    todo!("S6: socket_path")
}

/// status_message_set on a client: `text` for `delay` (None for the display-time option,
/// Some(0) until the next message, Some(-1) until a key), as session-set.c showed its
/// progress (S8b).
pub fn status_message(core: &mut crate::Core, client: ClientId, text: &str, delay: Option<i64>, ignore_keys: bool) {
    todo!("S8b: status_message_set({client:?}, {text})")
}

/// A tab's layout as text, its unzoomed one when `saved` (S3: layout_dump).
pub fn layout_dump(core: &crate::Core, tab: TabId, saved: bool) -> String {
    todo!("S3: layout_dump({tab})")
}

/// Is a tab closing (S3: window_closing)?
pub fn tab_closing(core: &crate::Core, tab: TabId) -> bool {
    todo!("S3: window_closing({tab})")
}

/// Is a client one a hook's program (a job holding the global queue) runs (S3:
/// job_holds_queue)?
pub fn holds_queue(core: &crate::Core, client: Option<ClientId>) -> bool {
    todo!("S3: job_holds_queue")
}

/// cmd_wait_for_latch: a channel that stays signalled while `on` (S7c).
pub fn channel_latch(core: &mut crate::Core, channel: &str, on: bool) {
    todo!("S7c: cmd_wait_for_latch({channel}, {on})")
}

/// The programs panes run now, one look at the process table for all (P1:
/// win32_pane_commands; on Unix, each pane's terminal's foreground process).
pub fn pane_commands(core: &crate::Core, panes: &[PaneId]) -> Vec<Option<String>> {
    todo!("P1: pane_commands")
}

/// The folder a pane's program is in (P1: osdep_get_cwd), or None.
pub fn pane_folder(core: &crate::Core, pane: PaneId) -> Option<String> {
    let pid = core.panes.get(&pane)?.pid?;
    ordos_platform::process_folder(pid).map(|p| p.to_string_lossy().into_owned())
}

/// Is Windows ending this session (GetSystemMetrics(SM_SHUTTINGDOWN), P1)? Never elsewhere.
pub fn shutting_down() -> bool {
    if cfg!(windows) {
        todo!("P1: GetSystemMetrics(SM_SHUTTINGDOWN)")
    }
    false
}

/// How the server before this one ended (registry.c's ending questions, which the flight
/// record answers, R4).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Ending {
    Unknown,
    Killed,
    Crashed,
    Windows,
    SignedIn,
}

/// ending_ended: how the server with `pid`, last seen at `seen` (unix seconds), ended, with
/// its report and its crash text.
pub fn ending_ended(core: &crate::Core, pid: i64, seen: i64) -> (Ending, Option<String>, Option<String>) {
    todo!("R4: ending_ended({pid}, {seen})")
}

/// ending_signed_in: when this sign-in began (unix seconds), 0 if that can't be told.
pub fn ending_signed_in(core: &crate::Core) -> i64 {
    todo!("R4/P1: ending_signed_in")
}

/// A client that can show a menu: it has a session, shows no overlay, and isn't a control
/// client, dead, exiting or suspended (S6's flags, S8b's overlay).
pub fn client_can_show(core: &crate::Core, client: ClientId) -> bool {
    todo!("S6/S8b: c->session && !c->overlay_draw && !(CONTROL|DEAD|EXIT|SUSPENDED)")
}

/// A client attached to a session and not a control client (ss_job_show's and ss_flush's
/// test, S6's flags).
pub fn client_shows_session(core: &crate::Core, client: ClientId) -> bool {
    todo!("S6: c->session != NULL && !(c->flags & CLIENT_CONTROL)")
}

/// Is a client dead (CLIENT_DEAD, S6)?
pub fn client_dead(core: &crate::Core, client: ClientId) -> bool {
    todo!("S6: CLIENT_DEAD")
}

/// server_client_set_session (S6).
pub fn set_client_session(core: &mut crate::Core, client: ClientId, session: SessionId) {
    todo!("S6: server_client_set_session")
}

/// server_client_clear_overlay (S6).
pub fn clear_overlay(core: &mut crate::Core, client: ClientId) {
    todo!("S6: server_client_clear_overlay")
}

/// Shows a built-in menu on a client, centred, with no command item (a timer's): menu_display
/// with typed entries. A pick runs its entry's action with the client as the item's; a menu
/// closed without a pick calls `closed` with the client. Err when the client is too small
/// for it (S8b).
pub fn show_menu(
    core: &mut crate::Core,
    client: ClientId,
    title: &str,
    entries: Vec<crate::ui::menu::MenuEntry>,
    closed: fn(&mut crate::Core, ClientId),
) -> Result<(), ()> {
    todo!("S8b: menu_display on a client, centred, with a close callback")
}

/// A unix time as local time through strftime (S4: format::time's localtime and strftime).
pub fn strftime_local(fmt: &str, t: i64) -> String {
    todo!("S4: format::time::strftime({fmt}, localtime({t}))")
}

/// A unix time's local year and day of the year (S4: format::time::localtime's tm_year and
/// tm_yday).
pub fn local_year_day(t: i64) -> (i32, i32) {
    todo!("S4: format::time::localtime({t})")
}

/// A word quoted so the parser reads it back as itself (S5: args_escape).
pub fn escape(word: &str) -> String {
    crate::command::parse::escape(word)
}

/// A command line's words, as the parser reads them (S5/L1: the language's words split).
pub fn split(text: &str) -> Result<Vec<String>, String> {
    at_language::words::split(text)
}
