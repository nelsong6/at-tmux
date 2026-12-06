//! The server's one loop: a channel every input source sends to, and timers. Replaces
//! libevent (event_base, bufferevent, evtimer). Single-threaded on the receiving side; the
//! senders are reader threads and OS callbacks.

use std::sync::mpsc;
use std::time::{Duration, Instant};

/// A pane, job, client or timer as its owner numbered it.
pub type SourceId = u64;

/// One thing that happened, delivered to the loop in arrival order.
pub enum Input {
    /// Bytes a pane's program wrote (its pseudo-console or pty), or its end (None).
    PaneOutput(SourceId, Option<Vec<u8>>),
    /// Bytes a job wrote on stdout or stderr, or its end.
    JobOutput(SourceId, Option<Vec<u8>>),
    /// A process the world started exited.
    Exited {
        pid: u32,
        status: crate::process::ExitStatus,
    },
    /// A client connected on one of the world's pipes or sockets.
    Connected(crate::ipc::Connection),
    /// A frame from a client, or its end.
    ClientFrame(SourceId, Option<Vec<u8>>),
    /// A timer fired.
    Timer(SourceId),
    /// A global key (the keyboard hook, outside any window).
    GlobalKey(crate::keys::KeyCode),
    /// A signal (Unix) or console control event (Windows) to the server.
    Signal(i32),
    /// A wake with nothing else.
    Wake,
}

/// The loop's handle: its receiver and the sender every source clones.
pub struct Reactor {
    tx: mpsc::Sender<Input>,
    rx: mpsc::Receiver<Input>,
    timers: Vec<(Instant, SourceId)>,
}

impl Reactor {
    pub fn new() -> Self {
        let (tx, rx) = mpsc::channel();
        Reactor {
            tx,
            rx,
            timers: Vec::new(),
        }
    }

    /// A sender for a reader thread or callback.
    pub fn sender(&self) -> mpsc::Sender<Input> {
        self.tx.clone()
    }

    /// Arms a one-shot timer.
    pub fn timer(&mut self, id: SourceId, after: Duration) {
        todo!("P1")
    }

    pub fn cancel_timer(&mut self, id: SourceId) {
        todo!("P1")
    }

    /// The next input, waiting for one or for the earliest timer.
    pub fn next(&mut self) -> Input {
        todo!("P1")
    }

    /// The next input if one is waiting now (the loop drains before it redraws).
    pub fn try_next(&mut self) -> Option<Input> {
        todo!("P1")
    }
}

impl Default for Reactor {
    fn default() -> Self {
        Self::new()
    }
}
