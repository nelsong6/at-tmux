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
    todo!("E1")
}
