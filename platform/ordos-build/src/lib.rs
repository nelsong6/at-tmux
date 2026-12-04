//! How every ordos piece compiles its C (ORD-23 step 5, docs/split/interfaces.md 5.1).
//!
//! Each piece is a crate whose build script compiles its folder's C into a static library
//! with `cc`, links named `ordos-<piece>`. Every piece compiles against the core's public
//! headers with the same configuration (the defines and flags tmux's C has always been
//! built with on this OS, and on Linux configure's answers in `config/linux.h`, which the
//! platform publishes), and adds the include folders the pieces it depends on publish as
//! links metadata (`cargo:include=`, folders separated by [`SEPARATOR`]). A call to a
//! function no included header declares is an error, so a piece that reaches past the
//! public headers fails to build.

use std::env;
use std::fs;
use std::path::{Path, PathBuf};

pub use cc;

/// Between the folders of one `cargo:include=` (a Windows path holds `:` and `\`).
pub const SEPARATOR: char = '|';

/// The OS this build is for: "windows" or "linux" (macOS waits for ATT-24).
pub fn target_os() -> String {
    let os = env::var("CARGO_CFG_TARGET_OS").expect("cargo sets CARGO_CFG_TARGET_OS");
    match os.as_str() {
        "windows" | "linux" => os,
        "macos" => panic!(
            "the ordos pieces don't build on macOS yet: it comes with ATT-24 (at-tmux build.rs)"
        ),
        other => panic!("the ordos pieces build for Windows and Linux, not {other}"),
    }
}

/// Whether this build is for Windows (MSVC).
pub fn windows() -> bool {
    target_os() == "windows"
}

/// A build of tmux's C as every piece compiles it on this OS: its defines, standard and
/// warnings, with undeclared calls an error. `config` is `config/linux.h` on Linux (the
/// platform's own build passes it; every other piece takes the platform's,
/// [`platform_config`]).
pub fn build(config: Option<&Path>) -> cc::Build {
    let mut b = cc::Build::new();
    if windows() {
        b.define("WIN32_LEAN_AND_MEAN", None)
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
            b.flag(format!("/wd{warning}"));
        }
        // A call to a function no header declares is an error: a piece sees only the
        // public headers, so a call past them must fail to build (ORD-23).
        b.flag("/we4013");
    } else {
        let config = config
            .map(Path::to_path_buf)
            .unwrap_or_else(platform_config);
        b.flag("-include")
            .flag(config.to_str().expect("a UTF-8 path"))
            .define("TMUX_BUILTIN_TERMINFO", None)
            .define("UTF8PROC_STATIC", None)
            .define("TMUX_NO_MAIN", None)
            .std("gnu99")
            // As /we4013 on Windows. Not warnings(false): cc gives GCC -w for it, which
            // silences a warning before -Werror= can make it an error, so an undeclared
            // call built and failed only at link. -Wall then -Wno-all keeps tmux's
            // warnings quiet.
            .warnings(true)
            .extra_warnings(false)
            .flag("-Wno-all")
            .flag("-Werror=implicit-function-declaration");
    }
    b
}

/// configure's answers on Linux, which the platform publishes (`cargo:config=`).
pub fn platform_config() -> PathBuf {
    PathBuf::from(
        env::var("DEP_ORDOS_PLATFORM_CONFIG")
            .expect("the platform's config/linux.h (a piece depends on ordos-platform)"),
    )
}

/// The folders a piece this one depends on publishes (`links = "ordos-<piece>"`, so
/// `DEP_ORDOS_<PIECE>_INCLUDE`), added to the build.
pub fn include_piece(b: &mut cc::Build, piece: &str) {
    let var = format!("DEP_ORDOS_{}_INCLUDE", piece.to_uppercase());
    let folders = env::var(&var)
        .unwrap_or_else(|_| panic!("{var}: this crate depends on ordos-{piece} directly"));
    for folder in folders.split(SEPARATOR).filter(|f| !f.is_empty()) {
        b.include(folder);
    }
}

/// The language's headers (the at-language crate's links metadata), for a piece that
/// speaks it.
pub fn include_language(b: &mut cc::Build) -> PathBuf {
    let language = PathBuf::from(
        env::var("DEP_AT_LANGUAGE_INCLUDE")
            .expect("the at-language crate's headers (links metadata)"),
    );
    println!("cargo:rerun-if-changed={}", language.display());
    b.include(&language);
    language
}

/// Publish these folders as this piece's include (`cargo:include=`).
pub fn publish_include(folders: &[PathBuf]) {
    let joined: Vec<String> = folders.iter().map(|f| f.display().to_string()).collect();
    println!("cargo:include={}", joined.join(&SEPARATOR.to_string()));
}

/// The repository's root, from a piece folder's crate (the folder above it).
pub fn root() -> PathBuf {
    let dir = PathBuf::from(env::var("CARGO_MANIFEST_DIR").expect("cargo sets it"));
    dir.parent()
        .expect("a piece's folder is in the repo")
        .to_path_buf()
}

/// CMakeLists.txt, with LF line ends: a Windows checkout has CRLF, and the lists are read
/// line by line.
fn cmake_lists(root: &Path) -> String {
    println!(
        "cargo:rerun-if-changed={}",
        root.join("CMakeLists.txt").display()
    );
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

/// The files of CMakeLists.txt's lists this OS builds (the common list; on Windows its
/// osdep, compat and Windows lists too) that `keep` takes, by their path from the root.
pub fn cmake_files(root: &Path, keep: impl Fn(&str) -> bool) -> Vec<String> {
    let cmake = cmake_lists(root);
    let mut lists = vec!["TMUX_SOURCES"];
    if windows() {
        lists.extend([
            "TMUX_OSDEP_SOURCES",
            "TMUX_COMPAT_SOURCES",
            "TMUX_WIN32_SOURCES",
        ]);
    }
    lists
        .into_iter()
        .flat_map(|list| cmake_list(&cmake, list))
        .filter(|file| keep(file))
        .collect()
}

/// A piece's files from CMakeLists.txt's lists: those in its folder.
pub fn piece_files(root: &Path, folder: &str) -> Vec<String> {
    let prefix = format!("{folder}/");
    cmake_files(root, |file| file.starts_with(&prefix))
}

/// Add files (paths from the root) to a build, each watched.
pub fn add_files<S: AsRef<str>>(b: &mut cc::Build, root: &Path, files: &[S]) {
    for file in files {
        let file = file.as_ref();
        println!("cargo:rerun-if-changed={}", root.join(file).display());
        b.file(root.join(file));
    }
}

/// Every header in a folder watched, so a changed header rebuilds what includes it.
pub fn watch(folder: &Path) {
    println!("cargo:rerun-if-changed={}", folder.display());
}

/// The commands a folder's `cmd-*.c` files define, by their `cmd_entry` and registered
/// `command_entry` tables, as `name[:alias]` comma-separated and sorted
/// (`attach-session:attach,kill-server`), published as `cargo:commands=`: the entry
/// gathers every piece's for ordos's build, which refuses a role named like one.
pub fn publish_commands(folder: &Path) {
    let mut files: Vec<PathBuf> = fs::read_dir(folder)
        .expect("a piece's folder")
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
    println!("cargo:commands={}", entries.join(","));
    publish_nouns(folder);
}

/// Every noun a command entry in the folder names (`.noun = "pane"`), each once, sorted,
/// published as `cargo:nouns=` (ORD-23): a command is typed by its noun then its verb,
/// so ordos's build checks a role's name against the nouns too. Read from every `.c`
/// file, since a piece registers commands from files not named `cmd-*.c`.
fn publish_nouns(folder: &Path) {
    let mut files: Vec<PathBuf> = fs::read_dir(folder)
        .expect("a piece's folder")
        .map(|entry| entry.expect("a directory entry").path())
        .filter(|path| path.extension().is_some_and(|ext| ext == "c"))
        .collect();
    files.sort();
    let mut nouns: Vec<String> = Vec::new();
    for file in files {
        println!("cargo:rerun-if-changed={}", file.display());
        let text =
            fs::read_to_string(&file).unwrap_or_else(|error| panic!("{}: {error}", file.display()));
        for line in text.lines() {
            let noun = line
                .trim()
                .strip_prefix(".noun")
                .and_then(|rest| rest.trim_start().strip_prefix('='))
                .and_then(|rest| rest.trim().strip_prefix('"'))
                .and_then(|rest| rest.find('"').map(|end| rest[..end].to_string()));
            nouns.extend(noun);
        }
    }
    nouns.sort();
    nouns.dedup();
    println!("cargo:nouns={}", nouns.join(","));
}

/// The name of each `const struct cmd_entry` or `command_entry` in one file's text that
/// the command lookup takes as one word: one with no `.noun`, found by its exact name
/// (start-server, upgrade-server, the -w option entries; ORD-23). A command with a noun is
/// typed by its noun and verb, so its old name and alias are no name of it any more, and
/// ordos's build checks a role's name against the nouns (`cargo:nouns=`) and these.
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
        let noun = body.lines().find_map(|line| quoted(line, ".noun"));
        if let (Some(name), None) = (name, noun) {
            out.push(name);
        }
    }
    out
}

#[cfg(test)]
mod tests {
    use super::command_entries;

    /// Only a command the lookup takes by one word is exported: one with no noun, by its
    /// name; a command with a noun is typed by its noun and verb, so its old name and alias
    /// name nothing (ORD-23).
    #[test]
    fn only_a_command_with_no_noun_is_exported_by_name() {
        let text = "const struct cmd_entry cmd_split_window_entry = {\n\t.name = \"split-window\",\n\t.alias = \"splitw\",\n\t.noun = \"pane\",\n\t.verb = \"split\",\n};\nconst struct cmd_entry cmd_upgrade_server_entry = {\n\t.name = \"upgrade-server\",\n\t.alias = NULL,\n\t.noun = NULL,\n};\n";
        assert_eq!(command_entries(text), vec!["upgrade-server".to_string()]);
    }
}
