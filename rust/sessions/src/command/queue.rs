//! The command queue (cmd-queue.c): per-client queues and the global one, items that run,
//! wait and continue, their state (the current target, the event that ran them, flags).

use crate::ids::*;

pub struct Item {
    pub request: super::Request,
    pub client: Option<ClientId>,
    pub target_client: Option<ClientId>,
    pub source: super::Found,
    pub target: super::Found,
    pub current: super::Found,
    /// The key or mouse event that ran it, if a binding did (cmdq_get_event).
    pub event: Option<crate::keys::KeyEvent>,
    /// Ran by a client below the server's integrity level (server-low.c).
    pub low_trust: bool,
    pub answer: Option<super::answer::Answer>,
    pub id: u64,
}

impl Item {
    pub fn print(&mut self, text: &str) {
        todo!("S5: cmdq_print")
    }
    pub fn error(&mut self, text: &str) {
        todo!("S5: cmdq_error")
    }
}

#[derive(Default)]
pub struct Queue {}

impl Queue {
    /// Appends an item to a client's queue (or the global one).
    pub fn append(core: &mut crate::Core, client: Option<ClientId>, item: Item) {
        todo!("S5: cmdq_append")
    }
    /// Runs what can run now; called by the loop each pass.
    pub fn run(core: &mut crate::Core) {
        todo!("S5: cmdq_next")
    }
    /// Resumes a waiting item.
    pub fn continue_item(core: &mut crate::Core, id: u64) {
        todo!("S5: cmdq_continue")
    }
}
