//! The core's events (interfaces.md 3.2): listeners are called in registration order at the
//! moment the core reaches that point, with the numbers of what changed. Nothing queues,
//! nothing polls.

use crate::ids::*;

#[derive(Clone, Debug)]
pub enum Event {
    /// The server started; handed_over when a move started it (a fresh one deletes the
    /// output recording, a moved one doesn't).
    ServerStarted {
        handed_over: bool,
    },
    Listening,
    /// The server is ending; handed names the build it was handed to by a move.
    ServerEnding {
        handed: Option<String>,
        why: String,
    },
    LoopPass,
    /// The pass's queues have run and its clients been drawn (EVENT_LOOP_DONE): what waits for
    /// a quiet server (the move) looks now, when nothing a client sent this pass is still queued.
    LoopDone,
    ChildExited {
        pid: u32,
        status: ordos_platform::process::ExitStatus,
    },
    PaneSpawned {
        pane: PaneId,
        pid: u32,
    },
    /// A pane's screen was reset (tty_at_pane_reset's event).
    PaneReset(PaneId),
    PaneExited(PaneId),
    PaneGone(PaneId),
    TabClosed(TabId),
    SessionCreated(SessionId),
    SessionRenamed(SessionId),
    SessionClosed(SessionId),
    ClientAttached(ClientId),
    ClientLost(ClientId),
    OptionChanged {
        name: String,
        place: crate::options::Place,
    },
    /// options_push_changes: the core's areas react to their options (options/seams.rs).
    OptionApplied {
        name: String,
    },
    EnvironmentChanged {
        session: Option<SessionId>,
        name: String,
        value: Option<String>,
    },
    /// config load is about to read a file (EVENT_CONFIG_SOURCING), and has read it.
    ConfigSourcing {
        path: String,
    },
    ConfigSourced {
        path: String,
    },
    Defaults,
    /// What the server reads and runs once the defaults are set (EVENT_DEFAULTS_LATE): at
    /// start, or for a build that took over a running one, once it has the old build's state.
    DefaultsLate,
    /// tmux's control notifications (notify.c), with what they are about.
    Notification {
        name: String,
        client: Option<ClientId>,
        session: Option<SessionId>,
        tab: Option<TabId>,
        pane: Option<PaneId>,
        text: Option<String>,
    },
    ChannelSignalled {
        channel: String,
    },
    ErrorLogged {
        text: String,
        fields: Vec<(String, String)>,
    },
    /// Every client has been drawn (EVENT_DRAWN), and one client was (EVENT_CLIENT_REDRAWN).
    Drawn,
    ClientRedrawn(ClientId),
    /// A fatal on the loop (a real fault has no Core: the platform's upcall tells flight).
    Crashing {
        why: String,
    },
    /// A format being expanded (flight's last expansions).
    FormatExpanding {
        format: String,
    },
    /// A client was put on a session (EVENT_CLIENT_SESSION), the first time or again.
    ClientSession {
        client: ClientId,
        session: SessionId,
        first: bool,
    },
    /// A global key with no binding (KEYC_NONE: the key trace's press), when it went down and
    /// what was in front.
    KeyPressed {
        at: u64,
        foreground: Option<u32>,
    },
    CommandRun {
        noun_verb: String,
    },
    KeyRead {
        client: ClientId,
        key: ordos_platform::keys::KeyCode,
    },
    KeyTaken {
        client: ClientId,
        key: ordos_platform::keys::KeyCode,
        reason: String,
    },
    /// A key was written to a pane, and its program answered (key trace).
    KeySent(PaneId),
    KeyAnswered(PaneId),
    ToolConnected {
        pid: u32,
    },
}

/// What a listener is: a function of the core and the event.
pub type Listener = Box<dyn FnMut(&mut crate::Core, &Event)>;
