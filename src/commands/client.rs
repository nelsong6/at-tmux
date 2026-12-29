//! client: list, detach, suspend, switch, refresh, lock; and ordos lock, which shares
//! lock's file (cmd-list-clients.c, cmd-detach-client.c, cmd-switch-client.c,
//! cmd-refresh-client.c, cmd-lock-server.c).
//!
//! Differences from the C, where nothing reads them: control mode is gone, so refresh's
//! -A, -B and -C (a control client's pane states, subscriptions and size) always say "not a
//! control client". `client switch -H` holds its table on every platform the world runs
//! on: the C meant it for Windows, macOS and Linux (HAVE_DESKTOP_KEYBOARD), and its define
//! was lost in ORD-23's move to include/, which compiled -H out.

use super::s7b_seams::{self as seams, client_flags as cf};
use crate::command::find;
use crate::command::queue::{Item, AFTER_HOOK, READ_ONLY};
use crate::command::{CmdResult, CommandEntry, Request, TargetKind};
use crate::core::Core;
use crate::ids::*;
use crate::options::Place;
use at_language::ListKind;
use ordos_platform::keys::{KEYC_CTRL, KEYC_META, KEYC_SHIFT};

const PIECE: &str = "sessions";

/// list-clients' template (LIST_CLIENTS_TEMPLATE).
const LIST_CLIENTS_TEMPLATE: &str = "#{client_name}: #{session_name} \
    [#{client_width}x#{client_height} #{client_termname}] \
    #{?#{!=:#{client_uid},#{uid}},[user #{?client_user,#{client_user},#{client_uid},}] ,}\
    #{?client_flags,(,}#{client_flags}#{?client_flags,),}";

macro_rules! entry {
    ($name:ident, $noun:literal, $verb:literal, $old:expr, $alias:expr, $usage:literal, $target:expr, $flags:expr, $exec:expr) => {
        pub static $name: CommandEntry = CommandEntry {
            piece: PIECE,
            noun: $noun,
            verb: $verb,
            old_name: $old,
            alias: $alias,
            usage: $usage,
            target: $target,
            flags: $flags,
            exec: $exec,
        };
    };
}

entry!(
    LIST,
    "client",
    "list",
    Some("list-clients"),
    Some("lsc"),
    "[-F format] [-f filter] [-O order][-t target-session]",
    TargetKind::Session,
    READ_ONLY | AFTER_HOOK,
    list_exec
);
entry!(
    DETACH,
    "client",
    "detach",
    Some("detach-client"),
    Some("detach"),
    "[-aP] [-E shell-command] [-s target-session] [-t target-client]",
    TargetKind::Client,
    READ_ONLY,
    detach_exec
);
entry!(
    SUSPEND,
    "client",
    "suspend",
    Some("suspend-client"),
    Some("suspendc"),
    "[-t target-client]",
    TargetKind::Client,
    0,
    suspend_exec
);
entry!(SWITCH, "client", "switch", Some("switch-client"), Some("switchc"),
    "[-EHlnprZ] [-c target-client] [-t target-session] [-T key-table] [-R release-command] [-O order]",
    TargetKind::Client, READ_ONLY, switch_exec);
entry!(REFRESH, "client", "refresh", Some("refresh-client"), Some("refresh"),
    "[-cDlLRSU] [-A pane:state] [-B name:what:format] [-C XxY] [-f flags] [-r pane:report] [-t target-client] [adjustment]",
    TargetKind::Client, AFTER_HOOK, refresh_exec);
entry!(
    LOCK,
    "client",
    "lock",
    Some("lock-client"),
    Some("lockc"),
    "[-t target-client]",
    TargetKind::Client,
    AFTER_HOOK,
    lock_exec
);
entry!(
    ORDOS_LOCK,
    "ordos",
    "lock",
    Some("lock-server"),
    Some("lock"),
    "",
    TargetKind::None,
    AFTER_HOOK,
    lock_exec
);

/// This module's commands.
pub static ENTRIES: &[&CommandEntry] = &[
    &LIST,
    &DETACH,
    &SUSPEND,
    &SWITCH,
    &REFRESH,
    &LOCK,
    &ORDOS_LOCK,
];

/// `ordos` is a noun several pieces add verbs to.
pub fn register(registry: &mut crate::registry::Registry) -> Result<(), String> {
    registry.share_noun("ordos");
    for e in ENTRIES {
        registry.command(PIECE, e)?;
    }
    Ok(())
}

// ------------------------------------------------------------------ client list

fn list_exec(core: &mut Core, item: &mut Item) -> CmdResult {
    let Some(Request::List(r)) = seams::request(item) else {
        return seams::wrong(item);
    };
    if r.kind != ListKind::ListClients as i32 {
        return seams::wrong(item);
    }
    let Some(target) = seams::target(core, item, r.target.as_ref(), TargetKind::Session, 0) else {
        return CmdResult::Error;
    };
    let only = if r.target.is_some() {
        target.session
    } else {
        None
    };
    let mut records = super::session::list_records(core, item);
    for (i, c) in seams::sort_clients(core, super::session::order(&r), r.reverse)
        .into_iter()
        .enumerate()
    {
        let Some(session) = core.client(c).and_then(|c| c.session) else {
            continue;
        };
        if only.is_some_and(|s| s != session) {
            continue;
        }
        let ctx = crate::format::Context {
            client: Some(c),
            session: Some(session),
            ..Default::default()
        };
        let vars = [("line", i.to_string())];
        super::session::list_one(
            core,
            item,
            &r,
            &ctx,
            &vars,
            LIST_CLIENTS_TEMPLATE,
            &mut records,
        );
    }
    super::session::list_answer(item, records);
    CmdResult::Normal
}

// ------------------------------------------------------------------ client detach, suspend

/// Detaches a client, or with a command line has it leave running that.
fn detach_or_exec(core: &mut Core, c: ClientId, exec: Option<&str>, kill: bool) {
    match exec {
        Some(cmd) => seams::client_exec(core, c, cmd),
        None => seams::client_detach(core, c, kill),
    }
}

fn detach_exec(core: &mut Core, item: &mut Item) -> CmdResult {
    let Some(Request::ClientDetach(r)) = seams::request(item) else {
        return seams::wrong(item);
    };
    let Some(source) = seams::source(
        core,
        item,
        r.session.as_ref(),
        TargetKind::Session,
        find::CANFAIL,
    ) else {
        return CmdResult::Error;
    };
    let Ok(Some(tc)) = seams::target_client(core, item, r.client.as_ref(), false) else {
        return CmdResult::Error;
    };
    let exec = r.exec.as_deref();

    if r.session.is_some() {
        let Some(s) = source.session else {
            return CmdResult::Normal;
        };
        let on: Vec<ClientId> = core
            .clients
            .values()
            .filter(|c| c.session == Some(s))
            .map(|c| c.id)
            .collect();
        for c in on {
            detach_or_exec(core, c, exec, r.hangup);
        }
        return CmdResult::Stop;
    }
    if r.all_others {
        let others: Vec<ClientId> = core
            .clients
            .values()
            .filter(|c| c.session.is_some() && c.id != tc)
            .map(|c| c.id)
            .collect();
        for c in others {
            detach_or_exec(core, c, exec, r.hangup);
        }
        return CmdResult::Normal;
    }
    detach_or_exec(core, tc, exec, r.hangup);
    CmdResult::Stop
}

fn suspend_exec(core: &mut Core, item: &mut Item) -> CmdResult {
    let Some(Request::ClientSuspend(r)) = seams::request(item) else {
        return seams::wrong(item);
    };
    let Ok(Some(tc)) = seams::target_client(core, item, r.target.as_ref(), false) else {
        return CmdResult::Error;
    };
    seams::client_suspend(core, tc);
    CmdResult::Normal
}

// ------------------------------------------------------------------ client switch

/// How switch's -t text is found: a pane if it names one (`:`, `.`, `%` or the mouse's `=`),
/// else a session, one with no client preferred.
fn switch_kind(tflag: Option<&str>) -> (TargetKind, u32) {
    match tflag {
        Some(t) if t.contains([':', '.', '%']) || t == "=" => (TargetKind::Pane, 0),
        _ => (TargetKind::Session, find::PREFER_UNATTACHED),
    }
}

fn switch_exec(core: &mut Core, item: &mut Item) -> CmdResult {
    let Some(Request::ClientSwitch(r)) = seams::request(item) else {
        return seams::wrong(item);
    };
    let Ok(Some(tc)) = seams::target_client(core, item, r.client.as_ref(), false) else {
        return CmdResult::Error;
    };
    let tflag = match r.target.as_ref().map(find::target_text) {
        Some(Ok(t)) => Some(t),
        Some(Err(e)) => {
            item.error(&e);
            return CmdResult::Error;
        }
        None => None,
    };
    let (kind, flags) = switch_kind(tflag.as_deref());
    let Ok(target) = find::find_target(core, item, tflag.as_deref(), kind, flags) else {
        return CmdResult::Error;
    };
    let (mut s, wl, wp) = (target.session, target.tab_index, target.pane);

    if r.toggle_read_only {
        if let Some(c) = seams::client_mut(core, tc) {
            if c.flags & cf::READONLY != 0 {
                c.flags &= !(cf::READONLY | cf::IGNORESIZE);
            } else {
                c.flags |= cf::READONLY | cf::IGNORESIZE;
            }
        }
    }

    if let Some(table) = &r.key_table {
        if !seams::key_table_exists(core, table) {
            item.error(&format!("table {table} doesn't exist"));
            return CmdResult::Error;
        }
        if r.on_release.is_some() && !r.end_on_release {
            item.error("-R needs -H");
            return CmdResult::Error;
        }
        let mut hold = None;
        if r.end_on_release {
            let modifiers =
                item.event.as_ref().map_or(0, |e| e.key.0) & (KEYC_CTRL | KEYC_META | KEYC_SHIFT);
            if modifiers == 0 {
                item.error("-H needs a key with a modifier");
                return CmdResult::Error;
            }
            let release = match r
                .on_release
                .as_deref()
                .map(|a| seams::action_from_language(core, a))
            {
                Some(Ok(a)) => Some(a),
                Some(Err(e)) => {
                    item.error(&format!("-R: {e}"));
                    return CmdResult::Error;
                }
                None => None,
            };
            hold = Some((modifiers, release));
        }
        seams::client_cancel_hold(core, tc);
        seams::client_set_key_table(core, tc, table);
        if let Some((modifiers, release)) = hold {
            seams::client_hold_key_table(core, tc, modifiers, release);
        }
        return CmdResult::Normal;
    }

    let order = r.order.as_deref();
    // -r is both read only's toggle and the order's reversal, as in the C.
    let current = core.client(tc).and_then(|c| c.session);
    if r.next {
        s = seams::session_next(core, current, order, r.toggle_read_only, false);
        if s.is_none() {
            item.error("can't find next session");
            return CmdResult::Error;
        }
    } else if r.previous {
        s = seams::session_next(core, current, order, r.toggle_read_only, true);
        if s.is_none() {
            item.error("can't find previous session");
            return CmdResult::Error;
        }
    } else if r.last {
        s = core
            .client(tc)
            .and_then(|c| c.last_session)
            .filter(|l| core.sessions.contains_key(l));
        if s.is_none() {
            item.error("can't find last session");
            return CmdResult::Error;
        }
    } else {
        if item.client.is_none() {
            return CmdResult::Normal;
        }
        if let (Some(idx), Some(p), Some(t), Some(session)) = (wl, wp, target.tab, s) {
            if core.tabs.get(&t).is_some_and(|w| w.active != Some(p)) {
                if seams::tab_push_zoom(core, t, r.keep_zoom) {
                    seams::redraw_tab(core, t);
                }
                seams::tab_redraw_active_switch(core, t, p);
                seams::tab_set_active_pane(core, t, p);
                if seams::tab_pop_zoom(core, t) {
                    seams::redraw_tab(core, t);
                }
            }
            let _ = (idx, session);
        }
        if let (Some(idx), Some(session)) = (wl, s) {
            seams::session_set_current(core, session, idx);
            item.current = find::from_session(core, session);
        }
    }
    let Some(s) = s else {
        return CmdResult::Normal;
    };

    if !r.keep_environment {
        seams::environment_update(core, Place::Session(s), tc, s);
    }
    seams::client_set_session(core, tc, s);
    if !seams::repeating(core, item) {
        seams::client_reset_key_table(core, tc);
    }
    CmdResult::Normal
}

// ------------------------------------------------------------------ client refresh

/// A pane report's pane and report (`%N:report`), as cmd_refresh_report reads it.
fn pane_report(value: &str) -> Option<(u32, &str)> {
    let rest = value.strip_prefix('%')?;
    let (pane, report) = rest.split_once(':')?;
    let digits: String = pane.chars().take_while(|c| c.is_ascii_digit()).collect();
    Some((digits.parse().ok()?, report))
}

/// The pan after a move by `adjust` (pan_ox and pan_oy, unsigned as the C's).
fn pan_move(pan: &mut seams::Pan, sx: u32, sy: u32, osx: u32, osy: u32, dir: char, adjust: u32) {
    match dir {
        'L' => pan.ox = pan.ox.saturating_sub(adjust),
        'R' => {
            pan.ox = pan.ox.wrapping_add(adjust);
            if pan.ox > sx.wrapping_sub(osx) {
                pan.ox = sx.wrapping_sub(osx);
            }
        }
        'U' => pan.oy = pan.oy.saturating_sub(adjust),
        'D' => {
            pan.oy = pan.oy.wrapping_add(adjust);
            if pan.oy > sy.wrapping_sub(osy) {
                pan.oy = sy.wrapping_sub(osy);
            }
        }
        _ => {}
    }
}

fn refresh_exec(core: &mut Core, item: &mut Item) -> CmdResult {
    let Some(Request::ClientRefresh(r)) = seams::request(item) else {
        return seams::wrong(item);
    };
    let Ok(Some(tc)) = seams::target_client(core, item, r.target.as_ref(), false) else {
        return CmdResult::Error;
    };

    if r.track_cursor || r.pan_left || r.pan_right || r.pan_up || r.pan_down {
        let adjust = match &r.adjustment {
            None => 1,
            Some(a) => match seams::strtonum(a, 1, i32::MAX as i64) {
                Ok(n) => n as u32,
                Err(e) => {
                    item.error(&format!("adjustment {e}"));
                    return CmdResult::Error;
                }
            },
        };
        let (mut pan, (oox, ooy, osx, osy)) = seams::client_pan(core, tc);
        if r.track_cursor {
            pan.tab = None;
        } else {
            let w = core
                .client(tc)
                .and_then(|c| c.session)
                .and_then(|s| core.sessions.get(&s))
                .and_then(|s| s.current_tab());
            let Some(w) = w else {
                return CmdResult::Normal;
            };
            if pan.tab != Some(w) {
                pan = seams::Pan {
                    tab: Some(w),
                    ox: oox,
                    oy: ooy,
                };
            }
            let (sx, sy) = core.tabs.get(&w).map_or((0, 0), |w| (w.sx, w.sy));
            let dir = if r.pan_left {
                'L'
            } else if r.pan_right {
                'R'
            } else if r.pan_up {
                'U'
            } else {
                'D'
            };
            pan_move(&mut pan, sx, sy, osx, osy, dir, adjust);
        }
        seams::client_set_pan(core, tc, pan);
        seams::redraw_client(core, tc);
        return CmdResult::Normal;
    }

    if r.request_clipboard {
        seams::tty_clipboard_query(core, tc);
        return CmdResult::Normal;
    }

    // -F is another spelling of -f.
    if let Some(flags) = &r.client_flags_old {
        seams::client_set_flags(core, tc, flags);
    }
    if let Some(flags) = &r.client_flags {
        seams::client_set_flags(core, tc, flags);
    }
    if let Some(report) = &r.report {
        if let Some((pane, report)) = pane_report(report) {
            if core.panes.contains_key(&PaneId(pane)) {
                seams::pane_report_colours(core, PaneId(pane), report);
            }
        }
    }
    if r.pane_state.is_some() || r.subscription.is_some() || r.size.is_some() {
        // Only a control client has these, and there are none.
        item.error("not a control client");
        return CmdResult::Error;
    }
    if let Some(c) = seams::client_mut(core, tc) {
        c.flags |= cf::STATUSFORCE;
    }
    if r.status_only {
        seams::status_client(core, tc);
    } else {
        seams::redraw_client(core, tc);
    }
    CmdResult::Normal
}

// ------------------------------------------------------------------ locks

fn lock_exec(core: &mut Core, item: &mut Item) -> CmdResult {
    match seams::request(item) {
        Some(Request::OrdosLock(_)) => seams::lock_all(core),
        Some(Request::ClientLock(r)) => {
            let Ok(Some(tc)) = seams::target_client(core, item, r.target.as_ref(), false) else {
                return CmdResult::Error;
            };
            seams::lock_client(core, tc);
        }
        _ => return seams::wrong(item),
    }
    seams::recalculate_sizes(core, false);
    CmdResult::Normal
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn switch_finds_a_pane_only_when_the_text_names_one() {
        assert_eq!(
            switch_kind(None),
            (TargetKind::Session, find::PREFER_UNATTACHED)
        );
        assert_eq!(
            switch_kind(Some("work")),
            (TargetKind::Session, find::PREFER_UNATTACHED)
        );
        assert_eq!(switch_kind(Some("work:2")), (TargetKind::Pane, 0));
        assert_eq!(switch_kind(Some("%3")), (TargetKind::Pane, 0));
        assert_eq!(switch_kind(Some("=")), (TargetKind::Pane, 0));
        assert_eq!(
            switch_kind(Some("=work")),
            (TargetKind::Session, find::PREFER_UNATTACHED)
        );
    }

    #[test]
    fn a_pane_report_names_its_pane() {
        assert_eq!(pane_report("%3:rgb:00/00/00"), Some((3, "rgb:00/00/00")));
        assert_eq!(pane_report("%3"), None);
        assert_eq!(pane_report("3:x"), None);
        assert_eq!(pane_report("%x:y"), None);
        assert_eq!(pane_report("%12abc:y"), Some((12, "y")));
    }

    #[test]
    fn panning_stops_at_the_edges() {
        let mut pan = seams::Pan {
            tab: None,
            ox: 5,
            oy: 5,
        };
        pan_move(&mut pan, 100, 50, 80, 40, 'L', 3);
        assert_eq!(pan.ox, 2);
        pan_move(&mut pan, 100, 50, 80, 40, 'L', 3);
        assert_eq!(pan.ox, 0);
        pan_move(&mut pan, 100, 50, 80, 40, 'R', 50);
        assert_eq!(pan.ox, 20);
        pan_move(&mut pan, 100, 50, 80, 40, 'D', 1);
        assert_eq!(pan.oy, 6);
        pan_move(&mut pan, 100, 50, 80, 40, 'D', 100);
        assert_eq!(pan.oy, 10);
        pan_move(&mut pan, 100, 50, 80, 40, 'U', 100);
        assert_eq!(pan.oy, 0);
    }

    fn run(
        core: &mut Core,
        entry: &'static CommandEntry,
        request: Request,
    ) -> (CmdResult, Vec<crate::command::queue::Out>) {
        let mut item = Item::with_entry(entry, request);
        let r = (entry.exec)(core, &mut item);
        (r, std::mem::take(&mut item.out))
    }

    #[test]
    fn refresh_refuses_a_control_clients_requests() {
        use crate::command::queue::Out;
        let mut core = crate::command::testing::core();
        let s = crate::command::testing::session(&mut core, 0, "a", 1);
        crate::command::testing::tab(&mut core, s, 1, 1, "w", 1, 1);
        let c = crate::command::testing::client(&mut core, 0, "c0", Some(s));
        let target = Some(at_language::Target {
            target: Some(at_language::target::Target::Client(at_language::ClientId {
                name: "c0".into(),
            })),
        });
        let request = Request::ClientRefresh(at_language::ClientRefresh {
            size: Some("80x24".into()),
            target,
            ..Default::default()
        });
        let (r, out) = run(&mut core, &REFRESH, request);
        assert_eq!(r, CmdResult::Error);
        assert_eq!(out, [Out::Error("not a control client".into())]);
        let _ = c;
    }
}
