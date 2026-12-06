//! What flight needs of other areas, in one place (as S3's and S4's seams). Each names its
//! owner and the C it stands for; the integrator points each at the real function when that
//! area lands, and the bodies here go.

#![allow(unused_variables)]

use ordos_sessions::{ClientId, Core, PaneId};

/// P1: milliseconds on the OS's monotonic clock (get_timer; `ordos_platform::timer_ms` on
/// ord-45-p1-platform).
pub fn timer_ms() -> u64 {
    todo!("P1: ordos_platform::timer_ms")
}

/// P1: whether two processes are one or in one of the world's jobs (win32_pid_same_job;
/// `ordos_platform::jobs::same_job`).
pub fn same_job(a: u32, b: u32) -> bool {
    todo!("P1: ordos_platform::jobs::same_job({a}, {b})")
}

/// P1: how this process was started, for a report's `ran_as` (win32_origin;
/// `ordos_platform::process::origin`). Elsewhere flight writes "parent <ppid>" itself.
#[cfg(windows)]
pub fn origin() -> String {
    todo!("P1: ordos_platform::process::origin")
}

/// P1: when this Windows sign-in began, unix seconds (WTSQuerySessionInformationW's
/// WTSSessionInfo LogonTime), None if Windows won't say.
#[cfg(windows)]
pub fn logon_time() -> Option<i64> {
    todo!("P1: the session's logon time")
}

/// P1: the reason Windows' crash log (ordos-crash-<pid>.log or the WER log) gives for server
/// `pid` started at `started`, when its record has none (win32_crash_reason).
pub fn crash_reason(pid: i64, started: i64) -> Option<String> {
    if cfg!(windows) {
        todo!("P1: win32_crash_reason({pid}, {started})")
    }
    None
}

/// P1: calls `ended` from a thread of its own when Windows ends the session: a hidden
/// top-level window that believes only WM_ENDSESSION with wparam set and not
/// ENDSESSION_CLOSEAPP (flight_window, flight_window_thread).
#[cfg(windows)]
pub fn on_session_end(ended: fn()) {
    todo!("P1: a session-end watch")
}

/// S6: the world's folder `sub` under its cache folder, made if missing (tmux.c ordos_dir).
pub fn ordos_dir(sub: &str) -> Option<String> {
    todo!("S6: ordos_dir({sub})")
}

/// S6: the server's socket path (world_socket_path).
pub fn socket_path(core: &Core) -> String {
    todo!("S6: socket_path")
}

/// S6: this build's version, for a record's `build` (getversion).
pub fn version() -> String {
    todo!("S6: getversion")
}

/// S6: a line in the server's message log (message_add).
pub fn message_add(core: &mut Core, text: &str) {
    todo!("S6: message_add({text})")
}

/// S6/S8b: a message on a client's status line until a key (client_show_message).
pub fn show_message(core: &mut Core, client: ClientId, text: &str) {
    todo!("S6: client_show_message({text})")
}

/// S6: an error line in the world's log (log.c log_message).
pub fn log_message(message: &str, fields: &[(&str, &str)]) {
    todo!("S6: log_message({message})")
}

/// S6: an info line in the world's log (log.c log_event).
pub fn log_event(message: &str, fields: &[(&str, &str)]) {
    todo!("S6: log_event({message})")
}

/// S6: a -v debug line (log_debug).
pub fn log_debug(text: &str) {
    todo!("S6: log_debug({text})")
}

/// S6: the client keys go to now (cmd_find_best_client).
pub fn best_client(core: &Core) -> Option<ClientId> {
    todo!("S6: cmd_find_best_client")
}

/// S3/P1: a pane's input: bytes queued for its program and how long its console write has
/// been blocked, ms (pane_input_state: the pane's write buffer and win32_pty_input_blocked);
/// None if the pane is gone or reads nothing.
pub fn pane_input(core: &Core, pane: PaneId) -> Option<(usize, u64)> {
    todo!("S3/P1: pane_input_state({pane})")
}

/// S6: whether this server took over from another by the move (server.c's `handed`, the
/// C's EVENT_SERVER_STARTED status), until ServerStarted carries it.
pub fn handed_over(core: &Core) -> bool {
    todo!("S0/S6: ServerStarted's handed-over flag")
}

/// S6: why the server is ending ("told to exit", "its last session closed"), until
/// ServerEnding carries it.
pub fn ending_why(core: &Core) -> String {
    todo!("S0/S6: ServerEnding's text")
}
