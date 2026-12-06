//! Starting processes with no shell, each in a job the world holds (kill-on-close, no
//! breakaway; win32-process.c), their exits (win32-signal.c, SIGCHLD), and process facts.

use crate::reactor::{Input, SourceId};
use std::collections::BTreeMap;
use std::path::PathBuf;
use std::sync::mpsc::Sender;

/// What to start: a program and its words, never a command line for a shell.
pub struct Spawn {
    pub program: PathBuf,
    pub args: Vec<String>,
    pub cwd: Option<PathBuf>,
    pub env: BTreeMap<String, String>,
    /// No console window, as the world's background programs start.
    pub hidden: bool,
    /// Windows: a command line given whole, passed as it is instead of program and rgs`n    /// quoted again (a pane's one-string line handed to its shell). Ignored elsewhere.
    pub command_line: Option<String>,
}

pub struct Started {
    pub pid: u32,
    /// The job it runs in (Windows), its process group (Unix).
    pub job: Job,
}

pub struct Job {
    raw: u64,
}

impl Job {
    pub fn kill(&self) {
        todo!("P1")
    }

    /// Every process in the job (win32-process.c's membership, never a process-table scan).
    pub fn pids(&self) -> Vec<u32> {
        todo!("P1")
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum ExitStatus {
    Exited(i32),
    Signalled(i32),
}

/// Starts a process outside any terminal, its stdout and stderr read into the loop as `id`.
pub fn start(id: SourceId, spawn: &Spawn, to_loop: Sender<Input>) -> std::io::Result<Started> {
    todo!("P1: win32-process.c, job.c's fork")
}

/// Hands a link, file or program to the OS outside every job the world holds (OpenOutside).
pub fn open_outside(target: &str) -> std::io::Result<()> {
    todo!("P1: cmd-open-outside.c's ShellExecute half")
}
