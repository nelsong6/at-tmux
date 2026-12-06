//! Finding a target (cmd-find.c): `-t` text a person typed, or the language's typed Target,
//! resolved against the current state, the client and the event.

pub fn resolve(
    core: &crate::Core,
    item: &super::queue::Item,
    target: Option<&at_language::Target>,
    kind: super::TargetKind,
) -> Result<super::Found, String> {
    todo!("S5: cmd_find_target")
}
