//! Requests that wait (the C's four: channel wait, wait-move, role wait, window wait-shown) in
//! one shape, so requests (R2) answers a tool's held request without depending on the piece
//! that knows when it is done (S7c channels, R5 the move, R1 roles, R3 the window). The piece
//! registers a Waiter; when the wait ends it calls `waited`, which requests' registered
//! `wait_answered` turns into the tool's answer.

use at_language::Answer;

#[derive(Clone, Debug, PartialEq, Eq)]
pub enum WaitOn {
    Channel { channel: String, lock: bool },
    Move(u64),
    Role { instance: u64, whole: bool },
    Shown { window: u32, shown: bool },
}

pub enum Waited {
    /// Answered at once.
    Now(Result<Answer, String>),
    /// Held: `waited` gives the answer later, under the ticket.
    Later,
}

pub trait Waiter {
    /// Whether this waiter is the one for `on` (by its kind).
    fn handles(&self, on: &WaitOn) -> bool;
    fn wait(&mut self, core: &mut crate::Core, ticket: u64, on: &WaitOn) -> Waited;
    /// The held wait is carried to a new build by the move.
    /// It is given the wait again, since the new build never saw it.
    fn carried(&mut self, core: &mut crate::Core, ticket: u64, on: &WaitOn) {}
    /// The asker went away.
    fn cancel(&mut self, core: &mut crate::Core, ticket: u64) {}
}

/// Starts a wait with the waiter for its kind.
pub fn wait(core: &mut crate::Core, ticket: u64, on: &WaitOn) -> Waited {
    let mut waiters = std::mem::take(&mut core.registry.waiters);
    let result = match waiters.iter_mut().find(|w| w.handles(on)) {
        Some(w) => w.wait(core, ticket, on),
        None => Waited::Now(Err("nothing waits on that here".to_string())),
    };
    let added = std::mem::take(&mut core.registry.waiters);
    waiters.extend(added);
    core.registry.waiters = waiters;
    result
}

/// A held wait ended: requests answers the tool that asked.
pub fn waited(core: &mut crate::Core, ticket: u64, result: Result<Answer, String>) {
    if let Some(answered) = core.registry.wait_answered {
        answered(core, ticket, result);
    }
}
