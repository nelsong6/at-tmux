//! Sessions, tabs, panes and what hangs off them (S3): the parts still in Rust, spawn.c,
//! environ.c, paste.c, names.c, alerts.c, notify.c, job.c and regsub.c.
//!
//! Sessions, winlinks, tabs, panes, layouts, resize, sort, the objects' state and timers, and
//! parse_id are C (ix/sessions chunk 4, ORD-297): src/session.c, winlink.c, tab.c, pane.c,
//! layout*.c, resize.c, sort.c and objects.c.

pub mod alerts;
pub mod environment;
pub mod job;
pub mod names;
pub mod needs;
pub mod notify;
pub mod paste;
pub mod query;
pub mod regsub;
pub mod spawn;

#[cfg(test)]
mod tests_model;

pub use environment::Environment;
pub use paste::{PasteBuffer, PasteBuffers};
