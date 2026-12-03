//! tmux as a program from this crate's build (ATT-54): what at-tmux's own tests run
//! against. The binaries that ship are at-terminal's, in its workspace, each a role
//! of the one artifact; this one is the same program with no window beside it.
fn main() {
    // The world compiles its program table in; this test program takes one from the file
    // ORDOS_PROGRAMS_TABLE names, so regress/win32-programs.sh can give each server its own.
    if let Some(file) = std::env::var_os("ORDOS_PROGRAMS_TABLE") {
        if let Ok(table) = std::fs::read_to_string(file) {
            at_tmux::set_programs(&table);
        }
    }
    std::process::exit(at_tmux::run(std::env::args_os()));
}
