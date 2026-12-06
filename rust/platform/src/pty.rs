//! A pane's terminal: a ConPTY on Windows (win32-pty.c, Microsoft's conpty.dll and
//! OpenConsole.exe beside the world when present), a pty on Linux and macOS (spawn.c's
//! fdforkpty). Its output is read on a thread and delivered as
//! [`crate::reactor::Input::PaneOutput`]; its input is written on a thread of its own, so a
//! program that stops reading never holds the loop (the key trace's stuck pane reads
//! [`Pty::backlog`]).
//!
//! For the move ([`Pty::stop`], [`Pty::export`], [`Pty::import`], [`Pty::resume`]): output the
//! reader passed to the loop before a stop is the loop's; what it reads after is the stop's.

use crate::process::{Spawn, Started};
use crate::reactor::{Input, SourceId};
use std::sync::atomic::{AtomicBool, AtomicU64, AtomicUsize, Ordering};
use std::sync::mpsc::{self, Sender};
use std::sync::{Arc, Mutex};
use std::time::Duration;

/// How long a stop lets the program take the input queued for it, its output read meanwhile,
/// before what is left is kept for whoever reads the terminal next. The console is
/// Microsoft's, outside the world: one that hasn't taken a few kilobytes in this long has
/// stopped (TMUX-292).
const STOP_INPUT_WAIT: Duration = Duration::from_millis(5000);

/// Where the reader puts what it reads: the loop, or a stop's buffer.
enum Sink {
    Loop(Sender<Input>),
    Hold(Vec<u8>),
}

/// Bytes of one terminal's output sent to the loop and not yet taken from it: the reader
/// waits while there are [`IN_FLIGHT`] of them, as libevent stopped reading a pane past its
/// watermark, so a program flooding its terminal never fills the loop's one channel ahead of
/// every client's commands. The loop gives them back as it takes each output
/// ([`taken`], from the reactor).
#[derive(Default)]
struct Credit {
    in_flight: Mutex<usize>,
    freed: std::sync::Condvar,
}

/// What a terminal may have in the loop's channel at once.
const IN_FLIGHT: usize = 64 * 1024;

/// Each terminal's credit, by the number its output goes to the loop under.
static CREDITS: Mutex<std::collections::BTreeMap<SourceId, Arc<Credit>>> =
    Mutex::new(std::collections::BTreeMap::new());

fn credits() -> std::sync::MutexGuard<'static, std::collections::BTreeMap<SourceId, Arc<Credit>>> {
    CREDITS.lock().unwrap_or_else(|e| e.into_inner())
}

/// The loop has taken `len` bytes of output `id` sent (the reactor's next and try_next).
pub(crate) fn taken(id: SourceId, len: usize) {
    let credit = credits().get(&id).cloned();
    if let Some(c) = credit {
        let mut n = c.in_flight.lock().unwrap_or_else(|e| e.into_inner());
        *n = n.saturating_sub(len);
        c.freed.notify_all();
    }
}

/// What the reader and writer threads share with the pane.
struct Shared {
    /// Its output in the loop's channel, not yet taken.
    credit: Arc<Credit>,
    /// The number its output goes to the loop under; a retag moves it (a popup's program
    /// becoming a pane's).
    id: AtomicU64,
    sink: Mutex<Sink>,
    closing: AtomicBool,
    /// When the write under way began ([`crate::timer_ms`]), or 0.
    input_since: AtomicU64,
    /// Bytes handed to the writer and not yet taken.
    queued: AtomicUsize,
    /// Input the writer was stopped with, not taken (kept in order, never dropped).
    unwritten: Mutex<Vec<u8>>,
}

impl Shared {
    fn new(id: SourceId, to_loop: Sender<Input>) -> Arc<Shared> {
        let credit = Arc::new(Credit::default());
        credits().insert(id, credit.clone());
        Arc::new(Shared {
            credit,
            id: AtomicU64::new(id),
            sink: Mutex::new(Sink::Loop(to_loop)),
            closing: AtomicBool::new(false),
            input_since: AtomicU64::new(0),
            queued: AtomicUsize::new(0),
            unwritten: Mutex::new(Vec::new()),
        })
    }

    /// Delivers what was read; false once the loop is gone.
    fn deliver(&self, bytes: Option<Vec<u8>>) -> bool {
        let mut sink = self.sink.lock().unwrap_or_else(|e| e.into_inner());
        match &mut *sink {
            Sink::Loop(tx) => {
                if let Some(b) = &bytes {
                    *self.credit.in_flight.lock().unwrap_or_else(|e| e.into_inner()) += b.len();
                }
                tx.send(Input::PaneOutput(self.id.load(Ordering::SeqCst), bytes)).is_ok()
            }
            Sink::Hold(buf) => {
                if let Some(b) = bytes {
                    buf.extend_from_slice(&b);
                }
                true
            }
        }
    }
}

impl Drop for Shared {
    /// Its credit goes with it, unless its number is another terminal's now.
    fn drop(&mut self) {
        let id = self.id.load(Ordering::SeqCst);
        let mut c = credits();
        if c.get(&id).is_some_and(|x| Arc::ptr_eq(x, &self.credit)) {
            c.remove(&id);
        }
    }
}

/// What a stop leaves: the output read since and not yet delivered, and the input the program
/// didn't take, for whoever reads the terminal next to give it.
#[derive(Debug, Default)]
pub struct Stopped {
    pub output: Vec<u8>,
    pub left: Vec<u8>,
    /// The program stopped taking input and some was kept.
    pub stalled: bool,
}

/// A terminal handed to another process (the move), as values in that process: the console's
/// three handles, its pipes and its program on Windows (win32_pty_handoff); the master's
/// descriptor number, kept open across exec, on Unix (signal, reference, conhost and input 0).
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct Handoff {
    pub signal: u64,
    pub reference: u64,
    pub conhost: u64,
    pub input: u64,
    pub output: u64,
    pub process: u64,
    pub pid: u32,
}

/// What [`Pty::adopt`] took: the terminal, its name (ptsname), and its size in cells
/// (TIOCGWINSZ) when it says.
#[cfg(target_os = "linux")]
pub struct Adopted {
    pub pty: Pty,
    pub tty: String,
    pub size: Option<(u16, u16)>,
}

/// Standard handles a program on a terminal gets in place of the terminal's own (a popup's
/// piped input, a picker's output); each None is the terminal's.
#[derive(Default)]
pub struct PtyStdio {
    pub stdin: Option<std::fs::File>,
    pub stdout: Option<std::fs::File>,
}

pub struct Pty {
    pub id: SourceId,
    shared: Arc<Shared>,
    pid: u32,
    input: Option<mpsc::Sender<Vec<u8>>>,
    reader: Option<std::thread::JoinHandle<()>>,
    writer: Option<std::thread::JoinHandle<()>>,
    os: os::Terminal,
}

impl Pty {
    /// Its output goes to the loop as `id` from now on (popup.c's job_transfer: a popup's
    /// program moved into a pane keeps its console and reader).
    pub fn retag(&mut self, id: SourceId) {
        let old = self.shared.id.load(Ordering::SeqCst);
        {
            let mut c = credits();
            c.remove(&old);
            c.insert(id, self.shared.credit.clone());
        }
        self.id = id;
        self.shared.id.store(id, Ordering::SeqCst);
    }

    /// Starts `spawn` on a new terminal of `cols` x `rows`, its output read into the loop as `id`.
    pub fn open(
        id: SourceId,
        spawn: &Spawn,
        cols: u16,
        rows: u16,
        to_loop: Sender<Input>,
    ) -> std::io::Result<(Pty, Started)> {
        Self::open_with(id, spawn, cols, rows, PtyStdio::default(), to_loop)
    }

    /// [`Pty::open`] with standard handles of the caller's in place of the terminal's
    /// (win32_pty_spawn's infd and outfd).
    pub fn open_with(
        id: SourceId,
        spawn: &Spawn,
        cols: u16,
        rows: u16,
        stdio: PtyStdio,
        to_loop: Sender<Input>,
    ) -> std::io::Result<(Pty, Started)> {
        let (terminal, pid) = os::Terminal::spawn(spawn, cols, rows, stdio)?;
        let shared = Shared::new(id, to_loop.clone());
        let mut pty = Pty {
            id,
            shared,
            pid,
            input: None,
            reader: None,
            writer: None,
            os: terminal,
        };
        pty.start_bridges()?;
        #[cfg(windows)]
        {
            let h = pty.os.process_handle().ok_or_else(|| std::io::Error::other("no program"))?;
            let mine = crate::win::duplicate(crate::win::raw(h))?;
            crate::process::watch_handle(mine, pid, to_loop);
        }
        #[cfg(unix)]
        if let Some(child) = pty.os.take_child() {
            crate::process::watch_child(child, to_loop);
        }
        let started = Started {
            pid,
            job: crate::process::Job::of(pid),
            input: None,
        };
        Ok((pty, started))
    }

    /// Starts the reader and writer threads on a fresh state.
    fn start_bridges(&mut self) -> std::io::Result<()> {
        self.shared.closing.store(false, Ordering::SeqCst);
        let (tx, rx) = mpsc::channel::<Vec<u8>>();
        let reader = self.os.reader()?;
        let writer = self.os.writer()?;
        let shared = self.shared.clone();
        self.reader = Some(
            std::thread::Builder::new()
                .name("ordos-pty-out".into())
                .stack_size(128 * 1024)
                .spawn(move || read_loop(reader, shared))?,
        );
        let shared = self.shared.clone();
        self.writer = Some(
            std::thread::Builder::new()
                .name("ordos-pty-in".into())
                .stack_size(128 * 1024)
                .spawn(move || write_loop(writer, rx, shared))?,
        );
        self.input = Some(tx);
        Ok(())
    }

    /// Writes input to the program (keys, paste), on the writer thread.
    pub fn write(&mut self, bytes: &[u8]) -> std::io::Result<()> {
        let Some(tx) = &self.input else {
            return Err(std::io::Error::new(std::io::ErrorKind::BrokenPipe, "the terminal is stopped"));
        };
        self.shared.queued.fetch_add(bytes.len(), Ordering::SeqCst);
        tx.send(bytes.to_vec())
            .map_err(|_| std::io::Error::new(std::io::ErrorKind::BrokenPipe, "the terminal's input has ended"))
    }

    /// The terminal's new size; the pixels reach a Unix pty (TIOCSWINSZ) and nothing on Windows.
    pub fn resize(&mut self, cols: u16, rows: u16, xpixel: u16, ypixel: u16) -> std::io::Result<()> {
        self.os.resize(cols, rows, xpixel, ypixel)
    }

    /// Stops and resumes reading (the move's quiesce and start): [`Pty::stop`] and
    /// [`Pty::resume`], the stop's output and input dropped here; a caller that keeps them
    /// uses those.
    pub fn pause(&mut self, paused: bool) {
        if paused {
            let _ = self.stop();
        } else if let Some(tx) = self.loop_sender() {
            let _ = self.resume(tx);
        }
    }

    fn loop_sender(&self) -> Option<Sender<Input>> {
        match &*self.shared.sink.lock().unwrap_or_else(|e| e.into_inner()) {
            Sink::Loop(tx) => Some(tx.clone()),
            Sink::Hold(_) => self.os.loop_sender.clone(),
        }
    }

    /// Asks the terminal's programs to close, as closing a Windows Terminal tab does: each gets
    /// the console's close event and Windows ends any still running a few seconds later; on
    /// Unix SIGHUP to the program's process group. The output is read until it ends
    /// (win32_pty_close_request).
    pub fn close(&mut self) {
        self.os.close_request(self.pid);
    }

    /// The program has exited: lets the terminal go, so what it left is read and its output
    /// ends (win32_pty_hangup).
    pub fn hangup(&mut self) {
        self.os.hangup();
    }

    /// The program's process.
    pub fn pid(&self) -> u32 {
        self.pid
    }

    /// Bytes written and not yet taken by the program, and for how long writing has been
    /// blocked (the key trace's stuck pane; win32_pty_input_blocked).
    pub fn backlog(&self) -> (usize, Duration) {
        let since = self.shared.input_since.load(Ordering::SeqCst);
        let blocked = if since == 0 {
            Duration::ZERO
        } else {
            Duration::from_millis(crate::timer_ms().saturating_sub(since))
        };
        (self.shared.queued.load(Ordering::SeqCst), blocked)
    }

    /// Unix: the terminal's foreground process group (tcgetpgrp), the program it names
    /// (osdep_get_name). Windows: the pane's program.
    pub fn foreground(&self) -> Option<u32> {
        self.os.foreground(self.pid)
    }

    /// What the pane runs now, for #{pane_current_command}: on Windows its program's newest
    /// child in its job, kept by the naming thread (win32_pane_command_kept); on Unix the
    /// foreground group's program (osdep_get_name).
    pub fn current_command(&self) -> Option<String> {
        #[cfg(windows)]
        {
            crate::jobs::pane_command_kept(self.pid)
        }
        #[cfg(unix)]
        {
            crate::process_name(self.foreground()?)
        }
    }

    /// The folder the pane's program runs in (osdep_get_cwd): the foreground group's, then the
    /// terminal's session's, on Unix; none on Windows (OSC 7 tells it).
    pub fn current_folder(&self) -> Option<std::path::PathBuf> {
        #[cfg(windows)]
        {
            None
        }
        #[cfg(unix)]
        {
            if let Some(p) = self.foreground().and_then(crate::process_folder) {
                return Some(p);
            }
            self.os.session().and_then(crate::process_folder)
        }
    }

    /// Windows: starts `spawn` on this terminal as its program's successor, in its job, which is
    /// the successor's from then on, so the program it replaces may exit and end nothing (kb
    /// ordos-container-is-lifetime). Its pid; its exit reaches the loop (win32_pty_succeed).
    pub fn succeed(&mut self, spawn: &Spawn) -> std::io::Result<u32> {
        let to_loop = self
            .loop_sender()
            .ok_or_else(|| std::io::Error::other("the terminal is stopped"))?;
        let pid = self.os.succeed(spawn, self.pid, to_loop)?;
        self.pid = pid;
        Ok(pid)
    }

    /// The terminal's program is `pid` again: a successor ended before it was up
    /// (win32_pty_restore).
    pub fn restore(&mut self, pid: u32) {
        if self.os.restore(pid) {
            self.pid = pid;
        }
    }

    /// Stops both threads and leaves the terminal as it is, so another process can take it over
    /// (win32_pty_stop). Input already queued goes to the program while its output is still
    /// read (a console whose output nobody reads stops reading its input); what it doesn't take
    /// within [`STOP_INPUT_WAIT`] is kept in `left`, in order. Nothing is written to the terminal
    /// here, so this can't wait on it.
    pub fn stop(&mut self) -> Stopped {
        {
            let mut sink = self.shared.sink.lock().unwrap_or_else(|e| e.into_inner());
            if let Sink::Loop(tx) = &*sink {
                self.os.loop_sender = Some(tx.clone());
            }
            if matches!(*sink, Sink::Loop(_)) {
                *sink = Sink::Hold(Vec::new());
            }
        }
        let mut stalled = false;
        // The writer reads what is queued and stops at its end, output read meanwhile.
        self.input = None;
        if let Some(writer) = self.writer.take() {
            let deadline = crate::timer_ms() + STOP_INPUT_WAIT.as_millis() as u64;
            while !writer.is_finished() {
                if crate::timer_ms() >= deadline {
                    // Not taken in time: what is left is kept.
                    stalled = true;
                    os::cancel(&writer);
                }
                std::thread::sleep(Duration::from_millis(10));
            }
            let _ = writer.join();
        }
        let left = std::mem::take(&mut *self.shared.unwritten.lock().unwrap_or_else(|e| e.into_inner()));
        if !left.is_empty() {
            stalled = true;
        }
        // The reader is cancelled out of its read.
        self.shared.closing.store(true, Ordering::SeqCst);
        if let Some(reader) = self.reader.take() {
            while !reader.is_finished() {
                os::cancel(&reader);
                self.os.wake();
                std::thread::sleep(Duration::from_millis(10));
            }
            let _ = reader.join();
        }
        let output = match &mut *self.shared.sink.lock().unwrap_or_else(|e| e.into_inner()) {
            Sink::Hold(buf) => std::mem::take(buf),
            Sink::Loop(_) => Vec::new(),
        };
        self.shared.queued.store(0, Ordering::SeqCst);
        Stopped { output, left, stalled }
    }

    /// Restarts the threads after [`Pty::stop`] or [`Pty::import`], reading into the loop again
    /// (win32_pty_resume).
    pub fn resume(&mut self, to_loop: Sender<Input>) -> std::io::Result<()> {
        *self.shared.sink.lock().unwrap_or_else(|e| e.into_inner()) = Sink::Loop(to_loop);
        self.start_bridges()
    }

    /// Whether terminals can be handed to another process: conpty.dll's can (Windows' built-in
    /// one can't be packed again on the other side); a Unix pty always (win32_pty_can_export).
    pub fn can_export() -> bool {
        os::can_export()
    }

    /// Copies the terminal into `child` after [`Pty::stop`]: its values there (win32_pty_export).
    pub fn export(&self, child: &crate::process::Process) -> std::io::Result<Handoff> {
        self.os.export(child, self.pid)
    }

    /// Lets go of a terminal handed on by [`Pty::export`] without ending it or its program: the
    /// process that took it holds copies of everything (win32_pty_forget).
    pub fn forget(mut self) {
        self.os.forget();
    }

    /// The terminal's path, as a pane's tty names it: the pty's on Unix (ptsname), none for
    /// a Windows console.
    pub fn path(&self) -> Option<String> {
        self.os.path()
    }

    /// The program on this terminal is now `pid`, one this process didn't start (a terminal
    /// [`Pty::adopt`] took from another server): closing the terminal hangs up its group.
    pub fn set_pid(&mut self, pid: u32) {
        self.pid = pid;
    }

    /// Linux: a copy of another server's terminal (process `server_pid`'s descriptor `fd`,
    /// by pidfd_open and pidfd_getfd), close on exec, read into the loop as `id` from now on
    /// (cmd-adopt-pane.c). Its program is unknown until [`Pty::set_pid`]. Why not, as the C
    /// words it: "server N: ...", "fd F of server N: ...", "fd F of server N is not a
    /// terminal".
    #[cfg(target_os = "linux")]
    pub fn adopt(id: SourceId, server_pid: u32, fd: u32, to_loop: Sender<Input>) -> Result<Adopted, String> {
        use std::os::fd::{AsRawFd, FromRawFd, IntoRawFd, OwnedFd};
        // strerror's words, without Rust's " (os error N)".
        let words = |e: std::io::Error| {
            let s = e.to_string();
            match s.find(" (os error") {
                Some(i) => s[..i].to_string(),
                None => s,
            }
        };
        // SAFETY: pidfd_open returns a new descriptor or -1.
        let pidfd = unsafe { libc::syscall(libc::SYS_pidfd_open, server_pid as libc::pid_t, 0) } as i32;
        if pidfd == -1 {
            return Err(format!("server {server_pid}: {}", words(std::io::Error::last_os_error())));
        }
        // SAFETY: ours, closed when this goes.
        let pidfd = unsafe { OwnedFd::from_raw_fd(pidfd) };
        // SAFETY: pidfd_getfd returns a new descriptor (close on exec) or -1.
        let got = unsafe { libc::syscall(libc::SYS_pidfd_getfd, pidfd.as_raw_fd(), fd as i32, 0) } as i32;
        if got == -1 {
            return Err(format!("fd {fd} of server {server_pid}: {}", words(std::io::Error::last_os_error())));
        }
        drop(pidfd);
        // SAFETY: the copy is ours from here.
        let master = unsafe { OwnedFd::from_raw_fd(got) };
        let mut name = [0 as libc::c_char; 128];
        // SAFETY: name is a buffer of its length for the call to fill.
        if unsafe { libc::ptsname_r(master.as_raw_fd(), name.as_mut_ptr(), name.len()) } != 0 {
            return Err(format!("fd {fd} of server {server_pid} is not a terminal"));
        }
        // SAFETY: ptsname_r wrote a NUL-terminated name.
        let tty = unsafe { std::ffi::CStr::from_ptr(name.as_ptr()) }.to_string_lossy().into_owned();
        // SAFETY: a zeroed winsize for TIOCGWINSZ to fill.
        let mut ws: libc::winsize = unsafe { std::mem::zeroed() };
        // SAFETY: TIOCGWINSZ on our copy of the master.
        let size = (unsafe { libc::ioctl(master.as_raw_fd(), libc::TIOCGWINSZ, &mut ws) } == 0)
            .then_some((ws.ws_col, ws.ws_row));
        let raw = master.into_raw_fd();
        let handoff = Handoff { input: raw as u64, output: raw as u64, ..Default::default() };
        let mut pty = match Pty::import(id, &handoff, to_loop.clone()) {
            Ok(p) => p,
            Err(e) => {
                // SAFETY: not taken by import: still ours to close.
                drop(unsafe { OwnedFd::from_raw_fd(raw) });
                return Err(format!("fd {fd} of server {server_pid}: {}", words(e)));
            }
        };
        pty.resume(to_loop).map_err(|e| format!("fd {fd} of server {server_pid}: {}", words(e)))?;
        Ok(Adopted { pty, tty, size })
    }

    /// Takes over a terminal handed on by [`Pty::export`]. Nothing reads it until
    /// [`Pty::resume`]: the old server may still need it (win32_pty_import).
    pub fn import(id: SourceId, handoff: &Handoff, to_loop: Sender<Input>) -> std::io::Result<Pty> {
        let terminal = os::Terminal::import(handoff)?;
        let shared = Shared::new(id, to_loop.clone());
        *shared.sink.lock().unwrap() = Sink::Hold(Vec::new());
        let mut t = terminal;
        t.loop_sender = Some(to_loop);
        Ok(Pty {
            id,
            shared,
            pid: handoff.pid,
            input: None,
            reader: None,
            writer: None,
            os: t,
        })
    }
}

impl Drop for Pty {
    /// The pane has closed: ends everything its program started (its job), stops the threads,
    /// closes the pipes before the console (it may wait for output to drain), then ends the
    /// program (win32_pty_close).
    fn drop(&mut self) {
        if self.os.forgotten {
            return;
        }
        #[cfg(windows)]
        crate::jobs::end(self.pid);
        self.shared.closing.store(true, Ordering::SeqCst);
        self.input = None;
        self.os.shutdown_io();
        for t in [self.writer.take(), self.reader.take()].into_iter().flatten() {
            while !t.is_finished() {
                os::cancel(&t);
                self.os.wake();
                std::thread::sleep(Duration::from_millis(10));
            }
            let _ = t.join();
        }
        self.os.destroy(self.pid);
    }
}

fn read_loop(mut r: os::Reader, shared: Arc<Shared>) {
    use std::io::Read;
    let mut buf = vec![0u8; 4096];
    while !shared.closing.load(Ordering::SeqCst) {
        // Not past what the loop hasn't taken yet; a close is seen within 50 ms.
        {
            let mut n = shared.credit.in_flight.lock().unwrap_or_else(|e| e.into_inner());
            while *n >= IN_FLIGHT && !shared.closing.load(Ordering::SeqCst) {
                n = shared
                    .credit
                    .freed
                    .wait_timeout(n, Duration::from_millis(50))
                    .unwrap_or_else(|e| e.into_inner())
                    .0;
            }
        }
        if shared.closing.load(Ordering::SeqCst) {
            break;
        }
        match r.read(&mut buf) {
            Ok(0) | Err(_) => break,
            Ok(n) => {
                if !shared.deliver(Some(buf[..n].to_vec())) {
                    return;
                }
            }
        }
    }
    if !shared.closing.load(Ordering::SeqCst) {
        shared.deliver(None);
    }
}

fn write_loop(mut w: os::Writer, rx: mpsc::Receiver<Vec<u8>>, shared: Arc<Shared>) {
    use std::io::Write;
    while let Ok(data) = rx.recv() {
        if shared.closing.load(Ordering::SeqCst) {
            break;
        }
        shared.input_since.store(crate::timer_ms().max(1), Ordering::SeqCst);
        let mut done = 0;
        let mut failed = false;
        while done < data.len() {
            match w.write(&data[done..]) {
                Ok(0) => {
                    failed = true;
                    break;
                }
                Ok(n) => {
                    done += n;
                    shared.queued.fetch_sub(n.min(shared.queued.load(Ordering::SeqCst)), Ordering::SeqCst);
                }
                Err(e) if e.kind() == std::io::ErrorKind::Interrupted => {}
                Err(_) => {
                    failed = true;
                    break;
                }
            }
        }
        shared.input_since.store(0, Ordering::SeqCst);
        if failed {
            // Stopped part way: what the program didn't take is kept for it, never dropped
            // (TMUX-292), and after it everything still queued.
            let mut left = shared.unwritten.lock().unwrap_or_else(|e| e.into_inner());
            left.extend_from_slice(&data[done..]);
            for more in rx.try_iter() {
                left.extend_from_slice(&more);
            }
            break;
        }
    }
    shared.input_since.store(0, Ordering::SeqCst);
}

#[cfg(windows)]
mod os {
    use super::*;
    use crate::win::{self, owned, raw, wide};
    use std::ffi::c_void;
    use std::os::windows::io::{AsRawHandle, OwnedHandle};
    use std::sync::OnceLock;
    use windows_sys::Win32::Foundation::{FreeLibrary, HANDLE, HANDLE_FLAG_INHERIT, SetHandleInformation};
    use windows_sys::Win32::Storage::FileSystem::SYNCHRONIZE;
    use windows_sys::Win32::System::Console::{COORD, ClosePseudoConsole, CreatePseudoConsole, HPCON, ResizePseudoConsole};
    use windows_sys::Win32::System::IO::CancelSynchronousIo;
    use windows_sys::Win32::System::LibraryLoader::{GetProcAddress, LOAD_WITH_ALTERED_SEARCH_PATH, LoadLibraryExW};
    use windows_sys::Win32::System::Pipes::CreatePipe;
    use windows_sys::Win32::System::Threading::{
        CREATE_SUSPENDED, CREATE_UNICODE_ENVIRONMENT, CreateProcessW, EXTENDED_STARTUPINFO_PRESENT,
        PROC_THREAD_ATTRIBUTE_HANDLE_LIST, PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE,
        PROCESS_INFORMATION, PROCESS_QUERY_LIMITED_INFORMATION, ResumeThread, STARTF_USESTDHANDLES,
        STARTUPINFOEXW, TerminateProcess,
    };

    pub type Reader = std::fs::File;
    pub type Writer = std::fs::File;

    type Create = unsafe extern "system" fn(COORD, HANDLE, HANDLE, u32, *mut HPCON) -> i32;
    type Resize = unsafe extern "system" fn(HPCON, COORD) -> i32;
    type Destroy = unsafe extern "system" fn(HPCON);
    type Pack = unsafe extern "system" fn(HANDLE, HANDLE, HANDLE, *mut HPCON) -> i32;

    /// The pseudoconsole implementation. Windows' built-in one lags Windows Terminal's by a
    /// release or more, and Claude Code's redraws came out garbled through it; conpty.dll with
    /// OpenConsole.exe beside the world (the build Windows Terminal ships) is used when present.
    struct Api {
        create: Create,
        resize: Resize,
        destroy: Destroy,
        pack: Option<Pack>,
    }

    unsafe extern "system" fn builtin_create(size: COORD, i: HANDLE, o: HANDLE, f: u32, p: *mut HPCON) -> i32 {
        // SAFETY: forwards the caller's arguments.
        unsafe { CreatePseudoConsole(size, i, o, f, p) }
    }
    unsafe extern "system" fn builtin_resize(h: HPCON, size: COORD) -> i32 {
        // SAFETY: as above.
        unsafe { ResizePseudoConsole(h, size) }
    }
    unsafe extern "system" fn builtin_destroy(h: HPCON) {
        // SAFETY: as above.
        unsafe { ClosePseudoConsole(h) }
    }

    fn api() -> &'static Api {
        static API: OnceLock<Api> = OnceLock::new();
        API.get_or_init(|| {
            if let Some(dll) = win::module_folder().map(|d| d.join("conpty.dll")) {
                let w = wide(&dll);
                // SAFETY: loads a DLL by full path; its exports have these signatures
                // (microsoft/terminal's winconpty.h).
                unsafe {
                    let m = LoadLibraryExW(w.as_ptr(), std::ptr::null_mut(), LOAD_WITH_ALTERED_SEARCH_PATH);
                    if !m.is_null() {
                        // GetProcAddress's FARPROC, unwrapped.
                        type Proc = unsafe extern "system" fn() -> isize;
                        let f = |name: &std::ffi::CStr| GetProcAddress(m, name.as_ptr() as *const u8);
                        let (c, r, d, p) = (
                            f(c"ConptyCreatePseudoConsole"),
                            f(c"ConptyResizePseudoConsole"),
                            f(c"ConptyClosePseudoConsole"),
                            f(c"ConptyPackPseudoConsole"),
                        );
                        if let (Some(c), Some(r), Some(d)) = (c, r, d) {
                            return Api {
                                create: std::mem::transmute::<Proc, Create>(c),
                                resize: std::mem::transmute::<Proc, Resize>(r),
                                destroy: std::mem::transmute::<Proc, Destroy>(d),
                                pack: p.map(|p| std::mem::transmute::<Proc, Pack>(p)),
                            };
                        }
                        FreeLibrary(m);
                    }
                }
            }
            Api {
                create: builtin_create,
                resize: builtin_resize,
                destroy: builtin_destroy,
                pack: None,
            }
        })
    }

    pub fn can_export() -> bool {
        api().pack.is_some()
    }

    /// What an HPCON from conpty.dll points to (src/winconpty/winconpty.h): ConptyPackPseudoConsole
    /// builds one from these handles in another process, which is how a console changes hands.
    #[repr(C)]
    struct PtyConpty {
        signal: HANDLE,
        reference: HANDLE,
        process: HANDLE,
    }

    /// An HPCON, closed (and the console told to end) when dropped unless taken.
    struct Console(HPCON);

    impl Console {
        fn take(&mut self) -> HPCON {
            std::mem::replace(&mut self.0, 0)
        }
    }

    impl Drop for Console {
        fn drop(&mut self) {
            if self.0 != 0 {
                // SAFETY: a console we made or packed.
                unsafe { (api().destroy)(self.0) };
            }
        }
    }

    pub struct Terminal {
        console: Console,
        pipe_in: Option<OwnedHandle>,
        pipe_out: Option<OwnedHandle>,
        process: Option<OwnedHandle>,
        pub loop_sender: Option<Sender<Input>>,
        pub forgotten: bool,
    }

    fn pipe() -> std::io::Result<(OwnedHandle, OwnedHandle)> {
        let (mut r, mut w): (HANDLE, HANDLE) = (std::ptr::null_mut(), std::ptr::null_mut());
        // SAFETY: r and w receive the two ends.
        if unsafe { CreatePipe(&mut r, &mut w, std::ptr::null(), 0) } == 0 {
            return Err(win::last_error());
        }
        Ok((owned(r).unwrap(), owned(w).unwrap()))
    }

    fn inheritable(f: &std::fs::File) -> std::io::Result<OwnedHandle> {
        let c = win::duplicate(f.as_raw_handle() as HANDLE)?;
        // SAFETY: a handle we own.
        unsafe { SetHandleInformation(raw(&c), HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT) };
        Ok(c)
    }

    /// Creates the program on the console `hpc`, suspended; its process and thread.
    fn create_on(
        hpc: HPCON,
        spawn: &Spawn,
        stdio: &PtyStdio,
    ) -> std::io::Result<(OwnedHandle, OwnedHandle, u32)> {
        let line = crate::process::windows_command_line(spawn);
        let mut inherit: Vec<OwnedHandle> = Vec::new();
        // SAFETY: zeroed is the documented starting state.
        let mut si: STARTUPINFOEXW = unsafe { std::mem::zeroed() };
        si.StartupInfo.cb = std::mem::size_of::<STARTUPINFOEXW>() as u32;
        // The child's standard handles are the console's, not the server's: given pipes or files
        // instead, cmd.exe and other shells treat stdin as non-interactive and exit.
        si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
        let invalid = -1isize as HANDLE;
        si.StartupInfo.hStdInput = invalid;
        si.StartupInfo.hStdOutput = invalid;
        si.StartupInfo.hStdError = invalid;
        if let Some(f) = &stdio.stdin {
            let h = inheritable(f)?;
            si.StartupInfo.hStdInput = raw(&h);
            inherit.push(h);
        }
        if let Some(f) = &stdio.stdout {
            let h = inheritable(f)?;
            si.StartupInfo.hStdOutput = raw(&h);
            inherit.push(h);
        }
        // Given a pipe, a handle left invalid stays invalid in the child, and a program that
        // needs it fails (fzt-automate's C library panicked with no stderr, FZT-75): null has
        // Windows give it the console, as Unix leaves a popup program's stderr on its terminal.
        if !inherit.is_empty() {
            if si.StartupInfo.hStdInput == invalid {
                si.StartupInfo.hStdInput = std::ptr::null_mut();
            }
            if si.StartupInfo.hStdOutput == invalid {
                si.StartupInfo.hStdOutput = std::ptr::null_mut();
            }
            si.StartupInfo.hStdError = std::ptr::null_mut();
        }
        let handles: Vec<HANDLE> = inherit.iter().map(raw).collect();
        let mut list = crate::process::AttributeList::new(if handles.is_empty() { 1 } else { 2 })?;
        list.set(
            PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE as usize,
            hpc as *const c_void,
            std::mem::size_of::<HPCON>(),
        )?;
        if !handles.is_empty() {
            list.set(
                PROC_THREAD_ATTRIBUTE_HANDLE_LIST as usize,
                handles.as_ptr() as *const c_void,
                std::mem::size_of_val(handles.as_slice()),
            )?;
        }
        si.lpAttributeList = list.ptr();
        let application = crate::process::child_application(&line, &spawn.env, &crate::process::search_dirs())?;
        let app_w = application.as_ref().map(wide);
        let mut line_w = wide(&line);
        let cwd_w = spawn.cwd.as_ref().filter(|c| !c.as_os_str().is_empty()).map(wide);
        let block = crate::process::env_block(&spawn.env);
        // Suspended until it is in its job (TMUX-132).
        let mut flags = EXTENDED_STARTUPINFO_PRESENT | CREATE_SUSPENDED;
        if block.is_some() {
            flags |= CREATE_UNICODE_ENVIRONMENT;
        }
        // SAFETY: zeroed is its starting state.
        let mut pi: PROCESS_INFORMATION = unsafe { std::mem::zeroed() };
        // SAFETY: every pointer is alive for the call.
        let ok = unsafe {
            CreateProcessW(
                app_w.as_ref().map_or(std::ptr::null(), |a| a.as_ptr()),
                line_w.as_mut_ptr(),
                std::ptr::null(),
                std::ptr::null(),
                (!handles.is_empty()) as i32,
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
        Ok((owned(pi.hProcess).unwrap(), owned(pi.hThread).unwrap(), pi.dwProcessId))
    }

    impl Terminal {
        pub fn spawn(spawn: &Spawn, cols: u16, rows: u16, stdio: PtyStdio) -> std::io::Result<(Terminal, u32)> {
            let (in_read, in_write) = pipe()?;
            let (out_read, out_write) = pipe()?;
            let mut hpc: HPCON = 0;
            let size = COORD { X: cols as i16, Y: rows as i16 };
            // SAFETY: the console takes its ends of the pipes.
            let hr = unsafe { (api().create)(size, raw(&in_read), raw(&out_write), 0, &mut hpc) };
            if hr < 0 {
                return Err(std::io::Error::from_raw_os_error(hr & 0xffff));
            }
            let console = Console(hpc);
            // The sides the console now owns.
            drop(in_read);
            drop(out_write);
            let (process, thread, pid) = create_on(hpc, spawn, &stdio)?;
            // A program with no job of the world's never runs.
            if !crate::jobs::start(pid) {
                // SAFETY: the suspended process we made.
                unsafe { TerminateProcess(raw(&process), 1) };
                return Err(std::io::Error::other("can't give the program a job"));
            }
            // SAFETY: the thread CreateProcess gave.
            unsafe { ResumeThread(raw(&thread)) };
            Ok((
                Terminal {
                    console,
                    pipe_in: Some(in_write),
                    pipe_out: Some(out_read),
                    process: Some(process),
                    loop_sender: None,
                    forgotten: false,
                },
                pid,
            ))
        }

        pub fn process_handle(&self) -> Option<&OwnedHandle> {
            self.process.as_ref()
        }

        pub fn reader(&self) -> std::io::Result<Reader> {
            let h = self.pipe_out.as_ref().ok_or_else(|| std::io::Error::other("no output pipe"))?;
            Ok(std::fs::File::from(win::duplicate(raw(h))?))
        }

        pub fn writer(&self) -> std::io::Result<Writer> {
            let h = self.pipe_in.as_ref().ok_or_else(|| std::io::Error::other("no input pipe"))?;
            Ok(std::fs::File::from(win::duplicate(raw(h))?))
        }

        pub fn resize(&mut self, cols: u16, rows: u16, _xpixel: u16, _ypixel: u16) -> std::io::Result<()> {
            if self.console.0 == 0 {
                return Err(std::io::Error::other("the console is closed"));
            }
            let size = COORD { X: cols as i16, Y: rows as i16 };
            // SAFETY: a console we hold.
            let hr = unsafe { (api().resize)(self.console.0, size) };
            if hr < 0 { Err(std::io::Error::from_raw_os_error(hr & 0xffff)) } else { Ok(()) }
        }

        pub fn hangup(&mut self) {
            drop(Console(self.console.take()));
        }

        /// Closing a console waits for its host to exit, so it runs on a thread of its own that
        /// owns the handle; the output pipe stays open and read until then.
        pub fn close_request(&mut self, _pid: u32) {
            let hpc = self.console.take();
            if hpc == 0 {
                return;
            }
            let _ = std::thread::Builder::new()
                .name("ordos-pty-close".into())
                .stack_size(64 * 1024)
                .spawn(move || drop(Console(hpc)));
        }

        pub fn foreground(&self, pid: u32) -> Option<u32> {
            Some(pid)
        }

        pub fn succeed(&mut self, spawn: &Spawn, owner: u32, to_loop: Sender<Input>) -> std::io::Result<u32> {
            if self.console.0 == 0 || owner == 0 {
                return Err(std::io::Error::from_raw_os_error(6)); // ERROR_INVALID_HANDLE
            }
            let (process, thread, pid) = create_on(self.console.0, spawn, &PtyStdio::default())?;
            // Never run outside the pane's job.
            if !crate::jobs::join(owner, pid) {
                // SAFETY: the suspended process we made.
                unsafe { TerminateProcess(raw(&process), 1) };
                return Err(std::io::Error::from_raw_os_error(5)); // ERROR_ACCESS_DENIED
            }
            let mine = win::duplicate(raw(&process))?;
            // SAFETY: the thread CreateProcess gave.
            unsafe { ResumeThread(raw(&thread)) };
            self.process = Some(process);
            crate::process::watch_handle(mine, pid, to_loop);
            Ok(pid)
        }

        pub fn restore(&mut self, pid: u32) -> bool {
            match win::open_process(pid, SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION | 0x0001) {
                Some(h) => {
                    self.process = Some(h);
                    true
                }
                None => false,
            }
        }

        pub fn wake(&self) {}

        pub fn shutdown_io(&mut self) {}

        pub fn export(&self, child: &crate::process::Process, pid: u32) -> std::io::Result<Handoff> {
            if api().pack.is_none() || self.console.0 == 0 {
                return Err(std::io::Error::other("this console can't be handed on"));
            }
            // SAFETY: conpty.dll's HPCON points to this structure.
            let pc = unsafe { &*(self.console.0 as *const PtyConpty) };
            let target = child.raw();
            let copy = |h: HANDLE| win::duplicate_into(h, target);
            Ok(Handoff {
                signal: copy(pc.signal)?,
                reference: copy(pc.reference)?,
                conhost: copy(pc.process)?,
                input: copy(raw(self.pipe_in.as_ref().unwrap()))?,
                output: copy(raw(self.pipe_out.as_ref().unwrap()))?,
                process: copy(raw(self.process.as_ref().unwrap()))?,
                pid,
            })
        }

        /// Closes every handle of ours without ending the console: the HPCON's own memory is
        /// conpty.dll's, freed only by closing the console, so it is left.
        pub fn forget(&mut self) {
            let hpc = self.console.take();
            if hpc != 0 && api().pack.is_some() {
                // SAFETY: conpty.dll's HPCON points to this structure; its handles are ours.
                let pc = unsafe { &*(hpc as *const PtyConpty) };
                drop(owned(pc.signal));
                drop(owned(pc.reference));
                drop(owned(pc.process));
            }
            self.pipe_in = None;
            self.pipe_out = None;
            self.process = None;
            self.forgotten = true;
        }

        pub fn import(h: &Handoff) -> std::io::Result<Terminal> {
            let pack = api().pack.ok_or_else(|| std::io::Error::other("no conpty.dll to take a console with"))?;
            let mut hpc: HPCON = 0;
            let as_handle = |v: u64| v as usize as HANDLE;
            // SAFETY: the handles are ours, copied in by the old build.
            let hr = unsafe { pack(as_handle(h.conhost), as_handle(h.reference), as_handle(h.signal), &mut hpc) };
            if hr < 0 {
                return Err(std::io::Error::from_raw_os_error(hr & 0xffff));
            }
            Ok(Terminal {
                console: Console(hpc),
                pipe_in: win::adopt(h.input),
                pipe_out: win::adopt(h.output),
                process: win::adopt(h.process),
                loop_sender: None,
                forgotten: false,
            })
        }

        /// The pipes close before the console (it may wait for output to drain), then the program
        /// ends.
        pub fn destroy(&mut self, _pid: u32) {
            self.pipe_in = None;
            self.pipe_out = None;
            drop(Console(self.console.take()));
            if let Some(p) = self.process.take() {
                // SAFETY: the program's handle, ours to end.
                unsafe { TerminateProcess(raw(&p), 1) };
            }
        }
    }

    /// Cancels a thread's blocking read or write (CancelSynchronousIo).
    pub fn cancel(t: &std::thread::JoinHandle<()>) {
        use std::os::windows::io::AsRawHandle;
        // SAFETY: the thread is alive while its JoinHandle is.
        unsafe { CancelSynchronousIo(t.as_raw_handle() as HANDLE) };
    }

    impl Terminal {
        /// A console has no path.
        pub fn path(&self) -> Option<String> {
            None
        }
    }
}

#[cfg(unix)]
mod os {
    use super::*;
    use std::os::fd::{AsRawFd, FromRawFd, OwnedFd, RawFd};
    use std::os::unix::fs::OpenOptionsExt;

    pub type Writer = std::fs::File;

    /// The master read with a wake pipe beside it, so a stop can end the read.
    pub struct Reader {
        file: std::fs::File,
        wake: RawFd,
    }

    impl std::io::Read for Reader {
        fn read(&mut self, buf: &mut [u8]) -> std::io::Result<usize> {
            let mut fds = [
                libc::pollfd { fd: self.file.as_raw_fd(), events: libc::POLLIN, revents: 0 },
                libc::pollfd { fd: self.wake, events: libc::POLLIN, revents: 0 },
            ];
            loop {
                // SAFETY: two pollfds, waiting with no timeout.
                let n = unsafe { libc::poll(fds.as_mut_ptr(), 2, -1) };
                if n < 0 {
                    let e = std::io::Error::last_os_error();
                    if e.kind() == std::io::ErrorKind::Interrupted {
                        continue;
                    }
                    return Err(e);
                }
                if fds[1].revents != 0 {
                    let mut b = [0u8; 64];
                    // SAFETY: drains the wake pipe.
                    unsafe { libc::read(self.wake, b.as_mut_ptr() as *mut libc::c_void, b.len()) };
                    return Ok(0);
                }
                // EIO once every slave holder has gone is the end.
                return match std::io::Read::read(&mut self.file, buf) {
                    Err(e) if e.raw_os_error() == Some(libc::EIO) => Ok(0),
                    other => other,
                };
            }
        }
    }

    pub struct Terminal {
        master: Option<OwnedFd>,
        wake_r: OwnedFd,
        wake_w: OwnedFd,
        pub loop_sender: Option<Sender<Input>>,
        pub forgotten: bool,
        child: Option<std::process::Child>,
        /// The pty's path (ptsname), empty if it couldn't be read.
        name: String,
    }

    /// ptsname of a master.
    fn pts_name(fd: RawFd) -> String {
        let mut name = [0 as libc::c_char; 128];
        // SAFETY: name holds 128 bytes for ptsname_r to fill.
        if unsafe { libc::ptsname_r(fd, name.as_mut_ptr(), name.len()) } != 0 {
            return String::new();
        }
        // SAFETY: ptsname_r wrote a NUL-ended name.
        unsafe { std::ffi::CStr::from_ptr(name.as_ptr()) }.to_string_lossy().into_owned()
    }

    fn wake_pipe() -> std::io::Result<(OwnedFd, OwnedFd)> {
        let mut fds = [0i32; 2];
        // SAFETY: fds receives the two ends.
        if unsafe { libc::pipe2(fds.as_mut_ptr(), libc::O_CLOEXEC | libc::O_NONBLOCK) } != 0 {
            return Err(std::io::Error::last_os_error());
        }
        // SAFETY: both are ours from here.
        Ok(unsafe { (OwnedFd::from_raw_fd(fds[0]), OwnedFd::from_raw_fd(fds[1])) })
    }

    fn winsize(fd: RawFd, cols: u16, rows: u16, xpixel: u16, ypixel: u16) -> std::io::Result<()> {
        let ws = libc::winsize { ws_row: rows, ws_col: cols, ws_xpixel: xpixel, ws_ypixel: ypixel };
        // SAFETY: TIOCSWINSZ takes a winsize.
        if unsafe { libc::ioctl(fd, libc::TIOCSWINSZ, &ws) } != 0 {
            return Err(std::io::Error::last_os_error());
        }
        Ok(())
    }

    impl Terminal {
        pub fn spawn(spawn: &Spawn, cols: u16, rows: u16, stdio: PtyStdio) -> std::io::Result<(Terminal, u32)> {
            use std::os::unix::process::CommandExt;
            // SAFETY: posix_openpt and friends on a descriptor we own.
            let master = unsafe {
                let fd = libc::posix_openpt(libc::O_RDWR | libc::O_NOCTTY | libc::O_CLOEXEC);
                if fd < 0 {
                    return Err(std::io::Error::last_os_error());
                }
                let master = OwnedFd::from_raw_fd(fd);
                if libc::grantpt(fd) != 0 || libc::unlockpt(fd) != 0 {
                    return Err(std::io::Error::last_os_error());
                }
                master
            };
            let mut name = vec![0 as libc::c_char; 128];
            // SAFETY: name holds 128 bytes.
            if unsafe { libc::ptsname_r(master.as_raw_fd(), name.as_mut_ptr(), name.len()) } != 0 {
                return Err(std::io::Error::last_os_error());
            }
            // SAFETY: ptsname_r wrote a NUL-ended name.
            let slave_name = unsafe { std::ffi::CStr::from_ptr(name.as_ptr()) }.to_owned();
            let slave = std::fs::OpenOptions::new()
                .read(true)
                .write(true)
                .custom_flags(libc::O_NOCTTY)
                .open(<std::ffi::OsStr as std::os::unix::ffi::OsStrExt>::from_bytes(slave_name.to_bytes()))?;
            winsize(master.as_raw_fd(), cols, rows, 0, 0)?;

            let mut cmd = std::process::Command::new(&spawn.program);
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
            cmd.stdin(match stdio.stdin {
                Some(f) => std::process::Stdio::from(f),
                None => std::process::Stdio::from(slave.try_clone()?),
            });
            cmd.stdout(match stdio.stdout {
                Some(f) => std::process::Stdio::from(f),
                None => std::process::Stdio::from(slave.try_clone()?),
            });
            cmd.stderr(std::process::Stdio::from(slave.try_clone()?));
            let slave_fd = slave.as_raw_fd();
            let handled = crate::signal::handled();
            // SAFETY: between fork and exec only async-signal-safe calls.
            unsafe {
                cmd.pre_exec(move || {
                    crate::signal::child_defaults(&handled);
                    if libc::setsid() < 0 {
                        return Err(std::io::Error::last_os_error());
                    }
                    if libc::ioctl(slave_fd, libc::TIOCSCTTY as _, 0) < 0 {
                        return Err(std::io::Error::last_os_error());
                    }
                    Ok(())
                });
            }
            let child = cmd.spawn()?;
            drop(cmd);
            drop(slave);
            let pid = child.id();
            let (wake_r, wake_w) = wake_pipe()?;
            Ok((
                Terminal {
                    master: Some(master),
                    wake_r,
                    wake_w,
                    loop_sender: None,
                    forgotten: false,
                    child: Some(child),
                    name: slave_name.to_string_lossy().into_owned(),
                },
                pid,
            ))
        }

        pub fn take_child(&mut self) -> Option<std::process::Child> {
            self.child.take()
        }

        fn master(&self) -> std::io::Result<&OwnedFd> {
            self.master.as_ref().ok_or_else(|| std::io::Error::other("the terminal is closed"))
        }

        pub fn reader(&self) -> std::io::Result<Reader> {
            Ok(Reader {
                file: std::fs::File::from(self.master()?.try_clone()?),
                wake: self.wake_r.as_raw_fd(),
            })
        }

        pub fn writer(&self) -> std::io::Result<Writer> {
            Ok(std::fs::File::from(self.master()?.try_clone()?))
        }

        pub fn resize(&mut self, cols: u16, rows: u16, xpixel: u16, ypixel: u16) -> std::io::Result<()> {
            winsize(self.master()?.as_raw_fd(), cols, rows, xpixel, ypixel)
        }

        pub fn hangup(&mut self) {}

        pub fn close_request(&mut self, pid: u32) {
            // SAFETY: a signal to the session's process group we made.
            unsafe { libc::kill(-(pid as i32), libc::SIGHUP) };
        }

        pub fn foreground(&self, _pid: u32) -> Option<u32> {
            let fd = self.master.as_ref()?.as_raw_fd();
            // SAFETY: tcgetpgrp on our master.
            let pgrp = unsafe { libc::tcgetpgrp(fd) };
            (pgrp > 0).then_some(pgrp as u32)
        }

        /// The terminal's session (TIOCGSID), osdep_get_cwd's fallback.
        pub fn session(&self) -> Option<u32> {
            let fd = self.master.as_ref()?.as_raw_fd();
            let mut sid: libc::pid_t = 0;
            // SAFETY: TIOCGSID fills a pid_t.
            if unsafe { libc::ioctl(fd, libc::TIOCGSID, &mut sid) } != 0 {
                return None;
            }
            (sid > 0).then_some(sid as u32)
        }

        pub fn succeed(&mut self, _spawn: &Spawn, _owner: u32, _to_loop: Sender<Input>) -> std::io::Result<u32> {
            Err(std::io::Error::new(std::io::ErrorKind::Unsupported, "a successor on a terminal is Windows'"))
        }

        pub fn restore(&mut self, _pid: u32) -> bool {
            true
        }

        pub fn wake(&self) {
            let b = 1u8;
            // SAFETY: one byte to our wake pipe.
            unsafe { libc::write(self.wake_w.as_raw_fd(), &b as *const u8 as *const libc::c_void, 1) };
        }

        pub fn shutdown_io(&mut self) {
            self.wake();
        }

        /// The master stays open across exec at its number (the new build is exec'd from this
        /// one, upgrade-server on Linux).
        pub fn export(&self, _child: &crate::process::Process, pid: u32) -> std::io::Result<Handoff> {
            let fd = self.master()?.as_raw_fd();
            // SAFETY: clears close-on-exec on our master.
            if unsafe { libc::fcntl(fd, libc::F_SETFD, 0) } != 0 {
                return Err(std::io::Error::last_os_error());
            }
            Ok(Handoff { output: fd as u64, input: fd as u64, pid, ..Default::default() })
        }

        pub fn forget(&mut self) {
            if let Some(m) = self.master.take() {
                // The new build holds it at the same number: never closed here.
                std::mem::forget(m);
            }
            self.forgotten = true;
        }

        pub fn import(h: &Handoff) -> std::io::Result<Terminal> {
            let fd = h.output as RawFd;
            // SAFETY: the descriptor was inherited at this number; we own it from here.
            let master = unsafe {
                if libc::fcntl(fd, libc::F_SETFD, libc::FD_CLOEXEC) != 0 {
                    return Err(std::io::Error::last_os_error());
                }
                OwnedFd::from_raw_fd(fd)
            };
            let (wake_r, wake_w) = wake_pipe()?;
            let name = pts_name(fd);
            Ok(Terminal {
                master: Some(master),
                wake_r,
                wake_w,
                loop_sender: None,
                forgotten: false,
                child: None,
                name,
            })
        }

        pub fn path(&self) -> Option<String> {
            (!self.name.is_empty()).then(|| self.name.clone())
        }

        pub fn destroy(&mut self, pid: u32) {
            self.master = None;
            // No program yet (an adopted terminal before set_pid): -0 would be our own group.
            if pid == 0 {
                return;
            }
            // SAFETY: a signal to the session's process group we made.
            unsafe { libc::kill(-(pid as i32), libc::SIGHUP) };
        }
    }

    pub fn can_export() -> bool {
        true
    }

    /// Unix threads are woken through the wake pipe instead.
    pub fn cancel(_t: &std::thread::JoinHandle<()>) {}
}

#[cfg(test)]
mod tests {
    use super::*;

    /// A terminal held by another process (here this one, by pidfd as any other) is copied
    /// and read into the loop; its name and size come with it; the C's three refusals.
    #[cfg(target_os = "linux")]
    #[test]
    fn another_servers_terminal_is_adopted() {
        use std::io::Write;
        use std::os::fd::{AsRawFd, FromRawFd, OwnedFd};
        // SAFETY: a new pty master, granted and unlocked, and its slave opened.
        let (master, slave) = unsafe {
            let m = libc::posix_openpt(libc::O_RDWR | libc::O_NOCTTY | libc::O_CLOEXEC);
            assert!(m >= 0);
            assert_eq!(libc::grantpt(m), 0);
            assert_eq!(libc::unlockpt(m), 0);
            let name = std::ffi::CStr::from_ptr(libc::ptsname(m)).to_owned();
            let ws = libc::winsize { ws_row: 33, ws_col: 101, ws_xpixel: 0, ws_ypixel: 0 };
            libc::ioctl(m, libc::TIOCSWINSZ, &ws);
            let s = libc::open(name.as_ptr(), libc::O_RDWR | libc::O_NOCTTY | libc::O_CLOEXEC);
            assert!(s >= 0);
            (OwnedFd::from_raw_fd(m), std::fs::File::from_raw_fd(s))
        };
        let me = std::process::id();
        let mut r = crate::reactor::Reactor::new();
        let a = Pty::adopt(77, me, master.as_raw_fd() as u32, r.sender()).unwrap();
        assert!(a.tty.starts_with("/dev/pts/"), "{}", a.tty);
        assert_eq!(a.size, Some((101, 33)));
        // The program's output reaches the loop through the copy.
        let mut slave = slave;
        slave.write_all(b"from the program").unwrap();
        let mut got = Vec::new();
        while !got.ends_with(b"program") {
            if let Input::PaneOutput(77, Some(b)) = r.next() {
                got.extend(b);
            }
        }
        assert!(String::from_utf8_lossy(&got).contains("from the program"));
        drop(a);

        let (pr, pw) = std::io::pipe().unwrap();
        let fd = pr.as_raw_fd() as u32;
        let err = |server, fd| Pty::adopt(78, server, fd, r.sender()).err().unwrap();
        assert_eq!(err(me, fd), format!("fd {fd} of server {me} is not a terminal"));
        assert_eq!(err(me, 999_999), format!("fd 999999 of server {me}: Bad file descriptor"));
        assert_eq!(err(i32::MAX as u32, 0), format!("server {}: No such process", i32::MAX));
        drop((pr, pw));
    }

    fn shell(line: &str) -> Spawn {
        let mut s = Spawn::default();
        if cfg!(windows) {
            s.program = "cmd.exe".into();
            s.command_line = Some(format!("cmd.exe /d /q /c {line}"));
        } else {
            s.program = "/bin/sh".into();
            s.args = vec!["-c".into(), line.into()];
        }
        s
    }

    /// A pty's path is its slave's (ptsname), the same after the terminal is handed over;
    /// a console has none.
    #[test]
    fn a_terminal_names_its_path() {
        let r = crate::reactor::Reactor::new();
        let (mut pty, started) = Pty::open(14, &shell("exit 0"), 80, 24, r.sender()).unwrap();
        let _ = started;
        if cfg!(windows) {
            assert_eq!(pty.path(), None);
            return;
        }
        let path = pty.path().unwrap();
        assert!(path.starts_with("/dev/pts/"), "{path}");
        pty.stop();
        let child = crate::process::Process::open(std::process::id()).unwrap();
        let handoff = pty.export(&child).unwrap();
        pty.forget();
        let again = Pty::import(15, &handoff, r.sender()).unwrap();
        assert_eq!(again.path(), Some(path));
    }

    /// Reads the pane's output until `want` shows or it ends, noting whether `pid` exited
    /// meanwhile (on Windows the exit can come before the last output is read).
    fn read_until(r: &mut crate::reactor::Reactor, id: SourceId, want: &str, pid: u32) -> (String, bool, bool) {
        let mut out = Vec::new();
        let mut exited = false;
        r.timer(u64::MAX, Duration::from_secs(20));
        let text = |out: &Vec<u8>| String::from_utf8_lossy(out).into_owned();
        loop {
            match r.next() {
                Input::PaneOutput(i, Some(b)) if i == id => {
                    out.extend(b);
                    if text(&out).contains(want) {
                        r.cancel_timer(u64::MAX);
                        return (text(&out), true, exited);
                    }
                }
                Input::PaneOutput(i, None) if i == id => return (text(&out), false, exited),
                Input::Exited { pid: p, .. } if p == pid => exited = true,
                Input::Timer(u64::MAX) => return (text(&out), false, exited),
                _ => {}
            }
        }
    }

    /// Waits for `pid` to exit, at most 20 s.
    fn wait_exit(r: &mut crate::reactor::Reactor, pid: u32) -> bool {
        r.timer(u64::MAX - 1, Duration::from_secs(20));
        loop {
            match r.next() {
                Input::Exited { pid: p, .. } if p == pid => {
                    r.cancel_timer(u64::MAX - 1);
                    return true;
                }
                Input::Timer(t) if t == u64::MAX - 1 => return false,
                _ => {}
            }
        }
    }

    #[test]
    fn a_program_on_a_terminal_is_read_and_takes_input() {
        let mut r = crate::reactor::Reactor::new();
        let line = if cfg!(windows) { "set /p X=& call echo got-%X%" } else { "read X; echo got-$X" };
        let (mut pty, started) = Pty::open(11, &shell(line), 80, 24, r.sender()).unwrap();
        assert_eq!(pty.pid(), started.pid);
        pty.write(b"abc\r").unwrap();
        let (out, found, exited) = read_until(&mut r, 11, "got-abc", started.pid);
        assert!(found, "output: {out:?}");
        let (queued, blocked) = pty.backlog();
        assert_eq!(queued, 0);
        assert_eq!(blocked, Duration::ZERO);
        assert!(exited || wait_exit(&mut r, started.pid), "the program never ended");
        pty.hangup();
        drop(pty);
    }

    #[test]
    fn a_resize_reaches_the_program() {
        let mut r = crate::reactor::Reactor::new();
        let line = if cfg!(windows) {
            "pause >nul & powershell -NoProfile -Command \"[Console]::WindowWidth\""
        } else {
            "read X; stty size"
        };
        let (mut pty, started) = Pty::open(12, &shell(line), 80, 24, r.sender()).unwrap();
        pty.resize(100, 30, 0, 0).unwrap();
        std::thread::sleep(Duration::from_millis(300));
        pty.write(b"\r").unwrap();
        let want = if cfg!(windows) { "100" } else { "30 100" };
        let (out, found, _) = read_until(&mut r, 12, want, started.pid);
        assert!(found, "output: {out:?}");
    }

    #[test]
    fn a_stop_keeps_what_was_read_and_a_resume_reads_on() {
        let mut r = crate::reactor::Reactor::new();
        let line = if cfg!(windows) { "set /p X=& call echo after-%X%" } else { "read X; echo after-$X" };
        let (mut pty, started) = Pty::open(13, &shell(line), 80, 24, r.sender()).unwrap();
        std::thread::sleep(Duration::from_millis(500));
        let stopped = pty.stop();
        assert!(!stopped.stalled);
        assert!(stopped.left.is_empty());
        pty.resume(r.sender()).unwrap();
        pty.write(b"z\r").unwrap();
        let (out, found, _) = read_until(&mut r, 13, "after-z", started.pid);
        assert!(found, "output: {out:?}");
    }

    #[test]
    fn close_asks_the_program_to_end() {
        let mut r = crate::reactor::Reactor::new();
        let line = if cfg!(windows) { "pause" } else { "sleep 60" };
        let (mut pty, started) = Pty::open(14, &shell(line), 80, 24, r.sender()).unwrap();
        std::thread::sleep(Duration::from_millis(300));
        pty.close();
        assert!(wait_exit(&mut r, started.pid), "the program never ended");
    }
}
