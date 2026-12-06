//! Every call roles makes into the platform and the other areas' modules, in one place: the
//! rest of the crate is roles' own logic over these.

use ordos_sessions::ids::{ClientId, PaneId};
use ordos_sessions::Core;
use std::collections::BTreeMap;
use std::path::PathBuf;

pub use ordos_platform::process::ExitStatus;

/// A process the world started, kept for its whole exit code (Windows: GetExitCodeProcess;
/// a crash's NTSTATUS doesn't fit a wait status).
pub type Process = ordos_platform::process::Process;

/// The whole exit code of an ended process, where the OS keeps one.
pub fn exit_code(p: &Process) -> Option<u32> {
    p.exit_code()
}

/// Whether a process still runs.
pub fn process_running(p: &Process) -> bool {
    p.running()
}

pub fn process_alive(pid: u32) -> bool {
    ordos_platform::process_alive(pid)
}

/// The world's own file (platform_self_path).
pub fn self_path() -> Option<PathBuf> {
    ordos_platform::self_path()
}

/// The file process `pid` runs.
pub fn process_file(pid: u32) -> Option<PathBuf> {
    ordos_platform::process_file(pid)
}

/// The world's file name, in a world (platform_world_file); None in a test build.
pub fn world_file_name() -> Option<String> {
    ordos_platform::world_file_name()
}

pub fn log_debug(text: &str) {
    ordos_platform::debug(text);
}

/// A standard log line (log_event): something the world did.
pub fn log_event(message: &str, fields: &[(&str, Option<&str>)]) {
    ordos_platform::log_fields(logline::Level::Info, message, fields);
}

/// A standard log line (log_message): something that went wrong and was handled.
pub fn log_message(message: &str, fields: &[(&str, Option<&str>)]) {
    ordos_platform::log_fields(logline::Level::Warn, message, fields);
}

/// The time now as a log line gives it: `%Y-%m-%d %H:%M:%S %z` in local time.
pub fn now_text() -> Option<String> {
    Some(chrono::Local::now().format("%Y-%m-%d %H:%M:%S %z").to_string())
}

/// Milliseconds since 1970 as a person reads the time of day, `%H:%M:%S`, or `?`.
pub fn clock_text(ms: i64) -> String {
    use chrono::TimeZone;
    match chrono::Local.timestamp_millis_opt(ms).single() {
        Some(t) if ms != 0 => t.format("%H:%M:%S").to_string(),
        _ => "?".into(),
    }
}

/// The folder the world keeps its files in (ordos_dir).
pub fn ordos_dir() -> Option<PathBuf> {
    ordos_sessions::server::start::ordos_dir(None)
}

/// The world's label (socket_label(world_socket_path())).
pub fn world_label(core: &Core) -> String {
    ordos_sessions::server::start::socket_label(&core.server.socket_path)
}

/// The world's socket path.
pub fn socket_path(core: &Core) -> String {
    core.server.socket_path.clone()
}

/// A line in the server's messages (server_add_message), through the queue's outlet.
pub fn message(core: &mut Core, text: &str) {
    match core.queue.outlet {
        Some(outlet) => (outlet.message)(core, text),
        None => core
            .queue
            .undelivered
            .push(ordos_sessions::command::queue::Undelivered::Message(text.to_string())),
    }
}

// ------------------------------------------------------------------------- jobs

/// The name of `pid`'s job, as the move carries it, or "".
pub fn job_name(pid: u32) -> String {
    #[cfg(windows)]
    {
        ordos_platform::jobs::name(pid)
    }
    #[cfg(not(windows))]
    {
        let _ = pid;
        String::new()
    }
}

/// Ends `pid`'s job and everything in it (started_stop).
pub fn job_end(pid: u32) {
    #[cfg(windows)]
    ordos_platform::jobs::end(pid);
    #[cfg(not(windows))]
    end_group(pid);
}

/// Ends what `pid` left in its process group (Unix).
pub fn end_group(pid: u32) {
    #[cfg(unix)]
    {
        // killpg(pid, SIGTERM): the group a role's setsid made.
        ordos_platform::process::Job::of(pid).signal(ordos_platform::signal::SIGTERM);
    }
    #[cfg(not(unix))]
    let _ = pid;
}

/// The job whose program is `from` is `to`'s again (a successor that died before it was up).
pub fn job_rekey(from: u32, to: u32) {
    #[cfg(windows)]
    ordos_platform::jobs::rekey(from, to);
    #[cfg(not(windows))]
    let _ = (from, to);
}

/// Whether `pid` has ended, and its process kept for its exit code, as the move's adopt reads
/// it (Windows: its process object; Linux: whether it runs, a pidfd watching it after).
pub fn adopt_process(pid: u32) -> (bool, Option<Process>) {
    #[cfg(test)]
    if let Some(f) = ADOPT.with(|a| a.borrow().as_ref().map(|f| f(pid))) {
        return f;
    }
    match Process::open(pid) {
        Ok(p) => {
            let gone = !p.running();
            (gone, Some(p))
        }
        Err(_) => (true, None),
    }
}

/// Holds an adopted role's job and watches its end (started_adopt's last step): `outside`
/// is a role outside panes, whose end the record watches (a pane's, its pane does).
pub fn adopt_job(pid: u32, job: &str, outside: bool) {
    #[cfg(windows)]
    {
        if job.is_empty() {
            ordos_platform::jobs::keep(pid);
        } else {
            ordos_platform::jobs::keep_named(pid, job);
        }
    }
    #[cfg(not(windows))]
    let _ = job;
    if outside {
        ADOPTED_WATCH.with(|w| {
            if let Some(tx) = w.borrow().as_ref() {
                let _ = ordos_platform::process::watch_adopted(pid, tx.clone());
            }
        });
    }
}

thread_local! {
    /// The loop's sender for adopt_job's watches, set by the adopting part (the core is
    /// borrowed by the record while it adopts).
    static ADOPTED_WATCH: std::cell::RefCell<Option<std::sync::mpsc::Sender<ordos_platform::reactor::Input>>> =
        const { std::cell::RefCell::new(None) };
}

/// Runs `f` with adopt_job's watches told to the loop's `tx`.
pub fn with_watch_sender<T>(tx: std::sync::mpsc::Sender<ordos_platform::reactor::Input>, f: impl FnOnce() -> T) -> T {
    ADOPTED_WATCH.with(|w| *w.borrow_mut() = Some(tx));
    let out = f();
    ADOPTED_WATCH.with(|w| *w.borrow_mut() = None);
    out
}

#[cfg(test)]
thread_local! {
    static ADOPT: std::cell::RefCell<Option<Box<dyn Fn(u32) -> (bool, Option<Process>)>>> =
        const { std::cell::RefCell::new(None) };
}

/// Runs `f` with adopt_process answered by `facts` (tests).
#[cfg(test)]
pub fn with_adopt_process(facts: impl Fn(u32) -> (bool, Option<Process>) + 'static, f: impl FnOnce()) {
    ADOPT.with(|a| *a.borrow_mut() = Some(Box::new(facts)));
    f();
    ADOPT.with(|a| *a.borrow_mut() = None);
}

/// Watches a process the world didn't start (a window): Some(true) once its end will be
/// told, Some(false) if it has ended already, None if it can't be watched (Unix: no process of
/// ours; started_watch_end_pid's last case).
pub fn watch_foreign(core: &mut Core, pid: u32) -> Option<bool> {
    if cfg!(windows) {
        match Process::open(pid) {
            Err(_) => Some(false),
            Ok(p) if !p.running() => Some(false),
            Ok(_) => Some(ordos_platform::process::watch(pid, core.reactor.sender()).is_ok()),
        }
    } else if pid == 0 || !process_alive(pid) {
        Some(false)
    } else {
        None
    }
}

// ------------------------------------------------------------------ the spawn

/// A start's process (started_spawn's results).
pub struct Spawned {
    pub pid: u32,
    pub process: Option<Process>,
    /// Where its output starts in its log, past its start's mark.
    pub offset: u64,
}

/// Starts `argv` outside panes in a job of its own, or with `asker` in that role's job
/// (started_spawn): stdin the null device, stdout and stderr appended to its role's log,
/// no console window; held until its start is marked in the log, so the mark comes before
/// anything it prints. On Unix a successor can't join its asker's process group.
pub fn spawn(
    core: &mut Core,
    world: &str,
    argv: &[String],
    role: &str,
    cwd: Option<&str>,
    env: &BTreeMap<String, String>,
    asker: u32,
    front: bool,
) -> Result<Spawned, String> {
    use std::io::{Seek, SeekFrom, Write};
    if cfg!(not(windows)) && asker != 0 {
        // A process group can't take a process of another session.
        return Err("a successor in its asker's job is only on Windows so far".into());
    }
    let log = crate::started::log_path(role);
    let open = |path: &PathBuf| std::fs::OpenOptions::new().append(true).create(true).open(path);
    let (Some(path), Ok(out)) = (log.as_ref(), log.as_ref().map_or(Err(std::io::ErrorKind::NotFound.into()), open))
    else {
        return Err(format!(
            "can't open {role}'s log {}",
            log.map_or("(no folder)".into(), |l| l.display().to_string())
        ));
    };
    let Some(program) = argv.first() else {
        return Err("can't start a program with no words".into());
    };
    let spawn = ordos_platform::process::Spawn {
        program: PathBuf::from(program),
        args: argv[1..].to_vec(),
        cwd: cwd.filter(|c| !c.is_empty()).map(PathBuf::from),
        env: env.clone(),
        hidden: true,
        command_line: None,
        log: Some(out),
        successor_of: (asker != 0).then_some(asker),
        front,
        argv0: None,
    };
    let to_loop = core.reactor.sender();
    let suspended = ordos_platform::process::start_suspended(0, &spawn, to_loop.clone()).map_err(|e| {
        match e.raw_os_error() {
            Some(code) if cfg!(windows) => format!("can't start {program} (error {code})"),
            _ => format!("can't start {program}: {e}"),
        }
    })?;
    let pid = suspended.pid();
    // Marked before it runs, so the mark comes before its output.
    let mut mark = open(path).map_err(|e| format!("can't open {role}'s log {}: {e}", path.display()))?;
    let _ = mark.write_all(crate::started::start_line(world, role, pid, argv).as_bytes());
    let offset = mark.seek(SeekFrom::End(0)).unwrap_or(0);
    let process = Process::open(pid).ok();
    suspended.resume(to_loop);
    Ok(Spawned { pid, process, offset })
}

// ------------------------------------------------------------------ panes (S3)

/// Starts a successor on a pane's console, in its program's job (pane_succeed, Windows).

fn environment(env: &BTreeMap<String, String>) -> ordos_sessions::objects::Environment {
    let mut e = ordos_sessions::objects::Environment::new();
    for (k, v) in env {
        e.set(k, 0, v);
    }
    e
}

pub fn pane_succeed(
    core: &mut Core,
    pane: PaneId,
    argv: &[String],
    cwd: Option<&str>,
    env: &BTreeMap<String, String>,
) -> Result<(u32, Option<Process>), String> {
    if cfg!(not(windows)) {
        return Err("a successor in a pane is only on Windows so far".into());
    }
    let pid = ordos_sessions::objects::query::pane_succeed(core, pane, argv.to_vec(), cwd, &environment(env))?;
    Ok((pid, Process::open(pid).ok()))
}

/// The pane's program is `pid` again (pane_take_back).
pub fn pane_take_back(core: &mut Core, pane: PaneId, pid: u32) {
    ordos_sessions::objects::query::pane_take_back(core, pane, pid);
}

/// What the pane has read of its program's output, on its screen (pane_read_output).
pub fn pane_read_output(core: &mut Core, pane: PaneId) {
    ordos_sessions::objects::query::pane_read_output(core, pane);
}

/// The last of its screen's text (pane_text).
pub fn pane_text(core: &Core, pane: PaneId, max: usize) -> String {
    ordos_sessions::objects::query::pane_text(core, pane, max)
}

/// The words a pane's shell runs with (pane_shell_words).
pub fn pane_shell_words(core: &Core, pane: PaneId) -> Option<Vec<String>> {
    ordos_sessions::objects::query::pane_shell_words(core, pane)
}

// ------------------------------------------------------------------ clients (S6)

pub fn client_pid(core: &Core, c: ClientId) -> Option<u32> {
    core.client(c).and_then(|cl| cl.pid).filter(|&p| p > 0)
}

pub fn is_window(core: &Core, c: ClientId) -> bool {
    ordos_sessions::server::client::is_window(core, c)
}

pub fn is_tool(core: &Core, c: ClientId) -> bool {
    ordos_sessions::server::client::is_tool(core, c)
}

pub fn is_dead(core: &Core, c: ClientId) -> bool {
    ordos_sessions::server::client::is_dead(core, c)
}

pub fn client_of_process(core: &Core, pid: u32, window: bool) -> Option<ClientId> {
    ordos_sessions::server::client::of_process(core, pid, window)
}

pub fn active_pane(core: &Core, c: ClientId) -> Option<PaneId> {
    ordos_sessions::server::client::active_pane(core, c)
}

pub fn caller_pane(core: &Core, c: ClientId) -> Option<PaneId> {
    ordos_sessions::server::client::caller_pane(core, c)
}

// --------------------------------------------- residents' jobs (S3) and popups (S8b)

/// Starts a resident's program in a job of its own, with no console, its stdin kept open and
/// what it writes and its end told to roles under `key` (job_start with
/// JOB_NOWAIT|JOB_KEEPWRITE).
pub fn job_start(core: &mut Core, argv: &[String], key: u64) -> Result<u32, ()> {
    use ordos_sessions::objects::job;
    job::start_kept(
        core,
        argv.to_vec(),
        None,
        Box::new(move |core, _, data| crate::resident::output(core, key, &data)),
        Box::new(move |core, id| {
            let status = job::status(core, id).unwrap_or(ExitStatus::Exited(-1));
            crate::resident::exited(core, key, status);
        }),
    )
    .ok_or(())
}

/// Writes to a job's stdin.
pub fn job_write(core: &mut Core, job: u32, bytes: &[u8]) {
    ordos_sessions::objects::job::write(core, job, bytes);
}

/// Ends and forgets a job.
pub fn job_free(core: &mut Core, job: u32) {
    ordos_sessions::objects::job::free(core, job);
}

/// A job's process.
pub fn job_pid(core: &Core, job: u32) -> Option<u32> {
    ordos_sessions::objects::job::pid(core, job)
}

/// What a menu draws, into its popup (popup_program_output).
pub fn popup_output(core: &mut Core, popup: u64, bytes: &[u8]) {
    ordos_sessions::ui::popup::program_output(core, popup, bytes);
}

/// A menu's popup program has ended, with its wait status and what it printed
/// (popup_program_exited).
pub fn popup_exited(core: &mut Core, popup: u64, status: i32, stdout: &[u8]) {
    ordos_sessions::ui::popup::program_exited(core, popup, status, stdout);
}

/// A global session option's value as text, if it is set (option_session_get).
pub fn user_option(core: &Core, name: &str) -> Option<String> {
    use ordos_sessions::options::{get_item, to_string, Place};
    get_item(core, Place::GlobalSession, name).map(|(_, o)| to_string(o, None, false))
}
