//! Files through a client (file.c, the server's half): what a command prints to a
//! command client's stdout and stderr, and files read and written in the client's
//! process and folder (`config load`, `buffer load`/`save` from a second client, `-` for
//! its stdin or stdout). An attached client, or none, has its files read and written by
//! the server itself. The client's half is in cli.rs.

use super::client::flags::*;
use super::proto::{self, *};
use crate::ids::*;
use crate::Core;

pub const ENOENT: i32 = 2;
pub const EINTR: i32 = 4;
pub const EIO: i32 = 5;
pub const E2BIG: i32 = 7;
pub const EBADF: i32 = 9;
pub const ENOMEM: i32 = 12;
pub const EACCES: i32 = 13;
pub const EINVAL: i32 = 22;

/// The C library's text for an error number (strerror), as this OS's says it.
pub fn strerror(e: i32) -> String {
    let unix = !cfg!(windows);
    match e {
        0 => "Success",
        ENOENT => "No such file or directory",
        EINTR if unix => "Interrupted system call",
        EINTR => "Interrupted function call",
        EIO => "Input/output error",
        E2BIG if unix => "Argument list too long",
        E2BIG => "Arg list too long",
        EBADF => "Bad file descriptor",
        ENOMEM if unix => "Cannot allocate memory",
        ENOMEM => "Not enough space",
        EACCES => "Permission denied",
        EINVAL => "Invalid argument",
        _ => return format!("Unknown error {e}"),
    }
    .to_string()
}

/// An I/O error as the error number the C would have had.
pub fn errno_of(e: &std::io::Error) -> i32 {
    use std::io::ErrorKind::*;
    match e.kind() {
        NotFound => ENOENT,
        PermissionDenied => EACCES,
        InvalidInput => EINVAL,
        OutOfMemory => ENOMEM,
        Interrupted => EINTR,
        _ => EIO,
    }
}

/// What a file's owner is told: as data arrives (`closed` false) and once when it is done.
/// It is given the file's buffer, which it may drain.
pub type FileCb = Box<dyn FnMut(&mut Core, FileDone<'_>)>;

pub struct FileDone<'a> {
    pub client: Option<ClientId>,
    pub path: &'a str,
    pub error: i32,
    pub closed: bool,
    pub buffer: &'a mut Vec<u8>,
}

/// A file (struct client_file), kept by its client and stream.
pub struct ClientFile {
    pub client: Option<ClientId>,
    pub stream: i32,
    pub path: String,
    pub buffer: Vec<u8>,
    pub error: i32,
    pub closed: bool,
    pub references: u32,
    pub cb: Option<FileCb>,
}

/// A file's key: its client (None for one the server handles alone) and stream.
pub type FileKey = (Option<ClientId>, i32);

/// A path as given, or from the client's folder (file_get_path): `~/` from home, and on
/// Windows a drive path, MSYS2's escaped `C\:` included, kept as it is.
pub fn get_path(core: &Core, c: Option<ClientId>, file: &str) -> String {
    let path = match file.strip_prefix("~/") {
        Some(rest) => {
            let home = super::start::find_home()
                .map(|h| h.display().to_string())
                .unwrap_or_default();
            format!("{home}/{rest}")
        }
        None => file.to_string(),
    };
    if path.starts_with('/') {
        return path;
    }
    if cfg!(windows) {
        let b = path.as_bytes();
        if b.len() >= 2 && b[1] == b':' {
            return path;
        }
        if b.len() >= 3 && b[1] == b'\\' && b[2] == b':' {
            // MSYS2's C\:/foo is C:/foo.
            return format!("{}{}", &path[..1], &path[2..]);
        }
    }
    let cwd = super::client::get_cwd(core, c, None);
    format!("{}/{path}", cwd.display())
}

/// A file through a client, or the server's own when the client is attached or none
/// (file_create_with_client).
fn create(core: &mut Core, c: Option<ClientId>, stream: i32, cb: Option<FileCb>) -> FileKey {
    let c = c.filter(|c| {
        core.clients
            .get(c)
            .is_some_and(|cl| !cl.has(CLIENT_ATTACHED))
    });
    if let Some(c) = c {
        if let Some(cl) = core.clients.get_mut(&c) {
            cl.references += 1;
        }
    }
    let key = (c, stream);
    core.server.files.insert(
        key,
        ClientFile {
            client: c,
            stream,
            path: String::new(),
            buffer: Vec::new(),
            error: 0,
            closed: false,
            references: 1,
            cb,
        },
    );
    key
}

/// Drops a reference; the last frees it and its client's reference (file_free).
fn free(core: &mut Core, key: FileKey) {
    let Some(f) = core.server.files.get_mut(&key) else {
        return;
    };
    f.references -= 1;
    if f.references != 0 {
        return;
    }
    let f = core.server.files.remove(&key).unwrap();
    if let Some(c) = f.client {
        super::client::unref(core, c);
    }
}

/// The done callback, on the loop's next pass (file_fire_done's event_once).
pub fn fire_done(core: &mut Core, key: FileKey) {
    core.server.files_done.push(key);
    wake(core);
}

/// Has the loop go round again, as libevent's event_once with no wait did: work deferred to
/// the next pass runs then, not whenever some other input happens to come. A read fired
/// while the queue ran (a config load of a file the server reads itself) otherwise left its
/// command waiting, and a startup config's nested load held the first client for good.
fn wake(core: &mut Core) {
    let _ = core
        .reactor
        .sender()
        .send(ordos_platform::reactor::Input::Wake);
}

/// Runs the done callbacks fired this pass (file_fire_done_cb).
pub fn run_done(core: &mut Core) {
    for key in std::mem::take(&mut core.server.files_done) {
        let Some(f) = core.server.files.get_mut(&key) else {
            continue;
        };
        let c = f.client;
        let dead = c.is_some_and(|c| core.clients.get(&c).is_none_or(|cl| cl.has(CLIENT_DEAD)));
        let f = core.server.files.get_mut(&key).unwrap();
        if f.cb.is_some() && (f.closed || c.is_none() || !dead) {
            call(core, key, true);
        }
        free(core, key);
    }
    for key in std::mem::take(&mut core.server.files_push) {
        let dead = key
            .0
            .is_some_and(|c| core.clients.get(&c).is_none_or(|cl| cl.has(CLIENT_DEAD)));
        if key.0.is_none() || !dead {
            push(core, key);
        }
        free(core, key);
    }
}

/// Calls a file's callback, the file's buffer lent to it.
fn call(core: &mut Core, key: FileKey, closed: bool) {
    let Some(f) = core.server.files.get_mut(&key) else {
        return;
    };
    let Some(mut cb) = f.cb.take() else { return };
    let mut buffer = std::mem::take(&mut f.buffer);
    let (path, error) = (f.path.clone(), f.error);
    cb(
        core,
        FileDone {
            client: key.0,
            path: &path,
            error,
            closed,
            buffer: &mut buffer,
        },
    );
    if let Some(f) = core.server.files.get_mut(&key) {
        f.cb = Some(cb);
        buffer.extend_from_slice(&f.buffer);
        f.buffer = buffer;
    }
}

/// Fails a client's file with `error` (its client went: server_client_lost).
pub fn fail(core: &mut Core, c: ClientId, stream: i32, error: i32) {
    let key = (Some(c), stream);
    if let Some(f) = core.server.files.get_mut(&key) {
        f.error = error;
        fire_done(core, key);
    }
}

/// Whether a client's files have bytes still to send it.
pub fn unsent(core: &Core, c: ClientId) -> bool {
    core.server
        .files
        .iter()
        .any(|((fc, _), f)| *fc == Some(c) && !f.buffer.is_empty())
}

/// Whether a client can be printed to: a command client, not attached, a control client
/// or a window (file_can_print).
pub fn can_print(core: &Core, c: Option<ClientId>) -> bool {
    let Some(cl) = c.and_then(|c| core.clients.get(&c)) else {
        return false;
    };
    !cl.has(CLIENT_ATTACHED | CLIENT_CONTROL | CLIENT_CELLS)
}

/// Text to a client's stdout (file_print, file_vprint).
pub fn print(core: &mut Core, c: Option<ClientId>, text: &str) {
    print_buffer(core, c, text.as_bytes());
}

/// Bytes to a client's stdout (file_print_buffer).
pub fn print_buffer(core: &mut Core, c: Option<ClientId>, data: &[u8]) {
    to_stream(core, c, 1, data);
}

/// An error to a client's stderr; a window's error is why it ends (file_error).
pub fn error(core: &mut Core, c: Option<ClientId>, text: &str) {
    if let Some(cl) = c.and_then(|c| core.clients.get_mut(&c)) {
        if cl.has(CLIENT_CELLS) && !cl.has(CLIENT_ATTACHED) {
            cl.exit_message = Some(text.to_string());
            return;
        }
    }
    to_stream(core, c, 2, text.as_bytes());
}

/// Stdout (1) or stderr (2): opened on the client the first time, written after.
fn to_stream(core: &mut Core, c: Option<ClientId>, stream: i32, data: &[u8]) {
    if !can_print(core, c) {
        return;
    }
    let c = c.unwrap();
    let key = (Some(c), stream);
    if let Some(f) = core.server.files.get_mut(&key) {
        f.buffer.extend_from_slice(data);
        push(core, key);
        return;
    }
    let key = create(core, Some(c), stream, None);
    let f = core.server.files.get_mut(&key).unwrap();
    f.path = "-".into();
    f.buffer.extend_from_slice(data);
    let open = FileOpen {
        stream,
        fd: stream,
        flags: Some(0),
        path: String::new(),
    };
    let mut msg = open.encode();
    msg.pop(); // no path: the C sends the bare struct
    if let Some(cl) = core.clients.get_mut(&c) {
        cl.send(MSG_WRITE_OPEN, &msg);
    }
}

/// Writes a file, through the client unless it is attached or none (file_write).
pub fn write(
    core: &mut Core,
    c: Option<ClientId>,
    path: &str,
    append: bool,
    data: &[u8],
    cb: Option<FileCb>,
) {
    let stream = core.server.next_stream();
    let key = create(core, c, stream, cb);
    let mut fd = -1;
    if path == "-" {
        core.server.files.get_mut(&key).unwrap().path = "-".into();
        fd = 1;
        let ok = c
            .and_then(|c| core.clients.get(&c))
            .is_some_and(|cl| !cl.has(CLIENT_ATTACHED | CLIENT_CONTROL));
        if !ok {
            core.server.files.get_mut(&key).unwrap().error = EBADF;
            return fire_done(core, key);
        }
    } else {
        let full = get_path(core, c, path);
        core.server.files.get_mut(&key).unwrap().path = full.clone();
        if key.0.is_none() {
            // Written here.
            let r = std::fs::OpenOptions::new()
                .write(true)
                .create(true)
                .append(append)
                .truncate(!append)
                .open(&full)
                .and_then(|mut f| std::io::Write::write_all(&mut f, data));
            if let Err(e) = r {
                core.server.files.get_mut(&key).unwrap().error = errno_of(&e);
            }
            return fire_done(core, key);
        }
    }
    let f = core.server.files.get_mut(&key).unwrap();
    f.buffer.extend_from_slice(data);
    let open = FileOpen {
        stream,
        fd,
        flags: Some(if append { proto::O_APPEND } else { 0 }),
        path: f.path.clone(),
    };
    let msg = open.encode();
    if msg.len() > MAX_IMSGSIZE - HEADER {
        f.error = E2BIG;
        return fire_done(core, key);
    }
    let sent = key
        .0
        .and_then(|c| core.clients.get_mut(&c))
        .is_some_and(|cl| cl.send(MSG_WRITE_OPEN, &msg));
    if !sent {
        core.server.files.get_mut(&key).unwrap().error = EINVAL;
        fire_done(core, key);
    }
}

/// Reads a file, through the client unless it is attached or none (file_read): its
/// callback hears the data as it comes and once done. The key while it reads, or None
/// when it is already done.
pub fn read(
    core: &mut Core,
    c: Option<ClientId>,
    path: &str,
    cb: Option<FileCb>,
) -> Option<FileKey> {
    let stream = core.server.next_stream();
    let key = create(core, c, stream, cb);
    let mut fd = -1;
    if path == "-" {
        core.server.files.get_mut(&key).unwrap().path = "-".into();
        fd = 0;
        let ok = c
            .and_then(|c| core.clients.get(&c))
            .is_some_and(|cl| !cl.has(CLIENT_ATTACHED | CLIENT_CONTROL));
        if !ok {
            core.server.files.get_mut(&key).unwrap().error = EBADF;
            fire_done(core, key);
            return None;
        }
    } else {
        let full = get_path(core, c, path);
        core.server.files.get_mut(&key).unwrap().path = full.clone();
        if key.0.is_none() {
            match std::fs::read(&full) {
                Ok(bytes) => core.server.files.get_mut(&key).unwrap().buffer = bytes,
                Err(e) => core.server.files.get_mut(&key).unwrap().error = errno_of(&e),
            }
            fire_done(core, key);
            return None;
        }
    }
    let f = core.server.files.get_mut(&key).unwrap();
    let open = FileOpen {
        stream,
        fd,
        flags: None,
        path: f.path.clone(),
    };
    let msg = open.encode();
    if msg.len() > MAX_IMSGSIZE - HEADER {
        f.error = E2BIG;
        fire_done(core, key);
        return None;
    }
    let sent = key
        .0
        .and_then(|c| core.clients.get_mut(&c))
        .is_some_and(|cl| cl.send(MSG_READ_OPEN, &msg));
    if !sent {
        core.server.files.get_mut(&key).unwrap().error = EINVAL;
        fire_done(core, key);
        return None;
    }
    Some(key)
}

/// Stops a read (file_cancel).
pub fn cancel(core: &mut Core, key: FileKey) {
    crate::log_debug!("read cancel file {}", key.1);
    let Some(f) = core.server.files.get_mut(&key) else {
        return;
    };
    if f.closed {
        return;
    }
    f.closed = true;
    let msg = key.1.to_le_bytes();
    if let Some(cl) = key.0.and_then(|c| core.clients.get_mut(&c)) {
        cl.send(MSG_READ_CANCEL, &msg);
    }
}

/// Sends what a file holds, in pieces the client takes, then closes it if it is one of
/// ours (file_push). What the connection won't take waits for the next pass.
pub fn push(core: &mut Core, key: FileKey) {
    let piece = MAX_IMSGSIZE - HEADER - 4;
    loop {
        let Some(f) = core.server.files.get_mut(&key) else {
            return;
        };
        if f.buffer.is_empty() {
            break;
        }
        let sent = f.buffer.len().min(piece);
        let msg = stream_data(key.1, &f.buffer[..sent]);
        let ok = key
            .0
            .and_then(|c| core.clients.get_mut(&c))
            .is_some_and(|cl| cl.send(MSG_WRITE, &msg));
        if !ok {
            break;
        }
        let f = core.server.files.get_mut(&key).unwrap();
        f.buffer.drain(..sent);
        crate::log_debug!("file {} sent {sent}, left {}", key.1, f.buffer.len());
    }
    let Some(f) = core.server.files.get_mut(&key) else {
        return;
    };
    if !f.buffer.is_empty() {
        f.references += 1;
        core.server.files_push.push(key);
        wake(core);
    } else if key.1 > 2 {
        let msg = key.1.to_le_bytes();
        if let Some(cl) = key.0.and_then(|c| core.clients.get_mut(&c)) {
            cl.send(MSG_WRITE_CLOSE, &msg);
        }
        fire_done(core, key);
    }
}

/// The client opened a file to write, or couldn't (file_write_ready).
pub fn write_ready(core: &mut Core, c: ClientId, data: &[u8]) {
    let Some((stream, error)) = get_stream_error(data) else {
        super::log::fatalx("bad MSG_WRITE_READY size")
    };
    let key = (Some(c), stream);
    let Some(f) = core.server.files.get_mut(&key) else {
        return;
    };
    if error != 0 {
        f.error = error;
        fire_done(core, key);
    } else {
        push(core, key);
    }
}

/// Data the client read (file_read_data).
pub fn read_data(core: &mut Core, c: ClientId, data: &[u8]) {
    if data.len() < 4 {
        super::log::fatalx("bad MSG_READ_DATA size");
    }
    let stream = get_i32(data).unwrap();
    let key = (Some(c), stream);
    let Some(f) = core.server.files.get_mut(&key) else {
        return;
    };
    crate::log_debug!("file {stream} read {} bytes", data.len() - 4);
    if f.error == 0 && !f.closed {
        f.buffer.extend_from_slice(&data[4..]);
        call(core, key, false);
    }
}

/// The client's read is done, or failed (file_read_done).
pub fn read_done(core: &mut Core, c: ClientId, data: &[u8]) {
    let Some((stream, error)) = get_stream_error(data) else {
        super::log::fatalx("bad MSG_READ_DONE size")
    };
    let key = (Some(c), stream);
    let Some(f) = core.server.files.get_mut(&key) else {
        return;
    };
    crate::log_debug!("file {stream} read done");
    f.error = error;
    fire_done(core, key);
}

#[cfg(test)]
mod tests {
    use super::*;

    fn core() -> Core {
        Core::new(ordos_platform::reactor::Reactor::new())
    }

    #[test]
    fn paths_are_kept_or_made_from_the_folder() {
        let core = core();
        assert_eq!(get_path(&core, None, "/etc/x"), "/etc/x");
        if cfg!(windows) {
            assert_eq!(get_path(&core, None, "C:/x"), "C:/x");
            assert_eq!(get_path(&core, None, "C\\:/x"), "C:/x");
        }
        let rel = get_path(&core, None, "a.conf");
        assert!(rel.ends_with("/a.conf"), "{rel}");
    }

    #[test]
    fn a_server_side_read_and_write_finish_at_the_end_of_the_pass() {
        use std::sync::{Arc, Mutex};
        let mut core = core();
        let dir = std::env::temp_dir().join(format!("s6-file-{}", std::process::id()));
        std::fs::create_dir_all(&dir).unwrap();
        let path = dir.join("f.txt").display().to_string();
        let seen = Arc::new(Mutex::new(Vec::new()));
        let s2 = seen.clone();
        write(&mut core, None, &path, false, b"one\n", None);
        write(&mut core, None, &path, true, b"two\n", None);
        run_done(&mut core);
        let key = read(
            &mut core,
            None,
            &path,
            Some(Box::new(move |_, d: FileDone<'_>| {
                s2.lock()
                    .unwrap()
                    .push((d.error, d.closed, d.buffer.clone()));
            })),
        );
        assert!(key.is_none());
        assert!(seen.lock().unwrap().is_empty(), "not before the pass ends");
        run_done(&mut core);
        assert_eq!(
            *seen.lock().unwrap(),
            vec![(0, true, b"one\ntwo\n".to_vec())]
        );
        assert!(core.server.files.is_empty());
        let s3 = seen.clone();
        read(
            &mut core,
            None,
            &dir.join("none").display().to_string(),
            Some(Box::new(move |_, d: FileDone<'_>| {
                s3.lock().unwrap().push((d.error, d.closed, vec![]));
            })),
        );
        run_done(&mut core);
        assert_eq!(seen.lock().unwrap()[1], (ENOENT, true, vec![]));
        assert_eq!(strerror(ENOENT), "No such file or directory");
        let _ = std::fs::remove_dir_all(dir);
    }

    /// A read the server does itself, fired while the queue runs, wakes the loop, so its
    /// callback runs on the next pass with no other input (win32-session-offer's sixth
    /// server: a startup config's nested `config load` waited for good, and the first
    /// client's command with it).
    #[test]
    fn a_fired_read_wakes_the_loop() {
        let mut core = core();
        assert!(core.reactor.try_next().is_none());
        let none = std::env::temp_dir()
            .join("s6-file-wake-none")
            .display()
            .to_string();
        read(
            &mut core,
            None,
            &none,
            Some(Box::new(|_, _: FileDone<'_>| {})),
        );
        assert!(matches!(
            core.reactor.try_next(),
            Some(ordos_platform::reactor::Input::Wake)
        ));
        run_done(&mut core);
    }

    #[test]
    fn printing_needs_a_command_client() {
        let mut core = core();
        assert!(!can_print(&core, None));
        print(&mut core, None, "x");
        assert!(core.server.files.is_empty());
    }
}
