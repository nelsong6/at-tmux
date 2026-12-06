//! The world's pipes: `\\.\pipe\ordos-<user>-<world>` and its low-integrity twin on Windows
//! (win32-ipc.c), a Unix socket elsewhere. A connection carries frames; the frames' format is
//! sessions' (server::proto).

use crate::reactor::{Input, SourceId};
use std::sync::mpsc::Sender;

pub struct Listener {
    pub label: String,
}

pub struct Connection {
    pub id: SourceId,
    /// Below the server's integrity level (an agent at Low): server-low.c's gate applies.
    pub low_trust: bool,
    /// The connecting process, when the OS says.
    pub pid: Option<u32>,
}

impl Listener {
    pub fn listen(label: &str, to_loop: Sender<Input>) -> std::io::Result<Listener> {
        todo!("P1: win32-ipc.c")
    }
}

impl Connection {
    pub fn send(&mut self, frame: &[u8]) -> std::io::Result<()> {
        todo!("P1")
    }

    pub fn close(&mut self) {
        todo!("P1")
    }
}

/// A client's side: connects to a world by its label.
pub fn connect(label: &str) -> std::io::Result<std::fs::File> {
    todo!("P1")
}
