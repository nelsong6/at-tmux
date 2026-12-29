//! The session set (session-set.c): a server whose global option @session-set-dir names a
//! folder keeps live/<socket>.set there, everything needed to rebuild its sessions, tabs and
//! panes after a reboot or a crash, written by the server itself whenever something it holds
//! changes ([`changed`], from every command, notification and reported folder, written only
//! when the result differs from the last one). What each pane runs is looked up apart from
//! that, a second after a pane prints ([`output`]). No process is started for it.
//!
//! A snapshot is lines of tab-separated fields ([`field`] escapes them): a version line, then
//! start, pid, seen, closed, stopped, restoring, attached and socket, then one line per tab,
//! sessions in the sessions row's order: "window", its place in its session ([`CURRENT`],
//! [`LAST`]), its size, and the line that brings the tab back. That last line is kept on the
//! tab too: when a tab is destroyed (killed, or its last pane exited, but not moved) it goes on
//! top of closed-windows in the same folder, and `tab reopen` takes it off again. Nothing is
//! recorded while the server itself shuts down, or while Windows ends the session.
//!
//! The files are byte for byte the C's: a set or closed-windows a C build wrote reads here,
//! and one written here reads there (the cutover and a step back both cross it).
//!
//! The snapshot an earlier server of the same name left is the previous set: the first write
//! sets it aside as live/<socket>-previous.set, and the first client to attach is offered it
//! in a menu. Restore rebuilds it in place of the fresh session the client opened in; Start
//! fresh archives it. `session restore` rebuilds any snapshot the same way, beside the
//! server's own sessions. archive/ keeps the last [`ARCHIVE_MAX`]. A server that took over a
//! running one (upgrade-server) lost nothing, so it offers nothing: an offer the old build was
//! showing is carried instead, shown again on the same client, and holds no hand-over
//! ([`offer_shown_on`], ORD-114).
//!
//! A restore is a job of steps, one a tab, run off the global queue with a turn of the
//! server's loop between them, so clients are answered while it runs. Each step is typed
//! requests (`session new`, `tab new`, `pane split`, `layout select`, ...) and compiled code
//! that picks the tab's active pane by its place; nothing is command text. A set last saved
//! before this sign-in is rebuilt with no offer ([`State`]'s silent restore), and a marker,
//! live/<socket>-previous.tried, keeps one that failed from running again unasked.
//!
//! What a pane comes back as is decided when it is saved. A pane with a Claude Code or Codex
//! session (the pane options @claude-session and @claude-cwd, or the @codex- pair) resumes it,
//! built here in code (`ordos fzt-automate resume-claude <id>`, `codex --no-daemon resume
//! <id>`; the world's @session-set-resume options are gone). Any other pane started with a
//! command saves it and reruns it, unless [`pane_rerun`] says not to. The rest are shells in
//! their folders, as is a pane whose program can't start (`tab new -R`), which
//! [`start_failed`] reports.
//!
//! Stated differences from the C, where nothing reads the result: the hold watches its ready
//! file from a thread on every platform (the C polled it from the loop off Windows); a restore
//! step's active pane is picked by compiled code after the step's requests even when one of
//! them failed (the C's `pane select` was dropped with the rest of a failed step; the step is
//! counted failed either way).

use super::seams;
use crate::command::queue::{Item, Origin, Queue};
use crate::command::CmdResult;
use crate::ids::*;
use crate::keys::bindings::Action;
use crate::options::{self, Place};
use at_language as l;
use l::request::Request as R;
use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::Arc;

pub const CLOSED_MAX: usize = 25;
pub const ARCHIVE_MAX: usize = 50;
pub const VERSION: &str = "tmux-session-set 3";
pub const VERSION_2: &str = "tmux-session-set 2";
pub const VERSION_1: &str = "tmux-session-set 1";

/// Where a snapshot's marks, effect and panes are in a window line, and in a closed-windows
/// line; each pane is a folder, session, program and start command. Version 2 had no effect
/// field; version 1 no marks or effect before the panes, and no start command.
pub const WINDOW_MARKS: usize = 11;
pub const WINDOW_EFFECT: usize = 12;
pub const WINDOW_PANES: usize = 13;
pub const CLOSED_MARKS: usize = 8;
pub const CLOSED_EFFECT: usize = 9;
pub const CLOSED_PANES: usize = 10;
pub const PANE_FIELDS: usize = 4;

/// A tab's place in its session, and its flags in the reopen line.
pub const CURRENT: i64 = 0x1;
pub const LAST: i64 = 0x2;
pub const AUTONAME: i64 = 0x1;
pub const ZOOMED: i64 = 0x2;

/// The ambience effect's tab option (ATT-43), saved in a field of its own.
pub const AMBIENCE_EFFECT_OPTION: &str = "@ambience-effect";

/// The wait-for channel signalled while the restore has ended (home-sync waits on it at
/// sign-in); latched, so a wait after it returns at once, until a restore runs again.
pub const RESTORED_CHANNEL: &str = "ordos-restored";

/// How often the hold looks at its ready file.
pub const READY_EVERY: std::time::Duration = std::time::Duration::from_secs(2);

/// S10's timers (ids::Source::Timer kinds; S3's are 1 to 6): S6's loop calls [`timer`] for
/// these.
pub mod timers {
    /// Write the snapshot (ss_timer).
    pub const FLUSH: u8 = 20;
    /// Look up what each pane runs (ss_programs_timer).
    pub const PROGRAMS: u8 = 21;
    /// The restore's next step (the job's timer).
    pub const STEP: u8 = 22;
    /// Has the ready file read (ss_ready_timer)?
    pub const READY: u8 = 23;
    /// Offer the previous set (ss_offer_timer).
    pub const OFFER: u8 = 24;
}

/// A snapshot read back (struct ss_snap): its header and its window lines, split.
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct Snap {
    pub start: i64,
    pub pid: i64,
    pub seen: i64,
    pub closed: i64,
    pub stopped: i64,
    pub restoring: i64,
    pub attached: String,
    pub socket: String,
    pub windows: Vec<Vec<String>>,
}

/// One step of a restore (struct ss_step): its requests, the tab it makes if it makes one,
/// and the pane to make active once they have run.
#[derive(Clone, Debug)]
pub struct Step {
    pub requests: Vec<R>,
    pub window: Option<StepWindow>,
    pub select: Option<Select>,
}

/// The tab a step makes: its session, name, index and how many panes.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct StepWindow {
    pub session: String,
    pub name: String,
    pub idx: u32,
    pub panes: u32,
}

/// The pane a step or a reopen makes active, by its place in its tab (`pane select -t
/// =s:i.N`, then `pane resize -Z` if it was zoomed). `idx` None is the session's current tab.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Select {
    pub session: String,
    pub idx: Option<u32>,
    pub pane: u32,
    pub zoomed: bool,
}

/// A restore in progress (struct ss_job).
#[derive(Debug, Default)]
pub struct Job {
    pub steps: Vec<Step>,
    pub next: usize,
    pub total: u32,
    pub done: u32,
    pub failed: u32,
    pub failures: String,
    /// Programs that came back as shells.
    pub shells: String,
    pub files: Vec<PathBuf>,
    pub snaps: Vec<Snap>,
    /// The command that started it, which waits for its end, and its client.
    pub item: Option<(u64, Option<ClientId>)>,
    /// Commands held while it runs (session_set_hold).
    pub held: Vec<u64>,
    /// Restoring the set offered.
    pub previous: bool,
    /// The session a restore with no offer replaces.
    pub fresh: Option<String>,
}

/// What the hold's thread shares with the loop (ss_ready_found, ss_ready_stop).
#[derive(Debug, Default)]
pub struct Ready {
    pub found: AtomicBool,
    pub stop: AtomicBool,
}

/// session-set.c's globals.
#[derive(Default)]
pub struct State {
    pub stopped: bool,
    pub pending: bool,
    pub written: bool,
    pub programs_pending: bool,
    pub set_aside: bool,
    pub new_server: bool,
    /// The hold (AHT-206), and released with the restore not yet tried.
    pub holding: bool,
    pub after_hold: bool,
    /// The server's start commands ran.
    pub started_seen: bool,
    pub attached: Option<String>,
    pub show: Option<String>,
    pub last_sessions: Option<String>,
    pub job: Option<Job>,
    pub job_last: Option<String>,
    /// What the server runs as it starts, held with the restore.
    pub held_start: Option<Vec<Action>>,
    pub ready_path: Option<String>,
    pub held_since: i64,
    pub ready: Option<Arc<Ready>>,
    pub wait_client: Option<ClientId>,
    /// The client that closed the wait, by name.
    pub wait_dismissed: Option<String>,
    pub offer_client: Option<ClientId>,
    pub offer_pending: bool,
    /// This server took over a running one (upgrade-server): the world wasn't lost, so it
    /// offers the previous set only where the old one was showing the offer.
    pub upgraded: bool,
    /// The client the old build was showing the offer on, by name, until it is shown here.
    pub offer_carried: Option<String>,
    /// A reopen's active pane, for the reopen's own handler.
    pub reopen_select: Option<Select>,
}

fn state(core: &crate::Core) -> &State {
    &core.restore.set
}
fn state_mut(core: &mut crate::Core) -> &mut State {
    &mut core.restore.set
}

fn now() -> i64 {
    unix(std::time::SystemTime::now())
}
fn unix(t: std::time::SystemTime) -> i64 {
    t.duration_since(std::time::UNIX_EPOCH)
        .map_or(0, |d| d.as_secs() as i64)
}

/// strtoll(s, NULL, 10): leading spaces, a sign, then digits; 0 when none.
pub fn strtoll(s: &str) -> i64 {
    let s = s.trim_start();
    let (neg, digits) = match s.as_bytes().first() {
        Some(b'-') => (true, &s[1..]),
        Some(b'+') => (false, &s[1..]),
        _ => (false, s),
    };
    let mut v: i64 = 0;
    for b in digits.bytes().take_while(u8::is_ascii_digit) {
        v = v.saturating_mul(10).saturating_add((b - b'0') as i64);
    }
    if neg {
        -v
    } else {
        v
    }
}

// ---------------------------------------------------------------------------- options

/// A user option's text held at a place itself, not inherited (options_get_only then
/// options_get_string).
fn own_option(core: &crate::Core, place: Place, name: &str) -> Option<String> {
    let o = options::options_at(core, place)?.get_only(name)?;
    Some(options::to_string(o, None, false))
}

/// ss_dir: the folder the set is kept in, None if @session-set-dir is unset or empty.
pub fn dir(core: &crate::Core) -> Option<String> {
    own_option(core, Place::GlobalSession, "@session-set-dir").filter(|d| !d.is_empty())
}

/// ss_pane_option: a pane's own option's text, None if unset or empty.
fn pane_option(core: &crate::Core, pane: PaneId, name: &str) -> Option<String> {
    own_option(core, Place::Pane(pane), name).filter(|s| !s.is_empty())
}

/// ss_socket_name: the socket's file name.
fn socket_name(core: &crate::Core) -> String {
    base_name(&seams::socket_path(core)).to_string()
}

/// The last part of a path, after a slash or backslash.
fn base_name(p: &str) -> &str {
    let p = p.rsplit('/').next().unwrap_or(p);
    p.rsplit('\\').next().unwrap_or(p)
}

// ---------------------------------------------------------------------------- files

fn mkdir(path: &str) {
    let _ = std::fs::create_dir(path);
}

/// ss_write_file: a file replaced as one step, through `<path>.tmp`.
fn write_file(path: &Path, data: &[u8]) -> std::io::Result<()> {
    let mut tmp = path.as_os_str().to_owned();
    tmp.push(".tmp");
    let tmp = PathBuf::from(tmp);
    let r = std::fs::write(&tmp, data).and_then(|_| std::fs::rename(&tmp, path));
    if r.is_err() {
        let _ = std::fs::remove_file(&tmp);
    }
    r
}

/// ss_read_file: None if it can't be read.
fn read_file(path: &Path) -> Option<String> {
    std::fs::read(path)
        .ok()
        .map(|b| String::from_utf8_lossy(&b).into_owned())
}

/// ss_snapshot_path: live/<socket><suffix>.set, making the folders.
fn snapshot_path(core: &crate::Core, dir: &str, suffix: &str) -> PathBuf {
    let live = format!("{dir}/live");
    mkdir(dir);
    mkdir(&live);
    PathBuf::from(format!("{live}/{}{suffix}.set", socket_name(core)))
}

fn tried_path(core: &crate::Core, dir: &str) -> PathBuf {
    PathBuf::from(format!("{dir}/live/{}-previous.tried", socket_name(core)))
}

/// ss_tried: has a silent restore already started on the previous set?
fn tried(core: &crate::Core, dir: &str) -> bool {
    tried_path(core, dir).exists()
}

/// ss_prune: keep the newest [`ARCHIVE_MAX`] snapshots in archive/ (newest by modification
/// time, then by name, last first).
pub fn prune(archive: &Path) {
    let Ok(rd) = std::fs::read_dir(archive) else {
        return;
    };
    let mut entries: Vec<(std::time::SystemTime, PathBuf)> = rd
        .flatten()
        .filter(|e| e.file_type().is_ok_and(|t| !t.is_dir()))
        .filter(|e| e.file_name().to_string_lossy().ends_with(".set"))
        .filter_map(|e| Some((e.metadata().ok()?.modified().ok()?, e.path())))
        .collect();
    // ss_entry_cmp compared whole seconds (st_mtime).
    entries.sort_by(|a, b| unix(b.0).cmp(&unix(a.0)).then_with(|| b.1.cmp(&a.1)));
    for (_, path) in entries.iter().skip(ARCHIVE_MAX) {
        let _ = std::fs::remove_file(path);
    }
}

/// ss_archive: a snapshot moved to archive/, named by its server's socket and start time.
fn archive(core: &crate::Core, dir: &str, path: &Path, snap: Option<&Snap>) {
    let socket = socket_name(core);
    let name = match snap {
        Some(s) if !s.socket.is_empty() => base_name(&s.socket).to_string(),
        _ => socket,
    };
    let start = snap.map_or_else(now, |s| s.start);
    let archive = format!("{dir}/archive");
    mkdir(&archive);
    let to = PathBuf::from(format!("{archive}/{name}-{start}.set"));
    if path != to && std::fs::rename(path, &to).is_err() {
        seams::log_debug(&format!("session-set: can't archive {}", path.display()));
    }
    prune(Path::new(&archive));
    if !snapshot_path(core, dir, "-previous").exists() {
        let _ = std::fs::remove_file(tried_path(core, dir));
    }
}

// ---------------------------------------------------------------------------- fields

/// ss_field: a field, after a tab, with tabs, newlines, returns and backslashes escaped.
pub fn field(out: &mut String, s: Option<&str>) {
    out.push('\t');
    for c in s.unwrap_or("").chars() {
        match c {
            '\\' => out.push_str("\\\\"),
            '\t' => out.push_str("\\t"),
            '\n' => out.push_str("\\n"),
            '\r' => out.push_str("\\r"),
            c => out.push(c),
        }
    }
}

/// ss_unfield: undo [`field`]'s escapes.
pub fn unfield(s: &str) -> String {
    let mut out = String::with_capacity(s.len());
    let mut chars = s.chars().peekable();
    while let Some(c) = chars.next() {
        if c == '\\' {
            if let Some(n) = chars.next() {
                out.push(match n {
                    't' => '\t',
                    'n' => '\n',
                    'r' => '\r',
                    other => other,
                });
                continue;
            }
        }
        out.push(c);
    }
    out
}

/// ss_split: a line's fields.
pub fn split(line: &str) -> Vec<String> {
    line.split('\t').map(unfield).collect()
}

/// ss_upgrade_fields: an older line's fields as today's, marks being where its marks field is
/// now. Version 2 had no effect after the marks; version 1 had neither and no start commands,
/// its panes at marks with three fields each.
pub fn upgrade_fields(mut f: Vec<String>, marks: usize, version: i32) -> Vec<String> {
    if version == 2 {
        f.insert(marks + 1, String::new());
        return f;
    }
    let panes = (f.len() - marks) / 3;
    let mut out: Vec<String> = f.drain(..marks).collect();
    out.push(String::new());
    out.push(String::new());
    let mut rest = f.into_iter();
    for _ in 0..panes {
        for _ in 0..3 {
            out.push(rest.next().unwrap_or_default());
        }
        out.push(String::new());
    }
    out
}

/// ss_fields_ok: is n a good field count for a window line (marks at marks) of a version?
pub fn fields_ok(n: usize, marks: usize, version: i32) -> bool {
    let panes = match version {
        1 => return n >= marks + 3 && (n - marks) % 3 == 0,
        2 => marks + 1,
        _ => marks + 2,
    };
    n >= panes + PANE_FIELDS && (n - panes) % PANE_FIELDS == 0
}

/// ss_snap_read's parse: None if the text is not a snapshot. A version 2 snapshot reads as
/// one whose tabs have no effect, a version 1 snapshot as one whose panes come back as agents
/// or shells.
pub fn parse_snap(data: &str) -> Option<Snap> {
    let mut snap = Snap::default();
    let mut first = true;
    let mut version = 3;
    for line in data.split('\n') {
        let line = line.strip_suffix('\r').unwrap_or(line);
        if first {
            version = match line {
                VERSION_1 => 1,
                VERSION_2 => 2,
                VERSION => 3,
                _ => return None,
            };
            first = false;
            continue;
        }
        if line.is_empty() {
            continue;
        }
        let f = split(line);
        if f[0] == "window" {
            if !fields_ok(f.len(), WINDOW_MARKS, version) {
                return None;
            }
            let f = if version != 3 {
                upgrade_fields(f, WINDOW_MARKS, version)
            } else {
                f
            };
            snap.windows.push(f);
            continue;
        }
        if f.len() == 2 {
            let v = &f[1];
            match f[0].as_str() {
                "start" => snap.start = strtoll(v),
                "pid" => snap.pid = strtoll(v),
                "seen" => snap.seen = strtoll(v),
                "closed" => snap.closed = strtoll(v),
                "stopped" => snap.stopped = strtoll(v),
                "restoring" => snap.restoring = strtoll(v),
                "attached" => snap.attached = v.clone(),
                "socket" => snap.socket = v.clone(),
                _ => {}
            }
        }
    }
    if first || snap.start == 0 {
        return None;
    }
    Some(snap)
}

/// ss_snap_read: None if the file is missing or is not a snapshot.
pub fn read_snap(path: &Path) -> Option<Snap> {
    parse_snap(&read_file(path)?)
}

/// ss_closed_upgrade: older closed-windows lines as today's, dropping any that aren't of their
/// version.
pub fn closed_upgrade(data: &str, version: i32) -> String {
    let mut out = String::new();
    for line in data.split('\n') {
        if line.is_empty() {
            // The C stopped at the first empty line.
            break;
        }
        let f = split(line);
        if !fields_ok(f.len(), CLOSED_MARKS, version) {
            seams::log_debug("session-set: closed-windows line dropped");
            continue;
        }
        let f = upgrade_fields(f, CLOSED_MARKS, version);
        out.push_str(&f[0]);
        for x in &f[1..] {
            field(&mut out, Some(x));
        }
        out.push('\n');
    }
    out
}

/// ss_closed_read's parse: closed-windows' lines, newest first, without its version line.
/// One with no version line is version 1's.
pub fn parse_closed(data: &str) -> String {
    for (v, version) in [(VERSION, 3), (VERSION_2, 2)] {
        if let Some(body) = data.strip_prefix(v).and_then(|b| b.strip_prefix('\n')) {
            return if version == 3 {
                body.to_string()
            } else {
                closed_upgrade(body, 2)
            };
        }
    }
    closed_upgrade(data, 1)
}

/// ss_closed_path.
fn closed_path(dir: &str) -> PathBuf {
    mkdir(dir);
    PathBuf::from(format!("{dir}/closed-windows"))
}

/// ss_closed_write.
fn closed_write(path: &Path, body: &str) -> std::io::Result<()> {
    write_file(path, format!("{VERSION}\n{body}").as_bytes())
}

/// The closed-windows body with `line` (a reopen line, its fields after a tab) on top, at
/// `time`, keeping [`CLOSED_MAX`] lines in all.
pub fn closed_push(old: &str, time: i64, line: &str) -> String {
    let mut kept = 0;
    let mut end = old.len();
    for (i, b) in old.bytes().enumerate() {
        if kept == CLOSED_MAX - 1 {
            end = i;
            break;
        }
        if b == b'\n' {
            kept += 1;
        }
    }
    if kept == CLOSED_MAX - 1 && end == old.len() {
        end = old.len();
    }
    format!("{time}{line}\n{}", &old[..end])
}

// ---------------------------------------------------------------------------- programs

/// ss_program_name: a program's name from its path: the file name without ".exe".
pub fn program_name(path: &str) -> String {
    let name = base_name(path);
    match name.rfind('.') {
        Some(dot) if name[dot..].eq_ignore_ascii_case(".exe") => name[..dot].to_string(),
        _ => name.to_string(),
    }
}

/// ss_line_program: the program a command line starts: its first word, without quotes or
/// path.
pub fn line_program(line: &str) -> String {
    let (line, stop): (&str, &[char]) = match line.chars().next() {
        Some(q @ ('"' | '\'')) => (&line[1..], if q == '"' { &['"'] } else { &['\''] }),
        _ => (line, &[' ', '\t']),
    };
    let end = line.find(stop).unwrap_or(line.len());
    program_name(&line[..end])
}

/// The programs a resume starts, by name: the world's own file (whose fzt-automate role
/// resumes Claude) and codex (the C compared @session-set-resume's and its twin's first
/// words).
fn resume_programs() -> [String; 2] {
    [
        program_name(&ordos_platform::world_file().to_string_lossy()),
        "codex".to_string(),
    ]
}

/// ss_pane_resumable: is a pane's program one a resume starts?
fn pane_resumable(words: &[String]) -> bool {
    let Some(first) = words.first() else {
        return false;
    };
    let program = line_program(first);
    resume_programs()
        .iter()
        .any(|p| p.eq_ignore_ascii_case(&program))
}

/// ss_pane_rerun: is a pane's start command what should bring it back? Not a dead pane's (a
/// one-shot that already ended), not one a launcher marked @session-set-shell on the pane or
/// its tab (its rerun would repeat what it did), and not an agent's that has no session to
/// resume (its command can be the brief it was opened on).
pub fn pane_rerun(core: &crate::Core, pane: PaneId) -> bool {
    let Some(wp) = core.pane(pane) else {
        return false;
    };
    if wp.words.is_empty() {
        return false;
    }
    if !wp.has_terminal()
        && options::get_number(core, Place::Pane(pane), "remain-on-exit")
            != crate::objects::pane::REMAIN_ON_EXIT_RELAUNCH
    {
        return false;
    }
    if pane_option(core, pane, "@claude-session").is_some()
        || pane_option(core, pane, "@codex-session").is_some()
    {
        return false;
    }
    if options::get_item(core, Place::Pane(pane), "@session-set-shell").is_some() {
        return false;
    }
    !pane_resumable(&wp.words)
}

/// ss_pane_command: what a pane runs: what its last look at the process table found
/// ([`programs`]), or before that its shell's name.
fn pane_command(core: &crate::Core, pane: PaneId) -> Option<String> {
    let wp = core.pane(pane)?;
    if let Some(c) = &wp.session_set_command {
        return Some(c.clone());
    }
    wp.shell.as_deref().map(program_name)
}

/// ss_pane_cwd: a pane's folder, with forward slashes: an agent's own folder, else where its
/// program is, else the folder it was started in.
fn pane_cwd(core: &crate::Core, pane: PaneId) -> String {
    let mut cwd = if let (Some(_), Some(c)) = (
        pane_option(core, pane, "@codex-session"),
        pane_option(core, pane, "@codex-cwd"),
    ) {
        c
    } else if let (Some(_), Some(c)) = (
        pane_option(core, pane, "@claude-session"),
        pane_option(core, pane, "@claude-cwd"),
    ) {
        c
    } else {
        seams::pane_folder(core, pane).unwrap_or_default()
    };
    if cwd.is_empty() {
        if let Some(c) = core.pane(pane).and_then(|p| p.cwd.clone()) {
            cwd = c;
        }
    }
    cwd.replace('\\', "/")
}

/// ss_window_marks: a tab's @<name>-window options, a name=value to a line, and its
/// remain-on-exit when that is relaunch.
fn window_marks(core: &crate::Core, tab: TabId) -> String {
    let Some(w) = core.tab(tab) else {
        return String::new();
    };
    let mut marks: Vec<String> = w
        .options
        .iter()
        .filter(|o| o.name.starts_with('@') && o.name.len() > 7 && o.name.ends_with("-window"))
        .map(|o| format!("{}={}", o.name, options::to_string(o, None, false)))
        .collect();
    if w.options.get_only("remain-on-exit").is_some()
        && options::get_number(core, Place::Tab(tab), "remain-on-exit")
            == crate::objects::pane::REMAIN_ON_EXIT_RELAUNCH
    {
        marks.push("remain-on-exit=relaunch".to_string());
    }
    marks.join("\n")
}

/// cmd_stringify_argv: words as one line, each quoted where it needs to be.
fn stringify(words: &[String]) -> String {
    words
        .iter()
        .map(|w| seams::escape(w))
        .collect::<Vec<_>>()
        .join(" ")
}

// ---------------------------------------------------------------------------- the snapshot

/// ss_window: one tab's line in the snapshot (appended to `out`), and the line that reopens
/// it, which the caller keeps on the tab. A restore's stand-in session is left out of both;
/// a tab whose every pane runs the at menu is not offered for reopening.
fn window_line(
    core: &crate::Core,
    s: SessionId,
    idx: u32,
    position: u32,
    out: &mut String,
) -> Option<String> {
    let session = core.session(s)?;
    if session.name.starts_with("restoring-") {
        return None;
    }
    let wl = session.winlink(idx)?;
    let tab = wl.tab;
    let w = core.tab(tab)?;

    let mut flags = 0;
    if options::get_number(core, Place::Tab(tab), "automatic-rename") != 0 {
        flags |= AUTONAME;
    }
    let layout = if w.layout.saved_root.is_some() {
        flags |= ZOOMED;
        seams::layout_dump(core, tab, true)
    } else {
        seams::layout_dump(core, tab, false)
    };
    let place = if session.current == Some(idx) {
        CURRENT
    } else if session.last.first() == Some(&idx) {
        LAST
    } else {
        0
    };

    let mut line = String::new();
    field(&mut line, Some(&session.name));
    field(&mut line, Some(&session.cwd));
    line.push_str(&format!("\t{position}\t{flags}"));
    field(&mut line, Some(&w.name));
    field(&mut line, Some(&layout));
    let active = w
        .active
        .and_then(|a| w.panes.iter().position(|&p| p == a))
        .unwrap_or(0);
    line.push_str(&format!("\t{active}"));
    field(&mut line, Some(&window_marks(core, tab)));
    field(
        &mut line,
        own_option(core, Place::Tab(tab), AMBIENCE_EFFECT_OPTION).as_deref(),
    );
    let mut only_menu = true;
    for &p in &w.panes {
        let cwd = pane_cwd(core, p);
        let command = pane_command(core, p);
        if command.as_deref() != Some("fzt-automate") {
            only_menu = false;
        }
        field(&mut line, Some(&cwd));
        // A tagged Codex ID selects its own resume.
        let id = match pane_option(core, p, "@codex-session") {
            Some(id) => Some(format!("codex:{id}")),
            None => pane_option(core, p, "@claude-session"),
        };
        field(&mut line, id.as_deref());
        field(&mut line, command.as_deref());
        let start = pane_rerun(core, p).then(|| stringify(&core.pane(p).unwrap().words));
        field(&mut line, start.as_deref());
    }

    out.push_str(&format!("window\t{place}\t{}\t{}", w.sx, w.sy));
    out.push_str(&line);
    out.push('\n');
    (!only_menu).then_some(line)
}

/// ss_sessions: the window lines of every session, in the sessions row's order, each tab's
/// reopen line kept on it (a closing tab keeps the one it had when asked to close).
fn sessions_text(core: &mut crate::Core) -> String {
    let mut sessions: Vec<(u32, SessionId)> = core
        .sessions
        .values()
        .filter(|s| !s.hidden())
        .map(|s| (s.order, s.id))
        .collect();
    sessions.sort();
    let mut out = String::new();
    let mut lines: Vec<(TabId, Option<String>)> = Vec::new();
    for (_, s) in sessions {
        let idxs: Vec<(u32, TabId)> = core.sessions[&s]
            .tabs
            .iter()
            .map(|(i, wl)| (*i, wl.tab))
            .collect();
        for (position, (idx, tab)) in idxs.into_iter().enumerate() {
            let line = window_line(core, s, idx, position as u32 + 1, &mut out);
            lines.push((tab, line));
        }
    }
    // Hidden sessions' tabs and the stand-in's lose theirs too, as ss_window cleared first.
    let shown: Vec<TabId> = lines.iter().map(|(t, _)| *t).collect();
    let all: Vec<TabId> = core.tabs.keys().copied().collect();
    for tab in all {
        let closing = seams::tab_closing(core, tab);
        if closing {
            continue;
        }
        let line = lines
            .iter()
            .rev()
            .find(|(t, _)| *t == tab)
            .and_then(|(_, l)| l.clone());
        if shown.contains(&tab) || core.tabs[&tab].session_set_line.is_some() {
            core.tabs.get_mut(&tab).unwrap().session_set_line = line;
        }
    }
    out
}

/// The snapshot's text (ss_write's buffer).
fn snapshot_text(core: &crate::Core, sessions: &str, closed: i64, stopped: i64) -> String {
    let st = state(core);
    let restoring = st.job.as_ref().is_some_and(|j| j.previous) as i32;
    let mut out = format!(
        "{VERSION}\nstart\t{}\npid\t{}\nseen\t{}\nclosed\t{closed}\nstopped\t{stopped}\nrestoring\t{restoring}\nattached",
        unix(core.start_time),
        std::process::id(),
        now()
    );
    field(&mut out, st.attached.as_deref());
    out.push_str("\nsocket");
    field(&mut out, Some(&seams::socket_path(core)));
    out.push('\n');
    out.push_str(sessions);
    out
}

/// ss_take_earlier: before the first write, the snapshot an earlier server of this name left
/// becomes the previous set, archiving the one there. One that ended with its last session,
/// that no client ever showed, or left by a server that died in a silent restore, is archived
/// instead, so the set before it stays offered. An upgraded server keeps its start time, so
/// its own snapshot stays and the session its client showed carries over.
fn take_earlier(core: &mut crate::Core, dir: &str) {
    let st = state_mut(core);
    st.set_aside = true;
    st.new_server = true;
    let path = snapshot_path(core, dir, "");
    match read_snap(&path) {
        None => {
            if read_file(&path).is_some() {
                archive(core, dir, &path, None);
            }
        }
        Some(snap) if snap.start == unix(core.start_time) => {
            let st = state_mut(core);
            st.new_server = false;
            if st.attached.is_none() && !snap.attached.is_empty() {
                st.attached = Some(snap.attached.clone());
            }
        }
        Some(snap)
            if snap.restoring != 0
                || snap.closed != 0
                || snap.attached.is_empty()
                || tried(core, dir) =>
        {
            archive(core, dir, &path, Some(&snap));
        }
        Some(_) => {
            let previous = snapshot_path(core, dir, "-previous");
            if read_file(&previous).is_some() {
                let old = read_snap(&previous);
                archive(core, dir, &previous, old.as_ref());
            }
            if std::fs::rename(&path, &previous).is_err() {
                seams::log_debug(&format!("session-set: can't set aside {}", path.display()));
            }
        }
    }
}

/// ss_write.
fn write(
    core: &mut crate::Core,
    dir: &str,
    sessions: &str,
    closed: i64,
    stopped: i64,
) -> std::io::Result<()> {
    if !state(core).set_aside {
        take_earlier(core, dir);
    }
    let path = snapshot_path(core, dir, "");
    let text = snapshot_text(core, sessions, closed, stopped);
    let r = write_file(&path, text.as_bytes());
    if let Err(e) = &r {
        seams::log_debug(&format!("session-set: can't write {}: {e}", path.display()));
    }
    r
}

fn arm(core: &mut crate::Core, kind: u8, after: std::time::Duration) {
    core.reactor
        .timer(Source::Timer { kind, n: 0 }.encode(), after);
}
fn disarm(core: &mut crate::Core, kind: u8) {
    core.reactor
        .cancel_timer(Source::Timer { kind, n: 0 }.encode());
}

/// One of S10's timers fired; S6's loop calls this for the kinds in [`timers`].
pub fn timer(core: &mut crate::Core, kind: u8, n: u32) {
    match kind {
        timers::FLUSH => flush(core),
        timers::PROGRAMS => programs(core),
        timers::STEP => job_step(core),
        timers::READY => ready_check(core),
        timers::OFFER => {
            state_mut(core).offer_pending = false;
            offer_try(core);
            restore_tell(core);
        }
        _ => {}
    }
}

fn schedule(core: &mut crate::Core, after: std::time::Duration) {
    state_mut(core).pending = true;
    arm(core, timers::FLUSH, after);
}

/// ss_flush: write the snapshot if anything in it has changed since the last one written. A
/// write that fails (a reader holding the file) is tried again a second later.
fn flush(core: &mut crate::Core) {
    let started = std::time::Instant::now();
    state_mut(core).pending = false;
    if state(core).stopped || seams::shutting_down() || core.sessions.is_empty() {
        return;
    }
    let Some(dir) = dir(core) else {
        return;
    };

    // The session the window shows; a closing window's is kept.
    let shown = core
        .clients
        .values()
        .map(|c| c.id)
        .find(|&c| seams::client_shows_session(core, c))
        .and_then(|c| core.client(c).and_then(|c| c.session))
        .and_then(|s| core.session(s).map(|s| s.name.clone()));
    if let Some(name) = shown {
        let st = state_mut(core);
        if st.attached.as_deref() != Some(&name) {
            st.attached = Some(name);
            st.written = false;
        }
    }

    let current = sessions_text(core);
    let st = state_mut(core);
    if st.last_sessions.as_deref() != Some(&current) {
        st.last_sessions = Some(current);
        st.written = false;
    }
    if st.written {
        return;
    }
    let sessions = st.last_sessions.clone().unwrap_or_default();
    if write(core, &dir, &sessions, 0, 0).is_err() {
        schedule(core, std::time::Duration::from_secs(1));
        return;
    }
    state_mut(core).written = true;
    seams::log_debug(&format!(
        "session-set: snapshot written in {} ms",
        started.elapsed().as_millis()
    ));
    if state(core).new_server {
        offer_soon(core);
    }
}

/// session_set_changed: something a snapshot holds may have changed: write one soon.
pub fn changed(core: &mut crate::Core) {
    let st = state(core);
    if st.stopped || st.pending || dir(core).is_none() {
        return;
    }
    schedule(core, std::time::Duration::ZERO);
}

/// session_set_output: a pane printed something; its program may have changed.
pub fn output(core: &mut crate::Core) {
    let st = state(core);
    if st.stopped || st.programs_pending || dir(core).is_none() {
        return;
    }
    state_mut(core).programs_pending = true;
    arm(core, timers::PROGRAMS, std::time::Duration::from_secs(1));
}

/// ss_programs: what every pane runs, in one look at the process table, and a snapshot written
/// if any pane's program changed. Runs a second after a pane prints, at most once a second, so
/// a snapshot itself never reads the process table.
fn programs(core: &mut crate::Core) {
    let started = std::time::Instant::now();
    state_mut(core).programs_pending = false;
    if state(core).stopped || dir(core).is_none() {
        return;
    }
    let panes: Vec<PaneId> = core
        .tabs
        .values()
        .flat_map(|w| w.panes.iter().copied())
        .collect();
    let names = seams::pane_commands(core, &panes);
    let mut changed_any = false;
    for (p, name) in panes.into_iter().zip(names) {
        let Some(name) = name.filter(|n| !n.is_empty()) else {
            continue;
        };
        let Some(wp) = core.panes.get_mut(&p) else {
            continue;
        };
        if wp.session_set_command.as_deref() == Some(&name) {
            continue;
        }
        wp.session_set_command = Some(name);
        changed_any = true;
    }
    seams::log_debug(&format!(
        "session-set: programs read in {} ms{}",
        started.elapsed().as_millis(),
        if changed_any { ", changed" } else { "" }
    ));
    if changed_any {
        changed(core);
    }
}

/// session_set_stop: the server was told to exit; its tabs are not being closed, and its
/// snapshot says so, for the offer to tell the next client.
pub fn stop(core: &mut crate::Core) {
    if !state(core).stopped && !seams::shutting_down() {
        if let (Some(dir), Some(sessions)) = (dir(core), state(core).last_sessions.clone()) {
            let _ = write(core, &dir, &sessions, 0, now());
        }
    }
    state_mut(core).stopped = true;
    job_end(core, false);
}

/// session_set_closed: the last session has gone: the server ends with it, so its snapshot is
/// marked closed and never offered for restore.
pub fn closed(core: &mut crate::Core) {
    if state(core).stopped || seams::shutting_down() {
        return;
    }
    let (Some(dir), Some(sessions)) = (dir(core), state(core).last_sessions.clone()) else {
        return;
    };
    let _ = write(core, &dir, &sessions, now(), 0);
    state_mut(core).stopped = true;
}

/// session_set_window_destroyed: a tab is being destroyed: put it on top of closed-windows.
pub fn tab_destroyed(core: &mut crate::Core, tab: TabId) {
    let Some(line) = core.tab(tab).and_then(|w| w.session_set_line.clone()) else {
        return;
    };
    if state(core).job.is_some() {
        return;
    }
    if !state(core).stopped && !seams::shutting_down() {
        if let Some(dir) = dir(core) {
            let path = closed_path(&dir);
            let old = read_file(&path)
                .map(|d| parse_closed(&d))
                .unwrap_or_default();
            if closed_write(&path, &closed_push(&old, now(), &line)).is_err() {
                seams::log_debug(&format!("session-set: can't write {}", path.display()));
            }
        }
    }
    if let Some(w) = core.tabs.get_mut(&tab) {
        w.session_set_line = None;
    }
}

// ---------------------------------------------------------------------------- the requests

fn target(t: l::target::Target) -> Option<l::Target> {
    Some(l::Target { target: Some(t) })
}

/// `=name`: a session by its exact name.
fn session_named(name: &str) -> Option<l::Target> {
    target(l::target::Target::SessionNamed(name.to_string()))
}

/// `=name:idx`: a tab in a session by its index.
fn tab_in(name: &str, idx: u32) -> Option<l::Target> {
    target(l::target::Target::TabIn(l::TabIn {
        session: Some(l::tab_in::Session::SessionName(name.to_string())),
        tab: Some(l::tab_in::Tab::Index(idx)),
    }))
}

/// What resumes an agent's session, by its saved ID: Claude's through the world's own
/// fzt-automate role, Codex's through codex past the fence (ss_resume_command, built in code
/// as reload-app does). None for no ID.
pub fn resume_program(id: &str) -> Option<l::Program> {
    if id.is_empty() {
        return None;
    }
    let argv = match id.strip_prefix("codex:") {
        Some(id) => {
            let codex = if cfg!(windows) { "codex.exe" } else { "codex" };
            vec![
                codex.to_string(),
                "--no-daemon".into(),
                "resume".into(),
                id.to_string(),
            ]
        }
        None => vec![
            ordos_platform::world_file().to_string_lossy().into_owned(),
            "fzt-automate".into(),
            "resume-claude".into(),
            id.to_string(),
        ],
    };
    Some(l::Program {
        argv,
        ..Default::default()
    })
}

/// ss_add_program: a pane's program, in `folder`: its agent resumed, else its start command
/// rerun (its words as the parser reads them; one word goes to the shell, as any one-argument
/// command does), else the shell. The bool says whether it is a rerun start command.
pub fn pane_program(folder: &str, id: &str, start: &str) -> (l::Program, bool) {
    if let Some(mut p) = resume_program(id) {
        p.working_directory = folder.to_string();
        return (p, false);
    }
    let argv = if start.is_empty() {
        Vec::new()
    } else {
        seams::split(start).unwrap_or_else(|_| vec![start.to_string()])
    };
    let rerun = !argv.is_empty();
    (
        l::Program {
            argv,
            working_directory: folder.to_string(),
            ..Default::default()
        },
        rerun,
    )
}

/// ss_add_marks and ss_add_effect: a tab's saved marks (name=value lines) and effect as the
/// new tab's options.
pub fn tab_options(marks: &str, effect: &str) -> std::collections::HashMap<String, String> {
    let mut o = std::collections::HashMap::new();
    for line in marks.split('\n').filter(|l| !l.is_empty()) {
        let (k, v) = line.split_once('=').unwrap_or((line, ""));
        o.insert(k.to_string(), v.to_string());
    }
    if !effect.is_empty() {
        o.insert(AMBIENCE_EFFECT_OPTION.to_string(), effect.to_string());
    }
    o
}

/// ss_marks_relaunch: do a tab's saved marks say remain-on-exit relaunch?
pub fn marks_relaunch(marks: &str) -> bool {
    marks.split('\n').any(|l| l == "remain-on-exit=relaunch")
}

/// ss_add_keep_failure: a tab's first pane keeps a rerun program's failure on screen, or the
/// tab would go with no word of why.
fn keep_failure(t: Option<l::Target>) -> R {
    R::OptionSet(l::OptionSet {
        scope: l::OptionScope::Pane as i32,
        target: t,
        name: "remain-on-exit".into(),
        value: Some(l::Value {
            value: Some(l::value::Value::Text("failed".into())),
        }),
        ..Default::default()
    })
}

fn kill(kind: l::KillKind, t: Option<l::Target>) -> R {
    R::Kill(l::Kill {
        kind: kind as i32,
        target: t,
        ..Default::default()
    })
}

/// A tab's panes after its first, its layout and name: the requests that finish a tab made at
/// `t`, from its fields `f` (a window line's or a closed-windows line's), panes at `panes_at`.
fn finish_tab(
    out: &mut Vec<R>,
    t: Option<l::Target>,
    f: &[String],
    panes_at: usize,
    layout: &str,
    name: &str,
    flags: i64,
) {
    let panes = (f.len() - panes_at) / PANE_FIELDS;
    for p in 1..panes {
        let at = panes_at + p * PANE_FIELDS;
        let (program, _) = pane_program(&f[at], &f[at + 1], &f[at + 3]);
        out.push(R::PaneSplit(l::PaneSplit {
            target: t.clone(),
            keep_shell_on_failure: true,
            program: Some(program),
            ..Default::default()
        }));
    }
    out.push(R::LayoutSelect(l::LayoutSelect {
        target: t.clone(),
        layout: Some(layout.to_string()),
        ..Default::default()
    }));
    if flags & AUTONAME == 0 {
        out.push(R::TabRename(l::TabRename {
            target: t,
            name: name.to_string(),
        }));
    }
}

/// ss_restore_session: the steps that build one saved session's tabs as session `name`, one
/// step a tab. Each tab has its own index, so nothing a client does between steps can change
/// where the next one goes. Then the tab shown before the current one (so `tab select -l` goes
/// back), the current one and the stand-in's end, each a step of its own, since an error ends
/// the rest of its step and either tab may have failed.
pub fn restore_session(steps: &mut Vec<Step>, snap: &Snap, from: &str, name: &str, base: u32) {
    let mut k = 0;
    let mut active = 0;
    let mut last = 0;
    let mut first = true;
    for w in snap.windows.iter().filter(|w| w[4] == from) {
        let mut requests = Vec::new();
        if first {
            // The session's folder and size, and a tab to stand in.
            requests.push(R::SessionNew(l::SessionNew {
                name: Some(name.to_string()),
                detached: true,
                width: Some(w[2].clone()),
                height: Some(w[3].clone()),
                program: Some(l::Program {
                    working_directory: w[5].clone(),
                    ..Default::default()
                }),
                ..Default::default()
            }));
            first = false;
        }
        k += 1;
        let place = strtoll(&w[1]);
        if place & CURRENT != 0 {
            active = k;
        } else if place & LAST != 0 {
            last = k;
        }
        let idx = base + k;
        let t = tab_in(name, idx);
        let panes = (w.len() - WINDOW_PANES) / PANE_FIELDS;
        let (program, rerun) =
            pane_program(&w[WINDOW_PANES], &w[WINDOW_PANES + 1], &w[WINDOW_PANES + 3]);
        requests.push(R::TabNew(l::TabNew {
            target: t.clone(),
            detached: true,
            keep_shell_on_failure: true,
            options: tab_options(&w[WINDOW_MARKS], &w[WINDOW_EFFECT]),
            program: Some(program),
            ..Default::default()
        }));
        if rerun && !marks_relaunch(&w[WINDOW_MARKS]) {
            requests.push(keep_failure(t.clone()));
        }
        let flags = strtoll(&w[7]);
        finish_tab(&mut requests, t, w, WINDOW_PANES, &w[9], &w[8], flags);
        steps.push(Step {
            requests,
            window: Some(StepWindow {
                session: name.to_string(),
                name: w[8].clone(),
                idx,
                panes: panes as u32,
            }),
            select: Some(Select {
                session: name.to_string(),
                idx: Some(idx),
                pane: strtoll(&w[10]).max(0) as u32,
                zoomed: flags & ZOOMED != 0,
            }),
        });
    }

    let plain = |requests: Vec<R>| Step {
        requests,
        window: None,
        select: None,
    };
    for k in [last, active] {
        if k != 0 {
            steps.push(plain(vec![R::TabSelect(l::TabSelect {
                target: tab_in(name, base + k),
                ..Default::default()
            })]));
        }
    }
    steps.push(plain(vec![kill(l::KillKind::KillTab, tab_in(name, base))]));
}

/// Does any saved server in snaps have a primary session (ss_set_has_primary)?
pub fn has_primary(snaps: &[Snap]) -> bool {
    snaps
        .iter()
        .any(|s| s.windows.iter().any(|w| w[4] == "primary"))
}

/// The sessions a snapshot saved, in the order of their tabs, primary first.
pub fn snap_sessions(snap: &Snap) -> Vec<String> {
    let mut from: Vec<String> = Vec::new();
    for w in &snap.windows {
        if from.contains(&w[4]) {
            continue;
        }
        if w[4] == "primary" {
            from.insert(0, w[4].clone());
        } else {
            from.push(w[4].clone());
        }
    }
    from
}

/// What a restore makes: its steps and the session to show.
pub struct Plan {
    pub steps: Vec<Step>,
    pub made: Vec<String>,
    pub show: Option<String>,
}

/// ss_restore: the steps that rebuild the saved servers in `snaps` beside this server's own
/// sessions, and show them on `client` if given. A session name already taken (`taken`)
/// gets "-2" and up; each snapshot's primary session is made first. `replace` is a session
/// (a lone shell) that goes once the set is made: it steps aside first as `aside` so the
/// set's sessions keep their names, and a replace named primary stays as that if the set has
/// no primary.
pub fn plan(
    snaps: &[Snap],
    taken: &dyn Fn(&str) -> bool,
    replace: Option<&str>,
    aside: &str,
    client: Option<&str>,
    base: u32,
) -> Plan {
    let keep_primary = replace == Some("primary") && !has_primary(snaps);
    let mut steps = Vec::new();
    if let Some(replace) = replace {
        steps.push(Step {
            requests: vec![R::SessionRename(l::SessionRename {
                name: aside.to_string(),
                target: session_named(replace),
            })],
            window: None,
            select: None,
        });
    }
    let mut made: Vec<String> = Vec::new();
    let mut show = None;
    for (i, snap) in snaps.iter().enumerate() {
        for from in snap_sessions(snap) {
            let mut name = from.clone();
            let mut j = 2;
            while (taken(&name) && Some(name.as_str()) != replace) || made.contains(&name) {
                name = format!("{from}-{j}");
                j += 1;
            }
            made.push(name.clone());
            if show.is_none() && i == 0 && from == snap.attached {
                show = Some(name.clone());
            }
            restore_session(&mut steps, snap, &from, &name, base);
        }
    }
    let shown = show.clone().or_else(|| made.first().cloned());
    if let (Some(c), Some(s)) = (client, &shown) {
        steps.push(Step {
            requests: vec![R::ClientSwitch(Box::new(l::ClientSwitch {
                client: target(l::target::Target::Client(l::ClientId {
                    name: c.to_string(),
                })),
                target: session_named(s),
                ..Default::default()
            }))],
            window: None,
            select: None,
        });
    }
    if replace.is_some() {
        let r = if keep_primary {
            R::SessionRename(l::SessionRename {
                name: "primary".into(),
                target: session_named(aside),
            })
        } else {
            kill(l::KillKind::KillSession, session_named(aside))
        };
        steps.push(Step {
            requests: vec![r],
            window: None,
            select: None,
        });
    }
    Plan { steps, made, show }
}

// ---------------------------------------------------------------------------- reopen

/// session_set_reopen: take the newest closed tab off closed-windows and return what rebuilds
/// it: in its session (made again if it has gone) at its place, with its splits, layout,
/// folders, name and active pane, and shown if `show`. The active pane is picked by the
/// handler "session-set-reopen-select" the actions end with.
pub fn reopen(core: &mut crate::Core, show: bool) -> Result<Vec<Action>, String> {
    let dir = dir(core).ok_or("@session-set-dir is not set")?;
    let path = closed_path(&dir);
    let data = read_file(&path)
        .map(|d| parse_closed(&d))
        .unwrap_or_default();
    if data.is_empty() {
        return Err("no closed window to reopen".into());
    }
    let (first, rest) = data.split_once('\n').unwrap_or((&data, ""));
    closed_write(&path, rest).map_err(|_| "can't update closed-windows".to_string())?;

    // closedAt session path position flags name layout active marks effect panes...
    let f = split(first);
    if !fields_ok(f.len(), CLOSED_MARKS, 3) {
        return Err("a closed-windows line is malformed".into());
    }
    let session = core
        .sessions
        .values()
        .find(|s| s.name == f[1])
        .map(|s| s.id);
    let base = options::get_number(core, Place::GlobalSession, "base-index") as u32;
    // Its place among the panes (the C added pane-base-index to make a target).
    let pane = strtoll(&f[7]).max(0) as u32;
    let actions = reopen_requests(
        &f,
        session.map(|s| core.sessions[&s].tabs.keys().copied().collect()),
        base,
        show,
    );
    state_mut(core).reopen_select = Some(Select {
        session: f[1].clone(),
        idx: None,
        pane,
        zoomed: strtoll(&f[4]) & ZOOMED != 0,
    });
    Ok(actions)
}

/// The requests that bring back a closed-windows line's tab: `indexes` are its session's tab
/// indexes, None if the session has gone.
pub fn reopen_requests(
    f: &[String],
    indexes: Option<Vec<u32>>,
    base: u32,
    show: bool,
) -> Vec<Action> {
    let name = &f[1];
    let position = strtoll(&f[3]).max(0) as usize;
    let flags = strtoll(&f[4]);
    let mut r = Vec::new();
    let mut placeholder = None;
    let mut first = None;
    let mut before = None;
    match &indexes {
        None => {
            r.push(R::SessionNew(l::SessionNew {
                name: Some(name.clone()),
                detached: true,
                program: Some(l::Program {
                    working_directory: f[2].clone(),
                    ..Default::default()
                }),
                ..Default::default()
            }));
            placeholder = Some(base);
        }
        Some(idxs) => {
            first = idxs.first().copied();
            if position >= 2 {
                before = idxs.get(position - 2).copied();
            }
        }
    }
    // The session's current tab, as `=name:` was.
    let current = session_named(name);
    let (t, after, before_flag) = if position <= 1 && first.is_some() {
        (tab_in(name, first.unwrap()), false, true)
    } else if let Some(b) = before {
        (tab_in(name, b), true, false)
    } else {
        (current.clone(), false, false)
    };
    let (program, rerun) =
        pane_program(&f[CLOSED_PANES], &f[CLOSED_PANES + 1], &f[CLOSED_PANES + 3]);
    r.push(R::TabNew(l::TabNew {
        target: t,
        after,
        before: before_flag,
        keep_shell_on_failure: true,
        options: tab_options(&f[CLOSED_MARKS], &f[CLOSED_EFFECT]),
        program: Some(program),
        ..Default::default()
    }));
    if rerun && !marks_relaunch(&f[CLOSED_MARKS]) {
        r.push(keep_failure(current.clone()));
    }
    finish_tab(&mut r, current, f, CLOSED_PANES, &f[6], &f[5], flags);
    let mut actions: Vec<Action> = r.into_iter().map(Action::Request).collect();
    actions.push(Action::Handler(REOPEN_SELECT));
    if let Some(p) = placeholder {
        actions.push(Action::Request(kill(l::KillKind::KillTab, tab_in(name, p))));
    }
    if show {
        actions.push(Action::Request(R::ClientSwitch(Box::new(
            l::ClientSwitch {
                target: session_named(name),
                ..Default::default()
            },
        ))));
    }
    actions
}

/// The handler a reopen's actions end with: its tab's active pane, by place, and its zoom.
pub const REOPEN_SELECT: &str = "session-set-reopen-select";

fn reopen_select(core: &mut crate::Core, item: &mut Item) -> CmdResult {
    if let Some(sel) = state_mut(core).reopen_select.take() {
        Queue::insert_after(core, item, select_actions(core, &sel));
    }
    CmdResult::Normal
}

/// `pane select` (and `pane resize -Z`) of the pane a [`Select`] names, by its number now.
fn select_actions(core: &crate::Core, sel: &Select) -> Vec<Action> {
    let Some(s) = core.sessions.values().find(|s| s.name == sel.session) else {
        return Vec::new();
    };
    let Some(tab) = (match sel.idx {
        Some(i) => s.winlink(i).map(|wl| wl.tab),
        None => s.current_tab(),
    }) else {
        return Vec::new();
    };
    let Some(&pane) = core.tab(tab).and_then(|w| w.panes.get(sel.pane as usize)) else {
        return Vec::new();
    };
    let t = target(l::target::Target::Pane(l::PaneId { id: pane.0 }));
    let mut a = vec![Action::Request(R::PaneSelect(l::PaneSelect {
        target: t.clone(),
        ..Default::default()
    }))];
    if sel.zoomed {
        a.push(Action::Request(R::PaneResize(l::PaneResize {
            zoom: true,
            target: t,
            ..Default::default()
        })));
    }
    a
}

// ---------------------------------------------------------------------------- the job

/// ss_lone_pane: the pane of a session that is one tab with one pane.
fn lone_pane(core: &crate::Core, s: SessionId) -> Option<PaneId> {
    let session = core.session(s)?;
    if session.tabs.len() != 1 {
        return None;
    }
    let tab = session.tabs.values().next()?.tab;
    let w = core.tab(tab)?;
    if w.panes.len() != 1 {
        return None;
    }
    Some(w.panes[0])
}

/// ss_lone_shell: is a session one tab with one pane running its shell?
fn lone_shell(core: &crate::Core, s: SessionId) -> bool {
    let Some(p) = lone_pane(core, s) else {
        return false;
    };
    let Some(shell) = core.pane(p).and_then(|wp| wp.shell.clone()) else {
        return false;
    };
    pane_command(core, p).is_some_and(|c| c.eq_ignore_ascii_case(&program_name(&shell)))
}

/// ss_job_show: the restore's progress on every attached client.
fn job_show(core: &mut crate::Core, status: &str, delay: i64) {
    let clients: Vec<ClientId> = core.clients.keys().copied().collect();
    for c in clients {
        if seams::client_shows_session(core, c) {
            seams::status_message(core, c, status, delay, true);
        }
    }
}

/// The aside name a restore with a replace uses.
fn aside_name() -> String {
    format!("restoring-{}", std::process::id())
}

/// ss_job_start: start a job that rebuilds `snaps` (read from `files`).
fn job_start(
    core: &mut crate::Core,
    snaps: Vec<Snap>,
    files: Vec<PathBuf>,
    replace: Option<SessionId>,
    client: Option<ClientId>,
    item: Option<(u64, Option<ClientId>)>,
    silent: bool,
) {
    let replace = replace.filter(|&s| lone_shell(core, s));
    let replace_name = replace
        .and_then(|s| core.session(s))
        .map(|s| s.name.clone());
    let client_name = client.and_then(|c| core.client(c)).map(|c| c.name.clone());
    let base = options::get_number(core, Place::GlobalSession, "base-index") as u32;
    let names: Vec<String> = core.sessions.values().map(|s| s.name.clone()).collect();
    let taken = |n: &str| names.iter().any(|x| x == n);
    let plan = plan(
        &snaps,
        &taken,
        replace_name.as_deref(),
        &aside_name(),
        client_name.as_deref(),
        base,
    );

    let mut job = Job {
        total: plan.steps.iter().filter(|s| s.window.is_some()).count() as u32,
        steps: plan.steps,
        snaps,
        item,
        fresh: if silent { replace_name.clone() } else { None },
        ..Default::default()
    };
    if let Some(d) = dir(core) {
        let previous = snapshot_path(core, &d, "-previous");
        job.previous = files.iter().any(|f| *f == previous);
    }
    job.files = files;
    if client.is_none() && replace_name.is_some() && !plan.made.is_empty() {
        let shown = plan.show.clone().unwrap_or_else(|| plan.made[0].clone());
        let st = state_mut(core);
        st.attached = Some(shown.clone());
        st.show = Some(shown);
    }
    let total = job.total;
    state_mut(core).job = Some(job);
    restore_tell(core);
    seams::add_message(core, &format!("session restore: restoring {total} windows"));

    // Marked now, so a crash from here leaves the previous set offered.
    state_mut(core).written = false;
    flush(core);
    arm(core, timers::STEP, std::time::Duration::ZERO);
}

/// ss_job_step: run the job's next step, or end it.
fn job_step(core: &mut crate::Core) {
    let Some(job) = state_mut(core).job.as_mut() else {
        return;
    };
    if job.next == job.steps.len() {
        job_end(core, true);
        return;
    }
    let step = job.steps[job.next].clone();
    job.next += 1;
    let mut items: Vec<Item> = step.requests.into_iter().map(Item::command).collect();
    if let Some(sel) = step.select {
        items.push(Item::callback(
            "session-set-select",
            Box::new(move |core, item| {
                let actions = select_actions(core, &sel);
                Queue::insert_after(core, item, actions);
                CmdResult::Normal
            }),
        ));
    }
    Queue::append_with(core, None, None, Origin::default(), items);
    Queue::append(
        core,
        None,
        Item::callback("session-set-stepped", Box::new(|core, _| job_stepped(core))),
    );
}

/// ss_step_made: is a step's tab there, with all its panes?
fn step_made(core: &crate::Core, w: &StepWindow) -> bool {
    core.sessions
        .values()
        .find(|s| s.name == w.session)
        .and_then(|s| s.winlink(w.idx))
        .and_then(|wl| core.tab(wl.tab))
        .is_some_and(|t| t.panes.len() as u32 == w.panes)
}

/// ss_job_stepped: a step's requests have run: count it, and let the server go round.
fn job_stepped(core: &mut crate::Core) -> CmdResult {
    let Some(job) = state(core).job.as_ref() else {
        return CmdResult::Normal;
    };
    if let Some(w) = job.steps[job.next - 1].window.clone() {
        let made = step_made(core, &w);
        let job = state_mut(core).job.as_mut().unwrap();
        job.done += 1;
        if !made {
            job.failed += 1;
            if job.failed != 1 {
                job.failures.push_str(", ");
            }
            job.failures
                .push_str(&format!("{}:{} ({})", w.session, w.idx, w.name));
        }
        let undo = job.fresh.is_some() && job.failed != 0;
        let status = status(core);
        job_show(core, &status, 0);
        if undo {
            job_undo(core);
            return CmdResult::Normal;
        }
    }
    arm(core, timers::STEP, std::time::Duration::ZERO);
    CmdResult::Normal
}

/// ss_job_undo: a restore with no offer lost a tab, so it stops: the fresh session comes
/// back, what was made goes, and the set stays for the offer.
fn job_undo(core: &mut crate::Core) {
    let st = state_mut(core);
    st.attached = None;
    st.show = None;
    let fresh = st
        .job
        .as_ref()
        .and_then(|j| j.fresh.clone())
        .unwrap_or_default();
    let aside = aside_name();
    let mut items: Vec<Item> = core
        .sessions
        .values()
        .filter(|s| s.name != aside)
        .map(|s| Item::command(kill(l::KillKind::KillSession, session_named(&s.name))))
        .collect();
    items.push(Item::command(R::SessionRename(l::SessionRename {
        name: fresh,
        target: session_named(&aside),
    })));
    Queue::append_with(core, None, None, Origin::default(), items);
    Queue::append(
        core,
        None,
        Item::callback(
            "session-set-undone",
            Box::new(|core, _| {
                job_end(core, true);
                CmdResult::Normal
            }),
        ),
    );
}

/// The job's result line: how many tabs came back, which failed, which programs are shells.
pub fn job_result(job: &Job) -> String {
    let mut result = if job.failed != 0 {
        format!(
            "restored {} of {} windows, failed: {}",
            job.total - job.failed,
            job.total,
            job.failures
        )
    } else {
        format!("restored {} of {} windows", job.total, job.total)
    };
    if !job.shells.is_empty() {
        result = format!("{result}, a shell in place of: {}", job.shells);
    }
    result
}

/// ss_job_end: the job is over. `done` means it ran to its end, so its snapshots go to the
/// archive; a job ended by the server shutting down leaves them to be offered again.
/// Everything waiting on it carries on.
fn job_end(core: &mut crate::Core, done: bool) {
    let Some(job) = state_mut(core).job.take() else {
        return;
    };
    disarm(core, timers::STEP);
    let undone = job.fresh.is_some() && job.failed != 0;
    let result = job_result(&job);
    let problem = job.failed != 0 || !job.shells.is_empty();
    if done {
        state_mut(core).job_last = Some(result.clone());
        seams::add_message(core, &format!("session restore: {result}"));
        if problem {
            seams::log_message("session restore had problems", &[("result", &result)]);
        }
        job_show(core, &result, -1);
        if let Some(d) = dir(core) {
            if !undone {
                for (file, snap) in job.files.iter().zip(&job.snaps) {
                    archive(core, &d, file, Some(snap));
                }
            }
        }
        if job.fresh.is_some() {
            seams::add_message(
                core,
                if undone {
                    "session-set: restore after a reboot failed"
                } else {
                    "session-set: restored after a reboot"
                },
            );
            offer_soon(core);
        } else if state(core).after_hold {
            offer_soon(core); // the restore the hold kept
        }
    }
    if let Some((id, item_client)) = job.item {
        let dead = item_client.is_some_and(|c| seams::client_dead(core, c));
        if done && problem && !dead {
            Queue::with_item(core, id, |item| item.error(&result));
        }
        Queue::continue_item(core, id);
    }
    for id in job.held {
        Queue::continue_item(core, id);
    }
    state_mut(core).written = false;
    changed(core);
    restore_tell(core);
}

/// session_set_start_failed: a pane's program couldn't start, so it is a shell (`tab new
/// -R`): the restore says so at its end, and a reopen now.
pub fn start_failed(core: &mut crate::Core, cause: &str) {
    if let Some(job) = state_mut(core).job.as_mut() {
        if job.next != 0 {
            if let Some(w) = &job.steps[job.next - 1].window {
                if !job.shells.is_empty() {
                    job.shells.push_str("; ");
                }
                job.shells
                    .push_str(&format!("{}:{} ({}), {cause}", w.session, w.idx, w.name));
                return;
            }
        }
    }
    let message = format!("tab reopen: a shell in place of: {cause}");
    seams::add_message(core, &message);
    seams::log_message("tab reopen started a shell", &[("cause", cause)]);
    job_show(core, &message, -1);
}

/// session_set_restore: rebuild saved servers (snapshot files, a relative path under
/// @session-set-dir) in this server, beside its own sessions, and show them on `client`. This
/// starts the restore and returns: `item` (its number and client), if given, waits until it
/// has ended.
pub fn restore(
    core: &mut crate::Core,
    paths: &[String],
    client: Option<ClientId>,
    item: Option<(u64, Option<ClientId>)>,
) -> Result<(), String> {
    let dir = dir(core).ok_or("@session-set-dir is not set")?;
    if state(core).job.is_some() {
        return Err(status(core));
    }
    let mut snaps = Vec::new();
    let mut files = Vec::new();
    for p in paths {
        let b = p.as_bytes();
        let file =
            if b.first().is_some_and(|c| *c == b'/' || *c == b'\\') || b.get(1) == Some(&b':') {
                PathBuf::from(p)
            } else {
                PathBuf::from(format!("{dir}/{p}"))
            };
        let snap = read_snap(&file)
            .ok_or_else(|| format!("{} is not a session-set snapshot", file.display()))?;
        snaps.push(snap);
        files.push(file);
    }
    job_start(core, snaps, files, None, client, item, false);
    Ok(())
}

/// session_set_restore_status: what the restore has done so far, or "" with none running
/// (#{server_restore}).
pub fn status(core: &crate::Core) -> String {
    let st = state(core);
    match &st.job {
        None if st.holding => "waiting for the NAS".into(),
        None if st.after_hold => "starting".into(),
        None => String::new(),
        Some(j) => format!("restoring {} of {} windows", j.done, j.total),
    }
}

/// session_set_restore_last: what the last restore this server ran did.
pub fn last(core: &crate::Core) -> Option<&str> {
    state(core).job_last.as_deref()
}

/// session_set_restoring: is a restore running?
pub fn restoring(core: &crate::Core) -> bool {
    state(core).job.is_some()
}

/// ss_restore_tell: signal [`RESTORED_CHANNEL`] while the restore has ended, and only then.
fn restore_tell(core: &mut crate::Core) {
    let st = state(core);
    if !st.started_seen {
        return;
    }
    let on = st.job.is_none() && !st.holding && !st.after_hold;
    seams::channel_latch(core, RESTORED_CHANNEL, on);
}

/// The session a `session new` or `tab new` names (`-s`, or `-t`'s session), for the hold.
fn request_session(core: &crate::Core, request: &R, client: ClientId) -> Option<Option<String>> {
    use l::target::Target as T;
    let from_target = |t: &Option<l::Target>| -> Option<String> {
        match t.as_ref()?.target.as_ref()? {
            T::SessionNamed(n) => Some(n.clone()),
            T::TabIn(ti) => match ti.session.as_ref()? {
                l::tab_in::Session::SessionName(n) => Some(n.clone()),
                l::tab_in::Session::SessionId(id) => {
                    core.session(SessionId(id.id)).map(|s| s.name.clone())
                }
            },
            T::Session(id) => core.session(SessionId(id.id)).map(|s| s.name.clone()),
            T::Spec(spec) => {
                let n = spec.strip_prefix('=').unwrap_or(spec);
                Some(n.split(':').next().unwrap_or(n).to_string())
            }
            _ => None,
        }
    };
    match request {
        R::SessionNew(r) => Some(r.name.clone()),
        R::TabNew(r) => Some(from_target(&r.target).or_else(|| {
            let s = core.client(client)?.session?;
            core.session(s).map(|s| s.name.clone())
        })),
        _ => None,
    }
}

/// session_set_hold: whether a client's command that makes a session or a tab (WAITS_RESTORE)
/// has to wait, so it can't take a name or a place the restore has still to make: only one
/// naming a session the restore is making does. Ok(true) waits; it carries on when the
/// restore ends. A client a hook's program runs (holding the global queue the restore runs
/// on) would wait for good: its command fails instead, with the reason (TMUX-262).
pub fn hold(core: &mut crate::Core, item: &Item, client: ClientId) -> Result<bool, String> {
    let Some(job) = state(core).job.as_ref() else {
        return Ok(false);
    };
    let named = item
        .request()
        .and_then(|r| request_session(core, r, client));
    let (hold, name) = match named {
        None => (true, None),
        Some(None) => (false, None),
        Some(Some(name)) => {
            let h = job
                .steps
                .iter()
                .any(|s| s.window.as_ref().is_some_and(|w| w.session == name));
            (h, Some(name))
        }
    };
    if hold && seams::holds_queue(core, Some(client)) {
        return Err(match name {
            Some(n) => format!("session {n} is being restored, and the restore is waiting for the hook that ran this"),
            None => "a restore is running, and it is waiting for the hook that ran this".into(),
        });
    }
    if !hold {
        return Ok(false);
    }
    state_mut(core).job.as_mut().unwrap().held.push(item.id);
    Ok(true)
}

// ---------------------------------------------------------------------------- the hold

/// ss_run_start: run what the server runs as it starts, after `item`, or last.
fn run_start(core: &mut crate::Core, start: Vec<Action>, item: Option<&Item>) {
    match item {
        Some(item) => Queue::insert_after(core, item, start),
        None => Queue::run_actions(core, None, Origin::default(), start),
    }
}

/// ss_release: end the hold: run what it held, and restore or offer the previous set.
fn release(core: &mut crate::Core, why: &str) {
    if !state(core).holding {
        return;
    }
    let after_hold = dir(core).is_some();
    let st = state_mut(core);
    st.holding = false;
    st.after_hold = after_hold;
    if let Some(r) = st.ready.take() {
        r.stop.store(true, Ordering::SeqCst);
    }
    let held_since = st.held_since;
    disarm(core, timers::READY);
    seams::log_debug(&format!("session-set: hold ended, {why}"));
    seams::add_message(
        core,
        &format!("session-set: {why} after {} s", now() - held_since),
    );
    if let Some(c) = state_mut(core).wait_client.take() {
        seams::clear_overlay(core, c);
    }
    let st = state_mut(core);
    st.wait_dismissed = None;
    if let Some(start) = st.held_start.take() {
        run_start(core, start, None);
    }
    offer_soon(core);
    restore_tell(core);
}

/// ss_ready_check: has the ready file read yet?
fn ready_check(core: &mut crate::Core) {
    if state(core)
        .ready
        .as_ref()
        .is_some_and(|r| r.found.load(Ordering::SeqCst))
    {
        release(core, "ready file read");
        return;
    }
    arm(core, timers::READY, std::time::Duration::from_millis(200));
}

/// session_set_started: run as the server starts, after programs.conf, with what it runs then
/// (`start`): run it, or hold it and the restore until @session-set-ready-file reads. An
/// upgraded server took over a running one: nothing to hold.
pub fn started(core: &mut crate::Core, item: &Item, start: Vec<Action>) -> CmdResult {
    let ready =
        own_option(core, Place::GlobalSession, "@session-set-ready-file").unwrap_or_default();
    state_mut(core).started_seen = true;
    if core.config_finished || ready.is_empty() {
        if !start.is_empty() {
            run_start(core, start, Some(item));
        }
        restore_tell(core);
        return CmdResult::Normal;
    }

    let st = state_mut(core);
    st.holding = true;
    st.held_since = now();
    if !start.is_empty() {
        st.held_start = Some(start);
    }
    st.ready_path = Some(ready.clone());
    seams::add_message(
        core,
        &format!("session-set: holding the restore and starts until {ready} reads"),
    );

    // A mapped drive that can't be reached can keep an open waiting for a long time, so a
    // thread of its own opens the file until it reads or the hold ends.
    let shared = Arc::new(Ready::default());
    let thread = shared.clone();
    let path = ready.clone();
    let spawned = std::thread::Builder::new()
        .name("session-set ready".into())
        .spawn(move || {
            while !thread.stop.load(Ordering::SeqCst) {
                if std::fs::File::open(&path).is_ok() {
                    thread.found.store(true, Ordering::SeqCst);
                    break;
                }
                std::thread::sleep(READY_EVERY);
            }
        });
    if spawned.is_err() {
        release(core, "ready file not watched");
        return CmdResult::Normal;
    }
    state_mut(core).ready = Some(shared);
    arm(core, timers::READY, std::time::Duration::ZERO);
    CmdResult::Normal
}

/// session_set_queue_started (objects.c): queue [`started`] on the global queue, after
/// programs.conf, with what the server runs as it starts.
pub fn queue_started(core: &mut crate::Core, start: Vec<Action>) {
    Queue::append(
        core,
        None,
        Item::callback(
            "session-set-started",
            Box::new(move |core, item| started(core, item, start.clone())),
        ),
    );
}

/// The handlers the wait's and the offer's menus run (S6 registers them at start).
pub const WAIT_RESTORE_NOW: &str = "session-set-restore-now";
pub const WAIT_KEEP: &str = "session-set-keep-waiting";
pub const OFFER_RESTORE: &str = "session-set-restore";
pub const OFFER_FRESH: &str = "session-set-start-fresh";

/// The session set's compiled handlers, for the registry.
pub fn handlers() -> Vec<crate::keys::handlers::Handler> {
    use crate::keys::handlers::Handler;
    let h = |name, note, run| Handler {
        name,
        note,
        tags: "",
        listed: false,
        run,
    };
    vec![
        h(REOPEN_SELECT, "a reopened tab's active pane", reopen_select),
        h(
            WAIT_RESTORE_NOW,
            "end the hold: restore now",
            wait_restore_now,
        ),
        h(WAIT_KEEP, "keep the hold", wait_keep),
        h(
            OFFER_RESTORE,
            "restore the previous session set",
            offer_restore,
        ),
        h(OFFER_FRESH, "archive the previous session set", offer_fresh),
    ]
}

/// ss_wait_choice's Enter: the hold ends.
fn wait_restore_now(core: &mut crate::Core, item: &mut Item) -> CmdResult {
    state_mut(core).wait_client = None;
    release(core, "released by Restore now");
    CmdResult::Normal
}

/// ss_wait_choice's Escape: the hold goes on, and this client isn't shown the wait again.
fn wait_keep(core: &mut crate::Core, item: &mut Item) -> CmdResult {
    state_mut(core).wait_client = None;
    if let Some(name) = item
        .client
        .and_then(|c| core.client(c))
        .map(|c| c.name.clone())
    {
        seams::add_message(
            core,
            &format!("session-set: waiting closed on {name}, still holding"),
        );
        state_mut(core).wait_dismissed = Some(name);
    }
    CmdResult::Normal
}

/// A menu of the session set's closed without a choice (idx UINT_MAX).
fn menu_closed(core: &mut crate::Core, client: ClientId) {
    let st = state_mut(core);
    if st.wait_client == Some(client) {
        st.wait_client = None;
    }
    if st.offer_client == Some(client) {
        st.offer_client = None;
        seams::log_debug("session-set: offer closed without a choice");
    }
}

/// ss_wait_menu: show the wait on a client.
fn wait_menu(core: &mut crate::Core, client: ClientId) {
    use crate::ui::menu::MenuEntry;
    let label = |s: &str| MenuEntry {
        label: s.to_string(),
        key: None,
        action: None,
    };
    let entries = vec![
        label("-The saved windows come back once it can be reached"),
        label(""),
        MenuEntry {
            label: "Restore now".into(),
            key: Some("Enter".into()),
            action: Some(Action::Handler(WAIT_RESTORE_NOW)),
        },
        MenuEntry {
            label: "Keep waiting".into(),
            key: Some("Escape".into()),
            action: Some(Action::Handler(WAIT_KEEP)),
        },
    ];
    if seams::show_menu(core, client, " Waiting for the NAS ", entries, menu_closed).is_err() {
        return;
    }
    let name = core
        .client(client)
        .map(|c| c.name.clone())
        .unwrap_or_default();
    seams::add_message(core, &format!("session-set: waiting shown on {name}"));
    state_mut(core).wait_client = Some(client);
}

// ---------------------------------------------------------------------------- the offer

/// ss_menu_text: text for a menu item, whose name is expanded as a format.
pub fn menu_text(text: &str) -> String {
    text.replace('#', "##")
}

/// How the server that saved a set ended, as the offer says it (struct ss_ended).
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct Ended {
    pub title: &'static str,
    pub logged: &'static str,
    pub line: Option<String>,
    pub report: Option<String>,
}

/// ss_ended: how the server that saved a set lost while the PC stayed up ended. The dead
/// server's report answers, ahead of the snapshot's stopped line, which a crash on the way
/// out leaves behind.
pub fn ended(
    how: seams::Ending,
    report: Option<String>,
    crash: Option<String>,
    stopped: i64,
) -> Ended {
    use seams::Ending as E;
    let mut e = Ended::default();
    if how != E::Unknown {
        e.report = Some(format!(
            "-Report: {}",
            menu_text(report.as_deref().unwrap_or(""))
        ));
    }
    match how {
        E::Crashed => {
            e.line = Some(format!(
                "-The tmux server crashed: {}",
                menu_text(crash.as_deref().unwrap_or(""))
            ));
            e.title = " Server crashed ";
            e.logged = "after a crash";
        }
        E::Killed => {
            e.line =
                Some("-The tmux server was killed from outside: it left no crash record".into());
            e.title = " Server killed ";
            e.logged = "after an outside kill";
        }
        E::Windows => {
            e.line = Some("-Windows ended the session, and the tmux server with it".into());
            e.title = " Ended with Windows ";
            e.logged = "after Windows ended the session";
        }
        E::SignedIn => {
            e.line = Some(if cfg!(windows) {
                "-The tmux server ended before this Windows sign-in, with no word from Windows"
                    .into()
            } else {
                "-The tmux server ended before this sign-in".into()
            });
            e.title = " Previous session set ";
            e.logged = "after an end before this sign-in";
        }
        E::Unknown if stopped != 0 => {
            e.line = Some("-The tmux server was told to exit".into());
            e.title = " Server shut down ";
            e.logged = "after being told to exit";
        }
        E::Unknown => {
            e.line = Some(
                "-The tmux server stopped while this PC was running, and nothing says why".into(),
            );
            e.title = " Previous session set ";
            e.logged = "after a stop with no report";
        }
    }
    e
}

/// The offer's lines (ss_offer_menu's items, before Restore and Start fresh): how the server
/// ended, when the set was saved (`when` as "%I:%M %p", `day` as today, yesterday or "%A %b
/// %d"), and its sessions with their tabs and Claude panes. "" is a separator.
pub fn offer_lines(snap: &Snap, ended: &Ended, when: &str, day: &str) -> Vec<String> {
    let mut lines = Vec::new();
    lines.extend(ended.line.clone());
    lines.extend(ended.report.clone());
    lines.push(format!(
        "-Last saved {} {day}",
        when.strip_prefix('0').unwrap_or(when)
    ));
    lines.push(String::new());
    let mut seen: Vec<&str> = Vec::new();
    for w in &snap.windows {
        if seen.contains(&w[4].as_str()) {
            continue;
        }
        seen.push(&w[4]);
        let mut windows = 0;
        let mut claude = 0;
        for x in snap.windows.iter().filter(|x| x[4] == w[4]) {
            windows += 1;
            claude += x
                .iter()
                .skip(WINDOW_PANES + 1)
                .step_by(PANE_FIELDS)
                .filter(|f| !f.is_empty())
                .count();
        }
        let name = menu_text(&w[4]);
        let s = if windows == 1 { "" } else { "s" };
        lines.push(if claude != 0 {
            format!("-{name:<20}{windows} window{s}, {claude} Claude")
        } else {
            format!("-{name:<20}{windows} window{s}")
        });
    }
    lines
}

/// ss_offer_menu: the offer's entries.
fn offer_menu(core: &crate::Core, snap: &Snap, ended: &Ended) -> Vec<crate::ui::menu::MenuEntry> {
    use crate::ui::menu::MenuEntry;
    let t = now();
    let (ny, nd) = seams::local_year_day(t);
    let (sy, sd) = seams::local_year_day(snap.seen);
    let when = seams::strftime_local("%I:%M %p", snap.seen);
    let day = if sy == ny && sd == nd {
        "today".to_string()
    } else if sy == ny && sd + 1 == nd {
        "yesterday".to_string()
    } else {
        seams::strftime_local("%A %b %d", snap.seen)
    };
    let mut entries: Vec<MenuEntry> = offer_lines(snap, ended, &when, &day)
        .into_iter()
        .map(|label| MenuEntry {
            label,
            key: None,
            action: None,
        })
        .collect();
    entries.push(MenuEntry {
        label: String::new(),
        key: None,
        action: None,
    });
    entries.push(MenuEntry {
        label: "Restore".into(),
        key: Some("Enter".into()),
        action: Some(Action::Handler(OFFER_RESTORE)),
    });
    entries.push(MenuEntry {
        label: "Start fresh".into(),
        key: Some("Escape".into()),
        action: Some(Action::Handler(OFFER_FRESH)),
    });
    entries
}

/// ss_offer_choice's Enter: restore the previous set in place of the client's session, or say
/// how far the running restore is.
fn offer_restore(core: &mut crate::Core, item: &mut Item) -> CmdResult {
    offer_choice(core, item, true)
}

/// ss_offer_choice's Escape: archive the previous set.
fn offer_fresh(core: &mut crate::Core, item: &mut Item) -> CmdResult {
    offer_choice(core, item, false)
}

fn offer_choice(core: &mut crate::Core, item: &mut Item, restore: bool) -> CmdResult {
    state_mut(core).offer_client = None;
    let Some(client) = item.client else {
        return CmdResult::Normal;
    };
    let Some(dir) = dir(core) else {
        return CmdResult::Normal;
    };
    let previous = snapshot_path(core, &dir, "-previous");
    let Some(snap) = read_snap(&previous) else {
        return CmdResult::Normal;
    };
    let session = core.client(client).and_then(|c| c.session);
    if restore && state(core).job.is_some() {
        let s = status(core);
        seams::status_message(core, client, &s, -1, true);
    } else if restore && session.is_some() {
        job_start(
            core,
            vec![snap],
            vec![previous],
            session,
            Some(client),
            None,
            false,
        );
    } else {
        archive(core, &dir, &previous, Some(&snap));
    }
    CmdResult::Normal
}

/// ss_signed_in: when this sign-in began (@session-set-signin stands in for it in tests).
fn signed_in(core: &crate::Core) -> i64 {
    match own_option(core, Place::GlobalSession, "@session-set-signin") {
        Some(s) => strtoll(&s),
        None => seams::ending_signed_in(core),
    }
}

/// ss_fresh_session: a new server's only session, if nothing is running in its shell now.
fn fresh_session(core: &crate::Core) -> Option<SessionId> {
    if core.sessions.len() != 1 {
        return None;
    }
    let s = *core.sessions.keys().next()?;
    if !lone_shell(core, s) {
        return None;
    }
    let p = lone_pane(core, s)?;
    let wp = core.pane(p)?;
    if !wp.words.is_empty() {
        return None;
    }
    let shell = program_name(wp.shell.as_deref()?);
    let command = seams::pane_commands(core, &[p]).pop().flatten()?;
    command.eq_ignore_ascii_case(&shell).then_some(s)
}

/// ss_restore_silent: rebuild the previous set in place of a new server's session, unasked,
/// the marker down first so a restore that fails or kills the server is offered next time.
fn restore_silent(
    core: &mut crate::Core,
    dir: &str,
    snap: Snap,
    s: SessionId,
    client: Option<ClientId>,
) -> Result<(), Snap> {
    if write_file(&tried_path(core, dir), b"1\n").is_err() {
        return Err(snap);
    }
    let previous = snapshot_path(core, dir, "-previous");
    job_start(
        core,
        vec![snap],
        vec![previous],
        Some(s),
        client,
        None,
        true,
    );
    Ok(())
}

/// The first client that can show the offer or the wait.
fn offer_target(core: &crate::Core) -> Option<ClientId> {
    core.clients
        .keys()
        .copied()
        .find(|&c| seams::client_can_show(core, c))
}

/// ss_offer_try: rebuild the previous set after a reboot, or offer it on the first client
/// that can show it; while the hold lasts, show the wait instead.
fn offer_try(core: &mut crate::Core) {
    let st = state(core);
    if st.stopped || st.offer_client.is_some() || st.wait_client.is_some() || st.job.is_some() {
        return;
    }
    if st.holding {
        let dismissed = st.wait_dismissed.clone();
        let c = core.clients.keys().copied().find(|&c| {
            seams::client_can_show(core, c)
                && dismissed.as_deref() != core.client(c).map(|c| c.name.as_str())
        });
        if let Some(c) = c {
            wait_menu(core, c);
        }
        return;
    }
    let Some(dir) = dir(core) else {
        state_mut(core).after_hold = false;
        return;
    };
    if core.sessions.is_empty() {
        return;
    }
    if !state(core).set_aside {
        take_earlier(core, &dir);
    }
    let st = state_mut(core);
    let new_server = std::mem::take(&mut st.new_server) && !st.upgraded;
    st.after_hold = false;

    // The session to show is kept until a client can be put on it: the pass after a restore
    // with no client (job_end's offer_soon) would otherwise lose it.
    let c = offer_target(core);
    if let Some((c, show)) = c.and_then(|c| Some((c, state_mut(core).show.take()?))) {
        if let Some(s) = core
            .sessions
            .values()
            .find(|s| s.name == show)
            .map(|s| s.id)
        {
            if core.client(c).and_then(|c| c.session) != Some(s) {
                seams::set_client_session(core, c, s);
            }
        }
    }

    // A server that took over a running one offers nothing new: only the offer the old one
    // was showing, on the same client.
    let c = if state(core).upgraded {
        let Some(name) = state(core).offer_carried.clone() else {
            return;
        };
        match core
            .clients
            .values()
            .find(|cl| cl.name == name)
            .map(|cl| cl.id)
        {
            None => {
                state_mut(core).offer_carried = None;
                return;
            }
            Some(c) if !seams::client_can_show(core, c) => return,
            Some(c) => Some(c),
        }
    } else {
        c
    };

    let Some(snap) = read_snap(&snapshot_path(core, &dir, "-previous")) else {
        state_mut(core).offer_carried = None;
        return;
    };
    let lost = snap.seen >= signed_in(core);
    let snap = if new_server && !lost && !snap.windows.is_empty() && !tried(core, &dir) {
        match fresh_session(core) {
            Some(s) => match restore_silent(core, &dir, snap, s, c) {
                Ok(()) => return,
                Err(snap) => snap,
            },
            None => snap,
        }
    } else {
        snap
    };
    let Some(c) = c else {
        return;
    };

    let ended = if lost {
        let (how, report, crash) = seams::ending_ended(core, snap.pid, snap.seen);
        ended(how, report, crash, snap.stopped)
    } else {
        Ended {
            title: " Previous session set ",
            logged: "as the previous set",
            ..Default::default()
        }
    };
    let entries = offer_menu(core, &snap, &ended);
    let name = core.client(c).map(|c| c.name.clone()).unwrap_or_default();
    if seams::show_menu(core, c, ended.title, entries, menu_closed).is_err() {
        seams::log_debug(&format!("session-set: {name} too small for the offer"));
        return;
    }
    seams::log_debug(&format!("session-set: offered on {name}"));
    let carried = state_mut(core).offer_carried.take().is_some();
    seams::add_message(
        core,
        &format!(
            "session-set: offered {}{}",
            ended.logged,
            if carried {
                ", carried over the hand-over"
            } else {
                ""
            }
        ),
    );
    state_mut(core).offer_client = Some(c);
}

/// The client showing the offer, if one is: the hand-over carries it rather than wait on it.
pub fn offer_shown_on(core: &crate::Core, client: ClientId) -> bool {
    state(core).offer_client == Some(client)
}

/// The name of the client showing the offer, for the hand-over to carry.
pub fn offer_carry(core: &crate::Core) -> Option<String> {
    let c = state(core).offer_client?;
    core.client(c).map(|c| c.name.clone())
}

/// This server took over a running one; `offer` names the client the old one was showing
/// the offer on, shown it again once the hand-over is done ([`moved`]).
pub fn upgraded(core: &mut crate::Core, offer: Option<String>) {
    let st = state_mut(core);
    st.upgraded = true;
    st.offer_carried = offer.filter(|n| !n.is_empty());
}

/// The hand-over is done: the offer the old build was showing, shown again.
pub fn moved(core: &mut crate::Core) {
    if state(core).offer_carried.is_some() {
        offer_soon(core);
    }
}

/// session_set_offer_soon: a client attached or was resized: offer the previous set if there
/// is one.
pub fn offer_soon(core: &mut crate::Core) {
    let st = state(core);
    if st.stopped
        || st.offer_client.is_some()
        || st.wait_client.is_some()
        || (dir(core).is_none() && !st.holding)
    {
        return;
    }
    if !st.offer_pending {
        state_mut(core).offer_pending = true;
        arm(core, timers::OFFER, std::time::Duration::ZERO);
    }
}

#[cfg(test)]
mod tests;
