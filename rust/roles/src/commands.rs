//! roles' commands (cmd-start-program.c, cmd-role.c, cmd-processes.c, cmd-open-outside.c,
//! running.c's `role list`, at-programs.c's `session system`), each reading its typed request.

use crate::started::{self, Readiness, StartRequest};
use crate::{names, panes, programs, resident, running, seams, state, state_mut};
use at_language::request::Request as R;
use at_language::{self as l};
use ordos_sessions::command::queue::Item;
use ordos_sessions::command::{CmdResult, CommandEntry, TargetKind};
use ordos_sessions::ids::ClientId;
use ordos_sessions::registry::Registry;
use ordos_sessions::Core;

/// CMD_AFTERHOOK.
const AFTER_HOOK: u32 = ordos_sessions::command::queue::AFTER_HOOK;

fn entry(noun: &'static str, verb: &'static str, old: &'static str, usage: &'static str, flags: u32, exec: ordos_sessions::command::Exec) -> CommandEntry {
    CommandEntry { piece: "roles", noun, verb, old_name: Some(old), alias: None, usage, target: TargetKind::None, flags, exec }
}

pub static ROLE_START: CommandEntry = CommandEntry {
    piece: "roles",
    noun: "role",
    verb: "start",
    old_name: Some("start-program"),
    alias: None,
    usage: "[-HMNRSrw] [-c start-directory] [-e environment] [-K key] program [argument ...]",
    target: TargetKind::None,
    flags: AFTER_HOOK,
    exec: role_start,
};
pub static ROLE_READY: CommandEntry = CommandEntry {
    piece: "roles", noun: "role", verb: "ready", old_name: Some("role-ready"), alias: None,
    usage: "", target: TargetKind::None, flags: 0, exec: role_ready,
};
pub static ROLE_WAIT: CommandEntry = CommandEntry {
    piece: "roles", noun: "role", verb: "wait", old_name: Some("wait-role"), alias: None,
    usage: "[-e] instance", target: TargetKind::None, flags: 0, exec: role_wait,
};
pub static ROLE_LIST: CommandEntry = CommandEntry {
    piece: "roles", noun: "role", verb: "list", old_name: Some("list-roles"), alias: None,
    usage: "", target: TargetKind::None, flags: 0, exec: role_list,
};
pub static ROLE_PROCESSES: CommandEntry = CommandEntry {
    piece: "roles", noun: "role", verb: "processes", old_name: Some("list-processes"), alias: None,
    usage: "[-R] [-p pid] [-r role] [-t pane]", target: TargetKind::None, flags: 0, exec: role_processes,
};
pub static ROLE_USAGE: CommandEntry = CommandEntry {
    piece: "roles", noun: "role", verb: "usage", old_name: Some("role-usage"), alias: None,
    usage: "", target: TargetKind::None, flags: 0, exec: role_usage,
};
pub static OUTSIDE_OPEN: CommandEntry = CommandEntry {
    piece: "roles", noun: "outside", verb: "open", old_name: Some("hand-outside"), alias: None,
    usage: "[-c start-directory] target [argument ...]", target: TargetKind::None, flags: 0, exec: outside_open,
};
/// A verb of the sessions piece's noun session, which that piece lets roles add.
pub static SESSION_SYSTEM: CommandEntry = CommandEntry {
    piece: "roles", noun: "session", verb: "system", old_name: Some("make-system-session"), alias: None,
    usage: "", target: TargetKind::None, flags: 0, exec: session_system,
};

#[allow(dead_code)]
fn _entry_shape() -> CommandEntry {
    entry("role", "x", "x", "", 0, role_ready)
}

/// Registers roles' commands. `session` is the sessions piece's noun: roles adds a verb.
pub fn register(registry: &mut Registry) -> Result<(), String> {
    for e in [&ROLE_PROCESSES, &ROLE_LIST, &OUTSIDE_OPEN, &ROLE_READY, &ROLE_USAGE, &ROLE_START, &ROLE_WAIT] {
        registry.command("roles", e)?;
    }
    registry.command("roles", &SESSION_SYSTEM)
}

// ----------------------------------------------------------------- role start

/// Who hears what a tool's `role start -M` started (the move, by registering): the tool's
/// process, the instance (0 if it couldn't start) and why not (roles_tool_start_listen).
pub type ToolStartListener = fn(&mut Core, u32, u64, Option<&str>);

pub fn tool_start_listen(core: &mut Core, cb: ToolStartListener) {
    state_mut(core).tool_start = Some(cb);
}

/// The environment a start gets (cmd_start_program_spawn): the one a program with no session
/// gets, the global environment's (so its PATH, not the server process's, finds a program by
/// name, and a folder home-sync puts on PATH later is seen), TERM and its kind, then -e.
fn start_environment(core: &Core, extra: &std::collections::HashMap<String, String>) -> std::collections::BTreeMap<String, String> {
    let mut env = ordos_sessions::objects::environment::for_session(core, None, false);
    let mut extra: Vec<(&String, &String)> = extra.iter().collect();
    extra.sort();
    for (k, v) in extra {
        env.set(k, 0, v);
    }
    env.for_program()
}

/// Starts a role of the world from argv[0] (a build's file), recorded for the move, ready once
/// started (start_program_role): its instance and pid.
pub fn start_program_role(core: &mut Core, argv: &[String]) -> Result<(u64, u32), String> {
    let env = start_environment(core, &Default::default());
    started::start(
        core,
        StartRequest { argv, role: true, cwd: None, env, over: 0, readiness: Readiness::Started, asker: 0, front: false },
    )
}

fn readiness_of(n: i32) -> Readiness {
    Readiness::from_number(n as i64)
}

/// Starts a program from the server with no shell and no pane, without waiting for it
/// (cmd_start_program_exec). With -S, starts it as one that stays running and draws menus
/// (resident), unless it runs already. With -M, it is the asking role's mover.
fn role_start(core: &mut Core, item: &mut Item) -> CmdResult {
    let Some(R::RoleStart(req)) = item.request().cloned() else { return CmdResult::Error };
    let program = req.program.clone().unwrap_or_default();
    let c = item.client;

    if let Some(key) = &req.key {
        if ordos_sessions::keys::key_from_name(key).is_none() {
            item.error(&format!("unknown key: {key}"));
            return CmdResult::Error;
        }
    }
    let first = program.argv.first().cloned().unwrap_or_default();
    if req.resident {
        if resident::prepare(core, &first).is_err() {
            item.error(&format!("can't start {first}"));
            return CmdResult::Error;
        }
        return CmdResult::Normal;
    }
    let mut argv = program.argv.clone();
    if req.role {
        let Some(me) = seams::self_path() else {
            item.error("can't find this program's own file");
            return CmdResult::Error;
        };
        argv.insert(0, me.display().to_string());
    }
    // Started by a person's key or menu, it answers with the pane the menu is over, that
    // client's active pane; asked by a tool, the pane its caller is in, so what the role
    // starts resolves there too.
    let over = match c {
        Some(c) if !seams::is_tool(core, c) => seams::active_pane(core, c).map_or(0, |p| p.0 + 1),
        Some(c) => seams::caller_pane(core, c).map_or(0, |p| p.0 + 1),
        None => 0,
    };
    // -N: the asking role's successor, in its job.
    let mut asker = 0;
    if req.successor {
        match c.and_then(|c| seams::client_pid(core, c)) {
            Some(pid) => asker = pid,
            None => {
                item.error("only a role can start its successor");
                return CmdResult::Error;
            }
        }
    }
    let env = start_environment(core, &program.environment);
    let cwd = Some(program.working_directory.as_str()).filter(|d| !d.is_empty());
    let result = started::start(
        core,
        StartRequest {
            argv: &argv,
            role: req.role,
            cwd,
            env,
            over,
            readiness: readiness_of(req.readiness),
            asker,
            front: false,
        },
    );
    // A role told Moving moves itself by the program it marks as its mover (-M): the move
    // watches it. A successor (-N) is the move's own wait already.
    if req.mover && asker == 0 {
        if let Some(c) = c.filter(|&c| seams::is_tool(core, c)) {
            if let (Some(pid), Some(cb)) = (seams::client_pid(core, c), state(core).tool_start) {
                match &result {
                    Ok((id, _)) => cb(core, pid, *id, None),
                    Err(cause) => cb(core, pid, 0, Some(cause)),
                }
            }
        }
    }
    let id = match result {
        Ok((id, _)) => id,
        Err(cause) => {
            item.error(&cause);
            return CmdResult::Error;
        }
    };
    // -H: it holds something a person started; the move leaves it be.
    if req.held {
        started::record(core).hold(id);
    }
    if let Some(key) = &req.key {
        ordos_sessions::options::set_string(core, ordos_sessions::options::Place::GlobalSession, "@start-program-key", false, key);
    }
    started::answer_start(core, item, id);
    CmdResult::Normal
}

// ----------------------------------------------------------------- role ready, wait

/// A role says it is up (cmd_role_ready_exec): its start record, if it has one, is marked
/// ready and whoever waits is told. A pane's own program with no record is up all the same,
/// with nothing to mark (TMUX-292).
fn role_ready(core: &mut Core, item: &mut Item) -> CmdResult {
    let pid = item.client.and_then(|c| seams::client_pid(core, c));
    let told = pid.map(|pid| started::record(core).told(pid));
    match (pid, told) {
        (Some(_), Some(Ok(tells))) => {
            started::deliver(core, tells);
            CmdResult::Normal
        }
        (Some(pid), _) if panes::pane_of_pid(core, pid, true).is_some_and(|p| panes::pane_running(core, p)) => {
            CmdResult::Normal
        }
        _ => {
            item.error("this process is no role the world started");
            CmdResult::Error
        }
    }
}

/// Waits for a role the world started to be up, or with -e to end, answering with all it
/// printed (cmd_wait_role_exec).
fn role_wait(core: &mut Core, item: &mut Item) -> CmdResult {
    let (id, whole) = match item.request() {
        Some(R::RoleWait(w)) => (w.instance, false),
        Some(R::RoleWaitEnded(w)) => (w.instance, true),
        _ => return CmdResult::Error,
    };
    if id == 0 {
        item.error("not a role instance: 0");
        return CmdResult::Error;
    }
    let typed = item.answer_wanted(core);
    let (queue_id, client) = (item.id, item.client);
    match started::record(core).wait(id, queue_id, client, typed, whole) {
        Err(()) => {
            item.error(&format!("no role instance {id} in this world"));
            CmdResult::Error
        }
        Ok(None) => CmdResult::Wait,
        Ok(Some(started::Tell::Item { answer, lines, .. })) => {
            match answer {
                Some(state) => item.answer(l::Answer { answer: Some(l::answer::Answer::RoleState(state)) }),
                None => lines.iter().for_each(|line| item.print(line)),
            }
            CmdResult::Normal
        }
        Ok(Some(_)) => CmdResult::Normal,
    }
}

// ----------------------------------------------------------------- role list

fn role_list(core: &mut Core, item: &mut Item) -> CmdResult {
    let list = running::roles(core);
    let (m, lines) = running::answer(&list);
    for line in &lines {
        item.print(line);
    }
    item.answer(l::Answer { answer: Some(l::answer::Answer::Roles(m)) });
    CmdResult::Normal
}

// ----------------------------------------------------------------- processes, usage

/// What holds a process: the role, its pane + 1, its start instance (processes_owner): a role
/// the world started, a pane's program, a menu resident.
#[cfg_attr(not(windows), allow(dead_code))]
fn owner(core: &mut Core, owner: u32) -> (String, u32, u64) {
    let (mut role, mut pane, mut instance) = (None, 0, 0);
    if owner == 0 {
        return (String::new(), 0, 0);
    }
    if let Some((r, id, p)) = state(core).started.role_of(owner) {
        role = Some(r);
        instance = id;
        pane = p;
    }
    if let Some(p) = panes::pane_of_pid(core, owner, false) {
        pane = p.0 + 1;
        if role.is_none() {
            role = panes::pane_role(core, p);
        }
    }
    if role.is_none() {
        role = resident::roles(core).into_iter().find(|r| r.1 == owner).map(|r| r.0);
    }
    (role.unwrap_or_default(), pane, instance)
}

/// Milliseconds since 1970 as a person reads a time, `%H:%M:%S`, or `?`.
#[cfg_attr(not(windows), allow(dead_code))]
fn clock(ms: i64) -> String {
    seams::clock_text(ms)
}

/// Which role or pane each process the world recorded is, and what each started
/// (cmd_list_processes_exec), from the world's record of its jobs (Windows).
fn role_processes(core: &mut Core, item: &mut Item) -> CmdResult {
    #[cfg(windows)]
    {
        let Some(R::RoleProcesses(req)) = item.request().cloned() else { return CmdResult::Error };
        let mut m = l::Processes::default();
        for wp in ordos_platform::jobs::processes() {
            if req.pid.is_some_and(|p| p != wp.pid) || (req.running && wp.ended) {
                continue;
            }
            let (role, pane, instance) = owner(core, wp.owner);
            if (!req.role.is_empty() && role != req.role) || req.pane.is_some_and(|p| pane != p + 1) {
                continue;
            }
            let how = if wp.ended { format!("exit {}", wp.exit) } else { "running".into() };
            let panetext = if pane != 0 { format!(" %{}", pane - 1) } else { String::new() };
            item.print(&format!(
                "{}{panetext} pid {} parent {} {}-{} {how}: {}",
                if role.is_empty() { "-" } else { &role },
                wp.pid,
                wp.parent,
                clock(wp.started),
                if wp.ended { clock(wp.ended_at) } else { String::new() },
                if wp.line.is_empty() { &wp.image } else { &wp.line }
            ));
            m.processes.push(l::ProcessRecord {
                pid: wp.pid,
                parent: wp.parent,
                image: wp.image,
                command_line: wp.line,
                started: wp.started,
                ended: wp.ended_at,
                exit: wp.ended.then_some(wp.exit),
                role,
                pane: (pane != 0).then(|| pane - 1),
                instance,
                owner: wp.owner,
            });
        }
        item.answer(l::Answer { answer: Some(l::answer::Answer::Processes(m)) });
        CmdResult::Normal
    }
    #[cfg(not(windows))]
    {
        let _ = core;
        item.error("the world reads its processes from its jobs, which are only on Windows so far");
        CmdResult::Error
    }
}

/// What each role and pane uses, from its job's accounting (cmd_role_usage_exec; Windows).
fn role_usage(core: &mut Core, item: &mut Item) -> CmdResult {
    #[cfg(windows)]
    {
        let mut m = l::Usages::default();
        for wu in ordos_platform::jobs::usages() {
            let (role, pane, instance) = owner(core, wu.owner);
            item.print(&format!(
                "{} pid {}: cpu {} ms, memory {} KB (peak {} KB), {} running of {} started",
                if role.is_empty() { "-" } else { &role },
                wu.owner,
                wu.cpu_ms,
                wu.memory / 1024,
                wu.peak / 1024,
                wu.running,
                wu.started
            ));
            m.usages.push(l::Usage {
                role,
                pane: (pane != 0).then(|| pane - 1),
                instance,
                pid: wu.owner,
                cpu_ms: wu.cpu_ms,
                memory: wu.memory,
                peak_memory: wu.peak,
                running: wu.running,
                started: wu.started,
            });
        }
        item.answer(l::Answer { answer: Some(l::answer::Answer::Usages(m)) });
        CmdResult::Normal
    }
    #[cfg(not(windows))]
    {
        let _ = core;
        item.error("the world reads what its roles use from their jobs, which are only on Windows so far");
        CmdResult::Error
    }
}

// ----------------------------------------------------------------- outside open

/// Whether target is a link (`scheme:...`) rather than a file: letters, digits, `+`, `-` and
/// `.` before a `:`, more than one of them (a drive letter, `C:\x`, is a file).
pub fn is_link(target: &str) -> bool {
    match target.find(':') {
        Some(i) => i > 1 && target[..i].bytes().all(|b| b.is_ascii_alphanumeric() || b"+-.".contains(&b)),
        None => false,
    }
}

/// Whether `target` names the world's own file: as given (from `dir`), or as a program found
/// on PATH the way the shell finds one (cmd_open_outside_is_world).
fn is_world(target: &str, dir: Option<&str>) -> bool {
    use std::path::{Path, PathBuf};
    let Some(me) = seams::self_path() else { return false };
    let mut candidates: Vec<PathBuf> = Vec::new();
    if let Some(d) = dir.filter(|d| !d.is_empty()) {
        if !ordos_platform::process::path_is_absolute(target) {
            candidates.push(Path::new(d).join(target));
        }
    }
    candidates.push(PathBuf::from(target));
    if cfg!(windows) {
        if let Ok(Some(found)) = ordos_platform::process::child_application(target, &Default::default(), &[]) {
            candidates.push(found);
        }
    }
    candidates
        .into_iter()
        .find(|c| c.exists())
        .is_some_and(|c| ordos_platform::process::same_file(&c, &me))
}

/// Hands a link, file, folder or program past the fence to the PC (cmd_open_outside_exec; kb
/// ordos-windows-apps-handed-to-windows): opened as the desktop opens it, by the sessions role,
/// in no job of the world's, so it outlives the pane or popup that asked. Nothing of the
/// world's own leaves this way: a target whose file is the world's own is refused.
fn outside_open(core: &mut Core, item: &mut Item) -> CmdResult {
    let _ = core;
    let Some(R::OutsideOpen(req)) = item.request().cloned() else { return CmdResult::Error };
    let program = req.program.unwrap_or_default();
    let target = program.argv.first().cloned().unwrap_or_default();
    let dir = Some(program.working_directory.as_str()).filter(|d| !d.is_empty());
    if target.is_empty() {
        item.error("nothing to open");
        return CmdResult::Error;
    }
    if !is_link(&target) && is_world(&target, dir) {
        item.error(&format!(
            "{target} is the world's own file: a role is started with role start -R, never handed outside"
        ));
        return CmdResult::Error;
    }
    let rest = &program.argv[1..];
    let parameters = (!rest.is_empty()).then(|| {
        if cfg!(windows) {
            ordos_platform::process::quote_args(rest)
        } else {
            rest.join(" ")
        }
    });
    if ordos_platform::process::open_outside(&target, parameters.as_deref(), dir.map(std::path::Path::new)).is_err() {
        item.error(&format!("can't open {target}"));
        return CmdResult::Error;
    }
    CmdResult::Normal
}

// ----------------------------------------------------------------- session system

/// The system session made whole (make-system-session, gap d of ATT-55): created with every
/// system window, in order, when no session is named system. Its requests run as this
/// command's, before it is answered, and its answer is this command's own (done).
fn session_system(core: &mut Core, item: &mut Item) -> CmdResult {
    let programs = programs::table(core);
    if !programs.iter().any(|p| p.place == programs::Place::SystemWindow && p.whole) {
        item.error("no program declares a system window");
        return CmdResult::Error;
    }
    if core.sessions.values().any(|s| s.name == programs::SYSTEM) {
        return CmdResult::Normal;
    }
    let socket = seams::socket_path(core);
    let actions = programs::system_session(&programs, &socket)
        .into_iter()
        .map(ordos_sessions::keys::bindings::Action::Request)
        .collect();
    ordos_sessions::command::queue::Queue::insert_after(core, item, actions);
    CmdResult::Normal
}

/// The client of a person's command, for tests and the handlers that need one.
pub fn is_person(core: &Core, c: Option<ClientId>) -> bool {
    c.is_some_and(|c| !seams::is_tool(core, c))
}

#[allow(dead_code)]
fn _names_used() {
    let _ = names::file_base;
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_link_has_a_scheme_and_a_drive_is_a_file() {
        assert!(is_link("https://x"));
        assert!(is_link("vscode-insiders+x.y:open"));
        assert!(!is_link(r"C:\x"));
        assert!(!is_link("a b:c"));
        assert!(!is_link("file"));
    }

    #[test]
    fn roles_registers_its_commands_and_a_verb_of_session() {
        let mut r = Registry::default();
        register(&mut r).unwrap();
        assert!(r.find("role", "start").is_some());
        assert!(r.find("session", "system").is_some());
        assert!(r.find("outside", "open").is_some());
    }
}
