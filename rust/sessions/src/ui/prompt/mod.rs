//! The command prompt and confirm-before (status.c's prompt, cmd-confirm-before.c): a
//! question on a client's status line whose answer runs an action. A built-in asks with a
//! typed action, never command text.

/// Asks `prompt` on the item's client; on `y` (or Enter with default_yes) runs `action` with
/// the item's state.
pub fn confirm(
    core: &mut crate::Core,
    item: &crate::command::queue::Item,
    prompt: &str,
    default_yes: bool,
    action: crate::keys::bindings::Action,
) -> crate::command::CmdResult {
    todo!("S8b: status_prompt_set for confirm-before, with a typed action")
}

/// How a prompt reads its answer (command-prompt's -1, -N, -i, -k).
#[derive(Clone, Copy, Debug, Default)]
pub struct Ask {
    /// One key is the answer (-1).
    pub one_key: bool,
    /// Digits only (-N).
    pub numeric: bool,
    /// The answer is acted on as it is typed (-i, incremental search).
    pub incremental: bool,
}

/// What a prompt's answer runs: compiled code given the answer, returning the actions to run
/// with the item's state. A built-in never builds command text from an answer (`%%`).
pub type Answered = fn(&mut crate::Core, &crate::command::queue::Item, &str) -> Vec<crate::keys::bindings::Action>;

/// Asks `prompt` on the item's client, starting with `initial`, of type `kind` (its history:
/// "command", "search", "target", "window-target"); each answer (each change, if incremental)
/// runs `answered`.
pub fn ask(
    core: &mut crate::Core,
    item: &crate::command::queue::Item,
    prompt: &str,
    initial: &str,
    kind: &str,
    how: Ask,
    answered: Answered,
) -> crate::command::CmdResult {
    todo!("S8b: status_prompt_set with a compiled answer")
}
