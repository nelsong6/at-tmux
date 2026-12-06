//! The conductor of the move of the sessions process to another build (conductor.c;
//! interfaces.md 4.2 to 4.7). Each piece registers its part, which writes and reads its own
//! state; the conductor only holds the order, waits for a quiet moment, spawns the new build,
//! frames the parts into one stream and hands it over. The rule it keeps: the old build
//! carries on if anything fails before the new one says it holds everything, and exits only
//! after that.
//!
//! The stream (version 6): "ordos-move", 6, the client protocol version, the number of parts,
//! then each part's name, version and bytes, in the save order. A stream from tmux's
//! upgrade-server ("tmux-upgrade", version 5) is read only for the cutover's bridge: its bytes
//! are the sessions part's, read at [`handover::OLD_STREAM`] plus its version.

use crate::host::Host;
use ordos_platform::handover as os;
use ordos_sessions::restore::handover::{self, HandoverPart, Reader, Writer};
use ordos_sessions::Core;

pub const MAGIC: &str = "ordos-move";
pub const STREAM: u32 = 6;
pub const OLD_MAGIC: &str = "tmux-upgrade";
pub const OLD_STREAM: u32 = 5;

/// The phases, and the order each asks the parts in (interfaces.md 4.3).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Phase {
    /// Old: what would be lost now.
    Busy,
    /// Old: before the new build starts.
    Prepare,
    /// Old: stop taking input.
    Quiesce,
    /// Old: write each part; resume runs in reverse.
    Save,
    /// Old: the move failed, tell whoever waits.
    Failed,
    /// New: read each part.
    Restore,
    /// New: hold what must outlive the old build.
    Adopt,
    /// New: the old build has gone.
    Start,
    /// New: everything is up.
    Moved,
}

impl Phase {
    pub const ALL: [Phase; 9] = [
        Phase::Busy,
        Phase::Prepare,
        Phase::Quiesce,
        Phase::Save,
        Phase::Failed,
        Phase::Restore,
        Phase::Adopt,
        Phase::Start,
        Phase::Moved,
    ];

    /// move_phase_names.
    pub fn name(self) -> &'static str {
        match self {
            Phase::Busy => "busy",
            Phase::Prepare => "prepare",
            Phase::Quiesce => "quiesce",
            Phase::Save => "save",
            Phase::Failed => "failed",
            Phase::Restore => "restore",
            Phase::Adopt => "adopt",
            Phase::Start => "start",
            Phase::Moved => "moved",
        }
    }

    /// move_order: the parts this phase asks, in order.
    pub fn order(self) -> &'static [&'static str] {
        match self {
            Phase::Busy => &["platform", "sessions", "requests"],
            Phase::Prepare => &["sessions"],
            Phase::Quiesce => &["sessions"],
            Phase::Save => &["platform", "sessions", "requests", "window", "roles", "move"],
            Phase::Failed => &["requests", "roles", "move"],
            Phase::Restore => &["platform", "sessions", "requests", "window", "roles", "move"],
            Phase::Adopt => &["platform", "roles", "sessions"],
            Phase::Start => &["sessions"],
            Phase::Moved => &["roles", "sessions", "requests", "move"],
        }
    }

    /// move_listed.
    pub fn lists(self, name: &str) -> bool {
        self.order().contains(&name)
    }
}

/// Runs f with the registered parts taken out of the core, so each part gets the whole core;
/// a part registered meanwhile goes after them.
fn with_parts<R>(
    core: &mut Core,
    f: impl FnOnce(&mut Core, &mut Vec<Box<dyn HandoverPart>>) -> R,
) -> R {
    let mut parts = std::mem::take(&mut core.registry.parts);
    let r = f(core, &mut parts);
    parts.append(&mut core.registry.parts);
    core.registry.parts = parts;
    r
}

/// The parts a phase asks, in its order, as indexes into `parts` (move_parts; one not
/// registered is left out).
fn ordered(parts: &[Box<dyn HandoverPart>], phase: Phase) -> Vec<usize> {
    phase
        .order()
        .iter()
        .filter_map(|name| parts.iter().position(|p| p.name() == *name))
        .collect()
}

/// Every registered part has a place in the save order, and every part the order names is
/// registered (move_check_order): a part the table leaves out would be dropped from the move
/// without a word, and one never registered would leave its state behind, so the move is
/// refused instead.
pub fn check_order(core: &Core) -> Result<(), String> {
    let parts = &core.registry.parts;
    for name in Phase::Save.order() {
        if !parts.iter().any(|p| p.name() == *name) {
            return Err(format!(
                "the move's order names {name}, which no piece registered"
            ));
        }
    }
    for part in parts {
        if !Phase::Save.lists(part.name()) {
            return Err(format!(
                "hand-over part {} has no place in the move's order",
                part.name()
            ));
        }
    }
    Ok(())
}

/// The first part's reason not to move now, in the busy order (move_busy).
pub fn busy(core: &Core) -> Option<String> {
    let parts = &core.registry.parts;
    ordered(parts, Phase::Busy)
        .into_iter()
        .find_map(|i| parts[i].busy(core))
}

/// The prepare or quiesce phase (move_prepare): the first failure stops it.
pub fn prepare(core: &mut Core, phase: Phase) -> Result<(), String> {
    with_parts(core, |core, parts| {
        for i in ordered(parts, phase) {
            match phase {
                Phase::Prepare => parts[i].prepare(core)?,
                _ => parts[i].quiesce(core)?,
            }
        }
        Ok(())
    })
}

/// The move failed: each part carries on as before, the last saved first (move_resume).
pub fn resume(core: &mut Core) {
    with_parts(core, |core, parts| {
        for i in ordered(parts, Phase::Save).into_iter().rev() {
            parts[i].resume(core);
        }
    })
}

/// Tells the parts that wait on the move that it failed (move_failed).
pub fn failed(core: &mut Core, cause: &str) {
    with_parts(core, |core, parts| {
        for i in ordered(parts, Phase::Failed) {
            parts[i].failed(core, cause);
        }
    })
}

/// Writes the stream: the frame, then each part's own bytes (move_save).
pub fn save(host: &mut dyn Host, w: &mut Writer) -> Result<(), String> {
    let protocol = host.protocol_version();
    let mut sizes = Vec::new();
    let result = with_parts(host.core(), |core, parts| {
        let order = ordered(parts, Phase::Save);
        w.str(Some(MAGIC));
        w.u32(STREAM);
        w.u32(protocol);
        w.u32(order.len() as u32);
        for i in order {
            let mut pw = Writer::new();
            parts[i].save(core, &mut pw)?;
            w.str(Some(parts[i].name()));
            w.u32(parts[i].version());
            w.data(&pw.bytes);
            sizes.push((parts[i].name(), parts[i].version(), pw.bytes.len()));
        }
        Ok(())
    });
    for (name, version, size) in sizes {
        host.log_debug(&format!("upgrade: part {name} version {version} is {size} bytes"));
    }
    result
}

/// One part as the stream holds it (struct move_got).
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Got<'a> {
    pub name: String,
    pub version: u32,
    pub data: &'a [u8],
}

/// The parts a version 6 stream holds after its frame, as they are (move_restore_parts'
/// first half).
pub fn read_parts<'a>(r: &mut Reader<'a>) -> Result<Vec<Got<'a>>, String> {
    const CANT: &str = "can't read the parts";
    let count = r.u32().map_err(|_| CANT.to_string())?;
    if count as usize > r.left() {
        return Err(CANT.into());
    }
    let mut got = Vec::new();
    for _ in 0..count {
        let name = r.str().map_err(|_| CANT.to_string())?;
        let version = r.u32().map_err(|_| CANT.to_string())?;
        let data = r.data_ref().map_err(|_| CANT.to_string())?;
        let Some(name) = name else {
            return Err(CANT.into());
        };
        got.push(Got { name, version, data });
    }
    Ok(got)
}

/// A stream's frame: which kind and version, the clients' protocol, and the reader at its
/// body (move_restore's checks, before the parts).
pub struct Frame<'a> {
    /// A tmux upgrade-server stream (version 5), read only by the cutover's bridge.
    pub old: bool,
    pub version: u32,
    pub protocol: u32,
    pub body: Reader<'a>,
}

pub fn read_frame(data: &[u8]) -> Result<Frame<'_>, String> {
    let mut r = Reader::new(data);
    let magic = r.str().ok().flatten();
    let version = r.u32().unwrap_or(0);
    let old = match magic.as_deref() {
        Some(MAGIC) if version != STREAM => {
            return Err(format!("state version {version} is not {STREAM}"))
        }
        Some(MAGIC) => false,
        Some(OLD_MAGIC) if version != OLD_STREAM => {
            return Err(format!("state version {version} is not {OLD_STREAM}"))
        }
        Some(OLD_MAGIC) => true,
        _ => return Err("not a move's state".into()),
    };
    let protocol = r.u32().unwrap_or(0);
    Ok(Frame { old, version, protocol, body: r })
}

/// Reads a version 6 stream's parts and restores each in the restore order
/// (move_restore_parts). Every part in the stream must be one this build has a piece for, at
/// a version it reads; a part this build has and the stream lacks is restored from nothing
/// only if it says it may be.
pub fn restore_parts(host: &mut dyn Host, r: &mut Reader<'_>) -> Result<(), String> {
    let got = read_parts(r)?;
    {
        let parts = &host.core().registry.parts;
        for g in &got {
            let Some(part) = parts.iter().find(|p| p.name() == g.name) else {
                return Err(format!(
                    "the old build handed over {}, which this build has no piece for",
                    g.name
                ));
            };
            if g.version < part.oldest() || g.version > part.version() {
                return Err(format!(
                    "{} is version {}, this build reads {} to {}",
                    g.name,
                    g.version,
                    part.oldest(),
                    part.version()
                ));
            }
        }
    }
    let mut log = Vec::new();
    let result = with_parts(host.core(), |core, parts| {
        for i in ordered(parts, Phase::Restore) {
            let name = parts[i].name();
            let Some(g) = got.iter().find(|g| g.name == name) else {
                if parts[i].may_start_empty() {
                    log.push(format!("upgrade: no {name} part, starting it empty"));
                    continue;
                }
                return Err(format!("the old build handed over no {name}"));
            };
            let mut pr = Reader::new(g.data);
            parts[i]
                .restore(core, &mut pr, g.version)
                .map_err(|e| if e.is_empty() { format!("can't restore {name}") } else { e })?;
            log.push(format!("upgrade: restored {name} version {}", g.version));
        }
        Ok(())
    });
    for line in log {
        host.log_debug(&line);
    }
    result
}

/// The cutover's bridge (move_restore_old): a stream tmux's upgrade-server wrote. Its whole
/// body is the sessions part's; every other part restores at the same version from where the
/// old build kept its state, with nothing to read here.
pub fn restore_old(core: &mut Core, r: &mut Reader<'_>, stream: u32) -> Result<(), String> {
    let version = handover::OLD_STREAM | stream;
    with_parts(core, |core, parts| {
        for i in ordered(parts, Phase::Restore) {
            if parts[i].name() == "sessions" {
                parts[i].restore(core, r, version)?;
            } else {
                parts[i].restore(core, &mut Reader::new(&[]), version)?;
            }
        }
        Ok(())
    })
}

/// Reads a whole stream and takes over what it holds, through adopt (move_restore up to its
/// answer): the frame, the clients' protocol, the parts, then each part's hold on what must
/// outlive the old build.
pub fn take_over(host: &mut dyn Host, data: &[u8]) -> Result<(), String> {
    check_order(host.core())?;
    let Frame { old, version, protocol, mut body } = read_frame(data)?;
    // Clients keep talking as they did, so they must be understood.
    let ours = host.protocol_version();
    if protocol != ours {
        return Err(format!("clients use protocol {protocol}, not {ours}"));
    }
    if old {
        host.log_debug(&format!("upgrade: reading tmux's stream version {version}"));
        restore_old(host.core(), &mut body, version)?;
    } else {
        restore_parts(host, &mut body)?;
    }
    with_parts(host.core(), |core, parts| {
        for i in ordered(parts, Phase::Adopt) {
            parts[i].adopt(core)?;
        }
        Ok(())
    })
}

/// The new build's last steps, once the old build has been told it holds everything
/// (move_restore after its answer): the parts start, then are told everything is up.
pub fn started(core: &mut Core) {
    with_parts(core, |core, parts| {
        for i in ordered(parts, Phase::Start) {
            parts[i].start(core);
        }
        for i in ordered(parts, Phase::Moved) {
            parts[i].moved(core);
        }
    })
}

/// The steps in the world's log (move_step): a hand-over that doesn't finish says which step
/// it is on and what it waits for, the old build and the new one alike (TMUX-292).
pub const HANDS: &str = "upgrade-server hands over";
/// How long a new build that refused waits for the old one to end it.
pub const REFUSED_WAIT: std::time::Duration = std::time::Duration::from_secs(5);
pub const TAKES: &str = "upgrade-server takes over";

pub fn step(host: &mut dyn Host, side: &str, what: &str, pid: Option<u32>) {
    let pid = pid.map(|p| p.to_string());
    let mut fields = vec![("step", Some(what))];
    if let Some(p) = pid.as_deref() {
        fields.push(("new_pid", Some(p)));
    }
    host.log_event(side, &fields);
}

/// The old build's side: a move asked for, waiting for a quiet moment, or failed.
#[derive(Debug, Default)]
pub struct Conductor {
    /// The new build's file, while a move is asked for.
    exe: Option<String>,
    /// "", "waiting[: reason]" or "failed: reason".
    status: Option<String>,
    /// Asked for, but the server was busy: tried again after each pass of the loop.
    waiting: bool,
    /// The reasons this wait has logged.
    logged: Vec<String>,
    /// The listener takes no clients: nothing else holds the move, and it waits for the
    /// clients already taken to reach the loop (quiet).
    paused: bool,
}

impl Conductor {
    /// server_upgrade_status.
    pub fn status(&self) -> &str {
        self.status.as_deref().unwrap_or("")
    }

    /// Whether a move is asked for and not yet run.
    pub fn asked(&self) -> Option<&str> {
        self.exe.as_deref()
    }

    fn set_status(&mut self, host: &mut dyn Host, status: String) {
        host.log_debug(&format!("upgrade: {status}"));
        self.status = Some(status);
    }

    /// A wait is over (or starts): its reasons may be logged again (move_forget_logged).
    fn forget_logged(&mut self) {
        self.logged.clear();
    }

    /// Waiting for reason, said once each time it changes in the status, and once per wait in
    /// the world's log with since when (move_set_waiting).
    fn set_waiting(&mut self, host: &mut dyn Host, reason: String) {
        let status = format!("waiting: {reason}");
        if self.status.as_deref() != Some(&status) {
            self.set_status(host, status);
        }
        if !self.logged.contains(&reason) {
            let when = host.clock(std::time::SystemTime::now());
            host.log_event(
                "upgrade-server waits",
                &[("for", Some(&reason)), ("since", Some(&when))],
            );
            self.logged.push(reason);
        }
    }

    /// Asks for the server to move to another build once it is quiet
    /// (server_upgrade_request): tried once the command asking has finished, then after each
    /// pass of the loop while the server is busy.
    pub fn request(&mut self, host: &mut dyn Host, exe: &str) -> Result<(), String> {
        check_file(exe)?;
        self.exe = Some(exe.to_string());
        self.forget_logged();
        self.set_status(host, "waiting".into());
        host.move_soon();
        Ok(())
    }

    /// The move itself, run from the loop (move_timer_callback). Returns only if it didn't
    /// happen: a busy server waits, a failed move carries on.
    pub fn run_now(&mut self, host: &mut dyn Host) {
        let Some(exe) = self.exe.clone() else { return };
        if let Some(reason) = self.quiet(host) {
            self.set_waiting(host, reason);
            self.waiting = true;
            return;
        }
        self.waiting = false;
        // The listener is the parts' from here: exported with the rest, or resumed with them.
        self.paused = false;
        if let Err(cause) = run(host, &exe) {
            host.log_event(
                "upgrade-server failed",
                &[("why", Some(&cause)), ("after", Some("this build carries on"))],
            );
            self.set_status(host, format!("failed: {cause}"));
            host.message(&format!("upgrade to {exe} failed: {cause}"));
            failed(host.core(), &cause);
        }
        self.exe = None;
    }

    /// What holds the move now (move_busy), the listener paused once nothing else does. The
    /// hand-over runs on the loop's thread, so a client the listener takes meanwhile (its
    /// accept runs on a thread of its own, where the C accepted in its loop) waits in the
    /// loop's queue in no part's hands, and is lost when this build ends (ordos/ordos#18's
    /// wait-move, reset). Paused, it takes none, and the move waits for the clients it took
    /// to reach the loop: those that connect meanwhile wait in the socket's queue, which the
    /// new build takes over. It takes clients again while anything else holds the move, which
    /// may be long.
    fn quiet(&mut self, host: &mut dyn Host) -> Option<String> {
        if let Some(reason) = busy(host.core()) {
            if self.paused {
                self.paused = false;
                if let Some(l) = host.core().server.listener.as_mut() {
                    l.resume();
                }
            }
            return Some(reason);
        }
        if !self.paused {
            if let Some(l) = host.core().server.listener.as_mut() {
                l.pause();
                self.paused = true;
            }
        }
        // Only the clients already taken can hold it now ("a client is connecting").
        busy(host.core())
    }

    /// After each pass of the server's loop: a move waiting for a quiet moment runs if this
    /// is one (move_on_loop_done).
    pub fn loop_pass(&mut self, host: &mut dyn Host) {
        if !self.waiting || self.exe.is_none() {
            return;
        }
        if let Some(reason) = self.quiet(host) {
            self.set_waiting(host, reason);
            return;
        }
        self.waiting = false;
        if let Some(reason) = self.status.as_deref().and_then(|s| s.strip_prefix("waiting: ")) {
            let reason = reason.to_string();
            host.log_event("upgrade-server goes on", &[("after", Some(&reason))]);
        }
        self.forget_logged();
        host.move_soon();
    }
}

/// A new build's file that can't be started: "no such file".
pub fn check_file(exe: &str) -> Result<(), String> {
    if runnable(exe) {
        Ok(())
    } else {
        Err(format!("no such file: {exe}"))
    }
}

/// Whether exe can be started: a file that isn't a folder on Windows; an absolute path this
/// user may run elsewhere.
fn runnable(exe: &str) -> bool {
    #[cfg(windows)]
    {
        std::fs::metadata(exe).is_ok_and(|m| !m.is_dir())
    }
    #[cfg(unix)]
    {
        use std::os::unix::fs::PermissionsExt;
        exe.starts_with('/')
            && std::fs::metadata(exe).is_ok_and(|m| !m.is_dir() && m.permissions().mode() & 0o111 != 0)
    }
}

/// The hand-over (move_run): prepare, start the new build, quiesce and save (the parts copy
/// handles into its process), send the stream from a thread, and end once the new build
/// holds everything. Returns why not, the parts resumed.
#[cfg(windows)]
pub fn run(host: &mut dyn Host, exe: &str) -> Result<(), String> {
    check_order(host.core())?;
    prepare(host.core(), Phase::Prepare)?;
    let (level, socket) = (host.log_level(), host.socket_path());
    let (child, state, ack) = os::spawn(exe, level, &socket)?;
    let pid = child.pid;
    host.core().restore.handover.child = handover::Child {
        pid: Some(pid),
        process: child.process,
    };
    host.log_debug(&format!("upgrade: started {exe} (pid {pid})"));
    step(host, HANDS, "started the new build; quiescing the parts", Some(pid));
    let mut w = Writer::new();
    let mut writer = None;
    let mut result = prepare(host.core(), Phase::Quiesce).and_then(|()| {
        step(host, HANDS, "saving the state and handing over the pipes", Some(pid));
        save(host, &mut w)
    });
    if result.is_ok() {
        let size = w.bytes.len();
        match os::send_state_thread(state, std::mem::take(&mut w.bytes)) {
            Ok(t) => writer = Some(t),
            Err(_) => result = Err("can't send the new server its state".into()),
        }
        host.log_debug(&format!("upgrade: state is {size} bytes"));
    }
    if result.is_ok() {
        step(host, HANDS, "sent the state; waiting for the new build to take everything over", Some(pid));
        if let Some(cause) = os::wait_ack(ack, os::ACK_TIMEOUT).cause() {
            result = Err(cause);
        } else {
            handed_over(host, exe, pid);
        }
    }
    child.kill();
    if let Some(t) = writer {
        let _ = t.join();
    }
    host.core().restore.handover.child = handover::Child::default();
    drop(child);
    resume(host.core());
    result
}

/// The hand-over (move_run) on Linux and macOS: the parts saved first (they list the
/// descriptors the new build inherits), then the new build started and sent the stream.
#[cfg(unix)]
pub fn run(host: &mut dyn Host, exe: &str) -> Result<(), String> {
    check_order(host.core())?;
    prepare(host.core(), Phase::Prepare)?;
    host.core().restore.handover.kept_reset();
    host.core().restore.handover.child = handover::Child::default();
    let mut w = Writer::new();
    let result = prepare(host.core(), Phase::Quiesce)
        .and_then(|()| save(host, &mut w))
        .and_then(|()| {
            host.log_debug(&format!("upgrade: state is {} bytes", w.bytes.len()));
            let (level, socket) = (host.log_level(), host.socket_path());
            let kept = host.core().restore.handover.kept_fds.clone();
            let (child, mut state, mut ack) = os::spawn(exe, level, &socket, &kept)?;
            let pid = child.pid;
            host.log_debug(&format!("upgrade: started {exe} (pid {pid})"));
            step(host, HANDS, "started the new build; sending the state", Some(pid));
            if let Err(e) = os::send_state(&mut state, &w.bytes) {
                return Err(child.lost(&mut ack, &e));
            }
            drop(state);
            step(host, HANDS, "sent the state; waiting for the new build to take everything over", Some(pid));
            match os::wait_ack(ack, os::ACK_TIMEOUT).cause() {
                None => handed_over(host, exe, pid),
                Some(cause) => {
                    child.kill();
                    Err(cause)
                }
            }
        });
    if result.is_err() {
        resume(host.core());
    }
    result
}

/// The new build holds every console, pty and socket now: this one says so and ends, with no
/// exit handler run, since nothing here may close one on the way out.
fn handed_over(host: &mut dyn Host, exe: &str, pid: u32) -> ! {
    host.log_debug(&format!("upgrade: handed over to {exe} (pid {pid})"));
    host.raise_ending(&format!("handed over to {pid}"));
    os::end_self(0)
}

/// The new build's start from a handed-over state (move_restore, handover_restore_set's):
/// reads the state TMUX_UPGRADE names, takes everything over and answers "ok", then starts
/// the parts; Some once a part has taken the listening socket over (the platform's, into
/// core.server.listener). If this build can't take it
/// over it says why and exits, leaving the old server to carry on; nothing handed over is
/// read or written until the old server is told, since it may still need them.
pub fn restore(host: &mut dyn Host) -> Option<i64> {
    let Some((mut state, mut ack)) = os::take_pipes() else {
        std::process::exit(1)
    };
    step(host, TAKES, "reading the old build's state", None);
    let Some(data) = os::read_state(&mut state) else {
        host.log_event(TAKES, &[("step", Some("can't read the state; the old build carries on"))]);
        os::answer(&mut ack, "can't read the state");
        std::process::exit(1)
    };
    step(host, TAKES, "read the state; restoring the parts", None);
    drop(state);
    if let Err(cause) = take_over(host, &data) {
        let cause = if cause.is_empty() { "can't take the server over".to_string() } else { cause };
        host.log_debug(&format!("upgrade: {cause}"));
        host.log_event(
            TAKES,
            &[("step", Some("failed; the old build carries on")), ("why", Some(&cause))],
        );
        os::answer(&mut ack, &cause);
        // The old build reads the line, then ends this process. Ending first can lose the
        // line: a C old build that finds this process gone before it has peeked the line
        // says only "the new server exited" (seen moving the live release onto a stand-in).
        std::thread::sleep(REFUSED_WAIT);
        os::end_self(1);
    }
    os::answer(&mut ack, "ok");
    step(host, TAKES, "holds everything; told the old build, starting the parts", None);
    drop(ack);
    started(host.core());
    step(host, TAKES, "started the parts; the server listens next", None);
    host.log_debug("upgrade: took over from the old server");
    // The platform's part took the listening socket over in its adopt (core.server.listener);
    // registry.restore's number only says one is there.
    host.core().server.listener.is_some().then_some(0)
}
