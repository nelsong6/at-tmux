//! What happens to every client and pane each pass (server_client_loop): tab resizes,
//! clients exiting, modes updated, redraws, the cursor and modes put back, pane resizes
//! reaching their programs, the backends flushed.

use super::client::{self, flags::*, ExitType};
use super::proto::*;
use super::seams;
use crate::ids::*;
use crate::objects::pane::*;
use crate::objects::tab::TAB_RESIZE;
use crate::Core;
use std::time::Duration;

/// Each pass's client work (server_client_loop).
pub fn client_loop(core: &mut Core) {
    // Tab resizes, before redrawing.
    let tabs: Vec<TabId> = core.tabs.keys().copied().collect();
    for &w in &tabs {
        check_window_resize(core, w);
    }
    // Modes hear that pane styles may have changed.
    let panes: Vec<PaneId> = core.panes.keys().copied().collect();
    for &wp in &panes {
        if core
            .pane(wp)
            .is_some_and(|p| p.flags & PANE_STYLECHANGED != 0)
        {
            seams::mode_style_changed(core, wp);
        }
    }
    // The clients.
    let clients: Vec<ClientId> = core.clients.keys().copied().collect();
    for &c in &clients {
        check_exit(core, c);
        let has_tab = core
            .clients
            .get(&c)
            .and_then(|cl| cl.session)
            .and_then(|s| core.session(s))
            .is_some_and(|s| s.current_tab().is_some());
        if has_tab {
            check_modes(core, c);
            check_redraw(core, c);
            reset_state(core, c);
        }
    }
    // Clients have redrawn what they show, so the panes' flags clear.
    for &wp in &panes {
        let Some(p) = core.pane(wp) else { continue };
        if p.has_terminal() {
            check_pane_resize(core, wp);
            seams::check_pane_buffer(core, wp);
        }
        if let Some(p) = core.panes.get_mut(&wp) {
            p.flags &= !(PANE_REDRAW | PANE_REDRAWSCROLLBAR);
        }
    }
    for &w in &tabs {
        if core.tab(w).is_some() {
            seams::check_window_name(core, w);
        }
    }
    // Theme updates.
    let panes: Vec<PaneId> = core.panes.keys().copied().collect();
    for wp in panes {
        seams::window_pane_send_theme_update(core, wp);
    }
    // Each client drawn through a backend gets what was drawn for it, whole.
    for c in core.clients.keys().copied().collect::<Vec<_>>() {
        if core.clients.get(&c).is_some_and(|cl| !cl.has(CLIENT_DEAD)) {
            crate::tty::draw(core, c, |b, dt| b.flush(dt));
        }
    }
    seams::raise_drawn(core);
}

/// A tab marked for resizing is resized while a session shows it (server_client_check_window_resize).
fn check_window_resize(core: &mut Core, w: TabId) {
    let Some(t) = core.tab(w) else { return };
    if t.flags & TAB_RESIZE == 0 {
        return;
    }
    let shown = t.winlinks.iter().any(|(s, idx)| {
        core.session(*s)
            .is_some_and(|s| s.attached != 0 && s.current == Some(*idx))
    });
    if !shown {
        return;
    }
    crate::log_debug!(
        "server_client_check_window_resize: resizing window @{}",
        w.0
    );
    let (sx, sy, xp, yp) = (t.new_sx, t.new_sy, t.new_xpixel, t.new_ypixel);
    seams::resize_window(core, w, sx, sy, xp, yp);
}

/// A pane's resize timer expired (server_client_resize_timer).
pub fn resize_timer(core: &mut Core, wp: PaneId) {
    crate::log_debug!("server_client_resize_timer: %{} resize timer expired", wp.0);
    core.server.resize_pending.remove(&wp);
}

/// Queued resizes reach the program, at most every 250 ms: one applied; several to a new
/// size, the last; several back to where they began, the one before last and the last
/// next time, so the program redraws (server_client_check_pane_resize).
fn check_pane_resize(core: &mut Core, wp: PaneId) {
    let Some(p) = core.pane(wp) else { return };
    if p.resize_queue.is_empty() || core.server.resize_pending.contains(&wp) {
        return;
    }
    crate::log_debug!(
        "server_client_check_pane_resize: %{} needs to be resized",
        wp.0
    );
    for r in &p.resize_queue {
        crate::log_debug!("queued resize: {}x{} -> {}x{}", r.osx, r.osy, r.sx, r.sy);
    }
    let q = p.resize_queue.clone();
    let first = q[0];
    let last = *q.last().unwrap();
    let mut wait = Duration::from_millis(250);
    let (send, keep): ((u32, u32), Vec<PaneResize>) = if q.len() == 1 {
        ((first.sx, first.sy), vec![])
    } else if last.sx != first.osx || last.sy != first.osy {
        ((last.sx, last.sy), vec![])
    } else {
        let r = q[q.len() - 2];
        wait = Duration::from_millis(10);
        ((r.sx, r.sy), vec![last])
    };
    seams::window_pane_send_resize(core, wp, send.0, send.1);
    if let Some(p) = core.panes.get_mut(&wp) {
        p.resize_queue = keep;
    }
    core.server.resize_pending.insert(wp);
    let id = client::timer::id(client::timer::PANE_RESIZE, wp.0);
    core.reactor.cancel_timer(id);
    core.reactor.timer(id, wait);
}

/// The cursor, mouse and terminal modes put back after drawing (server_client_reset_state).
fn reset_state(core: &mut Core, c: ClientId) {
    let Some(cl) = core.clients.get(&c) else {
        return;
    };
    if cl.has(CLIENT_CONTROL | CLIENT_SUSPENDED) {
        return;
    }
    let Some(s) = cl.session else { return };
    let Some(w) = core.session(s).and_then(|s| s.current_tab()) else {
        return;
    };
    let wp = client::get_pane(core, c);
    let has_overlay = cl.overlay.is_some();
    let prompt = seams::status_prompt_active(core, c);
    let block = seams::tty_take_block(core, c);

    // The mode: an overlay's, else the pane's screen's, else the prompt's.
    let mut cx = 0;
    let mut cy = 0;
    let mut mode = 0i32;
    let mut screen = seams::CursorScreen::None;
    if has_overlay {
        let overlay = core.clients.get_mut(&c).and_then(|cl| cl.overlay.take());
        if let Some(mut overlay) = overlay {
            if overlay.has_mode() {
                if let Some((m, x, y)) = overlay.mode(core, c) {
                    mode = m;
                    cx = x;
                    cy = y;
                    screen = seams::CursorScreen::Overlay;
                }
            }
            if let Some(cl) = core.clients.get_mut(&c) {
                if cl.overlay.is_none() {
                    cl.overlay = Some(overlay);
                }
            }
        }
    } else if !prompt {
        if let Some(wp) = wp {
            mode = seams::pane_screen_mode(core, wp);
            screen = seams::CursorScreen::Pane(wp);
        }
    } else {
        mode = seams::status_prompt_mode(core, c);
        screen = seams::CursorScreen::Prompt;
    }
    if super::log::enabled() {
        crate::log_debug!(
            "server_client_reset_state: client {} mode {}",
            c.0,
            seams::screen_mode_to_string(mode)
        );
    }
    seams::tty_region_off(core, c);
    seams::tty_margin_off(core, c);

    // The cursor: the prompt's, or the pane's within the window's offset.
    if prompt {
        let n = seams::session_option_number(core, s, "status-position");
        let sy = core.clients.get(&c).map(|cl| cl.tty.sy).unwrap_or(24);
        cy = if n == 0 {
            seams::status_prompt_line_at(core, c)
        } else {
            let n = seams::status_at_line(core, c).1 - seams::status_prompt_line_at(core, c);
            if n <= sy {
                sy - n
            } else {
                sy - 1
            }
        };
        cx = seams::status_prompt_cursor(core, c);
    } else if !has_overlay {
        let mut cursor = false;
        if let Some(wp) = wp {
            let (ox, oy, sx, sy) = seams::tty_window_offset(core, c);
            let (scx, scy) = seams::pane_screen_cursor(core, wp);
            let p = core.pane(wp).unwrap();
            let (px, py) = (p.xoff + scx, p.yoff + scy);
            if px >= ox && px <= ox + sx && py >= oy && py <= oy + sy {
                cursor = true;
                cx = px - ox;
                cy = py - oy;
                let (at, lines) = seams::status_at_line(core, c);
                if at == 0 {
                    cy += lines;
                }
            }
        }
        if !cursor {
            mode &= !seams::MODE_CURSOR;
        }
    }
    crate::log_debug!("server_client_reset_state: cursor to {cx},{cy}");
    seams::tty_cursor(core, c, cx, cy);

    // The mouse: button mode for dragging, all-motion for focus-follows-mouse.
    if seams::session_option_number(core, s, "mouse") != 0 {
        if !has_overlay {
            mode &= !seams::ALL_MOUSE_MODES;
            let panes = core.tab(w).map(|t| t.panes.clone()).unwrap_or_default();
            for p in panes {
                if seams::pane_screen_mode(core, p) & seams::MODE_MOUSE_ALL != 0 {
                    mode |= seams::MODE_MOUSE_ALL;
                }
            }
        }
        if seams::session_option_number(core, s, "focus-follows-mouse") != 0 {
            mode |= seams::MODE_MOUSE_ALL;
        } else if mode & seams::MODE_MOUSE_ALL == 0 {
            mode |= seams::MODE_MOUSE_BUTTON;
        }
    }
    // No bracketed paste at the prompt.
    if !has_overlay && prompt {
        mode &= !seams::MODE_BRACKETPASTE;
    }
    seams::tty_update_mode(core, c, mode, screen);
    seams::tty_reset(core, c);
    // All drawing done: a sync end, if it was started.
    seams::tty_sync_end(core, c);
    seams::tty_restore_block(core, c, block);
}

/// A client told to exit is sent why, once its files have gone (server_client_check_exit).
fn check_exit(core: &mut Core, c: ClientId) {
    let Some(cl) = core.clients.get(&c) else {
        return;
    };
    if cl.has(CLIENT_DEAD | CLIENT_EXITED) || !cl.has(CLIENT_EXIT) {
        return;
    }
    if cl.has(CLIENT_CONTROL) {
        seams::control_discard(core, c);
        if !seams::control_all_done(core, c) {
            return;
        }
    }
    if super::file::unsent(core, c) {
        return;
    }
    let Some(cl) = core.clients.get_mut(&c) else {
        return;
    };
    cl.flags |= CLIENT_EXITED;
    if cl.has(CLIENT_CELLS) {
        // Its backend says why, and the client goes, backend or not.
        seams::window_backend_exit(core, c);
        client::set_session(core, c, None);
        seams::recalculate_sizes(core);
        seams::tty_close(core, c);
        if let Some(cl) = core.clients.get_mut(&c) {
            if let Some(p) = cl.peer.as_mut() {
                p.kill();
            }
            cl.exit_session = None;
            cl.exit_message = None;
        }
        return;
    }
    let cl = core.clients.get_mut(&c).unwrap();
    match cl.exit_type {
        ExitType::Return => {
            let data = exit_data(cl.retval, cl.exit_message.as_deref());
            cl.send(MSG_EXIT, &data);
        }
        ExitType::Shutdown => {
            cl.send(MSG_SHUTDOWN, &[]);
        }
        ExitType::Detach => {
            let name = cl.exit_session.clone().unwrap_or_default();
            let kind = cl.exit_msgtype;
            cl.send(kind, &to_c_string(&name));
        }
        ExitType::Replaced => {}
    }
    cl.exit_session = None;
    cl.exit_message = None;
}

/// Modes in the current tab are updated with the status line (server_client_check_modes).
fn check_modes(core: &mut Core, c: ClientId) {
    let Some(cl) = core.clients.get(&c) else {
        return;
    };
    if cl.has(CLIENT_CONTROL | CLIENT_SUSPENDED) || !cl.has(CLIENT_REDRAWSTATUS) {
        return;
    }
    let Some(w) = cl
        .session
        .and_then(|s| core.session(s))
        .and_then(|s| s.current_tab())
    else {
        return;
    };
    let panes = core.tab(w).map(|t| t.panes.clone()).unwrap_or_default();
    for wp in panes {
        seams::mode_update(core, wp);
    }
}

/// Redraws what a client needs, unless its terminal hasn't taken the last redraw yet
/// (server_client_check_redraw).
fn check_redraw(core: &mut Core, c: ClientId) {
    let Some(cl) = core.clients.get(&c) else {
        return;
    };
    if cl.has(CLIENT_CONTROL | CLIENT_SUSPENDED) {
        return;
    }
    let Some(s) = cl.session else { return };
    let Some(w) = core.session(s).and_then(|s| s.current_tab()) else {
        return;
    };
    let flags = cl.flags;
    if flags & CLIENT_ALLREDRAWFLAGS != 0 {
        crate::log_debug!(
            "{}: redraw{}{}{}{}{}{}",
            cl.name,
            if flags & CLIENT_REDRAWWINDOW != 0 {
                " window"
            } else {
                ""
            },
            if flags & CLIENT_REDRAWSTATUS != 0 {
                " status"
            } else {
                ""
            },
            if flags & CLIENT_REDRAWBORDERS != 0 {
                " borders"
            } else {
                ""
            },
            if flags & CLIENT_REDRAWOVERLAY != 0 {
                " overlay"
            } else {
                ""
            },
            if flags & CLIENT_REDRAWPANES != 0 {
                " panes"
            } else {
                ""
            },
            if flags & CLIENT_REDRAWSCROLLBARS != 0 {
                " scrollbars"
            } else {
                ""
            }
        );
    }
    let panes = core.tab(w).map(|t| t.panes.clone()).unwrap_or_default();
    let pane_flags: Vec<(PaneId, u32)> = panes
        .iter()
        .filter_map(|p| core.pane(*p).map(|pp| (*p, pp.flags)))
        .collect();

    // Put off a redraw while the terminal has output it hasn't taken.
    let mut needed = flags & CLIENT_ALLREDRAWFLAGS != 0;
    let mut client_flags = 0u64;
    if !needed {
        for &(_, f) in &pane_flags {
            if f & PANE_REDRAW != 0 {
                needed = true;
                client_flags |= CLIENT_REDRAWPANES;
                break;
            }
            if f & PANE_REDRAWSCROLLBAR != 0 {
                needed = true;
                client_flags |= CLIENT_REDRAWSCROLLBARS;
            }
        }
    }
    let left = seams::tty_output_left(core, c);
    if needed && left != 0 {
        let cl = core.clients.get_mut(&c).unwrap();
        crate::log_debug!("{}: redraw deferred ({left} left)", cl.name);
        let id = client::timer::id(client::timer::REDRAW, 0);
        if !core.server.redraw_deferred {
            crate::log_debug!("redraw timer started");
            core.server.redraw_deferred = true;
            core.reactor.timer(id, Duration::from_millis(1));
        }
        let cl = core.clients.get_mut(&c).unwrap();
        if cl.flags & CLIENT_REDRAWWINDOW == 0 {
            for (bit, &(wp, f)) in pane_flags.iter().enumerate() {
                if bit == 64 {
                    // Past 64 panes, the whole window.
                    client_flags &= !(CLIENT_REDRAWPANES | CLIENT_REDRAWSCROLLBARS);
                    client_flags |= CLIENT_REDRAWWINDOW;
                    break;
                }
                if f & PANE_REDRAW != 0 {
                    crate::log_debug!("{}: pane %{} needs redraw", cl.name, wp.0);
                    cl.redraw_panes |= 1 << bit;
                } else if f & PANE_REDRAWSCROLLBAR != 0 {
                    crate::log_debug!("{}: pane %{} scrollbar needs redraw", cl.name, wp.0);
                    cl.redraw_scrollbars |= 1 << bit;
                }
            }
            if cl.redraw_panes != 0 {
                cl.flags |= CLIENT_REDRAWPANES;
            }
            if cl.redraw_scrollbars != 0 {
                cl.flags |= CLIENT_REDRAWSCROLLBARS;
            }
        }
        cl.flags |= client_flags;
        return;
    } else if needed {
        crate::log_debug!("{}: redraw needed", core.clients.get(&c).unwrap().name);
    }
    core.server.redraw_deferred = false;

    let saved = seams::tty_begin_redraw(core, c);
    let cl = core.clients.get(&c).unwrap();
    if cl.flags & CLIENT_REDRAWWINDOW == 0 {
        // Not the whole window: each pane that needs it.
        let (cflags, rp, rs) = (cl.flags, cl.redraw_panes, cl.redraw_scrollbars);
        for (bit, &(wp, f)) in pane_flags.iter().enumerate() {
            let bitm = if bit < 64 { 1u64 << bit } else { 0 };
            let mut redraw_pane = false;
            let mut scrollbar_only = false;
            if f & PANE_REDRAW != 0 {
                redraw_pane = true;
            } else if cflags & CLIENT_REDRAWPANES != 0 {
                redraw_pane = rp & bitm != 0;
            } else if cflags & CLIENT_REDRAWSCROLLBARS != 0 {
                scrollbar_only = rs & bitm != 0;
            }
            if !redraw_pane && !scrollbar_only {
                continue;
            }
            if scrollbar_only {
                crate::log_debug!(
                    "server_client_check_redraw: redrawing (scrollbar only) pane %{}",
                    wp.0
                );
            } else {
                crate::log_debug!("server_client_check_redraw: redrawing pane %{}", wp.0);
            }
            seams::screen_redraw_pane(core, c, wp, scrollbar_only);
        }
        let cl = core.clients.get_mut(&c).unwrap();
        cl.redraw_panes = 0;
        cl.redraw_scrollbars = 0;
        cl.flags &= !(CLIENT_REDRAWPANES | CLIENT_REDRAWSCROLLBARS);
    }
    let all = core.clients.get(&c).unwrap().flags & CLIENT_ALLREDRAWFLAGS != 0;
    if all {
        if seams::session_option_number(core, s, "set-titles") != 0 {
            set_title(core, c);
            set_path(core, c);
        }
        seams::screen_redraw_screen(core, c);
        // What it shows may have moved its spare space, or be another tab.
        seams::raise_client_redrawn(core, c);
    }
    seams::tty_end_redraw(core, c, saved);
    let cl = core.clients.get_mut(&c).unwrap();
    cl.flags &= !(CLIENT_ALLREDRAWFLAGS | CLIENT_STATUSFORCE);
    if needed {
        // The output was empty before, so this is the redraw's size.
        let n = seams::tty_output_left(core, c);
        let cl = core.clients.get_mut(&c).unwrap();
        cl.redraw = n;
        crate::log_debug!("{}: redraw added {n} bytes", cl.name);
    }
}

/// The terminal's title from set-titles-string (server_client_set_title).
fn set_title(core: &mut Core, c: ClientId) {
    let Some(s) = core.clients.get(&c).and_then(|cl| cl.session) else {
        return;
    };
    let template = seams::session_option_string(core, s, "set-titles-string");
    let title = seams::format_client_expand_time(core, c, &template);
    let cl = core.clients.get_mut(&c).unwrap();
    if cl.title.as_deref() != Some(title.as_str()) {
        cl.title = Some(title.clone());
        // tty_set_title: an escape-code terminal's title codes, or the window's backend.
        crate::tty::life::set_title(core, c, &title);
    }
}

/// The terminal's path from the active pane's (server_client_set_path).
fn set_path(core: &mut Core, c: ClientId) {
    let Some(s) = core.clients.get(&c).and_then(|cl| cl.session) else {
        return;
    };
    let Some(w) = core.session(s).and_then(|s| s.current_tab()) else {
        return;
    };
    let path = core
        .tab(w)
        .and_then(|t| t.active)
        .and_then(|wp| seams::pane_path(core, wp))
        .unwrap_or_default();
    let cl = core.clients.get_mut(&c).unwrap();
    if cl.path.as_deref() != Some(path.as_str()) {
        cl.path = Some(path.clone());
        seams::tty_set_path(core, c, &path);
    }
}
