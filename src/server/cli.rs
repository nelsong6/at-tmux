//! The command role's process (client.c): connects to the world's server, starting it if
//! the command needs one, identifies itself, sends the person's command line as typed
//! requests, and then either prints what comes back and exits with its status, or, once
//! attached, relays its terminal both ways until it is detached.
//!
//! The C ran this on libevent; here a thread reads the server's frames, another reads
//! stdin when it is relayed or read as a file, and the main thread handles both in order.

use super::client::flags::*;
use super::proto::{self, *};
use super::start::Options;
use std::collections::BTreeMap;
use std::io::{Read, Write};
use std::sync::mpsc::{self, Receiver, Sender};
use std::sync::{Arc, Mutex};
use std::time::{Duration, Instant};

/// Set in a server's environment by the client that starts it: it says on its stdout when
/// it listens, and ends with its last session.
pub const LAUNCHED_ENV: &str = "ORDOS_LAUNCHED";
/// What a launched server writes when it listens.
const LISTENING: &str = "listening";
/// Seconds a client waits to hear from the server before saying so (CLIENT_ANSWER_WAIT).
const ANSWER_WAIT: u64 = 10;

/// The launched server says it listens: one line on its stdout, which then closes.
pub fn say_listening() {
    let mut out = std::io::stdout();
    let _ = writeln!(out, "{LISTENING}");
    let _ = out.flush();
}

/// Why a client ended (client_exitreason).
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum ExitReason {
    None,
    Detached,
    DetachedHup,
    LostTty,
    Terminated,
    LostServer,
    Exited,
    ServerExited,
    Message(String),
}

/// The text for why a client ended (client_exit_message).
pub fn exit_message(reason: &ExitReason, session: Option<&str>) -> String {
    match reason {
        ExitReason::None => "unknown reason".into(),
        ExitReason::Detached => match session {
            Some(s) => format!("detached (from session {s})"),
            None => "detached".into(),
        },
        ExitReason::DetachedHup => match session {
            Some(s) => format!("detached and SIGHUP (from session {s})"),
            None => "detached and SIGHUP".into(),
        },
        ExitReason::LostTty => "lost tty".into(),
        ExitReason::Terminated => "terminated".into(),
        ExitReason::LostServer => "server exited unexpectedly".into(),
        ExitReason::Exited => "exited".into(),
        ExitReason::ServerExited => "server exited".into(),
        ExitReason::Message(m) => m.clone(),
    }
}

/// What reaches the main thread.
enum Ev {
    Frame(Frame),
    /// The server's connection ended.
    Lost,
    /// A signal (or console event) to the client.
    Signal(i32),
    /// The terminal's size changed.
    Resize,
}

/// The connection's sending half, shared with the threads that relay stdin.
#[derive(Clone)]
struct Out {
    w: Arc<Mutex<Box<dyn Write + Send>>>,
}

impl Out {
    fn send(&self, kind: u32, payload: &[u8]) -> bool {
        crate::log_debug!("sending message {kind} to peer ({} bytes)", payload.len());
        let frame = proto::encode(kind, std::process::id(), payload);
        let mut w = self.w.lock().unwrap_or_else(|e| e.into_inner());
        w.write_all(&frame).and_then(|_| w.flush()).is_ok()
    }
}

/// A file the server opened through this client (the client's struct client_file).
enum ClientFile {
    Write(Box<dyn Write>),
    /// Stdin read on a thread; the flag stops what it sends once cancelled.
    Reading(Arc<std::sync::atomic::AtomicBool>),
}

struct Client {
    out: Out,
    flags: u64,
    shell_command: Option<String>,
    attached: bool,
    exit_flag: bool,
    exit_val: i32,
    exit_type: u32,
    exit_reason: ExitReason,
    exit_session: Option<String>,
    exec: Option<(String, String)>,
    files: BTreeMap<i32, ClientFile>,
    relay: Option<Relay>,
    done: bool,
    tx: Sender<Ev>,
}

/// The client (client_main): the exit status it ends with.
pub fn main(o: Options, path: String) -> i32 {
    super::log::set_socket(&path);
    let mut flags = o.flags;
    if flags & CLIENT_CONTROL != 0 {
        eprintln!("control mode (-C) is not part of this build");
        return 1;
    }
    if start_utf8() {
        flags |= CLIENT_UTF8;
    }
    // The first command, parsed here, so a mistake is told before any server is reached.
    // While the bridge stays (PLAN section 4) it is sent as the words, which the C's server
    // reads too, so a world whose move hasn't finished keeps its typed commands; with the
    // bridge it goes back to the typed requests (encode_command).
    let mut payload = None;
    if o.shell_command.is_some() || o.words.is_empty() {
        flags |= CLIENT_STARTSERVER;
        if o.shell_command.is_none() {
            payload = Some(super::dispatch::encode_argv(&[]));
        }
    } else {
        match crate::command::parse::words_to_requests(&o.words) {
            Ok(requests) => {
                if requests.iter().any(super::seams::request_starts_server) {
                    flags |= CLIENT_STARTSERVER;
                }
                payload = Some(super::dispatch::encode_argv(&o.words));
            }
            Err(e) => {
                eprintln!("{e}");
                return 1;
            }
        }
    }
    super::log::open("client");
    crate::log_debug!("flags are {flags:#x}");

    let (reader, writer) = match connect(&path, flags, &o) {
        Ok(h) => h,
        Err(e) => {
            match e.kind() {
                std::io::ErrorKind::ConnectionRefused | std::io::ErrorKind::NotFound => {
                    eprintln!("no server running on {path}")
                }
                std::io::ErrorKind::ResourceBusy => {
                    eprintln!("{path} is running but not answering")
                }
                _ => eprintln!("error connecting to {path} ({e})"),
            }
            return 1;
        }
    };
    let (tx, rx) = mpsc::channel();
    spawn_reader(reader, tx.clone());
    super::seams::client_signals(tx_signal(tx.clone()));

    let mut c = Client {
        out: Out {
            w: Arc::new(Mutex::new(writer)),
        },
        flags,
        shell_command: o.shell_command.clone(),
        attached: false,
        exit_flag: false,
        exit_val: 0,
        exit_type: 0,
        exit_reason: ExitReason::None,
        exit_session: None,
        exec: None,
        files: BTreeMap::new(),
        relay: None,
        done: false,
        tx: tx.clone(),
    };
    send_identify(&c, &o);
    match payload {
        Some(p) => {
            if p.len() > MAX_PAYLOAD {
                eprintln!("command too long");
                return 1;
            }
            if !c.out.send(MSG_COMMAND, &p) {
                eprintln!("failed to send command");
                return 1;
            }
        }
        None => {
            c.out.send(MSG_SHELL, &[]);
        }
    }

    // A client that hears nothing says so, and goes on waiting.
    let mut answer_by = Some(Instant::now() + Duration::from_secs(ANSWER_WAIT));
    while !c.done {
        let ev = match answer_by {
            Some(at) => match rx.recv_timeout(at.saturating_duration_since(Instant::now())) {
                Ok(ev) => ev,
                Err(mpsc::RecvTimeoutError::Timeout) => {
                    eprintln!("{path} has not answered for {ANSWER_WAIT} seconds, still waiting");
                    answer_by = None;
                    continue;
                }
                Err(_) => break,
            },
            None => match rx.recv() {
                Ok(ev) => ev,
                Err(_) => break,
            },
        };
        match ev {
            Ev::Frame(f) => {
                answer_by = None;
                if c.attached {
                    dispatch_attached(&mut c, f);
                } else {
                    dispatch_wait(&mut c, f);
                }
            }
            Ev::Lost => {
                if !c.exit_flag {
                    c.exit_reason = ExitReason::LostServer;
                    c.exit_val = 1;
                    super::seams::client_server_lost();
                }
                c.done = true;
            }
            Ev::Signal(sig) => signal(&mut c, sig),
            Ev::Resize => {
                if c.attached {
                    send_resize(&c);
                }
            }
        }
    }
    if let Some(r) = c.relay.take() {
        r.stop();
    }
    if c.exit_type == MSG_EXEC {
        if let Some((cmd, shell)) = c.exec.take() {
            client_exec(&shell, &cmd, c.flags & CLIENT_LOGIN != 0);
        }
    }
    if c.attached {
        if c.exit_reason != ExitReason::None {
            println!(
                "[{}]",
                exit_message(&c.exit_reason, c.exit_session.as_deref())
            );
        }
        if c.exit_type == MSG_DETACHKILL {
            super::seams::hangup_parent();
        }
    } else if c.exit_reason != ExitReason::None {
        eprintln!(
            "{}",
            exit_message(&c.exit_reason, c.exit_session.as_deref())
        );
    }
    let _ = std::io::stdout().flush();
    c.exit_val
}

fn tx_signal(tx: Sender<Ev>) -> Box<dyn Fn(i32) + Send> {
    Box::new(move |sig| {
        let ev = if sig == super::signal::SIGWINCH {
            Ev::Resize
        } else {
            Ev::Signal(sig)
        };
        let _ = tx.send(ev);
    })
}

/// The locale says UTF-8, or ORDOS is set (tmux_main).
fn start_utf8() -> bool {
    super::start::utf8_environment()
}

/// Reads the server's frames into the main thread until the connection ends.
fn spawn_reader(mut r: Box<dyn Read + Send>, tx: Sender<Ev>) {
    std::thread::spawn(move || {
        let mut d = Decoder::default();
        let mut buf = vec![0u8; 65536];
        loop {
            let n = match r.read(&mut buf) {
                Ok(0) | Err(_) => break,
                Ok(n) => n,
            };
            d.push(&buf[..n]);
            loop {
                match d.next() {
                    Ok(Some(f)) => {
                        if tx.send(Ev::Frame(f)).is_err() {
                            return;
                        }
                    }
                    Ok(None) => break,
                    Err(_) => {
                        let _ = tx.send(Ev::Lost);
                        return;
                    }
                }
            }
        }
        let _ = tx.send(Ev::Lost);
    });
}

type Halves = (Box<dyn Read + Send>, Box<dyn Write + Send>);

fn open(path: &str) -> std::io::Result<Halves> {
    let f = ordos_platform::ipc::connect(path)?;
    let w = f.try_clone()?;
    Ok((Box::new(f), Box::new(w)))
}

/// Connects to the server, starting it when the command needs one (client_connect): the
/// server is started detached and says when it listens; one that loses a race to another
/// client's server leaves that one to connect to.
fn connect(path: &str, flags: u64, o: &Options) -> std::io::Result<Halves> {
    crate::log_debug!("connecting to server label {path}");
    match open(path) {
        Ok(h) => return Ok(h),
        Err(e) => {
            let refused = matches!(
                e.kind(),
                std::io::ErrorKind::ConnectionRefused | std::io::ErrorKind::NotFound
            );
            if !refused || flags & CLIENT_NOSTARTSERVER != 0 || flags & CLIENT_STARTSERVER == 0 {
                return Err(e);
            }
        }
    }
    crate::log_debug!("connect failed, starting server");
    if !launch_server(path, o) {
        crate::log_debug!("the server didn't say it listens");
    }
    open(path).inspect_err(|_| crate::log_debug!("no server to connect to"))
}

/// Starts a server detached and waits for it to say it listens, or end: the platform's launch
/// (win32_launch_server), whose server inherits nothing of this process's but the pipe it says
/// so on (ORDOS_LISTENING, which roles' listening answers). A plain spawn handed the server
/// every inheritable handle, the client's own stdout and stderr among them, so a shell reading
/// the client's output waited on the server's end too.
fn launch_server(path: &str, o: &Options) -> bool {
    match ordos_platform::process::launch_server(path, &o.config_files, !o.config_named) {
        Ok(()) => true,
        Err(e) => {
            crate::log_debug!("launching the server: {e}");
            false
        }
    }
}

/// The terminal name the client runs in (ttyname): `CON` for a Windows console.
fn tty_name() -> String {
    use std::io::IsTerminal;
    if !std::io::stdin().is_terminal() {
        return String::new();
    }
    if cfg!(windows) {
        return "CON".into();
    }
    std::fs::read_link("/proc/self/fd/0")
        .map(|p| p.display().to_string())
        .unwrap_or_default()
}

/// Identifies the client to the server (client_send_identify).
fn send_identify(c: &Client, o: &Options) {
    use std::io::IsTerminal;
    let out = &c.out;
    let cwd = super::start::find_cwd()
        .or_else(super::start::find_home)
        .map(|p| p.display().to_string())
        .unwrap_or_else(|| {
            if cfg!(windows) {
                "C:\\".into()
            } else {
                "/".into()
            }
        });
    let term = std::env::var("TERM").unwrap_or_else(|_| {
        if cfg!(windows) {
            "xterm-256color".into()
        } else {
            String::new()
        }
    });
    let terminal = std::io::stdin().is_terminal();
    let features = super::seams::tty_features(&o.feature_names);
    out.send(MSG_IDENTIFY_LONGFLAGS, &c.flags.to_le_bytes());
    out.send(MSG_IDENTIFY_LONGFLAGS, &c.flags.to_le_bytes());
    out.send(MSG_IDENTIFY_TERM, &to_c_string(&term));
    out.send(MSG_IDENTIFY_FEATURES, &features.to_le_bytes());
    out.send(MSG_IDENTIFY_TTYNAME, &to_c_string(&tty_name()));
    out.send(MSG_IDENTIFY_CWD, &to_c_string(&cwd));
    if terminal && !term.is_empty() {
        if let Some(caps) = ordos_platform::terminfo::capabilities(&term) {
            for (name, value) in caps {
                out.send(
                    MSG_IDENTIFY_TERMINFO,
                    &to_c_string(&format!("{name}={value}")),
                );
            }
        }
    }
    if terminal {
        out.send(MSG_IDENTIFY_STDIN, &[]);
    }
    out.send(MSG_IDENTIFY_STDOUT, &[]);
    out.send(
        MSG_IDENTIFY_CLIENTPID,
        &(std::process::id() as i32).to_le_bytes(),
    );
    for (k, v) in std::env::vars_os() {
        let var = format!("{}={}", k.to_string_lossy(), v.to_string_lossy());
        if var.len() + 1 > MAX_IMSGSIZE - HEADER {
            continue;
        }
        out.send(MSG_IDENTIFY_ENVIRON, &to_c_string(&var));
    }
    out.send(MSG_IDENTIFY_DONE, &[]);
    if terminal {
        send_resize(c);
    }
}

/// The terminal's size: the server has no terminal of its own to ask (client_send_resize).
fn send_resize(c: &Client) {
    let (cols, rows) = super::seams::terminal_size().unwrap_or((80, 24));
    c.out.send(MSG_RESIZE, &resize_data(cols, rows));
}

/// A signal to the client (client_signal).
fn signal(c: &mut Client, sig: i32) {
    use super::signal::*;
    crate::log_debug!("client_signal: {sig}");
    if !c.attached {
        if sig == SIGTERM || sig == SIGHUP {
            c.done = true;
        }
        return;
    }
    match sig {
        SIGHUP => {
            c.exit_reason = ExitReason::LostTty;
            c.exit_val = 1;
            c.out.send(MSG_EXITING, &[]);
        }
        SIGTERM => {
            c.exit_reason = ExitReason::Terminated;
            c.exit_val = 1;
            c.out.send(MSG_EXITING, &[]);
        }
        SIGCONT => {
            c.out.send(MSG_WAKEUP, &[]);
        }
        _ => {}
    }
}

/// MSG_EXIT's value and message (client_dispatch_exit_message).
fn exit_payload(c: &mut Client, data: &[u8]) {
    if !data.is_empty() && data.len() < 4 {
        super::log::fatalx("bad MSG_EXIT size");
    }
    if let Some(v) = get_i32(data) {
        c.exit_val = v;
    }
    if data.len() > 4 {
        let m = &data[4..];
        let end = m.iter().position(|&b| b == 0).unwrap_or(m.len() - 1);
        c.exit_reason = ExitReason::Message(String::from_utf8_lossy(&m[..end]).into_owned());
    }
}

/// Exits once every file is written (client_exit_flushed): writes here are made as they
/// come, so none is ever left.
fn exit_flushed(c: &mut Client) {
    c.done = true;
}

/// Frames before the client is attached (client_dispatch_wait).
fn dispatch_wait(c: &mut Client, f: Frame) {
    match f.kind {
        MSG_EXIT | MSG_SHUTDOWN => {
            exit_payload(c, &f.data);
            c.exit_flag = true;
            exit_flushed(c);
        }
        MSG_READY => {
            if !f.data.is_empty() {
                super::log::fatalx("bad MSG_READY size");
            }
            c.attached = true;
            c.relay = Relay::start(c.out.clone());
            // A resize seen before now was dropped: send the size it has now.
            send_resize(c);
        }
        MSG_FLAGS => set_flags(c, &f.data),
        MSG_SHELL => {
            let Some(shell) = c_string(&f.data) else {
                super::log::fatalx("bad MSG_SHELL string")
            };
            let cmd = c.shell_command.clone().unwrap_or_default();
            client_exec(&shell, &cmd, c.flags & CLIENT_LOGIN != 0);
        }
        MSG_DETACH | MSG_DETACHKILL => {
            c.out.send(MSG_EXITING, &[]);
        }
        MSG_EXITED => c.done = true,
        MSG_READ_OPEN => read_open(c, &f.data),
        MSG_READ_CANCEL => read_cancel(c, &f.data),
        MSG_WRITE_OPEN => write_open(c, &f.data),
        MSG_WRITE => write_data(c, &f.data),
        MSG_WRITE_CLOSE => write_close(c, &f.data),
        MSG_OLDSTDERR | MSG_OLDSTDIN | MSG_OLDSTDOUT => {
            eprintln!("server version is too old for client");
            c.done = true;
        }
        _ => {}
    }
}

fn set_flags(c: &mut Client, data: &[u8]) {
    let Some(f) = (data.len() == 8).then(|| get_u64(data)).flatten() else {
        super::log::fatalx("bad MSG_FLAGS string")
    };
    c.flags = f;
    crate::log_debug!("new flags are {f:#x}");
}

/// Frames once attached (client_dispatch_attached).
fn dispatch_attached(c: &mut Client, f: Frame) {
    match f.kind {
        MSG_FLAGS => set_flags(c, &f.data),
        MSG_DETACH | MSG_DETACHKILL => {
            let Some(s) = c_string(&f.data) else {
                super::log::fatalx("bad MSG_DETACH string")
            };
            c.exit_session = Some(s);
            c.exit_type = f.kind;
            c.exit_reason = if f.kind == MSG_DETACHKILL {
                ExitReason::DetachedHup
            } else {
                ExitReason::Detached
            };
            c.out.send(MSG_EXITING, &[]);
        }
        MSG_EXEC => {
            let d = &f.data;
            let first = d.iter().position(|&b| b == 0);
            let ok = d.last() == Some(&0) && first.is_some_and(|i| i + 1 != d.len());
            if !ok {
                super::log::fatalx("bad MSG_EXEC string");
            }
            let i = first.unwrap();
            let cmd = String::from_utf8_lossy(&d[..i]).into_owned();
            let shell = c_string(&d[i + 1..]).unwrap_or_default();
            c.exec = Some((cmd, shell));
            c.exit_type = MSG_EXEC;
            c.out.send(MSG_EXITING, &[]);
        }
        MSG_EXIT => {
            exit_payload(c, &f.data);
            if c.exit_reason == ExitReason::None {
                c.exit_reason = ExitReason::Exited;
            }
            c.out.send(MSG_EXITING, &[]);
        }
        MSG_EXITED => {
            if !f.data.is_empty() {
                super::log::fatalx("bad MSG_EXITED size");
            }
            c.done = true;
        }
        MSG_SHUTDOWN => {
            if !f.data.is_empty() {
                super::log::fatalx("bad MSG_SHUTDOWN size");
            }
            c.out.send(MSG_EXITING, &[]);
            c.exit_reason = ExitReason::ServerExited;
            c.exit_val = 1;
        }
        MSG_SUSPEND => {
            if !f.data.is_empty() {
                super::log::fatalx("bad MSG_SUSPEND size");
            }
            // No suspend on Windows; elsewhere the platform stops this process.
            if let Some(r) = c.relay.as_ref() {
                r.raw(false);
            }
            super::seams::suspend_self();
            if let Some(r) = c.relay.as_ref() {
                r.raw(true);
            }
        }
        MSG_LOCK => {
            let Some(cmd) = c_string(&f.data) else {
                super::log::fatalx("bad MSG_LOCK string")
            };
            if let Some(r) = c.relay.as_ref() {
                r.raw(false);
            }
            run_system(&cmd);
            if let Some(r) = c.relay.as_ref() {
                r.raw(true);
            }
            c.out.send(MSG_UNLOCK, &[]);
        }
        MSG_TTY_OUTPUT => {
            if let Some(r) = c.relay.as_mut() {
                r.output(&f.data);
            }
        }
        _ => {}
    }
}

/// system(3): a command line run by the platform's shell, waited for.
fn run_system(cmd: &str) {
    let status = if cfg!(windows) {
        std::process::Command::new("cmd").args(["/C", cmd]).status()
    } else {
        std::process::Command::new("/bin/sh")
            .args(["-c", cmd])
            .status()
    };
    let _ = status;
}

/// Runs -c's command in the shell instead of exiting (client_exec).
fn client_exec(shell: &str, cmd: &str, login: bool) -> ! {
    // The world's shell runs it (ORD-109), whatever the server named: an older server names
    // the PC's shell, which the world no longer starts.
    let _ = login;
    crate::log_debug!("shell {shell}, command {cmd}");
    let words = crate::world_shell::line_words(cmd);
    let mut command = std::process::Command::new(&words[0]);
    command
        .args(&words[1..])
        .env("SHELL", crate::world_shell::link());
    #[cfg(unix)]
    {
        use std::os::unix::process::CommandExt;
        let err = command.exec();
        super::log::fatal(&format!("execl failed: {err}"));
    }
    #[cfg(windows)]
    {
        let code = command.status().map_or(1, |s| s.code().unwrap_or(1));
        std::process::exit(code);
    }
}

/// The server writes a file through this client (file_write_open): stdout, stderr or a
/// path, told back as ready or why not.
fn write_open(c: &mut Client, data: &[u8]) {
    let Some(m) = FileOpen::decode(data, true) else {
        super::log::fatalx("bad MSG_WRITE_OPEN size")
    };
    crate::log_debug!("open write file {} {}", m.stream, m.path);
    let mut error = 0;
    if c.files.contains_key(&m.stream) {
        error = super::file::EBADF;
    } else {
        let file: Result<Box<dyn Write>, i32> = match m.fd {
            -1 => {
                let append = m.flags.unwrap_or(0) & O_APPEND != 0;
                std::fs::OpenOptions::new()
                    .write(true)
                    .create(true)
                    .append(append)
                    .open(&m.path)
                    .map(|f| Box::new(f) as Box<dyn Write>)
                    .map_err(|e| super::file::errno_of(&e))
            }
            1 => Ok(Box::new(std::io::stdout())),
            2 => Ok(Box::new(std::io::stderr())),
            _ => Err(super::file::EBADF),
        };
        match file {
            Ok(f) => {
                c.files.insert(m.stream, ClientFile::Write(f));
            }
            Err(e) => error = e,
        }
    }
    c.out.send(MSG_WRITE_READY, &stream_error(m.stream, error));
}

/// Data to write (file_write_data).
fn write_data(c: &mut Client, data: &[u8]) {
    let Some(stream) = get_i32(data) else {
        super::log::fatalx("bad MSG_WRITE size")
    };
    let Some(ClientFile::Write(f)) = c.files.get_mut(&stream) else {
        super::log::fatalx("unknown stream number")
    };
    crate::log_debug!("write {} to file {stream}", data.len() - 4);
    let _ = f.write_all(&data[4..]);
    let _ = f.flush();
}

/// A written file is done (file_write_close).
fn write_close(c: &mut Client, data: &[u8]) {
    if data.len() != 4 {
        super::log::fatalx("bad MSG_WRITE_CLOSE size");
    }
    let stream = get_i32(data).unwrap();
    if c.files.remove(&stream).is_none() {
        super::log::fatalx("unknown stream number");
    }
    crate::log_debug!("close file {stream}");
}

/// The server reads a file or stdin through this client (file_read_open): a file is sent
/// whole, then done; stdin as it comes, on a thread, since it may never end.
fn read_open(c: &mut Client, data: &[u8]) {
    let Some(m) = FileOpen::decode(data, false) else {
        super::log::fatalx("bad MSG_READ_OPEN size")
    };
    crate::log_debug!("open read file {} {}", m.stream, m.path);
    let done = |c: &Client, error: i32| {
        c.out.send(MSG_READ_DONE, &stream_error(m.stream, error));
    };
    if c.files.contains_key(&m.stream) {
        return done(c, super::file::EBADF);
    }
    let piece = MAX_IMSGSIZE - HEADER - 4;
    match m.fd {
        -1 => match std::fs::read(&m.path) {
            Ok(bytes) => {
                for chunk in bytes.chunks(piece) {
                    c.out.send(MSG_READ, &stream_data(m.stream, chunk));
                }
                done(c, 0);
            }
            Err(e) => done(c, super::file::errno_of(&e)),
        },
        0 => {
            let cancelled = Arc::new(std::sync::atomic::AtomicBool::new(false));
            c.files
                .insert(m.stream, ClientFile::Reading(cancelled.clone()));
            let out = c.out.clone();
            let stream = m.stream;
            std::thread::spawn(move || {
                use std::sync::atomic::Ordering;
                let mut stdin = std::io::stdin();
                let mut buf = vec![0u8; piece];
                let error = loop {
                    match stdin.read(&mut buf) {
                        Ok(0) => break 0,
                        Ok(n) => {
                            if cancelled.load(Ordering::Relaxed) {
                                return;
                            }
                            crate::log_debug!("read {n} from file {stream}");
                            if !out.send(MSG_READ, &stream_data(stream, &buf[..n])) {
                                return;
                            }
                        }
                        Err(e) if e.kind() == std::io::ErrorKind::Interrupted => continue,
                        Err(_) => break super::file::EIO,
                    }
                };
                if !cancelled.load(Ordering::Relaxed) {
                    out.send(MSG_READ_DONE, &stream_error(stream, error));
                }
            });
        }
        _ => done(c, super::file::EBADF),
    }
}

/// The server stops a read (file_read_cancel): it is told done, and stdin's thread sends
/// nothing more.
fn read_cancel(c: &mut Client, data: &[u8]) {
    if data.len() != 4 {
        super::log::fatalx("bad MSG_READ_CANCEL size");
    }
    let stream = get_i32(data).unwrap();
    let Some(f) = c.files.remove(&stream) else {
        super::log::fatalx("unknown stream number")
    };
    crate::log_debug!("cancel file {stream}");
    if let ClientFile::Reading(flag) = f {
        flag.store(true, std::sync::atomic::Ordering::Relaxed);
    }
    c.out.send(MSG_READ_DONE, &stream_error(stream, 0));
}

/// The scanner's states over what goes to the terminal (enum client_relay_state).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum RelayState {
    Ground,
    Escape,
    EscapeInter,
    Csi,
    String,
    StringEscape,
}

/// The most a string is held for; past it, it goes as it is (CLIENT_RELAY_MAX).
const RELAY_MAX: usize = 64 * 1024 * 1024;
/// A write that blocks this long is slow (CLIENT_RELAY_SLOW), told at most every second.
const RELAY_SLOW: Duration = Duration::from_millis(25);
const RELAY_TOLD_EVERY: Duration = Duration::from_millis(1000);

/// Holds output until the end of the last whole escape sequence, so each reaches the
/// terminal in one write (TMUX-240): a console writing to the terminal between two writes
/// (a cursor position request) would otherwise land inside a sequence.
#[derive(Default)]
pub struct RelayScanner {
    state: Option<RelayState>,
    osc: bool,
    held: Vec<u8>,
    reported: bool,
}

impl RelayScanner {
    /// Moves over one byte; true when it leaves the scanner in ground (client_relay_scan).
    fn scan(&mut self, ch: u8) -> bool {
        use RelayState::*;
        let state = self.state.unwrap_or(Ground);
        let (next, done) = match state {
            Ground => {
                if ch == 0x1b {
                    (Escape, false)
                } else {
                    (Ground, true)
                }
            }
            Escape => match ch {
                b'[' => (Csi, false),
                b'P' | b']' | b'X' | b'^' | b'_' => {
                    self.osc = ch == b']';
                    (String, false)
                }
                0x1b => (Escape, false),
                0x18 | 0x1a => (Ground, true),
                0x20..=0x2f => (EscapeInter, false),
                _ => (Ground, true),
            },
            EscapeInter => match ch {
                0x20..=0x2f => (EscapeInter, false),
                0x1b => (Escape, false),
                _ => (Ground, true),
            },
            Csi => match ch {
                0x40..=0x7e => (Ground, true),
                0x1b => (Escape, false),
                0x18 | 0x1a => (Ground, true),
                _ => (Csi, false),
            },
            String => {
                if ch == 0x1b {
                    (StringEscape, false)
                } else if (ch == 0x07 && self.osc) || ch == 0x18 || ch == 0x1a {
                    (Ground, true)
                } else {
                    (String, false)
                }
            }
            StringEscape => {
                if ch == b'\\' {
                    (Ground, true)
                } else {
                    // An ESC that isn't ST ends the string and starts a sequence.
                    self.state = Some(Escape);
                    return self.scan(ch);
                }
            }
        };
        self.state = Some(next);
        done
    }

    /// Takes bytes from the server; returns what can be written now, whole.
    pub fn push(&mut self, bytes: &[u8]) -> Vec<u8> {
        let before = self.held.len();
        let mut complete = 0;
        for (i, &b) in bytes.iter().enumerate() {
            if self.scan(b) {
                complete = before + i + 1;
            }
        }
        self.held.extend_from_slice(bytes);
        if self.held.len() - complete > RELAY_MAX {
            if !self.reported {
                super::log::message(
                    "a sequence went to the console in pieces",
                    &[("limit", Some(&RELAY_MAX.to_string()))],
                );
                self.reported = true;
            }
            complete = self.held.len();
        }
        self.held.drain(..complete).collect()
    }

    /// What is held, as it came, and back to ground.
    pub fn flush(&mut self) -> Vec<u8> {
        self.state = None;
        std::mem::take(&mut self.held)
    }
}

/// An attached client's terminal relayed both ways: the server's output to stdout, stdin
/// to the server (client_start_tty_relay, client_stop_tty_relay).
struct Relay {
    scanner: RelayScanner,
    running: Arc<std::sync::atomic::AtomicBool>,
    slow: SlowWrites,
    refused: bool,
}

#[derive(Default)]
struct SlowWrites {
    told: Option<Instant>,
    worst: Duration,
    slow: u32,
    bytes: usize,
}

impl Relay {
    fn start(out: Out) -> Option<Relay> {
        super::seams::terminal_raw(true);
        let running = Arc::new(std::sync::atomic::AtomicBool::new(true));
        let r2 = running.clone();
        std::thread::spawn(move || {
            let mut buf = [0u8; 8192];
            while r2.load(std::sync::atomic::Ordering::Relaxed) {
                match ordos_platform::tty::read_stdin(&mut buf) {
                    Ok(0) | Err(_) => break,
                    Ok(n) => {
                        if !out.send(MSG_TTY_INPUT, &buf[..n]) {
                            break;
                        }
                    }
                }
            }
        });
        Some(Relay {
            scanner: RelayScanner::default(),
            running,
            slow: SlowWrites::default(),
            refused: false,
        })
    }

    fn raw(&self, on: bool) {
        super::seams::terminal_raw(on);
    }

    /// The server's bytes, written up to the end of the last whole sequence.
    fn output(&mut self, bytes: &[u8]) {
        let now = self.scanner.push(bytes);
        if !now.is_empty() {
            self.write(&now);
        }
    }

    /// Writes to the console, timing it (client_relay_write, client_relay_timed).
    fn write(&mut self, data: &[u8]) {
        let started = Instant::now();
        let mut out = std::io::stdout().lock();
        if let Err(e) = out.write_all(data).and_then(|_| out.flush()) {
            if !self.refused {
                super::log::message(
                    "the console refused output",
                    &[
                        ("of", Some(&data.len().to_string())),
                        ("error", Some(&e.to_string())),
                    ],
                );
                self.refused = true;
            }
        }
        let took = started.elapsed();
        let s = &mut self.slow;
        if took >= RELAY_SLOW {
            s.slow += 1;
            s.bytes += data.len();
            s.worst = s.worst.max(took);
        }
        let now = Instant::now();
        if s.slow == 0 || s.told.is_some_and(|t| now - t < RELAY_TOLD_EVERY) {
            return;
        }
        super::log::message(
            "the terminal was slow to take the console's output",
            &[
                ("writes", Some(&s.slow.to_string())),
                ("worst_ms", Some(&s.worst.as_millis().to_string())),
                ("bytes", Some(&s.bytes.to_string())),
            ],
        );
        *s = SlowWrites {
            told: Some(now),
            ..Default::default()
        };
    }

    /// Stops relaying: what is held goes as it came, the terminal is put back.
    fn stop(mut self) {
        self.running
            .store(false, std::sync::atomic::Ordering::Relaxed);
        super::seams::cancel_stdin_read();
        let rest = self.scanner.flush();
        if !rest.is_empty() {
            self.write(&rest);
        }
        super::seams::terminal_raw(false);
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn output_waits_for_the_end_of_a_sequence() {
        let mut s = RelayScanner::default();
        assert_eq!(s.push(b"ab\x1b[3"), b"ab");
        assert_eq!(s.push(b"1m"), b"\x1b[31m");
        assert_eq!(s.push(b"\x1b]8;;http://x\x07z"), b"\x1b]8;;http://x\x07z");
        assert_eq!(s.push(b"\x1bP1;2q#0"), b"");
        assert_eq!(s.push(b"~\x1b\\"), b"\x1bP1;2q#0~\x1b\\");
        // An ESC in a string that isn't ST starts a sequence.
        assert_eq!(s.push(b"\x1b_Gx\x1b[1m"), b"\x1b_Gx\x1b[1m");
        // A cancel ends any sequence.
        assert_eq!(s.push(b"\x1b[12\x18"), b"\x1b[12\x18");
        assert_eq!(s.push(b"\x1b(B"), b"\x1b(B");
        assert_eq!(s.push(b"\x1b"), b"");
        assert_eq!(s.flush(), b"\x1b");
    }

    #[test]
    fn exit_messages() {
        assert_eq!(
            exit_message(&ExitReason::Detached, Some("main")),
            "detached (from session main)"
        );
        assert_eq!(
            exit_message(&ExitReason::DetachedHup, None),
            "detached and SIGHUP"
        );
        assert_eq!(
            exit_message(&ExitReason::LostServer, None),
            "server exited unexpectedly"
        );
        assert_eq!(exit_message(&ExitReason::Message("x".into()), None), "x");
    }
}
