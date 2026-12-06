//! The one state (S0): what tmux keeps in globals (sessions, windows, window_panes, clients,
//! global_options, key_tables, paste buffers, global_environ, the command queue, ...), as one
//! struct the loop owns. A function that needs state takes `&mut Core`.

use crate::ids::*;
use crate::objects::{Environment, Pane, PasteBuffers, Session, Tab};
use crate::options::Options;
use crate::server::client::Client;
use std::collections::BTreeMap;

pub struct Core {
    pub sessions: BTreeMap<SessionId, Session>,
    pub tabs: BTreeMap<TabId, Tab>,
    pub panes: BTreeMap<PaneId, Pane>,
    pub clients: BTreeMap<ClientId, Client>,
    pub next: NextIds,

    /// Server (-s), session (-g) and tab/pane (-gw) global options; objects hold their own.
    pub global_options: Options,
    pub global_session_options: Options,
    pub global_tab_options: Options,
    pub environment: Environment,
    pub bindings: crate::keys::bindings::KeyTables,
    pub buffers: PasteBuffers,
    pub hooks: crate::objects::Hooks,
    pub queue: crate::command::queue::Queue,
    pub registry: crate::registry::Registry,
    pub reactor: ordos_platform::reactor::Reactor,
    /// Messages (message show -l, the message log).
    pub messages: Vec<String>,
    pub start_time: std::time::SystemTime,
}

impl Core {
    pub fn new(reactor: ordos_platform::reactor::Reactor) -> Self {
        todo!("S0/S6: server.c server_start's setup, tmux.c's globals")
    }

    pub fn session(&self, id: SessionId) -> Option<&Session> {
        self.sessions.get(&id)
    }
    pub fn tab(&self, id: TabId) -> Option<&Tab> {
        self.tabs.get(&id)
    }
    pub fn pane(&self, id: PaneId) -> Option<&Pane> {
        self.panes.get(&id)
    }
    pub fn client(&self, id: ClientId) -> Option<&Client> {
        self.clients.get(&id)
    }

    /// Raises an event to every listener, in registration order (events.rs).
    pub fn raise(&mut self, event: crate::events::Event) {
        todo!("S0: registry.c event_raise")
    }
}
