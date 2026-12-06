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
pub fn register_all(registry: &mut ordos_sessions::registry::Registry) {
    ordos_sessions::commands::register(registry);
    ordos_requests::register(registry);
    ordos_flight::register(registry);
    ordos_window_link::register(registry);
    // roles (R1) and the move (R5) register here as they land.
    defaults::register(registry);
    handlers::register(registry);
    registry.listen(Box::new(handlers::keep_alive_primary));
}
