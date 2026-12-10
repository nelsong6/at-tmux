//! Saving and restoring (S10): the session set (session-set.c) and sessions' part of the move
//! (server-upgrade.c), with the hand-over encoding every part writes (handover.c).

// handover and set are C now (src/handover.c, src/session_set.c).
pub mod seams;
pub mod upgrade;

/// The restore and hand-over state: handover.c's process records, which every part reaches,
/// and session-set.c's.
#[derive(Default)]
pub struct State {
    pub handover: handover::State,
    pub set: set::State,
    /// This build is taking a server over and hasn't started reading yet (server_upgrading).
    pub upgrading: bool,
}

/// world_handing_over: is the server being taken over by this build, its state restored but
/// its panes not read yet?
pub fn handing_over(core: &crate::Core) -> bool {
    core.restore.upgrading
}
