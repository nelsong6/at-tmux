//! A client (struct client, server-client.c): an attached terminal or window, a person's
//! command line, or a tool's connection; and the client half of objects.c, through which
//! the window link (R3) and other pieces act on one by number.
//!
//! Everything a client holds is here; another area's per-client state (the status line's
//! messages and prompt, the terminal's escape-code state, a control client's offsets) goes
//! in [`Client::parts`], keyed by its type, so no area edits this struct.

use super::seams;
use crate::ids::*;
use crate::Core;
use std::any::{Any, TypeId};
use std::collections::{BTreeMap, HashMap};
use std::path::PathBuf;
use std::time::{Duration, Instant, SystemTime};

/// The client flags (tmux.h's CLIENT_*), the same numbers: MSG_FLAGS and identify carry them.
pub mod flags {
    pub const CLIENT_TERMINAL: u64 = 0x1;
    pub const CLIENT_LOGIN: u64 = 0x2;
    pub const CLIENT_EXIT: u64 = 0x4;
    pub const CLIENT_REDRAWWINDOW: u64 = 0x8;
    pub const CLIENT_REDRAWSTATUS: u64 = 0x10;
    pub const CLIENT_REPEAT: u64 = 0x20;
    pub const CLIENT_SUSPENDED: u64 = 0x40;
    pub const CLIENT_ATTACHED: u64 = 0x80;
    pub const CLIENT_EXITED: u64 = 0x100;
    pub const CLIENT_DEAD: u64 = 0x200;
    pub const CLIENT_REDRAWBORDERS: u64 = 0x400;
    pub const CLIENT_READONLY: u64 = 0x800;
    pub const CLIENT_NOSTARTSERVER: u64 = 0x1000;
    pub const CLIENT_CONTROL: u64 = 0x2000;
    pub const CLIENT_CONTROLCONTROL: u64 = 0x4000;
    pub const CLIENT_FOCUSED: u64 = 0x8000;
    pub const CLIENT_UTF8: u64 = 0x10000;
    pub const CLIENT_IGNORESIZE: u64 = 0x20000;
    pub const CLIENT_IDENTIFIED: u64 = 0x40000;
    pub const CLIENT_STATUSFORCE: u64 = 0x80000;
    pub const CLIENT_DOUBLECLICK: u64 = 0x100000;
    pub const CLIENT_TRIPLECLICK: u64 = 0x200000;
    pub const CLIENT_SIZECHANGED: u64 = 0x400000;
    pub const CLIENT_STATUSOFF: u64 = 0x800000;
    pub const CLIENT_REDRAWSTATUSALWAYS: u64 = 0x1000000;
    pub const CLIENT_REDRAWOVERLAY: u64 = 0x2000000;
    pub const CLIENT_CONTROL_NOOUTPUT: u64 = 0x4000000;
    pub const CLIENT_DEFAULTSOCKET: u64 = 0x8000000;
    pub const CLIENT_STARTSERVER: u64 = 0x10000000;
    pub const CLIENT_REDRAWPANES: u64 = 0x20000000;
    pub const CLIENT_NOFORK: u64 = 0x40000000;
    pub const CLIENT_ACTIVEPANE: u64 = 0x80000000;
    pub const CLIENT_CONTROL_PAUSEAFTER: u64 = 0x100000000;
    pub const CLIENT_CONTROL_WAITEXIT: u64 = 0x200000000;
    pub const CLIENT_WINDOWSIZECHANGED: u64 = 0x400000000;
    pub const CLIENT_LOWTRUST: u64 = 0x800000000;
    pub const CLIENT_BRACKETPASTING: u64 = 0x1000000000;
    pub const CLIENT_ASSUMEPASTING: u64 = 0x2000000000;
    pub const CLIENT_REDRAWSCROLLBARS: u64 = 0x4000000000;
    pub const CLIENT_NO_DETACH_ON_DESTROY: u64 = 0x8000000000;
    /// The window role (server-window.c): cells, not escape codes.
    pub const CLIENT_CELLS: u64 = 0x10000000000;
    /// A tool's connection (server-tool.c).
    pub const CLIENT_TOOL: u64 = 0x20000000000;

    pub const CLIENT_ALLREDRAWFLAGS: u64 = CLIENT_REDRAWWINDOW
        | CLIENT_REDRAWSTATUS
        | CLIENT_REDRAWSTATUSALWAYS
        | CLIENT_REDRAWBORDERS
        | CLIENT_REDRAWOVERLAY
        | CLIENT_REDRAWPANES
        | CLIENT_REDRAWSCROLLBARS;
    pub const CLIENT_UNATTACHEDFLAGS: u64 = CLIENT_DEAD | CLIENT_SUSPENDED | CLIENT_EXIT;
    pub const CLIENT_NODETACHFLAGS: u64 = CLIENT_DEAD | CLIENT_EXIT;
    pub const CLIENT_NOSIZEFLAGS: u64 = CLIENT_DEAD | CLIENT_SUSPENDED | CLIENT_EXIT;
}
use flags::*;

/// How a client leaves (exit_type).
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub enum ExitType {
    #[default]
    Return,
    Shutdown,
    Detach,
    /// The move started a new window.
    Replaced,
}

/// The terminal's theme (enum client_theme).
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub enum Theme {
    #[default]
    Unknown,
    Light,
    Dark,
}

/// The parts of a row an overlay leaves visible (struct visible_ranges): each a start
/// and a length.
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct VisibleRanges {
    pub ranges: Vec<(u32, u32)>,
}

impl VisibleRanges {
    /// Nothing is visible (server_client_ranges_is_empty).
    pub fn is_empty(&self) -> bool {
        self.ranges.iter().all(|&(_, nx)| nx == 0)
    }
}

/// The parts of the `nx` cells at `px`,`py` that an overlay at `x`,`y` of `sx` by `sy`
/// leaves visible (server_client_overlay_range).
pub fn overlay_range(x: u32, y: u32, sx: u32, sy: u32, px: u32, py: u32, nx: u32) -> VisibleRanges {
    // No overlap in the y direction.
    if py < y || py > (y + sy).wrapping_sub(1) {
        return VisibleRanges {
            ranges: vec![(px, nx)],
        };
    }
    // Visible to the left of the popup.
    let left = if px < x {
        (px, (x - px).min(nx))
    } else {
        (0, 0)
    };
    // Visible to the right of the popup.
    let ox = (x + sx).max(px);
    let onx = px + nx;
    let right = if onx > ox { (ox, onx - ox) } else { (0, 0) };
    VisibleRanges {
        ranges: vec![left, right],
    }
}

/// What a menu or popup is while it overlays a client (server_client_set_overlay's
/// callbacks). The core takes it out of the client while calling it.
pub trait Overlay {
    /// Whether it checks what it covers (overlay_check); one that doesn't freezes the
    /// terminal beneath it.
    fn has_check(&self) -> bool {
        false
    }
    /// The parts of the `nx` cells at `px`,`py` it leaves visible.
    fn check(&self, core: &Core, c: ClientId, px: u32, py: u32, nx: u32) -> VisibleRanges {
        VisibleRanges {
            ranges: vec![(px, nx)],
        }
    }
    /// Whether it has a cursor and mode of its own (overlay_mode); one that doesn't hides
    /// the cursor.
    fn has_mode(&self) -> bool {
        false
    }
    /// Its screen's mode and cursor.
    fn mode(&mut self, core: &mut Core, c: ClientId) -> Option<(i32, u32, u32)> {
        None
    }
    /// Draws itself (overlay_draw).
    fn draw(&mut self, core: &mut Core, c: ClientId);
    /// A key: 0 keeps it, 1 closes it, anything else passes the key on (overlay_key).
    fn key(&mut self, core: &mut Core, c: ClientId, event: &KeyEvent) -> i32 {
        -1
    }
    /// Whether it follows a resize (overlay_resize); one that doesn't is closed.
    fn has_resize(&self) -> bool {
        false
    }
    fn resize(&mut self, core: &mut Core, c: ClientId) {}
    /// It is closed (overlay_free).
    fn free(&mut self, core: &mut Core, c: ClientId) {}
}

/// A mouse event as the client delivered it (struct mouse_event): S0's, shared with S2.
pub use crate::keys::Mouse as MouseEvent;

/// A key or mouse event (struct key_event), with a paste's bytes.
#[derive(Clone, Debug, Default)]
pub struct KeyEvent {
    pub key: u64,
    pub m: MouseEvent,
    pub buf: Vec<u8>,
}

impl KeyEvent {
    pub fn key(key: u64) -> KeyEvent {
        KeyEvent {
            key,
            ..Default::default()
        }
    }

    /// The event as a queued command reads it (cmdq_get_event).
    pub fn to_item_event(&self) -> crate::keys::KeyEvent {
        crate::keys::KeyEvent {
            key: crate::keys::KeyCode(self.key),
            mouse: self.m.valid.then_some(self.m),
        }
    }
}

/// The mouse state tmux keeps on the client's terminal (struct tty's mouse fields).
#[derive(Clone, Copy, Debug)]
pub struct MouseState {
    /// The button dragging, plus one; 0 for none.
    pub drag_flag: u32,
    pub scrolling_flag: bool,
    pub slider_mpos: i32,
    pub last_x: u32,
    pub last_y: u32,
    pub last_b: u32,
    /// What a drag calls as it moves and when it ends: a mode's (copy mode's selection).
    pub drag_update: Option<fn(&mut Core, ClientId, &MouseEvent)>,
    pub drag_release: Option<fn(&mut Core, ClientId, &MouseEvent)>,
}

impl Default for MouseState {
    fn default() -> Self {
        MouseState {
            drag_flag: 0,
            scrolling_flag: false,
            slider_mpos: -1,
            last_x: 0,
            last_y: 0,
            last_b: 0,
            drag_update: None,
            drag_release: None,
        }
    }
}

/// Another area's per-client state, by its type.
#[derive(Default)]
pub struct Parts {
    parts: HashMap<TypeId, Box<dyn Any>>,
}

impl Parts {
    pub fn get<T: Any>(&self) -> Option<&T> {
        self.parts
            .get(&TypeId::of::<T>())
            .and_then(|b| b.downcast_ref())
    }
    pub fn get_mut<T: Any>(&mut self) -> Option<&mut T> {
        self.parts
            .get_mut(&TypeId::of::<T>())
            .and_then(|b| b.downcast_mut())
    }
    /// The part, made with its default the first time.
    pub fn entry<T: Any + Default>(&mut self) -> &mut T {
        self.parts
            .entry(TypeId::of::<T>())
            .or_insert_with(|| Box::new(T::default()))
            .downcast_mut()
            .expect("a part is the type it is keyed by")
    }
    pub fn remove<T: Any>(&mut self) -> Option<T> {
        self.parts
            .remove(&TypeId::of::<T>())
            .and_then(|b| b.downcast().ok())
            .map(|b| *b)
    }
}

pub struct Client {
    pub id: ClientId,
    pub name: String,
    pub session: Option<SessionId>,
    pub last_session: Option<SessionId>,
    pub flags: u64,
    pub pid: Option<u32>,
    pub cwd: Option<PathBuf>,
    /// The key table it is in (c->keytable), and when it last changed.
    pub key_table: String,
    pub key_table_time: Instant,
    /// Its terminal model (tty.c, S9); the window's cells are a backend on it.
    pub tty: crate::tty::Tty,
    /// Below the server's integrity level (CLIENT_LOWTRUST kept as a field too).
    pub low_trust: bool,

    pub peer: Option<super::peer::Peer>,
    pub references: u32,
    pub environment: crate::objects::Environment,
    pub ttyname: String,
    pub term_name: String,
    pub term_caps: Vec<String>,
    pub term_features: i32,
    /// It said its stdin is a terminal (MSG_IDENTIFY_STDIN): its bytes ride the connection.
    pub has_terminal: bool,
    pub creation_time: SystemTime,
    pub activity_time: Instant,
    pub last_activity_time: Instant,
    pub activity_wall: SystemTime,

    pub exit_type: ExitType,
    pub exit_msgtype: u32,
    pub exit_session: Option<String>,
    pub exit_message: Option<String>,
    pub retval: i32,

    /// How deep config load runs inside config load for it (source_file_depth).
    pub source_file_depth: u32,
    /// Its own active pane in each tab (client_windows, active-pane).
    pub tab_panes: BTreeMap<TabId, PaneId>,

    pub click_button: u32,
    pub click_where: i32,
    pub click_wp: Option<PaneId>,
    pub click_event: MouseEvent,
    pub mouse: MouseState,
    pub last_key: u64,
    /// A key table held until modifiers are released, and what then runs.
    pub hold_modifiers: u64,
    pub hold_release: Option<Vec<crate::keys::bindings::Action>>,

    pub title: Option<String>,
    pub path: Option<String>,
    pub redraw_panes: u64,
    pub redraw_scrollbars: u64,
    pub redraw: usize,
    pub theme: Theme,
    pub overlay: Option<Box<dyn Overlay>>,
    /// A drawn overlay's freeze and cursor (TTY_FREEZE, TTY_NOCURSOR from an overlay).
    pub overlay_freezes: bool,
    pub overlay_hides_cursor: bool,
    /// Per-tab sizes S3 reads (the window's size for this client).
    pub tab_sizes: BTreeMap<TabId, (u32, u32)>,
    pub parts: Parts,
}

impl Client {
    /// A new client (server_client_create's fields).
    pub fn new(id: ClientId, peer: Option<super::peer::Peer>) -> Client {
        let now = Instant::now();
        Client {
            id,
            name: String::new(),
            session: None,
            last_session: None,
            flags: CLIENT_FOCUSED,
            pid: None,
            cwd: None,
            key_table: "root".to_string(),
            key_table_time: now,
            tty: {
                // 80x24 until the client says its size.
                let mut tty = crate::tty::Tty::new(id);
                tty.sx = 80;
                tty.sy = 24;
                tty
            },
            low_trust: false,
            peer,
            references: 1,
            environment: Default::default(),
            ttyname: String::new(),
            term_name: String::new(),
            term_caps: Vec::new(),
            term_features: 0,
            has_terminal: false,
            creation_time: SystemTime::now(),
            activity_time: now,
            last_activity_time: now,
            activity_wall: SystemTime::now(),
            exit_type: ExitType::Return,
            exit_msgtype: 0,
            exit_session: None,
            exit_message: None,
            retval: 0,
            source_file_depth: 0,
            tab_panes: BTreeMap::new(),
            click_button: 0,
            click_where: 0,
            click_wp: None,
            click_event: MouseEvent::default(),
            mouse: MouseState::default(),
            last_key: 0,
            hold_modifiers: 0,
            hold_release: None,
            title: None,
            path: None,
            redraw_panes: 0,
            redraw_scrollbars: 0,
            redraw: 0,
            theme: Theme::Unknown,
            overlay: None,
            overlay_freezes: false,
            overlay_hides_cursor: false,
            tab_sizes: BTreeMap::new(),
            parts: Parts::default(),
        }
    }

    pub fn has(&self, f: u64) -> bool {
        self.flags & f != 0
    }

    /// Sends a frame to the client (proc_send); false when it can't take one.
    pub fn send(&mut self, kind: u32, payload: &[u8]) -> bool {
        match self.peer.as_mut() {
            Some(p) => p.send(kind, payload),
            None => false,
        }
    }
}

/// The timers a client owns, by their kind in Source::Timer (S6's range is 0x60..0x6f).
pub mod timer {
    pub const REPEAT: u8 = 0x60;
    pub const CLICK: u8 = 0x61;
    pub const HOLD: u8 = 0x62;
    pub const OVERLAY: u8 = 0x63;
    pub const TIDY: u8 = 0x64;
    pub const PANE_RESIZE: u8 = 0x65;
    pub const REDRAW: u8 = 0x66;
    pub const ACCEPT: u8 = 0x67;

    pub fn id(kind: u8, n: u32) -> u64 {
        crate::ids::Source::Timer { kind, n }.encode()
    }
}

fn arm(core: &mut Core, kind: u8, n: u32, after: Duration) {
    let id = timer::id(kind, n);
    core.reactor.cancel_timer(id);
    core.reactor.timer(id, after);
}

fn disarm(core: &mut Core, kind: u8, n: u32) {
    core.reactor.cancel_timer(timer::id(kind, n));
}

fn client_mut(core: &mut Core, c: ClientId) -> Option<&mut Client> {
    core.clients.get_mut(&c)
}

/// The number of attached clients (server_client_how_many).
pub fn how_many(core: &Core) -> u32 {
    core.clients
        .values()
        .filter(|c| c.session.is_some() && c.flags & CLIENT_UNATTACHEDFLAGS == 0)
        .count() as u32
}

/// Puts an overlay over a client, closed after `delay` ms unless 0 (server_client_set_overlay).
pub fn set_overlay(core: &mut Core, c: ClientId, delay: u32, overlay: Box<dyn Overlay>) {
    let has_overlay = core.clients.get(&c).is_some_and(|cl| cl.overlay.is_some());
    if has_overlay {
        clear_overlay(core, c);
    }
    disarm(core, timer::OVERLAY, c.0);
    if delay != 0 {
        arm(
            core,
            timer::OVERLAY,
            c.0,
            Duration::from_millis(delay as u64),
        );
    }
    let Some(cl) = client_mut(core, c) else {
        return;
    };
    cl.overlay_freezes = !overlay.has_check();
    cl.overlay_hides_cursor = !overlay.has_mode();
    cl.overlay = Some(overlay);
    let session = cl.session;
    if let Some(tab) = session.and_then(|s| seams::session_current_tab(core, s)) {
        seams::window_update_focus(core, tab);
    }
    super::fns::redraw_client(core, c);
}

/// Takes the overlay off a client (server_client_clear_overlay).
pub fn clear_overlay(core: &mut Core, c: ClientId) {
    let Some(cl) = client_mut(core, c) else {
        return;
    };
    let Some(mut overlay) = cl.overlay.take() else {
        return;
    };
    cl.overlay_freezes = false;
    cl.overlay_hides_cursor = false;
    disarm(core, timer::OVERLAY, c.0);
    overlay.free(core, c);
    let session = core.clients.get(&c).and_then(|cl| cl.session);
    if let Some(tab) = session.and_then(|s| seams::session_current_tab(core, s)) {
        seams::window_update_focus(core, tab);
    }
    super::fns::redraw_client(core, c);
}

/// Whether a client runs inside this server, in one of its panes (server_client_check_nested).
pub fn check_nested(core: &Core, c: ClientId) -> bool {
    let Some(cl) = core.clients.get(&c) else {
        return false;
    };
    match cl
        .environment
        .find("ORDOS")
        .and_then(|e| e.value.as_deref())
    {
        Some(v) if !v.is_empty() => {}
        _ => return false,
    }
    !cl.ttyname.is_empty()
        && core
            .panes
            .keys()
            .any(|&p| seams::pane_tty(core, p).as_deref() == Some(cl.ttyname.as_str()))
}

/// The key table a client returns to (server_client_get_key_table): its session's
/// key-table option, root if none.
pub fn default_key_table(core: &Core, c: ClientId) -> String {
    let session = core.clients.get(&c).and_then(|cl| cl.session);
    match session.map(|s| seams::session_option_string(core, s, "key-table")) {
        Some(name) if !name.is_empty() => name,
        _ => "root".to_string(),
    }
}

/// Puts a client in a key table, its default if `None` (server_client_set_key_table).
pub fn set_key_table(core: &mut Core, c: ClientId, name: Option<&str>) {
    let name = match name {
        Some(n) => n.to_string(),
        None => default_key_table(core, c),
    };
    cancel_hold(core, c);
    seams::key_table_create(core, &name);
    if let Some(cl) = client_mut(core, c) {
        cl.key_table = name;
        cl.key_table_time = Instant::now();
    }
}

/// Milliseconds between the client's last key and its key table's change.
fn key_table_activity_diff(cl: &Client) -> u64 {
    cl.activity_time
        .saturating_duration_since(cl.key_table_time)
        .as_millis() as u64
}

/// Keeps the client's key table until the modifiers are released, checked every 10 ms,
/// then runs `release` (server_client_hold_key_table).
pub fn hold_key_table(
    core: &mut Core,
    c: ClientId,
    modifiers: u64,
    release: Option<Vec<crate::keys::bindings::Action>>,
) {
    cancel_hold(core, c);
    if let Some(cl) = client_mut(core, c) {
        cl.hold_modifiers = modifiers;
        cl.hold_release = release;
    }
    poll_hold(core, c);
}

fn poll_hold(core: &mut Core, c: ClientId) {
    arm(core, timer::HOLD, c.0, Duration::from_millis(10));
}

/// Ends a hold without running its release (server_client_cancel_hold).
pub fn cancel_hold(core: &mut Core, c: ClientId) {
    disarm(core, timer::HOLD, c.0);
    if let Some(cl) = client_mut(core, c) {
        cl.hold_release = None;
    }
}

/// The hold timer (server_client_hold_timer).
pub fn hold_timer(core: &mut Core, c: ClientId) {
    let Some(modifiers) = core.clients.get(&c).map(|cl| cl.hold_modifiers) else {
        return;
    };
    if ordos_platform_held(modifiers) {
        poll_hold(core, c);
        return;
    }
    let release = client_mut(core, c).and_then(|cl| cl.hold_release.take());
    set_key_table(core, c, None);
    super::fns::status_client(core, c);
    if let Some(actions) = release {
        seams::queue_actions(core, Some(c), actions, None);
    }
}

fn ordos_platform_held(modifiers: u64) -> bool {
    seams::desktop_modifiers_held(modifiers)
}

/// Whether `table` is the client's default (server_client_is_default_key_table).
fn is_default_key_table(core: &Core, c: ClientId, table: &str) -> bool {
    table == default_key_table(core, c)
}

/// The next client number, and setting one a move carried (server_client_*_id).
pub fn next_id(core: &Core) -> u32 {
    core.next.client
}

pub fn set_id(core: &mut Core, c: ClientId, id: ClientId) {
    if let Some(mut cl) = core.clients.remove(&c) {
        cl.id = id;
        core.clients.insert(id, cl);
    }
    if id.0 >= core.next.client {
        core.next.client = id.0 + 1;
    }
}

pub fn set_next_id(core: &mut Core, id: u32) {
    if id > core.next.client {
        core.next.client = id;
    }
}

/// A new client on a connection (server_client_create).
pub fn create(core: &mut Core, peer: Option<super::peer::Peer>) -> ClientId {
    let id = ClientId(core.next.client);
    core.next.client += 1;
    let client = Client::new(id, peer);
    core.clients.insert(id, client);
    seams::status_init(core, id);
    seams::key_table_create(core, "root");
    crate::log_debug!("new client {}", id.0);
    id
}

/// Names a client after its terminal, or its process when it has none of its own; every
/// Windows console reports the same terminal, so that names none (server_client_set_name).
pub fn set_name(core: &mut Core, c: ClientId) {
    let Some(cl) = client_mut(core, c) else {
        return;
    };
    let tty = cl.ttyname.as_str();
    let tty = if cfg!(windows) && tty == "CON" {
        ""
    } else {
        tty
    };
    cl.name = if !tty.is_empty() {
        tty.to_string()
    } else {
        format!("client-{}", cl.pid.map(|p| p as i64).unwrap_or(0))
    };
    crate::log_debug!("client {} name is {}", c.0, cl.name);
}

/// Opens a client's terminal (server_client_open).
pub fn open(core: &mut Core, c: ClientId) -> Result<(), String> {
    let Some(cl) = core.clients.get(&c) else {
        return Err("no client".into());
    };
    if cl.has(CLIENT_CONTROL) {
        return Ok(());
    }
    if !cl.has(CLIENT_TERMINAL) {
        return Err("not a terminal".into());
    }
    seams::tty_open(core, c)
}

/// The most recently active other client showing a tab this one was latest in
/// (server_client_attached_lost).
fn attached_lost(core: &mut Core, c: ClientId) {
    crate::log_debug!("lost attached client {}", c.0);
    let tabs: Vec<TabId> = core.tabs.keys().copied().collect();
    for w in tabs {
        if seams::tab_latest(core, w) != Some(c) {
            continue;
        }
        let mut found: Option<(ClientId, Instant)> = None;
        for (id, l) in &core.clients {
            let Some(s) = l.session else { continue };
            if *id == c || seams::session_current_tab(core, s) != Some(w) {
                continue;
            }
            if found.is_none_or(|(_, t)| l.activity_time > t) {
                found = Some((*id, l.activity_time));
            }
        }
        if let Some((f, _)) = found {
            update_latest(core, f);
        }
    }
}

/// Puts a client on a session, or none (server_client_set_session).
pub fn set_session(core: &mut Core, c: ClientId, s: Option<SessionId>) {
    let Some(cl) = client_mut(core, c) else {
        return;
    };
    let old = cl.session;
    if s.is_some() && old.is_some() && old != s {
        cl.last_session = old;
    } else if s.is_none() {
        cl.last_session = None;
    }
    cl.session = s;
    // A window's focus is only what it says (Focus).
    if !cl.has(CLIENT_CELLS) {
        cl.flags |= CLIENT_FOCUSED;
    }
    if let Some(tab) = old.and_then(|o| seams::session_current_tab(core, o)) {
        seams::window_update_focus(core, tab);
    }
    if let Some(s) = s {
        if let Some(tab) = seams::session_current_tab(core, s) {
            seams::tab_set_latest(core, tab, Some(c));
            seams::recalculate_sizes(core);
            seams::window_update_focus(core, tab);
        }
        seams::session_update_activity(core, s, None);
        seams::session_theme_changed(core, s);
        seams::session_attached_now(core, s);
        seams::session_current_clear_alerts(core, s);
        seams::alerts_check_session(core, s);
        seams::window_status_seen(core);
        seams::tty_update_client_offset(core, c);
        seams::status_timer_start(core, c);
        seams::notify_client(core, "client-session-changed", c);
        super::fns::redraw_client(core, c);
        if old.is_none() {
            seams::session_set_offer_soon(core);
        }
        seams::raise_client_session(core, c, s, old.is_none());
    }
    super::fns::check_unattached(core);
    super::update_socket(core);
}

/// A client has gone: its files fail, its overlay and messages close, it leaves its
/// session, and its connection closes (server_client_lost).
pub fn lost(core: &mut Core, c: ClientId) {
    let Some(cl) = client_mut(core, c) else {
        return;
    };
    if cl.has(CLIENT_DEAD) && cl.peer.is_none() {
        return;
    }
    cl.flags |= CLIENT_DEAD;
    // A wait-for a move carried for it is waited no longer.
    if seams::wait_for_cancel(core, c) {
        unref(core, c);
    }
    core.raise(crate::events::Event::ClientLost(c));
    clear_overlay(core, c);
    seams::status_prompt_clear(core, c);
    seams::status_message_clear(core, c);
    let streams: Vec<i32> = core
        .server
        .files
        .keys()
        .filter(|(fc, _)| *fc == Some(c))
        .map(|(_, s)| *s)
        .collect();
    for stream in streams {
        super::file::fail(core, c, stream, super::file::EINTR);
    }
    let Some(cl) = client_mut(core, c) else {
        return;
    };
    cl.tab_panes.clear();
    let attached = cl.has(CLIENT_ATTACHED);
    let control = cl.has(CLIENT_CONTROL);
    let terminal = cl.has(CLIENT_TERMINAL);
    crate::log_debug!("lost client {}", c.0);
    if attached {
        attached_lost(core, c);
        seams::notify_client(core, "client-detached", c);
    }
    if control {
        seams::control_stop(core, c);
    }
    if terminal {
        seams::tty_free(core, c);
    }
    seams::status_free(core, c);
    seams::input_cancel_requests(core, c);
    seams::new_window_draw_client_lost(core, c);
    disarm(core, timer::REPEAT, c.0);
    disarm(core, timer::CLICK, c.0);
    cancel_hold(core, c);
    seams::format_lost_client(core, c);
    if let Some(cl) = client_mut(core, c) {
        if let Some(mut p) = cl.peer.take() {
            p.close();
        }
        cl.tty.backend = None;
    }
    // Out of the list; held until its last reference goes.
    if let Some(cl) = core.clients.remove(&c) {
        core.server.dead.insert(c, cl);
    }
    unref(core, c);
    seams::recalculate_sizes(core);
    super::fns::check_unattached(core);
    super::update_socket(core);
}

/// Drops a reference; the last frees the client once this pass is over
/// (server_client_unref, server_client_free).
pub fn unref(core: &mut Core, c: ClientId) {
    let cl = match core.clients.get_mut(&c) {
        Some(cl) => cl,
        None => match core.server.dead.get_mut(&c) {
            Some(cl) => cl,
            None => return,
        },
    };
    crate::log_debug!("unref client {} ({} references)", c.0, cl.references);
    cl.references = cl.references.saturating_sub(1);
    if cl.references == 0 {
        core.server.freed.push(c);
    }
}

/// Frees the clients whose last reference went (server_client_free).
pub fn free_unreferenced(core: &mut Core) {
    for c in std::mem::take(&mut core.server.freed) {
        seams::queue_free(core, c);
        if core
            .server
            .dead
            .get(&c)
            .is_some_and(|cl| cl.references == 0)
        {
            crate::log_debug!("free client {}", c.0);
            core.server.dead.remove(&c);
            core.server.sources.retain(|_, v| *v != c);
            core.server.key_events.remove(&c);
        }
    }
}

/// Suspends a client (server_client_suspend).
pub fn suspend(core: &mut Core, c: ClientId) {
    let Some(cl) = core.clients.get(&c) else {
        return;
    };
    if cl.session.is_none() || cl.has(CLIENT_UNATTACHEDFLAGS) {
        return;
    }
    seams::tty_stop_tty(core, c);
    if let Some(cl) = client_mut(core, c) {
        cl.flags |= CLIENT_SUSPENDED;
        cl.send(super::proto::MSG_SUSPEND, &[]);
    }
}

/// Detaches a client: it is told why and leaves (server_client_detach).
pub fn detach(core: &mut Core, c: ClientId, msgtype: u32) {
    let Some(cl) = core.clients.get(&c) else {
        return;
    };
    let Some(s) = cl.session else { return };
    if cl.has(CLIENT_NODETACHFLAGS) {
        return;
    }
    let name = core.session(s).map(|s| s.name.clone()).unwrap_or_default();
    let cl = client_mut(core, c).unwrap();
    cl.flags |= CLIENT_EXIT;
    cl.exit_type = ExitType::Detach;
    cl.exit_msgtype = msgtype;
    cl.exit_session = Some(name);
}

/// Replaces a client with a command its shell runs (server_client_exec).
pub fn exec(core: &mut Core, c: ClientId, cmd: &str) {
    if cmd.is_empty() {
        return;
    }
    // The client runs `cmd` in the world's shell (ORD-109); the world's file goes with it for
    // the log.
    let shell = crate::world_shell::file();
    let mut msg = super::proto::to_c_string(cmd);
    msg.extend(super::proto::to_c_string(&shell));
    if let Some(cl) = client_mut(core, c) {
        cl.send(super::proto::MSG_EXEC, &msg);
    }
}

/// A client's latest-ness in its tab (server_client_update_latest).
pub fn update_latest(core: &mut Core, c: ClientId) {
    let Some(s) = core.clients.get(&c).and_then(|cl| cl.session) else {
        return;
    };
    let Some(w) = seams::session_current_tab(core, s) else {
        return;
    };
    if seams::tab_latest(core, w) == Some(c) {
        return;
    }
    seams::tab_set_latest(core, w, Some(c));
    if seams::tab_option_number(core, w, "tab-size") == seams::WINDOW_SIZE_LATEST {
        seams::recalculate_size(core, w, false);
    }
    seams::notify_client(core, "client-active", c);
}

/// The repeat timer (server_client_repeat_timer).
pub fn repeat_timer(core: &mut Core, c: ClientId) {
    let Some(cl) = client_mut(core, c) else {
        return;
    };
    if cl.has(CLIENT_REPEAT) {
        cl.flags &= !CLIENT_REPEAT;
        set_key_table(core, c, None);
        super::fns::status_client(core, c);
    }
}

/// The double-click timer: a click waiting for a third was a double (server_client_click_timer).
pub fn click_timer(core: &mut Core, c: ClientId) {
    crate::log_debug!("click timer expired");
    let Some(cl) = client_mut(core, c) else {
        return;
    };
    let triple = cl.has(CLIENT_TRIPLECLICK);
    let m = cl.click_event;
    cl.flags &= !(CLIENT_DOUBLECLICK | CLIENT_TRIPLECLICK);
    if triple {
        let event = KeyEvent {
            key: ordos_platform::keys::KEYC_DOUBLECLICK,
            m,
            buf: Vec::new(),
        };
        super::input::handle_key(core, c, event);
    }
}

/// The folder a command for this client runs in (server_client_get_cwd).
pub fn get_cwd(core: &Core, c: Option<ClientId>, s: Option<SessionId>) -> PathBuf {
    if !core.config_finished {
        if let Some(cfg) = core.server.cfg.client {
            if let Some(cwd) = core.clients.get(&cfg).and_then(|cl| cl.cwd.clone()) {
                return cwd;
            }
        }
    }
    let cl = c.and_then(|c| core.clients.get(&c));
    if let Some(cl) = cl {
        if cl.session.is_none() {
            if let Some(cwd) = &cl.cwd {
                return cwd.clone();
            }
        }
    }
    if let Some(s) = s.and_then(|s| core.session(s)) {
        return PathBuf::from(&s.cwd);
    }
    if let Some(s) = cl.and_then(|cl| cl.session).and_then(|s| core.session(s)) {
        return PathBuf::from(&s.cwd);
    }
    super::start::find_home().unwrap_or_else(|| PathBuf::from("/"))
}

/// A control client's own flags (server_client_control_flags).
fn control_flags(core: &mut Core, c: ClientId, next: &str) -> u64 {
    if next == "pause-after" {
        seams::control_set_pause_age(core, c, 0);
        return CLIENT_CONTROL_PAUSEAFTER;
    }
    if let Some(n) = next.strip_prefix("pause-after=") {
        if let Ok(n) = n.parse::<u32>() {
            seams::control_set_pause_age(core, c, n.saturating_mul(1000));
            return CLIENT_CONTROL_PAUSEAFTER;
        }
    }
    match next {
        "no-output" => CLIENT_CONTROL_NOOUTPUT,
        "wait-exit" => CLIENT_CONTROL_WAITEXIT,
        _ => 0,
    }
}

/// Sets or clears (`!name`) a client's flags by name (server_client_set_flags).
pub fn set_flags(core: &mut Core, c: ClientId, names: &str) {
    for next in names.split(',') {
        let (not, next) = match next.strip_prefix('!') {
            Some(n) => (true, n),
            None => (false, next),
        };
        let control = core
            .clients
            .get(&c)
            .is_some_and(|cl| cl.has(CLIENT_CONTROL));
        let mut flag = if control {
            control_flags(core, c, next)
        } else {
            0
        };
        flag = match next {
            "read-only" => CLIENT_READONLY,
            "ignore-size" => CLIENT_IGNORESIZE,
            "active-pane" => CLIENT_ACTIVEPANE,
            "no-detach-on-destroy" => CLIENT_NO_DETACH_ON_DESTROY,
            _ => flag,
        };
        if flag == 0 {
            continue;
        }
        let Some(cl) = client_mut(core, c) else {
            return;
        };
        crate::log_debug!("client {} set flag {}", cl.name, next);
        if not {
            if cl.has(CLIENT_READONLY) {
                flag &= !CLIENT_READONLY;
            }
            cl.flags &= !flag;
        } else {
            cl.flags |= flag;
        }
        if flag == CLIENT_CONTROL_NOOUTPUT {
            seams::control_reset_offsets(core, c);
        }
    }
    if let Some(cl) = client_mut(core, c) {
        let f = cl.flags;
        cl.send(super::proto::MSG_FLAGS, &f.to_le_bytes());
    }
}

/// The flags worth showing a person (server_client_get_flags).
pub fn get_flags(core: &Core, c: ClientId) -> String {
    let Some(cl) = core.clients.get(&c) else {
        return String::new();
    };
    let mut s: Vec<String> = Vec::new();
    let named: [(u64, &str); 7] = [
        (CLIENT_ATTACHED, "attached"),
        (CLIENT_FOCUSED, "focused"),
        (CLIENT_CONTROL, "control-mode"),
        (CLIENT_IGNORESIZE, "ignore-size"),
        (CLIENT_NO_DETACH_ON_DESTROY, "no-detach-on-destroy"),
        (CLIENT_CONTROL_NOOUTPUT, "no-output"),
        (CLIENT_CONTROL_WAITEXIT, "wait-exit"),
    ];
    for (f, n) in named {
        if cl.has(f) {
            s.push(n.into());
        }
    }
    if cl.has(CLIENT_CONTROL_PAUSEAFTER) {
        s.push(format!(
            "pause-after={}",
            seams::control_pause_age(core, c) / 1000
        ));
    }
    for (f, n) in [
        (CLIENT_READONLY, "read-only"),
        (CLIENT_ACTIVEPANE, "active-pane"),
        (CLIENT_SUSPENDED, "suspended"),
        (CLIENT_UTF8, "UTF-8"),
    ] {
        if cl.has(f) {
            s.push(n.into());
        }
    }
    s.join(",")
}

/// The pane a client is in: its own for the tab with active-pane, else the tab's
/// (server_client_get_pane).
pub fn get_pane(core: &Core, c: ClientId) -> Option<PaneId> {
    let cl = core.clients.get(&c)?;
    let s = cl.session?;
    let w = seams::session_current_tab(core, s)?;
    let active = core.tab(w).and_then(|t| t.active);
    if !cl.has(CLIENT_ACTIVEPANE) {
        return active;
    }
    cl.tab_panes.get(&w).copied().or(active)
}

/// Sets a client's own active pane in its current tab (server_client_set_pane).
pub fn set_pane(core: &mut Core, c: ClientId, wp: PaneId) {
    let Some(s) = core.clients.get(&c).and_then(|cl| cl.session) else {
        return;
    };
    let Some(w) = seams::session_current_tab(core, s) else {
        return;
    };
    if let Some(cl) = client_mut(core, c) {
        cl.tab_panes.insert(w, wp);
        crate::log_debug!("{} pane now %{}", cl.name, wp.0);
    }
}

/// Forgets a pane in every client's own list (server_client_remove_pane).
pub fn remove_pane(core: &mut Core, wp: PaneId) {
    let Some(w) = core.pane(wp).map(|p| p.tab) else {
        return;
    };
    for cl in core.clients.values_mut() {
        if cl.tab_panes.get(&w) == Some(&wp) {
            cl.tab_panes.remove(&w);
        }
    }
}

/// Prints to a client: a command client's stdout, a control client's stream, or an
/// attached client's view mode (server_client_print). `parse` text is shown as lines;
/// otherwise it is made visible (utf8_stravisx: octal, C escapes, no backslash doubling).
pub fn print(core: &mut Core, c: Option<ClientId>, parse: bool, data: &[u8]) {
    let msg = if parse {
        let end = data.iter().position(|&b| b == 0).unwrap_or(data.len());
        String::from_utf8_lossy(&data[..end]).into_owned()
    } else {
        stravis_noslash(data)
    };
    crate::log_debug!("server_client_print: {msg}");
    let Some(c) = c else { return };
    let Some(cl) = core.clients.get(&c) else {
        return;
    };
    if cl.session.is_none() || cl.has(CLIENT_CONTROL) {
        let text = if !cl.has(CLIENT_UTF8) {
            seams::utf8_sanitize(&msg)
        } else {
            msg
        };
        if cl.has(CLIENT_CONTROL) {
            seams::control_write(core, c, &text);
        } else {
            super::file::print(core, Some(c), &format!("{text}\n"));
        }
        return;
    }
    let Some(wp) = get_pane(core, c) else { return };
    seams::view_mode_enter(core, wp);
    if parse {
        let mut lines: Vec<&str> = msg.split('\n').collect();
        if lines.last() == Some(&"") {
            lines.pop();
        }
        for line in lines {
            seams::view_mode_add(core, wp, true, line);
        }
    } else {
        seams::view_mode_add(core, wp, false, &msg);
    }
}

/// utf8_stravisx(VIS_OCTAL|VIS_CSTYLE|VIS_NOSLASH): valid UTF-8 kept, a backslash left
/// alone, other controls as C escapes or octal.
pub fn stravis_noslash(data: &[u8]) -> String {
    let text = String::from_utf8_lossy(data);
    let mut out = String::new();
    for ch in text.chars() {
        if ch == '\\' {
            out.push('\\');
        } else if (ch as u32) < 0x80 {
            out.push_str(&super::log::vis(&[ch as u8]));
        } else {
            out.push(ch);
        }
    }
    out
}

/// A light or dark report from the terminal (server_client_report_theme).
pub fn report_theme(core: &mut Core, c: ClientId, theme: Theme) {
    let Some(cl) = client_mut(core, c) else {
        return;
    };
    if theme == Theme::Light {
        cl.theme = Theme::Light;
        seams::notify_client(core, "client-light-theme", c);
    } else {
        cl.theme = Theme::Dark;
        seams::notify_client(core, "client-dark-theme", c);
    }
    // Ask for the colours again; 2031 waits for the answer.
    seams::tty_repeat_requests(core, c, true);
}

// The client half of objects.c: what the window link and other pieces call by number.

/// What a window tells as it attaches (struct client_window_facts).
pub struct WindowFacts {
    pub read_only: bool,
    pub ignore_size: bool,
    /// Empty for none: home.
    pub cwd: String,
    pub pid: u32,
    pub environment: Vec<(String, String)>,
}

/// A client becomes a window (client_become_window).
pub fn become_window(core: &mut Core, c: ClientId, wf: &WindowFacts) {
    let Some(cl) = client_mut(core, c) else {
        return;
    };
    cl.flags |= CLIENT_CELLS | CLIENT_UTF8 | CLIENT_TERMINAL;
    cl.flags &= !CLIENT_FOCUSED;
    if wf.read_only {
        cl.flags |= CLIENT_READONLY;
    }
    if wf.ignore_size {
        cl.flags |= CLIENT_IGNORESIZE;
    }
    cl.cwd = Some(usable_cwd(&wf.cwd));
    cl.pid = Some(wf.pid);
    for (n, v) in &wf.environment {
        cl.environment.set(n, 0, v);
    }
    cl.term_name = "at-terminal".to_string();
    cl.ttyname = String::new();
}

/// A folder a client named, if it can be entered; else home, else `/`.
pub fn usable_cwd(cwd: &str) -> PathBuf {
    if !cwd.is_empty() && std::path::Path::new(cwd).is_dir() {
        return PathBuf::from(cwd);
    }
    super::start::find_home().unwrap_or_else(|| PathBuf::from("/"))
}

/// A window's terminal: blank, 80 by 24, drawn by a backend (client_window_tty).
pub fn window_tty(core: &mut Core, c: ClientId) {
    let Some(cl) = client_mut(core, c) else {
        return;
    };
    cl.tty.sx = 80;
    cl.tty.sy = 24;
    cl.tty.xpixel = 0;
    cl.tty.ypixel = 0;
    cl.tty.fg = -1;
    cl.tty.bg = -1;
    cl.mouse = MouseState::default();
    cl.flags |= CLIENT_CELLS | CLIENT_TERMINAL;
}

/// A window's size, 0 for 80 or 24 (client_window_size).
pub fn window_size(core: &mut Core, c: ClientId, sx: u32, sy: u32, xpixel: u32, ypixel: u32) {
    let sx = if sx == 0 { 80 } else { sx };
    let sy = if sy == 0 { 24 } else { sy };
    seams::tty_set_size(core, c, sx, sy, xpixel, ypixel);
}

/// A window is identified and named (client_identify_window).
pub fn identify_window(core: &mut Core, c: ClientId) {
    if let Some(cl) = client_mut(core, c) {
        cl.flags |= CLIENT_IDENTIFIED;
    }
    set_name(core, c);
    if let Some(cl) = core.clients.get(&c) {
        crate::log_debug!("client {} is a window ({}x{})", c.0, cl.tty.sx, cl.tty.sy);
    }
}

/// The first client to come loads the configuration (client_start_config).
pub fn start_config(core: &mut Core, c: ClientId) {
    if !core.config_finished && core.clients.keys().next() == Some(&c) {
        super::cfg::start(core);
    }
}

/// Its terminal's theme; its session's panes are told of a change (client_set_theme).
pub fn set_theme(core: &mut Core, c: ClientId, theme: Theme) {
    let Some(session) = core.clients.get(&c).map(|cl| cl.session) else {
        return;
    };
    if let Some(s) = session {
        seams::session_theme_changed(core, s);
    }
    let Some(cl) = client_mut(core, c) else {
        return;
    };
    if cl.theme == theme {
        return;
    }
    cl.theme = theme;
    if session.is_none() {
        return;
    }
    match theme {
        Theme::Light => seams::notify_client(core, "client-light-theme", c),
        Theme::Dark => seams::notify_client(core, "client-dark-theme", c),
        Theme::Unknown => {}
    }
}

/// A key for a client, as if its terminal sent it (client_fire, client_key).
pub fn key(core: &mut Core, c: ClientId, key: u64, buf: &[u8]) {
    if core.clients.contains_key(&c) {
        let event = KeyEvent {
            key,
            m: MouseEvent::default(),
            buf: buf.to_vec(),
        };
        super::input::handle_key(core, c, event);
    }
}

/// A window's mouse button (enum client_mouse_button) and action.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum MouseButton {
    None,
    Left,
    Middle,
    Right,
    WheelUp,
    WheelDown,
    WheelLeft,
    WheelRight,
    B8,
    B9,
    B10,
    B11,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum MouseAction {
    Press,
    Release,
    Motion,
}

/// A window's mouse event (struct client_mouse_event).
#[derive(Clone, Copy, Debug)]
pub struct WindowMouse {
    pub button: MouseButton,
    pub action: MouseAction,
    pub col: u32,
    pub row: u32,
    pub shift: bool,
    pub meta: bool,
    pub ctrl: bool,
}

/// A window's mouse event, as its terminal would have sent it in SGR form (client_mouse).
pub fn mouse(core: &mut Core, c: ClientId, cm: &WindowMouse) {
    use super::mouse::*;
    let Some(cl) = client_mut(core, c) else {
        return;
    };
    let mut b = match cm.button {
        MouseButton::Left => MOUSE_BUTTON_1,
        MouseButton::Middle => MOUSE_BUTTON_2,
        MouseButton::Right => MOUSE_BUTTON_3,
        MouseButton::WheelUp => MOUSE_WHEEL_UP,
        MouseButton::WheelDown => MOUSE_WHEEL_DOWN,
        MouseButton::WheelLeft => MOUSE_BUTTON_6,
        MouseButton::WheelRight => MOUSE_BUTTON_7,
        MouseButton::B8 => MOUSE_BUTTON_8,
        MouseButton::B9 => MOUSE_BUTTON_9,
        MouseButton::B10 => MOUSE_BUTTON_10,
        MouseButton::B11 => MOUSE_BUTTON_11,
        MouseButton::None => 3,
    };
    // A wheel has no release.
    if cm.action == MouseAction::Release && mouse_wheel(b) {
        return;
    }
    if cm.shift {
        b |= MOUSE_MASK_SHIFT;
    }
    if cm.meta {
        b |= MOUSE_MASK_META;
    }
    if cm.ctrl {
        b |= MOUSE_MASK_CTRL;
    }
    if cm.action == MouseAction::Motion {
        b |= MOUSE_MASK_DRAG;
    }
    let release = cm.action == MouseAction::Release;
    let m = MouseEvent {
        lx: cl.mouse.last_x,
        x: cm.col,
        ly: cl.mouse.last_y,
        y: cm.row,
        lb: cl.mouse.last_b,
        sgr_b: b,
        sgr_type: if release { b'm' as u32 } else { b'M' as u32 },
        b: if release { 3 } else { b },
        ..Default::default()
    };
    cl.mouse.last_x = m.x;
    cl.mouse.last_y = m.y;
    cl.mouse.last_b = m.b;
    let event = KeyEvent {
        key: ordos_platform::keys::KEYC_MOUSE,
        m,
        buf: Vec::new(),
    };
    super::input::handle_key(core, c, event);
}

/// A window's paste, bracketed into its current pane (client_paste).
pub fn paste(core: &mut Core, c: ClientId, data: &[u8]) {
    use ordos_platform::keys::*;
    let Some(cl) = core.clients.get(&c) else {
        return;
    };
    let Some(s) = cl.session else { return };
    if cl.has(CLIENT_READONLY) || data.is_empty() {
        return;
    }
    let Some(wp) = seams::session_current_tab(core, s).and_then(|w| core.tab(w)?.active) else {
        return;
    };
    update_latest(core, c);
    seams::window_pane_paste(core, wp, KEYC_PASTE_START, b"\x1b[200~");
    seams::window_pane_paste(core, wp, KEYC_NONE, data);
    seams::window_pane_paste(core, wp, KEYC_PASTE_END, b"\x1b[201~");
}

/// A window gained or lost the focus (client_focus).
pub fn focus(core: &mut Core, c: ClientId, focused: bool) {
    use ordos_platform::keys::*;
    let Some(s) = core.clients.get(&c).and_then(|cl| cl.session) else {
        return;
    };
    let Some(w) = seams::session_current_tab(core, s) else {
        return;
    };
    if focused {
        if let Some(cl) = client_mut(core, c) {
            cl.flags |= CLIENT_FOCUSED;
        }
        seams::window_status_seen(core);
        seams::notify_client(core, "client-focus-in", c);
        seams::window_update_focus(core, w);
        key(core, c, KEYC_FOCUS_IN, &[]);
    } else {
        if let Some(cl) = client_mut(core, c) {
            cl.flags &= !CLIENT_FOCUSED;
        }
        seams::window_update_focus(core, w);
        seams::notify_client(core, "client-focus-out", c);
        key(core, c, KEYC_FOCUS_OUT, &[]);
    }
}

/// A window's new size (client_resized).
pub fn resized(core: &mut Core, c: ClientId, sx: u32, sy: u32, xpixel: u32, ypixel: u32) {
    if !core.clients.contains_key(&c) {
        return;
    }
    update_latest(core, c);
    window_size(core, c, sx, sy, xpixel, ypixel);
    seams::tty_invalidate(core, c);
    after_resize(core, c);
}

/// What follows any client's resize: sizes, its overlay, a redraw, the hook.
pub(super) fn after_resize(core: &mut Core, c: ClientId) {
    seams::recalculate_sizes(core);
    resize_overlay(core, c);
    super::fns::redraw_client(core, c);
    if core.clients.get(&c).is_some_and(|cl| cl.session.is_some()) {
        seams::notify_client(core, "client-resized", c);
        seams::session_set_offer_soon(core);
    }
}

/// An overlay follows the resize, or is closed if it can't.
pub(super) fn resize_overlay(core: &mut Core, c: ClientId) {
    let Some(cl) = client_mut(core, c) else {
        return;
    };
    let Some(mut overlay) = cl.overlay.take() else {
        return;
    };
    if overlay.has_resize() {
        overlay.resize(core, c);
        if let Some(cl) = client_mut(core, c) {
            if cl.overlay.is_none() {
                cl.overlay = Some(overlay);
            }
        }
    } else {
        if let Some(cl) = client_mut(core, c) {
            cl.overlay = Some(overlay);
        }
        clear_overlay(core, c);
    }
}

/// A window's clipboard, answering what a pane asked (client_clipboard_answer).
pub fn clipboard_answer(core: &mut Core, c: ClientId, data: &[u8]) {
    if !core.clients.contains_key(&c) {
        return;
    }
    seams::input_request_clipboard_reply(core, c, data);
    seams::tty_clipboard_answered(core, c, data);
}

/// A window asked to be detached (client_detach_asked).
pub fn detach_asked(core: &mut Core, c: ClientId) {
    let Some(cl) = core.clients.get(&c) else {
        return;
    };
    if cl.session.is_some() && !cl.has(CLIENT_NODETACHFLAGS) {
        detach(core, c, super::proto::MSG_DETACH);
    } else if let Some(cl) = client_mut(core, c) {
        cl.flags |= CLIENT_EXIT;
        cl.exit_type = ExitType::Detach;
    }
}

/// The move started a new window: this one leaves (client_replace).
pub fn replace(core: &mut Core, c: ClientId) {
    let Some(cl) = client_mut(core, c) else {
        return;
    };
    if cl.has(CLIENT_DEAD) {
        return;
    }
    cl.exit_type = ExitType::Replaced;
    cl.flags |= CLIENT_EXIT;
}

/// One line of a menu a piece shows (struct client_menu_line): `-text` can't be chosen,
/// `None` is a separator.
pub struct MenuLine {
    pub name: Option<String>,
    pub key: Option<String>,
}

/// Shows a menu centred on a client; `choice` gets the line chosen (None for none) and
/// its key once it closes (client_menu). Err when the client is too small for it.
pub fn menu(
    core: &mut Core,
    c: ClientId,
    title: &str,
    lines: Vec<MenuLine>,
    choice: Box<dyn FnOnce(&mut Core, Option<u32>, u64)>,
) -> Result<(), ()> {
    if !core.clients.contains_key(&c) {
        return Err(());
    }
    seams::menu_centred(core, c, title, lines, choice)
}

/// A client by number, one held past its end included (client_by_id).
pub fn by_id(core: &Core, c: ClientId) -> Option<&Client> {
    core.clients.get(&c).or_else(|| core.server.dead.get(&c))
}

/// The client named `name` (client_find).
pub fn find(core: &Core, name: &str) -> Option<ClientId> {
    core.clients.values().find(|c| c.name == name).map(|c| c.id)
}

/// The client a command with none acts for (client_best: cmd_find_best_client).
pub fn best(core: &Core) -> Option<ClientId> {
    seams::find_best_client(core)
}

/// A message on a client's status line until a key (client_show_message).
pub fn show_message(core: &mut Core, c: ClientId, text: &str) {
    if core.clients.contains_key(&c) {
        seams::status_message_set_with(core, c, -1, true, false, false, text);
    }
}

/// A message on a client's status line, as status_message_set takes it (client_status_message).
pub fn status_message(
    core: &mut Core,
    c: ClientId,
    delay: i32,
    ignore_styles: bool,
    ignore_keys: bool,
    no_freeze: bool,
    text: &str,
) {
    if core.clients.contains_key(&c) {
        seams::status_message_set_with(core, c, delay, ignore_styles, ignore_keys, no_freeze, text);
    }
}

/// Why a client is leaving (enum client_leaving).
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum Leaving {
    /// Its session ended, or other: the exit message, if any.
    SessionEnded(Option<String>),
    ServerEnded,
    Replaced,
    /// Detached, from the session named.
    Detached(Option<String>),
}

/// Why a client is leaving (client_leaving).
pub fn leaving(core: &Core, c: ClientId) -> Leaving {
    let Some(cl) = by_id(core, c) else {
        return Leaving::SessionEnded(None);
    };
    match cl.exit_type {
        ExitType::Shutdown => Leaving::ServerEnded,
        ExitType::Replaced => Leaving::Replaced,
        ExitType::Detach => Leaving::Detached(cl.exit_session.clone()),
        ExitType::Return => Leaving::SessionEnded(cl.exit_message.clone()),
    }
}

/// Holds a client past its end, so its number still finds it (client_hold).
pub fn hold(core: &mut Core, c: ClientId) {
    if let Some(cl) = core.clients.get_mut(&c) {
        cl.references += 1;
    } else if let Some(cl) = core.server.dead.get_mut(&c) {
        cl.references += 1;
    }
}

/// Lets a held client go (client_release).
pub fn release(core: &mut Core, c: ClientId) {
    unref(core, c);
}

pub fn is_dead(core: &Core, c: ClientId) -> bool {
    by_id(core, c).is_none_or(|cl| cl.has(CLIENT_DEAD))
}
pub fn is_tool(core: &Core, c: ClientId) -> bool {
    by_id(core, c).is_some_and(|cl| cl.has(CLIENT_TOOL))
}
pub fn is_identified(core: &Core, c: ClientId) -> bool {
    by_id(core, c).is_some_and(|cl| cl.has(CLIENT_CELLS | CLIENT_IDENTIFIED))
}
pub fn is_window(core: &Core, c: ClientId) -> bool {
    by_id(core, c).is_some_and(|cl| cl.has(CLIENT_CELLS))
}
pub fn is_focused(core: &Core, c: ClientId) -> bool {
    by_id(core, c).is_some_and(|cl| cl.has(CLIENT_FOCUSED))
}
pub fn is_attached(core: &Core, c: ClientId) -> bool {
    by_id(core, c).is_some_and(|cl| cl.has(CLIENT_ATTACHED))
}
pub fn is_exiting(core: &Core, c: ClientId) -> bool {
    by_id(core, c).is_some_and(|cl| cl.has(CLIENT_EXIT))
}
pub fn is_low_trust(core: &Core, c: ClientId) -> bool {
    by_id(core, c).is_some_and(|cl| cl.has(CLIENT_LOWTRUST))
}

/// Tells a client to exit (client_exit).
pub fn exit(core: &mut Core, c: ClientId) {
    if let Some(cl) = client_mut(core, c) {
        cl.flags |= CLIENT_EXIT;
    }
}

/// A connection is a tool's, named after its process (client_become_tool).
pub fn become_tool(core: &mut Core, c: ClientId, pid: u32) {
    let Some(cl) = client_mut(core, c) else {
        return;
    };
    cl.flags |= CLIENT_TOOL | CLIENT_UTF8;
    cl.pid = Some(pid);
    cl.ttyname = String::new();
    cl.name = format!("tool-{pid}");
    crate::log_debug!("client {} is a tool ({})", c.0, cl.name);
}

/// A tool's name again from its process, after the move (client_rename_tool).
pub fn rename_tool(core: &mut Core, c: ClientId) {
    let Some(cl) = client_mut(core, c) else {
        return;
    };
    cl.name = format!("tool-{}", cl.pid.unwrap_or(0));
}

pub fn set_cwd(core: &mut Core, c: ClientId, cwd: &str) {
    if let Some(cl) = client_mut(core, c) {
        cl.cwd = Some(PathBuf::from(cwd));
    }
}

/// The live client of a process, a window's only if asked (client_of_process).
pub fn of_process(core: &Core, pid: u32, window: bool) -> Option<ClientId> {
    core.clients
        .values()
        .find(|c| (!window || c.has(CLIENT_CELLS)) && !c.has(CLIENT_DEAD) && c.pid == Some(pid))
        .map(|c| c.id)
}

/// Its current tab's active pane (client_active_pane).
pub fn active_pane(core: &Core, c: ClientId) -> Option<PaneId> {
    let s = by_id(core, c)?.session?;
    core.tab(core.session(s)?.current_tab()?)?.active
}

/// Its current tab (client_tab).
pub fn tab(core: &Core, c: ClientId) -> Option<TabId> {
    core.session(by_id(core, c)?.session?)?.current_tab()
}

/// The piece that knows a client's caller's pane (client_caller_register).
pub fn caller_register(core: &mut Core, f: fn(&Core, ClientId) -> Option<PaneId>) {
    core.server.caller = Some(f);
}

/// The pane a client's caller runs in, if a piece knows (client_caller_pane): the one
/// registered here, else requests' (its registry hook, server_tool_caller_pane).
pub fn caller_pane(core: &Core, c: ClientId) -> Option<PaneId> {
    if let Some(f) = core.server.caller {
        return f(core, c);
    }
    match core.registry.caller_pane.map(|f| f(core, c)) {
        Some(crate::registry::CallerPane::Pane(p)) => Some(p),
        _ => None,
    }
}

/// Every client in the list, in order (client_list): held ones are not in it.
pub fn list(core: &Core) -> Vec<ClientId> {
    core.clients.keys().copied().collect()
}

/// The tab's offset and size in the client (client_tab_view).
pub fn tab_view(core: &Core, c: ClientId) -> (u32, u32, u32, u32) {
    if by_id(core, c).is_none() {
        return (0, 0, 0, 0);
    }
    seams::tty_window_offset(core, c)
}

/// The status rows above its tab (client_rows_above).
pub fn rows_above(core: &Core, c: ClientId) -> u32 {
    let Some(s) = by_id(core, c).and_then(|cl| cl.session) else {
        return 0;
    };
    let mut lines = seams::status_at_line(core, c).1;
    if seams::status_message_active(core, c) || seams::status_prompt_active(core, c) {
        lines = lines.max(1);
    }
    if lines != 0 && seams::session_option_number(core, s, "status-position") == 0 {
        return lines;
    }
    0
}

/// Presses a key by name on a client, as its root table binds it (client_press).
pub fn press(core: &mut Core, c: ClientId, keyname: &str) {
    if !core.clients.contains_key(&c) {
        return;
    }
    let Some(key) = crate::keys::key_from_name(keyname) else {
        return;
    };
    let bound = core
        .bindings
        .tables
        .get("root")
        .is_some_and(|t| t.bindings.contains_key(&key));
    if bound {
        seams::key_bindings_press(core, c, key);
    }
}

/// When a client was last used, in microseconds since the epoch (client_activity).
pub fn activity(core: &Core, c: ClientId) -> u64 {
    by_id(core, c)
        .map(|cl| {
            cl.activity_wall
                .duration_since(std::time::UNIX_EPOCH)
                .map(|d| d.as_micros() as u64)
                .unwrap_or(0)
        })
        .unwrap_or(0)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn an_overlay_leaves_both_sides_of_its_rows() {
        // Not on its rows: the whole range.
        assert_eq!(overlay_range(10, 5, 20, 4, 0, 2, 80).ranges, vec![(0, 80)]);
        assert_eq!(overlay_range(10, 5, 20, 4, 0, 9, 80).ranges, vec![(0, 80)]);
        // On them: left of it and right of it.
        assert_eq!(
            overlay_range(10, 5, 20, 4, 0, 6, 80).ranges,
            vec![(0, 10), (30, 50)]
        );
        // A range inside it: nothing.
        let r = overlay_range(10, 5, 20, 4, 12, 6, 5);
        assert!(r.is_empty());
        // Starting inside, ending past it.
        assert_eq!(
            overlay_range(10, 5, 20, 4, 25, 6, 10).ranges,
            vec![(0, 0), (30, 5)]
        );
    }

    #[test]
    fn parts_hold_each_areas_state_by_type() {
        #[derive(Default)]
        struct Status {
            n: u32,
        }
        let mut p = Parts::default();
        assert!(p.get::<Status>().is_none());
        p.entry::<Status>().n = 3;
        assert_eq!(p.get::<Status>().unwrap().n, 3);
        assert_eq!(p.remove::<Status>().unwrap().n, 3);
        assert!(p.get_mut::<Status>().is_none());
    }

    #[test]
    fn printing_unparsed_keeps_utf8_and_backslashes() {
        assert_eq!(stravis_noslash(b"a\\b\x1bc"), "a\\b\\033c");
        assert_eq!(stravis_noslash("é\n".as_bytes()), "é\\n");
    }
}
