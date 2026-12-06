//! The world's one window, kept by the sessions role (cmd-raise-window.c, `window raise`, the
//! language's WindowRaise): `ordos open`, the shortcut and the Win key ask the world, which
//! knows whether its window runs. A running window is told to come forward (ToWindow Raise);
//! one starting (this request's, a move's, or one a binding started) is waited for; with none,
//! one starts from this role's own file. The request is answered once the window has been
//! told, or once the new one connects. Nothing finds the window by a name or retries on a
//! timer, so the window keeps no one-window lock of its own.

use at_language::{answer, Answer, WindowShown};
use ordos_sessions::command::queue::{Item, Queue};
use ordos_sessions::command::{CmdResult, CommandEntry, Request, TargetKind};
use ordos_sessions::ids::*;
use ordos_sessions::Core;

use crate::seams;
use crate::window::Link;

/// cmd-raise-window.c's globals.
#[derive(Default)]
pub struct Raise {
    /// Asks waiting for a window to connect, by queue item.
    pub waits: Vec<u64>,
    /// The window this request started, until it connects or ends (its started instance).
    pub started: u64,
    /// Windows a move is starting (window_move_coming): raise waits for them.
    pub move_coming: u32,
}

fn raise(core: &mut Core) -> &mut Raise {
    &mut core.piece_or_default::<Link>().raise
}

/// The world's running window, or None (raise_window_client).
fn window_client(core: &Core) -> Option<ClientId> {
    seams::clients(core).into_iter().find(|&c| {
        seams::is_window(core, c) && !seams::is_dead(core, c) && !seams::is_exiting(core, c)
    })
}

/// The answer: started now, or a running one brought forward (raise_answer).
fn answer(item: &mut Item, pid: u32, started: bool) {
    let how = if started { "started" } else { "brought forward" };
    item.print(&format!("{how} the window, pid {pid}"));
    item.answer(Answer {
        answer: Some(answer::Answer::Window(WindowShown { pid, started })),
    });
}

/// The window this request started ended before it connected (raise_ended): `how` it ended
/// and what it printed.
pub fn ended(core: &mut Core, instance: u64, how: &str, output: &str) {
    if raise(core).started != instance {
        return;
    }
    raise(core).started = 0;
    if window_client(core).is_some() {
        return; // another one connected: connected answers
    }
    let sep = if output.is_empty() { "" } else { ": " };
    let why = format!("the window {how} before it connected{sep}{output}");
    for id in std::mem::take(&mut raise(core).waits) {
        Queue::with_item(core, id, |item| item.error(&why));
        Queue::continue_item(core, id);
    }
}

/// The arguments the world's window starts with (raise_start's argv, after its own file).
pub fn window_args(world: &str, behind: bool) -> Vec<String> {
    let mut a = vec!["window".to_string(), "--world".to_string(), world.to_string()];
    if behind {
        a.push("--behind".to_string());
    }
    a
}

/// Start the world's window from this role's own file (raise_start).
fn start(core: &mut Core, behind: bool, keyname: Option<&str>) -> Result<(), String> {
    let world = ordos_sessions::server::start::socket_label(&core.server.socket_path);
    let args = window_args(&world, behind);
    // Opened in front, it may take the foreground; behind, never.
    let instance = seams::start_window(core, &args, !behind)?;
    if let Some(k) = keyname {
        use ordos_sessions::options::{self, Place};
        options::set_string(core, Place::GlobalSession, "@start-program-key", false, k);
    }
    raise(core).started = instance;
    seams::watch_end(core, instance, ended);
    Ok(())
}

/// Whether a name is a key (key_known).
fn key_known(name: &str) -> bool {
    use ordos_platform::keys::{KEYC_NONE, KEYC_UNKNOWN};
    let key = ordos_sessions::keys::lookup_string(name);
    key != KEYC_NONE && key != KEYC_UNKNOWN
}

/// `window raise [-b] [-K key]`.
fn exec(core: &mut Core, item: &mut Item) -> CmdResult {
    let (behind, keyname) = match item.request() {
        Some(Request::WindowRaise(r)) => {
            (r.behind, (!r.key.is_empty()).then(|| r.key.clone()))
        }
        _ => return CmdResult::Error,
    };
    if let Some(k) = &keyname {
        if !key_known(k) {
            item.error(&format!("unknown key: {k}"));
            return CmdResult::Error;
        }
    }
    if let Some(c) = window_client(core) {
        if !behind {
            seams::with_cells(core, c, |cells, _| cells.raise());
        }
        if let Some(k) = &keyname {
            ordos_sessions::server::client::press(core, c, k);
        }
        answer(item, seams::pid(core, c), false);
        return CmdResult::Normal;
    }
    // One coming already (this request's, a move's, a binding's): wait for it.
    let r = raise(core);
    if r.started == 0 && r.move_coming == 0 && !seams::role_coming(core, "window") {
        if let Err(cause) = start(core, behind, keyname.as_deref()) {
            item.error(&format!("can't start the window: {cause}"));
            return CmdResult::Error;
        }
    }
    raise(core).waits.push(item.id);
    CmdResult::Wait
}

pub static RAISE: CommandEntry = CommandEntry {
    piece: "window",
    noun: "window",
    verb: "raise",
    old_name: Some("raise-window"),
    alias: None,
    usage: "[-b] [-K key]",
    target: TargetKind::None,
    flags: 0,
    exec,
};

/// A window has connected (server-window.c): every ask waiting is answered
/// (raise_window_connected).
pub fn connected(core: &mut Core, c: ClientId) {
    raise(core).started = 0;
    let pid = seams::pid(core, c);
    for id in std::mem::take(&mut raise(core).waits) {
        Queue::with_item(core, id, |item| answer(item, pid, true));
        Queue::continue_item(core, id);
    }
}

/// A role started as ready once it connects (the move's new window) is up now
/// (started_connected, R1's).
pub fn started_connected(core: &mut Core, pid: u32) {
    seams::role_connected(core, pid);
}

/// A move's window came to nothing (it failed with nothing started, or its starting is
/// over): asks still waiting start one, as if just asked (raise_window_settled).
fn settled(core: &mut Core) {
    let r = raise(core);
    if r.waits.is_empty() || r.started != 0 || r.move_coming != 0 {
        return;
    }
    if window_client(core).is_some() || seams::role_coming(core, "window") {
        return;
    }
    let Err(cause) = start(core, false, None) else {
        return;
    };
    let why = format!("can't start the window: {cause}");
    for id in std::mem::take(&mut raise(core).waits) {
        Queue::with_item(core, id, |item| item.error(&why));
        Queue::continue_item(core, id);
    }
}

/// A client has gone: its asks end unanswered, so its queue can empty
/// (raise_window_client_lost).
pub fn client_lost(core: &mut Core, c: ClientId) {
    let waits = std::mem::take(&mut raise(core).waits);
    let mut kept = Vec::new();
    for id in waits {
        let mut mine = false;
        Queue::with_item(core, id, |item| mine = item.client == Some(c));
        if mine {
            Queue::continue_item(core, id);
        } else {
            kept.push(id);
        }
    }
    raise(core).waits.extend(kept);
}

/// How many windows a move is starting, as the move tells it (window_move_coming; R5 calls
/// it).
pub fn move_coming(core: &mut Core, n: u32) {
    raise(core).move_coming = n;
    if n == 0 {
        settled(core);
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn the_window_starts_on_its_world_in_front_or_behind() {
        assert_eq!(window_args("at", false), ["window", "--world", "at"]);
        assert_eq!(window_args("at", true), ["window", "--world", "at", "--behind"]);
    }

    #[test]
    fn keys_are_known_by_name() {
        assert!(key_known("C-b"));
        assert!(key_known("F1"));
        assert!(!key_known("None"));
        assert!(!key_known("NoSuchKey"));
    }
}
