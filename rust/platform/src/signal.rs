//! Signals into the loop (win32-signal.c, proc.c's signal set-up): on Windows the console's
//! control events (Ctrl+C, close, log-off, shutdown) and a resize poll stand in for SIGINT,
//! SIGTERM and SIGWINCH; on Unix real signals reach a handler that writes their number to a
//! pipe a thread reads. Either way the loop gets [`crate::reactor::Input::Signal`].
//! [`notify`] raises one from inside the process (the naming thread's SIGUSR1, a self-kill).

use crate::reactor::Input;
use std::sync::Mutex;
use std::sync::mpsc::Sender;

#[cfg(windows)]
mod numbers {
    //! The numbers win32-platform.h gave the signals Windows lacks; the loop reads them.
    pub const SIGHUP: i32 = 1;
    pub const SIGINT: i32 = 2;
    pub const SIGQUIT: i32 = 3;
    pub const SIGKILL: i32 = 9;
    pub const SIGUSR1: i32 = 10;
    pub const SIGUSR2: i32 = 12;
    pub const SIGTERM: i32 = 15;
    pub const SIGCHLD: i32 = 17;
    pub const SIGCONT: i32 = 18;
    pub const SIGTSTP: i32 = 20;
    pub const SIGWINCH: i32 = 28;
    pub const SIGPIPE: i32 = 13;
    pub const SIGTTIN: i32 = 21;
    pub const SIGTTOU: i32 = 22;
}
#[cfg(unix)]
mod numbers {
    pub const SIGHUP: i32 = libc::SIGHUP;
    pub const SIGINT: i32 = libc::SIGINT;
    pub const SIGQUIT: i32 = libc::SIGQUIT;
    pub const SIGKILL: i32 = libc::SIGKILL;
    pub const SIGUSR1: i32 = libc::SIGUSR1;
    pub const SIGUSR2: i32 = libc::SIGUSR2;
    pub const SIGTERM: i32 = libc::SIGTERM;
    pub const SIGCHLD: i32 = libc::SIGCHLD;
    pub const SIGCONT: i32 = libc::SIGCONT;
    pub const SIGTSTP: i32 = libc::SIGTSTP;
    pub const SIGWINCH: i32 = libc::SIGWINCH;
    pub const SIGPIPE: i32 = libc::SIGPIPE;
    pub const SIGTTIN: i32 = libc::SIGTTIN;
    pub const SIGTTOU: i32 = libc::SIGTTOU;
}
pub use numbers::*;

/// Where a signal goes once started: the loop, or a process with no loop's callback.
enum Target {
    Loop(Sender<Input>),
    Call(Box<dyn Fn(i32) + Send>),
}

static TARGET: Mutex<Option<Target>> = Mutex::new(None);

/// Sends `sig` to the loop, or the callback, as if the process had received it
/// (win32_signal_notify).
pub fn notify(sig: i32) {
    let target = TARGET.lock().unwrap_or_else(|e| e.into_inner());
    match target.as_ref() {
        Some(Target::Loop(tx)) => {
            let _ = tx.send(Input::Signal(sig));
        }
        Some(Target::Call(f)) => f(sig),
        None => {}
    }
}

/// strsignal's text for the signals the world names (win32-platform.h's table on Windows).
pub fn name(sig: i32) -> &'static str {
    match sig {
        SIGINT => "Interrupt",
        SIGTERM => "Terminated",
        SIGHUP => "Hangup",
        SIGCHLD => "Child exited",
        SIGWINCH => "Window changed",
        SIGCONT => "Continued",
        SIGUSR1 => "User signal 1",
        SIGUSR2 => "User signal 2",
        SIGKILL => "Killed",
        SIGQUIT => "Quit",
        _ => "Unknown signal",
    }
}

/// Delivers the signals `sigs` to the loop from now on (proc_set_signals; win32_signal_init).
/// On Windows the console's control events arrive as SIGINT and SIGTERM, and with SIGWINCH in
/// `sigs` a thread watches the console's size; [`notify`] works whatever `sigs` holds.
pub fn start(to_loop: Sender<Input>, sigs: &[i32]) {
    *TARGET.lock().unwrap_or_else(|e| e.into_inner()) = Some(Target::Loop(to_loop));
    os::start(sigs);
}

/// As [`start`], for a process with no loop (the command client's proc_set_signals):
/// `handler` is called with each signal, on a thread of the platform's, one at a time. On
/// Windows the console's control events are SIGINT (Ctrl+C, Ctrl+Break) and SIGTERM (the
/// console closing, log-off, shut-down), each handled so the process isn't ended for it.
pub fn start_callback(handler: Box<dyn Fn(i32) + Send>, sigs: &[i32]) {
    *TARGET.lock().unwrap_or_else(|e| e.into_inner()) = Some(Target::Call(handler));
    os::start(sigs);
}

/// Stops delivering signals: the console handler and the resize thread go, and the Unix
/// handlers return to their defaults (win32_signal_cleanup; proc_clear_signals).
pub fn stop() {
    os::stop();
    *TARGET.lock().unwrap_or_else(|e| e.into_inner()) = None;
}

/// Unix: ignores `sig` in this process (the server ignores SIGINT, SIGTSTP and the like).
/// Windows: nothing; the console's events are handled.
pub fn ignore(sig: i32) {
    os::ignore(sig);
}

/// Unix: `sig` back to its default action (client_suspend's SIGTSTP before it stops itself).
/// Windows: nothing.
pub fn reset(sig: i32) {
    os::reset(sig);
}

#[cfg(windows)]
mod os {
    use super::*;
    use std::sync::atomic::{AtomicBool, AtomicU32, Ordering};
    use windows_sys::Win32::System::Console::{
        CONSOLE_SCREEN_BUFFER_INFO, CTRL_BREAK_EVENT, CTRL_C_EVENT, CTRL_CLOSE_EVENT,
        CTRL_LOGOFF_EVENT, CTRL_SHUTDOWN_EVENT, GetConsoleScreenBufferInfo, GetStdHandle,
        STD_OUTPUT_HANDLE, SetConsoleCtrlHandler,
    };

    static SHUTDOWN: AtomicBool = AtomicBool::new(false);
    static RESIZE: Mutex<Option<std::thread::JoinHandle<()>>> = Mutex::new(None);
    /// cols << 16 | rows, 0 before the first read.
    static LAST: AtomicU32 = AtomicU32::new(0);

    pub(super) unsafe extern "system" fn ctrl_handler(kind: u32) -> i32 {
        match kind {
            CTRL_C_EVENT | CTRL_BREAK_EVENT => {
                notify(SIGINT);
                1
            }
            CTRL_CLOSE_EVENT | CTRL_LOGOFF_EVENT | CTRL_SHUTDOWN_EVENT => {
                notify(SIGTERM);
                1
            }
            _ => 0,
        }
    }

    pub fn size() -> Option<(u16, u16)> {
        // SAFETY: csbi is filled by the call; the handle is the process's own.
        unsafe {
            let h = GetStdHandle(STD_OUTPUT_HANDLE);
            let mut csbi: CONSOLE_SCREEN_BUFFER_INFO = std::mem::zeroed();
            if GetConsoleScreenBufferInfo(h, &mut csbi) == 0 {
                return None;
            }
            let cols = (csbi.srWindow.Right - csbi.srWindow.Left + 1) as u16;
            let rows = (csbi.srWindow.Bottom - csbi.srWindow.Top + 1) as u16;
            Some((cols, rows))
        }
    }

    fn pack(s: (u16, u16)) -> u32 {
        (s.0 as u32) << 16 | s.1 as u32
    }

    /// The console's size, read every 100 ms: a change is SIGWINCH (the console tells no one).
    fn resize_poll() {
        while !SHUTDOWN.load(Ordering::Relaxed) {
            if let Some(s) = size() {
                let now = pack(s);
                let last = LAST.swap(now, Ordering::Relaxed);
                if last != 0 && last != now {
                    notify(SIGWINCH);
                }
            }
            std::thread::sleep(std::time::Duration::from_millis(100));
        }
    }

    pub fn start(sigs: &[i32]) {
        // SAFETY: the handler is a plain function that only sends to a channel.
        unsafe { SetConsoleCtrlHandler(Some(ctrl_handler), 1) };
        if sigs.contains(&SIGWINCH) {
            LAST.store(size().map_or(0, pack), Ordering::Relaxed);
            SHUTDOWN.store(false, Ordering::Relaxed);
            let mut r = RESIZE.lock().unwrap_or_else(|e| e.into_inner());
            if r.is_none() {
                *r = std::thread::Builder::new()
                    .name("ordos-resize".into())
                    .stack_size(64 * 1024)
                    .spawn(resize_poll)
                    .ok();
            }
        }
    }

    pub fn stop() {
        SHUTDOWN.store(true, Ordering::Relaxed);
        if let Some(t) = RESIZE.lock().unwrap_or_else(|e| e.into_inner()).take() {
            let _ = t.join();
        }
        // SAFETY: removes the handler start added.
        unsafe { SetConsoleCtrlHandler(Some(ctrl_handler), 0) };
    }

    pub fn ignore(_sig: i32) {}

    pub fn reset(_sig: i32) {}
}

#[cfg(unix)]
mod os {
    use super::*;
    use std::sync::atomic::{AtomicI32, Ordering};

    /// The pipe's write end, for the handler (async-signal-safe: one write).
    static PIPE_WRITE: AtomicI32 = AtomicI32::new(-1);
    /// The signals given handlers, to reset at stop and in a child.
    pub(crate) static HANDLED: Mutex<Vec<i32>> = Mutex::new(Vec::new());

    extern "C" fn handler(sig: libc::c_int) {
        let fd = PIPE_WRITE.load(Ordering::Relaxed);
        if fd >= 0 {
            let b = sig as u8;
            // SAFETY: write(2) is async-signal-safe; errno is saved around it.
            unsafe {
                let saved = *libc::__errno_location();
                libc::write(fd, &b as *const u8 as *const libc::c_void, 1);
                *libc::__errno_location() = saved;
            }
        }
    }

    fn set(sig: i32, action: libc::sighandler_t) {
        // SAFETY: a zeroed sigaction with an empty mask and SA_RESTART.
        unsafe {
            let mut sa: libc::sigaction = std::mem::zeroed();
            libc::sigemptyset(&mut sa.sa_mask);
            sa.sa_flags = libc::SA_RESTART;
            sa.sa_sigaction = action;
            libc::sigaction(sig, &sa, std::ptr::null_mut());
        }
    }

    pub fn start(sigs: &[i32]) {
        if PIPE_WRITE.load(Ordering::Relaxed) < 0 {
            let mut fds = [0i32; 2];
            // SAFETY: fds receives the pipe's two ends.
            if unsafe { libc::pipe2(fds.as_mut_ptr(), libc::O_CLOEXEC) } != 0 {
                return;
            }
            PIPE_WRITE.store(fds[1], Ordering::Relaxed);
            let read = fds[0];
            let _ = std::thread::Builder::new()
                .name("ordos-signals".into())
                .stack_size(64 * 1024)
                .spawn(move || {
                    let mut buf = [0u8; 32];
                    loop {
                        // SAFETY: reads into buf from the pipe we made.
                        let n = unsafe { libc::read(read, buf.as_mut_ptr() as *mut libc::c_void, buf.len()) };
                        if n < 0 && std::io::Error::last_os_error().kind() == std::io::ErrorKind::Interrupted {
                            continue;
                        }
                        if n <= 0 {
                            break;
                        }
                        for b in &buf[..n as usize] {
                            notify(*b as i32);
                        }
                    }
                });
        }
        let mut handled = HANDLED.lock().unwrap_or_else(|e| e.into_inner());
        for &sig in sigs {
            set(sig, handler as extern "C" fn(libc::c_int) as libc::sighandler_t);
            if !handled.contains(&sig) {
                handled.push(sig);
            }
        }
    }

    pub fn stop() {
        let mut handled = HANDLED.lock().unwrap_or_else(|e| e.into_inner());
        for sig in handled.drain(..) {
            set(sig, libc::SIG_DFL);
        }
    }

    pub fn ignore(sig: i32) {
        set(sig, libc::SIG_IGN);
    }

    pub fn reset(sig: i32) {
        set(sig, libc::SIG_DFL);
        HANDLED.lock().unwrap_or_else(|e| e.into_inner()).retain(|&s| s != sig);
    }
}

/// In a child before exec (Unix): every signal the server handled or ignored back to its
/// default, and none blocked (proc_clear_signals), so a pane's program can be interrupted and
/// hung up. Async-signal-safe: only sigaction and sigprocmask.
#[cfg(unix)]
pub(crate) fn child_defaults(handled: &[i32]) {
    // SAFETY: called between fork and exec, with calls that are async-signal-safe.
    unsafe {
        let mut sa: libc::sigaction = std::mem::zeroed();
        libc::sigemptyset(&mut sa.sa_mask);
        sa.sa_sigaction = libc::SIG_DFL;
        for &sig in handled {
            libc::sigaction(sig, &sa, std::ptr::null_mut());
        }
        for sig in [libc::SIGINT, libc::SIGQUIT, libc::SIGTSTP, libc::SIGTTIN, libc::SIGTTOU, libc::SIGPIPE, libc::SIGHUP] {
            libc::sigaction(sig, &sa, std::ptr::null_mut());
        }
        let mut set: libc::sigset_t = std::mem::zeroed();
        libc::sigemptyset(&mut set);
        libc::sigprocmask(libc::SIG_SETMASK, &set, std::ptr::null_mut());
    }
}

/// The signals with handlers now, copied before a fork (the child can't take the lock).
#[cfg(unix)]
pub(crate) fn handled() -> Vec<i32> {
    os::HANDLED.lock().unwrap_or_else(|e| e.into_inner()).clone()
}

/// The console's size on Windows (the client's window), None off a console.
#[cfg(windows)]
pub(crate) fn console_size() -> Option<(u16, u16)> {
    os::size()
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn notify_reaches_the_loop() {
        let _one = ONE_AT_A_TIME.lock().unwrap_or_else(|e| e.into_inner());
        let mut r = crate::reactor::Reactor::new();
        start(r.sender(), &[SIGUSR2]);
        notify(SIGUSR1);
        match r.next() {
            Input::Signal(s) => assert_eq!(s, SIGUSR1),
            _ => panic!("not a signal"),
        }
        #[cfg(unix)]
        {
            // SAFETY: a signal to ourselves, handled above.
            unsafe { libc::kill(libc::getpid(), SIGUSR2) };
            match r.next() {
                Input::Signal(s) => assert_eq!(s, SIGUSR2),
                _ => panic!("not a signal"),
            }
        }
        stop();
        assert_eq!(name(SIGTERM), "Terminated");
    }

    /// The command client's signals reach its callback, with no loop: one notified, and on
    /// Unix one really sent; Windows' console control event handler answers for its events.
    #[test]
    fn a_callback_gets_the_signals_with_no_loop() {
        let _one = ONE_AT_A_TIME.lock().unwrap_or_else(|e| e.into_inner());
        let (tx, rx) = std::sync::mpsc::channel();
        start_callback(Box::new(move |sig| tx.send(sig).unwrap()), &[SIGTERM, SIGHUP, SIGCONT, SIGWINCH]);
        notify(SIGWINCH);
        assert_eq!(rx.recv_timeout(std::time::Duration::from_secs(5)), Ok(SIGWINCH));
        #[cfg(unix)]
        {
            // SAFETY: a signal to ourselves, handled above.
            unsafe { libc::kill(libc::getpid(), SIGCONT) };
            assert_eq!(rx.recv_timeout(std::time::Duration::from_secs(5)), Ok(SIGCONT));
        }
        #[cfg(windows)]
        {
            // SAFETY: the handler start_callback registered, called as the console would.
            let handled = unsafe { os::ctrl_handler(windows_sys::Win32::System::Console::CTRL_CLOSE_EVENT) };
            assert_eq!(handled, 1);
            assert_eq!(rx.recv_timeout(std::time::Duration::from_secs(5)), Ok(SIGTERM));
        }
        stop();
        notify(SIGHUP);
        assert!(rx.recv_timeout(std::time::Duration::from_millis(50)).is_err());
    }

    /// The tests share one process's signal target.
    static ONE_AT_A_TIME: Mutex<()> = Mutex::new(());
}
