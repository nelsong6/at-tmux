//! at-tmux, compiled into at-terminal's build (ATT-49, ATT-54).
//!
//! at-terminal and at-tmux are one program: the window, the process that keeps the
//! sessions, and the `tmux` command line are roles of one artifact. This crate is
//! tmux's C (build.rs compiles what CMakeLists.txt lists) behind one entry, [`run`],
//! which is tmux's `main`: a role binary in at-terminal's workspace hands it the
//! command line and tmux decides from there whether it is the server (`-D`), a
//! command for a running server, or a client.

// The world's language is a dependency for its C, which build.rs compiles with
// tmux's (links metadata); its Rust is the window's, which the tests use.
use at_language as _;

#[cfg(windows)]
use std::ffi::{c_char, c_int, CString, OsString};

#[cfg(windows)]
unsafe extern "C" {
    /// tmux.c's `main`, kept under this name so a Rust binary can be the program.
    fn tmux_main(argc: c_int, argv: *mut *mut c_char) -> c_int;
}

/// Run tmux with these arguments, the program name first, as `tmux.exe` would from
/// the same command line. tmux ends the process itself on every path (`exit`), so
/// this returns only if it didn't, with what it would have exited with.
#[cfg(windows)]
pub fn run<I>(args: I) -> i32
where
    I: IntoIterator<Item = OsString>,
{
    let owned: Vec<CString> = args
        .into_iter()
        .map(|arg| {
            let utf8 = arg.to_string_lossy().into_owned();
            // tmux reads C strings; a NUL inside an argument can't be one.
            CString::new(utf8.replace('\0', "")).expect("no NUL left")
        })
        .collect();
    let mut argv: Vec<*mut c_char> = owned
        .iter()
        .map(|arg| arg.as_ptr() as *mut c_char)
        .collect();
    argv.push(std::ptr::null_mut());
    let argc = c_int::try_from(owned.len()).expect("fewer arguments than that");
    // SAFETY: argv holds argc valid NUL-terminated strings and a NULL after them, and
    // `owned` outlives the call; tmux_main reads them as a C main does.
    unsafe { tmux_main(argc, argv.as_mut_ptr()) }
}
