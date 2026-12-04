//! The entry stand-in's build (ORD-23 step 5): every piece is a crate of its own
//! (platform/, sessions/ for the root's C, and each piece's folder), each compiling its
//! C with ordos-build into a static library. What this crate still compiles is the
//! pieces in [`HERE`], until each becomes a crate in its turn, with the core's
//! configuration and the include folders ordos-platform and ordos-sessions publish.
//!
//! It gathers every command's name for ordos's build (`cargo:commands=`, `links =
//! "tmux"` makes it DEP_TMUX_COMMANDS there), which refuses a role named like one.

use ordos_build::cc;
use std::env;
use std::fs;
use std::path::{Path, PathBuf};

/// The pieces whose C this crate still compiles, each a folder.
const HERE: &[&str] = &["flight", "roles", "requests", "window", "move"];

/// The pieces' sources that speak the world's language and that CMakeLists.txt doesn't
/// list (the CMake build has no language).
const LANGUAGE_SOURCES: &[&str] = &[
    "window/tty-cells.c",
    "window/server-window.c",
    "requests/server-tool.c",
    "requests/glue.c",
    "requests/fields.c",
    "move/server-move.c",
];

/// Every piece's folder beside the root's sessions C, for the commands they define.
const PIECES: &[&str] = &["flight", "move", "platform", "requests", "roles", "window"];

fn here(file: &str) -> bool {
    HERE.iter().any(|piece| file.starts_with(&format!("{piece}/")))
}

fn main() {
    let root = PathBuf::from(env::var("CARGO_MANIFEST_DIR").unwrap());
    ordos_build::target_os();
    for piece in HERE {
        ordos_build::watch(&root.join(piece));
    }

    println!("cargo:commands={}", commands(&root));

    if HERE.is_empty() {
        return;
    }
    let mut tmux = ordos_build::build(None);
    ordos_build::include_piece(&mut tmux, "platform");
    ordos_build::include_piece(&mut tmux, "sessions");
    // ORDOS_EXCEPTION_REQUESTS_GLUE: requests' glue.c includes tmux.h (sessions' build.rs).
    tmux.include(env::var("DEP_ORDOS_SESSIONS_PRIVATE_INCLUDE").expect("sessions' private folder"));
    let dep = root.join("dep");
    let at_protocol = dep.join("at-protocol");
    tmux.include(root.join("roles").join("include"))
        .include(root.join("window").join("include"))
        .include(root.join("requests").join("include"))
        .include(at_protocol.join("include"));
    let language = ordos_build::include_language(&mut tmux);
    tmux.file(language.join("at-glue.c"));
    let mut files = ordos_build::cmake_files(&root, here);
    files.extend(
        LANGUAGE_SOURCES
            .iter()
            .filter(|file| here(file))
            .map(|file| file.to_string()),
    );
    ordos_build::add_files(&mut tmux, &root, &files);
    tmux.compile("tmux");

    // The at-protocol library after the window's C, which calls it.
    let at_protocol_ref = pinned(&dep, "at-protocol");
    println!("cargo:rerun-if-changed={}", at_protocol.display());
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
