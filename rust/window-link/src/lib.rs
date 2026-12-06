//! The window link (R3), from ordos/window's link/: server-window.c (the window as a client:
//! attach, typed keys, mouse, paste, focus, size), tty-cells.c (the cells drawing backend),
//! tty-at.c and dep/at-protocol (the in-band at-protocol for terminal clients),
//! cmd-raise-window.c (window raise, wait-shown; Win's summon as a compiled handler).

#![allow(dead_code, unused_variables)]

pub mod at;
pub mod cells;
pub mod protocol;
pub mod seams;

pub fn register(registry: &mut ordos_sessions::registry::Registry) {
    todo!("R3")
}
