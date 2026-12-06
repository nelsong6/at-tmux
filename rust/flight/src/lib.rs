//! The flight piece (R4), from ordos/flight's C: the flight record ([`record`], flight.c),
//! the key trace ([`key_trace`], key-trace.c), output recording ([`output`], tty-record.c),
//! `flight keys` (cmd-key-trace.c) and the registrations (register.c).
//!
//! It sees the core only through what it registers and the core's events, as the C did. Its
//! state is the process's own, as the C's statics were: the record sits behind a lock of its
//! own because a crash and Windows ending the session reach it from other threads; the key
//! trace and the recording are the loop's alone, behind one lock a command reaches them by.
//!
//! The functions below `register` are the hooks the core calls where it has no event or
//! registration for flight yet (the integrator's, on ord-45-rust): each says which.

pub mod key_trace;
pub mod needs;
pub mod output;
pub mod record;

use key_trace::{Facts, Foreground, KeyTrace, Said};
use ordos_sessions::command::queue::Item;
use ordos_sessions::command::{CmdResult, CommandEntry, Request, TargetKind};
use ordos_sessions::events::Event;
use ordos_sessions::ids::Source;
use ordos_sessions::options::{self, OptionEntry, OptionType, Place, Scope};
use ordos_sessions::registry::Registry;
use ordos_sessions::{ClientId, Core, PaneId, SessionId};
use record::{EndingHow, Record};
use std::sync::{LazyLock, Mutex, MutexGuard};
use std::time::Duration;

/// The key trace's timer, as `Source::Timer { kind: TIMER, n: 0 }`.
pub const TIMER: u8 = 32;

/// This server's record, None before it starts and after a clean end.
static RECORD: Mutex<Option<Record>> = Mutex::new(None);

/// The loop's own state.
#[derive(Default)]
struct Loop {
    trace: KeyTrace,
    foreground: Foreground,
    output: output::Recording,
    /// How the last server went, for the first client to attach (flight_pending).
    pending: Option<String>,
}

static LOOP: LazyLock<Mutex<Loop>> = LazyLock::new(Default::default);

fn record() -> MutexGuard<'static, Option<Record>> {
    RECORD.lock().unwrap_or_else(|e| e.into_inner())
}

fn state() -> MutexGuard<'static, Loop> {
    LOOP.lock().unwrap_or_else(|e| e.into_inner())
}

fn unix_now() -> i64 {
    std::time::SystemTime::now()
        .duration_since(std::time::UNIX_EPOCH)
        .map_or(0, |d| d.as_secs() as i64)
}

fn unix_ms() -> i64 {
    std::time::SystemTime::now()
        .duration_since(std::time::UNIX_EPOCH)
        .map_or(0, |d| d.as_millis() as i64)
}

const fn entry(
    name: &'static str,
    kind: OptionType,
    minimum: i64,
    maximum: i64,
    default_num: i64,
    unit: Option<&'static str>,
    text: &'static str,
) -> OptionEntry {
    OptionEntry {
        name,
        kind,
        scope: Scope::SERVER,
        flags: 0,
        minimum,
        maximum,
        choices: &[],
        default_str: None,
        default_num,
        default_arr: None,
        separator: None,
        pattern: None,
        text,
        unit,
    }
}

static OPTIONS: [OptionEntry; 2] = [
    entry(
        "record-output",
        OptionType::Flag,
        0,
        0,
        0,
        None,
        "Whether to record every byte sent to each client's terminal. Turning it off deletes \
         the recording.",
    ),
    entry(
        "record-output-limit",
        OptionType::Number,
        64,
        1_048_576,
        32_768,
        Some("kilobytes"),
        "Size of each of the two files record-output keeps.",
    ),
];

/// `flight keys [-p]`: how recent keys travelled to their pane, or with -p a press recorded
/// as the keyboard hook would, which is how a test or a person checks the path with no key
/// pressed (cmd-key-trace.c).
static KEYS: CommandEntry = CommandEntry {
    piece: "flight",
    noun: "flight",
    verb: "keys",
    old_name: Some("key-trace"),
    alias: None,
    usage: "[-p]",
    target: TargetKind::None,
    // COMMAND_AFTERHOOK: S5 has no flag constants yet (Interface for R4, sent).
    flags: 0,
    exec: keys_exec,
};

fn keys_exec(core: &mut Core, item: &mut Item) -> CmdResult {
    let record_press = matches!(item.request(), Some(Request::FlightKeys(k)) if k.record_press);
    if record_press {
        key_pressed(core, needs::timer_ms(), None);
    } else {
        let now = needs::timer_ms();
        for line in state().trace.print(now) {
            item.print(&line);
        }
    }
    CmdResult::Normal
}

/// Called by the program's entry before the core starts (flight_register).
pub fn register(registry: &mut Registry) {
    registry
        .command("flight", &KEYS)
        .unwrap_or_else(|e| panic!("{e}"));
    registry.options(&OPTIONS);
    registry.listen(Box::new(listener));
    registry.timers.push((TIMER_KIND, |core, _| timer_fired(core)));
    registry.draw_taps.push(ordos_sessions::registry::DrawTap {
        wanted: |_, _| tap_wanted(),
        sent: |core, c, data| tap_sent(core, c, data),
        sent_window: |core, c, data| tap_sent_window(core, c, data),
        discarded: |core, c, n| tap_discarded(core, c, n),
    });
    registry.flight = Some(ordos_sessions::registry::FlightQuery {
        ended: |pid, since| {
            use ordos_sessions::registry::EndingHow as H;
            let (how, report, reason) = ended(pid as i64, since);
            let how = match how {
                EndingHow::Unknown => H::Unknown,
                EndingHow::Killed => H::Killed,
                EndingHow::Crashed => H::Crashed,
                EndingHow::Windows => H::Windows,
                EndingHow::SignedIn => H::SignedIn,
            };
            (how, report, reason)
        },
        signed_in,
    });
}

/// The kind flight's timer fires as (Source::Timer { kind, .. }).
pub const TIMER_KIND: u8 = 32;

fn listener(core: &mut Core, event: &Event) {
    match event {
        Event::ServerStarted { .. } => started(core),
        Event::ServerEnding { why, .. } => end(why),
        Event::Crashing { why } => crashed(why),
        Event::FormatExpanding { format } => expanding(format),
        Event::ClientSession { client, session, first } => {
            client_session(core, *client, *session, *first)
        }
        Event::KeyPressed { at, foreground } => key_pressed(core, *at, *foreground),
        Event::LoopPass => {
            if let Some(r) = record().as_mut() {
                r.worked(unix_now());
            }
        }
        Event::CommandRun { noun_verb } => note(&format!("command {noun_verb}")),
        Event::KeyRead { key, .. } => {
            let said = state()
                .trace
                .read(needs::timer_ms(), key_trace::counts(*key));
            tell(core, said);
        }
        Event::KeyTaken { reason, .. } => state().trace.took(reason),
        Event::KeySent(pane) => {
            let said = state().trace.sent(pane.0);
            tell(core, said);
        }
        Event::KeyAnswered(pane) => {
            let facts = CoreFacts(core);
            let said = state().trace.answered(needs::timer_ms(), pane.0, &facts);
            tell(core, said);
        }
        Event::OptionApplied { name } => option_applied(core, name),
        _ => {}
    }
}

/// Reads the two options into the recording, as last set.
fn read_options(core: &Core, output: &mut output::Recording) {
    output.enabled = options::get_number(core, Place::Server, "record-output") != 0;
    output.limit_kb = options::get_number(core, Place::Server, "record-output-limit");
}

fn option_applied(core: &mut Core, name: &str) {
    if name != "record-output" && name != "record-output-limit" {
        return;
    }
    let socket = needs::socket_path(core);
    let mut st = state();
    read_options(core, &mut st.output);
    if name == "record-output" {
        st.output.changed(&output::Place {
            socket: &socket,
            ordos_dir: &needs::ordos_dir,
        });
    }
}

/// The server is up (flight_on_started, flight_start): a recording belongs to one server and
/// those it hands over to, so a fresh server deletes it; then every dead server of this socket
/// is reported and this server's record starts.
fn started(core: &mut Core) {
    let socket = needs::socket_path(core);
    {
        let mut st = state();
        read_options(core, &mut st.output);
        if !needs::handed_over(core) {
            st.output.remove(&output::Place {
                socket: &socket,
                ordos_dir: &needs::ordos_dir,
            });
        }
    }
    let Some(dir) = record::dir(needs::ordos_dir) else {
        return;
    };
    let label = record::label(&socket);
    let finder = record::Finder {
        pid: std::process::id(),
        now: unix_now(),
        signed_in: record::signed_in(),
        crash_reason: needs::crash_reason,
    };
    for found in record::report(&dir, &label, &finder) {
        let pid = found.pid.to_string();
        needs::log_message(
            "last server ended",
            &[
                ("how", found.how.word()),
                ("server", &pid),
                ("report", &found.report),
            ],
        );
        needs::message_add(core, &found.message);
        if found.how != EndingHow::Windows {
            state().pending = Some(found.message);
        }
    }

    #[cfg(windows)]
    let origin = needs::origin();
    #[cfg(not(windows))]
    let origin = format!("parent {}", std::os::unix::process::parent_id());
    let path = format!("{dir}/{label}-{}.rec", std::process::id());
    let start = record::Start {
        pid: std::process::id(),
        now: unix_now(),
        build: &needs::version(),
        socket: &socket,
        origin: &origin,
    };
    match Record::open(&path, &start) {
        Ok(r) => {
            *record() = Some(r);
            #[cfg(windows)]
            needs::on_session_end(windows_ended);
        }
        Err(_) => needs::log_debug(&format!("flight_open: can't map {path}")),
    }
}

/// Adds a line to the recent events (flight_note).
pub fn note(text: &str) {
    if let Some(r) = record().as_mut() {
        r.note(unix_now(), text);
    }
}

/// A clean end: a line in the world's log saying how, and no record to report (flight_end).
pub fn end(why: &str) {
    let Some(r) = record().take() else {
        return;
    };
    needs::log_event("server stopped", &[("why", why)]);
    r.end();
}

/// Windows is ending the session: the mark goes straight to disk (flight_window). Called on
/// the session-end watch's own thread.
pub fn windows_ended() {
    if let Some(r) = record().as_mut() {
        r.windows_ended(unix_now());
    }
}

/// Hook (the C's EVENT_CRASHING; Interface for R4): the server is going down and knows why.
/// This can run from a crash handler, so it never waits for the lock: a crash inside a note,
/// with the lock held, keeps no reason.
pub fn crashed(why: &str) {
    if let Ok(mut r) = RECORD.try_lock() {
        if let Some(r) = r.as_mut() {
            r.crashed(why);
        }
    }
}

/// Hook (the C's EVENT_FORMAT_EXPANDING; Interface for R4): the format being expanded, whose
/// text can be what brings a server down.
pub fn expanding(format: &str) {
    if let Some(r) = record().as_mut() {
        r.expanding(format);
    }
}

/// Hook (the C's EVENT_CLIENT_SESSION; Interface for R4): a client is on a session now, and
/// `first` if it had none; the first such client is told how the last server went
/// (flight_on_client_session, flight_tell).
pub fn client_session(core: &mut Core, client: ClientId, session: SessionId, first: bool) {
    if first {
        let pending = state().pending.take();
        if let Some(text) = pending {
            needs::show_message(core, client, &text);
        }
    }
    let client = core.client(client).map_or("", |c| c.name.as_str());
    let session = core.session(session).map_or("", |s| s.name.as_str());
    note(&format!("client {client} on session {session}"));
}

/// Hook (the C's EVENT_SERVER_LOST, raised in a client process; Interface for R4): a client
/// saw the connection to the server at `socket` drop, the exact moment the server went
/// (flight_lost_server).
pub fn lost_server(socket: &str) {
    if let Some(dir) = record::dir(needs::ordos_dir) {
        record::lost_server(&dir, &record::label(socket), unix_now(), std::process::id());
    }
}

/// Hook (the C's EVENT_KEY_PRESSED: a global key of KEYC_NONE from the keyboard hook, or
/// `flight keys -p`; Interface for R4): a key went down at `at` (timer_ms), with the process
/// whose window had the focus (None: always the client's).
pub fn key_pressed(core: &mut Core, at: u64, foreground: Option<u32>) {
    let client = needs::best_client(core)
        .and_then(|c| core.client(c))
        .and_then(|c| c.pid);
    let said = {
        let mut st = state();
        let ours = st.foreground.ours(foreground, client, needs::same_job);
        st.trace.pressed(needs::timer_ms(), at, ours)
    };
    tell(core, said);
}

/// Hook (the key trace's timer, `Source::Timer { kind: TIMER, .. }`; Interface for R4): the
/// loop calls this when it fires (key_trace_callback).
pub fn timer_fired(core: &mut Core) {
    let facts = CoreFacts(core);
    let said = state().trace.timer(needs::timer_ms(), &facts);
    tell(core, said);
}

/// Says each of the trace's reports in the message log, the flight record and the world's log
/// (key_trace_report), and arms its timer when asked.
fn tell(core: &mut Core, said: Said) {
    for s in &said.reports {
        needs::message_add(core, &format!("key trace: {s}"));
        note(&format!("key trace: {s}"));
        needs::log_message("key trace", &[("trace", s)]);
    }
    if said.arm {
        let id = Source::Timer { kind: TIMER, n: 0 }.encode();
        core.reactor
            .timer(id, Duration::from_millis(key_trace::WAIT));
    }
}

struct CoreFacts<'a>(&'a Core);

impl Facts for CoreFacts<'_> {
    fn pane_input(&self, pane: u32) -> Option<(usize, u64)> {
        needs::pane_input(self.0, PaneId(pane))
    }
    fn tab_name(&self, pane: u32) -> String {
        self.0
            .pane(PaneId(pane))
            .and_then(|p| self.0.tab(p.tab))
            .map_or(String::new(), |t| t.name.clone())
    }
}

/// Hooks (the C's draw tap; Interface for R4): what is sent to a client or dropped for it.
/// Whether the recording wants what is sent now (the core copies it only then).
pub fn tap_wanted() -> bool {
    state().output.wanted()
}

/// Bytes sent to a client's terminal.
pub fn tap_sent(core: &Core, client: ClientId, data: &[u8]) {
    tap_frame(core, client, |o, to, at| o.sent(to, data, unix_ms(), at));
}

/// A message sent to a window, as the language encoded it.
pub fn tap_sent_window(core: &Core, client: ClientId, data: &[u8]) {
    tap_frame(core, client, |o, to, at| {
        o.sent_window(to, data, unix_ms(), at)
    });
}

/// Bytes (or drawing operations) thrown away because a client couldn't keep up.
pub fn tap_discarded(core: &Core, client: ClientId, length: usize) {
    tap_frame(core, client, |o, to, at| {
        o.discarded(to, length, unix_ms(), at)
    });
}

fn tap_frame(
    core: &Core,
    client: ClientId,
    f: impl FnOnce(&mut output::Recording, &output::To, &output::Place) -> Option<output::Failed>,
) {
    let Some(c) = core.client(client) else { return };
    let to = output::To {
        name: &c.name,
        sx: c.tty.sx,
        sy: c.tty.sy,
    };
    let socket = needs::socket_path(core);
    let at = output::Place {
        socket: &socket,
        ordos_dir: &needs::ordos_dir,
    };
    let failed = f(&mut state().output, &to, &at);
    if let Some(failed) = failed {
        needs::log_debug(&failed.text());
        needs::log_message(
            "record-output failed",
            &[
                ("action", failed.action),
                ("path", &failed.path),
                ("error", &failed.error),
            ],
        );
    }
}

/// Hook (the C's ending questions; Interface for R4): how server `pid`, last seen at `since`
/// (unix seconds), ended: with its report's path and, if it crashed, the reason
/// (flight_ended). The core asks when it offers that server's sessions (S10).
pub fn ended(pid: i64, since: i64) -> (EndingHow, Option<String>, Option<String>) {
    match record::dir(needs::ordos_dir) {
        Some(dir) => record::ended(&dir, pid, since),
        None => (EndingHow::Unknown, None, None),
    }
}

/// Hook (the C's ending questions): when this sign-in began, unix seconds, 0 if unknown.
pub fn signed_in() -> i64 {
    record::signed_in()
}
