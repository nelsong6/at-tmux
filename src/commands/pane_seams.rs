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

use crate::objects::{
    layout as olayout, layout_custom, layout_set, names, notify, pane as opane, resize,
    session as osession, spawn, tab as otab, winlink,
};

/// spawn_context's flags (SPAWN_*).
pub mod spawn_flag {
    pub use crate::objects::spawn::{
        SPAWN_BEFORE as BEFORE, SPAWN_DETACHED as DETACHED, SPAWN_EMPTY as EMPTY,
        SPAWN_FULLSIZE as FULLSIZE, SPAWN_KILL as KILL, SPAWN_NONOTIFY as NONOTIFY,
        SPAWN_RESPAWN as RESPAWN, SPAWN_SHELLFALLBACK as SHELLFALLBACK, SPAWN_ZOOM as ZOOM,
    };
}

/// What spawn_window and spawn_pane are given (struct spawn_context), by number; made into
/// S3's spawn::Context with the item's client, target session and name.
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

fn spawn_context(item: &Item, sc: &Spawn) -> Result<spawn::Context, String> {
    let s = sc.session.ok_or_else(|| "no session".to_string())?;
    let mut ctx = spawn::Context::new(s);
    ctx.client = item.client;
    ctx.target_session = item.target.session;
    ctx.command = item.name.clone();
    ctx.wl = sc.winlink;
    ctx.tc = sc.target_client;
    ctx.wp0 = sc.pane0;
    ctx.lc = sc.cell;
    ctx.name = sc.name.clone();
    ctx.argv = sc.argv.clone();
    ctx.environment = Some(sc.environment.clone());
    ctx.idx = sc.idx;
    ctx.cwd = sc.cwd.clone();
    ctx.flags = sc.flags;
    Ok(ctx)
}

/// spawn_window: the new (or respawned) tab's winlink index in the session.
pub fn spawn_window(core: &mut Core, item: &mut Item, sc: &Spawn) -> Result<u32, String> {
    let mut ctx = spawn_context(item, sc)?;
    spawn::window(core, &mut ctx)
}
/// spawn_pane: the new (or respawned) pane.
pub fn spawn_pane(core: &mut Core, item: &mut Item, sc: &Spawn) -> Result<PaneId, String> {
    let mut ctx = spawn_context(item, sc)?;
    spawn::pane(core, &mut ctx)
}
/// spawn_relaunch: a dead pane's program started again in its place.
pub fn spawn_relaunch(
    core: &mut Core,
    item: &mut Item,
    s: SessionId,
    idx: u32,
    p: PaneId,
) -> Result<(), String> {
    spawn::relaunch(core, Some(item), s, idx, p)
}

// ------------------------------------------------------------------ window.c (S3)

pub fn push_zoom(core: &mut Core, t: TabId, always: bool, flag: bool) -> bool {
    otab::push_zoom(core, t, always, flag)
}
pub fn pop_zoom(core: &mut Core, t: TabId) -> bool {
    otab::pop_zoom(core, t)
}
pub fn zoom(core: &mut Core, p: PaneId) -> bool {
    otab::zoom(core, p).is_ok()
}
pub fn unzoom(core: &mut Core, t: TabId, notify: bool) -> bool {
    otab::unzoom(core, t, notify)
}
pub fn set_active_pane(core: &mut Core, t: TabId, p: PaneId, notify: bool) -> bool {
    otab::set_active_pane(core, t, p, notify)
}
pub fn redraw_active_switch(core: &mut Core, t: TabId, p: PaneId) {
    otab::redraw_active_switch(core, t, p)
}
pub fn pane_find_up(core: &Core, p: PaneId) -> Option<PaneId> {
    otab::pane_find_up(core, Some(p))
}
pub fn pane_find_down(core: &Core, p: PaneId) -> Option<PaneId> {
    otab::pane_find_down(core, Some(p))
}
pub fn pane_find_left(core: &Core, p: PaneId) -> Option<PaneId> {
    otab::pane_find_left(core, Some(p))
}
pub fn pane_find_right(core: &Core, p: PaneId) -> Option<PaneId> {
    otab::pane_find_right(core, Some(p))
}
pub fn pane_stack_remove(core: &mut Core, t: TabId, p: PaneId) {
    otab::pane_stack_remove(core, t, p)
}
pub fn pane_at_index(core: &Core, t: TabId, idx: u32) -> Option<PaneId> {
    otab::pane_at_index(core, t, idx)
}
pub fn pane_index(core: &Core, p: PaneId) -> Option<u32> {
    otab::pane_index(core, p)
}
pub fn lost_pane(core: &mut Core, t: TabId, p: PaneId) {
    otab::lost_pane(core, t, p)
}
/// window_remove_pane: out of its tab and destroyed.
pub fn remove_pane(core: &mut Core, t: TabId, p: PaneId) {
    otab::remove_pane(core, t, p)
}
pub fn pane_resize(core: &mut Core, p: PaneId, sx: u32, sy: u32) {
    opane::resize(core, p, sx, sy)
}
pub fn pane_send_resize(core: &mut Core, p: PaneId, sx: u32, sy: u32) {
    opane::send_resize(core, p, sx, sy)
}
pub fn pane_visible(core: &Core, p: PaneId) -> bool {
    opane::visible(core, p)
}
pub fn pane_destroy_ready(core: &Core, p: PaneId) -> bool {
    opane::destroy_ready(core, p)
}
pub fn reset_mode_all(core: &mut Core, p: PaneId) {
    opane::reset_mode_all(core, p)
}
/// window_pane_set_mode: false if the mode was set, true if the pane already had it.
pub fn set_mode(core: &mut Core, p: PaneId, mode: Box<dyn crate::ui::Mode>) -> bool {
    opane::set_mode(core, p, mode)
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
    opane::key(core, p, client, s, wl, key, mouse).is_ok()
}
/// window_pane_start_input: Ok(true) while the client's stdin is read into the pane (the
/// item waits: the C's 0), Ok(false) when there is nothing to read (the C's 1).
pub fn start_input(core: &mut Core, p: PaneId, item: &mut Item) -> Result<bool, String> {
    opane::start_input(core, p, item)
}
/// window_create.
pub fn tab_create(core: &mut Core, sx: u32, sy: u32, xpixel: u32, ypixel: u32) -> TabId {
    otab::create(core, sx, sy, xpixel, ypixel)
}
pub fn tab_set_name(core: &mut Core, t: TabId, name: &str) {
    otab::set_name(core, t, name)
}
pub fn tab_add_ref(core: &mut Core, t: TabId, from: &str) {
    otab::add_ref(core, t, from)
}
pub fn tab_remove_ref(core: &mut Core, t: TabId, from: &str) {
    otab::remove_ref(core, t, from)
}
/// default_window_name (names.c).
pub fn default_tab_name(core: &Core, t: TabId) -> String {
    names::default_name(core, t)
}
/// colour_palette_from_option: a pane's palette from its options, after it moved tab.
pub fn palette_from_option(core: &mut Core, p: PaneId) {
    crate::objects::needs::palette_init(core, p)
}
/// colour_palette_clear.
pub fn palette_clear(core: &mut Core, p: PaneId) {
    if let Some(wp) = core.panes.get_mut(&p) {
        wp.palette.clear();
    }
}
/// screen_set_title on the pane's base screen: whether it changed.
pub fn screen_set_title(core: &mut Core, p: PaneId, title: &str) -> bool {
    core.panes
        .get_mut(&p)
        .is_some_and(|wp| wp.base.set_title(title))
}
/// screen_reset_hyperlinks on the pane's current screen (wp->screen: its mode's, else its
/// own).
pub fn screen_reset_hyperlinks(core: &mut Core, p: PaneId) {
    if let Some(wp) = core.panes.get_mut(&p) {
        wp.base.reset_hyperlinks();
    }
}
/// A screen's hyperlinks, for grid_string_cells (s->hyperlinks).
pub fn screen_hyperlinks(screen: &crate::screen::Screen) -> Option<&crate::screen::Hyperlinks> {
    screen.hyperlinks.as_ref()
}

// ------------------------------------------------------------------ layout*.c (S3)

/// layout_split_pane; a size of -1 is none.
pub fn layout_split_pane(
    core: &mut Core,
    p: PaneId,
    kind: LayoutType,
    size: i32,
    flags: u32,
) -> Option<CellId> {
    olayout::split_pane(core, p, kind, (size >= 0).then_some(size), flags)
}
pub fn layout_close_pane(core: &mut Core, p: PaneId) {
    olayout::close_pane(core, p)
}
pub fn layout_assign_pane(core: &mut Core, t: TabId, lc: CellId, p: PaneId, do_not_resize: bool) {
    olayout::assign_pane(core, t, lc, p, do_not_resize)
}
pub fn layout_fix_panes(core: &mut Core, t: TabId) {
    olayout::fix_panes(core, t, None)
}
pub fn layout_init(core: &mut Core, t: TabId, p: PaneId) {
    olayout::init(core, t, p)
}
pub fn layout_resize_pane_to(core: &mut Core, p: PaneId, kind: LayoutType, size: u32) {
    olayout::resize_pane_to(core, p, kind, size)
}
pub fn layout_resize_pane(
    core: &mut Core,
    p: PaneId,
    kind: LayoutType,
    change: i32,
    opposite: bool,
) {
    olayout::resize_pane(core, p, kind, change, opposite)
}
pub fn layout_resize_layout(
    core: &mut Core,
    t: TabId,
    lc: CellId,
    kind: LayoutType,
    change: i32,
    opposite: bool,
) {
    olayout::resize_layout(core, t, lc, kind, change, opposite)
}
/// layout_search_by_border from the tab's root.
pub fn layout_search_by_border(core: &Core, t: TabId, x: u32, y: u32) -> Option<CellId> {
    let root = core.tab(t)?.layout.root?;
    olayout::search_by_border(core, t, root, x, y)
}
pub fn layout_spread_out(core: &mut Core, p: PaneId) {
    olayout::spread_out(core, p)
}
/// layout_set_lookup: a preset layout's number.
pub fn layout_set_lookup(name: &str) -> Option<i32> {
    layout_set::lookup(name).map(|n| n as i32)
}
pub fn layout_set_select(core: &mut Core, t: TabId, layout: i32) -> i32 {
    layout_set::select(core, t, layout as u32) as i32
}
pub fn layout_set_next(core: &mut Core, t: TabId) -> i32 {
    layout_set::next(core, t) as i32
}
pub fn layout_set_previous(core: &mut Core, t: TabId) -> i32 {
    layout_set::previous(core, t) as i32
}
/// layout_dump: the tab's layout as layout-custom text.
pub fn layout_dump(core: &Core, t: TabId) -> Option<String> {
    let root = core.tab(t)?.layout.root?;
    layout_custom::dump(core, t, root)
}
/// layout_parse: a custom layout applied to the tab.
pub fn layout_parse(core: &mut Core, t: TabId, layout: &str) -> Result<(), String> {
    layout_custom::parse(core, t, layout)
}
/// recalculate_sizes (resize.c).
pub fn recalculate_sizes(core: &mut Core) {
    resize::recalculate_sizes(core)
}
/// recalculate_size (resize.c): one tab's size, now if `now`.
pub fn recalculate_size(core: &mut Core, t: TabId, now: bool) {
    resize::recalculate_size(core, t, now)
}
/// default_window_size (resize.c) for a size kind (tab-size's values).
pub fn default_tab_size(
    core: &Core,
    client: Option<ClientId>,
    s: SessionId,
    t: TabId,
    kind: i64,
    current: (u32, u32),
) -> (u32, u32) {
    let (sx, sy, _, _) = resize::default_window_size(core, client, s, Some(t), Some(kind));
    let _ = current;
    (sx, sy)
}

// ------------------------------------------------------------------ session.c, winlink (S3)

/// session_set_current: 0 when the winlink became current, 1 when it already was.
pub fn session_set_current(core: &mut Core, s: SessionId, idx: u32) -> i32 {
    osession::set_current(core, s, Some(idx))
}
/// session_is_linked: the tab is in another session too.
pub fn session_is_linked(core: &Core, s: SessionId, t: TabId) -> bool {
    osession::is_linked(core, s, t)
}
/// environ_update(s->options, c->environ, s->environ): the session's update-environment
/// variables taken from the client's environment.
pub fn environment_update_from_client(core: &mut Core, s: SessionId, c: ClientId) {
    let patterns: Vec<String> = match crate::options::get_item(
        core,
        crate::options::Place::Session(s),
        "update-environment",
    ) {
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
    let Some(src) = core.client(c).map(|c| c.environment.clone()) else {
        return;
    };
    crate::objects::environment::update(
        core,
        &patterns,
        &src,
        crate::objects::environment::Which::Session(s),
    );
}
pub fn session_select(core: &mut Core, s: SessionId, idx: u32) -> i32 {
    osession::select(core, s, idx)
}
pub fn session_next(core: &mut Core, s: SessionId, alert: bool) -> i32 {
    osession::next(core, s, alert)
}
pub fn session_previous(core: &mut Core, s: SessionId, alert: bool) -> i32 {
    osession::previous(core, s, alert)
}
pub fn session_last(core: &mut Core, s: SessionId) -> i32 {
    osession::last(core, s)
}
/// session_attach: the winlink's index, or why not.
pub fn session_attach(core: &mut Core, s: SessionId, t: TabId, idx: i32) -> Result<u32, String> {
    osession::attach(core, s, t, idx)
}
pub fn session_has(core: &Core, s: SessionId, t: TabId) -> bool {
    osession::has(core, s, t)
}
pub fn session_group_contains(core: &Core, s: SessionId) -> Option<String> {
    osession::group_contains(core, s)
}
pub fn session_group_synchronize_from(core: &mut Core, s: SessionId) {
    osession::group_synchronize_from(core, s)
}
pub fn session_renumber_windows(core: &mut Core, s: SessionId) {
    osession::renumber_windows(core, s)
}
/// winlink_shuffle_up: the free index after (or at) the winlink, or -1.
pub fn winlink_shuffle_up(core: &mut Core, s: SessionId, idx: u32, before: bool) -> i32 {
    winlink::shuffle_up(core, s, Some(idx), before).map_or(-1, |i| i as i32)
}
/// winlink_find_by_window: the first index of the tab in the session.
pub fn winlink_find_by_tab(core: &Core, s: SessionId, t: TabId) -> Option<u32> {
    winlink::find_by_tab(core.session(s)?, t)
}

// ------------------------------------------------------------------ session-set.c (S10)

/// session_set_reopen: the actions that bring back the tab closed last (and on each call
/// the one before it), shown on the client if `show`; why not.
pub fn session_set_reopen(
    core: &mut Core,
    show: bool,
) -> Result<Vec<crate::keys::bindings::Action>, String> {
    crate::restore::set::reopen(core, show)
}

// ------------------------------------------------------------------ cmd-queue.c (S5)

/// Runs actions right after the item, with its state (cmdq_insert_after).
pub fn insert_after(core: &mut Core, item: &Item, actions: Vec<crate::keys::bindings::Action>) {
    crate::command::queue::Queue::insert_after(core, item, actions)
}

// ------------------------------------------------------------------ format.c (S4), fields.c (R2), sort.c (S3)

/// format_expand of a list command's template or filter, with the list's `#{line}` (its
/// count, format_add(ft, "line", ...)) added to the object's own variables.
pub fn format_with_line(
    core: &Core,
    ctx: &crate::format::Context,
    line: usize,
    template: &str,
) -> String {
    crate::format::expand_with(core, ctx, &[("line", line.to_string())], template)
}
/// answer_add_record: the List's fields of one object, as a tool's record.
pub fn record(
    core: &Core,
    ctx: &crate::format::Context,
    fields: &[at_language::FieldRef],
) -> at_language::Record {
    let wl = ctx
        .session
        .zip(ctx.tab)
        .and_then(|(s, t)| winlink_find_by_tab(core, s, t).map(|i| (s, i)));
    let tree =
        crate::format::Tree::with_defaults(core, None, ctx.client, ctx.session, wl, ctx.pane);
    crate::command::answer::record_of(&tree, fields)
}
/// A list's order (-O) and -r (struct sort_criteria).
pub struct SortOrder {
    pub name: String,
    pub reversed: bool,
}
fn criteria(order: &SortOrder) -> crate::objects::sort::Criteria {
    let name = (!order.name.is_empty()).then_some(order.name.as_str());
    crate::objects::sort::Criteria {
        order: crate::objects::sort::order_from_string(name),
        reversed: order.reversed,
        order_seq: Vec::new(),
    }
}
/// sort_get_panes_window: the tab's panes in the order.
pub fn sort_panes(core: &Core, t: TabId, order: &SortOrder) -> Result<Vec<PaneId>, String> {
    Ok(crate::objects::sort::panes_tab(core, t, &criteria(order)))
}
/// sort_get_winlinks (every session, `s` None) or sort_get_winlinks_session.
pub fn sort_winlinks(
    core: &Core,
    s: Option<SessionId>,
    order: &SortOrder,
) -> Result<Vec<(SessionId, u32)>, String> {
    let crit = criteria(order);
    Ok(match s {
        None => crate::objects::sort::winlinks(core, &crit),
        Some(s) => crate::objects::sort::winlinks_session(core, s, &crit),
    })
}

// ------------------------------------------------------------------ notify.c (S3)

pub fn notify_tab(core: &mut Core, name: &str, t: TabId) {
    notify::tab(core, name, t)
}
pub fn notify_pane(core: &mut Core, name: &str, p: PaneId) {
    notify::pane(core, name, p)
}
pub fn notify_session_tab(core: &mut Core, name: &str, s: SessionId, t: TabId) {
    notify::session_tab(core, name, s, t)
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
pub fn client_set_overlay(
    core: &mut Core,
    c: ClientId,
    delay: u32,
    overlay: Box<dyn crate::server::client::Overlay>,
) {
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
    crate::tty::life::window_bigger(core, c)
}
/// Whether the client's terminal takes a clipboard: started, not a control client, and
/// its terminal has Ms.
pub fn client_has_clipboard(core: &Core, c: ClientId) -> bool {
    let Some(cl) = core.client(c) else {
        return false;
    };
    cl.flags & client_flag::CONTROL == 0
        && cl.tty.flags & crate::tty::flags::STARTED != 0
        && cl
            .tty
            .term
            .as_ref()
            .is_some_and(|t| t.has(crate::draw::TermCode::Ms))
}
/// tty_set_selection: the text on the client's terminal clipboard (OSC 52).
pub fn client_set_selection(core: &mut Core, c: ClientId, text: &str) {
    crate::tty::life::set_selection(core, c, "", text.as_bytes())
}
/// The client's view of its tab (tty_window_offset) and its status line's place
/// (screen_redraw_ctx's statustop and statuslines).
pub fn client_view(core: &Core, c: ClientId) -> super::pane::View {
    let (_, ox, oy, sx, sy) = crate::tty::life::window_offset(core, c);
    let statuslines = crate::ui::status::line_size(core, c);
    let statustop = crate::ui::status::at_line(core, c) == 0 && statuslines != 0;
    super::pane::View {
        ox,
        oy,
        sx,
        sy,
        statustop,
        statuslines,
    }
}
/// Text at a cell of the client's terminal in foreground `fg` (tty_attributes, tty_cursor,
/// tty_putn), as an overlay draws.
pub fn client_draw_text(core: &mut Core, c: ClientId, x: u32, y: u32, text: &str, fg: i32) {
    let Some(mut t) = crate::tty::out::T::new(core, c) else {
        return;
    };
    let mut gc = crate::screen::grid::DEFAULT_CELL;
    gc.fg = fg;
    t.attributes(&gc, &crate::screen::grid::DEFAULT_CELL, None, None);
    t.cursor(x, y);
    t.putn(text.as_bytes(), text.len() as u32);
}
/// A blank cell of background `bg` (tty_putc ' ' under the colour as background).
pub fn client_draw_block(core: &mut Core, c: ClientId, x: u32, y: u32, bg: i32) {
    let Some(mut t) = crate::tty::out::T::new(core, c) else {
        return;
    };
    let mut gc = crate::screen::grid::DEFAULT_CELL;
    gc.bg = bg;
    t.attributes(&gc, &crate::screen::grid::DEFAULT_CELL, None, None);
    t.cursor(x, y);
    t.putc(b' ');
}
/// The cursor home after an overlay drew (tty_cursor(tty, 0, 0)).
pub fn client_draw_home(core: &mut Core, c: ClientId) {
    crate::tty::life::cursor(core, c, 0, 0)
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
pub fn find_client(
    core: &Core,
    item: &mut Item,
    target: Option<&at_language::Target>,
    quiet: bool,
) -> Option<ClientId> {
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
    let facts = crate::command::queue::HookFacts {
        hook: name.to_string(),
        ..Default::default()
    };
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

/// Runs an action for a client with `found` as its target (cmdq_append of a command list).
pub fn run_for_client(
    core: &mut Core,
    c: ClientId,
    found: Found,
    action: crate::keys::bindings::Action,
) {
    let origin = crate::command::queue::Origin {
        current: found,
        ..Default::default()
    };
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
        answer: Some(at_language::answer::Answer::NewPane(
            at_language::NewPaneAnswer { pane },
        )),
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
    item.answer(at_language::Answer {
        answer: Some(at_language::answer::Answer::TabNew(tab_new)),
    });
    true
}
/// The captured text as lines (server_tool_captured): the last newline dropped, then each
/// line; an empty capture none.
pub fn captured_lines(buf: &[u8]) -> Vec<String> {
    let buf = buf.strip_suffix(b"\n").unwrap_or(buf);
    if buf.is_empty() {
        return Vec::new();
    }
    buf.split(|&b| b == b'\n')
        .map(|l| String::from_utf8_lossy(l).into_owned())
        .collect()
}
/// answer_captured: a tool asked; its answer is the lines. True when answered.
pub fn answer_captured(core: &Core, item: &mut Item, buf: &[u8]) -> bool {
    if !item.answer_wanted(core) {
        return false;
    }
    let lines = captured_lines(buf)
        .into_iter()
        .map(|text| at_language::CapturedLine { text })
        .collect();
    let captured = at_language::Captured {
        lines,
        ..Default::default()
    };
    item.answer(at_language::Answer {
        answer: Some(at_language::answer::Answer::Captured(captured)),
    });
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
pub fn option_value_check(
    entry: &'static crate::options::OptionEntry,
    value: &str,
) -> Result<(), String> {
    // options_from_string's checks, on the value alone: nothing is set (the C set it on
    // options it then threw away).
    use crate::options::{seams as oseams, OptionType};
    match entry.kind {
        OptionType::String => {
            if let Some(pattern) = entry.pattern {
                if !crate::objects::fnmatch(pattern, value, false) {
                    return Err(format!("value is invalid: {value}"));
                }
            }
            if entry.flags & crate::options::IS_STYLE != 0
                && !value.contains("#{")
                && !oseams::style_parses(value)
            {
                return Err(format!("invalid style: {value}"));
            }
            Ok(())
        }
        OptionType::Number => crate::options::strtonum(value, entry.minimum, entry.maximum)
            .map(|_| ())
            .map_err(|errstr| format!("value is {errstr}: {value}")),
        OptionType::Key => oseams::key_from_name(value)
            .map(|_| ())
            .ok_or_else(|| format!("bad key: {value}")),
        OptionType::Colour => match oseams::colour_from_string(value) {
            -1 => Err(format!("bad colour: {value}")),
            _ => Ok(()),
        },
        OptionType::Flag => {
            let ok = value.is_empty()
                || ["1", "0"].contains(&value)
                || ["on", "yes", "off", "no"]
                    .iter()
                    .any(|v| value.eq_ignore_ascii_case(v));
            if ok {
                Ok(())
            } else {
                Err(format!("bad value: {value}"))
            }
        }
        OptionType::Choice => {
            if value.is_empty() {
                Ok(())
            } else {
                crate::options::find_choice(entry, value).map(|_| ())
            }
        }
        OptionType::Command => oseams::parse_commands(value).map(|_| ()),
    }
}
/// style_parse over the default cell: whether a style parses.
pub fn style_parses(style: &str) -> bool {
    crate::screen::style::style_parses(style)
}

// ------------------------------------------------------------------ window-copy.c (S8a), window-clock.c (S8b)

/// window_clock_mode over the pane, None if it has gone.
pub fn clock_mode(core: &mut Core, p: PaneId) -> Option<Box<dyn crate::ui::Mode>> {
    crate::ui::clock::Clock::start(core, p)
}
/// window_copy_mode over `p`, its text from `source`; -e leaves at the bottom, -H hides
/// the position.
pub fn copy_mode(
    core: &Core,
    p: PaneId,
    source: PaneId,
    scroll_exit: bool,
    hide_position: bool,
) -> Box<dyn crate::ui::Mode> {
    Box::new(crate::ui::copy::CopyMode::init_copy(
        core,
        p,
        source,
        scroll_exit,
        hide_position,
    ))
}
pub fn copy_start_drag(core: &mut Core, c: Option<ClientId>, m: &crate::keys::Mouse) {
    crate::ui::copy::start_drag(core, c, m)
}
pub fn copy_pageup(core: &mut Core, p: PaneId) {
    crate::ui::copy::pageup(core, p, false)
}
pub fn copy_pagedown(core: &mut Core, p: PaneId, exit_at_bottom: bool) {
    crate::ui::copy::pagedown(core, p, false, exit_at_bottom)
}
pub fn copy_scroll(core: &mut Core, p: PaneId, mpos: i32, y: u32, exit_at_bottom: bool) {
    crate::ui::copy::scroll(core, p, mpos, y, exit_at_bottom)
}
/// The pane's mode's key table (wme->mode->key_table), if it has one.
pub fn mode_key_table(core: &Core, p: PaneId) -> Option<&'static str> {
    core.pane(p)?.modes.first()?.key_table(core)
}
/// Sets a count for the mode's next command (wme->prefix, send-keys -N with no keys):
/// false if its mode takes no commands. Copy mode is the one that does.
pub fn mode_set_prefix(core: &mut Core, p: PaneId, n: u32) -> bool {
    crate::ui::copy::with(core, p, |m, _| {
        m.prefix = n;
        ((), false)
    })
    .is_some()
}
/// Runs a command in the pane's mode (send-keys -X): taken out of the pane while it runs,
/// put back unless it left (then the mode is reset, window_pane_reset_mode). NotInMode if
/// the pane has no mode or its mode takes none.
pub fn mode_command(
    core: &mut Core,
    p: PaneId,
    cmd: &crate::ui::ModeCommand,
) -> crate::ui::ModeAction {
    use crate::ui::ModeAction;
    let Some(mut mode) = core
        .panes
        .get_mut(&p)
        .and_then(|wp| (!wp.modes.is_empty()).then(|| wp.modes.remove(0)))
    else {
        return ModeAction::NotInMode;
    };
    let action = mode.command(core, cmd);
    if let Some(wp) = core.panes.get_mut(&p) {
        wp.modes.insert(0, mode);
    }
    if action == ModeAction::Leave {
        opane::reset_mode(core, p);
    }
    action
}
/// The screen the pane's mode shows (wme->mode->get_screen), if it has one.
pub fn mode_screen(core: &Core, p: PaneId) -> Option<&crate::screen::Screen> {
    core.pane(p)?.modes.first().map(|m| m.screen())
}
/// window_clock_table: whether a big digit's cell (row, col) is filled, as the clock draws
/// it (its layout of the one digit on a screen just big enough).
pub fn clock_digit(digit: usize, row: usize, col: usize) -> bool {
    match crate::ui::clock::layout(6, 6, &digit.to_string()) {
        Ok(cells) => cells.contains(&(col as u32, row as u32)),
        Err(_) => false,
    }
}

// ------------------------------------------------------------------ input.c (S2)

/// input_reset(wp->ictx, 1): the parser and the screen reset.
pub fn input_reset(core: &mut Core, p: PaneId) {
    crate::input::pane::reset_pane(core, p, true)
}
/// input_pending: what the parser holds back, unparsed.
pub fn input_pending(core: &Core, p: PaneId) -> Option<Vec<u8>> {
    core.pane(p)?
        .input
        .as_ref()
        .map(|ictx| ictx.pending().to_vec())
}
/// input_parse_buffer: bytes drawn into the pane as if its program wrote them.
pub fn input_parse_buffer(core: &mut Core, p: PaneId, bytes: &[u8]) {
    crate::input::InputParser::parse(core, p, bytes)
}

// ------------------------------------------------------------------ server-upgrade.c (S10/R5)

/// server_upgrade_export_pane.
pub fn export_pane(core: &mut Core, p: PaneId, server_pid: u32, file: &str) -> Result<(), String> {
    crate::restore::upgrade::export_pane(core, p, server_pid, file)
}
/// server_upgrade_import_pane.
pub fn import_pane(core: &mut Core, p: PaneId, file: &str) -> Result<(), String> {
    crate::restore::upgrade::import_pane(core, p, file)
}

// ------------------------------------------------------------------ job.c (S3), platform (P1)

/// pipe-pane's process: `command` through the shell, with the session's environment (S3's
/// job; the C's socketpair and fork, or win32_process_spawn). What the pane's program writes
/// reaches it while it is the pane's pipe (window_pane_read_callback, objects::pane::output);
/// with `input`, what it writes goes to the pane's program, else it is dropped. The job's
/// number.
///
/// Without `output` the pane's output doesn't reach it (S3's `Pane::pipe_output`), where
/// the C gave it /dev/null for its standard input.
pub fn pipe_start(
    core: &mut Core,
    p: PaneId,
    s: SessionId,
    command: &str,
    input: bool,
    output: bool,
) -> Result<u32, String> {
    use crate::objects::job;
    if let Some(wp) = core.panes.get_mut(&p) {
        wp.pipe_output = output;
    }
    let run = job::Run {
        cmd: Some(command.to_string()),
        argv: Vec::new(),
        environment: None,
        session: Some(s),
        cwd: None,
        // On Windows the C started the line itself (win32_process_spawn), with no shell.
        flags: job::JOB_NOSHELL,
        sx: 0,
        sy: 0,
        stdio: None,
    };
    // cmd_pipe_pane_read_callback: what it wrote, into the pane, or dropped without -I.
    let update: job::JobCallback = Box::new(move |core: &mut Core, id: u32| {
        let data = job::take_input(core, id);
        crate::objects::log_debug(&format!("%{} pipe read {}", p.0, data.len()));
        if input {
            opane::write(core, p, &data);
        }
        if opane::destroy_ready(core, p) {
            fns::destroy_pane(core, p, true);
        }
    });
    // cmd_pipe_pane_error_callback: its end closes the pipe.
    let complete: job::JobCallback = Box::new(move |core: &mut Core, id: u32| {
        crate::objects::log_debug(&format!("%{} pipe error", p.0));
        if let Some(wp) = core.panes.get_mut(&p) {
            if wp.pipe == Some(id) {
                wp.pipe = None;
            }
        }
        if opane::destroy_ready(core, p) {
            fns::destroy_pane(core, p, true);
        }
    });
    job::run(core, run, Some(update), Some(complete)).ok_or_else(|| "spawn error".to_string())
}
/// Ends a pane's pipe (bufferevent_free and close of wp->pipe_fd).
pub fn pipe_close(core: &mut Core, p: PaneId, id: u32) {
    let _ = p;
    crate::objects::job::free(core, id);
}

// ------------------------------------------------------------------ the Linux pane adopt (P1)

/// What pidfd_getfd gave: the terminal (read on its own thread like a spawned pane's), its
/// name, and its size.
pub struct AdoptedTerminal {
    pub pty: ordos_platform::pty::Pty,
    pub tty: String,
    pub size: Option<(u32, u32)>,
}
/// pidfd_open and pidfd_getfd: a copy of another server's terminal descriptor, made close
/// on exec, read for the pane as Pty::open's are; why not, as the C words it ("server N:
/// ...", "fd F of server N: ...", "fd F of server N is not a terminal").
pub fn adopt_terminal(
    core: &Core,
    p: PaneId,
    server_pid: u32,
    fd: u32,
) -> Result<AdoptedTerminal, String> {
    #[cfg(target_os = "linux")]
    {
        let source = crate::ids::Source::Pane(p).encode();
        let a = ordos_platform::pty::Pty::adopt(source, server_pid, fd, core.reactor.sender())?;
        Ok(AdoptedTerminal {
            pty: a.pty,
            tty: a.tty,
            size: a.size.map(|(c, r)| (c as u32, r as u32)),
        })
    }
    #[cfg(not(target_os = "linux"))]
    {
        let _ = (core, p, server_pid, fd);
        Err("pane adopt is only on Linux".to_string())
    }
}
/// The pane lets go of its own terminal (its program gets a hangup and its exit matches no
/// pane once the pid is the adopted one) and takes the adopted one: its parser, screen and
/// flags as a new program's (screen_reinit, window_pane_set_event's input_init).
pub fn pane_take_terminal(core: &mut Core, p: PaneId, term: AdoptedTerminal, pid: u32) {
    use crate::objects::pane::{PANE_DREW, PANE_EXITED, PANE_STATUSDRAWN, PANE_STATUSREADY};
    let Some(wp) = core.panes.get_mut(&p) else {
        return;
    };
    if let Some(mut old) = wp.pty.take() {
        old.close();
    }
    wp.input = None;
    let mut pty = term.pty;
    pty.set_pid(pid);
    wp.pty = Some(pty);
    wp.pid = Some(pid);
    wp.tty = term.tty;
    wp.flags &= !(PANE_EXITED | PANE_STATUSREADY | PANE_STATUSDRAWN | PANE_DREW);
    wp.base.reinit();
    wp.input = Some(crate::objects::needs::input_init(p));
}
