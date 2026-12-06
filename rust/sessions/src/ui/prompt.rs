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
