//! The format variables the core has (format.c's format_cb_* and its table, listed by
//! ordos/format-fields.h): each a function of the tree giving a typed value, sorted by name.
//! The language's Field list is the view of these a tool gets.

use super::seams::{self, *};
use super::{Tree, TreeType, FORMAT_LAST};
use crate::ids::*;
use crate::objects::pane::*;
use crate::objects::session::*;
use crate::objects::tab::*;
use crate::objects::{Pane, Session, Tab};
use crate::options::{get_number, Place};

/// A variable's value as its function types it (struct format_value): None is no value
/// here (no pane, say).
#[derive(Clone, Debug, PartialEq)]
pub enum Value {
    Text(Option<String>),
    Number(Option<i64>),
    Flag(Option<bool>),
    /// Seconds since the epoch.
    Time(Option<i64>),
    Pane(Option<PaneId>),
    Tab(Option<TabId>),
    Session(Option<SessionId>),
}

impl Value {
    /// The value as #{...} shows it (format_value_text): a number in decimal, a flag 1 or 0,
    /// a time its seconds, ids as tmux writes them (%1, @1, $1); None if there is none.
    pub fn text(&self) -> Option<String> {
        match self {
            Value::Text(s) => s.clone(),
            Value::Number(n) => n.map(|n| n.to_string()),
            Value::Flag(f) => f.map(|f| if f { "1" } else { "0" }.to_string()),
            Value::Time(t) => t.map(|t| t.to_string()),
            Value::Pane(p) => p.map(|p| p.to_string()),
            Value::Tab(t) => t.map(|t| t.to_string()),
            Value::Session(s) => s.map(|s| s.to_string()),
        }
    }
}

pub type Get = fn(&Tree<'_>) -> Value;

// What the tree names, from the core.
fn pane<'a>(ft: &Tree<'a>) -> Option<&'a Pane> {
    ft.wp.and_then(|p| ft.core.panes.get(&p))
}
fn tab<'a>(ft: &Tree<'a>) -> Option<&'a Tab> {
    ft.w.and_then(|w| ft.core.tabs.get(&w))
}
fn session<'a>(ft: &Tree<'a>) -> Option<&'a Session> {
    ft.s.and_then(|s| ft.core.sessions.get(&s))
}
fn client<'a>(ft: &Tree<'a>) -> Option<&'a crate::server::client::Client> {
    ft.c.and_then(|c| ft.core.clients.get(&c))
}
/// The tree's winlink: its session, index and flags.
fn winlink<'a>(ft: &Tree<'a>) -> Option<(&'a Session, u32, &'a Winlink)> {
    let (s, idx) = ft.wl?;
    let sess = ft.core.sessions.get(&s)?;
    Some((sess, idx, sess.winlink(idx)?))
}
/// The screen a pane shows (wp->screen): its mode's, else its own.
fn shown(p: &Pane) -> &crate::screen::Screen {
    p.modes.first().map_or(&p.base, |m| m.screen())
}

fn text(s: impl Into<String>) -> Value {
    Value::Text(Some(s.into()))
}
fn flag(on: bool) -> Value {
    Value::Flag(Some(on))
}
fn number(n: impl TryInto<i64>) -> Value {
    Value::Number(n.try_into().ok())
}
const NO_TEXT: Value = Value::Text(None);
const NO_NUMBER: Value = Value::Number(None);
const NO_FLAG: Value = Value::Flag(None);
const NO_TIME: Value = Value::Time(None);

/// Names joined by commas, None if there are none (the callbacks' evbuffer lists).
fn list(names: impl Iterator<Item = String>) -> Value {
    let v: Vec<String> = names.collect();
    if v.is_empty() {
        NO_TEXT
    } else {
        text(v.join(","))
    }
}

/// A pane's base screen's mode bit as a flag.
fn base_mode(ft: &Tree<'_>, bit: u32) -> Value {
    pane(ft).map_or(NO_FLAG, |p| flag(p.base.mode & bit != 0))
}
/// The shown screen's mode bit as a flag.
fn shown_mode(ft: &Tree<'_>, bit: u32) -> Value {
    pane(ft).map_or(NO_FLAG, |p| flag(shown(p).mode & bit != 0))
}

/// A registered field the core lists (at_protocol_version, server_upgrade): its value for the
/// tree, or None.
fn registered(ft: &Tree<'_>, name: &str) -> Option<String> {
    let (_, cb) = ft.core.registry.formats.iter().find(|(n, _)| *n == name)?;
    cb(ft.core, &ft.context())
}

/// The session group a session is in, and its sessions (session_group_contains).
fn group<'a>(ft: &Tree<'a>, s: SessionId) -> Option<(&'a String, &'a Vec<SessionId>)> {
    crate::objects::state(ft.core)
        .groups
        .iter()
        .find(|(_, members)| members.contains(&s))
}

fn session_name(ft: &Tree<'_>, s: SessionId) -> String {
    ft.core
        .sessions
        .get(&s)
        .map(|s| s.name.clone())
        .unwrap_or_default()
}

/// The tab a client's session shows.
fn client_tab(ft: &Tree<'_>, c: &crate::server::client::Client) -> Option<TabId> {
    ft.core.sessions.get(&c.session?)?.current_tab()
}

fn active_tab_index(ft: &Tree<'_>) -> Value {
    session(ft).map_or(NO_NUMBER, |s| Value::Number(s.current.map(i64::from)))
}
fn alternate_on(ft: &Tree<'_>) -> Value {
    pane(ft).map_or(NO_FLAG, |p| flag(p.base.saved_grid.is_some()))
}
fn alternate_saved_x(ft: &Tree<'_>) -> Value {
    ft.wp.map_or(NO_NUMBER, |wp| {
        number(screen_facts(ft.core, wp, false).saved_cx)
    })
}
fn alternate_saved_y(ft: &Tree<'_>) -> Value {
    ft.wp.map_or(NO_NUMBER, |wp| {
        number(screen_facts(ft.core, wp, false).saved_cy)
    })
}
fn at_protocol_version(ft: &Tree<'_>) -> Value {
    Value::Text(registered(ft, "at_protocol_version"))
}
fn buffer<'a>(ft: &Tree<'a>) -> Option<&'a crate::objects::PasteBuffer> {
    ft.pb.as_deref().and_then(|n| ft.core.buffers.get(n))
}
fn buffer_created(ft: &Tree<'_>) -> Value {
    buffer(ft).map_or(NO_TIME, |pb| Value::Time(Some(pb.created as i64)))
}
fn buffer_full(ft: &Tree<'_>) -> Value {
    buffer(ft).map_or(NO_TEXT, |pb| text(String::from_utf8_lossy(&pb.data)))
}
fn buffer_mode_format(_: &Tree<'_>) -> Value {
    text("#{t/p:buffer_created}: #{buffer_sample}")
}
fn buffer_name(ft: &Tree<'_>) -> Value {
    buffer(ft).map_or(NO_TEXT, |pb| text(pb.name.clone()))
}
fn buffer_sample(ft: &Tree<'_>) -> Value {
    buffer(ft).map_or(NO_TEXT, |pb| text(crate::objects::PasteBuffers::sample(pb)))
}
fn buffer_size(ft: &Tree<'_>) -> Value {
    buffer(ft).map_or(NO_NUMBER, |pb| number(pb.data.len()))
}
fn facts(ft: &Tree<'_>) -> Option<ClientFacts> {
    client(ft).map(|c| client_facts(ft.core, c.id))
}
fn client_activity(ft: &Tree<'_>) -> Value {
    facts(ft).map_or(NO_TIME, |f| Value::Time(Some(f.activity)))
}
fn client_cell_height(ft: &Tree<'_>) -> Value {
    facts(ft)
        .filter(|f| f.started)
        .map_or(NO_NUMBER, |f| number(f.ypixel))
}
fn client_cell_width(ft: &Tree<'_>) -> Value {
    facts(ft)
        .filter(|f| f.started)
        .map_or(NO_NUMBER, |f| number(f.xpixel))
}
fn client_control_mode(ft: &Tree<'_>) -> Value {
    facts(ft).map_or(NO_FLAG, |f| flag(f.control))
}
fn client_created(ft: &Tree<'_>) -> Value {
    facts(ft).map_or(NO_TIME, |f| Value::Time(Some(f.created)))
}
fn client_discarded(ft: &Tree<'_>) -> Value {
    facts(ft).map_or(NO_NUMBER, |f| number(f.discarded))
}
fn client_flags(ft: &Tree<'_>) -> Value {
    facts(ft).map_or(NO_TEXT, |f| text(f.flags))
}
fn client_height(ft: &Tree<'_>) -> Value {
    facts(ft)
        .filter(|f| f.started)
        .map_or(NO_NUMBER, |f| number(f.sy))
}
fn client_key_table(ft: &Tree<'_>) -> Value {
    client(ft).map_or(NO_TEXT, |c| text(c.key_table.clone()))
}
fn client_last_session(ft: &Tree<'_>) -> Value {
    client(ft)
        .and_then(|c| c.last_session)
        .and_then(|s| ft.core.sessions.get(&s))
        .map_or(NO_TEXT, |s| text(s.name.clone()))
}
fn client_mode_format(_: &Tree<'_>) -> Value {
    text("#{t/p:client_activity}: session #{session_name}")
}
fn client_name(ft: &Tree<'_>) -> Value {
    client(ft).map_or(NO_TEXT, |c| text(c.name.clone()))
}
fn client_pid(ft: &Tree<'_>) -> Value {
    client(ft).map_or(NO_NUMBER, |c| number(c.pid.unwrap_or(0)))
}
fn client_prefix(ft: &Tree<'_>) -> Value {
    match (client(ft), facts(ft)) {
        (Some(c), Some(f)) => flag(c.key_table != f.default_key_table),
        _ => NO_FLAG,
    }
}
fn client_readonly(ft: &Tree<'_>) -> Value {
    facts(ft).map_or(NO_FLAG, |f| flag(f.readonly))
}
fn client_session(ft: &Tree<'_>) -> Value {
    client(ft)
        .and_then(|c| c.session)
        .map_or(NO_TEXT, |s| text(session_name(ft, s)))
}
fn client_termfeatures(ft: &Tree<'_>) -> Value {
    ft.c.filter(|c| ft.core.clients.contains_key(c))
        .map_or(NO_TEXT, |c| text(client_term_features(ft.core, c)))
}
fn client_termname(ft: &Tree<'_>) -> Value {
    facts(ft).map_or(NO_TEXT, |f| text(f.term_name))
}
fn client_termtype(ft: &Tree<'_>) -> Value {
    ft.c.filter(|c| ft.core.clients.contains_key(c))
        .map_or(NO_TEXT, |c| {
            text(client_term_type(ft.core, c).unwrap_or_default())
        })
}
fn client_theme(ft: &Tree<'_>) -> Value {
    match facts(ft).map(|f| f.theme) {
        Some(Theme::Dark) => text("dark"),
        Some(Theme::Light) => text("light"),
        _ => NO_TEXT,
    }
}
fn client_tty(ft: &Tree<'_>) -> Value {
    facts(ft).map_or(NO_TEXT, |f| text(f.tty_name))
}
fn client_uid(ft: &Tree<'_>) -> Value {
    client(ft)
        .and_then(|c| seams::client_uid(ft.core, c.id))
        .map_or(NO_NUMBER, number)
}
fn client_user(ft: &Tree<'_>) -> Value {
    Value::Text(client(ft).and_then(|c| seams::client_user(ft.core, c.id)))
}
fn client_utf8(ft: &Tree<'_>) -> Value {
    facts(ft).map_or(NO_FLAG, |f| flag(f.utf8))
}
fn client_width(ft: &Tree<'_>) -> Value {
    facts(ft).map_or(NO_NUMBER, |f| number(f.sx))
}
fn client_written(ft: &Tree<'_>) -> Value {
    ft.c.filter(|c| ft.core.clients.contains_key(c))
        .map_or(NO_NUMBER, |c| number(seams::client_written(ft.core, c)))
}
fn config_files(ft: &Tree<'_>) -> Value {
    text(seams::config_files(ft.core))
}
fn cursor_blinking(ft: &Tree<'_>) -> Value {
    shown_mode(ft, MODE_CURSOR_BLINKING)
}
fn cursor_character(ft: &Tree<'_>) -> Value {
    ft.wp.map_or(NO_TEXT, |wp| {
        Value::Text(screen_facts(ft.core, wp, false).cursor_character)
    })
}
fn cursor_colour(ft: &Tree<'_>) -> Value {
    ft.wp.map_or(NO_TEXT, |wp| {
        let f = screen_facts(ft.core, wp, true);
        let c = if f.ccolour != -1 {
            f.ccolour
        } else {
            f.default_ccolour
        };
        text(crate::screen::colour::tostring(c))
    })
}
fn cursor_flag(ft: &Tree<'_>) -> Value {
    base_mode(ft, MODE_CURSOR)
}
fn cursor_shape(ft: &Tree<'_>) -> Value {
    ft.wp.map_or(NO_TEXT, |wp| {
        text(match screen_facts(ft.core, wp, true).cstyle {
            1 => "block",
            2 => "underline",
            3 => "bar",
            _ => "default",
        })
    })
}
fn cursor_very_visible(ft: &Tree<'_>) -> Value {
    shown_mode(ft, MODE_CURSOR_VERY_VISIBLE)
}
fn cursor_x(ft: &Tree<'_>) -> Value {
    pane(ft).map_or(NO_NUMBER, |p| number(p.base.cx))
}
fn cursor_y(ft: &Tree<'_>) -> Value {
    pane(ft).map_or(NO_NUMBER, |p| number(p.base.cy))
}
fn history_all_bytes(ft: &Tree<'_>) -> Value {
    ft.wp.map_or(NO_TEXT, |wp| {
        text(screen_facts(ft.core, wp, false).history_all_bytes)
    })
}
fn history_bytes(ft: &Tree<'_>) -> Value {
    ft.wp.map_or(NO_NUMBER, |wp| {
        number(screen_facts(ft.core, wp, false).history_bytes)
    })
}
fn history_limit(ft: &Tree<'_>) -> Value {
    pane(ft).map_or(NO_NUMBER, |p| number(p.base.grid.hlimit))
}
fn history_size(ft: &Tree<'_>) -> Value {
    pane(ft).map_or(NO_NUMBER, |p| number(p.base.grid.hsize))
}
fn host(_: &Tree<'_>) -> Value {
    text(seams::hostname().unwrap_or_default())
}
fn host_short(_: &Tree<'_>) -> Value {
    let h = seams::hostname().unwrap_or_default();
    text(h.split('.').next().unwrap_or("").to_string())
}
fn insert_flag(ft: &Tree<'_>) -> Value {
    base_mode(ft, MODE_INSERT)
}
fn keypad_cursor_flag(ft: &Tree<'_>) -> Value {
    base_mode(ft, MODE_KCURSOR)
}
fn keypad_flag(ft: &Tree<'_>) -> Value {
    base_mode(ft, MODE_KKEYPAD)
}
fn last_tab_index(ft: &Tree<'_>) -> Value {
    session(ft).map_or(NO_NUMBER, |s| {
        Value::Number(s.tabs.keys().next_back().map(|i| *i as i64))
    })
}
fn loop_last_flag(ft: &Tree<'_>) -> Value {
    flag(ft.flags & FORMAT_LAST != 0)
}
fn mouse_all_flag(ft: &Tree<'_>) -> Value {
    base_mode(ft, MODE_MOUSE_ALL)
}
fn mouse_any_flag(ft: &Tree<'_>) -> Value {
    base_mode(ft, ALL_MOUSE_MODES)
}
fn mouse_button_flag(ft: &Tree<'_>) -> Value {
    base_mode(ft, MODE_MOUSE_BUTTON)
}
/// The pane and cell a tree's mouse event is at.
fn mouse_cell(ft: &Tree<'_>) -> Option<(PaneId, Option<(u32, u32)>)> {
    if !ft.m.valid {
        return None;
    }
    mouse_pane_at(ft.core, &ft.m)
}
fn mouse_text(ft: &Tree<'_>, what: MouseText) -> Value {
    match mouse_cell(ft) {
        Some((wp, Some((x, y)))) => Value::Text(text_at(ft.core, wp, x, y, what)),
        _ => NO_TEXT,
    }
}
fn mouse_hyperlink(ft: &Tree<'_>) -> Value {
    mouse_text(ft, MouseText::Hyperlink)
}
fn mouse_line(ft: &Tree<'_>) -> Value {
    mouse_text(ft, MouseText::Line)
}
fn mouse_pane(ft: &Tree<'_>) -> Value {
    Value::Pane(mouse_cell(ft).map(|(wp, _)| wp))
}
fn mouse_sgr_flag(ft: &Tree<'_>) -> Value {
    base_mode(ft, MODE_MOUSE_SGR)
}
fn mouse_standard_flag(ft: &Tree<'_>) -> Value {
    base_mode(ft, MODE_MOUSE_STANDARD)
}
/// The row of the client's status lines a mouse event is on, if it is on one.
fn mouse_status_row(ft: &Tree<'_>) -> Option<u32> {
    if !ft.m.valid || !facts(ft)?.started {
        return None;
    }
    let m = &ft.m;
    if m.statusat == 0 && m.y < m.statuslines {
        Some(m.y)
    } else if m.statusat > 0 && m.y >= m.statusat as u32 {
        Some(m.y - m.statusat as u32)
    } else {
        None
    }
}
fn mouse_status_line(ft: &Tree<'_>) -> Value {
    Value::Number(mouse_status_row(ft).map(i64::from))
}
fn mouse_status_range(ft: &Tree<'_>) -> Value {
    match (mouse_status_row(ft), ft.c) {
        (Some(y), Some(c)) => Value::Text(status_range(ft.core, c, ft.m.x, y)),
        _ => NO_TEXT,
    }
}
fn mouse_utf8_flag(ft: &Tree<'_>) -> Value {
    base_mode(ft, MODE_MOUSE_UTF8)
}
fn mouse_word(ft: &Tree<'_>) -> Value {
    mouse_text(ft, MouseText::Word)
}
/// mouse_x and mouse_y: in the pane, else on a status line.
fn mouse_xy(ft: &Tree<'_>, y: bool) -> Value {
    if !ft.m.valid {
        return NO_NUMBER;
    }
    if let Some((_, Some((px, py)))) = mouse_cell(ft) {
        return number(if y { py } else { px });
    }
    if facts(ft).is_some_and(|f| f.started) {
        let m = &ft.m;
        if m.statusat == 0 && m.y < m.statuslines {
            return number(if y { m.y } else { m.x });
        }
        if m.statusat > 0 && m.y >= m.statusat as u32 {
            return number(if y { m.y - m.statusat as u32 } else { m.x });
        }
    }
    NO_NUMBER
}
fn mouse_x(ft: &Tree<'_>) -> Value {
    mouse_xy(ft, false)
}
fn mouse_y(ft: &Tree<'_>) -> Value {
    mouse_xy(ft, true)
}
fn next_session_id(ft: &Tree<'_>) -> Value {
    Value::Session(Some(SessionId(ft.core.next.session)))
}
fn origin_flag(ft: &Tree<'_>) -> Value {
    base_mode(ft, MODE_ORIGIN)
}
fn pane_active(ft: &Tree<'_>) -> Value {
    pane(ft).map_or(NO_FLAG, |p| {
        flag(ft.core.tabs.get(&p.tab).and_then(|t| t.active) == Some(p.id))
    })
}
fn pane_tab<'a>(ft: &Tree<'a>, p: &Pane) -> Option<&'a Tab> {
    ft.core.tabs.get(&p.tab)
}
fn pane_at_bottom(ft: &Tree<'_>) -> Value {
    let Some(p) = pane(ft) else { return NO_FLAG };
    let Some(w) = pane_tab(ft, p) else {
        return NO_FLAG;
    };
    let status = get_number(ft.core, Place::Tab(w.id), "pane-border-status");
    flag(if status == PANE_STATUS_BOTTOM {
        p.yoff + p.sy == w.sy.wrapping_sub(1)
    } else {
        p.yoff + p.sy == w.sy
    })
}
fn pane_at_left(ft: &Tree<'_>) -> Value {
    pane(ft).map_or(NO_FLAG, |p| flag(p.xoff == 0))
}
fn pane_at_right(ft: &Tree<'_>) -> Value {
    let Some(p) = pane(ft) else { return NO_FLAG };
    flag(pane_tab(ft, p).is_some_and(|w| p.xoff + p.sx == w.sx))
}
fn pane_at_top(ft: &Tree<'_>) -> Value {
    let Some(p) = pane(ft) else { return NO_FLAG };
    let Some(w) = pane_tab(ft, p) else {
        return NO_FLAG;
    };
    let status = get_number(ft.core, Place::Tab(w.id), "pane-border-status");
    flag(if status == PANE_STATUS_TOP {
        p.yoff == 1
    } else {
        p.yoff == 0
    })
}
fn pane_bg(ft: &Tree<'_>) -> Value {
    ft.wp
        .map_or(NO_TEXT, |wp| text(pane_default_colours(ft.core, wp).1))
}
fn pane_bottom(ft: &Tree<'_>) -> Value {
    pane(ft).map_or(NO_NUMBER, |p| number(p.yoff as i64 + p.sy as i64 - 1))
}
fn pane_closing(ft: &Tree<'_>) -> Value {
    pane(ft).map_or(NO_FLAG, |p| flag(p.flags & PANE_CLOSING != 0))
}
fn pane_current_command(ft: &Tree<'_>) -> Value {
    let Some(p) = pane(ft) else { return NO_TEXT };
    let Some(shell) = &p.shell else {
        return NO_TEXT;
    };
    let mut cmd = pane_command_now(ft.core, p.id).unwrap_or_default();
    if cmd.is_empty() {
        cmd = if p.words.is_empty() {
            String::new()
        } else {
            stringify_argv(&p.words)
        };
        if cmd.is_empty() {
            cmd = shell.clone();
        }
    }
    text(parse_window_name(&cmd))
}
fn pane_current_path(ft: &Tree<'_>) -> Value {
    let Some(p) = pane(ft) else { return NO_TEXT };
    if let Some(cwd) = pane_folder(ft.core, p.id) {
        return text(cwd);
    }
    // No process folder on Windows: the folder the pane reported with OSC 7,
    // file://HOST/D:/x read as D:/x.
    if cfg!(windows) && !p.base.path.as_deref().unwrap_or("").is_empty() {
        let path = p.base.path.as_deref().unwrap_or("");
        let rest = match path.strip_prefix("file://") {
            Some(r) => r.find('/').map_or(r, |i| &r[i + 1..]),
            None => path,
        };
        if !rest.is_empty() {
            return text(rest.to_string());
        }
    }
    NO_TEXT
}
fn pane_dead(ft: &Tree<'_>) -> Value {
    pane(ft).map_or(NO_FLAG, |p| {
        flag(!p.has_terminal() && p.flags & PANE_STATUSREADY != 0)
    })
}
fn pane_dead_signal(ft: &Tree<'_>) -> Value {
    let Some(p) = pane(ft) else { return NO_TEXT };
    match (p.flags & PANE_STATUSREADY != 0, &p.status) {
        (true, ordos_platform::process::ExitStatus::Signalled(sig)) => text(signal_name(*sig)),
        _ => NO_TEXT,
    }
}
fn pane_dead_status(ft: &Tree<'_>) -> Value {
    let Some(p) = pane(ft) else { return NO_NUMBER };
    match (p.flags & PANE_STATUSREADY != 0, &p.status) {
        (true, ordos_platform::process::ExitStatus::Exited(code)) => number(*code),
        _ => NO_NUMBER,
    }
}
fn pane_dead_time(ft: &Tree<'_>) -> Value {
    let Some(p) = pane(ft) else { return NO_TIME };
    if p.flags & PANE_STATUSDRAWN == 0 {
        return NO_TIME;
    }
    Value::Time(p.dead_time.map(super::time::seconds))
}
fn pane_fg(ft: &Tree<'_>) -> Value {
    ft.wp
        .map_or(NO_TEXT, |wp| text(pane_default_colours(ft.core, wp).0))
}
fn pane_format(ft: &Tree<'_>) -> Value {
    flag(ft.kind == TreeType::Pane)
}
fn pane_height(ft: &Tree<'_>) -> Value {
    pane(ft).map_or(NO_NUMBER, |p| number(p.sy))
}
fn pane_id(ft: &Tree<'_>) -> Value {
    Value::Pane(pane(ft).map(|p| p.id))
}
fn pane_in_mode(ft: &Tree<'_>) -> Value {
    pane(ft).map_or(NO_NUMBER, |p| number(p.modes.len()))
}
fn pane_index(ft: &Tree<'_>) -> Value {
    // window_pane_index: its place among its tab's panes, from pane-base-index.
    let Some(p) = pane(ft) else { return NO_NUMBER };
    let Some(w) = pane_tab(ft, p) else {
        return NO_NUMBER;
    };
    let Some(n) = w.panes.iter().position(|id| *id == p.id) else {
        return NO_NUMBER;
    };
    number(get_number(ft.core, Place::Tab(w.id), "pane-base-index") + n as i64)
}
fn pane_input_off(ft: &Tree<'_>) -> Value {
    pane(ft).map_or(NO_FLAG, |p| flag(p.flags & PANE_INPUTOFF != 0))
}
fn pane_key_mode(ft: &Tree<'_>) -> Value {
    pane(ft).map_or(NO_TEXT, |p| {
        text(match shown(p).mode & EXTENDED_KEY_MODES {
            MODE_KEYS_EXTENDED => "Ext 1",
            MODE_KEYS_EXTENDED_2 => "Ext 2",
            _ => "VT10x",
        })
    })
}
fn pane_last(ft: &Tree<'_>) -> Value {
    let Some(p) = pane(ft) else { return NO_FLAG };
    flag(pane_tab(ft, p).and_then(|w| w.last_panes.first()) == Some(&p.id))
}
fn pane_left(ft: &Tree<'_>) -> Value {
    pane(ft).map_or(NO_NUMBER, |p| number(p.xoff))
}
fn pane_marked(ft: &Tree<'_>) -> Value {
    let Some(p) = pane(ft) else { return NO_FLAG };
    flag(marked(ft.core).is_some_and(|(_, _, wp)| wp == p.id))
}
fn pane_marked_set(ft: &Tree<'_>) -> Value {
    pane(ft).map_or(NO_FLAG, |_| flag(marked(ft.core).is_some()))
}
fn pane_mode(ft: &Tree<'_>) -> Value {
    pane(ft)
        .and_then(|p| p.modes.first())
        .map_or(NO_TEXT, |m| text(m.name()))
}
fn pane_path(ft: &Tree<'_>) -> Value {
    pane(ft).map_or(NO_TEXT, |p| text(p.base.path.clone().unwrap_or_default()))
}
fn pane_pid(ft: &Tree<'_>) -> Value {
    // A pane with no process printed tmux's -1.
    pane(ft).map_or(NO_NUMBER, |p| number(p.pid.map_or(-1, i64::from)))
}
fn pane_pipe(ft: &Tree<'_>) -> Value {
    pane(ft).map_or(NO_FLAG, |p| flag(p.pipe.is_some()))
}
fn pane_right(ft: &Tree<'_>) -> Value {
    pane(ft).map_or(NO_NUMBER, |p| number(p.xoff as i64 + p.sx as i64 - 1))
}
fn pane_search_string(ft: &Tree<'_>) -> Value {
    pane(ft).map_or(NO_TEXT, |p| text(p.searchstr.clone().unwrap_or_default()))
}
fn pane_start_command(ft: &Tree<'_>) -> Value {
    pane(ft).map_or(NO_TEXT, |p| {
        text(if p.words.is_empty() {
            String::new()
        } else {
            stringify_argv(&p.words)
        })
    })
}
fn pane_start_path(ft: &Tree<'_>) -> Value {
    pane(ft).map_or(NO_TEXT, |p| text(p.cwd.clone().unwrap_or_default()))
}
fn pane_synchronized(ft: &Tree<'_>) -> Value {
    pane(ft).map_or(NO_FLAG, |p| {
        flag(get_number(ft.core, Place::Pane(p.id), "synchronize-panes") != 0)
    })
}
fn pane_tabs(ft: &Tree<'_>) -> Value {
    ft.wp.map_or(NO_TEXT, |wp| {
        list(
            screen_facts(ft.core, wp, false)
                .tabs
                .into_iter()
                .map(|t| t.to_string()),
        )
    })
}
fn pane_title(ft: &Tree<'_>) -> Value {
    pane(ft).map_or(NO_TEXT, |p| text(p.base.title.clone()))
}
fn pane_top(ft: &Tree<'_>) -> Value {
    pane(ft).map_or(NO_NUMBER, |p| number(p.yoff))
}
fn pane_tty(ft: &Tree<'_>) -> Value {
    pane(ft).map_or(NO_TEXT, |p| text(p.tty.clone()))
}
fn pane_unseen_changes(ft: &Tree<'_>) -> Value {
    pane(ft).map_or(NO_FLAG, |p| flag(p.flags & PANE_UNSEENCHANGES != 0))
}
fn pane_width(ft: &Tree<'_>) -> Value {
    pane(ft).map_or(NO_NUMBER, |p| number(p.sx))
}
fn pid(_: &Tree<'_>) -> Value {
    number(std::process::id())
}
fn scroll_region_lower(ft: &Tree<'_>) -> Value {
    pane(ft).map_or(NO_NUMBER, |p| number(p.base.rlower))
}
fn scroll_region_upper(ft: &Tree<'_>) -> Value {
    pane(ft).map_or(NO_NUMBER, |p| number(p.base.rupper))
}
fn server_restore(ft: &Tree<'_>) -> Value {
    text(seams::server_restore(ft.core))
}
fn server_sessions(ft: &Tree<'_>) -> Value {
    number(ft.core.sessions.len())
}
fn server_upgrade(ft: &Tree<'_>) -> Value {
    // The move registers it; the place is no object's.
    let value = ft
        .core
        .registry
        .formats
        .iter()
        .find(|(n, _)| *n == "server_upgrade")
        .and_then(|(_, cb)| cb(ft.core, &super::Context::default()));
    text(value.unwrap_or_default())
}
fn session_active(ft: &Tree<'_>) -> Value {
    match (ft.s, client(ft)) {
        (Some(s), Some(c)) => flag(c.session == Some(s)),
        _ => NO_FLAG,
    }
}
fn session_activity(ft: &Tree<'_>) -> Value {
    session(ft).map_or(NO_TIME, |s| {
        Value::Time(Some(super::time::seconds(s.activity)))
    })
}
/// session_activity_flag and session_silence_flag read the tree's winlink, and
/// session_bell_flag the session's first, once the session has any (as format.c does).
fn session_wl_flag(ft: &Tree<'_>, bit: u32, first: bool) -> Value {
    let Some(s) = session(ft) else { return NO_FLAG };
    let Some((_, first_wl)) = s.tabs.iter().next() else {
        return NO_FLAG;
    };
    let flags = if first {
        first_wl.flags
    } else {
        winlink(ft).map_or(0, |(_, _, wl)| wl.flags)
    };
    flag(flags & bit != 0)
}
fn session_activity_flag(ft: &Tree<'_>) -> Value {
    session_wl_flag(ft, WINLINK_ACTIVITY, false)
}
fn session_alert(ft: &Tree<'_>) -> Value {
    let Some(s) = session(ft) else { return NO_TEXT };
    let mut alerts = String::new();
    let mut alerted = 0;
    for wl in s.tabs.values() {
        if wl.flags & WINLINK_ALERTFLAGS == 0 {
            continue;
        }
        for (bit, c) in [
            (WINLINK_ACTIVITY, '#'),
            (WINLINK_BELL, '!'),
            (WINLINK_SILENCE, '~'),
        ] {
            if alerted & bit == 0 && wl.flags & bit != 0 {
                alerts.push(c);
                alerted |= bit;
            }
        }
    }
    text(alerts)
}
fn session_alerts(ft: &Tree<'_>) -> Value {
    let Some(s) = session(ft) else { return NO_TEXT };
    let mut alerts = String::new();
    for (idx, wl) in &s.tabs {
        if wl.flags & WINLINK_ALERTFLAGS == 0 {
            continue;
        }
        if !alerts.is_empty() {
            alerts.push(',');
        }
        alerts.push_str(&idx.to_string());
        if wl.flags & WINLINK_ACTIVITY != 0 {
            alerts.push('#');
        }
        if wl.flags & WINLINK_BELL != 0 {
            alerts.push('!');
        }
        if wl.flags & WINLINK_SILENCE != 0 {
            alerts.push('~');
        }
    }
    text(alerts)
}
fn session_attached(ft: &Tree<'_>) -> Value {
    session(ft).map_or(NO_NUMBER, |s| number(s.attached))
}
fn session_attached_list(ft: &Tree<'_>) -> Value {
    let Some(s) = ft.s.filter(|s| ft.core.sessions.contains_key(s)) else {
        return NO_TEXT;
    };
    list(
        ft.core
            .clients
            .values()
            .filter(|c| c.session == Some(s))
            .map(|c| c.name.clone()),
    )
}
fn session_bell_flag(ft: &Tree<'_>) -> Value {
    session_wl_flag(ft, WINLINK_BELL, true)
}
fn session_created(ft: &Tree<'_>) -> Value {
    session(ft).map_or(NO_TIME, |s| {
        Value::Time(Some(super::time::seconds(s.created)))
    })
}
fn session_format(ft: &Tree<'_>) -> Value {
    flag(ft.kind == TreeType::Session)
}
fn session_group(ft: &Tree<'_>) -> Value {
    ft.s.and_then(|s| group(ft, s))
        .map_or(NO_TEXT, |(name, _)| text(name.clone()))
}
/// How many clients are attached across a group (session_group_attached_count).
fn group_attached(ft: &Tree<'_>, members: &[SessionId]) -> u32 {
    members
        .iter()
        .filter_map(|s| ft.core.sessions.get(s))
        .map(|s| s.attached)
        .sum()
}
fn session_group_attached(ft: &Tree<'_>) -> Value {
    ft.s.and_then(|s| group(ft, s))
        .map_or(NO_NUMBER, |(_, m)| number(group_attached(ft, m)))
}
fn session_group_attached_list(ft: &Tree<'_>) -> Value {
    let Some((_, members)) = ft.s.and_then(|s| group(ft, s)) else {
        return NO_TEXT;
    };
    list(
        ft.core
            .clients
            .values()
            .filter(|c| c.session.is_some_and(|s| members.contains(&s)))
            .map(|c| c.name.clone()),
    )
}
fn session_group_list(ft: &Tree<'_>) -> Value {
    let Some((_, members)) = ft.s.and_then(|s| group(ft, s)) else {
        return NO_TEXT;
    };
    list(members.iter().map(|s| session_name(ft, *s)))
}
fn session_group_many_attached(ft: &Tree<'_>) -> Value {
    ft.s.and_then(|s| group(ft, s))
        .map_or(NO_FLAG, |(_, m)| flag(group_attached(ft, m) > 1))
}
fn session_group_size(ft: &Tree<'_>) -> Value {
    ft.s.and_then(|s| group(ft, s))
        .map_or(NO_NUMBER, |(_, m)| number(m.len()))
}
fn session_grouped(ft: &Tree<'_>) -> Value {
    ft.s.filter(|s| ft.core.sessions.contains_key(s))
        .map_or(NO_FLAG, |s| flag(group(ft, s).is_some()))
}
fn session_hidden(ft: &Tree<'_>) -> Value {
    session(ft).map_or(NO_FLAG, |s| flag(s.hidden()))
}
fn session_id(ft: &Tree<'_>) -> Value {
    Value::Session(session(ft).map(|s| s.id))
}
fn session_last_attached(ft: &Tree<'_>) -> Value {
    session(ft).map_or(NO_TIME, |s| {
        Value::Time(Some(super::time::seconds(s.last_attached)))
    })
}
fn session_many_attached(ft: &Tree<'_>) -> Value {
    session(ft).map_or(NO_FLAG, |s| flag(s.attached > 1))
}
fn session_marked(ft: &Tree<'_>) -> Value {
    let Some(s) = session(ft) else { return NO_FLAG };
    flag(marked(ft.core).is_some_and(|(ms, _, _)| ms == s.id))
}
fn session_name_field(ft: &Tree<'_>) -> Value {
    session(ft).map_or(NO_TEXT, |s| text(s.name.clone()))
}
fn session_path(ft: &Tree<'_>) -> Value {
    session(ft).map_or(NO_TEXT, |s| text(s.cwd.clone()))
}
fn session_silence_flag(ft: &Tree<'_>) -> Value {
    session_wl_flag(ft, WINLINK_SILENCE, false)
}
fn session_stack(ft: &Tree<'_>) -> Value {
    let Some(s) = session(ft) else { return NO_TEXT };
    let mut out = s.current.map(|i| i.to_string()).unwrap_or_default();
    for idx in &s.last {
        if !out.is_empty() {
            out.push(',');
        }
        out.push_str(&idx.to_string());
    }
    text(out)
}
fn session_tabs(ft: &Tree<'_>) -> Value {
    session(ft).map_or(NO_NUMBER, |s| number(s.tabs.len()))
}
fn sixel_support(_: &Tree<'_>) -> Value {
    // The world keeps sixel (the laptop mirror).
    flag(true)
}
fn socket_path(ft: &Tree<'_>) -> Value {
    text(seams::socket_path(ft.core))
}
fn start_time(ft: &Tree<'_>) -> Value {
    Value::Time(Some(super::time::seconds(ft.core.start_time)))
}
fn synchronized_output_flag(ft: &Tree<'_>) -> Value {
    base_mode(ft, MODE_SYNC)
}
fn tab_active(ft: &Tree<'_>) -> Value {
    winlink(ft).map_or(NO_FLAG, |(s, idx, _)| flag(s.current == Some(idx)))
}
/// The tab the tree's winlink shows (ft->wl->window).
fn wl_tab<'a>(ft: &Tree<'a>) -> Option<&'a Tab> {
    winlink(ft).and_then(|(_, _, wl)| ft.core.tabs.get(&wl.tab))
}
fn tab_active_clients(ft: &Tree<'_>) -> Value {
    let Some(w) = wl_tab(ft) else {
        return NO_NUMBER;
    };
    number(
        ft.core
            .clients
            .values()
            .filter(|c| client_tab(ft, c) == Some(w.id))
            .count(),
    )
}
fn tab_active_clients_list(ft: &Tree<'_>) -> Value {
    let Some(w) = wl_tab(ft) else { return NO_TEXT };
    list(
        ft.core
            .clients
            .values()
            .filter(|c| client_tab(ft, c) == Some(w.id))
            .map(|c| c.name.clone()),
    )
}
/// The winlinks showing the tree's winlink's tab, whose session shows it now.
fn active_winlinks<'a>(ft: &Tree<'a>, w: &'a Tab) -> impl Iterator<Item = SessionId> + 'a {
    let core = ft.core;
    w.winlinks
        .iter()
        .filter_map(move |(s, idx)| (core.sessions.get(s)?.current == Some(*idx)).then_some(*s))
}
fn tab_active_sessions(ft: &Tree<'_>) -> Value {
    wl_tab(ft).map_or(NO_NUMBER, |w| number(active_winlinks(ft, w).count()))
}
fn tab_active_sessions_list(ft: &Tree<'_>) -> Value {
    let Some(w) = wl_tab(ft) else { return NO_TEXT };
    list(active_winlinks(ft, w).map(|s| session_name(ft, s)))
}
fn tab_activity(ft: &Tree<'_>) -> Value {
    tab(ft).map_or(NO_TIME, |w| {
        Value::Time(Some(super::time::seconds(w.activity)))
    })
}
fn wl_flag(ft: &Tree<'_>, bit: u32) -> Value {
    winlink(ft).map_or(NO_FLAG, |(_, _, wl)| flag(wl.flags & bit != 0))
}
fn tab_activity_flag(ft: &Tree<'_>) -> Value {
    wl_flag(ft, WINLINK_ACTIVITY)
}
fn tab_bell_flag(ft: &Tree<'_>) -> Value {
    wl_flag(ft, WINLINK_BELL)
}
fn client_offset(ft: &Tree<'_>) -> Option<Option<(u32, u32)>> {
    ft.c.filter(|c| ft.core.clients.contains_key(c))
        .map(|c| tab_offset(ft.core, c))
}
fn tab_bigger(ft: &Tree<'_>) -> Value {
    client_offset(ft).map_or(NO_FLAG, |o| flag(o.is_some()))
}
fn tab_cell_height(ft: &Tree<'_>) -> Value {
    tab(ft).map_or(NO_NUMBER, |w| number(w.ypixel))
}
fn tab_cell_width(ft: &Tree<'_>) -> Value {
    tab(ft).map_or(NO_NUMBER, |w| number(w.xpixel))
}
fn tab_closing(ft: &Tree<'_>) -> Value {
    tab(ft).map_or(NO_FLAG, |w| flag(seams::tab_closing(ft.core, w.id)))
}
fn tab_end_flag(ft: &Tree<'_>) -> Value {
    winlink(ft).map_or(NO_FLAG, |(s, idx, _)| {
        flag(s.tabs.keys().next_back() == Some(&idx))
    })
}
fn tab_flags(ft: &Tree<'_>) -> Value {
    winlink(ft).map_or(NO_TEXT, |(s, idx, _)| {
        text(crate::objects::tab::printable_flags(
            ft.core, s.id, idx, true,
        ))
    })
}
fn tab_format(ft: &Tree<'_>) -> Value {
    flag(ft.kind == TreeType::Tab)
}
fn tab_height(ft: &Tree<'_>) -> Value {
    tab(ft).map_or(NO_NUMBER, |w| number(w.sy))
}
fn tab_id(ft: &Tree<'_>) -> Value {
    Value::Tab(tab(ft).map(|w| w.id))
}
fn tab_index(ft: &Tree<'_>) -> Value {
    winlink(ft).map_or(NO_NUMBER, |(_, idx, _)| number(idx))
}
fn tab_last_flag(ft: &Tree<'_>) -> Value {
    winlink(ft).map_or(NO_FLAG, |(s, idx, _)| flag(s.last.first() == Some(&idx)))
}
fn tab_layout(ft: &Tree<'_>) -> Value {
    tab(ft).map_or(NO_TEXT, |w| Value::Text(layout_dump(ft.core, w.id, true)))
}
fn tab_linked(ft: &Tree<'_>) -> Value {
    // Shown by more than one winlink, in any session.
    wl_tab(ft).map_or(NO_FLAG, |w| {
        let n: usize = ft
            .core
            .sessions
            .values()
            .map(|s| s.tabs.values().filter(|wl| wl.tab == w.id).count())
            .sum();
        flag(n > 1)
    })
}
fn tab_linked_sessions(ft: &Tree<'_>) -> Value {
    // Each group counted once, by its first session, and each session in no group.
    let Some(w) = wl_tab(ft) else {
        return NO_NUMBER;
    };
    let shows = |s: &SessionId| {
        ft.core
            .sessions
            .get(s)
            .is_some_and(|s| s.tabs.values().any(|wl| wl.tab == w.id))
    };
    let groups = &crate::objects::state(ft.core).groups;
    let mut n = groups
        .values()
        .filter(|m| m.first().is_some_and(shows))
        .count();
    n += ft
        .core
        .sessions
        .keys()
        .filter(|s| !groups.values().any(|m| m.contains(s)) && shows(s))
        .count();
    number(n)
}
fn tab_linked_sessions_list(ft: &Tree<'_>) -> Value {
    let Some(w) = wl_tab(ft) else { return NO_TEXT };
    list(w.winlinks.iter().map(|(s, _)| session_name(ft, *s)))
}
fn tab_marked_flag(ft: &Tree<'_>) -> Value {
    winlink(ft).map_or(NO_FLAG, |(s, idx, _)| {
        flag(marked(ft.core).is_some_and(|(ms, mi, _)| ms == s.id && mi == idx))
    })
}
fn tab_name(ft: &Tree<'_>) -> Value {
    tab(ft).map_or(NO_TEXT, |w| text(w.name.clone()))
}
fn tab_offset_x(ft: &Tree<'_>) -> Value {
    client_offset(ft).map_or(NO_NUMBER, |o| Value::Number(o.map(|o| o.0 as i64)))
}
fn tab_offset_y(ft: &Tree<'_>) -> Value {
    client_offset(ft).map_or(NO_NUMBER, |o| Value::Number(o.map(|o| o.1 as i64)))
}
fn tab_panes(ft: &Tree<'_>) -> Value {
    tab(ft).map_or(NO_NUMBER, |w| number(w.panes.len()))
}
fn tab_raw_flags(ft: &Tree<'_>) -> Value {
    winlink(ft).map_or(NO_TEXT, |(s, idx, _)| {
        text(crate::objects::tab::printable_flags(
            ft.core, s.id, idx, false,
        ))
    })
}
fn tab_silence_flag(ft: &Tree<'_>) -> Value {
    wl_flag(ft, WINLINK_SILENCE)
}
fn tab_stack_index(ft: &Tree<'_>) -> Value {
    let Some((s, idx, _)) = winlink(ft) else {
        return NO_NUMBER;
    };
    match s.last.iter().position(|i| *i == idx) {
        Some(n) => number(n + 1),
        None => number(0),
    }
}
fn tab_start_flag(ft: &Tree<'_>) -> Value {
    winlink(ft).map_or(NO_FLAG, |(s, idx, _)| {
        flag(s.tabs.keys().next() == Some(&idx))
    })
}
fn tab_visible_layout(ft: &Tree<'_>) -> Value {
    tab(ft).map_or(NO_TEXT, |w| Value::Text(layout_dump(ft.core, w.id, false)))
}
fn tab_width(ft: &Tree<'_>) -> Value {
    tab(ft).map_or(NO_NUMBER, |w| number(w.sx))
}
fn tab_zoomed_flag(ft: &Tree<'_>) -> Value {
    tab(ft).map_or(NO_FLAG, |w| flag(w.zoomed()))
}
fn tree_mode_format(_: &Tree<'_>) -> Value {
    text(concat!(
        "#{?pane_format,",
        "#{?pane_marked,#[reverse],}",
        "#{pane_current_command}#{?pane_active,*,}#{?pane_marked,M,}",
        "#{?#{&&:#{pane_title},#{!=:#{pane_title},#{host_short}}},: \"#{pane_title}\",}",
        ",window_format,",
        "#{?tab_marked_flag,#[reverse],}",
        "#{tab_name}#{tab_flags}",
        "#{?#{&&:#{==:#{tab_panes},1},#{&&:#{pane_title},#{!=:#{pane_title},#{host_short}}}},: \"#{pane_title}\",}",
        ",",
        "#{session_tabs} windows",
        "#{?session_grouped, ",
        "(group #{session_group}: ",
        "#{session_group_list}),",
        "}",
        "#{?session_attached, (attached),}",
        "}"
    ))
}
fn uid(_: &Tree<'_>) -> Value {
    seams::uid().map_or(NO_NUMBER, number)
}
fn user(_: &Tree<'_>) -> Value {
    Value::Text(seams::user())
}
fn version(_: &Tree<'_>) -> Value {
    text(seams::version())
}
fn world_file(_: &Tree<'_>) -> Value {
    // The file every role of the world runs as; on Windows with / for \, which survives a
    // command's double quotes.
    let path = ordos_platform::world_file().to_string_lossy().into_owned();
    text(if cfg!(windows) {
        path.replace('\\', "/")
    } else {
        path
    })
}
fn wrap_flag(ft: &Tree<'_>) -> Value {
    base_mode(ft, MODE_WRAP)
}

/// Every field, sorted by name as format-fields.h is.
pub static TABLE: &[(&str, Get)] = &[
    ("active_tab_index", active_tab_index),
    ("alternate_on", alternate_on),
    ("alternate_saved_x", alternate_saved_x),
    ("alternate_saved_y", alternate_saved_y),
    ("at_protocol_version", at_protocol_version),
    ("buffer_created", buffer_created),
    ("buffer_full", buffer_full),
    ("buffer_mode_format", buffer_mode_format),
    ("buffer_name", buffer_name),
    ("buffer_sample", buffer_sample),
    ("buffer_size", buffer_size),
    ("client_activity", client_activity),
    ("client_cell_height", client_cell_height),
    ("client_cell_width", client_cell_width),
    ("client_control_mode", client_control_mode),
    ("client_created", client_created),
    ("client_discarded", client_discarded),
    ("client_flags", client_flags),
    ("client_height", client_height),
    ("client_key_table", client_key_table),
    ("client_last_session", client_last_session),
    ("client_mode_format", client_mode_format),
    ("client_name", client_name),
    ("client_pid", client_pid),
    ("client_prefix", client_prefix),
    ("client_readonly", client_readonly),
    ("client_session", client_session),
    ("client_termfeatures", client_termfeatures),
    ("client_termname", client_termname),
    ("client_termtype", client_termtype),
    ("client_theme", client_theme),
    ("client_tty", client_tty),
    ("client_uid", client_uid),
    ("client_user", client_user),
    ("client_utf8", client_utf8),
    ("client_width", client_width),
    ("client_written", client_written),
    ("config_files", config_files),
    ("cursor_blinking", cursor_blinking),
    ("cursor_character", cursor_character),
    ("cursor_colour", cursor_colour),
    ("cursor_flag", cursor_flag),
    ("cursor_shape", cursor_shape),
    ("cursor_very_visible", cursor_very_visible),
    ("cursor_x", cursor_x),
    ("cursor_y", cursor_y),
    ("history_all_bytes", history_all_bytes),
    ("history_bytes", history_bytes),
    ("history_limit", history_limit),
    ("history_size", history_size),
    ("host", host),
    ("host_short", host_short),
    ("insert_flag", insert_flag),
    ("keypad_cursor_flag", keypad_cursor_flag),
    ("keypad_flag", keypad_flag),
    ("last_tab_index", last_tab_index),
    ("loop_last_flag", loop_last_flag),
    ("mouse_all_flag", mouse_all_flag),
    ("mouse_any_flag", mouse_any_flag),
    ("mouse_button_flag", mouse_button_flag),
    ("mouse_hyperlink", mouse_hyperlink),
    ("mouse_line", mouse_line),
    ("mouse_pane", mouse_pane),
    ("mouse_sgr_flag", mouse_sgr_flag),
    ("mouse_standard_flag", mouse_standard_flag),
    ("mouse_status_line", mouse_status_line),
    ("mouse_status_range", mouse_status_range),
    ("mouse_utf8_flag", mouse_utf8_flag),
    ("mouse_word", mouse_word),
    ("mouse_x", mouse_x),
    ("mouse_y", mouse_y),
    ("next_session_id", next_session_id),
    ("origin_flag", origin_flag),
    ("pane_active", pane_active),
    ("pane_at_bottom", pane_at_bottom),
    ("pane_at_left", pane_at_left),
    ("pane_at_right", pane_at_right),
    ("pane_at_top", pane_at_top),
    ("pane_bg", pane_bg),
    ("pane_bottom", pane_bottom),
    ("pane_closing", pane_closing),
    ("pane_current_command", pane_current_command),
    ("pane_current_path", pane_current_path),
    ("pane_dead", pane_dead),
    ("pane_dead_signal", pane_dead_signal),
    ("pane_dead_status", pane_dead_status),
    ("pane_dead_time", pane_dead_time),
    ("pane_fg", pane_fg),
    ("pane_format", pane_format),
    ("pane_height", pane_height),
    ("pane_id", pane_id),
    ("pane_in_mode", pane_in_mode),
    ("pane_index", pane_index),
    ("pane_input_off", pane_input_off),
    ("pane_key_mode", pane_key_mode),
    ("pane_last", pane_last),
    ("pane_left", pane_left),
    ("pane_marked", pane_marked),
    ("pane_marked_set", pane_marked_set),
    ("pane_mode", pane_mode),
    ("pane_path", pane_path),
    ("pane_pid", pane_pid),
    ("pane_pipe", pane_pipe),
    ("pane_right", pane_right),
    ("pane_search_string", pane_search_string),
    ("pane_start_command", pane_start_command),
    ("pane_start_path", pane_start_path),
    ("pane_synchronized", pane_synchronized),
    ("pane_tabs", pane_tabs),
    ("pane_title", pane_title),
    ("pane_top", pane_top),
    ("pane_tty", pane_tty),
    ("pane_unseen_changes", pane_unseen_changes),
    ("pane_width", pane_width),
    ("pid", pid),
    ("scroll_region_lower", scroll_region_lower),
    ("scroll_region_upper", scroll_region_upper),
    ("server_restore", server_restore),
    ("server_sessions", server_sessions),
    ("server_upgrade", server_upgrade),
    ("session_active", session_active),
    ("session_activity", session_activity),
    ("session_activity_flag", session_activity_flag),
    ("session_alert", session_alert),
    ("session_alerts", session_alerts),
    ("session_attached", session_attached),
    ("session_attached_list", session_attached_list),
    ("session_bell_flag", session_bell_flag),
    ("session_created", session_created),
    ("session_format", session_format),
    ("session_group", session_group),
    ("session_group_attached", session_group_attached),
    ("session_group_attached_list", session_group_attached_list),
    ("session_group_list", session_group_list),
    ("session_group_many_attached", session_group_many_attached),
    ("session_group_size", session_group_size),
    ("session_grouped", session_grouped),
    ("session_hidden", session_hidden),
    ("session_id", session_id),
    ("session_last_attached", session_last_attached),
    ("session_many_attached", session_many_attached),
    ("session_marked", session_marked),
    ("session_name", session_name_field),
    ("session_path", session_path),
    ("session_silence_flag", session_silence_flag),
    ("session_stack", session_stack),
    ("session_tabs", session_tabs),
    ("sixel_support", sixel_support),
    ("socket_path", socket_path),
    ("start_time", start_time),
    ("synchronized_output_flag", synchronized_output_flag),
    ("tab_active", tab_active),
    ("tab_active_clients", tab_active_clients),
    ("tab_active_clients_list", tab_active_clients_list),
    ("tab_active_sessions", tab_active_sessions),
    ("tab_active_sessions_list", tab_active_sessions_list),
    ("tab_activity", tab_activity),
    ("tab_activity_flag", tab_activity_flag),
    ("tab_bell_flag", tab_bell_flag),
    ("tab_bigger", tab_bigger),
    ("tab_cell_height", tab_cell_height),
    ("tab_cell_width", tab_cell_width),
    ("tab_closing", tab_closing),
    ("tab_end_flag", tab_end_flag),
    ("tab_flags", tab_flags),
    ("tab_format", tab_format),
    ("tab_height", tab_height),
    ("tab_id", tab_id),
    ("tab_index", tab_index),
    ("tab_last_flag", tab_last_flag),
    ("tab_layout", tab_layout),
    ("tab_linked", tab_linked),
    ("tab_linked_sessions", tab_linked_sessions),
    ("tab_linked_sessions_list", tab_linked_sessions_list),
    ("tab_marked_flag", tab_marked_flag),
    ("tab_name", tab_name),
    ("tab_offset_x", tab_offset_x),
    ("tab_offset_y", tab_offset_y),
    ("tab_panes", tab_panes),
    ("tab_raw_flags", tab_raw_flags),
    ("tab_silence_flag", tab_silence_flag),
    ("tab_stack_index", tab_stack_index),
    ("tab_start_flag", tab_start_flag),
    ("tab_visible_layout", tab_visible_layout),
    ("tab_width", tab_width),
    ("tab_zoomed_flag", tab_zoomed_flag),
    ("tree_mode_format", tree_mode_format),
    ("uid", uid),
    ("user", user),
    ("version", version),
    ("world_file", world_file),
    ("wrap_flag", wrap_flag),
];

/// A field's function (format_table_get).
pub fn find(key: &str) -> Option<Get> {
    TABLE
        .binary_search_by(|(name, _)| name.cmp(&key))
        .ok()
        .map(|i| TABLE[i].1)
}
