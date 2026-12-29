//! ordos's sessions piece in Rust (ORD-45): tmux's core as the world runs it.
//!
//! Shape (docs/PLAN.md has the areas, their C files and their tests):
//! - All state is one [`Core`], owned by the server loop and passed as `&mut Core`. Sessions,
//!   tabs, panes, clients and images are named by their numbers ([`ids`]) and kept in maps,
//!   never by pointer (interfaces.md 2.1 rule 2), so nothing needs translating when the move
//!   carries it.
//! - A command is a typed request of the language (`at_language::request::Request`), from a
//!   tool, a person's command line (parsed once, client-side, [`command::parse`]), a config
//!   file, or a binding. There is no scripting: no `if`, no `run`, no `;` or `{ }` chains in
//!   anything built in (kb ordos-builtins-compiled-not-scripted).
//! - An event (a key, a mouse event, a menu pick, a hook) runs a typed request or a compiled
//!   [`keys::handlers::Handler`]; the world's own behaviour (the mouse, Ctrl+W, the menus, the
//!   toggles, the at menu's starts) is handlers, reading live state, never `#{...}` text.
//! - The other pieces register at start through [`registry::Registry`] (commands, events,
//!   options, formats, connections, the gate, popup programs, hand-over parts); the core never
//!   names a piece (interfaces.md 3).

#![allow(
    dead_code,
    unused_variables,
    unused_imports,
    clippy::new_without_default
)]

pub mod command;
pub mod commands;
pub mod core;
pub mod draw;
pub mod events;
pub mod format;
pub mod ids;
pub mod input;
pub mod keys;
pub mod objects;
pub mod options;
pub mod pieces;
pub mod registry;
pub mod restore;
pub mod screen;
pub mod server;
pub mod tty;
pub mod ui;
pub mod waits;
pub mod world_shell;

pub use crate::core::Core;
pub use ids::{ClientId, PaneId, SessionId, TabId};
