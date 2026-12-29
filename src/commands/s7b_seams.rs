//! Every call S7b's commands (session, client, buffer, message, menu, popup, picker, palette)
//! make into another area, in one place, as S4's options/seams.rs does: the C called these
//! directly (session.c, spawn.c, server-client.c, server-fn.c, file.c, status.c, popup.c,
//! menu.c, tty.c, session-set.c, ...). Each says whose it is; one still `todo!` is an area that
//! hasn't landed on ord-45-rust yet, and is switched to that area's function when it does.
//! Constants copied from tmux.h are the owning area's to define; each says whose.

use crate::command::queue::Item;
use crate::core::Core;
use crate::ids::*;
use crate::keys::bindings::Action;
use std::time::SystemTime;

/// A client's flags (CLIENT_* in tmux.h): S6's, on `server::client::Client::flags`.
pub mod client_flags {
    pub const EXIT: u64 = 0x4;
    pub const SUSPENDED: u64 = 0x40;
    pub const ATTACHED: u64 = 0x80;
    pub const DEAD: u64 = 0x200;
    pub const READONLY: u64 = 0x800;
    pub const CONTROL: u64 = 0x2000;
    pub const FOCUSED: u64 = 0x8000;
    pub const IGNORESIZE: u64 = 0x20000;
    pub const STATUSFORCE: u64 = 0x80000;
    pub const SIZECHANGED: u64 = 0x400000;
    /// A tool's connection (server-tool.c): it has no screen.
    pub const TOOL: u64 = 0x200_0000_0000;
}

/// The screen's bracketed-paste mode (MODE_BRACKETPASTE): S1's, on `Screen::mode`.
pub const MODE_BRACKETPASTE: u32 = 0x400;

/// A run of commands repeats a key (CMDQ_STATE_REPEAT): S5's, in `Origin::flags`.
pub const STATE_REPEAT: u32 = 0x1;

/// How a popup closes (POPUP_*): S8b's.
pub mod popup_flags {
    pub const CLOSEEXIT: i32 = 0x1;
    pub const CLOSEEXITZERO: i32 = 0x2;
    pub const CLOSEANYKEY: i32 = 0x8;
    pub const CLOSEEXITCANCEL: i32 = 0x10;
}

/// A menu's flags (MENU_*): S8b's.
pub mod menu_flags {
    pub const NOMOUSE: i32 = 0x1;
    pub const STAYOPEN: i32 = 0x4;
}

/// A box's lines (enum box_lines): the default is the option's, -1; S8b's.
pub const BOX_LINES_DEFAULT: i32 = -1;
pub const BOX_LINES_NONE: i32 = 6;

// ------------------------------------------------------------------ S3: objects

/// A name a session may have, or None (session_check_name: no colon or dot, not empty).
pub fn session_check_name(name: &str) -> Option<String> {
    crate::objects::session::check_name(name)
}

/// The session of a name (session_find).
pub fn session_find(core: &Core, name: &str) -> Option<SessionId> {
    core.sessions
        .values()
        .find(|s| s.name == name)
        .map(|s| s.id)
}

/// The group a session is in (session_group_contains).
pub fn session_group_of(core: &Core, s: SessionId) -> Option<String> {
    core.objects
        .groups
        .iter()
        .find(|(_, members)| members.contains(&s))
        .map(|(name, _)| name.clone())
}

/// Puts a session in a group, made if new (session_group_new, session_group_add).
pub fn session_group_add(core: &mut Core, group: &str, s: SessionId) {
    let group = crate::objects::session::group_new(core, group);
    crate::objects::session::group_add(core, &group, s)
}

/// Makes a session's tabs its group's (session_group_synchronize_to).
pub fn session_group_synchronize_to(core: &mut Core, s: SessionId) {
    crate::objects::session::group_synchronize_to(core, s)
}

/// A new session (session_create): its group prefix or name, folder, environment, its own
/// options (`default-size` when given) and the terminal settings it was made from.
pub fn session_create(
    core: &mut Core,
    prefix: Option<&str>,
    name: Option<&str>,
    cwd: &str,
    environment: crate::objects::Environment,
    default_size: Option<(u32, u32)>,
    tio: Option<Vec<u8>>,
) -> SessionId {
    // cmd_new_session's own options: default-size set on them when given.
    let s = crate::objects::session::create(
        core,
        prefix,
        name,
        cwd,
        environment,
        crate::options::Options::new(),
        tio,
    );
    if let Some((sx, sy)) = default_size {
        crate::options::set_string(
            core,
            crate::options::Place::Session(s),
            "default-size",
            false,
            &format!("{sx}x{sy}"),
        );
    }
    s
}

/// Ends a session (session_destroy), told as session-closed when `notify`.
pub fn session_destroy(core: &mut Core, s: SessionId, notify: bool, from: &str) {
    crate::objects::session::destroy(core, s, notify, from)
}

/// Makes a winlink current (session_select).
pub fn session_select(core: &mut Core, s: SessionId, idx: u32) {
    crate::objects::session::select(core, s, idx);
}

/// Makes a winlink current without the select hooks (session_set_current).
pub fn session_set_current(core: &mut Core, s: SessionId, idx: u32) {
    crate::objects::session::set_current(core, s, Some(idx));
}

/// The next or previous session in an order (session_next_session, session_previous_session).
pub fn session_next(
    core: &Core,
    s: Option<SessionId>,
    order: Option<&str>,
    reversed: bool,
    previous: bool,
) -> Option<SessionId> {
    use crate::objects::{session, sort};
    let s = s?;
    let crit = sort::Criteria::new(sort::order_from_string(order), reversed);
    if previous {
        session::previous_session(core, s, &crit)
    } else {
        session::next_session(core, s, &crit)
    }
}

/// A new session's first tab (spawn_window with idx -1): its client to size it from, name,
/// program and folder; the error's cause on failure.
pub fn spawn_first_tab(
    core: &mut Core,
    item: &Item,
    s: SessionId,
    tc: Option<ClientId>,
    name: Option<&str>,
    program: Option<&at_language::Program>,
    cwd: Option<&str>,
) -> Result<(), String> {
    use crate::objects::spawn;
    let mut sc = spawn::Context::new(s);
    sc.client = item.client;
    sc.target_session = item.target.session;
    sc.command = "session new".into();
    sc.tc = tc;
    sc.name = name.map(str::to_string);
    sc.argv = program.map(|p| p.argv.clone()).unwrap_or_default();
    sc.idx = -1;
    sc.cwd = cwd.map(str::to_string);
    spawn::window(core, &mut sc).map(|_| ())
}

/// window_set_active_pane with notify.
pub fn tab_set_active_pane(core: &mut Core, tab: TabId, pane: PaneId) {
    crate::objects::tab::set_active_pane(core, tab, pane, true);
}

/// window_push_zoom: whether it unzoomed.
pub fn tab_push_zoom(core: &mut Core, tab: TabId, keep: bool) -> bool {
    crate::objects::tab::push_zoom(core, tab, false, keep)
}

/// window_pop_zoom: whether it zoomed again.
pub fn tab_pop_zoom(core: &mut Core, tab: TabId) -> bool {
    crate::objects::tab::pop_zoom(core, tab)
}

/// window_redraw_active_switch.
pub fn tab_redraw_active_switch(core: &mut Core, tab: TabId, pane: PaneId) {
    crate::objects::tab::redraw_active_switch(core, tab, pane)
}

/// notify_session.
pub fn notify_session(core: &mut Core, name: &str, s: SessionId) {
    crate::objects::notify::session(core, name, s)
}

/// notify_client.
pub fn notify_client(core: &mut Core, name: &str, c: ClientId) {
    crate::objects::notify::client(core, name, c)
}

/// Sessions in an order (sort_get_sessions with sort_order_from_string's names).
pub fn sort_sessions(core: &Core, order: Option<&str>, reversed: bool) -> Vec<SessionId> {
    use crate::objects::sort;
    sort::sessions(
        core,
        &sort::Criteria::new(sort::order_from_string(order), reversed),
    )
}

/// Clients in an order (sort_get_clients).
pub fn sort_clients(core: &Core, order: Option<&str>, reversed: bool) -> Vec<ClientId> {
    use crate::objects::sort;
    sort::clients(
        core,
        &sort::Criteria::new(sort::order_from_string(order), reversed),
    )
}

/// Paste buffers' names in an order (sort_get_buffers).
pub fn sort_buffers(core: &Core, order: Option<&str>, reversed: bool) -> Vec<String> {
    use crate::objects::sort;
    sort::buffers(
        core,
        &sort::Criteria::new(sort::order_from_string(order), reversed),
    )
    .into_iter()
    .map(|pb| pb.name.clone())
    .collect()
}

/// Whether a client is a hook's program's holding the queue (job_holds_queue).
pub fn job_holds_queue(core: &Core, c: ClientId) -> bool {
    let environment = core.clients.get(&c).map(|cl| &cl.environment);
    crate::objects::job::holds_queue(core, environment)
}

/// The jobs' summary lines (job_print_summary), with an empty line first when `blank`.
pub fn job_summary(core: &Core, blank: bool) -> Vec<String> {
    crate::objects::job::summary(core, blank)
}

/// recalculate_sizes, and recalculate_sizes_now(1).
pub fn recalculate_sizes(core: &mut Core, now: bool) {
    crate::objects::resize::recalculate_sizes_now(core, now)
}

/// Writes bytes to a pane's program (bufferevent_write(wp->event)).
pub fn pane_write(core: &mut Core, pane: PaneId, data: &[u8]) {
    crate::objects::pane::write(core, pane, data)
}

/// Gives an empty pane input to show (window_pane_start_input with the input the command
/// role read): Ok(true) when the pane isn't empty and nothing was done.
pub fn pane_start_input(core: &mut Core, pane: PaneId, data: &[u8]) -> Result<bool, String> {
    // window_pane_start_input with its callback (window_pane_input_callback): the command
    // role read the input itself and sent it in the request, so it is drawn here at once.
    let empty = core
        .pane(pane)
        .is_some_and(|p| p.flags & crate::objects::pane::PANE_EMPTY != 0);
    if !empty {
        return Err("pane is not empty".into());
    }
    crate::input::InputParser::parse(core, pane, data);
    Ok(false)
}

/// environ_update: the variables `update-environment` (at `place`) names, from a client's
/// environment into a session's.
pub fn environment_update(
    core: &mut Core,
    place: crate::options::Place,
    c: ClientId,
    s: SessionId,
) {
    use crate::objects::environment::{self, Which};
    let session = match place {
        crate::options::Place::Session(s) => Some(s),
        _ => None,
    };
    let patterns = crate::objects::opts::session_array(core, session, "update-environment");
    let Some(src) = core.clients.get(&c).map(|cl| cl.environment.clone()) else {
        return;
    };
    environment::update(core, &patterns, &src, Which::Session(s))
}

/// A new session's environment: `update-environment`'s variables from a client's
/// (environ_update into a new environ).
pub fn client_environment_for_new(core: &Core, c: ClientId) -> crate::objects::Environment {
    // environ_update(global_s_options, c->environ, env) into a new environment.
    let mut env = crate::objects::Environment::new();
    let Some(src) = core.client(c).map(|cl| &cl.environment) else {
        return env;
    };
    for pattern in crate::objects::opts::session_array(core, None, "update-environment") {
        let mut found = false;
        for e in src
            .iter()
            .filter(|e| crate::objects::fnmatch(&pattern, &e.name, false))
        {
            env.set(&e.name, 0, e.value.as_deref().unwrap_or(""));
            found = true;
        }
        if !found {
            env.clear(&pattern);
        }
    }
    env
}

// ------------------------------------------------------------------ S4: formats

/// format_true: not empty and not "0".
pub fn format_true(s: &str) -> bool {
    !s.is_empty() && s != "0"
}

/// A format expanded with extra variables (format_add), as format_expand or, with `time`,
/// format_expand_time; `verbose` is FORMAT_VERBOSE.
pub fn format_expand_with(
    core: &Core,
    ctx: &crate::format::Context,
    vars: &[(&str, String)],
    template: &str,
    time: bool,
    verbose: bool,
) -> String {
    if vars.is_empty() && !time && !verbose {
        return crate::format::expand(core, ctx, template);
    }
    let ft = format_tree(core, ctx, vars, verbose);
    if time {
        ft.expand_time(template)
    } else {
        ft.expand(template)
    }
}

/// Every variable a format of this context has, name and value (format_each).
pub fn format_each(
    core: &Core,
    ctx: &crate::format::Context,
    verbose: bool,
) -> Vec<(String, String)> {
    let mut each = Vec::new();
    format_tree(core, ctx, &[], verbose).each(|k, v| each.push((k.to_string(), v.to_string())));
    each
}

/// A tool's record of an object: the asked fields' values (answer_add_record, answer_query).
pub fn format_record(
    core: &Core,
    ctx: &crate::format::Context,
    fields: &[at_language::FieldRef],
) -> at_language::Record {
    crate::command::answer::record_of(&format_tree(core, ctx, &[], false), fields)
}

// ------------------------------------------------------------------ S5: the queue

/// Runs actions right after a waiting item, with its state (cmdq_insert_after on an item
/// held by a popup or file callback, by its number).
pub fn insert_after_id(core: &mut Core, id: u64, actions: Vec<Action>) {
    crate::command::queue::Queue::insert_after_id(core, id, actions);
}

/// Fails a waiting item with an error item after it (cmdq_insert_after(cmdq_get_error)).
pub fn insert_error_after_id(core: &mut Core, id: u64, error: &str) {
    let item = crate::command::queue::Item::error_item(error);
    crate::command::queue::Queue::insert_items_after_id(core, id, vec![item]);
}

/// key_bindings_client_attached.
pub fn key_bindings_client_attached(core: &mut Core, c: ClientId) {
    crate::keys::bindings::client_attached(core, c)
}

/// Whether a key table exists (key_bindings_get_table(name, 0)).
pub fn key_table_exists(core: &Core, name: &str) -> bool {
    core.bindings.tables.contains_key(name)
}

// ------------------------------------------------------------------ S6: server and clients

/// server_client_get_cwd.
pub fn client_cwd(core: &Core, c: Option<ClientId>, s: Option<SessionId>) -> String {
    crate::server::client::get_cwd(core, c, s)
        .to_string_lossy()
        .into_owned()
}

/// server_client_check_nested.
pub fn client_check_nested(core: &Core, c: ClientId) -> bool {
    crate::server::client::check_nested(core, c)
}

/// server_client_open: the client's terminal opened, or why not.
pub fn client_open(core: &mut Core, c: ClientId) -> Result<(), String> {
    crate::server::client::open(core, c)
}

/// The client's terminal settings for a new session's panes (tcgetattr on its fd); None on
/// Windows and for a client with no terminal.
pub fn client_tio(core: &Core, c: ClientId) -> Option<Vec<u8>> {
    let _ = (core, c);
    // Stated difference: the client's terminal settings aren't carried (S6 keeps none), so a
    // new session's panes start with the terminal's defaults, on Linux as on Windows.
    None
}

/// server_client_set_flags.
pub fn client_set_flags(core: &mut Core, c: ClientId, flags: &str) {
    crate::server::client::set_flags(core, c, flags)
}

/// proc_send(c->peer, MSG_READY): a command client that takes a session stays.
pub fn client_ready(core: &mut Core, c: ClientId) {
    if let Some(cl) = core.clients.get_mut(&c) {
        cl.send(crate::server::proto::MSG_READY, &[]);
    }
}

/// server_client_set_session.
pub fn client_set_session(core: &mut Core, c: ClientId, s: SessionId) {
    crate::server::client::set_session(core, c, Some(s))
}

/// server_client_set_key_table(c, NULL): back to its default table.
pub fn client_reset_key_table(core: &mut Core, c: ClientId) {
    crate::server::client::set_key_table(core, c, None)
}

/// Makes a client's key table one by name (tc->keytable = table).
pub fn client_set_key_table(core: &mut Core, c: ClientId, table: &str) {
    // switch-client -T sets the table alone (no hold cancelled, no activity time).
    if let Some(cl) = core.clients.get_mut(&c) {
        cl.key_table = table.to_string();
    }
}

/// server_client_cancel_hold.
pub fn client_cancel_hold(core: &mut Core, c: ClientId) {
    crate::server::client::cancel_hold(core, c)
}

/// server_client_hold_key_table: the table is held while modifiers are down; `release`
/// runs when they are released.
pub fn client_hold_key_table(
    core: &mut Core,
    c: ClientId,
    modifiers: u64,
    release: Option<Action>,
) {
    crate::server::client::hold_key_table(core, c, modifiers, release.map(|a| vec![a]))
}

/// server_client_detach, MSG_DETACHKILL when `kill`.
pub fn client_detach(core: &mut Core, c: ClientId, kill: bool) {
    use crate::server::proto::{MSG_DETACH, MSG_DETACHKILL};
    crate::server::client::detach(core, c, if kill { MSG_DETACHKILL } else { MSG_DETACH })
}

/// server_client_exec: the client leaves running a command line in its place.
pub fn client_exec(core: &mut Core, c: ClientId, command: &str) {
    crate::server::client::exec(core, c, command)
}

/// server_client_suspend.
pub fn client_suspend(core: &mut Core, c: ClientId) {
    crate::server::client::suspend(core, c)
}

/// server_redraw_session.
pub fn redraw_session(core: &mut Core, s: SessionId) {
    crate::server::fns::redraw_session(core, s)
}

/// server_redraw_client.
pub fn redraw_client(core: &mut Core, c: ClientId) {
    crate::server::fns::redraw_client(core, c)
}

/// server_redraw_window.
pub fn redraw_tab(core: &mut Core, t: TabId) {
    crate::server::fns::redraw_window(core, t)
}

/// server_status_session.
pub fn status_session(core: &mut Core, s: SessionId) {
    crate::server::fns::status_session(core, s)
}

/// server_status_client.
pub fn status_client(core: &mut Core, c: ClientId) {
    crate::server::fns::status_client(core, c)
}

/// server_status_window.
pub fn status_tab(core: &mut Core, t: TabId) {
    crate::server::fns::status_window(core, t)
}

/// server_destroy_session: its clients move on or detach.
pub fn destroy_session_clients(core: &mut Core, s: SessionId) {
    crate::server::fns::destroy_session(core, s)
}

/// server_lock, server_lock_session, server_lock_client.
pub fn lock_all(core: &mut Core) {
    crate::server::fns::lock(core)
}
pub fn lock_session(core: &mut Core, s: SessionId) {
    crate::server::fns::lock_session(core, s)
}
pub fn lock_client(core: &mut Core, c: ClientId) {
    crate::server::fns::lock_client(core, c)
}

/// cfg_show_causes.
pub fn config_show_causes(core: &mut Core, s: SessionId) {
    crate::server::cfg::show_causes(core, Some(s))
}

/// The message log, oldest first (message_log): text, number, time.
pub fn message_log(core: &Core) -> Vec<(String, u32, SystemTime)> {
    core.server
        .messages
        .iter()
        .map(|m| (m.text.clone(), m.num, m.time))
        .collect()
}

/// What a file read or write gives its caller once closed: the data read, or the error and
/// the path (file_read's and file_write's callbacks).
pub type FileDone = Box<dyn FnOnce(&mut Core, Result<Vec<u8>, String>)>;

/// file_read: a client's file (or `-`, its standard input), read client-side.
pub fn file_read(core: &mut Core, c: Option<ClientId>, path: &str, done: FileDone) {
    crate::server::file::read(core, c, path, Some(file_done(done)));
}

/// file_write: to a client's file (or `-`), appending or truncating.
pub fn file_write(
    core: &mut Core,
    c: Option<ClientId>,
    path: &str,
    append: bool,
    data: Vec<u8>,
    done: FileDone,
) {
    crate::server::file::write(core, c, path, append, &data, Some(file_done(done)))
}

/// file_print_buffer: data to a command-line client's standard output.
pub fn file_print(core: &mut Core, c: ClientId, data: &[u8]) {
    crate::server::file::print_buffer(core, Some(c), data)
}

/// cmdq_print_data: a buffer's bytes as a command's output.
pub fn print_data(item: &mut Item, data: &[u8]) {
    item.print(&String::from_utf8_lossy(data));
}

// ------------------------------------------------------------------ S8b: status, menus, popups

/// status_message_set.
pub fn status_message_set(
    core: &mut Core,
    c: ClientId,
    delay: i32,
    ignore_keys: bool,
    keep_updating: bool,
    text: &str,
) {
    // display-message: no styles ignored; -N lets keys through, -C keeps the panes drawing.
    crate::ui::status::message_set(
        core,
        Some(c),
        delay as i64,
        false,
        ignore_keys,
        keep_updating,
        text,
    )
}

/// status_sessions_changed: the sessions row is redrawn.
pub fn status_sessions_changed(core: &mut Core) {
    crate::ui::status::sessions_changed(core)
}

/// status_at_line: the line the status bar is on, -1 for none.
pub fn status_at_line(core: &Core, c: ClientId) -> i32 {
    crate::ui::status::at_line(core, c)
}

/// status_line_size.
pub fn status_line_size(core: &Core, c: ClientId) -> u32 {
    crate::ui::status::line_size(core, c)
}

/// The status bar line and start column of a tab's range (STYLE_RANGE_WINDOW for idx).
pub fn status_tab_range(core: &Core, c: ClientId, idx: u32) -> Option<(u32, u32)> {
    use crate::screen::style::StyleRangeType;
    let st = core.ui.clients.get(&c)?;
    let lines = crate::ui::status::line_size(core, c) as usize;
    st.entries
        .iter()
        .take(lines)
        .enumerate()
        .find_map(|(line, entry)| {
            entry
                .ranges
                .iter()
                .find(|r| r.kind == StyleRangeType::Window && r.argument == idx)
                .map(|r| (line as u32, r.start))
        })
}

/// Whether a client shows an overlay (tc->overlay_draw != NULL).
pub fn overlay_open(core: &Core, c: ClientId) -> bool {
    core.clients.get(&c).is_some_and(|cl| cl.overlay.is_some())
}

/// server_client_clear_overlay.
pub fn clear_overlay(core: &mut Core, c: ClientId) {
    crate::server::client::clear_overlay(core, c)
}

/// popup_present.
pub fn popup_present(core: &Core, c: ClientId) -> bool {
    crate::ui::popup::present(core, c)
}

/// popup_take_item: the waiting item an open popup holds, which a replacing popup takes.
pub fn popup_take_item(core: &mut Core, c: ClientId) -> Option<u64> {
    crate::ui::popup::take_item(core, c)
}

/// popup_modify.
pub fn popup_modify(
    core: &mut Core,
    c: ClientId,
    title: &str,
    style: Option<&str>,
    border_style: Option<&str>,
    lines: i32,
    flags: i32,
) {
    // -1 keeps the flags as they are; lines' -1 is the option's default.
    let flags = (flags >= 0).then_some(flags as u32);
    let lines = crate::ui::seams::box_lines_from(lines as i64);
    let _ = crate::ui::popup::modify(core, c, Some(title), style, border_style, lines, flags);
}

/// What a popup shows (popup_display's arguments).
pub struct PopupSpec {
    pub flags: i32,
    pub lines: i32,
    /// The waiting item the popup holds until it closes, when it continues it (popup_free).
    pub item: u64,
    pub px: u32,
    pub py: u32,
    pub sx: u32,
    pub sy: u32,
    pub environment: Option<crate::objects::Environment>,
    /// A command line for the shell, or the argv.
    pub shell_command: Option<String>,
    pub argv: Vec<String>,
    pub cwd: String,
    pub title: String,
    pub client: ClientId,
    pub session: SessionId,
    pub style: Option<String>,
    pub border_style: Option<String>,
}

/// popup_display: Err when it can't open.
pub fn popup_display(core: &mut Core, spec: PopupSpec) -> Result<(), ()> {
    let c = spec.client;
    let (spec, run) = popup_spec(spec);
    crate::ui::popup::display(core, c, spec, run, None).map(|_| ())
}

/// What a popup whose program a command reads gives once it closes: its exit status and
/// what it wrote to standard output (piped, only when the status is 0).
pub type PopupClose = Box<dyn FnOnce(&mut Core, i32, Vec<u8>)>;

/// A popup running a program whose standard input is `input` and whose standard output is
/// kept for `close` (popup_display with the palette's pipes), or, with `resident`, shown by
/// the copy of the program already running (popup_display_resident): Err when it can't open.
/// A piped program's output reaches `close` only when it ended with 0: a popup closed before
/// its program ended (another palette replacing it, a kill) has status 129 and none.
pub fn popup_program(
    core: &mut Core,
    spec: PopupSpec,
    resident: bool,
    input: Vec<u8>,
    close: PopupClose,
) -> Result<(), ()> {
    let c = spec.client;
    let (spec, run) = popup_spec(spec);
    let cb: crate::ui::popup::Closed =
        Box::new(move |core, status, output| close(core, status, output.to_vec()));
    if !resident {
        // The palette's pipes (cmd-display-palette.c): its rows go to the picker's standard
        // input, and what it prints on standard output is the pick, kept until it ends.
        let (in_read, mut in_write) = std::io::pipe().map_err(|_| ())?;
        let (out_read, out_write) = std::io::pipe().map_err(|_| ())?;
        let stdio = ordos_platform::pty::PtyStdio {
            stdin: Some(pipe_file(in_read)),
            stdout: Some(pipe_file(out_write)),
        };
        let reader = std::thread::spawn(move || {
            let mut out = Vec::new();
            let mut r = out_read;
            let _ = std::io::Read::read_to_end(&mut r, &mut out);
            out
        });
        // Only a program that ended with 0 has a pick, and its end of the pipe is closed, so
        // the reader has its output or is about to. A popup closed while its program still
        // runs (palette open -R replacing it) has none: waiting for the reader then held the
        // server forever, since the program is ended only once this callback returns (the
        // popup's free ends its job after it). The reader ends with the program.
        let close: crate::ui::popup::Closed = Box::new(move |core, status, _| {
            let pick = if status == 0 {
                reader.join().unwrap_or_default()
            } else {
                Vec::new()
            };
            cb(core, status, &pick)
        });
        let opened =
            crate::ui::popup::display_with_stdio(core, c, spec, run, Some(stdio), Some(close));
        if opened.is_ok() {
            std::thread::spawn(move || {
                let _ = std::io::Write::write_all(&mut in_write, &input);
            });
        }
        return opened.map(|_| ());
    }
    crate::ui::popup::display_resident(
        core,
        c,
        spec,
        &run.argv,
        run.cwd.as_deref(),
        &input,
        Some(cb),
    )
    .map(|_| ())
}

/// A pipe end as a file a child process takes as a standard handle.
fn pipe_file<P>(end: P) -> std::fs::File
where
    std::fs::File: From<P::Owned>,
    P: PipeOwned,
{
    std::fs::File::from(end.owned())
}

/// The owned OS handle of a pipe end.
trait PipeOwned {
    type Owned;
    fn owned(self) -> Self::Owned;
}
#[cfg(windows)]
impl PipeOwned for std::io::PipeReader {
    type Owned = std::os::windows::io::OwnedHandle;
    fn owned(self) -> Self::Owned {
        self.into()
    }
}
#[cfg(windows)]
impl PipeOwned for std::io::PipeWriter {
    type Owned = std::os::windows::io::OwnedHandle;
    fn owned(self) -> Self::Owned {
        self.into()
    }
}
#[cfg(unix)]
impl PipeOwned for std::io::PipeReader {
    type Owned = std::os::fd::OwnedFd;
    fn owned(self) -> Self::Owned {
        self.into()
    }
}
#[cfg(unix)]
impl PipeOwned for std::io::PipeWriter {
    type Owned = std::os::fd::OwnedFd;
    fn owned(self) -> Self::Owned {
        self.into()
    }
}

/// What a menu shows (menu_display's arguments).
pub struct MenuSpec {
    pub title: String,
    pub entries: Vec<crate::ui::menu::MenuEntry>,
    pub flags: i32,
    pub starting_choice: i32,
    pub px: u32,
    pub py: u32,
    pub client: ClientId,
    pub lines: i32,
    pub style: Option<String>,
    pub selected_style: Option<String>,
    pub border_style: Option<String>,
}

/// A menu's count and width once its entries are added as menu_add_item adds them (names
/// expanded against the item's target, one expanding to nothing left out).
pub fn menu_measure(core: &Core, item: &Item, spec: &MenuSpec) -> (u32, u32) {
    let m = menu_of(core, item, spec);
    (m.items.len() as u32, m.width)
}

/// menu_display: Err when it can't open (the item then doesn't wait).
pub fn menu_display(core: &mut Core, item: &Item, spec: MenuSpec) -> Result<(), ()> {
    let m = menu_of(core, item, &spec);
    let mut origin = item.origin(core);
    if item.target.session.is_some() {
        origin.current = item.target;
    }
    let styles = crate::ui::menu::Styles {
        style: spec.style,
        selected: spec.selected_style,
        border: spec.border_style,
    };
    crate::ui::menu::display(
        core,
        spec.client,
        m,
        spec.flags as u32,
        spec.starting_choice,
        Some(item.id),
        spec.px,
        spec.py,
        crate::ui::seams::box_lines_from(spec.lines as i64),
        styles,
        Some(origin),
        None,
    )
}

// ------------------------------------------------------------------ S9: the terminal client

/// tty_set_selection: the client's clipboard.
pub fn tty_set_selection(core: &mut Core, c: ClientId, data: &[u8]) {
    // set-buffer -w: no selection flags, as tty_set_selection(&tc->tty, "", ...).
    crate::tty::life::set_selection(core, c, "", data)
}

/// tty_clipboard_query.
pub fn tty_clipboard_query(core: &mut Core, c: ClientId) {
    crate::tty::life::clipboard_query(core, c)
}

/// tty_window_offset: the visible part of the client's tab, (ox, oy, sx, sy).
pub fn tty_window_offset(core: &Core, c: ClientId) -> (u32, u32, u32, u32) {
    let (_, ox, oy, sx, sy) = crate::tty::life::window_offset(core, c);
    (ox, oy, sx, sy)
}

/// The client's pan (tc->pan_window, pan_ox, pan_oy) and its terminal's offset and size
/// (tty->oox, ooy, osx, osy).
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct Pan {
    pub tab: Option<TabId>,
    pub ox: u32,
    pub oy: u32,
}
pub fn client_pan(core: &Core, c: ClientId) -> (Pan, (u32, u32, u32, u32)) {
    let Some(t) = core.clients.get(&c).map(|cl| &cl.tty) else {
        return (Pan::default(), (0, 0, 0, 0));
    };
    (
        Pan {
            tab: t.pan_tab,
            ox: t.pan_ox,
            oy: t.pan_oy,
        },
        (t.oox, t.ooy, t.osx, t.osy),
    )
}
pub fn client_set_pan(core: &mut Core, c: ClientId, pan: Pan) {
    if let Some(cl) = core.clients.get_mut(&c) {
        cl.tty.pan_tab = pan.tab;
        cl.tty.pan_ox = pan.ox;
        cl.tty.pan_oy = pan.oy;
    }
    crate::tty::life::update_client_offset(core, c)
}

/// tty_keys_colours: a colour report (OSC 10/11) for a pane's control colours.
pub fn pane_report_colours(core: &mut Core, pane: PaneId, report: &str) {
    // The C passed the reporting client's tty, whose only use here is clearing its wait for
    // an OSC 10/11 answer; a control client (refresh-client -r's) never asks one, so a
    // scratch tty stands in.
    let mut tty = crate::tty::Tty::new(ClientId(0));
    let Some(wp) = core.panes.get_mut(&pane) else {
        return;
    };
    let (mut fg, mut bg) = (wp.control_fg, wp.control_bg);
    let _ = crate::tty::keys::colours(&mut tty, None, report.as_bytes(), &mut fg, &mut bg);
    wp.control_fg = fg;
    wp.control_bg = bg;
}

/// show-messages -T: each terminal description (name, its client's name, flags, its codes'
/// lines), of one client's terminal or all.
pub fn terminal_descriptions(
    core: &Core,
    c: Option<ClientId>,
) -> Vec<(String, String, u32, Vec<String>)> {
    // tty_terms is newest first (LIST_INSERT_HEAD): clients by number, newest first.
    core.clients
        .values()
        .rev()
        .filter(|cl| c.is_none_or(|c| cl.id == c))
        .filter_map(|cl| {
            let term = cl.tty.term.as_ref()?;
            let codes = crate::draw::TermCode::ALL
                .iter()
                .map(|code| term.describe(*code))
                .collect();
            Some((term.name.clone(), cl.name.clone(), term.flags as u32, codes))
        })
        .collect()
}

// ------------------------------------------------------------------ S10 and R1

/// session_set_restore_status: how a restore is going, empty for none running.
pub fn restore_status(core: &Core) -> String {
    crate::restore::set::status(core)
}

/// session_set_restore_last: the last restore's result.
pub fn restore_last(core: &Core) -> Option<String> {
    crate::restore::set::last(core).map(str::to_string)
}

/// session_set_restore: Err with the cause; `wait` is the item continued once it ends.
pub fn restore(
    core: &mut Core,
    files: &[String],
    tc: Option<ClientId>,
    wait: Option<u64>,
) -> Result<(), String> {
    // The restore says a failure on the item unless the item's own client has gone.
    let item = wait.map(|id| {
        let mut client = None;
        crate::command::queue::Queue::with_item(core, id, |i| client = i.client);
        (id, client)
    });
    crate::restore::set::restore(core, files, tc, item)
}

/// The argv of the program a capability names, by the build's role table (roles).
pub fn program_for_capability(
    core: &Core,
    capability: &str,
    args: &[String],
) -> Option<Vec<String>> {
    // A program named by its path (a test's stand-in) runs as it is; a bare name is a role of
    // the world, run as this build's own file with the role first (ordos.md 2.1), never a
    // name looked up on PATH. (The C took a program and expanded #{@fzt-automate} into it.)
    // The program may name options, as #{@fzt-automate} (cmd-display-picker.c expanded it).
    let expanded;
    let capability = if capability.contains("#{") {
        expanded = crate::format::expand(core, &Default::default(), capability);
        expanded.as_str()
    } else {
        capability
    };
    if capability.is_empty() {
        return None;
    }
    let mut argv = if capability.contains(['/', '\\']) {
        vec![capability.to_string()]
    } else {
        vec![
            ordos_platform::world_file().display().to_string(),
            capability.to_string(),
        ]
    };
    argv.extend(args.iter().cloned());
    Some(argv)
}

// ------------------------------------------------------------------ helpers for the seams above

/// A format tree for a context with variables added (format_create, format_defaults,
/// format_add), FORMAT_VERBOSE when `verbose`.
fn format_tree<'a>(
    core: &'a Core,
    ctx: &crate::format::Context,
    vars: &[(&str, String)],
    verbose: bool,
) -> crate::format::Tree<'a> {
    let wl = ctx.session.and_then(|s| {
        let tab = ctx.tab?;
        let sess = core.sessions.get(&s)?;
        sess.tabs
            .iter()
            .find(|(_, l)| l.tab == tab)
            .map(|(idx, _)| (s, *idx))
    });
    let mut ft =
        crate::format::Tree::with_defaults(core, None, ctx.client, ctx.session, wl, ctx.pane);
    if verbose {
        ft.flags |= crate::format::FORMAT_VERBOSE;
    }
    for (k, v) in vars {
        ft.add(k, v.clone());
    }
    ft
}

/// A file's done callback as S6 calls it (each piece read, then the end) for a caller that
/// wants only the end: the data, or "path: error".
fn file_done(done: FileDone) -> crate::server::file::FileCb {
    let mut done = Some(done);
    Box::new(move |core, f| {
        if !f.closed {
            return;
        }
        let Some(done) = done.take() else { return };
        let result = if f.error != 0 {
            Err(format!(
                "{}: {}",
                f.path,
                crate::server::file::strerror(f.error)
            ))
        } else {
            Ok(std::mem::take(f.buffer))
        };
        done(core, result);
    })
}

/// A popup's arguments as S8b takes them.
fn popup_spec(spec: PopupSpec) -> (crate::ui::popup::Spec, crate::ui::popup::Run) {
    let environment = spec
        .environment
        .map(|env| {
            env.iter()
                .filter_map(|e| Some((e.name.clone(), e.value.clone()?)))
                .collect()
        })
        .unwrap_or_default();
    let run = crate::ui::popup::Run {
        shell: spec.shell_command,
        argv: spec.argv,
        environment,
        cwd: Some(spec.cwd),
    };
    let ui = crate::ui::popup::Spec {
        flags: spec.flags as u32,
        lines: crate::ui::seams::box_lines_from(spec.lines as i64),
        item: (spec.item != 0).then_some(spec.item),
        px: spec.px,
        py: spec.py,
        sx: spec.sx,
        sy: spec.sy,
        title: Some(spec.title),
        session: Some(spec.session),
        style: spec.style,
        border_style: spec.border_style,
    };
    (ui, run)
}

/// The menu a spec makes, its entries added as menu_add_item adds them: a name expanded
/// against the item's target and one expanding to nothing left out, an entry with no action
/// shown disabled.
fn menu_of(core: &Core, item: &Item, spec: &MenuSpec) -> crate::ui::menu::Menu {
    use ordos_platform::keys::KEYC_NONE;
    let sx = core.clients.get(&spec.client).map_or(0, |cl| cl.tty.sx);
    let mut m = crate::ui::menu::Menu::new(&spec.title);
    for e in &spec.entries {
        if e.label.is_empty() {
            m.add(None, KEYC_NONE, None, sx);
            continue;
        }
        let label = expand_from_target(core, item, &e.label);
        if label.is_empty() {
            continue;
        }
        let key = e
            .key
            .as_deref()
            .and_then(crate::keys::key_from_name)
            .map_or(KEYC_NONE, |k| k.0);
        let label = if e.action.is_none() && !label.starts_with('-') {
            format!("-{label}")
        } else {
            label
        };
        m.add(Some(&label), key, e.action.clone(), sx);
    }
    m
}

// ------------------------------------------------------------------ shared by S7b's commands
// (not seams: what cmd.c and cmd-queue.c did for every command, done by each command now that
// S5's queue leaves a command to find its own targets).

use crate::command::find;
use crate::command::{CmdResult, Found, Request, TargetKind};

/// The request an item runs, if it is `R`'s kind; the item fails if not (a registry entry
/// given another command's request).
pub fn request(item: &Item) -> Option<Request> {
    item.request().cloned()
}

/// A command given a request of another kind.
pub fn wrong(item: &mut Item) -> CmdResult {
    item.error("the wrong request for this command");
    CmdResult::Error
}

/// Finds the command's target (cmd_find_target into cmdq_get_target): None when it failed,
/// the item having been told.
pub fn target(
    core: &Core,
    item: &mut Item,
    t: Option<&at_language::Target>,
    kind: TargetKind,
    flags: u32,
) -> Option<Found> {
    let found = find::resolve_flags(core, item, t, kind, flags).ok()?;
    item.target = found;
    Some(found)
}

/// Finds the command's source (-s, cmdq_get_source).
pub fn source(
    core: &Core,
    item: &mut Item,
    t: Option<&at_language::Target>,
    kind: TargetKind,
    flags: u32,
) -> Option<Found> {
    let found = find::resolve_flags(core, item, t, kind, flags).ok()?;
    item.source = found;
    Some(found)
}

/// Finds the client a command's -c or -t names, or the current one (CMD_CLIENT_CFLAG,
/// CMD_CLIENT_TFLAG): Err when it can't and `canfail` (CMD_CLIENT_CANFAIL) isn't set.
pub fn target_client(
    core: &Core,
    item: &mut Item,
    t: Option<&at_language::Target>,
    canfail: bool,
) -> Result<Option<ClientId>, ()> {
    let c = find::client(core, item, t, canfail);
    if c.is_none() && !canfail {
        return Err(());
    }
    item.target_client = c;
    Ok(c)
}

/// What format_create_from_target expands against: the target client and target.
pub fn target_context(item: &Item) -> crate::format::Context {
    crate::format::Context {
        client: item.target_client,
        session: item.target.session,
        tab: item.target.tab,
        pane: item.target.pane,
    }
}

/// format_single_from_target.
pub fn expand_from_target(core: &Core, item: &Item, template: &str) -> String {
    crate::format::expand(core, &target_context(item), template)
}

/// Whether the item's run of commands repeats a key (CMDQ_STATE_REPEAT).
pub fn repeating(core: &Core, item: &Item) -> bool {
    item.origin(core).flags & STATE_REPEAT != 0
}

/// A client's flags, none for a gone client.
pub fn client_flags(core: &Core, c: ClientId) -> u64 {
    core.client(c).map_or(0, |c| c.flags)
}

pub fn client_mut(core: &mut Core, c: ClientId) -> Option<&mut crate::server::client::Client> {
    core.clients.get_mut(&c)
}

/// The language's action (a menu item's, a switch's release) as a binding's: a request, or a
/// handler the registry knows by that name.
pub fn action_from_language(core: &Core, action: &at_language::Action) -> Result<Action, String> {
    use at_language::action::Action as A;
    match &action.action {
        Some(A::Request(r)) => match &r.request {
            Some(r) => Ok(Action::Request(r.clone())),
            None => Err("an action with no request".to_string()),
        },
        Some(A::Handler(name)) => core
            .registry
            .find_handler(name)
            .map(|h| Action::Handler(h.name))
            .ok_or_else(|| format!("no handler: {name}")),
        None => Err("an empty action".to_string()),
    }
}

/// A binding's action as the language's, to print or send.
pub fn action_to_language(action: &Action) -> Vec<at_language::Action> {
    use at_language::action::Action as A;
    match action {
        Action::Request(r) => vec![at_language::Action {
            action: Some(A::Request(Box::new(at_language::Request {
                request: Some(r.clone()),
            }))),
        }],
        Action::Handler(name) => vec![at_language::Action {
            action: Some(A::Handler(name.to_string())),
        }],
        Action::Sequence(actions) => actions.iter().flat_map(action_to_language).collect(),
    }
}

/// An action as a person writes it (`pane split -h`, `handler <name>`), `;` between a
/// sequence's.
pub fn action_text(action: &Action) -> String {
    action_to_language(action)
        .iter()
        .map(at_language::words::print_action_text)
        .collect::<Vec<_>>()
        .join(" ; ")
}

/// strtonum's errors as tmux words them ("too small", "too large", "invalid").
pub fn strtonum(s: &str, min: i64, max: i64) -> Result<i64, &'static str> {
    crate::options::strtonum(s, min, max)
}

/// args_string_percentage: a size in cells within min..=max, or `N%` of `total`.
pub fn percentage(value: &str, min: i64, max: i64, total: u32) -> Result<u32, &'static str> {
    if value.is_empty() {
        return Err("empty");
    }
    let Some(p) = value.strip_suffix('%') else {
        return strtonum(value, min, max).map(|n| n as u32);
    };
    let n = total as i64 * strtonum(p, 0, 100)? / 100;
    if n < min {
        return Err("too small");
    }
    if n > max {
        return Err("too large");
    }
    Ok(n as u32)
}

// ------------------------------------------------------------------ E1

/// The menu a handler opens, built from live state, for the palette to show as a folder
/// (the C's palette looked inside an alias's display-menu): its title and entries, None for
/// a handler that opens none.
pub fn handler_menu(core: &Core, name: &str) -> Option<(String, Vec<crate::ui::menu::MenuEntry>)> {
    let build = core
        .registry
        .handler_menus
        .iter()
        .find(|(n, _)| *n == name)?
        .1;
    build(core)
}
