//! The server's one loop: a channel every input source sends to, and timers. Replaces
//! libevent (event_base, bufferevent, evtimer). Single-threaded on the receiving side; the
//! senders are reader threads and OS callbacks.

use std::sync::mpsc::{self, RecvTimeoutError};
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
    /// A client connected on one of the world's pipes or sockets. Nothing is read from it until
    /// the loop gives it its number ([`crate::ipc::Connection::start`]).
    Connected(crate::ipc::Connection),
    /// Bytes from a client, in whatever chunks were read, or its end (None).
    ClientFrame(SourceId, Option<Vec<u8>>),
    /// A timer fired.
    Timer(SourceId),
    /// A key the desktop's keyboard hook took (outside any window), with the process whose
    /// window had the focus (None if unknown) and when it went down ([`crate::timer_ms`], 0 if
    /// untimed). A key of [`crate::keys::KEYC_NONE`] is one only the key trace hears: some key
    /// went down then.
    GlobalKey {
        key: crate::keys::KeyCode,
        foreground: Option<u32>,
        at: u64,
    },
    /// A signal (Unix) or console control event (Windows) to the server, as a Unix signal
    /// number ([`crate::signal`]).
    Signal(i32),
    /// A wake with nothing else.
    Wake,
}

/// The loop's handle: its receiver and the sender every source clones.
pub struct Reactor {
    tx: mpsc::Sender<Input>,
    rx: mpsc::Receiver<Input>,
    /// Armed timers, earliest first; one per id.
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

    /// Arms a one-shot timer; one already armed with this id is moved (evtimer_add again).
    pub fn timer(&mut self, id: SourceId, after: Duration) {
        self.cancel_timer(id);
        let at = Instant::now() + after;
        let i = self.timers.partition_point(|(t, _)| *t <= at);
        self.timers.insert(i, (at, id));
    }

    pub fn cancel_timer(&mut self, id: SourceId) {
        self.timers.retain(|(_, t)| *t != id);
    }

    /// Whether a timer with this id is armed (evtimer_pending).
    pub fn timer_pending(&self, id: SourceId) -> bool {
        self.timers.iter().any(|(_, t)| *t == id)
    }

    /// The earliest timer that is due, taken off.
    fn due(&mut self, now: Instant) -> Option<SourceId> {
        match self.timers.first() {
            Some((at, _)) if *at <= now => Some(self.timers.remove(0).1),
            _ => None,
        }
    }

    /// The next input, waiting for one or for the earliest timer. A timer that is due goes
    /// first, so a busy channel can't hold it back.
    #[allow(clippy::should_implement_trait)] // it blocks, so it isn't an Iterator
    pub fn next(&mut self) -> Input {
        loop {
            let now = Instant::now();
            if let Some(id) = self.due(now) {
                return Input::Timer(id);
            }
            let got = match self.timers.first() {
                Some((at, _)) => match self.rx.recv_timeout(at.saturating_duration_since(now)) {
                    Ok(input) => Some(input),
                    Err(RecvTimeoutError::Timeout) => None,
                    Err(RecvTimeoutError::Disconnected) => unreachable!("the reactor holds a sender"),
                },
                None => Some(self.rx.recv().expect("the reactor holds a sender")),
            };
            if let Some(input) = got {
                return taken(input);
            }
        }
    }

    /// The next input if one is waiting now (the loop drains before it redraws), a due timer
    /// first.
    pub fn try_next(&mut self) -> Option<Input> {
        if let Some(id) = self.due(Instant::now()) {
            return Some(Input::Timer(id));
        }
        self.rx.try_recv().ok().map(taken)
    }
}

/// A terminal's output the loop takes gives its reader the room back (pty.rs's credit).
fn taken(input: Input) -> Input {
    if let Input::PaneOutput(id, Some(b)) = &input {
        crate::pty::taken(*id, b.len());
    }
    input
}

impl Default for Reactor {
    fn default() -> Self {
        Self::new()
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn timer_id(input: Input) -> Option<SourceId> {
        match input {
            Input::Timer(id) => Some(id),
            _ => None,
        }
    }

    #[test]
    fn timers_fire_in_order_and_once() {
        let mut r = Reactor::new();
        r.timer(2, Duration::from_millis(30));
        r.timer(1, Duration::from_millis(10));
        assert!(r.timer_pending(1));
        assert_eq!(timer_id(r.next()), Some(1));
        assert_eq!(timer_id(r.next()), Some(2));
        assert!(!r.timer_pending(2));
        assert!(r.try_next().is_none());
    }

    #[test]
    fn rearming_moves_a_timer_and_cancel_drops_it() {
        let mut r = Reactor::new();
        r.timer(1, Duration::from_millis(5));
        r.timer(1, Duration::from_millis(40));
        r.timer(2, Duration::from_millis(20));
        assert_eq!(timer_id(r.next()), Some(2));
        assert_eq!(timer_id(r.next()), Some(1));
        r.timer(3, Duration::from_millis(5));
        r.cancel_timer(3);
        assert!(!r.timer_pending(3));
        r.sender().send(Input::Wake).unwrap();
        assert!(matches!(r.next(), Input::Wake));
    }

    #[test]
    fn input_from_a_thread_wakes_the_loop_before_a_far_timer() {
        let mut r = Reactor::new();
        r.timer(9, Duration::from_secs(60));
        let tx = r.sender();
        std::thread::spawn(move || {
            std::thread::sleep(Duration::from_millis(10));
            tx.send(Input::PaneOutput(4, Some(b"hi".to_vec()))).unwrap();
        });
        match r.next() {
            Input::PaneOutput(4, Some(b)) => assert_eq!(b, b"hi"),
            _ => panic!("wrong input"),
        }
        assert!(r.timer_pending(9));
    }

    #[test]
    fn a_due_timer_goes_before_waiting_input() {
        let mut r = Reactor::new();
        r.sender().send(Input::Wake).unwrap();
        r.timer(5, Duration::ZERO);
        assert_eq!(r.try_next().and_then(timer_id), Some(5));
        assert!(matches!(r.try_next(), Some(Input::Wake)));
    }
}
