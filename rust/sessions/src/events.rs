//! The core's events (interfaces.md 3.2): listeners are called in registration order at the
//! moment the core reaches that point, with the numbers of what changed. Nothing queues,
//! nothing polls.

use crate::ids::*;

#[derive(Clone, Debug)]
pub enum Event {
    ServerStarted,
    Listening,
    ServerEnding,
    LoopPass,
    ChildExited { pid: u32, status: ordos_platform::process::ExitStatus },
    PaneSpawned(PaneId),
    PaneExited(PaneId),
    PaneGone(PaneId),
    TabClosed(TabId),
    SessionCreated(SessionId),
    SessionRenamed(SessionId),
    SessionClosed(SessionId),
    ClientAttached(ClientId),
    ClientLost(ClientId),
    OptionChanged { name: String },
    EnvironmentChanged { session: Option<SessionId>, name: String, value: Option<String> },
    ConfigLoaded { path: String },
    Defaults,
    Notification { name: String },
    ChannelSignalled { channel: String },
    ErrorLogged { text: String },
    Crashing,
    CommandRun { noun_verb: String },
    KeyRead { client: ClientId, key: ordos_platform::keys::KeyCode },
    KeyTaken { client: ClientId, key: ordos_platform::keys::KeyCode },
    ToolConnected { pid: u32 },
}

/// What a listener is: a function of the core and the event.
pub type Listener = Box<dyn FnMut(&mut crate::Core, &Event)>;
