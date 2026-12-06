//! Saving and restoring (S10): the session set (session-set.c) and sessions' part of the move
//! (server-upgrade.c), with the hand-over encoding every part writes (handover.c).

pub mod handover;

/// The restore and hand-over state (S10 defines its fields).
#[derive(Default)]
pub struct State {}
