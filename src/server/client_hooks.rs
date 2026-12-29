//! What the client half (a person's command line, in its own process with no Core) tells
//! pieces that register there before it runs (flight: the moment a client lost its server).

use std::sync::OnceLock;

static LOST_SERVER: OnceLock<fn(&str)> = OnceLock::new();

/// flight's lost_server, set by the entry before the command role runs.
pub fn set_lost_server(f: fn(&str)) {
    let _ = LOST_SERVER.set(f);
}

/// The client lost the server at `socket_path`.
pub fn lost_server(socket_path: &str) {
    if let Some(f) = LOST_SERVER.get() {
        f(socket_path);
    }
}

static CRASHED: OnceLock<fn(&str)> = OnceLock::new();

/// flight's crashed, set by the entry: the record keeps why the server is crashing.
pub fn set_crashed(f: fn(&str)) {
    let _ = CRASHED.set(f);
}

/// The server is crashing (a fatal on the loop): flight records why.
pub fn crashed(why: &str) {
    if let Some(f) = CRASHED.get() {
        f(why);
    }
}
