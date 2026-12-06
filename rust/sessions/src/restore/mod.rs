//! Saving and restoring (S10): the session set (session-set.c) and sessions' part of the move
//! (server-upgrade.c), with the hand-over encoding every part writes (handover.c).

pub mod handover;

/// The restore and hand-over state: handover.c's process records, which every part reaches.
#[derive(Debug, Default)]
pub struct State {
    pub handover: handover::State,
}
