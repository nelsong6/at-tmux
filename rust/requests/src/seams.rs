//! Everything the requests piece reaches in the core, in one place (requests.h's role for the
//! C). Each function names the interface it stands for; the few the core doesn't have yet are
//! `todo!` with the area that owns them, asked of the integrator (ORD-45, "Interface for R2").
//! When they land, only this file changes.

#![allow(unused_variables, dead_code)]

use crate::Requests;
use at_language::Answer;
use ordos_sessions::ids::*;
use ordos_sessions::server::client::flags::{
    CLIENT_CELLS, CLIENT_DEAD, CLIENT_IDENTIFIED, CLIENT_TOOL, CLIENT_UTF8,
};
use ordos_sessions::Core;

/// The language's frames on a tool's connection (tmux-protocol.h, connection.h).
pub use ordos_sessions::server::proto::{
    MSG_LANGUAGE_ANSWER, MSG_LANGUAGE_EVENT, MSG_LANGUAGE_REQUEST,
};

/// The requests piece's own state in the core (core.pieces).
pub fn state(core: &Core) -> &Requests {
    static EMPTY: std::sync::OnceLock<Requests> = std::sync::OnceLock::new();
    core.piece::<Requests>()
        .unwrap_or_else(|| EMPTY.get_or_init(Requests::default))
}
pub fn state_mut(core: &mut Core) -> &mut Requests {
    core.piece_or_default::<Requests>()
}

// ------------------------------------------------------------------ clients (S6)

/// client_is_dead: gone from the core, or marked dead.
pub fn client_dead(core: &Core, c: ClientId) -> bool {
    core.client(c).is_none_or(|cl| cl.has(CLIENT_DEAD))
}
pub fn client_is_tool(core: &Core, c: ClientId) -> bool {
    core.client(c).is_some_and(|cl| cl.has(CLIENT_TOOL))
}
/// A window's or a tmux client's connection (CLIENT_CELLS or CLIENT_IDENTIFIED).
pub fn client_is_identified(core: &Core, c: ClientId) -> bool {
    core.client(c)
        .is_some_and(|cl| cl.has(CLIENT_CELLS | CLIENT_IDENTIFIED))
}
pub fn client_is_low_trust(core: &Core, c: ClientId) -> bool {
    core.client(c).is_some_and(|cl| cl.low_trust)
}
pub fn client_name(core: &Core, c: ClientId) -> String {
    core.client(c).map_or_else(String::new, |cl| cl.name.clone())
}
/// The connection's process (client_pid): -1 unknown.
pub fn client_pid(core: &Core, c: ClientId) -> i64 {
    core.client(c).and_then(|cl| cl.pid).map_or(-1, i64::from)
}
pub fn client_session(core: &Core, c: ClientId) -> Option<SessionId> {
    core.client(c).and_then(|cl| cl.session)
}
/// The clients, in the order the core keeps them (client_list).
pub fn clients(core: &Core) -> Vec<ClientId> {
    core.clients.keys().copied().collect()
}
/// client_become_tool: CLIENT_TOOL and UTF8, its pid, no terminal, named `tool-<pid>`.
pub fn become_tool(core: &mut Core, c: ClientId, pid: i64) {
    let Some(cl) = core.clients.get_mut(&c) else {
        return;
    };
    cl.flags |= CLIENT_TOOL | CLIENT_UTF8;
    cl.pid = u32::try_from(pid).ok();
    cl.ttyname = String::new();
    cl.name = format!("tool-{pid}");
    let name = cl.name.clone();
    log_debug(&format!("client {} is a tool ({name})", c.0));
}
/// client_rename_tool: a tool carried by the move is named `tool-<pid>` again.
pub fn rename_tool(core: &mut Core, c: ClientId) {
    if let Some(cl) = core.clients.get_mut(&c) {
        cl.name = format!("tool-{}", cl.pid.map_or(-1, i64::from));
    }
}
pub fn client_has_cwd(core: &Core, c: ClientId) -> bool {
    core.client(c).is_some_and(|cl| cl.cwd.is_some())
}
pub fn client_set_cwd(core: &mut Core, c: ClientId, cwd: &str) {
    if let Some(cl) = core.clients.get_mut(&c) {
        cl.cwd = Some(cwd.into());
    }
}
/// Sends one frame on a client's connection (connection_send); false if it can't take it.
pub fn send(core: &mut Core, c: ClientId, kind: u32, bytes: &[u8]) -> bool {
    #[cfg(test)]
    if core.clients.contains_key(&c) {
        state_mut(core).outbox.push((c, kind, bytes.to_vec()));
        return true;
    }
    core.clients
        .get_mut(&c)
        .is_some_and(|cl| cl.send(kind, bytes))
}
/// Ends a client's connection once what was sent has gone (connection_end).
pub fn end_connection(core: &mut Core, c: ClientId) {
    if let Some(peer) = core.clients.get_mut(&c).and_then(|cl| cl.peer.as_mut()) {
        peer.kill();
    }
}
/// The home folder programs start in when the caller's can't be used (home_folder).
pub fn home_folder() -> Option<String> {
    std::env::var(if cfg!(windows) { "USERPROFILE" } else { "HOME" })
        .ok()
        .filter(|h| !h.is_empty())
}
/// access(cwd, X_OK): a folder a program can start in.
pub fn usable_folder(path: &str) -> bool {
    std::fs::metadata(path).is_ok_and(|m| m.is_dir())
}

// ------------------------------------------------------------------ the queue (S5)

pub use ordos_sessions::command::queue::{Item, Origin, Queue};

/// An answer the queue finished for a tool request, by its number: the sink requests
/// registers keeps it until the request's answer turn takes it.
pub fn take_answer(core: &mut Core, number: u64) -> Option<Answer> {
    state_mut(core).finished.remove(&number)
}

/// The tool request an item's commands answer, by its number (S5: Item::answer_request).
pub fn item_answer_request(core: &Core, item: &Item) -> Option<u64> {
    item.answer_request(core)
}

// ------------------------------------------------------------------ waits (waits.rs)

pub use ordos_sessions::waits::{WaitOn, Waited};

/// Starts waiting (channel_wait, move_wait, role_wait, shown_wait); `ticket` comes back with
/// the answer through waits::waited.
pub fn wait(core: &mut Core, ticket: u64, on: &WaitOn) -> Waited {
    ordos_sessions::waits::wait(core, ticket, on)
}
/// A wait carried by the move goes on in this build (move_wait_carried and the others).
pub fn wait_carried(core: &mut Core, ticket: u64, on: &WaitOn) {
    with_waiter(core, on, |w, core| w.carried(core, ticket, on));
}
/// A wait is given up (channel_wait_cancel and the others).
pub fn wait_cancel(core: &mut Core, ticket: u64, on: &WaitOn) {
    with_waiter(core, on, |w, core| w.cancel(core, ticket));
}

/// Runs `f` on the waiter for `on`'s kind, the waiters taken out while it runs, as
/// waits::wait does.
fn with_waiter(
    core: &mut Core,
    on: &WaitOn,
    f: impl FnOnce(&mut Box<dyn ordos_sessions::waits::Waiter>, &mut Core),
) {
    let mut waiters = std::mem::take(&mut core.registry.waiters);
    if let Some(w) = waiters.iter_mut().find(|w| w.handles(on)) {
        f(w, core);
    }
    let added = std::mem::take(&mut core.registry.waiters);
    waiters.extend(added);
    core.registry.waiters = waiters;
}

// ------------------------------------------------------------------ objects (S3)

/// The live pane whose program is the process or one of its parents (pane_of_process).
pub fn pane_of_process(core: &Core, pid: u32, parents: &[u32], tty: &str) -> Option<PaneId> {
    ordos_sessions::objects::query::pane_of_process(core, pid, parents, (!tty.is_empty()).then_some(tty))
}
/// Whether another piece owns one of these processes (process_owner): Some(over) where
/// over is the pane it shows over plus one, or 0 for none.
pub fn process_owner(core: &Core, pids: &[u32]) -> Option<u32> {
    core.objects
        .process_owners
        .iter()
        .find_map(|f| f(core, pids))
}
pub fn pane_exists(core: &Core, p: PaneId) -> bool {
    core.panes.contains_key(&p)
}
/// How a pane's program ended (pane_exit): its status, or the signal that ended it.
pub fn pane_exit(core: &Core, p: PaneId) -> Option<(i32, Option<String>)> {
    ordos_sessions::objects::query::pane_exit(core, p)
}
pub fn tab_name(core: &Core, t: TabId) -> Option<String> {
    core.tab(t).map(|t| t.name.clone())
}

// ------------------------------------------------------------------ options (S4)

/// A server option's text (option_server_get), for the v5 bridge's kept events: None when
/// unset.
pub fn server_option(core: &Core, name: &str) -> Option<String> {
    use ordos_sessions::options;
    let o = options::options_at(core, options::Place::Server)?.get_only(name)?;
    Some(options::to_string(o, None, false))
}
pub fn remove_server_option(core: &mut Core, name: &str) {
    use ordos_sessions::options;
    let _ = options::remove_or_default(core, options::Place::Server, name, None);
}
/// Where a changed option lives and its value now, typed as the table says, unset when it
/// has none of its own (option_where, option_typed).
pub fn option_changed(
    core: &Core,
    place: &ordos_sessions::options::Place,
    name: &str,
) -> Option<(
    at_language::OptionScope,
    Option<at_language::Target>,
    at_language::Value,
)> {
    use at_language::target::Target as T;
    use at_language::OptionScope as S;
    use ordos_sessions::options::Place as P;
    let (scope, target) = match *place {
        P::Server => (S::Server, None),
        P::GlobalSession => (S::Session, None),
        P::GlobalTab => (S::Tab, None),
        P::Session(s) => (S::Session, Some(T::Session(at_language::SessionId { id: s.0 }))),
        P::Tab(t) => (S::Tab, Some(T::Tab(at_language::TabId { id: t.0 }))),
        P::Pane(p) => (S::Pane, Some(T::Pane(at_language::PaneId { id: p.0 }))),
    };
    let target = target.map(|t| at_language::Target { target: Some(t) });
    let value = match ordos_sessions::options::typed(core, *place, name) {
        Some(typed) => ordos_sessions::command::answer::value(typed),
        None => ordos_sessions::command::answer::value(ordos_sessions::format::Typed::Text(None)),
    };
    Some((scope, target, value))
}

// ------------------------------------------------------------------ restore (S10), platform (P1)

/// A hand-over is under way (world_handing_over): what goes now isn't gone.
pub fn handing_over(core: &Core) -> bool {
    ordos_sessions::restore::handing_over(core)
}
/// The bytes an older build kept for a client (handover_old_client; the v5 bridge).
pub fn old_client(core: &Core, c: ClientId) -> Option<Vec<u8>> {
    core.restore.handover.old_client(c.0).map(<[u8]>::to_vec)
}
/// Holds a client past its connection, so its queue lives on (client_hold, as a C queue item's
/// reference on its client did).
pub fn client_hold(core: &mut Core, c: ClientId) {
    ordos_sessions::server::client::hold(core, c)
}
/// Lets a held client go (client_release): the last reference frees it and its queue.
pub fn client_release(core: &mut Core, c: ClientId) {
    ordos_sessions::server::client::release(core, c)
}

/// The process holding a process's job (win32_job_holder): 0 for none.
#[cfg(windows)]
pub fn job_holder(pid: u32) -> u32 {
    ordos_platform::jobs::holder(pid).unwrap_or(0)
}
/// A process's parent (win32_pid_parent), 0 unknown.
pub fn pid_parent(pid: u32) -> u32 {
    ordos_platform::process::pid_parent(pid)
}

// ------------------------------------------------------------------ the log (S6)

pub fn log_level() -> i32 {
    ordos_sessions::server::log::level()
}
pub fn log_debug(text: &str) {
    ordos_sessions::objects::log_debug(text);
}
/// A standard log line with its fields (log_event).
pub fn log_event(message: &str, fields: &[(&str, Option<&str>)]) {
    ordos_sessions::server::log::event(message, fields);
}
/// This build's version (getversion).
pub fn version() -> String {
    env!("CARGO_PKG_VERSION").to_string()
}
