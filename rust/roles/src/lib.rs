//! The roles piece (R1), from ordos/roles' C: what the world runs outside panes.
//!
//! - [`started`] (started.c): the record of every start, its readiness, successors, waits,
//!   the move's part, and the one way a role is started (no shell, a job of its own, its
//!   output in its role's log).
//! - [`programs`] (at-programs.c): the build's program table; `session system` and the
//!   background starts are compiled, typed requests, not composed command text.
//! - [`resident`] (resident.c): programs that stay running and draw menus for the server.
//! - [`running`] (running.c): every role the world runs now, `role list`.
//! - [`listening`] (listening.c): telling the starter the server listens.
//! - [`commands`] (cmd-start-program.c, cmd-role.c, cmd-processes.c, cmd-open-outside.c, and
//!   at-programs.c's `session system`).
//! - [`names`]: what a program's words say about it (the role, a pane's role line).
//!
//! A role is named by the build's generated role table (from each repo's ordos.toml), never
//! by a string a terminal would type (kb ordos-builtins-compiled-not-scripted).

#[macro_use]
mod say;
pub mod processes;
pub mod world;
pub mod commands;
pub mod listening;
pub mod names;
pub mod panes;
pub mod programs;
pub mod resident;
pub mod running;
pub mod seams;
pub mod started;

use ordos_sessions::Core;

/// A role of the world, as the build's role table names it.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub struct Role(pub &'static str);

/// roles' own state, kept in the core's pieces.
#[derive(Default)]
pub struct State {
    pub started: started::Record,
    /// The build's program table, as handed over (at_tmux_set_programs), as text.
    pub table: Option<String>,
    pub residents: resident::Residents,
    pub listening: listening::Listening,
    /// The move's listener for a tool's `role start -M` (roles_tool_start_listen).
    pub tool_start: Option<commands::ToolStartListener>,
}

/// roles' state.
pub fn state(core: &Core) -> &State {
    core.piece::<State>().expect("roles registers its state before the server starts")
}

pub fn state_mut(core: &mut Core) -> &mut State {
    core.piece_or_default::<State>()
}

/// Sets the program table the world's build compiled in, before the server starts
/// (at_tmux_set_programs): one JSON object a line, or None for a world that starts nothing of
/// its own.
pub fn set_programs(core: &mut Core, table: Option<&str>) {
    state_mut(core).table = table.map(str::to_string);
}

/// Starts `role` outside any pane, owned by the world in a job of its own, with `args` after
/// the role, ready once started (start_program_role's shape for the world's own starts): its
/// instance's id.
pub fn start(core: &mut Core, role: Role, args: &[String]) -> Result<u64, String> {
    let file = seams::self_path().ok_or("can't find this program's own file")?;
    let argv: Vec<String> = [file.display().to_string(), role.0.to_string()]
        .into_iter()
        .chain(args.iter().cloned())
        .collect();
    commands::start_program_role(core, &argv).map(|(id, _)| id)
}

/// roles' registrations with the core, before it starts (register.c).
pub fn register(core: &mut Core) -> Result<(), String> {
    core.set_piece(State { started: started::Record::new(), ..Default::default() });
    commands::register(&mut core.registry)?;
    listening::register(core);
    started::register(core);
    programs::register(core);
    resident::register(core);
    Ok(())
}
