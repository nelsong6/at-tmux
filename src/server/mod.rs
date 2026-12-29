//! The server (S6): the loop (server.c), its clients (server-client.c, server-fn.c and
//! objects.c's client half), the frames on a connection (proc.c, tmux-protocol.h), access
//! (server-acl.c), the low-trust gate (server-low.c), config (cfg.c), files (file.c), the
//! log (log.c), and the client side of the command line and attach (client.c, tmux.c).
//!
//! One thread owns the core and runs [`server_loop`]: every input the platform delivers
//! (a connection, a client's bytes, a pane's output, a child's exit, a timer, a signal) is
//! handled in arrival order, then the command queue runs, then clients are checked and
//! drawn, as libevent's loop and server_loop did.

pub mod acl;
pub mod cfg;
pub mod cli;
pub mod client;
pub mod client_hooks;
pub mod dispatch;
pub mod file;
pub mod fns;
pub mod input;
pub mod log;
pub mod low;
pub mod mouse;
pub mod peer;
pub mod proto;
pub mod redraw;
pub mod seams;
pub mod start;

use crate::events::Event;
use crate::ids::*;
use crate::Core;
use client::flags::*;
use ordos_platform::process::ExitStatus;
use ordos_platform::reactor::{Input, SourceId};
use std::collections::{HashMap, VecDeque};
use std::time::{Duration, SystemTime};

/// The signals the server hears (Unix numbers; Windows delivers its console events as these).
pub mod signal {
    pub const SIGHUP: i32 = 1;
    pub const SIGINT: i32 = 2;
    pub const SIGTERM: i32 = 15;
    #[cfg(target_os = "macos")]
    pub const SIGUSR1: i32 = 30;
    #[cfg(target_os = "macos")]
    pub const SIGUSR2: i32 = 31;
    #[cfg(not(target_os = "macos"))]
    pub const SIGUSR1: i32 = 10;
    #[cfg(not(target_os = "macos"))]
    pub const SIGUSR2: i32 = 12;
    pub const SIGWINCH: i32 = 28;
    #[cfg(target_os = "macos")]
    pub const SIGCONT: i32 = 19;
    #[cfg(not(target_os = "macos"))]
    pub const SIGCONT: i32 = 18;
}

/// One line of the message log (struct message_entry).
#[derive(Clone, Debug)]
pub struct Message {
    pub num: u32,
    pub time: SystemTime,
    pub text: String,
}

/// The marked pane (marked_pane): a session's winlink and its pane.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Marked {
    pub session: SessionId,
    pub index: u32,
    pub tab: TabId,
    pub pane: PaneId,
}

/// What server.c, server-client.c, cfg.c and file.c kept as globals.
#[derive(Default)]
pub struct State {
    /// Told to exit (server_exit).
    pub exit: bool,
    /// The flags the server started with (server_client_flags).
    pub client_flags: u64,
    /// A world started in the foreground by name keeps serving with no session.
    pub keep_empty: bool,
    /// The socket's path or, on Windows, the pipe's label (socket_path).
    pub socket_path: String,
    pub marked: Option<Marked>,
    pub messages: VecDeque<Message>,
    pub message_next: u32,
    pub cfg: cfg::State,
    /// The next file stream (file_next_stream), from 3.
    pub next_stream: i32,
    pub acl: acl::Acl,
    /// The client each connection is.
    pub sources: HashMap<SourceId, ClientId>,
    /// Clients whose last reference went, freed at the end of the pass.
    pub freed: Vec<ClientId>,
    /// Clients gone from the list and still referenced (a file, a hold): their number still
    /// finds them (client_held) until released.
    pub dead: std::collections::BTreeMap<ClientId, client::Client>,
    /// The piece that knows a client's caller's pane (client_caller_register).
    pub caller: Option<fn(&Core, ClientId) -> Option<PaneId>>,
    pub listener: Option<ordos_platform::ipc::Listener>,
    /// Socket permissions last set from whether a session is attached (-1: none yet).
    pub socket_attached: Option<bool>,
    /// A redraw put off because a client's output was full.
    pub redraw_deferred: bool,
    /// Files through clients, or the server's own (file.c), by client and stream.
    pub files: std::collections::BTreeMap<file::FileKey, file::ClientFile>,
    /// Files whose done callback runs at the end of the pass, and those with more to send.
    pub files_done: Vec<file::FileKey>,
    pub files_push: Vec<file::FileKey>,
    /// Each client's key events waiting for their queued turn.
    pub key_events: HashMap<ClientId, VecDeque<client::KeyEvent>>,
    /// Panes whose resize timer is running.
    pub resize_pending: std::collections::HashSet<PaneId>,
}

impl State {
    pub fn next_stream(&mut self) -> i32 {
        if self.next_stream < 3 {
            self.next_stream = 3;
        }
        let s = self.next_stream;
        self.next_stream += 1;
        s
    }
}

/// The entry's registration (every piece and the built-ins), run as the server starts.
pub fn set_register(f: fn(&mut crate::Core)) {
    seams::set_register(f)
}

/// The sessions role: starts a server in the foreground, or takes over one a move hands
/// it, and runs its loop until it ends (tmux.c main with -D, server_start).
pub fn run(args: Vec<std::ffi::OsString>) -> i32 {
    platform_upcalls();
    let args: Vec<String> = args
        .iter()
        .map(|a| a.to_string_lossy().into_owned())
        .collect();
    let mut o = match start::parse(&args) {
        Ok(o) => o,
        Err(usage) => {
            eprint!("{usage}");
            return 1;
        }
    };
    if let Some((text, status)) = o.exit.take() {
        print!("{text}");
        return status;
    }
    o.flags |= CLIENT_NOFORK;
    let path = match socket_path(&o) {
        Ok(p) => p,
        Err(cause) => {
            eprintln!("{cause}");
            return 1;
        }
    };
    for _ in 0..o.verbose {
        log::add_level();
    }
    server_start(o, path)
}

/// Hands the platform its upward calls, first thing in either role (platform.c's table): its
/// lines go to this process's log, its debug lines to the -v log, the -v count it passes on
/// to a server it launches, and fatal and a crash end as sessions' own.
fn platform_upcalls() {
    ordos_platform::set_upcalls(ordos_platform::Upcalls {
        log: log::platform_line,
        log_fields: log::platform_fields,
        debug: log::debug,
        log_level: || log::level().max(0) as u32,
        fatal: log::fatalx,
        crashed: |facts| seams::server_crashing(&facts.what),
    });
    // The crash handlers, in every role (tmux.c main's win32_crash_init): the panic hook, the
    // exception filter, and ordos-wer.dll registered for a fail-fast.
    ordos_platform::crash::install();
    // Out of Windows' power throttling (win32_full_speed), and the console in UTF-8
    // (win32_tty_init_utf8), as tmux.c main set both for every role.
    ordos_platform::process::full_speed();
    ordos_platform::tty::init_utf8();
}

/// The command role: a person's command line sent typed and its answer printed, or an
/// attached terminal (tmux.c main, client.c client_main).
pub fn command(args: Vec<std::ffi::OsString>) -> i32 {
    platform_upcalls();
    let args: Vec<String> = args
        .iter()
        .map(|a| a.to_string_lossy().into_owned())
        .collect();
    let mut o = match start::parse(&args) {
        Ok(o) => o,
        Err(usage) => {
            eprint!("{usage}");
            return 1;
        }
    };
    if let Some((text, status)) = o.exit.take() {
        print!("{text}");
        return status;
    }
    if o.flags & CLIENT_NOFORK != 0 {
        return run(args.iter().map(Into::into).collect());
    }
    for _ in 0..o.verbose {
        log::add_level();
    }
    let path = match socket_path(&o) {
        Ok(p) => p,
        Err(cause) => {
            eprintln!("{cause}");
            return 1;
        }
    };
    cli::main(o, path)
}

/// The world's socket: -S, -L, the world ORDOS names, the world that claims this process,
/// or "default".
fn socket_path(o: &start::Options) -> Result<String, String> {
    if let Some(p) = &o.path {
        return Ok(p.clone());
    }
    let mut label = o.label.clone();
    if label.is_none() {
        if let Ok(s) = std::env::var("ORDOS") {
            if !s.is_empty() && !s.starts_with(',') {
                let world = s.split(',').next().unwrap_or("").to_string();
                return Ok(world);
            }
        }
        label = seams::caller_world();
    }
    start::make_label(label.as_deref())
}

/// Starts the server here and runs it (server_start): the socket, the config's first
/// client, the loop.
fn server_start(o: start::Options, path: String) -> i32 {
    log::set_socket(&path);
    log::set_crash_hook(seams::server_crashing);
    let reactor = ordos_platform::reactor::Reactor::new();
    let mut core = Core::new(reactor);
    core.server.socket_path = path.clone();
    core.server.client_flags = o.flags;
    core.server.keep_empty = o.keep_empty;
    core.server.cfg.files = o.config_files.clone();
    core.server.cfg.quiet = !o.config_named;
    // Launched by a client: its starter's pipe (ORDOS_LISTENING, which roles takes out of the
    // environment as it registers) or the older stdout mark.
    let launched = std::env::var_os(cli::LAUNCHED_ENV).is_some()
        || std::env::var_os("ORDOS_LISTENING").is_some();
    seams::register_all(&mut core);
    core.registry.gate = Some(low::gate);
    core.queue.outlet = Some(outlet());
    server_init(&mut core);
    // The world's built-in bindings, kept as each table's defaults (key_bindings_init, before
    // a handover is read or a client comes); it raises Defaults and, unless this build is
    // taking over a running one, DefaultsLate: programs.conf and the session set's start.
    crate::keys::bindings::init(&mut core);
    log::open("server");
    // At -vv every byte a terminal is sent goes to tmux-out-<pid>.log too (server_start).
    if log::level() > 1 {
        crate::tty::out::create_log();
    }
    crate::log_debug!(
        "server started ({}): version {}, socket {}, protocol {}",
        std::process::id(),
        start::VERSION,
        path,
        proto::PROTOCOL_VERSION
    );
    crate::log_debug!("on {} {}", std::env::consts::OS, std::env::consts::ARCH);

    // Whether this server is one an older build handed over.
    let handed = std::env::var_os("TMUX_UPGRADE").is_some();
    let mut cause = None;
    let mut path = path;
    if handed {
        match seams::handover_restore_run(&mut core) {
            Ok(listener) => {
                core.server.listener = Some(listener);
                own_endpoint(&mut core, &mut path);
            }
            Err(e) => cause = Some(e),
        }
    } else {
        match ordos_platform::ipc::Listener::listen(&path, core.reactor.sender()) {
            Ok(l) => core.server.listener = Some(l),
            Err(e) => cause = Some(format!("error creating server socket for {path} ({e})")),
        }
    }
    if core.server.listener.is_some() {
        update_socket(&mut core);
    }
    // A server a person started in the foreground keeps serving with no session; one a
    // client launched ends with its last session.
    if (!launched && !cfg!(windows)) || o.keep_empty {
        seams::global_option_set_number(&mut core, "exit-empty", 0);
    }
    if let Some(cause) = cause {
        eprintln!("{cause}");
        return 1;
    }
    core.reactor.timer(
        client::timer::id(client::timer::TIDY, 0),
        Duration::from_secs(3600),
    );
    acl::init(&mut core);
    core.raise(Event::ServerStarted {
        handed_over: handed,
    });
    core.raise(Event::Listening);
    // A starter that reads stdout (ORDOS_LAUNCHED); the pipe's is roles' to tell.
    if std::env::var_os(cli::LAUNCHED_ENV).is_some() {
        cli::say_listening();
    }
    if handed {
        log::event(
            "upgrade-server takes over",
            &[("step", Some("listening")), ("at", Some(&path))],
        );
    }
    crate::log_debug!("server loop enter");
    loop {
        let input = core.reactor.next();
        handle(&mut core, input);
        // What else waits, but one pass's worth at most (libevent ran the events active at the
        // pass, then the loop callback): a pane flooding output never empties the channel, and
        // draining it whole kept the queue, clients' commands and redraws from ever running.
        for _ in 0..PASS_INPUTS {
            match core.reactor.try_next() {
                Some(input) => handle(&mut core, input),
                None => break,
            }
        }
        if server_loop(&mut core) {
            break;
        }
    }
    crate::log_debug!("server loop exit");
    seams::job_kill_all(&mut core);
    seams::status_prompt_save_history(&mut core);
    core.server.listener = None;
    seams::pane_jobs_end_all(&mut core);
    core.raise(Event::ServerEnding {
        handed: None,
        // Why it ended, as the C's EVENT_SERVER_ENDING text: what flight's line says.
        why: if core.server.exit {
            "told to exit"
        } else {
            "its last session closed"
        }
        .to_string(),
    });
    0
}

/// A build handed over serves under the name the build before gave its world (-S), which that
/// build may have named otherwise. It serves under this build's own name for the same label,
/// where the world's language dials it, and closes the one carried over; when the two are the
/// same nothing moves (server_own_endpoint).
fn own_endpoint(core: &mut Core, path: &mut String) {
    let old = path.clone();
    let own = match start::make_label(Some(&start::socket_label(&old))) {
        Ok(own) => own,
        Err(cause) => {
            crate::log_debug!("upgrade: no socket of this build's for {old}: {cause}");
            return;
        }
    };
    if own == old {
        return;
    }
    crate::log_debug!("upgrade: serving at {own}, not {old}");
    log::event(
        "upgrade-server takes over",
        &[
            ("step", Some("serving under this build's name")),
            ("at", Some(&own)),
            ("not", Some(&old)),
        ],
    );
    #[cfg(windows)]
    {
        let Some(l) = core.server.listener.as_mut() else {
            return;
        };
        if let Err(e) = l.rename(&own) {
            crate::log_debug!("upgrade: can't make the pipes for {own}: {e}");
            return;
        }
    }
    #[cfg(unix)]
    {
        match ordos_platform::ipc::Listener::listen(&own, core.reactor.sender()) {
            Ok(l) => {
                core.server.listener = Some(l);
                let _ = std::fs::remove_file(&old);
            }
            Err(e) => {
                crate::log_debug!("upgrade: {e}");
                return;
            }
        }
    }
    core.server.socket_path = own.clone();
    log::set_socket(&own);
    *path = own;
}

/// Inputs handled in one pass of the loop before the queue, redraws and output run.
const PASS_INPUTS: usize = 256;

/// The global options at their defaults and the hand-over's record of them, then what
/// tmux_main set from the environment: the editor's keys (tmux_options_init, tmux_main). No
/// shell is read from it: the world's is the only one (crate::world_shell, ORD-109).
fn server_init(core: &mut Core) {
    use crate::options::{self, Place};
    // The global environment is the server's own (tmux.c main's environ loop), less the
    // launch's mark, which is this process's alone; PWD is the folder it runs in.
    for (k, v) in std::env::vars_os() {
        if k == cli::LAUNCHED_ENV {
            continue;
        }
        let var = format!("{}={}", k.to_string_lossy(), v.to_string_lossy());
        core.environment.put(&var, 0);
    }
    if let Some(cwd) = start::find_cwd() {
        core.environment.set("PWD", 0, &cwd.display().to_string());
    }
    options::fill_globals(core);
    let editor = std::env::var("VISUAL").or_else(|_| std::env::var("EDITOR"));
    if let Ok(s) = editor {
        options::set_string(core, Place::Server, "editor", false, &s);
        let name = s.rsplit('/').next().unwrap_or(&s);
        // MODEKEY_VI or MODEKEY_EMACS.
        let keys = if name.contains("vi") { 1 } else { 0 };
        options::set_number(core, Place::GlobalSession, "status-keys", keys);
        options::set_number(core, Place::GlobalTab, "mode-keys", keys);
    }
    options::upgrade::baseline(core);
    // key-table: every client goes back to its default table (options_push_changes).
    core.registry.listen(Box::new(|core, event| {
        if let Event::OptionApplied { name } = event {
            if name == "key-table" {
                let clients: Vec<ClientId> = core.clients.keys().copied().collect();
                for c in clients {
                    client::set_key_table(core, c, None);
                }
            }
        }
    }));
}

/// What the queue delivers to the server (S5's Outlet).
fn outlet() -> crate::command::queue::Outlet {
    crate::command::queue::Outlet {
        print: |core, c, text| client::print(core, Some(c), true, text.as_bytes()),
        error: |core, c, text| {
            file::error(
                core,
                Some(c),
                &format!(
                    "{text}
"
                ),
            );
            if let Some(cl) = core.clients.get_mut(&c) {
                cl.retval = 1;
            }
        },
        status: seams::status_message_set,
        message: add_message,
        config_cause: |core, cause| cfg::add_cause(core, cause.to_string()),
        failed: |_, command, msg| {
            log::message(
                "command failed",
                &[("command", command), ("error", Some(msg))],
            )
        },
        restore_hold: seams::session_set_hold,
        changed: seams::session_set_changed,
    }
}

/// One input from the platform, to whoever owns it.
pub fn handle(core: &mut Core, input: Input) {
    match input {
        Input::Connected(conn) => {
            if let Some(l) = core.server.listener.as_mut() {
                l.connection_handled();
            }
            accept(core, conn)
        }
        Input::ClientFrame(id, bytes) => {
            let Some(c) = core.server.sources.get(&id).copied() else {
                return;
            };
            if let Some(peer) = core.clients.get_mut(&c).and_then(|cl| cl.peer.as_mut()) {
                peer.conn.frame_handled();
            }
            dispatch::read(core, c, bytes);
        }
        // A terminal's output: a pane's, or a job's that runs on a terminal (a popup's, JOB_PTY).
        Input::PaneOutput(id, bytes) => match Source::decode(id) {
            Some(Source::Pane(p)) => seams::pane_output(core, p, bytes),
            Some(Source::Job(j)) => seams::job_output(core, j, bytes),
            _ => {}
        },
        Input::JobOutput(id, bytes) => {
            if let Some(Source::Job(j)) = Source::decode(id) {
                seams::job_output(core, j, bytes);
            }
        }
        Input::Exited { pid, status } => child_exited(core, pid, status),
        Input::Timer(id) => timer(core, id),
        Input::GlobalKey { key, .. } => seams::key_bindings_global(core, key),
        Input::Signal(sig) => server_signal(core, sig),
        Input::Wake => {}
    }
}

/// A timer fired: S6's own, or S3's, or another area's (by its kind).
fn timer(core: &mut Core, id: SourceId) {
    use client::timer::{ACCEPT, CLICK, HOLD, OVERLAY, PANE_RESIZE, REDRAW, REPEAT, TIDY};
    let Some(Source::Timer { kind, n }) = Source::decode(id) else {
        return;
    };
    let c = ClientId(n);
    match kind {
        REPEAT => client::repeat_timer(core, c),
        CLICK => client::click_timer(core, c),
        HOLD => client::hold_timer(core, c),
        OVERLAY => client::clear_overlay(core, c),
        TIDY => tidy(core),
        PANE_RESIZE => redraw::resize_timer(core, PaneId(n)),
        REDRAW => {
            crate::log_debug!("redraw timer fired");
            core.server.redraw_deferred = false;
        }
        ACCEPT => {}
        // Each area's kinds: S3 1-6, S8b 16-19, S10 20-24 (restore::set, at its merge),
        // flight 32 and other pieces' through the registry, S6 0x60-0x67 above, S9 0x70-0x7f.
        1..=6 => crate::objects::timer(core, kind, n),
        16..=19 => crate::ui::timer(core, kind, n),
        20..=24 => crate::restore::set::timer(core, kind, n),
        crate::ui::timers::COPY_DRAG => crate::ui::copy::drag_timer(core, PaneId(n)),
        crate::ui::timers::TAB_OFFSET => {
            crate::tty::life::update_window_offset(core, crate::ids::TabId(n))
        }
        0x70..=0x7f => crate::tty::timer(core, kind, n),
        _ => match core.registry.timers.iter().find(|(k, _)| *k == kind) {
            Some(&(_, fire)) => fire(core, n),
            None => seams::timer(core, kind, n),
        },
    }
}

/// Every hour: format jobs nobody asked for lately go (server_tidy_event).
fn tidy(core: &mut Core) {
    let t = std::time::Instant::now();
    seams::format_tidy_jobs(core);
    crate::log_debug!(
        "server_tidy_event: took {} milliseconds",
        t.elapsed().as_millis()
    );
    core.reactor.timer(
        client::timer::id(client::timer::TIDY, 0),
        Duration::from_secs(3600),
    );
}

/// One pass after the inputs (server_loop): the queue to quiescence, the clients checked
/// and drawn, and whether the server ends.
pub fn server_loop(core: &mut Core) -> bool {
    core.raise(Event::LoopPass);
    file::run_done(core);
    crate::command::queue::Queue::run(core);
    redraw::client_loop(core);
    // Pictures gone since the last pass: the dialect tells each terminal holding one to drop it
    // (draw_dialect_drop, which the C called as each went).
    let dropped = crate::screen::image::take_dropped_pictures();
    if let Some(drop) = core.registry.dialect.as_ref().map(|d| d.drop) {
        for at_id in dropped {
            drop(core, at_id);
        }
    }
    // What was drawn goes out to each client's terminal (the escape-code terminals' output).
    crate::tty::life::write_all(core);
    core.raise(Event::LoopDone);
    for (text, fields) in log::take_errors() {
        core.raise(Event::ErrorLogged { text, fields });
    }
    // A time format strftime couldn't expand, said once in the messages (win32-strftime.sh).
    for text in crate::format::time::take_reports() {
        add_message(core, &text);
    }
    reap_peers(core);
    client::free_unreferenced(core);

    if seams::global_option_number(core, "exit-empty") == 0 && !core.server.exit {
        return false;
    }
    if seams::global_option_number(core, "exit-unattached") == 0 && !core.sessions.is_empty() {
        return false;
    }
    if core.clients.values().any(|c| c.session.is_some()) {
        return false;
    }
    // No attached clients, so the server ends once the waiting ones have gone.
    seams::wait_for_flush(core);
    if !core.clients.is_empty() {
        return false;
    }
    if seams::job_still_running(core) {
        return false;
    }
    crate::log_debug!(
        "server_loop: exiting (exit-empty={} exit-unatt={} sessions={} server_exit={})",
        seams::global_option_number(core, "exit-empty"),
        seams::global_option_number(core, "exit-unattached"),
        !core.sessions.is_empty() as i32,
        core.server.exit as i32
    );
    true
}

/// Clients whose peer was marked bad go once marked (proc_event_cb's PEER_BAD): what they
/// were sent is already written.
fn reap_peers(core: &mut Core) {
    let bad: Vec<ClientId> = core
        .clients
        .iter()
        .filter(|(_, c)| c.peer.as_ref().is_some_and(|p| p.bad))
        .map(|(id, _)| *id)
        .collect();
    for c in bad {
        client::lost(core, c);
    }
}

/// Ends the server: every client told, every session destroyed (server_send_exit).
pub fn send_exit(core: &mut Core) {
    // No new client from here: the listener (and its discovery pipe) goes now, so a client
    // starting the next server finds none and launches its own, rather than connecting to this
    // one while its panes and jobs end and being closed part way through identifying.
    core.server.listener = None;
    seams::session_set_stop(core);
    seams::wait_for_flush(core);
    let clients: Vec<ClientId> = core.clients.keys().copied().collect();
    for c in clients {
        let Some(cl) = core.clients.get_mut(&c) else {
            continue;
        };
        // A tool's connection speaks no MSG_EXIT and may be waiting for this very
        // request's answer: it is closed now.
        if cl.has(CLIENT_SUSPENDED | CLIENT_TOOL) {
            client::lost(core, c);
        } else {
            cl.flags |= CLIENT_EXIT;
            cl.exit_type = client::ExitType::Shutdown;
        }
        if let Some(cl) = core.clients.get_mut(&c) {
            cl.session = None;
        }
    }
    let sessions: Vec<SessionId> = core.sessions.keys().copied().collect();
    for s in sessions {
        seams::session_destroy(core, s, true, "server_send_exit");
    }
}

/// The socket's execute bits say whether a session is attached (server_update_socket).
pub fn update_socket(core: &mut Core) {
    #[cfg(unix)]
    {
        use std::os::unix::fs::PermissionsExt;
        let n = core.sessions.values().any(|s| s.attached != 0);
        if core.server.socket_attached == Some(n) {
            return;
        }
        core.server.socket_attached = Some(n);
        let path = core.server.socket_path.clone();
        let Ok(sb) = std::fs::metadata(&path) else {
            return;
        };
        let mut mode = sb.permissions().mode() & 0o777;
        if n {
            if mode & 0o400 != 0 {
                mode |= 0o100;
            }
            if mode & 0o040 != 0 {
                mode |= 0o010;
            }
            if mode & 0o004 != 0 {
                mode |= 0o001;
            }
        } else {
            mode &= !0o111;
        }
        let _ = std::fs::set_permissions(&path, std::fs::Permissions::from_mode(mode));
    }
    #[cfg(windows)]
    let _ = core;
}

/// A connection came: a client, refused while the server ends or when its user isn't
/// allowed (server_accept).
pub fn accept(core: &mut Core, mut conn: ordos_platform::ipc::Connection) {
    if core.server.exit {
        conn.close();
        return;
    }
    let low = conn.low_trust;
    // The connection is read into the loop under its client's number (proc_add_peer's
    // event): the client is made first, then its connection started as that source.
    let c = client::create(core, None);
    let source = Source::Client(c).encode();
    if let Err(e) = conn.start(source, core.reactor.sender()) {
        crate::log_debug!("client {} can't be read ({e})", c.0);
        conn.close();
        client::lost(core, c);
        return;
    }
    if let Some(cl) = core.clients.get_mut(&c) {
        cl.peer = Some(peer::Peer::new(conn));
    }
    core.server.sources.insert(source, c);
    if low {
        if let Some(cl) = core.clients.get_mut(&c) {
            cl.flags |= CLIENT_LOWTRUST;
            cl.low_trust = true;
        }
        crate::log_debug!("client {} is below the server's integrity level", c.0);
    }
    if !acl::join(core, c) {
        if let Some(cl) = core.clients.get_mut(&c) {
            cl.exit_message = Some("access not allowed".to_string());
            cl.flags |= CLIENT_EXIT;
        }
    }
}

/// A signal (server_signal).
fn server_signal(core: &mut Core, sig: i32) {
    crate::log_debug!("server_signal: {sig}");
    match sig {
        signal::SIGINT | signal::SIGTERM => {
            core.server.exit = true;
            send_exit(core);
        }
        signal::SIGUSR1 => {
            if cfg!(windows) {
                // What a pane runs changed (its job told the naming thread).
                let sessions: Vec<SessionId> = core.sessions.keys().copied().collect();
                for s in sessions {
                    fns::status_session(core, s);
                }
            } else {
                seams::recreate_socket(core);
                update_socket(core);
            }
        }
        signal::SIGUSR2 if !cfg!(windows) => log::toggle("server"),
        _ => {}
    }
}

/// The program `words` runs as a log line names it: the first word of several, else the
/// shell.
fn pane_program(p: &crate::objects::Pane) -> String {
    if p.words.len() > 1 {
        p.words[0].clone()
    } else {
        p.shell.clone().unwrap_or_default()
    }
}

/// A child exited: its pane, if any, is dead and maybe gone, and its job hears
/// (server_child_exited).
pub fn child_exited(core: &mut Core, pid: u32, status: ExitStatus) {
    // A piece may take the exit first (EVENT_CHILD_EXITING's answer): roles keeps a
    // successor's asker, a pane's program too, running when the successor died before it was
    // up, and the pane isn't dead.
    let vetoes = core.registry.child_exiting.clone();
    for veto in vetoes {
        if veto(core, pid, status) {
            return;
        }
    }
    let pane = core
        .panes
        .values()
        .find(|p| p.pid == Some(pid))
        .map(|p| p.id);
    if let Some(wp) = pane {
        // Its instance keeps its screen; the move hears.
        core.raise(Event::PaneExited(wp));
        if let Some(p) = core.panes.get_mut(&wp) {
            p.status = status;
            p.flags |= crate::objects::pane::PANE_STATUSREADY;
        }
        let asks = seams::window_pane_asks_relaunch(core, wp);
        if asks && core.pane(wp).is_some_and(|p| p.pty.is_some()) {
            seams::input_parse_pane(core, wp);
        }
        let p = core.pane(wp).unwrap();
        let program = pane_program(p);
        let cwd = p.cwd.clone().unwrap_or_default();
        let closing = p.flags & crate::objects::pane::PANE_CLOSING != 0;
        let drew = p.flags & crate::objects::pane::PANE_DREW != 0;
        let message = if closing || (asks && drew) {
            // A pane asked to close, or relaunched onto a new release, is expected to end.
            None
        } else {
            match status {
                ExitStatus::Exited(code) if code != 0 => Some(format!(
                    "pane %{} ({program} in {cwd}) exited with status {code}",
                    wp.0
                )),
                ExitStatus::Signalled(sig) => Some(format!(
                    "pane %{} ({program} in {cwd}) ended by signal {sig}",
                    wp.0
                )),
                _ => None,
            }
        };
        if let Some(message) = message {
            let pane = format!("%{}", wp.0);
            let (what, key, n) = match status {
                ExitStatus::Exited(c) => ("pane exited", "status", c),
                ExitStatus::Signalled(s) => ("pane ended by signal", "signal", s),
            };
            let n = n.to_string();
            log::message(
                what,
                &[
                    ("pane", Some(&pane)),
                    ("program", Some(&program)),
                    ("dir", Some(&cwd)),
                    (key, Some(&n)),
                ],
            );
            add_message(core, &message);
        }
        crate::log_debug!("%{} exited", wp.0);
        if let Some(p) = core.panes.get_mut(&wp) {
            p.flags |= crate::objects::pane::PANE_EXITED;
        }
        if seams::window_pane_destroy_ready(core, wp) {
            fns::destroy_pane(core, wp, true);
        }
    }
    // Its program has ended: so has everything left in its job.
    seams::pane_job_end(core, pid);
    core.raise(Event::ChildExited { pid, status });
    seams::job_check_died(core, pid, status);
}

/// Adds a line to the message log, keeping message-limit of them (server_add_message).
pub fn add_message(core: &mut Core, text: &str) {
    crate::log_debug!("message: {text}");
    let num = core.server.message_next;
    core.server.message_next += 1;
    core.server.messages.push_back(Message {
        num,
        time: SystemTime::now(),
        text: text.to_string(),
    });
    let limit = seams::global_option_number(core, "message-limit").max(0) as u64;
    let next = core.server.message_next as u64;
    while let Some(m) = core.server.messages.front() {
        if m.num as u64 + limit >= next {
            break;
        }
        core.server.messages.pop_front();
    }
}

/// Marks a pane (server_set_marked).
pub fn set_marked(core: &mut Core, s: SessionId, index: u32, wp: PaneId) {
    let tab = core
        .session(s)
        .and_then(|s| s.winlink(index))
        .map(|wl| wl.tab);
    core.server.marked = tab.map(|tab| Marked {
        session: s,
        index,
        tab,
        pane: wp,
    });
}

/// Clears the mark (server_clear_marked).
pub fn clear_marked(core: &mut Core) {
    core.server.marked = None;
}

/// Whether this is the marked pane, and the mark still holds (server_is_marked).
pub fn is_marked(core: &Core, s: SessionId, index: u32, wp: PaneId) -> bool {
    match core.server.marked {
        Some(m) if m.session == s && m.index == index && m.pane == wp => check_marked(core),
        _ => false,
    }
}

/// Whether the marked pane is still where it was (server_check_marked).
pub fn check_marked(core: &Core) -> bool {
    let Some(m) = core.server.marked else {
        return false;
    };
    let Some(s) = core.session(m.session) else {
        return false;
    };
    let Some(wl) = s.winlink(m.index) else {
        return false;
    };
    wl.tab == m.tab && core.tab(m.tab).is_some_and(|t| t.panes.contains(&m.pane))
}

#[cfg(test)]
mod tests {
    use super::*;

    fn core() -> Core {
        Core::new(ordos_platform::reactor::Reactor::new())
    }

    #[test]
    fn streams_start_at_three() {
        let mut s = State::default();
        assert_eq!(s.next_stream(), 3);
        assert_eq!(s.next_stream(), 4);
    }

    #[test]
    fn the_mark_needs_its_session_tab_and_pane() {
        let core = core();
        assert!(!check_marked(&core));
        assert!(!is_marked(&core, SessionId(0), 0, PaneId(0)));
    }
}
