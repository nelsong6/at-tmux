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
    /// server.c, server-client.c, cfg.c and file.c's globals (S6): the exit flag, the marked
    /// pane, the numbered and timed message log, config causes, file streams, the ACL.
    pub server: crate::server::State,
    /// session.c, window.c, alerts.c, job.c and paste.c's globals (S3): session groups, the
    /// next session order, the alerts queue, jobs, the marked pane, paste counters.
    pub objects: crate::objects::State,
    /// handover.c's and session-set.c's process globals (S10): the new build's process and
    /// kept descriptors, the handed-over socket, the v5 bridge's per-client bytes, the
    /// platform's records, the session set's restore job, hold and offer.
    pub restore: crate::restore::State,
    /// The commands' own globals (S7): wait-for's channels, config load's client-less depth,
    /// sound play's player job; S7a, S7b and S7c add their fields.
    pub commands: crate::commands::State,
    /// status.c's globals (S8b): the prompt history every client shares, the sessions row's
    /// pending relayout.
    pub ui: crate::ui::State,
    /// Each piece's own world-wide state, by type (pieces.rs).
    pub pieces: crate::pieces::Pieces,
    /// The config has been read (cfg_finished), set by S6.
    pub config_finished: bool,
    pub start_time: std::time::SystemTime,
}

impl Core {
    /// An empty world: no sessions, the global options and environment as their tables'
    /// defaults (S4 fills `Options::defaults`), no bindings until the built-ins are added.
    pub fn new(reactor: ordos_platform::reactor::Reactor) -> Self {
        Core {
            sessions: BTreeMap::new(),
            tabs: BTreeMap::new(),
            panes: BTreeMap::new(),
            clients: BTreeMap::new(),
            next: NextIds::default(),
            global_options: Options::default(),
            global_session_options: Options::default(),
            global_tab_options: Options::default(),
            environment: Environment::default(),
            bindings: Default::default(),
            buffers: PasteBuffers::default(),
            hooks: Default::default(),
            queue: Default::default(),
            registry: Default::default(),
            reactor,
            server: Default::default(),
            objects: Default::default(),
            restore: Default::default(),
            commands: Default::default(),
            ui: Default::default(),
            pieces: Default::default(),
            config_finished: false,
            start_time: std::time::SystemTime::now(),
        }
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
        // The listeners are taken out while they run, so each gets the whole core; one a
        // listener registers meanwhile goes after them, as registry.c appends.
        let mut listeners = std::mem::take(&mut self.registry.listeners);
        for listener in listeners.iter_mut() {
            listener(self, &event);
        }
        let added = std::mem::take(&mut self.registry.listeners);
        listeners.extend(added);
        self.registry.listeners = listeners;
    }
}
