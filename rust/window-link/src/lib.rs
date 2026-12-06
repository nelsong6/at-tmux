//! The window link (R3), from ordos/window's link/: server-window.c (the window as a client:
//! attach, typed keys, mouse, paste, focus, size), tty-cells.c (the cells drawing backend),
//! tty-at.c and dep/at-protocol (the in-band at-protocol for terminal clients),
//! cmd-raise-window.c (window raise, wait-shown; Win's summon as a compiled handler).

#![allow(dead_code, unused_variables)]

pub mod at;
pub mod cells;
pub mod protocol;
pub mod raise;
pub mod seams;
pub mod window;

pub use raise::move_coming;

/// The window link's registrations with the core (window_register), before it starts: the
/// window's connection messages, its listeners, `window raise`, `window wait-shown` and
/// `window picture`, the held waits, the in-band dialect, `#{at_protocol_version}`, a pane's
/// at-protocol messages and the window's part of the move.
pub fn register(registry: &mut ordos_sessions::registry::Registry) {
    if let Err(e) = window::register(registry) {
        panic!("the window link can't register: {e}");
    }
}
