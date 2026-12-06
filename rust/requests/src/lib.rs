//! The requests piece (R2), from ordos/requests' C: server-tool.c (tool connections, Request
//! frames to the queue, answers, subscriptions and their events, kept errors and environment
//! changes), fields.c. The language's generated C glue (at-glue.c) is not ported: requests
//! decodes with prost and the commands take the typed request directly.

#![allow(dead_code, unused_variables)]

pub fn register(registry: &mut ordos_sessions::registry::Registry) {
    todo!("R2")
}
