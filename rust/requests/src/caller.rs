//! The pane a tool's caller is in (requests_caller_pane): the panes are the sessions role's
//! own (it made every ConPTY and pty, and on Windows holds a job for each), so the job the
//! caller's process is in (Windows), or its terminal and ancestors (Unix), name one. No
//! environment variable is read, and no process table.

use crate::seams;
use ordos_sessions::ids::*;
use ordos_sessions::registry::CallerPane;
use ordos_sessions::Core;

/// The pane a caller with these facts is in: a pane, in this world in no pane, or not in it.
pub fn pane_of(core: &Core, caller: &at_language::CallerFacts) -> CallerPane {
    #[cfg(windows)]
    {
        // Every process the world starts runs in a job the sessions role holds, and what it
        // starts joins it: the job holding the caller names its pane, or the job or role it
        // belongs to (kb ordos-container-is-lifetime).
        let holder = seams::job_holder(caller.pid);
        if holder != 0 {
            if let Some(p) = seams::pane_of_process(core, holder, &[], "") {
                return CallerPane::Pane(p);
            }
            if let Some(over) = seams::process_owner(core, &[holder]) {
                return over_pane(core, over);
            }
        }
        CallerPane::NotHere
    }
    #[cfg(not(windows))]
    {
        if let Some(p) =
            seams::pane_of_process(core, caller.pid, &caller.parent_pids, &caller.tty)
        {
            return CallerPane::Pane(p);
        }
        // A program this world started outside any pane (a job, a hook's, a resident; a
        // popup's, which answers as the pane it is over; a role start's), or one started
        // under it.
        let mut pids = vec![caller.pid];
        pids.extend_from_slice(&caller.parent_pids);
        match seams::process_owner(core, &pids) {
            Some(over) => over_pane(core, over),
            None => CallerPane::NotHere,
        }
    }
}

/// A process another piece owns: the pane it shows over (plus one), or none.
fn over_pane(core: &Core, over: u32) -> CallerPane {
    match over.checked_sub(1).map(PaneId) {
        Some(p) if seams::pane_exists(core, p) => CallerPane::Pane(p),
        _ => CallerPane::NoPane,
    }
}

/// The pane tool client c is in (Target caller's answer; server_tool_caller_pane): not here
/// for a client that isn't a tool or gave no facts.
pub fn caller_pane(core: &Core, c: ClientId) -> CallerPane {
    match seams::state(core).callers.get(&c) {
        Some(facts) => pane_of(core, facts),
        None => CallerPane::NotHere,
    }
}
