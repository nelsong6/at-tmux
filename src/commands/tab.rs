//! tab: new, kill, unlink, select, next, previous, last, move, link, swap, rename, rotate,
//! resize, respawn, reopen, copy-name (and session copy-name), toggle-single, list; pane list
//! (cmd-new-window.c, cmd-kill-window.c, cmd-select-window.c, cmd-move-window.c,
//! cmd-swap-window.c, cmd-rename-window.c, cmd-rotate-window.c, cmd-resize-window.c,
//! cmd-respawn-window.c, cmd-reopen-window.c, cmd-copy-name.c, cmd-toggle-status-bars.c's
//! toggle-single-window, cmd-list-windows.c, cmd-list-panes.c).
//!
//! Stated differences from the C (nothing reads them; docs/PLAN.md 1.8):
//! - `tab new -S -n name` and `tab rename` take the name as given; the C expanded formats in
//!   it first (PLAN 1.6).
//! - `tab reopen` runs the typed actions the session set gives back (S10), where the C
//!   parsed command text it built.
//! - `tab find` is not ported (it opened the dropped choose-tree screen; PLAN 1.7).

use super::pane::{entry, percentage, program_into, request, source, target, target_found, At};
use super::pane_seams as seam;
use super::pane_seams::spawn_flag;
use crate::command::queue::Item;
use crate::command::{CmdResult, CommandEntry, Found, TargetKind};
use crate::core::Core;
use crate::ids::*;
use crate::options::Place;
use at_language::request::Request as R;

const NEW_WINDOW_TEMPLATE: &str = "#{session_name}:#{tab_index}.#{pane_index}";

// ------------------------------------------------------------------------- tab new -W's wait

/// new-window -W: the tab opens in the background and a client is switched to it once its
/// pane has drawn something, so the client never shows a blank pane while the program
/// starts. The command waits until then. A pane that exits or is closed first fails the
/// command and switches nothing; the waiting command's client going away drops the wait.
/// Nothing is kept once it ends, and the move waits while one is pending.
#[derive(Clone, Debug)]
pub struct NewTabDraw {
    pub item: u64,
    /// The item's own client (cmdq_get_client), whose going drops the wait.
    pub item_client: Option<ClientId>,
    pub pane: PaneId,
    /// The client switched once the pane draws (referenced while it waits).
    pub client: ClientId,
    pub session: SessionId,
}

/// Has the pane drawn anything? Its visible screen has a cell that isn't a space. A new
/// console's own setup (clearing the screen, a title, moving the cursor) leaves it blank.
fn new_tab_drawn(core: &Core, p: PaneId) -> bool {
    use crate::screen::grid::flag;
    let Some(wp) = core.pane(p) else { return false };
    let gd = &wp.base.grid;
    for y in gd.hsize..gd.hsize + gd.sy {
        let Some(gl) = gd.peek_line(y) else { continue };
        for x in 0..gl.cellused {
            let gc = gd.get_cell(x, y);
            if gc.flags & flag::PADDING != 0 {
                continue;
            }
            if gc.data.size != 1 || gc.data.data[0] != b' ' {
                return true;
            }
        }
    }
    false
}

/// new_window_switch: the client onto the session, the winlink its current tab, the
/// session's environment updated from the client's.
fn new_tab_switch(core: &mut Core, c: ClientId, s: SessionId, idx: u32) {
    seam::session_set_current(core, s, idx);
    seam::environment_update_from_client(core, s, c);
    crate::server::client::set_session(core, c, Some(s));
}

/// new_window_draw_free: the wait gone, its client unreferenced.
fn new_tab_draw_free(core: &mut Core, at: usize) -> NewTabDraw {
    let nwd = core.commands.new_tab_draws.remove(at);
    crate::server::client::unref(core, nwd.client);
    nwd
}

fn draw_index(core: &Core, p: PaneId) -> Option<usize> {
    core.commands.new_tab_draws.iter().position(|d| d.pane == p)
}

/// Whether a pane has a -W wait on it (wp->draw_wait != NULL).
pub fn new_tab_draw_waiting(core: &Core, p: PaneId) -> bool {
    draw_index(core, p).is_some()
}

fn item_error(core: &mut Core, id: u64, text: &str) {
    let text = text.to_string();
    crate::command::queue::Queue::with_item(core, id, |item| item.error(&text));
}

/// new_window_draw_check: after a pane's output is parsed, the client switches if it has
/// drawn.
pub fn new_tab_draw_check(core: &mut Core, p: PaneId) {
    let Some(at) = draw_index(core, p) else {
        return;
    };
    if !new_tab_drawn(core, p) {
        return;
    }
    let nwd = core.commands.new_tab_draws[at].clone();
    let t = core.pane(p).map(|wp| wp.tab);
    let wl = match (core.session(nwd.session), t) {
        (Some(_), Some(t)) => seam::winlink_find_by_tab(core, nwd.session, t),
        _ => None,
    };
    let dead = core
        .client(nwd.client)
        .is_none_or(|c| c.flags & crate::server::client::flags::CLIENT_DEAD != 0);
    match wl {
        None => {
            let t = t.map_or(0, |t| t.0);
            item_error(core, nwd.item, &format!("window @{t} left its session"));
        }
        Some(_) if dead => {
            let name = core
                .client(nwd.client)
                .map(|c| c.name.clone())
                .unwrap_or_default();
            item_error(core, nwd.item, &format!("client {name} has gone"));
        }
        Some(idx) => new_tab_switch(core, nwd.client, nwd.session, idx),
    }
    crate::objects::log_debug(&format!("new_window_draw_check: %{} drew", p.0));
    new_tab_draw_free(core, at);
    crate::command::queue::Queue::continue_item(core, nwd.item);
}

/// new_window_draw_end: the pane is going before it drew; the command fails.
pub fn new_tab_draw_end(core: &mut Core, p: PaneId, why: &str) {
    let Some(at) = draw_index(core, p) else {
        return;
    };
    let nwd = new_tab_draw_free(core, at);
    crate::objects::log_debug(&format!("new_window_draw_end: %{} {why}", p.0));
    item_error(core, nwd.item, &format!("pane %{} {why}", p.0));
    crate::command::queue::Queue::continue_item(core, nwd.item);
}

/// new_window_draw_client_lost: a client has gone; a wait it was running is given up, and
/// one that would switch it fails.
pub fn new_tab_draw_client_lost(core: &mut Core, c: ClientId) {
    let mut at = 0;
    while at < core.commands.new_tab_draws.len() {
        let nwd = core.commands.new_tab_draws[at].clone();
        if nwd.item_client == Some(c) {
            crate::objects::log_debug(&format!(
                "new_window_draw_client_lost: %{} given up",
                nwd.pane.0
            ));
            new_tab_draw_free(core, at);
            crate::command::queue::Queue::continue_item(core, nwd.item);
        } else if nwd.client == c {
            let name = core.client(c).map(|c| c.name.clone()).unwrap_or_default();
            item_error(core, nwd.item, &format!("client {name} has gone"));
            new_tab_draw_free(core, at);
            crate::command::queue::Queue::continue_item(core, nwd.item);
        } else {
            at += 1;
        }
    }
}

/// cmd_new_window_wait: the client waits for the pane to draw, then switches to it.
fn new_tab_wait(core: &mut Core, item: &Item, p: PaneId, wc: ClientId, s: SessionId) {
    if let Some(client) = core.clients.get_mut(&wc) {
        client.references += 1;
    }
    core.commands.new_tab_draws.push(NewTabDraw {
        item: item.id,
        item_client: item.client,
        pane: p,
        client: wc,
        session: s,
    });
}

// ------------------------------------------------------------------------- tab new

/// new-window's arguments.
#[derive(Default)]
struct NewTab {
    after: bool,
    before: bool,
    name: Option<String>,
    detached: bool,
    kill: bool,
    select_existing: bool,
    app: Option<String>,
    /// -o name=value, in order.
    options: Vec<(String, String)>,
    shell_fallback: bool,
    wait_client: Option<at_language::Target>,
    argv: Vec<String>,
    cwd: Option<String>,
    environment: Vec<(String, String)>,
    print: bool,
    format: Option<String>,
}

impl NewTab {
    fn from(r: &at_language::TabNew) -> NewTab {
        let mut options: Vec<(String, String)> = r
            .options
            .iter()
            .map(|(k, v)| (k.clone(), v.clone()))
            .collect();
        options.sort();
        let mut a = NewTab {
            after: r.after,
            before: r.before,
            name: r.name.clone(),
            detached: r.detached,
            kill: r.kill_existing,
            select_existing: r.select_existing,
            app: r.app.clone(),
            shell_fallback: r.keep_shell_on_failure,
            wait_client: r.background_for.clone(),
            print: r.print,
            format: r.print_format.clone(),
            ..Default::default()
        };
        if let Some(program) = &r.program {
            program_into(
                program,
                &mut a.argv,
                &mut a.cwd,
                &mut a.environment,
                &mut a.options,
            );
        }
        a.options.extend(options);
        a
    }
}

/// cmd_new_window_options: each -o checked as a tab option (or a user option), and set on
/// `t` when given; the first that isn't, with why.
fn tab_options(
    core: &mut Core,
    options: &[(String, String)],
    t: Option<TabId>,
) -> Result<(), String> {
    for (name, value) in options {
        if name.starts_with('@') {
            if let Some(t) = t {
                crate::options::set_string(core, Place::Tab(t), name, false, value);
            }
            continue;
        }
        let entry = crate::options::table_find(core, name)
            .filter(|e| e.scope.has(crate::options::Scope::TAB))
            .ok_or_else(|| format!("not a window option: {name}"))?;
        match t {
            Some(t) => crate::options::from_string(
                core,
                Place::Tab(t),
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

/// cmd_new_window_clear_panes: an -o option given to a tab -M found reaches its panes; a
/// pane's own value would win over it, so it goes.
fn clear_pane_options(core: &mut Core, options: &[(String, String)], t: TabId) {
    let panes = core.tab(t).map(|w| w.panes.clone()).unwrap_or_default();
    for (name, _) in options {
        for &p in &panes {
            let has = core
                .pane(p)
                .is_some_and(|wp| wp.options.get_only(name).is_some());
            if has {
                let _ = crate::options::remove_or_default(core, Place::Pane(p), name, None);
            }
        }
    }
}

/// cmd_new_window_program_name: a program's name, the last part of its path, less .exe on
/// Windows.
pub(crate) fn program_name(path: &str) -> String {
    let mut path = path.rsplit('/').next().unwrap_or(path);
    if cfg!(windows) {
        path = path.rsplit('\\').next().unwrap_or(path);
        if path.len() > 4 && path[path.len() - 4..].eq_ignore_ascii_case(".exe") {
            return path[..path.len() - 4].to_string();
        }
    }
    path.to_string()
}

/// cmd_new_window_marked: does the tab carry any app's mark, an @<name>-window option?
fn tab_marked(core: &Core, t: TabId) -> bool {
    core.tab(t).is_some_and(|w| {
        w.options
            .iter()
            .any(|o| o.name.starts_with('@') && o.name.len() > 7 && o.name.ends_with("-window"))
    })
}

/// cmd_new_window_runs: is the tab an app's window with no mark: one pane, started as this
/// same command (the program by its name wherever it was found, then the same arguments)?
fn tab_runs(core: &Core, t: TabId, argv: &[String]) -> bool {
    let Some(w) = core.tab(t) else { return false };
    let Some(wp) = w.panes.first().and_then(|p| core.pane(*p)) else {
        return false;
    };
    if w.panes.len() != 1 || wp.words.len() != argv.len() || argv.is_empty() || tab_marked(core, t)
    {
        return false;
    }
    if wp.words[1..] != argv[1..] {
        return false;
    }
    let (a, b) = (program_name(&wp.words[0]), program_name(&argv[0]));
    if cfg!(windows) {
        a.eq_ignore_ascii_case(&b)
    } else {
        a == b
    }
}

/// cmd_new_window_find_app: the app's window, in any session: the one marked first, else an
/// unmarked tab of one pane started as its command. Its session and winlink index.
fn find_app(core: &Core, mark: &str, argv: &[String]) -> Option<(SessionId, u32)> {
    let mut by_program = None;
    for (sid, s) in &core.sessions {
        for (idx, wl) in &s.tabs {
            let marked = core.tab(wl.tab).is_some_and(|w| {
                w.options.get_only(mark).is_some()
                    && seam::format_true(crate::options::get_string(core, Place::Tab(wl.tab), mark))
            });
            if marked {
                return Some((*sid, *idx));
            }
            if by_program.is_none() && tab_runs(core, wl.tab, argv) {
                by_program = Some((*sid, *idx));
            }
        }
    }
    by_program
}

/// What -W, -d and the clients are for a new tab.
struct Show {
    wc: Option<ClientId>,
    c: Option<ClientId>,
    tc: Option<ClientId>,
}

/// cmd_new_window_app: the app's tab found in `app_s` comes into `s`, gets its mark and the
/// -o options, has its dead panes' programs started again, and shows as a new tab would.
#[allow(clippy::too_many_arguments)]
fn new_tab_app(
    core: &mut Core,
    item: &mut Item,
    a: &NewTab,
    (app_s, mut wl): (SessionId, u32),
    s: SessionId,
    idx: i32,
    mark: &str,
    show: &Show,
) -> CmdResult {
    let Some(w) = core
        .session(app_s)
        .and_then(|ss| ss.winlink(wl))
        .map(|wl| wl.tab)
    else {
        return CmdResult::Error;
    };
    if app_s != s {
        seam::tab_add_ref(core, w, "new_tab_app");
        if let Err(cause) = seam::link_tab(core, app_s, wl, s, idx, false, false) {
            seam::tab_remove_ref(core, w, "new_tab_app");
            item.error(&cause);
            return CmdResult::Error;
        }
        seam::unlink_tab(core, app_s, wl);
        let Some(found) = seam::winlink_find_by_tab(core, s, w) else {
            seam::tab_remove_ref(core, w, "new_tab_app");
            return CmdResult::Error;
        };
        wl = found;
        seam::tab_remove_ref(core, w, "new_tab_app");
        if core.sessions.contains_key(&app_s)
            && crate::options::get_number(core, Place::Session(app_s), "renumber-tabs") != 0
        {
            seam::session_renumber_windows(core, app_s);
        }
        seam::recalculate_sizes(core);
    }

    // Checked before the tab was looked for, so this can't fail.
    let _ = tab_options(core, &a.options, Some(w));
    clear_pane_options(core, &a.options, w);
    crate::options::set_string(core, Place::Tab(w), mark, false, "1");

    let mut failed = false;
    let mut relaunched = None;
    let panes = core.tab(w).map(|t| t.panes.clone()).unwrap_or_default();
    for p in panes {
        if core.pane(p).is_some_and(|wp| wp.has_terminal()) {
            continue;
        }
        match seam::spawn_relaunch(core, item, s, wl, p) {
            Err(cause) => {
                item.error(&format!("relaunch failed: {cause}"));
                failed = true;
            }
            Ok(()) => {
                if core.tab(w).and_then(|t| t.active) == Some(p) {
                    relaunched = Some(p);
                }
            }
        }
    }

    let active = core.tab(w).and_then(|t| t.active);
    if active.is_some_and(|p| seam::answer_new_tab(core, item, wl, w, p)) {
        // A tool's answer is the tab.
    } else if a.print {
        print_new_tab(core, item, a, show.tc, s, w, active);
    }
    if let Some(wc) = show.wc {
        if let Some(p) = relaunched.filter(|p| !new_tab_draw_waiting(core, *p)) {
            new_tab_wait(core, item, p, wc, s);
            return CmdResult::Wait;
        }
        new_tab_switch(core, wc, s, wl);
    } else if !a.detached {
        if seam::session_set_current(core, s, wl) == 0 {
            seam::redraw_session(core, s);
        }
        set_latest(core, w, show.c);
        seam::recalculate_sizes(core);
    } else {
        seam::status_session_group(core, s);
    }
    if failed {
        CmdResult::Error
    } else {
        CmdResult::Normal
    }
}

/// A client with a session is the tab's latest (w->latest = c).
fn set_latest(core: &mut Core, w: TabId, c: Option<ClientId>) {
    let Some(c) = c.filter(|c| core.client(*c).is_some_and(|c| c.session.is_some())) else {
        return;
    };
    if let Some(tab) = core.tabs.get_mut(&w) {
        tab.latest = Some(c);
    }
}

fn print_new_tab(
    core: &mut Core,
    item: &mut Item,
    a: &NewTab,
    tc: Option<ClientId>,
    s: SessionId,
    w: TabId,
    p: Option<PaneId>,
) {
    let template = a.format.as_deref().unwrap_or(NEW_WINDOW_TEMPLATE);
    let ctx = crate::format::Context {
        client: tc,
        session: Some(s),
        tab: Some(w),
        pane: p,
    };
    let text = seam::format_single(core, template, &ctx);
    item.print(&text);
}

/// answer_new_window with no pane: the tab's active one.
fn answer_tab(core: &Core, item: &mut Item, idx: u32, w: TabId) -> bool {
    match core.tab(w).and_then(|t| t.active) {
        Some(p) => seam::answer_new_tab(core, item, idx, w, p),
        None => false,
    }
}

fn exec_new(core: &mut Core, item: &mut Item) -> CmdResult {
    let r = request!(item, TabNew);
    let a = NewTab::from(&r);
    let c = item.client;
    let Some(target) = target_found(core, item, r.target.as_ref(), TargetKind::TabIndex) else {
        return CmdResult::Error;
    };
    let Some(s) = target.session else {
        return CmdResult::Error;
    };
    let tc = seam::target_client(core, item);
    let target_wl = target.tab.and(target.tab_index);
    let mut idx: i32 = target.idx.map_or(-1, |i| i as i32);

    let mut wc = None;
    if let Some(spec) = &a.wait_client {
        let Some(found) = seam::find_client(core, item, Some(spec), false) else {
            return CmdResult::Error;
        };
        if core.client(found).is_none_or(|cl| cl.session.is_none()) {
            let name = core
                .client(found)
                .map(|cl| cl.name.clone())
                .unwrap_or_default();
            item.error(&format!("client {name} is not attached"));
            return CmdResult::Error;
        }
        wc = Some(found);
    }
    let detached = a.detached || wc.is_some();
    let show = Show { wc, c, tc };

    if !a.options.is_empty() {
        if let Err(cause) = tab_options(core, &a.options, None) {
            item.error(&cause);
            return CmdResult::Error;
        }
    }

    // -M name: an app with one place. Its tab, found in any session, moves into the target
    // session, gets the -o options, has a dead pane's program started again and is
    // selected; only with none is a tab made, marked @<name>-window and named for the app.
    let mut mark = None;
    if let Some(app) = &a.app {
        if app.is_empty() || app.contains(['=', ':', '.', ' ', '\t']) {
            item.error(&format!("bad app name: {app}"));
            return CmdResult::Error;
        }
        let m = format!("@{app}-window");
        if let Some((app_s, wl)) = find_app(core, &m, &a.argv) {
            // Moved in, it takes its place as a new tab would.
            if app_s != s && (a.after || a.before) {
                if let Some(twl) = target_wl {
                    idx = seam::winlink_shuffle_up(core, s, twl, a.before);
                }
                if idx == -1 {
                    idx = target.idx.map_or(-1, |i| i as i32);
                }
            }
            return new_tab_app(core, item, &a, (app_s, wl), s, idx, &m, &show);
        }
        mark = Some(m);
    }

    // With -S and -n but no -t index, a single tab with this name is selected.
    if a.select_existing && target.idx.is_none() {
        if let Some(name) = &a.name {
            let mut new_wl = None;
            let session = core.session(s).expect("target session");
            for (i, wl) in &session.tabs {
                if core.tab(wl.tab).is_none_or(|w| w.name != *name) {
                    continue;
                }
                if new_wl.is_none() {
                    new_wl = Some((*i, wl.tab));
                    continue;
                }
                item.error(&format!("multiple windows named {name}"));
                return CmdResult::Error;
            }
            if let Some((i, w)) = new_wl {
                answer_tab(core, item, i, w);
                if let Some(wc) = wc {
                    new_tab_switch(core, wc, s, i);
                    return CmdResult::Normal;
                }
                if a.detached {
                    return CmdResult::Normal;
                }
                if seam::session_set_current(core, s, i) == 0 {
                    seam::redraw_session(core, s);
                }
                if let Some(cur) = core.session(s).and_then(|ss| ss.current_tab()) {
                    set_latest(core, cur, c);
                }
                seam::recalculate_sizes(core);
                return CmdResult::Normal;
            }
        }
    }

    if a.after || a.before {
        // winlink_shuffle_up of the target's winlink; none is -1.
        idx = target_wl.map_or(-1, |from| seam::winlink_shuffle_up(core, s, from, a.before));
        if idx == -1 {
            idx = target.idx.map_or(-1, |i| i as i32);
        }
    }

    let mut sc = seam::Spawn {
        client: item.client,
        target_client: tc,
        session: Some(s),
        name: a.name.clone().or_else(|| a.app.clone()),
        argv: a.argv.clone(),
        idx,
        cwd: a.cwd.clone(),
        ..Default::default()
    };
    for (name, value) in &a.environment {
        sc.environment.set(name, 0, value);
    }
    if detached {
        sc.flags |= spawn_flag::DETACHED;
    }
    if a.kill {
        sc.flags |= spawn_flag::KILL;
    }
    if a.shell_fallback {
        sc.flags |= spawn_flag::SHELLFALLBACK;
    }
    let new_wl = match seam::spawn_window(core, item, &sc) {
        Ok(wl) => wl,
        Err(cause) => {
            item.error(&format!("create window failed: {cause}"));
            return CmdResult::Error;
        }
    };
    let Some(w) = core
        .session(s)
        .and_then(|ss| ss.winlink(new_wl))
        .map(|wl| wl.tab)
    else {
        return CmdResult::Error;
    };

    // Checked above, so this can't fail.
    let _ = tab_options(core, &a.options, Some(w));
    if let Some(mark) = &mark {
        crate::options::set_string(core, Place::Tab(w), mark, false, "1");
    }

    if !detached || core.session(s).and_then(|ss| ss.current) == Some(new_wl) {
        item.current = seam::found_from_winlink(core, s, new_wl);
        seam::redraw_session_group(core, s);
    } else {
        seam::status_session_group(core, s);
    }

    let active = core.tab(w).and_then(|t| t.active);
    if answer_tab(core, item, new_wl, w) {
        // A tool's answer is the tab.
    } else if a.print {
        print_new_tab(core, item, &a, tc, s, w, active);
    }

    let fs = seam::found_from_winlink(core, s, new_wl);
    seam::insert_hook(core, item, Some(s), &fs, "after-tab-new");

    if let (Some(wc), Some(p)) = (wc, active) {
        new_tab_wait(core, item, p, wc, s);
        return CmdResult::Wait;
    }
    CmdResult::Normal
}

// ------------------------------------------------------------------------- tab kill, unlink

fn exec_kill(core: &mut Core, item: &mut Item) -> CmdResult {
    let r = request!(item, Kill);
    let Some(at) = target(core, item, r.target.as_ref(), TargetKind::Tab) else {
        return CmdResult::Error;
    };
    let (s, w) = (at.s, at.t);

    if r.all_others {
        let only = core.session(s).is_some_and(|ss| ss.tabs.len() == 1);
        if only {
            return CmdResult::Normal;
        }
        // Kill all tabs except the current one.
        loop {
            let other = core
                .session(s)
                .and_then(|ss| ss.tabs.values().find(|wl| wl.tab != w).map(|wl| wl.tab));
            match other {
                Some(other) => seam::kill_tab(core, other, false),
                None => break,
            }
        }
        // If the current tab appears in the session more than once, kill it as well.
        let found = core
            .session(s)
            .map_or(0, |ss| ss.tabs.values().filter(|wl| wl.tab == w).count());
        if found > 1 {
            seam::kill_tab(core, w, false);
        }
        seam::renumber_all(core);
        return CmdResult::Normal;
    }
    seam::kill_tab(core, w, true);
    CmdResult::Normal
}

fn exec_unlink(core: &mut Core, item: &mut Item) -> CmdResult {
    let r = request!(item, TabUnlink);
    let Some(at) = target(core, item, r.target.as_ref(), TargetKind::Tab) else {
        return CmdResult::Error;
    };
    if !r.kill_if_last && !seam::session_is_linked(core, at.s, at.t) {
        item.error("window only linked to one session");
        return CmdResult::Error;
    }
    seam::unlink_tab(core, at.s, at.idx);
    seam::recalculate_sizes(core);
    CmdResult::Normal
}

// ------------------------------------------------------------------------- tab select, next, previous, last

fn exec_select(core: &mut Core, item: &mut Item) -> CmdResult {
    // (next, previous, last, -a, -T, its target and kind)
    let (next, previous, last, activity, toggle, spec, kind) = match item.request() {
        Some(R::TabSelect(r)) => (
            r.next,
            r.previous,
            r.last,
            false,
            r.toggle,
            r.target.clone(),
            TargetKind::Tab,
        ),
        Some(R::TabNext(r)) => (
            true,
            false,
            false,
            r.with_alert,
            false,
            r.target.clone(),
            TargetKind::Session,
        ),
        Some(R::TabPrevious(r)) => (
            false,
            true,
            false,
            r.with_alert,
            false,
            r.target.clone(),
            TargetKind::Session,
        ),
        Some(R::TabLast(r)) => (
            false,
            false,
            true,
            false,
            false,
            r.target.clone(),
            TargetKind::Session,
        ),
        _ => {
            item.error("not a TabSelect request");
            return CmdResult::Error;
        }
    };
    let c = item.client;
    let Some(found) = target_found(core, item, spec.as_ref(), kind) else {
        return CmdResult::Error;
    };
    let Some(s) = found.session else {
        return CmdResult::Error;
    };

    if next || previous || last {
        if next {
            if seam::session_next(core, s, activity) != 0 {
                item.error("no next window");
                return CmdResult::Error;
            }
        } else if previous {
            if seam::session_previous(core, s, activity) != 0 {
                item.error("no previous window");
                return CmdResult::Error;
            }
        } else if seam::session_last(core, s) != 0 {
            item.error("no last window");
            return CmdResult::Error;
        }
        item.current = seam::found_from_session(core, s);
        seam::redraw_session(core, s);
        let current = item.current;
        seam::insert_hook(core, item, Some(s), &current, "after-tab-select");
    } else {
        let Some(idx) = found.tab_index else {
            return CmdResult::Error;
        };
        // With -T on the current tab, go to the last one.
        if toggle && core.session(s).and_then(|ss| ss.current) == Some(idx) {
            if seam::session_last(core, s) != 0 {
                item.error("no last window");
                return CmdResult::Error;
            }
            if item.current.session == Some(s) {
                item.current = seam::found_from_session(core, s);
            }
            seam::redraw_session(core, s);
        } else if seam::session_select(core, s, idx) == 0 {
            item.current = seam::found_from_session(core, s);
            seam::redraw_session(core, s);
        }
        let current = item.current;
        seam::insert_hook(core, item, Some(s), &current, "after-tab-select");
    }
    if let Some(cur) = core.session(s).and_then(|ss| ss.current_tab()) {
        set_latest(core, cur, c);
    }
    seam::recalculate_sizes(core);
    CmdResult::Normal
}

// ------------------------------------------------------------------------- tab move, link

fn exec_move(core: &mut Core, item: &mut Item) -> CmdResult {
    // (move rather than link, -a, -b, -d, -k, -r, -s, -t)
    let (moving, after, before, detached, kill, renumber, src_spec, spec) = match item.request() {
        Some(R::TabMove(r)) => (
            true,
            r.after,
            r.before,
            r.detached,
            r.kill_existing,
            r.renumber,
            r.source.clone(),
            r.target.clone(),
        ),
        Some(R::TabLink(r)) => (
            false,
            r.after,
            r.before,
            r.detached,
            r.kill_existing,
            false,
            r.source.clone(),
            r.target.clone(),
        ),
        _ => {
            item.error("not a TabMove request");
            return CmdResult::Error;
        }
    };

    if renumber {
        let flags = crate::command::find::QUIET;
        let Some(found) = seam::resolve(core, item, spec.as_ref(), TargetKind::Session, flags)
        else {
            return CmdResult::Error;
        };
        let Some(s) = found.session else {
            return CmdResult::Error;
        };
        seam::session_renumber_windows(core, s);
        seam::recalculate_sizes(core);
        seam::status_session(core, s);
        return CmdResult::Normal;
    }

    let Some(src) = source(core, item, src_spec.as_ref(), TargetKind::Tab, false) else {
        return CmdResult::Error;
    };
    let Some(target) = seam::resolve(core, item, spec.as_ref(), TargetKind::TabIndex, 0) else {
        return CmdResult::Error;
    };
    let Some(dst) = target.session else {
        return CmdResult::Error;
    };
    let mut idx: i32 = target.idx.map_or(-1, |i| i as i32);
    if after || before {
        let from = target
            .tab
            .and(target.tab_index)
            .or_else(|| core.session(dst).and_then(|s| s.current));
        idx = from.map_or(-1, |from| seam::winlink_shuffle_up(core, dst, from, before));
        if idx == -1 {
            return CmdResult::Error;
        }
    }

    if let Err(cause) = seam::link_tab(core, src.s, src.idx, dst, idx, kill, !detached) {
        item.error(&cause);
        return CmdResult::Error;
    }
    if moving {
        seam::unlink_tab(core, src.s, src.idx);
    }

    // Renumber the source session only: the destination already has the index it was
    // given, automatically or by -s.
    if src_spec.is_none()
        && core.sessions.contains_key(&src.s)
        && crate::options::get_number(core, Place::Session(src.s), "renumber-tabs") != 0
    {
        seam::session_renumber_windows(core, src.s);
    }
    seam::recalculate_sizes(core);
    CmdResult::Normal
}

// ------------------------------------------------------------------------- tab swap

fn exec_swap(core: &mut Core, item: &mut Item) -> CmdResult {
    let r = request!(item, TabSwap);
    let Some(src) = source(core, item, r.source.as_ref(), TargetKind::Tab, true) else {
        return CmdResult::Error;
    };
    let Some(dst) = target(core, item, r.target.as_ref(), TargetKind::Tab) else {
        return CmdResult::Error;
    };

    let sg_src = seam::session_group_contains(core, src.s);
    let sg_dst = seam::session_group_contains(core, dst.s);
    if src.s != dst.s && sg_src.is_some() && sg_src == sg_dst {
        item.error("can't move window, sessions are grouped");
        return CmdResult::Error;
    }
    if dst.t == src.t {
        return CmdResult::Normal;
    }
    swap_winlinks(core, (src.s, src.idx, src.t), (dst.s, dst.idx, dst.t));

    if r.detached {
        seam::session_select(core, dst.s, dst.idx);
        if src.s != dst.s {
            seam::session_select(core, src.s, src.idx);
        }
    }
    seam::session_group_synchronize_from(core, src.s);
    seam::redraw_session_group(core, src.s);
    if src.s != dst.s {
        seam::session_group_synchronize_from(core, dst.s);
        seam::redraw_session_group(core, dst.s);
    }
    seam::recalculate_sizes(core);
    CmdResult::Normal
}

/// The two winlinks trade tabs: each tab's list of winlinks loses the old one and gains the
/// other at its end, and the mark follows its pane to the winlink now showing its tab.
fn swap_winlinks(
    core: &mut Core,
    (ss, sidx, w_src): (SessionId, u32, TabId),
    (ds, didx, w_dst): (SessionId, u32, TabId),
) {
    if let Some(wl) = core.sessions.get_mut(&ds).and_then(|s| s.winlink_mut(didx)) {
        wl.tab = w_src;
    }
    if let Some(wl) = core.sessions.get_mut(&ss).and_then(|s| s.winlink_mut(sidx)) {
        wl.tab = w_dst;
    }
    if let Some(w) = core.tabs.get_mut(&w_dst) {
        w.winlinks.retain(|&x| x != (ds, didx));
    }
    if let Some(w) = core.tabs.get_mut(&w_src) {
        w.winlinks.retain(|&x| x != (ss, sidx));
        w.winlinks.push((ds, didx));
    }
    if let Some(w) = core.tabs.get_mut(&w_dst) {
        w.winlinks.push((ss, sidx));
    }
    if let Some(m) = core.server.marked.as_mut() {
        if m.session == ss && m.index == sidx {
            m.session = ds;
            m.index = didx;
        }
    }
}

// ------------------------------------------------------------------------- tab rename

fn exec_rename(core: &mut Core, item: &mut Item) -> CmdResult {
    let r = request!(item, TabRename);
    let Some(at) = target(core, item, r.target.as_ref(), TargetKind::Tab) else {
        return CmdResult::Error;
    };
    seam::tab_set_name(core, at.t, &r.name);
    crate::options::set_number(core, Place::Tab(at.t), "automatic-rename", 0);
    seam::redraw_tab_borders(core, at.t);
    seam::status_tab(core, at.t);
    CmdResult::Normal
}

// ------------------------------------------------------------------------- tab rotate

/// The pane order, cells, offsets and sizes rotated one place: down moves the last pane
/// first, up the first last, each pane taking the next one's cell and place.
fn rotate(core: &mut Core, w: TabId, down: bool) {
    let mut panes = core.tabs[&w].panes.clone();
    if panes.is_empty() {
        return;
    }
    if down {
        let last = panes.pop().unwrap();
        panes.insert(0, last);
    } else {
        let first = panes.remove(0);
        panes.push(first);
    }
    core.tabs.get_mut(&w).unwrap().panes = panes.clone();

    // The moved pane's own place, taken by the last one walked.
    let moved = if down {
        panes[0]
    } else {
        panes[panes.len() - 1]
    };
    let place = |core: &Core, p: PaneId| {
        let wp = &core.panes[&p];
        (wp.layout_cell, wp.xoff, wp.yoff, wp.sx, wp.sy)
    };
    let saved = place(core, moved);
    let order: Vec<usize> = if down {
        (0..panes.len()).collect()
    } else {
        (0..panes.len()).rev().collect()
    };
    let mut last = moved;
    for (n, &i) in order.iter().enumerate() {
        let Some(&j) = order.get(n + 1) else {
            last = panes[i];
            break;
        };
        let (wp, wp2) = (panes[i], panes[j]);
        let (lc, xoff, yoff, sx, sy) = place(core, wp2);
        set_place(core, w, wp, lc, xoff, yoff);
        seam::pane_resize(core, wp, sx, sy);
    }
    let (lc, xoff, yoff, sx, sy) = saved;
    set_place(core, w, last, lc, xoff, yoff);
    seam::pane_resize(core, last, sx, sy);
}

fn set_place(
    core: &mut Core,
    w: TabId,
    p: PaneId,
    lc: Option<crate::objects::layout::CellId>,
    xoff: u32,
    yoff: u32,
) {
    if let Some(lc) = lc {
        core.tabs.get_mut(&w).unwrap().layout.get_mut(lc).pane = Some(p);
    }
    let wp = core.panes.get_mut(&p).unwrap();
    wp.layout_cell = lc;
    wp.xoff = xoff;
    wp.yoff = yoff;
}

fn exec_rotate(core: &mut Core, item: &mut Item) -> CmdResult {
    let r = request!(item, TabRotate);
    let Some(at) = target(core, item, r.target.as_ref(), TargetKind::Tab) else {
        return CmdResult::Error;
    };
    let w = at.t;
    seam::push_zoom(core, w, false, r.keep_zoom);
    rotate(core, w, r.down);
    // The new active pane: the one before the active (down) or after it (up), wrapping.
    let (panes, active) = (core.tabs[&w].panes.clone(), core.tabs[&w].active);
    let at_active = active
        .and_then(|a| panes.iter().position(|&x| x == a))
        .unwrap_or(0);
    let wp = if r.down {
        if at_active > 0 {
            panes[at_active - 1]
        } else {
            panes[panes.len() - 1]
        }
    } else {
        panes.get(at_active + 1).copied().unwrap_or(panes[0])
    };
    seam::set_active_pane(core, w, wp, true);
    item.current = seam::found_from_winlink_pane(core, at.s, at.idx, wp);
    seam::pop_zoom(core, w);
    seam::redraw_tab(core, w);
    CmdResult::Normal
}

// ------------------------------------------------------------------------- tab resize

fn exec_resize(core: &mut Core, item: &mut Item) -> CmdResult {
    use crate::objects::tab::{
        SIZE_LARGEST, SIZE_MANUAL, SIZE_SMALLEST, WINDOW_MAXIMUM, WINDOW_MINIMUM,
    };
    let r = request!(item, TabResize);
    let Some(at) = target(core, item, r.target.as_ref(), TargetKind::Tab) else {
        return CmdResult::Error;
    };
    let (s, w) = (at.s, at.t);

    let adjust: u32 = match &r.adjustment {
        None => 1,
        Some(text) => match crate::options::strtonum(text, 1, i32::MAX as i64) {
            Ok(n) => n as u32,
            Err(e) => {
                item.error(&format!("adjustment {e}"));
                return CmdResult::Error;
            }
        },
    };
    let (mut sx, mut sy) = (core.tabs[&w].sx, core.tabs[&w].sy);
    if let Some(text) = &r.width {
        match crate::options::strtonum(text, WINDOW_MINIMUM as i64, WINDOW_MAXIMUM as i64) {
            Ok(n) => sx = n as u32,
            Err(e) => {
                item.error(&format!("width {e}"));
                return CmdResult::Error;
            }
        }
    }
    if let Some(text) = &r.height {
        match crate::options::strtonum(text, WINDOW_MINIMUM as i64, WINDOW_MAXIMUM as i64) {
            Ok(n) => sy = n as u32,
            Err(e) => {
                item.error(&format!("height {e}"));
                return CmdResult::Error;
            }
        }
    }
    if r.left {
        if sx >= adjust {
            sx -= adjust;
        }
    } else if r.right {
        sx += adjust;
    } else if r.up {
        if sy >= adjust {
            sy -= adjust;
        }
    } else if r.down {
        sy += adjust;
    }
    if r.largest {
        (sx, sy) = seam::default_tab_size(core, None, s, w, SIZE_LARGEST, (sx, sy));
    } else if r.smallest {
        (sx, sy) = seam::default_tab_size(core, None, s, w, SIZE_SMALLEST, (sx, sy));
    }
    crate::options::set_number(core, Place::Tab(w), "tab-size", SIZE_MANUAL);
    if let Some(tab) = core.tabs.get_mut(&w) {
        tab.manual_sx = sx;
        tab.manual_sy = sy;
    }
    seam::recalculate_size(core, w, true);
    CmdResult::Normal
}

// ------------------------------------------------------------------------- tab respawn

fn exec_respawn(core: &mut Core, item: &mut Item) -> CmdResult {
    let r = request!(item, TabRespawn);
    let Some(at) = target(core, item, r.target.as_ref(), TargetKind::Tab) else {
        return CmdResult::Error;
    };
    let mut sc = seam::Spawn {
        client: item.client,
        target_client: seam::target_client(core, item),
        session: Some(at.s),
        winlink: Some(at.idx),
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
    if let Err(cause) = seam::spawn_window(core, item, &sc) {
        item.error(&format!("respawn window failed: {cause}"));
        return CmdResult::Error;
    }
    seam::redraw_tab(core, at.t);
    CmdResult::Normal
}

// ------------------------------------------------------------------------- tab reopen

fn exec_reopen(core: &mut Core, item: &mut Item) -> CmdResult {
    let r = request!(item, TabReopen);
    let tc = seam::target_client(core, item);
    let show = !r.detached
        && tc
            .and_then(|c| core.client(c))
            .is_some_and(|c| c.session.is_some());
    match seam::session_set_reopen(core, show) {
        Ok(actions) => {
            seam::insert_after(core, item, actions);
            CmdResult::Normal
        }
        Err(cause) => {
            item.error(&cause);
            CmdResult::Error
        }
    }
}

// ------------------------------------------------------------------------- tab and session copy-name

fn exec_copy_name(core: &mut Core, item: &mut Item) -> CmdResult {
    let (spec, client, tab) = match item.request() {
        Some(R::TabCopyName(r)) => (r.target.clone(), r.client.clone(), true),
        Some(R::SessionCopyName(r)) => (r.target.clone(), r.client.clone(), false),
        _ => {
            item.error("not a TabCopyName request");
            return CmdResult::Error;
        }
    };
    let kind = if tab {
        TargetKind::Tab
    } else {
        TargetKind::Session
    };
    let Some(found) = target_found(core, item, spec.as_ref(), kind) else {
        return CmdResult::Error;
    };
    // -c names the client (CMD_CLIENT_CFLAG).
    let Some(tc) = seam::find_client(core, item, client.as_ref(), false) else {
        return CmdResult::Error;
    };
    item.target_client = Some(tc);

    let name = if tab {
        found.tab.and_then(|t| core.tab(t)).map(|w| w.name.clone())
    } else {
        found
            .session
            .and_then(|s| core.session(s))
            .map(|s| s.name.clone())
    }
    .unwrap_or_default();
    if name.is_empty() {
        item.error("no name to copy");
        return CmdResult::Error;
    }
    if !seam::client_has_clipboard(core, tc) {
        let cname = core.client(tc).map(|c| c.name.clone()).unwrap_or_default();
        item.error(&format!("{cname}'s terminal has no clipboard"));
        return CmdResult::Error;
    }
    if let Err(cause) = crate::objects::paste::set(core, name.clone().into_bytes(), None) {
        item.error(&cause);
        return CmdResult::Error;
    }
    seam::client_set_selection(core, tc, &name);
    CmdResult::Normal
}

// ------------------------------------------------------------------------- tab toggle-single

fn exec_toggle_single(core: &mut Core, item: &mut Item) -> CmdResult {
    let name = "status-single-tab";
    let on = crate::options::get_number(core, Place::GlobalSession, name) != 0;
    crate::options::set_number(core, Place::GlobalSession, name, i64::from(!on));
    crate::options::push_changes(core, name);
    CmdResult::Normal
}

// ------------------------------------------------------------------------- pane list, tab list

const LIST_PANES_TEMPLATES: [&str; 3] = [
    "#{pane_index}: [#{pane_width}x#{pane_height}] [history #{history_size}/#{history_limit}, #{history_bytes} bytes] #{pane_id}#{?pane_active, (active),}#{?pane_dead, (dead),}",
    "#{tab_index}.#{pane_index}: [#{pane_width}x#{pane_height}] [history #{history_size}/#{history_limit}, #{history_bytes} bytes] #{pane_id}#{?pane_active, (active),}#{?pane_dead, (dead),}",
    "#{session_name}:#{tab_index}.#{pane_index}: [#{pane_width}x#{pane_height}] [history #{history_size}/#{history_limit}, #{history_bytes} bytes] #{pane_id}#{?pane_active, (active),}#{?pane_dead, (dead),}",
];
const LIST_WINDOWS_TEMPLATE: &str = "#{tab_index}: #{tab_name}#{tab_raw_flags} (#{tab_panes} panes) [#{tab_width}x#{tab_height}] [layout #{tab_layout}] #{tab_id}#{?tab_active, (active),}";
const LIST_WINDOWS_WITH_SESSION_TEMPLATE: &str =
    "#{session_name}:#{tab_index}: #{tab_name}#{tab_raw_flags} (#{tab_panes} panes) [#{tab_width}x#{tab_height}] ";

/// One object a list command shows: its format context.
fn list_one(
    core: &Core,
    item: &mut Item,
    r: &at_language::List,
    ctx: &crate::format::Context,
    n: usize,
    template: &str,
    records: &mut Option<Vec<at_language::Record>>,
) {
    if let Some(filter) = &r.filter {
        if !seam::format_true(&seam::format_with_line(core, ctx, n, filter)) {
            return;
        }
    }
    match records {
        // A tool's List.
        Some(records) => records.push(seam::record(core, ctx, &r.fields)),
        None => {
            let line = seam::format_with_line(core, ctx, n, template);
            item.print(&line);
        }
    }
}

fn exec_list(core: &mut Core, item: &mut Item) -> CmdResult {
    use at_language::{ListKind, ListScope};
    let r = request!(item, List);
    let panes = r.kind == ListKind::ListPanes as i32;
    let kind = if panes {
        TargetKind::Tab
    } else {
        TargetKind::Session
    };
    let Some(found) = target_found(core, item, r.target.as_ref(), kind) else {
        return CmdResult::Error;
    };
    let c = item.client;
    let mut records = item.answer_wanted(core).then(Vec::new);
    let order = seam::SortOrder {
        name: r.order.clone(),
        reversed: r.reverse,
    };
    let all = r.scope == ListScope::All as i32;

    if panes {
        // (session, winlink, which of the three templates)
        let winlinks: Vec<(SessionId, u32, usize)> = if all {
            core.sessions
                .iter()
                .flat_map(|(s, ss)| ss.tabs.keys().map(move |i| (*s, *i, 2)))
                .collect()
        } else if r.scope == ListScope::Session as i32 {
            let s = found.session.unwrap();
            core.session(s)
                .map(|ss| ss.tabs.keys().map(|i| (s, *i, 1)).collect())
                .unwrap_or_default()
        } else {
            vec![(found.session.unwrap(), found.tab_index.unwrap(), 0)]
        };
        for (s, idx, type_) in winlinks {
            let Some(w) = core
                .session(s)
                .and_then(|ss| ss.winlink(idx))
                .map(|wl| wl.tab)
            else {
                continue;
            };
            let template = r
                .format
                .clone()
                .unwrap_or_else(|| LIST_PANES_TEMPLATES[type_].to_string());
            let l = match seam::sort_panes(core, w, &order) {
                Ok(l) => l,
                Err(cause) => {
                    item.error(&cause);
                    return CmdResult::Error;
                }
            };
            for &p in &l {
                let ctx = crate::format::Context {
                    client: c,
                    session: Some(s),
                    tab: Some(w),
                    pane: Some(p),
                };
                list_one(core, item, &r, &ctx, l.len(), &template, &mut records);
            }
        }
    } else {
        let (l, template) = if all {
            (
                seam::sort_winlinks(core, None, &order),
                LIST_WINDOWS_WITH_SESSION_TEMPLATE,
            )
        } else {
            (
                seam::sort_winlinks(core, found.session, &order),
                LIST_WINDOWS_TEMPLATE,
            )
        };
        let l = match l {
            Ok(l) => l,
            Err(cause) => {
                item.error(&cause);
                return CmdResult::Error;
            }
        };
        let template = r.format.clone().unwrap_or_else(|| template.to_string());
        for &(s, idx) in &l {
            let Some(w) = core
                .session(s)
                .and_then(|ss| ss.winlink(idx))
                .map(|wl| wl.tab)
            else {
                continue;
            };
            let ctx = crate::format::Context {
                client: c,
                session: Some(s),
                tab: Some(w),
                pane: None,
            };
            list_one(core, item, &r, &ctx, l.len(), &template, &mut records);
        }
    }
    if let Some(records) = records {
        item.answer(at_language::Answer {
            answer: Some(at_language::answer::Answer::Records(at_language::Records {
                records,
            })),
        });
    }
    CmdResult::Normal
}

// ------------------------------------------------------------------------- entries

use super::pane::cmd_flag::*;

entry!(NEW, "tab", "new", Some("new-window"), Some("neww"),
    "[-abdkPRS] [-c start-directory] [-e environment] [-F format] [-M app-name] [-n window-name] [-o option=value] [-t target-window] [-W target-client] [shell-command [argument ...]]",
    TabIndex, crate::command::queue::WAITS_RESTORE, exec_new);
entry!(
    KILL,
    "tab",
    "kill",
    Some("kill-window"),
    Some("killw"),
    "[-a] [-t target-window]",
    Tab,
    0,
    exec_kill
);
entry!(
    UNLINK,
    "tab",
    "unlink",
    Some("unlink-window"),
    Some("unlinkw"),
    "[-k] [-t target-window]",
    Tab,
    0,
    exec_unlink
);
entry!(
    SELECT,
    "tab",
    "select",
    Some("select-window"),
    Some("selectw"),
    "[-lnpT] [-t target-window]",
    Tab,
    0,
    exec_select
);
entry!(
    NEXT,
    "tab",
    "next",
    Some("next-window"),
    Some("next"),
    "[-a] [-t target-session]",
    Session,
    0,
    exec_select
);
entry!(
    PREVIOUS,
    "tab",
    "previous",
    Some("previous-window"),
    Some("prev"),
    "[-a] [-t target-session]",
    Session,
    0,
    exec_select
);
entry!(
    LAST,
    "tab",
    "last",
    Some("last-window"),
    Some("last"),
    "[-t target-session]",
    Session,
    0,
    exec_select
);
entry!(
    MOVE,
    "tab",
    "move",
    Some("move-window"),
    Some("movew"),
    "[-abdkr] [-s src-window] [-t dst-window]",
    None,
    0,
    exec_move
);
entry!(
    LINK,
    "tab",
    "link",
    Some("link-window"),
    Some("linkw"),
    "[-abdk] [-s src-window] [-t dst-window]",
    None,
    0,
    exec_move
);
entry!(
    SWAP,
    "tab",
    "swap",
    Some("swap-window"),
    Some("swapw"),
    "[-d] [-s src-window] [-t dst-window]",
    Tab,
    0,
    exec_swap
);
entry!(
    RENAME,
    "tab",
    "rename",
    Some("rename-window"),
    Some("renamew"),
    "[-t target-window] new-name",
    Tab,
    AFTERHOOK,
    exec_rename
);
entry!(
    ROTATE,
    "tab",
    "rotate",
    Some("rotate-window"),
    Some("rotatew"),
    "[-DUZ] [-t target-window]",
    Tab,
    0,
    exec_rotate
);
entry!(
    RESIZE,
    "tab",
    "resize",
    Some("resize-window"),
    Some("resizew"),
    "[-aADLRU] [-x width] [-y height] [-t target-window] [adjustment]",
    Tab,
    AFTERHOOK,
    exec_resize
);
entry!(
    RESPAWN,
    "tab",
    "respawn",
    Some("respawn-window"),
    Some("respawnw"),
    "[-k] [-c start-directory] [-e environment] [-t target-window] [shell-command [argument ...]]",
    Tab,
    0,
    exec_respawn
);
entry!(
    REOPEN,
    "tab",
    "reopen",
    Some("reopen-window"),
    None,
    "[-d]",
    None,
    crate::command::queue::WAITS_RESTORE,
    exec_reopen
);
entry!(
    COPY_NAME,
    "tab",
    "copy-name",
    Some("copy-window-name-to-clipboard"),
    None,
    "[-c target-client] [-t target-window]",
    Tab,
    AFTERHOOK | CLIENT_CFLAG,
    exec_copy_name
);
entry!(
    SESSION_COPY_NAME,
    "session",
    "copy-name",
    Some("copy-session-name-to-clipboard"),
    None,
    "[-c target-client] [-t target-session]",
    Session,
    AFTERHOOK | CLIENT_CFLAG,
    exec_copy_name
);
entry!(
    TOGGLE_SINGLE,
    "tab",
    "toggle-single",
    Some("toggle-single-window"),
    None,
    "",
    None,
    AFTERHOOK,
    exec_toggle_single
);
entry!(
    LIST,
    "tab",
    "list",
    Some("list-windows"),
    Some("lsw"),
    "[-ar] [-F format] [-f filter] [-O order][-t target-session]",
    Session,
    AFTERHOOK,
    exec_list
);
entry!(
    LIST_PANES,
    "pane",
    "list",
    Some("list-panes"),
    Some("lsp"),
    "[-asr] [-F format] [-f filter] [-O order][-t target-window]",
    Tab,
    AFTERHOOK,
    exec_list
);

/// The tab commands, session copy-name (cmd-copy-name.c is one function) and pane list.
pub static ENTRIES: &[&CommandEntry] = &[
    &NEW,
    &KILL,
    &UNLINK,
    &SELECT,
    &NEXT,
    &PREVIOUS,
    &LAST,
    &MOVE,
    &LINK,
    &SWAP,
    &RENAME,
    &ROTATE,
    &RESIZE,
    &RESPAWN,
    &REOPEN,
    &COPY_NAME,
    &SESSION_COPY_NAME,
    &TOGGLE_SINGLE,
    &LIST,
    &LIST_PANES,
];

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn program_names_drop_the_path_and_exe() {
        assert_eq!(program_name("/usr/bin/fzt"), "fzt");
        assert_eq!(program_name("fzt"), "fzt");
        if cfg!(windows) {
            assert_eq!(program_name("C:\\Program Files\\x\\Fzt.EXE"), "Fzt");
            assert_eq!(program_name(".exe"), ".exe");
        } else {
            assert_eq!(program_name("a\\b.exe"), "a\\b.exe");
        }
    }
}
