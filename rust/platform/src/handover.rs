//! The move's OS half, for the conductor (R5; conductor.c's move_spawn, move_write_all, move_writer,
//! move_wait_ack, move_lost_child, move_read_state, move_answer and the TMUX_UPGRADE
//! handshake): the new build started with two pipes it inherits, the state pipe the old build
//! writes the stream to (its length as a u64, then its bytes) and the answer pipe the new
//! build says "ok" or why not on, one line. The only `unsafe` in the crate is here: the OS
//! calls that give a child exactly these handles (a handle list on Windows; descriptors kept
//! across exec on Unix) and that take them up again in the new build.
//!
//! The handshake is the C builds', byte for byte, both ways (a C build moves to a Rust one
//! and back): TMUX_UPGRADE is "<state>,<ack>" (handles as %llu on Windows, descriptors as %d
//! elsewhere), the length is the host's u64 (little-endian on every PC the world runs on),
//! and the answer is a line ending in "\n".

use std::fs::File;
use std::io::{Read, Write};
use std::sync::mpsc;
use std::time::Duration;

/// The handshake's variable.
pub const ENV: &str = "TMUX_UPGRADE";
/// How long the new build has to say it holds everything (MOVE_ACK_TIMEOUT).
pub const ACK_TIMEOUT: Duration = Duration::from_millis(30000);
/// The longest answer line the old build reads (its buffer of 512).
const LINE_MAX: usize = 511;

/// A new build started by the old one (spawn gives it with the state pipe's writing end and
/// the answer pipe's reading end).
pub struct NewBuild {
    pub pid: u32,
    /// Its process handle (Windows), for the parts that copy handles into it.
    pub process: Option<u64>,
    #[cfg(windows)]
    handle: OwnedProcess,
}

/// The words the new build starts with: exe, -v per log level up to two, -D -S socket
/// (move_spawn's argv).
pub fn words(exe: &str, level: u32, socket: &str) -> Vec<String> {
    let mut w = vec![exe.to_string()];
    for _ in 0..level.min(2) {
        w.push("-v".to_string());
    }
    w.extend(["-D", "-S", socket].map(String::from));
    w
}

/// The Windows command line of those words: the exe and socket quoted, as the C wrote it.
pub fn command_line(exe: &str, level: u32, socket: &str) -> String {
    let v = "-v ".repeat(level.min(2) as usize);
    format!("\"{exe}\" {v}-D -S \"{socket}\"")
}

/// Writes all of data (move_write_all).
pub fn write_all(f: &mut File, data: &[u8]) -> std::io::Result<()> {
    f.write_all(data)
}

/// Sends the state: its length as the host's u64, then its bytes.
pub fn send_state(f: &mut File, data: &[u8]) -> std::io::Result<()> {
    f.write_all(&(data.len() as u64).to_ne_bytes())?;
    f.write_all(data)
}

/// Reads the state (move_read_state): None if it can't be read whole.
pub fn read_state(f: &mut impl Read) -> Option<Vec<u8>> {
    let mut n = [0u8; 8];
    f.read_exact(&mut n).ok()?;
    let n = u64::from_ne_bytes(n);
    let n = usize::try_from(n).ok()?;
    let mut data = Vec::new();
    data.try_reserve_exact(n).ok()?;
    f.take(n as u64).read_to_end(&mut data).ok()?;
    (data.len() == n).then_some(data)
}

/// Says one line on the answer pipe (move_answer).
pub fn answer(f: &mut File, line: &str) {
    let _ = f.write_all(line.as_bytes());
    let _ = f.write_all(b"\n");
}

/// What the answer pipe said (move_wait_ack's ends).
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum Ack {
    Ok,
    /// Its line, not "ok": why it can't take over.
    Refused(String),
    /// The pipe ended with no line: it exited.
    Exited,
    /// A line longer than the old build reads.
    TooLong,
    TimedOut,
}

impl Ack {
    /// The cause the old build carries on with (move_wait_ack's texts).
    pub fn cause(&self) -> Option<String> {
        match self {
            Ack::Ok => None,
            Ack::Refused(line) => Some(line.clone()),
            Ack::Exited => Some("the new server exited".into()),
            Ack::TooLong => Some("lost the new server".into()),
            Ack::TimedOut => Some("the new server did not answer".into()),
        }
    }
}

/// Reads one answer line, byte by byte as the C did, so nothing past the line is taken.
pub fn read_line(f: &mut impl Read) -> Ack {
    let mut line = Vec::new();
    let mut b = [0u8; 1];
    loop {
        match f.read(&mut b) {
            Ok(1) => {}
            Err(e) if e.kind() == std::io::ErrorKind::Interrupted => continue,
            _ => return Ack::Exited,
        }
        if b[0] == b'\n' {
            let line = String::from_utf8_lossy(&line).into_owned();
            return if line == "ok" { Ack::Ok } else { Ack::Refused(line) };
        }
        line.push(b[0]);
        if line.len() == LINE_MAX {
            return Ack::TooLong;
        }
    }
}

/// Waits for the new build's line, at most `limit` (move_wait_ack): the pipe is read on a
/// thread of its own, so the wait is the channel's and a new build that never answers can't
/// hold the old one. The pipe ends (Exited) once the new build has exited, since only it
/// holds the writing end.
pub fn wait_ack(ack: File, limit: Duration) -> Ack {
    let (tx, rx) = mpsc::channel();
    let mut ack = ack;
    std::thread::spawn(move || {
        let _ = tx.send(read_line(&mut ack));
    });
    rx.recv_timeout(limit).unwrap_or(Ack::TimedOut)
}

/// Writes the state from a thread of its own (move_writer), so a new build that stops reading
/// can't hold the old one up: the wait for its answer times out and ends it.
pub fn send_state_thread(mut f: File, data: Vec<u8>) -> std::io::Result<std::thread::JoinHandle<()>> {
    std::thread::Builder::new()
        .name("move-state".into())
        .spawn(move || {
            let _ = send_state(&mut f, &data);
        })
}

/// Ends this process at once with code, running no exit handler: the new build holds every
/// console, pty and socket now, and nothing here may close one on the way out (the C's
/// TerminateProcess of itself, or _exit).
pub fn end_self(code: i32) -> ! {
    #[cfg(windows)]
    unsafe {
        use windows_sys::Win32::System::Threading::{GetCurrentProcess, TerminateProcess};
        TerminateProcess(GetCurrentProcess(), code as u32);
    }
    #[cfg(unix)]
    unsafe {
        libc::_exit(code);
    }
    #[allow(unreachable_code)]
    {
        std::process::abort()
    }
}

/// The new build's side of the handshake: the state and answer pipes TMUX_UPGRADE names,
/// taken and the variable removed. None if it doesn't name two (the C's exit(1)).
pub fn take_pipes() -> Option<(File, File)> {
    let value = std::env::var(ENV).ok()?;
    // The variable is the handshake's alone: nothing this build starts inherits it.
    std::env::remove_var(ENV);
    let (a, b) = value.split_once(',')?;
    #[cfg(windows)]
    {
        use std::os::windows::io::{FromRawHandle, RawHandle};
        let a: u64 = a.trim().parse().ok()?;
        let b: u64 = b.trim().parse().ok()?;
        // SAFETY: the old build made these two handles for this process alone and handed it
        // their values; nothing else here holds them.
        unsafe {
            Some((
                File::from_raw_handle(a as usize as RawHandle),
                File::from_raw_handle(b as usize as RawHandle),
            ))
        }
    }
    #[cfg(unix)]
    {
        use std::os::fd::FromRawFd;
        let a: i32 = a.trim().parse().ok()?;
        let b: i32 = b.trim().parse().ok()?;
        if a < 0 || b < 0 {
            return None;
        }
        // SAFETY: as on Windows: descriptors the old build kept open across exec for this.
        unsafe { Some((File::from_raw_fd(a), File::from_raw_fd(b))) }
    }
}

#[cfg(windows)]
struct OwnedProcess(windows_sys::Win32::Foundation::HANDLE);

#[cfg(windows)]
impl Drop for OwnedProcess {
    fn drop(&mut self) {
        // SAFETY: the process handle CreateProcess gave, closed once.
        unsafe {
            windows_sys::Win32::Foundation::CloseHandle(self.0);
        }
    }
}

#[cfg(windows)]
impl NewBuild {
    /// Ends the new build (TerminateProcess of it, then up to 5 s for it to go).
    pub fn kill(&self) {
        use windows_sys::Win32::System::Threading::{TerminateProcess, WaitForSingleObject};
        // SAFETY: our own process handle.
        unsafe {
            TerminateProcess(self.handle.0, 1);
            WaitForSingleObject(self.handle.0, 5000);
        }
    }
}

#[cfg(unix)]
impl NewBuild {
    /// Ends the new build (SIGKILL).
    pub fn kill(&self) {
        // SAFETY: a plain kill of the child's pid.
        unsafe {
            libc::kill(self.pid as libc::pid_t, libc::SIGKILL);
        }
    }

    /// The new build closed its end of the state pipe before taking all of it (a write
    /// failed with `error`): why, from what it said on the answer pipe and how it ended,
    /// reaped here (move_lost_child).
    pub fn lost(&self, ack: &mut File, error: &std::io::Error) -> String {
        let mut line = Vec::new();
        let _ = ack.take(LINE_MAX as u64).read_to_end(&mut line);
        let line = String::from_utf8_lossy(&line);
        let line = line.split(['\r', '\n']).next().unwrap_or("").to_string();
        let mut status = 0;
        let waited = loop {
            // SAFETY: waits for our own child.
            let w = unsafe { libc::waitpid(self.pid as libc::pid_t, &mut status, 0) };
            if w == -1 && std::io::Error::last_os_error().kind() == std::io::ErrorKind::Interrupted {
                continue;
            }
            break w;
        };
        let how = if waited != self.pid as libc::pid_t {
            "ended".to_string()
        } else if libc::WIFEXITED(status) {
            format!("exited with status {}", libc::WEXITSTATUS(status))
        } else if libc::WIFSIGNALED(status) {
            format!("ended by signal {}", libc::WTERMSIG(status))
        } else {
            "ended".to_string()
        };
        let sep = if line.is_empty() { "" } else { ": " };
        format!("can't send the new server its state ({}): it {how}{sep}{line}", strerror(error))
    }
}

/// An error as strerror words it ("Broken pipe"), without Rust's " (os error N)".
#[cfg(unix)]
fn strerror(e: &std::io::Error) -> String {
    let s = e.to_string();
    match s.find(" (os error") {
        Some(i) => s[..i].to_string(),
        None => s,
    }
}

/// Starts the new build (Windows move_spawn): the state pipe's reading end and the answer
/// pipe's writing end are the only handles it inherits (a handle list), it leaves this
/// process's job and package (it outlives this build), and TMUX_UPGRADE names the two.
#[cfg(windows)]
pub fn spawn(exe: &str, level: u32, socket: &str) -> Result<(NewBuild, File, File), String> {
    use std::os::windows::io::FromRawHandle;
    use windows_sys::Win32::Foundation::*;
    use windows_sys::Win32::Security::SECURITY_ATTRIBUTES;
    use windows_sys::Win32::System::Pipes::CreatePipe;
    use windows_sys::Win32::System::Threading::*;

    const DESKTOP_APP_POLICY: usize = 0x0002_0012; // ProcThreadAttributeValue(18, FALSE, TRUE, FALSE)
    const BREAKAWAY_ENABLE_PROCESS_TREE: u32 = 0x1;

    let sa = SECURITY_ATTRIBUTES {
        nLength: std::mem::size_of::<SECURITY_ATTRIBUTES>() as u32,
        lpSecurityDescriptor: std::ptr::null_mut(),
        bInheritHandle: 1,
    };
    let mut state_r: HANDLE = std::ptr::null_mut();
    let mut state_w: HANDLE = std::ptr::null_mut();
    let mut ack_r: HANDLE = std::ptr::null_mut();
    let mut ack_w: HANDLE = std::ptr::null_mut();
    // SAFETY: plain Win32 calls on handles made here; each is owned by a File below or
    // closed on every path.
    unsafe {
        if CreatePipe(&mut state_r, &mut state_w, &sa, 0) == 0 {
            return Err("can't create a pipe".into());
        }
        if CreatePipe(&mut ack_r, &mut ack_w, &sa, 0) == 0 {
            CloseHandle(state_r);
            CloseHandle(state_w);
            return Err("can't create a pipe".into());
        }
        SetHandleInformation(state_w, HANDLE_FLAG_INHERIT, 0);
        SetHandleInformation(ack_r, HANDLE_FLAG_INHERIT, 0);
        let state = File::from_raw_handle(state_w as _);
        let ack = File::from_raw_handle(ack_r as _);

        let mut size: usize = 0;
        InitializeProcThreadAttributeList(std::ptr::null_mut(), 2, 0, &mut size);
        let mut list = vec![0u8; size];
        let attrs = list.as_mut_ptr() as LPPROC_THREAD_ATTRIBUTE_LIST;
        InitializeProcThreadAttributeList(attrs, 2, 0, &mut size);
        let inherit = [state_r, ack_w];
        UpdateProcThreadAttribute(
            attrs,
            0,
            PROC_THREAD_ATTRIBUTE_HANDLE_LIST as usize,
            inherit.as_ptr() as _,
            std::mem::size_of_val(&inherit),
            std::ptr::null_mut(),
            std::ptr::null(),
        );
        // A child of a packaged app stays in the app's container even when its breakaway
        // from the job succeeds; this policy takes it out (win32_leave_package).
        let policy: u32 = BREAKAWAY_ENABLE_PROCESS_TREE;
        UpdateProcThreadAttribute(
            attrs,
            0,
            DESKTOP_APP_POLICY,
            &policy as *const u32 as _,
            std::mem::size_of::<u32>(),
            std::ptr::null_mut(),
            std::ptr::null(),
        );

        let mut si: STARTUPINFOEXW = std::mem::zeroed();
        si.StartupInfo.cb = std::mem::size_of::<STARTUPINFOEXW>() as u32;
        si.lpAttributeList = attrs;
        let mut pi: PROCESS_INFORMATION = std::mem::zeroed();
        let mut cmdline: Vec<u16> = command_line(exe, level, socket)
            .encode_utf16()
            .chain(Some(0))
            .collect();
        std::env::set_var(ENV, format!("{},{}", state_r as usize as u64, ack_w as usize as u64));
        let flags = DETACHED_PROCESS | CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT;
        let create = |flags: u32, pi: &mut PROCESS_INFORMATION, cmdline: &mut Vec<u16>| {
            CreateProcessW(
                std::ptr::null(),
                cmdline.as_mut_ptr(),
                std::ptr::null(),
                std::ptr::null(),
                1,
                flags,
                std::ptr::null(),
                std::ptr::null(),
                &si.StartupInfo,
                pi,
            )
        };
        let mut ok = create(flags | CREATE_BREAKAWAY_FROM_JOB, &mut pi, &mut cmdline);
        if ok == 0 && GetLastError() == ERROR_ACCESS_DENIED {
            ok = create(flags, &mut pi, &mut cmdline);
        }
        let error = GetLastError();
        std::env::remove_var(ENV);
        DeleteProcThreadAttributeList(attrs);
        CloseHandle(state_r);
        CloseHandle(ack_w);
        if ok == 0 {
            return Err(format!("can't start {exe} (error {error})"));
        }
        CloseHandle(pi.hThread);
        let child = NewBuild {
            pid: pi.dwProcessId,
            process: Some(pi.hProcess as usize as u64),
            handle: OwnedProcess(pi.hProcess),
        };
        Ok((child, state, ack))
    }
}

/// Starts the new build (Unix move_spawn): a child of this server, which it outlives, in a
/// session of its own; it keeps every descriptor a part handed over (`kept`) at the same
/// number, and the state pipe's reading end and the answer pipe's writing end besides.
#[cfg(unix)]
pub fn spawn(
    exe: &str,
    level: u32,
    socket: &str,
    kept: &[i32],
) -> Result<(NewBuild, File, File), String> {
    use std::os::fd::{AsRawFd, OwnedFd};
    use std::os::unix::process::CommandExt;

    fn pipe() -> Result<(OwnedFd, OwnedFd), String> {
        let mut fds = [0; 2];
        // SAFETY: pipe2 fills two new descriptors, each owned once below.
        if unsafe { libc::pipe2(fds.as_mut_ptr(), libc::O_CLOEXEC) } != 0 {
            return Err("can't create a pipe".into());
        }
        use std::os::fd::FromRawFd;
        // SAFETY: as above.
        unsafe { Ok((OwnedFd::from_raw_fd(fds[0]), OwnedFd::from_raw_fd(fds[1]))) }
    }
    let (state_r, state_w) = pipe()?;
    let (ack_r, ack_w) = pipe()?;
    let (sr, aw) = (state_r.as_raw_fd(), ack_w.as_raw_fd());
    let mut keep: Vec<i32> = kept.to_vec();
    keep.extend([sr, aw]);

    let w = words(exe, level, socket);
    let mut cmd = std::process::Command::new(exe);
    cmd.args(&w[1..]).env(ENV, format!("{sr},{aw}"));
    // SAFETY: only async-signal-safe calls between fork and exec: fcntl and setsid.
    unsafe {
        cmd.pre_exec(move || {
            for &fd in &keep {
                libc::fcntl(fd, libc::F_SETFD, 0);
            }
            libc::setsid();
            Ok(())
        });
    }
    let child = cmd
        .spawn()
        .map_err(|e| format!("can't run {exe}: {}", strerror(&e)))?;
    drop(state_r);
    drop(ack_w);
    let child = NewBuild {
        pid: child.id(),
        process: None,
    };
    Ok((child, File::from(state_w), File::from(ack_r)))
}

/// A time of day in local time as the move's log lines say it (strftime "%H:%M:%S" of
/// localtime), None if the OS can't say.
pub fn local_clock(t: std::time::SystemTime) -> Option<String> {
    let secs = t.duration_since(std::time::UNIX_EPOCH).ok()?.as_secs();
    #[cfg(windows)]
    {
        use windows_sys::Win32::Foundation::FILETIME;
        use windows_sys::Win32::Storage::FileSystem::FileTimeToLocalFileTime;
        // 100 ns intervals since 1601; the local one by the zone's bias now, which is the
        // time's for the moments the move logs (now, or since a pending role began).
        let ft = (secs + 11_644_473_600) * 10_000_000;
        let ft = FILETIME { dwLowDateTime: ft as u32, dwHighDateTime: (ft >> 32) as u32 };
        let mut local = FILETIME { dwLowDateTime: 0, dwHighDateTime: 0 };
        // SAFETY: a plain conversion between stack values.
        if unsafe { FileTimeToLocalFileTime(&ft, &mut local) } == 0 {
            return None;
        }
        let day = ((local.dwHighDateTime as u64) << 32 | local.dwLowDateTime as u64) / 10_000_000 % 86_400;
        Some(format!("{:02}:{:02}:{:02}", day / 3600, day / 60 % 60, day % 60))
    }
    #[cfg(unix)]
    {
        let t = secs as libc::time_t;
        // SAFETY: localtime_r fills the tm given, nothing shared.
        unsafe {
            let mut tm: libc::tm = std::mem::zeroed();
            if libc::localtime_r(&t, &mut tm).is_null() {
                return None;
            }
            Some(format!("{:02}:{:02}:{:02}", tm.tm_hour, tm.tm_min, tm.tm_sec))
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn the_new_build_starts_with_the_c_words() {
        assert_eq!(words("/b/ordos", 0, "/s"), ["/b/ordos", "-D", "-S", "/s"]);
        assert_eq!(words("/b/ordos", 5, "/s"), ["/b/ordos", "-v", "-v", "-D", "-S", "/s"]);
        assert_eq!(
            command_line("C:\\b\\ordos.exe", 1, "C:\\s"),
            "\"C:\\b\\ordos.exe\" -v -D -S \"C:\\s\""
        );
    }

    #[test]
    fn the_state_is_its_length_then_its_bytes() {
        let mut buf = Vec::new();
        buf.extend_from_slice(&3u64.to_ne_bytes());
        buf.extend_from_slice(b"abc");
        assert_eq!(read_state(&mut &buf[..]).as_deref(), Some(&b"abc"[..]));
        // Short: none.
        assert_eq!(read_state(&mut &buf[..buf.len() - 1]), None);
        assert_eq!(read_state(&mut &b"\x01\x00"[..]), None);
    }

    #[test]
    fn an_answer_line_is_ok_or_why() {
        assert_eq!(read_line(&mut &b"ok\nrest"[..]), Ack::Ok);
        assert_eq!(
            read_line(&mut &b"clients use protocol 7, not 8\n"[..]),
            Ack::Refused("clients use protocol 7, not 8".into())
        );
        assert_eq!(read_line(&mut &b"ok"[..]), Ack::Exited);
        assert_eq!(read_line(&mut &[b'x'; 600][..]), Ack::TooLong);
        assert_eq!(Ack::TimedOut.cause().unwrap(), "the new server did not answer");
        assert_eq!(Ack::Exited.cause().unwrap(), "the new server exited");
        assert_eq!(Ack::TooLong.cause().unwrap(), "lost the new server");
    }

    /// A pipe's answer through the thread: in time, and a writer that never answers.
    #[test]
    fn the_answer_wait_times_out() {
        let (r, mut w) = std::io::pipe().unwrap();
        let r = file_of(r);
        w.write_all(b"ok\n").unwrap();
        assert_eq!(wait_ack(r, Duration::from_secs(5)), Ack::Ok);
        let (r, w) = std::io::pipe().unwrap();
        assert_eq!(wait_ack(file_of(r), Duration::from_millis(50)), Ack::TimedOut);
        drop(w);
        let (r, w) = std::io::pipe().unwrap();
        drop(w);
        assert_eq!(wait_ack(file_of(r), Duration::from_secs(5)), Ack::Exited);
    }

    #[cfg(windows)]
    fn file_of(r: std::io::PipeReader) -> File {
        File::from(std::os::windows::io::OwnedHandle::from(r))
    }
    #[cfg(unix)]
    fn file_of(r: std::io::PipeReader) -> File {
        File::from(std::os::fd::OwnedFd::from(r))
    }
}
