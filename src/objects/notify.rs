//! Notifications (notify.c): a change is raised at once as the Notification event (tools
//! subscribed get it typed), then the hook of its name runs from the queue with the change's
//! target. Control mode's notifications are not ported (no caller); a hook is typed actions
//! (`@` options holding command text are scripting and are not run).

use super::{needs, session};
use crate::command::Found;
use crate::core::Core;
use crate::events::Event;
use crate::ids::*;
use crate::keys::bindings::Action;
use crate::options::{self, Place, Value};

/// The actions an option holds: a command option's, or each item of an array of them.
fn actions_of(v: &Value, out: &mut Vec<Action>) {
    match v {
        Value::Commands(c) => out.extend(c.iter().cloned()),
        Value::Array(items) => {
            for item in items.values() {
                actions_of(item, out);
            }
        }
        _ => {}
    }
}

/// notify_insert_hook's lookup: the hook in the target's session (or the global session
/// options), else its pane's, else its tab's.
fn hook_actions(core: &Core, name: &str, fs: &Found) -> Option<Vec<Action>> {
    if name.starts_with('@') {
        needs::log_debug(&format!("notify_insert_hook: hook {name} is text, not run"));
        return None;
    }
    let mut places = vec![fs.session.map_or(Place::GlobalSession, Place::Session)];
    if let Some(p) = fs.pane {
        places.push(Place::Pane(p));
    }
    if let Some(t) = fs.tab {
        places.push(Place::Tab(t));
    }
    for place in places {
        if let Some((_, item)) = options::get_item(core, place, name) {
            let mut actions = Vec::new();
            actions_of(&item.value, &mut actions);
            return Some(actions);
        }
    }
    needs::log_debug(&format!("notify_insert_hook: hook {name} not found"));
    None
}

/// The target a session gives (cmd_find_from_session): its current tab and that tab's
/// active pane.
pub fn found_from_session(core: &Core, s: SessionId) -> Found {
    let sess = core.sessions.get(&s);
    let idx = sess.and_then(|x| x.current);
    let tab = sess.and_then(|x| x.current_tab());
    let pane = tab.and_then(|t| core.tabs.get(&t)).and_then(|w| w.active);
    Found {
        session: Some(s),
        tab,
        tab_index: idx,
        pane,
        idx,
    }
}

/// cmd_find_from_winlink.
pub fn found_from_winlink(core: &Core, s: SessionId, idx: u32) -> Found {
    let tab = core
        .sessions
        .get(&s)
        .and_then(|x| x.winlink(idx))
        .map(|wl| wl.tab);
    let pane = tab.and_then(|t| core.tabs.get(&t)).and_then(|w| w.active);
    Found {
        session: Some(s),
        tab,
        tab_index: Some(idx),
        pane,
        idx: Some(idx),
    }
}

/// cmd_find_from_session_window: the session's winlink of the tab (its current one if it
/// has none).
pub fn found_from_session_tab(core: &Core, s: SessionId, t: TabId) -> Found {
    let idx = core
        .sessions
        .get(&s)
        .and_then(|x| super::winlink::find_by_tab(x, t))
        .or_else(|| core.sessions.get(&s).and_then(|x| x.current));
    let pane = core.tabs.get(&t).and_then(|w| w.active);
    Found {
        session: Some(s),
        tab: Some(t),
        tab_index: idx,
        pane,
        idx,
    }
}

/// notify_add: raise it, then queue its hook unless the command running asked for none.
fn add(
    core: &mut Core,
    name: &str,
    fs: Found,
    c: Option<ClientId>,
    s: Option<SessionId>,
    t: Option<TabId>,
    p: Option<PaneId>,
) {
    needs::session_set_changed(core);
    // A server taking over from another is not a change to report.
    if needs::handing_over(core) {
        return;
    }
    // Its name too: client-detached is told once the client has left the list.
    let text = c.and_then(|c| needs::client_name(core, c));
    core.raise(Event::Notification {
        name: name.to_string(),
        client: c,
        session: s,
        tab: t,
        pane: p,
        text,
    });

    if needs::running_without_hooks(core) {
        return;
    }
    needs::queue_hook(core, name, fs);
}

/// notify_callback's work, when the queue reaches a queued hook: its actions run after it
/// with the change's target (cmdq_insert_after). S5's queue calls this for what
/// [`needs::queue_hook`] queued.
pub fn run_hook(core: &mut Core, item: &crate::command::queue::Item, name: &str, fs: &Found) {
    let fs = if fs.session.is_some_and(|s| !session::alive(core, s)) {
        needs::found_from_nothing(core)
    } else {
        *fs
    };
    if let Some(actions) = hook_actions(core, name, &fs) {
        if !actions.is_empty() {
            crate::command::queue::Queue::insert_after(core, item, actions);
        }
    }
}

/// notify_hook: a command's own hook (after-...), run right after it with its target.
pub fn hook(core: &mut Core, item: &crate::command::queue::Item, name: &str) {
    if let Some(actions) = hook_actions(core, name, &item.target) {
        if !actions.is_empty() {
            crate::command::queue::Queue::insert_after(core, item, actions);
        }
    }
}

/// notify_client.
pub fn client(core: &mut Core, name: &str, c: ClientId) {
    let fs = needs::found_from_client(core, c);
    add(core, name, fs, Some(c), None, None, None);
}

/// notify_session: from the session if it is still alive, else from nothing.
pub fn session(core: &mut Core, name: &str, s: SessionId) {
    let fs = if session::alive(core, s) {
        found_from_session(core, s)
    } else {
        needs::found_from_nothing(core)
    };
    add(core, name, fs, None, Some(s), None, None);
}

/// notify_winlink.
pub fn winlink(core: &mut Core, name: &str, s: SessionId, idx: u32) {
    let fs = found_from_winlink(core, s, idx);
    let t = fs.tab;
    add(core, name, fs, None, Some(s), t, None);
}

/// notify_session_window.
pub fn session_tab(core: &mut Core, name: &str, s: SessionId, t: TabId) {
    let fs = found_from_session_tab(core, s, t);
    add(core, name, fs, None, Some(s), Some(t), None);
}

/// notify_window.
pub fn tab(core: &mut Core, name: &str, t: TabId) {
    let fs = needs::found_from_tab(core, t);
    add(core, name, fs, None, None, Some(t), None);
}

/// notify_pane.
pub fn pane(core: &mut Core, name: &str, p: PaneId) {
    let fs = needs::found_from_pane(core, p);
    add(core, name, fs, None, None, None, Some(p));
}

/// notify_paste_buffer: changed or deleted, the buffer's name as the text.
pub fn paste_buffer(core: &mut Core, pbname: &str, deleted: bool) {
    let name = if deleted {
        "paste-buffer-deleted"
    } else {
        "paste-buffer-changed"
    };
    // The C told no buffer name with it (its text is a client's), so neither does this.
    let _ = pbname;
    add(core, name, Found::default(), None, None, None, None);
}
