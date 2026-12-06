//! What the move reaches outside its own crate, as one trait (R5's seam; the hub has the list
//! as "Interface for R5"). conductor.c and server-move.c called into every piece: roles'
//! started record and running list (R1), requests' Moving (R2), the window link's coming
//! windows (R3), panes, options, clients, menus, the queue and the log (sessions). The move's
//! logic is written against this trait so it runs, and is tested, before those areas land;
//! the real implementation over `Core` is one thin file once they have.
//!
//! Everything is named by number: a pane, a client, a queue item (its id), and the move's own
//! watches by a [`Token`] the host hands back when what it watches happens
//! ([`crate::told`]), where the C passed a callback and a pointer.

use ordos_sessions::ids::{ClientId, PaneId};

/// Who a watch, a timer or a menu tells: the move's own number for it.
pub type Token = u64;

/// When a role the world starts counts as up (enum started_readiness;
/// kb ordos-move-moved-means-running).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Readiness {
    Started,
    Told,
    Connected,
}

/// One running role (struct roles_running): roles_running's list.
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct Running {
    pub role: String,
    pub pid: u32,
    /// The build folder its file is in.
    pub folder: String,
    /// The file it runs, its folder's.
    pub file: String,
    pub words: Vec<String>,
    pub pane: Option<PaneId>,
    pub client: Option<ClientId>,
    /// A menu resident (resident.c).
    pub resident: bool,
}

/// What a watch is told (struct started_state).
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct Started {
    pub id: u64,
    pub pid: u32,
    pub ended: bool,
    /// A successor ended; its asker carries on.
    pub reverted: bool,
    pub exit: i64,
    /// How it ended, as a person reads it ("exited with status 1").
    pub how: String,
    pub output: String,
    pub words: Vec<String>,
}

/// What a watch waits for (enum started_watch_for).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum WatchFor {
    /// A process other than the one given is up, or it ended.
    Up,
    /// It ended.
    End,
}

/// What asking for a watch did (started_watch's 0, 1 and -1).
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum Watch {
    /// Watching: the token is told later.
    Watching,
    /// It had already ended, as this says. The token is not told: a host never tells the
    /// move anything from inside a call the move made, so the move acts on it itself.
    Ended(Started),
    /// It can't be watched.
    Cannot,
}

/// One line of a client's menu (struct client_menu_line): a name (`-` first shows it
/// disabled), None for a separator, and its key by name ("Enter").
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct MenuLine {
    pub name: Option<&'static str>,
    pub key: Option<&'static str>,
}

/// The world as the move sees it.
pub trait Host {
    /// Stops reading every client before the hand-over; why the move must wait instead
    /// (frames read and not yet handled), every client then read again.
    fn quiet_clients(&mut self) -> Option<String> {
        None
    }
    /// The core itself, for the hand-over's parts (the registry's, which take `&mut Core`).
    fn core(&mut self) -> &mut ordos_sessions::Core;

    // ---- the log and the message log (log.c, server-fn.c)

    /// log_event: a line in the world's log, its fields as key and value (a None value is
    /// left out, as the C's NULL).
    fn log_event(&mut self, what: &str, fields: &[(&str, Option<&str>)]);
    /// log_debug.
    fn log_debug(&mut self, text: &str);
    /// message_add: the server's message log.
    fn message(&mut self, text: &str);
    /// The log's level (-v counts), which the new build is started with.
    fn log_level(&self) -> u32;
    /// A time of day as the C's strftime("%H:%M:%S", localtime(t)), "?" if it can't.
    fn clock(&self, t: std::time::SystemTime) -> String;

    // ---- the server and the platform

    /// world_socket_path.
    fn socket_path(&self) -> String;
    /// socket_label(world_socket_path()): the world's name.
    fn socket_label(&self) -> String;
    /// connection_protocol_version: what clients speak, which a new build must too.
    fn protocol_version(&self) -> u32;
    /// platform_self_path: this program's file.
    fn self_path(&self) -> Option<String>;
    /// platform_world_file: the world's file name (ordos.exe), None for a build with none.
    fn world_file(&self) -> Option<String>;
    /// platform_process_alive.
    fn process_alive(&self, pid: u32) -> bool;
    /// EVENT_SERVER_ENDING with its text ("handed over to <pid>"; flight marks it).
    fn raise_ending(&mut self, handed: &str);
    /// Runs the conductor's move timer now (evtimer_add of zero, event_active): the move runs
    /// from the loop, once the command asking has finished.
    fn move_soon(&mut self);
    /// A timer telling `token` after `after` (evtimer_add; event_once with zero).
    fn timer(&mut self, token: Token, after: std::time::Duration);
    fn cancel_timer(&mut self, token: Token);

    // ---- roles (R1)

    fn running(&mut self) -> Vec<Running>;
    /// started_instance: the instance and readiness the world started pid with.
    fn instance(&self, pid: u32) -> Option<(u64, Readiness)>;
    /// started_held: started held (a person's).
    fn held(&self, pid: u32) -> bool;
    fn watch(&mut self, id: u64, what: WatchFor, pid: u32, token: Token) -> Watch;
    fn watch_end_pid(&mut self, pid: u32, token: Token) -> Watch;
    /// started_unwatch: every watch and expectation telling token.
    fn unwatch(&mut self, token: Token);
    /// started_expect_pane: the pane's next program, up as readiness says, tells token.
    fn expect_pane(&mut self, pane: PaneId, readiness: Readiness, token: Token);
    /// started_expecting: an expectation telling token is still waiting for its program.
    fn expecting(&self, token: Token) -> bool;
    /// started_start outside panes, with the environment of no session: (pid, instance).
    fn start(&mut self, words: &[String], readiness: Readiness) -> Result<(u32, u64), String>;
    /// started_stop.
    fn stop(&mut self, pid: u32);
    /// resident_move: a menu resident's replacement from folder; token is told up or not.
    fn resident_move(&mut self, pid: u32, folder: &str, token: Token) -> Result<u32, String>;
    /// start_program_role: a window, outside panes.
    fn start_window(&mut self, words: &[String]) -> Result<u32, String>;

    // ---- requests (R2) and the window link (R3)

    /// requests_tell_moving: how many of pid's connections were told.
    fn tell_moving(&mut self, pid: u32, moving: at_language::Moving) -> u32;
    /// A tool's held WaitMove (token) is answered, or told why not.
    fn answer_wait(&mut self, token: Token, answer: Result<at_language::MoveAnswer, String>);
    /// window_move_coming: how many windows the move will start.
    fn windows_coming(&mut self, n: u32);

    // ---- panes and options (S3, S4)

    fn pane_option(&self, pane: PaneId, name: &str) -> Option<String>;
    fn pane_number(&self, pane: PaneId, name: &str) -> i64;
    fn set_pane_number(&mut self, pane: PaneId, name: &str, value: i64);
    /// pane_respawn with words, for the queue item asking (its errors go there).
    fn pane_respawn(&mut self, pane: PaneId, words: &[String], item: Option<u64>) -> Result<(), String>;
    fn pane_pid(&self, pane: PaneId) -> Option<u32>;
    fn pane_is_exited(&self, pane: PaneId) -> bool;
    fn pane_exists(&self, pane: PaneId) -> bool;
    fn pane_destroy(&mut self, pane: PaneId);
    fn server_option(&self, name: &str) -> Option<String>;
    fn remove_server_option(&mut self, name: &str);

    // ---- clients (S6, S8b)

    fn client_name(&self, c: ClientId) -> String;
    /// client_is_dead or client_is_exiting.
    fn client_gone(&self, c: ClientId) -> bool;
    fn client_focused(&self, c: ClientId) -> bool;
    fn client_hold(&mut self, c: ClientId);
    fn client_release(&mut self, c: ClientId);
    /// client_replace: its window ends replaced (EXIT_REPLACED).
    fn client_replace(&mut self, c: ClientId);
    /// client_clear_overlay: closes its menu, which answers it.
    fn client_clear_overlay(&mut self, c: ClientId);
    /// client_menu: shown (true) or too small; its answer tells token with the line chosen
    /// (None for none) and the key.
    fn client_menu(&mut self, c: ClientId, title: &str, lines: &[MenuLine], token: Token) -> bool;
    /// The client a queue item runs for (command_item_client).
    fn item_client(&mut self, item: u64) -> Option<ClientId>;

    // ---- the queue (S5): a waiting item, by its id

    fn item_print(&mut self, item: u64, text: &str);
    fn item_error(&mut self, item: u64, text: &str);
    fn item_answer(&mut self, item: u64, answer: at_language::MoveAnswer);
    /// command_continue.
    fn item_continue(&mut self, item: u64);
}
