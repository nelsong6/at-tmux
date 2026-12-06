//! Commands (S5): what one is, its queue item, targets, answers. A command's input is the
//! language's typed request; nothing here parses text except [`parse`], the person's command
//! line and config files. Ported from cmd.c, cmd-queue.c, arguments.c, cmd-find.c, answer.c
//! and cmd-parse.y.

pub mod answer;
pub mod find;
pub mod parse;
pub mod queue;

use crate::ids::*;
pub use at_language::request::Request;

/// One command: its noun and verb (`pane split`), its piece, its old tmux name and alias (kept
/// for the cutover's v5 reader only), what its target finds, and its function.
pub struct CommandEntry {
    pub piece: &'static str,
    pub noun: &'static str,
    pub verb: &'static str,
    pub old_name: Option<&'static str>,
    pub alias: Option<&'static str>,
    pub usage: &'static str,
    pub target: TargetKind,
    pub flags: u32,
    pub exec: Exec,
}

/// A command's function: the core, its queue item (the typed request is `item.request`).
pub type Exec = fn(&mut crate::Core, &mut queue::Item) -> CmdResult;

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum CmdResult {
    Normal,
    Error,
    /// Waits for something (a job, a prompt, a client); `queue::continue_item` resumes it.
    Wait,
    Stop,
}

/// What `-t` (or `-s`) finds for a command (cmd-find.c's CMD_FIND_* types and flags).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum TargetKind {
    None,
    Session,
    Tab,
    TabIndex,
    Pane,
    Client,
}

/// What a target resolved to (struct cmd_find_state): each level by number.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct Found {
    pub session: Option<SessionId>,
    pub tab: Option<TabId>,
    pub tab_index: Option<u32>,
    pub pane: Option<PaneId>,
}
