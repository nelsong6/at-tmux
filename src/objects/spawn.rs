//! Making tabs and panes and starting their programs (spawn.c).
//!
//! A pane's environment is the session's (global then session), its start environment (what
//! -e gave it), ORDOS_PANE, a PATH (the command-line client's when it has no session, unless
//! -e gave one) and SHELL. Its program: none is the world's shell (crate::world_shell, ORD-109);
//! one word is a file to run, a role of the world's (its own words), or a command line for the
//! world's shell; several words are a command line's pieces, joined as given on Windows and run
//! directly on Unix. A folder that's gone starts in home.

use super::environment::Environment;
use super::layout::CellId;
use super::pane::{
    PANE_DREW, PANE_EMPTY, PANE_EXITED, PANE_REDRAW, PANE_STATUSDRAWN, PANE_STATUSREADY,
};
use super::session::WINLINK_ALERTFLAGS;
use super::{layout, log_debug, needs, notify, opts, session, tab, winlink};
use crate::core::Core;
use crate::events::Event;
use crate::ids::*;

pub const SPAWN_KILL: u32 = 0x1;
pub const SPAWN_DETACHED: u32 = 0x2;
pub const SPAWN_RESPAWN: u32 = 0x4;
pub const SPAWN_BEFORE: u32 = 0x8;
pub const SPAWN_NONOTIFY: u32 = 0x10;
pub const SPAWN_FULLSIZE: u32 = 0x20;
pub const SPAWN_EMPTY: u32 = 0x40;
pub const SPAWN_ZOOM: u32 = 0x80;
pub const SPAWN_SHELLFALLBACK: u32 = 0x100;

/// What to make (struct spawn_context).
pub struct Context {
    /// The client of the command asking (cmdq_get_client), and its target's session
    /// (cmdq_get_target(item)->s); none for the server itself.
    pub client: Option<ClientId>,
    pub target_session: Option<SessionId>,
    /// The command's name, for the log.
    pub command: String,
    pub s: SessionId,
    /// The winlink (index) made or respawned.
    pub wl: Option<u32>,
    /// The client a new tab is sized for.
    pub tc: Option<ClientId>,
    pub wp0: Option<PaneId>,
    pub lc: Option<CellId>,
    pub name: Option<String>,
    pub argv: Vec<String>,
    pub environment: Option<Environment>,
    pub idx: i32,
    pub cwd: Option<String>,
    pub flags: u32,
}

impl Context {
    pub fn new(s: SessionId) -> Self {
        Context {
            client: None,
            target_session: None,
            command: "server".into(),
            s,
            wl: None,
            tc: None,
            wp0: None,
            lc: None,
            name: None,
            argv: Vec::new(),
            environment: None,
            idx: -1,
            cwd: None,
            flags: 0,
        }
    }
}

/// spawn_log.
fn log(from: &str, sc: &Context) {
    log_debug(&format!("{from}: {}, flags={:#x}", sc.command, sc.flags));
    let tmp = match (sc.wl, sc.wp0) {
        (Some(wl), Some(p)) => format!("wl={wl} wp0={p}"),
        (Some(wl), None) => format!("wl={wl} wp0=none"),
        (None, Some(p)) => format!("wl=none wp0={p}"),
        (None, None) => "wl=none wp0=none".into(),
    };
    log_debug(&format!("{from}: s={} {tmp} idx={}", sc.s, sc.idx));
    log_debug(&format!(
        "{from}: name={}",
        sc.name.as_deref().unwrap_or("none")
    ));
}

/// spawn_pane_died: a respawn that couldn't start closes the pane later, as a real exit
/// would (unless remain-on-exit keeps it).
pub fn pane_died(core: &mut Core, p: PaneId) {
    if core
        .panes
        .get(&p)
        .is_some_and(|wp| !wp.has_terminal() && wp.flags & PANE_EXITED != 0)
    {
        needs::server_destroy_pane(core, p, true);
    }
}

/// spawn_respawn_failed: the pane reads as one whose program printed why and exited 1.
fn respawn_failed(core: &mut Core, p: PaneId, cause: &str) {
    let Some(wp) = core.panes.get_mut(&p) else {
        return;
    };
    wp.pty = None;
    // The old program's exit, still to come, is not this pane's.
    wp.pid = None;
    // A respawn freed the parser; a dead pane still needs one.
    wp.input = Some(needs::input_init(p));
    // At the bottom, so remain-on-exit's line scrolls it up, not away.
    super::pane::release(core, p);
    needs::screen_write_puts_bottom(core, p, cause);
    let wp = core.panes.get_mut(&p).expect("checked above");
    wp.status = ordos_platform::process::ExitStatus::Exited(1);
    wp.flags |= PANE_STATUSREADY | PANE_EXITED;
    super::arm(
        core,
        super::timers::PANE_DIED,
        p.0,
        std::time::Duration::ZERO,
    );
}

/// spawn_window: a new tab in the session (or with SPAWN_RESPAWN the winlink's tab reduced
/// to its first pane and started again). The winlink's index.
pub fn window(core: &mut Core, sc: &mut Context) -> Result<u32, String> {
    log("spawn_window", sc);
    let s = sc.s;
    let sname = core
        .sessions
        .get(&s)
        .map(|x| x.name.clone())
        .unwrap_or_default();

    let mut w: Option<TabId> = None;
    if sc.flags & SPAWN_RESPAWN != 0 {
        let wl = sc.wl.expect("a respawn names its winlink");
        let t = core.sessions[&s].tabs[&wl].tab;
        if sc.flags & SPAWN_KILL == 0 {
            let active = core.tabs[&t]
                .panes
                .iter()
                .any(|p| core.panes[p].has_terminal());
            if active {
                return Err(format!("window {sname}:{wl} still active"));
            }
        }
        let first = core.tabs[&t].panes[0];
        sc.wp0 = Some(first);
        core.tabs.get_mut(&t).expect("present").panes.remove(0);
        layout::free(core, t);
        tab::destroy_panes(core, t);
        core.tabs
            .get_mut(&t)
            .expect("present")
            .panes
            .insert(0, first);
        let (sx, sy) = (core.tabs[&t].sx, core.tabs[&t].sy);
        super::pane::resize(core, first, sx, sy);
        layout::init(core, t, first);
        core.tabs.get_mut(&t).expect("present").active = None;
        tab::set_active_pane(core, t, first, false);
    }

    // A new tab: an index given that is in use is refused, or killed with SPAWN_KILL.
    if sc.flags & SPAWN_RESPAWN == 0 && sc.idx != -1 {
        let idx = sc.idx as u32;
        let existing = core.sessions[&s].winlink(idx).map(|wl| wl.tab);
        if existing.is_some() && sc.flags & SPAWN_KILL == 0 {
            return Err(format!("index {} in use", sc.idx));
        }
        if let Some(t) = existing {
            // Not session_detach, which would destroy a session this empties.
            core.sessions
                .get_mut(&s)
                .and_then(|x| x.winlink_mut(idx))
                .expect("found")
                .flags &= !WINLINK_ALERTFLAGS;
            notify::session_tab(core, "tab-unlinked", s, t);
            winlink::stack_remove(core, s, idx);
            winlink::remove(core, s, idx);
            if core.sessions[&s].current == Some(idx) {
                core.sessions.get_mut(&s).expect("present").current = None;
                sc.flags &= !SPAWN_DETACHED;
            }
        }
    }

    if sc.flags & SPAWN_RESPAWN == 0 {
        let idx = if sc.idx == -1 {
            -1 - opts::session_number(core, Some(s), "base-index") as i32
        } else {
            sc.idx
        };
        if winlink::free_index(&core.sessions[&s], idx).is_none() {
            return Err(format!("couldn't add window {idx}"));
        }
        let (sx, sy, xp, yp) = super::resize::default_window_size(core, sc.tc, s, None, None);
        let t = tab::create(core, sx, sy, xp, yp);
        let wl = winlink::add(core, s, idx, t).expect("checked free above");
        sc.wl = Some(wl);
        let sess = core.sessions.get_mut(&s).expect("present");
        if sess.current.is_none() {
            sess.current = Some(wl);
        }
        core.tabs.get_mut(&t).expect("present").latest = sc.tc;
        w = Some(t);
    }
    sc.flags |= SPAWN_NONOTIFY;

    if let Err(cause) = pane(core, sc) {
        if sc.flags & SPAWN_RESPAWN == 0 {
            if let Some(wl) = sc.wl {
                winlink::remove(core, s, wl);
            }
        }
        return Err(cause);
    }
    let wl = sc.wl.expect("set above");

    // Name the new tab: as given (a format, no automatic rename after) or from its program.
    if sc.flags & SPAWN_RESPAWN == 0 {
        let t = w.expect("a new tab");
        match sc.name.clone() {
            Some(n) => {
                let ctx = crate::format::Context {
                    client: sc.client,
                    session: Some(s),
                    tab: None,
                    pane: None,
                };
                let name = crate::format::expand(core, &ctx, &n);
                core.tabs.get_mut(&t).expect("present").name = name;
                opts::set_tab_number(core, t, "automatic-rename", 0);
            }
            None => {
                let name = super::names::default_name(core, t);
                core.tabs.get_mut(&t).expect("present").name = name;
            }
        }
    }

    if sc.flags & SPAWN_DETACHED == 0 {
        session::select(core, s, wl);
    }
    if sc.flags & SPAWN_RESPAWN == 0 {
        notify::session_tab(core, "tab-linked", s, w.expect("a new tab"));
    }
    session::group_synchronize_from(core, s);
    Ok(wl)
}

/// The words a pane's program starts from: a command's own words; for one word, a file to run,
/// a role's words, or the line in the world's shell; for none, the world's shell
/// (crate::world_shell, ORD-109: never a shell of the PC's).
fn program_words(core: &Core, words: &[String]) -> Vec<String> {
    match words {
        [] => crate::world_shell::words(),
        [lone] => {
            if std::path::Path::new(lone).is_file() {
                return vec![lone.clone()];
            }
            if let Some(role) = core.registry.pane_line.and_then(|f| f(core, lone)) {
                // A role of the world's with no shell syntax is its own process (TMUX-292).
                return role;
            }
            crate::world_shell::line_words(lone)
        }
        _ => words.to_vec(),
    }
}

/// The command line a Windows pane starts with (spawn_pane's `start:` block): several words
/// joined as given, else [`program_words`] quoted.
#[cfg(windows)]
fn windows_command_line(core: &Core, words: &[String]) -> String {
    if words.len() > 1 {
        return words.join(" ");
    }
    needs::argv_to_cmdline(&program_words(core, words))
}

/// What a Unix pane execs: (program, argv[0], args) from [`program_words`].
#[cfg(not(windows))]
fn unix_exec(core: &Core, words: &[String]) -> (String, String, Vec<String>) {
    let mut all = program_words(core, words);
    let first = all.remove(0);
    (first.clone(), first, all)
}

/// The folder a program starts in: its own, else home, else the root (as Unix's chdir
/// fallbacks, and Windows' GetFileAttributes check).
fn start_folder(cwd: Option<&str>) -> Option<String> {
    let dir = cwd.unwrap_or(".");
    if std::path::Path::new(dir).is_dir() {
        return Some(dir.to_string());
    }
    if let Some(home) = needs::find_home() {
        if cfg!(windows) || std::path::Path::new(&home).is_dir() {
            return Some(home);
        }
    }
    if cfg!(windows) {
        Some(dir.to_string())
    } else {
        Some("/".into())
    }
}

/// spawn_pane: a new pane in the context's tab (beside wp0 in cell lc, or the tab's first),
/// or with SPAWN_RESPAWN its program replaced, and its program started.
pub fn pane(core: &mut Core, sc: &mut Context) -> Result<PaneId, String> {
    log("spawn_pane", sc);
    let s = sc.s;
    let c = sc.client;
    let ts = sc.target_session.or(Some(s));
    let wl = sc.wl.expect("spawn_pane has a winlink");
    let t = core.sessions[&s].tabs[&wl].tab;
    let sname = core.sessions[&s].name.clone();

    // The folder: as given (a format, relative to the client's), else the client's, else for
    // a respawn the pane's own.
    let cwd = match &sc.cwd {
        Some(given) => {
            let ctx = crate::format::Context {
                client: c,
                session: ts,
                tab: None,
                pane: None,
            };
            let cwd = crate::format::expand(core, &ctx, given);
            if needs::path_is_absolute(&cwd) {
                Some(cwd)
            } else {
                let base = needs::client_cwd(core, c, ts);
                Some(format!(
                    "{base}{}{cwd}",
                    if cwd.is_empty() { "" } else { "/" }
                ))
            }
        }
        None if sc.flags & SPAWN_RESPAWN == 0 => Some(needs::client_cwd(core, c, ts)),
        None => None,
    };

    let hlimit = opts::session_number(core, Some(s), "history-limit").max(0) as u32;
    let new_wp;
    if sc.flags & SPAWN_RESPAWN != 0 {
        let wp0 = sc.wp0.expect("a respawn names its pane");
        if core.panes[&wp0].has_terminal() && sc.flags & SPAWN_KILL == 0 {
            let idx = tab::pane_index(core, wp0).unwrap_or(0);
            return Err(format!("pane {sname}:{wl}.{idx} still active"));
        }
        if let Some(mut pty) = core.panes.get_mut(&wp0).and_then(|wp| wp.pty.take()) {
            // The pseudo-console, its threads and the old process go with it.
            pty.close();
        }
        super::pane::reset_mode_all(core, wp0);
        super::pane::hold(core, wp0);
        needs::screen_reinit(core, wp0);
        let wp = core.panes.get_mut(&wp0).expect("present");
        wp.input = None;
        wp.flags &= !(PANE_STATUSREADY | PANE_STATUSDRAWN | PANE_DREW);
        new_wp = wp0;
        // The old program's spare-space request goes (ATT-37).
        core.raise(Event::PaneReset(new_wp));
    } else if sc.lc.is_none() {
        new_wp = tab::add_pane(core, t, None, hlimit, sc.flags);
        layout::init(core, t, new_wp);
    } else {
        new_wp = tab::add_pane(core, t, sc.wp0, hlimit, sc.flags);
        layout::assign_pane(
            core,
            t,
            sc.lc.expect("checked"),
            new_wp,
            sc.flags & SPAWN_ZOOM != 0,
        );
    }

    // The words: as given, or default-command for a new pane, or (respawn) what it had.
    let argv: Vec<String> = if sc.argv.is_empty() && sc.flags & SPAWN_RESPAWN == 0 {
        let cmd = opts::session_string(core, Some(s), "default-command");
        if cmd.is_empty() {
            Vec::new()
        } else {
            vec![cmd]
        }
    } else {
        sc.argv.clone()
    };
    {
        let wp = core.panes.get_mut(&new_wp).expect("present");
        if let Some(cwd) = cwd {
            wp.cwd = Some(cwd);
        }
        if !argv.is_empty() {
            wp.words = argv;
        }
        // The start environment: what -e gave; a respawn adds its own to the one the pane
        // was started with, so every later copy starts alike.
        if sc.flags & SPAWN_RESPAWN == 0 || wp.start_environment.is_none() {
            wp.start_environment = Some(Environment::new());
        }
        if let Some(e) = &sc.environment {
            e.copy_into(wp.start_environment.as_mut().expect("set above"));
        }
    }

    let mut child = super::environment::for_session(core, Some(s), false);
    let start_env = core.panes[&new_wp]
        .start_environment
        .clone()
        .unwrap_or_default();
    start_env.copy_into(&mut child);
    child.set("ORDOS_PANE", 0, &new_wp.to_string());

    // PATH: an unattached client's (so `new myprogram` finds it), unless -e gave one.
    if let Some(c) = c {
        if needs::client_session(core, c).is_none() && start_env.find("PATH").is_none() {
            if let Some(path) = needs::client_environment_value(core, c, "PATH") {
                child.set("PATH", 0, &path);
            }
        }
    }
    if child.find("PATH").is_none() {
        child.set("PATH", 0, needs::PATH_DEFPATH);
    }

    // The shell: the world's, for a new pane and a respawn alike (ORD-109), whatever an older
    // build's pane carried. Its programs' SHELL is the world's shell too.
    core.panes.get_mut(&new_wp).expect("present").shell =
        Some(crate::world_shell::ROLE.to_string());
    child.set("SHELL", 0, &crate::world_shell::link());

    {
        let wp = &core.panes[&new_wp];
        log_debug(&format!("spawn_pane: shell={}", crate::world_shell::ROLE));
        if !wp.words.is_empty() {
            log_debug(&format!(
                "spawn_pane: cmd={}",
                needs::stringify_argv(&wp.words)
            ));
        }
        log_debug(&format!(
            "spawn_pane: cwd={}",
            wp.cwd.as_deref().unwrap_or("")
        ));
    }
    child.log("spawn_pane: environment ");

    // An empty pane runs nothing.
    if sc.flags & SPAWN_EMPTY != 0 {
        let wp = core.panes.get_mut(&new_wp).expect("present");
        wp.flags |= PANE_EMPTY;
        needs::screen_set_empty_modes(&mut wp.base);
        return complete(core, sc, t, new_wp, None);
    }

    let (cols, rows) = (wp_size(core, new_wp).0, wp_size(core, new_wp).1);
    loop {
        let words = core.panes[&new_wp].words.clone();
        let folder = start_folder(core.panes[&new_wp].cwd.as_deref());
        if let Some(f) = &folder {
            child.set("PWD", 0, f);
        }
        let spawn = build_spawn(core, &words, folder.clone(), &child);
        let source = Source::Pane(new_wp).encode();
        let started =
            ordos_platform::pty::Pty::open(source, &spawn, cols, rows, core.reactor.sender());
        match started {
            Ok((pty, st)) => {
                let wp = core.panes.get_mut(&new_wp).expect("present");
                wp.pid = Some(st.pid);
                wp.tty = needs::pty_name(&pty);
                wp.pty = Some(pty);
                return complete(core, sc, t, new_wp, Some(st.pid));
            }
            Err(e) => {
                let program = program_words(core, &words)
                    .first()
                    .cloned()
                    .unwrap_or_default();
                let cause = needs::start_error(&program, &e);
                // A set's program that can't start falls back to the shell, once.
                if !words.is_empty() && sc.flags & SPAWN_SHELLFALLBACK != 0 {
                    needs::session_set_start_failed(core, &cause);
                    core.panes.get_mut(&new_wp).expect("present").words.clear();
                    continue;
                }
                if sc.flags & SPAWN_RESPAWN == 0 {
                    needs::server_client_remove_pane(core, new_wp);
                    layout::close_pane(core, new_wp);
                    tab::remove_pane(core, t, new_wp);
                } else {
                    respawn_failed(core, new_wp, &cause);
                }
                return Err(cause);
            }
        }
    }
}

fn wp_size(core: &Core, p: PaneId) -> (u16, u16) {
    let g = &core.panes[&p].base.grid;
    (
        g.sx.min(u16::MAX as u32) as u16,
        g.sy.min(u16::MAX as u32) as u16,
    )
}

/// What the platform starts for these words.
fn build_spawn(
    core: &Core,
    words: &[String],
    folder: Option<String>,
    child: &Environment,
) -> ordos_platform::process::Spawn {
    let env = child.for_program();
    #[cfg(windows)]
    {
        ordos_platform::process::Spawn {
            program: program_words(core, words).swap_remove(0).into(),
            args: Vec::new(),
            cwd: folder.map(Into::into),
            env,
            hidden: false,
            command_line: Some(windows_command_line(core, words)),
            log: None,
            successor_of: None,
            front: false,
            argv0: None,
        }
    }
    #[cfg(not(windows))]
    {
        let (program, argv0, args) = unix_exec(core, words);
        let mut spawn = ordos_platform::process::Spawn {
            program: program.into(),
            args,
            cwd: folder.map(Into::into),
            env,
            hidden: false,
            command_line: None,
            log: None,
            successor_of: None,
            front: false,
            argv0: None,
        };
        needs::spawn_set_argv0(&mut spawn, &argv0);
        spawn
    }
}

/// spawn_pane's `complete:`: the pane's program runs (or none, for an empty pane), told as
/// PaneSpawned for a respawn, made active and the layout told for a new pane.
fn complete(
    core: &mut Core,
    sc: &Context,
    t: TabId,
    new_wp: PaneId,
    pid: Option<u32>,
) -> Result<PaneId, String> {
    let wp = core.panes.get_mut(&new_wp).expect("present");
    wp.flags &= !PANE_EXITED;
    if wp.input.is_none() {
        wp.input = Some(needs::input_init(new_wp));
    }

    if sc.flags & SPAWN_RESPAWN != 0 {
        // A pane the world waits on (the move's) runs an instance now.
        core.raise(Event::PaneSpawned {
            pane: new_wp,
            pid: pid.unwrap_or(0),
        });
        return Ok(new_wp);
    }
    if sc.flags & SPAWN_DETACHED == 0 || core.tabs.get(&t).is_some_and(|w| w.active.is_none()) {
        tab::set_active_pane(core, t, new_wp, sc.flags & SPAWN_NONOTIFY == 0);
    }
    if sc.flags & SPAWN_NONOTIFY == 0 {
        notify::tab(core, "window-layout-changed", t);
    }
    Ok(new_wp)
}

/// spawn_relaunch: a dead pane's own program again, in its folder (remain-on-exit relaunch).
/// One that can't start leaves the pane dead with why.
pub fn relaunch(
    core: &mut Core,
    item: Option<&crate::command::queue::Item>,
    s: SessionId,
    wl: u32,
    p: PaneId,
) -> Result<(), String> {
    let mut sc = Context::new(s);
    if let Some(item) = item {
        sc.client = item.client;
        sc.target_session = item.target.session;
    }
    sc.wl = Some(wl);
    sc.wp0 = Some(p);
    sc.idx = -1;
    sc.environment = Some(Environment::new());
    sc.flags = SPAWN_RESPAWN;
    let r = pane(core, &mut sc).map(|_| ());
    if let Some(wp) = core.panes.get_mut(&p) {
        wp.flags |= PANE_REDRAW;
        let t = wp.tab;
        needs::server_redraw_window_borders(core, t);
        needs::server_status_window(core, t);
    }
    r
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_gone_folder_starts_elsewhere() {
        let here = std::env::current_dir().unwrap();
        let here = here.to_string_lossy().to_string();
        assert_eq!(start_folder(Some(&here)), Some(here.clone()));
        let gone = start_folder(Some("/no/such/folder/at/all"));
        assert!(gone.is_some());
        assert_ne!(
            gone.as_deref(),
            Some("/no/such/folder/at/all").filter(|_| !cfg!(windows))
        );
    }

    #[test]
    fn a_pane_with_no_program_runs_the_worlds_shell() {
        let core = crate::Core::new(ordos_platform::reactor::Reactor::new());
        assert_eq!(program_words(&core, &[]), crate::world_shell::words());
        assert_eq!(
            program_words(&core, &["ls -l; echo done".into()]),
            crate::world_shell::line_words("ls -l; echo done")
        );
        let here = std::env::current_exe().unwrap().display().to_string();
        assert_eq!(program_words(&core, &[here.clone()]), vec![here]);
        let several: Vec<String> = vec!["ping".into(), "-t".into(), "localhost".into()];
        assert_eq!(program_words(&core, &several), several);
    }

    #[cfg(not(windows))]
    #[test]
    fn unix_words_exec_from_the_worlds_shell() {
        let core = crate::Core::new(ordos_platform::reactor::Reactor::new());
        let file = crate::world_shell::file();
        let (p, a0, args) = unix_exec(&core, &[]);
        assert_eq!((p.as_str(), a0.as_str()), (file.as_str(), file.as_str()));
        assert_eq!(args, vec!["shell".to_string()]);
        let (p, _, args) = unix_exec(&core, &["ls -l".into()]);
        assert_eq!(p, file);
        assert_eq!(args, vec!["shell".to_string(), "-c".into(), "ls -l".into()]);
        let (p, _, args) = unix_exec(&core, &["ls".into(), "-l".into()]);
        assert_eq!((p.as_str(), args), ("ls", vec!["-l".to_string()]));
    }
}
