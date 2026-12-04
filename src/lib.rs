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
    /// tmux.c: the version of the program this is built into.
    fn at_tmux_set_version(version: *const c_char);
    /// tmux.c: how the command line finds its world when nothing names one.
    fn tmux_set_caller_world(lookup: extern "C" fn(*mut c_char, usize) -> c_int);
}

/// The world this process is in, for a command line that names none (no `-L` or `-S`, no
/// ORDOS): the worlds that are listening are asked which holds it, as every tool's client
/// asks ([`at_language::World::connect_caller`]), so a shell carried into ordos from before
/// it (in its pane's job, with no ORDOS) reaches its own world. 0 with the name, NUL-ended,
/// in `world`; -1 when none claims it or the name doesn't fit.
extern "C" fn caller_world(world: *mut c_char, len: usize) -> c_int {
    let Ok(mine) = at_language::World::connect_caller() else {
        return -1;
    };
    let name = mine.name.into_bytes();
    if name.is_empty() || name.contains(&0) || name.len() >= len {
        return -1;
    }
    // SAFETY: world holds len bytes (tmux.c's buffer) and name.len() + 1 <= len.
    unsafe {
        std::ptr::copy_nonoverlapping(name.as_ptr(), world.cast::<u8>(), name.len());
        *world.add(name.len()) = 0;
    }
    0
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

/// The version of the program this is built into (ordos's build, as `ordos version` prints
/// it). A pane is the program's, so its TERM_PROGRAM_VERSION, the answer to XTVERSION
/// (`ordos <version>`) and `#{version}` carry it. Unset, they carry tmux's own.
pub fn set_version(version: &str) {
    let version = c_string(OsString::from(version));
    // SAFETY: a valid NUL-terminated string; the C side copies it before this returns.
    unsafe { at_tmux_set_version(version.as_ptr()) }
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
        tmux_set_caller_world(caller_world);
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

#[cfg(test)]
mod tests {
    use std::ffi::{c_char, c_int, c_uint, c_void, CStr};

    unsafe extern "C" {
        fn tmux_platform_init();
        fn tmux_options_init();
        fn cmd_check_text(text: *const c_char) -> *mut c_char;
        fn format_names_old(text: *const c_char) -> c_int;
        fn format_alias_text(idx: c_uint, letter: *mut c_char) -> *const c_char;
        fn key_bindings_default_text(idx: c_uint) -> *const c_char;
        fn cmd_default_command(idx: c_uint) -> *const c_char;
        fn options_default_text(
            idx: c_uint,
            name: *mut *const c_char,
            kind: *mut c_int,
        ) -> *const c_char;
        fn at_defaults_text(
            idx: c_uint,
            name: *mut *const c_char,
            kind: *mut c_int,
        ) -> *const c_char;
        fn free(p: *mut c_void);
    }

    /// Why command text doesn't read as the server reads it, or None.
    fn check(text: &CStr) -> Option<String> {
        // SAFETY: a valid C string; the result is the C side's, freed here.
        unsafe {
            let cause = cmd_check_text(text.as_ptr());
            if cause.is_null() {
                return None;
            }
            let said = CStr::from_ptr(cause).to_string_lossy().into_owned();
            free(cause.cast());
            Some(said)
        }
    }

    /// Every default this build reads as the server starts reads with the old names gone
    /// (ORD-23): the default key bindings and menus, the choosers' default commands, the
    /// single-letter format aliases (#W is tab_name), the at system's commands, starts and
    /// option values, and the option table's defaults. Command text is parsed as the server
    /// parses it, the command text inside its arguments too; an alias's commands likewise; and no
    /// text names a format variable or an option the old way. No server is started: the
    /// pieces register their commands and the parser runs in this process. Every entry that
    /// doesn't read is listed (the server stops at the first, `fatal: bad default key`).
    #[test]
    fn defaults_all_read() {
        super::register();
        // SAFETY: what tmux_main sets up before anything parses: the core's calls into the
        // platform, and the global option trees (the parser reads command-alias and
        // codepoint-widths from them).
        unsafe {
            tmux_platform_init();
            tmux_options_init();
        }
        let mut bad: Vec<String> = Vec::new();
        let mut look = |what: String, text: &CStr, commands: bool| {
            // SAFETY: a valid C string.
            if unsafe { format_names_old(text.as_ptr()) } != 0 {
                bad.push(format!(
                    "{what}: names a format or option the old way: {text:?}"
                ));
            }
            if commands {
                if let Some(cause) = check(text) {
                    bad.push(format!("{what}: {cause}: {text:?}"));
                }
            }
        };
        let mut i: c_uint = 0;
        loop {
            // SAFETY: NULL past the last; otherwise a static C string.
            let text = unsafe { key_bindings_default_text(i) };
            if text.is_null() {
                break;
            }
            look(
                format!("default key {i}"),
                unsafe { CStr::from_ptr(text) },
                true,
            );
            i += 1;
        }
        let mut i: c_uint = 0;
        loop {
            let mut letter: c_char = 0;
            // SAFETY: NULL past the last; otherwise a C string valid until the next call,
            // copied before it.
            let text = unsafe { format_alias_text(i, &mut letter) };
            if text.is_null() {
                break;
            }
            if letter != 0 {
                let text = unsafe { CStr::from_ptr(text) }.to_owned();
                look(
                    format!("format alias #{}", letter as u8 as char),
                    &text,
                    false,
                );
            }
            i += 1;
        }
        let mut i: c_uint = 0;
        loop {
            // SAFETY: NULL past the last; otherwise a static C string.
            let text = unsafe { cmd_default_command(i) };
            if text.is_null() {
                break;
            }
            look(
                format!("chooser command {i}"),
                unsafe { CStr::from_ptr(text) },
                true,
            );
            i += 1;
        }
        type Each = unsafe extern "C" fn(c_uint, *mut *const c_char, *mut c_int) -> *const c_char;
        let sources: [(&str, Each); 2] = [
            ("option default", options_default_text),
            ("at default", at_defaults_text),
        ];
        for (source, each) in sources {
            let mut i: c_uint = 0;
            loop {
                let mut name: *const c_char = std::ptr::null();
                let mut kind: c_int = 0;
                // SAFETY: NULL past the last; otherwise static C strings.
                let text = unsafe { each(i, &mut name, &mut kind) };
                if text.is_null() {
                    break;
                }
                let text = unsafe { CStr::from_ptr(text) }.to_owned();
                let name = if name.is_null() {
                    format!("{i}")
                } else {
                    unsafe { CStr::from_ptr(name) }
                        .to_string_lossy()
                        .into_owned()
                };
                let what = format!("{source} {name}");
                let value = text.to_string_lossy().into_owned();
                if kind == c_int::from(b'c') {
                    look(what, &text, true);
                } else if name == "command-alias" || name.starts_with("command-alias[") {
                    // The option table's default is one string, its items split by ",".
                    for item in value.split(',') {
                        if let Some((alias, commands)) = item.split_once('=') {
                            let commands = std::ffi::CString::new(commands).expect("no NUL");
                            look(format!("{what} {alias}"), &commands, true);
                        }
                    }
                } else {
                    look(what, &text, false);
                }
                i += 1;
            }
        }
        assert!(
            bad.is_empty(),
            "{} defaults don't read:\n{}",
            bad.len(),
            bad.join("\n")
        );
    }
}
