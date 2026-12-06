//! The roles piece (R1), from ordos/roles' C: started.c (the started record, jobs, readiness,
//! successors), at-programs.c (the program table from each app's ordos.toml; the
//! system-session alias and programs.conf's start heads become compiled starts), resident.c
//! (programs that stay running to draw menus; the popup provider), listening.c, running.c,
//! cmd-start-program.c, cmd-role.c, cmd-processes.c, cmd-open-outside.c.
//!
//! A role is named by the build's generated role table (from each repo's ordos.toml), never by
//! a string a terminal would type (kb ordos-builtins-compiled-not-scripted).

#![allow(dead_code, unused_variables)]

/// A role of the world, as the build's role table names it.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub struct Role(pub &'static str);

/// Starts `role` outside any pane, owned by the world in a job of its own (roles_start).
pub fn start(
    core: &mut ordos_sessions::Core,
    role: Role,
    args: &[String],
) -> Result<u32, String> {
    todo!("R1: started.c started_start")
}

pub fn register(registry: &mut ordos_sessions::registry::Registry) {
    todo!("R1: register.c")
}
