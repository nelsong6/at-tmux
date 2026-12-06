//! Sessions, tabs, panes and what hangs off them (S3): window.c, session.c, layout*.c,
//! resize.c, spawn.c, environ.c, paste.c, names.c, alerts.c, notify.c, job.c, objects.c,
//! sort.c, regsub.c.

pub mod environment;
pub mod layout;
pub mod pane;
pub mod session;
pub mod tab;

pub use environment::Environment;
pub use pane::Pane;
pub use session::Session;
pub use tab::Tab;

/// The objects' own state (S3 defines its fields).
#[derive(Default)]
pub struct State {}

#[derive(Default)]
pub struct PasteBuffers {
    pub buffers: Vec<PasteBuffer>,
}

pub struct PasteBuffer {
    pub name: String,
    pub data: Vec<u8>,
    pub automatic: bool,
    pub order: u64,
}

#[derive(Default)]
pub struct Hooks {
    pub hooks: std::collections::BTreeMap<String, Vec<crate::keys::bindings::Action>>,
}
