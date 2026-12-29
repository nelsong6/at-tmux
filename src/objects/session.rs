//! A session (struct session, session.c): its tabs by index (winlinks), the current one and
//! the stack of last ones, options, environment, group.

use crate::ids::*;
use std::collections::BTreeMap;
use std::time::SystemTime;

/// A winlink's flags (WINLINK_*).
pub const WINLINK_BELL: u32 = 0x1;
pub const WINLINK_ACTIVITY: u32 = 0x2;
pub const WINLINK_SILENCE: u32 = 0x4;
pub const WINLINK_ALERTFLAGS: u32 = WINLINK_BELL | WINLINK_ACTIVITY | WINLINK_SILENCE;
/// It is on its session's last-tab stack.
pub const WINLINK_VISITED: u32 = 0x8;

/// A session's flags (SESSION_*).
pub const SESSION_ALERTED: u32 = 0x1;
pub const SESSION_CLOSING: u32 = 0x2;
/// new-session -H: left out of the sessions row.
pub const SESSION_HIDDEN: u32 = 0x4;

/// A tab in a session at an index (struct winlink). Its session and index are where it is
/// kept: a winlink is named by (session, index).
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Winlink {
    pub tab: TabId,
    pub flags: u32,
}

pub struct Session {
    pub id: SessionId,
    /// Its place in the sessions row.
    pub order: u32,
    pub name: String,
    pub cwd: String,
    pub created: SystemTime,
    pub last_attached: SystemTime,
    pub activity: SystemTime,
    pub last_activity: SystemTime,
    /// Index to winlink: tmux's winlinks tree.
    pub tabs: BTreeMap<u32, Winlink>,
    /// The current winlink's index (curw); None only while it is being made or destroyed.
    pub current: Option<u32>,
    /// The last-tab stack, most recent first (lastw).
    pub last: Vec<u32>,
    pub statusat: i32,
    pub statuslines: u32,
    pub options: crate::options::Options,
    pub flags: u32,
    pub attached: u32,
    /// The terminal's control characters it was made with (Unix: termios c_cc), copied into
    /// each pane's terminal.
    pub tio: Option<Vec<u8>>,
    pub environment: super::Environment,
}

impl Session {
    pub fn winlink(&self, idx: u32) -> Option<&Winlink> {
        self.tabs.get(&idx)
    }
    pub fn winlink_mut(&mut self, idx: u32) -> Option<&mut Winlink> {
        self.tabs.get_mut(&idx)
    }
    /// The current tab.
    pub fn current_tab(&self) -> Option<TabId> {
        self.current
            .and_then(|i| self.tabs.get(&i))
            .map(|wl| wl.tab)
    }
    pub fn hidden(&self) -> bool {
        self.flags & SESSION_HIDDEN != 0
    }
}

// ---------------------------------------------------------------- session.c

use crate::core::Core;
use crate::objects::{log_debug, needs, notify, opts, sort, state, state_mut, tab, winlink};

/// session_alive: still among the sessions.
pub fn alive(core: &Core, s: SessionId) -> bool {
    core.sessions.contains_key(&s)
}

/// session_find: by name.
pub fn find(core: &Core, name: &str) -> Option<SessionId> {
    core.sessions
        .values()
        .find(|s| s.name == name)
        .map(|s| s.id)
}

/// session_find_by_id_str: `$N`.
pub fn find_by_id_str(core: &Core, s: &str) -> Option<SessionId> {
    let id = SessionId(crate::objects::parse_id(s, '$')?);
    core.sessions.contains_key(&id).then_some(id)
}

/// The sessions in name order, as tmux's sessions tree walks them.
pub fn by_name(core: &Core) -> Vec<SessionId> {
    let mut v: Vec<&Session> = core.sessions.values().collect();
    v.sort_by(|a, b| a.name.as_bytes().cmp(b.name.as_bytes()));
    v.into_iter().map(|s| s.id).collect()
}

/// session_create: a session with no tabs yet. With no name it is named by its number
/// (`<prefix>-N` or `N`), the number advanced past names in use.
pub fn create(
    core: &mut Core,
    prefix: Option<&str>,
    name: Option<&str>,
    cwd: &str,
    environment: super::Environment,
    options: crate::options::Options,
    tio: Option<Vec<u8>>,
) -> SessionId {
    let order = state(core).next_session_order;
    state_mut(core).next_session_order = order.wrapping_add(1);

    let (id, name) = match name {
        Some(n) => {
            let id = core.next.session;
            core.next.session = id.wrapping_add(1);
            (SessionId(id), n.to_string())
        }
        None => loop {
            let id = core.next.session;
            core.next.session = id.wrapping_add(1);
            let n = match prefix {
                Some(p) => format!("{p}-{id}"),
                None => id.to_string(),
            };
            if find(core, &n).is_none() {
                break (SessionId(id), n);
            }
        },
    };

    let now = std::time::SystemTime::now();
    core.sessions.insert(
        id,
        Session {
            id,
            order,
            name,
            cwd: cwd.to_string(),
            created: now,
            last_attached: now,
            activity: now,
            last_activity: now,
            tabs: BTreeMap::new(),
            current: None,
            last: Vec::new(),
            statusat: 0,
            statuslines: 0,
            options,
            flags: 0,
            attached: 0,
            tio,
            environment,
        },
    );
    needs::status_update_cache(core, id);
    log_debug(&format!("new session {} {id}", core.sessions[&id].name));
    update_activity(core, id, Some(now));
    id
}

/// session_destroy: the session leaves the world, its tabs unlinked from it (a tab no other
/// session shows goes with it).
pub fn destroy(core: &mut Core, s: SessionId, notify_closed: bool, from: &str) {
    let Some(sess) = core.sessions.get_mut(&s) else {
        return;
    };
    log_debug(&format!("session {} destroyed ({from})", sess.name));
    if sess.current.is_none() {
        return;
    }
    sess.current = None;
    let hidden = sess.hidden();

    // Out of the sessions now; what follows works on what it had.
    let mut sess = core.sessions.remove(&s).expect("checked above");
    if core.sessions.is_empty() {
        needs::session_set_closed(core);
    }
    if !hidden {
        needs::status_sessions_changed(core);
    }
    if notify_closed {
        notify::session(core, "session-closed", s);
    }

    crate::objects::disarm(core, crate::objects::timers::SESSION_LOCK, s.0);
    group_remove(core, s);

    sess.last.clear();
    let links: Vec<(u32, TabId)> = sess.tabs.iter().map(|(i, wl)| (*i, wl.tab)).collect();
    sess.tabs.clear();
    for (idx, t) in links {
        notify::session_tab(core, "tab-unlinked", s, t);
        tab::unlink(core, t, s, idx);
    }
}

/// session_check_name: `:` and `.` become `_` and the rest is made printable; None for empty.
pub fn check_name(name: &str) -> Option<String> {
    if name.is_empty() {
        return None;
    }
    let copy: String = name
        .chars()
        .map(|c| if c == ':' || c == '.' { '_' } else { c })
        .collect();
    Some(needs::stravis(&copy))
}

/// lock-after-time passed (session_lock_timer).
pub fn lock_timer(core: &mut Core, s: SessionId) {
    let Some(sess) = core.sessions.get(&s) else {
        return;
    };
    if sess.attached == 0 {
        return;
    }
    needs::server_lock_session(core, s);
    super::resize::recalculate_sizes(core);
}

/// session_update_activity: now, or `from`, and lock-after-time from then while attached.
pub fn update_activity(core: &mut Core, s: SessionId, from: Option<std::time::SystemTime>) {
    let Some(sess) = core.sessions.get_mut(&s) else {
        return;
    };
    sess.activity = from.unwrap_or_else(std::time::SystemTime::now);
    let attached = sess.attached;
    crate::objects::disarm(core, crate::objects::timers::SESSION_LOCK, s.0);
    if attached != 0 {
        let secs = opts::session_number(core, Some(s), "lock-after-time");
        if secs != 0 {
            crate::objects::arm(
                core,
                crate::objects::timers::SESSION_LOCK,
                s.0,
                std::time::Duration::from_secs(secs.max(0) as u64),
            );
        }
    }
}

/// session_shown: the session the sessions row shows as a client's — its own, or for a
/// hidden one the first visible session in its group.
pub fn shown(core: &Core, s: Option<SessionId>) -> Option<SessionId> {
    let s = s?;
    let sess = core.sessions.get(&s)?;
    if !sess.hidden() {
        return Some(s);
    }
    let group = group_contains(core, s)?;
    state(core).groups[&group]
        .iter()
        .copied()
        .find(|g| core.sessions.get(g).is_some_and(|x| !x.hidden()))
}

/// session_next_session: the next session in the sort's order, passing over hidden ones.
pub fn next_session(core: &Core, s: SessionId, crit: &sort::Criteria) -> Option<SessionId> {
    if core.sessions.is_empty() || !alive(core, s) {
        return None;
    }
    let l = sort::sessions(core, crit);
    let n = l.len();
    let mut i = l
        .iter()
        .position(|&x| x == s)
        .expect("session not found in sorted list");
    for _ in 0..n {
        i += 1;
        if i == n {
            i = 0;
        }
        if !core.sessions[&l[i]].hidden() {
            break;
        }
    }
    Some(l[i])
}

/// session_previous_session.
pub fn previous_session(core: &Core, s: SessionId, crit: &sort::Criteria) -> Option<SessionId> {
    if core.sessions.is_empty() || !alive(core, s) {
        return None;
    }
    let l = sort::sessions(core, crit);
    let n = l.len();
    let mut i = l
        .iter()
        .position(|&x| x == s)
        .expect("session not found in sorted list");
    for _ in 0..n {
        if i == 0 {
            i = n;
        }
        i -= 1;
        if !core.sessions[&l[i]].hidden() {
            break;
        }
    }
    Some(l[i])
}

/// session_attach: link a tab into a session at `idx` (negative: the first free from
/// -idx-1), told as tab-linked. Err "index in use: N".
pub fn attach(core: &mut Core, s: SessionId, t: TabId, idx: i32) -> Result<u32, String> {
    let Some(i) = winlink::add(core, s, idx, t) else {
        return Err(format!("index in use: {idx}"));
    };
    notify::session_tab(core, "tab-linked", s, t);
    group_synchronize_from(core, s);
    Ok(i)
}

/// session_keep_alive: open keep-alive-tab in a session that has just lost its last tab. A
/// keep-alive tab whose program ended within a second of opening is not replaced, so a shell
/// that cannot start does not respawn forever.
fn keep_alive(
    core: &mut Core,
    s: SessionId,
    gone_flags: u32,
    gone_empty: bool,
    gone_created: std::time::SystemTime,
) -> bool {
    let name = opts::session_string(core, Some(s), "keep-alive-tab");
    let closing = core
        .sessions
        .get(&s)
        .is_some_and(|x| x.flags & SESSION_CLOSING != 0);
    if name.is_empty() || closing {
        return false;
    }
    if gone_flags & super::tab::TAB_KEEPALIVE != 0 && gone_empty {
        let age = std::time::SystemTime::now()
            .duration_since(gone_created)
            .unwrap_or_default();
        if age.as_secs() < 1 {
            return false;
        }
    }

    if let Some(sess) = core.sessions.get_mut(&s) {
        sess.current = None;
    }
    let mut sc = super::spawn::Context::new(s);
    sc.name = Some(name);
    sc.idx = -1;
    match super::spawn::window(core, &mut sc) {
        Err(cause) => {
            log_debug(&format!("session_keep_alive: {cause}"));
            false
        }
        Ok(idx) => {
            if let Some(t) = core
                .sessions
                .get(&s)
                .and_then(|x| x.winlink(idx))
                .map(|wl| wl.tab)
            {
                if let Some(tab) = core.tabs.get_mut(&t) {
                    tab.flags |= super::tab::TAB_KEEPALIVE;
                }
            }
            true
        }
    }
}

/// session_detach: unlink the tab at `idx`; true if that left the session empty (and no
/// keep-alive tab replaced it).
pub fn detach(core: &mut Core, s: SessionId, idx: u32) -> bool {
    let Some(t) = core
        .sessions
        .get(&s)
        .and_then(|x| x.winlink(idx))
        .map(|wl| wl.tab)
    else {
        return false;
    };
    let is_current = core.sessions[&s].current == Some(idx);
    if is_current && last(core, s) != 0 && previous(core, s, false) != 0 {
        next(core, s, false);
    }

    if let Some(wl) = core.sessions.get_mut(&s).and_then(|x| x.winlink_mut(idx)) {
        wl.flags &= !WINLINK_ALERTFLAGS;
    }
    notify::session_tab(core, "tab-unlinked", s, t);
    winlink::stack_remove(core, s, idx);
    tab::add_ref(core, t, "session_detach");
    winlink::remove(core, s, idx);

    let (gone_flags, gone_empty, gone_created) = core
        .tabs
        .get(&t)
        .map(|w| (w.flags, w.panes.is_empty(), w.created))
        .unwrap_or((0, true, std::time::SystemTime::now()));
    let empty = core.sessions.get(&s).is_some_and(|x| x.tabs.is_empty())
        && !keep_alive(core, s, gone_flags, gone_empty, gone_created);
    tab::remove_ref(core, t, "session_detach");

    group_synchronize_from(core, s);
    empty
}

/// session_has: the session shows the tab.
pub fn has(core: &Core, s: SessionId, t: TabId) -> bool {
    core.tabs
        .get(&t)
        .is_some_and(|w| w.winlinks.iter().any(|(ws, _)| *ws == s))
}

/// session_is_linked: the tab is linked outside this session (its group not counted).
pub fn is_linked(core: &Core, s: SessionId, t: TabId) -> bool {
    let refs = core.tabs.get(&t).map_or(0, |w| w.references);
    match group_contains(core, s) {
        Some(g) => refs != state(core).groups[&g].len() as u32,
        None => refs != 1,
    }
}

fn next_alert(sess: &Session, from: Option<u32>) -> Option<u32> {
    let mut cur = from;
    while let Some(i) = cur {
        if sess.tabs[&i].flags & WINLINK_ALERTFLAGS != 0 {
            return Some(i);
        }
        cur = winlink::next_index_of(sess, i);
    }
    None
}

fn previous_alert(sess: &Session, from: Option<u32>) -> Option<u32> {
    let mut cur = from;
    while let Some(i) = cur {
        if sess.tabs[&i].flags & WINLINK_ALERTFLAGS != 0 {
            return Some(i);
        }
        cur = winlink::previous_index_of(sess, i);
    }
    None
}

/// session_next: to the next tab (with an alert, if `alert`), wrapping. 0 moved, 1 already
/// there, -1 none.
pub fn next(core: &mut Core, s: SessionId, alert: bool) -> i32 {
    let Some(sess) = core.sessions.get(&s) else {
        return -1;
    };
    let Some(cur) = sess.current else { return -1 };
    let mut wl = winlink::next_index_of(sess, cur);
    if alert {
        wl = next_alert(sess, wl);
    }
    if wl.is_none() {
        wl = sess.tabs.keys().next().copied();
        if alert {
            wl = next_alert(sess, wl);
            if wl.is_none() {
                return -1;
            }
        }
    }
    set_current(core, s, wl)
}

/// session_previous.
pub fn previous(core: &mut Core, s: SessionId, alert: bool) -> i32 {
    let Some(sess) = core.sessions.get(&s) else {
        return -1;
    };
    let Some(cur) = sess.current else { return -1 };
    let mut wl = winlink::previous_index_of(sess, cur);
    if alert {
        wl = previous_alert(sess, wl);
    }
    if wl.is_none() {
        wl = sess.tabs.keys().next_back().copied();
        if alert {
            wl = previous_alert(sess, wl);
            if wl.is_none() {
                return -1;
            }
        }
    }
    set_current(core, s, wl)
}

/// session_select: to the tab at `idx`.
pub fn select(core: &mut Core, s: SessionId, idx: u32) -> i32 {
    let wl = core
        .sessions
        .get(&s)
        .and_then(|x| x.winlink(idx))
        .map(|_| idx);
    set_current(core, s, wl)
}

/// session_last: to the last used tab.
pub fn last(core: &mut Core, s: SessionId) -> i32 {
    let Some(sess) = core.sessions.get(&s) else {
        return -1;
    };
    let Some(&wl) = sess.last.first() else {
        return -1;
    };
    if Some(wl) == sess.current {
        return 1;
    }
    set_current(core, s, Some(wl))
}

/// session_set_current: the tab at `wl` becomes current, the old one pushed on the last
/// stack; focus, alerts, activity and the window offset follow. -1 none, 1 already, 0 moved.
pub fn set_current(core: &mut Core, s: SessionId, wl: Option<u32>) -> i32 {
    let Some(wl) = wl else { return -1 };
    let Some(sess) = core.sessions.get(&s) else {
        return -1;
    };
    if sess.current == Some(wl) {
        return 1;
    }
    let old = sess.current;
    let old_tab = sess.current_tab();
    winlink::stack_remove(core, s, wl);
    if let Some(o) = old {
        winlink::stack_push(core, s, o);
    }
    let new_tab = {
        let sess = core.sessions.get_mut(&s).expect("checked above");
        sess.current = Some(wl);
        sess.tabs[&wl].tab
    };
    if opts::server_number(core, "focus-events") != 0 {
        if let Some(t) = old_tab {
            tab::update_focus(core, t);
        }
        tab::update_focus(core, new_tab);
    }
    winlink::clear_flags(core, s, wl);
    needs::window_status_seen(core);
    tab::update_activity(core, new_tab);
    needs::tty_update_window_offset(core, new_tab);
    notify::session(core, "session-tab-changed", s);
    0
}

/// session_group_contains: the group a session is in.
pub fn group_contains(core: &Core, s: SessionId) -> Option<String> {
    state(core)
        .groups
        .iter()
        .find(|(_, members)| members.contains(&s))
        .map(|(name, _)| name.clone())
}

/// session_group_find.
pub fn group_find(core: &Core, name: &str) -> Option<String> {
    state(core)
        .groups
        .contains_key(name)
        .then(|| name.to_string())
}

/// session_group_new: the group by that name, made if needed.
pub fn group_new(core: &mut Core, name: &str) -> String {
    state_mut(core).groups.entry(name.to_string()).or_default();
    name.to_string()
}

/// session_group_add: a session joins a group, unless it is in one.
pub fn group_add(core: &mut Core, group: &str, s: SessionId) {
    if group_contains(core, s).is_none() {
        state_mut(core)
            .groups
            .entry(group.to_string())
            .or_default()
            .push(s);
    }
}

/// session_group_remove: out of its group; an emptied group goes.
fn group_remove(core: &mut Core, s: SessionId) {
    let Some(g) = group_contains(core, s) else {
        return;
    };
    let groups = &mut state_mut(core).groups;
    let members = groups.get_mut(&g).expect("found above");
    members.retain(|&x| x != s);
    if members.is_empty() {
        groups.remove(&g);
    }
}

/// session_group_count.
pub fn group_count(core: &Core, group: &str) -> u32 {
    state(core).groups.get(group).map_or(0, |m| m.len() as u32)
}

/// session_group_attached_count: clients attached to its sessions.
pub fn group_attached_count(core: &Core, group: &str) -> u32 {
    state(core).groups.get(group).map_or(0, |m| {
        m.iter()
            .filter_map(|s| core.sessions.get(s))
            .map(|s| s.attached)
            .sum()
    })
}

/// session_group_synchronize_to: a session takes its group's tabs (from the first other one).
pub fn group_synchronize_to(core: &mut Core, s: SessionId) {
    let Some(g) = group_contains(core, s) else {
        return;
    };
    let target = state(core).groups[&g].iter().copied().find(|&x| x != s);
    if let Some(target) = target {
        synchronize1(core, target, s);
    }
}

/// session_group_synchronize_from: the group's other sessions take this one's tabs.
pub fn group_synchronize_from(core: &mut Core, target: SessionId) {
    let Some(g) = group_contains(core, target) else {
        return;
    };
    let others: Vec<SessionId> = state(core).groups[&g]
        .iter()
        .copied()
        .filter(|&x| x != target)
        .collect();
    for s in others {
        synchronize1(core, target, s);
    }
}

/// session_group_synchronize1: `s` gets `target`'s winlinks, keeping its current tab, last
/// stack and alerts where the index still is.
fn synchronize1(core: &mut Core, target: SessionId, s: SessionId) {
    let Some(tsess) = core.sessions.get(&target) else {
        return;
    };
    // An empty session is on its way out.
    if tsess.tabs.is_empty() {
        return;
    }
    let target_links: Vec<(u32, Winlink)> =
        tsess.tabs.iter().map(|(i, wl)| (*i, wl.clone())).collect();
    let target_current = tsess.current;

    // If the current tab has vanished, move to the next now.
    if let Some(cur) = core.sessions.get(&s).and_then(|x| x.current) {
        if !target_links.iter().any(|(i, _)| *i == cur)
            && last(core, s) != 0
            && previous(core, s, false) != 0
        {
            next(core, s, false);
        }
    }

    let Some(sess) = core.sessions.get_mut(&s) else {
        return;
    };
    let old_windows = std::mem::take(&mut sess.tabs);
    let old_last = std::mem::take(&mut sess.last);
    let cur = sess.current;

    // Link all the target's tabs.
    for (idx, wl) in &target_links {
        let flags = wl.flags & WINLINK_ALERTFLAGS;
        core.sessions
            .get_mut(&s)
            .expect("present")
            .tabs
            .insert(*idx, Winlink { tab: wl.tab, flags });
        tab::link(core, wl.tab, s, *idx);
        notify::session_tab(core, "tab-linked", s, wl.tab);
    }

    let sess = core.sessions.get_mut(&s).expect("present");
    // The current tab, at the same index (or the target's).
    sess.current = match cur {
        Some(c) => sess.tabs.contains_key(&c).then_some(c),
        None => target_current.filter(|c| sess.tabs.contains_key(c)),
    };
    // The last stack, where its indexes still are.
    for idx in old_last {
        if let Some(wl) = sess.tabs.get_mut(&idx) {
            wl.flags |= WINLINK_VISITED;
            sess.last.push(idx);
        }
    }

    // Then the old winlinks go.
    for (idx, wl) in old_windows {
        let still = core.sessions[&s].tabs.values().any(|x| x.tab == wl.tab);
        if !still {
            notify::session_tab(core, "tab-unlinked", s, wl.tab);
        }
        tab::unlink(core, wl.tab, s, idx);
    }
}

/// session_renumber_windows: the session's tabs numbered again from base-index in order.
pub fn renumber_windows(core: &mut Core, s: SessionId) {
    let base = opts::session_number(core, Some(s), "base-index").max(0) as u32;
    let marked = needs::marked_winlink(core);
    let Some(sess) = core.sessions.get_mut(&s) else {
        return;
    };
    let old_wins = std::mem::take(&mut sess.tabs);
    let old_last = std::mem::take(&mut sess.last);
    let old_cur = sess.current;

    let mut new_idx = base;
    let mut new_cur = 0u32;
    let mut marked_idx = None;
    let mut new_links = Vec::new();
    for (idx, wl) in &old_wins {
        new_links.push((
            new_idx,
            Winlink {
                tab: wl.tab,
                flags: wl.flags & WINLINK_ALERTFLAGS,
            },
        ));
        if marked == Some((s, *idx)) {
            marked_idx = Some(new_idx);
        }
        if old_cur == Some(*idx) {
            new_cur = new_idx;
        }
        new_idx += 1;
    }
    for (idx, wl) in &new_links {
        core.sessions
            .get_mut(&s)
            .expect("present")
            .tabs
            .insert(*idx, wl.clone());
        tab::link(core, wl.tab, s, *idx);
    }

    // The last stack, by tab: its first winlink in the new numbering.
    let sess = core.sessions.get_mut(&s).expect("present");
    for idx in old_last {
        let Some(t) = old_wins.get(&idx).map(|w| w.tab) else {
            continue;
        };
        let found = sess.tabs.iter().find(|(_, w)| w.tab == t).map(|(i, _)| *i);
        if let Some(n) = found {
            sess.tabs.get_mut(&n).expect("found").flags |= WINLINK_VISITED;
            sess.last.push(n);
        }
    }
    sess.current = sess.tabs.contains_key(&new_cur).then_some(new_cur);

    if let Some(m) = marked_idx {
        needs::set_marked_winlink(core, s, m);
    }

    // The old winlinks go (their tabs' references with them).
    for (idx, wl) in old_wins {
        tab::unlink(core, wl.tab, s, idx);
    }
}

/// session_theme_changed: every pane of the session is told of a theme change.
pub fn theme_changed(core: &mut Core, s: Option<SessionId>) {
    let Some(sess) = s.and_then(|s| core.sessions.get(&s)) else {
        return;
    };
    let tabs: Vec<TabId> = sess.tabs.values().map(|wl| wl.tab).collect();
    for t in tabs {
        let panes = core
            .tabs
            .get(&t)
            .map(|w| w.panes.clone())
            .unwrap_or_default();
        for p in panes {
            if let Some(wp) = core.panes.get_mut(&p) {
                wp.flags |= super::pane::PANE_THEMECHANGED;
            }
        }
    }
}

/// session_update_history: every pane's history to the session's history-limit.
pub fn update_history(core: &mut Core, s: SessionId) {
    let limit = opts::session_number(core, Some(s), "history-limit").max(0) as u32;
    let Some(sess) = core.sessions.get(&s) else {
        return;
    };
    let tabs: Vec<TabId> = sess.tabs.values().map(|wl| wl.tab).collect();
    for t in tabs {
        let panes = core
            .tabs
            .get(&t)
            .map(|w| w.panes.clone())
            .unwrap_or_default();
        for p in panes {
            let Some(wp) = core.panes.get_mut(&p) else {
                continue;
            };
            let osize = wp.base.grid.hsize;
            wp.base.grid.hlimit = limit;
            needs::grid_collect_history(&mut wp.base.grid, true);
            if wp.base.grid.hsize != osize {
                log_debug(&format!(
                    "session_update_history: {p} {osize} -> {}",
                    wp.base.grid.hsize
                ));
            }
        }
    }
}
