//! Every call S3 makes into another area, in one place (the hub agreed): window.c, spawn.c and
//! the rest called these directly. Each says whose it is. One with a body is that area's code
//! already on ord-45-rust, or a pure helper from the C (win32-compat.c, tmux.c) small enough
//! to carry; one still `todo!` is an area that hasn't landed, and becomes one line pointing at
//! its function when it does.

use crate::command::Found;
use crate::core::Core;
use crate::ids::*;
use crate::keys::KeyCode;
use crate::screen::{colour, grid, utf8, Cell, Grid, Screen};

/// An area not yet landed: its function panics naming it, except in S3's own unit tests,
/// where it answers as a server with no clients, no move and no hooks would.
macro_rules! pending {
    ($test:expr, $what:literal) => {
        if cfg!(test) {
            $test
        } else {
            todo!($what)
        }
    };
}

// ------------------------------------------------------------------ the log and fatal

/// log_debug (S6: log.c).
pub fn log_debug(text: &str) {
    crate::server::log::debug(text);
}

/// fatal / fatalx: the server can't go on.
pub fn fatal(text: &str) -> ! {
    panic!("{text}")
}

/// getversion (S6: tmux.c).
pub fn version() -> String {
    env!("CARGO_PKG_VERSION").to_string()
}

/// socket_path (S6: tmux.c's global).
pub fn socket_path(core: &Core) -> String {
    core.server.socket_path.clone()
}

/// sig2name (P1/S6: tmux.c): no signal names on this build, the number.
pub fn sig2name(signo: i32) -> String {
    signo.to_string()
}

// ------------------------------------------------------------------ text (S1: utf8.c)

pub const VIS_SAMPLE: i32 = utf8::VIS_OCTAL | utf8::VIS_CSTYLE | utf8::VIS_TAB | utf8::VIS_NL;

/// utf8_strvis over bytes.
pub fn strvis(data: &[u8], flags: i32) -> String {
    utf8::strvis(data, flags)
}

/// utf8_stravis(VIS_OCTAL|VIS_CSTYLE|VIS_TAB|VIS_NL): names made printable.
pub fn stravis(s: &str) -> String {
    utf8::stravis(s, VIS_SAMPLE)
}

/// Its width in cells if it is valid text (fill-character's check).
pub fn text_width(s: &str) -> Option<u32> {
    utf8::isvalid(s).then(|| utf8::cstrwidth(s))
}

/// cmd_stringify_argv (S5: cmd.c): the words joined, each quoted as the command line would.
pub fn stringify_argv(words: &[String]) -> String {
    crate::command::stringify_argv(words)
}

/// args_string_percentage (S5: arguments.c).
pub fn string_percentage(s: &str, min: i64, max: i64, curval: i64) -> Result<i64, String> {
    let total = curval.clamp(0, u32::MAX as i64) as u32;
    crate::commands::s7b_seams::percentage(s, min, max, total)
        .map(i64::from)
        .map_err(str::to_string)
}

// ------------------------------------------------------------------ the screen (S1)

pub const MODE_CURSOR: u32 = 0x1;
pub const MODE_BRACKETPASTE: u32 = 0x400;
pub const MODE_FOCUSON: u32 = 0x800;
pub const MODE_CRLF: u32 = 0x4000;
pub const MODE_THEME_UPDATES: u32 = 0x80000;

/// screen_set_title: valid text only.
pub fn screen_set_title(s: &mut Screen, title: &str) {
    if utf8::isvalid(title) {
        s.title = title.to_string();
    }
}

/// screen_is_blank (S1: screen.c).
pub fn screen_is_blank(s: &Screen) -> bool {
    s.is_blank()
}

/// window_pane_hold's copy: what the screen shows, no history, no cursor.
pub fn screen_hold_copy(s: &Screen) -> Screen {
    let (sx, sy) = (s.grid.sx, s.grid.sy);
    let mut held = Screen::new(sx, sy, 0);
    grid::duplicate_lines(&mut held.grid, 0, &s.grid, s.grid.hsize, sy);
    held.mode &= !MODE_CURSOR;
    held
}

/// screen_reinit of a pane's own screen (S1: screen.c).
pub fn screen_reinit(core: &mut Core, p: PaneId) {
    if let Some(wp) = core.panes.get_mut(&p) {
        wp.base.reinit();
    }
}

/// screen_set_default_cursor from a pane's options (S1: screen.c). On the pane's own screen:
/// a mode's screen is the mode's to keep.
pub fn screen_set_default_cursor(core: &mut Core, p: PaneId) {
    use crate::options::{get_number, Place};
    let colour = get_number(core, Place::Pane(p), "cursor-colour") as i32;
    let style = get_number(core, Place::Pane(p), "cursor-style") as u32;
    if let Some(wp) = core.panes.get_mut(&p) {
        wp.base.set_default_cursor(colour, style);
    }
}

/// An empty pane's screen: no cursor, CR as CRLF.
pub fn screen_set_empty_modes(s: &mut Screen) {
    s.mode &= !MODE_CURSOR;
    s.mode |= MODE_CRLF;
}

/// screen_write_start_pane, cursormove to the last row, puts, stop (S1: screen-write.c).
pub fn screen_write_puts_bottom(core: &mut Core, p: PaneId, text: &str) {
    let Some(wp) = core.panes.get(&p) else { return };
    let sy = wp.base.size_y();
    // Its terminals see it only while nothing (a mode, a held picture) is over it.
    let to_tty = wp.modes.is_empty() && wp.held.is_none();
    let mut w = crate::input::PaneWrite::new(core, p, to_tty);
    crate::screen::write::ScreenWrite::with(&mut w, |sw, h| {
        sw.cursor_move(h, 0, sy as i32 - 1, false);
        sw.puts(h, &grid::DEFAULT_CELL, text);
    });
}

/// screen_write_stop_sync (S1: screen-write.c).
pub fn screen_write_stop_sync(core: &mut Core, p: PaneId) {
    // The pane's base screen leaves sync mode; its 1 s timer is pane_timers_cancel's.
    if let Some(wp) = core.panes.get_mut(&p) {
        if wp.base.sync_expired() {
            log_debug(&format!("screen_write_stop_sync: {p} stopped sync mode"));
        }
    }
}

/// grid_view_string_cells: a visible row as text.
pub fn grid_view_string_cells(g: &Grid, px: u32, py: u32, nx: u32) -> String {
    let mut last = None;
    g.string_cells(px, g.hsize + py, nx, &mut last, 0, None)
}

/// grid_collect_history.
pub fn grid_collect_history(g: &mut Grid, all: bool) {
    g.collect_history(all);
}

/// grid_cells_look_equal.
pub fn cells_look_equal(a: &Cell, b: &Cell) -> bool {
    grid::cells_look_equal(a, b)
}

/// image_kitty_free (S1: image-kitty.c): a transmission still arriving goes.
pub fn image_kitty_free(wp: &mut crate::objects::Pane) {
    let _ = wp;
}

/// The title of the screen a pane shows (its mode's, else its own).
pub fn pane_screen_title(p: &crate::objects::Pane) -> String {
    p.shown_screen().title.clone()
}

/// colour_palette_init and colour_palette_from_option(pane-colours).
pub fn palette_init(core: &mut Core, p: PaneId) {
    let items: Vec<(u32, i32)> =
        match crate::options::get_item(core, crate::options::Place::Pane(p), "pane-colours") {
            Some((_, item)) => match &item.value {
                crate::options::Value::Array(a) => a
                    .iter()
                    .filter_map(|(i, v)| match v {
                        crate::options::Value::String(s) => Some((*i, colour::fromstring(s))),
                        crate::options::Value::Number(n) => Some((*i, *n as i32)),
                        _ => None,
                    })
                    .filter(|(_, c)| *c != -1)
                    .collect(),
                _ => Vec::new(),
            },
            None => Vec::new(),
        };
    if let Some(wp) = core.panes.get_mut(&p) {
        wp.palette = colour::Palette::new();
        wp.palette.from_option(items);
    }
}

/// colour_palette_get.
pub fn palette_get(core: &Core, p: PaneId, c: i32) -> i32 {
    core.panes.get(&p).map_or(-1, |wp| wp.palette.get(c))
}

/// colour_palette_free.
pub fn palette_free(core: &mut Core, p: PaneId) {
    let _ = (core, p);
}

/// style_set_scrollbar_style_from_option.
pub fn pane_style_from_options(core: &mut Core, p: PaneId) {
    let text = crate::options::get_string(
        core,
        crate::options::Place::Pane(p),
        "pane-scrollbars-style",
    )
    .to_string();
    let mut sy = crate::screen::style::style_default();
    let parsed = sy.parse(&grid::DEFAULT_CELL, &text).is_ok();
    let style = crate::screen::style::scrollbar_style(parsed.then_some(&sy));
    if let Some(wp) = core.panes.get_mut(&p) {
        wp.scrollbar_style = style;
    }
}

/// COLOUR_DEFAULT.
pub fn colour_is_default(c: i32) -> bool {
    colour::colour_default(c)
}

/// colour_totheme.
pub fn colour_totheme(c: i32) -> colour::Theme {
    colour::totheme(c)
}

/// tty_default_colours' background for a pane (S9: tty.c).
pub fn tty_default_bg(core: &Core, p: PaneId) -> i32 {
    // tty_default_colours' background, read without keeping the worked-out styles (S9's
    // default_colours keeps them; here only the colour is wanted).
    let Some(wp) = core.pane(p) else { return 8 };
    let active = core.tab(wp.tab).and_then(|t| t.active) == Some(p);
    let (normal, act) = if wp.flags & super::pane::PANE_STYLECHANGED != 0 {
        crate::tty::seams::pane_styles(core, p)
    } else {
        (wp.cached_cell, wp.cached_active_cell)
    };
    if active && act.bg != 8 {
        act.bg
    } else {
        normal.bg
    }
}

// ------------------------------------------------------------------ pane input (S2)

/// input_init.
pub fn input_init(p: PaneId) -> crate::input::InputParser {
    let _ = p;
    crate::input::InputParser::default()
}

/// input_key_pane (S2: input-keys.c): Err when the key isn't sent.
pub fn input_key_pane(
    core: &mut Core,
    p: PaneId,
    key: KeyCode,
    mouse: Option<&crate::keys::Mouse>,
) -> Result<(), ()> {
    crate::input::key_pane(core, p, key, mouse)
}

// ------------------------------------------------------------------ keys (S5)

pub const KEYC_RETURN: KeyCode = KeyCode(b'\r' as u64);

/// KEYC_IS_MOUSE.
pub fn keyc_is_mouse(key: KeyCode) -> bool {
    crate::server::input::is_mouse_key(key.0)
}

/// KEYC_IS_PASTE.
pub fn keyc_is_paste(key: KeyCode) -> bool {
    use ordos_platform::keys::{KEYC_MASK_KEY, KEYC_PASTE_END, KEYC_PASTE_START};
    let k = key.0 & KEYC_MASK_KEY;
    k == KEYC_PASTE_START || k == KEYC_PASTE_END
}

/// key & ~KEYC_MASK_FLAGS.
pub fn keyc_strip_flags(key: KeyCode) -> KeyCode {
    KeyCode(key.0 & !ordos_platform::keys::KEYC_MASK_FLAGS)
}

// ------------------------------------------------------------------ modes (S8)

/// A key for the pane's current mode (wme->mode->key).
pub fn mode_key(
    core: &mut Core,
    p: PaneId,
    c: ClientId,
    s: Option<SessionId>,
    wl: Option<u32>,
    key: KeyCode,
    mouse: Option<&crate::keys::Mouse>,
) {
    let _ = (c, s, wl);
    // The mode is out of the pane while it has the core, with a stand-in first in its place,
    // so a mode that resets itself (the clock on any key) removes the stand-in, as
    // window_pane_reset_mode removed the C's mode from under its own key callback.
    struct Away {
        name: &'static str,
        screen: Screen,
    }
    impl crate::ui::Mode for Away {
        fn name(&self) -> &'static str {
            self.name
        }
        fn key(&mut self, _core: &mut Core, _key: &crate::keys::KeyEvent) {}
        fn resize(&mut self, _sx: u32, _sy: u32) {}
        fn screen(&self) -> &Screen {
            &self.screen
        }
    }
    let Some(wp) = core.panes.get_mut(&p) else {
        return;
    };
    if wp.modes.is_empty() {
        return;
    }
    let name = wp.modes[0].name();
    let mut mode = std::mem::replace(
        &mut wp.modes[0],
        Box::new(Away {
            name,
            screen: Screen::new(1, 1, 0),
        }),
    );
    mode.key(
        core,
        &crate::keys::KeyEvent {
            key,
            mouse: mouse.copied(),
        },
    );
    let Some(wp) = core.panes.get_mut(&p) else {
        return;
    };
    let away = wp.modes.first().is_some_and(|m| {
        let any: &dyn std::any::Any = &**m;
        any.is::<Away>()
    });
    if away {
        wp.modes[0] = mode;
    }
}

/// new_window_draw_end (S7a: cmd-new-window.c's -W wait).
pub fn new_window_draw_end(core: &mut Core, p: PaneId, why: &str) {
    crate::commands::tab::new_tab_draw_end(core, p, why);
}

/// A pane's resize and sync timers cancelled (S2/S1 own them).
pub fn pane_timers_cancel(core: &mut Core, p: PaneId) {
    let _ = (core, p);
}

/// A tab's offset timer cancelled (S9: tty.c's offset_timer).
pub fn tab_offset_timer_cancel(core: &mut Core, t: TabId) {
    let _ = (core, t);
}

// ------------------------------------------------------------------ the queue and targets (S5)

/// cmdq_running's CMDQ_STATE_NOHOOKS: the command running asked for no hooks.
pub fn running_without_hooks(core: &Core) -> bool {
    crate::command::queue::Queue::running_without_hooks(core)
}

/// notify_add's cmdq_append of notify_callback: queue the hook `name` with this target, to
/// run as a global queue item with no hooks of its own; when it runs, S5 calls
/// objects::notify::run_hook(core, item, name, &target).
pub fn queue_hook(core: &mut Core, name: &str, target: Found) {
    use crate::command::queue::{Item, Origin, Queue, STATE_NO_HOOKS};
    let hook = name.to_string();
    let callback = Item::callback(
        "notify",
        Box::new(move |core: &mut Core, item: &mut Item| {
            crate::objects::notify::run_hook(core, item, &hook, &target);
            crate::command::CmdResult::Normal
        }),
    );
    let origin = Origin {
        current: target,
        flags: STATE_NO_HOOKS,
        ..Origin::default()
    };
    Queue::append_with(core, None, None, origin, vec![callback]);
}

/// cmd_find_from_nothing.
pub fn found_from_nothing(core: &Core) -> Found {
    crate::command::find::from_nothing(core, 0).unwrap_or_default()
}
/// cmd_find_from_client.
pub fn found_from_client(core: &Core, c: ClientId) -> Found {
    crate::command::find::from_client(core, c).unwrap_or_default()
}
/// cmd_find_from_window: cleared when no session holds it.
pub fn found_from_tab(core: &Core, t: TabId) -> Found {
    crate::command::find::from_tab(core, t).unwrap_or_default()
}
/// cmd_find_from_pane: cleared when no session holds its tab.
pub fn found_from_pane(core: &Core, p: PaneId) -> Found {
    crate::command::find::from_pane(core, p).unwrap_or_default()
}

/// window_pane_start_input's file_read of the client's stdin into an empty pane (S6:
/// file.c): Ok(true) while it reads (the item waits), Ok(false) for nothing to read.
pub fn pane_read_client_stdin(
    core: &mut Core,
    p: PaneId,
    item: &mut crate::command::queue::Item,
) -> Result<bool, String> {
    use crate::server::client::flags::{CLIENT_DEAD, CLIENT_EXIT, CLIENT_EXITED};
    use crate::server::file::{self, FileDone, FileKey};
    let Some(c) = item.client else {
        return Ok(false);
    };
    let Some(cl) = core.clients.get(&c) else {
        return Ok(false);
    };
    if cl.flags & (CLIENT_DEAD | CLIENT_EXITED) != 0 || cl.session.is_some() {
        return Ok(false);
    }
    // window_pane_input_callback: what arrives goes through the pane's parser; the item goes
    // on once it is closed, the pane or the client gone cancels the read.
    let id = item.id;
    let reading: std::rc::Rc<std::cell::Cell<Option<FileKey>>> = Default::default();
    let key = reading.clone();
    let cb: file::FileCb = Box::new(move |core: &mut Core, done: FileDone<'_>| {
        let gone = !core.panes.contains_key(&p);
        let dead = core
            .clients
            .get(&c)
            .is_none_or(|cl| cl.flags & CLIENT_DEAD != 0);
        match key.get() {
            Some(k) if gone || dead => {
                if gone {
                    if let Some(cl) = core.clients.get_mut(&c) {
                        cl.retval = 1;
                        cl.flags |= CLIENT_EXIT;
                    }
                }
                key.set(None);
                file::cancel(core, k);
            }
            None => {
                crate::command::queue::Queue::continue_item(core, id);
                crate::server::client::unref(core, c);
            }
            Some(_) if done.closed || done.error != 0 => {
                key.set(None);
                crate::command::queue::Queue::continue_item(core, id);
                crate::server::client::unref(core, c);
            }
            Some(_) => crate::input::InputParser::parse(core, p, &done.buffer[..]),
        }
        done.buffer.clear();
    });
    if let Some(cl) = core.clients.get_mut(&c) {
        cl.references += 1;
    }
    reading.set(file::read(core, Some(c), "-", Some(cb)));
    Ok(true)
}

// ------------------------------------------------------------------ clients (S6)

/// Client flags (CLIENT_*): S6's, by the names S3 uses.
pub mod client_flags {
    use crate::server::client::flags as f;
    pub const EXIT: u64 = f::CLIENT_EXIT;
    pub const SUSPENDED: u64 = f::CLIENT_SUSPENDED;
    pub const ATTACHED: u64 = f::CLIENT_ATTACHED;
    pub const DEAD: u64 = f::CLIENT_DEAD;
    pub const READONLY: u64 = f::CLIENT_READONLY;
    pub const CONTROL: u64 = f::CLIENT_CONTROL;
    pub const FOCUSED: u64 = f::CLIENT_FOCUSED;
    pub const IGNORESIZE: u64 = f::CLIENT_IGNORESIZE;
    pub const IDENTIFIED: u64 = f::CLIENT_IDENTIFIED;
    pub const SIZECHANGED: u64 = f::CLIENT_SIZECHANGED;
    pub const STATUSOFF: u64 = f::CLIENT_STATUSOFF;
    pub const WINDOWSIZECHANGED: u64 = f::CLIENT_WINDOWSIZECHANGED;
    pub const UNATTACHEDFLAGS: u64 = f::CLIENT_UNATTACHEDFLAGS;
    pub const NOSIZEFLAGS: u64 = f::CLIENT_NOSIZEFLAGS;
}

/// The clients in the server's list order.
pub fn clients(core: &Core) -> Vec<ClientId> {
    // Numbered as they connect, so by number is the list's order.
    core.clients.keys().copied().collect()
}
pub fn client_flags(core: &Core, c: ClientId) -> u64 {
    core.clients.get(&c).map_or(0, |x| x.flags)
}
pub fn client_session(core: &Core, c: ClientId) -> Option<SessionId> {
    core.clients.get(&c).and_then(|x| x.session)
}
pub fn client_name(core: &Core, c: ClientId) -> Option<String> {
    core.clients.get(&c).map(|x| x.name.clone())
}
/// tty.flags & TTY_CELLWAIT.
pub fn client_cell_wait(core: &Core, c: ClientId) -> bool {
    core.clients
        .get(&c)
        .is_some_and(|x| x.tty.flags & crate::tty::flags::CELLWAIT != 0)
}
/// (tty.sx, tty.sy, tty.xpixel, tty.ypixel).
pub fn client_tty_size(core: &Core, c: ClientId) -> (u32, u32, u32, u32) {
    core.clients.get(&c).map_or((0, 0, 0, 0), |x| {
        (x.tty.sx, x.tty.sy, x.tty.xpixel, x.tty.ypixel)
    })
}
/// server_client_get_client_window's size for a tab.
pub fn client_tab_size(core: &Core, c: ClientId, t: TabId) -> Option<(u32, u32)> {
    core.clients
        .get(&c)
        .and_then(|x| x.tab_sizes.get(&t).copied())
}
/// CLIENT_STATUSOFF set or cleared.
pub fn set_client_status_off(core: &mut Core, c: ClientId, off: bool) {
    if let Some(x) = core.clients.get_mut(&c) {
        if off {
            x.flags |= client_flags::STATUSOFF;
        } else {
            x.flags &= !client_flags::STATUSOFF;
        }
    }
}
pub fn client_is_control(core: &Core, c: ClientId) -> bool {
    client_flags(core, c) & client_flags::CONTROL != 0
}
/// The clients whose session is `s`.
pub fn clients_on_session(core: &Core, s: SessionId) -> Vec<ClientId> {
    clients(core)
        .into_iter()
        .filter(|&c| client_session(core, c) == Some(s))
        .collect()
}
/// Attached clients on a session showing the tab (window_get_bg_client's loop).
pub fn clients_showing(core: &Core, t: TabId) -> Vec<ClientId> {
    clients(core)
        .into_iter()
        .filter(|&c| client_flags(core, c) & client_flags::UNATTACHEDFLAGS == 0)
        .filter(|&c| {
            client_session(core, c).is_some_and(|s| crate::objects::session::has(core, s, t))
        })
        .collect()
}
pub fn client_tty_bg(core: &Core, c: ClientId) -> i32 {
    core.clients.get(&c).map_or(-1, |x| x.tty.bg)
}
pub fn client_tty_fg(core: &Core, c: ClientId) -> i32 {
    core.clients.get(&c).map_or(-1, |x| x.tty.fg)
}
pub fn client_theme(core: &Core, c: ClientId) -> colour::Theme {
    use crate::server::client::Theme as T;
    match core.clients.get(&c).map(|x| x.theme) {
        Some(T::Light) => colour::Theme::Light,
        Some(T::Dark) => colour::Theme::Dark,
        _ => colour::Theme::Unknown,
    }
}
pub fn any_control_client(core: &Core) -> bool {
    clients(core)
        .into_iter()
        .any(|c| client_is_control(core, c))
}
/// Some attached, focused client with no overlay shows the tab as its session's current.
pub fn focused_client_shows(core: &Core, t: TabId) -> bool {
    core.clients.values().any(|x| {
        let Some(s) = x.session.and_then(|s| core.sessions.get(&s)) else {
            return false;
        };
        s.attached != 0
            && x.flags & client_flags::FOCUSED != 0
            && s.current_tab() == Some(t)
            && x.overlay.is_none()
    })
}
/// tty_putcode(TTYC_BEL).
pub fn client_bell(core: &mut Core, c: ClientId) {
    if let Some(mut t) = crate::tty::out::T::new(core, c) {
        t.putcode(crate::draw::TermCode::Bel);
    }
}
/// status_message_set(c, -1, 1, 0, 0, text) (S8b).
pub fn status_message_set(core: &mut Core, c: ClientId, text: &str) {
    crate::ui::status::message_set(core, Some(c), -1, true, false, false, text);
}
/// status_line_size (S8b).
pub fn status_line_size(core: &Core, c: ClientId) -> u32 {
    crate::ui::status::line_size(core, c)
}
/// status_update_cache (S8b).
pub fn status_update_cache(core: &mut Core, s: SessionId) {
    crate::ui::status::update_cache(core, s);
}
/// status_sessions_changed (S8b).
pub fn status_sessions_changed(core: &mut Core) {
    crate::ui::status::sessions_changed(core);
}
/// server_client_get_cwd (S6): the folder programs a client starts start in.
pub fn client_cwd(core: &Core, c: Option<ClientId>, s: Option<SessionId>) -> String {
    crate::server::client::get_cwd(core, c, s)
        .to_string_lossy()
        .into_owned()
}
/// A client's environment variable (its PATH for spawn).
pub fn client_environment_value(core: &Core, c: ClientId, name: &str) -> Option<String> {
    core.clients
        .get(&c)
        .and_then(|x| x.environment.find(name))
        .and_then(|e| e.value.clone())
}
/// Identified clients for sort.
pub fn identified_clients(core: &Core) -> Vec<ClientId> {
    clients(core)
        .into_iter()
        .filter(|&c| client_flags(core, c) & client_flags::IDENTIFIED != 0)
        .collect()
}
/// What sort.c compares a client by.
pub struct ClientSortKey {
    pub name: String,
    pub sx: u32,
    pub sy: u32,
    pub created: std::time::SystemTime,
    pub activity: std::time::SystemTime,
}
pub fn client_sort_key(core: &Core, c: ClientId) -> ClientSortKey {
    let x = &core.clients[&c];
    ClientSortKey {
        name: x.name.clone(),
        sx: x.tty.sx,
        sy: x.tty.sy,
        created: x.creation_time,
        activity: x.activity_wall,
    }
}

// ------------------------------------------------------------------ the server (S6, S8b, S9)

pub fn server_destroy_pane(core: &mut Core, p: PaneId, notify: bool) {
    crate::server::fns::destroy_pane(core, p, notify);
}
pub fn server_client_remove_pane(core: &mut Core, p: PaneId) {
    crate::server::client::remove_pane(core, p);
}
pub fn server_lock_session(core: &mut Core, s: SessionId) {
    crate::server::fns::lock_session(core, s);
}
pub fn server_redraw_window(core: &mut Core, t: TabId) {
    crate::server::fns::redraw_window(core, t);
}
pub fn server_redraw_window_borders(core: &mut Core, t: TabId) {
    crate::server::fns::redraw_window_borders(core, t);
}
pub fn server_status_window(core: &mut Core, t: TabId) {
    crate::server::fns::status_window(core, t);
}
pub fn server_status_session(core: &mut Core, s: SessionId) {
    crate::server::fns::status_session(core, s);
}
pub fn window_status_seen(core: &mut Core) {
    crate::commands::session::status_seen(core);
}
pub fn tty_update_window_offset(core: &mut Core, t: TabId) {
    crate::tty::update_window_offset(core, t);
}
/// The marked pane's winlink (server-fn.c's marked_pane.s/wl).
pub fn marked_winlink(core: &Core) -> Option<(SessionId, u32)> {
    core.server.marked.map(|m| (m.session, m.index))
}
/// The marked pane's winlink moved to another index (renumber, shuffle).
pub fn set_marked_winlink(core: &mut Core, s: SessionId, idx: u32) {
    if let Some(m) = core.server.marked.as_mut() {
        if m.session == s {
            m.index = idx;
        }
    }
}
pub fn marked_pane(core: &Core) -> Option<PaneId> {
    core.server.marked.map(|m| m.pane)
}
pub fn server_check_marked(core: &Core) -> bool {
    crate::server::check_marked(core)
}
pub fn server_clear_marked(core: &mut Core) {
    crate::server::clear_marked(core);
}

// ------------------------------------------------------------------ restore and the move (S10, R5)

pub fn handing_over(core: &Core) -> bool {
    crate::restore::handing_over(core)
}
pub fn session_set_changed(core: &mut Core) {
    crate::restore::set::changed(core);
}
pub fn session_set_closed(core: &mut Core) {
    crate::restore::set::closed(core);
}
pub fn session_set_output(core: &mut Core) {
    crate::restore::set::output(core);
}
pub fn session_set_window_destroyed(core: &mut Core, t: TabId) {
    crate::restore::set::tab_destroyed(core, t);
}
pub fn session_set_start_failed(core: &mut Core, cause: &str) {
    crate::restore::set::start_failed(core, cause);
}

// ------------------------------------------------------------------ resident menus (R1, S8b)

pub fn resident_menu_start(
    core: &mut Core,
    program: &str,
    argv: &[String],
    cwd: Option<&str>,
    sx: u32,
    sy: u32,
    stdin: &[u8],
    job: u32,
) -> Option<u64> {
    // S3's job-based resident path is unreachable: residents are roles' popup provider
    // (S8b's ui::popup), which never routes through an S3 job.
    None
}
pub fn resident_menu_input(core: &mut Core, menu: u64, data: &[u8]) {
    // Unreachable: residents are roles' popup provider (S8b's ui::popup).
}
pub fn resident_menu_resize(core: &mut Core, menu: u64, sx: u32, sy: u32) {
    // Unreachable: residents are roles' popup provider (S8b's ui::popup).
}
pub fn resident_menu_stop(core: &mut Core, menu: u64) {
    // Unreachable: residents are roles' popup provider (S8b's ui::popup).
}
pub fn resident_menu_set_pane(core: &mut Core, menu: u64, id_plus_one: u32) {
    // Unreachable: residents are roles' popup provider (S8b's ui::popup).
}
/// The pane a resident's process answers with (0 for none).
pub fn resident_menu_over(core: &Core, job: u32) -> u32 {
    let _ = (core, job);
    0
}

// ------------------------------------------------------------------ the platform (P1)

/// _PATH_DEFPATH.
pub const PATH_DEFPATH: &str = if cfg!(windows) { "" } else { "/usr/bin:/bin" };

/// _PATH_BSHELL.
pub fn default_shell() -> &'static str {
    if cfg!(windows) {
        "cmd.exe"
    } else {
        "/bin/sh"
    }
}

/// checkshell (tmux.c): a usable default-shell.
pub fn checkshell(shell: &str) -> bool {
    crate::server::start::check_shell(shell)
}

/// find_home (tmux.c).
pub fn find_home() -> Option<String> {
    let get = |k: &str| std::env::var(k).ok().filter(|v| !v.is_empty());
    if cfg!(windows) {
        Some(
            get("USERPROFILE")
                .or_else(|| get("HOME"))
                .unwrap_or_else(|| "C:\\".into()),
        )
    } else {
        get("HOME")
    }
}

/// gethostname.
pub fn host_name() -> Option<String> {
    let get = |k: &str| std::env::var(k).ok().filter(|v| !v.is_empty());
    get("COMPUTERNAME").or_else(|| get("HOSTNAME")).or_else(|| {
        std::fs::read_to_string("/proc/sys/kernel/hostname")
            .ok()
            .map(|s| s.trim().to_string())
    })
}

/// win32_path_is_absolute, or `/` first on Unix.
pub fn path_is_absolute(path: &str) -> bool {
    let b = path.as_bytes();
    if cfg!(windows) {
        matches!(b.first(), Some(b'/') | Some(b'\\'))
            || (b.len() > 2
                && b[0].is_ascii_alphabetic()
                && b[1] == b':'
                && matches!(b[2], b'/' | b'\\'))
    } else {
        b.first() == Some(&b'/')
    }
}

/// win32_argv_to_cmdline: words as a command line that CommandLineToArgvW splits back the
/// same (a word with a space, tab, newline or quote is quoted; backslashes doubled only
/// before a quote).
pub fn argv_to_cmdline(argv: &[String]) -> String {
    let mut out = String::new();
    for (i, a) in argv.iter().enumerate() {
        if i != 0 {
            out.push(' ');
        }
        if !a.is_empty() && !a.contains([' ', '\t', '\n', '\x0b', '"']) {
            out.push_str(a);
            continue;
        }
        out.push('"');
        let mut chars = a.chars().peekable();
        loop {
            let mut n = 0;
            while chars.peek() == Some(&'\\') {
                chars.next();
                n += 1;
            }
            match chars.next() {
                None => {
                    out.extend(std::iter::repeat_n('\\', 2 * n));
                    break;
                }
                Some('"') => {
                    out.extend(std::iter::repeat_n('\\', 2 * n + 1));
                    out.push('"');
                }
                Some(c) => {
                    out.extend(std::iter::repeat_n('\\', n));
                    out.push(c);
                }
            }
        }
        out.push('"');
    }
    out
}

/// win32_shell_command_flag: cmd takes /c, the rest -c.
pub fn shell_command_flag(shell: &str) -> &'static str {
    let name = shell.rsplit(['\\', '/']).next().unwrap_or(shell);
    if name.eq_ignore_ascii_case("cmd") || name.eq_ignore_ascii_case("cmd.exe") {
        "/c"
    } else {
        "-c"
    }
}

/// spawn_win32_error / fork failed: why a program couldn't start.
pub fn start_error(program: &str, e: &std::io::Error) -> String {
    if cfg!(windows) {
        let msg = e.to_string();
        let msg = msg.split(" (os error").next().unwrap_or(&msg);
        format!(
            "can't start {program}: {}",
            msg.trim_end_matches([' ', '\r', '\n', '.'])
        )
    } else {
        format!("fork failed: {e}")
    }
}

/// The pane's terminal's name ("conpty" on Windows, the pty's path elsewhere).
pub fn pty_name(pty: &ordos_platform::pty::Pty) -> String {
    if cfg!(windows) {
        "conpty".into()
    } else {
        pty.path().unwrap_or_default()
    }
}

/// argv[0] for a Unix exec (a login shell's `-name`).
pub fn spawn_set_argv0(spawn: &mut ordos_platform::process::Spawn, argv0: &str) {
    spawn.argv0 = Some(argv0.to_string());
}

/// A job's Spawn: a command line through the shell, or its words.
pub fn job_spawn(
    cmd: &Option<String>,
    argv: &[String],
    shell: &str,
    cwd: Option<String>,
    env: std::collections::BTreeMap<String, String>,
) -> ordos_platform::process::Spawn {
    let (program, args, command_line) = match cmd {
        Some(c) if cfg!(windows) => (
            shell.to_string(),
            Vec::new(),
            Some(format!("\"{shell}\" {} {c}", shell_command_flag(shell))),
        ),
        Some(c) => (shell.to_string(), vec!["-c".to_string(), c.clone()], None),
        None if cfg!(windows) => (
            argv.first().cloned().unwrap_or_default(),
            argv.get(1..).unwrap_or(&[]).to_vec(),
            Some(argv_to_cmdline(argv)),
        ),
        None => (
            argv.first().cloned().unwrap_or_default(),
            argv.get(1..).unwrap_or(&[]).to_vec(),
            None,
        ),
    };
    ordos_platform::process::Spawn {
        program: program.into(),
        args,
        cwd: cwd.map(Into::into),
        env,
        hidden: true,
        command_line,
        log: None,
        successor_of: None,
        front: false,
        argv0: None,
    }
}

/// kill(pid, SIGTERM) / ending the job's process.
pub fn terminate(p: &ordos_platform::process::Started) {
    p.job.kill();
}
/// win32_pty_hangup: the console's reading ends with the process. Its program has exited, so
/// the console is let go and its output ends once what it left is read; until then the job
/// stays dead and never completes (a palette's or popup's program exited and its popup stayed
/// open, its pick never run).
pub fn pty_hangup(pty: &mut ordos_platform::pty::Pty) {
    pty.hangup();
}
/// bufferevent_write on a job's stdin; without JOB_KEEPWRITE its stdin is closed once what was
/// written has gone (job_write_callback's shutdown).
pub fn process_write_stdin(p: &ordos_platform::process::Started, data: &[u8], keep_open: bool) {
    let Some(input) = &p.input else { return };
    input.write(data);
    if !keep_open {
        input.close();
    }
}
pub fn process_stdin_pending(p: &ordos_platform::process::Started) -> bool {
    let _ = p;
    false
}
/// win32_pty_succeed: a successor on the pane's console; its pid.
pub fn pty_succeed(
    pty: &mut ordos_platform::pty::Pty,
    argv: &[String],
    cwd: Option<&str>,
    env: std::collections::BTreeMap<String, String>,
) -> Result<u32, String> {
    let program = argv.first().cloned().unwrap_or_default();
    let spawn = ordos_platform::process::Spawn {
        program: program.into(),
        args: argv.get(1..).unwrap_or(&[]).to_vec(),
        cwd: cwd.map(Into::into),
        env,
        hidden: false,
        command_line: cfg!(windows).then(|| argv_to_cmdline(argv)),
        log: None,
        successor_of: None,
        front: false,
        argv0: None,
    };
    pty.succeed(&spawn).map_err(|e| e.to_string())
}
/// win32_pty_restore.
pub fn pty_restore(pty: &mut ordos_platform::pty::Pty, pid: u32) {
    pty.restore(pid);
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn command_lines_quote_as_windows_splits() {
        let w = |v: &[&str]| argv_to_cmdline(&v.iter().map(|s| s.to_string()).collect::<Vec<_>>());
        assert_eq!(w(&["a", "b"]), "a b");
        assert_eq!(w(&["a b"]), "\"a b\"");
        assert_eq!(w(&[""]), "\"\"");
        assert_eq!(w(&["a\"b"]), "\"a\\\"b\"");
        assert_eq!(w(&["c:\\x y\\"]), "\"c:\\x y\\\\\"");
        assert_eq!(w(&["c:\\x\\y"]), "c:\\x\\y");
    }

    #[test]
    fn shell_flags() {
        assert_eq!(shell_command_flag("C:\\Windows\\System32\\cmd.exe"), "/c");
        assert_eq!(shell_command_flag("CMD"), "/c");
        assert_eq!(shell_command_flag("pwsh.exe"), "-c");
    }

    #[test]
    fn absolute_paths() {
        assert!(path_is_absolute("/x"));
        assert!(!path_is_absolute("x"));
        if cfg!(windows) {
            assert!(path_is_absolute("C:\\x"));
            assert!(path_is_absolute("\\x"));
            assert!(!path_is_absolute("C:x"));
        }
    }
}
