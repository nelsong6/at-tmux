//! session: new, has, attach, kill, rename, list, restore, reorder, set-status, lock; and
//! tab set-status, which shares set-status's file (cmd-new-session.c, cmd-attach-session.c,
//! cmd-kill-session.c, cmd-rename-session.c, cmd-list-sessions.c, cmd-restore-set.c,
//! cmd-reorder-session.c, cmd-set-status.c, lock-session in cmd-lock-server.c).
//! close and copy-name are S7a's (cmd-close.c, cmd-copy-name.c).
//!
//! Differences from the C, where nothing reads them: control mode is gone, so no session
//! command treats a client as a control client; reorder's menu is a typed `menu open`
//! request, not command text parsed.

use super::s7b_seams::{self as seams, client_flags as cf};
use crate::command::find;
use crate::command::queue::{Item, Queue, AFTER_HOOK, READ_ONLY, START_SERVER, WAITS_RESTORE};
use crate::command::{CmdResult, CommandEntry, Found, Request, TargetKind};
use crate::core::Core;
use crate::ids::*;
use crate::keys::bindings::Action;
use crate::options::Place;
use at_language::{KillKind, ListKind, WorkStatus};

const PIECE: &str = "sessions";

/// new-session's -P template (NEW_SESSION_TEMPLATE).
const NEW_SESSION_TEMPLATE: &str = "#{session_name}:";

/// list-sessions' template (LIST_SESSIONS_TEMPLATE).
const LIST_SESSIONS_TEMPLATE: &str = "#{session_name}: #{session_tabs} windows \
    (created #{t:session_created})#{?session_grouped, (group ,}\
    #{session_group}#{?session_grouped,),}#{?session_attached, (attached),}";

/// The window option a tab's Claude state is (SET_STATUS_OPTION).
pub const SET_STATUS_OPTION: &str = "@claude";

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

entry!(NEW, "session", "new", Some("new-session"), Some("new"),
    "[-AdDEHPX] [-c start-directory] [-e environment] [-F format] [-f flags] [-n window-name] [-s session-name] [-t target-session] [-x width] [-y height] [shell-command [argument ...]]",
    TargetKind::Session, START_SERVER | WAITS_RESTORE, new_exec);
entry!(
    HAS,
    "session",
    "has",
    Some("has-session"),
    Some("has"),
    "[-t target-session]",
    TargetKind::Session,
    0,
    has_exec
);
entry!(
    ATTACH,
    "session",
    "attach",
    Some("attach-session"),
    Some("attach"),
    "[-dErx] [-c working-directory] [-f flags] [-t target-session]",
    TargetKind::None,
    START_SERVER | READ_ONLY,
    attach_exec
);
entry!(
    KILL,
    "session",
    "kill",
    Some("kill-session"),
    None,
    "[-aC] [-t target-session]",
    TargetKind::Session,
    0,
    kill_exec
);
entry!(
    RENAME,
    "session",
    "rename",
    Some("rename-session"),
    Some("rename"),
    "[-t target-session] new-name",
    TargetKind::Session,
    AFTER_HOOK,
    rename_exec
);
entry!(
    LIST,
    "session",
    "list",
    Some("list-sessions"),
    Some("ls"),
    "[-r] [-F format] [-f filter] [-O order]",
    TargetKind::None,
    AFTER_HOOK,
    list_exec
);
entry!(
    RESTORE,
    "session",
    "restore",
    Some("restore-set"),
    None,
    "[-d] [file ...]",
    TargetKind::None,
    0,
    restore_exec
);
entry!(
    REORDER,
    "session",
    "reorder",
    Some("reorder-session"),
    Some("reorders"),
    "[-ab] [-s src-session] [-t dst-session] [front|back|forward|backward]",
    TargetKind::Session,
    0,
    reorder_exec
);
entry!(
    SET_STATUS,
    "session",
    "set-status",
    Some("set-session-status"),
    None,
    "[-t target-session] working|waiting|attention|done",
    TargetKind::Session,
    AFTER_HOOK,
    set_status_exec
);
entry!(
    TAB_SET_STATUS,
    "tab",
    "set-status",
    Some("set-window-status"),
    None,
    "[-t target-window] working|waiting|attention|done",
    TargetKind::Tab,
    AFTER_HOOK,
    set_status_exec
);
entry!(
    LOCK,
    "session",
    "lock",
    Some("lock-session"),
    Some("locks"),
    "[-t target-session]",
    TargetKind::Session,
    AFTER_HOOK,
    lock_exec
);

/// This module's commands.
pub static ENTRIES: &[&CommandEntry] = &[
    &NEW,
    &HAS,
    &ATTACH,
    &KILL,
    &RENAME,
    &LIST,
    &RESTORE,
    &REORDER,
    &SET_STATUS,
    &TAB_SET_STATUS,
    &LOCK,
];

pub fn register(registry: &mut crate::registry::Registry) -> Result<(), String> {
    for e in ENTRIES {
        registry.command(PIECE, e)?;
    }
    Ok(())
}

// ------------------------------------------------------------------ session new, has

fn has_exec(core: &mut Core, item: &mut Item) -> CmdResult {
    let Some(Request::SessionHas(r)) = seams::request(item) else {
        return seams::wrong(item);
    };
    // Finding the target fails if the session isn't there, so this always succeeds.
    match seams::target(core, item, r.target.as_ref(), TargetKind::Session, 0) {
        Some(_) => CmdResult::Normal,
        None => CmdResult::Error,
    }
}

/// A tool's answer to a session new: the session, its current tab and pane
/// (answer_new_session); false if no tool asked.
fn answer_new_session(core: &Core, item: &mut Item, s: SessionId) -> bool {
    if !item.answer_wanted(core) {
        return false;
    }
    let fs = find::from_session(core, s);
    let answer = at_language::SessionNewAnswer {
        session: Some(at_language::SessionId { id: s.0 }),
        tab: fs.tab.map(|t| at_language::TabId { id: t.0 }),
        pane: fs.pane.map(|p| at_language::PaneId { id: p.0 }),
    };
    item.answer(at_language::Answer {
        answer: Some(at_language::answer::Answer::SessionNew(answer)),
    });
    true
}

/// A session size flag: cells, or `-` for the client's (dflt with no client).
fn size_flag(value: &str, client: Option<u32>, dflt: u32, what: &str) -> Result<u32, String> {
    if value == "-" {
        return Ok(client.unwrap_or(dflt));
    }
    seams::strtonum(value, 1, u16::MAX as i64)
        .map(|n| n as u32)
        .map_err(|e| format!("{what} {e}"))
}

/// `default-size`'s `WxH`, as sscanf("%ux%u") reads it.
fn parse_size(text: &str) -> Option<(u32, u32)> {
    let (x, y) = text.split_once('x')?;
    let num = |s: &str| -> Option<u32> {
        let digits: String = s.chars().take_while(|c| c.is_ascii_digit()).collect();
        digits.parse().ok()
    };
    Some((num(x)?, num(y)?))
}

fn new_exec(core: &mut Core, item: &mut Item) -> CmdResult {
    let Some(Request::SessionNew(r)) = seams::request(item) else {
        return seams::wrong(item);
    };
    let Some(target) = seams::target(
        core,
        item,
        r.group_with.as_ref(),
        TargetKind::Session,
        find::CANFAIL,
    ) else {
        return CmdResult::Error;
    };
    let c = item.client;
    let program = r.program.clone().unwrap_or_default();
    let count = program.argv.len();

    if r.group_with.is_some() && (count != 0 || r.tab_name.is_some()) {
        item.error("command or window name given with target");
        return CmdResult::Error;
    }

    let mut newname = None;
    if let Some(tmp) = &r.name {
        let ctx = crate::format::Context {
            client: c,
            ..Default::default()
        };
        let name = crate::format::expand(core, &ctx, tmp);
        match seams::session_check_name(&name) {
            Some(n) => newname = Some(n),
            None => {
                item.error(&format!("invalid session: {name}"));
                return CmdResult::Error;
            }
        }
    }
    if r.attach_existing {
        let existing = match &newname {
            Some(n) => seams::session_find(core, n),
            None => target.session,
        };
        if let Some(s) = existing {
            // A tool has no screen to attach: the session is its answer.
            if c.is_some_and(|c| seams::client_flags(core, c) & cf::TOOL != 0) {
                answer_new_session(core, item, s);
                return CmdResult::Normal;
            }
            let name = core.sessions[&s].name.clone();
            let how = Attach {
                detach_others: r.detach_others,
                hangup_others: r.hangup_others,
                read_only: false,
                cwd: None,
                keep_environment: r.keep_environment,
                flags: r.client_flags.clone(),
            };
            return attach(core, item, Some(&name), &how);
        }
    }
    if let Some(n) = &newname {
        if seams::session_find(core, n).is_some() {
            item.error(&format!("duplicate session: {n}"));
            return CmdResult::Error;
        }
    }

    // Is this going to be part of a session group?
    let group = match r.group_with.as_ref().map(find::target_text) {
        Some(Ok(text)) => Some(text),
        Some(Err(e)) => {
            item.error(&e);
            return CmdResult::Error;
        }
        None => None,
    };
    let groupwith = group.as_ref().and(target.session);
    let mut sg = None;
    let mut prefix = None;
    if let Some(group) = &group {
        sg = match groupwith {
            None => core
                .objects
                .groups
                .contains_key(group)
                .then(|| group.clone()),
            Some(s) => seams::session_group_of(core, s),
        };
        prefix = match (&sg, groupwith) {
            (Some(sg), _) => Some(sg.clone()),
            (None, Some(s)) => Some(core.sessions[&s].name.clone()),
            (None, None) => match seams::session_check_name(group) {
                Some(p) => Some(p),
                None => {
                    item.error(&format!("invalid session group: {group}"));
                    return CmdResult::Error;
                }
            },
        };
    }

    // Detached if there is no client, or a tool's, which has no screen.
    let detached = r.detached || c.is_none_or(|c| seams::client_flags(core, c) & cf::TOOL != 0);
    let already_attached = c
        .and_then(|c| core.client(c))
        .is_some_and(|c| c.session.is_some());

    // The new session's working directory.
    let cwd = match program.working_directory.as_str() {
        "" => seams::client_cwd(core, c, None),
        dir => {
            let ctx = crate::format::Context {
                client: c,
                ..Default::default()
            };
            crate::format::expand(core, &ctx, dir)
        }
    };

    // A new client is checked for nesting, and its terminal settings saved for the
    // session's panes, before its terminal is opened.
    let mut tio = None;
    if !detached && !already_attached {
        let c = c.unwrap();
        if seams::client_check_nested(core, c) {
            item.error("sessions should be nested with care, unset $ORDOS to force");
            return CmdResult::Error;
        }
        tio = seams::client_tio(core, c);
        if let Err(cause) = seams::client_open(core, c) {
            item.error(&format!("open terminal failed: {cause}"));
            return CmdResult::Error;
        }
    }

    // The default session size.
    let client_size = c.and_then(|c| core.client(c)).map(|c| (c.tty.sx, c.tty.sy));
    let mut dsx = 80;
    if let Some(x) = &r.width {
        match size_flag(x, client_size.map(|s| s.0), 80, "width") {
            Ok(n) => dsx = n,
            Err(e) => {
                item.error(&e);
                return CmdResult::Error;
            }
        }
    }
    let mut dsy = 24;
    if let Some(y) = &r.height {
        match size_flag(y, client_size.map(|s| s.1), 24, "height") {
            Ok(n) => dsy = n,
            Err(e) => {
                item.error(&e);
                return CmdResult::Error;
            }
        }
    }

    // The new session's size.
    let (mut sx, mut sy);
    if !detached {
        (sx, sy) = client_size.unwrap_or((0, 0));
        if sy > 0 && crate::options::get_number(core, Place::GlobalSession, "status") != 0 {
            sy -= 1;
        }
    } else {
        match parse_size(crate::options::get_string(
            core,
            Place::GlobalSession,
            "default-size",
        )) {
            None => (sx, sy) = (dsx, dsy),
            Some((x, y)) => {
                (sx, sy) = (x, y);
                if r.width.is_some() {
                    sx = dsx;
                }
                if r.height.is_some() {
                    sy = dsy;
                }
            }
        }
    }
    sx = sx.max(1);
    sy = sy.max(1);

    // Create the new session.
    let mut default_size = None;
    if r.width.is_some() || r.height.is_some() {
        if r.width.is_none() {
            dsx = sx;
        }
        if r.height.is_none() {
            dsy = sy;
        }
        default_size = Some((dsx, dsy));
    }
    let mut env = match c {
        Some(c) if !r.keep_environment => seams::client_environment_for_new(core, c),
        _ => crate::objects::Environment::new(),
    };
    for (name, value) in &program.environment {
        env.put(&format!("{name}={value}"), 0);
    }
    let s = seams::session_create(
        core,
        prefix.as_deref(),
        newname.as_deref(),
        &cwd,
        env,
        default_size,
        tio,
    );
    if r.hidden {
        if let Some(session) = core.sessions.get_mut(&s) {
            session.flags |= crate::objects::session::SESSION_HIDDEN;
        }
    } else {
        seams::status_sessions_changed(core);
    }

    // Spawn the initial window.
    let tc = if detached { None } else { c };
    let dir = (!program.working_directory.is_empty()).then_some(program.working_directory.as_str());
    let first = (count != 0).then_some(&program);
    if let Err(cause) = seams::spawn_first_tab(core, item, s, tc, r.tab_name.as_deref(), first, dir)
    {
        seams::session_destroy(core, s, false, "cmd_new_session_exec");
        item.error(&format!("create window failed: {cause}"));
        return CmdResult::Error;
    }

    // With a target session, it joins a group and takes the group's tabs.
    if let Some(group) = &group {
        let name = match (&sg, groupwith) {
            (Some(sg), _) => sg.clone(),
            (None, Some(with)) => {
                let name = core.sessions[&with].name.clone();
                seams::session_group_add(core, &name, with);
                name
            }
            (None, None) => group.clone(),
        };
        seams::session_group_add(core, &name, s);
        seams::session_group_synchronize_to(core, s);
        if let Some(first) = core.sessions[&s].tabs.keys().next().copied() {
            seams::session_select(core, s, first);
        }
    }
    seams::notify_session(core, "session-created", s);

    // The client takes the new session. A command client that does is told MSG_READY and
    // stays.
    if let (false, Some(c)) = (detached, c) {
        if let Some(flags) = &r.client_flags {
            seams::client_set_flags(core, c, flags);
        }
        if !already_attached {
            seams::client_ready(core, c);
        } else if let Some(client) = seams::client_mut(core, c) {
            if client.session.is_some() {
                client.last_session = client.session;
            }
        }
        seams::client_set_session(core, c, s);
        if !seams::repeating(core, item) {
            seams::client_reset_key_table(core, c);
        }
    }

    // Print if asked.
    if answer_new_session(core, item, s) {
        // A tool's answer is the session.
    } else if r.print {
        let template = r.print_format.as_deref().unwrap_or(NEW_SESSION_TEMPLATE);
        let fs = find::from_session(core, s);
        let ctx = crate::format::Context {
            client: c,
            session: Some(s),
            tab: fs.tab,
            pane: None,
        };
        let line = crate::format::expand(core, &ctx, template);
        item.print(&line);
    }

    if let (false, Some(c)) = (detached, c) {
        if let Some(client) = seams::client_mut(core, c) {
            client.flags |= cf::ATTACHED;
        }
    }
    let fs = find::from_session(core, s);
    if !r.detached {
        item.current = fs;
    }
    Queue::insert_hook(core, Some(item), Some(s), fs, hook("after-session-new"));

    if core.config_finished {
        seams::config_show_causes(core, s);
    }
    CmdResult::Normal
}

fn hook(name: &str) -> crate::command::queue::HookFacts {
    crate::command::queue::HookFacts {
        hook: name.to_string(),
        ..Default::default()
    }
}

// ------------------------------------------------------------------ session attach

/// What a session attach does besides attaching (attach-session's flags).
#[derive(Default)]
pub struct Attach {
    /// -d: other clients on the session detach.
    pub detach_others: bool,
    /// -x: they detach and their parent shells hang up (MSG_DETACHKILL).
    pub hangup_others: bool,
    /// -r: the client is read only and doesn't size the session.
    pub read_only: bool,
    /// -c: the session's working directory, a format.
    pub cwd: Option<String>,
    /// -E: update-environment isn't applied.
    pub keep_environment: bool,
    /// -f: the client's flags.
    pub flags: Option<String>,
}

/// Attaches the item's client to the session (or pane) target text names (cmd_attach_session).
pub fn attach(core: &mut Core, item: &mut Item, tflag: Option<&str>, how: &Attach) -> CmdResult {
    if core.sessions.is_empty() {
        item.error("no sessions");
        return CmdResult::Error;
    }
    let Some(c) = item.client else {
        return CmdResult::Normal;
    };
    if seams::client_check_nested(core, c) {
        item.error("sessions should be nested with care, unset $ORDOS to force");
        return CmdResult::Error;
    }

    let (kind, flags) = match tflag {
        Some(t) if t.contains([':', '.']) => (TargetKind::Pane, 0),
        _ => (TargetKind::Session, find::PREFER_UNATTACHED),
    };
    let Ok(target) = find::find_target(core, item, tflag, kind, flags) else {
        return CmdResult::Error;
    };
    let Some(s) = target.session else {
        return CmdResult::Error;
    };
    if let Some(idx) = target.tab_index {
        if let (Some(p), Some(t)) = (target.pane, target.tab) {
            seams::tab_set_active_pane(core, t, p);
        }
        seams::session_set_current(core, s, idx);
        let current = match target.pane {
            Some(p) => find::from_winlink_pane(core, s, idx, p),
            None => find::from_winlink(core, s, idx),
        };
        if let Some(current) = current {
            item.current = current;
        }
    }

    if let Some(dir) = &how.cwd {
        let ctx = crate::format::Context {
            client: Some(c),
            session: Some(s),
            tab: target.tab,
            pane: target.pane,
        };
        let cwd = crate::format::expand(core, &ctx, dir);
        if let Some(session) = core.sessions.get_mut(&s) {
            session.cwd = cwd;
        }
    }
    if let Some(flags) = &how.flags {
        seams::client_set_flags(core, c, flags);
    }
    let Some(client) = seams::client_mut(core, c) else {
        return CmdResult::Normal;
    };
    if how.read_only {
        client.flags |= cf::READONLY | cf::IGNORESIZE;
    }
    client.last_session = client.session;
    let was_attached = client.session.is_some();

    if !was_attached {
        if let Err(cause) = seams::client_open(core, c) {
            item.error(&format!("open terminal failed: {cause}"));
            return CmdResult::Error;
        }
    }
    if how.detach_others || how.hangup_others {
        let others: Vec<ClientId> = core
            .clients
            .values()
            .filter(|o| o.session == Some(s) && o.id != c)
            .map(|o| o.id)
            .collect();
        for o in others {
            seams::client_detach(core, o, how.hangup_others);
        }
    }
    if !how.keep_environment {
        seams::environment_update(core, Place::Session(s), c, s);
    }
    seams::client_set_session(core, c, s);
    if was_attached {
        if !seams::repeating(core, item) {
            seams::client_reset_key_table(core, c);
        }
    } else {
        seams::client_reset_key_table(core, c);
        seams::client_ready(core, c);
        seams::notify_client(core, "client-attached", c);
        if let Some(client) = seams::client_mut(core, c) {
            client.flags |= cf::ATTACHED;
        }
        seams::key_bindings_client_attached(core, c);
    }

    if core.config_finished {
        seams::config_show_causes(core, s);
    }
    CmdResult::Normal
}

fn attach_exec(core: &mut Core, item: &mut Item) -> CmdResult {
    let Some(Request::SessionAttach(r)) = seams::request(item) else {
        return seams::wrong(item);
    };
    let tflag = match r.target.as_ref().map(find::target_text) {
        Some(Ok(t)) => Some(t),
        Some(Err(e)) => {
            item.error(&e);
            return CmdResult::Error;
        }
        None => None,
    };
    let how = Attach {
        detach_others: r.detach_others,
        hangup_others: r.hangup_others,
        read_only: r.read_only,
        cwd: r.working_directory.clone(),
        keep_environment: r.keep_environment,
        flags: r.client_flags.clone(),
    };
    attach(core, item, tflag.as_deref(), &how)
}

// ------------------------------------------------------------------ session kill

fn kill_exec(core: &mut Core, item: &mut Item) -> CmdResult {
    let Some(Request::Kill(r)) = seams::request(item) else {
        return seams::wrong(item);
    };
    if r.kind != KillKind::KillSession as i32 {
        return seams::wrong(item);
    }
    let Some(target) = seams::target(core, item, r.target.as_ref(), TargetKind::Session, 0) else {
        return CmdResult::Error;
    };
    let Some(s) = target.session else {
        return CmdResult::Error;
    };
    if r.clear_alerts {
        let tabs: Vec<TabId> = core.sessions[&s].tabs.values().map(|wl| wl.tab).collect();
        for wl in core.sessions.get_mut(&s).unwrap().tabs.values_mut() {
            wl.flags &= !crate::objects::session::WINLINK_ALERTFLAGS;
        }
        for t in tabs {
            if let Some(tab) = core.tabs.get_mut(&t) {
                tab.flags &= !crate::objects::tab::TAB_ALERTFLAGS;
            }
        }
        seams::redraw_session(core, s);
    } else if r.all_others {
        let others: Vec<SessionId> = core.sessions.keys().copied().filter(|o| *o != s).collect();
        for o in others {
            if core.sessions.contains_key(&o) {
                seams::destroy_session_clients(core, o);
                seams::session_destroy(core, o, true, "cmd_kill_session_exec");
            }
        }
    } else {
        seams::destroy_session_clients(core, s);
        seams::session_destroy(core, s, true, "cmd_kill_session_exec");
    }
    CmdResult::Normal
}

// ------------------------------------------------------------------ session rename

fn rename_exec(core: &mut Core, item: &mut Item) -> CmdResult {
    let Some(Request::SessionRename(r)) = seams::request(item) else {
        return seams::wrong(item);
    };
    let Some(target) = seams::target(core, item, r.target.as_ref(), TargetKind::Session, 0) else {
        return CmdResult::Error;
    };
    let Some(s) = target.session else {
        return CmdResult::Error;
    };
    let tmp = seams::expand_from_target(core, item, &r.name);
    let Some(newname) = seams::session_check_name(&tmp) else {
        item.error(&format!("invalid session: {tmp}"));
        return CmdResult::Error;
    };
    if newname == core.sessions[&s].name {
        return CmdResult::Normal;
    }
    if seams::session_find(core, &newname).is_some() {
        item.error(&format!("duplicate session: {newname}"));
        return CmdResult::Error;
    }
    core.sessions.get_mut(&s).unwrap().name = newname;
    seams::status_session(core, s);
    seams::notify_session(core, "session-renamed", s);
    CmdResult::Normal
}

// ------------------------------------------------------------------ session list

/// The order a List names, None for its default.
pub fn order(list: &at_language::List) -> Option<&str> {
    (!list.order.is_empty()).then_some(list.order.as_str())
}

/// One object of a list command: printed with the template, or a tool's record; skipped
/// when the filter is false. `records` gathers a tool's.
pub fn list_one(
    core: &Core,
    item: &mut Item,
    list: &at_language::List,
    ctx: &crate::format::Context,
    vars: &[(&str, String)],
    template: &str,
    records: &mut Option<Vec<at_language::Record>>,
) {
    if let Some(filter) = &list.filter {
        let expanded = seams::format_expand_with(core, ctx, vars, filter, false, false);
        if !seams::format_true(&expanded) {
            return;
        }
    }
    match records {
        Some(records) => records.push(seams::format_record(core, ctx, &list.fields)),
        None => {
            let template = list.format.as_deref().unwrap_or(template);
            let line = seams::format_expand_with(core, ctx, vars, template, false, false);
            item.print(&line);
        }
    }
}

/// A list command's start: whether a tool takes its records (answer_list).
pub fn list_records(core: &Core, item: &Item) -> Option<Vec<at_language::Record>> {
    item.answer_wanted(core).then(Vec::new)
}

/// A list command's end: a tool's records as its answer.
pub fn list_answer(item: &mut Item, records: Option<Vec<at_language::Record>>) {
    if let Some(records) = records {
        item.answer(at_language::Answer {
            answer: Some(at_language::answer::Answer::Records(at_language::Records {
                records,
            })),
        });
    }
}

fn list_exec(core: &mut Core, item: &mut Item) -> CmdResult {
    let Some(Request::List(r)) = seams::request(item) else {
        return seams::wrong(item);
    };
    if r.kind != ListKind::ListSessions as i32 {
        return seams::wrong(item);
    }
    let mut records = list_records(core, item);
    for (i, s) in seams::sort_sessions(core, order(&r), r.reverse)
        .into_iter()
        .enumerate()
    {
        let ctx = crate::format::Context {
            client: item.client,
            session: Some(s),
            ..Default::default()
        };
        let vars = [("line", i.to_string())];
        list_one(
            core,
            item,
            &r,
            &ctx,
            &vars,
            LIST_SESSIONS_TEMPLATE,
            &mut records,
        );
    }
    list_answer(item, records);
    CmdResult::Normal
}

// ------------------------------------------------------------------ session restore

fn restore_exec(core: &mut Core, item: &mut Item) -> CmdResult {
    let Some(Request::SessionRestore(r)) = seams::request(item) else {
        return seams::wrong(item);
    };
    if r.files.is_empty() {
        let status = seams::restore_status(core);
        if !status.is_empty() {
            item.print(&status);
        } else if let Some(last) = seams::restore_last(core) {
            item.print(&format!("no restore running; last {last}"));
        } else {
            item.print("no restore running");
        }
        return CmdResult::Normal;
    }

    // The steps can't run until a hook's program running this client ends, so a client
    // that is one doesn't wait for them.
    let wait = item
        .client
        .is_some_and(|c| !seams::job_holds_queue(core, c));
    let tc = item
        .target_client
        .filter(|c| !r.detached && core.client(*c).is_some_and(|c| c.session.is_some()));
    if let Err(cause) = seams::restore(core, &r.files, tc, wait.then_some(item.id)) {
        item.error(&cause);
        return CmdResult::Error;
    }
    if wait {
        CmdResult::Wait
    } else {
        CmdResult::Normal
    }
}

// ------------------------------------------------------------------ session reorder

/// Where reorder puts a session.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Place2 {
    Front,
    Back,
    Forward,
    Backward,
    /// Before (or with `after`, after) another session.
    At(SessionId, bool),
}

/// A place's name (front, back, forward, backward).
pub fn place_from_name(name: &str) -> Option<Place2> {
    match name {
        "front" => Some(Place2::Front),
        "back" => Some(Place2::Back),
        "forward" => Some(Place2::Forward),
        "backward" => Some(Place2::Backward),
        _ => None,
    }
}

/// The sessions row with `s` moved to `place`; `row` holds `s`.
pub fn reorder_row(row: &[SessionId], s: SessionId, place: Place2) -> Vec<SessionId> {
    let n = row.len();
    let from = row
        .iter()
        .position(|x| *x == s)
        .expect("the session is in the sessions row");
    let mut l: Vec<SessionId> = row.iter().copied().filter(|x| *x != s).collect();
    let to = match place {
        Place2::Front => 0,
        Place2::Back => n - 1,
        Place2::Forward => from.saturating_sub(1),
        Place2::Backward => {
            if from == n - 1 {
                from
            } else {
                from + 1
            }
        }
        Place2::At(t, after) => {
            let mut to = l.iter().position(|x| *x == t).unwrap_or(n - 1).min(n - 1);
            if after {
                to += 1;
            }
            to
        }
    };
    l.insert(to.min(l.len()), s);
    l
}

/// A typed target naming a session by its number.
pub fn session_target(s: SessionId) -> at_language::Target {
    at_language::Target {
        target: Some(at_language::target::Target::Session(
            at_language::SessionId { id: s.0 },
        )),
    }
}

/// The menu of places for a session (or, with none, the one the pick runs in), as a typed
/// menu open: what reorder with no place opens, and the palette shows as a folder
/// (cmd_reorder_session_menu).
pub fn reorder_menu(source: Option<at_language::Target>) -> at_language::MenuOpen {
    let item = |name: &str, key: &str, place: &str| at_language::MenuItem {
        name: name.to_string(),
        key: key.to_string(),
        action: Some(at_language::Action {
            action: Some(at_language::action::Action::Request(Box::new(
                at_language::Request {
                    request: Some(Request::SessionReorder(at_language::SessionReorder {
                        source: source.clone(),
                        place: Some(place.to_string()),
                        ..Default::default()
                    })),
                },
            ))),
        }),
    };
    at_language::MenuOpen {
        title: Some(" reorder session ".to_string()),
        x: Some("C".to_string()),
        y: Some("C".to_string()),
        items: vec![
            item("Front", "f", "front"),
            item("Forward", "w", "forward"),
            item("Backward", "s", "backward"),
            item("Back", "b", "back"),
        ],
        ..Default::default()
    }
}

fn reorder_exec(core: &mut Core, item: &mut Item) -> CmdResult {
    let Some(Request::SessionReorder(r)) = seams::request(item) else {
        return seams::wrong(item);
    };
    let Some(source) = seams::source(core, item, r.source.as_ref(), TargetKind::Session, 0) else {
        return CmdResult::Error;
    };
    let Some(s) = source.session else {
        return CmdResult::Error;
    };
    let where_ = r.place.as_deref();

    if r.after && r.before {
        item.error("-a and -b cannot be used together");
        return CmdResult::Error;
    }
    if let Some(w) = where_ {
        if r.target.is_some() || r.after || r.before {
            item.error(&format!("{w} cannot be used with -t, -a or -b"));
            return CmdResult::Error;
        }
    }
    if where_.is_none() && r.target.is_none() {
        if r.after || r.before {
            item.error("-a and -b need -t");
            return CmdResult::Error;
        }
        let menu = Request::MenuOpen(reorder_menu(Some(session_target(s))));
        Queue::insert_after(core, item, vec![Action::Request(menu)]);
        return CmdResult::Normal;
    }

    let place = match where_ {
        Some(w) => match place_from_name(w) {
            Some(p) => p,
            None => {
                item.error(&format!("unknown place: {w}"));
                return CmdResult::Error;
            }
        },
        None => {
            let Some(target) = seams::target(core, item, r.target.as_ref(), TargetKind::Session, 0)
            else {
                return CmdResult::Error;
            };
            let Some(t) = target.session else {
                return CmdResult::Error;
            };
            if t == s {
                return CmdResult::Normal;
            }
            Place2::At(t, r.after)
        }
    };

    let row = seams::sort_sessions(core, Some("index"), false);
    if !row.contains(&s) {
        panic!("session {} not in the sessions row", core.sessions[&s].name);
    }
    let l = reorder_row(&row, s, place);
    for (i, id) in l.iter().enumerate() {
        if let Some(session) = core.sessions.get_mut(id) {
            session.order = i as u32;
        }
    }
    core.objects.next_session_order = l.len() as u32;
    let attached: Vec<ClientId> = core
        .clients
        .values()
        .filter(|c| c.session.is_some())
        .map(|c| c.id)
        .collect();
    for c in attached {
        seams::status_client(core, c);
    }
    CmdResult::Normal
}

// ------------------------------------------------------------------ set-status

/// A Claude state's option value; None for done, which removes it.
fn status_value(status: i32) -> Result<Option<&'static str>, ()> {
    match WorkStatus::try_from(status) {
        Ok(WorkStatus::Working) => Ok(Some("working")),
        Ok(WorkStatus::Waiting) => Ok(Some("waiting")),
        Ok(WorkStatus::Attention) => Ok(Some("attention")),
        Ok(WorkStatus::Done) => Ok(None),
        _ => Err(()),
    }
}

/// Sets or removes a tab's @claude (cmd_set_status_window).
fn set_status_tab(core: &mut Core, t: TabId, state: Option<&str>) {
    match state {
        None => {
            let own = core
                .tabs
                .get(&t)
                .is_some_and(|w| w.options.get_only(SET_STATUS_OPTION).is_some());
            if own {
                let _ =
                    crate::options::remove_or_default(core, Place::Tab(t), SET_STATUS_OPTION, None);
            }
        }
        Some(state) => {
            crate::options::set_string(core, Place::Tab(t), SET_STATUS_OPTION, false, state)
        }
    }
}

fn set_status_exec(core: &mut Core, item: &mut Item) -> CmdResult {
    let (status, t, kind) = match seams::request(item) {
        Some(Request::TabSetStatus(r)) => (r.status, r.target, TargetKind::Tab),
        Some(Request::SessionSetStatus(r)) => (r.status, r.target, TargetKind::Session),
        _ => return seams::wrong(item),
    };
    let Some(target) = seams::target(core, item, t.as_ref(), kind, 0) else {
        return CmdResult::Error;
    };
    let Ok(state) = status_value(status) else {
        // As a person writes a status: its word in lower case, or the number a tool sent.
        let name = WorkStatus::try_from(status).map_or_else(
            |_| status.to_string(),
            |w| {
                w.as_str_name()
                    .trim_start_matches("WORK_STATUS_")
                    .to_ascii_lowercase()
            },
        );
        item.error(&format!(
            "unknown status {name}: working, waiting, attention or done"
        ));
        return CmdResult::Error;
    };
    let tabs: Vec<TabId> = match kind {
        TargetKind::Tab => target.tab.into_iter().collect(),
        _ => target
            .session
            .and_then(|s| core.sessions.get(&s))
            .map(|s| s.tabs.values().map(|wl| wl.tab).collect())
            .unwrap_or_default(),
    };
    for t in tabs {
        set_status_tab(core, t, state);
    }
    crate::options::push_changes(core, SET_STATUS_OPTION);
    CmdResult::Normal
}

/// The tab a client is looking at: the current one of a client with focus (window_seen_by).
fn tab_seen_by(core: &Core, c: &crate::server::client::Client) -> Option<TabId> {
    let s = core.sessions.get(&c.session?)?;
    let t = s.current_tab()?;
    if c.flags & (cf::SUSPENDED | cf::EXIT | cf::CONTROL) != 0 {
        return None;
    }
    if c.flags & cf::FOCUSED == 0 {
        return None;
    }
    Some(t)
}

/// Whether any client is looking at a tab (window_seen).
pub fn tab_seen(core: &Core, t: TabId) -> bool {
    core.clients
        .values()
        .any(|c| tab_seen_by(core, c) == Some(t))
}

/// Clears attention from every tab a client is looking at (window_status_seen).
pub fn status_seen(core: &mut Core) {
    let seen: Vec<TabId> = core
        .clients
        .values()
        .filter_map(|c| tab_seen_by(core, c))
        .collect();
    for t in seen {
        let attention = core
            .tabs
            .get(&t)
            .and_then(|w| w.options.get_only(SET_STATUS_OPTION))
            .is_some_and(|_| {
                crate::options::get_string(core, Place::Tab(t), SET_STATUS_OPTION) == "attention"
            });
        if attention {
            let _ = crate::options::remove_or_default(core, Place::Tab(t), SET_STATUS_OPTION, None);
            seams::status_tab(core, t);
        }
    }
}

// ------------------------------------------------------------------ session lock

fn lock_exec(core: &mut Core, item: &mut Item) -> CmdResult {
    let Some(Request::SessionLock(r)) = seams::request(item) else {
        return seams::wrong(item);
    };
    let Some(target) = seams::target(core, item, r.target.as_ref(), TargetKind::Session, 0) else {
        return CmdResult::Error;
    };
    if let Some(s) = target.session {
        seams::lock_session(core, s);
    }
    seams::recalculate_sizes(core, false);
    CmdResult::Normal
}

#[cfg(test)]
mod tests {
    use super::*;

    fn ids(v: &[u32]) -> Vec<SessionId> {
        v.iter().map(|n| SessionId(*n)).collect()
    }

    #[test]
    fn reorder_moves_a_session_as_the_c_does() {
        let row = ids(&[1, 2, 3, 4]);
        let s = SessionId(3);
        assert_eq!(reorder_row(&row, s, Place2::Front), ids(&[3, 1, 2, 4]));
        assert_eq!(reorder_row(&row, s, Place2::Back), ids(&[1, 2, 4, 3]));
        assert_eq!(reorder_row(&row, s, Place2::Forward), ids(&[1, 3, 2, 4]));
        assert_eq!(reorder_row(&row, s, Place2::Backward), ids(&[1, 2, 4, 3]));
        // Already first or last: forward and backward stay.
        assert_eq!(reorder_row(&row, SessionId(1), Place2::Forward), row);
        assert_eq!(reorder_row(&row, SessionId(4), Place2::Backward), row);
        // Before or after another.
        assert_eq!(
            reorder_row(&row, s, Place2::At(SessionId(1), false)),
            ids(&[3, 1, 2, 4])
        );
        assert_eq!(
            reorder_row(&row, s, Place2::At(SessionId(1), true)),
            ids(&[1, 3, 2, 4])
        );
        assert_eq!(
            reorder_row(&row, SessionId(1), Place2::At(SessionId(4), true)),
            ids(&[2, 3, 4, 1])
        );
        assert_eq!(
            reorder_row(&row, SessionId(4), Place2::At(SessionId(2), false)),
            ids(&[1, 4, 2, 3])
        );
    }

    #[test]
    fn places_by_name() {
        assert_eq!(place_from_name("front"), Some(Place2::Front));
        assert_eq!(place_from_name("backward"), Some(Place2::Backward));
        assert_eq!(place_from_name("Front"), None);
        assert_eq!(place_from_name("up"), None);
    }

    #[test]
    fn the_reorder_menu_runs_typed_reorders() {
        let menu = reorder_menu(Some(session_target(SessionId(7))));
        assert_eq!(menu.title.as_deref(), Some(" reorder session "));
        let keys: Vec<&str> = menu.items.iter().map(|i| i.key.as_str()).collect();
        assert_eq!(keys, ["f", "w", "s", "b"]);
        let at_language::action::Action::Request(r) = menu.items[2]
            .action
            .as_ref()
            .unwrap()
            .action
            .as_ref()
            .unwrap()
        else {
            panic!("a request");
        };
        let Some(Request::SessionReorder(r)) = &r.request else {
            panic!("a reorder")
        };
        assert_eq!(r.place.as_deref(), Some("backward"));
        assert_eq!(find::target_text(r.source.as_ref().unwrap()).unwrap(), "$7");
        assert!(reorder_menu(None).items.iter().all(|i| {
            matches!(i.action.as_ref().unwrap().action.as_ref().unwrap(),
                at_language::action::Action::Request(r) if matches!(&r.request, Some(Request::SessionReorder(x)) if x.source.is_none()))
        }));
    }

    #[test]
    fn sizes_read_as_the_c_reads_them() {
        assert_eq!(size_flag("-", Some(120), 80, "width"), Ok(120));
        assert_eq!(size_flag("-", None, 80, "width"), Ok(80));
        assert_eq!(size_flag("100", None, 80, "width"), Ok(100));
        assert_eq!(
            size_flag("0", None, 80, "width"),
            Err("width too small".to_string())
        );
        assert_eq!(
            size_flag("70000", None, 80, "height"),
            Err("height too large".to_string())
        );
        assert_eq!(
            size_flag("x", None, 80, "width"),
            Err("width invalid".to_string())
        );
        assert_eq!(parse_size("80x24"), Some((80, 24)));
        assert_eq!(parse_size("80x"), None);
        assert_eq!(parse_size("200x50junk"), Some((200, 50)));
    }

    #[test]
    fn statuses_and_their_values() {
        assert_eq!(
            status_value(WorkStatus::Working as i32),
            Ok(Some("working"))
        );
        assert_eq!(
            status_value(WorkStatus::Attention as i32),
            Ok(Some("attention"))
        );
        assert_eq!(status_value(WorkStatus::Done as i32), Ok(None));
        assert_eq!(status_value(WorkStatus::None as i32), Err(()));
    }

    fn set_status(
        core: &mut Core,
        t: Option<at_language::Target>,
        status: WorkStatus,
        tab: bool,
    ) -> (CmdResult, Vec<crate::command::queue::Out>) {
        let request = if tab {
            Request::TabSetStatus(at_language::TabSetStatus {
                target: t,
                status: status as i32,
            })
        } else {
            Request::SessionSetStatus(at_language::SessionSetStatus {
                target: t,
                status: status as i32,
            })
        };
        let entry = if tab { &TAB_SET_STATUS } else { &SET_STATUS };
        let mut item = Item::with_entry(entry, request);
        let r = (entry.exec)(core, &mut item);
        (r, std::mem::take(&mut item.out))
    }

    #[test]
    fn an_unknown_status_is_refused_with_the_c_words() {
        let mut core = crate::command::testing::core();
        let s = crate::command::testing::session(&mut core, 0, "a", 1);
        crate::command::testing::tab(&mut core, s, 1, 1, "w", 1, 1);
        let t = Some(at_language::Target {
            target: Some(at_language::target::Target::Session(
                at_language::SessionId { id: 0 },
            )),
        });
        let (r, out) = set_status(&mut core, t, WorkStatus::None, false);
        assert_eq!(r, CmdResult::Error);
        assert_eq!(
            out,
            [crate::command::queue::Out::Error(
                "unknown status none: working, waiting, attention or done".to_string()
            )]
        );
    }
}
