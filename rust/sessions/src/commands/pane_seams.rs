//! Every call the pane, tab, layout and bar commands (S7a) make into another area, in one
//! place, as options/seams.rs does for S4: the C called these directly (window.c, layout*.c,
//! spawn.c, server-fn.c, server-client.c, cmd-find.c, cmd-queue.c, answer.c, window-copy.c,
//! ...). Each says whose it is and which C function it stands for; one still `todo!` is an
//! area that hasn't landed on ord-45-rust yet, and is switched to that area's function when
//! it does. One with a body is plain state the core already holds.

use crate::command::queue::Item;
use crate::command::{Found, TargetKind};
use crate::core::Core;
use crate::ids::*;
use crate::objects::layout::{CellId, LayoutType};

// ------------------------------------------------------------------ spawn.c (S3)

/// spawn_context's flags (SPAWN_*).
pub mod spawn_flag {
    pub const KILL: u32 = 0x1;
    pub const DETACHED: u32 = 0x2;
    pub const RESPAWN: u32 = 0x4;
    pub const BEFORE: u32 = 0x8;
    pub const NONOTIFY: u32 = 0x10;
    pub const FULLSIZE: u32 = 0x20;
    pub const EMPTY: u32 = 0x40;
    pub const ZOOM: u32 = 0x80;
    pub const SHELLFALLBACK: u32 = 0x100;
}

/// What spawn_window and spawn_pane are given (struct spawn_context), by number.
#[derive(Clone, Debug, Default)]
pub struct Spawn {
    pub client: Option<ClientId>,
    pub target_client: Option<ClientId>,
    pub session: Option<SessionId>,
    /// The winlink's index in `session` (sc.wl).
    pub winlink: Option<u32>,
    pub pane0: Option<PaneId>,
    pub cell: Option<CellId>,
    pub name: Option<String>,
    pub argv: Vec<String>,
    pub environment: crate::objects::Environment,
    /// The index to make the tab at, -1 for the next free (sc.idx).
    pub idx: i32,
    pub cwd: Option<String>,
    pub flags: u32,
}

/// spawn_window: the new tab's winlink index in the session.
pub fn spawn_window(core: &mut Core, item: &mut Item, sc: &Spawn) -> Result<u32, String> {
    todo!("S3: spawn_window")
}
/// spawn_pane: the new (or respawned) pane.
pub fn spawn_pane(core: &mut Core, item: &mut Item, sc: &Spawn) -> Result<PaneId, String> {
    todo!("S3: spawn_pane")
}

// ------------------------------------------------------------------ window.c (S3)

pub fn push_zoom(core: &mut Core, t: TabId, always: bool, flag: bool) -> bool {
    todo!("S3: window_push_zoom")
}
pub fn pop_zoom(core: &mut Core, t: TabId) -> bool {
    todo!("S3: window_pop_zoom")
}
pub fn zoom(core: &mut Core, p: PaneId) -> bool {
    todo!("S3: window_zoom")
}
pub fn unzoom(core: &mut Core, t: TabId, notify: bool) -> bool {
    todo!("S3: window_unzoom")
}
pub fn set_active_pane(core: &mut Core, t: TabId, p: PaneId, notify: bool) -> bool {
    todo!("S3: window_set_active_pane")
}
pub fn redraw_active_switch(core: &mut Core, t: TabId, p: PaneId) {
    todo!("S3: window_redraw_active_switch")
}
pub fn pane_find_up(core: &Core, p: PaneId) -> Option<PaneId> {
    todo!("S3: window_pane_find_up")
}
pub fn pane_find_down(core: &Core, p: PaneId) -> Option<PaneId> {
    todo!("S3: window_pane_find_down")
}
pub fn pane_find_left(core: &Core, p: PaneId) -> Option<PaneId> {
    todo!("S3: window_pane_find_left")
}
pub fn pane_find_right(core: &Core, p: PaneId) -> Option<PaneId> {
    todo!("S3: window_pane_find_right")
}
pub fn pane_stack_remove(core: &mut Core, t: TabId, p: PaneId) {
    todo!("S3: window_pane_stack_remove")
}
pub fn pane_at_index(core: &Core, t: TabId, idx: u32) -> Option<PaneId> {
    todo!("S3: window_pane_at_index")
}
pub fn pane_index(core: &Core, p: PaneId) -> Option<u32> {
    todo!("S3: window_pane_index")
}
pub fn lost_pane(core: &mut Core, t: TabId, p: PaneId) {
    todo!("S3: window_lost_pane")
}
/// window_remove_pane: out of its tab and destroyed.
pub fn remove_pane(core: &mut Core, t: TabId, p: PaneId) {
    todo!("S3: window_remove_pane")
}
pub fn pane_resize(core: &mut Core, p: PaneId, sx: u32, sy: u32) {
    todo!("S3: window_pane_resize")
}
pub fn pane_send_resize(core: &mut Core, p: PaneId, sx: u32, sy: u32) {
    todo!("S3: window_pane_send_resize")
}
pub fn pane_visible(core: &Core, p: PaneId) -> bool {
    todo!("S3: window_pane_visible")
}
pub fn pane_destroy_ready(core: &Core, p: PaneId) -> bool {
    todo!("S3: window_pane_destroy_ready")
}
pub fn reset_mode_all(core: &mut Core, p: PaneId) {
    todo!("S3: window_pane_reset_mode_all")
}
/// window_pane_set_mode: false if the mode was set, true if the pane already had it.
pub fn set_mode(core: &mut Core, p: PaneId, mode: Box<dyn crate::ui::Mode>) -> bool {
    todo!("S3: window_pane_set_mode")
}
/// window_pane_key: false if the key went nowhere (window_pane_key's -1).
pub fn pane_key(
    core: &mut Core,
    p: PaneId,
    client: Option<ClientId>,
    s: Option<SessionId>,
    wl: Option<u32>,
    key: crate::keys::KeyCode,
    mouse: Option<&crate::keys::Mouse>,
) -> bool {
    todo!("S3: window_pane_key")
}
/// window_pane_start_input: Ok(true) when the input is already all there (case 1).
pub fn start_input(core: &mut Core, p: PaneId, item: &mut Item) -> Result<bool, String> {
    todo!("S3: window_pane_start_input")
}
/// window_create.
pub fn tab_create(core: &mut Core, sx: u32, sy: u32, xpixel: u32, ypixel: u32) -> TabId {
    todo!("S3: window_create")
}
pub fn tab_set_name(core: &mut Core, t: TabId, name: &str) {
    todo!("S3: window_set_name")
}
pub fn tab_add_ref(core: &mut Core, t: TabId, from: &str) {
    todo!("S3: window_add_ref")
}
pub fn tab_remove_ref(core: &mut Core, t: TabId, from: &str) {
    todo!("S3: window_remove_ref")
}
/// default_window_name (names.c).
pub fn default_tab_name(core: &Core, t: TabId) -> String {
    todo!("S3: default_window_name")
}
/// window_pane_search: the line it was found on, 0 for none.
pub fn pane_search(core: &Core, p: PaneId, term: &str, regex: bool, ignore: bool) -> u32 {
    todo!("S3: window_pane_search")
}
/// window_find_string: the pane a mouse or string target names in a tab.
pub fn tab_find_string(core: &Core, t: TabId, s: &str) -> Option<PaneId> {
    todo!("S3: window_find_string")
}
/// colour_palette_from_option: a pane's palette from its options, after it moved tab.
pub fn palette_from_option(core: &mut Core, p: PaneId) {
    todo!("S1/S3: colour_palette_from_option on the pane's palette")
}
/// colour_palette_clear.
pub fn palette_clear(core: &mut Core, p: PaneId) {
    todo!("S1/S3: colour_palette_clear on the pane's palette")
}
/// window_pane's ictx reset (input_reset(wp->ictx, 1)).
pub fn input_reset(core: &mut Core, p: PaneId) {
    todo!("S2: input_reset")
}
/// input_pending: what the parser holds back, unparsed.
pub fn input_pending(core: &Core, p: PaneId) -> Option<Vec<u8>> {
    todo!("S2: input_pending")
}
/// input_parse_buffer: bytes drawn into the pane as if its program wrote them.
pub fn input_parse_buffer(core: &mut Core, p: PaneId, bytes: &[u8]) {
    todo!("S2: input_parse_buffer")
}
/// screen_set_title: whether it changed.
pub fn screen_set_title(core: &mut Core, p: PaneId, title: &str) -> bool {
    todo!("S1: screen_set_title on the pane's base screen")
}
/// screen_reset_hyperlinks on the pane's current screen.
pub fn screen_reset_hyperlinks(core: &mut Core, p: PaneId) {
    todo!("S1: screen_reset_hyperlinks")
}
/// A screen's hyperlinks, for grid_string_cells (s->hyperlinks).
pub fn screen_hyperlinks(screen: &crate::screen::Screen) -> Option<&crate::screen::Hyperlinks> {
    todo!("S1: the screen's hyperlinks")
}

// ------------------------------------------------------------------ layout*.c (S3)

pub fn layout_split_pane(core: &mut Core, p: PaneId, kind: LayoutType, size: i32, flags: u32) -> Option<CellId> {
    todo!("S3: layout_split_pane")
}
pub fn layout_close_pane(core: &mut Core, p: PaneId) {
    todo!("S3: layout_close_pane")
}
pub fn layout_assign_pane(core: &mut Core, t: TabId, lc: CellId, p: PaneId, do_not_resize: bool) {
    todo!("S3: layout_assign_pane")
}
pub fn layout_fix_panes(core: &mut Core, t: TabId) {
    todo!("S3: layout_fix_panes(w, NULL)")
}
pub fn layout_init(core: &mut Core, t: TabId, p: PaneId) {
    todo!("S3: layout_init")
}
pub fn layout_resize_pane_to(core: &mut Core, p: PaneId, kind: LayoutType, size: u32) {
    todo!("S3: layout_resize_pane_to")
}
pub fn layout_resize_pane(core: &mut Core, p: PaneId, kind: LayoutType, change: i32, opposite: bool) {
    todo!("S3: layout_resize_pane")
}
pub fn layout_resize_layout(core: &mut Core, t: TabId, lc: CellId, kind: LayoutType, change: i32, opposite: bool) {
    todo!("S3: layout_resize_layout")
}
pub fn layout_search_by_border(core: &Core, t: TabId, x: u32, y: u32) -> Option<CellId> {
    todo!("S3: layout_search_by_border from the tab's root")
}
pub fn layout_spread_out(core: &mut Core, p: PaneId) {
    todo!("S3: layout_spread_out")
}
/// layout_set_lookup: a preset layout's number.
pub fn layout_set_lookup(name: &str) -> Option<i32> {
    todo!("S3: layout_set_lookup")
}
pub fn layout_set_select(core: &mut Core, t: TabId, layout: i32) -> i32 {
    todo!("S3: layout_set_select")
}
pub fn layout_set_next(core: &mut Core, t: TabId) -> i32 {
    todo!("S3: layout_set_next")
}
pub fn layout_set_previous(core: &mut Core, t: TabId) -> i32 {
    todo!("S3: layout_set_previous")
}
/// layout_dump: the tab's layout as layout-custom text.
pub fn layout_dump(core: &Core, t: TabId) -> Option<String> {
    todo!("S3: layout_dump")
}
/// layout_parse: a custom layout applied to the tab.
pub fn layout_parse(core: &mut Core, t: TabId, layout: &str) -> Result<(), String> {
    todo!("S3: layout_parse")
}
/// recalculate_sizes (resize.c).
pub fn recalculate_sizes(core: &mut Core) {
    todo!("S3: recalculate_sizes")
}
/// recalculate_size (resize.c): one tab's size, now if `now`.
pub fn recalculate_size(core: &mut Core, t: TabId, now: bool) {
    todo!("S3: recalculate_size")
}
/// default_window_size (resize.c) for a size kind (tab-size's values): the size a tab of
/// this session takes, from `current` when no client gives one.
pub fn default_tab_size(core: &Core, client: Option<ClientId>, s: SessionId, t: TabId, kind: i64, current: (u32, u32)) -> (u32, u32) {
    todo!("S3: default_window_size")
}

// ------------------------------------------------------------------ session.c (S3)

/// session_set_current: 0 when the winlink became current, 1 when it already was.
pub fn session_set_current(core: &mut Core, s: SessionId, idx: u32) -> i32 {
    todo!("S3: session_set_current")
}
/// session_is_linked: the tab is in another session too.
pub fn session_is_linked(core: &Core, s: SessionId, t: TabId) -> bool {
    todo!("S3: session_is_linked")
}
/// environ_update(s->options, c->environ, s->environ): the session's update-environment
/// variables taken from the client's environment.
pub fn environment_update_from_client(core: &mut Core, s: SessionId, c: ClientId) {
    let patterns: Vec<String> = match crate::options::get_item(core, crate::options::Place::Session(s), "update-environment") {
        Some((_, item)) => match &item.value {
            crate::options::Value::Array(values) => values
                .values()
                .filter_map(|v| match v {
                    crate::options::Value::String(s) => Some(s.clone()),
                    _ => None,
                })
                .collect(),
            _ => Vec::new(),
        },
        None => Vec::new(),
    };
    let Some(src) = core.client(c).map(|c| c.environment.clone()) else { return };
    crate::objects::environment::update(core, &patterns, &src, crate::objects::environment::Which::Session(s));
}
/// spawn_relaunch: a dead pane's program started again in its place.
pub fn spawn_relaunch(core: &mut Core, item: &mut Item, s: SessionId, idx: u32, p: PaneId) -> Result<(), String> {
    todo!("S3: spawn_relaunch")
}

// ------------------------------------------------------------------ session-set.c (S10)

/// session_set_reopen: the actions that bring back the tab closed last (and on each call
/// the one before it), shown on the client if `show`; why not.
pub fn session_set_reopen(core: &mut Core, show: bool) -> Result<Vec<crate::keys::bindings::Action>, String> {
    todo!("S10: session_set_reopen as typed actions")
}

// ------------------------------------------------------------------ cmd-queue.c (S5)

/// Runs actions right after the item, with its state (cmdq_insert_after).
pub fn insert_after(core: &mut Core, item: &Item, actions: Vec<crate::keys::bindings::Action>) {
    crate::command::queue::Queue::insert_after(core, item, actions)
}

// ------------------------------------------------------------------ format.c (S4), fields.c (R2), sort.c (S3)

/// format_expand of a list command's template or filter, with the list's `#{line}` (its
/// count, format_add(ft, "line", ...)) added to the object's own variables.
pub fn format_with_line(core: &Core, ctx: &crate::format::Context, line: usize, template: &str) -> String {
    todo!("S4: format_expand with an added variable (line)")
}
/// answer_add_record: the List's fields of one object, as a tool's record.
pub fn record(core: &Core, ctx: &crate::format::Context, fields: &[at_language::FieldRef]) -> at_language::Record {
    todo!("R2: fields.c's record of a format tree")
}
/// A list's order (-O) and -r (struct sort_criteria).
pub struct SortOrder {
    pub name: String,
    pub reversed: bool,
}
/// sort_get_panes_window: the tab's panes in the order.
pub fn sort_panes(core: &Core, t: TabId, order: &SortOrder) -> Result<Vec<PaneId>, String> {
    let mut panes = core.tab(t).map(|w| w.panes.clone()).unwrap_or_default();
    if !order.name.is_empty() && order.name != "index" {
        todo!("S3: sort.c's other orders ({})", order.name)
    }
    if order.reversed {
        panes.reverse();
    }
    Ok(panes)
}
/// sort_get_winlinks (every session, `s` None) or sort_get_winlinks_session: winlinks in
/// the order.
pub fn sort_winlinks(core: &Core, s: Option<SessionId>, order: &SortOrder) -> Result<Vec<(SessionId, u32)>, String> {
    let mut l: Vec<(SessionId, u32)> = core
        .sessions
        .iter()
        .filter(|(id, _)| s.is_none_or(|s| **id == s))
        .flat_map(|(id, ss)| ss.tabs.keys().map(move |i| (*id, *i)))
        .collect();
    if !order.name.is_empty() && order.name != "index" {
        todo!("S3: sort.c's other orders ({})", order.name)
    }
    if order.reversed {
        l.reverse();
    }
    Ok(l)
}

// ------------------------------------------------------------------ session.c (S3)

pub fn session_select(core: &mut Core, s: SessionId, idx: u32) -> i32 {
    todo!("S3: session_select")
}
pub fn session_next(core: &mut Core, s: SessionId, alert: bool) -> i32 {
    todo!("S3: session_next")
}
pub fn session_previous(core: &mut Core, s: SessionId, alert: bool) -> i32 {
    todo!("S3: session_previous")
}
pub fn session_last(core: &mut Core, s: SessionId) -> i32 {
    todo!("S3: session_last")
}
/// session_attach: the winlink's index, or why not.
pub fn session_attach(core: &mut Core, s: SessionId, t: TabId, idx: i32) -> Result<u32, String> {
    todo!("S3: session_attach")
}
pub fn session_has(core: &Core, s: SessionId, t: TabId) -> bool {
    todo!("S3: session_has")
}
pub fn session_group_contains(core: &Core, s: SessionId) -> Option<String> {
    todo!("S3: session_group_contains")
}
pub fn session_group_synchronize_from(core: &mut Core, s: SessionId) {
    todo!("S3: session_group_synchronize_from")
}
pub fn session_renumber_windows(core: &mut Core, s: SessionId) {
    todo!("S3: session_renumber_windows")
}
/// winlink_shuffle_up: the free index after (or before) the winlink, or -1.
pub fn winlink_shuffle_up(core: &mut Core, s: SessionId, idx: u32, before: bool) -> i32 {
    todo!("S3: winlink_shuffle_up")
}
/// winlink_find_by_window: the first index of the tab in the session.
pub fn winlink_find_by_tab(core: &Core, s: SessionId, t: TabId) -> Option<u32> {
    core.session(s)?.tabs.iter().find(|(_, wl)| wl.tab == t).map(|(i, _)| *i)
}

// ------------------------------------------------------------------ notify.c (S3)

pub fn notify_tab(core: &mut Core, name: &str, t: TabId) {
    todo!("S3: notify_window")
}
pub fn notify_pane(core: &mut Core, name: &str, p: PaneId) {
    todo!("S3: notify_pane")
}
pub fn notify_session_tab(core: &mut Core, name: &str, s: SessionId, t: TabId) {
    todo!("S3: notify_session_window")
}

// ------------------------------------------------------------------ server-fn.c (S6)

use crate::server::fns;

pub fn redraw_tab(core: &mut Core, t: TabId) {
    fns::redraw_window(core, t)
}
pub fn redraw_tab_borders(core: &mut Core, t: TabId) {
    fns::redraw_window_borders(core, t)
}
pub fn status_tab(core: &mut Core, t: TabId) {
    fns::status_window(core, t)
}
pub fn redraw_session(core: &mut Core, s: SessionId) {
    fns::redraw_session(core, s)
}
pub fn redraw_session_group(core: &mut Core, s: SessionId) {
    fns::redraw_session_group(core, s)
}
pub fn status_session(core: &mut Core, s: SessionId) {
    fns::status_session(core, s)
}
pub fn status_session_group(core: &mut Core, s: SessionId) {
    fns::status_session_group(core, s)
}
pub fn redraw_client(core: &mut Core, c: ClientId) {
    fns::redraw_client(core, c)
}
pub fn status_client(core: &mut Core, c: ClientId) {
    fns::status_client(core, c)
}
pub fn kill_pane(core: &mut Core, p: PaneId) {
    fns::kill_pane(core, p)
}
pub fn kill_tab(core: &mut Core, t: TabId, renumber: bool) {
    fns::kill_window(core, t, renumber)
}
pub fn close_pane(core: &mut Core, p: PaneId) {
    fns::close_pane(core, p)
}
pub fn close_tab(core: &mut Core, t: TabId) {
    fns::close_window(core, t)
}
pub fn close_session(core: &mut Core, s: SessionId) {
    fns::close_session(core, s)
}
pub fn unzoom_tab(core: &mut Core, t: TabId) {
    fns::unzoom_window(core, t)
}
pub fn destroy_pane(core: &mut Core, p: PaneId, notify: bool) {
    fns::destroy_pane(core, p, notify)
}
/// server_link_window: Err(cause).
pub fn link_tab(
    core: &mut Core,
    src: SessionId,
    src_idx: u32,
    dst: SessionId,
    dst_idx: i32,
    kill_existing: bool,
    select: bool,
) -> Result<(), String> {
    fns::link_window(core, src, src_idx, dst, dst_idx, kill_existing, select)
}
pub fn unlink_tab(core: &mut Core, s: SessionId, idx: u32) {
    fns::unlink_window(core, s, idx)
}
pub fn renumber_session(core: &mut Core, s: SessionId) {
    fns::renumber_session(core, s)
}
pub fn renumber_all(core: &mut Core) {
    fns::renumber_all(core)
}
/// server_check_marked and marked_pane.wp: the marked pane, if the mark still holds.
pub fn marked_pane(core: &Core) -> Option<PaneId> {
    if !crate::server::check_marked(core) {
        return None;
    }
    core.server.marked.map(|m| m.pane)
}
/// The marked pane's session and winlink index, if the mark still holds.
pub fn marked_winlink(core: &Core) -> Option<(SessionId, u32)> {
    if !crate::server::check_marked(core) {
        return None;
    }
    core.server.marked.map(|m| (m.session, m.index))
}
pub fn is_marked(core: &Core, s: SessionId, idx: u32, p: PaneId) -> bool {
    crate::server::is_marked(core, s, idx, p)
}
pub fn set_marked(core: &mut Core, s: SessionId, idx: u32, p: PaneId) {
    crate::server::set_marked(core, s, idx, p)
}
pub fn clear_marked(core: &mut Core) {
    crate::server::clear_marked(core)
}

// ------------------------------------------------------------------ server-client.c (S6), tty.c (S9)

/// A client's flags (CLIENT_*) the commands read and set.
pub mod client_flag {
    pub const REDRAWSTATUS: u64 = 0x10;
    pub const REDRAWBORDERS: u64 = 0x400;
    pub const CONTROL: u64 = 0x2000;
    pub const ACTIVEPANE: u64 = 0x8000_0000;
}

pub fn client_remove_pane(core: &mut Core, p: PaneId) {
    crate::server::client::remove_pane(core, p)
}
pub fn client_get_pane(core: &Core, c: ClientId) -> Option<PaneId> {
    crate::server::client::get_pane(core, c)
}
pub fn client_set_pane(core: &mut Core, c: ClientId, p: PaneId) {
    crate::server::client::set_pane(core, c, p)
}
/// server_client_handle_key with a sent key (KEYC_SENT).
pub fn client_handle_key(core: &mut Core, c: ClientId, key: u64) -> bool {
    crate::server::input::handle_key(core, c, crate::server::client::KeyEvent::key(key))
}
/// file_can_print, then file_print_buffer: text on a command-line client's output.
pub fn client_print(core: &mut Core, c: Option<ClientId>, bytes: &[u8]) -> Result<(), ()> {
    if !crate::server::file::can_print(core, c) {
        return Err(());
    }
    crate::server::file::print_buffer(core, c, bytes);
    Ok(())
}
pub fn client_has_overlay(core: &Core, c: ClientId) -> bool {
    core.client(c).is_some_and(|c| c.overlay.is_some())
}
pub fn client_set_overlay(core: &mut Core, c: ClientId, delay: u32, overlay: Box<dyn crate::server::client::Overlay>) {
    crate::server::client::set_overlay(core, c, delay, overlay)
}
/// The mouse slider's position (c->tty.mouse_slider_mpos) for copy mode -S.
pub fn client_slider_mpos(core: &Core, c: ClientId) -> i32 {
    core.client(c).map_or(-1, |c| c.mouse.slider_mpos)
}
/// Hands a client's mouse drags to a function (c->tty.mouse_drag_update); None stops.
pub fn client_set_drag_update(
    core: &mut Core,
    c: ClientId,
    update: Option<fn(&mut Core, ClientId, &crate::keys::Mouse)>,
) {
    if let Some(client) = core.clients.get_mut(&c) {
        client.mouse.drag_update = update;
    }
}
/// tty_window_bigger: the client shows its tab bigger than its terminal (offsets may move).
pub fn client_window_bigger(core: &Core, c: ClientId) -> bool {
    todo!("S9: tty_window_bigger")
}
/// Whether the client's terminal takes a clipboard: started, not a control client, and
/// its terminal has Ms.
pub fn client_has_clipboard(core: &Core, c: ClientId) -> bool {
    todo!("S9: TTY_STARTED, !CLIENT_CONTROL and tty_term_has(TTYC_MS)")
}
/// tty_set_selection: the text on the client's terminal clipboard (OSC 52).
pub fn client_set_selection(core: &mut Core, c: ClientId, text: &str) {
    todo!("S9: tty_set_selection")
}
/// The client's view of its tab (tty_window_offset) and its status line's place.
pub fn client_view(core: &Core, c: ClientId) -> super::pane::View {
    todo!("S9: tty_window_offset, status_at_line, status_line_size")
}
/// Text at a cell of the client's terminal in foreground `fg` (tty_attributes, tty_cursor,
/// tty_putn), as an overlay draws.
pub fn client_draw_text(core: &mut Core, c: ClientId, x: u32, y: u32, text: &str, fg: i32) {
    todo!("S9: tty_attributes, tty_cursor, tty_putn")
}
/// A blank cell of background `bg` (tty_putc ' ' under the colour as background).
pub fn client_draw_block(core: &mut Core, c: ClientId, x: u32, y: u32, bg: i32) {
    todo!("S9: tty_attributes, tty_cursor, tty_putc")
}
/// The cursor home after an overlay drew (tty_cursor(tty, 0, 0)).
pub fn client_draw_home(core: &mut Core, c: ClientId) {
    todo!("S9: tty_cursor")
}

// ------------------------------------------------------------------ cmd-find.c, cmd-queue.c (S5)

/// cmd_find_target with its flags; a failure is given to the item as tmux gives it.
pub fn resolve(
    core: &Core,
    item: &mut Item,
    target: Option<&at_language::Target>,
    kind: TargetKind,
    flags: u32,
) -> Option<Found> {
    crate::command::find::resolve_flags(core, item, target, kind, flags).ok()
}
/// The client -c or -t names (or the current one); a failure is given to the item.
pub fn find_client(core: &Core, item: &mut Item, target: Option<&at_language::Target>, quiet: bool) -> Option<ClientId> {
    crate::command::find::client(core, item, target, quiet)
}

/// cmd_find_from_session: the session, its current tab and that tab's active pane.
pub fn found_from_session(core: &Core, s: SessionId) -> Found {
    crate::command::find::from_session(core, s)
}
/// cmd_find_from_winlink: the winlink's tab and its active pane.
pub fn found_from_winlink(core: &Core, s: SessionId, idx: u32) -> Found {
    crate::command::find::from_winlink(core, s, idx).unwrap_or_default()
}
/// cmd_find_from_winlink_pane.
pub fn found_from_winlink_pane(core: &Core, s: SessionId, idx: u32, p: PaneId) -> Found {
    crate::command::find::from_winlink_pane(core, s, idx, p).unwrap_or_default()
}

/// cmdq_insert_hook: the hook's actions run after the item, with `found` as their target.
pub fn insert_hook(core: &mut Core, item: &Item, s: Option<SessionId>, found: &Found, name: &str) {
    let facts = crate::command::queue::HookFacts { hook: name.to_string(), ..Default::default() };
    crate::command::queue::Queue::insert_hook(core, Some(item), s, *found, facts)
}

/// The target client (cmdq_get_target_client), as the queue found it.
pub fn target_client(core: &Core, item: &Item) -> Option<ClientId> {
    item.target_client
}

/// cmd_mouse_pane: the pane a mouse event is over, with its session and winlink.
pub fn mouse_pane(core: &Core, m: &crate::keys::Mouse) -> Option<(SessionId, u32, PaneId)> {
    crate::command::mouse_pane(core, m)
}
/// cmd_mouse_window: the winlink a mouse event is over.
pub fn mouse_window(core: &Core, m: &crate::keys::Mouse) -> Option<(SessionId, u32)> {
    crate::command::mouse_tab(core, m)
}

/// A key bound in a mode's table runs after the item with its target
/// (key_bindings_get_table, key_bindings_get, key_bindings_dispatch).
pub fn dispatch_table_key(core: &mut Core, item: &Item, table: &str, key: u64) {
    todo!("S5: key_bindings_dispatch after an item")
}

/// Runs an action for a client with `found` as its target (cmdq_append of a command list).
pub fn run_for_client(core: &mut Core, c: ClientId, found: Found, action: crate::keys::bindings::Action) {
    let origin = crate::command::queue::Origin { current: found, ..Default::default() };
    crate::command::queue::Queue::run_actions(core, Some(c), origin, vec![action])
}

/// The key a binding ran the item with (cmdq_get_event's key).
pub fn event_key(item: &Item) -> Option<u64> {
    item.event.as_ref().map(|e| e.key.0)
}

// ------------------------------------------------------------------ answers (answer.c, R2's sink)

/// answer_new_pane: a tool asked; its answer is the new pane. True when answered.
pub fn answer_new_pane(core: &Core, item: &mut Item, p: PaneId) -> bool {
    if !item.answer_wanted(core) {
        return false;
    }
    let pane = Some(at_language::PaneId { id: p.0 });
    item.answer(at_language::Answer {
        answer: Some(at_language::answer::Answer::NewPane(at_language::NewPaneAnswer { pane })),
    });
    true
}
/// answer_new_window: a tool asked; its answer is the new tab, its pane and index.
pub fn answer_new_tab(core: &Core, item: &mut Item, idx: u32, t: TabId, p: PaneId) -> bool {
    if !item.answer_wanted(core) {
        return false;
    }
    let tab_new = at_language::TabNewAnswer {
        tab: Some(at_language::TabId { id: t.0 }),
        pane: Some(at_language::PaneId { id: p.0 }),
        index: idx,
    };
    item.answer(at_language::Answer { answer: Some(at_language::answer::Answer::TabNew(tab_new)) });
    true
}
/// The captured text as lines (server_tool_captured): the last newline dropped, then each
/// line; an empty capture none.
pub fn captured_lines(buf: &[u8]) -> Vec<String> {
    let buf = buf.strip_suffix(b"\n").unwrap_or(buf);
    if buf.is_empty() {
        return Vec::new();
    }
    buf.split(|&b| b == b'\n').map(|l| String::from_utf8_lossy(l).into_owned()).collect()
}
/// answer_captured: a tool asked; its answer is the lines. True when answered.
pub fn answer_captured(core: &Core, item: &mut Item, buf: &[u8]) -> bool {
    if !item.answer_wanted(core) {
        return false;
    }
    let lines = captured_lines(buf).into_iter().map(|text| at_language::CapturedLine { text }).collect();
    let captured = at_language::Captured { lines, ..Default::default() };
    item.answer(at_language::Answer { answer: Some(at_language::answer::Answer::Captured(captured)) });
    true
}

// ------------------------------------------------------------------ format.c, options.c (S4)

/// format_single: a template expanded for the client, session, tab and pane.
pub fn format_single(core: &Core, template: &str, ctx: &crate::format::Context) -> String {
    crate::format::expand(core, ctx, template)
}
/// format_true: a filter's expansion is true.
pub fn format_true(text: &str) -> bool {
    !text.is_empty() && text != "0"
}
/// options_from_string onto a throwaway set: whether the value parses for the option.
pub fn option_value_check(entry: &'static crate::options::OptionEntry, value: &str) -> Result<(), String> {
    todo!("S4: options_from_string onto options_create(global_w_options)")
}
/// style_parse over the default cell: whether a style parses.
pub fn style_parses(style: &str) -> bool {
    crate::screen::style::style_parses(style)
}

// ------------------------------------------------------------------ window-copy.c, window-clock.c (S8)

pub fn clock_mode() -> Box<dyn crate::ui::Mode> {
    todo!("S8b: window_clock_mode")
}
/// window_copy_mode over `p`, its text from `source`; hide_position is -H.
pub fn copy_mode(core: &Core, p: PaneId, source: PaneId, hide_position: bool) -> Box<dyn crate::ui::Mode> {
    todo!("S8a: window_copy_mode's init")
}
pub fn copy_start_drag(core: &mut Core, c: Option<ClientId>, m: &crate::keys::Mouse) {
    todo!("S8a: window_copy_start_drag")
}
pub fn copy_pageup(core: &mut Core, p: PaneId) {
    todo!("S8a: window_copy_pageup(wp, 0)")
}
pub fn copy_pagedown(core: &mut Core, p: PaneId, exit_at_bottom: bool) {
    todo!("S8a: window_copy_pagedown(wp, 0, e)")
}
pub fn copy_scroll(core: &mut Core, p: PaneId, mpos: i32, y: u32, exit_at_bottom: bool) {
    todo!("S8a: window_copy_scroll")
}
/// The pane's mode's key table (wme->mode->key_table), if it has one.
pub fn mode_key_table(core: &Core, p: PaneId) -> Option<String> {
    todo!("S8: wme->mode->key_table")
}
/// Whether the pane's mode takes commands (wme->mode->command != NULL).
pub fn mode_takes_commands(core: &Core, p: PaneId) -> bool {
    todo!("S8: wme->mode->command")
}
/// Sets the mode's repeat count (wme->prefix).
pub fn mode_set_prefix(core: &mut Core, p: PaneId, n: u32) {
    todo!("S8: wme->prefix")
}
/// Runs a mode command (send-keys -X): its words.
pub fn mode_command(core: &mut Core, p: PaneId, c: Option<ClientId>, s: Option<SessionId>, words: &[String], m: Option<&crate::keys::Mouse>) {
    todo!("S8a: wme->mode->command")
}
/// The screen the pane's mode shows (wme->mode->get_screen), if it has one.
pub fn mode_screen(core: &Core, p: PaneId) -> Option<&crate::screen::Screen> {
    core.pane(p)?.modes.first().map(|m| m.screen())
}
/// window_clock_table: the big digits display-panes draws.
pub fn clock_digit(digit: usize, row: usize, col: usize) -> bool {
    todo!("S8b: window_clock_table")
}

// ------------------------------------------------------------------ server-upgrade.c (S10/R5)

/// server_upgrade_export_pane.
pub fn export_pane(core: &mut Core, p: PaneId, server_pid: u32, file: &str) -> Result<(), String> {
    todo!("S10: server_upgrade_export_pane")
}
/// server_upgrade_import_pane.
pub fn import_pane(core: &mut Core, p: PaneId, file: &str) -> Result<(), String> {
    todo!("S10: server_upgrade_import_pane")
}

// ------------------------------------------------------------------ job.c (S3), platform (P1)

/// pipe-pane's process: `command` through the shell, with the session's environment, its
/// input the pane's output when `output`, its output into the pane when `input` (the C's
/// socketpair and fork, or win32_process_spawn). The job's number.
pub fn pipe_start(core: &mut Core, p: PaneId, s: SessionId, command: &str, input: bool, output: bool) -> Result<u32, String> {
    todo!("S3: a job for pipe-pane (job.c, the platform's process spawn)")
}
/// Ends a pane's pipe (bufferevent_free and close of wp->pipe_fd).
pub fn pipe_close(core: &mut Core, p: PaneId, job: u32) {
    todo!("S3: the pipe job's end")
}

// ------------------------------------------------------------------ the Linux pane adopt (P1)

/// What pidfd_getfd gave: the descriptor, its terminal's name, the terminal's size.
pub struct AdoptedTerminal {
    pub pty: ordos_platform::pty::Pty,
    pub tty: String,
    pub size: Option<(u32, u32)>,
}
/// pidfd_open and pidfd_getfd: a copy of another server's terminal descriptor.
pub fn adopt_terminal(server_pid: u32, fd: u32) -> Result<AdoptedTerminal, String> {
    todo!("P1: pidfd_open, pidfd_getfd, ptsname, TIOCGWINSZ")
}
/// The pane's screen reset for its new program (screen_reinit) and its reads started on
/// the adopted terminal (window_pane_set_event).
pub fn pane_take_terminal(core: &mut Core, p: PaneId, term: AdoptedTerminal, pid: u32) {
    todo!("S3/S1: screen_reinit, window_pane_set_event")
}


/// Runs an action right after a waiting item, with its state (cmdq_insert_after for an
/// item a display-panes or prompt holds), with `found` as its target.
pub fn insert_after_waiting(core: &mut Core, id: u64, found: Found, action: crate::keys::bindings::Action) {
    todo!("S5: cmdq_insert_after for the waiting item by its id")
}
