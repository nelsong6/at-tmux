//! Every call formats make into another area (as options/seams.rs is for options): what
//! format.c reached directly in window.c, names.c, sort.c, layout.c (S3), screen.c and grid.c
//! (S1), cmd.c and arguments.c (S5), server-client.c, server.c, tmux.c (S6), tty.c (S9),
//! status.c (S8b), window-copy.c (S8a), session-set.c (S10) and the OS (P1). One still `todo!`
//! is an area that hasn't landed on ord-45-rust yet.

use crate::ids::*;

/// A character's width as a pane counts it (S1: utf8_width).
pub fn char_width(c: char) -> u32 {
    crate::screen::utf8::codepoint_width(c as u32)
}

/// Is debug logging on (S6: log_get_level)?
pub fn log_enabled() -> bool {
    crate::server::log::enabled()
}

/// log_debug (S6).
pub fn log_debug(text: &str) {
    crate::server::log::debug(text);
}

/// A verbose format's lines go to the command's output (S5: cmdq_print, for message show
/// -v); until the item is reachable from a tree, to the log.
pub fn verbose(text: &str) {
    log_debug(text);
}

/// An environment variable a format names: the session's, else the global one (S3:
/// environ_find).
pub fn environment_value(
    core: &crate::Core,
    session: Option<SessionId>,
    key: &str,
) -> Option<String> {
    use crate::objects::environment::{get, Which};
    session
        .and_then(|s| get(core, Which::Session(s)))
        .and_then(|e| e.find(key))
        .or_else(|| get(core, Which::Global).and_then(|e| e.find(key)))
        .and_then(|e| e.value.clone())
}

/// The mouse event a command ran with, as a tree keeps it (format_create_add_item's copy):
/// its place and the client's status lines (none is -1, as tmux's statusat).
pub fn mouse_at(m: &crate::keys::Mouse) -> super::MouseAt {
    super::MouseAt {
        valid: m.valid,
        x: m.x,
        y: m.y,
        b: m.b,
        pane: m.pane,
        statusat: m.status_at.map_or(-1, |s| s as i32),
        statuslines: m.status_lines,
        event: *m,
    }
}

/// The session a client on a hidden session shows (S3: session_shown).
pub fn session_shown(core: &crate::Core, session: Option<SessionId>) -> Option<SessionId> {
    let s = session?;
    let sess = core.sessions.get(&s)?;
    if !sess.hidden() {
        return Some(s);
    }
    // The first visible session of its group.
    let groups = &crate::objects::state(core).groups;
    groups
        .values()
        .find(|members| members.contains(&s))
        .and_then(|members| {
            members
                .iter()
                .copied()
                .find(|m| core.sessions.get(m).is_some_and(|m| !m.hidden()))
        })
        .or(Some(s))
}

fn activity_key(t: std::time::SystemTime) -> std::time::SystemTime {
    t
}

/// Sessions sorted (S3: sort_get_sessions): by the sessions row's order, name or activity.
pub fn sorted_sessions(core: &crate::Core, sc: super::SortCriteria) -> Vec<SessionId> {
    let mut l: Vec<&crate::objects::Session> = core.sessions.values().collect();
    match sc.order {
        super::SortOrder::Name => l.sort_by(|a, b| a.name.cmp(&b.name)),
        super::SortOrder::Activity => {
            l.sort_by(|a, b| activity_key(b.activity).cmp(&activity_key(a.activity)))
        }
        super::SortOrder::Creation => l.sort_by_key(|s| s.created),
        super::SortOrder::Index | super::SortOrder::Order => l.sort_by_key(|s| s.order),
    }
    let mut ids: Vec<SessionId> = l.into_iter().map(|s| s.id).collect();
    if sc.reversed {
        ids.reverse();
    }
    ids
}

/// A session's winlinks sorted (S3: sort_get_winlinks_session): by index, tab name or
/// activity; their indexes.
pub fn sorted_winlinks(core: &crate::Core, s: SessionId, sc: super::SortCriteria) -> Vec<u32> {
    let Some(sess) = core.sessions.get(&s) else {
        return Vec::new();
    };
    let mut l: Vec<(u32, Option<&crate::objects::Tab>)> = sess
        .tabs
        .iter()
        .map(|(i, wl)| (*i, core.tabs.get(&wl.tab)))
        .collect();
    match sc.order {
        super::SortOrder::Name => l.sort_by(|a, b| {
            let an = a.1.map_or("", |t| t.name.as_str());
            let bn = b.1.map_or("", |t| t.name.as_str());
            an.cmp(bn)
        }),
        super::SortOrder::Activity => l.sort_by(|a, b| {
            let at = a.1.map(|t| t.activity);
            let bt = b.1.map(|t| t.activity);
            bt.cmp(&at)
        }),
        _ => {}
    }
    let mut ids: Vec<u32> = l.into_iter().map(|(i, _)| i).collect();
    if sc.reversed {
        ids.reverse();
    }
    ids
}

/// A tab's panes sorted by when they were made (S3: sort_get_panes_window).
pub fn sorted_panes(core: &crate::Core, w: TabId, sc: super::SortCriteria) -> Vec<PaneId> {
    let mut ids: Vec<PaneId> = core
        .tabs
        .get(&w)
        .map(|t| t.panes.clone())
        .unwrap_or_default();
    if sc.order == super::SortOrder::Creation {
        ids.sort();
    }
    if sc.reversed {
        ids.reverse();
    }
    ids
}

/// Clients sorted (S3: sort_get_clients): as they connected, by name, or by activity.
pub fn sorted_clients(core: &crate::Core, sc: super::SortCriteria) -> Vec<ClientId> {
    let mut l: Vec<&crate::server::client::Client> = core.clients.values().collect();
    if sc.order == super::SortOrder::Name {
        l.sort_by(|a, b| a.name.cmp(&b.name));
    }
    let mut ids: Vec<ClientId> = l.into_iter().map(|c| c.id).collect();
    if sc.reversed {
        ids.reverse();
    }
    ids
}

/// How many times text is found in a pane (S3: window_pane_search).
pub fn pane_search(core: &crate::Core, wp: PaneId, s: &str, regex: bool, ignore: bool) -> u32 {
    crate::objects::pane::search(core, wp, s, regex, ignore)
}

/// The machine's name (P1: gethostname).
pub fn hostname() -> Option<String> {
    Some(ordos_platform::system::hostname())
}

/// The local time zone at a time: its offset from UTC in seconds, whether it is daylight
/// time, and its name (P1: localtime_r's tm_gmtoff, tm_isdst, tm_zone).
pub fn local_offset(t: i64) -> (i64, bool, String) {
    (
        ordos_platform::system::utc_offset(t) as i64,
        false,
        String::new(),
    )
}

/// The user the server runs as, by number and name (P1: getuid, getpwuid).
pub fn uid() -> Option<u32> {
    Some(ordos_platform::system::uid())
}
pub fn user() -> Option<String> {
    ordos_platform::system::user_name(ordos_platform::system::uid())
}

/// A client's peer's user (P1/S6: proc_get_peer_uid, getpwuid).
pub fn client_uid(core: &crate::Core, c: ClientId) -> Option<u32> {
    crate::server::acl::peer_uid(core, c)
}
pub fn client_user(core: &crate::Core, c: ClientId) -> Option<String> {
    client_uid(core, c).and_then(ordos_platform::system::user_name)
}

/// A signal's name (compat sig2name).
pub fn signal_name(sig: i32) -> String {
    ordos_platform::signal::name(sig).to_string()
}

/// What a pane's program is called now (S3/P1: win32_pane_command_kept on Windows,
/// osdep_get_name elsewhere), or None.
pub fn pane_command_now(core: &crate::Core, wp: PaneId) -> Option<String> {
    core.pane(wp)
        .and_then(|p| p.pty.as_ref())
        .and_then(|t| t.current_command())
}

/// A command line's words as one string, quoted where needed (S5: cmd_stringify_argv).
pub fn stringify_argv(words: &[String]) -> String {
    crate::command::stringify_argv(words)
}

/// A program's name as a tab's automatic name shows it (S3: names.c parse_window_name).
pub fn parse_window_name(cmd: &str) -> String {
    crate::objects::names::parse_name(cmd)
}

/// The folder a pane's program is in (P1: osdep_get_cwd), or None.
pub fn pane_folder(core: &crate::Core, wp: PaneId) -> Option<String> {
    let pid = core.panes.get(&wp)?.pid?;
    ordos_platform::process_folder(pid).map(|p| p.to_string_lossy().into_owned())
}

/// A layout as text (S3: layout_dump).
pub fn layout_dump(core: &crate::Core, w: TabId, saved: bool) -> Option<String> {
    let tab = core.tab(w)?;
    let root = if saved {
        tab.layout.saved_root?
    } else {
        tab.layout.root?
    };
    crate::objects::layout_custom::dump(core, w, root)
}

/// A winlink's flags as the status line shows them (S3: window_printable_flags).
pub fn printable_flags(core: &crate::Core, s: SessionId, idx: u32, escape: bool) -> String {
    crate::objects::tab::printable_flags(core, s, idx, escape)
}

/// Is a tab closing (S3: window_closing)?
pub fn tab_closing(core: &crate::Core, w: TabId) -> bool {
    crate::objects::tab::closing(core, w)
}

/// The marked pane, if one is (S6: server_check_marked and marked_pane): its session,
/// winlink and pane.
pub fn marked(core: &crate::Core) -> Option<(SessionId, u32, PaneId)> {
    if !crate::server::check_marked(core) {
        return None;
    }
    core.server
        .marked
        .as_ref()
        .map(|m| (m.session, m.index, m.pane))
}

/// What the move registers as its state (the server_upgrade field), "" with none.
pub fn server_restore(core: &crate::Core) -> String {
    crate::restore::set::status(core)
}

/// The config files loaded, joined by commas (S6: cfg_files).
pub fn config_files(core: &crate::Core) -> String {
    core.server.cfg.files.join(",")
}

/// The server's socket and its version (S6: socket_path, getversion).
pub fn socket_path(core: &crate::Core) -> String {
    core.server.socket_path.clone()
}
pub fn version() -> String {
    crate::server::start::VERSION.to_string()
}

/// A pane's terminal's default colours as text (S9: tty_default_colours), foreground and
/// background.
pub fn pane_default_colours(core: &crate::Core, wp: PaneId) -> (String, String) {
    let gc = crate::tty::life::default_colours_now(core, wp);
    (
        crate::screen::colour::tostring(gc.fg),
        crate::screen::colour::tostring(gc.bg),
    )
}

/// What a screen keeps that formats show (S1: struct screen's mode, cstyle, ccolour,
/// default_ccolour, saved_cx and saved_cy, the tabs, and the grid's sizes).
pub struct ScreenFacts {
    pub mode: u32,
    pub cstyle: u32,
    pub ccolour: i32,
    pub default_ccolour: i32,
    pub saved_cx: u32,
    pub saved_cy: u32,
    pub tabs: Vec<u32>,
    pub cursor_character: Option<String>,
    pub history_bytes: u64,
    pub history_all_bytes: String,
}

/// A pane's screen's facts: its base screen's, or the screen shown (a mode's) for those
/// tmux read from wp->screen (S1).
pub fn screen_facts(core: &crate::Core, wp: PaneId, shown: bool) -> ScreenFacts {
    use crate::screen::grid::flag;
    let Some(p) = core.pane(wp) else {
        return ScreenFacts {
            mode: 0,
            cstyle: 0,
            ccolour: -1,
            default_ccolour: -1,
            saved_cx: 0,
            saved_cy: 0,
            tabs: Vec::new(),
            cursor_character: None,
            history_bytes: 0,
            history_all_bytes: String::new(),
        };
    };
    // wp->screen is the first mode's while the pane has one; wp->base otherwise.
    let s = match p.modes.first() {
        Some(m) if shown => m.screen(),
        _ => &p.base,
    };
    let gd = &s.grid;

    // format_cb_cursor_character: the cell under the cursor unless it is a wide one's padding.
    let gc = gd.get_cell(s.cx, gd.hsize + s.cy);
    let cursor_character = (gc.flags & flag::PADDING == 0)
        .then(|| String::from_utf8_lossy(gc.data.bytes()).into_owned());

    // format_cb_history_bytes and format_cb_history_all_bytes, with the C's struct sizes
    // (grid_line 40, grid_cell_entry 5, grid_extd_entry 23 bytes).
    const LINE: u64 = 40;
    const CELL: u64 = 5;
    const EXTD: u64 = 23;
    let lines = gd.hsize + gd.sy;
    let (mut cells, mut extended) = (0u64, 0u64);
    for i in 0..lines {
        if let Some(gl) = gd.peek_line(i) {
            cells += gl.celldata.len() as u64;
            extended += gl.extddata.len() as u64;
        }
    }
    let history_bytes = cells * CELL + extended * EXTD + lines as u64 * LINE;
    let history_all_bytes = format!(
        "{},{},{},{},{},{}",
        lines,
        lines as u64 * LINE,
        cells,
        cells * CELL,
        extended,
        extended * EXTD
    );

    ScreenFacts {
        mode: s.mode,
        cstyle: s.cstyle as u32,
        ccolour: s.ccolour,
        default_ccolour: s.default_ccolour,
        saved_cx: s.saved_cx,
        saved_cy: s.saved_cy,
        // format_cb_pane_tabs: the stops within the grid's width.
        tabs: (0..gd.sx)
            .filter(|&i| s.tabs.get(i as usize).copied().unwrap_or(false))
            .collect(),
        cursor_character,
        history_bytes,
        history_all_bytes,
    }
}

/// Screen mode bits (S1's MODE_*, tmux.h).
pub const MODE_CURSOR: u32 = 0x1;
pub const MODE_INSERT: u32 = 0x2;
pub const MODE_KCURSOR: u32 = 0x4;
pub const MODE_KKEYPAD: u32 = 0x8;
pub const MODE_WRAP: u32 = 0x10;
pub const MODE_MOUSE_STANDARD: u32 = 0x20;
pub const MODE_MOUSE_BUTTON: u32 = 0x40;
pub const MODE_CURSOR_BLINKING: u32 = 0x80;
pub const MODE_MOUSE_UTF8: u32 = 0x100;
pub const MODE_MOUSE_SGR: u32 = 0x200;
pub const MODE_ORIGIN: u32 = 0x2000;
pub const MODE_MOUSE_ALL: u32 = 0x1000;
pub const MODE_CURSOR_VERY_VISIBLE: u32 = 0x10000;
pub const MODE_KEYS_EXTENDED: u32 = 0x8000;
pub const MODE_KEYS_EXTENDED_2: u32 = 0x40000;
pub const MODE_SYNC: u32 = 0x100000;
pub const ALL_MOUSE_MODES: u32 = MODE_MOUSE_STANDARD | MODE_MOUSE_BUTTON | MODE_MOUSE_ALL;
pub const EXTENDED_KEY_MODES: u32 = MODE_KEYS_EXTENDED | MODE_KEYS_EXTENDED_2;

/// What a client's terminal and connection keep that formats show (S6's struct client, S9's
/// struct tty).
pub struct ClientFacts {
    pub started: bool,
    pub sx: u32,
    pub sy: u32,
    pub xpixel: u32,
    pub ypixel: u32,
    pub control: bool,
    pub readonly: bool,
    pub utf8: bool,
    pub discarded: u64,
    pub flags: String,
    pub term_name: String,
    pub tty_name: String,
    pub theme: crate::objects::pane::Theme,
    pub activity: i64,
    pub created: i64,
    /// The key table a client would be in with no key pressed (server_client_get_key_table).
    pub default_key_table: String,
}

pub fn client_facts(core: &crate::Core, c: ClientId) -> ClientFacts {
    use crate::objects::pane::Theme;
    use crate::server::client::{flags::*, Theme as T};
    let cl = &core.clients[&c];
    ClientFacts {
        started: cl.tty.flags & crate::tty::flags::STARTED != 0,
        sx: cl.tty.sx,
        sy: cl.tty.sy,
        xpixel: cl.tty.xpixel,
        ypixel: cl.tty.ypixel,
        control: cl.flags & CLIENT_CONTROL != 0,
        readonly: cl.flags & CLIENT_READONLY != 0,
        utf8: cl.flags & CLIENT_UTF8 != 0,
        discarded: cl.tty.discarded as u64,
        flags: crate::server::client::get_flags(core, c),
        term_name: cl.term_name.clone(),
        tty_name: cl.ttyname.clone(),
        theme: match cl.theme {
            T::Unknown => Theme::Unknown,
            T::Light => Theme::Light,
            T::Dark => Theme::Dark,
        },
        activity: super::time::seconds(cl.activity_wall),
        created: super::time::seconds(cl.creation_time),
        default_key_table: crate::server::client::default_key_table(core, c),
    }
}

/// How many bytes have been written to a client's terminal (S9: c->written).
pub fn client_written(core: &crate::Core, c: ClientId) -> u64 {
    core.clients.get(&c).map_or(0, |cl| cl.tty.written as u64)
}

/// A client's terminal type as it told it (S6: c->term_type), and its features as text
/// (S9: tty_get_features).
pub fn client_term_type(core: &crate::Core, c: ClientId) -> Option<String> {
    core.clients.get(&c).and_then(|cl| cl.tty.term_type.clone())
}
pub fn client_term_features(core: &crate::Core, c: ClientId) -> String {
    core.clients.get(&c).map_or_else(String::new, |cl| {
        crate::tty::features::names(cl.term_features)
    })
}

/// The tab's offset in a client smaller than it (S9: tty_window_offset's offset, when it
/// says the tab is bigger), or None.
pub fn tab_offset(core: &crate::Core, c: ClientId) -> Option<(u32, u32)> {
    let (bigger, ox, oy, _, _) = crate::tty::life::window_offset(core, c);
    bigger.then_some((ox, oy))
}

/// The pane a mouse event is over and the cell in it (S5: cmd_mouse_pane, cmd_mouse_at).
pub fn mouse_pane_at(
    core: &crate::Core,
    m: &super::MouseAt,
) -> Option<(PaneId, Option<(u32, u32)>)> {
    let (_, _, wp) = crate::command::mouse_pane(core, &m.event)?;
    Some((wp, crate::command::mouse_at(core, wp, &m.event, false)))
}

/// The word, line or link at a cell of a pane, in copy mode from its copy (S8a:
/// window_copy_get_word/line/hyperlink), else from its grid (format_grid_word/line/hyperlink
/// over S1's grid).
pub enum MouseText {
    Word,
    Line,
    Hyperlink,
}
pub fn text_at(core: &crate::Core, wp: PaneId, x: u32, y: u32, what: MouseText) -> Option<String> {
    let p = core.pane(wp)?;
    if !p.modes.is_empty() {
        // window_copy_get_word/line/hyperlink, in copy or view mode only.
        let cm = crate::ui::copy::of(core, wp)?;
        return match what {
            MouseText::Word => cm.word_at(core, x, y),
            MouseText::Line => cm.line_at(y),
            MouseText::Hyperlink => cm.hyperlink_at(core, x, y),
        };
    }
    let gd = &p.base.grid;
    let y = gd.hsize + y;
    match what {
        MouseText::Word => grid_word(core, gd, x, y),
        MouseText::Line => grid_line(gd, y),
        MouseText::Hyperlink => grid_hyperlink(gd, x, y, p.base.hyperlinks.as_ref()),
    }
}

/// format_is_word_separator.
fn is_word_separator(ws: &str, gc: &crate::screen::Cell) -> bool {
    use crate::screen::grid::flag;
    crate::screen::utf8::cstrhas(ws, &gc.data)
        || gc.flags & flag::TAB != 0
        || gc.data.bytes() == b" "
}

/// format_grid_word: the word at a cell (absolute row), by the global word-separators,
/// following wrapped lines either way.
pub fn grid_word(
    core: &crate::Core,
    gd: &crate::screen::grid::Grid,
    x: u32,
    y: u32,
) -> Option<String> {
    use crate::screen::grid::{flag, line_flag};
    let ws = crate::options::get_string(
        core,
        crate::options::Place::GlobalSession,
        "word-separators",
    )
    .to_string();
    let (mut x, mut y) = (x, y);
    let mut found = false;
    loop {
        let gc = gd.get_cell(x, y);
        if gc.flags & flag::PADDING == 0 && is_word_separator(&ws, &gc) {
            found = true;
            break;
        }
        if x == 0 {
            if y == 0 {
                break;
            }
            if gd
                .peek_line(y - 1)
                .is_none_or(|gl| gl.flags & line_flag::WRAPPED == 0)
            {
                break;
            }
            y -= 1;
            x = gd.line_length(y);
            if x == 0 {
                break;
            }
        }
        x -= 1;
    }
    let mut ud = Vec::new();
    loop {
        if found {
            let end = gd.line_length(y);
            if end == 0 || x == end - 1 {
                if y == gd.hsize + gd.sy - 1 {
                    break;
                }
                if gd
                    .peek_line(y)
                    .is_none_or(|gl| gl.flags & line_flag::WRAPPED == 0)
                {
                    break;
                }
                y += 1;
                x = 0;
            } else {
                x += 1;
            }
        }
        found = true;
        let gc = gd.get_cell(x, y);
        if gc.flags & flag::PADDING != 0 {
            continue;
        }
        if is_word_separator(&ws, &gc) {
            break;
        }
        ud.push(gc.data);
    }
    (!ud.is_empty()).then(|| crate::screen::utf8::tocstr(&ud))
}

/// format_grid_line: a line's text (absolute row), a tab as a tab.
pub fn grid_line(gd: &crate::screen::grid::Grid, y: u32) -> Option<String> {
    use crate::screen::grid::flag;
    let mut ud = Vec::new();
    for x in 0..gd.line_length(y) {
        let gc = gd.get_cell(x, y);
        if gc.flags & flag::PADDING != 0 {
            continue;
        }
        if gc.flags & flag::TAB != 0 {
            ud.push(crate::screen::utf8::Utf8Data::one(b'\t'));
        } else {
            ud.push(gc.data);
        }
    }
    (!ud.is_empty()).then(|| crate::screen::utf8::tocstr(&ud))
}

/// format_grid_hyperlink: the URI of the link at a cell (absolute row), the wide character's
/// own cell if it is padding, by the screen's hyperlinks.
pub fn grid_hyperlink(
    gd: &crate::screen::grid::Grid,
    x: u32,
    y: u32,
    hyperlinks: Option<&crate::screen::hyperlinks::Hyperlinks>,
) -> Option<String> {
    use crate::screen::grid::flag;
    let mut x = x;
    let gc = loop {
        let gc = gd.get_cell(x, y);
        if gc.flags & flag::PADDING == 0 {
            break gc;
        }
        if x == 0 {
            return None;
        }
        x -= 1;
    };
    if gc.link == 0 {
        return None;
    }
    hyperlinks?.get(gc.link).map(|h| h.uri)
}

/// The status line range at a cell of a client's status lines (S8b: status_get_range): its
/// kind as the field names it.
pub fn status_range(core: &crate::Core, c: ClientId, x: u32, y: u32) -> Option<String> {
    use crate::screen::style::StyleRangeType as T;
    let sr = crate::ui::status::get_range(core, c, x, y)?;
    match sr.kind {
        T::None => None,
        T::Left => Some("left".into()),
        T::Right => Some("right".into()),
        T::Pane => Some("pane".into()),
        T::Window => Some("window".into()),
        T::Session => Some("session".into()),
        T::User => Some(sr.string.clone()),
    }
}
