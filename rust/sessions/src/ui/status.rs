//! The status line (status.c): each client's lines, the message shown over them, the timer
//! that draws them again, and where on the client they are. The prompt is ui::prompt.

use super::seams::{self, client_flags::*};
use super::timers;
use crate::ids::{ClientId, SessionId};
use crate::options::{self, Place};
use crate::screen::style::StyleRange;
use crate::screen::{Cell, Screen};
use crate::tty::flags as tty_flags;
use crate::Core;
use std::time::Duration;

/// The most lines a status line has (STATUS_LINES_LIMIT).
pub const LINES_LIMIT: usize = 5;

/// One line as last drawn (struct status_line_entry): its expanded format and the ranges a
/// click finds.
#[derive(Clone, Debug, Default)]
pub struct Entry {
    pub expanded: Option<String>,
    pub ranges: Vec<StyleRange>,
}

/// A message shown on the status line (the client's message_* fields).
#[derive(Clone, Debug, Default)]
pub struct Message {
    pub text: String,
    /// Keys go on to the pane while it shows (display-message -N's opposite).
    pub ignore_keys: bool,
    /// Drawn as plain text, its `#[...]` not styles.
    pub ignore_styles: bool,
}

/// A client's status line and what is shown over it (struct status_line, with the message
/// and prompt struct client holds).
#[derive(Default)]
pub struct ClientStatus {
    /// The lines as the status formats draw them (sl->screen); made by `init`.
    pub screen: Option<Screen>,
    /// The screen a message or prompt draws on while it shows (sl->active when it isn't
    /// sl->screen), and how many hold it.
    pub active: Option<Screen>,
    pub references: u32,
    pub entries: [Entry; LINES_LIMIT],
    /// The style the lines were last drawn with (sl->style).
    pub style: Cell,
    pub message: Option<Message>,
    pub prompt: Option<super::prompt::Prompt>,
    /// The prompt's cursor column, set as it draws (c->prompt_cursor).
    pub prompt_cursor: u32,
    /// The interval timer is running.
    pub timer: bool,
}

/// A client's status, made the first time it's asked for.
pub fn of(core: &mut Core, c: ClientId) -> &mut ClientStatus {
    core.ui.clients.entry(c).or_default()
}

fn get(core: &Core, c: ClientId) -> Option<&ClientStatus> {
    core.ui.clients.get(&c)
}

fn tty_size(core: &Core, c: ClientId) -> (u32, u32) {
    core.clients.get(&c).map_or((0, 0), |cl| (cl.tty.sx, cl.tty.sy))
}

fn session_number(core: &Core, s: SessionId, name: &str) -> i64 {
    options::get_number(core, Place::Session(s), name)
}

/// Starts a client's status line (status_init): one line at the client's width.
pub fn init(core: &mut Core, c: ClientId) {
    let (sx, _) = tty_size(core, c);
    let st = of(core, c);
    *st = ClientStatus::default();
    st.screen = Some(Screen::new(sx, 1, 0));
}

/// Frees a client's status line (status_free): its timers stop and its state goes.
pub fn free(core: &mut Core, c: ClientId) {
    seams_cancel(core, timers::STATUS, c.0);
    seams_cancel(core, timers::MESSAGE, c.0);
    core.ui.clients.remove(&c);
}

fn seams_cancel(core: &mut Core, kind: u8, n: u32) {
    super::disarm(core, kind, n);
}

/// The interval timer fired (status_timer_callback): the line is drawn again unless a
/// message or prompt covers it, and the timer runs again after `status-interval` seconds.
pub fn timer_fired(core: &mut Core, c: ClientId) {
    of(core, c).timer = false;
    let Some(s) = core.clients.get(&c).and_then(|cl| cl.session) else {
        return;
    };
    let covered = get(core, c).is_some_and(|st| st.message.is_some() || st.prompt.is_some());
    if !covered {
        if let Some(cl) = core.clients.get_mut(&c) {
            cl.flags |= CLIENT_REDRAWSTATUS;
        }
    }
    let interval = session_number(core, s, "status-interval");
    if interval != 0 {
        super::arm(core, timers::STATUS, c.0, Duration::from_secs(interval as u64));
        of(core, c).timer = true;
    }
    crate::objects::log_debug(&format!("client {}, status interval {}", c.0, interval));
}

/// Starts a client's interval timer (status_timer_start), firing now if the status line is
/// on.
pub fn timer_start(core: &mut Core, c: ClientId) {
    seams_cancel(core, timers::STATUS, c.0);
    of(core, c).timer = false;
    let on = core
        .clients
        .get(&c)
        .and_then(|cl| cl.session)
        .is_some_and(|s| session_number(core, s, "status") != 0);
    if on {
        timer_fired(core, c);
    }
}

/// Starts every client's (status_timer_start_all).
pub fn timer_start_all(core: &mut Core) {
    let clients: Vec<ClientId> = core.clients.keys().copied().collect();
    for c in clients {
        timer_start(core, c);
    }
}

/// Whether session `s` draws the sessions row (status_sessions_row): the status line and the
/// session bar are on, and the server has more than one session that isn't hidden.
pub fn sessions_row(core: &Core, s: SessionId) -> bool {
    if session_number(core, s, "status") != 1 || session_number(core, s, "status-session-bar") == 0 {
        return false;
    }
    core.sessions.values().filter(|s| !s.hidden()).count() > 1
}

/// The number of sessions changed, so the sessions row may come or go
/// (status_sessions_changed): the layout waits for the loop, as this runs while a session
/// is made or destroyed.
pub fn sessions_changed(core: &mut Core) {
    if !core.ui.sessions_relayout {
        core.ui.sessions_relayout = true;
        super::arm(core, timers::SESSIONS_RELAYOUT, 0, Duration::ZERO);
    }
}

/// Lays the clients out again for the sessions row (status_sessions_relayout).
pub fn sessions_relayout(core: &mut Core) {
    core.ui.sessions_relayout = false;
    seams::recalculate_sizes(core);
    let clients: Vec<ClientId> = core
        .clients
        .values()
        .filter(|cl| cl.session.is_some())
        .map(|cl| cl.id)
        .collect();
    for c in clients {
        seams::redraw_client(core, c);
    }
}

/// Works out a session's status lines and where they go (status_update_cache).
pub fn update_cache(core: &mut Core, s: SessionId) {
    let mut lines = session_number(core, s, "status") as u32;
    if lines == 1 {
        lines = session_number(core, s, "status-tab-bar") as u32 + sessions_row(core, s) as u32;
    }
    let at = if lines == 0 {
        -1
    } else if session_number(core, s, "status-position") == 0 {
        0
    } else {
        1
    };
    if let Some(session) = core.sessions.get_mut(&s) {
        session.statuslines = lines;
        session.statusat = at;
    }
}

/// The screen line the status line starts at, -1 if off (status_at_line).
pub fn at_line(core: &Core, c: ClientId) -> i32 {
    let Some(cl) = core.clients.get(&c) else {
        return -1;
    };
    if cl.flags & (CLIENT_STATUSOFF | CLIENT_CONTROL) != 0 {
        return -1;
    }
    let statusat = cl.session.and_then(|s| core.sessions.get(&s)).map_or(-1, |s| s.statusat);
    if statusat != 1 {
        return statusat;
    }
    cl.tty.sy as i32 - line_size(core, c) as i32
}

/// How many lines the client's status line has, 0 if off (status_line_size).
pub fn line_size(core: &Core, c: ClientId) -> u32 {
    let Some(cl) = core.clients.get(&c) else {
        return 0;
    };
    if cl.flags & (CLIENT_STATUSOFF | CLIENT_CONTROL) != 0 {
        return 0;
    }
    match cl.session.and_then(|s| core.sessions.get(&s)) {
        None => options::get_number(core, Place::GlobalSession, "status") as u32,
        Some(s) => s.statuslines,
    }
}

/// The line of the status line a message or prompt shows on (status_prompt_line_at).
pub fn prompt_line_at(core: &Core, c: ClientId) -> u32 {
    let lines = line_size(core, c);
    if lines == 0 {
        return 0;
    }
    let line = core
        .clients
        .get(&c)
        .and_then(|cl| cl.session)
        .map_or(0, |s| session_number(core, s, "message-line")) as u32;
    if line >= lines {
        return lines - 1;
    }
    line
}

/// The range of status line `y` at column `x` (status_get_range): None where there is none
/// (the default), a range otherwise.
pub fn get_range(core: &Core, c: ClientId, x: u32, y: u32) -> Option<&StyleRange> {
    let st = get(core, c)?;
    let entry = st.entries.get(y as usize)?;
    entry.ranges.iter().find(|r| x >= r.start && x < r.end)
}

/// Keeps the status line's lines while a message or prompt draws over a copy
/// (status_push_screen).
pub(super) fn push_screen(core: &mut Core, c: ClientId) {
    let (sx, _) = tty_size(core, c);
    let lines = line_size(core, c);
    let st = of(core, c);
    if st.active.is_none() {
        st.active = Some(Screen::new(sx, lines, 0));
    }
    st.references += 1;
}

/// Goes back to the status line's own lines once nothing holds the copy (status_pop_screen).
pub(super) fn pop_screen(core: &mut Core, c: ClientId) {
    let st = of(core, c);
    st.references = st.references.saturating_sub(1);
    if st.references == 0 {
        st.active = None;
    }
}

/// Shows a message on the client's status line (status_message_set), or records it in the
/// message log with no client. `delay` -1 is `display-time`, 0 until a key, else
/// milliseconds; `ignore_keys` lets keys through while it shows (with a delay); `no_freeze`
/// keeps the panes drawing beneath it.
pub fn message_set(
    core: &mut Core,
    c: Option<ClientId>,
    delay: i64,
    ignore_styles: bool,
    ignore_keys: bool,
    no_freeze: bool,
    text: &str,
) {
    crate::objects::log_debug(&format!("status_message_set: {text}"));
    let Some(c) = c else {
        seams::add_message(core, &format!("message: {text}"));
        return;
    };

    message_clear(core, c);
    push_screen(core, c);
    let name = core.clients.get(&c).map(|cl| cl.name.clone()).unwrap_or_default();
    seams::add_message(core, &format!("{name} message: {text}"));

    let mut delay = delay;
    if delay == -1 {
        delay = core
            .clients
            .get(&c)
            .and_then(|cl| cl.session)
            .map_or(0, |s| session_number(core, s, "display-time"));
    }
    if delay > 0 {
        seams_cancel(core, timers::MESSAGE, c.0);
        super::arm(core, timers::MESSAGE, c.0, Duration::from_millis(delay as u64));
    }

    of(core, c).message = Some(Message {
        text: text.to_string(),
        ignore_keys: delay != 0 && ignore_keys,
        ignore_styles,
    });

    if let Some(cl) = core.clients.get_mut(&c) {
        if !no_freeze {
            cl.tty.flags |= tty_flags::FREEZE;
        }
        cl.tty.flags |= tty_flags::NOCURSOR;
        cl.flags |= CLIENT_REDRAWSTATUS;
    }
}

/// Takes the message off (status_message_clear).
pub fn message_clear(core: &mut Core, c: ClientId) {
    let prompt = {
        let Some(st) = core.ui.clients.get_mut(&c) else {
            return;
        };
        if st.message.take().is_none() {
            return;
        }
        st.prompt.is_some()
    };
    seams_cancel(core, timers::MESSAGE, c.0);
    if let Some(cl) = core.clients.get_mut(&c) {
        if !prompt {
            cl.tty.flags &= !(tty_flags::NOCURSOR | tty_flags::FREEZE);
        }
        // It was frozen and may have changed.
        cl.flags |= CLIENT_ALLREDRAWFLAGS;
    }
    pop_screen(core, c);
}

/// Whether a message shows (c->message_string != NULL).
pub fn message_active(core: &Core, c: ClientId) -> bool {
    get(core, c).is_some_and(|st| st.message.is_some())
}

/// Whether keys pass the message by (c->message_ignore_keys).
pub fn message_ignore_keys(core: &Core, c: ClientId) -> bool {
    get(core, c).and_then(|st| st.message.as_ref()).is_some_and(|m| m.ignore_keys)
}

/// The message's text, while one shows.
pub fn message_text(core: &Core, c: ClientId) -> Option<&str> {
    get(core, c).and_then(|st| st.message.as_ref()).map(|m| m.text.as_str())
}
