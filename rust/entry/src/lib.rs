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
    // The build's program table: ordos.exe's is compiled in from each app's ordos.toml; the
    // dev binary takes the one ORDOS_PROGRAMS_TABLE names (the tests').
    // The variable names the file; roles takes the table's text (none if it can't be read).
    let table = std::env::var_os("ORDOS_PROGRAMS_TABLE").and_then(|f| std::fs::read_to_string(f).ok());
    ordos_roles::set_programs(core, table.as_deref());
}
