//! A client's frames as the server reads them (server_client_dispatch and what it calls:
//! identify, command, shell, resize, the terminal's bytes, files).

use super::client::{self, flags::*};
use super::proto::{self, *};
use super::seams;
use crate::command::{queue::Item, CmdResult, Request};
use crate::ids::*;
use crate::Core;
use prost::Message;

/// Bytes from a client's connection, or its end (proc_event_cb, then dispatch).
pub fn read(core: &mut Core, c: ClientId, bytes: Option<Vec<u8>>) {
    let Some(cl) = core.clients.get_mut(&c) else {
        return;
    };
    let Some(bytes) = bytes else {
        if !cl.has(CLIENT_DEAD) {
            client::lost(core, c);
        }
        return;
    };
    let Some(peer) = cl.peer.as_mut() else { return };
    let frames = match peer.read(&bytes) {
        Ok(f) => f,
        Err(why) => {
            crate::log_debug!("client {} sent {why}", c.0);
            client::lost(core, c);
            return;
        }
    };
    for f in frames {
        dispatch(core, c, f);
    }
}

/// One frame from a client (server_client_dispatch).
pub fn dispatch(core: &mut Core, c: ClientId, f: Frame) {
    let Some(cl) = core.clients.get(&c) else {
        return;
    };
    if cl.has(CLIENT_DEAD) {
        return;
    }
    // A message type a piece registered (connection.h) is that piece's.
    let handlers: Vec<_> = core
        .registry
        .connections
        .iter()
        .filter(|(lo, hi, _)| (*lo..=*hi).contains(&f.kind))
        .map(|(_, _, h)| *h)
        .collect();
    for h in handlers {
        if h(core, c, f.kind, &f.data) {
            return;
        }
    }
    let Some(cl) = core.clients.get(&c) else {
        return;
    };
    // The window and tools speak only their own messages, taken above.
    if cl.has(CLIENT_CELLS | CLIENT_TOOL) {
        return bad(core, c, f.kind);
    }
    let ok = match f.kind {
        MSG_IDENTIFY_CLIENTPID
        | MSG_IDENTIFY_CWD
        | MSG_IDENTIFY_ENVIRON
        | MSG_IDENTIFY_FEATURES
        | MSG_IDENTIFY_FLAGS
        | MSG_IDENTIFY_LONGFLAGS
        | MSG_IDENTIFY_STDIN
        | MSG_IDENTIFY_STDOUT
        | MSG_IDENTIFY_TERM
        | MSG_IDENTIFY_TERMINFO
        | MSG_IDENTIFY_TTYNAME
        | MSG_IDENTIFY_TTYTOKEN
        | MSG_IDENTIFY_DONE => identify(core, c, &f),
        MSG_COMMAND => command(core, c, &f.data),
        MSG_RESIZE => resize(core, c, &f.data),
        MSG_EXITING => {
            if !f.data.is_empty() {
                false
            } else {
                client::set_session(core, c, None);
                seams::recalculate_sizes(core);
                seams::tty_close(core, c);
                if let Some(cl) = core.clients.get_mut(&c) {
                    cl.send(MSG_EXITED, &[]);
                }
                true
            }
        }
        MSG_TTY_INPUT => {
            // The client's terminal's bytes, into its tty input.
            if !f.data.is_empty() {
                seams::tty_input(core, c, &f.data);
            }
            true
        }
        MSG_TTY_RESIZE => {
            if !cl.has(CLIENT_CONTROL) {
                client::update_latest(core, c);
                seams::tty_resize(core, c);
                client::after_resize(core, c);
            }
            true
        }
        MSG_WAKEUP | MSG_UNLOCK => {
            if !f.data.is_empty() {
                false
            } else {
                wakeup(core, c);
                true
            }
        }
        MSG_SHELL => f.data.is_empty() && shell(core, c),
        MSG_WRITE_READY => {
            super::file::write_ready(core, c, &f.data);
            true
        }
        MSG_READ => {
            super::file::read_data(core, c, &f.data);
            true
        }
        MSG_READ_DONE => {
            super::file::read_done(core, c, &f.data);
            true
        }
        _ => true,
    };
    if !ok {
        bad(core, c, f.kind);
    }
}

/// An invalid message ends the client (the dispatch's `bad`).
fn bad(core: &mut Core, c: ClientId, kind: u32) {
    crate::log_debug!("client {} invalid message type {kind}", c.0);
    if let Some(p) = core.clients.get_mut(&c).and_then(|cl| cl.peer.as_mut()) {
        p.kill();
    }
}

/// The terminal's size (MSG_RESIZE): the size it sent, or asked of the terminal.
fn resize(core: &mut Core, c: ClientId, data: &[u8]) -> bool {
    if !data.is_empty() && data.len() != 8 {
        return false;
    }
    let Some(cl) = core.clients.get(&c) else {
        return true;
    };
    if cl.has(CLIENT_CONTROL) {
        return true;
    }
    client::update_latest(core, c);
    if let Some((sx, sy)) = get_resize(data) {
        let sx = if sx == 0 { 80 } else { sx };
        let sy = if sy == 0 { 24 } else { sy };
        crate::log_debug!("client {} resize from msg: {sx}x{sy}", c.0);
        let (xp, yp) = core
            .clients
            .get(&c)
            .map(|cl| (cl.tty.xpixel, cl.tty.ypixel))
            .unwrap();
        seams::tty_set_size(core, c, sx, sy, xp, yp);
        seams::tty_invalidate(core, c);
        seams::tty_query_cell_size(core, c);
    } else {
        seams::tty_resize(core, c);
    }
    seams::tty_repeat_requests(core, c, false);
    client::after_resize(core, c);
    true
}

/// A suspended or locked client is back (MSG_WAKEUP, MSG_UNLOCK).
fn wakeup(core: &mut Core, c: ClientId) {
    let Some(cl) = core.clients.get_mut(&c) else {
        return;
    };
    if !cl.has(CLIENT_SUSPENDED) {
        return;
    }
    cl.flags &= !CLIENT_SUSPENDED;
    if !cl.has_terminal || cl.session.is_none() {
        return;
    }
    let s = cl.session;
    cl.activity_time = std::time::Instant::now();
    cl.activity_wall = std::time::SystemTime::now();
    seams::tty_start_tty(core, c);
    super::fns::redraw_client(core, c);
    seams::recalculate_sizes(core);
    if let Some(s) = s {
        seams::session_update_activity(core, s, Some(std::time::SystemTime::now()));
    }
}

/// -c's shell: the client is told to run its command in the world's shell, and goes
/// (server_client_dispatch_shell; ORD-109). The world's file goes with it for the log.
fn shell(core: &mut Core, c: ClientId) -> bool {
    let shell = crate::world_shell::file();
    if let Some(cl) = core.clients.get_mut(&c) {
        cl.send(MSG_SHELL, &to_c_string(&shell));
        if let Some(p) = cl.peer.as_mut() {
            p.kill();
        }
    }
    true
}

/// One identify message (server_client_dispatch_identify); false is a bad message.
fn identify(core: &mut Core, c: ClientId, f: &Frame) -> bool {
    let Some(cl) = core.clients.get_mut(&c) else {
        return true;
    };
    if cl.has(CLIENT_IDENTIFIED) {
        return false;
    }
    let data = &f.data;
    match f.kind {
        MSG_IDENTIFY_FEATURES => {
            let Some(feat) = (data.len() == 4).then(|| get_i32(data)).flatten() else {
                return false;
            };
            cl.term_features |= feat;
            crate::log_debug!("client {} IDENTIFY_FEATURES {feat:#x}", c.0);
        }
        MSG_IDENTIFY_FLAGS => {
            let Some(flags) = (data.len() == 4).then(|| get_i32(data)).flatten() else {
                return false;
            };
            cl.flags |= flags as u32 as u64;
            crate::log_debug!("client {} IDENTIFY_FLAGS {flags:#x}", c.0);
        }
        MSG_IDENTIFY_LONGFLAGS => {
            let Some(flags) = (data.len() == 8).then(|| get_u64(data)).flatten() else {
                return false;
            };
            cl.flags |= flags;
            crate::log_debug!("client {} IDENTIFY_LONGFLAGS {flags:#x}", c.0);
        }
        MSG_IDENTIFY_TERM => {
            let Some(s) = c_string(data) else {
                return false;
            };
            crate::log_debug!("client {} IDENTIFY_TERM {s}", c.0);
            cl.term_name = s;
        }
        MSG_IDENTIFY_TERMINFO => {
            let Some(s) = c_string(data) else {
                return false;
            };
            crate::log_debug!("client {} IDENTIFY_TERMINFO {s}", c.0);
            cl.term_caps.push(s);
        }
        MSG_IDENTIFY_TTYNAME => {
            let Some(s) = c_string(data) else {
                return false;
            };
            crate::log_debug!("client {} IDENTIFY_TTYNAME {s}", c.0);
            cl.ttyname = s;
        }
        MSG_IDENTIFY_CWD => {
            let Some(s) = c_string(data) else {
                return false;
            };
            crate::log_debug!("client {} IDENTIFY_CWD {s}", c.0);
            cl.cwd = Some(client::usable_cwd(&s));
        }
        MSG_IDENTIFY_STDIN => {
            if !data.is_empty() {
                return false;
            }
            // Its stdin is a terminal: its bytes ride this connection.
            cl.has_terminal = true;
            crate::log_debug!("client {} IDENTIFY_STDIN", c.0);
        }
        MSG_IDENTIFY_STDOUT => {
            if !data.is_empty() {
                return false;
            }
            crate::log_debug!("client {} IDENTIFY_STDOUT", c.0);
        }
        MSG_IDENTIFY_ENVIRON => {
            let Some(s) = c_string(data) else {
                return false;
            };
            if s.contains('=') {
                cl.environment.put(&s, 0);
            }
            crate::log_debug!("client {} IDENTIFY_ENVIRON {s}", c.0);
        }
        MSG_IDENTIFY_CLIENTPID => {
            let Some(pid) = (data.len() == 4).then(|| get_i32(data)).flatten() else {
                return false;
            };
            cl.pid = Some(pid as u32);
            crate::log_debug!("client {} IDENTIFY_CLIENTPID {pid}", c.0);
        }
        _ => {}
    }
    if f.kind != MSG_IDENTIFY_DONE {
        return true;
    }
    cl.flags |= CLIENT_IDENTIFIED;
    cl.send(MSG_HEARD, &[]);
    if cl.term_name.is_empty() {
        cl.term_name = "unknown".to_string();
    }
    let control = cl.has(CLIENT_CONTROL);
    let terminal = cl.has_terminal;
    client::set_name(core, c);
    if control {
        seams::control_start(core, c);
    } else if terminal {
        match seams::tty_init(core, c) {
            Ok(()) => {
                seams::tty_resize(core, c);
                if let Some(cl) = core.clients.get_mut(&c) {
                    cl.flags |= CLIENT_TERMINAL;
                }
            }
            Err(_) => {
                if let Some(cl) = core.clients.get_mut(&c) {
                    cl.has_terminal = false;
                }
            }
        }
    }
    // The first client loads the configuration; later ones go on, as they may have been
    // started from inside it.
    let exiting = core.clients.get(&c).is_some_and(|cl| cl.has(CLIENT_EXIT));
    if !exiting && !core.config_finished && core.clients.keys().next() == Some(&c) {
        super::cfg::start(core);
    }
    true
}

/// A command client's requests, run in its queue, then it exits unless attached
/// (server_client_dispatch_command). The payload is one language `Batch` the client parsed;
/// an empty one runs default-client-command.
fn command(core: &mut Core, c: ClientId, data: &[u8]) -> bool {
    let Some(cl) = core.clients.get(&c) else {
        return true;
    };
    if cl.has(CLIENT_EXIT) {
        return true;
    }
    // A client of the C builds (a process still running from the release before the
    // cutover) sends its command line as words, msg_command's argc and the packed argv; it is
    // read as this build's client reads its own, old names translated.
    if let Some(argv) = old_argv(data) {
        let requests = if argv.is_empty() {
            Ok(default_command(core))
        } else {
            old_requests(core, &argv)
        };
        match requests {
            Ok(requests) => {
                queue_commands(core, c, requests);
                seams::queue_callback(core, Some(c), command_done);
            }
            Err(cause) => {
                seams::queue_error(core, Some(c), &cause);
                if let Some(cl) = core.clients.get_mut(&c) {
                    cl.flags |= CLIENT_EXIT;
                }
            }
        }
        return true;
    }
    let batch = match at_language::Batch::decode(data) {
        Ok(b) => b,
        Err(e) => {
            seams::queue_error(core, Some(c), "command too long");
            if let Some(cl) = core.clients.get_mut(&c) {
                cl.flags |= CLIENT_EXIT;
            }
            crate::log_debug!("client {} sent a bad command: {e}", c.0);
            return true;
        }
    };
    let requests = if batch.requests.is_empty() {
        default_command(core)
    } else {
        batch
            .requests
            .into_iter()
            .filter_map(|r| r.request)
            .collect()
    };
    queue_commands(core, c, requests);
    seams::queue_callback(core, Some(c), command_done);
    true
}

/// The C client's command message (struct msg_command, then cmd_pack_argv's strings): argc
/// as a little-endian int, then exactly argc strings, each ending in NUL. A language Batch
/// never has that shape: its first byte is a field tag (0x0a), so its argc would need
/// hundreds of strings and the count never matches.
/// A command line as the C's client sent it (msg_command's argc, then each word NUL-ended),
/// which every build's server reads: what this build's client sends while the bridge stays
/// (PLAN section 4), so a world whose server is still the C's keeps its typed commands.
pub fn encode_argv(words: &[String]) -> Vec<u8> {
    let mut b = (words.len() as i32).to_le_bytes().to_vec();
    for w in words {
        b.extend_from_slice(w.as_bytes());
        b.push(0);
    }
    b
}

fn old_argv(data: &[u8]) -> Option<Vec<String>> {
    let argc = i32::from_le_bytes(data.get(..4)?.try_into().ok()?);
    let rest = &data[4..];
    if argc < 0 {
        return None;
    }
    if argc == 0 {
        return rest.is_empty().then(Vec::new);
    }
    if rest.last() != Some(&0) {
        return None;
    }
    let argv: Vec<String> = rest[..rest.len() - 1]
        .split(|&b| b == 0)
        .map(|w| String::from_utf8_lossy(w).into_owned())
        .collect();
    (argv.len() == argc as usize).then_some(argv)
}

/// An old command line's requests: each command, split at `;`, under this build's name when
/// it used the C's (`new-session`, `list-panes`).
fn old_requests(core: &Core, argv: &[String]) -> Result<Vec<Request>, String> {
    let mut words = Vec::new();
    for (i, part) in crate::command::parse::split_commands(argv)
        .into_iter()
        .enumerate()
    {
        if i > 0 {
            words.push(";".to_string());
        }
        if at_language::words::find(&part).is_ok() {
            words.extend(part);
        } else {
            words.extend(crate::command::parse::translate_old(core, &part));
        }
    }
    crate::command::parse::words_to_requests(&words)
}

/// default-client-command's requests (server_client_default_command).
fn default_command(core: &Core) -> Vec<Request> {
    seams::default_client_command(core)
}

/// Queues a client's requests, with its trust, unless it is read-only and one of them
/// writes (server_client_get_command, server_client_read_only).
fn queue_commands(core: &mut Core, c: ClientId, requests: Vec<Request>) {
    let Some(cl) = core.clients.get(&c) else {
        return;
    };
    let low = cl.has(CLIENT_LOWTRUST);
    if cl.has(CLIENT_READONLY) && !requests.iter().all(|r| seams::request_read_only(core, r)) {
        seams::queue_callback(core, Some(c), read_only);
        return;
    }
    for request in requests {
        seams::queue_request(core, Some(c), request, low);
    }
}

/// A read-only client's command that writes (server_client_read_only).
fn read_only(core: &mut Core, item: &mut Item) -> CmdResult {
    item.error("client is read-only");
    CmdResult::Error
}

/// A command client's commands are done: it exits unless it attached
/// (server_client_command_done).
pub fn command_done(core: &mut Core, item: &mut Item) -> CmdResult {
    let Some(c) = item.client else {
        return CmdResult::Normal;
    };
    let Some(cl) = core.clients.get_mut(&c) else {
        return CmdResult::Normal;
    };
    if !cl.has(CLIENT_ATTACHED) {
        cl.flags |= CLIENT_EXIT;
    } else if !cl.has(CLIENT_EXIT) {
        if cl.has(CLIENT_CONTROL) {
            seams::control_ready(core, c);
        }
        seams::tty_send_requests(core, c);
    }
    CmdResult::Normal
}

/// Whether `item` is all a command client has left before it exits: a wait-for that a move
/// carries (server_client_command_waits_last).
pub fn command_waits_last(core: &Core, item: &Item) -> bool {
    seams::queue_waits_last(core, item, command_done)
}

/// The Batch a command line becomes on the wire.
pub fn encode_command(requests: Vec<Request>) -> Vec<u8> {
    let requests = requests
        .into_iter()
        .map(|r| at_language::Request { request: Some(r) })
        .collect();
    at_language::Batch { requests }.encode_to_vec()
}

#[cfg(test)]
mod old_client {
    use super::*;

    fn pack(argv: &[&str]) -> Vec<u8> {
        let words: Vec<String> = argv.iter().map(|a| a.to_string()).collect();
        encode_argv(&words)
    }

    #[test]
    fn this_clients_words_are_the_c_clients_bytes() {
        // msg_command's argc (LE) and each word NUL-ended, as client.c's cmd_pack_argv packed
        // them for the C's server_client_dispatch_command.
        let mut c = 2i32.to_le_bytes().to_vec();
        c.extend_from_slice(b"session\0list\0");
        assert_eq!(pack(&["session", "list"]), c);
        assert_eq!(pack(&[]), 0i32.to_le_bytes().to_vec());
    }

    #[test]
    fn reads_the_c_clients_argv() {
        assert_eq!(old_argv(&pack(&[])), Some(vec![]));
        assert_eq!(
            old_argv(&pack(&["new-session", "-d", "-s", "a b"])),
            Some(vec![
                "new-session".into(),
                "-d".into(),
                "-s".into(),
                "a b".into()
            ])
        );
    }

    #[test]
    fn a_batch_is_never_argv() {
        let r = at_language::words::parse(&["session".into(), "new".into(), "-d".into()]);
        let requests = vec![r.expect("session new parses").request.expect("a request")];
        assert_eq!(old_argv(&encode_command(requests)), None);
        assert_eq!(old_argv(&encode_command(vec![])), None);
    }

    #[test]
    fn old_names_become_requests() {
        let mut core = crate::command::testing::core();
        crate::commands::register(&mut core.registry);
        let argv: Vec<String> = ["new-session", "-d", ";", "list-panes"]
            .iter()
            .map(|s| s.to_string())
            .collect();
        let requests = old_requests(&core, &argv).expect("old names translate");
        assert_eq!(requests.len(), 2);
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_command_is_a_batch_on_the_wire() {
        let bytes = encode_command(vec![]);
        assert!(bytes.is_empty());
        let back = at_language::Batch::decode(&bytes[..]).unwrap();
        assert!(back.requests.is_empty());
        let r = Request::StartServer(at_language::StartServer {});
        let bytes = encode_command(vec![r.clone()]);
        let back = at_language::Batch::decode(&bytes[..]).unwrap().requests;
        assert_eq!(back[0].request, Some(r));
    }
}
