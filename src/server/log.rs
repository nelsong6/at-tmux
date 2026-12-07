//! The logs (log.c): `-v`'s debug log, `ordos-<role>-<pid>.log` in the folder the role
//! started in, and the sessions log every server and client writes through logline
//! (ORDOS_LOG's file, else the log the world hands the sessions role, `logs\sessions\` in
//! the world's folder; kb world-owns-every-log, AHT-204).
//!
//! The debug log is process-wide, as in the C: [`debug`] is cheap when it's off. An error
//! line is told to the core's listeners (ErrorLogged) at the end of the loop pass that
//! wrote it ([`take_errors`]), rather than from inside whatever was logging, which may
//! hold the core.

use std::fs::File;
use std::io::Write;
use std::sync::atomic::{AtomicI32, Ordering};
use std::sync::{Mutex, OnceLock};

static LEVEL: AtomicI32 = AtomicI32::new(0);
static FILE: Mutex<Option<File>> = Mutex::new(None);
static SOCKET: Mutex<String> = Mutex::new(String::new());
static RECORD: OnceLock<Option<logline::Logger>> = OnceLock::new();
/// Error lines written since the loop last told them: the message and its fields as written
/// (masked, the socket last), as the C's log_record handed them to EVENT_ERROR_LOGGED.
static ERRORS: Mutex<Vec<(String, Vec<(String, String)>)>> = Mutex::new(Vec::new());
static CRASHED: OnceLock<fn(&str)> = OnceLock::new();

/// Flight reports (flight.c) are kept this long.
const MESSAGE_LOG_DAYS: u64 = 30;
/// The most fields a line takes, the socket included.
const LOG_FIELDS: usize = 16;
/// The longest value a line keeps whole.
const LOG_VALUE_BYTES: usize = 65536;

/// The socket (pipe label) every sessions-log line names.
pub fn set_socket(path: &str) {
    *SOCKET.lock().unwrap_or_else(|e| e.into_inner()) = path.to_string();
}

pub fn socket() -> String {
    SOCKET.lock().unwrap_or_else(|e| e.into_inner()).clone()
}

/// What runs before a fatal error ends the process (server_crashing: the flight record).
pub fn set_crash_hook(hook: fn(&str)) {
    let _ = CRASHED.set(hook);
}

/// Removes flight logs older than 30 days from `dir` (log_prune_messages): `tmux-<n>.log`
/// and `tmux-<n>.log.1` only.
pub fn prune_messages(dir: &std::path::Path) {
    let cutoff = std::time::SystemTime::now()
        .checked_sub(std::time::Duration::from_secs(MESSAGE_LOG_DAYS * 86400));
    let Some(cutoff) = cutoff else { return };
    let Ok(entries) = std::fs::read_dir(dir) else {
        return;
    };
    for entry in entries.flatten() {
        let name = entry.file_name().to_string_lossy().into_owned();
        if !is_flight_log(&name) {
            continue;
        }
        let Ok(meta) = entry.metadata() else { continue };
        if meta.is_file() && meta.modified().is_ok_and(|m| m < cutoff) {
            let _ = std::fs::remove_file(entry.path());
        }
    }
}

fn is_flight_log(name: &str) -> bool {
    let Some(rest) = name.strip_prefix("tmux-") else {
        return false;
    };
    let digits = rest.bytes().take_while(u8::is_ascii_digit).count();
    digits != 0 && matches!(&rest[digits..], ".log" | ".log.1")
}

/// The sessions log: ORDOS_LOG's file (a replicant's records, a test's), else the log ordos.exe
/// handed this process (kb world-owns-every-log), else, run without the launcher, sessions.log
/// in the world's folder.
fn record_open() -> Option<logline::Logger> {
    if let Some(file) = std::env::var_os("ORDOS_LOG").filter(|f| !f.is_empty()) {
        return Some(logline::Logger::open_file(file));
    }
    if let Some(file) = logline::handed() {
        return Some(logline::Logger::open_file(file));
    }
    let dir = super::start::ordos_dir(None)?;
    Some(logline::Logger::open_file(dir.join("sessions.log")))
}

/// A value as a line keeps it: masked (logline's redact), and cut at 64 KiB.
fn record_value(value: &str) -> String {
    let mut v = logline::redact(value);
    if v.len() > LOG_VALUE_BYTES {
        let mut end = LOG_VALUE_BYTES - 12;
        while !v.is_char_boundary(end) {
            end -= 1;
        }
        v.truncate(end);
        v.push_str(" [truncated]");
    }
    v
}

/// Writes one line of the sessions log (log_record): the message, then key and value pairs
/// (a `None` value leaves its field out), then the socket.
fn record(level: logline::Level, message: &str, fields: &[(&str, Option<&str>)]) {
    let Some(logger) = RECORD.get_or_init(record_open) else {
        return;
    };
    let owned: Vec<(&str, String)> = fields
        .iter()
        .filter_map(|(k, v)| v.map(|v| (*k, record_value(v))))
        .take(LOG_FIELDS - 1)
        .collect();
    let socket = socket();
    let mut shown: Vec<(&str, &dyn std::fmt::Display)> = owned
        .iter()
        .map(|(k, v)| (*k, v as &dyn std::fmt::Display))
        .collect();
    shown.push(("socket", &socket));
    logger.log(level, message, &shown);
    if level == logline::Level::Error {
        let mut kept: Vec<(String, String)> = owned
            .iter()
            .map(|(k, v)| (k.to_string(), v.clone()))
            .collect();
        kept.push(("socket".to_string(), socket.to_string()));
        ERRORS
            .lock()
            .unwrap_or_else(|e| e.into_inner())
            .push((message.to_string(), kept));
    }
}

/// Something failed: a command's error, a program's failed exit (log_message).
pub fn message(message: &str, fields: &[(&str, Option<&str>)]) {
    record(logline::Level::Error, message, fields);
}

/// Something the server did worth checking later, not a failure (log_event).
pub fn event(message: &str, fields: &[(&str, Option<&str>)]) {
    record(logline::Level::Info, message, fields);
}

/// A line the platform logs with fields (its log_fields upcall), at its own level, each field
/// written as its own, as log_record writes the C's.
pub fn platform_fields(level: logline::Level, message: &str, fields: &[(&str, Option<&str>)]) {
    record(level, message, fields);
}

/// A line the platform logs with no fields (its log upcall), at its own level.
pub fn platform_line(level: logline::Level, text: &str) {
    record(level, text, &[]);
}

/// The error lines written since last asked, for ErrorLogged.
pub fn take_errors() -> Vec<(String, Vec<(String, String)>)> {
    std::mem::take(&mut *ERRORS.lock().unwrap_or_else(|e| e.into_inner()))
}

pub fn add_level() {
    LEVEL.fetch_add(1, Ordering::Relaxed);
}

pub fn level() -> i32 {
    LEVEL.load(Ordering::Relaxed)
}

/// Opens `ordos-<name>-<pid>.log` in the current folder, if -v asked (log_open).
pub fn open(name: &str) {
    if level() == 0 {
        return;
    }
    close();
    let path = format!("ordos-{name}-{}.log", std::process::id());
    if let Ok(f) = std::fs::OpenOptions::new()
        .create(true)
        .append(true)
        .open(path)
    {
        *FILE.lock().unwrap_or_else(|e| e.into_inner()) = Some(f);
    }
}

/// Turns the debug log on or off (log_toggle: SIGUSR2).
pub fn toggle(name: &str) {
    if level() == 0 {
        LEVEL.store(1, Ordering::Relaxed);
        open(name);
        debug("log opened");
    } else {
        debug("log closed");
        LEVEL.store(0, Ordering::Relaxed);
        close();
    }
}

pub fn close() {
    *FILE.lock().unwrap_or_else(|e| e.into_inner()) = None;
}

/// Whether the debug log is open: callers skip building a line otherwise.
pub fn enabled() -> bool {
    FILE.lock().unwrap_or_else(|e| e.into_inner()).is_some()
}

/// stravis(VIS_OCTAL|VIS_CSTYLE|VIS_TAB|VIS_NL): printable ASCII as it is, a backslash
/// doubled, C's escapes where it has one, anything else as three octal digits.
pub fn vis(s: &[u8]) -> String {
    let mut out = String::with_capacity(s.len());
    for (i, &b) in s.iter().enumerate() {
        match b {
            b'\\' => out.push_str("\\\\"),
            b'\n' => out.push_str("\\n"),
            b'\r' => out.push_str("\\r"),
            b'\t' => out.push_str("\\t"),
            0x07 => out.push_str("\\a"),
            0x08 => out.push_str("\\b"),
            0x0b => out.push_str("\\v"),
            0x0c => out.push_str("\\f"),
            b' ' => out.push(' '),
            0 => {
                // \0 is ambiguous before a digit, so vis writes \000 there.
                if s.get(i + 1).is_some_and(|n| (b'0'..=b'7').contains(n)) {
                    out.push_str("\\000");
                } else {
                    out.push_str("\\0");
                }
            }
            0x21..=0x7e => out.push(b as char),
            _ => out.push_str(&format!("\\{:03o}", b)),
        }
    }
    out
}

fn write(prefix: &str, text: &str) {
    let mut guard = FILE.lock().unwrap_or_else(|e| e.into_inner());
    let Some(f) = guard.as_mut() else { return };
    let now = std::time::SystemTime::now()
        .duration_since(std::time::UNIX_EPOCH)
        .unwrap_or_default();
    let line = format!(
        "{}.{:06} {}{}\n",
        now.as_secs(),
        now.subsec_micros(),
        prefix,
        vis(text.as_bytes())
    );
    let _ = f.write_all(line.as_bytes());
    let _ = f.flush();
}

/// A line of the debug log (log_debug).
pub fn debug(text: &str) {
    write("", text);
}

/// `log_debug` with a format: built only when the log is open.
#[macro_export]
macro_rules! log_debug {
    ($($arg:tt)*) => {
        if $crate::server::log::enabled() {
            $crate::server::log::debug(&format!($($arg)*));
        }
    };
}

/// Logs a critical error with the OS's last error and ends the process (fatal).
pub fn fatal(text: &str) -> ! {
    let os = std::io::Error::last_os_error();
    write(&format!("fatal: {os}: "), text);
    end(text)
}

/// Logs a critical error and ends the process (fatalx).
pub fn fatalx(text: &str) -> ! {
    write("fatal: ", text);
    end(text)
}

fn end(text: &str) -> ! {
    let why: String = text.chars().take(255).collect();
    if let Some(hook) = CRASHED.get() {
        hook(&why);
    }
    std::process::exit(1)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn vis_escapes_as_stravis_does() {
        assert_eq!(vis(b"a b\tc\n"), "a b\\tc\\n");
        assert_eq!(vis(b"\x1b[1m\\"), "\\033[1m\\\\");
        assert_eq!(vis(b"\0x\x001"), "\\0x\\0001");
        assert_eq!(vis("é".as_bytes()), "\\303\\251");
    }

    #[test]
    fn flight_logs_are_tmux_digits_dot_log() {
        assert!(is_flight_log("tmux-123.log"));
        assert!(is_flight_log("tmux-1.log.1"));
        assert!(!is_flight_log("tmux-.log"));
        assert!(!is_flight_log("tmux-12.log.2"));
        assert!(!is_flight_log("sessions.log"));
    }

    #[test]
    fn a_long_value_is_cut_to_64k_with_its_mark() {
        let v = record_value(&"x".repeat(70000));
        assert_eq!(v.len(), LOG_VALUE_BYTES);
        assert!(v.ends_with(" [truncated]"));
        assert_eq!(record_value("short"), "short");
    }
}
