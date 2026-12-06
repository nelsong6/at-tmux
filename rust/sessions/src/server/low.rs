//! What a client below the server's integrity level may run (server-low.c), as the gate.

pub type Gate = fn(&crate::Core, &crate::command::queue::Item) -> Result<(), String>;
