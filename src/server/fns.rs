//! server-fn.c: marking clients for redraw, locking, killing and closing panes, tabs and
//! sessions, linking tabs, and what a pane's program's end does to it.

use super::client::flags::*;
use super::seams;
use crate::ids::*;
use crate::objects::pane::*;
use crate::objects::session::{SESSION_CLOSING, WINLINK_ALERTFLAGS};
use crate::Core;
use ordos_platform::process::ExitStatus;

pub fn redraw_client(core: &mut Core, c: ClientId) {
    if let Some(cl) = core.clients.get_mut(&c) {
        cl.flags |= CLIENT_ALLREDRAWFLAGS;
    }
}

pub fn status_client(core: &mut Core, c: ClientId) {
    if let Some(cl) = core.clients.get_mut(&c) {
        cl.flags |= CLIENT_REDRAWSTATUS;
    }
}

fn clients_on(core: &Core, s: SessionId) -> Vec<ClientId> {
    core.clients
        .iter()
        .filter(|(_, c)| c.session == Some(s))
        .map(|(id, _)| *id)
        .collect()
}

pub fn redraw_session(core: &mut Core, s: SessionId) {
    for c in clients_on(core, s) {
        redraw_client(core, c);
    }
}

/// The sessions of a session's group, or itself (session_group_contains).
fn group_of(core: &Core, s: SessionId) -> Vec<SessionId> {
    core.objects
        .groups
        .values()
        .find(|g| g.contains(&s))
        .cloned()
        .unwrap_or_else(|| vec![s])
}

pub fn redraw_session_group(core: &mut Core, s: SessionId) {
    for s in group_of(core, s) {
        redraw_session(core, s);
    }
}

pub fn status_session(core: &mut Core, s: SessionId) {
    for c in clients_on(core, s) {
        status_client(core, c);
    }
}

pub fn status_session_group(core: &mut Core, s: SessionId) {
    for s in group_of(core, s) {
        status_session(core, s);
    }
}

/// Clients whose current tab is `w`.
fn clients_showing(core: &Core, w: TabId) -> Vec<ClientId> {
    core.clients
        .iter()
        .filter(|(_, c)| {
            c.session
                .and_then(|s| core.session(s))
                .is_some_and(|s| s.current_tab() == Some(w))
        })
        .map(|(id, _)| *id)
        .collect()
}

pub fn redraw_window(core: &mut Core, w: TabId) {
    for c in clients_showing(core, w) {
        redraw_client(core, c);
    }
}

pub fn redraw_window_borders(core: &mut Core, w: TabId) {
    for c in clients_showing(core, w) {
        if let Some(cl) = core.clients.get_mut(&c) {
            cl.flags |= CLIENT_REDRAWBORDERS;
        }
    }
}

/// The status line of every client whose session has the tab, current or not
/// (server_status_window).
pub fn status_window(core: &mut Core, w: TabId) {
    let sessions: Vec<SessionId> = core
        .sessions
        .values()
        .filter(|s| s.tabs.values().any(|wl| wl.tab == w))
        .map(|s| s.id)
        .collect();
    for s in sessions {
        status_session(core, s);
    }
}

pub fn lock(core: &mut Core) {
    let cs: Vec<ClientId> = core
        .clients
        .iter()
        .filter(|(_, c)| c.session.is_some())
        .map(|(id, _)| *id)
        .collect();
    for c in cs {
        lock_client(core, c);
    }
}

pub fn lock_session(core: &mut Core, s: SessionId) {
    for c in clients_on(core, s) {
        lock_client(core, c);
    }
}

/// Locks a client: its terminal cleared and its lock-command run (server_lock_client).
pub fn lock_client(core: &mut Core, c: ClientId) {
    let Some(cl) = core.clients.get(&c) else {
        return;
    };
    if cl.has(CLIENT_CONTROL | CLIENT_SUSPENDED) {
        return;
    }
    let Some(s) = cl.session else { return };
    let cmd = seams::session_option_string(core, s, "lock-command");
    if cmd.is_empty() || cmd.len() + 1 > super::proto::MAX_IMSGSIZE - super::proto::HEADER {
        return;
    }
    seams::tty_lock_screen(core, c);
    if let Some(cl) = core.clients.get_mut(&c) {
        cl.flags |= CLIENT_SUSPENDED;
        cl.send(super::proto::MSG_LOCK, &super::proto::to_c_string(&cmd));
    }
}

/// Kills a pane, and its tab with it if it was the last (server_kill_pane).
pub fn kill_pane(core: &mut Core, wp: PaneId) {
    let Some(w) = core.pane(wp).map(|p| p.tab) else {
        return;
    };
    let count = core.tab(w).map(|t| t.panes.len()).unwrap_or(0);
    if count == 1 {
        kill_window(core, w, true);
        seams::recalculate_sizes(core);
    } else {
        unzoom_window(core, w);
        super::client::remove_pane(core, wp);
        seams::layout_close_pane(core, wp);
        seams::window_remove_pane(core, w, wp);
        redraw_window(core, w);
    }
}

/// Kills a tab in every session that has it (server_kill_window).
pub fn kill_window(core: &mut Core, w: TabId, renumber: bool) {
    let sessions: Vec<SessionId> = core.sessions.keys().copied().collect();
    for s in sessions {
        if !core
            .session(s)
            .is_some_and(|ss| ss.tabs.values().any(|wl| wl.tab == w))
        {
            continue;
        }
        unzoom_window(core, w);
        loop {
            let idx = core
                .session(s)
                .and_then(|ss| ss.tabs.iter().find(|(_, wl)| wl.tab == w).map(|(i, _)| *i));
            let Some(idx) = idx else { break };
            if seams::session_detach(core, s, idx) {
                destroy_session_group(core, s);
                break;
            }
            redraw_session_group(core, s);
        }
        if renumber && core.session(s).is_some() {
            renumber_session(core, s);
        }
    }
    seams::recalculate_sizes(core);
}

/// Asks a pane's programs to close; the pane goes when they have exited, whatever
/// remain-on-exit says (server_close_pane).
pub fn close_pane(core: &mut Core, wp: PaneId) {
    let Some(p) = core.panes.get_mut(&wp) else {
        return;
    };
    if p.flags & PANE_CLOSING != 0 {
        return;
    }
    if cfg!(windows) && p.flags & PANE_EXITED == 0 {
        if let Some(pty) = p.pty.as_mut() {
            pty.close();
            p.flags |= PANE_CLOSING;
            return;
        }
    }
    kill_pane(core, wp);
}

/// Closes every pane of a tab (server_close_window).
pub fn close_window(core: &mut Core, w: TabId) {
    seams::window_add_ref(core, w);
    let panes = core.tab(w).map(|t| t.panes.clone()).unwrap_or_default();
    for wp in panes {
        if core.pane(wp).is_some() {
            close_pane(core, wp);
        }
    }
    seams::window_remove_ref(core, w);
}

/// Closes a session's tabs; it ends with its last, with no keep-alive tab. A tab linked to
/// another session is only unlinked; in a group the session ends as kill-session ends it
/// (server_close_session).
pub fn close_session(core: &mut Core, s: SessionId) {
    if group_of(core, s).len() > 1 {
        destroy_session(core, s);
        seams::session_destroy(core, s, true, "server_close_session");
        return;
    }
    seams::session_add_ref(core, s);
    if let Some(ss) = core.sessions.get_mut(&s) {
        ss.flags |= SESSION_CLOSING;
    }
    let links: Vec<(u32, TabId)> = core
        .session(s)
        .map(|ss| ss.tabs.iter().map(|(i, wl)| (*i, wl.tab)).collect())
        .unwrap_or_default();
    for (idx, w) in links {
        if core.session(s).and_then(|ss| ss.winlink(idx)).is_none() {
            continue;
        }
        if seams::session_is_linked(core, s, w) {
            unlink_window(core, s, idx);
        } else {
            close_window(core, w);
        }
    }
    seams::session_remove_ref(core, s);
}

/// Renumbers a session's tabs if renumber-tabs says (server_renumber_session).
pub fn renumber_session(core: &mut Core, s: SessionId) {
    if seams::session_option_number(core, s, "renumber-tabs") == 0 {
        return;
    }
    for s in group_of(core, s) {
        seams::session_renumber_windows(core, s);
    }
}

pub fn renumber_all(core: &mut Core) {
    let sessions: Vec<SessionId> = core.sessions.keys().copied().collect();
    for s in sessions {
        renumber_session(core, s);
    }
}

/// Links a session's tab into another session at an index, -1 for the next free
/// (server_link_window).
pub fn link_window(
    core: &mut Core,
    src: SessionId,
    src_idx: u32,
    dst: SessionId,
    dst_idx: i32,
    kill: bool,
    mut select: bool,
) -> Result<(), String> {
    let sg = group_of(core, src);
    if src != dst && sg.len() > 1 && sg.contains(&dst) {
        return Err("sessions are grouped".into());
    }
    let Some(w) = core
        .session(src)
        .and_then(|s| s.winlink(src_idx))
        .map(|wl| wl.tab)
    else {
        return Err("no tab".into());
    };
    if dst_idx != -1 {
        let existing = core
            .session(dst)
            .and_then(|s| s.winlink(dst_idx as u32))
            .map(|wl| wl.tab);
        if let Some(existing) = existing {
            if existing == w {
                return Err(format!("same index: {dst_idx}"));
            }
            if kill {
                // Not session_detach, which would destroy the session if this empties it.
                seams::notify_session_window(core, "tab-unlinked", dst, existing);
                let was_current = core.session(dst).and_then(|s| s.current) == Some(dst_idx as u32);
                if let Some(ds) = core.sessions.get_mut(&dst) {
                    if let Some(wl) = ds.winlink_mut(dst_idx as u32) {
                        wl.flags &= !WINLINK_ALERTFLAGS;
                    }
                    ds.last.retain(|i| *i != dst_idx as u32);
                }
                seams::winlink_remove(core, dst, dst_idx as u32);
                if was_current {
                    select = true;
                    if let Some(ds) = core.sessions.get_mut(&dst) {
                        ds.current = None;
                    }
                }
            }
        }
    }
    let idx = if dst_idx == -1 {
        -1 - seams::session_option_number(core, dst, "base-index") as i32
    } else {
        dst_idx
    };
    let new_idx = seams::session_attach(core, dst, w, idx)?;
    if let Some(m) = core.server.marked.as_mut() {
        if m.session == src && m.index == src_idx {
            m.session = dst;
            m.index = new_idx;
        }
    }
    if select {
        seams::session_select(core, dst, new_idx);
    }
    redraw_session_group(core, dst);
    Ok(())
}

/// Unlinks a tab from a session, which may end it (server_unlink_window).
pub fn unlink_window(core: &mut Core, s: SessionId, idx: u32) {
    if seams::session_detach(core, s, idx) {
        destroy_session_group(core, s);
    } else {
        redraw_session_group(core, s);
    }
}

/// The row for a dead pane's message: below the last row with anything on it; the
/// screen's height when it is full (server_dead_line).
pub fn dead_line(lengths: &[u32]) -> u32 {
    let mut y = lengths.len() as u32;
    while y > 0 && lengths[y as usize - 1] == 0 {
        y -= 1;
    }
    y
}

/// The line below remain-on-exit's when an exit 75 isn't relaunched.
const RELAUNCH_REFUSED: &str =
    "It asked to be relaunched (exit 75) but drew nothing, so it wasn't.";

/// An exit 75 asking to be relaunched starts the program again at once, keeping its
/// screen until it draws (TMUX-193); not one that drew nothing, nor a pane in no session
/// (server_relaunch_pane). True if it was started.
fn relaunch_pane(core: &mut Core, wp: PaneId) -> bool {
    let Some(p) = core.pane(wp) else { return false };
    if p.flags & PANE_DREW == 0 {
        return false;
    }
    let Some(&(s, idx)) = core.tab(p.tab).and_then(|t| t.winlinks.first()) else {
        return false;
    };
    let pane = format!("%{}", wp.0);
    let program = if p.words.len() > 1 {
        p.words[0].clone()
    } else {
        p.shell.clone().unwrap_or_default()
    };
    super::log::event(
        "pane relaunched",
        &[
            ("pane", Some(&pane)),
            ("program", Some(&program)),
            ("status", Some("75")),
        ],
    );
    if let Err(cause) = seams::spawn_relaunch(core, s, idx, wp) {
        crate::log_debug!("server_relaunch_pane: %{}: {cause}", wp.0);
    }
    true
}

/// A pane's program has ended: with remain-on-exit it stays, dead, saying so; else it
/// goes (server_destroy_pane).
pub fn destroy_pane(core: &mut Core, wp: PaneId, notify: bool) {
    let Some(p) = core.pane(wp) else { return };
    let w = p.tab;
    // What it wrote before exiting may not have been parsed yet.
    if (seams::new_window_draw_waiting(core, wp) || seams::window_pane_asks_relaunch(core, wp))
        && p.has_terminal()
    {
        seams::input_parse_pane(core, wp);
    }
    let p = core.pane(wp).unwrap();
    // A pane asked to close goes whatever remain-on-exit says.
    let remain = if p.flags & PANE_CLOSING != 0 {
        0
    } else {
        seams::pane_option_number(core, wp, "remain-on-exit")
    };
    // A pane that stays keeps a new-window -W waiting until its dead message is drawn.
    if remain == 0 {
        seams::new_window_draw_end(core, wp, "exited before drawing");
    }
    if let Some(p) = core.panes.get_mut(&wp) {
        if let Some(mut pty) = p.pty.take() {
            pty.close();
        }
    }
    // Its program's spare-space request ends with it (ATT-37).
    core.raise(crate::events::Event::PaneReset(wp));
    let p = core.pane(wp).unwrap();
    if remain != 0 && p.flags & PANE_STATUSREADY == 0 {
        return;
    }
    let stays = match remain {
        0 => false,
        2 => {
            if p.status == ExitStatus::Exited(0) {
                seams::new_window_draw_end(core, wp, "exited before drawing");
                false
            } else {
                true
            }
        }
        _ => true,
    };
    if stays {
        if core.pane(wp).unwrap().flags & PANE_STATUSDRAWN != 0 {
            return;
        }
        let mut refused = false;
        if seams::window_pane_asks_relaunch(core, wp) {
            if relaunch_pane(core, wp) {
                return;
            }
            refused = true;
        }
        if let Some(p) = core.panes.get_mut(&wp) {
            p.flags |= PANE_STATUSDRAWN;
            p.dead_time = Some(std::time::SystemTime::now());
        }
        if notify {
            seams::notify_pane(core, "pane-died", wp);
        }
        let format = seams::pane_option_string(core, wp, "remain-on-exit-format");
        if !format.is_empty() {
            // A program that ended without drawing shows that.
            seams::window_pane_release(core, wp);
            let text = seams::format_single_pane(core, wp, &format);
            let extra = refused.then_some(RELAUNCH_REFUSED);
            seams::draw_dead_message(core, wp, &text, extra);
        }
        seams::pane_cursor_off(core, wp);
        if let Some(p) = core.panes.get_mut(&wp) {
            p.flags |= PANE_REDRAW;
        }
        // An empty remain-on-exit-format may leave nothing drawn.
        seams::new_window_draw_check(core, wp);
        seams::new_window_draw_end(core, wp, "exited before drawing");
        return;
    }
    if notify {
        seams::notify_pane(core, "pane-exited", wp);
    }
    unzoom_window(core, w);
    super::client::remove_pane(core, wp);
    seams::layout_close_pane(core, wp);
    seams::window_remove_pane(core, w, wp);
    if core.tab(w).is_none_or(|t| t.panes.is_empty()) {
        kill_window(core, w, true);
    } else {
        redraw_window(core, w);
    }
}

fn destroy_session_group(core: &mut Core, s: SessionId) {
    for s in group_of(core, s) {
        destroy_session(core, s);
        seams::session_destroy(core, s, true, "server_destroy_session_group");
    }
}

/// Another session for a client whose session ends, as detach-on-destroy says; clients
/// with none exit (server_destroy_session).
pub fn destroy_session(core: &mut Core, s: SessionId) {
    let detach = seams::session_option_number(core, s, "detach-on-destroy");
    let newest = |core: &Core, detached_only: bool| -> Option<SessionId> {
        core.sessions
            .values()
            .filter(|l| l.id != s && (!detached_only || l.attached == 0))
            .fold(None::<&crate::objects::Session>, |best, l| match best {
                Some(b) if l.activity <= b.activity => Some(b),
                _ => Some(l),
            })
            .map(|l| l.id)
    };
    let s_new = match detach {
        0 => newest(core, false),
        2 => newest(core, true),
        3 => seams::session_previous_session(core, s),
        4 => seams::session_next_session(core, s),
        _ => None,
    };
    // A session in case a client needs one anyway.
    let cs_new = if s_new.is_none() && (detach == 1 || detach == 2) {
        newest(core, false)
    } else {
        None
    };
    for c in clients_on(core, s) {
        let Some(cl) = core.clients.get_mut(&c) else {
            continue;
        };
        let mut use_s = s_new;
        if use_s.is_none() && cl.has(CLIENT_NO_DETACH_ON_DESTROY) {
            use_s = cs_new;
        }
        cl.session = None;
        cl.last_session = None;
        super::client::set_session(core, c, use_s);
        if use_s.is_none() {
            if let Some(cl) = core.clients.get_mut(&c) {
                cl.flags |= CLIENT_EXIT;
            }
        }
    }
    seams::recalculate_sizes(core);
}

/// Sessions no longer attached go, as destroy-unattached says (server_check_unattached).
pub fn check_unattached(core: &mut Core) {
    let sessions: Vec<SessionId> = core.sessions.keys().copied().collect();
    for s in sessions {
        let Some(ss) = core.session(s) else { continue };
        if ss.attached != 0 {
            continue;
        }
        let n = group_of(core, s).len();
        let grouped = core.objects.groups.values().any(|g| g.contains(&s));
        let go = match seams::session_option_number(core, s, "destroy-unattached") {
            1 => true,
            // keep-last
            2 => grouped && n > 1,
            // keep-group
            3 => !(grouped && n == 1),
            _ => false,
        };
        if go {
            seams::session_destroy(core, s, true, "server_check_unattached");
        }
    }
}

/// A zoomed tab unzoomed and redrawn (server_unzoom_window).
pub fn unzoom_window(core: &mut Core, w: TabId) {
    if seams::window_unzoom(core, w, true) {
        redraw_window(core, w);
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn the_dead_line_is_below_the_last_written_row() {
        assert_eq!(dead_line(&[3, 0, 5, 0, 0]), 3);
        assert_eq!(dead_line(&[0, 0, 0]), 0);
        assert_eq!(dead_line(&[1, 1, 1]), 3);
    }
}
