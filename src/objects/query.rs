//! What the other pieces ask about sessions, tabs and panes by number (objects.c's object
//! half; its client half is S6's). In Rust a piece reads the core's maps itself, so what is
//! kept here is what has behaviour: processes to panes, owners, a pane's text and shell
//! words, its respawn and successor, and the hand-over's questions.

use super::pane::{PANE_EXITED, PANE_REDRAW, PANE_STATUSREADY};
use super::spawn::{self, SPAWN_KILL, SPAWN_RESPAWN};
use super::{needs, opts, state, state_mut};
use crate::core::Core;
use crate::ids::*;
use crate::options::Place;

pub fn session_exists(core: &Core, id: SessionId) -> bool {
    core.sessions.contains_key(&id)
}
pub fn tab_exists(core: &Core, id: TabId) -> bool {
    core.tabs.contains_key(&id)
}
pub fn pane_exists(core: &Core, id: PaneId) -> bool {
    core.panes.contains_key(&id)
}
pub fn session_name(core: &Core, id: SessionId) -> Option<&str> {
    core.sessions.get(&id).map(|s| s.name.as_str())
}
pub fn pane_tab(core: &Core, id: PaneId) -> Option<TabId> {
    core.panes.get(&id).map(|p| p.tab)
}
pub fn tab_name(core: &Core, id: TabId) -> Option<&str> {
    core.tabs.get(&id).map(|t| t.name.as_str())
}

/// pane_input_state: bytes queued to its program and how long writing has been blocked.
pub fn pane_input_state(core: &Core, id: PaneId) -> Option<(usize, std::time::Duration)> {
    core.panes.get(&id)?.pty.as_ref().map(|p| p.backlog())
}

/// option_server_number.
pub fn option_server_number(core: &Core, name: &str) -> i64 {
    opts::server_number(core, name)
}

/// pane_of_process: the live pane whose program is the process, or one of its parents (in
/// that order, pane by pane), or whose terminal is `tty` (Unix).
pub fn pane_of_process(
    core: &Core,
    pid: u32,
    parents: &[u32],
    tty: Option<&str>,
) -> Option<PaneId> {
    for w in core.tabs.values() {
        for p in &w.panes {
            let Some(wp) = core.panes.get(p) else {
                continue;
            };
            if !wp.has_terminal() || wp.flags & PANE_EXITED != 0 {
                continue;
            }
            if let Some(wpid) = wp.pid.filter(|&x| x > 0) {
                if wpid == pid || parents.contains(&wpid) {
                    return Some(*p);
                }
            }
            if let Some(tty) = tty {
                if !tty.is_empty() && !wp.tty.is_empty() && tty == wp.tty {
                    return Some(*p);
                }
            }
        }
    }
    None
}

/// process_owner_register.
pub fn process_owner_register(core: &mut Core, f: fn(&Core, &[u32]) -> Option<u32>) {
    state_mut(core).process_owners.push(f);
}

/// process_owner: whether one of the pids is a job's or another piece's; the pane it shows
/// over plus one (0 for none).
pub fn process_owner(core: &Core, pids: &[u32]) -> Option<u32> {
    if let Some(over) = super::job::has_pid(core, pids) {
        return Some(over);
    }
    state(core)
        .process_owners
        .iter()
        .find_map(|f| f(core, pids))
}

/// pane_exit: its program's end once known — the exit code, or the signal's name.
pub fn pane_exit(core: &Core, id: PaneId) -> Option<(i32, Option<String>)> {
    let wp = core.panes.get(&id)?;
    if wp.flags & PANE_STATUSREADY == 0 {
        return None;
    }
    Some(match wp.status {
        ordos_platform::process::ExitStatus::Exited(c) => (c, None),
        ordos_platform::process::ExitStatus::Signalled(s) => (0, Some(needs::sig2name(s))),
    })
}

/// world_handing_over.
pub fn world_handing_over(core: &Core) -> bool {
    needs::handing_over(core)
}

/// pane_pid.
pub fn pane_pid(core: &Core, id: PaneId) -> Option<u32> {
    core.panes.get(&id).and_then(|p| p.pid)
}

/// pane_of_pid: the first pane (by number) whose program is the process; with `live`, only
/// one not yet exited.
pub fn pane_of_pid(core: &Core, pid: u32, live: bool) -> Option<PaneId> {
    core.panes
        .values()
        .find(|wp| wp.pid == Some(pid) && !(live && wp.flags & PANE_EXITED != 0))
        .map(|wp| wp.id)
}

/// pane_words.
pub fn pane_words(core: &Core, id: PaneId) -> Option<Vec<String>> {
    core.panes.get(&id).map(|p| p.words.clone())
}

/// pane_shell_words: the words its shell runs its one command line with.
pub fn pane_shell_words(core: &Core, id: PaneId) -> Option<Vec<String>> {
    let wp = core.panes.get(&id)?;
    if wp.words.len() != 1 {
        return None;
    }
    wp.shell.as_ref()?;
    Some(crate::world_shell::line_words(&wp.words[0]))
}

/// pane_line_register: the registry's hook (S0's `registry.pane_line`).
pub fn pane_line_register(core: &mut Core, f: fn(&Core, &str) -> Option<Vec<String>>) {
    core.registry.pane_line = Some(f);
}

/// pane_line_words: a line that is a role's with no shell syntax, as its words; none with no
/// piece registered.
pub fn pane_line_words(core: &Core, line: &str) -> Option<Vec<String>> {
    core.registry.pane_line.and_then(|f| f(core, line))
}

/// pane_read_output: read what its program wrote and the pane hasn't yet. Its output
/// reaches the pane as the loop delivers it (Source::Pane), so nothing waits to be read.
pub fn pane_read_output(core: &mut Core, id: PaneId) {
    let _ = (core, id);
}

/// pane_folder.
pub fn pane_folder(core: &Core, id: PaneId) -> Option<&str> {
    core.panes.get(&id).and_then(|p| p.cwd.as_deref())
}

/// pane_text: its screen's rows, trailing spaces off, up to its last row with anything on
/// it, the last `tail` bytes at most.
pub fn pane_text(core: &Core, id: PaneId, tail: usize) -> String {
    let Some(wp) = core.panes.get(&id) else {
        return String::new();
    };
    let g = &wp.base.grid;
    let mut out = Vec::<u8>::new();
    let mut keep = 0usize;
    for y in 0..g.sy {
        let line = needs::grid_view_string_cells(g, 0, y, g.sx);
        let line = line.trim_end_matches(' ');
        out.extend_from_slice(line.as_bytes());
        out.push(b'\n');
        if !line.is_empty() {
            keep = out.len();
        }
    }
    let mut text = &out[..keep];
    if text.len() > tail {
        text = &text[text.len() - tail..];
    }
    String::from_utf8_lossy(text).into_owned()
}

/// pane_succeed: a program started on the pane's own console as its program from then on
/// (Windows): its pid. A respawn runs it again, and its end is the pane's.
pub fn pane_succeed(
    core: &mut Core,
    id: PaneId,
    argv: Vec<String>,
    cwd: Option<&str>,
    env: &super::Environment,
) -> Result<u32, String> {
    let Some(wp) = core.panes.get_mut(&id) else {
        return Err(format!("pane {id} has no console to start a successor on"));
    };
    let folder = cwd
        .filter(|c| !c.is_empty())
        .map(str::to_string)
        .or_else(|| wp.cwd.clone());
    let Some(pty) = wp.pty.as_mut() else {
        return Err(format!("pane {id} has no console to start a successor on"));
    };
    let pid =
        needs::pty_succeed(pty, &argv, folder.as_deref(), env.for_program()).map_err(|e| {
            format!(
                "can't start {} in pane {id} ({e})",
                argv.first().map_or("", String::as_str)
            )
        })?;
    wp.words = argv;
    wp.pid = Some(pid);
    Ok(pid)
}

/// pane_take_back: the pane's program is this process again (a successor that died).
pub fn pane_take_back(core: &mut Core, id: PaneId, pid: u32) {
    let Some(wp) = core.panes.get_mut(&id) else {
        return;
    };
    if let Some(pty) = wp.pty.as_mut() {
        needs::pty_restore(pty, pid);
    }
    wp.pid = Some(pid);
}

/// tab_list: every tab by number.
pub fn tab_list(core: &Core) -> Vec<TabId> {
    core.tabs.keys().copied().collect()
}
pub fn tab_size(core: &Core, id: TabId) -> Option<(u32, u32)> {
    core.tabs.get(&id).map(|w| (w.sx, w.sy))
}
pub fn tab_active_pane(core: &Core, id: TabId) -> Option<PaneId> {
    core.tabs.get(&id).and_then(|w| w.active)
}
pub fn tab_panes(core: &Core, id: TabId) -> Vec<PaneId> {
    core.tabs
        .get(&id)
        .map(|w| w.panes.clone())
        .unwrap_or_default()
}
/// pane_place: (xoff, yoff, sx, sy).
pub fn pane_place(core: &Core, id: PaneId) -> Option<(u32, u32, u32, u32)> {
    core.panes.get(&id).map(|p| (p.xoff, p.yoff, p.sx, p.sy))
}
pub fn pane_visible(core: &Core, id: PaneId) -> bool {
    super::pane::visible(core, id)
}
pub fn pane_spare_row(core: &Core, id: PaneId) -> u32 {
    core.panes.get(&id).map_or(u32::MAX, |p| p.at_spare_row)
}
pub fn pane_set_spare_row(core: &mut Core, id: PaneId, row: u32) {
    if let Some(p) = core.panes.get_mut(&id) {
        p.at_spare_row = row;
    }
}

/// option_tab_get: a tab's own option as text, or none if it has none of its own.
pub fn option_tab_get(core: &Core, id: TabId, name: &str) -> Option<String> {
    if !core.tabs.contains_key(&id) || !opts::has_own(core, Place::Tab(id), name) {
        return None;
    }
    Some(opts::tab_string(core, id, name))
}
pub fn option_tab_set(core: &mut Core, id: TabId, name: &str, value: &str) {
    if core.tabs.contains_key(&id) {
        crate::options::set_string(core, Place::Tab(id), name, false, value);
    }
}
pub fn option_pane_get(core: &Core, id: PaneId, name: &str) -> Option<String> {
    if !core.panes.contains_key(&id) || !opts::has_own(core, Place::Pane(id), name) {
        return None;
    }
    Some(opts::pane_string(core, id, name))
}
pub fn option_pane_number(core: &Core, id: PaneId, name: &str) -> i64 {
    if !core.panes.contains_key(&id) {
        return 0;
    }
    opts::pane_number(core, id, name)
}
pub fn option_pane_set_number(core: &mut Core, id: PaneId, name: &str, value: i64) {
    if core.panes.contains_key(&id) {
        crate::options::set_number(core, Place::Pane(id), name, value);
    }
}

/// pane_running: its console open, not exited, with a process.
pub fn pane_running(core: &Core, id: PaneId) -> bool {
    core.panes.get(&id).is_some_and(|wp| {
        wp.has_terminal() && wp.flags & PANE_EXITED == 0 && wp.pid.is_some_and(|p| p > 0)
    })
}

/// pane_is_exited.
pub fn pane_is_exited(core: &Core, id: PaneId) -> bool {
    core.panes
        .get(&id)
        .is_some_and(|wp| wp.flags & PANE_EXITED != 0)
}

/// pane_respawn: the pane with these words, what runs there ended (respawn -k), started
/// with its start environment.
pub fn pane_respawn(
    core: &mut Core,
    id: PaneId,
    argv: Vec<String>,
    item: Option<&crate::command::queue::Item>,
) -> Result<(), String> {
    let Some(wp) = core.panes.get(&id) else {
        return Err("its pane has gone".into());
    };
    let t = wp.tab;
    let Some(&(s, wl)) = core.tabs.get(&t).and_then(|w| w.winlinks.first()) else {
        return Err("its pane is in no session".into());
    };
    let mut sc = spawn::Context::new(s);
    if let Some(item) = item {
        sc.client = item.client;
        sc.target_session = item.target.session;
    }
    sc.wl = Some(wl);
    sc.wp0 = Some(id);
    // On Windows the pane joins its words into one command line as given, so each is quoted
    // for it, as a tool's are: the world's file under C:\Program Files, unquoted, was found
    // only by Windows' guess at where the name ends, and an argument with a space came apart.
    // roles reads them back as the program does (ORD-68).
    #[cfg(windows)]
    let argv = argv
        .iter()
        .map(|w| needs::argv_to_cmdline(std::slice::from_ref(w)))
        .collect();
    sc.argv = argv;
    sc.environment = Some(super::Environment::new());
    sc.idx = -1;
    sc.flags = SPAWN_RESPAWN | SPAWN_KILL;
    spawn::pane(core, &mut sc)?;
    if let Some(wp) = core.panes.get_mut(&id) {
        wp.flags |= PANE_REDRAW;
    }
    needs::server_redraw_window_borders(core, t);
    needs::server_status_window(core, t);
    Ok(())
}

/// pane_destroy: a pane whose program has gone removed, as its end would have.
pub fn pane_destroy(core: &mut Core, id: PaneId) {
    if core.panes.contains_key(&id) {
        needs::server_destroy_pane(core, id, true);
    }
}

/// words_join (cmd_stringify_argv).
pub fn words_join(argv: &[String]) -> String {
    needs::stringify_argv(argv)
}
