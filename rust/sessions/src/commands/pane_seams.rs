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
/// resize_window (resize.c).
pub fn resize_tab(core: &mut Core, t: TabId, sx: u32, sy: u32, xpixel: i32, ypixel: i32) {
    todo!("S3: resize_window")
}
/// default_window_size (resize.c): the size a tab of this session takes for a client.
pub fn default_tab_size(core: &Core, client: Option<ClientId>, s: SessionId, t: TabId) -> (u32, u32, i32, i32) {
    todo!("S3: default_window_size")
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

pub fn redraw_tab(core: &mut Core, t: TabId) {
    todo!("S6: server_redraw_window")
}
pub fn redraw_tab_borders(core: &mut Core, t: TabId) {
    todo!("S6: server_redraw_window_borders")
}
pub fn status_tab(core: &mut Core, t: TabId) {
    todo!("S6: server_status_window")
}
pub fn redraw_session(core: &mut Core, s: SessionId) {
    todo!("S6: server_redraw_session")
}
pub fn redraw_session_group(core: &mut Core, s: SessionId) {
    todo!("S6: server_redraw_session_group")
}
pub fn status_session(core: &mut Core, s: SessionId) {
    todo!("S6: server_status_session")
}
pub fn status_session_group(core: &mut Core, s: SessionId) {
    todo!("S6: server_status_session_group")
}
pub fn redraw_client(core: &mut Core, c: ClientId) {
    todo!("S6: server_redraw_client")
}
pub fn status_client(core: &mut Core, c: ClientId) {
    todo!("S6: server_status_client")
}
pub fn kill_pane(core: &mut Core, p: PaneId) {
    todo!("S6: server_kill_pane")
}
pub fn kill_tab(core: &mut Core, t: TabId, renumber: bool) {
    todo!("S6: server_kill_window")
}
pub fn close_pane(core: &mut Core, p: PaneId) {
    todo!("S6: server_close_pane")
}
pub fn close_tab(core: &mut Core, t: TabId) {
    todo!("S6: server_close_window")
}
pub fn close_session(core: &mut Core, s: SessionId) {
    todo!("S6: server_close_session")
}
pub fn unzoom_tab(core: &mut Core, t: TabId) {
    todo!("S6: server_unzoom_window")
}
pub fn destroy_pane(core: &mut Core, p: PaneId, notify: bool) {
    todo!("S6: server_destroy_pane")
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
    todo!("S6: server_link_window")
}
pub fn unlink_tab(core: &mut Core, s: SessionId, idx: u32) {
    todo!("S6: server_unlink_window")
}
/// server_check_marked: the marked pane, if it is still there.
pub fn marked_pane(core: &Core) -> Option<PaneId> {
    todo!("S6: server_check_marked and marked_pane.wp")
}
pub fn is_marked(core: &Core, s: SessionId, idx: u32, p: PaneId) -> bool {
    todo!("S6: server_is_marked")
}
pub fn set_marked(core: &mut Core, s: SessionId, idx: u32, p: PaneId) {
    todo!("S6: server_set_marked")
}
pub fn clear_marked(core: &mut Core) {
    todo!("S6: server_clear_marked")
}
/// The marked pane's winlink (marked_pane.s, marked_pane.wl), if it is still there.
pub fn marked_winlink(core: &Core) -> Option<(SessionId, u32)> {
    todo!("S6: marked_pane.s and .wl")
}
/// server_renumber_session.
pub fn renumber_session(core: &mut Core, s: SessionId) {
    todo!("S6: server_renumber_session")
}
/// server_check_unattached / unused for kill-window's tidy-up (server_kill_window does it).
pub fn redraw_tab_all(core: &mut Core) {
    todo!("S6: server_redraw_session over every session")
}

// ------------------------------------------------------------------ server-client.c (S6)

/// A client's flags (CLIENT_*) the commands read and set.
pub mod client_flag {
    pub const REDRAWSTATUS: u64 = 0x10;
    pub const REDRAWBORDERS: u64 = 0x400;
    pub const CONTROL: u64 = 0x2000;
    pub const ACTIVEPANE: u64 = 0x8000_0000;
}

pub fn client_remove_pane(core: &mut Core, p: PaneId) {
    todo!("S6: server_client_remove_pane")
}
pub fn client_get_pane(core: &Core, c: ClientId) -> Option<PaneId> {
    todo!("S6: server_client_get_pane")
}
pub fn client_set_pane(core: &mut Core, c: ClientId, p: PaneId) {
    todo!("S6: server_client_set_pane")
}
/// server_client_handle_key with a sent key (KEYC_SENT): whether the client took it.
pub fn client_handle_key(core: &mut Core, c: ClientId, key: crate::keys::KeyCode) -> bool {
    todo!("S6: server_client_handle_key")
}
/// tty_window_bigger: the client shows its tab bigger than its terminal (offsets may move).
pub fn client_window_bigger(core: &Core, c: ClientId) -> bool {
    todo!("S9/S6: tty_window_bigger")
}
/// Whether the client's terminal takes a clipboard (started, not control, has Ms).
pub fn client_has_clipboard(core: &Core, c: ClientId) -> bool {
    todo!("S9/S6: tty started, !CLIENT_CONTROL and tty_term_has(TTYC_MS)")
}
/// tty_set_selection: the text on the client's terminal clipboard (OSC 52).
pub fn client_set_selection(core: &mut Core, c: ClientId, text: &str) {
    todo!("S9/S6: tty_set_selection")
}
/// file_can_print and file_print_buffer: text printed on a command-line client's output.
pub fn client_print(core: &mut Core, c: Option<ClientId>, bytes: &[u8]) -> Result<(), ()> {
    todo!("S6: file_can_print, file_print_buffer")
}
/// A client's overlay (server_client_set_overlay): drawn over its tab until a key, the
/// delay or its end; `key` is None for no keys (display-panes -N).
pub struct Overlay {
    pub delay_ms: u32,
    pub draw: fn(&Core, ClientId, &mut dyn crate::draw::DrawBackend),
    /// A key: Some(true) taken and the overlay ends, Some(false) taken and it stays, None
    /// not taken (the C's 1, 0 and -1).
    pub key: Option<fn(&mut Core, ClientId, &crate::keys::KeyEvent) -> Option<bool>>,
    /// The overlay ended (its free callback).
    pub done: Option<Box<dyn FnOnce(&mut Core)>>,
}
pub fn client_has_overlay(core: &Core, c: ClientId) -> bool {
    todo!("S6: tc->overlay_draw != NULL")
}
pub fn client_set_overlay(core: &mut Core, c: ClientId, overlay: Overlay) {
    todo!("S6: server_client_set_overlay")
}
/// The mouse slider's position (c->tty.mouse_slider_mpos) for copy mode -S.
pub fn client_slider_mpos(core: &Core, c: ClientId) -> i32 {
    todo!("S9/S6: tty.mouse_slider_mpos")
}
/// Hands a client's mouse drags to the pane resize (c->tty.mouse_drag_update); None stops.
pub fn client_set_drag_update(core: &mut Core, c: ClientId, update: Option<fn(&mut Core, ClientId, &crate::keys::Mouse)>) {
    todo!("S9/S6: tty.mouse_drag_update")
}
/// The full mouse event a drag update reads (m->x, y, lx, ly, ox, oy, statusat, statuslines).
#[derive(Clone, Copy, Debug, Default)]
pub struct MouseCells {
    pub x: u32,
    pub y: u32,
    pub lx: u32,
    pub ly: u32,
    pub ox: u32,
    pub oy: u32,
    pub statusat: i32,
    pub statuslines: u32,
}
pub fn mouse_cells(m: &crate::keys::Mouse) -> MouseCells {
    todo!("S5/S9: struct mouse_event's offsets and status place")
}

// ------------------------------------------------------------------ cmd-find.c, cmd-queue.c (S5)

/// cmd_find_target with its flags: -s with CMD_FIND_DEFAULT_MARKED and the like.
pub fn resolve(
    core: &Core,
    item: &Item,
    target: Option<&at_language::Target>,
    kind: TargetKind,
    default_marked: bool,
) -> Result<Found, String> {
    todo!("S5: cmd_find_target with CMD_FIND_DEFAULT_MARKED")
}

/// cmd_find_from_session: the session, its current tab and that tab's active pane.
pub fn found_from_session(core: &Core, s: SessionId) -> Found {
    let session = core.session(s);
    let tab_index = session.and_then(|s| s.current);
    let tab = session.and_then(|s| s.current_tab());
    let pane = tab.and_then(|t| core.tab(t)).and_then(|t| t.active);
    Found { session: Some(s), tab, tab_index, pane }
}

/// cmd_find_from_winlink: the winlink's tab and its active pane.
pub fn found_from_winlink(core: &Core, s: SessionId, idx: u32) -> Found {
    let tab = core.session(s).and_then(|s| s.winlink(idx)).map(|wl| wl.tab);
    let pane = tab.and_then(|t| core.tab(t)).and_then(|t| t.active);
    Found { session: Some(s), tab, tab_index: Some(idx), pane }
}

/// cmd_find_from_winlink_pane.
pub fn found_from_winlink_pane(core: &Core, s: SessionId, idx: u32, p: PaneId) -> Found {
    Found { pane: Some(p), ..found_from_winlink(core, s, idx) }
}

/// cmdq_insert_hook: the hook's actions run after the item, with `found` as their target.
pub fn insert_hook(core: &mut Core, item: &Item, s: Option<SessionId>, found: &Found, name: &str) {
    todo!("S5: cmdq_insert_hook")
}

/// The target client (cmdq_get_target_client): -c, or the item's client, or the best one.
pub fn target_client(core: &Core, item: &Item) -> Option<ClientId> {
    item.target_client.or(item.client)
}

/// cmd_mouse_pane: the pane a mouse event is over, with its session and winlink.
pub fn mouse_pane(core: &Core, m: &crate::keys::Mouse) -> Option<(SessionId, u32, PaneId)> {
    todo!("S5: cmd_mouse_pane")
}
/// cmd_mouse_window: the winlink a mouse event is over.
pub fn mouse_window(core: &Core, m: &crate::keys::Mouse) -> Option<(SessionId, u32)> {
    todo!("S5: cmd_mouse_window")
}

/// A key bound in a mode's table (key_bindings_get_table, key_bindings_get) runs after
/// `after` with the item's target (key_bindings_dispatch). Whether one was bound.
pub fn dispatch_table_key(core: &mut Core, item: &Item, table: &str, key: crate::keys::KeyCode) -> bool {
    todo!("S5: key_bindings_dispatch")
}

/// Runs actions after the item with its state (cmdq_insert_after over a command list).
pub fn insert_after(core: &mut Core, item: &Item, actions: Vec<crate::keys::bindings::Action>) {
    crate::command::queue::Queue::insert_after(core, item, actions)
}

/// The key a binding ran the item with (cmdq_get_event's key), or KEYC_NONE.
pub fn event_key(item: &Item) -> Option<crate::keys::KeyCode> {
    item.event.as_ref().map(|e| e.key)
}

// ------------------------------------------------------------------ answer.c (S5, R2)

/// answer_new_pane: a tool asked; its answer is the new pane. True when answered.
pub fn answer_new_pane(core: &mut Core, item: &mut Item, p: PaneId) -> bool {
    todo!("S5: answer_new_pane")
}
/// answer_new_window: a tool asked; its answer is the new tab. True when answered.
pub fn answer_new_tab(core: &mut Core, item: &mut Item, s: SessionId, idx: u32, p: PaneId) -> bool {
    todo!("S5: answer_new_window")
}
/// answer_captured: a tool asked; its answer is the lines. True when answered.
pub fn answer_captured(core: &mut Core, item: &mut Item, text: &[u8]) -> bool {
    todo!("S5: answer_captured")
}
/// answer_records: a tool asked a list; its answer is the records. True when answered.
pub fn answer_records(core: &mut Core, item: &mut Item, records: &[crate::format::Context]) -> bool {
    todo!("S5: answer_records")
}

// ------------------------------------------------------------------ format.c (S4)

/// format_single: a template expanded for the client, session, winlink and pane.
pub fn format_single(core: &Core, item: &Item, template: &str, ctx: &crate::format::Context) -> String {
    crate::format::expand(core, ctx, template)
}
/// format_single_from_target: expanded for the item's target.
pub fn format_from_target(core: &Core, item: &Item, template: &str) -> String {
    let ctx = crate::format::Context {
        client: target_client(core, item),
        session: item.target.session,
        tab: item.target.tab,
        pane: item.target.pane,
    };
    crate::format::expand(core, &ctx, template)
}
/// format_true over a filter (list commands' -f).
pub fn format_true(text: &str) -> bool {
    !text.is_empty() && text != "0"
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

// ------------------------------------------------------------------ sort.c (S3)

/// sort_get_panes / sort_get_winlinks's order by its name (list commands' -O).
pub fn sort_order(name: &str) -> Option<crate::objects::sort::Criteria> {
    todo!("S3: sort_order_from_string")
}
