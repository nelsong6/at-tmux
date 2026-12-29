//! Every call S6 makes into another area, in one place (agreed with the integrator): each is
//! the C function it stands for. Where the other area's data is already in the core, the
//! call reads it here; the rest are todo!() naming their owner until assembly points each at
//! the real function.

use crate::command::queue::Item;
use crate::command::{CmdResult, Found, Request};
use crate::ids::*;
use crate::keys::bindings::Action;
use crate::options::{self, Place};
use crate::Core;
use ordos_platform::process::ExitStatus;

// Options (S4).

pub fn global_option_number(core: &Core, name: &str) -> i64 {
    options::get_number(core, Place::Server, name)
}
pub fn global_option_set_number(core: &mut Core, name: &str, value: i64) {
    options::set_number(core, Place::Server, name, value)
}
pub fn global_session_option_string(core: &Core, name: &str) -> String {
    options::get_string(core, Place::GlobalSession, name).to_string()
}
pub fn session_option_number(core: &Core, s: SessionId, name: &str) -> i64 {
    options::get_number(core, Place::Session(s), name)
}
pub fn session_option_string(core: &Core, s: SessionId, name: &str) -> String {
    options::get_string(core, Place::Session(s), name).to_string()
}
pub fn tab_option_number(core: &Core, w: TabId, name: &str) -> i64 {
    options::get_number(core, Place::Tab(w), name)
}
pub fn pane_option_number(core: &Core, wp: PaneId, name: &str) -> i64 {
    options::get_number(core, Place::Pane(wp), name)
}
pub fn pane_option_string(core: &Core, wp: PaneId, name: &str) -> String {
    options::get_string(core, Place::Pane(wp), name).to_string()
}
/// tab-size latest.
pub const WINDOW_SIZE_LATEST: i64 = crate::objects::tab::SIZE_LATEST;

// Objects (S3): reads of the object model.

pub fn session_current_tab(core: &Core, s: SessionId) -> Option<TabId> {
    core.session(s)?.current_tab()
}
pub fn tab_latest(core: &Core, w: TabId) -> Option<ClientId> {
    core.tab(w)?.latest
}
pub fn tab_set_latest(core: &mut Core, w: TabId, c: Option<ClientId>) {
    if let Some(t) = core.tabs.get_mut(&w) {
        t.latest = c;
    }
}
pub fn pane_tty(core: &Core, wp: PaneId) -> Option<String> {
    core.pane(wp).map(|p| p.tty.clone())
}
/// gettimeofday(&s->last_attached_time).
pub fn session_attached_now(core: &mut Core, s: SessionId) {
    if let Some(ss) = core.sessions.get_mut(&s) {
        ss.last_attached = std::time::SystemTime::now();
    }
}
/// s->curw->flags &= ~WINLINK_ALERTFLAGS.
pub fn session_current_clear_alerts(core: &mut Core, s: SessionId) {
    if let Some(ss) = core.sessions.get_mut(&s) {
        if let Some(i) = ss.current {
            if let Some(wl) = ss.winlink_mut(i) {
                wl.flags &= !crate::objects::session::WINLINK_ALERTFLAGS;
            }
        }
    }
}
pub fn session_is_linked(core: &Core, s: SessionId, w: TabId) -> bool {
    core.tab(w)
        .is_some_and(|t| t.winlinks.iter().any(|(o, _)| *o != s))
}

// Objects (S3): functions.

pub fn recalculate_sizes(core: &mut Core) {
    crate::objects::resize::recalculate_sizes(core)
}
pub fn recalculate_size(core: &mut Core, w: TabId, now: bool) {
    crate::objects::resize::recalculate_size(core, w, now)
}
pub fn resize_window(core: &mut Core, w: TabId, sx: u32, sy: u32, xpixel: u32, ypixel: u32) {
    // resize.c's resize_window: the layout first, then the tab no smaller than it (the
    // tab's own window_resize alone left every pane its old size).
    crate::objects::resize::resize_window(core, w, sx, sy, xpixel as i32, ypixel as i32)
}
pub fn window_update_focus(core: &mut Core, w: TabId) {
    crate::objects::tab::update_focus(core, w)
}
pub fn window_set_active_pane(core: &mut Core, w: TabId, wp: PaneId, notify: bool) {
    crate::objects::tab::set_active_pane(core, w, wp, notify);
}
pub fn window_get_active_at(core: &Core, w: TabId, x: u32, y: u32) -> Option<PaneId> {
    crate::objects::tab::get_active_at(core, w, x, y)
}
pub fn window_unzoom(core: &mut Core, w: TabId, notify: bool) -> bool {
    crate::objects::tab::unzoom(core, w, notify)
}
pub fn window_remove_pane(core: &mut Core, w: TabId, wp: PaneId) {
    crate::objects::tab::remove_pane(core, w, wp)
}
pub fn window_add_ref(core: &mut Core, w: TabId) {
    crate::objects::tab::add_ref(core, w, "server")
}
pub fn window_remove_ref(core: &mut Core, w: TabId) {
    crate::objects::tab::remove_ref(core, w, "server")
}
pub fn window_pane_show_scrollbar(core: &Core, wp: PaneId, sb: i64) -> bool {
    crate::objects::pane::show_scrollbar(core, wp, sb)
}
pub fn window_pane_send_resize(core: &mut Core, wp: PaneId, sx: u32, sy: u32) {
    crate::objects::pane::send_resize(core, wp, sx, sy)
}
pub fn window_pane_send_theme_update(core: &mut Core, wp: PaneId) {
    crate::objects::pane::send_theme_update(core, Some(wp))
}
pub fn window_pane_asks_relaunch(core: &Core, wp: PaneId) -> bool {
    crate::objects::pane::asks_relaunch(core, wp)
}
pub fn window_pane_destroy_ready(core: &Core, wp: PaneId) -> bool {
    crate::objects::pane::destroy_ready(core, wp)
}
pub fn window_pane_release(core: &mut Core, wp: PaneId) {
    crate::objects::pane::release(core, wp)
}
pub fn window_pane_key(core: &mut Core, wp: PaneId, c: ClientId, key: u64, m: &crate::keys::Mouse) {
    // As forward_key: the client's session and its current winlink.
    let s = core.clients.get(&c).and_then(|cl| cl.session);
    let wl = s.and_then(|s| core.session(s)).and_then(|ss| ss.current);
    let _ = crate::objects::pane::key(core, wp, Some(c), s, wl, crate::keys::KeyCode(key), Some(m));
}
pub fn window_pane_paste(core: &mut Core, wp: PaneId, key: u64, data: &[u8]) {
    crate::objects::pane::paste(core, wp, crate::keys::KeyCode(key), data)
}
pub fn window_status_seen(core: &mut Core) {
    crate::commands::session::status_seen(core)
}
pub fn check_window_name(core: &mut Core, w: TabId) {
    crate::objects::names::check(core, w)
}
pub fn check_pane_buffer(core: &mut Core, wp: PaneId) {
    // Nothing to drain: a pane's output is parsed as the reactor delivers it, so there is no
    // buffer its readers share (a stated difference from the C's evbuffer).
    let _ = (core, wp);
}
pub fn layout_close_pane(core: &mut Core, wp: PaneId) {
    crate::objects::layout::close_pane(core, wp)
}
pub fn session_detach(core: &mut Core, s: SessionId, idx: u32) -> bool {
    crate::objects::session::detach(core, s, idx)
}
pub fn session_destroy(core: &mut Core, s: SessionId, notify: bool, from: &str) {
    crate::objects::session::destroy(core, s, notify, from)
}
pub fn session_attach(core: &mut Core, s: SessionId, w: TabId, idx: i32) -> Result<u32, String> {
    crate::objects::session::attach(core, s, w, idx)
}
pub fn session_select(core: &mut Core, s: SessionId, idx: u32) {
    crate::objects::session::select(core, s, idx);
}
pub fn session_renumber_windows(core: &mut Core, s: SessionId) {
    crate::objects::session::renumber_windows(core, s)
}
pub fn session_add_ref(core: &mut Core, s: SessionId) {}
pub fn session_remove_ref(core: &mut Core, s: SessionId) {}
pub fn session_previous_session(core: &Core, s: SessionId) -> Option<SessionId> {
    crate::objects::session::previous_session(
        core,
        s,
        &crate::objects::sort::Criteria::new(crate::objects::sort::Order::End, false),
    )
}
pub fn session_next_session(core: &Core, s: SessionId) -> Option<SessionId> {
    crate::objects::session::next_session(
        core,
        s,
        &crate::objects::sort::Criteria::new(crate::objects::sort::Order::End, false),
    )
}
pub fn session_update_activity(core: &mut Core, s: SessionId, at: Option<std::time::SystemTime>) {
    crate::objects::session::update_activity(core, s, at)
}
pub fn session_theme_changed(core: &mut Core, s: SessionId) {
    crate::objects::session::theme_changed(core, Some(s))
}
pub fn winlink_remove(core: &mut Core, s: SessionId, idx: u32) {
    crate::objects::winlink::remove(core, s, idx)
}
pub fn alerts_check_session(core: &mut Core, s: SessionId) {
    crate::objects::alerts::check_session(core, s)
}
pub fn notify_client(core: &mut Core, name: &str, c: ClientId) {
    crate::objects::notify::client(core, name, c)
}
pub fn notify_pane(core: &mut Core, name: &str, wp: PaneId) {
    crate::objects::notify::pane(core, name, wp)
}
pub fn notify_session_window(core: &mut Core, name: &str, s: SessionId, w: TabId) {
    crate::objects::notify::session_tab(core, name, s, w)
}
pub fn spawn_relaunch(core: &mut Core, s: SessionId, idx: u32, wp: PaneId) -> Result<(), String> {
    crate::objects::spawn::relaunch(core, None, s, idx, wp)
}
pub fn new_window_draw_end(core: &mut Core, wp: PaneId, why: &str) {
    crate::commands::tab::new_tab_draw_end(core, wp, why)
}
pub fn new_window_draw_check(core: &mut Core, wp: PaneId) {
    crate::commands::tab::new_tab_draw_check(core, wp)
}
pub fn new_window_draw_waiting(core: &Core, wp: PaneId) -> bool {
    crate::commands::tab::new_tab_draw_waiting(core, wp)
}
pub fn new_window_draw_client_lost(core: &mut Core, c: ClientId) {
    crate::commands::tab::new_tab_draw_client_lost(core, c)
}
pub fn pane_output(core: &mut Core, wp: PaneId, bytes: Option<Vec<u8>>) {
    crate::objects::pane::output(core, wp, bytes)
}
pub fn job_output(core: &mut Core, job: u32, bytes: Option<Vec<u8>>) {
    crate::objects::job::output(core, job, bytes)
}
pub fn job_check_died(core: &mut Core, pid: u32, status: ExitStatus) {
    crate::objects::job::died(core, pid, status);
}
pub fn job_still_running(core: &Core) -> bool {
    crate::objects::job::still_running(core)
}
pub fn job_kill_all(core: &mut Core) {
    crate::objects::job::kill_all(core)
}
pub fn format_tidy_jobs(core: &mut Core) {
    // Formats run no #() jobs (S4: formats only draw), so there are none to tidy.
    let _ = core;
}
pub fn format_lost_client(core: &mut Core, c: ClientId) {
    // No #() job is kept for a client (S4: formats only draw).
    let _ = (core, c);
}
pub fn format_single_pane(core: &mut Core, wp: PaneId, format: &str) -> String {
    crate::format::single(core, None, format, None, None, None, Some(wp))
}
pub fn format_client_expand_time(core: &mut Core, c: ClientId, template: &str) -> String {
    crate::format::Tree::with_defaults(core, None, Some(c), None, None, None).expand_time(template)
}

// Screens and input (S1, S2).

pub fn input_parse_pane(core: &mut Core, wp: PaneId) {
    // Already parsed: InputParser::parse runs on each delivery (objects::pane::output).
    let _ = (core, wp);
}
pub fn input_cancel_requests(core: &mut Core, c: ClientId) {
    crate::input::cancel_requests(core, c)
}
pub fn input_request_clipboard_reply(core: &mut Core, c: ClientId, data: &[u8]) {
    crate::input::pane_request_reply(
        core,
        c,
        &crate::input::RequestReply::Clipboard(data.to_vec()),
    )
}
pub fn draw_dead_message(core: &mut Core, wp: PaneId, text: &str, then: Option<&str>) {
    use crate::screen::write::{ScreenWrite, WriteTarget};
    // Row y, or the last row scrolled up one when y is past it.
    fn row(sw: &mut ScreenWrite, h: &mut dyn WriteTarget, y: u32, sy: u32) {
        if y < sy {
            sw.cursor_move(h, 0, y as i32, false);
        } else {
            sw.cursor_move(h, 0, sy as i32 - 1, false);
            sw.linefeed(h, true, 8);
        }
    }
    let Some(p) = core.pane(wp) else { return };
    let (sx, sy) = (p.base.size_x(), p.base.size_y());
    let hsize = p.base.grid.hsize;
    let lengths: Vec<u32> = (0..sy)
        .map(|y| p.base.grid.line_length(hsize + y))
        .collect();
    let y = super::fns::dead_line(&lengths);
    let to_tty = p.modes.is_empty() && p.held.is_none();
    let gc = crate::screen::grid::DEFAULT_CELL;
    let mut w = crate::input::PaneWrite::new(core, wp, to_tty);
    ScreenWrite::with(&mut w, |sw, h| {
        sw.scroll_region(h, 0, sy - 1);
        row(sw, h, y, sy);
        crate::format::draw::draw(sw, h, &gc, sx, text, None);
        if let Some(then) = then {
            row(sw, h, y + 1, sy);
            crate::format::draw::draw(sw, h, &gc, sx, then, None);
        }
    });
}
pub fn pane_cursor_off(core: &mut Core, wp: PaneId) {
    if let Some(p) = core.panes.get_mut(&wp) {
        p.base.mode &= !crate::screen::mode::CURSOR;
    }
}
pub fn pane_screen_mode(core: &Core, wp: PaneId) -> i32 {
    core.pane(wp).map_or(0, |p| match p.modes.first() {
        Some(m) => m.screen().mode as i32,
        None => p.shown_screen().mode as i32,
    })
}
pub fn pane_screen_cursor(core: &Core, wp: PaneId) -> (u32, u32) {
    core.pane(wp).map_or((0, 0), |p| {
        let s = match p.modes.first() {
            Some(m) => m.screen(),
            None => p.shown_screen(),
        };
        (s.cx, s.cy)
    })
}
pub fn pane_path(core: &Core, wp: PaneId) -> Option<String> {
    core.pane(wp).and_then(|p| p.base.path.clone())
}
pub fn screen_mode_to_string(mode: i32) -> String {
    crate::screen::mode_to_string(mode as u32)
}
pub fn utf8_sanitize(s: &str) -> String {
    crate::screen::utf8::sanitize(s)
}
pub const MODE_CURSOR: i32 = 0x1;
pub const MODE_BRACKETPASTE: i32 = 0x40;
pub const MODE_MOUSE_BUTTON: i32 = 0x80;
pub const MODE_MOUSE_ALL: i32 = 0x1000;
pub const ALL_MOUSE_MODES: i32 = 0x20 | MODE_MOUSE_BUTTON | MODE_MOUSE_ALL;

/// Where the cursor's mode comes from (reset_state).
pub enum CursorScreen {
    None,
    Overlay,
    Pane(PaneId),
    Prompt,
}

// Modes, status, menus (S8).

pub fn pane_mode_key_table(core: &Core, wp: PaneId) -> Option<String> {
    core.pane(wp)?
        .modes
        .first()?
        .key_table(core)
        .map(str::to_string)
}
pub fn mode_style_changed(core: &mut Core, wp: PaneId) {
    // The mode out of the pane while it has the core.
    let Some(p) = core.panes.get_mut(&wp) else {
        return;
    };
    if p.modes.is_empty() {
        return;
    }
    let mut m = p.modes.remove(0);
    m.style_changed(core);
    if let Some(p) = core.panes.get_mut(&wp) {
        p.modes.insert(0, m);
    }
}
pub fn mode_update(core: &mut Core, wp: PaneId) {
    // No mode of this build has an update (S8a: copy mode has none; the clock redraws on
    // its timer).
    let _ = (core, wp);
}
pub fn view_mode_enter(core: &mut Core, wp: PaneId) {
    let mode = crate::ui::copy::CopyMode::init_view(core, wp);
    crate::objects::pane::set_mode(core, wp, Box::new(mode));
}
pub fn view_mode_add(core: &mut Core, wp: PaneId, parse: bool, line: &str) {
    crate::ui::copy::add(core, wp, parse, line)
}
/// status_init: S8b keeps a client's status line in Client::parts, made when first used.
pub fn status_init(core: &mut Core, c: ClientId) {}
pub fn status_free(core: &mut Core, c: ClientId) {
    crate::ui::status::free(core, c)
}
pub fn status_timer_start(core: &mut Core, c: ClientId) {
    crate::ui::status::timer_start(core, c)
}
pub fn status_message_active(core: &Core, c: ClientId) -> bool {
    crate::ui::status::message_active(core, c)
}
pub fn status_message_ignore_keys(core: &Core, c: ClientId) -> bool {
    crate::ui::status::message_ignore_keys(core, c)
}
pub fn status_message_clear(core: &mut Core, c: ClientId) {
    crate::ui::status::message_clear(core, c)
}
pub fn status_prompt_active(core: &Core, c: ClientId) -> bool {
    crate::ui::prompt::active(core, c)
}
pub fn status_prompt_key(core: &mut Core, c: ClientId, key: u64) -> i32 {
    crate::ui::prompt::key(core, c, key)
}
pub fn status_prompt_clear(core: &mut Core, c: ClientId) {
    crate::ui::prompt::clear(core, c)
}
pub fn status_prompt_line_at(core: &Core, c: ClientId) -> u32 {
    crate::ui::status::prompt_line_at(core, c)
}
pub fn status_prompt_cursor(core: &Core, c: ClientId) -> u32 {
    crate::ui::prompt::cursor(core, c)
}
pub fn status_prompt_mode(core: &Core, c: ClientId) -> i32 {
    crate::ui::prompt::mode(core, c)
}
pub fn status_prompt_load_history(core: &mut Core) {
    crate::ui::prompt::load_history(core)
}
pub fn status_prompt_save_history(core: &mut Core) {
    crate::ui::prompt::save_history(core)
}
/// status_at_line and status_line_size: the row the status lines start at (-1 for none)
/// and how many.
pub fn status_at_line(core: &Core, c: ClientId) -> (i32, u32) {
    (
        crate::ui::status::at_line(core, c),
        crate::ui::status::line_size(core, c),
    )
}
/// A status line range (struct style_range's type and argument).
pub enum StatusRange {
    None,
    Left,
    Right,
    Pane(PaneId),
    /// A winlink's index.
    Tab(u32),
    Session(SessionId),
    User,
}
pub fn status_get_range(core: &Core, c: ClientId, x: u32, y: u32) -> Option<StatusRange> {
    crate::ui::status::get_range(core, c, x, y).map(|r| {
        use crate::screen::style::StyleRangeType as T;
        match r.kind {
            T::None => StatusRange::None,
            T::Left => StatusRange::Left,
            T::Right => StatusRange::Right,
            T::Pane => StatusRange::Pane(PaneId(r.argument)),
            T::Window => StatusRange::Tab(r.argument),
            T::Session => StatusRange::Session(SessionId(r.argument)),
            T::User => StatusRange::User,
        }
    })
}
pub fn screen_redraw_screen(core: &mut Core, c: ClientId) {
    crate::ui::redraw::screen(core, c)
}
pub fn screen_redraw_pane(core: &mut Core, c: ClientId, wp: PaneId, scrollbar_only: bool) {
    crate::ui::redraw::pane(core, c, wp, scrollbar_only)
}
pub fn menu_centred(
    core: &mut Core,
    c: ClientId,
    title: &str,
    lines: Vec<super::client::MenuLine>,
    choice: Box<dyn FnOnce(&mut Core, Option<u32>, u64)>,
) -> Result<(), ()> {
    crate::ui::menu::centred(
        core,
        c,
        title,
        lines.into_iter().map(|l| (l.name, l.key)).collect(),
        choice,
    )
}

// The client's terminal (S9).

pub fn tty_init(core: &mut Core, c: ClientId) -> Result<(), String> {
    crate::tty::life::init(core, c)
}
pub fn tty_open(core: &mut Core, c: ClientId) -> Result<(), String> {
    crate::tty::life::open(core, c)
}
pub fn tty_close(core: &mut Core, c: ClientId) {
    crate::tty::life::close(core, c)
}
pub fn tty_free(core: &mut Core, c: ClientId) {
    crate::tty::life::free(core, c)
}
pub fn tty_input(core: &mut Core, c: ClientId, bytes: &[u8]) {
    crate::tty::life::input(core, c, bytes)
}
pub fn tty_resize(core: &mut Core, c: ClientId) {
    crate::tty::life::resize(core, c)
}
pub fn tty_set_size(core: &mut Core, c: ClientId, sx: u32, sy: u32, xpixel: u32, ypixel: u32) {
    crate::tty::set_size(core, c, sx, sy, xpixel, ypixel);
}
pub fn tty_invalidate(core: &mut Core, c: ClientId) {
    crate::tty::invalidate(core, c)
}
pub fn tty_query_cell_size(core: &mut Core, c: ClientId) {
    crate::tty::life::query_cell_size(core, c)
}
pub fn tty_repeat_requests(core: &mut Core, c: ClientId, force: bool) {
    crate::tty::life::repeat_requests(core, c, force)
}
pub fn tty_send_requests(core: &mut Core, c: ClientId) {
    crate::tty::life::send_requests(core, c)
}
pub fn tty_start_tty(core: &mut Core, c: ClientId) {
    crate::tty::life::start_tty(core, c)
}
pub fn tty_stop_tty(core: &mut Core, c: ClientId) {
    crate::tty::life::stop_tty(core, c)
}
pub fn tty_lock_screen(core: &mut Core, c: ClientId) {
    crate::tty::life::lock_screen(core, c)
}
pub fn tty_update_client_offset(core: &mut Core, c: ClientId) {
    crate::tty::life::update_client_offset(core, c)
}
/// tty_window_offset: the window's offset and size in the client.
pub fn tty_window_offset(core: &Core, c: ClientId) -> (u32, u32, u32, u32) {
    let (_, ox, oy, sx, sy) = crate::tty::life::window_offset(core, c);
    (ox, oy, sx, sy)
}
pub fn tty_output_left(core: &Core, c: ClientId) -> usize {
    crate::tty::life::output_left(core, c)
}
pub fn tty_region_off(core: &mut Core, c: ClientId) {
    crate::tty::life::region_off(core, c)
}
pub fn tty_margin_off(core: &mut Core, c: ClientId) {
    crate::tty::life::margin_off(core, c)
}
pub fn tty_cursor(core: &mut Core, c: ClientId, x: u32, y: u32) {
    crate::tty::life::cursor(core, c, x, y)
}
/// The cursor's style and colour come from the screen the mode is (a pane's, its mode's
/// while it has one; the prompt's line). An overlay's screen is the overlay's own, out of
/// reach here, so its cursor keeps the style it has.
pub fn tty_update_mode(core: &mut Core, c: ClientId, mode: i32, screen: CursorScreen) {
    use crate::tty::cmd::{screen_cursor, Src};
    let cursor = match screen {
        CursorScreen::Pane(wp) => screen_cursor(core, Src::Pane(wp)),
        CursorScreen::Prompt => crate::ui::status::of(core, c)
            .active
            .as_ref()
            .map(crate::tty::out::ScreenCursor::of),
        CursorScreen::None | CursorScreen::Overlay => None,
    };
    if let Some(mut t) = crate::tty::out::T::new(core, c) {
        t.update_mode(mode, cursor.as_ref());
    }
}
pub fn tty_reset(core: &mut Core, c: ClientId) {
    crate::tty::life::reset(core, c)
}
pub fn tty_sync_end(core: &mut Core, c: ClientId) {
    crate::tty::life::sync_end(core, c)
}
/// TTY_BLOCK taken off for the reset, given back after.
pub fn tty_take_block(core: &mut Core, c: ClientId) -> bool {
    crate::tty::life::take_block(core, c)
}
pub fn tty_restore_block(core: &mut Core, c: ClientId, block: bool) {
    crate::tty::life::restore_block(core, c, block)
}
/// The redraw's terminal flags: frozen, no cursor (check_redraw); what to put back.
pub fn tty_begin_redraw(core: &mut Core, c: ClientId) -> u32 {
    crate::tty::life::begin_redraw(core, c)
}
pub fn tty_end_redraw(core: &mut Core, c: ClientId, saved: u32) {
    crate::tty::life::end_redraw(core, c, saved)
}
pub fn tty_set_path(core: &mut Core, c: ClientId, path: &str) {
    crate::tty::life::set_path(core, c, path)
}
pub fn tty_clipboard_answered(core: &mut Core, c: ClientId, data: &[u8]) {
    crate::tty::life::clipboard_answered(core, c, data)
}
/// The features -T and -2 name, as a client sends them (tty_add_features).
pub fn tty_features(names: &[String]) -> i32 {
    if names.is_empty() {
        return 0;
    }
    crate::tty::life::features_from_names(names)
}
pub fn window_backend_exit(core: &mut Core, c: ClientId) {
    use crate::draw::Leaving as D;
    use crate::server::client::Leaving as L;
    let leaving = match crate::server::client::leaving(core, c) {
        L::ServerEnded => D::ServerEnded,
        L::Replaced => D::Replaced,
        L::Detached(s) => D::Detached(s),
        L::SessionEnded(m) => D::SessionEnded(m),
    };
    crate::tty::backend_exit(core, c, leaving);
}

// Control mode is not ported: no client is ever a control client, so these do nothing.

pub fn control_start(core: &mut Core, c: ClientId) {}
pub fn control_stop(core: &mut Core, c: ClientId) {}
pub fn control_ready(core: &mut Core, c: ClientId) {}
pub fn control_discard(core: &mut Core, c: ClientId) {}
pub fn control_all_done(core: &Core, c: ClientId) -> bool {
    true
}
pub fn control_write(core: &mut Core, c: ClientId, text: &str) {}
pub fn control_reset_offsets(core: &mut Core, c: ClientId) {}
pub fn control_set_pause_age(core: &mut Core, c: ClientId, age: u32) {}
pub fn control_pause_age(core: &Core, c: ClientId) -> u32 {
    0
}

// Commands, queue, keys (S5).

pub fn queue_callback(
    core: &mut Core,
    c: Option<ClientId>,
    f: fn(&mut Core, &mut Item) -> CmdResult,
) -> u64 {
    use crate::command::queue::Queue;
    Queue::append(core, c, Item::callback(callback_name(f), Box::new(f)));
    core.queue.ids(c).last().copied().unwrap_or(0)
}
/// The name a callback is known by (waits_last finds the command client's done by it).
fn callback_name(f: fn(&mut Core, &mut Item) -> CmdResult) -> &'static str {
    let done: fn(&mut Core, &mut Item) -> CmdResult = super::dispatch::command_done;
    if f as usize == done as usize {
        // The name S5 looks for to tell a command that only waits (cmdq_waits_last).
        crate::commands::outside::COMMAND_DONE
    } else {
        "server"
    }
}
pub fn queue_request(core: &mut Core, c: Option<ClientId>, request: Request, low_trust: bool) {
    use crate::command::queue::{Origin, Queue, STATE_LOW_TRUST};
    let origin = Origin {
        flags: if low_trust { STATE_LOW_TRUST } else { 0 },
        ..Default::default()
    };
    Queue::append_with(core, c, c, origin, vec![Item::command(request)]);
}
pub fn queue_actions(
    core: &mut Core,
    c: Option<ClientId>,
    actions: Vec<Action>,
    event: Option<crate::keys::KeyEvent>,
) {
    use crate::command::queue::{Origin, Queue};
    Queue::run_actions(
        core,
        c,
        Origin {
            event,
            ..Default::default()
        },
        actions,
    );
}
pub fn queue_error(core: &mut Core, c: Option<ClientId>, text: &str) {
    crate::command::queue::Queue::append(core, c, Item::error_item(text));
}
pub fn queue_free(core: &mut Core, c: ClientId) {
    crate::command::queue::Queue::free(core, c)
}
pub fn queue_waits_last(
    core: &Core,
    item: &Item,
    done: fn(&mut Core, &mut Item) -> CmdResult,
) -> bool {
    crate::command::queue::Queue::waits_last(core, item.id, callback_name(done))
}
pub fn default_client_command(core: &Core) -> Vec<Request> {
    // Its requests in order; a handler is no request a client sends.
    fn requests(actions: &[Action], out: &mut Vec<Request>) {
        for a in actions {
            match a {
                Action::Request(r) => out.push(r.clone()),
                Action::Sequence(v) => requests(v, out),
                Action::Handler(_) => {}
            }
        }
    }
    let mut out = Vec::new();
    requests(
        options::get_commands(core, Place::Server, "default-client-command"),
        &mut out,
    );
    out
}
/// The entry a request runs, from its command name.
fn entry(core: &Core, r: &Request) -> Option<&'static crate::command::CommandEntry> {
    let name = crate::command::parse::request_command(r);
    let (noun, verb) = name.split_once(' ').unwrap_or((name, ""));
    core.registry.find(noun, verb)
}
pub fn request_read_only(core: &Core, r: &Request) -> bool {
    entry(core, r).is_some_and(|e| e.flags & crate::command::queue::READ_ONLY != 0)
}
/// CMD_STARTSERVER, known to the command role with no registry: session new, session
/// attach, start-server and key list.
pub fn request_starts_server(r: &Request) -> bool {
    matches!(
        r,
        Request::SessionNew(_)
            | Request::SessionAttach(_)
            | Request::StartServer(_)
            | Request::KeyList(_)
    )
}
pub fn request_spoken(r: &Request) -> String {
    crate::command::parse::request_command(r).to_string()
}
pub fn find_from_client(core: &Core, c: ClientId) -> Found {
    crate::command::find::from_client(core, c).unwrap_or_default()
}
pub fn find_from_mouse(core: &Core, m: &crate::keys::Mouse) -> Option<Found> {
    crate::command::find::from_mouse(core, m)
}
pub fn key_table_create(core: &mut Core, name: &str) {
    core.bindings.tables.entry(name.to_string()).or_default();
}
pub fn key_bindings_dispatch(
    core: &mut Core,
    table: &str,
    key: crate::keys::KeyCode,
    item: &mut Item,
    c: ClientId,
    found: &Found,
) {
    if let Some(b) = crate::keys::bindings::get(core, table, key).cloned() {
        crate::keys::bindings::dispatch(
            core,
            &b,
            Some(item),
            Some(c),
            item.event.clone(),
            Some(*found),
            false,
        );
    }
}
pub fn key_bindings_global(core: &mut Core, key: crate::keys::KeyCode) {
    crate::keys::bindings::global(core, key)
}
pub fn wait_for_flush(core: &mut Core) {
    crate::commands::channel::flush(core)
}
pub fn wait_for_cancel(core: &mut Core, c: ClientId) -> bool {
    crate::commands::channel::cancel_client(core, c) != 0
}

// Restore and the move (S10, R5), flight (R4), the platform (P1), the entry (E1).

pub fn session_set_stop(core: &mut Core) {
    crate::restore::set::stop(core)
}
pub fn session_set_hold(core: &mut Core, item: &Item, c: ClientId) -> Result<bool, String> {
    crate::restore::set::hold(core, item, c)
}
pub fn session_set_changed(core: &mut Core) {
    crate::restore::set::changed(core)
}
pub fn status_message_set_with(
    core: &mut Core,
    c: ClientId,
    delay: i32,
    ignore_styles: bool,
    ignore_keys: bool,
    no_freeze: bool,
    text: &str,
) {
    crate::ui::status::message_set(
        core,
        Some(c),
        delay as i64,
        ignore_styles,
        ignore_keys,
        no_freeze,
        text,
    )
}
pub fn find_best_client(core: &Core) -> Option<ClientId> {
    crate::command::find::best_client(core, None)
}
pub fn key_bindings_press(core: &mut Core, c: ClientId, key: crate::keys::KeyCode) {
    if let Some(b) = crate::keys::bindings::get(core, "root", key).cloned() {
        let event = crate::keys::KeyEvent::of_key(key);
        crate::keys::bindings::dispatch(core, &b, None, Some(c), Some(event), None, false);
    }
}
pub fn status_message_set(core: &mut Core, c: ClientId, text: &str) {
    crate::ui::status::message_set(core, Some(c), -1, false, false, false, text)
}
pub fn session_set_offer_soon(core: &mut Core) {
    crate::restore::set::offer_soon(core)
}
pub fn handover_restore_run(core: &mut Core) -> Result<ordos_platform::ipc::Listener, String> {
    if let Some(restore) = core.registry.restore {
        restore(core);
    }
    core.server
        .listener
        .take()
        .ok_or_else(|| "can't take the server over".to_string())
}
pub fn server_crashing(why: &str) {
    super::client_hooks::crashed(why);
}
pub fn client_server_lost() {
    super::client_hooks::lost_server(&super::log::socket());
}
pub fn raise_client_session(core: &mut Core, c: ClientId, s: SessionId, first: bool) {
    core.raise(crate::events::Event::ClientSession {
        client: c,
        session: s,
        first,
    })
}
pub fn raise_client_redrawn(core: &mut Core, c: ClientId) {
    core.raise(crate::events::Event::ClientRedrawn(c))
}
pub fn raise_drawn(core: &mut Core) {
    core.raise(crate::events::Event::Drawn)
}
/// A timer of another area's kind.
pub fn timer(core: &mut Core, kind: u8, n: u32) {
    crate::log_debug!("a timer of kind {kind} ({n}) has no owner here");
    let _ = core;
}
/// What the entry registers (every piece, then the world's built-ins), handed to sessions
/// before the server starts, since sessions can't name the entry (set_register).
static REGISTER: std::sync::OnceLock<fn(&mut Core)> = std::sync::OnceLock::new();

pub fn set_register(f: fn(&mut Core)) {
    let _ = REGISTER.set(f);
}
pub fn register_all(core: &mut Core) {
    if let Some(f) = REGISTER.get() {
        f(core);
    }
}
pub fn recreate_socket(core: &mut Core) {
    if core.server.listener.is_none() {
        return;
    }
    core.server.listener = None;
    let path = core.server.socket_path.clone();
    match ordos_platform::ipc::Listener::listen(&path, core.reactor.sender()) {
        Ok(l) => {
            core.server.listener = Some(l);
            super::update_socket(core);
        }
        Err(e) => crate::log_debug!("error creating server socket for {path} ({e})"),
    }
}
pub fn pane_job_end(core: &mut Core, pid: u32) {
    let _ = core;
    #[cfg(windows)]
    ordos_platform::jobs::end(pid);
    #[cfg(not(windows))]
    let _ = pid;
}
pub fn pane_jobs_end_all(core: &mut Core) {
    let _ = core;
    #[cfg(windows)]
    ordos_platform::jobs::end_all();
}
pub fn desktop_modifiers_held(modifiers: u64) -> bool {
    ordos_platform::desktop::modifiers_held(modifiers)
}
pub fn caller_world() -> Option<String> {
    // The world that claims this process (its ORDOS, else the innermost listening world whose
    // pane runs it): tmux_set_caller_world through the language's client.
    at_language::World::connect_caller().ok().map(|m| m.name)
}
/// The command client's signals (client_main's proc_set_signals): SIGTERM, SIGHUP, SIGCONT
/// and SIGWINCH to `handler`; on Windows the console's control events (Ctrl+C as SIGINT,
/// which the client passes over, the console closing as SIGTERM) and its size, polled. On
/// Unix SIGINT, SIGQUIT, SIGPIPE, SIGTSTP, SIGTTIN and SIGTTOU are ignored, as the C's
/// proc_set_signals did ([`suspend_self`] puts SIGTSTP back first).
pub fn client_signals(handler: Box<dyn Fn(i32) + Send>) {
    use ordos_platform::signal::*;
    for sig in [SIGINT, SIGQUIT, SIGPIPE, SIGTSTP, SIGTTIN, SIGTTOU] {
        ignore(sig);
    }
    // Back from a suspend: SIGTSTP is ignored again (client_signal's SIGCONT).
    let handler = Box::new(move |sig| {
        if sig == SIGCONT {
            ignore(SIGTSTP);
        }
        handler(sig)
    });
    start_callback(handler, &[SIGTERM, SIGHUP, SIGCONT, SIGWINCH]);
}
pub fn terminal_size() -> Option<(u32, u32)> {
    ordos_platform::tty::size().map(|(cols, rows, _, _)| (cols as u32, rows as u32))
}
pub fn terminal_raw(on: bool) {
    // What the terminal was before raw mode, for its restore.
    static SAVED: std::sync::Mutex<Option<ordos_platform::tty::Saved>> =
        std::sync::Mutex::new(None);
    let mut saved = SAVED.lock().unwrap_or_else(|e| e.into_inner());
    if on {
        if saved.is_none() {
            if let Ok(s) = ordos_platform::tty::raw_mode() {
                *saved = Some(s);
            }
        }
    } else if let Some(s) = saved.take() {
        ordos_platform::tty::restore(&s);
    }
}
pub fn cancel_stdin_read() {
    ordos_platform::tty::cancel_stdin_read();
}
pub fn suspend_self() {
    // client_suspend: SIGTSTP's default back (the client ignores it), then stopped by it.
    #[cfg(unix)]
    {
        ordos_platform::signal::reset(ordos_platform::signal::SIGTSTP);
        let _ = ordos_platform::process::kill(std::process::id(), ordos_platform::signal::SIGTSTP);
    }
}
pub fn hangup_parent() {
    let parent = ordos_platform::process::pid_parent(std::process::id());
    if parent > 1 {
        let _ = ordos_platform::process::kill(parent, ordos_platform::signal::SIGHUP);
    }
}
