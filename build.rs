//! Compile at-tmux's C into a static library for at-terminal's build (ATT-49, ATT-54).
//!
//! The common sources are the ones `CMakeLists.txt` lists (`TMUX_SOURCES`, the same
//! list autotools builds on Linux), read from it so the builds can't drift; each OS
//! adds its own. The libraries they use are under `dep/`, each at the commit
//! `dep/vendor.sh` pinned, and compiled here too: libevent (the event loop), utf8proc
//! (character widths), logline (the log line) and at-protocol; and on every OS the
//! world's language, whose C the at-language crate names ([`language`]). `palette-descriptions.h`
//! is generated the way CMake does it, by building and running
//! `tools/palette-descriptions.c` over `tmux.1`.
//!
//! Each OS targets the one machine that runs it (AGENTS.md):
//! - Windows (the home PCs): `CMakeLists.txt`'s Windows lists and fixed defines.
//! - Linux (the work laptop, Kubuntu): `osdep-linux*.c`, the compat files configure
//!   picks there, and its configuration captured once in `config/linux.h`. terminfo
//!   is the built-in xterm-256color table (`platform/win32/win32-terminfo.c`, no Windows API)
//!   rather than ncurses, as on Windows.
//! - macOS waits for ATT-24 (see [`macos`]).
//!
//! `TMUX_NO_MAIN` leaves `main` out: `tmux.c` keeps the program as `tmux_main`, which
//! `src/lib.rs` calls.

use std::env;
use std::fs;
use std::path::{Path, PathBuf};
use std::process::Command;

/// at-tmux's own sources that speak the world's language, compiled only here: the
/// CMake build has no language, so CMakeLists.txt does not list them.
const LANGUAGE_SOURCES: &[&str] = &[
    "window/tty-cells.c",
    "window/server-window.c",
    "requests/server-tool.c",
    "requests/glue.c",
    "server-move.c",
];

/// libevent's core (its CMakeLists.txt's SRC_CORE) on every OS.
const LIBEVENT_CORE: &[&str] = &[
    "buffer.c",
    "bufferevent.c",
    "bufferevent_filter.c",
    "bufferevent_pair.c",
    "bufferevent_ratelim.c",
    "bufferevent_sock.c",
    "event.c",
    "evmap.c",
    "evthread.c",
    "evutil.c",
    "evutil_rand.c",
    "evutil_time.c",
    "listener.c",
    "log.c",
    "signal.c",
    "strlcpy.c",
    "watch.c",
];

/// libevent's Windows backends: wepoll, IOCP, select, and Windows threads.
const LIBEVENT_WINDOWS: &[&str] = &[
    "epoll.c",
    "wepoll.c",
    "buffer_iocp.c",
    "bufferevent_async.c",
    "event_iocp.c",
    "win32select.c",
    "evthread_win32.c",
];

/// libevent's Linux backends, as its CMake picks them there, less signalfd
/// (`dep/vendor.sh`: tmux's signals are handlers).
const LIBEVENT_LINUX: &[&str] = &["epoll.c", "poll.c", "select.c"];

/// What Linux adds to the common list: its osdep files (Makefile.am's
/// `osdep-@PLATFORM@.c` and `osdep-linux-keys.c`), the compat files configure puts in
/// LIBOBJS there (and `compat/utf8proc.c` for `--enable-utf8proc`), and the built-in
/// terminfo in place of ncurses.
const TMUX_LINUX: &[&str] = &[
    "platform/osdep-linux.c",
    "platform/osdep-linux-keys.c",
    "platform/compat/fdforkpty.c",
    "platform/compat/fgetln.c",
    "platform/compat/freezero.c",
    "platform/compat/getdtablecount.c",
    "platform/compat/getopt_long.c",
    "platform/compat/getpeereid.c",
    "platform/compat/getprogname.c",
    "platform/compat/htonll.c",
    "platform/compat/imsg-buffer.c",
    "platform/compat/imsg.c",
    "platform/compat/ntohll.c",
    "platform/compat/recallocarray.c",
    "platform/compat/setproctitle.c",
    "platform/compat/strtonum.c",
    "platform/compat/unvis.c",
    "platform/compat/utf8proc.c",
    "platform/compat/vis.c",
    "platform/win32/win32-terminfo.c",
];

fn main() {
    let root = PathBuf::from(env::var("CARGO_MANIFEST_DIR").unwrap());
    let out = PathBuf::from(env::var("OUT_DIR").unwrap());

    println!("cargo:rerun-if-changed=CMakeLists.txt");
    println!("cargo:rerun-if-changed=tmux.1");
    println!("cargo:rerun-if-changed=tools/palette-descriptions.c");
    println!("cargo:rerun-if-changed=dep");
    println!("cargo:rerun-if-changed=config");
    println!("cargo:rerun-if-changed=include");
    // The headers too, not only the .c files the lists name: a changed header
    // left objects built against the old one (a stale link failure on Linux).
    for header in ["tmux.h", "tmux-protocol.h", "upgrade-v1-keys.h"] {
        println!("cargo:rerun-if-changed={header}");
    }
    for piece in PIECES {
        println!("cargo:rerun-if-changed={piece}");
    }

    // tmux's command names and aliases, for ordos's build, which refuses a role named like one
    // (ordos build/checks.rs): `links = "tmux"` makes this DEP_TMUX_COMMANDS there.
    println!("cargo:commands={}", commands(&root));
    // The commands' nouns (`pane`, `tab`, ...), which a command is typed by as noun then verb
    // (ORD-23): DEP_TMUX_NOUNS there, for the same check against a role's name.
    println!("cargo:nouns={}", nouns(&root));

    match env::var("CARGO_CFG_TARGET_OS").as_deref() {
        Ok("windows") => windows(&root, &out),
        Ok("linux") => linux(&root, &out),
        Ok("macos") => macos(),
        Ok(other) => panic!("at-tmux's crate builds for Windows and Linux, not {other}"),
        Err(_) => panic!("cargo sets CARGO_CFG_TARGET_OS"),
    }
}

/// The work Mac's world waits for at-terminal on macOS (ATT-24). What it needs here,
/// as Linux has: `config/darwin.h` captured from `./configure --enable-utf8proc` on the
/// Mac; `platform/osdep-darwin.c`, `platform/osdep-darwin-keys.c` and configure's compat files there
/// (`platform/compat/daemon-darwin.c` among them); libevent's kqueue backend (`kqueue.c` is
/// vendored) with a `dep/libevent/darwin/` configuration from `dep/vendor.sh`; and
/// the frameworks `osdep-darwin-keys.c` links.
fn macos() {
    panic!("at-tmux's crate doesn't build on macOS yet: it comes with ATT-24 (build.rs, fn macos)");
}

fn windows(root: &Path, out: &Path) {
    let dep = root.join("dep");
    libraries(&dep, "msvc", LIBEVENT_WINDOWS);

    palette_descriptions(root, out);

    let libevent = dep.join("libevent");
    let utf8proc = dep.join("utf8proc");
    let logline = dep.join("logline").join("c");
    let at_protocol = dep.join("at-protocol");

    // tmux itself, as CMakeLists.txt builds it.
    let cmake = cmake_lists(root);
    let mut tmux = cc::Build::new();
    tmux.include(root)
        .include(root.join("include"))
        .include(root.join("platform").join("include"))
        .include(root.join("roles").join("include"))
        .include(root.join("window").join("include"))
        .include(root.join("platform"))
        .include(root.join("platform").join("compat"))
        .include(root.join("platform").join("win32"))
        .include(out)
        .include(libevent.join("include"))
        .include(libevent.join("msvc"))
        .include(&utf8proc)
        .include(&logline)
        .include(at_protocol.join("include"))
        .define("WIN32_LEAN_AND_MEAN", None)
        .define("_CRT_SECURE_NO_WARNINGS", None)
        .define("_CRT_NONSTDC_NO_DEPRECATE", None)
        .define("PACKAGE_NAME", "\"tmux\"")
        .define("PACKAGE_VERSION", "\"3.6a-win32\"")
        .define("TMUX_CONF", "\"/etc/tmux.conf\"")
        .define("HAVE_IMSG", None)
        .define("HAVE_EVENT2_EVENT_H", None)
        .define("ENABLE_SIXEL", None)
        .define("HAVE_AT_PROTOCOL", None)
        .define("HAVE_STDINT_H", None)
        .define("UTF8PROC_STATIC", None)
        .define("TMUX_NO_MAIN", None)
        .std("c11")
        .warnings(false);
    for warning in [
        "4005", "4018", "4028", "4047", "4090", "4133", "4146", "4244", "4267", "4456", "4457",
        "4701", "4702", "4996",
    ] {
        tmux.flag(format!("/wd{warning}"));
    }
    // A call to a function no header declares is an error: a piece sees only the core's
    // public headers (include/ordos/), so a call past them must fail to build (ORD-23).
    tmux.flag("/we4013");
    for list in [
        "TMUX_SOURCES",
        "TMUX_OSDEP_SOURCES",
        "TMUX_COMPAT_SOURCES",
        "TMUX_WIN32_SOURCES",
    ] {
        for file in cmake_list(&cmake, list) {
            println!("cargo:rerun-if-changed={file}");
            tmux.file(root.join(file));
        }
    }
    language(&mut tmux, root);
    tmux.compile("tmux");

    // CMakeLists.txt's Windows libraries, and libevent's own: iphlpapi for its
    // interface lookups, bcrypt for its random seed.
    for lib in [
        "ws2_32", "advapi32", "kernel32", "user32", "shell32", "ole32", "ntdll", "winmm",
        "wtsapi32", "iphlpapi", "bcrypt",
    ] {
        println!("cargo:rustc-link-lib={lib}");
    }
}

fn linux(root: &Path, out: &Path) {
    let dep = root.join("dep");
    libraries(&dep, "linux", LIBEVENT_LINUX);

    palette_descriptions(root, out);

    let libevent = dep.join("libevent");
    let utf8proc = dep.join("utf8proc");
    let logline = dep.join("logline").join("c");
    let at_protocol = dep.join("at-protocol");
    let config = root.join("config").join("linux.h");

    // tmux itself, as autotools builds it there, with configure's answers from
    // config/linux.h in every file and the built-in terminfo for ncurses.
    let cmake = cmake_lists(root);
    let mut tmux = cc::Build::new();
    tmux.include(root)
        .include(root.join("include"))
        .include(root.join("platform").join("include"))
        .include(root.join("roles").join("include"))
        .include(root.join("window").join("include"))
        .include(root.join("platform"))
        .include(root.join("platform").join("compat"))
        .include(out)
        .include(libevent.join("include"))
        .include(libevent.join("linux"))
        .include(&utf8proc)
        .include(&logline)
        .include(at_protocol.join("include"))
        .flag("-include")
        .flag(config.to_str().expect("a UTF-8 path"))
        .define("TMUX_BUILTIN_TERMINFO", None)
        .define("UTF8PROC_STATIC", None)
        .define("TMUX_NO_MAIN", None)
        .std("gnu99")
        // As /we4013 on Windows: a piece calls only what the public headers declare.
        // Not warnings(false): cc gives GCC -w for it, which silences a warning
        // before -Werror= can make it an error, so an undeclared call built and
        // failed only at link. -Wall then -Wno-all keeps tmux's warnings quiet.
        .warnings(true)
        .extra_warnings(false)
        .flag("-Wno-all")
        .flag("-Werror=implicit-function-declaration");
    for file in cmake_list(&cmake, "TMUX_SOURCES")
        .iter()
        .map(String::as_str)
        .chain(TMUX_LINUX.iter().copied())
    {
        println!("cargo:rerun-if-changed={file}");
        tmux.file(root.join(file));
    }
    language(&mut tmux, root);
    tmux.compile("tmux");

    // b64_ntop is glibc's libresolv (HAVE_B64_NTOP); libm as configure finds it.
    for lib in ["resolv", "m"] {
        println!("cargo:rustc-link-lib={lib}");
    }
}

/// The world's language, on every OS (at-protocol's gen/c, which the at-language
/// crate names by its links metadata): the protobuf-c output, the runtime it was
/// generated for and the sessions role's glue, compiled with tmux because the glue
/// includes tmux.h; and the sessions role's side of the window's connection, which
/// speaks it.
fn language(tmux: &mut cc::Build, root: &Path) {
    let language = PathBuf::from(
        env::var("DEP_AT_LANGUAGE_C").expect("the at-language crate's C (links metadata)"),
    );
    println!("cargo:rerun-if-changed={}", language.display());
    tmux.include(&language);
    for file in sources_in(&language.join("at")) {
        tmux.file(file);
    }
    tmux.file(language.join("protobuf-c").join("protobuf-c.c"));
    tmux.file(language.join("at-glue.c"));
    for file in LANGUAGE_SOURCES {
        println!("cargo:rerun-if-changed={file}");
        tmux.file(root.join(file));
    }
}

/// The `.c` files in `dir`, sorted so the build is the same everywhere.
fn sources_in(dir: &Path) -> Vec<PathBuf> {
    let mut files: Vec<PathBuf> = fs::read_dir(dir)
        .unwrap_or_else(|_| panic!("{}: the language's generated C", dir.display()))
        .filter_map(Result::ok)
        .map(|entry| entry.path())
        .filter(|path| path.extension().is_some_and(|ext| ext == "c"))
        .collect();
    files.sort();
    files
}

/// The libraries under dep/, compiled for this OS: libevent's core and these backends
/// with the configuration in `dep/libevent/<config>/`, utf8proc, logline and
/// at-protocol (its version is the commit it is at).
fn libraries(dep: &Path, config: &str, backends: &[&str]) {
    let windows = config == "msvc";
    pinned(dep, "logline");
    let at_protocol_ref = pinned(dep, "at-protocol");

    // libevent's core and this OS's backends, with the configuration vendor.sh
    // generated for it, which must be of the vendored commit.
    let libevent = dep.join("libevent");
    let configured = fs::read_to_string(libevent.join(config).join(".ref")).unwrap_or_default();
    let vendored = fs::read_to_string(libevent.join(".ref")).unwrap_or_default();
    assert!(
        configured.trim() == vendored.trim(),
        "dep/libevent/{config} was configured at {:?}, dep/libevent is at {:?}: run \
         sh dep/vendor.sh libevent on this OS",
        configured.trim(),
        vendored.trim()
    );
    let mut event = cc::Build::new();
    event
        .include(&libevent)
        .include(libevent.join("include"))
        .include(libevent.join(config))
        .include(libevent.join("compat"))
        .define("HAVE_CONFIG_H", None)
        .warnings(false);
    if windows {
        event
            .define("_CRT_SECURE_NO_WARNINGS", None)
            .define("_CRT_NONSTDC_NO_DEPRECATE", None)
            .flag("/wd4996");
    }
    for file in LIBEVENT_CORE.iter().chain(backends) {
        event.file(libevent.join(file));
    }
    event.compile("event");

    let utf8proc = dep.join("utf8proc");
    cc::Build::new()
        .file(utf8proc.join("utf8proc.c"))
        .include(&utf8proc)
        .define("UTF8PROC_STATIC", None)
        .warnings(false)
        .compile("utf8proc");

    let logline = dep.join("logline").join("c");
    let mut build = cc::Build::new();
    build
        .file(logline.join("logline.c"))
        .include(&logline)
        .warnings(false);
    if windows {
        build.define("_CRT_SECURE_NO_WARNINGS", None);
    }
    build.compile("logline");

    let at_protocol = dep.join("at-protocol");
    cc::Build::new()
        .file(at_protocol.join("src").join("at_protocol.c"))
        .include(at_protocol.join("include"))
        .define(
            "AT_PROTOCOL_VERSION",
            format!("\"{at_protocol_ref}\"").as_str(),
        )
        .warnings(false)
        .compile("at_protocol");
}

/// The commit `dep/<name>/.ref` says the vendored copy is, which must be the one the
/// port pins: the port's REF is the one place the version is chosen.
fn pinned(dep: &Path, name: &str) -> String {
    let port = dep
        .join("vcpkg-overlay-ports")
        .join(name)
        .join("portfile.cmake");
    let port = fs::read_to_string(&port).unwrap_or_else(|_| panic!("{}", port.display()));
    let reference = port
        .lines()
        .find_map(|line| {
            line.strip_prefix("set(REF ")
                .and_then(|rest| rest.strip_suffix(')'))
        })
        .map(str::trim)
        .filter(|reference| !reference.is_empty())
        .unwrap_or_else(|| panic!("no set(REF <commit>) in dep/vcpkg-overlay-ports/{name}"));
    let vendored = fs::read_to_string(dep.join(name).join(".ref")).unwrap_or_default();
    assert!(
        vendored.trim() == reference,
        "dep/{name} is at {:?}, the port pins {reference}: run dep/vendor.sh {name}",
        vendored.trim()
    );
    reference.to_string()
}

/// CMakeLists.txt, with LF line ends: a Windows checkout has CRLF, and the lists are
/// read line by line.
/// The folders of the pieces beside the sessions core at the root (ORD-23).
const PIECES: &[&str] = &["flight", "move", "platform", "requests", "roles", "window"];

/// Every command's name and alias from the `cmd_entry` tables in `cmd-*.c` and the
/// pieces' registered `command_entry` tables, as `name[:alias]` comma-separated and
/// sorted (`attach-session:attach,kill-server`).
fn commands(root: &Path) -> String {
    let mut entries: Vec<String> = Vec::new();
    for text in c_files(root, "cmd-") {
        entries.extend(command_entries(&text));
    }
    entries.sort();
    entries.join(",")
}

/// Every noun a command entry names (`.noun = "pane"`), each once, sorted: from every `.c`
/// file, since a piece registers its commands from files of other names.
fn nouns(root: &Path) -> String {
    let mut nouns: Vec<String> = Vec::new();
    for text in c_files(root, "") {
        for line in text.lines() {
            let Some(rest) = line.trim().strip_prefix(".noun") else {
                continue;
            };
            let Some(rest) = rest.trim_start().strip_prefix('=') else {
                continue;
            };
            let Some(rest) = rest.trim().strip_prefix('"') else {
                continue;
            };
            if let Some(end) = rest.find('"') {
                nouns.push(rest[..end].to_string());
            }
        }
    }
    nouns.sort();
    nouns.dedup();
    nouns.join(",")
}

/// The text of each `<prefix>*.c` at the root and in the pieces' folders, in a sorted order.
fn c_files(root: &Path, prefix: &str) -> Vec<String> {
    let mut files: Vec<PathBuf> = std::iter::once(root.to_path_buf())
        .chain(PIECES.iter().map(|piece| root.join(piece)))
        .flat_map(|dir| fs::read_dir(dir).expect("a folder of at-tmux's C"))
        .map(|entry| entry.expect("a directory entry").path())
        .filter(|path| {
            let name = path
                .file_name()
                .and_then(|name| name.to_str())
                .unwrap_or("");
            name.starts_with(prefix) && name.ends_with(".c")
        })
        .collect();
    files.sort();
    files
        .into_iter()
        .map(|file| {
            println!("cargo:rerun-if-changed={}", file.display());
            fs::read_to_string(&file).unwrap_or_else(|error| panic!("{}: {error}", file.display()))
        })
        .collect()
}

/// The `name[:alias]` of each `const struct cmd_entry` in one file's text: its `.name` and its
/// `.alias`, which is a string or NULL.
fn command_entries(text: &str) -> Vec<String> {
    let quoted = |line: &str, field: &str| -> Option<String> {
        let rest = line
            .trim()
            .strip_prefix(field)?
            .trim_start()
            .strip_prefix('=')?
            .trim();
        let rest = rest.strip_prefix('"')?;
        Some(rest[..rest.find('"')?].to_string())
    };
    let mut out = Vec::new();
    for block in text
        .split("const struct cmd_entry")
        .skip(1)
        .chain(text.split("const struct command_entry").skip(1))
    {
        let body = &block[..block.find("};").unwrap_or(block.len())];
        let name = body.lines().find_map(|line| quoted(line, ".name"));
        let alias = body.lines().find_map(|line| quoted(line, ".alias"));
        if let Some(name) = name {
            out.push(match alias {
                Some(alias) => format!("{name}:{alias}"),
                None => name,
            });
        }
    }
    out
}

fn cmake_lists(root: &Path) -> String {
    fs::read_to_string(root.join("CMakeLists.txt"))
        .expect("CMakeLists.txt")
        .replace("\r\n", "\n")
}

/// The files `set(<name> ...)` lists in CMakeLists.txt, comments dropped.
fn cmake_list(cmake: &str, name: &str) -> Vec<String> {
    let start = cmake
        .find(&format!("set({name}\n"))
        .unwrap_or_else(|| panic!("no set({name} in CMakeLists.txt"));
    let body = &cmake[start + name.len() + 5..];
    let end = body.find("\n)").expect("an unclosed set(");
    body[..end]
        .lines()
        .map(|line| line.split('#').next().unwrap_or("").trim())
        .filter(|line| !line.is_empty())
        .map(str::to_string)
        .collect()
}

/// display-palette's command descriptions from tmux.1, by the tool CMake runs.
fn palette_descriptions(root: &Path, out: &Path) {
    let compiler = cc::Build::new().get_compiler();
    let exe = out.join(if compiler.is_like_msvc() {
        "palette-descriptions.exe"
    } else {
        "palette-descriptions"
    });
    let mut build = compiler.to_command();
    build.arg(root.join("tools").join("palette-descriptions.c"));
    if compiler.is_like_msvc() {
        build
            .arg("/D_CRT_SECURE_NO_WARNINGS")
            .arg(format!("/Fo{}\\", out.display()))
            .arg(format!("/Fe{}", exe.display()));
    } else {
        build.arg("-o").arg(&exe);
    }
    let status = build.status().expect("the C compiler");
    assert!(
        status.success(),
        "building tools/palette-descriptions.c failed"
    );
    let status = Command::new(&exe)
        .arg(root.join("tmux.1"))
        .arg(out.join("palette-descriptions.h"))
        .status()
        .expect("palette-descriptions");
    assert!(status.success(), "palette-descriptions failed over tmux.1");
}
