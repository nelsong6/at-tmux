//! Finding a target (cmd-find.c): the language's typed Target, or target text a person typed
//! (`-t work:2.1`, `%3`, `{last}`), resolved against the current state, the item's client and
//! the event that ran it, to numbers ([`Found`]).
//!
//! A typed target is turned into the text tmux would read for it (as the C glue did) and
//! resolved the same way, so a tool and a person reach the same object by the same rules.

use super::queue::Item;
use super::{Found, TargetKind};
use crate::ids::*;
use crate::registry::CallerPane;
use crate::Core;
use at_language::target::Target as T;

/// Prefer a session no client is attached to (CMD_FIND_PREFER_UNATTACHED).
pub const PREFER_UNATTACHED: u32 = 0x1;
/// Say nothing on failure (CMD_FIND_QUIET).
pub const QUIET: u32 = 0x2;
/// A tab index, which may name no tab yet (CMD_FIND_WINDOW_INDEX).
pub const WINDOW_INDEX: u32 = 0x4;
/// The marked pane is the default (CMD_FIND_DEFAULT_MARKED).
pub const DEFAULT_MARKED: u32 = 0x8;
/// Names only exactly (CMD_FIND_EXACT_SESSION, CMD_FIND_EXACT_WINDOW).
pub const EXACT_SESSION: u32 = 0x10;
pub const EXACT_WINDOW: u32 = 0x20;
/// Failing is no error: nothing found (CMD_FIND_CANFAIL).
pub const CANFAIL: u32 = 0x40;

/// What the tab and pane special names map to (cmd_find_window_table, cmd_find_pane_table).
const WINDOW_TABLE: &[(&str, &str)] = &[
    ("{start}", "^"),
    ("{last}", "!"),
    ("{end}", "$"),
    ("{next}", "+"),
    ("{previous}", "-"),
];
const PANE_TABLE: &[(&str, &str)] = &[
    ("{last}", "!"),
    ("{next}", "+"),
    ("{previous}", "-"),
    ("{top}", "top"),
    ("{bottom}", "bottom"),
    ("{left}", "left"),
    ("{right}", "right"),
    ("{top-left}", "top-left"),
    ("{top-right}", "top-right"),
    ("{bottom-left}", "bottom-left"),
    ("{bottom-right}", "bottom-right"),
    ("{up-of}", "{up-of}"),
    ("{down-of}", "{down-of}"),
    ("{left-of}", "{left-of}"),
    ("{right-of}", "{right-of}"),
];

fn map_table<'a>(table: &[(&str, &'a str)], s: &'a str) -> &'a str {
    table.iter().find(|(k, _)| *k == s).map_or(s, |(_, v)| v)
}

/// The search's state (struct cmd_find_state): what is found so far, by number, and its
/// flags. `idx` is the winlink's index, or -1.
#[derive(Clone, Copy, Debug)]
struct State {
    flags: u32,
    s: Option<SessionId>,
    wl: Option<u32>,
    w: Option<TabId>,
    wp: Option<PaneId>,
    idx: i64,
}

impl State {
    fn clear(flags: u32) -> State {
        State {
            flags,
            s: None,
            wl: None,
            w: None,
            wp: None,
            idx: -1,
        }
    }
    fn of(found: &Found, flags: u32) -> State {
        State {
            flags,
            s: found.session,
            wl: found.tab_index,
            w: found.tab,
            wp: found.pane,
            idx: found.idx.map_or(-1, |i| i as i64),
        }
    }
    fn found(&self) -> Found {
        Found {
            session: self.s,
            tab: self.w,
            tab_index: self.wl,
            pane: self.wp,
            idx: (self.idx >= 0).then_some(self.idx as u32),
        }
    }
}

// ---------------------------------------------------------------- the objects' links

fn session_current(core: &Core, s: SessionId) -> Option<(u32, TabId)> {
    let session = core.sessions.get(&s)?;
    let idx = session.current?;
    Some((idx, session.tabs.get(&idx)?.tab))
}

fn tab_active(core: &Core, t: TabId) -> Option<PaneId> {
    core.tabs.get(&t)?.active
}

/// Whether a session links a tab (session_has).
fn session_has(core: &Core, s: SessionId, t: TabId) -> bool {
    core.sessions
        .get(&s)
        .is_some_and(|s| s.tabs.values().any(|wl| wl.tab == t))
}

fn tab_has_pane(core: &Core, t: TabId, p: PaneId) -> bool {
    core.tabs.get(&t).is_some_and(|t| t.panes.contains(&p))
}

/// Whether a state names a live session, one of its winlinks, that winlink's tab and a pane
/// in it (cmd_find_valid_state).
pub fn valid(core: &Core, found: &Found) -> bool {
    let (Some(s), Some(idx), Some(t), Some(p)) =
        (found.session, found.tab_index, found.tab, found.pane)
    else {
        return false;
    };
    let Some(session) = core.sessions.get(&s) else {
        return false;
    };
    match session.tabs.get(&idx) {
        Some(wl) if wl.tab == t => tab_has_pane(core, t, p),
        _ => false,
    }
}

/// A session's current tab and its active pane (cmd_find_from_session).
pub fn from_session(core: &Core, s: SessionId) -> Found {
    let mut fs = State::clear(0);
    fs.s = Some(s);
    if let Some((idx, t)) = session_current(core, s) {
        fs.wl = Some(idx);
        fs.w = Some(t);
        fs.wp = tab_active(core, t);
    }
    fs.found()
}

/// A winlink: its session, tab and the tab's active pane (cmd_find_from_winlink).
pub fn from_winlink(core: &Core, s: SessionId, idx: u32) -> Option<Found> {
    let t = core.sessions.get(&s)?.tabs.get(&idx)?.tab;
    let mut fs = State::clear(0);
    fs.s = Some(s);
    fs.wl = Some(idx);
    fs.w = Some(t);
    fs.wp = tab_active(core, t);
    Some(fs.found())
}

/// A session and a tab in it (cmd_find_from_session_window).
pub fn from_session_tab(core: &Core, s: SessionId, t: TabId) -> Option<Found> {
    let mut fs = State::clear(0);
    fs.s = Some(s);
    fs.w = Some(t);
    best_winlink_with_window(core, &mut fs).ok()?;
    fs.wp = tab_active(core, t);
    Some(fs.found())
}

/// A tab, in the best session holding it (cmd_find_from_window).
pub fn from_tab(core: &Core, t: TabId) -> Option<Found> {
    let mut fs = State::clear(0);
    fs.w = Some(t);
    best_session_with_window(core, &mut fs).ok()?;
    fs.wp = tab_active(core, t);
    Some(fs.found())
}

/// A pane, in the best session holding its tab (cmd_find_from_pane).
pub fn from_pane(core: &Core, p: PaneId) -> Option<Found> {
    let t = core.panes.get(&p)?.tab;
    let mut found = from_tab(core, t)?;
    found.pane = Some(p);
    Some(found)
}

/// A winlink and a pane in it (cmd_find_from_winlink_pane).
pub fn from_winlink_pane(core: &Core, s: SessionId, idx: u32, p: PaneId) -> Option<Found> {
    let mut found = from_winlink(core, s, idx)?;
    found.pane = Some(p);
    found.idx = Some(idx);
    Some(found)
}

/// The best session's current tab and pane (cmd_find_from_nothing).
pub fn from_nothing(core: &Core, flags: u32) -> Option<Found> {
    let s = best_session(core, None, flags)?;
    let (idx, t) = session_current(core, s)?;
    Some(Found {
        session: Some(s),
        tab: Some(t),
        tab_index: Some(idx),
        pane: tab_active(core, t),
        idx: Some(idx),
    })
}

/// The pane, tab and session under a mouse event (cmd_find_from_mouse).
pub fn from_mouse(core: &Core, m: &crate::keys::Mouse) -> Option<Found> {
    if !m.valid {
        return None;
    }
    let (s, idx, p) = super::mouse_pane(core, m)?;
    let t = core.sessions.get(&s)?.tabs.get(&idx)?.tab;
    Some(Found {
        session: Some(s),
        tab: Some(t),
        tab_index: Some(idx),
        pane: Some(p),
        idx: None,
    })
}

/// A client's: an attached client's session, current tab and pane; an unattached one's from
/// the pane it runs in, if any, else from nothing (cmd_find_from_client).
pub fn from_client(core: &Core, c: ClientId) -> Option<Found> {
    let Some(client) = core.clients.get(&c) else {
        return from_nothing(core, 0);
    };
    if let Some(s) = client.session {
        return Some(from_session(core, s));
    }
    if let Some(wp) = inside_pane(core, c) {
        let mut fs = State::clear(0);
        fs.w = core.panes.get(&wp).map(|p| p.tab);
        if fs.w.is_some() && best_session_with_window(core, &mut fs).is_ok() {
            // The session's current tab, and its active pane.
            let s = fs.s.unwrap();
            return Some(from_session(core, s));
        }
    }
    from_nothing(core, 0)
}

/// The pane a client runs in, if it runs in one of this world's (cmd_find_inside_pane): the
/// pane whose terminal is the client's, else the pane its ORDOS_PANE names, else the pane
/// whose program holds the client's process (Windows: its job).
pub fn inside_pane(core: &Core, c: ClientId) -> Option<PaneId> {
    let client = core.clients.get(&c)?;
    if !client.ttyname.is_empty() {
        if let Some(p) = core
            .panes
            .values()
            .find(|p| p.has_terminal() && p.tty == client.ttyname)
        {
            return Some(p.id);
        }
    }
    if let Some(p) = client
        .environment
        .find("ORDOS_PANE")
        .and_then(|e| e.value.as_deref())
        .and_then(|v| id_of(v, '%'))
        .map(PaneId)
        .filter(|p| core.panes.contains_key(p))
    {
        return Some(p);
    }
    let pid = client.pid?;
    // Neither a terminal nor ORDOS_PANE: the pane whose job holds the client's process. A
    // shell that was in a pane before the world was ordos has no ORDOS_PANE, but it and what
    // it starts are in the pane's job (kb ordos-container-is-lifetime).
    #[cfg(windows)]
    if let Some(holder) = ordos_platform::jobs::holder(pid) {
        if let Some(p) = crate::objects::query::pane_of_process(core, holder, &[], None) {
            return Some(p);
        }
    }
    core.objects
        .process_owners
        .iter()
        .find_map(|f| f(core, &[pid]))
        .and_then(|over| over.checked_sub(1))
        .map(PaneId)
        .filter(|p| core.panes.contains_key(p))
}

// ---------------------------------------------------------------- best of several

/// The client most recently active on a session, or on any (cmd_find_best_client).
pub fn best_client(core: &Core, s: Option<SessionId>) -> Option<ClientId> {
    let s = s.filter(|s| core.sessions.get(s).is_some_and(|s| s.attached != 0));
    core.clients
        .values()
        .filter(|c| c.session.is_some() && (s.is_none() || c.session == s))
        .max_by_key(|c| (client_activity(core, c.id), c.id))
        .map(|c| c.id)
}

/// Whether session `a` is better than `than` (cmd_find_session_better).
fn session_better(core: &Core, a: SessionId, than: Option<SessionId>, flags: u32) -> bool {
    let Some(than) = than else { return true };
    let (sa, st) = (&core.sessions[&a], &core.sessions[&than]);
    // A hidden session is never chosen over another.
    if sa.hidden() != st.hidden() {
        return !sa.hidden();
    }
    if flags & PREFER_UNATTACHED != 0 {
        let attached = st.attached != 0;
        if attached && sa.attached == 0 {
            return true;
        } else if !attached && sa.attached != 0 {
            return false;
        }
    }
    sa.activity > st.activity
}

/// The best of a list of sessions, or of all (cmd_find_best_session).
fn best_session(core: &Core, list: Option<&[SessionId]>, flags: u32) -> Option<SessionId> {
    let mut best = None;
    let all: Vec<SessionId>;
    let list = match list {
        Some(l) => l,
        None => {
            all = sessions_by_name(core);
            &all
        }
    };
    for s in list {
        if session_better(core, *s, best, flags) {
            best = Some(*s);
        }
    }
    best
}

/// Every session in name order, as tmux's sessions tree holds them.
fn sessions_by_name(core: &Core) -> Vec<SessionId> {
    let mut v: Vec<(&str, SessionId)> = core
        .sessions
        .values()
        .map(|s| (s.name.as_str(), s.id))
        .collect();
    v.sort();
    v.into_iter().map(|(_, id)| id).collect()
}

/// The best session holding the state's tab, and the winlink (cmd_find_best_session_with_window).
fn best_session_with_window(core: &Core, fs: &mut State) -> Result<(), ()> {
    let w = fs.w.ok_or(())?;
    let list: Vec<SessionId> = sessions_by_name(core)
        .into_iter()
        .filter(|s| session_has(core, *s, w))
        .collect();
    if list.is_empty() {
        return Err(());
    }
    fs.s = Some(best_session(core, Some(&list), fs.flags).ok_or(())?);
    best_winlink_with_window(core, fs)
}

/// The session's current winlink if it holds the tab, else its first that does
/// (cmd_find_best_winlink_with_window).
fn best_winlink_with_window(core: &Core, fs: &mut State) -> Result<(), ()> {
    let (s, w) = (fs.s.ok_or(())?, fs.w.ok_or(())?);
    let session = core.sessions.get(&s).ok_or(())?;
    let idx = match session.current {
        Some(c) if session.tabs.get(&c).is_some_and(|wl| wl.tab == w) => c,
        _ => *session.tabs.iter().find(|(_, wl)| wl.tab == w).ok_or(())?.0,
    };
    fs.wl = Some(idx);
    fs.idx = idx as i64;
    Ok(())
}

// ---------------------------------------------------------------- text to objects

/// `$N`, `@N`, `%N` (session_find_by_id_str and the others): the number after the sign.
fn id_of(s: &str, sign: char) -> Option<u32> {
    let rest = s.strip_prefix(sign)?;
    strtonum(rest, 0, u32::MAX as i64).map(|n| n as u32)
}

/// strtonum: a whole decimal number in range, nothing after it.
fn strtonum(s: &str, min: i64, max: i64) -> Option<i64> {
    let t = s.trim_start_matches([' ', '\t', '\n', '\r', '\x0b', '\x0c']);
    let n: i64 = t.parse().ok()?;
    (min..=max).contains(&n).then_some(n)
}

/// A session from text: `$N`, an exact name, a client's session, a unique prefix, a unique
/// pattern (cmd_find_get_session).
fn get_session(core: &Core, fs: &mut State, session: &str) -> Result<(), ()> {
    if session.starts_with('$') {
        let id = SessionId(id_of(session, '$').ok_or(())?);
        fs.s = core.sessions.contains_key(&id).then_some(id);
        return fs.s.map(|_| ()).ok_or(());
    }
    if let Some(s) = core.sessions.values().find(|s| s.name == session) {
        fs.s = Some(s.id);
        return Ok(());
    }
    if let Some(c) = client_by_name(core, session) {
        if let Some(s) = core.clients[&c].session {
            fs.s = Some(s);
            return Ok(());
        }
    }
    if fs.flags & EXACT_SESSION != 0 {
        return Err(());
    }
    let names = sessions_by_name(core);
    let mut found = None;
    for id in &names {
        if core.sessions[id].name.starts_with(session) {
            if found.is_some() {
                return Err(());
            }
            found = Some(*id);
        }
    }
    if found.is_none() {
        for id in &names {
            if fnmatch(session, &core.sessions[id].name) {
                if found.is_some() {
                    return Err(());
                }
                found = Some(*id);
            }
        }
    }
    fs.s = found;
    found.map(|_| ()).ok_or(())
}

/// A tab from text, in the current session or as a session (cmd_find_get_window).
fn get_window(
    core: &Core,
    fs: &mut State,
    current: &State,
    window: &str,
    only: bool,
) -> Result<(), ()> {
    if window.starts_with('@') {
        let id = TabId(id_of(window, '@').ok_or(())?);
        if !core.tabs.contains_key(&id) {
            return Err(());
        }
        fs.w = Some(id);
        return best_session_with_window(core, fs);
    }
    fs.s = current.s;
    if get_window_with_session(core, fs, window).is_ok() {
        return Ok(());
    }
    if !only && get_session(core, fs, window).is_ok() {
        let (idx, t) = session_current(core, fs.s.unwrap()).ok_or(())?;
        fs.wl = Some(idx);
        fs.w = Some(t);
        if fs.flags & WINDOW_INDEX == 0 {
            fs.idx = idx as i64;
        }
        return Ok(());
    }
    Err(())
}

/// The winlink `n` after (or before) `idx`, wrapping (winlink_next_by_number).
fn winlink_step(core: &Core, s: SessionId, idx: u32, n: i64, forward: bool) -> Option<u32> {
    let keys: Vec<u32> = core.sessions.get(&s)?.tabs.keys().copied().collect();
    let mut at = keys.iter().position(|k| *k == idx)?;
    for _ in 0..n {
        at = if forward {
            (at + 1) % keys.len()
        } else if at == 0 {
            keys.len() - 1
        } else {
            at - 1
        };
    }
    Some(keys[at])
}

/// A tab from text, in the state's session (cmd_find_get_window_with_session).
fn get_window_with_session(core: &Core, fs: &mut State, window: &str) -> Result<(), ()> {
    let exact = fs.flags & EXACT_WINDOW != 0;
    let s = fs.s.ok_or(())?;
    let session = core.sessions.get(&s).ok_or(())?;

    // The current tab is the default, so an index alone leaves it.
    let (cur_idx, cur_tab) = session_current(core, s).ok_or(())?;
    fs.wl = Some(cur_idx);
    fs.w = Some(cur_tab);

    if window.starts_with('@') {
        let id = TabId(id_of(window, '@').ok_or(())?);
        if !core.tabs.contains_key(&id) || !session_has(core, s, id) {
            return Err(());
        }
        fs.w = Some(id);
        return best_winlink_with_window(core, fs);
    }

    let b = window.as_bytes();
    let set = |fs: &mut State, idx: u32| {
        fs.wl = Some(idx);
        fs.idx = idx as i64;
        fs.w = Some(session.tabs[&idx].tab);
    };

    // An offset.
    if !exact && (b.first() == Some(&b'+') || b.first() == Some(&b'-')) {
        // strtonum fails to 0, which moves nowhere.
        let n = if b.len() > 1 {
            strtonum(&window[1..], 1, i32::MAX as i64).unwrap_or(0)
        } else {
            1
        };
        let forward = b[0] == b'+';
        if fs.flags & WINDOW_INDEX != 0 {
            let cur = cur_idx as i64;
            if forward {
                if i32::MAX as i64 - cur < n {
                    return Err(());
                }
                fs.idx = cur + n;
            } else {
                if n > cur {
                    return Err(());
                }
                fs.idx = cur - n;
            }
            return Ok(());
        }
        if let Some(idx) = winlink_step(core, s, cur_idx, n, forward) {
            set(fs, idx);
            return Ok(());
        }
    }

    // Special characters.
    if !exact {
        let pick = match window {
            "!" => Some(session.last.first().copied()),
            "^" => Some(session.tabs.keys().next().copied()),
            "$" => Some(session.tabs.keys().next_back().copied()),
            _ => None,
        };
        if let Some(pick) = pick {
            let idx = pick.ok_or(())?;
            set(fs, idx);
            return Ok(());
        }
    }

    // An index in this session.
    if !window.starts_with('+') && !window.starts_with('-') {
        if let Some(idx) = strtonum(window, 0, i32::MAX as i64) {
            let idx = idx as u32;
            if session.tabs.contains_key(&idx) {
                set(fs, idx);
                return Ok(());
            }
            if fs.flags & WINDOW_INDEX != 0 {
                fs.idx = idx as i64;
                return Ok(());
            }
        }
    }

    // An exact name, then (unless exact) the start of one, then a pattern: one only.
    let name_of = |idx: &u32| {
        core.tabs
            .get(&session.tabs[idx].tab)
            .map(|t| t.name.as_str())
    };
    let tests: [&dyn Fn(&str) -> bool; 3] = [
        &|n: &str| n == window,
        &|n: &str| n.starts_with(window),
        &|n: &str| fnmatch(window, n),
    ];
    for (i, test) in tests.iter().enumerate() {
        if i > 0 && exact {
            return Err(());
        }
        let mut found = None;
        for idx in session.tabs.keys() {
            if name_of(idx).is_some_and(|n| test(n)) {
                if found.is_some() {
                    return Err(());
                }
                found = Some(*idx);
            }
        }
        if let Some(idx) = found {
            set(fs, idx);
            return Ok(());
        }
    }
    Err(())
}

/// A pane from text, in the current tab or as a tab (cmd_find_get_pane).
fn get_pane(
    core: &Core,
    fs: &mut State,
    current: &State,
    pane: &str,
    only: bool,
) -> Result<(), ()> {
    if pane.starts_with('%') {
        let id = PaneId(id_of(pane, '%').ok_or(())?);
        let t = core.panes.get(&id).ok_or(())?.tab;
        fs.wp = Some(id);
        fs.w = Some(t);
        return best_session_with_window(core, fs);
    }
    fs.s = current.s;
    fs.wl = current.wl;
    fs.idx = current.idx;
    fs.w = current.w;
    if get_pane_with_window(core, fs, pane).is_ok() {
        return Ok(());
    }
    if !only && get_window(core, fs, current, pane, false).is_ok() {
        fs.wp = fs.w.and_then(|t| tab_active(core, t));
        return Ok(());
    }
    Err(())
}

/// A pane from text, in the state's session's current tab (cmd_find_get_pane_with_session).
fn get_pane_with_session(core: &Core, fs: &mut State, pane: &str) -> Result<(), ()> {
    if pane.starts_with('%') {
        let id = PaneId(id_of(pane, '%').ok_or(())?);
        let t = core.panes.get(&id).ok_or(())?.tab;
        fs.wp = Some(id);
        fs.w = Some(t);
        return best_winlink_with_window(core, fs);
    }
    let (idx, t) = session_current(core, fs.s.ok_or(())?).ok_or(())?;
    fs.wl = Some(idx);
    fs.idx = idx as i64;
    fs.w = Some(t);
    get_pane_with_window(core, fs, pane)
}

/// A pane from text, in the state's tab (cmd_find_get_pane_with_window).
fn get_pane_with_window(core: &Core, fs: &mut State, pane: &str) -> Result<(), ()> {
    let w = fs.w.ok_or(())?;
    let tab = core.tabs.get(&w).ok_or(())?;

    if pane.starts_with('%') {
        let id = PaneId(id_of(pane, '%').ok_or(())?);
        let p = core.panes.get(&id).ok_or(())?;
        if p.tab != w {
            return Err(());
        }
        fs.wp = Some(id);
        return Ok(());
    }

    let active = tab.active;
    let pick = match pane {
        "!" => Some(tab.last_panes.first().copied()),
        "{up-of}" => Some(active.and_then(|p| pane_beside(core, p, Side::Up))),
        "{down-of}" => Some(active.and_then(|p| pane_beside(core, p, Side::Down))),
        "{left-of}" => Some(active.and_then(|p| pane_beside(core, p, Side::Left))),
        "{right-of}" => Some(active.and_then(|p| pane_beside(core, p, Side::Right))),
        _ => None,
    };
    if let Some(pick) = pick {
        fs.wp = Some(pick.ok_or(())?);
        return Ok(());
    }

    // An offset from the active pane, wrapping.
    let b = pane.as_bytes();
    if b.first() == Some(&b'+') || b.first() == Some(&b'-') {
        let n = if b.len() > 1 {
            strtonum(&pane[1..], 1, i32::MAX as i64).unwrap_or(0)
        } else {
            1
        };
        if let Some(p) = active.and_then(|a| pane_step(&tab.panes, a, n, b[0] == b'+')) {
            fs.wp = Some(p);
            return Ok(());
        }
    }

    // An index (from pane-base-index).
    if let Some(idx) = strtonum(pane, 0, i32::MAX as i64) {
        let base =
            crate::options::get_number(core, crate::options::Place::Tab(w), "pane-base-index");
        let at = idx - base;
        if at >= 0 {
            if let Some(p) = tab.panes.get(at as usize) {
                fs.wp = Some(*p);
                return Ok(());
            }
        }
    }

    // A place in the tab: top, bottom-left, ...
    if let Some(p) = pane_at_place(core, w, pane) {
        fs.wp = Some(p);
        return Ok(());
    }
    Err(())
}

/// The pane `n` after (or before) `from` in a tab's order, wrapping
/// (window_pane_next_by_number, window_pane_previous_by_number).
fn pane_step(panes: &[PaneId], from: PaneId, n: i64, forward: bool) -> Option<PaneId> {
    let mut at = panes.iter().position(|p| *p == from)?;
    for _ in 0..n {
        at = if forward {
            (at + 1) % panes.len()
        } else if at == 0 {
            panes.len() - 1
        } else {
            at - 1
        };
    }
    Some(panes[at])
}

#[derive(Clone, Copy)]
enum Side {
    Up,
    Down,
    Left,
    Right,
}

/// The pane beside another (window_pane_find_up and its kin): S3's window.c.
fn pane_beside(core: &Core, p: PaneId, side: Side) -> Option<PaneId> {
    use crate::objects::tab;
    match side {
        Side::Up => tab::pane_find_up(core, Some(p)),
        Side::Down => tab::pane_find_down(core, Some(p)),
        Side::Left => tab::pane_find_left(core, Some(p)),
        Side::Right => tab::pane_find_right(core, Some(p)),
    }
}

/// The pane at a named place in a tab: top, bottom-left, ... (window_find_string): S3's
/// window.c; None for a word that names no place.
fn pane_at_place(core: &Core, t: TabId, place: &str) -> Option<PaneId> {
    const PLACES: &[&str] = &[
        "top",
        "bottom",
        "left",
        "right",
        "top-left",
        "top-right",
        "bottom-left",
        "bottom-right",
    ];
    if !PLACES.iter().any(|p| p.eq_ignore_ascii_case(place)) {
        return None;
    }
    crate::objects::tab::find_string(core, t, place)
}

// ---------------------------------------------------------------- the entry points

/// The text tmux reads a typed target as (the C glue's at_glue_target_text); Err for one
/// naming nothing.
pub fn target_text(target: &at_language::Target) -> Result<String, String> {
    use at_language::tab_in::{Session as S, Tab};
    match &target.target {
        Some(T::Pane(p)) => Ok(format!("%{}", p.id)),
        Some(T::Tab(t)) => Ok(format!("@{}", t.id)),
        Some(T::Session(s)) => Ok(format!("${}", s.id)),
        Some(T::Client(c)) => Ok(c.name.clone()),
        Some(T::Caller(_)) => Ok("{caller}".to_string()),
        Some(T::SessionNamed(name)) => Ok(format!("={name}:")),
        Some(T::TabIn(w)) => {
            let session = match &w.session {
                Some(S::SessionId(s)) => format!("${}", s.id),
                Some(S::SessionName(n)) => format!("={n}"),
                None => String::new(),
            };
            Ok(match &w.tab {
                Some(Tab::Index(i)) => format!("{session}:{i}"),
                Some(Tab::Name(n)) => format!("{session}:={n}"),
                None => format!("{session}:"),
            })
        }
        Some(T::Spec(s)) => Ok(s.clone()),
        None => Err("a target names nothing".to_string()),
    }
}

/// Resolves a command's target of `kind` (cmd_find_target with no flags but the kind's).
pub fn resolve(
    core: &Core,
    item: &mut Item,
    target: Option<&at_language::Target>,
    kind: TargetKind,
) -> Result<Found, String> {
    resolve_flags(core, item, target, kind, 0)
}

/// Resolves a command's target with find flags. A failure is given to the item as tmux
/// gives it (unless quiet) and returned; with CANFAIL it is no failure but nothing found.
pub fn resolve_flags(
    core: &Core,
    item: &mut Item,
    target: Option<&at_language::Target>,
    kind: TargetKind,
    mut flags: u32,
) -> Result<Found, String> {
    let text = match target {
        None => None,
        // A tool's caller is the pane its caller facts name (the glue's at_glue_caller_pane):
        // in no pane but in this world, no target; facts naming nothing here, `{caller}`.
        Some(at_language::Target {
            target: Some(T::Caller(_)),
        }) => match (item.client, core.registry.caller_pane) {
            (Some(c), Some(f)) => match f(core, c) {
                CallerPane::Pane(p) => Some(format!("%{}", p.0)),
                CallerPane::NoPane => None,
                CallerPane::NotHere => Some("{caller}".to_string()),
            },
            _ => Some("{caller}".to_string()),
        },
        Some(t) => match target_text(t) {
            Ok(s) => Some(s),
            Err(e) => {
                item.error(&e);
                return Err(e);
            }
        },
    };
    if kind == TargetKind::TabIndex {
        flags |= WINDOW_INDEX;
    }
    find_target(core, item, text.as_deref(), kind, flags)
}

/// Splits target text into its parts and resolves it for a kind (cmd_find_target).
pub fn find_target(
    core: &Core,
    item: &mut Item,
    target: Option<&str>,
    kind: TargetKind,
    mut flags: u32,
) -> Result<Found, String> {
    // Can-fail implies quiet; but a target a tool names must exist: the tool is told it
    // doesn't, by kind, not given the command's quiet fallback.
    if flags & CANFAIL != 0 {
        if target.is_some_and(|t| !t.is_empty()) && item.answer_wanted(core) {
            flags &= !CANFAIL;
        } else {
            flags |= QUIET;
        }
    }
    let quiet = flags & QUIET != 0;
    let fail = |item: &mut Item, msg: String, not_found: bool| -> Result<Found, String> {
        if !quiet {
            item.error(&msg);
        }
        if not_found && item.answer_wanted(core) {
            item.not_found();
        }
        if flags & CANFAIL != 0 {
            Ok(Found::default())
        } else {
            Err(msg)
        }
    };

    let mut fs = State::clear(flags);

    // The current state: the marked pane, the queue's, the client's.
    let marked = marked_pane(core);
    let current = if let (Some(m), true) = (marked, flags & DEFAULT_MARKED != 0) {
        State::of(&m, flags)
    } else if valid(core, &item.current) {
        State::of(&item.current, flags)
    } else if let Some(f) = item
        .client
        .map_or_else(|| from_nothing(core, flags), |c| from_client(core, c))
    {
        State::of(&f, flags)
    } else {
        return fail(item, "no current target".to_string(), false);
    };

    let Some(target) = target.filter(|t| !t.is_empty()) else {
        return Ok(to_current(fs, &current, flags));
    };

    match target {
        "@" | "{active}" | "{current}" => {
            let Some(s) = item
                .client
                .and_then(|c| core.clients.get(&c))
                .and_then(|c| c.session)
            else {
                item.error("no current client");
                return if flags & CANFAIL != 0 {
                    Ok(Found::default())
                } else {
                    Err("no current client".to_string())
                };
            };
            fs.s = Some(s);
            if let Some((idx, t)) = session_current(core, s) {
                fs.wl = Some(idx);
                fs.w = Some(t);
                fs.wp = tab_active(core, t);
            }
            return Ok(fs.found());
        }
        // The pane the command was run from.
        "{caller}" => {
            return match item
                .client
                .and_then(|c| inside_pane(core, c))
                .and_then(|p| from_pane(core, p))
            {
                Some(f) => Ok(f),
                None => fail(item, "no caller pane".to_string(), false),
            };
        }
        "=" | "{mouse}" => {
            let m = item
                .event
                .as_ref()
                .and_then(|e| e.mouse)
                .unwrap_or_default();
            let mut found = None;
            if kind == TargetKind::Pane {
                if let Some((s, idx, p)) = super::mouse_pane(core, &m) {
                    found = from_winlink_pane(core, s, idx, p);
                }
            }
            if found.is_none() {
                if let Some((s, idx)) = super::mouse_tab(core, &m) {
                    found = from_winlink(core, s, idx);
                }
            }
            return match found.filter(|f| f.pane.is_some()) {
                Some(f) => Ok(f),
                None => fail(item, "no mouse target".to_string(), false),
            };
        }
        "~" | "{marked}" => {
            return match marked {
                Some(m) => Ok(m),
                None => fail(item, "no marked target".to_string(), false),
            };
        }
        _ => {}
    }

    // The parts: session:window.pane.
    let (mut session, mut window, mut pane): (Option<&str>, Option<&str>, Option<&str>) =
        (None, None, None);
    let (mut window_only, mut pane_only) = (false, false);
    let (head, colon) = match target.find(':') {
        Some(i) => (&target[..i], Some(&target[i + 1..])),
        None => (target, None),
    };
    let period_in = colon.unwrap_or(head);
    let (before, period) = match period_in.find('.') {
        Some(i) => (&period_in[..i], Some(&period_in[i + 1..])),
        None => (period_in, None),
    };
    match (colon, period) {
        (Some(_), Some(p)) => {
            session = Some(head);
            window = Some(before);
            window_only = true;
            pane = Some(p);
            pane_only = true;
        }
        (Some(c), None) => {
            session = Some(head);
            window = Some(c);
            window_only = true;
        }
        (None, Some(p)) => {
            window = Some(before);
            pane = Some(p);
            pane_only = true;
        }
        (None, None) => {
            if head.starts_with('$') {
                session = Some(head);
            } else if head.starts_with('@') {
                window = Some(head);
            } else if head.starts_with('%') {
                pane = Some(head);
            } else {
                match kind {
                    TargetKind::Session => session = Some(head),
                    TargetKind::Tab | TargetKind::TabIndex => window = Some(head),
                    TargetKind::Pane => pane = Some(head),
                    TargetKind::None | TargetKind::Client => {}
                }
            }
        }
    }

    // Exact matches.
    if let Some(s) = session.and_then(|s| s.strip_prefix('=')) {
        session = Some(s);
        fs.flags |= EXACT_SESSION;
    }
    if let Some(w) = window.and_then(|w| w.strip_prefix('=')) {
        window = Some(w);
        fs.flags |= EXACT_WINDOW;
    }
    let session = session.filter(|s| !s.is_empty());
    let window = window
        .filter(|s| !s.is_empty())
        .map(|w| map_table(WINDOW_TABLE, w));
    let pane = pane
        .filter(|s| !s.is_empty())
        .map(|p| map_table(PANE_TABLE, p));

    if pane.is_some() && flags & WINDOW_INDEX != 0 {
        return fail(item, "can't specify pane here".to_string(), false);
    }

    macro_rules! no {
        (session) => {
            return fail(
                item,
                format!("can't find session: {}", session.unwrap_or("")),
                true,
            )
        };
        (window) => {
            return fail(
                item,
                format!("can't find window: {}", window.unwrap_or("")),
                true,
            )
        };
        (pane) => {
            return fail(
                item,
                format!("can't find pane: {}", pane.unwrap_or("")),
                true,
            )
        };
    }

    if let Some(sname) = session {
        if get_session(core, &mut fs, sname).is_err() {
            no!(session);
        }
        match (window, pane) {
            (None, None) => {
                let (idx, t) = session_current(core, fs.s.unwrap()).unwrap_or((0, TabId(0)));
                fs.wl = Some(idx);
                fs.idx = -1;
                fs.w = Some(t);
                fs.wp = tab_active(core, t);
            }
            (Some(w), None) => {
                if get_window_with_session(core, &mut fs, w).is_err() {
                    no!(window);
                }
                // An index alone leaves the current winlink with it.
                fs.wp = fs.w.and_then(|t| tab_active(core, t));
            }
            (None, Some(p)) => {
                if get_pane_with_session(core, &mut fs, p).is_err() {
                    no!(pane);
                }
            }
            (Some(w), Some(p)) => {
                if get_window_with_session(core, &mut fs, w).is_err() {
                    no!(window);
                }
                if get_pane_with_window(core, &mut fs, p).is_err() {
                    no!(pane);
                }
            }
        }
        return Ok(fs.found());
    }

    match (window, pane) {
        (Some(w), Some(p)) => {
            if get_window(core, &mut fs, &current, w, window_only).is_err() {
                no!(window);
            }
            if get_pane_with_window(core, &mut fs, p).is_err() {
                no!(pane);
            }
            Ok(fs.found())
        }
        (Some(w), None) => {
            if get_window(core, &mut fs, &current, w, window_only).is_err() {
                no!(window);
            }
            fs.wp = fs.w.and_then(|t| tab_active(core, t));
            Ok(fs.found())
        }
        (None, Some(p)) => {
            if get_pane(core, &mut fs, &current, p, pane_only).is_err() {
                no!(pane);
            }
            Ok(fs.found())
        }
        (None, None) => Ok(to_current(fs, &current, flags)),
    }
}

/// The current state as found (the `current:` label): its index unset for an index target.
fn to_current(mut fs: State, current: &State, flags: u32) -> Found {
    fs.s = current.s;
    fs.wl = current.wl;
    fs.idx = current.idx;
    fs.w = current.w;
    fs.wp = current.wp;
    if flags & WINDOW_INDEX != 0 {
        fs.idx = -1;
    }
    fs.found()
}

/// The marked pane, while it is valid (server_check_marked).
fn marked_pane(core: &Core) -> Option<Found> {
    let m = core.server.marked?;
    let found = Found {
        session: Some(m.session),
        tab: Some(m.tab),
        tab_index: Some(m.index),
        pane: Some(m.pane),
        idx: None,
    };
    valid(core, &found).then_some(found)
}

/// When a client last did something (c->activity_time).
fn client_activity(core: &Core, c: ClientId) -> Option<std::time::Instant> {
    core.clients.get(&c).map(|c| c.activity_time)
}

/// A client by its name or its tty's path (with or without /dev/), attached ones only
/// (cmd_find_client's search).
pub fn client_by_name(core: &Core, name: &str) -> Option<ClientId> {
    let name = name.strip_suffix(':').unwrap_or(name);
    core.clients
        .values()
        .filter(|c| c.session.is_some())
        .find(|c| {
            c.name == name
                || (!c.ttyname.is_empty()
                    && (c.ttyname == name || c.ttyname.strip_prefix("/dev/") == Some(name)))
        })
        .map(|c| c.id)
}

/// The current client (cmd_find_current_client, quiet): the item's own if attached, else the
/// best client of the session holding the pane it runs in, else of the best session.
pub fn current_client(core: &Core, item: &Item) -> Option<ClientId> {
    let c = item.client;
    if let Some(id) = c {
        if core.clients.get(&id).is_some_and(|c| c.session.is_some()) {
            return Some(id);
        }
    }
    if let Some(wp) = c.and_then(|c| inside_pane(core, c)) {
        let mut fs = State::clear(QUIET);
        fs.w = core.panes.get(&wp).map(|p| p.tab);
        if best_session_with_window(core, &mut fs).is_ok() {
            return best_client(core, fs.s);
        }
        return None;
    }
    let s = best_session(core, None, QUIET)?;
    best_client(core, Some(s))
}

/// The client a command names (`-c` or `-t`), or the current one with none (cmd_find_client);
/// unless quiet, a failure is given to the item.
pub fn client(
    core: &Core,
    item: &mut Item,
    target: Option<&at_language::Target>,
    quiet: bool,
) -> Option<ClientId> {
    let text = match target.map(target_text) {
        None => None,
        Some(Ok(t)) => Some(t),
        Some(Err(e)) => {
            if !quiet {
                item.error(&e);
            }
            return None;
        }
    };
    let Some(text) = text else {
        let found = current_client(core, item);
        if found.is_none() && !quiet {
            item.error("no current client");
        }
        return found;
    };
    let found = client_by_name(core, &text);
    if found.is_none() && !quiet {
        let name = text.strip_suffix(':').unwrap_or(&text);
        item.error(&format!("can't find client: {name}"));
    }
    found
}

/// fnmatch with no flags: `*`, `?`, `[...]` (with `!` or `^` negating and ranges) and `\`
/// escaping the next character.
pub fn fnmatch(pattern: &str, s: &str) -> bool {
    fn go(p: &[char], s: &[char]) -> bool {
        match p.first() {
            None => s.is_empty(),
            Some('*') => {
                let rest = &p[1..];
                (0..=s.len()).any(|i| go(rest, &s[i..]))
            }
            Some('?') => !s.is_empty() && go(&p[1..], &s[1..]),
            Some('[') => {
                let Some(&c) = s.first() else { return false };
                let mut i = 1;
                let negate = matches!(p.get(1), Some('!') | Some('^'));
                if negate {
                    i += 1;
                }
                let mut matched = false;
                let mut first = true;
                loop {
                    let Some(&pc) = p.get(i) else {
                        // No closing bracket: '[' is itself.
                        return c == '[' && go(&p[1..], &s[1..]);
                    };
                    if pc == ']' && !first {
                        break;
                    }
                    first = false;
                    let (lo, next) = if pc == '\\' && i + 1 < p.len() {
                        (p[i + 1], i + 2)
                    } else {
                        (pc, i + 1)
                    };
                    if p.get(next) == Some(&'-') && p.get(next + 1).is_some_and(|h| *h != ']') {
                        let hi = p[next + 1];
                        if lo <= c && c <= hi {
                            matched = true;
                        }
                        i = next + 2;
                    } else {
                        if lo == c {
                            matched = true;
                        }
                        i = next;
                    }
                }
                matched != negate && go(&p[i + 1..], &s[1..])
            }
            Some('\\') if p.len() > 1 => !s.is_empty() && s[0] == p[1] && go(&p[2..], &s[1..]),
            Some(&pc) => !s.is_empty() && s[0] == pc && go(&p[1..], &s[1..]),
        }
    }
    let p: Vec<char> = pattern.chars().collect();
    let s: Vec<char> = s.chars().collect();
    go(&p, &s)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn fnmatch_as_c() {
        assert!(fnmatch("w*", "work"));
        assert!(fnmatch("?ork", "work"));
        assert!(fnmatch("[a-w]ork", "work"));
        assert!(!fnmatch("[!w]ork", "work"));
        assert!(fnmatch("\\*", "*"));
        assert!(!fnmatch("w", "work"));
        assert!(fnmatch("*", ""));
    }

    #[test]
    fn typed_targets_read_as_the_glue_wrote_them() {
        use at_language::{tab_in, PaneId as P, TabIn, Target};
        let t = |t| target_text(&Target { target: Some(t) }).unwrap();
        assert_eq!(t(T::Pane(P { id: 3 })), "%3");
        assert_eq!(t(T::SessionNamed("main".into())), "=main:");
        assert_eq!(
            t(T::TabIn(TabIn {
                session: Some(tab_in::Session::SessionName("main".into())),
                tab: Some(tab_in::Tab::Index(2)),
            })),
            "=main:2"
        );
        assert!(target_text(&Target { target: None }).is_err());
    }
}

#[cfg(test)]
mod world_tests {
    use super::*;
    use crate::command::testing;

    /// main ($1, most active): 1 edit @1 (%1 %2), 2 build @2 (%3), current 2, last 1.
    /// other ($2): 1 logs @3 (%4). work ($3): links @1 at 4.
    fn world() -> Core {
        let mut core = testing::core();
        let main = testing::session(&mut core, 1, "main", 30);
        testing::tab(&mut core, main, 1, 1, "edit", 1, 2);
        testing::tab(&mut core, main, 2, 2, "build", 3, 1);
        let other = testing::session(&mut core, 2, "other", 10);
        testing::tab(&mut core, other, 1, 3, "logs", 4, 1);
        let work = testing::session(&mut core, 3, "work", 20);
        testing::link(&mut core, work, 4, TabId(1));
        core
    }

    fn item() -> Item {
        Item::callback("test", Box::new(|_, _| crate::command::CmdResult::Normal))
    }

    fn find(core: &Core, text: &str, kind: TargetKind) -> Result<Found, String> {
        find_target(core, &mut item(), Some(text), kind, 0)
    }

    fn at(
        s: u32,
        idx: u32,
        t: u32,
        p: u32,
    ) -> (
        Option<SessionId>,
        Option<u32>,
        Option<TabId>,
        Option<PaneId>,
    ) {
        (
            Some(SessionId(s)),
            Some(idx),
            Some(TabId(t)),
            Some(PaneId(p)),
        )
    }
    fn of(
        f: Found,
    ) -> (
        Option<SessionId>,
        Option<u32>,
        Option<TabId>,
        Option<PaneId>,
    ) {
        (f.session, f.tab_index, f.tab, f.pane)
    }

    #[test]
    fn nothing_is_the_most_active_session_s_current() {
        let core = world();
        assert_eq!(
            of(find_target(&core, &mut item(), None, TargetKind::Pane, 0).unwrap()),
            at(1, 2, 2, 3)
        );
    }

    #[test]
    fn sessions_by_number_name_prefix_and_pattern() {
        let core = world();
        assert_eq!(
            of(find(&core, "$2", TargetKind::Session).unwrap()),
            at(2, 1, 3, 4)
        );
        assert_eq!(
            of(find(&core, "other", TargetKind::Session).unwrap()),
            at(2, 1, 3, 4)
        );
        assert_eq!(
            of(find(&core, "oth", TargetKind::Session).unwrap()),
            at(2, 1, 3, 4)
        );
        assert_eq!(
            of(find(&core, "o*r", TargetKind::Session).unwrap()),
            at(2, 1, 3, 4)
        );
        // =name is exact: no prefix.
        assert!(find(&core, "=oth", TargetKind::Session).is_err());
        let mut i = item();
        assert_eq!(
            find_target(&core, &mut i, Some("nosuch"), TargetKind::Session, 0),
            Err("can't find session: nosuch".into())
        );
        assert_eq!(
            i.out,
            [super::super::queue::Out::Error(
                "can't find session: nosuch".into()
            )]
        );
    }

    #[test]
    fn tabs_by_index_name_and_specials() {
        let core = world();
        assert_eq!(
            of(find(&core, "main:1", TargetKind::Tab).unwrap()),
            at(1, 1, 1, 1)
        );
        assert_eq!(
            of(find(&core, ":edit", TargetKind::Tab).unwrap()),
            at(1, 1, 1, 1)
        );
        assert_eq!(
            of(find(&core, ":ed", TargetKind::Tab).unwrap()),
            at(1, 1, 1, 1)
        );
        assert_eq!(
            of(find(&core, ":b*", TargetKind::Tab).unwrap()),
            at(1, 2, 2, 3)
        );
        assert_eq!(
            of(find(&core, "{last}", TargetKind::Tab).unwrap()),
            at(1, 1, 1, 1)
        );
        assert_eq!(
            of(find(&core, "{start}", TargetKind::Tab).unwrap()),
            at(1, 1, 1, 1)
        );
        assert_eq!(
            of(find(&core, "{end}", TargetKind::Tab).unwrap()),
            at(1, 2, 2, 3)
        );
        // From the current (2), the next wraps to 1.
        assert_eq!(
            of(find(&core, "+", TargetKind::Tab).unwrap()),
            at(1, 1, 1, 1)
        );
        // A tab in two sessions is found in the most active one holding it.
        assert_eq!(
            of(find(&core, "@1", TargetKind::Tab).unwrap()),
            at(1, 1, 1, 1)
        );
        assert_eq!(
            of(find(&core, "work:", TargetKind::Tab).unwrap()),
            at(3, 4, 1, 1)
        );
        assert_eq!(
            find(&core, ":nosuch", TargetKind::Tab),
            Err("can't find window: nosuch".into())
        );
    }

    #[test]
    fn an_index_may_name_no_tab_yet() {
        let core = world();
        let f = find_target(
            &core,
            &mut item(),
            Some(":5"),
            TargetKind::TabIndex,
            WINDOW_INDEX,
        )
        .unwrap();
        assert_eq!((f.session, f.idx), (Some(SessionId(1)), Some(5)));
        let f = find_target(&core, &mut item(), None, TargetKind::TabIndex, WINDOW_INDEX).unwrap();
        assert_eq!(f.idx, None, "no index asked: tmux's -1");
        let mut i = item();
        assert_eq!(
            find_target(
                &core,
                &mut i,
                Some(":1.1"),
                TargetKind::TabIndex,
                WINDOW_INDEX
            ),
            Err("can't specify pane here".into())
        );
    }

    #[test]
    fn panes_by_number_index_offset_and_last() {
        let mut core = world();
        assert_eq!(
            of(find(&core, "%4", TargetKind::Pane).unwrap()),
            at(2, 1, 3, 4)
        );
        // %2 is in @1, which main and work hold: main is more active.
        assert_eq!(
            of(find(&core, "%2", TargetKind::Pane).unwrap()),
            at(1, 1, 1, 2)
        );
        let base = crate::options::table_find(&core, "pane-base-index").unwrap();
        crate::options::default(&mut core, crate::options::Place::GlobalTab, base);
        assert_eq!(
            of(find(&core, "main:1.1", TargetKind::Pane).unwrap()),
            at(1, 1, 1, 2)
        );
        assert_eq!(
            of(find(&core, "main:1.+", TargetKind::Pane).unwrap()),
            at(1, 1, 1, 2)
        );
        assert_eq!(
            of(find(&core, "main:1.-", TargetKind::Pane).unwrap()),
            at(1, 1, 1, 2),
            "wraps"
        );
        core.tabs.get_mut(&TabId(1)).unwrap().last_panes = vec![PaneId(2)];
        assert_eq!(
            of(find(&core, "main:1.{last}", TargetKind::Pane).unwrap()),
            at(1, 1, 1, 2)
        );
        assert_eq!(
            find(&core, "main:1.7", TargetKind::Pane),
            Err("can't find pane: 7".into())
        );
        // A pane name that is a tab instead.
        assert_eq!(
            of(find(&core, "edit", TargetKind::Pane).unwrap()),
            at(1, 1, 1, 1)
        );
    }

    #[test]
    fn an_attached_client_s_session_is_current() {
        let mut core = world();
        let c = testing::client(&mut core, 1, "client-1", Some(SessionId(2)));
        let mut i = item();
        i.client = Some(c);
        assert_eq!(
            of(find_target(&core, &mut i, None, TargetKind::Pane, 0).unwrap()),
            at(2, 1, 3, 4)
        );
        assert_eq!(
            of(find_target(&core, &mut i, Some("{current}"), TargetKind::Pane, 0).unwrap()),
            at(2, 1, 3, 4)
        );
        assert_eq!(
            current_client(&core, &item()),
            Some(c),
            "the only attached client"
        );
        assert_eq!(client(&core, &mut item(), None, true), Some(c));
        let named = at_language::Target {
            target: Some(T::Client(at_language::ClientId {
                name: "client-1".into(),
            })),
        };
        assert_eq!(client(&core, &mut item(), Some(&named), false), Some(c));
        let mut i = item();
        let nobody = at_language::Target {
            target: Some(T::Client(at_language::ClientId {
                name: "nobody:".into(),
            })),
        };
        assert_eq!(client(&core, &mut i, Some(&nobody), false), None);
        assert_eq!(
            i.out,
            [super::super::queue::Out::Error(
                "can't find client: nobody".into()
            )]
        );
    }

    #[test]
    fn can_fail_is_quiet_and_finds_nothing() {
        let core = world();
        let mut i = item();
        let f = find_target(&core, &mut i, Some("nosuch:"), TargetKind::Tab, CANFAIL).unwrap();
        assert_eq!(f, Found::default());
        assert!(i.out.is_empty());
    }

    #[test]
    fn the_mouse_names_its_pane() {
        let core = world();
        let mut i = item();
        i.event = Some(crate::keys::KeyEvent {
            key: crate::keys::KeyCode(0),
            mouse: Some(crate::keys::Mouse {
                valid: true,
                session: Some(SessionId(1)),
                tab: Some(TabId(1)),
                pane: Some(PaneId(2)),
                ..Default::default()
            }),
        });
        assert_eq!(
            of(find_target(&core, &mut i, Some("{mouse}"), TargetKind::Pane, 0).unwrap()),
            at(1, 1, 1, 2)
        );
        // For a tab, the tab's active pane.
        assert_eq!(
            of(find_target(&core, &mut i, Some("="), TargetKind::Tab, 0).unwrap()),
            at(1, 1, 1, 1)
        );
        assert!(find_target(&core, &mut item(), Some("{mouse}"), TargetKind::Pane, 0).is_err());
    }

    #[test]
    fn typed_targets_resolve_as_their_text() {
        let core = world();
        let t = at_language::Target {
            target: Some(T::TabIn(at_language::TabIn {
                session: Some(at_language::tab_in::Session::SessionName("other".into())),
                tab: Some(at_language::tab_in::Tab::Name("logs".into())),
            })),
        };
        assert_eq!(
            of(resolve(&core, &mut item(), Some(&t), TargetKind::Pane).unwrap()),
            at(2, 1, 3, 4)
        );
        let named = at_language::Target {
            target: Some(T::SessionNamed("ot".into())),
        };
        assert!(
            resolve(&core, &mut item(), Some(&named), TargetKind::Session).is_err(),
            "exact"
        );
    }

    #[test]
    fn valid_states() {
        let core = world();
        let f = from_session(&core, SessionId(1));
        assert!(valid(&core, &f));
        let mut g = f;
        g.pane = Some(PaneId(4));
        assert!(!valid(&core, &g), "a pane not in the tab");
        assert_eq!(of(from_pane(&core, PaneId(2)).unwrap()), at(1, 1, 1, 2));
        assert_eq!(of(from_tab(&core, TabId(3)).unwrap()), at(2, 1, 3, 4));
        assert_eq!(
            of(from_session_tab(&core, SessionId(3), TabId(1)).unwrap()),
            at(3, 4, 1, 1)
        );
    }
}
