//! A pane (struct window_pane): its program, terminal, screens, modes and options.

use crate::ids::*;
use std::time::SystemTime;

/// A pane's flags (PANE_*).
pub const PANE_REDRAW: u32 = 0x1;
pub const PANE_DROP: u32 = 0x2;
pub const PANE_FOCUSED: u32 = 0x4;
/// On its tab's last-pane stack.
pub const PANE_VISITED: u32 = 0x8;
pub const PANE_CLOSING: u32 = 0x10;
pub const PANE_INPUTOFF: u32 = 0x40;
pub const PANE_CHANGED: u32 = 0x80;
pub const PANE_EXITED: u32 = 0x100;
pub const PANE_STATUSREADY: u32 = 0x200;
pub const PANE_STATUSDRAWN: u32 = 0x400;
pub const PANE_EMPTY: u32 = 0x800;
pub const PANE_STYLECHANGED: u32 = 0x1000;
pub const PANE_THEMECHANGED: u32 = 0x2000;
pub const PANE_UNSEENCHANGES: u32 = 0x4000;
pub const PANE_REDRAWSCROLLBAR: u32 = 0x8000;
/// This run has put something on its screen.
pub const PANE_DREW: u32 = 0x10000;

/// remain-on-exit's relaunch, and the exit code that asks for one at once (EX_TEMPFAIL).
pub const REMAIN_ON_EXIT_RELAUNCH: i64 = 3;
pub const REMAIN_ON_EXIT_AGAIN: i32 = 75;

/// A terminal's theme (enum client_theme): the screen's.
pub use crate::screen::colour::Theme;

/// A resize waiting to reach the program (struct window_pane_resize).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct PaneResize {
    pub sx: u32,
    pub sy: u32,
    pub osx: u32,
    pub osy: u32,
}

pub struct Pane {
    pub id: PaneId,
    pub tab: TabId,
    /// Higher is more recently active.
    pub active_point: u32,
    pub options: crate::options::Options,
    pub layout_cell: Option<super::layout::CellId>,
    pub saved_layout_cell: Option<super::layout::CellId>,
    pub sx: u32,
    pub sy: u32,
    pub xoff: u32,
    pub yoff: u32,
    pub flags: u32,
    pub sb_slider_y: u32,
    pub sb_slider_h: u32,

    /// What it runs: none for the default shell, one for a command line, several words.
    pub words: Vec<String>,
    pub shell: Option<String>,
    pub cwd: Option<String>,
    /// What -e gave its program; the move's respawn gives it to the next copy.
    pub start_environment: Option<super::Environment>,
    /// session-set.c's command for it.
    pub session_set_command: Option<String>,

    /// Its program's process; None when it has none (an empty pane, a failed respawn).
    pub pid: Option<u32>,
    /// Its terminal's name ("conpty" on Windows, the pty's path on Unix).
    pub tty: String,
    /// How its program ended, once it has (valid with PANE_STATUSREADY).
    pub status: ordos_platform::process::ExitStatus,
    pub dead_time: Option<SystemTime>,

    /// Its terminal while its program's output can be read (tmux's fd != -1).
    pub pty: Option<ordos_platform::pty::Pty>,
    pub resize_queue: Vec<PaneResize>,
    /// The parser of what its program writes (ictx); None after a respawn freed it.
    pub input: Option<crate::input::InputParser>,
    /// A kitty graphics transmission still arriving in chunks (wp->kitty_data, kitty_keys).
    pub kitty: crate::screen::image::kitty::KittyState,

    /// The row of this pane its program asked the terminal's spare pixels to go above
    /// (at-protocol spare-space, ATT-37), u32::MAX for none.
    pub at_spare_row: u32,

    pub base: crate::screen::Screen,
    /// What a respawned pane showed before, drawn until its new program first changes the
    /// screen (TMUX-193).
    pub held: Option<crate::screen::Screen>,
    pub status_screen: crate::screen::Screen,
    pub status_size: usize,
    /// Its modes, the current one first.
    pub modes: Vec<Box<dyn crate::ui::Mode>>,

    pub cached_cell: crate::screen::Cell,
    pub cached_active_cell: crate::screen::Cell,
    pub last_theme: Theme,
    pub searchstr: Option<String>,
    pub searchregex: bool,
    pub border_cell: Option<crate::screen::Cell>,
    pub control_bg: i32,
    pub control_fg: i32,
    /// pane-scrollbars-style as read (its width and padding).
    pub scrollbar_style: crate::screen::Style,
    /// Its colours (colour_palette).
    pub palette: crate::screen::colour::Palette,
    /// pipe-pane's job, given what the program writes.
    pub pipe: Option<u32>,
    /// The pipe's job is given what the program writes (`pane pipe -O`, or neither -I nor
    /// -O); with -I alone it gets none, where the C gave it /dev/null for its input.
    pub pipe_output: bool,
}

impl Pane {
    /// tmux's `wp->fd != -1`: it has a terminal whose output is read.
    pub fn has_terminal(&self) -> bool {
        self.pty.is_some()
    }

    /// window_pane_exited.
    pub fn exited(&self) -> bool {
        self.pty.is_none() || self.flags & PANE_EXITED != 0
    }

    /// The screen it shows when no mode is over it: what a respawn held, else its own.
    pub fn shown_screen(&self) -> &crate::screen::Screen {
        self.held.as_ref().unwrap_or(&self.base)
    }
}

// ---------------------------------------------------------------- window.c: panes

use super::tab::{self, PANE_SCROLLBARS_ALWAYS, PANE_SCROLLBARS_LEFT, PANE_SCROLLBARS_MODAL};
use super::{log_debug, needs, notify, opts};
use crate::core::Core;
use crate::events::Event;
use crate::keys::KeyCode;

/// window_pane_find_by_id_str: `%N`.
pub fn find_by_id_str(core: &Core, s: &str) -> Option<PaneId> {
    let id = PaneId(super::parse_id(s, '%')?);
    core.panes.contains_key(&id).then_some(id)
}

/// window_pane_create: a pane with no program, its options under its tab's, titled with
/// the host's name.
pub fn create(core: &mut Core, t: TabId, sx: u32, sy: u32, hlimit: u32) -> PaneId {
    let id = PaneId(core.next.pane);
    core.next.pane = core.next.pane.wrapping_add(1);
    let mut base = crate::screen::Screen::new(sx, sy, hlimit);
    if let Some(host) = needs::host_name() {
        needs::screen_set_title(&mut base, &host);
    }
    core.panes.insert(
        id,
        Pane {
            id,
            tab: t,
            active_point: 0,
            options: crate::options::Options::default(),
            layout_cell: None,
            saved_layout_cell: None,
            sx,
            sy,
            xoff: 0,
            yoff: 0,
            flags: PANE_STYLECHANGED,
            sb_slider_y: 0,
            sb_slider_h: 0,
            words: Vec::new(),
            shell: None,
            cwd: None,
            start_environment: None,
            session_set_command: None,
            pid: None,
            tty: String::new(),
            status: ordos_platform::process::ExitStatus::Exited(0),
            dead_time: None,
            pty: None,
            resize_queue: Vec::new(),
            input: None,
            kitty: Default::default(),
            at_spare_row: u32::MAX,
            base,
            held: None,
            status_screen: crate::screen::Screen::new(1, 1, 0),
            status_size: 0,
            modes: Vec::new(),
            cached_cell: Default::default(),
            cached_active_cell: Default::default(),
            last_theme: Theme::Unknown,
            searchstr: None,
            searchregex: false,
            border_cell: None,
            control_bg: -1,
            control_fg: -1,
            scrollbar_style: crate::screen::style::scrollbar_style(None),
            palette: crate::screen::colour::Palette::new(),
            pipe: None,
            pipe_output: false,
        },
    );
    // The scrollbar's style, palette, hidden text and cursor come from its options.
    needs::pane_style_from_options(core, id);
    needs::palette_init(core, id);
    crate::options::seams::pane_hidden_text(core, id);
    default_cursor(core, id);
    id
}

/// window_pane_destroy: told as PaneGone, its modes, terminal, parser, screens and pipe
/// freed, and out of the world.
pub fn destroy(core: &mut Core, p: PaneId) {
    if !core.panes.contains_key(&p) {
        return;
    }
    core.raise(Event::PaneGone(p));
    reset_mode_all(core, p);
    release(core, p);
    needs::new_window_draw_end(core, p, "closed before drawing");

    let Some(mut wp) = core.panes.remove(&p) else {
        return;
    };
    if let Some(mut pty) = wp.pty.take() {
        pty.close();
    }
    wp.input = None;
    needs::image_kitty_free(&mut wp);
    if let Some(job) = wp.pipe.take() {
        super::job::free(core, job);
    }
    wp.resize_queue.clear();
    needs::pane_timers_cancel(core, p);
    needs::palette_free(core, p);
}

/// window_pane_destroy_ready: its program has gone and nothing is left to pipe out.
pub fn destroy_ready(core: &Core, p: PaneId) -> bool {
    let Some(wp) = core.panes.get(&p) else {
        return false;
    };
    if let Some(job) = wp.pipe {
        if super::job::output_pending(core, job) {
            return false;
        }
    }
    wp.flags & PANE_EXITED != 0
}

/// Writes to its program (bufferevent_write on the pane's event).
pub fn write(core: &mut Core, p: PaneId, bytes: &[u8]) {
    if let Some(pty) = core.panes.get_mut(&p).and_then(|wp| wp.pty.as_mut()) {
        if let Err(e) = pty.write(bytes) {
            log_debug(&format!("{p} write failed: {e}"));
        }
    }
}

/// What its program wrote, to its pipe's job when the pipe takes the pane's output
/// (window_pane_read_callback's write to wp->pipe_event; `pane pipe -I` alone takes none).
pub(crate) fn pipe_output(core: &mut Core, p: PaneId, data: &[u8]) {
    let Some(wp) = core.panes.get(&p) else { return };
    if let Some(job) = wp.pipe.filter(|_| wp.pipe_output) {
        super::job::write(core, job, data);
    }
}

/// What its program wrote, or its end (window_pane_read_callback, window_pane_error_callback):
/// S6's loop calls this for Source::Pane.
pub fn output(core: &mut Core, p: PaneId, bytes: Option<Vec<u8>>) {
    let Some(wp) = core.panes.get(&p) else { return };
    match bytes {
        Some(data) => {
            pipe_output(core, p, &data);
            log_debug(&format!("{p} has {} bytes", data.len()));
            core.raise(Event::KeyAnswered(p));
            needs::session_set_output(core);
            crate::input::InputParser::parse(core, p, &data);
        }
        None => {
            log_debug(&format!("{p} error"));
            if let Some(wp) = core.panes.get_mut(&p) {
                wp.flags |= PANE_EXITED;
            }
            if destroy_ready(core, p) {
                needs::server_destroy_pane(core, p, true);
            }
        }
    }
}

/// window_pane_send_resize: the program's terminal takes the size.
pub fn send_resize(core: &mut Core, p: PaneId, sx: u32, sy: u32) {
    let Some(wp) = core.panes.get_mut(&p) else {
        return;
    };
    let (xp, yp) = core
        .tabs
        .get(&wp.tab)
        .map_or((0, 0), |w| (w.xpixel, w.ypixel));
    let Some(pty) = wp.pty.as_mut() else { return };
    log_debug(&format!("window_pane_send_resize: {p} resize to {sx},{sy}"));
    let (cols, rows) = (
        sx.min(u16::MAX as u32) as u16,
        sy.min(u16::MAX as u32) as u16,
    );
    let xpixel = (xp * sx).min(u16::MAX as u32) as u16;
    let ypixel = (yp * sy).min(u16::MAX as u32) as u16;
    if let Err(e) = pty.resize(cols, rows, xpixel, ypixel) {
        // A console that is closing (close's event sent, its program still ending) can't be
        // resized: the C's win32_pty_resize ignored it; only Unix's TIOCSWINSZ was fatal.
        if cfg!(windows) {
            log_debug(&format!("window_pane_send_resize: {p} not resized: {e}"));
        } else {
            needs::fatal(&format!("ioctl failed: {e}"));
        }
    }
}

/// window_pane_resize: a new size for its screen (and its mode's), the program told later
/// from the resize queue.
pub fn resize(core: &mut Core, p: PaneId, sx: u32, sy: u32) {
    let Some(wp) = core.panes.get(&p) else { return };
    if sx == wp.sx && sy == wp.sy {
        return;
    }
    needs::screen_write_stop_sync(core, p);
    let wp = core.panes.get_mut(&p).expect("checked above");
    wp.resize_queue.push(PaneResize {
        sx,
        sy,
        osx: wp.sx,
        osy: wp.sy,
    });
    wp.sx = sx;
    wp.sy = sy;
    log_debug(&format!("window_pane_resize: {p} resize {sx}x{sy}"));
    release(core, p);
    let wp = core.panes.get_mut(&p).expect("checked above");
    let reflow = wp.base.saved_grid.is_none();
    wp.base.resize(sx, sy, reflow);
    if let Some(m) = wp.modes.first_mut() {
        m.resize(sx, sy);
    }
}

/// window_pane_hold: keep drawing what it shows while its program is replaced, so a
/// respawn never shows it blank (TMUX-193). A pane already held keeps the older picture.
pub fn hold(core: &mut Core, p: PaneId) {
    let Some(wp) = core.panes.get_mut(&p) else {
        return;
    };
    if wp.held.is_some() || needs::screen_is_blank(&wp.base) {
        return;
    }
    let held = needs::screen_hold_copy(&wp.base);
    wp.held = Some(held);
}

/// window_pane_release: its own screen drawn again in place of what was held.
pub fn release(core: &mut Core, p: PaneId) {
    let Some(wp) = core.panes.get_mut(&p) else {
        return;
    };
    if wp.held.take().is_none() {
        return;
    }
    wp.flags |= PANE_REDRAW | PANE_CHANGED;
}

/// window_pane_release_drawn: once its program has put something on its screen, the run has
/// drawn (an exit 75 relaunches only then) and a held pane is released.
pub fn release_drawn(core: &mut Core, p: PaneId) {
    let Some(wp) = core.panes.get_mut(&p) else {
        return;
    };
    if wp.flags & PANE_DREW != 0 && wp.held.is_none() {
        return;
    }
    if needs::screen_is_blank(&wp.base) {
        return;
    }
    wp.flags |= PANE_DREW;
    release(core, p);
}

/// window_pane_set_mode: a mode over the pane (or brought to the front if it has one of that
/// kind). False if it is already the current one.
pub fn set_mode(core: &mut Core, p: PaneId, mode: Box<dyn crate::ui::Mode>) -> bool {
    let Some(wp) = core.panes.get(&p) else {
        return false;
    };
    let name = mode.name();
    if wp.modes.first().is_some_and(|m| m.name() == name) {
        return false;
    }
    // A mode works on the pane's own screen.
    release(core, p);
    let wp = core.panes.get_mut(&p).expect("checked above");
    match wp.modes.iter().position(|m| m.name() == name) {
        Some(i) => {
            let m = wp.modes.remove(i);
            wp.modes.insert(0, m);
        }
        None => wp.modes.insert(0, mode),
    }
    wp.flags |= PANE_REDRAW | PANE_REDRAWSCROLLBAR | PANE_CHANGED;
    let t = wp.tab;
    super::layout::fix_panes(core, t, None);
    needs::server_redraw_window_borders(core, t);
    needs::server_status_window(core, t);
    notify::pane(core, "pane-mode-changed", p);
    true
}

/// window_pane_reset_mode: the current mode ends; the next (if any) shows at the pane's size.
pub fn reset_mode(core: &mut Core, p: PaneId) {
    let Some(wp) = core.panes.get_mut(&p) else {
        return;
    };
    if wp.modes.is_empty() {
        return;
    }
    // Dropping it is its free.
    wp.modes.remove(0);
    let (sx, sy) = (wp.sx, wp.sy);
    match wp.modes.first_mut() {
        None => {
            wp.flags &= !PANE_UNSEENCHANGES;
            log_debug("window_pane_reset_mode: no next mode");
        }
        Some(next) => {
            log_debug(&format!(
                "window_pane_reset_mode: next mode is {}",
                next.name()
            ));
            next.resize(sx, sy);
        }
    }
    wp.flags |= PANE_REDRAW | PANE_REDRAWSCROLLBAR | PANE_CHANGED;
    let t = wp.tab;
    super::layout::fix_panes(core, t, None);
    needs::server_redraw_window_borders(core, t);
    needs::server_status_window(core, t);
    notify::pane(core, "pane-mode-changed", p);
}

/// window_pane_reset_mode_all.
pub fn reset_mode_all(core: &mut Core, p: PaneId) {
    while core.panes.get(&p).is_some_and(|wp| !wp.modes.is_empty()) {
        reset_mode(core, p);
    }
}

/// The other panes of its tab that synchronize-panes copies input to.
fn sync_targets(core: &Core, p: PaneId) -> Vec<PaneId> {
    let Some(t) = core.panes.get(&p).map(|wp| wp.tab) else {
        return Vec::new();
    };
    let Some(w) = core.tabs.get(&t) else {
        return Vec::new();
    };
    w.panes
        .iter()
        .copied()
        .filter(|&q| q != p)
        .filter(|q| {
            let lp = &core.panes[q];
            lp.modes.is_empty()
                && lp.has_terminal()
                && lp.flags & PANE_INPUTOFF == 0
                && visible(core, *q)
                && opts::pane_number(core, *q, "synchronize-panes") != 0
        })
        .collect()
}

/// window_pane_paste: pasted text to its program (a bracketed paste's markers only if the
/// program asked for them), and to the panes it is synchronized with.
pub fn paste(core: &mut Core, p: PaneId, key: KeyCode, buf: &[u8]) {
    let Some(wp) = core.panes.get(&p) else { return };
    if !wp.modes.is_empty() || !wp.has_terminal() || wp.flags & PANE_INPUTOFF != 0 {
        return;
    }
    if needs::keyc_is_paste(key) && wp.base.mode & needs::MODE_BRACKETPASTE == 0 {
        return;
    }
    log_debug(&format!(
        "window_pane_paste: {}",
        String::from_utf8_lossy(buf)
    ));
    write(core, p, buf);
    if opts::pane_number(core, p, "synchronize-panes") != 0 {
        for q in sync_targets(core, p) {
            log_debug(&format!(
                "window_pane_copy_paste: {}",
                String::from_utf8_lossy(buf)
            ));
            write(core, q, buf);
        }
    }
}

/// window_pane_key: a key (or mouse event) for the pane — its mode's, Enter relaunching a
/// dead pane, or its program's and the synchronized panes'. Err when not sent.
pub fn key(
    core: &mut Core,
    p: PaneId,
    client: Option<ClientId>,
    session: Option<SessionId>,
    winlink: Option<u32>,
    key: KeyCode,
    mouse: Option<&crate::keys::Mouse>,
) -> Result<(), ()> {
    if needs::keyc_is_mouse(key) && mouse.is_none() {
        return Err(());
    }
    let Some(wp) = core.panes.get(&p) else {
        return Err(());
    };

    if let Some(m) = wp.modes.first() {
        let name = m.name().to_string();
        if let Some(c) = client {
            core.raise(Event::KeyTaken {
                client: c,
                key,
                reason: name,
            });
            needs::mode_key(
                core,
                p,
                c,
                session,
                winlink,
                needs::keyc_strip_flags(key),
                mouse,
            );
        }
        return Ok(());
    }

    if relaunches(core, p) {
        if let (Some(s), Some(wl)) = (session, winlink) {
            if needs::keyc_strip_flags(key) == needs::KEYC_RETURN {
                if let Some(c) = client {
                    core.raise(Event::KeyTaken {
                        client: c,
                        key,
                        reason: "relaunching a dead pane".into(),
                    });
                }
                if let Err(cause) = super::spawn::relaunch(core, None, s, wl, p) {
                    log_debug(&format!("window_pane_key: {p}: {cause}"));
                }
                return Ok(());
            }
        }
    }

    let wp = &core.panes[&p];
    if !wp.has_terminal() || wp.flags & PANE_INPUTOFF != 0 {
        if let Some(c) = client {
            core.raise(Event::KeyTaken {
                client: c,
                key,
                reason: "a pane with input off".into(),
            });
        }
        return Ok(());
    }

    needs::input_key_pane(core, p, key, mouse)?;
    if needs::keyc_is_mouse(key) {
        return Ok(());
    }
    core.raise(Event::KeySent(p));
    if opts::pane_number(core, p, "synchronize-panes") != 0 {
        for q in sync_targets(core, p) {
            let _ = needs::input_key_pane(core, q, key, None);
        }
    }
    Ok(())
}

/// window_pane_visible: not hidden by its tab being zoomed to another.
pub fn visible(core: &Core, p: PaneId) -> bool {
    let Some(wp) = core.panes.get(&p) else {
        return false;
    };
    let Some(w) = core.tabs.get(&wp.tab) else {
        return false;
    };
    !w.zoomed() || w.active == Some(p)
}

/// window_pane_exited.
pub fn exited(core: &Core, p: PaneId) -> bool {
    core.panes.get(&p).is_none_or(|wp| wp.exited())
}

/// window_pane_relaunches: a dead pane with remain-on-exit relaunch showing its relaunch
/// line: Enter starts its program again.
pub fn relaunches(core: &Core, p: PaneId) -> bool {
    let Some(wp) = core.panes.get(&p) else {
        return false;
    };
    !wp.has_terminal()
        && wp.flags & PANE_STATUSDRAWN != 0
        && opts::pane_number(core, p, "remain-on-exit") == REMAIN_ON_EXIT_RELAUNCH
}

/// window_pane_asks_relaunch: its ended program exited 75 ("try again") with remain-on-exit
/// relaunch: start it again at once (whether it drew is the caller's question).
pub fn asks_relaunch(core: &Core, p: PaneId) -> bool {
    let Some(wp) = core.panes.get(&p) else {
        return false;
    };
    if wp.flags & PANE_CLOSING != 0 || wp.flags & PANE_STATUSREADY == 0 {
        return false;
    }
    if wp.status != ordos_platform::process::ExitStatus::Exited(REMAIN_ON_EXIT_AGAIN) {
        return false;
    }
    opts::pane_number(core, p, "remain-on-exit") == REMAIN_ON_EXIT_RELAUNCH
}

/// window_pane_search: the first visible line (1-based) holding `term` (a glob, or a regex),
/// 0 for none.
pub fn search(core: &Core, p: PaneId, term: &str, regex: bool, ignore: bool) -> u32 {
    let Some(wp) = core.panes.get(&p) else {
        return 0;
    };
    let re = if regex {
        match regex::RegexBuilder::new(term)
            .case_insensitive(ignore)
            .build()
        {
            Ok(r) => Some(r),
            Err(_) => return 0,
        }
    } else {
        None
    };
    let glob = format!("*{term}*");
    let s = &wp.base;
    let (sx, sy) = (s.grid.sx, s.grid.sy);
    for i in 0..sy {
        let line = needs::grid_view_string_cells(&s.grid, 0, i, sx);
        let line = line.trim_end_matches(|c: char| c.is_ascii_whitespace());
        log_debug(&format!("window_pane_search: {line}"));
        let found = match &re {
            Some(r) => r.is_match(line),
            None => super::fnmatch(&glob, line, ignore),
        };
        if found {
            return i + 1;
        }
    }
    0
}

/// window_pane_full_size_offset: its place and size with its scrollbar (if shown), without
/// its borders.
pub fn full_size_offset(core: &Core, p: PaneId) -> (u32, u32, u32, u32) {
    let Some(wp) = core.panes.get(&p) else {
        return (0, 0, 0, 0);
    };
    let sb = opts::tab_number(core, wp.tab, "pane-scrollbars");
    let pos = opts::tab_number(core, wp.tab, "pane-scrollbars-position");
    let sb_w = if show_scrollbar(core, p, sb) {
        (wp.scrollbar_style.width + wp.scrollbar_style.pad) as u32
    } else {
        0
    };
    if pos == PANE_SCROLLBARS_LEFT {
        (wp.xoff.wrapping_sub(sb_w), wp.yoff, wp.sx + sb_w, wp.sy)
    } else {
        (wp.xoff, wp.yoff, wp.sx + sb_w, wp.sy)
    }
}

/// window_pane_default_cursor: cursor-style and cursor-colour from its options.
pub fn default_cursor(core: &mut Core, p: PaneId) {
    needs::screen_set_default_cursor(core, p);
}

/// window_pane_mode: copy mode, view mode or none.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum PaneMode {
    None,
    Copy,
    View,
}
pub fn mode(core: &Core, p: PaneId) -> PaneMode {
    match core
        .panes
        .get(&p)
        .and_then(|wp| wp.modes.first())
        .map(|m| m.name())
    {
        Some("copy-mode") => PaneMode::Copy,
        Some("view-mode") => PaneMode::View,
        _ => PaneMode::None,
    }
}

/// window_pane_show_scrollbar: never on the alternate screen; always, or while in a mode.
pub fn show_scrollbar(core: &Core, p: PaneId, sb_option: i64) -> bool {
    let Some(wp) = core.panes.get(&p) else {
        return false;
    };
    if wp.base.saved_grid.is_some() {
        return false;
    }
    sb_option == PANE_SCROLLBARS_ALWAYS
        || (sb_option == PANE_SCROLLBARS_MODAL && mode(core, p) != PaneMode::None)
}

/// window_pane_get_bg: a control client's, else its style's, else an attached client's.
pub fn get_bg(core: &Core, p: PaneId) -> i32 {
    let c = get_bg_control_client(core, p);
    if c != -1 {
        return c;
    }
    let bg = needs::tty_default_bg(core, p);
    if needs::colour_is_default(bg) {
        get_bg_client(core, p)
    } else {
        bg
    }
}

/// window_get_bg_client: the first attached client on a session showing its tab that knows
/// its terminal's background.
pub fn get_bg_client(core: &Core, p: PaneId) -> i32 {
    let Some(t) = core.panes.get(&p).map(|wp| wp.tab) else {
        return -1;
    };
    needs::clients_showing(core, t)
        .into_iter()
        .map(|c| needs::client_tty_bg(core, c))
        .find(|&bg| bg != -1)
        .unwrap_or(-1)
}

/// window_pane_get_bg_control_client.
pub fn get_bg_control_client(core: &Core, p: PaneId) -> i32 {
    let Some(wp) = core.panes.get(&p) else {
        return -1;
    };
    if wp.control_bg == -1 || !needs::any_control_client(core) {
        return -1;
    }
    wp.control_bg
}

/// window_pane_get_fg: the first such client's foreground.
pub fn get_fg(core: &Core, p: PaneId) -> i32 {
    let Some(t) = core.panes.get(&p).map(|wp| wp.tab) else {
        return -1;
    };
    needs::clients_showing(core, t)
        .into_iter()
        .map(|c| needs::client_tty_fg(core, c))
        .find(|&fg| fg != -1)
        .unwrap_or(-1)
}

/// window_pane_get_fg_control_client.
pub fn get_fg_control_client(core: &Core, p: PaneId) -> i32 {
    let Some(wp) = core.panes.get(&p) else {
        return -1;
    };
    if wp.control_fg == -1 || !needs::any_control_client(core) {
        return -1;
    }
    wp.control_fg
}

/// window_pane_get_theme: from its background if that isn't the default, else the clients'
/// if they agree.
pub fn get_theme(core: &Core, p: Option<PaneId>) -> Theme {
    let Some(p) = p.filter(|p| core.panes.contains_key(p)) else {
        return Theme::Unknown;
    };
    let theme = needs::colour_totheme(get_bg(core, p));
    if theme != Theme::Unknown {
        return theme;
    }
    let t = core.panes[&p].tab;
    let (mut light, mut dark) = (false, false);
    for c in needs::clients_showing(core, t) {
        match needs::client_theme(core, c) {
            Theme::Light => light = true,
            Theme::Dark => dark = true,
            Theme::Unknown => {}
        }
    }
    match (dark, light) {
        (true, false) => Theme::Dark,
        (false, true) => Theme::Light,
        _ => Theme::Unknown,
    }
}

/// window_pane_send_theme_update: a program that asked (mode 2031) is told a new theme.
pub fn send_theme_update(core: &mut Core, p: Option<PaneId>) {
    let Some(p) = p else { return };
    if exited(core, p) {
        return;
    }
    let wp = &core.panes[&p];
    if wp.flags & PANE_THEMECHANGED == 0 || wp.base.mode & needs::MODE_THEME_UPDATES == 0 {
        return;
    }
    let theme = get_theme(core, Some(p));
    let wp = core.panes.get_mut(&p).expect("checked above");
    if theme == wp.last_theme {
        return;
    }
    wp.last_theme = theme;
    wp.flags &= !PANE_THEMECHANGED;
    match theme {
        Theme::Light => {
            log_debug(&format!("window_pane_send_theme_update: {p} light theme"));
            write(core, p, b"\x1b[?997;2n");
        }
        Theme::Dark => {
            log_debug(&format!("window_pane_send_theme_update: {p} dark theme"));
            write(core, p, b"\x1b[?997;1n");
        }
        Theme::Unknown => log_debug(&format!("window_pane_send_theme_update: {p} unknown theme")),
    }
}

/// window_pane_update_focus: focus in or out told to a program that asked (and as hooks),
/// once it changes. A pane taken over by a move keeps the focus it had until the old server
/// has gone.
pub fn update_focus(core: &mut Core, p: PaneId) {
    if needs::handing_over(core) {
        return;
    }
    let Some(wp) = core.panes.get(&p) else { return };
    if wp.flags & PANE_EXITED != 0 {
        return;
    }
    let t = wp.tab;
    let is_active = core.tabs.get(&t).and_then(|w| w.active) == Some(p);
    let focused = is_active && needs::focused_client_shows(core, t);
    let wp = &core.panes[&p];
    let focuson = wp.base.mode & needs::MODE_FOCUSON != 0;
    if !focused && wp.flags & PANE_FOCUSED != 0 {
        log_debug(&format!("window_pane_update_focus: {p} focus out"));
        if focuson {
            write(core, p, b"\x1b[O");
        }
        notify::pane(core, "pane-focus-out", p);
        if let Some(wp) = core.panes.get_mut(&p) {
            wp.flags &= !PANE_FOCUSED;
        }
    } else if focused && wp.flags & PANE_FOCUSED == 0 {
        log_debug(&format!("window_pane_update_focus: {p} focus in"));
        if focuson {
            write(core, p, b"\x1b[I");
        }
        notify::pane(core, "pane-focus-in", p);
        if let Some(wp) = core.panes.get_mut(&p) {
            wp.flags |= PANE_FOCUSED;
        }
    } else {
        log_debug(&format!("window_pane_update_focus: {p} focus unchanged"));
    }
}

/// window_pane_upgrade_feed: output taken from its console by a move, read as though it had
/// arrived.
pub fn upgrade_feed(core: &mut Core, p: PaneId, bytes: Vec<u8>) {
    if bytes.is_empty() {
        return;
    }
    output(core, p, Some(bytes));
}

/// window_get_next_ids / window_set_next_ids: kept across a move.
pub fn next_ids(core: &Core) -> (u32, u32) {
    (core.next.tab, core.next.pane)
}
pub fn set_next_ids(core: &mut Core, tab: u32, pane: u32) {
    core.next.tab = tab;
    core.next.pane = pane;
}

/// window_pane_start_input: a client's standard input read into an empty pane (split -I).
/// Ok(true) when it is read (the item waits), Ok(false) when there is nothing to read.
pub fn start_input(
    core: &mut Core,
    p: PaneId,
    item: &mut crate::command::queue::Item,
) -> Result<bool, String> {
    let Some(wp) = core.panes.get(&p) else {
        return Err("pane is not empty".into());
    };
    if wp.flags & PANE_EMPTY == 0 {
        return Err("pane is not empty".into());
    }
    needs::pane_read_client_stdin(core, p, item)
}
