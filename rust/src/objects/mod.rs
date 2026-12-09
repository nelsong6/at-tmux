//! Sessions, tabs, panes and what hangs off them (S3): window.c, session.c, layout*.c,
//! resize.c, spawn.c, environ.c, paste.c, names.c, alerts.c, notify.c, job.c, objects.c,
//! sort.c, regsub.c.
//!
//! Objects refer to each other by number and live in the core's maps; what tmux kept in
//! file-level globals for them is [`State`], `core.objects`.

pub mod alerts;
pub mod environment;
pub mod job;
pub mod layout;
pub mod layout_custom;
pub mod layout_set;
pub mod names;
pub mod needs;
pub mod notify;
pub mod opts;
pub mod pane;
pub mod paste;
pub mod query;
pub mod regsub;
pub mod resize;
pub mod session;
pub mod sort;
pub mod spawn;
pub mod tab;
pub mod winlink;

#[cfg(test)]
mod tests_model;

pub use environment::Environment;
pub use pane::Pane;
pub use paste::{PasteBuffer, PasteBuffers};
pub use session::{Session, Winlink};
pub use tab::Tab;

use crate::core::Core;
use crate::ids::*;
use std::collections::BTreeMap;

/// What tmux kept for the objects in globals.
#[derive(Default)]
pub struct State {
    /// Session groups by name, each its sessions in the order they joined.
    pub groups: BTreeMap<String, Vec<SessionId>>,
    pub next_session_order: u32,
    pub next_active_point: u32,
    /// Tabs whose alerts are to be checked, in the order queued, and whether the check is.
    pub alerts: Vec<TabId>,
    pub alerts_fired: bool,
    pub jobs: job::Jobs,
    /// Who else owns processes the world started (roles' started record): given pids, the
    /// pane a popup showing one is over, plus one (0 for none), if one is theirs.
    pub process_owners: Vec<fn(&Core, &[u32]) -> Option<u32>>,
    /// The piece numbering the environment's changes (requests): the last one's number.
    pub environment_number: Option<fn(&Core) -> u64>,
}

impl State {
    /// environment_number: 0 with no piece numbering them.
    pub fn environment_number(core: &Core) -> u64 {
        core.objects.environment_number.map_or(0, |f| f(core))
    }
}

/// S3's state in the core.
pub fn state(core: &Core) -> &State {
    &core.objects
}
pub fn state_mut(core: &mut Core) -> &mut State {
    &mut core.objects
}

/// Whether the startup config has finished (cfg_finished, S6 sets it).
pub fn config_finished(core: &Core) -> bool {
    core.config_finished
}

/// The hooks (kept here as the skeleton placed them): a name's actions.
#[derive(Default)]
pub struct Hooks {
    pub hooks: BTreeMap<String, Vec<crate::keys::bindings::Action>>,
}

/// log_debug.
pub fn log_debug(text: &str) {
    needs::log_debug(text);
}

/// Timers S3 owns (ids::Source::Timer's kind).
pub mod timers {
    /// A tab's monitor-silence timer (alerts_timer): n is the tab.
    pub const ALERTS_SILENCE: u8 = 1;
    /// The alerts check at the end of this turn (alerts_callback).
    pub const ALERTS_CHECK: u8 = 2;
    /// A tab's automatic name, once NAME_INTERVAL has passed (name_time_callback).
    pub const NAME: u8 = 3;
    /// A session's lock-after-time (session_lock_timer): n is the session.
    pub const SESSION_LOCK: u8 = 4;
    /// A pane whose respawn couldn't start closes as a real exit would (spawn_pane_died).
    pub const PANE_DIED: u8 = 5;
    /// A resident menu's input sent at the end of the turn (job_resident_flush): n is the job.
    pub const JOB_FLUSH: u8 = 6;
}

/// Arms one of S3's timers.
pub fn arm(core: &mut Core, kind: u8, n: u32, after: std::time::Duration) {
    core.reactor
        .timer(Source::Timer { kind, n }.encode(), after);
}
pub fn disarm(core: &mut Core, kind: u8, n: u32) {
    core.reactor
        .cancel_timer(Source::Timer { kind, n }.encode());
}

/// One of S3's timers fired; S6's loop calls this for the kinds in [`timers`].
pub fn timer(core: &mut Core, kind: u8, n: u32) {
    match kind {
        timers::ALERTS_SILENCE => alerts::silence_timer(core, TabId(n)),
        timers::ALERTS_CHECK => alerts::callback(core),
        // The loop checks names on its way out of every pass (server_loop); the timer only
        // wakes it.
        timers::NAME => {}
        timers::SESSION_LOCK => session::lock_timer(core, SessionId(n)),
        timers::PANE_DIED => spawn::pane_died(core, PaneId(n)),
        timers::JOB_FLUSH => job::resident_flush(core, n),
        _ => {}
    }
}

// fnmatch is ported: src/fnmatch.c (ix/sessions chunk 3, ORD-289).

/// strtonum of the number after an id's sigil (`$3`, `@4`, `%5`).
pub fn parse_id(s: &str, sigil: char) -> Option<u32> {
    let rest = s.strip_prefix(sigil)?;
    if rest.is_empty() || !rest.bytes().all(|b| b.is_ascii_digit()) {
        return None;
    }
    rest.parse::<u32>().ok()
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn ids_parse() {
        assert_eq!(parse_id("$3", '$'), Some(3));
        assert_eq!(parse_id("$", '$'), None);
        assert_eq!(parse_id("@x", '@'), None);
        assert_eq!(parse_id("%-1", '%'), None);
        assert_eq!(parse_id("3", '$'), None);
    }
}
