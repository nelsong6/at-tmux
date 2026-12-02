//! Compile at-tmux's C into a static library for at-terminal's build (ATT-49, ATT-54).
//!
//! The sources are the ones `CMakeLists.txt` lists (`TMUX_SOURCES` and the rest), read
//! from it so the two builds can't drift; the libraries they use are under `dep/`,
//! each at the commit `dep/vendor.sh` pinned, and compiled here too: libevent (the
//! event loop), utf8proc (character widths), logline (the log line) and at-protocol.
//! `palette-descriptions.h` is generated the way CMake does it, by building and
//! running `tools/palette-descriptions.c` over `tmux.1`.
//!
//! `TMUX_NO_MAIN` leaves `main` out: `tmux.c` keeps the program as `tmux_main`, which
//! `src/lib.rs` calls. Windows only for now, as `CMakeLists.txt` is: the Mac and Linux
//! joins come with ATT-24 and ATT-25.

use std::env;
use std::fs;
use std::path::{Path, PathBuf};
use std::process::Command;

/// at-tmux's own sources that speak the world's language, compiled only here: the
/// CMake build has no language, so CMakeLists.txt does not list them.
const LANGUAGE_SOURCES: &[&str] = &["tty-cells.c", "server-window.c"];

fn main() {
    let root = PathBuf::from(env::var("CARGO_MANIFEST_DIR").unwrap());
    let out = PathBuf::from(env::var("OUT_DIR").unwrap());

    println!("cargo:rerun-if-changed=CMakeLists.txt");
    println!("cargo:rerun-if-changed=tmux.1");
    println!("cargo:rerun-if-changed=tools/palette-descriptions.c");
    println!("cargo:rerun-if-changed=dep");

    if env::var("CARGO_CFG_TARGET_OS").as_deref() != Ok("windows") {
        return;
    }

    let dep = root.join("dep");
    pinned(&dep, "logline");
    let at_protocol_ref = pinned(&dep, "at-protocol");

    palette_descriptions(&root, &out);

    // libevent's core, as its CMake builds it on Windows, with the configuration
    // vendor.sh generated into msvc/ (the wepoll backend, Windows threads).
    let libevent = dep.join("libevent");
    let mut event = cc::Build::new();
    event
        .include(&libevent)
        .include(libevent.join("include"))
        .include(libevent.join("msvc"))
        .include(libevent.join("compat"))
        .define("HAVE_CONFIG_H", None)
        .define("_CRT_SECURE_NO_WARNINGS", None)
        .define("_CRT_NONSTDC_NO_DEPRECATE", None)
        .warnings(false)
        .flag("/wd4996");
    for file in sources_in(&libevent) {
        // evutil_rand.c includes arc4random.c; alone it is nothing.
        if file.file_name().is_some_and(|name| name == "arc4random.c") {
            continue;
        }
        event.file(file);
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
    cc::Build::new()
        .file(logline.join("logline.c"))
        .include(&logline)
        .define("_CRT_SECURE_NO_WARNINGS", None)
        .warnings(false)
        .compile("logline");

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

    // tmux itself, as CMakeLists.txt builds it.
    // A Windows checkout has CRLF line ends; the lists are read line by line.
    let cmake = fs::read_to_string(root.join("CMakeLists.txt"))
        .expect("CMakeLists.txt")
        .replace("\r\n", "\n");
    let mut tmux = cc::Build::new();
    tmux.include(&root)
        .include(root.join("compat"))
        .include(root.join("win32"))
        .include(&out)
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
    // The world's language (at-protocol's gen/c, which the at-language crate
    // names by its links metadata): the protobuf-c output, the runtime it was
    // generated for and the sessions role's glue, compiled with tmux because
    // the glue includes tmux.h; and the sessions role's side of the window's
    // connection, which speaks it.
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
        .unwrap_or_else(|| panic!("no set(REF <commit>) in dep/vcpkg-overlay-ports/{name}"));
    let vendored = fs::read_to_string(dep.join(name).join(".ref")).unwrap_or_default();
    assert!(
        vendored.trim() == reference,
        "dep/{name} is at {:?}, the port pins {reference}: run dep/vendor.sh {name}",
        vendored.trim()
    );
    reference.to_string()
}

/// Every `.c` file at the top of a vendored library.
fn sources_in(dir: &Path) -> Vec<PathBuf> {
    let mut files: Vec<PathBuf> = fs::read_dir(dir)
        .unwrap_or_else(|_| panic!("{}: run dep/vendor.sh", dir.display()))
        .filter_map(Result::ok)
        .map(|entry| entry.path())
        .filter(|path| path.extension().is_some_and(|ext| ext == "c"))
        .collect();
    files.sort();
    files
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
    let exe = out.join("palette-descriptions.exe");
    let mut build = compiler.to_command();
    build
        .arg(root.join("tools").join("palette-descriptions.c"))
        .arg("/D_CRT_SECURE_NO_WARNINGS")
        .arg(format!("/Fo{}\\", out.display()))
        .arg(format!("/Fe{}", exe.display()));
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
