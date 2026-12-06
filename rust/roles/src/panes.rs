//! What roles reads of panes and clients, from the core's maps.

use crate::seams;
use ordos_sessions::ids::{ClientId, PaneId};
use ordos_sessions::Core;

/// The pane whose program is `pid` (pane_of_pid with `own`), or else, not `own`, the pane
/// whose program's job holds `pid` (a process its program started).
pub fn pane_of_pid(core: &Core, pid: u32, own: bool) -> Option<PaneId> {
    let direct = |pid: u32| core.panes.values().find(|p| p.pid == Some(pid)).map(|p| p.id);
    if let Some(p) = direct(pid) {
        return Some(p);
    }
    if own {
        return None;
    }
    #[cfg(windows)]
    {
        ordos_platform::jobs::holder(pid).and_then(direct)
    }
    #[cfg(not(windows))]
    {
        None
    }
}

/// Whether the pane's program runs (pane_running).
pub fn pane_running(core: &Core, pane: PaneId) -> bool {
    core.pane(pane).is_some_and(|p| p.pid.is_some() && !p.exited())
}

/// The words a pane runs, as a program's (roles_pane_words).
pub fn pane_words(core: &Core, pane: PaneId) -> Vec<String> {
    let Some(p) = core.pane(pane) else {
        return Vec::new();
    };
    crate::names::pane_words(&p.words, || seams::pane_shell_words(core, pane))
}

/// The role a pane's program is, if it is one of the world's (roles_pane_role).
pub fn pane_role(core: &Core, pane: PaneId) -> Option<String> {
    crate::names::role_of(&pane_words(core, pane)).map(|(role, _)| role)
}

/// The live client of a process, a window's only if asked (client_of_process).
pub fn client_of_process(core: &Core, pid: u32, window: bool) -> Option<ClientId> {
    seams::client_of_process(core, pid, window)
}

/// A client's process, if it is a window's.
pub fn client_window_pid(core: &Core, c: ClientId) -> Option<u32> {
    if seams::is_window(core, c) {
        seams::client_pid(core, c)
    } else {
        None
    }
}
