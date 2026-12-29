//! pane: split, kill, close, select, last, swap, join, move, break, resize, respawn, capture,
//! clear-history, send-keys, send-prefix, pipe, copy-mode, clock, display (numbers), adopt,
//! export, list (cmd-split-window.c, cmd-kill-pane.c, cmd-close.c, cmd-select-pane.c,
//! cmd-swap-pane.c, cmd-join-pane.c, cmd-break-pane.c, cmd-resize-pane.c,
//! cmd-respawn-pane.c, cmd-capture-pane.c, cmd-send-keys.c, cmd-pipe-pane.c,
//! cmd-copy-mode.c, cmd-display-panes.c, cmd-adopt-pane.c, cmd-export-pane.c,
//! cmd-list-panes.c).
//!
//! Each command reads its typed request into the C's arguments by name (the struct beside
//! it), then runs the C's body. Stated differences from the C (none is read by a program or a
//! tool; docs/PLAN.md 1.8):
//! - Sizes (`-l`, `-p`, `-x`, `-y`, `-N`, `-S`, `-E`) are not format-expanded: a request's
//!   value is a number or a percentage, never a `#{...}` (PLAN 1.6).
//! - `pane select -T` sets the title as given; the C expanded formats in it.
//! - display's template is a typed action run with the picked pane as its target, not
//!   command text with `%%` replaced (PLAN 1.5).
//! - pipe's command is run as written; the C expanded formats in it first.
//! - display's numbers: a pane whose right or bottom edge is out of view is clipped to the
//!   view (the C subtracted from the pane's size and wrapped), and a number with its letter
//!   is drawn as "12 c" (the C wrote the number's NUL and the byte after it).
//! - `pane join -p N` and `pane move -p N` take N percent; the C read -l there by mistake
//!   and failed with "size missing".
//! - `tab find` is not ported: it opened the choose-tree screen, which the world drops
//!   (PLAN 1.7).

use super::pane_seams as seam;
use super::pane_seams::spawn_flag;
use crate::command::queue::Item;
use crate::command::{CmdResult, CommandEntry, Found, TargetKind};
use crate::core::Core;
use crate::ids::*;
use crate::objects::layout::LayoutType;
use crate::objects::pane as pane_flags;
use at_language::request::Request as R;

/// A command's flags (CMD_*; cmd.c), as S5 reads them.
pub(crate) mod cmd_flag {
    pub const STARTSERVER: u32 = 0x1;
    pub const READONLY: u32 = 0x2;
    pub const AFTERHOOK: u32 = 0x4;
    pub const CLIENT_CFLAG: u32 = 0x8;
    pub const CLIENT_TFLAG: u32 = 0x10;
    pub const CLIENT_CANFAIL: u32 = 0x20;
}

/// The request a command was given, as its message: the item's own request must be that
/// variant (the queue ran this command for it).
macro_rules! request {
    ($item:expr, $variant:ident) => {
        match $item.request() {
            Some(at_language::request::Request::$variant(r)) => r.clone(),
            _ => {
                $item.error(concat!("not a ", stringify!($variant), " request"));
                return crate::command::CmdResult::Error;
            }
        }
    };
}
pub(crate) use request;

/// The target's session, winlink index, tab and pane, as cmd_find_state holds them.
#[derive(Clone, Copy, Debug)]
pub(crate) struct At {
    pub s: SessionId,
    pub idx: u32,
    pub t: TabId,
    pub p: PaneId,
}

impl At {
    /// A found target the queue resolved for a pane or tab kind: every level is there.
    pub fn of(found: &Found) -> Option<At> {
        Some(At {
            s: found.session?,
            idx: found.tab_index?,
            t: found.tab?,
            p: found.pane?,
        })
    }
}

/// The command's -t found for its kind (the entry's .target, which cmdq_fire_command found
/// before the C's exec): kept as the item's target, every level there.
pub(crate) fn target(
    core: &Core,
    item: &mut Item,
    spec: Option<&at_language::Target>,
    kind: TargetKind,
) -> Option<At> {
    let found = seam::resolve(core, item, spec, kind, 0)?;
    item.target = found;
    At::of(&found)
}

/// The command's -t when it may name a tab index with no tab yet (CMD_FIND_WINDOW_INDEX):
/// the found state as it is.
pub(crate) fn target_found(
    core: &Core,
    item: &mut Item,
    spec: Option<&at_language::Target>,
    kind: TargetKind,
) -> Option<Found> {
    let found = seam::resolve(core, item, spec, kind, 0)?;
    item.target = found;
    Some(found)
}

/// -s found as the entry's .source (its kind and flags: CMD_FIND_DEFAULT_MARKED for the
/// commands taking the marked pane when -s is left out).
pub(crate) fn source(
    core: &Core,
    item: &mut Item,
    spec: Option<&at_language::Target>,
    kind: TargetKind,
    default_marked: bool,
) -> Option<At> {
    let flags = if default_marked {
        crate::command::find::DEFAULT_MARKED
    } else {
        0
    };
    let found = seam::resolve(core, item, spec, kind, flags)?;
    item.source = found;
    At::of(&found)
}

/// args_string_percentage: a number in [min, max], or `N%` of `curval`; why not.
pub(crate) fn percentage(value: &str, min: i64, max: i64, curval: i64) -> Result<i64, String> {
    if value.is_empty() {
        return Err("empty".into());
    }
    if let Some(number) = value.strip_suffix('%') {
        let n = crate::options::strtonum(number, 0, 100).map_err(str::to_string)?;
        let n = curval * n / 100;
        if n < min {
            return Err("too small".into());
        }
        if n > max {
            return Err("too large".into());
        }
        Ok(n)
    } else {
        crate::options::strtonum(value, min, max).map_err(str::to_string)
    }
}

/// A typed Size as args_percentage reads `-l`: cells, or a percentage of `curval`.
fn size_value(size: &at_language::Size, curval: u32) -> Result<i32, String> {
    use at_language::size::Size;
    let text = match size.size {
        Some(Size::Cells(n)) => n.to_string(),
        Some(Size::Percent(n)) => format!("{n}%"),
        None => return Err("empty".into()),
    };
    percentage(&text, 0, i32::MAX as i64, curval as i64).map(|n| n as i32)
}

/// The tab a pane is in.
fn tab_of(core: &Core, p: PaneId) -> Option<TabId> {
    core.pane(p).map(|p| p.tab)
}

fn set_pane_flags(core: &mut Core, p: PaneId, flags: u32) {
    if let Some(wp) = core.panes.get_mut(&p) {
        wp.flags |= flags;
    }
}

fn clear_pane_flags(core: &mut Core, p: PaneId, flags: u32) {
    if let Some(wp) = core.panes.get_mut(&p) {
        wp.flags &= !flags;
    }
}

// ------------------------------------------------------------------------- pane split

const SPLIT_WINDOW_TEMPLATE: &str = "#{session_name}:#{tab_index}.#{pane_index}";

/// split-window's arguments.
#[derive(Default)]
struct Split {
    horizontal: bool,
    size: Option<at_language::Size>,
    percent: Option<u32>,
    before: bool,
    full: bool,
    detached: bool,
    zoom: bool,
    input: bool,
    shell_fallback: bool,
    moved: Option<String>,
    argv: Vec<String>,
    cwd: Option<String>,
    environment: Vec<(String, String)>,
    /// -o name=value, in order.
    options: Vec<(String, String)>,
    print: bool,
    format: Option<String>,
}

impl Split {
    fn from(r: at_language::PaneSplit) -> Split {
        let mut options: Vec<(String, String)> = r.options.into_iter().collect();
        options.sort();
        let mut a = Split {
            print: r.print,
            format: r.print_format,
            horizontal: r.direction == at_language::SplitDirection::SplitRight as i32,
            size: r.size,
            percent: r.percent_legacy,
            before: r.before,
            full: r.full,
            detached: r.detached,
            zoom: r.zoom,
            input: r.stdin_to_pane,
            shell_fallback: r.keep_shell_on_failure,
            moved: r.adopt_file,
            ..Default::default()
        };
        if let Some(program) = r.program {
            program_into(
                &program,
                &mut a.argv,
                &mut a.cwd,
                &mut a.environment,
                &mut a.options,
            );
        }
        // -o after the program's keep, as the glue put them (the map has no order of its
        // own: by name).
        a.options.extend(options);
        a
    }
}

/// A Program's words, folder, environment and keep (its remain-on-exit, set as the pane is
/// made, as the glue's -o was).
pub(crate) fn program_into(
    program: &at_language::Program,
    argv: &mut Vec<String>,
    cwd: &mut Option<String>,
    environment: &mut Vec<(String, String)>,
    options: &mut Vec<(String, String)>,
) {
    use at_language::Keep;
    *argv = program.argv.clone();
    if !program.working_directory.is_empty() {
        *cwd = Some(program.working_directory.clone());
    }
    environment.extend(
        program
            .environment
            .iter()
            .map(|(k, v)| (k.clone(), v.clone())),
    );
    let keep = match Keep::try_from(program.keep) {
        Ok(Keep::Failed) => Some("failed"),
        Ok(Keep::Always) => Some("on"),
        Ok(Keep::Relaunch) => Some("relaunch"),
        _ => None,
    };
    if let Some(keep) = keep {
        options.push(("remain-on-exit".into(), keep.into()));
    }
}

/// cmd_split_window_options: each -o checked as a pane option (or a user option), then set
/// on `place` when given; the first that isn't, with why.
pub(crate) fn pane_options(
    core: &mut Core,
    options: &[(String, String)],
    place: Option<crate::options::Place>,
) -> Result<(), String> {
    for (name, value) in options {
        if name.starts_with('@') {
            if let Some(place) = place {
                crate::options::set_string(core, place, name, false, value);
            }
            continue;
        }
        let entry = crate::options::table_find(core, name)
            .filter(|e| e.scope.has(crate::options::Scope::PANE))
            .ok_or_else(|| format!("not a pane option: {name}"))?;
        match place {
            Some(place) => crate::options::from_string(
                core,
                place,
                Some(entry),
                entry.name,
                Some(value),
                false,
            )?,
            None => seam::option_value_check(entry, value)?,
        }
    }
    Ok(())
}

fn exec_split(core: &mut Core, item: &mut Item) -> CmdResult {
    let r = request!(item, PaneSplit);
    let Some(at) = target(core, item, r.target.as_ref(), TargetKind::Pane) else {
        return CmdResult::Error;
    };
    let a = Split::from(r);
    let (s, idx, p) = (at.s, at.idx, at.p);
    let Some(t) = tab_of(core, p) else {
        return CmdResult::Error;
    };

    let kind = if a.horizontal {
        LayoutType::LeftRight
    } else {
        LayoutType::TopBottom
    };

    // If the 'p' flag is dropped then this bit can be moved into 'l'.
    let mut curval = 0;
    if a.size.is_some() || a.percent.is_some() {
        let (wsx, wsy) = core.tab(t).map_or((0, 0), |w| (w.sx, w.sy));
        let (psx, psy) = core.pane(p).map_or((0, 0), |wp| (wp.sx, wp.sy));
        curval = match (a.full, kind) {
            (true, LayoutType::TopBottom) => wsy,
            (true, _) => wsx,
            (false, LayoutType::TopBottom) => psy,
            (false, _) => psx,
        };
    }
    let mut size = -1;
    if let Some(sz) = &a.size {
        match size_value(sz, curval) {
            Ok(n) => size = n,
            Err(cause) => {
                item.error(&format!("size {cause}"));
                return CmdResult::Error;
            }
        }
    } else if let Some(pct) = a.percent {
        if pct > 100 {
            item.error("size too large");
            return CmdResult::Error;
        }
        size = (curval as i64 * pct as i64 / 100) as i32;
    }

    if a.moved.is_some() && (!a.argv.is_empty() || a.input) {
        item.error("-M takes the pane's program from pane-file");
        return CmdResult::Error;
    }

    seam::push_zoom(core, t, true, a.zoom);
    let mut input = a.input && a.argv.is_empty();

    let mut flags = 0;
    if a.before {
        flags |= spawn_flag::BEFORE;
    }
    if a.full {
        flags |= spawn_flag::FULLSIZE;
    }
    if input || a.moved.is_some() || (a.argv.len() == 1 && a.argv[0].is_empty()) {
        flags |= spawn_flag::EMPTY;
    }

    let Some(lc) = seam::layout_split_pane(core, p, kind, size, flags) else {
        item.error("no space for new pane");
        return CmdResult::Error;
    };

    let mut sc = seam::Spawn {
        client: item.client,
        target_client: seam::target_client(core, item),
        session: Some(s),
        winlink: Some(idx),
        pane0: Some(p),
        cell: Some(lc),
        argv: a.argv.clone(),
        idx: -1,
        cwd: a.cwd.clone(),
        flags,
        ..Default::default()
    };
    for (name, value) in &a.environment {
        sc.environment.set(name, 0, value);
    }
    if a.detached {
        sc.flags |= spawn_flag::DETACHED;
    }
    if a.zoom {
        sc.flags |= spawn_flag::ZOOM;
    }
    if a.shell_fallback {
        sc.flags |= spawn_flag::SHELLFALLBACK;
    }

    if !a.options.is_empty() {
        if let Err(cause) = pane_options(core, &a.options, None) {
            item.error(&cause);
            return CmdResult::Error;
        }
    }
    let new_wp = match seam::spawn_pane(core, item, &sc) {
        Ok(new_wp) => new_wp,
        Err(cause) => {
            item.error(&format!("create pane failed: {cause}"));
            return CmdResult::Error;
        }
    };
    if !a.options.is_empty() {
        let _ = pane_options(core, &a.options, Some(crate::options::Place::Pane(new_wp)));
    }
    if let Some(file) = &a.moved {
        if let Err(cause) = seam::import_pane(core, new_wp, file) {
            seam::client_remove_pane(core, new_wp);
            seam::layout_close_pane(core, new_wp);
            seam::remove_pane(core, t, new_wp);
            seam::pop_zoom(core, t);
            item.error(&cause);
            return CmdResult::Error;
        }
    }
    if input {
        match seam::start_input(core, new_wp, item) {
            Err(cause) => {
                seam::client_remove_pane(core, new_wp);
                seam::layout_close_pane(core, new_wp);
                seam::remove_pane(core, t, new_wp);
                item.error(&cause);
                return CmdResult::Error;
            }
            // Reading the client's stdin: the item waits for its end (the C's 0).
            Ok(true) => {}
            // Nothing to read (the C's 1): the command is done now.
            Ok(false) => input = false,
        }
    }
    if !a.detached {
        item.current = seam::found_from_winlink_pane(core, s, idx, new_wp);
    }
    seam::pop_zoom(core, t);
    seam::redraw_tab(core, t);
    seam::status_session(core, s);

    if seam::answer_new_pane(core, item, new_wp) {
        // A tool's answer is the new pane.
    } else if a.print {
        let template = a.format.as_deref().unwrap_or(SPLIT_WINDOW_TEMPLATE);
        let ctx = crate::format::Context {
            client: seam::target_client(core, item),
            session: Some(s),
            tab: Some(t),
            pane: Some(new_wp),
        };
        let text = seam::format_single(core, template, &ctx);
        item.print(&text);
    }

    let fs = seam::found_from_winlink_pane(core, s, idx, new_wp);
    seam::insert_hook(core, item, Some(s), &fs, "after-pane-split");

    if input {
        CmdResult::Wait
    } else {
        CmdResult::Normal
    }
}

// ------------------------------------------------------------------------- pane kill

/// kill-pane, from a Kill whose kind is a pane.
fn exec_kill(core: &mut Core, item: &mut Item) -> CmdResult {
    let r = request!(item, Kill);
    let Some(at) = target(core, item, r.target.as_ref(), TargetKind::Pane) else {
        return CmdResult::Error;
    };
    let t = at.t;
    if r.all_others {
        seam::unzoom_tab(core, t);
        let panes: Vec<PaneId> = core.tab(t).map(|w| w.panes.clone()).unwrap_or_default();
        for loopwp in panes {
            if loopwp == at.p {
                continue;
            }
            seam::client_remove_pane(core, loopwp);
            seam::layout_close_pane(core, loopwp);
            seam::remove_pane(core, t, loopwp);
        }
        seam::redraw_tab(core, t);
        return CmdResult::Normal;
    }
    seam::kill_pane(core, at.p);
    CmdResult::Normal
}

// ------------------------------------------------------------------------- close

/// cmd_close_other_windows: every tab in the session but `keep`, each once however often
/// it is linked; closing one may remove it at once, so they are listed first.
fn close_other_tabs(core: &mut Core, s: SessionId, keep: TabId) {
    let mut list: Vec<TabId> = Vec::new();
    if let Some(session) = core.session(s) {
        for wl in session.tabs.values() {
            if wl.tab != keep && !list.contains(&wl.tab) {
                list.push(wl.tab);
            }
        }
    }
    for &t in &list {
        seam::tab_add_ref(core, t, "close_other_tabs");
    }
    for t in list {
        seam::close_tab(core, t);
        seam::tab_remove_ref(core, t, "close_other_tabs");
    }
}

fn exec_close_pane(core: &mut Core, item: &mut Item) -> CmdResult {
    let r = request!(item, PaneClose);
    let Some(at) = target(core, item, r.target.as_ref(), TargetKind::Pane) else {
        return CmdResult::Error;
    };
    if !r.all_others {
        seam::close_pane(core, at.p);
        return CmdResult::Normal;
    }
    let panes: Vec<PaneId> = core.tab(at.t).map(|w| w.panes.clone()).unwrap_or_default();
    for wp in panes {
        if wp != at.p {
            seam::close_pane(core, wp);
        }
    }
    CmdResult::Normal
}

fn exec_close_tab(core: &mut Core, item: &mut Item) -> CmdResult {
    let r = request!(item, TabClose);
    let Some(at) = target(core, item, r.target.as_ref(), TargetKind::Tab) else {
        return CmdResult::Error;
    };
    if r.all_others {
        close_other_tabs(core, at.s, at.t);
    } else {
        seam::close_tab(core, at.t);
    }
    CmdResult::Normal
}

fn exec_close_session(core: &mut Core, item: &mut Item) -> CmdResult {
    let r = request!(item, SessionClose);
    let Some(s) =
        seam::resolve(core, item, r.target.as_ref(), TargetKind::Session, 0).and_then(|f| {
            item.target = f;
            f.session
        })
    else {
        return CmdResult::Error;
    };
    if !r.all_others {
        seam::close_session(core, s);
        return CmdResult::Normal;
    }
    let others: Vec<SessionId> = core.sessions.keys().copied().filter(|&o| o != s).collect();
    for o in others {
        if core.sessions.contains_key(&o) {
            seam::close_session(core, o);
        }
    }
    CmdResult::Normal
}

// ------------------------------------------------------------------------- pane select, last

/// select-pane's and last-pane's arguments.
#[derive(Default)]
struct Select {
    last: bool,
    down: bool,
    up: bool,
    left: bool,
    right: bool,
    disable_input: bool,
    enable_input: bool,
    mark: bool,
    clear_mark: bool,
    keep_zoom: bool,
    show_style: bool,
    style: Option<String>,
    title: Option<String>,
}

/// cmd_select_pane_redraw: the whole tab for a client showing it bigger than its terminal
/// (the offset may change), else its borders and the status of each client it is in.
fn select_redraw(core: &mut Core, t: TabId) {
    use seam::client_flag::*;
    let clients: Vec<(ClientId, SessionId, u64)> = core
        .clients
        .values()
        .filter_map(|c| Some((c.id, c.session?, c.flags)))
        .collect();
    for (c, s, flags) in clients {
        if flags & CONTROL != 0 {
            continue;
        }
        let current = core.session(s).and_then(|s| s.current_tab()) == Some(t);
        if current && seam::client_window_bigger(core, c) {
            seam::redraw_client(core, c);
        } else {
            let has = seam::session_has(core, s, t);
            if let Some(client) = core.clients.get_mut(&c) {
                if current {
                    client.flags |= REDRAWBORDERS;
                }
                if has {
                    client.flags |= REDRAWSTATUS;
                }
            }
        }
    }
}

fn input_on_off(core: &mut Core, p: PaneId, off: bool) {
    if off {
        set_pane_flags(core, p, pane_flags::PANE_INPUTOFF);
    } else {
        clear_pane_flags(core, p, pane_flags::PANE_INPUTOFF);
    }
    if let Some(t) = tab_of(core, p) {
        seam::redraw_tab_borders(core, t);
        seam::status_tab(core, t);
    }
}

fn exec_select(core: &mut Core, item: &mut Item) -> CmdResult {
    // last-pane's target is a tab; select-pane's a pane.
    let (spec, kind) = match item.request() {
        Some(R::PaneSelect(r)) => (r.target.clone(), TargetKind::Pane),
        Some(R::SetPaneTitle(r)) => (r.target.clone(), TargetKind::Pane),
        Some(R::PaneLast(r)) => (r.target.clone(), TargetKind::Tab),
        _ => (None, TargetKind::Pane),
    };
    let a = match item.request() {
        Some(R::PaneSelect(r)) => Select {
            last: r.last,
            down: r.down,
            up: r.up,
            left: r.left,
            right: r.right,
            disable_input: r.disable_input,
            enable_input: r.enable_input,
            mark: r.mark,
            clear_mark: r.clear_mark,
            keep_zoom: r.keep_zoom,
            show_style: r.show_style,
            style: r.style.clone(),
            title: None,
        },
        Some(R::SetPaneTitle(r)) => Select {
            title: Some(r.title.clone()),
            ..Default::default()
        },
        Some(R::PaneLast(r)) => Select {
            last: true,
            disable_input: r.disable_input,
            enable_input: r.enable_input,
            keep_zoom: r.keep_zoom,
            ..Default::default()
        },
        _ => {
            item.error("not a PaneSelect request");
            return CmdResult::Error;
        }
    };
    let Some(at) = target(core, item, spec.as_ref(), kind) else {
        return CmdResult::Error;
    };
    select(core, item, a, at)
}

fn select(core: &mut Core, item: &mut Item, a: Select, at: At) -> CmdResult {
    // A tab target found its active pane, which stands in for the target pane.
    let (s, idx, w, mut wp) = (at.s, at.idx, at.t, at.p);

    if a.last {
        // Check for no last pane found in case the other pane was spawned without being
        // visited (for example split-window -d).
        let tab = core.tab(w);
        let mut lastwp = tab.and_then(|w| w.last_panes.first().copied());
        if lastwp.is_none() && tab.is_some_and(|w| w.panes.len() == 2) {
            let tab = tab.unwrap();
            if let Some(at) = tab
                .active
                .and_then(|a| tab.panes.iter().position(|&x| x == a))
            {
                lastwp = if at > 0 {
                    Some(tab.panes[at - 1])
                } else {
                    tab.panes.get(at + 1).copied()
                };
            }
        }
        let Some(lastwp) = lastwp else {
            item.error("no last pane");
            return CmdResult::Error;
        };
        if a.enable_input {
            input_on_off(core, lastwp, false);
        } else if a.disable_input {
            input_on_off(core, lastwp, true);
        } else {
            if seam::push_zoom(core, w, false, a.keep_zoom) {
                seam::redraw_tab(core, w);
            }
            seam::redraw_active_switch(core, w, lastwp);
            if seam::set_active_pane(core, w, lastwp, true) {
                item.current = seam::found_from_winlink(core, s, idx);
                select_redraw(core, w);
            }
            if seam::pop_zoom(core, w) {
                seam::redraw_tab(core, w);
            }
        }
        return CmdResult::Normal;
    }

    if a.mark || a.clear_mark {
        if a.mark && !seam::pane_visible(core, wp) {
            return CmdResult::Normal;
        }
        let lastwp = seam::marked_pane(core);
        if a.clear_mark || seam::is_marked(core, s, idx, wp) {
            seam::clear_marked(core);
        } else {
            seam::set_marked(core, s, idx, wp);
        }
        let markedwp = seam::marked_pane(core);
        let changed =
            pane_flags::PANE_REDRAW | pane_flags::PANE_STYLECHANGED | pane_flags::PANE_THEMECHANGED;
        for p in [lastwp, markedwp].into_iter().flatten() {
            set_pane_flags(core, p, changed);
            if let Some(t) = tab_of(core, p) {
                seam::redraw_tab_borders(core, t);
                seam::status_tab(core, t);
            }
        }
        return CmdResult::Normal;
    }

    let place = crate::options::Place::Pane(wp);
    if let Some(style) = &a.style {
        if !seam::style_parses(style) {
            item.error(&format!("bad style: {style}"));
            return CmdResult::Error;
        }
        crate::options::set_string(core, place, "tab-style", false, style);
        crate::options::set_string(core, place, "tab-active-style", false, style);
        set_pane_flags(
            core,
            wp,
            pane_flags::PANE_REDRAW | pane_flags::PANE_STYLECHANGED | pane_flags::PANE_THEMECHANGED,
        );
    }
    if a.show_style {
        let text = crate::options::get_string(core, place, "tab-style").to_string();
        item.print(&text);
        return CmdResult::Normal;
    }

    let found = if a.left || a.right || a.up || a.down {
        seam::push_zoom(core, w, false, true);
        let found = if a.left {
            seam::pane_find_left(core, wp)
        } else if a.right {
            seam::pane_find_right(core, wp)
        } else if a.up {
            seam::pane_find_up(core, wp)
        } else {
            seam::pane_find_down(core, wp)
        };
        seam::pop_zoom(core, w);
        found
    } else {
        Some(wp)
    };
    let Some(found) = found else {
        return CmdResult::Normal;
    };
    wp = found;

    if a.enable_input {
        input_on_off(core, wp, false);
        return CmdResult::Normal;
    }
    if a.disable_input {
        input_on_off(core, wp, true);
        return CmdResult::Normal;
    }

    if let Some(title) = &a.title {
        if seam::screen_set_title(core, wp, title) {
            seam::notify_pane(core, "pane-title-changed", wp);
            if let Some(t) = tab_of(core, wp) {
                seam::redraw_tab_borders(core, t);
                seam::status_tab(core, t);
            }
        }
        return CmdResult::Normal;
    }

    let c = item.client.filter(|c| {
        core.client(*c)
            .is_some_and(|c| c.session.is_some() && c.flags & seam::client_flag::ACTIVEPANE != 0)
    });
    let activewp = match c {
        Some(c) => seam::client_get_pane(core, c),
        None => core.tab(w).and_then(|w| w.active),
    };
    if Some(wp) == activewp {
        return CmdResult::Normal;
    }
    if seam::push_zoom(core, w, false, a.keep_zoom) {
        seam::redraw_tab(core, w);
    }
    seam::redraw_active_switch(core, w, wp);
    match c {
        Some(c) => seam::client_set_pane(core, c, wp),
        None => {
            if seam::set_active_pane(core, w, wp, true) {
                item.current = seam::found_from_winlink_pane(core, s, idx, wp);
            }
        }
    }
    let current = item.current;
    seam::insert_hook(core, item, Some(s), &current, "after-pane-select");
    select_redraw(core, w);
    if seam::pop_zoom(core, w) {
        seam::redraw_tab(core, w);
    }
    CmdResult::Normal
}

// ------------------------------------------------------------------------- pane swap

fn exec_swap(core: &mut Core, item: &mut Item) -> CmdResult {
    let r = request!(item, PaneSwap);
    let Some(dst) = target(core, item, r.target.as_ref(), TargetKind::Pane) else {
        return CmdResult::Error;
    };
    let Some(src) = source(core, item, r.source.as_ref(), TargetKind::Pane, true) else {
        return CmdResult::Error;
    };
    let dst_w = dst.t;
    let dst_wp = dst.p;
    let mut src_w = src.t;
    let mut src_wp = src.p;

    if seam::push_zoom(core, dst_w, false, r.keep_zoom) {
        seam::redraw_tab(core, dst_w);
    }
    if r.down || r.up {
        let panes = core.tab(dst_w).map(|w| w.panes.clone()).unwrap_or_default();
        let at = panes.iter().position(|&x| x == dst_wp).unwrap_or(0);
        src_w = dst_w;
        src_wp = if r.down {
            panes
                .get(at + 1)
                .or(panes.first())
                .copied()
                .unwrap_or(dst_wp)
        } else if at > 0 {
            panes[at - 1]
        } else {
            panes.last().copied().unwrap_or(dst_wp)
        };
    }
    if src_w != dst_w && seam::push_zoom(core, src_w, false, r.keep_zoom) {
        seam::redraw_tab(core, src_w);
    }
    if src_wp != dst_wp {
        swap_panes(core, src_w, src_wp, dst_w, dst_wp, r.detached);
    }
    if seam::pop_zoom(core, src_w) {
        seam::redraw_tab(core, src_w);
    }
    if src_w != dst_w && seam::pop_zoom(core, dst_w) {
        seam::redraw_tab(core, dst_w);
    }
    CmdResult::Normal
}

/// The two panes trade places: their places in their tabs' lists, their layout cells,
/// their tabs (and so their options' parents), their offsets and sizes.
fn swap_panes(
    core: &mut Core,
    src_w: TabId,
    src_wp: PaneId,
    dst_w: TabId,
    dst_wp: PaneId,
    detached: bool,
) {
    seam::client_remove_pane(core, src_wp);
    seam::client_remove_pane(core, dst_wp);

    // The lists: dst_wp takes src_wp's place, src_wp goes where dst_wp was (after the pane
    // before it, which is dst_wp itself when src_wp was that pane).
    {
        let dst_panes = &core.tabs[&dst_w].panes;
        let at = dst_panes
            .iter()
            .position(|&x| x == dst_wp)
            .expect("target in its tab");
        let mut tmp_wp = if at > 0 {
            Some(dst_panes[at - 1])
        } else {
            None
        };
        core.tabs.get_mut(&dst_w).unwrap().panes.remove(at);
        let src_panes = &mut core.tabs.get_mut(&src_w).unwrap().panes;
        let s_at = src_panes
            .iter()
            .position(|&x| x == src_wp)
            .expect("source in its tab");
        src_panes[s_at] = dst_wp;
        if tmp_wp == Some(src_wp) {
            tmp_wp = Some(dst_wp);
        }
        let dst_panes = &mut core.tabs.get_mut(&dst_w).unwrap().panes;
        match tmp_wp.and_then(|tmp| dst_panes.iter().position(|&x| x == tmp)) {
            None => dst_panes.insert(0, src_wp),
            Some(after) => dst_panes.insert(after + 1, src_wp),
        }
    }

    // The layout cells, each in its own tab's arena.
    let src_lc = core.panes[&src_wp].layout_cell;
    let dst_lc = core.panes[&dst_wp].layout_cell;
    if let Some(lc) = src_lc {
        core.tabs.get_mut(&src_w).unwrap().layout.get_mut(lc).pane = Some(dst_wp);
    }
    if let Some(lc) = dst_lc {
        core.tabs.get_mut(&dst_w).unwrap().layout.get_mut(lc).pane = Some(src_wp);
    }
    let changed = pane_flags::PANE_STYLECHANGED | pane_flags::PANE_THEMECHANGED;
    {
        let wp = core.panes.get_mut(&dst_wp).unwrap();
        wp.layout_cell = src_lc;
        wp.tab = src_w;
        wp.flags |= changed;
    }
    {
        let wp = core.panes.get_mut(&src_wp).unwrap();
        wp.layout_cell = dst_lc;
        wp.tab = dst_w;
        wp.flags |= changed;
    }

    let (sx, sy, xoff, yoff) = {
        let wp = &core.panes[&src_wp];
        (wp.sx, wp.sy, wp.xoff, wp.yoff)
    };
    let (dsx, dsy, dxoff, dyoff) = {
        let wp = &core.panes[&dst_wp];
        (wp.sx, wp.sy, wp.xoff, wp.yoff)
    };
    {
        let wp = core.panes.get_mut(&src_wp).unwrap();
        wp.xoff = dxoff;
        wp.yoff = dyoff;
    }
    seam::pane_resize(core, src_wp, dsx, dsy);
    {
        let wp = core.panes.get_mut(&dst_wp).unwrap();
        wp.xoff = xoff;
        wp.yoff = yoff;
    }
    seam::pane_resize(core, dst_wp, sx, sy);

    if !detached {
        if src_w != dst_w {
            seam::set_active_pane(core, src_w, dst_wp, true);
            seam::set_active_pane(core, dst_w, src_wp, true);
        } else {
            seam::set_active_pane(core, src_w, dst_wp, true);
        }
    } else {
        if core.tab(src_w).and_then(|w| w.active) == Some(src_wp) {
            seam::set_active_pane(core, src_w, dst_wp, true);
        }
        if core.tab(dst_w).and_then(|w| w.active) == Some(dst_wp) {
            seam::set_active_pane(core, dst_w, src_wp, true);
        }
    }
    if src_w != dst_w {
        seam::pane_stack_remove(core, src_w, src_wp);
        seam::pane_stack_remove(core, dst_w, dst_wp);
        seam::palette_from_option(core, src_wp);
        seam::palette_from_option(core, dst_wp);
        seam::layout_fix_panes(core, src_w);
        seam::redraw_tab(core, src_w);
    }
    seam::layout_fix_panes(core, dst_w);
    seam::redraw_tab(core, dst_w);
    seam::notify_tab(core, "window-layout-changed", src_w);
    if src_w != dst_w {
        seam::notify_tab(core, "window-layout-changed", dst_w);
    }
}

// ------------------------------------------------------------------------- pane join, move

/// join-pane's and move-pane's arguments (one message each, the same fields).
struct Join {
    before: bool,
    detached: bool,
    full: bool,
    horizontal: bool,
    percent: Option<u32>,
    size: Option<String>,
    source: Option<at_language::Target>,
    target: Option<at_language::Target>,
}

fn exec_join(core: &mut Core, item: &mut Item) -> CmdResult {
    let a = match item.request() {
        Some(R::PaneJoin(r)) => Join {
            before: r.before,
            detached: r.detached,
            full: r.full,
            horizontal: r.horizontal,
            percent: r.percent_legacy,
            size: r.size.clone(),
            source: r.source.clone(),
            target: r.target.clone(),
        },
        Some(R::PaneMove(r)) => Join {
            before: r.before,
            detached: r.detached,
            full: r.full,
            horizontal: r.horizontal,
            percent: r.percent_legacy,
            size: r.size.clone(),
            source: r.source.clone(),
            target: r.target.clone(),
        },
        _ => {
            item.error("not a PaneJoin request");
            return CmdResult::Error;
        }
    };
    let Some(dst) = target(core, item, a.target.as_ref(), TargetKind::Pane) else {
        return CmdResult::Error;
    };
    let (dst_s, dst_idx, dst_w, dst_wp) = (dst.s, dst.idx, dst.t, dst.p);
    seam::unzoom_tab(core, dst_w);

    let Some(src) = source(core, item, a.source.as_ref(), TargetKind::Pane, true) else {
        return CmdResult::Error;
    };
    let (src_w, src_wp) = (src.t, src.p);
    seam::unzoom_tab(core, src_w);

    if src_wp == dst_wp {
        item.error("source and target panes must be different");
        return CmdResult::Error;
    }

    let kind = if a.horizontal {
        LayoutType::LeftRight
    } else {
        LayoutType::TopBottom
    };
    let mut curval = 0;
    if a.size.is_some() || a.percent.is_some() {
        curval = match (a.full, kind) {
            (true, LayoutType::TopBottom) => core.tabs[&dst_w].sy,
            (true, _) => core.tabs[&dst_w].sx,
            (false, LayoutType::TopBottom) => core.panes[&dst_wp].sy,
            (false, _) => core.panes[&dst_wp].sx,
        };
    }
    let mut size = -1;
    if let Some(text) = &a.size {
        match percentage(text, 0, i32::MAX as i64, curval as i64) {
            Ok(n) => size = n as i32,
            Err(cause) => {
                item.error(&format!("size {cause}"));
                return CmdResult::Error;
            }
        }
    } else if let Some(pct) = a.percent {
        // The C read -p through 'l' here (args_strtonum_and_expand(args, 'l', ...)), which
        // with no -l is "missing"; the typed -p is the percentage it meant.
        if pct > 100 {
            item.error("size too large");
            return CmdResult::Error;
        }
        size = (curval as i64 * pct as i64 / 100) as i32;
    }

    let mut flags = 0;
    if a.before {
        flags |= spawn_flag::BEFORE;
    }
    if a.full {
        flags |= spawn_flag::FULLSIZE;
    }
    let Some(lc) = seam::layout_split_pane(core, dst_wp, kind, size, flags) else {
        item.error("create pane failed: pane too small");
        return CmdResult::Error;
    };

    seam::layout_close_pane(core, src_wp);
    seam::client_remove_pane(core, src_wp);
    seam::lost_pane(core, src_w, src_wp);
    core.tabs
        .get_mut(&src_w)
        .unwrap()
        .panes
        .retain(|&x| x != src_wp);
    {
        let wp = core.panes.get_mut(&src_wp).unwrap();
        wp.tab = dst_w;
        wp.flags |= pane_flags::PANE_STYLECHANGED | pane_flags::PANE_THEMECHANGED;
    }
    {
        let panes = &mut core.tabs.get_mut(&dst_w).unwrap().panes;
        let at = panes
            .iter()
            .position(|&x| x == dst_wp)
            .expect("target in its tab");
        if flags & spawn_flag::BEFORE != 0 {
            panes.insert(at, src_wp);
        } else {
            panes.insert(at + 1, src_wp);
        }
    }
    seam::layout_assign_pane(core, dst_w, lc, src_wp, false);
    seam::palette_from_option(core, src_wp);

    seam::recalculate_sizes(core);

    seam::redraw_tab(core, src_w);
    seam::redraw_tab(core, dst_w);

    if !a.detached {
        seam::set_active_pane(core, dst_w, src_wp, true);
        seam::session_select(core, dst_s, dst_idx);
        item.current = seam::found_from_session(core, dst_s);
        seam::redraw_session(core, dst_s);
    } else {
        seam::status_session(core, dst_s);
    }

    if core.tab(src_w).is_some_and(|w| w.panes.is_empty()) {
        seam::kill_tab(core, src_w, true);
    } else {
        seam::notify_tab(core, "window-layout-changed", src_w);
    }
    seam::notify_tab(core, "window-layout-changed", dst_w);

    CmdResult::Normal
}

// ------------------------------------------------------------------------- pane break

const BREAK_PANE_TEMPLATE: &str = "#{session_name}:#{tab_index}.#{pane_index}";

fn exec_break(core: &mut Core, item: &mut Item) -> CmdResult {
    let r = request!(item, PaneBreak);
    let Some(src) = source(core, item, r.source.as_ref(), TargetKind::Pane, false) else {
        return CmdResult::Error;
    };
    let tc = seam::target_client(core, item);
    let (src_s, wp) = (src.s, src.p);
    let mut wl = src.idx;
    let mut w = src.t;
    let Some(dst) = target_found(core, item, r.target.as_ref(), TargetKind::TabIndex) else {
        return CmdResult::Error;
    };
    let Some(dst_s) = dst.session else {
        return CmdResult::Error;
    };
    // The target's winlink, if its index has one, and the index (-1 for none given).
    let target_wl = dst.tab.and(dst.tab_index);
    let mut idx: i32 = dst.idx.map_or(-1, |i| i as i32);

    if r.after || r.before {
        let from = match target_wl.or_else(|| core.session(dst_s).and_then(|s| s.current)) {
            Some(i) => i,
            None => return CmdResult::Error,
        };
        idx = seam::winlink_shuffle_up(core, dst_s, from, r.before);
        if idx == -1 {
            return CmdResult::Error;
        }
    }
    seam::unzoom_tab(core, w);

    if core.tab(w).is_some_and(|w| w.panes.len() == 1) {
        if let Err(cause) = seam::link_tab(core, src_s, wl, dst_s, idx, false, !r.detached) {
            item.error(&cause);
            return CmdResult::Error;
        }
        if let Some(name) = &r.tab_name {
            seam::tab_set_name(core, w, name);
            crate::options::set_number(core, crate::options::Place::Tab(w), "automatic-rename", 0);
        }
        seam::unlink_tab(core, src_s, wl);
        let Some(found) = seam::winlink_find_by_tab(core, dst_s, w) else {
            return CmdResult::Error;
        };
        wl = found;
    } else {
        if idx != -1
            && core
                .session(dst_s)
                .is_some_and(|s| s.winlink(idx as u32).is_some())
        {
            item.error(&format!("index in use: {idx}"));
            return CmdResult::Error;
        }

        core.tabs.get_mut(&w).unwrap().panes.retain(|&x| x != wp);
        seam::client_remove_pane(core, wp);
        seam::lost_pane(core, w, wp);
        seam::layout_close_pane(core, wp);

        let (sx, sy, xpixel, ypixel) = {
            let old = &core.tabs[&w];
            (old.sx, old.sy, old.xpixel, old.ypixel)
        };
        w = seam::tab_create(core, sx, sy, xpixel, ypixel);
        {
            let pane = core.panes.get_mut(&wp).unwrap();
            pane.tab = w;
            pane.flags |= pane_flags::PANE_STYLECHANGED | pane_flags::PANE_THEMECHANGED;
        }
        {
            let tab = core.tabs.get_mut(&w).unwrap();
            tab.panes.insert(0, wp);
            tab.active = Some(wp);
            tab.latest = tc;
        }

        match &r.tab_name {
            None => {
                let name = seam::default_tab_name(core, w);
                seam::tab_set_name(core, w, &name);
            }
            Some(name) => {
                seam::tab_set_name(core, w, name);
                crate::options::set_number(
                    core,
                    crate::options::Place::Tab(w),
                    "automatic-rename",
                    0,
                );
            }
        }

        seam::layout_init(core, w, wp);
        set_pane_flags(core, wp, pane_flags::PANE_CHANGED);
        seam::palette_from_option(core, wp);

        if idx == -1 {
            let base = crate::options::get_number(
                core,
                crate::options::Place::Session(dst_s),
                "base-index",
            );
            idx = (-1 - base) as i32;
        }
        wl = match seam::session_attach(core, dst_s, w, idx) {
            Ok(wl) => wl,
            // Can't fail: the index was checked free above.
            Err(cause) => {
                item.error(&cause);
                return CmdResult::Error;
            }
        };
        if !r.detached {
            seam::session_select(core, dst_s, wl);
            item.current = seam::found_from_session(core, dst_s);
        }

        seam::redraw_session(core, src_s);
        if src_s != dst_s {
            seam::redraw_session(core, dst_s);
        }
        seam::status_session_group(core, src_s);
        if src_s != dst_s {
            seam::status_session_group(core, dst_s);
        }
    }

    if seam::answer_new_tab(core, item, wl, w, wp) {
        // A tool's answer is the tab.
    } else if r.print {
        let template = r.print_format.as_deref().unwrap_or(BREAK_PANE_TEMPLATE);
        let ctx = crate::format::Context {
            client: tc,
            session: Some(dst_s),
            tab: Some(w),
            pane: Some(wp),
        };
        let text = seam::format_single(core, template, &ctx);
        item.print(&text);
    }
    CmdResult::Normal
}

// ------------------------------------------------------------------------- pane resize

fn exec_resize(core: &mut Core, item: &mut Item) -> CmdResult {
    let r = request!(item, PaneResize);
    let Some(at) = target(core, item, r.target.as_ref(), TargetKind::Pane) else {
        return CmdResult::Error;
    };
    let (wp, w) = (at.p, at.t);

    if r.trim_below {
        let Some(pane) = core.panes.get_mut(&wp) else {
            return CmdResult::Error;
        };
        if !pane.modes.is_empty() {
            return CmdResult::Normal;
        }
        let gd = &mut pane.base.grid;
        let mut adjust = gd.sy - 1 - pane.base.cy;
        if adjust > gd.hsize {
            adjust = gd.hsize;
        }
        gd.remove_history(adjust);
        pane.base.cy += adjust;
        pane.flags |= pane_flags::PANE_REDRAW;
        return CmdResult::Normal;
    }

    if r.mouse {
        let Some(m) = item.event.as_ref().and_then(|e| e.mouse) else {
            return CmdResult::Normal;
        };
        let Some((s, _)) = seam::mouse_window(core, &m) else {
            return CmdResult::Normal;
        };
        let Some(c) = item
            .client
            .filter(|c| core.client(*c).is_some_and(|c| c.session == Some(s)))
        else {
            return CmdResult::Normal;
        };
        seam::client_set_drag_update(core, c, Some(resize_mouse_update));
        resize_mouse_update(core, c, &m);
        return CmdResult::Normal;
    }

    if r.zoom {
        if core.tab(w).is_some_and(|w| w.zoomed()) {
            seam::unzoom(core, w, true);
        } else {
            seam::zoom(core, wp);
        }
        seam::redraw_tab(core, w);
        return CmdResult::Normal;
    }
    seam::unzoom_tab(core, w);

    let adjust: i32 = match &r.adjustment {
        None => 1,
        Some(text) => match crate::options::strtonum(text, 1, i32::MAX as i64) {
            Ok(n) => n as i32,
            Err(e) => {
                item.error(&format!("adjustment {e}"));
                return CmdResult::Error;
            }
        },
    };

    let (wsx, wsy) = (core.tabs[&w].sx, core.tabs[&w].sy);
    if let Some(text) = &r.width {
        match percentage(text, 0, i32::MAX as i64, wsx as i64) {
            Ok(x) => seam::layout_resize_pane_to(core, wp, LayoutType::LeftRight, x as u32),
            Err(cause) => {
                item.error(&format!("width {cause}"));
                return CmdResult::Error;
            }
        }
    }
    if let Some(text) = &r.height {
        let mut y = match percentage(text, 0, i32::MAX as i64, wsy as i64) {
            Ok(y) => y as u32,
            Err(cause) => {
                item.error(&format!("height {cause}"));
                return CmdResult::Error;
            }
        };
        let status =
            crate::options::get_number(core, crate::options::Place::Tab(w), "pane-border-status");
        let (yoff, psy) = (core.panes[&wp].yoff, core.panes[&wp].sy);
        let unlimited = y == i32::MAX as u32;
        if status == crate::objects::tab::PANE_STATUS_TOP && !unlimited && yoff == 1 {
            y += 1;
        } else if status == crate::objects::tab::PANE_STATUS_BOTTOM
            && !unlimited
            && yoff + psy == wsy - 1
        {
            y += 1;
        }
        seam::layout_resize_pane_to(core, wp, LayoutType::TopBottom, y);
    }

    if r.left {
        seam::layout_resize_pane(core, wp, LayoutType::LeftRight, -adjust, true);
    } else if r.right {
        seam::layout_resize_pane(core, wp, LayoutType::LeftRight, adjust, true);
    } else if r.up {
        seam::layout_resize_pane(core, wp, LayoutType::TopBottom, -adjust, true);
    } else if r.down {
        seam::layout_resize_pane(core, wp, LayoutType::TopBottom, adjust, true);
    }
    seam::redraw_tab(core, w);
    CmdResult::Normal
}

/// A mouse row without the status line's rows (resize_pane_mouse_update's): below a status
/// line on top, less its rows; at or past one at the bottom, the row above it.
fn without_status(v: u32, m: &crate::keys::Mouse) -> u32 {
    match m.status_at {
        Some(0) if v >= m.status_lines => v - m.status_lines,
        Some(at) if at > 0 && v >= at => at - 1,
        _ => v,
    }
}

/// cmd_resize_pane_mouse_update: a drag on a border moves it, and the borders that meet
/// there, by as far as the mouse went.
fn resize_mouse_update(core: &mut Core, c: ClientId, mouse: &crate::keys::Mouse) {
    const OFFSETS: [(i32, i32); 5] = [(0, 0), (0, 1), (1, 0), (0, -1), (-1, 0)];
    let Some((s, idx)) = seam::mouse_window(core, mouse) else {
        seam::client_set_drag_update(core, c, None);
        return;
    };
    let Some(w) = core
        .session(s)
        .and_then(|s| s.winlink(idx))
        .map(|wl| wl.tab)
    else {
        seam::client_set_drag_update(core, c, None);
        return;
    };
    let m = mouse;
    let y = without_status(m.y + m.oy, m);
    let x = m.x + m.ox;
    let ly = without_status(m.ly + m.oy, m);
    let lx = m.lx + m.ox;

    let mut cells = Vec::with_capacity(OFFSETS.len());
    for (dx, dy) in OFFSETS {
        let (cx, cy) = (
            (lx as i64 + dx as i64) as u32,
            (ly as i64 + dy as i64) as u32,
        );
        if let Some(lc) = seam::layout_search_by_border(core, w, cx, cy) {
            if !cells.contains(&lc) {
                cells.push(lc);
            }
        }
    }
    if cells.is_empty() {
        return;
    }
    let mut resizes = 0;
    for lc in cells {
        let layout = &core.tabs[&w].layout;
        let Some(parent) = layout.get(lc).parent else {
            continue;
        };
        let kind = layout.get(parent).kind;
        if y != ly && kind == LayoutType::TopBottom {
            seam::layout_resize_layout(core, w, lc, kind, y as i32 - ly as i32, false);
            resizes += 1;
        } else if x != lx && kind == LayoutType::LeftRight {
            seam::layout_resize_layout(core, w, lc, kind, x as i32 - lx as i32, false);
            resizes += 1;
        }
    }
    if resizes != 0 {
        seam::redraw_tab(core, w);
    }
}

// ------------------------------------------------------------------------- pane respawn

fn exec_respawn(core: &mut Core, item: &mut Item) -> CmdResult {
    let r = request!(item, PaneRespawn);
    let Some(at) = target(core, item, r.target.as_ref(), TargetKind::Pane) else {
        return CmdResult::Error;
    };
    let mut sc = seam::Spawn {
        client: item.client,
        target_client: seam::target_client(core, item),
        session: Some(at.s),
        winlink: Some(at.idx),
        pane0: Some(at.p),
        idx: -1,
        flags: spawn_flag::RESPAWN,
        ..Default::default()
    };
    if let Some(program) = &r.program {
        let (mut env, mut options) = (Vec::new(), Vec::new());
        program_into(program, &mut sc.argv, &mut sc.cwd, &mut env, &mut options);
        for (name, value) in env {
            sc.environment.set(&name, 0, &value);
        }
    }
    if r.kill {
        sc.flags |= spawn_flag::KILL;
    }
    if let Err(cause) = seam::spawn_pane(core, item, &sc) {
        item.error(&format!("respawn pane failed: {cause}"));
        return CmdResult::Error;
    }
    set_pane_flags(core, at.p, pane_flags::PANE_REDRAW);
    if let Some(t) = tab_of(core, at.p) {
        seam::redraw_tab_borders(core, t);
        seam::status_tab(core, t);
    }
    CmdResult::Normal
}

// ------------------------------------------------------------------------- pane capture

/// capture-pane's arguments.
#[derive(Default)]
struct Capture {
    alternate: bool,
    quiet: bool,
    mode_screen: bool,
    start: Option<i32>,
    end: Option<i32>,
    /// -S - and -E -: the history's start, the screen's end.
    start_all: bool,
    end_all: bool,
    join: bool,
    sequences: bool,
    escape: bool,
    trim_trailing: bool,
    keep_spaces: bool,
    pending: bool,
    buffer: Option<String>,
    print: bool,
}

impl Capture {
    fn from(r: &at_language::PaneCapture) -> Capture {
        Capture {
            alternate: r.alternate,
            quiet: r.quiet,
            mode_screen: r.mode_screen,
            start: r.start_line,
            end: r.end_line,
            start_all: false,
            end_all: false,
            join: r.join,
            sequences: r.form == at_language::CaptureForm::CaptureCells as i32,
            escape: r.escape_nonprintable,
            trim_trailing: r.trim_trailing,
            keep_spaces: r.keep_trailing_spaces,
            pending: r.pending_only,
            buffer: r.buffer.clone(),
            // A tool's capture is answered; a person's -p is printed by the command role
            // from that answer.
            print: true,
        }
    }
}

/// cmd_capture_pane_pending: what the pane's parser holds back, with -C each byte that
/// isn't printable (or is a backslash) as \ooo.
fn capture_pending(pending: Option<&[u8]>, escape: bool) -> Vec<u8> {
    let Some(line) = pending else {
        return Vec::new();
    };
    if !escape {
        return line.to_vec();
    }
    let mut buf = Vec::with_capacity(line.len());
    for &b in line {
        // The C compared a (signed) char: bytes from 0x80 are below ' ' there.
        if b >= b' ' && b < 0x80 && b != b'\\' {
            buf.push(b);
        } else {
            buf.extend_from_slice(format!("\\{:03o}", b).as_bytes());
        }
    }
    buf
}

/// The first and last line of the grid to capture (top, bottom), from -S and -E.
fn capture_range(a: &Capture, hsize: u32, sy: u32) -> (u32, u32) {
    let last = hsize + sy - 1;
    let line = |n: Option<i32>, all: Option<u32>, default: u32| -> u32 {
        if let Some(all) = all {
            return all;
        }
        let v = match n {
            None => default,
            Some(n) if n < 0 && n.unsigned_abs() > hsize => 0,
            Some(n) => (hsize as i64 + n as i64) as u32,
        };
        v.min(last)
    };
    let top = line(a.start, a.start_all.then_some(0), hsize);
    let bottom = line(a.end, a.end_all.then_some(last), last);
    if bottom < top {
        (bottom, top)
    } else {
        (top, bottom)
    }
}

/// cmd_capture_pane_history: the lines, each ending in a newline unless -J joins it to the
/// next; None after an error.
fn capture_history(core: &Core, item: &mut Item, a: &Capture, wp: PaneId) -> Option<Vec<u8>> {
    use crate::screen::grid::{line_flag, string_flag};
    let pane = core.pane(wp)?;
    let sx = pane.base.grid.sx;
    let (s, gd) = if a.alternate {
        match &pane.base.saved_grid {
            Some(gd) => (&pane.base, gd),
            None => {
                if !a.quiet {
                    item.error("no alternate screen");
                    return None;
                }
                return Some(Vec::new());
            }
        }
    } else if a.mode_screen {
        match seam::mode_screen(core, wp) {
            Some(s) => (s, &s.grid),
            None => (&pane.base, &pane.base.grid),
        }
    } else {
        (&pane.base, &pane.base.grid)
    };

    let (top, bottom) = capture_range(a, gd.hsize, gd.sy);

    let mut flags = 0;
    if a.sequences {
        flags |= string_flag::WITH_SEQUENCES;
    }
    if a.escape {
        flags |= string_flag::ESCAPE_SEQUENCES;
    }
    if !a.join && !a.trim_trailing {
        flags |= string_flag::EMPTY_CELLS;
    }
    if !a.join && !a.keep_spaces {
        flags |= string_flag::TRIM_SPACES;
    }

    let hl = seam::screen_hyperlinks(s);
    let mut buf = Vec::new();
    let mut gc = None;
    for i in top..=bottom {
        let line = gd.string_cells(0, i, sx, &mut gc, flags, hl);
        buf.extend_from_slice(line.as_bytes());
        let wrapped = gd
            .peek_line(i)
            .is_some_and(|gl| gl.flags & line_flag::WRAPPED != 0);
        if !a.join || !wrapped {
            buf.push(b'\n');
        }
    }
    Some(buf)
}

fn exec_capture(core: &mut Core, item: &mut Item) -> CmdResult {
    let r = request!(item, PaneCapture);
    let a = Capture::from(&r);
    let Some(at) = target(core, item, r.target.as_ref(), TargetKind::Pane) else {
        return CmdResult::Error;
    };
    let wp = at.p;

    let buf = if a.pending {
        let pending = seam::input_pending(core, wp);
        capture_pending(pending.as_deref(), a.escape)
    } else {
        match capture_history(core, item, &a, wp) {
            Some(buf) => buf,
            None => return CmdResult::Error,
        }
    };

    // A tool's answer is the lines, unless they go to a buffer.
    if a.buffer.is_none() && seam::answer_captured(core, item, &buf) {
        return CmdResult::Normal;
    }
    if a.buffer.is_none() && a.print {
        let mut buf = buf;
        if buf.last() == Some(&b'\n') {
            buf.pop();
        }
        buf.push(b'\n');
        if seam::client_print(core, item.client, &buf).is_err() {
            item.error("can't write to client");
            return CmdResult::Error;
        }
        return CmdResult::Normal;
    }
    if let Err(cause) = crate::objects::paste::set(core, buf, a.buffer.as_deref()) {
        item.error(&cause);
        return CmdResult::Error;
    }
    CmdResult::Normal
}

fn exec_clear_history(core: &mut Core, item: &mut Item) -> CmdResult {
    let r = request!(item, PaneClearHistory);
    let Some(at) = target(core, item, r.target.as_ref(), TargetKind::Pane) else {
        return CmdResult::Error;
    };
    seam::reset_mode_all(core, at.p);
    if let Some(pane) = core.panes.get_mut(&at.p) {
        pane.base.grid.clear_history();
    }
    if r.hyperlinks {
        seam::screen_reset_hyperlinks(core, at.p);
    }
    CmdResult::Normal
}

// ------------------------------------------------------------------------- pane send-keys

use ordos_platform::keys::{KEYC_LITERAL, KEYC_MASK_FLAGS, KEYC_NONE, KEYC_SENT, KEYC_UNKNOWN};

/// send-keys' arguments.
#[derive(Default)]
struct SendKeys {
    hex: bool,
    as_client_key: bool,
    literal: bool,
    mouse: bool,
    reset: bool,
    mode_command: bool,
    repeat: Option<u32>,
    keys: Vec<String>,
}

/// The bindings a mode's keys ran, in the order sent: the C dispatched each after the one
/// before (its `after`), so they run in that order once the command ends.
type Bound = Vec<crate::keys::bindings::Binding>;

/// Runs the collected bindings after the item, in the order sent (key_bindings_dispatch
/// with the target; each inserted right after the item, so the last goes in first).
fn dispatch_bound(core: &mut Core, item: &Item, tc: Option<ClientId>, bound: Bound) {
    let target = item.target;
    for binding in bound.into_iter().rev() {
        crate::keys::bindings::dispatch(core, &binding, Some(item), tc, None, Some(target), false);
    }
}

/// cmd_send_keys_inject_key: false when the key went nowhere (the C's NULL). A key a
/// mode's table binds is kept to run after the command.
fn inject_key(
    core: &mut Core,
    bound: &mut Bound,
    a: &SendKeys,
    at: &At,
    tc: Option<ClientId>,
    key: u64,
) -> bool {
    if a.as_client_key {
        if let Some(tc) = tc {
            seam::client_handle_key(core, tc, key | KEYC_SENT);
        }
        return true;
    }
    match seam::mode_key_table(core, at.p) {
        None => seam::pane_key(
            core,
            at.p,
            tc,
            Some(at.s),
            Some(at.idx),
            crate::keys::KeyCode(key),
            None,
        ),
        Some(table) => {
            let key = crate::keys::KeyCode(key & !KEYC_MASK_FLAGS);
            if let Some(binding) = crate::keys::bindings::get(core, table, key) {
                bound.push(binding.clone());
            }
            true
        }
    }
}

/// cmd_send_keys_inject_string: a key by its name, or the text as keys, one per character.
fn inject_string(
    core: &mut Core,
    bound: &mut Bound,
    a: &SendKeys,
    at: &At,
    tc: Option<ClientId>,
    s: &str,
) {
    if a.hex {
        // strtol base 16: an optional 0x, digits and nothing after, 0 to 0xff.
        let digits = s
            .strip_prefix("0x")
            .or_else(|| s.strip_prefix("0X"))
            .unwrap_or(s);
        if let Ok(n) = u64::from_str_radix(digits, 16) {
            if !s.is_empty() && n <= 0xff {
                inject_key(core, bound, a, at, tc, KEYC_LITERAL | n);
            }
        }
        return;
    }
    if !a.literal {
        let key = crate::keys::lookup_string(s);
        if key != KEYC_NONE && key != KEYC_UNKNOWN && inject_key(core, bound, a, at, tc, key) {
            return;
        }
    }
    for ch in s.chars() {
        inject_key(core, bound, a, at, tc, literal_key(ch));
    }
}

/// A character typed as a key: itself up to 0x7f, else its Unicode key (utf8_from_data).
fn literal_key(ch: char) -> u64 {
    if (ch as u32) <= 0x7f {
        ch as u64
    } else {
        crate::keys::code::unicode(ch)
    }
}

fn exec_send_keys(core: &mut Core, item: &mut Item) -> CmdResult {
    let (a, spec, client) = match item.request() {
        Some(R::PaneSendKeys(r)) => (
            SendKeys {
                hex: r.hex,
                as_client_key: r.as_client_key,
                literal: r.literal,
                mouse: r.mouse,
                reset: r.reset,
                mode_command: r.copy_mode_command,
                repeat: r.repeat,
                keys: r.keys.clone(),
            },
            r.target.clone(),
            r.client.clone(),
        ),
        Some(R::PaneSendPrefix(r)) => {
            let (second, spec) = (r.second_prefix, r.target.clone());
            return send_prefix(core, item, second, spec);
        }
        _ => {
            item.error("not a PaneSendKeys request");
            return CmdResult::Error;
        }
    };
    let Some(at) = target(core, item, spec.as_ref(), TargetKind::Pane) else {
        return CmdResult::Error;
    };
    // -c names the client (CMD_CLIENT_CFLAG); none found is no error (CMD_CLIENT_CANFAIL).
    if client.is_some() {
        item.target_client = seam::find_client(core, item, client.as_ref(), true);
    }
    let tc = seam::target_client(core, item);
    let mut bound = Bound::new();
    let has_mode = core.pane(at.p).is_some_and(|wp| !wp.modes.is_empty());

    let mut np = 1;
    if let Some(n) = a.repeat {
        if n == 0 {
            item.error("repeat count too small");
            return CmdResult::Error;
        }
        np = n;
        // The count for the mode's next command: with -X it goes with the command below.
        if has_mode
            && !a.mode_command
            && a.keys.is_empty()
            && !seam::mode_set_prefix(core, at.p, np)
        {
            item.error("not in a mode");
            return CmdResult::Error;
        }
    }

    let event = item.event.clone();
    let mouse = event.as_ref().and_then(|e| e.mouse);
    if a.mode_command {
        let cmd = crate::ui::ModeCommand {
            words: a.keys.clone(),
            count: a.repeat,
            client: tc,
            session: Some(at.s),
            mouse: mouse.filter(|m| m.valid),
        };
        if !has_mode || seam::mode_command(core, at.p, &cmd) == crate::ui::ModeAction::NotInMode {
            item.error("not in a mode");
            return CmdResult::Error;
        }
        return CmdResult::Normal;
    }

    if a.mouse {
        let Some((s, _, wp)) = mouse.as_ref().and_then(|m| seam::mouse_pane(core, m)) else {
            item.error("no mouse target");
            return CmdResult::Error;
        };
        let key = event
            .as_ref()
            .map_or(crate::keys::KeyCode(KEYC_NONE), |e| e.key);
        // The C passed the target's winlink with the mouse's pane and session.
        seam::pane_key(core, wp, tc, Some(s), Some(at.idx), key, mouse.as_ref());
        return CmdResult::Normal;
    }

    if a.reset {
        seam::palette_clear(core, at.p);
        seam::input_reset(core, at.p);
        set_pane_flags(
            core,
            at.p,
            pane_flags::PANE_STYLECHANGED | pane_flags::PANE_THEMECHANGED | pane_flags::PANE_REDRAW,
        );
    }

    if a.keys.is_empty() {
        if a.repeat.is_some() || a.reset {
            return CmdResult::Normal;
        }
        let key = seam::event_key(item).unwrap_or(KEYC_NONE);
        for _ in 0..np {
            inject_key(core, &mut bound, &a, &at, tc, key);
        }
        dispatch_bound(core, item, tc, bound);
        return CmdResult::Normal;
    }

    for _ in 0..np {
        for key in &a.keys {
            inject_string(core, &mut bound, &a, &at, tc, key);
        }
    }
    dispatch_bound(core, item, tc, bound);
    CmdResult::Normal
}

fn send_prefix(
    core: &mut Core,
    item: &mut Item,
    second: bool,
    spec: Option<at_language::Target>,
) -> CmdResult {
    let Some(at) = target(core, item, spec.as_ref(), TargetKind::Pane) else {
        return CmdResult::Error;
    };
    let tc = seam::target_client(core, item);
    let name = if second { "prefix2" } else { "prefix" };
    let key = crate::options::get_number(core, crate::options::Place::Session(at.s), name) as u64;
    let mut bound = Bound::new();
    inject_key(core, &mut bound, &SendKeys::default(), &at, tc, key);
    dispatch_bound(core, item, tc, bound);
    CmdResult::Normal
}

// ------------------------------------------------------------------------- pane pipe

fn exec_pipe(core: &mut Core, item: &mut Item) -> CmdResult {
    let r = request!(item, PanePipe);
    let Some(at) = target(core, item, r.target.as_ref(), TargetKind::Pane) else {
        return CmdResult::Error;
    };
    let wp = at.p;

    // Do nothing if pane is dead.
    if core.pane(wp).is_none_or(|p| p.exited()) {
        item.error("target pane has exited");
        return CmdResult::Error;
    }

    // Destroy the old pipe.
    let old = core.pane(wp).and_then(|p| p.pipe);
    if let Some(job) = old {
        seam::pipe_close(core, wp, job);
        if let Some(pane) = core.panes.get_mut(&wp) {
            pane.pipe = None;
        }
        if seam::pane_destroy_ready(core, wp) {
            seam::destroy_pane(core, wp, true);
            return CmdResult::Normal;
        }
    }

    // If no pipe command, that is enough.
    let Some(command) = r.command.filter(|c| !c.is_empty()) else {
        return CmdResult::Normal;
    };

    // With -o, only open the new pipe if there was no previous one: a pipe toggled with a
    // single key.
    if r.only_if_none && old.is_some() {
        return CmdResult::Normal;
    }

    // Expand the command (format_expand_time with the target's defaults).
    let ctx = crate::format::Context {
        client: seam::target_client(core, item),
        session: Some(at.s),
        tab: Some(at.t),
        pane: Some(wp),
    };
    let command = crate::format::expand_time(core, &ctx, &command);

    // What do we want to do? Neither -I or -O is -O.
    let (input, output) = if r.to_pane {
        (true, r.from_pane)
    } else {
        (false, true)
    };

    match seam::pipe_start(core, wp, at.s, &command, input, output) {
        Ok(job) => {
            if let Some(pane) = core.panes.get_mut(&wp) {
                pane.pipe = Some(job);
            }
            CmdResult::Normal
        }
        Err(cause) => {
            item.error(&cause);
            CmdResult::Error
        }
    }
}

// ------------------------------------------------------------------------- pane copy-mode, clock

fn exec_copy_mode(core: &mut Core, item: &mut Item) -> CmdResult {
    if let Some(R::PaneClock(r)) = item.request().cloned() {
        let Some(at) = target(core, item, r.target.as_ref(), TargetKind::Pane) else {
            return CmdResult::Error;
        };
        if let Some(mode) = seam::clock_mode(core, at.p) {
            seam::set_mode(core, at.p, mode);
        }
        return CmdResult::Normal;
    }
    let r = request!(item, PaneCopyMode);
    let Some(at) = target(core, item, r.target.as_ref(), TargetKind::Pane) else {
        return CmdResult::Error;
    };
    let mut wp = at.p;
    let c = item.client;
    let mouse = item.event.as_ref().and_then(|e| e.mouse);

    if r.cancel {
        seam::reset_mode_all(core, wp);
        return CmdResult::Normal;
    }

    if r.mouse_drag {
        let Some((s, _, mwp)) = mouse.as_ref().and_then(|m| seam::mouse_pane(core, m)) else {
            return CmdResult::Normal;
        };
        if c.and_then(|c| core.client(c))
            .is_none_or(|c| c.session != Some(s))
        {
            return CmdResult::Normal;
        }
        wp = mwp;
    }

    let swp = if r.source.is_some() {
        match source(core, item, r.source.as_ref(), TargetKind::Pane, false) {
            Some(src) => src.p,
            None => return CmdResult::Error,
        }
    } else {
        wp
    };
    let mode = seam::copy_mode(core, wp, swp, r.exit_at_bottom, r.hide_position);
    // set_mode is true when the mode was set (window_pane_set_mode's 0).
    if seam::set_mode(core, wp, mode) && r.mouse_drag {
        if let Some(m) = &mouse {
            seam::copy_start_drag(core, c, m);
        }
    }
    if r.page_up {
        seam::copy_pageup(core, wp);
    }
    if r.page_down {
        seam::copy_pagedown(core, wp, r.exit_at_bottom);
    }
    if r.scroll_to_mouse {
        if let (Some(c), Some(m)) = (c, mouse) {
            let mpos = seam::client_slider_mpos(core, c);
            seam::copy_scroll(core, wp, mpos, m.y, r.exit_at_bottom);
        }
        return CmdResult::Normal;
    }
    CmdResult::Normal
}

// ------------------------------------------------------------------------- pane display

/// What display-panes draws over one pane, in the client's cells: the pane's number in big
/// digits (or small, if it doesn't fit), its size top right and its letter (panes 10 to
/// 34) under the digits.
#[derive(Clone, Debug, PartialEq, Eq)]
pub(crate) enum PaneNumber {
    /// Text at a cell, in the pane's colour as the foreground.
    Text { x: u32, y: u32, text: String },
    /// A block of the big digits, the colour as the background.
    Block { x: u32, y: u32 },
}

/// The visible part of a pane in the client's view (ctx's ox, oy, sx, sy): its offset and
/// size there.
fn visible_part(off: u32, size: u32, view_off: u32, view_size: u32) -> Option<(u32, u32)> {
    if off + size <= view_off || off >= view_off + view_size {
        return None;
    }
    Some(if off >= view_off && off + size <= view_off + view_size {
        // All visible.
        (off - view_off, size)
    } else if off < view_off && off + size > view_off + view_size {
        // Both sides not visible.
        (0, view_size)
    } else if off < view_off {
        // Start not visible.
        (0, size - (view_off - off))
    } else {
        // End not visible: what is left of the view (the C took it from the pane's size,
        // which wrapped round; a stated difference).
        let o = off - view_off;
        (o, view_off + view_size - off)
    })
}

/// The view a client has of its tab: offset, size and the status line's place.
#[derive(Clone, Copy, Debug, Default)]
pub struct View {
    pub ox: u32,
    pub oy: u32,
    pub sx: u32,
    pub sy: u32,
    pub statustop: bool,
    pub statuslines: u32,
}

/// cmd_display_panes_draw_pane's layout for one pane: what goes where. `digit(n, row,
/// col)` is the clock's big digit table.
pub(crate) fn pane_number_cells(
    pane: u32,
    (xoff_p, yoff_p, psx, psy): (u32, u32, u32, u32),
    view: &View,
    digit: impl Fn(usize, usize, usize) -> bool,
) -> Vec<PaneNumber> {
    let mut out = Vec::new();
    let Some((xoff, sx)) = visible_part(xoff_p, psx, view.ox, view.sx) else {
        return out;
    };
    let Some((mut yoff, sy)) = visible_part(yoff_p, psy, view.oy, view.sy) else {
        return out;
    };
    if view.statustop {
        yoff += view.statuslines;
    }
    let mut px = sx / 2;
    let mut py = sy / 2;

    let buf = pane.to_string();
    let mut len = buf.len() as u32;
    if sx < len {
        return out;
    }
    let rbuf = format!("{psx}x{psy}");
    let lbuf = if pane > 9 && pane < 35 {
        ((b'a' + (pane - 10) as u8) as char).to_string()
    } else {
        String::new()
    };
    let llen = lbuf.len() as u32;

    if sx < len * 6 || sy < 5 {
        if sx >= len + llen + 1 {
            len += llen + 1;
            out.push(PaneNumber::Text {
                x: xoff + px - len / 2,
                y: yoff + py,
                text: format!("{buf} {lbuf}"),
            });
        } else {
            out.push(PaneNumber::Text {
                x: xoff + px - len / 2,
                y: yoff + py,
                text: buf,
            });
        }
        return out;
    }

    px -= len * 3;
    py -= 2;
    for ch in buf.bytes() {
        let idx = (ch - b'0') as usize;
        for j in 0..5u32 {
            for i in px..px + 5 {
                if digit(idx, j as usize, (i - px) as usize) {
                    out.push(PaneNumber::Block {
                        x: xoff + i,
                        y: yoff + py + j,
                    });
                }
            }
        }
        px += 6;
    }

    if sy <= 6 {
        return out;
    }
    let rlen = rbuf.len() as u32;
    if rlen != 0 && sx >= rlen {
        out.push(PaneNumber::Text {
            x: xoff + sx - rlen,
            y: yoff,
            text: rbuf,
        });
    }
    if llen != 0 {
        out.push(PaneNumber::Text {
            x: xoff + sx / 2 + len * 3 - llen - 1,
            y: yoff + py + 5,
            text: lbuf,
        });
    }
    out
}

/// cmd_display_panes_key: a digit or a letter picks pane 0-9 or 10-35.
pub(crate) fn display_key_index(key: u64) -> Option<u32> {
    const MASK_MODIFIERS: u64 = 0x00f0_0000_0000_0000;
    const MASK_KEY: u64 = 0x000f_ffff_ffff_ffff;
    if (b'0' as u64..=b'9' as u64).contains(&key) {
        return Some((key - b'0' as u64) as u32);
    }
    if key & MASK_MODIFIERS != 0 {
        return None;
    }
    let k = key & MASK_KEY;
    (b'a' as u64..=b'z' as u64)
        .contains(&k)
        .then(|| 10 + (k - b'a' as u64) as u32)
}

fn exec_display(core: &mut Core, item: &mut Item) -> CmdResult {
    let r = request!(item, PaneDisplay);
    // -t is the client (CMD_CLIENT_TFLAG).
    let Some(tc) = seam::find_client(core, item, r.target.as_ref(), false) else {
        return CmdResult::Error;
    };
    item.target_client = Some(tc);
    let Some(s) = core.client(tc).and_then(|c| c.session) else {
        item.error("no current session");
        return CmdResult::Error;
    };
    let wait = !r.background;

    if seam::client_has_overlay(core, tc) {
        return CmdResult::Normal;
    }

    let delay = match r.duration_ms {
        Some(d) => d,
        None => crate::options::get_number(
            core,
            crate::options::Place::Session(s),
            "display-panes-time",
        ) as u32,
    };

    let overlay = DisplayPanes {
        item: wait.then_some(item.id),
        action: display_action(r.template.as_deref()),
        keys: !r.no_keys,
    };
    seam::client_set_overlay(core, tc, delay, Box::new(overlay));
    if wait {
        CmdResult::Wait
    } else {
        CmdResult::Normal
    }
}

/// A display-panes overlay (cmd_display_panes_data): the item waiting on it, if one does,
/// what a pick runs, and whether it takes keys (-N doesn't).
struct DisplayPanes {
    item: Option<u64>,
    action: DisplayAction,
    keys: bool,
}

/// What a pick runs, with the picked pane as its target: `pane select` (the C's default
/// template), or a compiled handler the template names (`handler <name>`).
#[derive(Clone, Debug, PartialEq, Eq)]
pub(crate) enum DisplayAction {
    SelectPane,
    Handler(String),
}

/// The template as an action: none, or anything but `handler <name>`, is `pane select`
/// (a built-in never sends command text; PLAN 1.5).
fn display_action(template: Option<&str>) -> DisplayAction {
    match template.map(str::trim) {
        Some(t) if t.starts_with("handler ") => {
            DisplayAction::Handler(t["handler ".len()..].trim().to_string())
        }
        _ => DisplayAction::SelectPane,
    }
}

impl crate::server::client::Overlay for DisplayPanes {
    /// cmd_display_panes_draw: each visible pane of the client's current tab.
    fn draw(&mut self, core: &mut Core, c: ClientId) {
        let Some(s) = core.client(c).and_then(|c| c.session) else {
            return;
        };
        let Some(w) = core.session(s).and_then(|s| s.current_tab()) else {
            return;
        };
        crate::objects::log_debug(&format!("cmd_display_panes_draw: {} @{}", c.0, w.0));
        let view = seam::client_view(core, c);
        let place = crate::options::Place::Session(s);
        let colour = crate::options::get_number(core, place, "display-panes-colour") as i32;
        let active_colour =
            crate::options::get_number(core, place, "display-panes-active-colour") as i32;
        let (panes, active) = match core.tab(w) {
            Some(tab) => (tab.panes.clone(), tab.active),
            None => return,
        };
        for p in panes {
            if !seam::pane_visible(core, p) {
                continue;
            }
            let Some(index) = seam::pane_index(core, p) else {
                crate::objects::needs::log_debug("display-panes: index not found");
                continue;
            };
            let Some(wp) = core.pane(p) else { continue };
            let geometry = (wp.xoff, wp.yoff, wp.sx, wp.sy);
            let ops = pane_number_cells(index, geometry, &view, seam::clock_digit);
            let colour = if active == Some(p) {
                active_colour
            } else {
                colour
            };
            for op in ops {
                match op {
                    PaneNumber::Text { x, y, text } => {
                        seam::client_draw_text(core, c, x, y, &text, colour)
                    }
                    PaneNumber::Block { x, y } => seam::client_draw_block(core, c, x, y, colour),
                }
            }
            seam::client_draw_home(core, c);
        }
    }

    /// cmd_display_panes_key: a digit or letter picks a pane and closes it; another key
    /// passes on.
    fn key(
        &mut self,
        core: &mut Core,
        c: ClientId,
        event: &crate::server::client::KeyEvent,
    ) -> i32 {
        if !self.keys {
            return -1;
        }
        let Some(index) = display_key_index(event.key) else {
            return -1;
        };
        let Some(s) = core.client(c).and_then(|c| c.session) else {
            return 1;
        };
        let Some(idx) = core.session(s).and_then(|s| s.current) else {
            return 1;
        };
        let Some(w) = core.session(s).and_then(|s| s.current_tab()) else {
            return 1;
        };
        let Some(wp) = seam::pane_at_index(core, w, index) else {
            return 1;
        };
        seam::unzoom(core, w, true);

        let pane = Some(at_language::Target {
            target: Some(at_language::target::Target::Pane(at_language::PaneId {
                id: wp.0,
            })),
        });
        let action = match &self.action {
            DisplayAction::SelectPane => {
                crate::keys::bindings::Action::Request(R::PaneSelect(at_language::PaneSelect {
                    target: pane,
                    ..Default::default()
                }))
            }
            DisplayAction::Handler(name) => match core.registry.find_handler(name) {
                Some(h) => crate::keys::bindings::Action::Handler(h.name),
                None => {
                    let error = format!("unknown handler: {name}");
                    crate::command::queue::Queue::append(core, Some(c), Item::error_item(&error));
                    return 1;
                }
            },
        };
        let found = seam::found_from_winlink_pane(core, s, idx, wp);
        match self.item {
            // The pick runs after the waiting item, with its state (cmdq_insert_after).
            // The waiting item holds the client's queue: what is appended there runs right
            // after it goes on (cmdq_insert_after).
            Some(_) => seam::run_for_client(core, c, found, action),
            None => seam::run_for_client(core, c, found, action),
        }
        1
    }

    /// cmd_display_panes_free: the waiting item goes on.
    fn free(&mut self, core: &mut Core, c: ClientId) {
        if let Some(id) = self.item.take() {
            crate::command::queue::Queue::continue_item(core, id);
        }
    }
}

// ------------------------------------------------------------------------- pane adopt

/// cmd_adopt_pane_draw's bytes: a captured screen with each newline a CR LF.
pub(crate) fn adopt_screen_bytes(buf: &[u8]) -> Vec<u8> {
    let mut out = Vec::with_capacity(buf.len() * 2);
    for &b in buf {
        if b == b'\n' {
            out.push(b'\r');
        }
        out.push(b);
    }
    out
}

fn exec_adopt(core: &mut Core, item: &mut Item) -> CmdResult {
    let r = request!(item, PaneAdopt);
    if !cfg!(target_os = "linux") {
        item.error("pane adopt is only on Linux");
        return CmdResult::Error;
    }
    let Some(at) = target(core, item, r.target.as_ref(), TargetKind::Pane) else {
        return CmdResult::Error;
    };
    let wp = at.p;
    let (Some(server_pid), Some(fd_number), Some(pane_pid)) = (r.server_pid, r.fd, r.pane_pid)
    else {
        item.error("-p, -f and -P are needed");
        return CmdResult::Error;
    };
    for (n, min) in [(server_pid, 1), (fd_number, 0), (pane_pid, 1)] {
        if n < min {
            item.error("too small");
            return CmdResult::Error;
        }
        if n > i32::MAX as u32 {
            item.error("too large");
            return CmdResult::Error;
        }
    }

    let term = match seam::adopt_terminal(core, wp, server_pid, fd_number) {
        Ok(term) => term,
        Err(cause) => {
            item.error(&cause);
            return CmdResult::Error;
        }
    };
    let size = term.size;
    // Let go of the pane's own terminal (its program gets a hangup and its exit matches no
    // pane once the pid is the adopted one), and take the other server's.
    seam::pane_take_terminal(core, wp, term, pane_pid);

    if let Some(path) = &r.screen_file {
        match std::fs::read(path) {
            Ok(buf) => seam::input_parse_buffer(core, wp, &adopt_screen_bytes(&buf)),
            Err(e) => item.error(&format!(
                "{path}: {}",
                crate::server::file::strerror(crate::server::file::errno_of(&e))
            )),
        }
    }

    // The program draws again at this pane's size. A terminal already at that size sends
    // no SIGWINCH, so it is nudged off it first.
    let (sx, sy) = (core.panes[&wp].sx, core.panes[&wp].sy);
    if size == Some((sx, sy)) && sy > 1 {
        seam::pane_send_resize(core, wp, sx, sy - 1);
    }
    seam::pane_send_resize(core, wp, sx, sy);
    set_pane_flags(core, wp, pane_flags::PANE_REDRAW);
    if let Some(t) = tab_of(core, wp) {
        seam::redraw_tab(core, t);
    }
    CmdResult::Normal
}

// ------------------------------------------------------------------------- pane export

fn exec_export(core: &mut Core, item: &mut Item) -> CmdResult {
    let r = request!(item, PaneExport);
    if !cfg!(windows) {
        item.error("pane export is only on Windows");
        return CmdResult::Error;
    }
    let Some(at) = target(core, item, r.target.as_ref(), TargetKind::Pane) else {
        return CmdResult::Error;
    };
    if r.server_pid == 0 {
        item.error("-p names the server to hand the pane to");
        return CmdResult::Error;
    }
    if r.server_pid > i32::MAX as u32 {
        item.error("server pid too large");
        return CmdResult::Error;
    }
    if let Err(cause) = seam::export_pane(core, at.p, r.server_pid, &r.file) {
        item.error(&cause);
        return CmdResult::Error;
    }
    CmdResult::Normal
}

// ------------------------------------------------------------------------- entries

macro_rules! entry {
    ($name:ident, $noun:literal, $verb:literal, $old:expr, $alias:expr, $usage:literal, $target:ident, $flags:expr, $exec:ident) => {
        pub static $name: CommandEntry = CommandEntry {
            piece: "sessions",
            noun: $noun,
            verb: $verb,
            old_name: $old,
            alias: $alias,
            usage: $usage,
            target: TargetKind::$target,
            flags: $flags,
            exec: $exec,
        };
    };
}
pub(crate) use entry;

use cmd_flag::*;

entry!(SPLIT, "pane", "split", Some("split-window"), Some("splitw"),
    "[-bdefhIPRvZ] [-c start-directory] [-e environment] [-F format] [-l size] [-M pane-file] [-o option=value] [-t target-pane] [shell-command [argument ...]]",
    Pane, 0, exec_split);
entry!(
    KILL,
    "pane",
    "kill",
    Some("kill-pane"),
    Some("killp"),
    "[-a] [-t target-pane]",
    Pane,
    AFTERHOOK,
    exec_kill
);
entry!(
    CLOSE,
    "pane",
    "close",
    Some("close-pane"),
    Some("closep"),
    "[-a] [-t target-pane]",
    Pane,
    AFTERHOOK,
    exec_close_pane
);
entry!(
    CLOSE_TAB,
    "tab",
    "close",
    Some("close-window"),
    Some("closew"),
    "[-a] [-t target-window]",
    Tab,
    0,
    exec_close_tab
);
entry!(
    CLOSE_SESSION,
    "session",
    "close",
    Some("close-session"),
    None,
    "[-a] [-t target-session]",
    Session,
    0,
    exec_close_session
);
entry!(
    SELECT,
    "pane",
    "select",
    Some("select-pane"),
    Some("selectp"),
    "[-DdeLlMmRUZ] [-T title] [-t target-pane]",
    Pane,
    0,
    exec_select
);
entry!(
    LAST,
    "pane",
    "last",
    Some("last-pane"),
    Some("lastp"),
    "[-deZ] [-t target-window]",
    Tab,
    0,
    exec_select
);
entry!(
    SWAP,
    "pane",
    "swap",
    Some("swap-pane"),
    Some("swapp"),
    "[-dDUZ] [-s src-pane] [-t dst-pane]",
    Pane,
    0,
    exec_swap
);
entry!(
    JOIN,
    "pane",
    "join",
    Some("join-pane"),
    Some("joinp"),
    "[-bdfhv] [-l size] [-s src-pane] [-t dst-pane]",
    Pane,
    0,
    exec_join
);
entry!(
    MOVE,
    "pane",
    "move",
    Some("move-pane"),
    Some("movep"),
    "[-bdfhv] [-l size] [-s src-pane] [-t dst-pane]",
    Pane,
    0,
    exec_join
);
entry!(
    BREAK,
    "pane",
    "break",
    Some("break-pane"),
    Some("breakp"),
    "[-abdP] [-F format] [-n window-name] [-s src-pane] [-t dst-window]",
    TabIndex,
    0,
    exec_break
);
entry!(
    RESIZE,
    "pane",
    "resize",
    Some("resize-pane"),
    Some("resizep"),
    "[-DLMRTUZ] [-x width] [-y height] [-t target-pane] [adjustment]",
    Pane,
    AFTERHOOK,
    exec_resize
);
entry!(
    RESPAWN,
    "pane",
    "respawn",
    Some("respawn-pane"),
    Some("respawnp"),
    "[-k] [-c start-directory] [-e environment] [-t target-pane] [shell-command [argument ...]]",
    Pane,
    0,
    exec_respawn
);
entry!(
    CAPTURE,
    "pane",
    "capture",
    Some("capture-pane"),
    Some("capturep"),
    "[-aCeJMNpPqT] [-b buffer-name] [-E end-line] [-S start-line] [-t target-pane]",
    Pane,
    AFTERHOOK,
    exec_capture
);
entry!(
    CLEAR_HISTORY,
    "pane",
    "clear-history",
    Some("clear-history"),
    Some("clearhist"),
    "[-H] [-t target-pane]",
    Pane,
    AFTERHOOK,
    exec_clear_history
);
entry!(
    SEND_KEYS,
    "pane",
    "send-keys",
    Some("send-keys"),
    Some("send"),
    "[-FHKlMRX] [-c target-client] [-N repeat-count] [-t target-pane] [key ...]",
    Pane,
    AFTERHOOK | CLIENT_CFLAG | CLIENT_CANFAIL,
    exec_send_keys
);
entry!(
    SEND_PREFIX,
    "pane",
    "send-prefix",
    Some("send-prefix"),
    None,
    "[-2] [-t target-pane]",
    Pane,
    AFTERHOOK,
    exec_send_keys
);
entry!(
    PIPE,
    "pane",
    "pipe",
    Some("pipe-pane"),
    Some("pipep"),
    "[-IOo] [-t target-pane] [shell-command]",
    Pane,
    AFTERHOOK,
    exec_pipe
);
entry!(
    COPY_MODE,
    "pane",
    "copy-mode",
    Some("copy-mode"),
    None,
    "[-deHMqSu] [-s src-pane] [-t target-pane]",
    Pane,
    AFTERHOOK,
    exec_copy_mode
);
entry!(
    CLOCK,
    "pane",
    "clock",
    Some("clock-mode"),
    None,
    "[-t target-pane]",
    Pane,
    AFTERHOOK,
    exec_copy_mode
);
entry!(
    DISPLAY,
    "pane",
    "display",
    Some("display-panes"),
    Some("displayp"),
    "[-bN] [-d duration] [-t target-client] [template]",
    Client,
    AFTERHOOK | CLIENT_TFLAG,
    exec_display
);
entry!(
    ADOPT,
    "pane",
    "adopt",
    Some("adopt-pane"),
    None,
    "-p server-pid -f fd -P pane-pid [-s screen-file] [-t target-pane]",
    Pane,
    0,
    exec_adopt
);
entry!(
    EXPORT,
    "pane",
    "export",
    Some("export-pane"),
    None,
    "-p server-pid [-t target-pane] pane-file",
    Pane,
    0,
    exec_export
);

/// The pane commands, and close's tab and session forms (cmd-close.c is one function).
pub static ENTRIES: &[&CommandEntry] = &[
    &SPLIT,
    &KILL,
    &CLOSE,
    &CLOSE_TAB,
    &CLOSE_SESSION,
    &SELECT,
    &LAST,
    &SWAP,
    &JOIN,
    &MOVE,
    &BREAK,
    &RESIZE,
    &RESPAWN,
    &CAPTURE,
    &CLEAR_HISTORY,
    &SEND_KEYS,
    &SEND_PREFIX,
    &PIPE,
    &COPY_MODE,
    &CLOCK,
    &DISPLAY,
    &ADOPT,
    &EXPORT,
];

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn percentage_reads_cells_and_percent_as_args_string_percentage() {
        assert_eq!(percentage("10", 0, 100, 50), Ok(10));
        assert_eq!(percentage("50%", 0, 1000, 80), Ok(40));
        assert_eq!(percentage("", 0, 10, 10), Err("empty".into()));
        assert_eq!(percentage("101%", 0, 1000, 80), Err("too large".into()));
        assert_eq!(percentage("100%", 0, 10, 80), Err("too large".into()));
        assert_eq!(percentage("0%", 1, 10, 80), Err("too small".into()));
        assert_eq!(percentage("x", 0, 10, 80), Err("invalid".into()));
        assert_eq!(percentage("11", 0, 10, 80), Err("too large".into()));
    }

    #[test]
    fn capture_range_is_capture_panes() {
        let a = Capture::default();
        // No -S/-E: the visible screen.
        assert_eq!(capture_range(&a, 100, 24), (100, 123));
        let a = Capture {
            start: Some(-10),
            end: Some(5),
            ..Default::default()
        };
        assert_eq!(capture_range(&a, 100, 24), (90, 105));
        // Further back than the history is its start; past the screen its end.
        let a = Capture {
            start: Some(-1000),
            end: Some(1000),
            ..Default::default()
        };
        assert_eq!(capture_range(&a, 100, 24), (0, 123));
        // -S - and -E -, and a range given backwards.
        let a = Capture {
            start_all: true,
            end_all: true,
            ..Default::default()
        };
        assert_eq!(capture_range(&a, 100, 24), (0, 123));
        let a = Capture {
            start: Some(5),
            end: Some(-5),
            ..Default::default()
        };
        assert_eq!(capture_range(&a, 100, 24), (95, 105));
    }

    #[test]
    fn pending_bytes_escape_as_octal() {
        assert_eq!(capture_pending(None, true), b"");
        assert_eq!(capture_pending(Some(b"a\x1b[1m\\"), false), b"a\x1b[1m\\");
        assert_eq!(
            capture_pending(Some(b"a\x1b[\\\xe9"), true),
            b"a\\033[\\134\\351"
        );
    }

    #[test]
    fn display_keys_pick_digits_and_letters() {
        assert_eq!(display_key_index(b'0' as u64), Some(0));
        assert_eq!(display_key_index(b'9' as u64), Some(9));
        assert_eq!(display_key_index(b'a' as u64), Some(10));
        assert_eq!(display_key_index(b'z' as u64), Some(35));
        assert_eq!(display_key_index(b'A' as u64), None);
        // A modifier (Meta) takes the key away.
        assert_eq!(display_key_index(0x0010_0000_0000_0000 | b'a' as u64), None);
    }

    fn eight(_: usize, _: usize, _: usize) -> bool {
        true
    }

    #[test]
    fn pane_numbers_lay_out_as_the_c_draws_them() {
        let view = View {
            ox: 0,
            oy: 0,
            sx: 80,
            sy: 24,
            statustop: false,
            statuslines: 1,
        };
        // A small pane: the number and its letter in text at the middle.
        let ops = pane_number_cells(12, (0, 0, 8, 4), &view, eight);
        assert_eq!(
            ops,
            vec![PaneNumber::Text {
                x: 4 - 4 / 2,
                y: 2,
                text: "12 c".into()
            }]
        );
        // Too narrow even for the number.
        assert!(pane_number_cells(123, (0, 0, 2, 4), &view, eight).is_empty());
        // A big pane: 5x5 blocks per digit, the size top right, no letter for pane 3.
        let ops = pane_number_cells(3, (0, 0, 40, 12), &view, eight);
        assert_eq!(
            ops.iter()
                .filter(|o| matches!(o, PaneNumber::Block { .. }))
                .count(),
            25
        );
        assert_eq!(
            ops.last(),
            Some(&PaneNumber::Text {
                x: 40 - 5,
                y: 0,
                text: "40x12".into()
            })
        );
        // A status line on top moves it down; a pane out of view draws nothing.
        let top = View {
            statustop: true,
            ..view
        };
        let ops = pane_number_cells(1, (0, 0, 8, 4), &top, eight);
        // The C counts the space before a letter even with none: "1 " starts a cell left.
        assert_eq!(
            ops,
            vec![PaneNumber::Text {
                x: 3,
                y: 3,
                text: "1 ".into()
            }]
        );
        assert!(pane_number_cells(1, (100, 0, 8, 4), &view, eight).is_empty());
    }

    #[test]
    fn visible_parts_clip_to_the_view() {
        assert_eq!(visible_part(10, 5, 0, 80), Some((10, 5)));
        assert_eq!(visible_part(0, 100, 10, 80), Some((0, 80)));
        assert_eq!(visible_part(5, 20, 10, 80), Some((0, 15)));
        assert_eq!(visible_part(85, 20, 10, 80), Some((75, 5)));
        assert_eq!(visible_part(90, 5, 10, 80), None);
    }

    #[test]
    fn adopted_screens_end_lines_in_cr_lf() {
        assert_eq!(adopt_screen_bytes(b"a\nb\n"), b"a\r\nb\r\n");
    }

    #[test]
    fn templates_name_select_or_a_handler() {
        assert_eq!(display_action(None), DisplayAction::SelectPane);
        assert_eq!(
            display_action(Some("pane select -t %%")),
            DisplayAction::SelectPane
        );
        assert_eq!(
            display_action(Some("handler swap-with")),
            DisplayAction::Handler("swap-with".into())
        );
    }

    #[test]
    fn a_program_keep_is_remain_on_exit() {
        let program = at_language::Program {
            argv: vec!["pwsh".into()],
            working_directory: "C:\\x".into(),
            keep: at_language::Keep::Relaunch as i32,
            ..Default::default()
        };
        let (mut argv, mut cwd, mut env, mut options) = (Vec::new(), None, Vec::new(), Vec::new());
        program_into(&program, &mut argv, &mut cwd, &mut env, &mut options);
        assert_eq!(argv, vec!["pwsh".to_string()]);
        assert_eq!(cwd.as_deref(), Some("C:\\x"));
        assert_eq!(
            options,
            vec![("remain-on-exit".to_string(), "relaunch".to_string())]
        );
    }
}
