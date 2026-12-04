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
    "requests/fields.c",
    "move/server-move.c",
];

/// What Linux adds to the common list: utf8proc's adapter (`compat/utf8proc.c` for
/// configure's `--enable-utf8proc`), compiled here with utf8proc. The platform's files
/// (its osdep and compat files, the built-in terminfo) are the ordos-platform crate's.
const TMUX_LINUX: &[&str] = &["platform/compat/utf8proc.c"];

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
    for header in ["tmux.h", "tmux-protocol.h"] {
        println!("cargo:rerun-if-changed={header}");
    }
    for piece in PIECES {
        println!("cargo:rerun-if-changed={piece}");
    }

    // tmux's command names and aliases, for ordos's build, which refuses a role named like one
    // (ordos build/checks.rs): `links = "tmux"` makes this DEP_TMUX_COMMANDS there.
    println!("cargo:commands={}", commands(&root));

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
    libraries(&dep);

    palette_descriptions(root, out);

    let utf8proc = dep.join("utf8proc");
    let at_protocol = dep.join("at-protocol");

    // tmux itself, as CMakeLists.txt builds it, less the pieces now crates of their own.
    let cmake = cmake_lists(root);
    let mut tmux = cc::Build::new();
    ordos_build::include_piece(&mut tmux, "platform");
    tmux.include(root)
        .include(root.join("include"))
        .include(root.join("roles").join("include"))
        .include(root.join("window").join("include"))
        .include(root.join("requests").join("include"))
        .include(out)
        .include(&utf8proc)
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
            if CRATES.iter().any(|piece| file.starts_with(&format!("{piece}/"))) {
                continue;
            }
            println!("cargo:rerun-if-changed={file}");
            tmux.file(root.join(file));
        }
    }
    language(&mut tmux, root);
    tmux.compile("tmux");
    libraries_after(&dep);
}

fn linux(root: &Path, out: &Path) {
    let dep = root.join("dep");
    libraries(&dep);

    palette_descriptions(root, out);

    let utf8proc = dep.join("utf8proc");
    let at_protocol = dep.join("at-protocol");
    let config = ordos_build::platform_config();

    // tmux itself, as autotools builds it there, with configure's answers from
    // config/linux.h in every file and the built-in terminfo for ncurses.
    let cmake = cmake_lists(root);
    let mut tmux = cc::Build::new();
    ordos_build::include_piece(&mut tmux, "platform");
    tmux.include(root)
        .include(root.join("include"))
        .include(root.join("roles").join("include"))
        .include(root.join("window").join("include"))
        .include(root.join("requests").join("include"))
        .include(out)
        .include(&utf8proc)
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
        .filter(|file| !CRATES.iter().any(|piece| file.starts_with(&format!("{piece}/"))))
        .chain(TMUX_LINUX.iter().copied())
    {
        println!("cargo:rerun-if-changed={file}");
        tmux.file(root.join(file));
    }
    language(&mut tmux, root);
    tmux.compile("tmux");
    libraries_after(&dep);

    // b64_ntop is glibc's libresolv (HAVE_B64_NTOP); libm as configure finds it.
    for lib in ["resolv", "m"] {
        println!("cargo:rustc-link-lib={lib}");
    }
}

/// The world's language, on every OS. The at-language crate compiles its C (the
/// protobuf-c output and runtime) into a library of its own and names its headers by
/// links metadata (`DEP_AT_LANGUAGE_INCLUDE`); the pieces only include them. The
/// sessions role's glue (at-glue.c, beside them) is compiled here because it
/// includes tmux.h: requests' named exception, which ends with the names phase.
fn language(tmux: &mut cc::Build, root: &Path) {
    let language = PathBuf::from(
        env::var("DEP_AT_LANGUAGE_INCLUDE")
            .expect("the at-language crate's headers (links metadata)"),
    );
    println!("cargo:rerun-if-changed={}", language.display());
    tmux.include(&language);
    tmux.file(language.join("at-glue.c"));
    for file in LANGUAGE_SOURCES {
        println!("cargo:rerun-if-changed={file}");
        tmux.file(root.join(file));
    }
}

/// The libraries under dep/ this crate still compiles, checked before tmux's C: the
/// at-protocol library's version is the commit it is at. libevent and logline are the
/// platform's (ordos-platform).
fn libraries(dep: &Path) {
    pinned(dep, "at-protocol");
}

/// utf8proc and at-protocol, compiled after tmux's C: the link reads each library once,
/// in order, so what tmux calls comes after it.
fn libraries_after(dep: &Path) {
    let at_protocol_ref = pinned(dep, "at-protocol");

    let utf8proc = dep.join("utf8proc");
    cc::Build::new()
        .file(utf8proc.join("utf8proc.c"))
        .include(&utf8proc)
        .define("UTF8PROC_STATIC", None)
        .warnings(false)
        .compile("utf8proc");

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

/// The pieces that are crates of their own (ORD-23 step 5): their files are compiled by
/// their crate, not here.
const CRATES: &[&str] = &["platform"];

/// Every command's name and alias from the `cmd_entry` tables in `cmd-*.c` and the
/// pieces' registered `command_entry` tables, as `name[:alias]` comma-separated and
/// sorted (`attach-session:attach,kill-server`).
fn commands(root: &Path) -> String {
    let mut files: Vec<PathBuf> = std::iter::once(root.to_path_buf())
        .chain(PIECES.iter().map(|piece| root.join(piece)))
        .flat_map(|dir| fs::read_dir(dir).expect("a folder of at-tmux's C"))
        .map(|entry| entry.expect("a directory entry").path())
        .filter(|path| {
            let name = path
                .file_name()
                .and_then(|name| name.to_str())
                .unwrap_or("");
            name.starts_with("cmd-") && name.ends_with(".c")
        })
        .collect();
    files.sort();
    let mut entries: Vec<String> = Vec::new();
    for file in files {
        println!("cargo:rerun-if-changed={}", file.display());
        let text =
            fs::read_to_string(&file).unwrap_or_else(|error| panic!("{}: {error}", file.display()));
        entries.extend(command_entries(&text));
    }
    entries.sort();
    entries.join(",")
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
