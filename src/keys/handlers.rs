//! Compiled handlers (kb ordos-builtins-compiled-not-scripted): what a key, mouse event, menu
//! pick or hook runs when it is the world's own behaviour. A handler reads live state (the
//! event's client, pane and tab) and acts through the core's functions and typed requests.
//! Its name is what `key list` shows and the move carries; its note says what it does.

pub struct Handler {
    pub name: &'static str,
    pub note: &'static str,
    /// Search words the at menu's palette adds to its row (command-alias-tags' successor).
    pub tags: &'static str,
    /// Listed in the at menu's palette as a command a person picks (the aliases were).
    pub listed: bool,
    pub run: fn(&mut crate::Core, &mut crate::command::queue::Item) -> crate::command::CmdResult,
}
