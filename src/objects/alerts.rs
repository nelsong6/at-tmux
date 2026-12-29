//! Alerts (alerts.c): bell, activity and silence in a tab, checked at the end of the turn
//! they happened in, then told to each winlink showing the tab (its flag, the status line),
//! as hooks, and to the attached clients as a bell or a message.

use super::session::{SESSION_ALERTED, WINLINK_ACTIVITY, WINLINK_BELL, WINLINK_SILENCE};
use super::tab::{TAB_ACTIVITY, TAB_ALERTFLAGS, TAB_BELL, TAB_SILENCE};
use super::{log_debug, needs, notify, opts, state, state_mut, timers};
use crate::core::Core;
use crate::ids::*;

/// bell-action and friends' values.
const ALERT_NONE: i64 = 0;
const ALERT_ANY: i64 = 1;
const ALERT_CURRENT: i64 = 2;
const ALERT_OTHER: i64 = 3;

/// visual-bell and friends' values.
const VISUAL_OFF: i64 = 0;
const VISUAL_ON: i64 = 1;
const VISUAL_BOTH: i64 = 2;

/// alerts_timer: monitor-silence passed with nothing written.
pub fn silence_timer(core: &mut Core, t: TabId) {
    log_debug(&format!("{t} alerts timer expired"));
    queue(core, t, TAB_SILENCE);
}

/// alerts_callback: each queued tab checked, its alert flags cleared.
pub fn callback(core: &mut Core) {
    let list = std::mem::take(&mut state_mut(core).alerts);
    for t in list {
        let alerts = check_all(core, t);
        log_debug(&format!("{t} alerts check, alerts {alerts:#x}"));
        if let Some(w) = core.tabs.get_mut(&t) {
            w.alerts_queued = false;
            w.flags &= !TAB_ALERTFLAGS;
        }
        super::tab::remove_ref(core, t, "alerts_callback");
    }
    state_mut(core).alerts_fired = false;
}

/// alerts_action_applies: none, any, the current tab only, or other tabs only.
fn action_applies(core: &Core, s: SessionId, idx: u32, name: &str) -> bool {
    let action = opts::session_number(core, Some(s), name);
    let current = core.sessions.get(&s).and_then(|x| x.current) == Some(idx);
    match action {
        ALERT_ANY => true,
        ALERT_CURRENT => current,
        ALERT_OTHER => !current,
        ALERT_NONE | _ => false,
    }
}

fn check_all(core: &mut Core, t: TabId) -> u32 {
    check(core, t, Kind::Bell) | check(core, t, Kind::Activity) | check(core, t, Kind::Silence)
}

/// alerts_check_session: every tab of the session.
pub fn check_session(core: &mut Core, s: SessionId) {
    let tabs: Vec<TabId> = core
        .sessions
        .get(&s)
        .map_or_else(Vec::new, |x| x.tabs.values().map(|wl| wl.tab).collect());
    for t in tabs {
        check_all(core, t);
    }
}

/// alerts_enabled: the tab monitors one of the flags.
fn enabled(core: &Core, t: TabId, flags: u32) -> bool {
    (flags & TAB_BELL != 0 && opts::tab_number(core, t, "monitor-bell") != 0)
        || (flags & TAB_ACTIVITY != 0 && opts::tab_number(core, t, "monitor-activity") != 0)
        || (flags & TAB_SILENCE != 0 && opts::tab_number(core, t, "monitor-silence") != 0)
}

/// alerts_reset_all.
pub fn reset_all(core: &mut Core) {
    let tabs: Vec<TabId> = core.tabs.keys().copied().collect();
    for t in tabs {
        reset(core, t);
    }
}

/// alerts_reset: silence starts again from now.
fn reset(core: &mut Core, t: TabId) {
    if let Some(w) = core.tabs.get_mut(&t) {
        w.flags &= !TAB_SILENCE;
    }
    super::disarm(core, timers::ALERTS_SILENCE, t.0);
    let secs = opts::tab_number(core, t, "monitor-silence");
    log_debug(&format!("{t} alerts timer reset {secs}"));
    if secs != 0 {
        super::arm(
            core,
            timers::ALERTS_SILENCE,
            t.0,
            std::time::Duration::from_secs(secs.max(0) as u64),
        );
    }
}

/// alerts_queue: the flags set on the tab and, if it monitors them, a check at the end of
/// this turn.
pub fn queue(core: &mut Core, t: TabId, flags: u32) {
    if !core.tabs.contains_key(&t) {
        return;
    }
    reset(core, t);
    let w = core.tabs.get_mut(&t).expect("checked above");
    if w.flags & flags != flags {
        w.flags |= flags;
        log_debug(&format!("{t} alerts flags added {flags:#x}"));
    }
    if enabled(core, t, flags) {
        let w = core.tabs.get_mut(&t).expect("checked above");
        if !w.alerts_queued {
            w.alerts_queued = true;
            state_mut(core).alerts.push(t);
            super::tab::add_ref(core, t, "alerts_queue");
        }
        if !state(core).alerts_fired {
            log_debug(&format!("alerts check queued (by {t})"));
            super::arm(core, timers::ALERTS_CHECK, 0, std::time::Duration::ZERO);
            state_mut(core).alerts_fired = true;
        }
    }
}

#[derive(Clone, Copy)]
enum Kind {
    Bell,
    Activity,
    Silence,
}

/// alerts_check_bell, alerts_check_activity, alerts_check_silence: one shape, three
/// options. A bell is told even over a bell already shown; activity and silence once.
fn check(core: &mut Core, t: TabId, kind: Kind) -> u32 {
    let (tab_flag, wl_flag, monitor, action, hook, word, visual) = match kind {
        Kind::Bell => (
            TAB_BELL,
            WINLINK_BELL,
            "monitor-bell",
            "bell-action",
            "alert-bell",
            "Bell",
            "visual-bell",
        ),
        Kind::Activity => (
            TAB_ACTIVITY,
            WINLINK_ACTIVITY,
            "monitor-activity",
            "activity-action",
            "alert-activity",
            "Activity",
            "visual-activity",
        ),
        Kind::Silence => (
            TAB_SILENCE,
            WINLINK_SILENCE,
            "monitor-silence",
            "silence-action",
            "alert-silence",
            "Silence",
            "visual-silence",
        ),
    };
    let Some(w) = core.tabs.get(&t) else { return 0 };
    if w.flags & tab_flag == 0 || opts::tab_number(core, t, monitor) == 0 {
        return 0;
    }
    let links = w.winlinks.clone();
    for &(s, _) in &links {
        if let Some(sess) = core.sessions.get_mut(&s) {
            sess.flags &= !SESSION_ALERTED;
        }
    }
    for (s, idx) in links {
        let Some(sess) = core.sessions.get(&s) else {
            continue;
        };
        let Some(wl) = sess.winlink(idx) else {
            continue;
        };
        if !matches!(kind, Kind::Bell) && wl.flags & wl_flag != 0 {
            continue;
        }
        if sess.current != Some(idx) || sess.attached == 0 {
            core.sessions
                .get_mut(&s)
                .and_then(|x| x.winlink_mut(idx))
                .expect("checked above")
                .flags |= wl_flag;
            needs::server_status_session(core, s);
        }
        if !action_applies(core, s, idx, action) {
            continue;
        }
        notify::winlink(core, hook, s, idx);

        let Some(sess) = core.sessions.get_mut(&s) else {
            continue;
        };
        if sess.flags & SESSION_ALERTED != 0 {
            continue;
        }
        sess.flags |= SESSION_ALERTED;
        set_message(core, s, idx, word, visual);
    }
    tab_flag
}

/// alerts_set_message: each client on the session gets a bell, a message, or both, as
/// visual-<alert> says (control clients neither).
fn set_message(core: &mut Core, s: SessionId, idx: u32, word: &str, option: &str) {
    let visual = opts::session_number(core, Some(s), option);
    let current = core.sessions.get(&s).and_then(|x| x.current) == Some(idx);
    for c in needs::clients_on_session(core, s) {
        if needs::client_is_control(core, c) {
            continue;
        }
        if visual == VISUAL_OFF || visual == VISUAL_BOTH {
            needs::client_bell(core, c);
        }
        if visual == VISUAL_OFF {
            continue;
        }
        let _ = VISUAL_ON;
        let text = if current {
            format!("{word} in current window")
        } else {
            format!("{word} in window {idx}")
        };
        needs::status_message_set(core, c, &text);
    }
}
