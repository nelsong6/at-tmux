//! ordos's platform (area P1): everything that differs by OS, under one interface, naming
//! nothing above it (interfaces.md 2.3). Ported from ordos/platform's C: win32/ (ConPTY,
//! pipes, jobs, the crash handler, terminfo, the keyboard hook), osdep-linux.c and
//! osdep-*-keys.c, and platform.c. Not ported: compat/, the other OSes' osdep files, imsg and
//! win32-regex (std, libc, windows-sys and the regex crate replace them).
//!
//! The server is one thread running one loop ([`reactor`]): every source of input (a pane's
//! output, a client's frames, a child exiting, a timer, a global key) is read on its own
//! thread or by the OS and delivered to the loop as a [`reactor::Input`]. The loop owns all
//! state and nothing else touches it. That replaces libevent.

#![allow(dead_code, unused_variables)]

pub mod crash;
pub mod ipc;
pub mod keys;
pub mod process;
pub mod pty;
pub mod reactor;
pub mod terminfo;
#[cfg(windows)]
pub mod windows;

/// Calls the platform makes upward, handed to it once at start by sessions (platform.c's
/// table): the log, fatal, a global key pressed, a crash.
pub struct Upcalls {
    pub log: fn(level: logline::Level, text: &str),
    pub fatal: fn(text: &str) -> !,
    pub global_key: fn(key: keys::KeyCode),
    pub crashed: fn(facts: &crash::CrashFacts),
}

/// Hands the platform its upward calls; first thing in the sessions role's start.
pub fn set_upcalls(calls: Upcalls) {
    todo!("P1: platform.c platform_set_calls")
}

/// The world's own file, the executable every role runs from (platform_world_file).
pub fn world_file() -> std::path::PathBuf {
    todo!("P1: platform.c platform_world_file")
}

/// The folder process `pid` runs in, as the OS says (osdep_get_cwd).
pub fn process_folder(pid: u32) -> Option<std::path::PathBuf> {
    todo!("P1: osdep-windows.c / osdep-linux.c")
}

/// The program process `pid` runs, as the OS says (osdep_get_name).
pub fn process_name(pid: u32) -> Option<String> {
    todo!("P1: osdep-windows.c / osdep-linux.c")
}
