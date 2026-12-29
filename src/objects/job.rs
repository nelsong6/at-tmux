//! Jobs (job.c): programs the server runs outside panes, each in a job of its own, their
//! output gathered and their end told to whoever started them. A popup's program runs on a
//! console of its own (JOB_PTY); a resident's menu is a job with no process of its own.
//! run-shell and if-shell are not ported (no caller). A job given a command line (a popup's,
//! pipe-pane's elsewhere than Windows) runs it in the world's shell (crate::world_shell,
//! ORD-109), never a shell of the PC's.

use super::{log_debug, needs, opts, state, state_mut};
use crate::core::Core;
use crate::ids::*;
use std::collections::BTreeMap;

pub const JOB_NOWAIT: u32 = 0x1;
pub const JOB_KEEPWRITE: u32 = 0x2;
pub const JOB_PTY: u32 = 0x4;
/// A popup's job: its programs are given the world's shell as SHELL.
pub const JOB_DEFAULTSHELL: u32 = 0x8;
pub const JOB_SHOWSTDERR: u32 = 0x10;
pub const JOB_HOLDSQUEUE: u32 = 0x20;
/// On Windows the command is the whole command line, started with no shell (pipe-pane's
/// win32_process_spawn); elsewhere the shell runs it as usual.
pub const JOB_NOSHELL: u32 = 0x40;

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum JobState {
    Running,
    /// Its process has exited; its output may still be coming.
    Dead,
    /// Its output has ended; its process may still be running.
    Closed,
}

/// A job's update (new output) or completion: given the core and the job's number.
pub type JobCallback = Box<dyn FnMut(&mut Core, u32)>;

pub struct Job {
    pub id: u32,
    pub state: JobState,
    pub flags: u32,
    /// JOB_HOLDSQUEUE's number, or 0.
    pub queue_id: u32,
    pub cmd: String,
    pub pid: Option<u32>,
    /// The pane a popup showing it is over, plus one; 0 for none.
    pub over_pane: u32,
    pub tty: String,
    pub status: Option<ordos_platform::process::ExitStatus>,
    pub pty: Option<ordos_platform::pty::Pty>,
    pub process: Option<ordos_platform::process::Started>,
    /// What it wrote and its owner has not taken yet (the event's input buffer).
    pub input: Vec<u8>,
    /// A resident's menu standing in for a process (resident.c), and what the popup wrote
    /// to it this turn.
    pub menu: Option<u64>,
    pub menu_output: Vec<u8>,
    pub update: Option<JobCallback>,
    pub complete: Option<JobCallback>,
    /// Its owner's state, dropped with it (job_free_cb).
    pub data: Option<Box<dyn std::any::Any>>,
}

#[derive(Default)]
pub struct Jobs {
    pub jobs: BTreeMap<u32, Job>,
    pub next: u32,
    pub last_queue_id: u32,
    /// Newest first, as LIST_INSERT_HEAD kept them.
    pub order: Vec<u32>,
}

/// What to run (job_run's arguments).
pub struct Run {
    /// A command line for the shell, or None for `argv` run directly.
    pub cmd: Option<String>,
    pub argv: Vec<String>,
    pub environment: Option<super::Environment>,
    pub session: Option<SessionId>,
    pub cwd: Option<String>,
    pub flags: u32,
    pub sx: u32,
    pub sy: u32,
    /// Standard handles in place of the terminal's (a palette's piped rows and pick).
    pub stdio: Option<ordos_platform::pty::PtyStdio>,
}

fn jobs(core: &Core) -> &Jobs {
    &state(core).jobs
}
fn jobs_mut(core: &mut Core) -> &mut Jobs {
    &mut state_mut(core).jobs
}

/// job_start: a program's words, with no session, no shell and no environment of its own.
pub fn start(
    core: &mut Core,
    argv: Vec<String>,
    cwd: Option<String>,
    update: Option<JobCallback>,
    complete: Option<JobCallback>,
    flags: u32,
    sx: u32,
    sy: u32,
) -> Option<u32> {
    run(
        core,
        Run {
            cmd: None,
            argv,
            environment: None,
            session: None,
            cwd,
            flags,
            sx,
            sy,
            stdio: None,
        },
        update,
        complete,
    )
}

/// job_run: start a job. None if it can't start.
pub fn run(
    core: &mut Core,
    mut r: Run,
    update: Option<JobCallback>,
    complete: Option<JobCallback>,
) -> Option<u32> {
    // TERM isn't set while the startup config is read.
    let no_term = !super::config_finished(core);
    let mut env = super::environment::for_session(core, r.session, no_term);
    if let Some(e) = &r.environment {
        e.copy_into(&mut env);
    }
    let mut queue_id = 0;
    if r.flags & JOB_HOLDSQUEUE != 0 {
        let j = jobs_mut(core);
        j.last_queue_id = j.last_queue_id.wrapping_add(1);
        if j.last_queue_id == 0 {
            j.last_queue_id = 1;
        }
        queue_id = j.last_queue_id;
        env.set(
            "ORDOS_QUEUE_JOB",
            0,
            &format!("{}-{queue_id}", std::process::id()),
        );
    } else {
        env.unset("ORDOS_QUEUE_JOB");
    }

    let text = match &r.cmd {
        Some(c) => c.clone(),
        None => needs::stringify_argv(&r.argv),
    };
    log_debug(&format!(
        "job_run: cmd={text}, cwd={}",
        r.cwd.as_deref().unwrap_or("")
    ));

    if r.cwd.is_some() {
        if let Some(f) = r.cwd.as_deref() {
            env.set("PWD", 0, f);
        }
    }
    if r.flags & JOB_DEFAULTSHELL != 0 {
        env.set("SHELL", 0, &crate::world_shell::link());
    }
    let mut spawn = needs::job_spawn(&r.cmd, &r.argv, r.cwd.clone(), env.for_program());
    if cfg!(windows) && r.flags & JOB_NOSHELL != 0 {
        if let Some(c) = &r.cmd {
            spawn.command_line = Some(c.clone());
        }
    }

    let id = {
        let j = jobs_mut(core);
        let id = j.next;
        j.next = j.next.wrapping_add(1);
        id
    };
    let source = Source::Job(id).encode();
    let (pid, pty, process) = if r.flags & JOB_PTY != 0 {
        let (cols, rows) = (
            r.sx.min(u16::MAX as u32) as u16,
            r.sy.min(u16::MAX as u32) as u16,
        );
        let opened = match r.stdio.take() {
            Some(stdio) => ordos_platform::pty::Pty::open_with(
                source,
                &spawn,
                cols,
                rows,
                stdio,
                core.reactor.sender(),
            ),
            None => {
                ordos_platform::pty::Pty::open(source, &spawn, cols, rows, core.reactor.sender())
            }
        };
        match opened {
            Ok((pty, st)) => (st.pid, Some(pty), Some(st)),
            Err(e) => {
                log_debug(&format!("job_run: {e}"));
                return None;
            }
        }
    } else {
        match ordos_platform::process::start(source, &spawn, core.reactor.sender()) {
            Ok(st) => (st.pid, None, Some(st)),
            Err(e) => {
                log_debug(&format!("job_run: {e}"));
                return None;
            }
        }
    };
    let tty = pty.as_ref().map(needs::pty_name).unwrap_or_default();
    let job = Job {
        id,
        state: JobState::Running,
        flags: r.flags,
        queue_id,
        cmd: text,
        pid: Some(pid),
        over_pane: 0,
        tty,
        status: None,
        pty,
        process,
        input: Vec::new(),
        menu: None,
        menu_output: Vec::new(),
        update,
        complete,
        data: None,
    };
    log_debug(&format!("run job {id}: {}, pid {pid}", job.cmd));
    let j = jobs_mut(core);
    j.jobs.insert(id, job);
    j.order.insert(0, id);
    Some(id)
}

/// A job kept open for its owner (roles' residents): its words started with no shell and the
/// world's environment plus `env`, waited for by nothing (JOB_NOWAIT), its standard input
/// kept open (JOB_KEEPWRITE). `on_output` gets what it writes as it comes, `on_exit` its end.
pub fn start_kept(
    core: &mut Core,
    argv: Vec<String>,
    env: Option<super::Environment>,
    mut on_output: Box<dyn FnMut(&mut Core, u32, Vec<u8>)>,
    on_exit: JobCallback,
) -> Option<u32> {
    let update: JobCallback = Box::new(move |core, id| {
        let data = take_input(core, id);
        if !data.is_empty() {
            on_output(core, id, data);
        }
    });
    run(
        core,
        Run {
            cmd: None,
            argv,
            environment: env,
            session: None,
            cwd: None,
            flags: JOB_NOWAIT | JOB_KEEPWRITE,
            sx: 0,
            sy: 0,
            stdio: None,
        },
        Some(update),
        Some(on_exit),
    )
}

/// job_run_resident: a menu in a program's resident as a popup's job — no process; what the
/// popup writes goes to the menu at the end of the turn, what it draws comes back as output.
pub fn run_resident(
    core: &mut Core,
    program: &str,
    argv: Vec<String>,
    cwd: Option<String>,
    update: Option<JobCallback>,
    complete: Option<JobCallback>,
    sx: u32,
    sy: u32,
    stdin: &[u8],
) -> Option<u32> {
    let id = {
        let j = jobs_mut(core);
        let id = j.next;
        j.next = j.next.wrapping_add(1);
        id
    };
    let menu = needs::resident_menu_start(core, program, &argv, cwd.as_deref(), sx, sy, stdin, id)?;
    let job = Job {
        id,
        state: JobState::Running,
        flags: JOB_NOWAIT,
        queue_id: 0,
        cmd: needs::stringify_argv(&argv),
        pid: None,
        over_pane: 0,
        tty: String::new(),
        status: None,
        pty: None,
        process: None,
        input: Vec::new(),
        menu: Some(menu),
        menu_output: Vec::new(),
        update,
        complete,
        data: None,
    };
    log_debug(&format!("run job {id}: {}, menu in {program}", job.cmd));
    let j = jobs_mut(core);
    j.jobs.insert(id, job);
    j.order.insert(0, id);
    Some(id)
}

/// job_resident_flush: what the popup wrote this turn, to the menu.
pub fn resident_flush(core: &mut Core, id: u32) {
    let Some(job) = jobs_mut(core).jobs.get_mut(&id) else {
        return;
    };
    let data = std::mem::take(&mut job.menu_output);
    if let Some(menu) = job.menu {
        needs::resident_menu_input(core, menu, &data);
    }
}

/// popup_program_output: what a resident's menu drew, for its popup.
pub fn resident_output(core: &mut Core, id: u32, data: &[u8]) {
    let Some(job) = jobs_mut(core).jobs.get_mut(&id) else {
        return;
    };
    job.input.extend_from_slice(data);
    call(core, id, true);
}

/// popup_program_exited: a resident's menu ended; the job completes and is freed.
pub fn resident_exited(core: &mut Core, id: u32, status: i32) {
    let Some(job) = jobs_mut(core).jobs.get_mut(&id) else {
        return;
    };
    log_debug(&format!("job died {id}: {}", job.cmd));
    job.status = Some(ordos_platform::process::ExitStatus::Exited(status));
    call(core, id, false);
    free(core, id);
}

/// Runs a job's update (true) or complete callback, the callback taken out meanwhile.
fn call(core: &mut Core, id: u32, update: bool) {
    let cb = jobs_mut(core).jobs.get_mut(&id).and_then(|j| {
        if update {
            j.update.take()
        } else {
            j.complete.take()
        }
    });
    if let Some(mut cb) = cb {
        cb(core, id);
        if let Some(j) = jobs_mut(core).jobs.get_mut(&id) {
            if update {
                j.update.get_or_insert(cb);
            } else {
                j.complete.get_or_insert(cb);
            }
        }
    }
}

/// job_is_resident.
pub fn is_resident(core: &Core, id: u32) -> bool {
    jobs(core).jobs.get(&id).is_some_and(|j| j.menu.is_some())
}

/// job_transfer: the job's console (and process) for a pane; the job is gone.
pub fn transfer(
    core: &mut Core,
    id: u32,
) -> Option<(Option<u32>, String, Option<ordos_platform::pty::Pty>)> {
    let j = jobs_mut(core);
    let job = j.jobs.remove(&id)?;
    j.order.retain(|&x| x != id);
    log_debug(&format!("transfer job {id}: {}", job.cmd));
    Some((job.pid, job.tty, job.pty))
}

/// job_free: the job ends (its process told to stop) and goes.
pub fn free(core: &mut Core, id: u32) {
    let j = jobs_mut(core);
    let Some(mut job) = j.jobs.remove(&id) else {
        return;
    };
    j.order.retain(|&x| x != id);
    log_debug(&format!("free job {id}: {}", job.cmd));
    if let Some(menu) = job.menu {
        needs::resident_menu_stop(core, menu);
    }
    super::disarm(core, super::timers::JOB_FLUSH, id);
    if let Some(p) = &job.process {
        if job.pid.is_some() {
            needs::terminate(p);
        }
    }
    if let Some(mut pty) = job.pty.take() {
        pty.close();
    }
}

/// job_resize: a console job (or resident menu) to a new size.
pub fn resize(core: &mut Core, id: u32, sx: u32, sy: u32) {
    let Some(job) = jobs_mut(core).jobs.get_mut(&id) else {
        return;
    };
    if let Some(menu) = job.menu {
        needs::resident_menu_resize(core, menu, sx, sy);
        return;
    }
    if job.flags & JOB_PTY == 0 {
        return;
    }
    log_debug(&format!("resize job {id}: {sx}x{sy}"));
    if let Some(pty) = job.pty.as_mut() {
        let _ = pty.resize(
            sx.min(u16::MAX as u32) as u16,
            sy.min(u16::MAX as u32) as u16,
            0,
            0,
        );
    }
}

/// What a job wrote, or its end (job_read_callback, job_error_callback): S6's loop calls
/// this for Source::Job.
pub fn output(core: &mut Core, id: u32, bytes: Option<Vec<u8>>) {
    let Some(job) = jobs_mut(core).jobs.get_mut(&id) else {
        return;
    };
    match bytes {
        Some(data) => {
            job.input.extend_from_slice(&data);
            call(core, id, true);
        }
        None => {
            log_debug(&format!("job error {id}: {}, pid {:?}", job.cmd, job.pid));
            if job.state == JobState::Dead {
                call(core, id, false);
                free(core, id);
            } else {
                job.state = JobState::Closed;
            }
        }
    }
}

/// Writes to the job (its console, its standard input, or a resident menu this turn).
pub fn write(core: &mut Core, id: u32, data: &[u8]) {
    let Some(job) = jobs_mut(core).jobs.get_mut(&id) else {
        return;
    };
    if job.menu.is_some() {
        let first = job.menu_output.is_empty();
        job.menu_output.extend_from_slice(data);
        if first && !data.is_empty() {
            super::arm(
                core,
                super::timers::JOB_FLUSH,
                id,
                std::time::Duration::ZERO,
            );
        }
        return;
    }
    if let Some(pty) = job.pty.as_mut() {
        let _ = pty.write(data);
    } else if let Some(p) = &job.process {
        needs::process_write_stdin(p, data, job.flags & JOB_KEEPWRITE != 0);
    }
}

/// A job standing in for a process that keeps what it is given (a resident's menu's), for
/// tests that watch what reaches a job.
#[cfg(test)]
pub fn insert_recording(core: &mut Core) -> u32 {
    let j = jobs_mut(core);
    let id = j.next;
    j.next = j.next.wrapping_add(1);
    let job = Job {
        id,
        state: JobState::Running,
        flags: JOB_NOWAIT,
        queue_id: 0,
        cmd: String::new(),
        pid: None,
        over_pane: 0,
        tty: String::new(),
        status: None,
        pty: None,
        process: None,
        input: Vec::new(),
        menu: Some(0),
        menu_output: Vec::new(),
        update: None,
        complete: None,
        data: None,
    };
    j.jobs.insert(id, job);
    j.order.insert(0, id);
    id
}

/// What a job from [`insert_recording`] has been given.
#[cfg(test)]
pub fn recorded(core: &Core, id: u32) -> Vec<u8> {
    jobs(core)
        .jobs
        .get(&id)
        .map(|j| j.menu_output.clone())
        .unwrap_or_default()
}

/// Whether what was written to it is still on its way (a pipe-pane's backlog).
pub fn output_pending(core: &Core, id: u32) -> bool {
    jobs(core)
        .jobs
        .get(&id)
        .and_then(|j| j.process.as_ref())
        .is_some_and(needs::process_stdin_pending)
}

/// Takes what the job wrote so far (its owner reads its input buffer).
pub fn take_input(core: &mut Core, id: u32) -> Vec<u8> {
    jobs_mut(core)
        .jobs
        .get_mut(&id)
        .map(|j| std::mem::take(&mut j.input))
        .unwrap_or_default()
}

/// job_check_died: the loop saw a process exit; a job's completes once its output has ended.
pub fn died(core: &mut Core, pid: u32, status: ordos_platform::process::ExitStatus) -> bool {
    let id = jobs(core)
        .order
        .iter()
        .copied()
        .find(|id| jobs(core).jobs[id].pid == Some(pid));
    let Some(id) = id else { return false };
    let job = jobs_mut(core).jobs.get_mut(&id).expect("found");
    log_debug(&format!("job died {id}: {}, pid {pid}", job.cmd));
    job.status = Some(status);
    if let Some(pty) = job.pty.as_mut() {
        needs::pty_hangup(pty);
    }
    if job.state == JobState::Closed {
        call(core, id, false);
        free(core, id);
    } else {
        let job = jobs_mut(core).jobs.get_mut(&id).expect("found");
        job.pid = None;
        job.state = JobState::Dead;
    }
    true
}

/// job_set_pane: the pane a popup showing it is over, plus one (0 for none).
pub fn set_pane(core: &mut Core, id: u32, id_plus_one: u32) {
    let Some(job) = jobs_mut(core).jobs.get_mut(&id) else {
        return;
    };
    job.over_pane = id_plus_one;
    if let Some(menu) = job.menu {
        needs::resident_menu_set_pane(core, menu, id_plus_one);
    }
}

/// job_has_pid: whether one of the pids is a running job's; the pane it is over plus one
/// (0 for none), a resident's process answering with its menu's pane.
pub fn has_pid(core: &Core, pids: &[u32]) -> Option<u32> {
    for id in &jobs(core).order {
        let job = &jobs(core).jobs[id];
        let Some(pid) = job.pid else { continue };
        if job.state != JobState::Running || !pids.contains(&pid) {
            continue;
        }
        let mut over = job.over_pane;
        if over == 0 {
            over = needs::resident_menu_over(core, *id);
        }
        return Some(over);
    }
    None
}

/// job_get_pid, job_get_status.
pub fn pid(core: &Core, id: u32) -> Option<u32> {
    jobs(core).jobs.get(&id).and_then(|j| j.pid)
}
pub fn status(core: &Core, id: u32) -> Option<ordos_platform::process::ExitStatus> {
    jobs(core).jobs.get(&id).and_then(|j| j.status)
}

/// job_kill_all: every running job told to stop.
pub fn kill_all(core: &mut Core) {
    for job in jobs(core).jobs.values() {
        if let (Some(_), Some(p)) = (job.pid, &job.process) {
            needs::terminate(p);
        }
    }
}

/// job_still_running: one that the server waits for is running.
pub fn still_running(core: &Core) -> bool {
    jobs(core)
        .jobs
        .values()
        .any(|j| j.flags & JOB_NOWAIT == 0 && j.state == JobState::Running)
}

/// job_holds_queue: whether a client's ORDOS_QUEUE_JOB names a job of this server's that is
/// still there (the global queue waits for it, so the client must never).
pub fn holds_queue(core: &Core, client_environment: Option<&super::Environment>) -> bool {
    let Some(v) = client_environment
        .and_then(|e| e.find("ORDOS_QUEUE_JOB"))
        .and_then(|e| e.value.clone())
    else {
        return false;
    };
    let Some((pid, id)) = v.split_once('-') else {
        return false;
    };
    let (Ok(pid), Ok(id)) = (pid.trim().parse::<i64>(), id.trim().parse::<u32>()) else {
        return false;
    };
    if pid != std::process::id() as i64 || id == 0 {
        return false;
    }
    jobs(core).jobs.values().any(|j| j.queue_id == id)
}

/// job_print_summary: one line per job.
pub fn summary(core: &Core, blank: bool) -> Vec<String> {
    let mut out = Vec::new();
    let mut blank = blank;
    for (n, id) in jobs(core).order.iter().enumerate() {
        if blank {
            out.push(String::new());
            blank = false;
        }
        let j = &jobs(core).jobs[id];
        let status = match j.status {
            None => 0,
            Some(ordos_platform::process::ExitStatus::Exited(c)) => c << 8,
            Some(ordos_platform::process::ExitStatus::Signalled(s)) => s,
        };
        let fd = if j.pty.is_some() || j.process.is_some() {
            0
        } else {
            -1
        };
        out.push(format!(
            "Job {n}: {} [fd={fd}, pid={}, status={status}]",
            j.cmd,
            j.pid.map_or(-1, |p| p as i64)
        ));
    }
    out
}
