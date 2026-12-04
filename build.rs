//! The entry stand-in's build (ORD-23 step 5): every piece is a crate of its own
//! (platform/, sessions/ for the root's C, flight/, roles/, requests/, window/, move/),
//! each compiling its C with ordos-build into a static library. This crate is what
//! ordos/ordos becomes: it compiles the built-in defaults (defaults/, kb
//! ordos-command-names) with the public headers ordos-platform and ordos-sessions
//! publish, and gathers every piece's commands and nouns for ordos's build
//! (`cargo:commands=` and `cargo:nouns=`; `links = "tmux"` makes them
//! DEP_TMUX_COMMANDS and DEP_TMUX_NOUNS there), which refuses a role named like one:
//! the commands are the ones the lookup takes by one word, those with no noun (ORD-23).
//! Two pieces defining one command name fail the build.

use std::collections::BTreeMap;
use std::env;
use std::path::PathBuf;

/// The pieces this crate depends on that define commands (each publishes
/// `cargo:commands=`).
const PIECES: &[&str] = &["sessions", "flight", "roles", "requests", "window", "move"];

fn main() {
    let root = PathBuf::from(env::var("CARGO_MANIFEST_DIR").unwrap());
    let defaults = root.join("defaults");
    ordos_build::target_os();
    ordos_build::watch(&defaults);

    let mut b = ordos_build::build(None);
    ordos_build::include_piece(&mut b, "platform");
    ordos_build::include_piece(&mut b, "sessions");
    b.include(&defaults);
    let files = ordos_build::piece_files(&root, "defaults");
    ordos_build::add_files(&mut b, &root, &files);
    b.compile("ordos_defaults");

    println!("cargo:commands={}", commands());
    // The commands' nouns (`pane`, `tab`, ...), which a command is typed by as noun then
    // verb (ORD-23): DEP_TMUX_NOUNS there, for the same check against a role's name.
    println!("cargo:nouns={}", nouns());
    if ordos_build::windows() {
        regress_helpers(&root);
    }
}

/// Every piece's nouns, each once, sorted: a noun two pieces share (`ordos`) is one.
fn nouns() -> String {
    let mut nouns: Vec<String> = Vec::new();
    for piece in PIECES {
        let var = format!("DEP_ORDOS_{}_NOUNS", piece.to_uppercase());
        let list = env::var(&var).unwrap_or_else(|_| panic!("{var}: ordos-{piece}'s nouns"));
        nouns.extend(
            list.split(',')
                .filter(|noun| !noun.is_empty())
                .map(String::from),
        );
    }
    nouns.sort();
    nouns.dedup();
    nouns.join(",")
}

/// The two programs the Windows regress scripts run beside the build (tests/regress.rs,
/// as CMakeLists.txt's alt-tab-test and test-powershell): `alt-tab-test.exe`, and
/// `powershell.exe`, the Windows PowerShell the tests' panes run with no profile. Each is
/// one C file, built as CMake builds it (its default Windows libraries), and named to the
/// tests by `REGRESS_ALT_TAB` and `REGRESS_POWERSHELL`.
fn regress_helpers(root: &std::path::Path) {
    let out = PathBuf::from(env::var("OUT_DIR").unwrap());
    let platform: Vec<PathBuf> = env::var("DEP_ORDOS_PLATFORM_INCLUDE")
        .expect("the platform's include folders")
        .split(ordos_build::SEPARATOR)
        .filter(|f| !f.is_empty())
        .map(PathBuf::from)
        .collect();
    for (source, folder, name, var) in [
        (
            "alt-tab.c",
            "alt-tab",
            "alt-tab-test.exe",
            "REGRESS_ALT_TAB",
        ),
        (
            "win32-noprofile.c",
            "shell",
            "powershell.exe",
            "REGRESS_POWERSHELL",
        ),
    ] {
        let source = root.join("regress").join(source);
        println!("cargo:rerun-if-changed={}", source.display());
        let dir = out.join(folder);
        std::fs::create_dir_all(&dir).expect("the helper's folder");
        let exe = dir.join(name);
        let compiler = ordos_build::cc::Build::new().get_compiler();
        let mut build = compiler.to_command();
        build
            .arg("/nologo")
            .arg("/D_CRT_SECURE_NO_WARNINGS")
            .arg("/MT")
            .arg(&source);
        // alt-tab.c's "../win32/<header>" is the platform's win32 folder, reached from
        // any of its include folders beside it, as CMake's include paths reach it.
        for folder in &platform {
            build.arg(format!("/I{}", folder.display()));
        }
        build
            .arg(format!("/Fo{}{}", dir.display(), std::path::MAIN_SEPARATOR))
            .arg(format!("/Fe{}", exe.display()))
            .arg("/link");
        for lib in [
            "kernel32", "user32", "gdi32", "winspool", "shell32", "ole32", "oleaut32", "uuid",
            "comdlg32", "advapi32",
        ] {
            build.arg(format!("{lib}.lib"));
        }
        let status = build.status().expect("the C compiler");
        assert!(status.success(), "building {} failed", source.display());
        println!("cargo:rustc-env={var}={}", exe.display());
    }
}

/// Every piece's commands, `name[:alias]` comma-separated and sorted; a name two pieces
/// define is refused.
fn commands() -> String {
    let mut by_name: BTreeMap<String, (String, &str)> = BTreeMap::new();
    for piece in PIECES {
        let var = format!("DEP_ORDOS_{}_COMMANDS", piece.to_uppercase());
        let list = env::var(&var).unwrap_or_else(|_| panic!("{var}: ordos-{piece}'s commands"));
        for entry in list.split(',').filter(|entry| !entry.is_empty()) {
            let name = entry.split(':').next().unwrap_or(entry).to_string();
            if let Some((_, other)) = by_name.get(&name) {
                panic!("the command {name} is defined by both ordos-{other} and ordos-{piece}");
            }
            by_name.insert(name, (entry.to_string(), piece));
        }
    }
    let entries: Vec<String> = by_name.into_values().map(|(entry, _)| entry).collect();
    entries.join(",")
}
