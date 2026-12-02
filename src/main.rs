//! tmux as a program from this crate's build (ATT-54): what at-tmux's own tests run
//! against. The binaries that ship are at-terminal's, in its workspace, each a role
//! of the one artifact; this one is the same program with no window beside it.
fn main() {
    std::process::exit(at_tmux::run(std::env::args_os()));
}
