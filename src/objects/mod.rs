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

/// fnmatch(3) with no flags (or FNM_CASEFOLD): `*`, `?`, `[...]` and `\` escapes.
pub fn fnmatch(pattern: &str, text: &str, casefold: bool) -> bool {
    fn fold(c: char, casefold: bool) -> char {
        if casefold {
            c.to_ascii_lowercase()
        } else {
            c
        }
    }
    fn class(p: &[char], c: char, casefold: bool) -> Option<(bool, usize)> {
        // p starts after '['; returns whether c matched and the length consumed incl. ']'.
        let mut i = 0;
        let negate = matches!(p.first(), Some('!') | Some('^'));
        if negate {
            i += 1;
        }
        let mut matched = false;
        let mut first = true;
        while i < p.len() {
            if p[i] == ']' && !first {
                return Some((matched != negate, i + 1));
            }
            first = false;
            let mut lo = p[i];
            if lo == '\\' && i + 1 < p.len() {
                i += 1;
                lo = p[i];
            }
            if i + 2 < p.len() && p[i + 1] == '-' && p[i + 2] != ']' {
                let hi = p[i + 2];
                if fold(lo, casefold) <= fold(c, casefold)
                    && fold(c, casefold) <= fold(hi, casefold)
                {
                    matched = true;
                }
                i += 3;
            } else {
                if fold(lo, casefold) == fold(c, casefold) {
                    matched = true;
                }
                i += 1;
            }
        }
        None
    }
    fn go(p: &[char], t: &[char], casefold: bool) -> bool {
        if p.is_empty() {
            return t.is_empty();
        }
        match p[0] {
            '*' => (0..=t.len()).any(|i| go(&p[1..], &t[i..], casefold)),
            '?' => !t.is_empty() && go(&p[1..], &t[1..], casefold),
            '[' => {
                if t.is_empty() {
                    return false;
                }
                match class(&p[1..], t[0], casefold) {
                    Some((true, n)) => go(&p[1 + n..], &t[1..], casefold),
                    Some((false, _)) => false,
                    // An unclosed bracket is an ordinary character.
                    None => t[0] == '[' && go(&p[1..], &t[1..], casefold),
                }
            }
            '\\' if p.len() > 1 => {
                !t.is_empty()
                    && fold(p[1], casefold) == fold(t[0], casefold)
                    && go(&p[2..], &t[1..], casefold)
            }
            c => {
                !t.is_empty()
                    && fold(c, casefold) == fold(t[0], casefold)
                    && go(&p[1..], &t[1..], casefold)
            }
        }
    }
    let p: Vec<char> = pattern.chars().collect();
    let t: Vec<char> = text.chars().collect();
    go(&p, &t, casefold)
}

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
    fn fnmatch_matches_as_libc() {
        assert!(fnmatch("*", "", false));
        assert!(fnmatch("DISPLAY", "DISPLAY", false));
        assert!(fnmatch("SSH_*", "SSH_AUTH_SOCK", false));
        assert!(!fnmatch("SSH_*", "XSSH_A", false));
        assert!(fnmatch("a?c", "abc", false));
        assert!(fnmatch("[a-c]x", "bx", false));
        assert!(!fnmatch("[!a-c]x", "bx", false));
        assert!(fnmatch("*ABC*", "xxabcxx", true));
        assert!(!fnmatch("*ABC*", "xxabcxx", false));
        assert!(fnmatch("a\\*", "a*", false));
    }

    #[test]
    fn ids_parse() {
        assert_eq!(parse_id("$3", '$'), Some(3));
        assert_eq!(parse_id("$", '$'), None);
        assert_eq!(parse_id("@x", '@'), None);
        assert_eq!(parse_id("%-1", '%'), None);
        assert_eq!(parse_id("3", '$'), None);
    }
}
