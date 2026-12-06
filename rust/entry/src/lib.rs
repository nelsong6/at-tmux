//! The world's built-ins (E1), replacing ordos's entry/defaults/at-defaults.c and
//! register.c, and sessions' key-bindings.c default tables: options' defaults, key bindings
//! as typed requests or compiled handlers, the built-in menus, hooks, the at server's
//! startup. No command text, no `#{...}` in any binding (kb
//! ordos-builtins-compiled-not-scripted). At final assembly this moves into ordos's entry.

#![allow(dead_code, unused_variables)]

pub mod defaults;
pub mod handlers;
pub mod state;

/// Registers every piece, then the built-ins, before the server starts.
pub fn register_all(core: &mut ordos_sessions::Core) {
    let at_world = state::is_at_world(core);
    let registry = &mut core.registry;
    ordos_sessions::commands::register(registry);
    for h in ordos_sessions::restore::set::handlers() {
        registry.handler(h);
    }
    ordos_sessions::restore::upgrade::register(registry);
    ordos_requests::register(registry);
    ordos_flight::register(registry);
    ordos_window_link::register(registry);
    ordos_move::register(registry);
    defaults::register(registry, at_world);
    handlers::register(registry);
    registry.listen(Box::new(handlers::keep_alive_primary));
    registry.listen(Box::new(handlers::at_world_started));
    registry.listen(Box::new(handlers::defaults_late));
    if let Err(e) = ordos_roles::register(core) {
        panic!("registering roles: {e}");
    }
    // The move hears every tool start a role marks as its mover.
    ordos_roles::commands::tool_start_listen(core, ordos_move::tool_start_asked);
    // The build's program table, as the program handed it in (set_programs_table).
    ordos_roles::set_programs(core, PROGRAMS.get().and_then(|t| t.as_deref()));
}

static PROGRAMS: std::sync::OnceLock<Option<String>> = std::sync::OnceLock::new();

/// The sessions role and the command line, as ordos.exe's dispatch and the dev binary run them
/// (at-tmux's `run`, which called tmux_main): every piece registers as the server starts, the
/// client hears flight's lost-server and crash, then the words run as `tmux` would run them
/// (`-D -S <label>` the server, anything else a command or a client). `world_file` names the
/// program's own file in its folder (`ordos.exe`), which a server is started as and roles
/// start; None uses the running file as it is. `programs` is the build's program table
/// ([`set_programs_table`]). Returns the exit status.
pub fn run(args: Vec<std::ffi::OsString>, world_file: Option<&str>, programs: Option<String>) -> i32 {
    ordos_platform::set_world_file(world_file);
    set_programs_table(programs);
    ordos_sessions::server::set_register(register_all);
    ordos_sessions::server::client_hooks::set_lost_server(ordos_flight::lost_server);
    ordos_sessions::server::client_hooks::set_crashed(ordos_flight::crashed);
    ordos_sessions::server::command(args)
}

/// The build's program table (one JSON object a line), handed in before the server starts, as
/// at_tmux_set_programs took it: ordos.exe's is compiled in from each app's ordos.toml, the dev
/// binary's is the file its tests name. None: a world that starts nothing of its own.
pub fn set_programs_table(table: Option<String>) {
    let _ = PROGRAMS.set(table);
}
