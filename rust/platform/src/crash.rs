//! The crash handler (win32-crash.c, tmux-wer.c): a minidump, and the facts the flight
//! record keeps.

pub struct CrashFacts {
    pub code: u32,
    pub address: u64,
    pub dump: Option<std::path::PathBuf>,
}

pub fn install() {
    todo!("P1")
}
