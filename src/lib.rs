//! at-tmux, compiled into at-terminal's build (ATT-49, ATT-54).
//!
//! at-terminal and at-tmux are one program: the window, the process that keeps the
//! sessions, and the `tmux` command line are roles of one artifact. This crate is
//! tmux's C (build.rs compiles it, on Windows and Linux) behind one entry, [`run`],
//! which is tmux's `main`: a role binary in at-terminal's workspace hands it the
//! command line and tmux decides from there whether it is the server (`-D`), a
//! command for a running server, or a client.

// The world's language is a dependency for its C, which build.rs compiles with
// tmux's (links metadata); its Rust is the window's, which the tests use.
use at_language as _;
// Each piece that is a crate of its own: named so its C is linked (a crate nothing names
// isn't, and its build script's libraries with it).
use ordos_flight as _;
use ordos_move as _;
use ordos_platform as _;
use ordos_requests as _;
use ordos_roles as _;
use ordos_sessions as _;
use ordos_window as _;

use std::ffi::{c_char, c_int, CString, OsString};

unsafe extern "C" {
    /// tmux.c's `main`, kept under this name so a Rust binary can be the program.
    fn tmux_main(argc: c_int, argv: *mut *mut c_char) -> c_int;
    /// Each piece's registration with the sessions core (ORD-23): its commands,
    /// options, event listeners and the rest, before the core starts.
    fn flight_register();
    fn requests_register();
    fn roles_register();
    fn move_register();
    fn window_register();
    /// The built-in defaults (defaults/, this crate's C): ordos/ordos's.
    fn defaults_register();
    /// registry.c: let every piece add verbs under a noun (`command_noun_share`).
    fn command_noun_share(noun: *const c_char);
    /// cmd-start-program.c: the world's file name in its folder.
    fn at_tmux_set_world_file(name: *const c_char);
    /// at-programs.c: the program table the world's build compiled in.
    fn at_tmux_set_programs(table: *const c_char);
}

/// The name of the program's own file in its folder (`ordos.exe`), which the sessions role
/// runs to start itself (`-D -S`) and the roles `start-program -R` starts. A command typed by
/// its own name reaches the program through a hard link named for it, and Windows reports
/// the link as the running file; the links sit beside the program, so the folder is the
/// same. Unset, the running file is used as it is.
pub fn set_world_file(name: &str) {
    let name = c_string(OsString::from(name));
    // SAFETY: a valid NUL-terminated string; the C side copies it before this returns.
    unsafe { at_tmux_set_world_file(name.as_ptr()) }
}

/// The program table: what the world keeps running, compiled into the world's file from each
/// component's `ordos.toml` (ordos.md 1.3), one line of JSON a program with every field
/// (`name`, `entry`, `args`, `place`, `whole`, `keep`, `order`, `serves`, `restart`; the
/// format at-programs.c reads). The sessions role composes the system session and the
/// background starts from it. Unset, the world starts nothing of its own.
pub fn set_programs(table: &str) {
    let table = c_string(OsString::from(table));
    // SAFETY: a valid NUL-terminated string; the C side copies it before this returns.
    unsafe { at_tmux_set_programs(table.as_ptr()) }
}

/// Run tmux with these arguments, the program name first, as `tmux` would from the
/// same command line. tmux ends the process itself on every path (`exit`), so this
/// returns only if it didn't, with what it would have exited with.
pub fn run<I>(args: I) -> i32
where
    I: IntoIterator<Item = OsString>,
{
    let owned: Vec<CString> = args.into_iter().map(c_string).collect();
    let mut argv: Vec<*mut c_char> = owned
        .iter()
        .map(|arg| arg.as_ptr() as *mut c_char)
        .collect();
    argv.push(std::ptr::null_mut());
    let argc = c_int::try_from(owned.len()).expect("fewer arguments than that");
    register();
    // SAFETY: argv holds argc valid NUL-terminated strings and a NULL after them, and
    // `owned` outlives the call; tmux_main reads them as a C main does.
    unsafe { tmux_main(argc, argv.as_mut_ptr()) }
}

/// Every piece registers with the sessions core before it starts, in every process
/// (a client parses commands too), once: the core names no piece (ORD-23). In ordos
/// this is ordos/ordos's entry calling each piece's crate.
fn register() {
    static ONCE: std::sync::Once = std::sync::Once::new();
    // SAFETY: each register function only adds to the core's tables, once, before
    // any of them is read.
    ONCE.call_once(|| unsafe {
        // The noun `ordos` is ordos/ordos's, and the pieces add their verbs under it
        // (kb ordos-command-names: the move's move and wait-move, sessions' end and
        // access, the entry's version).
        command_noun_share(c"ordos".as_ptr());
        flight_register();
        requests_register();
        roles_register();
        move_register();
        window_register();
        defaults_register();
    });
}

/// An argument as tmux's C reads it: on Unix its bytes as they came, on Windows its
/// UTF-8. A NUL inside an argument can't be in a C string, so it is dropped.
fn c_string(arg: OsString) -> CString {
    #[cfg(unix)]
    let mut bytes = std::os::unix::ffi::OsStringExt::into_vec(arg);
    #[cfg(not(unix))]
    let mut bytes = arg.to_string_lossy().into_owned().into_bytes();
    bytes.retain(|&byte| byte != 0);
    CString::new(bytes).expect("no NUL left")
}
