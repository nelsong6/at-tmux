//! ordos's platform (area P1): everything that differs by OS, under one interface, naming
//! nothing above it (interfaces.md 2.3). Ported from ordos/platform's C: win32/ (ConPTY,
//! pipes, jobs, the crash handler, terminfo, the console), osdep-windows.c, osdep-linux.c,
//! osdep-linux-keys.c and platform.c. Not ported: compat/, the other OSes' osdep files
//! (osdep-darwin-keys.c included: no build compiles it, macOS waits for ATT-24), imsg,
//! win32-regex and libevent (std, libc, windows-sys and the regex crate replace them).
//!
//! The server is one thread running one loop ([`reactor`]): every source of input (a pane's
//! output, a client's frames, a child exiting, a timer, a global key, a signal) is read on its
//! own thread or by the OS and delivered to the loop as a [`reactor::Input`]. The loop owns all
//! state and nothing else touches it. That replaces libevent.

pub mod crash;
pub mod desktop;
pub mod handover;
pub mod ipc;
pub mod keys;
pub mod process;
pub mod pty;
pub mod reactor;
pub mod signal;
pub mod system;
pub mod terminfo;
pub mod tty;
#[cfg(windows)]
mod win;
#[cfg(windows)]
pub mod jobs;
#[cfg(windows)]
pub mod windows;

use std::path::PathBuf;
use std::sync::RwLock;

/// Calls the platform makes upward, handed to it once at start by sessions (platform.c's
/// table): the log, its debug lines, fatal, and a crash. Global keys and signals are not
/// upcalls: they arrive in the loop as [`reactor::Input`]s.
#[derive(Clone, Copy)]
pub struct Upcalls {
    pub log: fn(level: logline::Level, text: &str),
    /// A line with key and value fields (log_record's varargs): the message, then each field,
    /// so a reader of fielded lines finds them; a None value leaves its field out.
    pub log_fields: fn(level: logline::Level, message: &str, fields: &[(&str, Option<&str>)]),
    /// A line for the -v log (log_debug); dropped by the receiver when not verbose.
    pub debug: fn(text: &str),
    /// How many -v the server was started with (the server's start passes them on).
    pub log_level: fn() -> u32,
    pub fatal: fn(text: &str) -> !,
    pub crashed: fn(facts: &crash::CrashFacts),
}

/// The platform's state the move carries from one build to the next, by name (the C's
/// platform_state_get/set/remove, kept as server options so the state's format is unchanged).
/// The move implements it over what it hands the new build.
pub trait State {
    fn get(&self, name: &str) -> Option<String>;
    fn set(&mut self, name: &str, value: String);
    fn remove(&mut self, name: &str);
}

static UPCALLS: RwLock<Option<Upcalls>> = RwLock::new(None);

/// Hands the platform its upward calls; first thing in the sessions role's start.
pub fn set_upcalls(calls: Upcalls) {
    *UPCALLS.write().unwrap_or_else(|e| e.into_inner()) = Some(calls);
}

fn upcalls() -> Option<Upcalls> {
    *UPCALLS.read().unwrap_or_else(|e| e.into_inner())
}

/// A debug line (platform_debug).
pub fn debug(text: &str) {
    if let Some(u) = upcalls() {
        (u.debug)(text);
    }
}

/// A log line at `level`.
pub fn log(level: logline::Level, text: &str) {
    if let Some(u) = upcalls() {
        (u.log)(level, text);
    }
}

/// A log line with fields (platform_log with the C's key, value pairs): `message key=value ...`,
/// each field its own, as logline writes them.
pub fn log_fields(level: logline::Level, message: &str, fields: &[(&str, Option<&str>)]) {
    if let Some(u) = upcalls() {
        (u.log_fields)(level, message, fields);
    }
}

/// The -v count (platform_log_level), 0 with no upcalls.
pub fn log_level() -> u32 {
    upcalls().map_or(0, |u| (u.log_level)())
}

/// The process can't go on (platform_fatal): the upcall, else "fatal: <text>" on stderr and
/// exit 1. A caller with an OS error puts its text in `text` ("<what>: <error>").
pub fn fatal(text: &str) -> ! {
    if let Some(u) = upcalls() {
        (u.fatal)(text);
    }
    eprintln!("fatal: {text}");
    std::process::exit(1);
}

pub(crate) fn crashed(facts: &crash::CrashFacts) {
    if let Some(u) = upcalls() {
        (u.crashed)(facts);
    }
}

/// Milliseconds on the OS's monotonic clock (get_timer): QueryPerformanceCounter on Windows,
/// CLOCK_MONOTONIC elsewhere, so a value means the same in every process on the machine.
pub fn timer_ms() -> u64 {
    #[cfg(windows)]
    {
        win::monotonic_ms()
    }
    #[cfg(unix)]
    {
        let mut ts = libc::timespec { tv_sec: 0, tv_nsec: 0 };
        // SAFETY: ts is a valid timespec for the call to fill.
        if unsafe { libc::clock_gettime(libc::CLOCK_MONOTONIC, &mut ts) } != 0 {
            // SAFETY: as above.
            unsafe { libc::clock_gettime(libc::CLOCK_REALTIME, &mut ts) };
        }
        ts.tv_sec as u64 * 1000 + ts.tv_nsec as u64 / 1_000_000
    }
}

/// The world's file name in its folder ("ordos.exe"), set by the program the world is built
/// into, or None: this process's own file.
static WORLD_NAME: RwLock<Option<String>> = RwLock::new(None);

/// Names the world's file in the running file's folder (platform_set_world_file).
pub fn set_world_file(name: Option<&str>) {
    *WORLD_NAME.write().unwrap_or_else(|e| e.into_inner()) = name.map(str::to_owned);
}

/// The world's file name, or None when none was set (platform_world_file).
pub fn world_file_name() -> Option<String> {
    WORLD_NAME.read().unwrap_or_else(|e| e.into_inner()).clone()
}

/// The file this process runs, as the OS says. On Linux a file moved over reads
/// "<path> (deleted)": the new build is at <path>.
fn running_file() -> Option<PathBuf> {
    #[cfg(windows)]
    {
        win::module_file()
    }
    #[cfg(target_os = "linux")]
    {
        let path = std::fs::read_link("/proc/self/exe").ok()?;
        let s = path.to_string_lossy();
        match s.strip_suffix(" (deleted)") {
            Some(live) => Some(PathBuf::from(live)),
            None => Some(path),
        }
    }
    #[cfg(all(unix, not(target_os = "linux")))]
    {
        std::env::current_exe().ok()
    }
}

/// The file the world runs from (platform_self_path): with -R the program is a role of the
/// world's one executable (ordos.md 2.1), so the world starts its own roles, and its server, as
/// copies of itself, never by a name on PATH. A command typed by its own name reaches this
/// process through a hard link named for it (Windows reports the link's path as the running
/// file), so the file is the world's own name in the same folder, where every link sits beside it.
pub fn self_path() -> Option<PathBuf> {
    let running = running_file()?;
    match world_file_name() {
        None => Some(running),
        Some(name) => Some(match running.parent() {
            Some(folder) => folder.join(name),
            None => PathBuf::from(name),
        }),
    }
}

/// The world's own file, the executable every role runs from: [`self_path`], or the running
/// file's path as std reads it when the OS says nothing.
pub fn world_file() -> PathBuf {
    self_path()
        .or_else(|| std::env::current_exe().ok())
        .unwrap_or_default()
}

/// Whether process `pid` runs (platform_process_alive). On Windows a process has ended once its
/// process object is signalled: its exit code is there as soon as it starts exiting, while its
/// handles (a window's one-window lock and its pipe) are still open, and a window started in
/// that gap handed itself to the dying one and ended (treadmill's desktop proof, ATT-55).
pub fn process_alive(pid: u32) -> bool {
    #[cfg(windows)]
    {
        win::process_alive(pid)
    }
    #[cfg(unix)]
    {
        // SAFETY: kill with signal 0 only asks whether the process exists.
        pid > 0 && pid <= i32::MAX as u32 && unsafe { libc::kill(pid as i32, 0) } == 0
    }
}

/// The file process `pid` runs, as the OS says (platform_process_file).
pub fn process_file(pid: u32) -> Option<PathBuf> {
    #[cfg(windows)]
    {
        win::process_image(pid)
    }
    #[cfg(target_os = "linux")]
    {
        std::fs::read_link(format!("/proc/{pid}/exe")).ok()
    }
    #[cfg(all(unix, not(target_os = "linux")))]
    {
        let _ = pid;
        None
    }
}

/// The folder a pane's program runs in, as the OS says (osdep_get_cwd). Windows keeps it in
/// the process's PEB, which pwsh's Set-Location doesn't change, so there is none there: the
/// caller falls back to the folder the pane reports itself (OSC 7). On Linux `pid` is the
/// terminal's foreground process group (Pty::foreground), then its session.
pub fn process_folder(pid: u32) -> Option<PathBuf> {
    #[cfg(windows)]
    {
        let _ = pid;
        None
    }
    #[cfg(unix)]
    {
        std::fs::read_link(format!("/proc/{pid}/cwd")).ok()
    }
}

/// The program process `pid` runs, as the OS says (osdep_get_name): on Linux the first word of
/// its command line; on Windows the newest child of the program in its job, else the program
/// itself ([`jobs::pane_command`]).
pub fn process_name(pid: u32) -> Option<String> {
    #[cfg(windows)]
    {
        jobs::pane_command(pid)
    }
    #[cfg(unix)]
    {
        let bytes = std::fs::read(format!("/proc/{pid}/cmdline")).ok()?;
        let first = bytes.split(|b| *b == 0).next()?;
        if first.is_empty() && bytes.is_empty() {
            return None;
        }
        Some(String::from_utf8_lossy(first).into_owned())
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn timer_is_monotonic() {
        let a = timer_ms();
        std::thread::sleep(std::time::Duration::from_millis(20));
        let b = timer_ms();
        assert!(b >= a + 15, "{a} then {b}");
    }

    #[test]
    fn self_path_names_the_world_beside_the_running_file() {
        set_world_file(Some("ordos-test-world"));
        let p = self_path().expect("a running file");
        assert_eq!(p.file_name().unwrap(), "ordos-test-world");
        assert_eq!(p.parent(), running_file().unwrap().parent());
        set_world_file(None);
        assert_eq!(self_path(), running_file());
    }

    #[test]
    fn this_process_is_alive_and_runs_its_file() {
        let me = std::process::id();
        assert!(process_alive(me));
        let file = process_file(me).expect("own file");
        assert_eq!(
            std::fs::canonicalize(file).unwrap(),
            std::fs::canonicalize(std::env::current_exe().unwrap()).unwrap()
        );
    }
}
