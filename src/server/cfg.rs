//! The config (cfg.c): the files -f names, read when the first client comes, before its
//! command runs; their errors kept and shown once a session is attached.
//!
//! A config file is the person's command syntax, parsed to typed requests (S5's
//! config_to_requests); nothing in it is scripted.

use super::seams;
use crate::command::{queue::Item, CmdResult};
use crate::ids::*;
use crate::keys::bindings::Action;
use crate::Core;

#[derive(Default)]
pub struct State {
    /// The first client, whose command waits for the config (cfg_client).
    pub client: Option<ClientId>,
    /// The item holding it back (cfg_item).
    pub item: Option<u64>,
    /// Errors not yet shown (cfg_causes).
    pub causes: Vec<String>,
    /// A missing file is no error unless -f named it (cfg_quiet).
    pub quiet: bool,
    pub files: Vec<String>,
}

/// The first client's command waits until the config is done (cfg_client_done).
fn client_done(core: &mut Core, _item: &mut Item) -> CmdResult {
    if !core.config_finished {
        return CmdResult::Wait;
    }
    CmdResult::Normal
}

/// The config is done: its errors shown, the first client let go (cfg_done).
fn done(core: &mut Core, _item: &mut Item) -> CmdResult {
    if core.config_finished {
        return CmdResult::Normal;
    }
    core.config_finished = true;
    show_causes(core, None);
    if let Some(id) = core.server.cfg.item.take() {
        crate::command::queue::Queue::continue_item(core, id);
    }
    seams::status_prompt_load_history(core);
    CmdResult::Normal
}

/// Reads the config files (start_cfg). Their commands run in the global queue with no
/// client; the first client's queue gets an item ahead of its command that waits for them.
pub fn start(core: &mut Core) {
    let c = core.clients.keys().next().copied();
    core.server.cfg.client = c;
    if let Some(c) = c {
        let id = seams::queue_callback(core, Some(c), client_done);
        core.server.cfg.item = Some(id);
    }
    let quiet = core.server.cfg.quiet;
    for path in core.server.cfg.files.clone() {
        let _ = load(core, &path, c, None, quiet, false);
    }
    seams::queue_callback(core, None, done);
}

/// Loads one file (load_cfg): its requests run after `item` if given, else in the global
/// queue. A missing file is fine when quiet. Errors are kept as causes.
pub fn load(
    core: &mut Core,
    path: &str,
    c: Option<ClientId>,
    item: Option<&Item>,
    quiet: bool,
    parse_only: bool,
) -> Result<(), ()> {
    crate::log_debug!("loading {path}");
    let bytes = match std::fs::read(path) {
        Ok(b) => b,
        Err(e) => {
            let errno = super::file::errno_of(&e);
            if errno == super::file::ENOENT && quiet {
                return Ok(());
            }
            add_cause(core, format!("{path}: {}", super::file::strerror(errno)));
            return Err(());
        }
    };
    load_buffer(core, &bytes, path, c, item, parse_only)
}

/// Loads commands from bytes as from a file named `path` (load_cfg_from_buffer).
pub fn load_buffer(
    core: &mut Core,
    bytes: &[u8],
    path: &str,
    c: Option<ClientId>,
    item: Option<&Item>,
    parse_only: bool,
) -> Result<(), ()> {
    crate::log_debug!("loading {path}");
    let text = String::from_utf8_lossy(bytes);
    let requests = match crate::command::parse::config_to_requests_in(&text, &*core) {
        Ok(r) => r,
        Err((line, error)) => {
            add_cause(core, format!("{path}:{line}: {error}"));
            return Err(());
        }
    };
    if parse_only {
        return Ok(());
    }
    match item {
        Some(item) => {
            let actions = requests.into_iter().map(Action::Request).collect();
            crate::command::queue::Queue::insert_after(core, item, actions);
        }
        None => {
            let _ = c;
            for r in requests {
                seams::queue_request(core, None, r, false);
            }
        }
    }
    Ok(())
}

/// Keeps an error to show (cfg_add_cause).
pub fn add_cause(core: &mut Core, cause: String) {
    core.server.cfg.causes.push(cause);
}

/// Prints the errors to a command's output, and forgets them (cfg_print_causes).
pub fn print_causes(core: &mut Core, item: &mut Item) {
    for cause in std::mem::take(&mut core.server.cfg.causes) {
        item.print(&cause);
    }
}

/// Shows the errors in a view over the attached session's active pane, once there is one
/// (cfg_show_causes).
pub fn show_causes(core: &mut Core, s: Option<SessionId>) {
    if core.server.cfg.causes.is_empty() {
        return;
    }
    let s = s.or_else(|| {
        let first = core.clients.values().next().and_then(|c| c.session);
        first.or_else(|| core.sessions.keys().next().copied())
    });
    let Some(s) = s else { return };
    // Wait for an attached session.
    let Some(ss) = core.session(s) else { return };
    if ss.attached == 0 {
        return;
    }
    let Some(wp) = ss.current_tab().and_then(|w| core.tab(w)?.active) else {
        return;
    };
    seams::view_mode_enter(core, wp);
    for cause in std::mem::take(&mut core.server.cfg.causes) {
        seams::view_mode_add(core, wp, false, &cause);
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_missing_file_is_quiet_unless_named() {
        let mut core = Core::new(ordos_platform::reactor::Reactor::new());
        let none = std::env::temp_dir()
            .join("s6-cfg-none.conf")
            .display()
            .to_string();
        assert!(load(&mut core, &none, None, None, true, false).is_ok());
        assert!(core.server.cfg.causes.is_empty());
        assert!(load(&mut core, &none, None, None, false, false).is_err());
        assert_eq!(
            core.server.cfg.causes,
            vec![format!("{none}: No such file or directory")]
        );
    }
}
