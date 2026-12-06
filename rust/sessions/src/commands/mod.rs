//! The core's commands (S7), one module per noun, each registering its verbs. Ported from
//! the cmd-*.c files (docs/PLAN.md lists them by module). Not ported: if-shell, run-shell
//! (retired), choose-tree and customize-mode (no caller, unreachable).

pub mod buffer;
pub mod channel;
pub mod client;
pub mod command;
pub mod config;
pub mod environment;
pub mod hook;
pub mod key;
pub mod layout;
pub mod menu;
pub mod message;
pub mod option;
pub mod ordos;
pub mod palette;
pub mod pane;
pub mod pane_seams;
pub mod session;
pub mod sound;
pub mod tab;

/// The commands' own state (S7c defines its fields; S7a and S7b add theirs).
#[derive(Default)]
pub struct State {}

pub fn register(registry: &mut crate::registry::Registry) {
    todo!("S7: every module's entries")
}
