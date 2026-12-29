//! A client's keys (server_client_handle_key, server_client_key_callback): overlays and the
//! prompt first, then the key tables, the prefix, repeat and the any key, then the pane.

use super::client::{self, flags::*, KeyEvent, Theme};
use super::seams;
use crate::command::{queue::Item, CmdResult};
use crate::events::Event;
use crate::ids::*;
use crate::Core;
use ordos_platform::keys::*;
use std::time::{Duration, Instant};

/// A key or mouse event from a client (server_client_handle_key): taken now by a message,
/// an overlay or the prompt, else queued after what earlier keys queued. True when queued.
pub fn handle_key(core: &mut Core, c: ClientId, event: KeyEvent) -> bool {
    let Some(cl) = core.clients.get(&c) else {
        return false;
    };
    if cl.session.is_none() || cl.has(CLIENT_UNATTACHEDFLAGS) {
        return false;
    }
    let key = event.key;
    core.raise(Event::KeyRead {
        client: c,
        key: KeyCode(key),
    });
    // Theme reports work even with a popup open.
    if key == KEYC_REPORT_LIGHT_THEME {
        client::report_theme(core, c, Theme::Light);
        return false;
    }
    if key == KEYC_REPORT_DARK_THEME {
        client::report_theme(core, c, Theme::Dark);
        return false;
    }
    // A message, an overlay and the prompt take keys now: the queue may be blocked.
    let read_only = core
        .clients
        .get(&c)
        .is_some_and(|cl| cl.has(CLIENT_READONLY));
    if !read_only {
        if seams::status_message_active(core, c) {
            if seams::status_message_ignore_keys(core, c) {
                taken(core, c, key, "a message");
                return false;
            }
            seams::status_message_clear(core, c);
        }
        let overlay = core.clients.get_mut(&c).and_then(|cl| cl.overlay.take());
        if let Some(mut overlay) = overlay {
            taken(core, c, key, "a menu or popup");
            let result = overlay.key(core, c, &event);
            // Put it back unless it was replaced or cleared meanwhile.
            if let Some(cl) = core.clients.get_mut(&c) {
                if cl.overlay.is_none() {
                    cl.overlay = Some(overlay);
                }
            }
            match result {
                0 => return false,
                1 => {
                    client::clear_overlay(core, c);
                    return false;
                }
                _ => {}
            }
        }
        client::clear_overlay(core, c);
        if seams::status_prompt_active(core, c) {
            taken(core, c, key, "the command prompt");
            if seams::status_prompt_key(core, c, key) == 0 {
                return false;
            }
        }
    }
    core.server_keys(c).push_back(event);
    seams::queue_callback(core, Some(c), key_callback);
    true
}

fn taken(core: &mut Core, c: ClientId, key: u64, reason: &str) {
    core.raise(Event::KeyTaken {
        client: c,
        key: KeyCode(key),
        reason: reason.to_string(),
    });
}

/// A bracketed paste's start and end, and whether the key is inside one
/// (server_client_is_bracket_paste).
fn is_bracket_paste(core: &mut Core, c: ClientId, key: u64) -> bool {
    let Some(cl) = core.clients.get_mut(&c) else {
        return false;
    };
    if key & KEYC_MASK_KEY == KEYC_PASTE_START {
        cl.flags |= CLIENT_BRACKETPASTING;
        crate::log_debug!("{}: bracket paste on", cl.name);
        return false;
    }
    if key & KEYC_MASK_KEY == KEYC_PASTE_END {
        cl.flags &= !CLIENT_BRACKETPASTING;
        crate::log_debug!("{}: bracket paste off", cl.name);
        return false;
    }
    cl.has(CLIENT_BRACKETPASTING)
}

/// Whether keys come fast enough to be a paste (server_client_is_assume_paste).
fn is_assume_paste(core: &mut Core, c: ClientId) -> bool {
    let Some(cl) = core.clients.get(&c) else {
        return false;
    };
    // A window's paste is typed (Paste): its keys are always keys.
    if cl.has(CLIENT_BRACKETPASTING | CLIENT_CELLS) {
        return false;
    }
    let Some(s) = cl.session else { return false };
    let t = seams::session_option_number(core, s, "assume-paste-time");
    if t == 0 {
        return false;
    }
    let cl = core.clients.get_mut(&c).unwrap();
    let gap = cl
        .activity_time
        .saturating_duration_since(cl.last_activity_time);
    if gap < Duration::from_millis(t as u64) {
        if cl.has(CLIENT_ASSUMEPASTING) {
            return true;
        }
        cl.flags |= CLIENT_ASSUMEPASTING;
        crate::log_debug!("{}: assume paste on", cl.name);
        return false;
    }
    if cl.has(CLIENT_ASSUMEPASTING) {
        cl.flags &= !CLIENT_ASSUMEPASTING;
        crate::log_debug!("{}: assume paste off", cl.name);
    }
    false
}

/// How long a binding repeats for: repeat-time, or initial-repeat-time for its first
/// press (server_client_repeat_time).
fn repeat_time(core: &Core, c: ClientId, repeat: bool, key: u64) -> u32 {
    if !repeat {
        return 0;
    }
    let Some(cl) = core.clients.get(&c) else {
        return 0;
    };
    let Some(s) = cl.session else { return 0 };
    let mut r = seams::session_option_number(core, s, "repeat-time") as u32;
    if r == 0 {
        return 0;
    }
    if !cl.has(CLIENT_REPEAT) || key != cl.last_key {
        let initial = seams::session_option_number(core, s, "initial-repeat-time") as u32;
        if initial != 0 {
            r = initial;
        }
    }
    r
}

/// A binding in a table, by key (key_bindings_get): whether it repeats and its key.
fn binding(core: &Core, table: &str, key: u64) -> Option<(bool, u64)> {
    let b = core
        .bindings
        .tables
        .get(table)?
        .bindings
        .get(&KeyCode(key))?;
    Some((b.repeat, b.key.0))
}

/// The key's queued turn (server_client_key_callback).
pub fn key_callback(core: &mut Core, item: &mut Item) -> CmdResult {
    let Some(c) = item.client else {
        return CmdResult::Normal;
    };
    let Some(mut event) = core.server_keys(c).pop_front() else {
        return CmdResult::Normal;
    };
    let key = run_key(core, c, item, &mut event);
    // out:
    let s = core.clients.get(&c).and_then(|cl| cl.session);
    if s.is_some() && key != KEYC_FOCUS_OUT {
        client::update_latest(core, c);
    }
    CmdResult::Normal
}

/// The key's work; returns the key as it ended (KEYC_NONE after a paste).
fn run_key(core: &mut Core, c: ClientId, item: &mut Item, event: &mut KeyEvent) -> u64 {
    let mut key = event.key;
    let Some(cl) = core.clients.get_mut(&c) else {
        return key;
    };
    let Some(s) = cl.session else { return key };
    if cl.has(CLIENT_UNATTACHEDFLAGS) {
        return key;
    }
    // The activity timer.
    cl.last_activity_time = cl.activity_time;
    cl.activity_time = Instant::now();
    cl.activity_wall = std::time::SystemTime::now();
    let read_only = cl.has(CLIENT_READONLY);
    seams::session_update_activity(core, s, Some(std::time::SystemTime::now()));

    // Mouse keys.
    event.m.valid = false;
    if key == KEYC_MOUSE || key == KEYC_DOUBLECLICK {
        if read_only {
            return key;
        }
        key = super::mouse::check_mouse(core, c, event);
        if key == KEYC_UNKNOWN {
            return key;
        }
        event.m.valid = true;
        // A drag in progress: its callback, now the event is valid.
        if key & KEYC_MASK_KEY == KEYC_DRAGGING {
            if let Some(update) = core.clients.get(&c).and_then(|cl| cl.mouse.drag_update) {
                update(core, c, &event.m);
            }
            return key;
        }
        event.key = key;
    }
    item.event = Some(event.to_item_event());

    // The pane it is for.
    let is_mouse = is_mouse_key(key);
    let found = if is_mouse {
        seams::find_from_mouse(core, &event.m).unwrap_or_else(|| seams::find_from_client(core, c))
    } else {
        seams::find_from_client(core, c)
    };
    let wp = found.pane;

    if is_mouse && seams::session_option_number(core, s, "mouse") == 0 {
        return forward(core, c, wp, key, event);
    }
    if is_bracket_paste(core, c, key) {
        return paste(core, c, wp, event);
    }
    if !is_mouse
        && key != KEYC_FOCUS_IN
        && key != KEYC_FOCUS_OUT
        && key & KEYC_SENT == 0
        && is_assume_paste(core, c)
    {
        return paste(core, c, wp, event);
    }

    // The table: a mode's own when the client is in its default one.
    let client_table = core.clients.get(&c).map(|cl| cl.key_table.clone()).unwrap();
    let mut table = match wp.and_then(|wp| seams::pane_mode_key_table(core, wp)) {
        Some(t) if client::default_key_table(core, c) == client_table => {
            seams::key_table_create(core, &t);
            t
        }
        _ => client_table,
    };
    let mut first = table.clone();

    'table_changed: loop {
        // The prefix always takes precedence and switches to the prefix table.
        let prefix = seams::session_option_number(core, s, "prefix") as u64;
        let prefix2 = seams::session_option_number(core, s, "prefix2") as u64;
        let mask = KEYC_MASK_KEY | KEYC_MASK_MODIFIERS;
        let mut key0 = key & mask;
        if (key0 == prefix & mask || key0 == prefix2 & mask) && table != "prefix" {
            client::set_key_table(core, c, Some("prefix"));
            super::fns::status_client(core, c);
            return key;
        }
        let flags = core.clients.get(&c).map(|cl| cl.flags).unwrap_or(0);
        loop {
            match wp {
                None => crate::log_debug!("key table {table} (no pane)"),
                Some(p) => crate::log_debug!("key table {table} (pane %{})", p.0),
            }
            let repeating = core.clients.get(&c).is_some_and(|cl| cl.has(CLIENT_REPEAT));
            if repeating {
                crate::log_debug!("currently repeating");
            }
            let bd = binding(core, &table, key0);
            // prefix-timeout: past it, the prefix table reverts to root.
            let prefix_delay = seams::global_option_number(core, "prefix-timeout") as u64;
            let diff = core
                .clients
                .get(&c)
                .map(|cl| {
                    cl.activity_time
                        .saturating_duration_since(cl.key_table_time)
                })
                .unwrap_or_default()
                .as_millis() as u64;
            if prefix_delay > 0 && table == "prefix" && diff > prefix_delay {
                if bd.is_some_and(|(r, _)| r) && repeating {
                    crate::log_debug!("prefix timeout ignored, repeat is active");
                } else {
                    crate::log_debug!("prefix timeout exceeded");
                    client::set_key_table(core, c, None);
                    table = core.clients.get(&c).unwrap().key_table.clone();
                    first = table.clone();
                    super::fns::status_client(core, c);
                    continue 'table_changed;
                }
            }
            if let Some((repeat, bd_key)) = bd {
                // Repeating but this binding doesn't: try again in the root table.
                if repeating && !repeat {
                    crate::log_debug!("found in key table {table} (not repeating)");
                    client::set_key_table(core, c, None);
                    table = core.clients.get(&c).unwrap().key_table.clone();
                    first = table.clone();
                    if let Some(cl) = core.clients.get_mut(&c) {
                        cl.flags &= !CLIENT_REPEAT;
                    }
                    super::fns::status_client(core, c);
                    continue 'table_changed;
                }
                crate::log_debug!("found in key table {table}");
                let r = repeat_time(core, c, repeat, bd_key);
                if r != 0 {
                    if let Some(cl) = core.clients.get_mut(&c) {
                        cl.flags |= CLIENT_REPEAT;
                        cl.last_key = bd_key;
                    }
                    let id = client::timer::id(client::timer::REPEAT, c.0);
                    core.reactor.cancel_timer(id);
                    core.reactor.timer(id, Duration::from_millis(r as u64));
                } else {
                    if let Some(cl) = core.clients.get_mut(&c) {
                        cl.flags &= !CLIENT_REPEAT;
                    }
                    client::set_key_table(core, c, None);
                }
                super::fns::status_client(core, c);
                taken(core, c, key, "a key binding");
                seams::key_bindings_dispatch(core, &table, KeyCode(key0), item, c, &found);
                return key;
            }
            // No match: try the any key.
            if key0 != KEYC_ANY {
                key0 = KEYC_ANY;
                continue;
            }
            break;
        }
        // Movement keys are only on when a program asks, so they never leave the prefix
        // table.
        if (KEYC_MOUSEMOVE_PANE..=KEYC_MOUSEMOVE_BORDER).contains(&key)
            && !matches!(
                key,
                KEYC_MOUSEMOVE_SCROLLBAR_UP
                    | KEYC_MOUSEMOVE_SCROLLBAR_SLIDER
                    | KEYC_MOUSEMOVE_SCROLLBAR_DOWN
            )
        {
            return forward(core, c, wp, key, event);
        }
        // Not in this table: back to the root table and try again, if not there or
        // repeating.
        crate::log_debug!("not found in key table {table}");
        let repeating = core.clients.get(&c).is_some_and(|cl| cl.has(CLIENT_REPEAT));
        if !is_default(core, c, &table) || repeating {
            crate::log_debug!("trying in root table");
            client::set_key_table(core, c, None);
            table = core.clients.get(&c).unwrap().key_table.clone();
            if repeating {
                first = table.clone();
            }
            if let Some(cl) = core.clients.get_mut(&c) {
                cl.flags &= !CLIENT_REPEAT;
            }
            super::fns::status_client(core, c);
            continue 'table_changed;
        }
        // Not in the root table either: a key that began in another table isn't the
        // pane's.
        if first != table && flags & CLIENT_REPEAT == 0 {
            client::set_key_table(core, c, None);
            super::fns::status_client(core, c);
            return key;
        }
        return forward(core, c, wp, key, event);
    }
}

fn is_default(core: &Core, c: ClientId, table: &str) -> bool {
    client::default_key_table(core, c) == table
}

/// KEYC_IS_MOUSE.
pub fn is_mouse_key(key: u64) -> bool {
    let k = key & KEYC_MASK_KEY;
    (KEYC_MOUSE..KEYC_BSPACE).contains(&k)
}

/// The key goes to the pane (forward_key).
fn forward(core: &mut Core, c: ClientId, wp: Option<PaneId>, key: u64, event: &KeyEvent) -> u64 {
    if core
        .clients
        .get(&c)
        .is_some_and(|cl| cl.has(CLIENT_READONLY))
    {
        return key;
    }
    if let Some(wp) = wp {
        seams::window_pane_key(core, wp, c, key, &event.m);
    }
    key
}

/// A paste's bytes go to the pane whole (paste_key).
fn paste(core: &mut Core, c: ClientId, wp: Option<PaneId>, event: &KeyEvent) -> u64 {
    if core
        .clients
        .get(&c)
        .is_some_and(|cl| cl.has(CLIENT_READONLY))
    {
        return event.key;
    }
    if let Some(wp) = wp {
        if !event.buf.is_empty() {
            seams::window_pane_paste(core, wp, event.key, &event.buf);
        }
    }
    KEYC_NONE
}

impl Core {
    /// The events a client's queued key callbacks take, in order.
    pub(crate) fn server_keys(&mut self, c: ClientId) -> &mut std::collections::VecDeque<KeyEvent> {
        self.server.key_events.entry(c).or_default()
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn mouse_keys_are_between_mouse_and_backspace() {
        assert!(is_mouse_key(KEYC_MOUSE));
        assert!(is_mouse_key(KEYC_MOUSEDOWN1_PANE | KEYC_CTRL));
        assert!(is_mouse_key(KEYC_TRIPLECLICK11_BORDER));
        assert!(!is_mouse_key(KEYC_BSPACE));
        assert!(!is_mouse_key(b'a' as u64));
    }
}
