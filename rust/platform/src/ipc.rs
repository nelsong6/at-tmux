//! The world's pipes (win32-ipc.c): on Windows a named pipe for discovery and loopback TCP for
//! data; a Unix socket elsewhere. A connection carries raw bytes in whatever chunks were read
//! ([`Input::ClientFrame`]); sessions reassembles its frames itself, and [`Connection::send`]
//! writes exactly the bytes given.
//!
//! On Windows the server makes `\\.\pipe\<label>` (the label is "ordos-<user>-<world>") with a
//! DACL granting only the current user, and a thread per pipe answers each client with
//! "port:nonce\n": a fresh 64-hex-digit nonce and the loopback port. The client connects there
//! and sends the nonce on a line; one the server issued and nobody used admits it. That gives
//! the pipe's kernel-level user isolation with sockets for the data.
//!
//! The pipe carries the server's own integrity level as its mandatory label, so no process of
//! the user's below that level can open it (no-write-up). Such a process, an agent run at Low,
//! uses a second pipe, the same name with "@low" after it, labelled Low; a nonce given through
//! it is marked low, and the client that presents one is low-trust (server-low.c's gate). Which
//! pipe a client could open is what decides: nothing it says counts, and a process ID could be
//! another's by the time it was used. A server at Low makes no second pipe: its first admits Low.

use crate::reactor::{Input, SourceId};
use std::io::{Read, Write};
use std::sync::Arc;
use std::sync::atomic::{AtomicUsize, Ordering as Order};
use std::sync::mpsc::{self, Sender};

/// A client's connection: a loopback socket on Windows, a Unix socket elsewhere.
#[cfg(windows)]
pub type Stream = std::net::TcpStream;
#[cfg(unix)]
pub type Stream = std::os::unix::net::UnixStream;

pub struct Connection {
    /// Its number in the loop, from [`Connection::start`].
    pub id: SourceId,
    /// Below the server's integrity level (an agent at Low): server-low.c's gate applies.
    pub low_trust: bool,
    /// The connecting process, when the OS says (SO_PEERCRED on Linux; not on Windows' sockets).
    pub pid: Option<u32>,
    stream: Option<Stream>,
    out: Option<mpsc::Sender<Vec<u8>>>,
    /// Bytes queued and not yet written (the C's connection_queued).
    queued: Arc<AtomicUsize>,
    /// Set by [`Connection::stop_reading`]; the reader ends within its poll's 100 ms.
    stop: Arc<std::sync::atomic::AtomicBool>,
    reader: Option<std::thread::JoinHandle<()>>,
    to_loop: Option<Sender<Input>>,
}

impl Connection {
    fn new(stream: Stream, low_trust: bool, pid: Option<u32>) -> Connection {
        Connection { id: 0, low_trust, pid, stream: Some(stream), out: None, queued: Arc::default(), stop: Arc::default(), reader: None, to_loop: None }
    }

    /// Gives the connection its number and starts reading it into the loop as
    /// `ClientFrame(id, ...)`, None at its end; a writer thread takes what [`Connection::send`]
    /// queues, so a client that stops reading never holds the loop.
    pub fn start(&mut self, id: SourceId, to_loop: Sender<Input>) -> std::io::Result<()> {
        self.id = id;
        let stream = self.stream.as_ref().ok_or_else(|| std::io::Error::other("closed"))?;
        let mut writer = stream.try_clone()?;
        self.to_loop = Some(to_loop.clone());
        self.spawn_reader()?;
        let (tx, rx) = mpsc::channel::<Vec<u8>>();
        let queued = self.queued.clone();
        std::thread::Builder::new()
            .name("ordos-client-out".into())
            .stack_size(64 * 1024)
            .spawn(move || {
                for data in rx {
                    let ok = writer.write_all(&data).is_ok();
                    queued.fetch_sub(data.len(), Order::SeqCst);
                    if !ok {
                        break;
                    }
                }
            })?;
        self.out = Some(tx);
        Ok(())
    }

    /// Queues exactly these bytes for the client.
    pub fn send(&mut self, frame: &[u8]) -> std::io::Result<()> {
        match &self.out {
            Some(tx) => {
                self.queued.fetch_add(frame.len(), Order::SeqCst);
                tx.send(frame.to_vec()).map_err(|_| {
                    self.queued.fetch_sub(frame.len(), Order::SeqCst);
                    std::io::Error::new(std::io::ErrorKind::BrokenPipe, "the client has gone")
                })
            }
            None => {
                let s = self.stream.as_mut().ok_or_else(|| std::io::Error::other("closed"))?;
                s.write_all(frame)
            }
        }
    }

    /// Bytes sent and not yet written to the client: a slow window's backlog (connection_queued).
    pub fn queued(&self) -> usize {
        self.queued.load(Order::SeqCst)
    }

    /// Ends the connection both ways: the reader sees its end.
    pub fn close(&mut self) {
        self.out = None;
        if let Some(s) = self.stream.take() {
            let _ = s.shutdown(std::net::Shutdown::Both);
        }
    }

    /// The thread that reads the connection into the loop as `ClientFrame(id, ...)`.
    fn spawn_reader(&mut self) -> std::io::Result<()> {
        let stream = self.stream.as_ref().ok_or_else(|| std::io::Error::other("closed"))?;
        let mut reader = stream.try_clone()?;
        let to_loop = self.to_loop.clone().ok_or_else(|| std::io::Error::other("not started"))?;
        let id = self.id;
        self.stop.store(false, Order::SeqCst);
        let stop = self.stop.clone();
        self.reader = Some(std::thread::Builder::new()
            .name("ordos-client-in".into())
            .stack_size(128 * 1024)
            .spawn(move || {
                let mut buf = vec![0u8; 16384];
                loop {
                    // Windows: no read is left pending, only one that has data: a move hands
                    // the socket to the new build and this process ends, and a receive pending
                    // when it ends is cancelled, which resets the connection for both.
                    #[cfg(windows)]
                    match os::readable(&reader, 100) {
                        _ if stop.load(Order::SeqCst) => return,
                        Ok(false) => continue,
                        Ok(true) => {}
                        Err(_) => break,
                    }
                    #[cfg(unix)]
                    let _ = &stop;
                    match reader.read(&mut buf) {
                        Ok(0) => break,
                        Ok(n) => {
                            if to_loop.send(Input::ClientFrame(id, Some(buf[..n].to_vec()))).is_err() {
                                return;
                            }
                        }
                        Err(e) if e.kind() == std::io::ErrorKind::Interrupted => {}
                        Err(_) => break,
                    }
                }
                let _ = to_loop.send(Input::ClientFrame(id, None));
            })?);
        Ok(())
    }

    /// Reads the connection again after [`Connection::stop_reading`] (a move that didn't
    /// happen); nothing if it is still reading.
    pub fn resume_reading(&mut self) -> std::io::Result<()> {
        if self.reader.is_some() || self.to_loop.is_none() {
            return Ok(());
        }
        self.spawn_reader()
    }

    /// Stops reading the connection, leaving it open, and returns once the reader has ended
    /// (within 100 ms on Windows): what the client sends from here is the new build's to read.
    /// The move does this before it exports the connection.
    pub fn stop_reading(&mut self) {
        self.stop.store(true, Order::SeqCst);
        #[cfg(windows)]
        if let Some(r) = self.reader.take() {
            let _ = r.join();
        }
    }

    /// The move: describes the connection so process `pid` (the new build) can open its own copy
    /// (win32_socket_export, WSADuplicateSocketW's protocol info); on Unix the descriptor's
    /// number, kept open across exec.
    pub fn export(&self, pid: u32) -> std::io::Result<Vec<u8>> {
        let s = self.stream.as_ref().ok_or_else(|| std::io::Error::other("closed"))?;
        os::socket_export(s, pid)
    }

    /// The new build: the connection [`Connection::export`] described, not yet started.
    pub fn import(bytes: &[u8], low_trust: bool) -> std::io::Result<Connection> {
        let stream = os::socket_import(bytes)?;
        // The old build kept its connections non-blocking (libevent's), and its copy keeps that;
        // this build reads each on a thread of its own, which a read that would block ended at
        // once, losing every carried client as the move finished.
        stream.set_nonblocking(false)?;
        Ok(Connection::new(stream, low_trust, None))
    }
}

impl Drop for Connection {
    fn drop(&mut self) {
        self.out = None;
    }
}

pub struct Listener {
    pub label: String,
    os: os::Listener,
}

impl Listener {
    /// Starts serving the world's pipes (or socket) under `label`; each client that proves
    /// itself arrives in the loop as [`Input::Connected`] (win32_ipc_create_server). On Unix
    /// `label` is the socket's path.
    pub fn listen(label: &str, to_loop: Sender<Input>) -> std::io::Result<Listener> {
        Ok(Listener { label: label.to_owned(), os: os::Listener::listen(label, to_loop)? })
    }

    /// Serves the pipes under another label's names, the new ones made before the old close;
    /// the listener and the nonces given out stay (win32_ipc_rename).
    pub fn rename(&mut self, label: &str) -> std::io::Result<()> {
        self.os.rename(label)?;
        self.label = label.to_owned();
        Ok(())
    }

    /// The move: hands the pipes and listener to the new build, `child`; this server keeps its
    /// own to carry on if the handover fails ([`Listener::resume`]) (win32_ipc_export).
    pub fn export(&mut self, child: &crate::process::Process) -> std::io::Result<ListenerHandoff> {
        self.os.export(child)
    }

    /// Carries on serving after a handover that failed (win32_ipc_resume), or after a pause.
    pub fn resume(&mut self) {
        self.os.resume();
    }

    /// Takes no more clients until resumed or exported, without taking one on the way: a
    /// client connecting meanwhile waits in the socket's queue for whoever accepts next (the
    /// move's quiet moment, so nothing it took is left behind when the server hands over).
    pub fn pause(&mut self) {
        self.os.pause();
    }

    /// How many clients it has taken that the loop hasn't (proving themselves, or waiting in
    /// the loop's queue as [`Input::Connected`]): a move hands over only once none is, since
    /// such a client is in no part's hands and would be lost.
    pub fn connecting(&self) -> usize {
        self.os.connecting()
    }

    /// The loop has taken an [`Input::Connected`] from this listener.
    pub fn taken(&self) {
        self.os.taken();
    }

    /// The new build: serves the pipes the old one handed over (win32_ipc_import).
    pub fn import(label: &str, handoff: &ListenerHandoff, to_loop: Sender<Input>) -> std::io::Result<Listener> {
        Ok(Listener { label: label.to_owned(), os: os::Listener::import(label, handoff, to_loop)? })
    }
}

impl Drop for Listener {
    /// Stops the accept threads and closes the pipes (win32_ipc_cleanup); a Unix socket's file
    /// is the caller's to remove.
    fn drop(&mut self) {
        self.os.cleanup();
    }
}

/// What the move carries for the listener, as values in the new build: the discovery pipe, the
/// loopback port, the nonces given out and not yet used ("nonce nonce ...", the low ones left
/// out: a client given one fails to connect rather than gaining rights), the low pipe (0 for
/// none), and the listening socket described for the new build. On Unix `listen` holds the
/// socket's descriptor number.
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct ListenerHandoff {
    pub pipe: u64,
    pub port: u16,
    pub nonces: String,
    pub low: u64,
    pub listen: Vec<u8>,
}

/// Why a client couldn't reach a server: none there (connection refused), or one there that
/// didn't answer (busy).
pub fn connect(label: &str) -> std::io::Result<Stream> {
    os::connect(label)
}

/// The nonce table: a nonce is a client waiting for the server's one thread, so neither time
/// nor a full table may turn it away; one left by a client that went away goes when the table
/// needs its slot, oldest first.
#[cfg_attr(unix, allow(dead_code))]
mod nonces {
    use std::sync::Mutex;

    pub const LEN: usize = 64;
    pub const MAX: usize = 1024;

    #[derive(Clone)]
    struct Pending {
        nonce: String,
        created: u64,
        used: bool,
        low: bool,
    }

    struct Table {
        slots: Vec<Pending>,
        issued: u64,
    }

    static TABLE: Mutex<Table> = Mutex::new(Table { slots: Vec::new(), issued: 0 });

    fn table() -> std::sync::MutexGuard<'static, Table> {
        let mut t = TABLE.lock().unwrap_or_else(|e| e.into_inner());
        if t.slots.is_empty() {
            t.slots = vec![Pending { nonce: String::new(), created: 0, used: false, low: false }; MAX];
        }
        t
    }

    /// Adds `nonce` to the pending list, marked low if it goes through the low pipe.
    pub fn add(nonce: &str, low: bool) {
        let mut t = table();
        let mut slot = None;
        for i in 0..MAX {
            if !t.slots[i].used {
                slot = Some(i);
                break;
            }
            if slot.is_none_or(|s: usize| t.slots[i].created < t.slots[s].created) {
                slot = Some(i);
            }
        }
        let slot = slot.unwrap();
        t.issued += 1;
        let created = t.issued;
        t.slots[slot] = Pending { nonce: nonce.to_owned(), created, used: true, low };
    }

    /// Consumes a nonce: whether it was low, or None if it was never issued.
    pub fn consume(nonce: &str) -> Option<bool> {
        let mut t = table();
        let p = t.slots.iter_mut().find(|p| p.used && p.nonce == nonce)?;
        p.used = false;
        Some(p.low)
    }

    /// The unused nonces that weren't given through the low pipe, space-separated.
    pub fn export() -> String {
        let t = table();
        let list: Vec<&str> = t.slots.iter().filter(|p| p.used && !p.low).map(|p| p.nonce.as_str()).collect();
        list.join(" ")
    }

    /// The nonces the old build handed over, as issued here.
    pub fn import(text: &str) {
        let mut rest = text;
        let mut i = 0;
        let mut t = table();
        while !rest.is_empty() && i < MAX {
            rest = rest.trim_start_matches(' ');
            if rest.len() < LEN {
                break;
            }
            let (nonce, after) = rest.split_at(LEN);
            t.issued += 1;
            let created = t.issued;
            t.slots[i] = Pending { nonce: nonce.to_owned(), created, used: true, low: false };
            rest = after;
            i += 1;
        }
    }
}

/// The handshake line a client sends: its nonce, or "TTY:<token>:<nonce>" from an older
/// client's terminal channel, which this server has no listener for (its terminal bytes ride
/// the connection) and refuses. The nonce's lowness, or None to refuse (win32_ipc_verify_auth).
#[cfg_attr(unix, allow(dead_code))]
fn verify_line(line: &str) -> Option<bool> {
    if line.starts_with("TTY:") {
        return None;
    }
    nonces::consume(line)
}

#[cfg(windows)]
mod os {
    use super::*;
    use crate::win::{self, owned, raw, wide};
    use std::ffi::c_void;
    use std::net::{Ipv4Addr, SocketAddrV4, TcpListener, TcpStream};
    use std::os::windows::io::{AsRawSocket, FromRawSocket, OwnedHandle};
    use std::sync::atomic::{AtomicBool, AtomicU16, AtomicU32, AtomicUsize, Ordering};
    use std::sync::Arc;
    use windows_sys::Win32::Foundation::{
        ERROR_ACCESS_DENIED, ERROR_FILE_NOT_FOUND, ERROR_IO_PENDING, ERROR_PIPE_BUSY,
        ERROR_PIPE_CONNECTED, GENERIC_READ, GENERIC_WRITE, GetLastError, HANDLE, LocalFree,
    };
    use windows_sys::Win32::Networking::WinSock::{FD_ACCEPT, FROM_PROTOCOL_INFO, WSADuplicateSocketW, WSAEventSelect, WSAPROTOCOL_INFOW, WSASocketW};
    use windows_sys::Win32::Security::Authorization::{
        ConvertSidToStringSidW, ConvertStringSecurityDescriptorToSecurityDescriptorW, SDDL_REVISION_1,
    };
    use windows_sys::Win32::Security::Cryptography::{BCRYPT_USE_SYSTEM_PREFERRED_RNG, BCryptGenRandom};
    use windows_sys::Win32::Security::{
        GetSidSubAuthority, GetSidSubAuthorityCount, GetTokenInformation, SECURITY_ATTRIBUTES,
        TOKEN_MANDATORY_LABEL, TOKEN_QUERY, TOKEN_USER, TokenIntegrityLevel, TokenUser,
    };
    use windows_sys::Win32::Storage::FileSystem::{
        CreateFileW, FILE_FLAG_FIRST_PIPE_INSTANCE, FILE_FLAG_OVERLAPPED, FlushFileBuffers,
        OPEN_EXISTING, PIPE_ACCESS_DUPLEX, ReadFile, WriteFile,
    };
    use windows_sys::Win32::System::IO::{CancelIo, GetOverlappedResult, OVERLAPPED};
    use windows_sys::Win32::System::Pipes::{
        ConnectNamedPipe, CreateNamedPipeW, DisconnectNamedPipe, PIPE_READMODE_BYTE, PIPE_TYPE_BYTE,
        PIPE_WAIT, WaitNamedPipeW,
    };
    use windows_sys::Win32::System::SystemServices::{
        SECURITY_MANDATORY_HIGH_RID, SECURITY_MANDATORY_LOW_RID, SECURITY_MANDATORY_MEDIUM_RID,
        SECURITY_MANDATORY_SYSTEM_RID,
    };
    use windows_sys::Win32::System::Threading::{
        CreateEventW, GetCurrentProcess, INFINITE, OpenProcessToken, ResetEvent, SetEvent,
        WaitForMultipleObjects,
    };

    const PIPE_WAIT_TIMEOUT_MS: u32 = 5000;
    /// The low pipe's name after the first's; no label has an @ (make_label).
    const LOW_PIPE_SUFFIX: &str = "@low";

    fn pipe_name(label: &str) -> String {
        format!("\\\\.\\pipe\\{label}")
    }

    fn low_pipe_name(label: &str) -> String {
        format!("\\\\.\\pipe\\{label}{LOW_PIPE_SUFFIX}")
    }

    /// A token's integrity level, the RID of its mandatory label; 0 if unknown.
    fn token_integrity(token: HANDLE) -> u32 {
        let mut len = 0u32;
        // SAFETY: the first call asks for the size; the second fills a buffer of that size.
        unsafe {
            GetTokenInformation(token, TokenIntegrityLevel, std::ptr::null_mut(), 0, &mut len);
            if len == 0 {
                return 0;
            }
            let mut buf = vec![0usize; (len as usize).div_ceil(8)];
            if GetTokenInformation(token, TokenIntegrityLevel, buf.as_mut_ptr() as *mut c_void, len, &mut len) == 0 {
                return 0;
            }
            let tml = &*(buf.as_ptr() as *const TOKEN_MANDATORY_LABEL);
            let sid = tml.Label.Sid;
            let count = *GetSidSubAuthorityCount(sid);
            *GetSidSubAuthority(sid, count as u32 - 1)
        }
    }

    fn process_token() -> Option<OwnedHandle> {
        let mut token: HANDLE = std::ptr::null_mut();
        // SAFETY: opens this process's token for reading.
        if unsafe { OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &mut token) } == 0 {
            return None;
        }
        owned(token)
    }

    /// This server's integrity level, which labels its pipes.
    fn server_integrity() -> u32 {
        static LEVEL: AtomicU32 = AtomicU32::new(0);
        let l = LEVEL.load(Ordering::Relaxed);
        if l != 0 {
            return l;
        }
        let mut l = process_token().map_or(0, |t| token_integrity(raw(&t)));
        if l == 0 {
            l = SECURITY_MANDATORY_MEDIUM_RID as u32;
        }
        LEVEL.store(l, Ordering::Relaxed);
        l
    }

    /// The SDDL label for the server's own integrity level.
    fn server_label() -> &'static str {
        let l = server_integrity();
        if l >= SECURITY_MANDATORY_SYSTEM_RID as u32 {
            "SI"
        } else if l >= SECURITY_MANDATORY_HIGH_RID as u32 {
            "HI"
        } else if l >= SECURITY_MANDATORY_MEDIUM_RID as u32 {
            "ME"
        } else {
            "LW"
        }
    }

    /// Whether this server makes a low pipe: one at Low admits Low already.
    fn has_low_pipe() -> bool {
        server_integrity() > SECURITY_MANDATORY_LOW_RID as u32
    }

    /// The current user's SID as a string.
    fn user_sid() -> Option<String> {
        let token = process_token()?;
        let mut len = 0u32;
        // SAFETY: sized, then filled; the string the OS allocates is freed with LocalFree.
        unsafe {
            GetTokenInformation(raw(&token), TokenUser, std::ptr::null_mut(), 0, &mut len);
            let mut buf = vec![0usize; (len as usize).div_ceil(8).max(1)];
            if GetTokenInformation(raw(&token), TokenUser, buf.as_mut_ptr() as *mut c_void, len, &mut len) == 0 {
                return None;
            }
            let tu = &*(buf.as_ptr() as *const TOKEN_USER);
            let mut s: *mut u16 = std::ptr::null_mut();
            if ConvertSidToStringSidW(tu.User.Sid, &mut s) == 0 {
                return None;
            }
            let mut n = 0;
            while *s.add(n) != 0 {
                n += 1;
            }
            let out = win::from_wide(std::slice::from_raw_parts(s, n));
            LocalFree(s as *mut c_void);
            Some(out)
        }
    }

    /// A named pipe whose DACL grants only the current user, with a mandatory label of `label`
    /// ("LW" for Low and so on) and no-write-up; overlapped, so its thread can be woken; with
    /// `first`, a pipe of that name someone else made fails rather than being shared.
    fn create_pipe(name: &str, label: &str, first: bool) -> std::io::Result<OwnedHandle> {
        let sid = user_sid().ok_or_else(win::last_error)?;
        let sddl = wide(format!("D:P(A;;GA;;;{sid})S:(ML;;NW;;;{label})"));
        let mut sd: *mut c_void = std::ptr::null_mut();
        // SAFETY: the descriptor the OS allocates is freed with LocalFree after use.
        unsafe {
            if ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.as_ptr(), SDDL_REVISION_1, &mut sd, std::ptr::null_mut()) == 0 {
                return Err(win::last_error());
            }
            let sa = SECURITY_ATTRIBUTES {
                nLength: std::mem::size_of::<SECURITY_ATTRIBUTES>() as u32,
                lpSecurityDescriptor: sd,
                bInheritHandle: 0,
            };
            let mut mode = PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED;
            if first {
                mode |= FILE_FLAG_FIRST_PIPE_INSTANCE;
            }
            let n = wide(name);
            // One instance, which keeps the name from being squatted.
            let h = CreateNamedPipeW(n.as_ptr(), mode, PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT, 1, 256, 256, 0, &sa);
            let err = win::last_error();
            LocalFree(sd);
            owned(h).ok_or(err)
        }
    }

    /// 64 hex digits from the system's random generator.
    fn new_nonce() -> Option<String> {
        let mut bytes = [0u8; 32];
        // SAFETY: fills bytes.
        let status = unsafe {
            BCryptGenRandom(std::ptr::null_mut(), bytes.as_mut_ptr(), 32, BCRYPT_USE_SYSTEM_PREFERRED_RNG)
        };
        if status != 0 {
            return None;
        }
        Some(bytes.iter().map(|b| format!("{b:02x}")).collect())
    }

    /// One pipe the accept threads answer on, and whether its clients are low.
    struct PipeListener {
        pipe: Option<OwnedHandle>,
        low: bool,
        thread: Option<std::thread::JoinHandle<()>>,
    }

    struct Shared {
        running: AtomicBool,
        port: AtomicU16,
        /// Wakes the accept threads (an event).
        shutdown: OwnedHandle,
        /// The loopback socket's accept thread takes connections (cleared by a pause).
        accepting: AtomicBool,
        /// Stops the accept thread without its taking another connection (an event).
        stop_accept: OwnedHandle,
        /// Connections taken from the socket that the loop hasn't taken yet: proving their
        /// nonce, or waiting in the loop's queue as Input::Connected.
        connecting: Arc<AtomicUsize>,
    }

    pub struct Listener {
        label: String,
        shared: Arc<Shared>,
        pipes: [PipeListener; 2],
        tcp: Option<TcpListener>,
        to_loop: Sender<Input>,
        accept: Option<std::thread::JoinHandle<()>>,
    }

    /// Waits for clients on a pipe, gives each "port:nonce\n" and disconnects, until woken.
    fn pipe_thread(pipe: usize, low: bool, shared: Arc<Shared>) {
        let pipe = pipe as HANDLE;
        // SAFETY: a manual-reset event for the overlapped connect.
        let Some(ev) = owned(unsafe { CreateEventW(std::ptr::null(), 1, 0, std::ptr::null()) }) else { return };
        let events = [raw(&ev), raw(&shared.shutdown)];
        while shared.running.load(Ordering::SeqCst) {
            // SAFETY: an OVERLAPPED with our event, alive while the connect is pending.
            unsafe {
                ResetEvent(raw(&ev));
                let mut ov: OVERLAPPED = std::mem::zeroed();
                ov.hEvent = raw(&ev);
                if ConnectNamedPipe(pipe, &mut ov) == 0 {
                    let err = GetLastError();
                    if err == ERROR_IO_PENDING {
                        if WaitForMultipleObjects(2, events.as_ptr(), 0, INFINITE) != 0 {
                            // Shutdown or error.
                            CancelIo(pipe);
                            let mut n = 0;
                            GetOverlappedResult(pipe, &ov, &mut n, 1);
                            break;
                        }
                    } else if err != ERROR_PIPE_CONNECTED {
                        break;
                    }
                }
                if !shared.running.load(Ordering::SeqCst) {
                    DisconnectNamedPipe(pipe);
                    break;
                }
                if let Some(nonce) = new_nonce() {
                    nonces::add(&nonce, low);
                    let line = format!("{}:{}\n", shared.port.load(Ordering::SeqCst), nonce);
                    let wev = CreateEventW(std::ptr::null(), 1, 0, std::ptr::null());
                    let mut ovw: OVERLAPPED = std::mem::zeroed();
                    ovw.hEvent = wev;
                    let mut written = 0;
                    if WriteFile(pipe, line.as_ptr(), line.len() as u32, std::ptr::null_mut(), &mut ovw) == 0
                        && GetLastError() == ERROR_IO_PENDING
                    {
                        GetOverlappedResult(pipe, &ovw, &mut written, 1);
                    }
                    FlushFileBuffers(pipe);
                    drop(owned(wev));
                }
                DisconnectNamedPipe(pipe);
            }
        }
    }

    /// Accepts loopback connections while the listener accepts; each proves itself with a nonce
    /// on a thread of its own. It takes a connection only when one is waiting (FD_ACCEPT on an
    /// event), so stopping it (a pause, a move) takes nothing: a client connecting meanwhile
    /// stays in the socket's queue for whoever accepts next, this build again or the new one,
    /// as the C's accept in the loop left it.
    fn accept_thread(tcp: TcpListener, shared: Arc<Shared>, to_loop: Sender<Input>) {
        let s = tcp.as_raw_socket() as usize;
        // SAFETY: a manual-reset event for the socket's FD_ACCEPT.
        let Some(ev) = owned(unsafe { CreateEventW(std::ptr::null(), 1, 0, std::ptr::null()) }) else { return };
        // SAFETY: selects FD_ACCEPT on our listening socket, which makes it non-blocking.
        if unsafe { WSAEventSelect(s, raw(&ev) as isize, FD_ACCEPT as i32) } != 0 {
            return;
        }
        let events = [raw(&ev), raw(&shared.stop_accept)];
        while shared.accepting.load(Ordering::SeqCst) {
            // Reset before the accept, which re-arms FD_ACCEPT: one arriving after it sets it.
            // SAFETY: our event.
            unsafe { ResetEvent(raw(&ev)) };
            match tcp.accept() {
                Ok((stream, _)) => {
                    // It takes the listener's event selection: dropped, so it can block.
                    // SAFETY: a socket we own.
                    unsafe { WSAEventSelect(stream.as_raw_socket() as usize, 0, 0) };
                    let (to_loop, connecting) = (to_loop.clone(), shared.connecting.clone());
                    connecting.fetch_add(1, Ordering::SeqCst);
                    let started = std::thread::Builder::new()
                        .name("ordos-auth".into())
                        .stack_size(64 * 1024)
                        .spawn(move || match verify(stream) {
                            Some(conn) => {
                                let _ = to_loop.send(Input::Connected(conn));
                            }
                            None => {
                                // A move waiting for connections in flight learns this one went.
                                connecting.fetch_sub(1, Ordering::SeqCst);
                                let _ = to_loop.send(Input::Wake);
                            }
                        });
                    if started.is_err() {
                        shared.connecting.fetch_sub(1, Ordering::SeqCst);
                    }
                }
                // Nothing waiting (or an error): until one is, or the accept thread stops.
                Err(_) => {
                    // SAFETY: two events we own.
                    if unsafe { WaitForMultipleObjects(2, events.as_ptr(), 0, INFINITE) } != 0 {
                        break;
                    }
                }
            }
        }
        // SAFETY: no event on the socket from here (it stays non-blocking).
        unsafe { WSAEventSelect(s, 0, 0) };
    }

    /// Reads the client's line a byte at a time (nothing past it is taken) and checks its nonce.
    fn verify(mut stream: TcpStream) -> Option<Connection> {
        let _ = stream.set_nonblocking(false);
        // A client sends its nonce at once; one that doesn't is not left counted as connecting.
        let _ = stream.set_read_timeout(Some(std::time::Duration::from_secs(10)));
        let mut line = Vec::new();
        let mut b = [0u8; 1];
        while line.len() < 255 {
            match stream.read(&mut b) {
                Ok(1) if b[0] == b'\n' => break,
                Ok(1) => line.push(b[0]),
                _ => break,
            }
        }
        let low = verify_line(&String::from_utf8_lossy(&line))?;
        let _ = stream.set_read_timeout(None);
        Some(Connection::new(stream, low, None))
    }

    impl Listener {
        fn start_threads(&mut self) -> std::io::Result<()> {
            // SAFETY: resets the shutdown event.
            unsafe { ResetEvent(raw(&self.shared.shutdown)) };
            self.shared.running.store(true, Ordering::SeqCst);
            for (i, pl) in self.pipes.iter_mut().enumerate() {
                let Some(p) = &pl.pipe else { continue };
                let h = raw(p) as usize;
                let (low, shared) = (pl.low, self.shared.clone());
                match std::thread::Builder::new()
                    .name("ordos-pipe".into())
                    .stack_size(64 * 1024)
                    .spawn(move || pipe_thread(h, low, shared))
                {
                    Ok(t) => pl.thread = Some(t),
                    Err(e) if i == 0 => return Err(e),
                    Err(_) => {}
                }
            }
            self.start_accept()
        }

        /// Starts the loopback socket's accept thread, unless it runs.
        fn start_accept(&mut self) -> std::io::Result<()> {
            if self.accept.is_none() {
                if let Some(tcp) = &self.tcp {
                    let tcp = tcp.try_clone()?;
                    // SAFETY: resets our stop event.
                    unsafe { ResetEvent(raw(&self.shared.stop_accept)) };
                    self.shared.accepting.store(true, Ordering::SeqCst);
                    let (shared, to_loop) = (self.shared.clone(), self.to_loop.clone());
                    self.accept = Some(
                        std::thread::Builder::new()
                            .name("ordos-accept".into())
                            .stack_size(64 * 1024)
                            .spawn(move || accept_thread(tcp, shared, to_loop))?,
                    );
                }
            }
            Ok(())
        }

        /// Stops the accept thread without its taking another connection.
        fn stop_accept(&mut self) {
            self.shared.accepting.store(false, Ordering::SeqCst);
            // SAFETY: wakes the accept thread.
            unsafe { SetEvent(raw(&self.shared.stop_accept)) };
            if let Some(t) = self.accept.take() {
                let _ = t.join();
            }
        }

        /// Takes no more connections from the loopback socket until resumed; the pipes go on
        /// handing out nonces, whose clients wait in the socket's queue.
        pub fn pause(&mut self) {
            self.stop_accept();
        }

        /// Connections taken and not yet in the loop's hands (Listener::connecting).
        pub fn connecting(&self) -> usize {
            self.shared.connecting.load(Ordering::SeqCst)
        }

        /// The loop has taken one (Listener::taken).
        pub fn taken(&self) {
            let _ = self.shared.connecting.try_update(Ordering::SeqCst, Ordering::SeqCst, |n| n.checked_sub(1));
        }

        /// Stops the pipe threads, leaving the pipes open.
        fn stop_threads(&mut self) {
            self.shared.running.store(false, Ordering::SeqCst);
            // SAFETY: wakes every waiting pipe thread.
            unsafe { SetEvent(raw(&self.shared.shutdown)) };
            for pl in &mut self.pipes {
                if let Some(t) = pl.thread.take() {
                    let _ = t.join();
                }
            }
        }

        fn make_low_pipe(&mut self) {
            if !has_low_pipe() || self.pipes[1].pipe.is_some() {
                return;
            }
            self.pipes[1].pipe = create_pipe(&low_pipe_name(&self.label), "LW", true).ok();
        }

        fn empty(label: &str, to_loop: Sender<Input>) -> std::io::Result<Listener> {
            // SAFETY: a manual-reset event, initially clear.
            let shutdown = owned(unsafe { CreateEventW(std::ptr::null(), 1, 0, std::ptr::null()) })
                .ok_or_else(win::last_error)?;
            // SAFETY: a manual-reset event, initially clear.
            let stop_accept = owned(unsafe { CreateEventW(std::ptr::null(), 1, 0, std::ptr::null()) })
                .ok_or_else(win::last_error)?;
            Ok(Listener {
                label: label.to_owned(),
                shared: Arc::new(Shared {
                    running: AtomicBool::new(false),
                    port: AtomicU16::new(0),
                    shutdown,
                    accepting: AtomicBool::new(false),
                    stop_accept,
                    connecting: Arc::default(),
                }),
                pipes: [
                    PipeListener { pipe: None, low: false, thread: None },
                    PipeListener { pipe: None, low: true, thread: None },
                ],
                tcp: None,
                to_loop,
                accept: None,
            })
        }

        pub fn listen(label: &str, to_loop: Sender<Input>) -> std::io::Result<Listener> {
            let mut l = Listener::empty(label, to_loop)?;
            let tcp = TcpListener::bind(SocketAddrV4::new(Ipv4Addr::LOCALHOST, 0))?;
            l.shared.port.store(tcp.local_addr()?.port(), Ordering::SeqCst);
            l.tcp = Some(tcp);
            l.pipes[0].pipe = Some(create_pipe(&pipe_name(label), server_label(), false)?);
            l.make_low_pipe();
            if let Err(e) = l.start_threads() {
                l.cleanup();
                return Err(e);
            }
            Ok(l)
        }

        pub fn rename(&mut self, label: &str) -> std::io::Result<()> {
            self.stop_threads();
            let pipe = match create_pipe(&pipe_name(label), server_label(), true) {
                Ok(p) => p,
                Err(e) => {
                    let _ = self.start_threads();
                    return Err(e);
                }
            };
            self.label = label.to_owned();
            self.pipes[0].pipe = Some(pipe);
            // The new low pipe before the old one goes, as the first.
            let old_low = self.pipes[1].pipe.take();
            self.make_low_pipe();
            drop(old_low);
            self.start_threads()
        }

        pub fn export(&mut self, child: &crate::process::Process) -> std::io::Result<ListenerHandoff> {
            // Nothing taken from here: what connects next is the new build's.
            self.stop_accept();
            self.stop_threads();
            let target = child.raw();
            let pipe = win::duplicate_into(raw(self.pipes[0].pipe.as_ref().unwrap()), target)?;
            let low = match &self.pipes[1].pipe {
                Some(p) => win::duplicate_into(raw(p), target).unwrap_or(0),
                None => 0,
            };
            let listen = match &self.tcp {
                Some(t) => socket_export_raw(t.as_raw_socket(), child.pid())?,
                None => Vec::new(),
            };
            Ok(ListenerHandoff {
                pipe,
                port: self.shared.port.load(Ordering::SeqCst),
                nonces: nonces::export(),
                low,
                listen,
            })
        }

        /// After a pause, or a move that failed: the pipe threads if they stopped (a move),
        /// and the accept thread.
        pub fn resume(&mut self) {
            if self.pipes[0].thread.is_none() {
                self.make_low_pipe();
                let _ = self.start_threads();
            } else {
                let _ = self.start_accept();
            }
        }

        pub fn import(label: &str, h: &ListenerHandoff, to_loop: Sender<Input>) -> std::io::Result<Listener> {
            let mut l = Listener::empty(label, to_loop)?;
            if h.low != 0 {
                l.pipes[1].pipe = win::adopt(h.low);
            }
            nonces::import(&h.nonces);
            l.pipes[0].pipe = win::adopt(h.pipe);
            l.shared.port.store(h.port, Ordering::SeqCst);
            if !h.listen.is_empty() {
                l.tcp = Some(TcpListener::from(socket_import_raw(&h.listen)?));
            }
            l.make_low_pipe();
            l.start_threads()?;
            Ok(l)
        }

        pub fn cleanup(&mut self) {
            self.shared.running.store(false, Ordering::SeqCst);
            // SAFETY: wakes the pipe threads.
            unsafe { SetEvent(raw(&self.shared.shutdown)) };
            for pl in &mut self.pipes {
                if let Some(t) = pl.thread.take() {
                    let _ = t.join();
                }
                pl.pipe = None;
            }
            self.stop_accept();
            self.tcp = None;
        }
    }

    /// Opens a server's pipe, waiting while its one instance is between clients; a pipe that
    /// isn't there fails at once (no server).
    fn open_pipe(name: &str) -> Result<std::fs::File, u32> {
        let n = wide(name);
        loop {
            // SAFETY: opens the pipe for reading and writing.
            let h = unsafe {
                CreateFileW(n.as_ptr(), GENERIC_READ | GENERIC_WRITE, 0, std::ptr::null(), OPEN_EXISTING, 0, std::ptr::null_mut())
            };
            if let Some(h) = owned(h) {
                return Ok(std::fs::File::from(h));
            }
            // SAFETY: read straight after the call.
            let err = unsafe { GetLastError() };
            if err != ERROR_PIPE_BUSY {
                return Err(err);
            }
            // SAFETY: waits for the instance.
            if unsafe { WaitNamedPipeW(n.as_ptr(), PIPE_WAIT_TIMEOUT_MS) } == 0 {
                // SAFETY: read straight after the call.
                return Err(unsafe { GetLastError() });
            }
        }
    }

    fn busy() -> std::io::Error {
        std::io::Error::new(std::io::ErrorKind::ResourceBusy, "the server didn't answer")
    }

    pub fn connect(label: &str) -> std::io::Result<TcpStream> {
        // A process below the server's integrity level is refused the first pipe by its label,
        // and uses the low pipe.
        let mut pipe = match open_pipe(&pipe_name(label)) {
            Ok(p) => p,
            Err(ERROR_ACCESS_DENIED) => open_pipe(&low_pipe_name(label)).map_err(|_| busy())?,
            Err(ERROR_FILE_NOT_FOUND) => {
                return Err(std::io::Error::new(std::io::ErrorKind::ConnectionRefused, "no server"));
            }
            Err(_) => return Err(busy()),
        };
        let mut buf = [0u8; 127];
        let mut n = 0u32;
        // SAFETY: reads into buf from the pipe we opened.
        if unsafe { ReadFile(raw(&pipe), buf.as_mut_ptr(), buf.len() as u32, &mut n, std::ptr::null_mut()) } == 0 || n == 0 {
            return Err(busy());
        }
        let _ = pipe.flush();
        drop(pipe);
        let text = String::from_utf8_lossy(&buf[..n as usize]).into_owned();
        let text = text.split('\n').next().unwrap_or("");
        let (port, nonce) = text.split_once(':').ok_or_else(busy)?;
        let port: u32 = port.trim().parse().unwrap_or(0);
        if port == 0 || port > 65535 {
            return Err(busy());
        }
        let mut s = TcpStream::connect(SocketAddrV4::new(Ipv4Addr::LOCALHOST, port as u16)).map_err(|_| busy())?;
        s.write_all(format!("{nonce}\n").as_bytes())?;
        Ok(s)
    }

    fn socket_export_raw(sock: u64, pid: u32) -> std::io::Result<Vec<u8>> {
        // SAFETY: info is filled for process pid.
        unsafe {
            let mut info: WSAPROTOCOL_INFOW = std::mem::zeroed();
            if WSADuplicateSocketW(sock as usize, pid, &mut info) != 0 {
                return Err(std::io::Error::last_os_error());
            }
            let p = &info as *const WSAPROTOCOL_INFOW as *const u8;
            Ok(std::slice::from_raw_parts(p, std::mem::size_of::<WSAPROTOCOL_INFOW>()).to_vec())
        }
    }

    fn socket_import_raw(bytes: &[u8]) -> std::io::Result<std::os::windows::io::OwnedSocket> {
        if bytes.len() != std::mem::size_of::<WSAPROTOCOL_INFOW>() {
            return Err(std::io::Error::other("not a socket's description"));
        }
        // Winsock is started by std's first socket.
        let _ = std::net::UdpSocket::bind("127.0.0.1:0");
        // SAFETY: the bytes are a WSAPROTOCOL_INFOW another process made for this one.
        unsafe {
            let mut info: WSAPROTOCOL_INFOW = std::mem::zeroed();
            std::ptr::copy_nonoverlapping(bytes.as_ptr(), &mut info as *mut _ as *mut u8, bytes.len());
            let s = WSASocketW(FROM_PROTOCOL_INFO, FROM_PROTOCOL_INFO, FROM_PROTOCOL_INFO, &info, 0, 0);
            if s == usize::MAX {
                return Err(std::io::Error::last_os_error());
            }
            // An event the old build selected on the socket keeps it non-blocking: drop it, so
            // the connection can be made blocking.
            WSAEventSelect(s, 0, 0);
            Ok(std::os::windows::io::OwnedSocket::from_raw_socket(s as u64))
        }
    }

    /// Whether the socket has data (or its end) within `ms` (WSAPoll), so a read won't wait.
    pub fn readable(s: &TcpStream, ms: i32) -> std::io::Result<bool> {
        use std::os::windows::io::AsRawSocket;
        use windows_sys::Win32::Networking::WinSock::{WSAPoll, POLLRDNORM, WSAPOLLFD};
        let mut fd = WSAPOLLFD { fd: s.as_raw_socket() as usize, events: POLLRDNORM, revents: 0 };
        // SAFETY: one poll descriptor for a socket this connection owns.
        let n = unsafe { WSAPoll(&mut fd, 1, ms) };
        if n < 0 {
            return Err(std::io::Error::last_os_error());
        }
        Ok(n > 0)
    }

    pub fn socket_export(s: &TcpStream, pid: u32) -> std::io::Result<Vec<u8>> {
        socket_export_raw(s.as_raw_socket(), pid)
    }

    pub fn socket_import(bytes: &[u8]) -> std::io::Result<TcpStream> {
        Ok(TcpStream::from(socket_import_raw(bytes)?))
    }
}

#[cfg(unix)]
mod os {
    use super::*;
    use std::os::fd::{AsRawFd, FromRawFd, OwnedFd, RawFd};
    use std::os::unix::net::{UnixListener, UnixStream};
    use std::sync::Arc;
    use std::sync::atomic::{AtomicBool, AtomicUsize, Ordering};

    pub struct Listener {
        listener: Option<UnixListener>,
        accept: Option<std::thread::JoinHandle<()>>,
        path: String,
        to_loop: Sender<Input>,
        stopping: Arc<AtomicBool>,
        /// The write end of the accept thread's wake pipe, while it runs.
        wake: Option<OwnedFd>,
        /// Connections taken from the socket that the loop hasn't taken yet (in its queue as
        /// Input::Connected).
        connecting: Arc<AtomicUsize>,
    }

    /// A pipe, close-on-exec: (read end, write end).
    fn wake_pipe() -> std::io::Result<(OwnedFd, OwnedFd)> {
        let mut fds = [0; 2];
        // SAFETY: fills two descriptors we own from here.
        if unsafe { libc::pipe(fds.as_mut_ptr()) } != 0 {
            return Err(std::io::Error::last_os_error());
        }
        // SAFETY: the pipe's descriptors, just made.
        unsafe {
            for fd in fds {
                libc::fcntl(fd, libc::F_SETFD, libc::FD_CLOEXEC);
            }
            Ok((OwnedFd::from_raw_fd(fds[0]), OwnedFd::from_raw_fd(fds[1])))
        }
    }

    fn peer_pid(s: &UnixStream) -> Option<u32> {
        #[cfg(target_os = "linux")]
        {
            let mut cred = libc::ucred { pid: 0, uid: 0, gid: 0 };
            let mut len = std::mem::size_of::<libc::ucred>() as libc::socklen_t;
            // SAFETY: SO_PEERCRED fills a ucred.
            let r = unsafe {
                libc::getsockopt(s.as_raw_fd(), libc::SOL_SOCKET, libc::SO_PEERCRED, &mut cred as *mut _ as *mut libc::c_void, &mut len)
            };
            (r == 0 && cred.pid > 0).then_some(cred.pid as u32)
        }
        #[cfg(not(target_os = "linux"))]
        {
            let _ = s;
            None
        }
    }

    /// Accepts clients while the listener accepts. It takes a connection only once poll says
    /// one waits, and stops on its wake pipe without taking one: a client connecting while it
    /// is stopped (a pause, a move) stays in the socket's queue for whoever accepts next, this
    /// build again or the new one, as the C's accept in the loop left it.
    fn accept_thread(l: UnixListener, to_loop: Sender<Input>, stopping: Arc<AtomicBool>, wake: OwnedFd, connecting: Arc<AtomicUsize>) {
        if l.set_nonblocking(true).is_err() {
            return;
        }
        loop {
            if stopping.load(Ordering::SeqCst) {
                return;
            }
            let mut fds = [
                libc::pollfd { fd: l.as_raw_fd(), events: libc::POLLIN, revents: 0 },
                libc::pollfd { fd: wake.as_raw_fd(), events: libc::POLLIN, revents: 0 },
            ];
            // SAFETY: two pollfds for descriptors we hold.
            let r = unsafe { libc::poll(fds.as_mut_ptr(), 2, -1) };
            if r < 0 {
                if std::io::Error::last_os_error().kind() == std::io::ErrorKind::Interrupted {
                    continue;
                }
                return;
            }
            if fds[1].revents != 0 || stopping.load(Ordering::SeqCst) {
                return;
            }
            // A shut-down socket polls as hung up and fails every accept from then on.
            if fds[0].revents & (libc::POLLHUP | libc::POLLNVAL | libc::POLLERR) != 0 && fds[0].revents & libc::POLLIN == 0 {
                return;
            }
            let s = match l.accept() {
                Ok((s, _)) => s,
                Err(e) if matches!(e.kind(), std::io::ErrorKind::Interrupted | std::io::ErrorKind::WouldBlock) => continue,
                Err(e) if matches!(e.raw_os_error(), Some(libc::EINVAL) | Some(libc::EBADF)) => return,
                Err(_) => continue,
            };
            let _ = s.set_nonblocking(false);
            let pid = peer_pid(&s);
            connecting.fetch_add(1, Ordering::SeqCst);
            if to_loop.send(Input::Connected(Connection::new(s, false, pid))).is_err() {
                connecting.fetch_sub(1, Ordering::SeqCst);
                return;
            }
        }
    }

    impl Listener {
        fn start(&mut self) -> std::io::Result<()> {
            if self.accept.is_none() {
                if let Some(l) = &self.listener {
                    let l = l.try_clone()?;
                    let (wake_rd, wake_wr) = wake_pipe()?;
                    let (to_loop, connecting) = (self.to_loop.clone(), self.connecting.clone());
                    self.stopping.store(false, Ordering::SeqCst);
                    let stopping = self.stopping.clone();
                    self.accept = Some(
                        std::thread::Builder::new()
                            .name("ordos-accept".into())
                            .stack_size(64 * 1024)
                            .spawn(move || accept_thread(l, to_loop, stopping, wake_rd, connecting))?,
                    );
                    self.wake = Some(wake_wr);
                }
            }
            Ok(())
        }

        /// Stops the accept thread without its taking another connection.
        fn stop(&mut self) {
            self.stopping.store(true, Ordering::SeqCst);
            if let Some(w) = self.wake.take() {
                // SAFETY: one byte to our pipe wakes the accept thread's poll.
                unsafe { libc::write(w.as_raw_fd(), b"x".as_ptr() as *const libc::c_void, 1) };
            }
            if let Some(t) = self.accept.take() {
                let _ = t.join();
            }
        }

        /// Takes no more connections until resumed: clients wait in the socket's queue.
        pub fn pause(&mut self) {
            self.stop();
        }

        /// Connections taken and not yet in the loop's hands (Listener::connecting).
        pub fn connecting(&self) -> usize {
            self.connecting.load(Ordering::SeqCst)
        }

        /// The loop has taken one (Listener::taken).
        pub fn taken(&self) {
            let _ = self.connecting.try_update(Ordering::SeqCst, Ordering::SeqCst, |n| n.checked_sub(1));
        }

        /// The socket at `path`, made owner-only (server_create_socket's umask). A socket a live
        /// server holds is refused (AddrInUse), so two clients starting one world start one
        /// server; a stale file nobody answers on is removed first.
        pub fn listen(path: &str, to_loop: Sender<Input>) -> std::io::Result<Listener> {
            match UnixStream::connect(path) {
                Ok(_) => {
                    return Err(std::io::Error::new(std::io::ErrorKind::AddrInUse, "a server already listens there"));
                }
                Err(e) if e.raw_os_error() == Some(libc::ECONNREFUSED) => {
                    let _ = std::fs::remove_file(path);
                }
                Err(_) => {}
            }
            // SAFETY: umask around the bind, as server_create_socket did.
            let old = unsafe { libc::umask(libc::S_IXUSR | libc::S_IRWXG | libc::S_IRWXO) };
            let bound = UnixListener::bind(path);
            // SAFETY: restores the umask.
            unsafe { libc::umask(old) };
            let mut l = Listener {
                listener: Some(bound?),
                accept: None,
                path: path.to_owned(),
                to_loop,
                stopping: Arc::default(),
                wake: None,
                connecting: Arc::default(),
            };
            l.start()?;
            Ok(l)
        }

        pub fn rename(&mut self, path: &str) -> std::io::Result<()> {
            std::fs::rename(&self.path, path)?;
            self.path = path.to_owned();
            Ok(())
        }

        /// The socket stays open across exec at its number. Nothing is taken from it from here:
        /// what connects next is the new build's.
        pub fn export(&mut self, _child: &crate::process::Process) -> std::io::Result<ListenerHandoff> {
            self.stop();
            let l = self.listener.as_ref().ok_or_else(|| std::io::Error::other("closed"))?;
            let fd = l.as_raw_fd();
            // SAFETY: clears close-on-exec on our socket.
            if unsafe { libc::fcntl(fd, libc::F_SETFD, 0) } != 0 {
                return Err(std::io::Error::last_os_error());
            }
            Ok(ListenerHandoff { listen: fd.to_string().into_bytes(), ..Default::default() })
        }

        pub fn resume(&mut self) {
            let _ = self.start();
        }

        pub fn import(path: &str, h: &ListenerHandoff, to_loop: Sender<Input>) -> std::io::Result<Listener> {
            let fd = fd_of(&h.listen)?;
            // SAFETY: inherited at this number; ours from here.
            let l = unsafe {
                libc::fcntl(fd, libc::F_SETFD, libc::FD_CLOEXEC);
                UnixListener::from_raw_fd(fd)
            };
            let mut l = Listener {
                listener: Some(l),
                accept: None,
                path: path.to_owned(),
                to_loop,
                stopping: Arc::default(),
                wake: None,
                connecting: Arc::default(),
            };
            l.start()?;
            Ok(l)
        }

        pub fn cleanup(&mut self) {
            self.stop();
            if let Some(l) = self.listener.take() {
                // SAFETY: no one accepts on it from here.
                unsafe { libc::shutdown(l.as_raw_fd(), libc::SHUT_RDWR) };
            }
        }
    }

    fn fd_of(bytes: &[u8]) -> std::io::Result<RawFd> {
        std::str::from_utf8(bytes)
            .ok()
            .and_then(|s| s.parse::<RawFd>().ok())
            .ok_or_else(|| std::io::Error::other("not a descriptor number"))
    }

    pub fn connect(path: &str) -> std::io::Result<UnixStream> {
        UnixStream::connect(path).map_err(|e| match e.raw_os_error() {
            Some(libc::ENOENT) | Some(libc::ECONNREFUSED) => {
                std::io::Error::new(std::io::ErrorKind::ConnectionRefused, "no server")
            }
            _ => e,
        })
    }

    pub fn socket_export(s: &UnixStream, _pid: u32) -> std::io::Result<Vec<u8>> {
        let fd = s.as_raw_fd();
        // SAFETY: clears close-on-exec on our socket.
        if unsafe { libc::fcntl(fd, libc::F_SETFD, 0) } != 0 {
            return Err(std::io::Error::last_os_error());
        }
        Ok(fd.to_string().into_bytes())
    }

    pub fn socket_import(bytes: &[u8]) -> std::io::Result<UnixStream> {
        let fd = fd_of(bytes)?;
        // SAFETY: inherited at this number; ours from here.
        unsafe {
            libc::fcntl(fd, libc::F_SETFD, libc::FD_CLOEXEC);
            Ok(UnixStream::from_raw_fd(fd))
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn nonces_are_used_once_and_low_ones_stay_behind() {
        let a = "a".repeat(64);
        let b = "b".repeat(64);
        nonces::add(&a, false);
        nonces::add(&b, true);
        let exported = nonces::export();
        assert!(exported.contains(&a));
        assert!(!exported.contains(&b));
        assert_eq!(verify_line(&format!("TTY:tok:{a}")), None);
        assert_eq!(verify_line(&a), Some(false));
        assert_eq!(verify_line(&a), None);
        assert_eq!(verify_line(&b), Some(true));
        assert_eq!(verify_line("nope"), None);
        let c = "c".repeat(64);
        nonces::import(&format!("  {c} short"));
        assert_eq!(verify_line(&c), Some(false));
    }

    fn label() -> String {
        if cfg!(windows) {
            format!("ordos-p1-test-{}", std::process::id())
        } else {
            std::env::temp_dir().join(format!("ordos-p1-test-{}", std::process::id())).display().to_string()
        }
    }

    #[test]
    fn a_client_connects_and_bytes_go_both_ways() {
        let mut r = crate::reactor::Reactor::new();
        let label = label();
        let listener = Listener::listen(&label, r.sender()).unwrap();
        let mut client = connect(&label).unwrap();
        let mut conn = match r.next() {
            Input::Connected(c) => c,
            _ => panic!("no connection"),
        };
        assert!(!conn.low_trust);
        // A second server for the same world is refused while this one listens.
        assert!(Listener::listen(&label, r.sender()).is_err());
        conn.start(42, r.sender()).unwrap();
        client.write_all(b"hello").unwrap();
        let mut got = Vec::new();
        while got.len() < 5 {
            match r.next() {
                Input::ClientFrame(42, Some(b)) => got.extend(b),
                // The refused server's probe (Unix) is a client that came and went.
                Input::Connected(_) => {}
                _ => panic!("unexpected input"),
            }
        }
        assert_eq!(got, b"hello");
        conn.send(b"back").unwrap();
        let mut buf = [0u8; 4];
        client.read_exact(&mut buf).unwrap();
        assert_eq!(&buf, b"back");
        let deadline = std::time::Instant::now() + std::time::Duration::from_secs(5);
        while conn.queued() != 0 && std::time::Instant::now() < deadline {
            std::thread::yield_now();
        }
        assert_eq!(conn.queued(), 0);
        drop(client);
        loop {
            if let Input::ClientFrame(42, None) = r.next() {
                break;
            }
        }
        drop(listener);
        let err = connect(&label).unwrap_err();
        assert_eq!(err.kind(), std::io::ErrorKind::ConnectionRefused);
    }

    /// A paused listener takes no client: one connecting meanwhile waits in the socket's queue
    /// (its connect returns), reaches the loop only once the listener resumes, and counts as
    /// connecting until the loop takes it. Before, the accept thread went on taking clients
    /// while the loop's thread handed the server over, and one taken then was lost with the
    /// old build (ordos/ordos#18's wait-move, reset).
    #[test]
    fn a_paused_listener_leaves_a_client_queued_until_it_resumes() {
        let mut r = crate::reactor::Reactor::new();
        let label = format!("{}-pause", label());
        let mut listener = Listener::listen(&label, r.sender()).unwrap();
        listener.pause();
        let client = std::thread::spawn({
            let label = label.clone();
            move || connect(&label).unwrap()
        })
        .join()
        .unwrap();
        // Nothing reaches the loop while paused: the timer comes first.
        r.timer(7, std::time::Duration::from_millis(300));
        match r.next() {
            Input::Timer(7) => {}
            Input::Connected(_) => panic!("a paused listener took a client"),
            _ => panic!("unexpected input"),
        }
        assert_eq!(listener.connecting(), 0);
        listener.resume();
        let mut conn = loop {
            match r.next() {
                Input::Connected(c) => break c,
                Input::Wake => {}
                _ => panic!("unexpected input"),
            }
        };
        assert_eq!(listener.connecting(), 1, "taken, not yet the loop's");
        listener.taken();
        assert_eq!(listener.connecting(), 0);
        conn.start(43, r.sender()).unwrap();
        drop(client);
        loop {
            if let Input::ClientFrame(43, None) = r.next() {
                break;
            }
        }
    }
}
