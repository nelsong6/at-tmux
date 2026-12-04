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
