//! Every call S10 makes into another area, in one place (as options/seams.rs is for S4): what
//! session-set.c and server-upgrade.c reached directly in server.c, server-client.c and log.c
//! (S6), window.c, layout-custom.c and job.c (S3), cmd-wait-for.c (S7c), menu.c and status.c
//! (S8b), input.c (S2), window-copy.c (S8a), tty.c (S9), the flight record (R4) and the OS
//! (P1). One still `todo!` is an area that hasn't landed on ord-45-rust yet, switched to that
//! area's function when it does.

use super::handover::{Reader, Writer};
use crate::ids::*;
use crate::server::client::flags::*;

/// log_debug (S6).
pub fn log_debug(text: &str) {
    crate::objects::log_debug(text);
}

/// log_message: a line in the world's log, with its fields (S6).
pub fn log_message(message: &str, fields: &[(&str, &str)]) {
    crate::options::seams::log_message(message, fields);
}

/// log_event: a step of the move in the world's log (S6).
pub fn log_event(message: &str, fields: &[(&str, &str)]) {
    log_message(message, fields);
}

/// server_add_message: a line in the server's message log (S6, through the queue's outlet).
pub fn add_message(core: &mut crate::Core, text: &str) {
    match core.queue.outlet {
        Some(outlet) => (outlet.message)(core, text),
        None => core
            .queue
            .undelivered
            .push(crate::command::queue::Undelivered::Message(
                text.to_string(),
            )),
    }
}

/// The server's socket path (S6: socket_path).
pub fn socket_path(core: &crate::Core) -> String {
    core.server.socket_path.clone()
}

/// status_message_set on a client: `delay` -1 is display-time, 0 until a key, else
/// milliseconds (S8b).
pub fn status_message(
    core: &mut crate::Core,
    client: ClientId,
    text: &str,
    delay: i64,
    ignore_keys: bool,
) {
    crate::ui::status::message_set(core, Some(client), delay, false, ignore_keys, false, text);
}

/// A tab's layout as text, its unzoomed one when `saved` (S3: layout_dump).
pub fn layout_dump(core: &crate::Core, tab: TabId, saved: bool) -> String {
    let Some(w) = core.tab(tab) else {
        return String::new();
    };
    let root = if saved {
        w.layout.saved_root
    } else {
        w.layout.root
    };
    root.and_then(|r| crate::objects::layout_custom::dump(core, tab, r))
        .unwrap_or_default()
}

/// Is a tab closing (S3: window_closing)?
pub fn tab_closing(core: &crate::Core, tab: TabId) -> bool {
    crate::objects::tab::closing(core, tab)
}

/// Is a client one a hook's program (a job holding the global queue) runs (S3:
/// job_holds_queue, by the client's environment)?
pub fn holds_queue(core: &crate::Core, client: Option<ClientId>) -> bool {
    let env = client.and_then(|c| core.client(c)).map(|c| &c.environment);
    crate::objects::job::holds_queue(core, env)
}

/// cmd_wait_for_latch: a channel that stays signalled while `on` (S7c).
pub fn channel_latch(core: &mut crate::Core, channel: &str, on: bool) {
    crate::commands::channel::latch(core, channel, on);
}

/// The programs panes run now, one look at the process table for all (P1:
/// win32_pane_commands; elsewhere each pane's terminal's foreground process).
pub fn pane_commands(core: &crate::Core, panes: &[PaneId]) -> Vec<Option<String>> {
    #[cfg(windows)]
    {
        let pids: Vec<u32> = panes
            .iter()
            .map(|p| core.pane(*p).and_then(|wp| wp.pid).unwrap_or(0))
            .collect();
        ordos_platform::jobs::pane_commands(&pids)
    }
    #[cfg(not(windows))]
    {
        panes
            .iter()
            .map(|p| {
                core.pane(*p)
                    .and_then(|wp| wp.pty.as_ref())
                    .and_then(|t| t.current_command())
            })
            .collect()
    }
}

/// The folder a pane's program is in (P1: osdep_get_cwd), or None.
pub fn pane_folder(core: &crate::Core, pane: PaneId) -> Option<String> {
    let wp = core.panes.get(&pane)?;
    if let Some(f) = wp.pty.as_ref().and_then(|t| t.current_folder()) {
        return Some(f.to_string_lossy().into_owned());
    }
    ordos_platform::process_folder(wp.pid?).map(|p| p.to_string_lossy().into_owned())
}

/// Is Windows ending this session (GetSystemMetrics(SM_SHUTTINGDOWN), P1)? Never elsewhere.
pub fn shutting_down() -> bool {
    ordos_platform::system::shutting_down()
}

/// How the server before this one ended (the flight record's answer, R4).
pub use crate::registry::EndingHow as Ending;

/// ending_ended: how the server with `pid`, last seen at `seen` (unix seconds), ended, with
/// its report and its crash text; unknown with no flight record registered.
pub fn ending_ended(
    core: &crate::Core,
    pid: i64,
    seen: i64,
) -> (Ending, Option<String>, Option<String>) {
    match &core.registry.flight {
        Some(f) => (f.ended)(pid as u32, seen),
        None => (Ending::Unknown, None, None),
    }
}

/// ending_signed_in: when this sign-in began (unix seconds), 0 if that can't be told.
pub fn ending_signed_in(core: &crate::Core) -> i64 {
    core.registry.flight.as_ref().map_or(0, |f| (f.signed_in)())
}

/// A client that can show a menu: it has a session, shows no overlay, and isn't a control
/// client, dead, exiting or suspended.
pub fn client_can_show(core: &crate::Core, client: ClientId) -> bool {
    core.client(client).is_some_and(|c| {
        c.session.is_some()
            && c.overlay.is_none()
            && c.flags & (CLIENT_CONTROL | CLIENT_DEAD | CLIENT_EXIT | CLIENT_SUSPENDED) == 0
    })
}

/// A client attached to a session and not a control client.
pub fn client_shows_session(core: &crate::Core, client: ClientId) -> bool {
    core.client(client)
        .is_some_and(|c| c.session.is_some() && c.flags & CLIENT_CONTROL == 0)
}

/// Is a client dead (CLIENT_DEAD)?
pub fn client_dead(core: &crate::Core, client: ClientId) -> bool {
    core.client(client)
        .is_some_and(|c| c.flags & CLIENT_DEAD != 0)
}

/// server_client_set_session (S6).
pub fn set_client_session(core: &mut crate::Core, client: ClientId, session: SessionId) {
    crate::server::client::set_session(core, client, Some(session));
}

/// server_client_clear_overlay (S6).
pub fn clear_overlay(core: &mut crate::Core, client: ClientId) {
    crate::server::client::clear_overlay(core, client);
}

/// Shows a built-in menu on a client, centred, with no command item (a timer's): a pick runs
/// its entry's action for the client; a menu closed without a pick calls `closed` with the
/// client. Err when the client is too small for it (S8b: ui::menu::show).
pub fn show_menu(
    core: &mut crate::Core,
    client: ClientId,
    title: &str,
    entries: Vec<crate::ui::menu::MenuEntry>,
    closed: fn(&mut crate::Core, ClientId),
) -> Result<(), ()> {
    crate::ui::menu::show(core, client, title, entries, closed)
}

/// A unix time as local time through strftime (S4: format::time).
pub fn strftime_local(fmt: &str, t: i64) -> String {
    crate::format::time::strftime(fmt, &crate::format::time::localtime(t))
}

/// A unix time's local year and day of the year (S4: format::time::localtime).
pub fn local_year_day(t: i64) -> (i32, i32) {
    let tm = crate::format::time::localtime(t);
    (tm.year, tm.yday)
}

/// A word quoted so the parser reads it back as itself (S5: args_escape).
pub fn escape(word: &str) -> String {
    crate::command::parse::escape(word)
}

/// A command line's words, as the parser reads them (S5/L1: the language's words split).
pub fn split(text: &str) -> Result<Vec<String>, String> {
    at_language::words::split(text)
}

// ---------------------------------------------------------------------------- the move's

/// The new build's process, which handles are copied into.
fn child_process(core: &crate::Core) -> Result<ordos_platform::process::Process, String> {
    let pid = core
        .restore
        .handover
        .child
        .pid
        .ok_or("no new build to hand over to")?;
    ordos_platform::process::Process::open(pid)
        .map_err(|e| format!("can't open process {pid}: {e}"))
}

/// win32_pty_export: a stopped pane's terminal copied into the new build (P1).
pub fn export_pty(
    core: &crate::Core,
    pty: &ordos_platform::pty::Pty,
) -> Result<ordos_platform::pty::Handoff, String> {
    let child = child_process(core)?;
    pty.export(&child).map_err(|e| e.to_string())
}

/// win32_pty_import: a pane's terminal the old build handed over, not read until resumed (P1).
pub fn import_pty(
    core: &crate::Core,
    pane: PaneId,
    h: &ordos_platform::pty::Handoff,
) -> std::io::Result<ordos_platform::pty::Pty> {
    ordos_platform::pty::Pty::import(Source::Pane(pane).encode(), h, core.reactor.sender())
}

/// input_upgrade_save: a pane's parser as one object, None if it has none (S2:
/// InputParser::handover_save).
pub fn input_save(core: &crate::Core, pane: PaneId) -> Option<Vec<u8>> {
    let wp = core.pane(pane)?;
    let ictx = wp.input.as_ref()?;
    let mut w = crate::screen::wire::W::new();
    ictx.handover_save(&mut w, wp.base.hyperlinks.as_ref());
    Some(w.0)
}

/// input_upgrade_restore: a pane's parser made and read from its object (S2).
pub fn input_restore(
    core: &mut crate::Core,
    pane: PaneId,
    r: &mut Reader<'_>,
) -> Result<(), String> {
    // input_init, then the object read through S2's reader where this one stands.
    let wp = core.panes.get_mut(&pane).ok_or_else(|| r.fail())?;
    let mut ictx = crate::input::InputParser::new();
    let mut o = crate::screen::wire::R::new(r.rest());
    let before = o.left();
    ictx.handover_restore(&mut o, wp.base.hyperlinks.as_ref());
    if o.error {
        return Err(r.fail());
    }
    r.at += before - o.left();
    wp.input = Some(ictx);
    Ok(())
}

/// window_copy_upgrade_carries (S8a: ui::copy::upgrade::carries).
pub fn copy_carries(core: &crate::Core, pane: PaneId) -> bool {
    crate::ui::copy::upgrade::carries(core, pane)
}

/// The name of the mode a pane is in (its first mode's).
pub fn mode_name(core: &crate::Core, pane: PaneId) -> String {
    core.pane(pane)
        .and_then(|wp| wp.modes.first())
        .map_or_else(String::new, |m| m.name().to_string())
}

/// window_copy_upgrade_save (S8a: ui::copy::upgrade::save).
pub fn copy_save(core: &crate::Core, w: &mut Writer, pane: PaneId) {
    crate::ui::copy::upgrade::save(core, w, pane);
}

/// window_copy_upgrade_read (S8a: ui::copy::upgrade::read), held until the tab is whole.
pub fn copy_read(
    core: &crate::Core,
    r: &mut Reader<'_>,
    pane: PaneId,
) -> Result<Option<Box<dyn std::any::Any>>, String> {
    Ok(crate::ui::copy::upgrade::read(core, r, pane)?
        .map(|p| Box::new(p) as Box<dyn std::any::Any>))
}

/// window_copy_upgrade_apply (S8a: ui::copy::upgrade::apply).
pub fn copy_apply(core: &mut crate::Core, pane: PaneId, pending: Box<dyn std::any::Any>) {
    match pending.downcast::<crate::ui::copy::upgrade::Pending>() {
        Ok(p) => crate::ui::copy::upgrade::apply(core, pane, *p),
        Err(_) => log_debug(&format!("upgrade: {pane}'s carried mode isn't copy mode's")),
    }
}

/// When a tab was last named automatically, as a time the record carries.
pub fn name_time(core: &crate::Core, tab: TabId) -> Option<std::time::SystemTime> {
    let at = core.tab(tab)?.name_time?;
    std::time::SystemTime::now().checked_sub(at.elapsed())
}

/// The same, set from the record.
pub fn set_name_time(core: &mut crate::Core, tab: TabId, t: Option<std::time::SystemTime>) {
    let at = t.and_then(|t| {
        let ago = std::time::SystemTime::now()
            .duration_since(t)
            .unwrap_or_default();
        std::time::Instant::now().checked_sub(ago)
    });
    if let Some(w) = core.tabs.get_mut(&tab) {
        w.name_time = at;
    }
}

/// status_sessions_changed: the sessions row is drawn again (S8b).
pub fn sessions_changed(core: &mut crate::Core) {
    crate::ui::status::sessions_changed(core);
}

/// The flags a client's record carries (UPGRADE_CLIENT_FLAGS).
pub const UPGRADE_CLIENT_FLAGS: u64 = CLIENT_UTF8
    | CLIENT_CONTROL
    | CLIENT_CONTROLCONTROL
    | CLIENT_READONLY
    | CLIENT_IGNORESIZE
    | CLIENT_FOCUSED
    | CLIENT_STATUSOFF
    | CLIENT_CONTROL_NOOUTPUT
    | CLIENT_DEFAULTSOCKET
    | CLIENT_STARTSERVER
    | CLIENT_NOSTARTSERVER
    | CLIENT_NOFORK
    | CLIENT_ACTIVEPANE
    | CLIENT_CONTROL_PAUSEAFTER
    | CLIENT_CONTROL_WAITEXIT
    | CLIENT_NO_DETACH_ON_DESTROY
    | CLIENT_LOGIN
    | CLIENT_LOWTRUST
    | CLIENT_CELLS
    | CLIENT_TOOL;

/// enum client_theme's numbers as the record carries them.
fn theme_number(t: crate::server::client::Theme) -> u32 {
    use crate::server::client::Theme;
    match t {
        Theme::Unknown => 0,
        Theme::Light => 1,
        Theme::Dark => 2,
    }
}
fn theme_from_number(n: u32) -> crate::server::client::Theme {
    use crate::server::client::Theme;
    match n {
        1 => Theme::Light,
        2 => Theme::Dark,
        _ => Theme::Unknown,
    }
}

/// An unset string the C kept as NULL (before identify).
fn text_or_none(s: &str) -> Option<String> {
    (!s.is_empty()).then(|| s.to_string())
}

/// Before the hand-over, which holds the loop from here on: every client's connection
/// stops being read, so what a client sends waits on its connection for the new build. A
/// frame its reader already handed the loop and the loop hasn't handled would be lost with
/// this build, so then every client is read again and the move waits a pass: why, or None.
pub fn quiet_clients(core: &mut crate::Core) -> Option<String> {
    // No connection is accepted either: one being accepted, or given to the loop and not yet
    // handled, holds the move a pass like a client's frame.
    let connecting = core.server.listener.as_mut().is_some_and(|l| l.pause());
    let clients: Vec<ClientId> = core.clients.keys().copied().collect();
    let mut sending = connecting.then(|| "a client is connecting".to_string());
    for &c in &clients {
        let Some(cl) = core.clients.get_mut(&c) else {
            continue;
        };
        let name = cl.name.clone();
        let Some(peer) = cl.peer.as_mut() else {
            continue;
        };
        peer.conn.stop_reading();
        if sending.is_none() && peer.conn.frames_waiting() {
            sending = Some(format!("client {name} is sending"));
        }
    }
    if sending.is_some() {
        if let Some(l) = core.server.listener.as_mut() {
            l.resume();
        }
        for c in clients {
            if let Some(peer) = core.clients.get_mut(&c).and_then(|cl| cl.peer.as_mut()) {
                let _ = peer.conn.resume_reading();
            }
        }
    }
    sending
}

/// A client's record, its connection copied into the new build (upgrade_save_client).
///
/// The C kept a client's terminal on a descriptor of its own (Windows: the tty channel's
/// socket); here every client's terminal rides its connection, so the record's terminal slot
/// is always empty and a terminal client says so with CLIENT_TERMINAL among its flags, which
/// the C's mask left out (nothing else in the record changes).
pub fn client_record(
    core: &mut crate::Core,
    client: ClientId,
) -> Result<super::upgrade::ClientRecord, ()> {
    let to = core.restore.handover.child.pid.ok_or(())?;
    // This build stops reading it first: what the client sends from here is the new build's,
    // and no read may be pending when this process ends (it would reset the connection).
    if let Some(peer) = core
        .clients
        .get_mut(&client)
        .and_then(|cl| cl.peer.as_mut())
    {
        peer.conn.stop_reading();
    }
    let cl = core.client(client).ok_or(())?;
    let conn = &cl.peer.as_ref().ok_or(())?.conn;
    let exported = conn
        .export(to)
        .map_err(|e| log_debug(&format!("client {}: can't export: {e}", client.0)))?;
    let mut rec = super::upgrade::ClientRecord::default();
    if cfg!(windows) {
        rec.peer = exported;
    } else {
        let fd: u32 = std::str::from_utf8(&exported)
            .ok()
            .and_then(|s| s.parse().ok())
            .ok_or(())?;
        rec.peer_fd = fd;
    }
    let mut flags = cl.flags & UPGRADE_CLIENT_FLAGS;
    if cl.has(CLIENT_TERMINAL) && !cl.has(CLIENT_CELLS) {
        flags |= CLIENT_TERMINAL;
    }
    rec.flags = flags;
    rec.pid = cl.pid.unwrap_or(0);
    rec.term_name = text_or_none(&cl.term_name);
    rec.term_features = cl.term_features as u32;
    rec.term_type = cl.tty.term_type.clone();
    rec.term_caps = cl.term_caps.clone();
    rec.ttyname = text_or_none(&cl.ttyname);
    rec.cwd = cl.cwd.as_ref().map(|p| p.to_string_lossy().into_owned());
    rec.environment = cl
        .environment
        .iter()
        .map(|e| (e.name.clone(), e.value.clone(), e.flags))
        .collect();
    rec.created = Some(cl.creation_time);
    rec.activity = Some(cl.activity_wall);
    rec.sx = cl.tty.sx;
    rec.sy = cl.tty.sy;
    rec.xpixel = cl.tty.xpixel;
    rec.ypixel = cl.tty.ypixel;
    rec.theme = theme_number(cl.theme);
    rec.session = cl.session.map_or(u32::MAX, |s| s.0);
    rec.last_session = cl.last_session.map_or(u32::MAX, |s| s.0);
    // Control mode's pause age: no control clients in the world.
    rec.pause_age = 0;
    rec.control = None;
    rec.fg = cl.tty.fg;
    rec.bg = cl.tty.bg;
    rec.id = Some(client.0);
    if !cfg!(windows) {
        core.restore.handover.keep_fd(rec.peer_fd as i32);
    }
    Ok(rec)
}

/// A client made from its record: its connection taken over, named, identified unless a
/// tool, its terminal at the size it had showing what the old build drew
/// (upgrade_restore_client).
///
/// A record carrying a terminal descriptor of its own (the C's tty channel socket, or its
/// tty and output descriptors on Unix) attached to a session fails the move, as the C's failed
/// tty_init did: the world reads a client's terminal only from its connection, so a plainly
/// attached C client's terminal can't be served. A window (CLIENT_CELLS) and a tool carry, and
/// so does a command client: the C gives every client started from a console its terminal's
/// channel (a held `channel wait` run in a shell has one), which a command never draws on, so
/// it is closed and the client carried on its connection.
pub fn client_from_record(
    core: &mut crate::Core,
    rec: &super::upgrade::ClientRecord,
) -> Result<ClientId, String> {
    let low = rec.flags & CLIENT_LOWTRUST != 0;
    let conn = if cfg!(windows) {
        ordos_platform::ipc::Connection::import(&rec.peer, low)
    } else {
        ordos_platform::ipc::Connection::import(rec.peer_fd.to_string().as_bytes(), low)
    }
    .map_err(|e| format!("can't take over client {}'s connection: {e}", rec.pid))?;
    let own_terminal = rec.tty.is_some() || rec.tty_fd.is_some() || rec.out_fd.is_some();
    if own_terminal {
        // Taken so it closes with the record's other copies; nothing reads it.
        #[cfg(unix)]
        for fd in [rec.tty_fd, rec.out_fd].into_iter().flatten() {
            let _ = ordos_platform::ipc::Connection::import(fd.to_string().as_bytes(), false);
        }
        #[cfg(windows)]
        if let Some(t) = &rec.tty {
            let _ = ordos_platform::ipc::Connection::import(t, false);
        }
        if rec.session != u32::MAX {
            return Err(format!(
                "client {} is attached with a terminal on a descriptor of its own (a plain attach), which the world can't carry: the bridge detaches it first",
                rec.pid
            ));
        }
    }

    let mut c = crate::server::client::create(core, Some(crate::server::peer::Peer::new(conn)));
    if let Some(id) = rec.id {
        crate::server::client::set_id(core, c, ClientId(id));
        c = ClientId(id);
    }
    let flags = rec.flags;
    {
        let cl = core.clients.get_mut(&c).ok_or("the client went")?;
        cl.flags |= flags & !CLIENT_TERMINAL;
        if flags & CLIENT_TOOL == 0 {
            cl.flags |= CLIENT_IDENTIFIED;
        }
        cl.low_trust = low;
        cl.pid = (rec.pid != 0).then_some(rec.pid);
        cl.term_name = rec
            .term_name
            .clone()
            .unwrap_or_else(|| "unknown".to_string());
        cl.term_features = rec.term_features as i32;
        cl.term_caps = rec.term_caps.clone();
        cl.ttyname = rec.ttyname.clone().unwrap_or_default();
        cl.cwd = Some(match &rec.cwd {
            Some(cwd) => std::path::PathBuf::from(cwd),
            None => {
                crate::server::start::find_home().unwrap_or_else(|| std::path::PathBuf::from("/"))
            }
        });
        for (name, value, eflags) in &rec.environment {
            match value {
                None => cl.environment.clear(name),
                Some(v) => cl.environment.set(name, *eflags, v),
            }
        }
        if let Some(t) = rec.created {
            cl.creation_time = t;
        }
        if let Some(t) = rec.activity {
            cl.activity_wall = t;
            let ago = std::time::SystemTime::now()
                .duration_since(t)
                .unwrap_or_default();
            if let Some(at) = std::time::Instant::now().checked_sub(ago) {
                cl.activity_time = at;
                cl.last_activity_time = at;
            }
        }
        cl.theme = theme_from_number(rec.theme);
    }
    crate::server::client::set_name(core, c);

    if flags & CLIENT_CELLS != 0 {
        // A window: its tty at the size it had, showing what the old build drew; its cells
        // are the window's part's.
        crate::server::client::window_tty(core, c);
        crate::tty::set_size(core, c, rec.sx, rec.sy, rec.xpixel, rec.ypixel);
        if let Some(cl) = core.clients.get_mut(&c) {
            cl.tty.flags |= crate::tty::flags::INHERITED;
        }
    } else if flags & CLIENT_TERMINAL != 0 {
        crate::tty::life::init(core, c)
            .map_err(|e| format!("client {}'s terminal: {e}", rec.pid))?;
        crate::tty::set_size(core, c, rec.sx, rec.sy, rec.xpixel, rec.ypixel);
        if let Some(cl) = core.clients.get_mut(&c) {
            cl.tty.flags |= crate::tty::flags::INHERITED;
            cl.flags |= CLIENT_TERMINAL;
            cl.has_terminal = true;
        }
    }
    if let Some(cl) = core.clients.get_mut(&c) {
        cl.tty.term_type = rec.term_type.clone();
        cl.tty.fg = rec.fg;
        cl.tty.bg = rec.bg;
    }

    // Read from here on, by the number the loop knows it by.
    let source = Source::Client(c).encode();
    let sender = core.reactor.sender();
    let cl = core.clients.get_mut(&c).ok_or("the client went")?;
    let peer = cl.peer.as_mut().ok_or("the client has no connection")?;
    peer.conn
        .start(source, sender)
        .map_err(|e| format!("can't read client {}: {e}", c.0))?;
    core.server.sources.insert(source, c);
    Ok(c)
}

/// server_client_get_next_id / set_next_id (S6).
pub fn next_client_id(core: &crate::Core) -> u32 {
    crate::server::client::next_id(core)
}
pub fn set_next_client_id(core: &mut crate::Core, next: u32) {
    crate::server::client::set_next_id(core, next);
}

/// upgrade_attach_clients' each: server_client_open, the session set with no hook, focus as
/// it was (set_session assumes it), the last session, the root table, attached (S6).
pub fn attach_restored(
    core: &mut crate::Core,
    client: ClientId,
    session: SessionId,
    last: SessionId,
    flags: u64,
) -> Result<(), String> {
    crate::server::client::open(core, client)?;
    crate::server::client::set_session(core, client, Some(session));
    let last = core.session(last).map(|s| s.id);
    if let Some(c) = core.clients.get_mut(&client) {
        if flags & CLIENT_FOCUSED == 0 {
            c.flags &= !CLIENT_FOCUSED;
        }
        c.last_session = last;
    }
    crate::server::client::set_key_table(core, client, None);
    if let Some(c) = core.clients.get_mut(&client) {
        c.flags |= CLIENT_ATTACHED;
    }
    Ok(())
}

/// The channel a command client waits on, if that is all it does (S7c).
pub fn client_channel(core: &crate::Core, client: ClientId) -> Option<String> {
    crate::commands::channel::client_channel(core, client)
}

/// The channels signalled with nobody waiting (S7c: cmd_wait_for_woken).
pub fn channels_woken(core: &crate::Core) -> Vec<String> {
    crate::commands::channel::woken(core)
}

/// cmd_wait_for_carry, cmd_wait_for_carry_woken (S7c).
pub fn channel_carry(core: &mut crate::Core, channel: &str, client: ClientId) {
    crate::commands::channel::carry(core, channel, client);
}
pub fn channel_carry_woken(core: &mut crate::Core, channel: &str) {
    crate::commands::channel::carry_woken(core, channel);
}

/// job_still_running (S3).
pub fn jobs_running(core: &crate::Core) -> bool {
    crate::objects::job::still_running(core)
}

/// server_pending_ttys: none, since a Windows client's terminal rides its own connection (the
/// integrator's ruling: no tty channel).
pub fn pending_ttys(core: &crate::Core) -> bool {
    false
}

/// A pane `tab new -W` waits on to draw (S3/S7a: wp->draw_wait).
pub fn draw_waiting(core: &crate::Core, pane: PaneId) -> bool {
    crate::commands::tab::new_tab_draw_waiting(core, pane)
}

/// What upgrade_busy asks of a client (S6's flags and state, S8b's overlay and prompt).
pub fn client_facts(core: &crate::Core, client: ClientId) -> super::upgrade::ClientFacts {
    let Some(c) = core.client(client) else {
        return super::upgrade::ClientFacts {
            closing: true,
            ..Default::default()
        };
    };
    super::upgrade::ClientFacts {
        name: c.name.clone(),
        closing: c.flags & (CLIENT_DEAD | CLIENT_EXIT | CLIENT_SUSPENDED) != 0,
        tool: c.flags & CLIENT_TOOL != 0,
        clipboard_asked: c.flags & CLIENT_CELLS != 0
            && (c.tty.flags & crate::tty::flags::OSC52QUERY != 0
                || crate::input::client_has_requests(core, client)),
        attached: c.flags & CLIENT_ATTACHED != 0,
        waits_on_channel: client_channel(core, client).is_some(),
        // A tty channel waiting for its client (c->tty_token): none on Windows, which carries
        // the terminal on the client's own connection (pending_ttys).
        connecting: false,
        // The session set's offer is carried, not waited on (ORD-114).
        overlay: c
            .overlay
            .as_ref()
            .filter(|_| !super::set::offer_shown_on(core, client))
            .map(|_| {
                if crate::ui::popup::present(core, client) {
                    "popup"
                } else {
                    "menu"
                }
            }),
        prompt: crate::ui::prompt::active(core, client),
        key_table: c.key_table.clone(),
        reading_file: core.server.files.keys().any(|(fc, _)| *fc == Some(client)),
        sending_keys: c.peer.as_ref().is_some_and(|p| p.read_pending())
            || (c.flags & CLIENT_TERMINAL != 0 && !c.tty.input.is_empty()),
    }
}

/// upgrade_flush_clients: each client sent everything queued for it (S6, S9).
pub fn flush_clients(core: &mut crate::Core) -> Result<(), ()> {
    // Each terminal's output into its connection, then every connection's writer given up
    // to UPGRADE_FLUSH_TIMEOUT to take what is queued (upgrade_send_all).
    crate::tty::life::write_all(core);
    let start = ordos_platform::timer_ms();
    loop {
        let queued = core
            .clients
            .values()
            .filter_map(|c| c.peer.as_ref())
            .any(|p| p.conn.queued() != 0);
        if !queued {
            return Ok(());
        }
        if ordos_platform::timer_ms().saturating_sub(start) > 5000 {
            return Err(());
        }
        std::thread::sleep(std::time::Duration::from_millis(1));
    }
}

/// status_prompt_save_history, status_prompt_load_history (S8b).
pub fn save_prompt_history(core: &mut crate::Core) {
    crate::ui::prompt::save_history(core);
}
pub fn load_prompt_history(core: &mut crate::Core) {
    crate::ui::prompt::load_history(core);
}

/// server_redraw_client (S6).
pub fn redraw_client(core: &mut crate::Core, client: ClientId) {
    crate::server::fns::redraw_client(core, client);
}

/// tty_send_requests: ask a terminal client's terminal again for what it reports (S9).
pub fn send_terminal_requests(core: &mut crate::Core, client: ClientId) {
    crate::tty::life::send_requests(core, client);
}

/// recalculate_sizes (S3).
pub fn recalculate_sizes(core: &mut crate::Core) {
    crate::objects::resize::recalculate_sizes(core);
}

/// win32_process_watch: the pane's program watched for its exit (P1).
pub fn process_watch(core: &mut crate::Core, pane: PaneId) {
    if let Some(pid) = core.pane(pane).and_then(|wp| wp.pid) {
        if let Err(e) = ordos_platform::process::watch(pid, core.reactor.sender()) {
            log_debug(&format!("upgrade: can't watch {pane}'s program {pid}: {e}"));
        }
    }
}

/// server_destroy_pane (S6).
pub fn destroy_pane(core: &mut crate::Core, pane: PaneId) {
    crate::server::fns::destroy_pane(core, pane, false);
}

/// win32_pane_job_keep: hold a pane's job before the old build exits (P1).
pub fn pane_job_keep(core: &mut crate::Core, pid: u32) {
    #[cfg(windows)]
    ordos_platform::jobs::keep(pid);
}

/// win32_pane_job_hand: the pane's job given to process `to`: its name and the handle there.
pub fn pane_job_hand(core: &mut crate::Core, pane: PaneId, to: u32) -> Result<(String, u64), ()> {
    #[cfg(windows)]
    {
        let pid = core.pane(pane).and_then(|wp| wp.pid).ok_or(())?;
        let child = ordos_platform::process::Process::open(to).map_err(|_| ())?;
        ordos_platform::jobs::hand(pid, &child).ok_or(())
    }
    #[cfg(not(windows))]
    Err(())
}

/// Not moved after all: the job taken back and the copy given closed.
pub fn pane_job_take_back(core: &mut crate::Core, pane: PaneId, to: u32, job: &(String, u64)) {
    #[cfg(windows)]
    {
        if let Some(pid) = core.pane(pane).and_then(|wp| wp.pid) {
            ordos_platform::jobs::keep_named(pid, &job.0);
        }
        if let Ok(child) = ordos_platform::process::Process::open(to) {
            ordos_platform::jobs::close_given(&child, job.1);
        }
    }
    #[cfg(not(windows))]
    let _ = (core, pane, to, job);
}

/// win32_pane_job_take: hold the job handed with a moved pane.
pub fn pane_job_take(core: &mut crate::Core, pid: u32, job: &str, handle: u64) {
    #[cfg(windows)]
    ordos_platform::jobs::take(pid, job, handle);
}

/// win32_pane_names_export: the names port copied into the new build, with the jobs' records,
/// as the hand-over's platform records (P1).
pub fn pane_names_export(core: &mut crate::Core) {
    #[cfg(windows)]
    {
        let Some(to) = core.restore.handover.child.pid else {
            return;
        };
        let Ok(child) = ordos_platform::process::Process::open(to) else {
            return;
        };
        ordos_platform::jobs::names_export(&child, &mut core.restore.handover);
    }
    #[cfg(not(windows))]
    let _ = core;
}

/// win32_pane_names_import: the names port and the jobs' records taken from the hand-over's
/// platform records (P1).
pub fn pane_names_import(core: &mut crate::Core) {
    #[cfg(windows)]
    ordos_platform::jobs::names_import(&mut core.restore.handover);
}

/// The listener's hand-off as the record carries it (P1: ipc::ListenerHandoff).
pub type Pipes = ordos_platform::ipc::ListenerHandoff;

/// The pipes' record: on Windows the discovery pipe, the port, the nonces, the low pipe (not
/// in a v5 stream, whose old build carried it as an option) and the socket; on Unix the
/// socket's descriptor number.
pub fn write_pipes(w: &mut Writer, p: &Pipes) {
    if cfg!(windows) {
        w.u64(p.pipe);
        w.u32(p.port as u32);
        w.str(Some(&p.nonces));
        w.u64(p.low);
        w.data(&p.listen);
    } else {
        let fd: u32 = std::str::from_utf8(&p.listen)
            .ok()
            .and_then(|s| s.parse().ok())
            .unwrap_or(u32::MAX);
        w.u32(fd);
    }
}

/// The pipes' record read back; `bridge` for a v5 stream's.
pub fn read_pipes(r: &mut Reader<'_>, bridge: bool) -> Result<Pipes, String> {
    let mut p = Pipes::default();
    if cfg!(windows) {
        p.pipe = r.u64()?;
        p.port = r.u32()? as u16;
        p.nonces = r.str()?.unwrap_or_default();
        if !bridge {
            p.low = r.u64()?;
        }
        p.listen = r.data()?;
        if p.listen.is_empty() {
            return Err(r.fail());
        }
    } else {
        p.listen = r.u32()?.to_string().into_bytes();
    }
    Ok(p)
}

/// win32_ipc_export: the pipes and listening socket copied into the new build (P1, S6's
/// listener).
pub fn export_pipes(core: &mut crate::Core) -> Result<Pipes, String> {
    let child = child_process(core)?;
    let l = core.server.listener.as_mut().ok_or("no listener")?;
    l.export(&child).map_err(|e| e.to_string())
}

/// win32_ipc_resume: the old build carries on serving after a move that failed (P1).
pub fn resume_pipes(core: &mut crate::Core) {
    if let Some(l) = core.server.listener.as_mut() {
        l.resume();
    }
}

/// In the bridge, sessions' part reads the pipes; the platform's adopt takes them over.
pub fn keep_pipes(core: &mut crate::Core, p: Pipes) {
    core.restore.handover.bridge_pipes = Some(p);
}
pub fn taken_pipes(core: &mut crate::Core) -> Option<Pipes> {
    core.restore.handover.bridge_pipes.take()
}

/// The bridge's low pipe, from the old build's option.
pub fn set_low_pipe(core: &mut crate::Core, low: u64) {
    if let Some(p) = core.restore.handover.bridge_pipes.as_mut() {
        p.low = low;
    }
}

/// win32_ipc_import: serve the pipes and socket the old build handed over (P1, S6's
/// listener).
pub fn import_pipes(core: &mut crate::Core, p: Pipes) -> Result<(), String> {
    let label = socket_path(core);
    let l = ordos_platform::ipc::Listener::import(&label, &p, core.reactor.sender())
        .map_err(|e| e.to_string())?;
    core.server.listener = Some(l);
    Ok(())
}
