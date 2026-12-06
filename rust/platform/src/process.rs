//! Starting processes with no shell, each in a job the world holds (kill-on-close, no
//! breakaway; win32-process.c, osdep-windows.c's jobs), their exits (win32-signal.c's SIGCHLD,
//! waitpid), the server's own start (win32_launch_server), and hand-outside's open.
//!
//! On Windows every program the world starts is made suspended, put in its job (a successor
//! in its asker's), then resumed: a program with no job of the world's never runs (TMUX-132).
//! On Unix it gets a session of its own (setsid), which [`Job`] signals as a group.

use crate::reactor::{Input, SourceId};
use std::collections::BTreeMap;
use std::io::{Read, Write};
use std::path::{Path, PathBuf};
use std::sync::Mutex;
use std::sync::mpsc::{self, Sender};

/// What to start: a program and its words, never a command line for a shell.
#[derive(Default)]
pub struct Spawn {
    pub program: PathBuf,
    pub args: Vec<String>,
    pub cwd: Option<PathBuf>,
    /// The whole environment it gets; empty: the server's own.
    pub env: BTreeMap<String, String>,
    /// No console window, as the world's background programs start (CREATE_NO_WINDOW).
    pub hidden: bool,
    /// Windows: a command line given whole, passed as it is instead of program and args quoted
    /// again (a pane's one-string line handed to its shell). Ignored elsewhere.
    pub command_line: Option<String>,
    /// Where its stdout and stderr go, its stdin then being the null device (a role's log,
    /// started.c). None: [`start`] reads them into the loop and its stdin is [`ChildInput`].
    pub log: Option<std::fs::File>,
    /// Goes in this program's job as its successor (win32_pane_job_join): the job is the new
    /// program's from then on, so the asker may exit and end nothing (kb
    /// ordos-container-is-lifetime). None: a job of its own.
    pub successor_of: Option<u32>,
    /// May take the foreground once (a window a person opened; AllowSetForegroundWindow).
    pub front: bool,
    /// Unix: argv[0] in place of the program's name (a login shell's `-name`). Ignored on
    /// Windows, whose programs get a command line.
    pub argv0: Option<String>,
}

pub struct Started {
    pub pid: u32,
    /// The job it runs in (Windows), its process group (Unix).
    pub job: Job,
    /// Its stdin, when [`start`] made one.
    pub input: Option<ChildInput>,
}

/// A program the world started: its job on Windows (looked up by its program's pid, which a
/// successor takes over), its session's process group on Unix.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Job {
    pid: u32,
}

impl Job {
    /// The job of the program `pid` the world started (or adopted in a move).
    pub fn of(pid: u32) -> Job {
        Job { pid }
    }

    pub fn pid(&self) -> u32 {
        self.pid
    }

    /// Ends everything in it but what is handed to Windows (win32_pane_job_end); on Unix
    /// SIGTERM to its process group, as job_free's killpg.
    pub fn kill(&self) {
        #[cfg(windows)]
        crate::jobs::end(self.pid);
        #[cfg(unix)]
        self.signal(libc::SIGTERM);
    }

    /// Unix: sends `sig` to its process group (a pane's SIGHUP). Windows: SIGTERM, SIGKILL and
    /// SIGHUP end the job, as win32_kill ended the process.
    pub fn signal(&self, sig: i32) {
        #[cfg(unix)]
        // SAFETY: a signal to a process group we made.
        unsafe {
            libc::kill(-(self.pid as i32), sig);
        }
        #[cfg(windows)]
        {
            use crate::signal::{SIGHUP, SIGKILL, SIGTERM};
            if sig == SIGTERM || sig == SIGKILL || sig == SIGHUP {
                crate::jobs::end(self.pid);
            }
        }
    }

    /// Every process in the job (win32-process.c's membership, never a process-table scan); on
    /// Unix the program alone.
    pub fn pids(&self) -> Vec<u32> {
        #[cfg(windows)]
        {
            crate::jobs::pids(self.pid)
        }
        #[cfg(unix)]
        {
            vec![self.pid]
        }
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum ExitStatus {
    Exited(i32),
    Signalled(i32),
}

impl ExitStatus {
    /// A Windows exit code as a wait status reads it: one byte, a code that doesn't fit (a
    /// crash's NTSTATUS, 0xC000004B) reading 255, never its low byte, so no crash passes for a
    /// program's exit 75 (relaunch).
    pub fn from_windows_code(code: u32) -> ExitStatus {
        ExitStatus::Exited(if code > 0xff { 0xff } else { code as i32 })
    }

    #[cfg(unix)]
    fn from_std(s: std::process::ExitStatus) -> ExitStatus {
        use std::os::unix::process::ExitStatusExt;
        match (s.code(), s.signal()) {
            (Some(c), _) => ExitStatus::Exited(c),
            (None, Some(sig)) => ExitStatus::Signalled(sig),
            _ => ExitStatus::Exited(0),
        }
    }
}

/// A child's stdin: what is written goes to it on a thread of its own, since a write to a full
/// pipe blocks until the child reads (pipe-pane -O). Dropping it closes the pipe.
pub struct ChildInput {
    /// None once closed; behind a lock so a shared Started can write and close it.
    tx: Mutex<Option<mpsc::Sender<Vec<u8>>>>,
}

impl ChildInput {
    fn new(mut w: impl Write + Send + 'static) -> ChildInput {
        let (tx, rx) = mpsc::channel::<Vec<u8>>();
        let _ = std::thread::Builder::new()
            .name("ordos-child-in".into())
            .stack_size(64 * 1024)
            .spawn(move || {
                for data in rx {
                    if w.write_all(&data).is_err() {
                        break;
                    }
                }
            });
        ChildInput { tx: Mutex::new(Some(tx)) }
    }

    /// Queues `bytes` for its stdin; nothing once closed.
    pub fn write(&self, bytes: &[u8]) {
        if let Some(tx) = &*self.tx.lock().unwrap_or_else(|e| e.into_inner()) {
            let _ = tx.send(bytes.to_vec());
        }
    }

    /// Closes its stdin once what was written has gone.
    pub fn close(&self) {
        *self.tx.lock().unwrap_or_else(|e| e.into_inner()) = None;
    }
}

/// Reads `r` on a thread of its own into the loop as `JobOutput(id, ...)`, None at its end
/// (the C's socket bridges, spawn_bridge_out).
pub(crate) fn read_into_loop(mut r: impl Read + Send + 'static, id: SourceId, to_loop: Sender<Input>) {
    let _ = std::thread::Builder::new()
        .name("ordos-child-out".into())
        .stack_size(64 * 1024)
        .spawn(move || {
            let mut buf = vec![0u8; 4096];
            loop {
                match r.read(&mut buf) {
                    Ok(0) | Err(_) => break,
                    Ok(n) => {
                        if to_loop.send(Input::JobOutput(id, Some(buf[..n].to_vec()))).is_err() {
                            return;
                        }
                    }
                }
            }
            let _ = to_loop.send(Input::JobOutput(id, None));
        });
}

/// Reads `r` on a thread of its own, giving each piece to `deliver` as it arrives, then
/// Ok(None) at its end or the error that ended it (win32_read_socket: a client's stdin, which a
/// read may block on for as long as the writer likes; a broken pipe is its writer closing it).
pub fn read_thread(
    mut r: impl Read + Send + 'static,
    mut deliver: impl FnMut(std::io::Result<Option<Vec<u8>>>) + Send + 'static,
) {
    let _ = std::thread::Builder::new()
        .name("ordos-read".into())
        .stack_size(64 * 1024)
        .spawn(move || {
            let mut buf = vec![0u8; 8192];
            loop {
                match r.read(&mut buf) {
                    Ok(0) => return deliver(Ok(None)),
                    Ok(n) => deliver(Ok(Some(buf[..n].to_vec()))),
                    Err(e) if e.kind() == std::io::ErrorKind::Interrupted => {}
                    Err(e) if e.kind() == std::io::ErrorKind::BrokenPipe => return deliver(Ok(None)),
                    Err(e) => return deliver(Err(e)),
                }
            }
        });
}

/// Writes `data` to `w` and closes it, on a thread of its own: a write to a pipe blocks once
/// the pipe is full, until the reader (a child the server must keep serving) catches up
/// (win32_write_close; display-palette's rows).
pub fn write_close(mut w: impl Write + Send + 'static, data: Vec<u8>) {
    let _ = std::thread::Builder::new()
        .name("ordos-write".into())
        .stack_size(64 * 1024)
        .spawn(move || {
            let _ = w.write_all(&data);
        });
}

/// A process opened by its pid: the target of a handover (the move copies handles into it) and
/// what [`watch`] waits on.
pub struct Process {
    pid: u32,
    #[cfg(windows)]
    handle: std::os::windows::io::OwnedHandle,
}

impl Process {
    /// Opens process `pid` to wait on it and copy handles into it.
    pub fn open(pid: u32) -> std::io::Result<Process> {
        #[cfg(windows)]
        {
            use windows_sys::Win32::Storage::FileSystem::SYNCHRONIZE;
            use windows_sys::Win32::System::Threading::{PROCESS_DUP_HANDLE, PROCESS_QUERY_LIMITED_INFORMATION};
            let handle = crate::win::open_process(
                pid,
                SYNCHRONIZE | PROCESS_DUP_HANDLE | PROCESS_QUERY_LIMITED_INFORMATION,
            )
            .ok_or_else(crate::win::last_error)?;
            Ok(Process { pid, handle })
        }
        #[cfg(unix)]
        {
            if crate::process_alive(pid) {
                Ok(Process { pid })
            } else {
                Err(std::io::Error::from_raw_os_error(libc::ESRCH))
            }
        }
    }

    pub fn pid(&self) -> u32 {
        self.pid
    }

    #[cfg(windows)]
    pub(crate) fn raw(&self) -> windows_sys::Win32::Foundation::HANDLE {
        crate::win::raw(&self.handle)
    }

    /// Whether it still runs: on Windows its process object isn't signalled (roles' revert
    /// asks whether a successor's asker still runs; started_adopt whether a role ended while
    /// the world moved).
    pub fn running(&self) -> bool {
        #[cfg(windows)]
        {
            !crate::win::signalled(self.raw())
        }
        #[cfg(unix)]
        {
            crate::process_alive(self.pid)
        }
    }

    /// Its whole exit code once it has ended, where the OS keeps one (Windows: a crash's
    /// NTSTATUS, which a wait status can't hold); None while it runs, or elsewhere.
    pub fn exit_code(&self) -> Option<u32> {
        #[cfg(windows)]
        {
            use windows_sys::Win32::System::Threading::GetExitCodeProcess;
            if self.running() {
                return None;
            }
            let mut code = 0u32;
            // SAFETY: reads the exit code of a process handle this value owns.
            (unsafe { GetExitCodeProcess(self.raw(), &mut code) } != 0).then_some(code)
        }
        #[cfg(unix)]
        {
            None
        }
    }
}

/// Watches a process the world took over in a move, outside panes (roles' adopt): on Windows
/// as [`watch`]; on Linux by its pidfd (5.3), readable once it has ended, since it is the
/// child of the build that started it and no wait of ours can reap it. Its exit status went
/// with that build, so the loop is told `Exited(-1)`.
pub fn watch_adopted(pid: u32, to_loop: Sender<Input>) -> std::io::Result<()> {
    #[cfg(windows)]
    {
        watch(pid, to_loop)
    }
    #[cfg(target_os = "linux")]
    {
        // SAFETY: pidfd_open takes a pid and flags and returns a descriptor we own.
        let fd = unsafe { libc::syscall(libc::SYS_pidfd_open, pid as libc::pid_t, 0) } as i32;
        if fd < 0 {
            return Err(std::io::Error::last_os_error());
        }
        std::thread::Builder::new()
            .name("ordos-adopted".into())
            .stack_size(64 * 1024)
            .spawn(move || {
                let mut pfd = libc::pollfd { fd, events: libc::POLLIN, revents: 0 };
                loop {
                    // SAFETY: polls the one descriptor this thread owns.
                    let r = unsafe { libc::poll(&mut pfd, 1, -1) };
                    if r == -1 && std::io::Error::last_os_error().kind() == std::io::ErrorKind::Interrupted {
                        continue;
                    }
                    break;
                }
                // SAFETY: closes the descriptor pidfd_open gave.
                unsafe { libc::close(fd) };
                let _ = to_loop.send(Input::Exited { pid, status: ExitStatus::Exited(-1) });
            })?;
        Ok(())
    }
    #[cfg(all(unix, not(target_os = "linux")))]
    {
        let _ = (pid, to_loop);
        Err(std::io::Error::other("no pidfd here"))
    }
}

/// Watches process `pid` (one the world started or adopted) and tells the loop when it exits
/// (win32_process_watch): Windows waits on its process object; Unix reaps it, so it must be a
/// child of this process.
pub fn watch(pid: u32, to_loop: Sender<Input>) -> std::io::Result<()> {
    #[cfg(windows)]
    {
        let p = Process::open(pid)?;
        watch_windows(p.handle, pid, to_loop);
        Ok(())
    }
    #[cfg(unix)]
    {
        std::thread::Builder::new()
            .name("ordos-wait".into())
            .stack_size(64 * 1024)
            .spawn(move || {
                let mut status = 0;
                loop {
                    // SAFETY: waits for our own child.
                    let r = unsafe { libc::waitpid(pid as i32, &mut status, 0) };
                    if r == -1 && std::io::Error::last_os_error().kind() == std::io::ErrorKind::Interrupted {
                        continue;
                    }
                    break;
                }
                let status = if libc::WIFSIGNALED(status) {
                    ExitStatus::Signalled(libc::WTERMSIG(status))
                } else {
                    ExitStatus::Exited(libc::WEXITSTATUS(status))
                };
                let _ = to_loop.send(Input::Exited { pid, status });
            })?;
        Ok(())
    }
}

#[cfg(windows)]
pub(crate) use windows_impl::{AttributeList, env_block, search_dirs};

/// The Windows command line a Spawn runs: its whole line, or its words quoted.
#[cfg(windows)]
pub(crate) fn windows_command_line(spawn: &Spawn) -> String {
    windows_impl::command_line(spawn)
}

/// Watches a process by a handle of the caller's (win32_process_watch).
#[cfg(windows)]
pub(crate) fn watch_handle(handle: std::os::windows::io::OwnedHandle, pid: u32, to_loop: Sender<Input>) {
    watch_windows(handle, pid, to_loop);
}

/// Reaps a child std started and tells the loop.
#[cfg(unix)]
pub(crate) fn watch_child(mut child: std::process::Child, to_loop: Sender<Input>) {
    let pid = child.id();
    let _ = std::thread::Builder::new()
        .name("ordos-wait".into())
        .stack_size(64 * 1024)
        .spawn(move || {
            let status = match child.wait() {
                Ok(s) => ExitStatus::from_std(s),
                Err(_) => ExitStatus::Exited(127),
            };
            let _ = to_loop.send(Input::Exited { pid, status });
        });
}

#[cfg(windows)]
fn watch_windows(handle: std::os::windows::io::OwnedHandle, pid: u32, to_loop: Sender<Input>) {
    use windows_sys::Win32::System::Threading::{GetExitCodeProcess, INFINITE, WaitForSingleObject};
    let _ = std::thread::Builder::new()
        .name("ordos-wait".into())
        .stack_size(64 * 1024)
        .spawn(move || {
            let h = crate::win::raw(&handle);
            let mut code = 0u32;
            // SAFETY: waits on, then reads, a process handle this thread owns.
            unsafe {
                WaitForSingleObject(h, INFINITE);
                GetExitCodeProcess(h, &mut code);
            }
            drop(handle);
            let _ = to_loop.send(Input::Exited { pid, status: ExitStatus::from_windows_code(code) });
        });
}

/// An argument vector as a Windows command line that CommandLineToArgvW and the C runtime
/// split back into the same words: a word with a space, tab, newline, vertical tab or quote (or
/// an empty one) is quoted, and backslashes are doubled only before a quote
/// (win32_argv_to_cmdline).
pub fn quote_args<S: AsRef<str>>(args: &[S]) -> String {
    let mut out = String::new();
    for (i, a) in args.iter().enumerate() {
        let a = a.as_ref();
        if i != 0 {
            out.push(' ');
        }
        if !a.is_empty() && !a.contains([' ', '\t', '\n', '\x0b', '"']) {
            out.push_str(a);
            continue;
        }
        out.push('"');
        let mut slashes = 0;
        for c in a.chars() {
            match c {
                '\\' => slashes += 1,
                '"' => {
                    out.extend(std::iter::repeat_n('\\', 2 * slashes + 1));
                    out.push('"');
                    slashes = 0;
                }
                _ => {
                    out.extend(std::iter::repeat_n('\\', slashes));
                    out.push(c);
                    slashes = 0;
                }
            }
        }
        out.extend(std::iter::repeat_n('\\', 2 * slashes));
        out.push('"');
    }
    out
}

/// The flag a shell takes before a command: /c for cmd.exe, -c otherwise (pwsh rejects /c)
/// (win32_shell_command_flag).
pub fn shell_command_flag(shell: &str) -> &'static str {
    let name = shell.rsplit(['\\', '/']).next().unwrap_or(shell);
    if name.eq_ignore_ascii_case("cmd") || name.eq_ignore_ascii_case("cmd.exe") {
        "/c"
    } else {
        "-c"
    }
}

/// D:\x, D:/x, \\server\share, /x and \x are absolute; tmux checked for '/'
/// (win32_path_is_absolute). Elsewhere a leading '/'.
pub fn path_is_absolute(path: &str) -> bool {
    let b = path.as_bytes();
    if cfg!(windows) {
        if b.first().is_some_and(|c| *c == b'/' || *c == b'\\') {
            return true;
        }
        b.len() >= 3 && b[0].is_ascii_alphabetic() && b[1] == b':' && (b[2] == b'/' || b[2] == b'\\')
    } else {
        b.first() == Some(&b'/')
    }
}

/// Whether two paths are one file (a hard link to it included): open-outside's refusal of the
/// world's own file, by its volume and index.
pub fn same_file(a: &Path, b: &Path) -> bool {
    #[cfg(windows)]
    {
        windows_impl::file_identity(a).is_some_and(|x| windows_impl::file_identity(b) == Some(x))
    }
    #[cfg(unix)]
    {
        use std::os::unix::fs::MetadataExt;
        match (std::fs::metadata(a), std::fs::metadata(b)) {
            (Ok(x), Ok(y)) => x.dev() == y.dev() && x.ino() == y.ino(),
            _ => false,
        }
    }
}

/// The first word of a Windows command line as CommandLineToArgvW reads the program's name:
/// up to the closing quote if it starts with one, else to the first space or tab.
fn first_word(line: &str) -> &str {
    if let Some(rest) = line.strip_prefix('"') {
        rest.split('"').next().unwrap_or("")
    } else {
        line.split([' ', '\t']).next().unwrap_or("")
    }
}

/// The value of PATH in an environment, its name in any case.
fn env_path(env: &BTreeMap<String, String>) -> Option<&str> {
    env.iter().find(|(k, _)| k.eq_ignore_ascii_case("PATH")).map(|(_, v)| v.as_str())
}

/// The program a Windows command line starts, resolved against the child's PATH: CreateProcess
/// searches the parent's PATH even with an environment given (win32_child_application). The
/// order is CreateProcess's own around it: the world's folder, the current folder, the system
/// folder, the Windows folder, then the child's PATH, ".exe" added to a name with no extension.
/// None: a name with a path (or none) for CreateProcess to parse itself; an error: not found.
pub fn child_application(
    line: &str,
    env: &BTreeMap<String, String>,
    dirs: &[PathBuf],
) -> std::io::Result<Option<PathBuf>> {
    let word = first_word(line);
    if word.is_empty() || word.contains(['/', '\\', ':']) {
        return Ok(None);
    }
    let inherited;
    let child_path = match env_path(env) {
        Some(p) if !env.is_empty() => p,
        _ if !env.is_empty() => "",
        _ => {
            inherited = std::env::var("PATH").unwrap_or_default();
            &inherited
        }
    };
    let name = if Path::new(word).extension().is_none() && !word.ends_with('.') {
        format!("{word}.exe")
    } else {
        word.to_owned()
    };
    let path_dirs = child_path.split(';').filter(|d| !d.is_empty()).map(PathBuf::from);
    for dir in dirs.iter().cloned().chain(path_dirs) {
        let candidate = dir.join(&name);
        if candidate.is_file() {
            return Ok(Some(candidate));
        }
    }
    // SearchPathW's failure, as the C reported it: ERROR_FILE_NOT_FOUND, which reads "The
    // system cannot find the file specified" in the pane and the caller's error.
    Err(std::io::Error::from_raw_os_error(2))
}

/// Starts a process outside any terminal, its stdout and stderr read into the loop as `id`
/// and its stdin a [`ChildInput`] (win32_process_spawn, job.c's fork); with `spawn.log`, they
/// go to that file and nothing is read. Its exit reaches the loop as [`Input::Exited`].
pub fn start(id: SourceId, spawn: &Spawn, to_loop: Sender<Input>) -> std::io::Result<Started> {
    let suspended = start_suspended(id, spawn, to_loop.clone())?;
    Ok(suspended.resume(to_loop))
}

/// A program started and held before it runs anything (roles' started.c marks its log first).
pub struct Suspended {
    pid: u32,
    input: Option<ChildInput>,
    #[cfg(windows)]
    process: std::os::windows::io::OwnedHandle,
    #[cfg(windows)]
    thread: std::os::windows::io::OwnedHandle,
    /// Unix: already running (std's spawn waits for exec, so nothing can hold it).
    #[cfg(unix)]
    child: std::process::Child,
}

impl Suspended {
    pub fn pid(&self) -> u32 {
        self.pid
    }

    /// Lets it run, and watches for its exit.
    pub fn resume(self, to_loop: Sender<Input>) -> Started {
        let pid = self.pid;
        #[cfg(windows)]
        {
            use windows_sys::Win32::System::Threading::ResumeThread;
            // SAFETY: the thread handle CreateProcess gave.
            unsafe { ResumeThread(crate::win::raw(&self.thread)) };
            watch_windows(self.process, pid, to_loop);
        }
        #[cfg(unix)]
        watch_child(self.child, to_loop);
        Started { pid, job: Job { pid }, input: self.input }
    }

    /// Ends it before it ran (a start that failed part way).
    pub fn abandon(self) {
        #[cfg(windows)]
        {
            use windows_sys::Win32::System::Threading::TerminateProcess;
            // SAFETY: the process CreateProcess gave, suspended.
            unsafe { TerminateProcess(crate::win::raw(&self.process), 1) };
            crate::jobs::end(self.pid);
        }
        #[cfg(unix)]
        {
            let mut child = self.child;
            let _ = child.kill();
            let _ = child.wait();
        }
    }
}

/// Starts `spawn` held before it runs, in its job (or its asker's), on Windows; on Unix it
/// runs at once (std's spawn waits for its exec), in a session of its own. Output is read into the loop as `id` unless `spawn.log` takes it.
pub fn start_suspended(id: SourceId, spawn: &Spawn, to_loop: Sender<Input>) -> std::io::Result<Suspended> {
    #[cfg(windows)]
    {
        windows_impl::start_suspended(id, spawn, to_loop)
    }
    #[cfg(unix)]
    {
        unix_impl::start_suspended(id, spawn, to_loop)
    }
}

/// Ends process `pid`, or with `sig` 0 asks whether it exists (win32_kill): on Windows SIGTERM,
/// SIGKILL and SIGHUP end it with TerminateProcess (this process's own SIGTERM or SIGHUP goes to
/// the loop instead, so the server shuts down cleanly), other signals do nothing.
pub fn kill(pid: u32, sig: i32) -> std::io::Result<()> {
    #[cfg(windows)]
    {
        use crate::signal::{SIGHUP, SIGKILL, SIGTERM};
        use windows_sys::Win32::System::Threading::{
            PROCESS_QUERY_LIMITED_INFORMATION, PROCESS_TERMINATE, TerminateProcess,
        };
        if sig == 0 {
            return match crate::win::open_process(pid, PROCESS_QUERY_LIMITED_INFORMATION) {
                Some(_) => Ok(()),
                None => Err(std::io::Error::new(std::io::ErrorKind::NotFound, "no such process")),
            };
        }
        if sig == SIGTERM || sig == SIGKILL || sig == SIGHUP {
            if pid == std::process::id() && sig != SIGKILL {
                crate::signal::notify(sig);
                return Ok(());
            }
            let h = crate::win::open_process(pid, PROCESS_TERMINATE)
                .ok_or_else(|| std::io::Error::new(std::io::ErrorKind::PermissionDenied, "can't open"))?;
            // SAFETY: a handle opened to end the process.
            unsafe { TerminateProcess(crate::win::raw(&h), 1) };
        }
        Ok(())
    }
    #[cfg(unix)]
    {
        // SAFETY: a plain kill(2).
        if unsafe { libc::kill(pid as i32, sig) } == 0 {
            Ok(())
        } else {
            Err(std::io::Error::last_os_error())
        }
    }
}

/// The program whose job of the world's holds `pid` (a pane's, a role's, a job's or a popup's),
/// or None: the world's own record of what it runs, read from its jobs (win32_job_holder). On
/// Unix, where a program's session is its job, the session `pid` is in.
pub fn job_holder(pid: u32) -> Option<u32> {
    #[cfg(windows)]
    {
        crate::jobs::holder(pid)
    }
    #[cfg(unix)]
    {
        // SAFETY: getsid only reads.
        let sid = unsafe { libc::getsid(pid as i32) };
        (sid > 0).then_some(sid as u32)
    }
}

/// Whether `a` and `b` are one process or in one job of the world's (win32_pid_same_job).
pub fn same_job(a: u32, b: u32) -> bool {
    if a == 0 || b == 0 {
        return false;
    }
    a == b || matches!((job_holder(a), job_holder(b)), (Some(x), Some(y)) if x == y)
}

/// The pid of the process that started `pid`'s, or 0 (win32_pid_parent; the request log,
/// TMUX-301): NtQueryInformationProcess on Windows, /proc/<pid>/stat elsewhere.
pub fn pid_parent(pid: u32) -> u32 {
    #[cfg(windows)]
    {
        crate::win::pid_parent(pid)
    }
    #[cfg(unix)]
    {
        let Ok(stat) = std::fs::read_to_string(format!("/proc/{pid}/stat")) else { return 0 };
        // After the command's closing parenthesis: its state, then its parent.
        stat.rsplit_once(')')
            .and_then(|(_, rest)| rest.split_whitespace().nth(1))
            .and_then(|p| p.parse().ok())
            .unwrap_or(0)
    }
}

/// A pipe's write end a starter handed this process by number (ORDOS_LISTENING: a handle's value
/// on Windows, a descriptor's number elsewhere), kept from being inherited further; None if the
/// number names nothing usable (listening.c's take).
pub fn inherited_writer(value: u64) -> Option<std::fs::File> {
    if value == 0 {
        return None;
    }
    #[cfg(windows)]
    {
        use windows_sys::Win32::Foundation::{HANDLE_FLAG_INHERIT, SetHandleInformation};
        let h = value as usize as windows_sys::Win32::Foundation::HANDLE;
        // SAFETY: the starter made this handle inheritable for us; we take it over.
        if unsafe { SetHandleInformation(h, HANDLE_FLAG_INHERIT, 0) } == 0 {
            return None;
        }
        crate::win::adopt(value).map(std::fs::File::from)
    }
    #[cfg(unix)]
    {
        use std::os::fd::FromRawFd;
        if value > i32::MAX as u64 {
            return None;
        }
        let fd = value as i32;
        // SAFETY: marks the inherited descriptor close-on-exec, then owns it.
        unsafe {
            if libc::fcntl(fd, libc::F_SETFD, libc::FD_CLOEXEC) == -1 {
                return None;
            }
            Some(std::fs::File::from_raw_fd(fd))
        }
    }
}

/// Starts a detached server, `<the world's file> [-v...] -D -S "<label>" [-f "<file>"]...`, and
/// waits until it says it listens (win32_launch_server). The server is told the write end of a
/// pipe (ORDOS_LISTENING), the only handle it inherits, and writes "listening\n" there once it
/// accepts connections (kb ordos-no-polling-between-our-pieces). The config files go on the
/// command line, since a server started this way inherits none; `cfg_quiet` (no -f given)
/// passes none. Ok once it said so; an error if it couldn't start or ended first.
pub fn launch_server(label: &str, cfg_files: &[String], cfg_quiet: bool) -> std::io::Result<()> {
    let exe = crate::self_path().ok_or_else(|| std::io::Error::other("the world's file is unknown"))?;
    let mut args: Vec<String> = Vec::new();
    for _ in 0..crate::log_level().min(2) {
        args.push("-v".into());
    }
    args.push("-D".into());
    args.push("-S".into());
    args.push(label.into());
    if !cfg_quiet {
        for f in cfg_files {
            args.push("-f".into());
            args.push(f.clone());
        }
    }
    #[cfg(windows)]
    let said = windows_impl::launch_server(&exe, label, &args, cfg_files, cfg_quiet)?;
    #[cfg(unix)]
    let said = unix_impl::launch_server(&exe, &args)?;
    if said != b"listening\n" {
        crate::debug("the server ended before it listened");
        return Err(std::io::Error::other("the server ended before it listened"));
    }
    Ok(())
}

/// Reads what a starter's pipe says, up to 31 bytes or its end.
fn read_said(mut r: impl Read) -> Vec<u8> {
    let mut said = Vec::new();
    let mut buf = [0u8; 32];
    while said.len() < 31 {
        match r.read(&mut buf[..31 - said.len()]) {
            Ok(0) | Err(_) => break,
            Ok(n) => said.extend_from_slice(&buf[..n]),
        }
    }
    said
}

/// Hands a link, file, folder or program past the fence to the PC, opened as the desktop opens
/// it (Windows: the shell's "open", as Explorer would, on a thread of its own since a handler may
/// take a moment; elsewhere xdg-open in a session of its own), by the sessions role, in no job of
/// the world's: it outlives the pane that asked (cmd-open-outside.c's OS half).
pub fn open_outside(target: &str, parameters: Option<&str>, dir: Option<&Path>) -> std::io::Result<()> {
    #[cfg(windows)]
    {
        windows_impl::open_outside(target, parameters, dir)
    }
    #[cfg(unix)]
    {
        use std::os::unix::process::CommandExt;
        let mut cmd = std::process::Command::new(if cfg!(target_os = "macos") { "open" } else { "xdg-open" });
        cmd.arg(target);
        if let Some(p) = parameters {
            cmd.args(p.split_whitespace());
        }
        if let Some(d) = dir {
            cmd.current_dir(d);
        }
        let handled = crate::signal::handled();
        // SAFETY: between fork and exec only async-signal-safe calls.
        unsafe {
            cmd.pre_exec(move || {
                crate::signal::child_defaults(&handled);
                libc::setsid();
                Ok(())
            });
        }
        cmd.stdin(std::process::Stdio::null());
        let mut child = cmd.spawn()?;
        // Reaped on a thread of its own; it is no longer the world's.
        let _ = std::thread::Builder::new().stack_size(64 * 1024).spawn(move || {
            let _ = child.wait();
        });
        Ok(())
    }
}

/// Windows power-throttles a process with no window of its own (EcoQoS): on a hybrid CPU it
/// runs on the efficiency cores and its timers are coalesced. Every key goes through the
/// server's one thread, so the server opts out (TMUX-251: a pane listing took 560-960 ms
/// throttled, ~150 ms not) (win32_full_speed). Nothing elsewhere.
pub fn full_speed() {
    #[cfg(windows)]
    windows_impl::full_speed();
}

/// What this process runs inside, for the flight record: a package or job can end it with no
/// warning (win32_origin). "no package, no job" elsewhere.
pub fn origin() -> String {
    #[cfg(windows)]
    {
        windows_impl::origin()
    }
    #[cfg(unix)]
    {
        "no package, no job".to_owned()
    }
}

#[cfg(windows)]
mod windows_impl {
    use super::*;
    use crate::win::{self, owned, raw, wide};
    use std::ffi::c_void;
    use std::os::windows::fs::OpenOptionsExt;
    use std::os::windows::io::OwnedHandle;
    use windows_sys::Win32::Foundation::{
        ERROR_ACCESS_DENIED, GetLastError, HANDLE, HANDLE_FLAG_INHERIT, SetHandleInformation,
    };
    use windows_sys::Win32::Security::SECURITY_ATTRIBUTES;
    use windows_sys::Win32::Storage::FileSystem::{BY_HANDLE_FILE_INFORMATION, GetFileInformationByHandle};
    use windows_sys::Win32::System::Pipes::CreatePipe;
    use windows_sys::Win32::System::Threading::{
        CREATE_BREAKAWAY_FROM_JOB, CREATE_NO_WINDOW, CREATE_SUSPENDED, CREATE_UNICODE_ENVIRONMENT,
        CreateProcessW, DETACHED_PROCESS, DeleteProcThreadAttributeList,
        EXTENDED_STARTUPINFO_PRESENT, InitializeProcThreadAttributeList,
        LPPROC_THREAD_ATTRIBUTE_LIST, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, PROCESS_INFORMATION,
        STARTF_USESTDHANDLES, STARTUPINFOEXW, TerminateProcess, UpdateProcThreadAttribute,
    };

    pub fn file_identity(path: &Path) -> Option<(u32, u32, u32)> {
        let f = std::fs::OpenOptions::new().access_mode(0).open(path).ok()?;
        // SAFETY: info is filled by the call on a file we hold open.
        unsafe {
            let mut info: BY_HANDLE_FILE_INFORMATION = std::mem::zeroed();
            if GetFileInformationByHandle(raw(&f), &mut info) == 0 {
                return None;
            }
            Some((info.dwVolumeSerialNumber, info.nFileIndexHigh, info.nFileIndexLow))
        }
    }

    /// A process attribute list that frees itself.
    pub struct AttributeList {
        buf: Vec<usize>,
    }

    impl AttributeList {
        pub fn new(count: u32) -> std::io::Result<AttributeList> {
            let mut size = 0usize;
            // SAFETY: asks only for the size.
            unsafe { InitializeProcThreadAttributeList(std::ptr::null_mut(), count, 0, &mut size) };
            let mut buf = vec![0usize; size.div_ceil(std::mem::size_of::<usize>()).max(1)];
            // SAFETY: buf holds size bytes.
            if unsafe { InitializeProcThreadAttributeList(buf.as_mut_ptr() as _, count, 0, &mut size) } == 0 {
                return Err(win::last_error());
            }
            Ok(AttributeList { buf })
        }

        pub fn ptr(&mut self) -> LPPROC_THREAD_ATTRIBUTE_LIST {
            self.buf.as_mut_ptr() as LPPROC_THREAD_ATTRIBUTE_LIST
        }

        /// Sets an attribute; `value` must outlive the list's use.
        pub fn set(&mut self, attribute: usize, value: *const c_void, size: usize) -> std::io::Result<()> {
            // SAFETY: the caller keeps value alive while the list is used.
            if unsafe {
                UpdateProcThreadAttribute(self.ptr(), 0, attribute, value, size, std::ptr::null_mut(), std::ptr::null())
            } == 0
            {
                return Err(win::last_error());
            }
            Ok(())
        }
    }

    impl Drop for AttributeList {
        fn drop(&mut self) {
            // SAFETY: initialised in new.
            unsafe { DeleteProcThreadAttributeList(self.ptr()) };
        }
    }

    /// A child of a packaged desktop app stays in the app's container, even though
    /// CREATE_BREAKAWAY_FROM_JOB reports success, and the app's next update ends it: this
    /// policy takes it out (win32_leave_package).
    pub fn leave_package(list: &mut AttributeList) {
        static POLICY: u32 = 0x1; // PROCESS_CREATION_DESKTOP_APP_BREAKAWAY_ENABLE_PROCESS_TREE
        const DESKTOP_APP_POLICY: usize = 18 | 0x00020000; // ProcThreadAttributeValue(18, FALSE, TRUE, FALSE)
        let _ = list.set(DESKTOP_APP_POLICY, &POLICY as *const u32 as *const c_void, 4);
    }

    /// The environment as a Unicode block, "K=V\0...\0\0"; None for the server's own.
    pub fn env_block(env: &BTreeMap<String, String>) -> Option<Vec<u16>> {
        if env.is_empty() {
            return None;
        }
        let mut block = Vec::new();
        for (k, v) in env {
            block.extend(format!("{k}={v}").encode_utf16());
            block.push(0);
        }
        block.push(0);
        Some(block)
    }

    /// The folders a program name is searched in before the child's PATH, as CreateProcess
    /// would: the world's folder, the current folder, the system folder, the Windows folder.
    pub fn search_dirs() -> Vec<PathBuf> {
        use windows_sys::Win32::System::SystemInformation::{GetSystemDirectoryW, GetWindowsDirectoryW};
        let mut dirs = Vec::new();
        if let Some(d) = win::module_folder() {
            dirs.push(d);
        }
        if let Ok(d) = std::env::current_dir() {
            dirs.push(d);
        }
        let mut buf = [0u16; 260];
        // SAFETY: buf holds 260 characters.
        let n = unsafe { GetSystemDirectoryW(buf.as_mut_ptr(), 260) } as usize;
        if n > 0 && n < 260 {
            dirs.push(win::from_wide_path(&buf[..n]));
        }
        // SAFETY: as above.
        let n = unsafe { GetWindowsDirectoryW(buf.as_mut_ptr(), 260) } as usize;
        if n > 0 && n < 260 {
            dirs.push(win::from_wide_path(&buf[..n]));
        }
        dirs
    }

    /// The command line a Spawn runs.
    pub fn command_line(spawn: &Spawn) -> String {
        match &spawn.command_line {
            Some(line) => line.clone(),
            None => {
                let mut words = vec![spawn.program.to_string_lossy().into_owned()];
                words.extend(spawn.args.iter().cloned());
                quote_args(&words)
            }
        }
    }

    /// Two ends of an anonymous pipe, the child's end inheritable.
    fn pipe(child_reads: bool) -> std::io::Result<(OwnedHandle, OwnedHandle)> {
        let sa = SECURITY_ATTRIBUTES {
            nLength: std::mem::size_of::<SECURITY_ATTRIBUTES>() as u32,
            lpSecurityDescriptor: std::ptr::null_mut(),
            bInheritHandle: 1,
        };
        let (mut r, mut w): (HANDLE, HANDLE) = (std::ptr::null_mut(), std::ptr::null_mut());
        // SAFETY: r and w receive the two ends.
        if unsafe { CreatePipe(&mut r, &mut w, &sa, 0) } == 0 {
            return Err(win::last_error());
        }
        let (r, w) = (owned(r).unwrap(), owned(w).unwrap());
        // The server's end is not inherited.
        let ours = if child_reads { &w } else { &r };
        // SAFETY: a handle we own.
        unsafe { SetHandleInformation(raw(ours), HANDLE_FLAG_INHERIT, 0) };
        Ok((r, w))
    }

    fn inheritable_copy(h: HANDLE) -> std::io::Result<OwnedHandle> {
        let c = win::duplicate(h)?;
        // SAFETY: a handle we own.
        unsafe { SetHandleInformation(raw(&c), HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT) };
        Ok(c)
    }

    pub fn start_suspended(id: SourceId, spawn: &Spawn, to_loop: Sender<Input>) -> std::io::Result<Suspended> {
        let line = command_line(spawn);
        // The child inherits its standard handles and nothing else of the server's.
        let (stdin_child, stdout_child, ours_in, ours_out);
        match &spawn.log {
            Some(log) => {
                let null = std::fs::OpenOptions::new().read(true).open("NUL")?;
                stdin_child = inheritable_copy(raw(&null))?;
                stdout_child = inheritable_copy(raw(log))?;
                ours_in = None;
                ours_out = None;
            }
            None => {
                let (in_r, in_w) = pipe(true)?;
                let (out_r, out_w) = pipe(false)?;
                stdin_child = in_r;
                stdout_child = out_w;
                ours_in = Some(in_w);
                ours_out = Some(out_r);
            }
        }
        let inherit: [HANDLE; 2] = [raw(&stdin_child), raw(&stdout_child)];
        let mut list = AttributeList::new(1)?;
        list.set(
            PROC_THREAD_ATTRIBUTE_HANDLE_LIST as usize,
            inherit.as_ptr() as *const c_void,
            std::mem::size_of_val(&inherit),
        )?;

        let application = child_application(&line, &spawn.env, &search_dirs())?;
        let app_w = application.as_ref().map(wide);
        let mut line_w = wide(&line);
        let cwd_w = spawn.cwd.as_ref().filter(|c| !c.as_os_str().is_empty()).map(wide);
        let block = env_block(&spawn.env);

        // SAFETY: zeroed is the documented starting state for these structures.
        let mut si: STARTUPINFOEXW = unsafe { std::mem::zeroed() };
        si.StartupInfo.cb = std::mem::size_of::<STARTUPINFOEXW>() as u32;
        si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
        si.StartupInfo.hStdInput = inherit[0];
        si.StartupInfo.hStdOutput = inherit[1];
        si.StartupInfo.hStdError = inherit[1];
        si.lpAttributeList = list.ptr();
        let mut flags = EXTENDED_STARTUPINFO_PRESENT | CREATE_UNICODE_ENVIRONMENT | CREATE_SUSPENDED;
        if spawn.hidden {
            flags |= CREATE_NO_WINDOW;
        }
        // SAFETY: as above.
        let mut pi: PROCESS_INFORMATION = unsafe { std::mem::zeroed() };
        // SAFETY: every pointer is a NUL-ended buffer or null, alive for the call.
        let ok = unsafe {
            CreateProcessW(
                app_w.as_ref().map_or(std::ptr::null(), |a| a.as_ptr()),
                line_w.as_mut_ptr(),
                std::ptr::null(),
                std::ptr::null(),
                1,
                flags,
                block.as_ref().map_or(std::ptr::null(), |b| b.as_ptr() as *const c_void),
                cwd_w.as_ref().map_or(std::ptr::null(), |c| c.as_ptr()),
                &si.StartupInfo,
                &mut pi,
            )
        };
        if ok == 0 {
            return Err(win::last_error());
        }
        let process = owned(pi.hProcess).unwrap();
        let thread = owned(pi.hThread).unwrap();
        drop(list);
        drop(stdin_child);
        drop(stdout_child);

        // A start meant to come to the front may take the foreground, it alone, while it is
        // still suspended (ASFW_ANY gave every process the right).
        if spawn.front {
            use windows_sys::Win32::UI::WindowsAndMessaging::AllowSetForegroundWindow;
            // SAFETY: a plain call with the new pid.
            unsafe { AllowSetForegroundWindow(pi.dwProcessId) };
        }
        // In its job before it starts anything; with none it never runs.
        let in_job = match spawn.successor_of {
            Some(asker) => crate::jobs::join(asker, pi.dwProcessId),
            None => crate::jobs::start(pi.dwProcessId),
        };
        if !in_job {
            // SAFETY: the process we just made, suspended.
            unsafe { TerminateProcess(raw(&process), 1) };
            return Err(std::io::Error::other(format!(
                "can't give {} a job",
                first_word(&line)
            )));
        }
        if let Some(out) = ours_out {
            read_into_loop(std::fs::File::from(out), id, to_loop);
        }
        let input = ours_in.map(|w| ChildInput::new(std::fs::File::from(w)));
        Ok(Suspended { pid: pi.dwProcessId, input, process, thread })
    }

    pub fn launch_server(
        exe: &Path,
        label: &str,
        _args: &[String],
        cfg_files: &[String],
        cfg_quiet: bool,
    ) -> std::io::Result<Vec<u8>> {
        // The command line as the C wrote it: each value quoted as it is.
        let level = crate::log_level();
        let mut line = format!(
            "\"{}\" {}{}-D -S \"{}\"",
            exe.display(),
            if level > 0 { "-v " } else { "" },
            if level > 1 { "-v " } else { "" },
            label
        );
        if !cfg_quiet {
            for f in cfg_files {
                line.push_str(&format!(" -f \"{f}\""));
            }
        }
        if line.len() >= 8192 {
            return Err(std::io::Error::other("the server's command line is too long"));
        }
        // The write end is inherited by the server alone (the handle list).
        let (readp, writep) = pipe(false)?;
        let mut list = AttributeList::new(2)?;
        let inherit: [HANDLE; 1] = [raw(&writep)];
        list.set(
            PROC_THREAD_ATTRIBUTE_HANDLE_LIST as usize,
            inherit.as_ptr() as *const c_void,
            std::mem::size_of_val(&inherit),
        )?;
        leave_package(&mut list);
        // The server's environment is this process's with the pipe named in it.
        let mut env: BTreeMap<String, String> = std::env::vars_os()
            .map(|(k, v)| (k.to_string_lossy().into_owned(), v.to_string_lossy().into_owned()))
            .filter(|(k, _)| !k.eq_ignore_ascii_case("ORDOS_LISTENING"))
            .collect();
        env.insert("ORDOS_LISTENING".into(), (raw(&writep) as usize).to_string());
        let block = env_block(&env).unwrap();
        let mut line_w = wide(&line);

        // SAFETY: zeroed is the documented starting state.
        let mut si: STARTUPINFOEXW = unsafe { std::mem::zeroed() };
        si.StartupInfo.cb = std::mem::size_of::<STARTUPINFOEXW>() as u32;
        si.lpAttributeList = list.ptr();
        let flags = DETACHED_PROCESS | CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT | CREATE_UNICODE_ENVIRONMENT;
        // CREATE_BREAKAWAY_FROM_JOB detaches the server from a job the parent is in (sshd's
        // session job), so closing an SSH connection doesn't end it; without the right to break
        // away, start it without.
        let mut pi: PROCESS_INFORMATION = unsafe { std::mem::zeroed() };
        let create = |flags: u32, pi: &mut PROCESS_INFORMATION, line_w: &mut Vec<u16>| {
            // SAFETY: every pointer is alive for the call.
            unsafe {
                CreateProcessW(
                    std::ptr::null(),
                    line_w.as_mut_ptr(),
                    std::ptr::null(),
                    std::ptr::null(),
                    1,
                    flags,
                    block.as_ptr() as *const c_void,
                    std::ptr::null(),
                    &si.StartupInfo,
                    pi,
                )
            }
        };
        let mut started = create(flags | CREATE_BREAKAWAY_FROM_JOB, &mut pi, &mut line_w);
        // SAFETY: read straight after the call.
        if started == 0 && unsafe { GetLastError() } == ERROR_ACCESS_DENIED {
            started = create(flags, &mut pi, &mut line_w);
        }
        let error = win::last_error();
        drop(list);
        // Only the server's copy is left: its end, said or not, ends the pipe.
        drop(writep);
        if started == 0 {
            return Err(error);
        }
        drop(owned(pi.hThread));
        drop(owned(pi.hProcess));
        Ok(read_said(std::fs::File::from(readp)))
    }

    pub fn open_outside(target: &str, parameters: Option<&str>, dir: Option<&Path>) -> std::io::Result<()> {
        // Handed to Windows on a person's asking, a window it opens may take the foreground.
        // Which process opens it isn't known until the shell has started it, and may be an app
        // already running (a browser takes a link in its own process), so no one process can
        // be named (cmd_open_outside_exec; a role's start grants that process alone).
        {
            use windows_sys::Win32::UI::WindowsAndMessaging::{ASFW_ANY, AllowSetForegroundWindow};
            // SAFETY: a plain call with a constant.
            unsafe { AllowSetForegroundWindow(ASFW_ANY) };
        }
        let file = wide(target);
        let params = parameters.map(wide);
        let dir = dir.map(wide);
        std::thread::Builder::new()
            .name("ordos-open-outside".into())
            .spawn(move || {
                use windows_sys::Win32::System::Com::{COINIT_APARTMENTTHREADED, COINIT_DISABLE_OLE1DDE, CoInitializeEx, CoUninitialize};
                use windows_sys::Win32::UI::Shell::{SEE_MASK_FLAG_NO_UI, SEE_MASK_NOASYNC, SHELLEXECUTEINFOW, ShellExecuteExW};
                use windows_sys::Win32::UI::WindowsAndMessaging::SW_SHOWNORMAL;
                let verb = wide("open");
                // SAFETY: COM for the shell's handlers on this thread; every string outlives the call.
                unsafe {
                    CoInitializeEx(std::ptr::null(), (COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE) as u32);
                    let mut sei: SHELLEXECUTEINFOW = std::mem::zeroed();
                    sei.cbSize = std::mem::size_of::<SHELLEXECUTEINFOW>() as u32;
                    sei.fMask = SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI;
                    sei.lpVerb = verb.as_ptr();
                    sei.lpFile = file.as_ptr();
                    sei.lpParameters = params.as_ref().map_or(std::ptr::null(), |p| p.as_ptr());
                    sei.lpDirectory = dir.as_ref().map_or(std::ptr::null(), |d| d.as_ptr());
                    sei.nShow = SW_SHOWNORMAL;
                    if ShellExecuteExW(&mut sei) == 0 {
                        crate::debug(&format!("hand-outside: error {}", GetLastError()));
                    }
                    CoUninitialize();
                }
            })?;
        Ok(())
    }

    pub fn full_speed() {
        use windows_sys::Win32::System::Threading::{
            GetCurrentProcess, PROCESS_POWER_THROTTLING_CURRENT_VERSION,
            PROCESS_POWER_THROTTLING_EXECUTION_SPEED, PROCESS_POWER_THROTTLING_STATE,
            ProcessPowerThrottling, SetProcessInformation,
        };
        const IGNORE_TIMER_RESOLUTION: u32 = 0x4;
        let state = PROCESS_POWER_THROTTLING_STATE {
            Version: PROCESS_POWER_THROTTLING_CURRENT_VERSION,
            ControlMask: PROCESS_POWER_THROTTLING_EXECUTION_SPEED | IGNORE_TIMER_RESOLUTION,
            StateMask: 0,
        };
        // SAFETY: the structure this information class takes.
        unsafe {
            SetProcessInformation(
                GetCurrentProcess(),
                ProcessPowerThrottling,
                &state as *const _ as *const c_void,
                std::mem::size_of_val(&state) as u32,
            )
        };
    }

    pub fn origin() -> String {
        use windows_sys::Win32::Storage::Packaging::Appx::GetCurrentPackageFullName;
        use windows_sys::Win32::System::JobObjects::IsProcessInJob;
        use windows_sys::Win32::System::Threading::GetCurrentProcess;
        let mut job = 0;
        // SAFETY: asks about this process.
        unsafe { IsProcessInJob(GetCurrentProcess(), std::ptr::null_mut(), &mut job) };
        let job = if job != 0 { "in a job" } else { "no job" };
        let mut buf = [0u16; 128];
        let mut len = buf.len() as u32;
        // SAFETY: buf holds len characters.
        if unsafe { GetCurrentPackageFullName(&mut len, buf.as_mut_ptr()) } == 0 {
            format!("package {}, {job}", win::from_wide(&buf))
        } else {
            format!("no package, {job}")
        }
    }
}

#[cfg(unix)]
mod unix_impl {
    use super::*;
    use std::os::fd::{AsRawFd, OwnedFd};
    use std::os::unix::process::CommandExt;
    use std::process::{Command, Stdio};

    pub fn start_suspended(id: SourceId, spawn: &Spawn, to_loop: Sender<Input>) -> std::io::Result<Suspended> {
        let mut cmd = Command::new(&spawn.program);
        if let Some(argv0) = &spawn.argv0 {
            cmd.arg0(argv0);
        }
        cmd.args(&spawn.args);
        if !spawn.env.is_empty() {
            cmd.env_clear().envs(&spawn.env);
        }
        if let Some(cwd) = spawn.cwd.as_ref().filter(|c| !c.as_os_str().is_empty()) {
            cmd.current_dir(cwd);
        }
        let (mut out_r, mut in_w) = (None, None);
        match &spawn.log {
            Some(log) => {
                cmd.stdin(Stdio::null());
                cmd.stdout(log.try_clone()?);
                cmd.stderr(log.try_clone()?);
            }
            None => {
                let (r, w) = std::io::pipe()?;
                cmd.stdout(w.try_clone()?);
                cmd.stderr(w);
                out_r = Some(r);
                cmd.stdin(Stdio::piped());
            }
        }
        // std's spawn waits for exec, so a Unix program can't be held: it runs from here.
        let handled = crate::signal::handled();
        // SAFETY: between fork and exec only async-signal-safe calls.
        unsafe {
            cmd.pre_exec(move || {
                crate::signal::child_defaults(&handled);
                libc::setsid();
                Ok(())
            });
        }
        let mut child = cmd.spawn()?;
        drop(cmd);
        if let Some(stdin) = child.stdin.take() {
            in_w = Some(ChildInput::new(stdin));
        }
        if let Some(r) = out_r {
            read_into_loop(r, id, to_loop);
        }
        let pid = child.id();
        Ok(Suspended { pid, input: in_w, child })
    }

    pub fn launch_server(exe: &Path, args: &[String]) -> std::io::Result<Vec<u8>> {
        let (readp, writep) = std::io::pipe()?;
        let wfd: OwnedFd = writep.into();
        let raw = wfd.as_raw_fd();
        let mut cmd = Command::new(exe);
        cmd.args(args)
            .env("ORDOS_LISTENING", raw.to_string())
            .stdin(Stdio::null())
            .stdout(Stdio::null())
            .stderr(Stdio::null());
        let handled = crate::signal::handled();
        // SAFETY: between fork and exec only async-signal-safe calls.
        unsafe {
            cmd.pre_exec(move || {
                crate::signal::child_defaults(&handled);
                libc::setsid();
                // The pipe's write end survives exec, at its number.
                libc::fcntl(raw, libc::F_SETFD, 0);
                Ok(())
            });
        }
        let mut child = cmd.spawn()?;
        drop(cmd);
        drop(wfd);
        // The server runs on in its own session; it is reaped here once it ends.
        let _ = std::thread::Builder::new().stack_size(64 * 1024).spawn(move || {
            let _ = child.wait();
        });
        Ok(read_said(readp))
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn quoting_matches_the_c_runtimes_split() {
        assert_eq!(quote_args(&["a", "b"]), "a b");
        assert_eq!(quote_args(&["a b"]), "\"a b\"");
        assert_eq!(quote_args(&[""]), "\"\"");
        assert_eq!(quote_args(&["say \"hi\""]), "\"say \\\"hi\\\"\"");
        assert_eq!(quote_args(&["C:\\dir with space\\"]), "\"C:\\dir with space\\\\\"");
        assert_eq!(quote_args(&["a\\\\\"b"]), "\"a\\\\\\\\\\\"b\"");
        assert_eq!(quote_args(&["C:\\plain\\path"]), "C:\\plain\\path");
        assert_eq!(quote_args(&["tab\there"]), "\"tab\there\"");
    }

    #[test]
    fn shell_flags_and_absolute_paths() {
        assert_eq!(shell_command_flag("C:\\Windows\\System32\\cmd.exe"), "/c");
        assert_eq!(shell_command_flag("CMD"), "/c");
        assert_eq!(shell_command_flag("pwsh"), "-c");
        assert_eq!(shell_command_flag("/bin/sh"), "-c");
        assert!(path_is_absolute("/x"));
        assert!(!path_is_absolute("x/y"));
        if cfg!(windows) {
            assert!(path_is_absolute("D:\\x"));
            assert!(path_is_absolute("D:/x"));
            assert!(path_is_absolute("\\\\server\\share"));
            assert!(!path_is_absolute("D:x"));
        }
    }

    #[test]
    fn windows_exit_codes_fit_a_byte_or_read_255() {
        assert_eq!(ExitStatus::from_windows_code(75), ExitStatus::Exited(75));
        assert_eq!(ExitStatus::from_windows_code(0xC000004B), ExitStatus::Exited(255));
        assert_eq!(ExitStatus::from_windows_code(256), ExitStatus::Exited(255));
    }

    #[test]
    fn first_words_as_commandlinetoargvw_reads_them() {
        assert_eq!(first_word("\"C:\\a b\\x.exe\" -c y"), "C:\\a b\\x.exe");
        assert_eq!(first_word("pwsh -NoLogo"), "pwsh");
        assert_eq!(first_word("pwsh\t-x"), "pwsh");
        assert_eq!(first_word(""), "");
    }

    #[test]
    fn child_path_finds_programs_in_the_childs_path() {
        let dir = std::env::temp_dir().join(format!("ordos-p1-path-{}", std::process::id()));
        let spaced = dir.join("with space");
        std::fs::create_dir_all(&spaced).unwrap();
        std::fs::write(spaced.join("tool.exe"), b"").unwrap();
        std::fs::write(spaced.join("other.cmd"), b"").unwrap();
        let mut env = BTreeMap::new();
        env.insert("Path".to_owned(), format!("C:\\nowhere;{}", spaced.display()));
        let found = child_application("tool -x", &env, &[]).unwrap();
        assert_eq!(found, Some(spaced.join("tool.exe")));
        assert_eq!(child_application("other.cmd", &env, &[]).unwrap(), Some(spaced.join("other.cmd")));
        assert_eq!(child_application("missing", &env, &[]).unwrap_err().raw_os_error(), Some(2));
        assert_eq!(child_application("C:\\x\\tool.exe", &env, &[]).unwrap(), None);
        assert_eq!(child_application("./tool", &env, &[]).unwrap(), None);
        // A removed PATH finds nothing in it.
        let mut no_path = BTreeMap::new();
        no_path.insert("X".to_owned(), "1".to_owned());
        assert!(child_application("tool", &no_path, &[]).is_err());
        // The folders before PATH come first.
        assert_eq!(
            child_application("tool", &no_path, std::slice::from_ref(&spaced)).unwrap(),
            Some(spaced.join("tool.exe"))
        );
        std::fs::remove_dir_all(&dir).unwrap();
    }

    fn echo_spawn() -> Spawn {
        let mut s = Spawn { hidden: true, ..Default::default() };
        if cfg!(windows) {
            s.program = "cmd.exe".into();
            s.command_line = Some("cmd.exe /c echo hello& exit 3".into());
        } else {
            s.program = "/bin/sh".into();
            s.args = vec!["-c".into(), "echo hello; exit 3".into()];
        }
        s
    }

    #[test]
    fn a_started_program_is_read_and_its_exit_seen() {
        let mut r = crate::reactor::Reactor::new();
        let started = start(7, &echo_spawn(), r.sender()).unwrap();
        let (mut out, mut ended, mut exit) = (Vec::new(), false, None);
        while !(ended && exit.is_some()) {
            match r.next() {
                Input::JobOutput(7, Some(b)) => out.extend(b),
                Input::JobOutput(7, None) => ended = true,
                Input::Exited { pid, status } if pid == started.pid => exit = Some(status),
                _ => {}
            }
        }
        assert_eq!(String::from_utf8_lossy(&out).trim(), "hello");
        assert_eq!(exit, Some(ExitStatus::Exited(3)));
    }

    /// argv[0] in place of the program's name, as a login shell is started (`-sh`).
    #[cfg(unix)]
    #[test]
    fn a_program_gets_the_argv0_it_was_given() {
        let s = Spawn {
            program: "/bin/sh".into(),
            args: vec!["-c".into(), r"tr '\0' ' ' < /proc/$$/cmdline".into()],
            hidden: true,
            argv0: Some("-ordos-login-sh".into()),
            ..Default::default()
        };
        let mut r = crate::reactor::Reactor::new();
        let _started = start(10, &s, r.sender()).unwrap();
        let mut out = Vec::new();
        loop {
            match r.next() {
                Input::JobOutput(10, Some(b)) => out.extend(b),
                Input::JobOutput(10, None) => break,
                _ => {}
            }
        }
        let out = String::from_utf8_lossy(&out);
        assert!(out.starts_with("-ordos-login-sh -c "), "{out}");
    }

    #[test]
    fn stdin_reaches_the_child() {
        let mut s = Spawn { hidden: true, ..Default::default() };
        if cfg!(windows) {
            s.program = "findstr".into();
            s.command_line = Some("findstr x".into());
        } else {
            s.program = "/bin/cat".into();
        }
        let mut r = crate::reactor::Reactor::new();
        let started = start(8, &s, r.sender()).unwrap();
        // Written and closed through a shared Started, as a job's owner holds it.
        let shared: &Started = &started;
        let input = shared.input.as_ref().unwrap();
        input.write(b"x1\n");
        input.close();
        // Closed: a later write goes nowhere.
        input.write(b"x2\n");
        let mut out = Vec::new();
        loop {
            match r.next() {
                Input::JobOutput(8, Some(b)) => out.extend(b),
                Input::JobOutput(8, None) => break,
                _ => {}
            }
        }
        assert_eq!(String::from_utf8_lossy(&out).trim(), "x1");
    }

    #[test]
    fn a_missing_program_fails_to_start() {
        let s = Spawn {
            program: "ordos-no-such-program".into(),
            hidden: true,
            ..Default::default()
        };
        let r = crate::reactor::Reactor::new();
        assert!(start(9, &s, r.sender()).is_err());
    }

    #[test]
    fn a_log_takes_the_output() {
        let path = std::env::temp_dir().join(format!("ordos-p1-log-{}", std::process::id()));
        let log = std::fs::File::create(&path).unwrap();
        let mut s = echo_spawn();
        s.log = Some(log);
        let mut r = crate::reactor::Reactor::new();
        let suspended = start_suspended(10, &s, r.sender()).unwrap();
        let pid = suspended.pid();
        let started = suspended.resume(r.sender());
        assert!(started.input.is_none());
        loop {
            if let Input::Exited { pid: p, .. } = r.next() {
                if p == pid {
                    break;
                }
            }
        }
        let text = std::fs::read_to_string(&path).unwrap();
        assert_eq!(text.trim(), "hello");
        let _ = std::fs::remove_file(&path);
    }

    #[test]
    fn parents_and_jobs() {
        let me = std::process::id();
        assert_ne!(pid_parent(me), 0);
        assert!(same_job(me, me));
        assert!(!same_job(me, 0));
    }

    #[test]
    fn same_file_sees_hard_links() {
        let dir = std::env::temp_dir().join(format!("ordos-p1-link-{}", std::process::id()));
        std::fs::create_dir_all(&dir).unwrap();
        let a = dir.join("a");
        std::fs::write(&a, b"x").unwrap();
        std::fs::hard_link(&a, dir.join("b")).unwrap();
        std::fs::write(dir.join("c"), b"x").unwrap();
        assert!(same_file(&a, &dir.join("b")));
        assert!(!same_file(&a, &dir.join("c")));
        std::fs::remove_dir_all(&dir).unwrap();
    }
}
