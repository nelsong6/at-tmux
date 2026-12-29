//! Winlinks (window.c's winlink_*): a tab in a session at an index. They are kept in the
//! session's map by index and named by (session, index); a tab lists the winlinks showing it.

use super::session::{Session, Winlink, WINLINK_ALERTFLAGS, WINLINK_VISITED};
use super::tab;
use crate::core::Core;
use crate::ids::*;

/// winlink_find_by_window: the first winlink (by index) showing the tab.
pub fn find_by_tab(sess: &Session, t: TabId) -> Option<u32> {
    sess.tabs
        .iter()
        .find(|(_, wl)| wl.tab == t)
        .map(|(i, _)| *i)
}

/// winlink_next_index: the first free index from `idx` on, wrapping at i32::MAX to 0.
fn next_index(sess: &Session, idx: u32) -> Option<u32> {
    let mut i = idx;
    loop {
        if !sess.tabs.contains_key(&i) {
            return Some(i);
        }
        i = if i == i32::MAX as u32 { 0 } else { i + 1 };
        if i == idx {
            return None;
        }
    }
}

/// The index winlink_add would take: a free `idx`, or for a negative one the first free from
/// -idx-1. None when it is taken (or nothing is free).
pub fn free_index(sess: &Session, idx: i32) -> Option<u32> {
    if idx < 0 {
        next_index(sess, (-(idx as i64) - 1) as u32)
    } else if sess.tabs.contains_key(&(idx as u32)) {
        None
    } else {
        Some(idx as u32)
    }
}

/// winlink_count.
pub fn count(sess: &Session) -> u32 {
    sess.tabs.len() as u32
}

/// winlink_add with winlink_set_window: the tab linked into the session at `idx` (see
/// [`free_index`]). None if the index can't be had.
pub fn add(core: &mut Core, s: SessionId, idx: i32, t: TabId) -> Option<u32> {
    let sess = core.sessions.get_mut(&s)?;
    let i = free_index(sess, idx)?;
    sess.tabs.insert(i, Winlink { tab: t, flags: 0 });
    tab::link(core, t, s, i);
    Some(i)
}

/// winlink_set_window on an existing winlink: it shows another tab.
pub fn set_tab(core: &mut Core, s: SessionId, idx: u32, t: TabId) {
    let Some(old) = core.sessions.get_mut(&s).and_then(|x| x.tabs.get_mut(&idx)) else {
        return;
    };
    let was = old.tab;
    old.tab = t;
    tab::unlink(core, was, s, idx);
    tab::link(core, t, s, idx);
}

/// winlink_remove: out of its session, its tab's reference with it.
pub fn remove(core: &mut Core, s: SessionId, idx: u32) {
    let Some(wl) = core.sessions.get_mut(&s).and_then(|x| x.tabs.remove(&idx)) else {
        return;
    };
    if let Some(sess) = core.sessions.get_mut(&s) {
        sess.last.retain(|&i| i != idx);
    }
    tab::unlink(core, wl.tab, s, idx);
}

/// winlink_next: the next index in the session.
pub fn next_index_of(sess: &Session, idx: u32) -> Option<u32> {
    sess.tabs.range(idx + 1..).next().map(|(i, _)| *i)
}

/// winlink_previous.
pub fn previous_index_of(sess: &Session, idx: u32) -> Option<u32> {
    sess.tabs.range(..idx).next_back().map(|(i, _)| *i)
}

/// winlink_next_by_number: n on, wrapping.
pub fn next_by_number(sess: &Session, mut idx: u32, n: u32) -> u32 {
    for _ in 0..n {
        idx = next_index_of(sess, idx)
            .or_else(|| sess.tabs.keys().next().copied())
            .unwrap_or(idx);
    }
    idx
}

/// winlink_previous_by_number.
pub fn previous_by_number(sess: &Session, mut idx: u32, n: u32) -> u32 {
    for _ in 0..n {
        idx = previous_index_of(sess, idx)
            .or_else(|| sess.tabs.keys().next_back().copied())
            .unwrap_or(idx);
    }
    idx
}

/// winlink_stack_push: to the front of the session's last stack.
pub fn stack_push(core: &mut Core, s: SessionId, idx: u32) {
    stack_remove(core, s, idx);
    let Some(sess) = core.sessions.get_mut(&s) else {
        return;
    };
    let Some(wl) = sess.tabs.get_mut(&idx) else {
        return;
    };
    wl.flags |= WINLINK_VISITED;
    sess.last.insert(0, idx);
}

/// winlink_stack_remove.
pub fn stack_remove(core: &mut Core, s: SessionId, idx: u32) {
    let Some(sess) = core.sessions.get_mut(&s) else {
        return;
    };
    let Some(wl) = sess.tabs.get_mut(&idx) else {
        return;
    };
    if wl.flags & WINLINK_VISITED != 0 {
        wl.flags &= !WINLINK_VISITED;
        sess.last.retain(|&i| i != idx);
    }
}

/// winlink_clear_flags: the tab's alerts are seen, in every session showing it.
pub fn clear_flags(core: &mut Core, s: SessionId, idx: u32) {
    let Some(t) = core
        .sessions
        .get(&s)
        .and_then(|x| x.tabs.get(&idx))
        .map(|wl| wl.tab)
    else {
        return;
    };
    let Some(w) = core.tabs.get_mut(&t) else {
        return;
    };
    w.flags &= !tab::TAB_ALERTFLAGS;
    let links = w.winlinks.clone();
    for (ls, li) in links {
        let changed = match core.sessions.get_mut(&ls).and_then(|x| x.tabs.get_mut(&li)) {
            Some(wl) if wl.flags & WINLINK_ALERTFLAGS != 0 => {
                wl.flags &= !WINLINK_ALERTFLAGS;
                true
            }
            _ => false,
        };
        if changed {
            super::needs::server_status_session(core, ls);
        }
    }
}

/// winlink_shuffle_up: make room at `idx` (or after it) by moving the run of tabs from there
/// up one. The index made free, or None.
pub fn shuffle_up(core: &mut Core, s: SessionId, idx: Option<u32>, before: bool) -> Option<u32> {
    let idx = idx?;
    let at = if before { idx } else { idx + 1 };
    let sess = core.sessions.get(&s)?;
    let mut last = at;
    while last < i32::MAX as u32 && sess.tabs.contains_key(&last) {
        last += 1;
    }
    if last == i32::MAX as u32 {
        return None;
    }
    // Move everything from last - 1 down to `at` up one.
    while last > at {
        let from = last - 1;
        let sess = core.sessions.get_mut(&s)?;
        let wl = sess.tabs.remove(&from)?;
        let t = wl.tab;
        sess.tabs.insert(last, wl);
        for i in sess.last.iter_mut() {
            if *i == from {
                *i = last;
            }
        }
        if sess.current == Some(from) {
            sess.current = Some(last);
        }
        tab::relink(core, t, s, from, last);
        // The marked pane's winlink moves with it, as its pointer did.
        if super::needs::marked_winlink(core) == Some((s, from)) {
            super::needs::set_marked_winlink(core, s, last);
        }
        last -= 1;
    }
    Some(at)
}
