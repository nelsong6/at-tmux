//! The flight record (flight.c): what the server was doing, in a file the next server reads
//! if this one dies without saying so.
//!
//! Each server owns its own file for as long as it runs: open with no write sharing on
//! Windows, under flock elsewhere. The system drops that when the process goes however it
//! goes, so the next server tells a dead server's record from a live one's without any timer,
//! and a server handing over leaves its successor nothing to clear. A clean end removes the
//! file, so one left behind by a dead server is a server that ended without saying so, or one
//! Windows took with it ([`Record::windows_ended`]).
//!
//! The file's layout is the C's `struct flight_record`, byte for byte, so the first Rust
//! server reports the last C server's record and the other way round (the cutover).
//!
//! Stated differences from the C (nothing reads them):
//! - A note is a positional write to the open file, not a store into a mapping of it. The OS
//!   keeps written pages when the process is killed, as it kept the mapping's, so a kill still
//!   leaves the record; `worked` is written only when its second changes, and the format being
//!   expanded only when it changes.
//! - A note's text is cut at a character boundary below 120 bytes, never inside a character.
//! - A dead server's record is looked for as `<label>-<digits>.rec` on every OS (the C's
//!   Linux branch took any suffix after the digits; only `.rec` files are ever there).

use logline::Level;
use std::fs::{self, File, OpenOptions};
use std::io::{Read, Write};
use std::path::Path;

pub const MAGIC: &[u8; 8] = b"tmuxfl2\0";
pub const EVENTS: usize = 256;
pub const TEXT: usize = 120;

/// A report's line saying how the server ended (FLIGHT_ENDED); [`ended`] reads it back.
pub const ENDED: &str = "server ended";

#[cfg(windows)]
pub const NO_WORD: &str = "no word from Windows: a power cut, Windows failing, or a kill";
#[cfg(not(windows))]
pub const NO_WORD: &str = "a reboot, a sign-out, a power cut, or a kill";

/// Flight reports are kept this long (log.c's MESSAGE_LOG_DAYS).
const REPORT_DAYS: i64 = 30;

// struct flight_record's layout (x86_64 and aarch64, Windows and Linux alike).
const OFF_MAGIC: usize = 0;
const OFF_PID: usize = 8;
const OFF_STARTED: usize = 16;
const OFF_WORKED: usize = 24;
const OFF_WINDOWS: usize = 32;
const OFF_BUILD: usize = 40;
const LEN_BUILD: usize = 64;
const OFF_SOCKET: usize = OFF_BUILD + LEN_BUILD;
const LEN_SOCKET: usize = 256;
const OFF_ORIGIN: usize = OFF_SOCKET + LEN_SOCKET;
const LEN_ORIGIN: usize = 256;
const OFF_CRASH: usize = OFF_ORIGIN + LEN_ORIGIN;
const LEN_CRASH: usize = 256;
const OFF_EXPANDING: usize = OFF_CRASH + LEN_CRASH;
const OFF_NEXT: usize = OFF_EXPANDING + TEXT;
/// struct flight_event { int64_t at; char text[120]; }, 8-aligned after `next`.
const OFF_EVENTS: usize = (OFF_NEXT + 4 + 7) & !7;
const EVENT_SIZE: usize = 8 + TEXT;
pub const SIZE: usize = OFF_EVENTS + EVENTS * EVENT_SIZE;

/// How the server before this one ended (enum ending_how), which the core asks when it
/// offers that server's sessions.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum EndingHow {
    Unknown,
    Killed,
    Crashed,
    Windows,
    SignedIn,
}

impl EndingHow {
    /// As a report's `how=` field says it (flight_how_word).
    pub fn word(self) -> &'static str {
        match self {
            EndingHow::Unknown => "unknown",
            EndingHow::Killed => "killed",
            EndingHow::Crashed => "crashed",
            EndingHow::Windows => "windows",
            EndingHow::SignedIn => "signed-in",
        }
    }

    /// What the status message and the message log say of it (flight_how_text).
    pub fn text(self) -> &'static str {
        match self {
            EndingHow::Unknown => "",
            EndingHow::Killed => "was killed from outside",
            EndingHow::Crashed => "crashed",
            EndingHow::Windows => "ended with Windows",
            EndingHow::SignedIn => "ended before this Windows sign-in, with no word from Windows",
        }
    }
}

/// The C string in a fixed field: up to its first NUL, as text.
fn c_text(field: &[u8]) -> String {
    let end = field.iter().position(|&b| b == 0).unwrap_or(field.len());
    String::from_utf8_lossy(&field[..end]).into_owned()
}

/// `text` as a field of `len` bytes, NUL-terminated and padded (strlcpy/snprintf), cut at a
/// character boundary.
fn c_field(text: &str, len: usize) -> Vec<u8> {
    let mut end = text.len().min(len - 1);
    while !text.is_char_boundary(end) {
        end -= 1;
    }
    let mut out = vec![0u8; len];
    out[..end].copy_from_slice(&text.as_bytes()[..end]);
    out
}

fn get_i64(b: &[u8], off: usize) -> i64 {
    i64::from_ne_bytes(b[off..off + 8].try_into().unwrap())
}

/// A record as it is in the file (struct flight_record), read back.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Image {
    pub pid: i64,
    pub started: i64,
    pub worked: i64,
    pub windows: i64,
    pub build: String,
    pub socket: String,
    pub origin: String,
    pub crash: String,
    pub expanding: String,
    pub next: u32,
    /// Every slot, by index: when and what.
    pub events: Vec<(i64, String)>,
}

impl Image {
    /// Reads a record's bytes, None unless they are a whole record with its magic.
    pub fn parse(b: &[u8]) -> Option<Image> {
        if b.len() < SIZE || &b[OFF_MAGIC..OFF_MAGIC + 8] != MAGIC {
            return None;
        }
        let events = (0..EVENTS)
            .map(|i| {
                let at = OFF_EVENTS + i * EVENT_SIZE;
                (get_i64(b, at), c_text(&b[at + 8..at + EVENT_SIZE]))
            })
            .collect();
        Some(Image {
            pid: get_i64(b, OFF_PID),
            started: get_i64(b, OFF_STARTED),
            worked: get_i64(b, OFF_WORKED),
            windows: get_i64(b, OFF_WINDOWS),
            build: c_text(&b[OFF_BUILD..OFF_BUILD + LEN_BUILD]),
            socket: c_text(&b[OFF_SOCKET..OFF_SOCKET + LEN_SOCKET]),
            origin: c_text(&b[OFF_ORIGIN..OFF_ORIGIN + LEN_ORIGIN]),
            crash: c_text(&b[OFF_CRASH..OFF_CRASH + LEN_CRASH]),
            expanding: c_text(&b[OFF_EXPANDING..OFF_EXPANDING + TEXT]),
            next: u32::from_ne_bytes(b[OFF_NEXT..OFF_NEXT + 4].try_into().unwrap()),
            events,
        })
    }

    /// The recent events, oldest first: at most the last 256 noted.
    pub fn recent(&self) -> impl Iterator<Item = &(i64, String)> {
        let n = self.next.min(EVENTS as u32);
        let first = self.next.wrapping_sub(n);
        (0..n).map(move |i| &self.events[(first.wrapping_add(i) as usize) % EVENTS])
    }
}

/// What a new record starts with.
pub struct Start<'a> {
    pub pid: u32,
    pub now: i64,
    pub build: &'a str,
    pub socket: &'a str,
    pub origin: &'a str,
}

/// This server's record, open for as long as it runs.
pub struct Record {
    file: File,
    path: String,
    next: u32,
    worked: i64,
    expanding: Vec<u8>,
}

impl Record {
    /// Creates and takes this server's record at `path` (flight_open), filled as flight_start
    /// fills it, with its first event "server started".
    pub fn open(path: &str, start: &Start) -> std::io::Result<Record> {
        let file = create_owned(path)?;
        let mut b = vec![0u8; SIZE];
        b[OFF_MAGIC..OFF_MAGIC + 8].copy_from_slice(MAGIC);
        b[OFF_PID..OFF_PID + 8].copy_from_slice(&(start.pid as i64).to_ne_bytes());
        b[OFF_STARTED..OFF_STARTED + 8].copy_from_slice(&start.now.to_ne_bytes());
        b[OFF_WORKED..OFF_WORKED + 8].copy_from_slice(&start.now.to_ne_bytes());
        b[OFF_BUILD..OFF_BUILD + LEN_BUILD].copy_from_slice(&c_field(start.build, LEN_BUILD));
        b[OFF_SOCKET..OFF_SOCKET + LEN_SOCKET].copy_from_slice(&c_field(start.socket, LEN_SOCKET));
        b[OFF_ORIGIN..OFF_ORIGIN + LEN_ORIGIN].copy_from_slice(&c_field(start.origin, LEN_ORIGIN));
        let mut record = Record {
            file,
            path: path.to_string(),
            next: 0,
            worked: start.now,
            expanding: vec![0u8; TEXT],
        };
        write_at(&record.file, 0, &b)?;
        record.note(start.now, "server started");
        Ok(record)
    }

    pub fn path(&self) -> &str {
        &self.path
    }

    /// Adds a line to the recent events (flight_note).
    pub fn note(&mut self, now: i64, text: &str) {
        let at = OFF_EVENTS + (self.next as usize % EVENTS) * EVENT_SIZE;
        let mut slot = Vec::with_capacity(EVENT_SIZE);
        slot.extend_from_slice(&now.to_ne_bytes());
        slot.extend_from_slice(&c_field(text, TEXT));
        let _ = write_at(&self.file, at, &slot);
        self.next = self.next.wrapping_add(1);
        let _ = write_at(&self.file, OFF_NEXT, &self.next.to_ne_bytes());
    }

    /// The server is at work now (flight_worked).
    pub fn worked(&mut self, now: i64) {
        if now != self.worked {
            self.worked = now;
            let _ = write_at(&self.file, OFF_WORKED, &now.to_ne_bytes());
        }
    }

    /// Keeps the format being expanded, whose text can be what brings a server down
    /// (flight_expanding).
    pub fn expanding(&mut self, format: &str) {
        let field = c_field(format, TEXT);
        if field != self.expanding {
            let _ = write_at(&self.file, OFF_EXPANDING, &field);
            self.expanding = field;
        }
    }

    /// The server is going down and knows why (flight_crashed).
    pub fn crashed(&mut self, why: &str) {
        let _ = write_at(&self.file, OFF_CRASH, &c_field(why, LEN_CRASH));
    }

    /// Windows is ending the session (flight_window): the mark goes straight to disk, since
    /// Windows may end the process as soon as the message is answered.
    pub fn windows_ended(&mut self, now: i64) {
        let _ = write_at(&self.file, OFF_WINDOWS, &now.to_ne_bytes());
        let _ = self.file.sync_data();
    }

    /// A clean end: the record goes, so there is nothing to report (flight_end's file half).
    pub fn end(self) {
        let Record { file, path, .. } = self;
        drop(file);
        let _ = fs::remove_file(&path);
    }
}

/// Opens `path` new and owned: nothing else may write it while this process lives.
#[cfg(windows)]
fn create_owned(path: &str) -> std::io::Result<File> {
    use std::os::windows::fs::OpenOptionsExt;
    const FILE_SHARE_READ: u32 = 0x1;
    let file = OpenOptions::new()
        .read(true)
        .write(true)
        .create(true)
        .truncate(true)
        .share_mode(FILE_SHARE_READ)
        .open(path)?;
    file.set_len(SIZE as u64)?;
    Ok(file)
}

#[cfg(not(windows))]
fn create_owned(path: &str) -> std::io::Result<File> {
    use std::os::unix::fs::OpenOptionsExt;
    let file = OpenOptions::new()
        .read(true)
        .write(true)
        .create(true)
        .truncate(true)
        .mode(0o600)
        .open(path)?;
    file.try_lock().map_err(std::io::Error::other)?;
    file.set_len(SIZE as u64)?;
    Ok(file)
}

#[cfg(windows)]
fn write_at(file: &File, at: usize, bytes: &[u8]) -> std::io::Result<()> {
    use std::os::windows::fs::FileExt;
    let mut done = 0;
    while done < bytes.len() {
        done += file.seek_write(&bytes[done..], (at + done) as u64)?;
    }
    Ok(())
}

#[cfg(not(windows))]
fn write_at(file: &File, at: usize, bytes: &[u8]) -> std::io::Result<()> {
    use std::os::unix::fs::FileExt;
    file.write_all_at(bytes, at as u64)
}

/// Is the server that owns this record gone (flight_owner_gone)?
#[cfg(windows)]
pub fn owner_gone(path: &str) -> bool {
    use std::os::windows::fs::OpenOptionsExt;
    // FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE: only a live owner's sharing
    // (read alone) refuses it.
    OpenOptions::new()
        .read(true)
        .write(true)
        .share_mode(0x7)
        .open(path)
        .is_ok()
}

#[cfg(not(windows))]
pub fn owner_gone(path: &str) -> bool {
    match OpenOptions::new().read(true).write(true).open(path) {
        Ok(file) => file.try_lock().is_ok(),
        Err(_) => false,
    }
}

/// The folder holding every server's record: ORDOS_FLIGHT_DIR, made if missing, or the
/// world's own `flight` folder (flight_dir).
pub fn dir(ordos_dir: impl FnOnce(&str) -> Option<String>) -> Option<String> {
    match std::env::var("ORDOS_FLIGHT_DIR") {
        Ok(d) if !d.is_empty() => {
            mkdir(&d);
            Some(d)
        }
        _ => ordos_dir("flight"),
    }
}

/// Makes a folder only this user reads, as the C's mkdir(path, S_IRWXU).
pub fn mkdir(path: &str) {
    #[cfg(not(windows))]
    {
        use std::os::unix::fs::DirBuilderExt;
        let _ = fs::DirBuilder::new().mode(0o700).create(path);
    }
    #[cfg(windows)]
    let _ = fs::create_dir(path);
}

/// The socket's name, safe in a file name (flight_label): what follows its last `/`, with
/// each of `/\:*?"<>|` made `_`.
pub fn label(socket: &str) -> String {
    let name = socket.rsplit('/').next().unwrap_or(socket);
    name.chars()
        .map(|c| if "/\\:*?\"<>|".contains(c) { '_' } else { c })
        .collect()
}

/// A moment in seconds as logline writes it: local time and the zone's offset (flight_time).
pub fn local_time(at: i64) -> chrono::DateTime<chrono::FixedOffset> {
    use chrono::TimeZone;
    match chrono::Local.timestamp_opt(at, 0).single() {
        Some(t) => t.fixed_offset(),
        None => chrono::Local::now().fixed_offset(),
    }
}

/// A moment for a report's field: RFC 3339 with the zone, or "not recorded" for none
/// (flight_stamp).
pub fn stamp(at: i64) -> String {
    if at == 0 {
        return "not recorded".to_string();
    }
    local_time(at).to_rfc3339_opts(chrono::SecondsFormat::Secs, true)
}

/// The first time any client lost this server, 0 if none did (flight_lost_at): the `.lost`
/// file's lines start with the moment, and reading stops at a line that doesn't.
pub fn lost_at(path: &str, started: i64) -> i64 {
    let Ok(text) = fs::read_to_string(path) else {
        return 0;
    };
    let mut first = 0;
    for line in text.split('\n') {
        let line = line.trim_start();
        if line.is_empty() {
            continue;
        }
        let digits = line
            .char_indices()
            .take_while(|&(i, c)| c.is_ascii_digit() || (i == 0 && (c == '-' || c == '+')))
            .count();
        let Ok(at) = line[..digits].parse::<i64>() else {
            break;
        };
        if at >= started && (first == 0 || at < first) {
            first = at;
        }
    }
    first
}

/// When this sign-in began, or 0 if that can't be told (flight_signed_in): ORDOS_FLIGHT_SIGNIN
/// (tests), Windows' logon time, or elsewhere the systemd-logind session's start, else the boot.
pub fn signed_in() -> i64 {
    if let Ok(s) = std::env::var("ORDOS_FLIGHT_SIGNIN") {
        if !s.is_empty() {
            return strtoll(&s);
        }
    }
    #[cfg(windows)]
    {
        crate::needs::logon_time().unwrap_or(0)
    }
    #[cfg(not(windows))]
    {
        if let Some(at) = logind_session_start() {
            return at;
        }
        boot_time().unwrap_or(0)
    }
}

/// strtoll(s, NULL, 10): leading spaces, a sign, digits; 0 for none, saturating.
fn strtoll(s: &str) -> i64 {
    let s = s.trim_start();
    let (neg, rest) = match s.as_bytes().first() {
        Some(b'-') => (true, &s[1..]),
        Some(b'+') => (false, &s[1..]),
        _ => (false, s),
    };
    let mut n: i64 = 0;
    for c in rest.bytes().take_while(u8::is_ascii_digit) {
        n = n.saturating_mul(10).saturating_add((c - b'0') as i64);
    }
    if neg {
        n.saturating_neg()
    } else {
        n
    }
}

#[cfg(not(windows))]
fn logind_session_start() -> Option<i64> {
    let id: u32 = fs::read_to_string("/proc/self/sessionid")
        .ok()?
        .trim()
        .parse()
        .ok()?;
    if id == u32::MAX {
        return None;
    }
    let text = fs::read_to_string(format!("/run/systemd/sessions/{id}")).ok()?;
    let at: i64 = text
        .lines()
        .find_map(|l| l.strip_prefix("REALTIME="))
        .map(strtoll)?;
    (at > 0).then_some(at / 1_000_000)
}

#[cfg(not(windows))]
fn boot_time() -> Option<i64> {
    let text = fs::read_to_string("/proc/stat").ok()?;
    let at = text
        .lines()
        .find_map(|l| l.strip_prefix("btime "))
        .map(strtoll)?;
    (at > 0).then_some(at)
}

/// Removes reports older than 30 days from the `ended` folder (log.c's log_prune_messages,
/// which only flight called): `tmux-<digits>.log` and `.log.1`, regular files only.
pub fn prune_reports(dir: &str, now: i64) {
    let cutoff = now - REPORT_DAYS * 86400;
    let Ok(entries) = fs::read_dir(dir) else {
        return;
    };
    for entry in entries.flatten() {
        let name = entry.file_name();
        let Some(name) = name.to_str() else { continue };
        let Some(rest) = name.strip_prefix("tmux-") else {
            continue;
        };
        let digits = rest.bytes().take_while(u8::is_ascii_digit).count();
        let suffix = &rest[digits..];
        if digits == 0 || (suffix != ".log" && suffix != ".log.1") {
            continue;
        }
        let path = format!("{dir}/{name}");
        let Ok(meta) = fs::metadata(&path) else {
            continue;
        };
        if meta.is_file() && mtime(&meta) < cutoff {
            let _ = fs::remove_file(&path);
        }
    }
}

fn mtime(meta: &fs::Metadata) -> i64 {
    match meta
        .modified()
        .map(|t| t.duration_since(std::time::UNIX_EPOCH))
    {
        Ok(Ok(d)) => d.as_secs() as i64,
        Ok(Err(e)) => -(e.duration().as_secs() as i64),
        Err(_) => 0,
    }
}

/// What reporting a dead server found, for the caller to say.
#[derive(Debug, PartialEq, Eq)]
pub struct Reported {
    pub how: EndingHow,
    pub pid: i64,
    pub report: String,
    /// "The last tmux server <how>. Report: <path>", for the message log and, unless Windows
    /// ended it, the first client to attach.
    pub message: String,
}

/// What the reporting server knows of itself and the moment.
pub struct Finder {
    pub pid: u32,
    pub now: i64,
    pub signed_in: i64,
    /// Windows' crash log's reason for a server, when its record has none
    /// (win32_crash_reason).
    pub crash_reason: fn(pid: i64, started: i64) -> Option<String>,
}

/// Turns a dead server's record into a report anyone can read (flight_report_one): its recent
/// events, then a line saying how it ended. A record that isn't whole is removed unreported.
pub fn report_one(dir: &str, path: &str, lost: &str, finder: &Finder) -> Option<Reported> {
    let mut bytes = Vec::with_capacity(SIZE);
    File::open(path)
        .ok()?
        .take(SIZE as u64)
        .read_to_end(&mut bytes)
        .ok()?;
    let Some(mut r) = Image::parse(&bytes) else {
        let _ = fs::remove_file(path);
        return None;
    };
    if cfg!(windows) && r.crash.is_empty() {
        if let Some(reason) = (finder.crash_reason)(r.pid, r.started) {
            r.crash = String::from_utf8_lossy(&c_field(&reason, LEN_CRASH))
                .trim_end_matches('\0')
                .to_string();
        }
    }

    let ended = format!("{dir}/ended");
    mkdir(&ended);
    prune_reports(&ended, finder.now);
    let report = format!("{ended}/tmux-{}.log", r.pid);
    let mut out = String::new();

    // The recent events, oldest first, each a line at its own time with the dead server's
    // pid. Their text names commands and what they ran on.
    for (at, text) in r.recent() {
        let text = logline::redact(text);
        out += &logline::format(
            local_time(*at),
            r.pid as u32,
            Level::Info,
            "flight event",
            &[("event", &text as &dyn std::fmt::Display)],
        );
        out.push('\n');
    }

    // Then how it ended, from the server that found it, now.
    let lost_at = lost_at(lost, r.started);
    let (how, reason) = if !r.crash.is_empty() {
        (EndingHow::Crashed, r.crash.as_str())
    } else if r.windows != 0 {
        (EndingHow::Windows, "Windows ended the session")
    } else if r.worked < finder.signed_in {
        (EndingHow::SignedIn, NO_WORD)
    } else {
        (
            EndingHow::Killed,
            "killed from outside, or a failure nothing in it could catch",
        )
    };
    let level = match how {
        EndingHow::Windows => Level::Info,
        EndingHow::SignedIn => Level::Warn,
        _ => Level::Error,
    };
    let mut owned: Vec<(&str, String)> = vec![
        ("server", r.pid.to_string()),
        ("how", how.word().to_string()),
        ("reason", reason.to_string()),
    ];
    if how == EndingHow::Windows {
        owned.push(("windows_ended", stamp(r.windows)));
    }
    owned.extend([
        ("socket", r.socket.clone()),
        ("build", r.build.clone()),
        ("started", stamp(r.started)),
        ("ran_as", r.origin.clone()),
        ("last_worked", stamp(r.worked)),
        ("client_lost", stamp(lost_at)),
        ("found_by", finder.pid.to_string()),
    ]);
    if !r.expanding.is_empty() {
        owned.push(("expanding", logline::redact(&r.expanding)));
    }
    let fields: Vec<(&str, &dyn std::fmt::Display)> = owned
        .iter()
        .map(|(k, v)| (*k, v as &dyn std::fmt::Display))
        .collect();
    out += &logline::format(local_time(finder.now), finder.pid, level, ENDED, &fields);
    out.push('\n');

    let mut file = OpenOptions::new()
        .create(true)
        .append(true)
        .open(&report)
        .ok()?;
    let _ = file.write_all(out.as_bytes());
    drop(file);
    let _ = fs::remove_file(path);

    Some(Reported {
        how,
        pid: r.pid,
        message: format!("The last tmux server {}. Report: {report}", how.text()),
        report,
    })
}

/// Reports every server of this socket that died since the last one started (flight_report),
/// then clears the moments clients lost them.
pub fn report(dir: &str, label: &str, finder: &Finder) -> Vec<Reported> {
    let lost = format!("{dir}/{label}.lost");
    let mut found = Vec::new();
    let mut names: Vec<String> = match fs::read_dir(dir) {
        Ok(entries) => entries
            .flatten()
            .filter_map(|e| e.file_name().into_string().ok())
            .collect(),
        Err(_) => Vec::new(),
    };
    names.sort();
    for name in names {
        let Some(rest) = name.strip_prefix(label).and_then(|r| r.strip_prefix('-')) else {
            continue;
        };
        let digits = rest.bytes().take_while(u8::is_ascii_digit).count();
        if &rest[digits..] != ".rec" {
            continue;
        }
        let path = format!("{dir}/{name}");
        if owner_gone(&path) {
            found.extend(report_one(dir, &path, &lost, finder));
        }
    }
    let _ = fs::remove_file(&lost);
    found
}

/// How server `pid` ended, from its report, if one was written at or after `since`
/// (flight_ended): its path, and if it crashed the reason. Reports go by pid and pids come
/// round again, so an older one is another server's, and in a file of several the last counts.
pub fn ended(dir: &str, pid: i64, since: i64) -> (EndingHow, Option<String>, Option<String>) {
    let path = format!("{dir}/ended/tmux-{pid}.log");
    let Ok(meta) = fs::metadata(&path) else {
        return (EndingHow::Unknown, None, None);
    };
    if mtime(&meta) < since {
        return (EndingHow::Unknown, None, None);
    }
    let Ok(bytes) = fs::read(&path) else {
        return (EndingHow::Unknown, None, None);
    };
    let text = String::from_utf8_lossy(&bytes);
    let mut how = EndingHow::Unknown;
    let mut crash = None;
    for line in text.split('\n') {
        let line = &line[..line.find(['\r', '\n']).unwrap_or(line.len())];
        let Ok(entry) = logline::parse(line) else {
            continue;
        };
        let field = |key: &str| {
            entry
                .fields
                .iter()
                .find(|(k, _)| k == key)
                .map(|(_, v)| v.as_str())
        };
        if entry.message != ENDED {
            continue;
        }
        let Some(word) = field("how") else { continue };
        how = [
            EndingHow::Killed,
            EndingHow::Crashed,
            EndingHow::Windows,
            EndingHow::SignedIn,
        ]
        .into_iter()
        .find(|h| h.word() == word)
        .unwrap_or(EndingHow::Killed);
        crash = (how == EndingHow::Crashed).then(|| field("reason").unwrap_or("").to_string());
    }
    if how == EndingHow::Unknown {
        (how, None, None)
    } else {
        (how, Some(path), crash)
    }
}

/// A client saw the connection drop, the exact moment the server went (flight_lost_server):
/// a line "<unix seconds> <pid>" in `<label>.lost`.
pub fn lost_server(dir: &str, label: &str, now: i64, pid: u32) {
    let path = format!("{dir}/{label}.lost");
    if let Ok(mut f) = OpenOptions::new().create(true).append(true).open(path) {
        let _ = writeln!(f, "{now} {pid}");
    }
}

/// Whether a path exists (for tests and callers that check before reading).
pub fn exists(path: &str) -> bool {
    Path::new(path).exists()
}

#[cfg(test)]
mod tests {
    use super::*;

    fn temp(name: &str) -> String {
        let d = std::env::temp_dir().join(format!(
            "ordos-flight-{name}-{}-{:?}",
            std::process::id(),
            std::thread::current().id()
        ));
        let _ = fs::remove_dir_all(&d);
        fs::create_dir_all(&d).unwrap();
        d.to_string_lossy().replace('\\', "/")
    }

    fn finder(now: i64, signed_in: i64) -> Finder {
        Finder {
            pid: 4242,
            now,
            signed_in,
            crash_reason: |_, _| None,
        }
    }

    fn start(pid: u32, now: i64) -> Start<'static> {
        Start {
            pid,
            now,
            build: "3.6a-test",
            socket: "/tmp/ordos-1000/default",
            origin: "parent 1",
        }
    }

    #[test]
    fn the_layout_is_the_cs() {
        // sizeof(struct flight_record) on x86_64 Windows and Linux, from the C.
        assert_eq!(OFF_NEXT, 992);
        assert_eq!(OFF_EVENTS, 1000);
        assert_eq!(SIZE, 33768);
    }

    #[test]
    fn a_label_is_the_sockets_name_made_safe() {
        assert_eq!(label("/tmp/ordos-1000/default"), "default");
        assert_eq!(
            label(r"C:\Users\n\ordos\default-at"),
            "C__Users_n_ordos_default-at"
        );
        assert_eq!(label("a:b*c?d\"e<f>g|h"), "a_b_c_d_e_f_g_h");
    }

    #[test]
    fn a_field_is_cut_at_a_character_and_terminated() {
        assert_eq!(c_field("abc", 4), b"abc\0");
        assert_eq!(c_field("abcd", 4), b"abc\0");
        assert_eq!(c_field("ab\u{e9}", 4), b"ab\0\0");
        assert_eq!(c_text(b"ab\0cd"), "ab");
    }

    #[test]
    fn a_stamp_is_rfc3339_or_not_recorded() {
        assert_eq!(stamp(0), "not recorded");
        let s = stamp(1_700_000_000);
        assert_eq!(s.len(), if s.ends_with('Z') { 20 } else { 25 }, "{s}");
        assert_eq!(local_time(1_700_000_000).timestamp(), 1_700_000_000);
    }

    #[test]
    fn a_record_is_written_as_the_c_lays_it_out() {
        let dir = temp("layout");
        let path = format!("{dir}/default-7.rec");
        let mut r = Record::open(&path, &start(7, 100)).unwrap();
        r.note(101, "command option set");
        r.worked(105);
        r.expanding("#{pane_title}");
        let b = fs::read(&path).unwrap();
        assert_eq!(b.len(), SIZE);
        let img = Image::parse(&b).unwrap();
        assert_eq!(
            (img.pid, img.started, img.worked, img.windows),
            (7, 100, 105, 0)
        );
        assert_eq!(img.build, "3.6a-test");
        assert_eq!(img.socket, "/tmp/ordos-1000/default");
        assert_eq!(img.origin, "parent 1");
        assert_eq!(img.expanding, "#{pane_title}");
        assert_eq!(img.next, 2);
        let recent: Vec<_> = img.recent().cloned().collect();
        assert_eq!(
            recent,
            vec![
                (100, "server started".into()),
                (101, "command option set".into())
            ]
        );
        r.end();
        assert!(!exists(&path), "a clean end leaves no record");
    }

    #[test]
    fn the_events_ring_keeps_the_last_256_in_order() {
        let dir = temp("ring");
        let path = format!("{dir}/default-8.rec");
        let mut r = Record::open(&path, &start(8, 1)).unwrap();
        for i in 0..300 {
            r.note(10 + i, &format!("e{i}"));
        }
        let img = Image::parse(&fs::read(&path).unwrap()).unwrap();
        let recent: Vec<_> = img.recent().map(|(_, t)| t.clone()).collect();
        assert_eq!(recent.len(), 256);
        assert_eq!(recent[0], "e44");
        assert_eq!(recent[255], "e299");
        r.end();
    }

    #[test]
    fn a_live_record_is_not_reported_and_a_dead_one_is() {
        let dir = temp("live");
        let path = format!("{dir}/default-9.rec");
        let r = Record::open(&path, &start(9, 1)).unwrap();
        assert!(!owner_gone(&path), "the owner holds it");
        assert!(report(&dir, "default", &finder(50, 0)).is_empty());
        assert!(exists(&path));
        // Dropping the file is what the OS does when the process dies, however it dies.
        drop(r);
        assert!(owner_gone(&path));
    }

    #[test]
    fn a_killed_servers_record_becomes_a_report() {
        let dir = temp("killed");
        let path = format!("{dir}/default-11.rec");
        let mut r = Record::open(&path, &start(11, 1_000)).unwrap();
        r.note(1_001, "command option set");
        r.expanding("#{token=hunter2}");
        r.worked(1_002);
        drop(r);
        lost_server(&dir, "default", 1_003, 77);
        lost_server(&dir, "default", 999, 78);

        let found = report(&dir, "default", &finder(2_000, 500));
        assert_eq!(found.len(), 1);
        let f = &found[0];
        assert_eq!(f.how, EndingHow::Killed);
        assert_eq!(f.report, format!("{dir}/ended/tmux-11.log"));
        assert_eq!(
            f.message,
            format!(
                "The last tmux server was killed from outside. Report: {dir}/ended/tmux-11.log"
            )
        );
        assert!(!exists(&path), "the record goes once reported");
        assert!(
            !exists(&format!("{dir}/default.lost")),
            "the lost moments are cleared"
        );

        let text = fs::read_to_string(&f.report).unwrap();
        let lines: Vec<_> = text.lines().collect();
        assert_eq!(lines.len(), 3, "{text}");
        assert!(
            lines[0].contains(" pid=11 info flight event event=\"server started\""),
            "{}",
            lines[0]
        );
        assert!(lines[1].contains("event=\"command option set\""));
        let end = logline::parse(lines[2]).unwrap();
        assert_eq!(end.message, ENDED);
        assert_eq!(end.pid, 4242);
        assert_eq!(end.level, Level::Error);
        let keys: Vec<_> = end.fields.iter().map(|(k, _)| k.as_str()).collect();
        assert_eq!(
            keys,
            [
                "server",
                "how",
                "reason",
                "socket",
                "build",
                "started",
                "ran_as",
                "last_worked",
                "client_lost",
                "found_by",
                "expanding"
            ]
        );
        assert_eq!(end.fields[0].1, "11");
        assert_eq!(end.fields[1].1, "killed");
        assert_eq!(
            end.fields[8].1,
            stamp(1_003),
            "the first loss at or after its start"
        );
        assert_eq!(end.fields[9].1, "4242");
        // flight.sh greps for exactly this.
        assert!(lines[2].contains(" error server ended server=11 how=killed "));

        // And the ending question reads it back.
        let (how, path, crash) = ended(&dir, 11, 0);
        assert_eq!(
            (how, path.as_deref(), crash),
            (EndingHow::Killed, Some(f.report.as_str()), None)
        );
        assert_eq!(
            ended(&dir, 11, i64::MAX).0,
            EndingHow::Unknown,
            "older than the set"
        );
        assert_eq!(ended(&dir, 12, 0).0, EndingHow::Unknown);
    }

    #[test]
    fn crashed_windows_and_signed_in_endings() {
        let dir = temp("endings");
        let mut r = Record::open(&format!("{dir}/s-1.rec"), &start(1, 100)).unwrap();
        r.crashed("fault at 0x1234 in xstrdup");
        drop(r);
        let mut r = Record::open(&format!("{dir}/s-2.rec"), &start(2, 100)).unwrap();
        r.windows_ended(150);
        drop(r);
        let r = Record::open(&format!("{dir}/s-3.rec"), &start(3, 100)).unwrap();
        drop(r);

        let found = report(&dir, "s", &finder(1_000, 200));
        let hows: Vec<_> = found.iter().map(|f| f.how).collect();
        assert_eq!(
            hows,
            [EndingHow::Crashed, EndingHow::Windows, EndingHow::SignedIn]
        );
        assert_eq!(
            found[2].message.split(". Report").next().unwrap(),
            "The last tmux server ended before this Windows sign-in, with no word from Windows"
        );

        let (how, _, crash) = ended(&dir, 1, 0);
        assert_eq!(how, EndingHow::Crashed);
        assert_eq!(crash.as_deref(), Some("fault at 0x1234 in xstrdup"));
        assert_eq!(ended(&dir, 2, 0).0, EndingHow::Windows);
        let text = fs::read_to_string(format!("{dir}/ended/tmux-2.log")).unwrap();
        assert!(
            text.contains(" info server ended server=2 how=windows "),
            "{text}"
        );
        assert!(text.contains(&format!("windows_ended={}", stamp(150))));
        assert_eq!(ended(&dir, 3, 0).0, EndingHow::SignedIn);
    }

    #[test]
    fn the_last_ending_in_a_report_counts() {
        let dir = temp("last");
        fs::create_dir_all(format!("{dir}/ended")).unwrap();
        let t = local_time(10);
        let line = |how: &str, reason: &str| {
            logline::format(
                t,
                1,
                Level::Error,
                ENDED,
                &[("how", &how as &dyn std::fmt::Display), ("reason", &reason)],
            )
        };
        fs::write(
            format!("{dir}/ended/tmux-5.log"),
            format!(
                "{}\r\nnot a line\n{}\n",
                line("crashed", "boom"),
                line("bogus", "x")
            ),
        )
        .unwrap();
        assert_eq!(
            ended(&dir, 5, 0),
            (
                EndingHow::Killed,
                Some(format!("{dir}/ended/tmux-5.log")),
                None
            )
        );
    }

    #[test]
    fn a_torn_record_is_removed_unreported() {
        let dir = temp("torn");
        let path = format!("{dir}/default-3.rec");
        fs::write(&path, b"tmuxfl2\0short").unwrap();
        assert!(report(&dir, "default", &finder(10, 0)).is_empty());
        assert!(!exists(&path));
        // Other sockets' records and other names are left alone.
        fs::write(format!("{dir}/default-at-4.rec"), b"x").unwrap();
        fs::write(format!("{dir}/default-4.txt"), b"x").unwrap();
        assert!(report(&dir, "default", &finder(10, 0)).is_empty());
        assert!(exists(&format!("{dir}/default-at-4.rec")));
        assert!(exists(&format!("{dir}/default-4.txt")));
    }

    #[test]
    fn lost_moments_stop_at_a_line_without_one() {
        let dir = temp("lost");
        let path = format!("{dir}/x.lost");
        fs::write(&path, "300 1\n\n  200 2\n50 3\nbad\n100 4\n").unwrap();
        assert_eq!(lost_at(&path, 100), 200);
        assert_eq!(lost_at(&path, 400), 0);
        assert_eq!(lost_at(&format!("{dir}/none"), 0), 0);
    }

    #[test]
    fn old_reports_are_pruned() {
        let dir = temp("prune");
        for name in [
            "tmux-1.log",
            "tmux-2.log.1",
            "tmux-.log",
            "tmux-3.txt",
            "other.log",
        ] {
            fs::write(format!("{dir}/{name}"), b"x").unwrap();
        }
        let future = mtime(&fs::metadata(format!("{dir}/tmux-1.log")).unwrap()) + 31 * 86400;
        prune_reports(&dir, future);
        let mut left: Vec<_> = fs::read_dir(&dir)
            .unwrap()
            .map(|e| e.unwrap().file_name().into_string().unwrap())
            .collect();
        left.sort();
        assert_eq!(left, ["other.log", "tmux-.log", "tmux-3.txt"]);
    }

    #[test]
    fn strtoll_reads_as_c_does() {
        assert_eq!(strtoll(" 1700000000x"), 1_700_000_000);
        assert_eq!(strtoll("-5"), -5);
        assert_eq!(strtoll("x"), 0);
    }
}
