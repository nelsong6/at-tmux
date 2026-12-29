//! Popups (popup.c) and the program provider residents register (popup.h, 3.8): a program
//! run in a box over a client, its output drawn there and the client's keys sent to it. The
//! program is a job of the core's (S3), or a menu a resident draws (R1's provider, for
//! `popup open -S` and the palette's `-S`). A popup can be dragged, resized, given a menu
//! (right-click on its border), turned into a pane, and closes as its flags say.
//!
//! Each popup's state lives in `core.ui.popups` by number; the overlay on its client is a
//! handle naming it, so the job's and the provider's answers reach it by number.

use super::menu::{self, BoxLines, KeyResult, Menu, MenuData};
use super::seams::{self, client_flags::*};
use crate::command::queue::Queue;
use crate::ids::{ClientId, SessionId};
use crate::options::{self, Place};
use crate::screen::colour::Palette;
use crate::screen::grid::DEFAULT_CELL;
use crate::screen::style::{style_parse, Style};
use crate::screen::write::{OwnScreen, ScreenWrite};
use crate::screen::{Cell, Screen};
use crate::server::client::{overlay_range, KeyEvent, Overlay, VisibleRanges};
use crate::server::mouse::{
    mouse_buttons, mouse_drag, MOUSE_BUTTON_1, MOUSE_BUTTON_3, MOUSE_MASK_META,
    MOUSE_MASK_MODIFIERS,
};
use crate::Core;
use ordos_platform::keys::*;

/// Popup flags (POPUP_*).
pub const CLOSEEXIT: u32 = 0x1;
pub const CLOSEEXITZERO: u32 = 0x2;
/// One of the core's own (the editor): its menu has no paste and no pane.
pub const INTERNAL: u32 = 0x4;
pub const CLOSEANYKEY: u32 = 0x8;
/// Closes when the program succeeds or is cancelled (130, Escape in fzt).
pub const CLOSEEXITCANCEL: u32 = 0x10;

/// What runs popup programs that stay running (popup.h's struct popup_provider): R1's
/// residents. A program is the provider's menu number.
pub trait PopupProvider {
    /// A running program for popup `popup`, `sx` by `sy`, its words, folder and standard
    /// input: its menu number, or None (none to give).
    #[allow(clippy::too_many_arguments)]
    fn start(
        &mut self,
        core: &mut Core,
        program: &str,
        argv: &[String],
        cwd: Option<&str>,
        sx: u32,
        sy: u32,
        stdin: &[u8],
        popup: u64,
    ) -> Option<u32>;
    /// What the popup was given (keys, clicks, pastes, replies).
    fn input(&mut self, core: &mut Core, menu: u32, bytes: &[u8]);
    fn resize(&mut self, core: &mut Core, menu: u32, sx: u32, sy: u32);
    /// The pane its programs answer as, plus one (0 none).
    fn set_pane(&mut self, core: &mut Core, menu: u32, pane_plus_one: u32);
    /// The popup is going.
    fn stop(&mut self, core: &mut Core, menu: u32);
}

/// Registers the provider (popup_provider_register); a second replaces it.
pub fn register_provider(core: &mut Core, provider: Box<dyn PopupProvider>) {
    core.registry.popup_provider = Some(provider);
}

/// Calls the provider, out of the registry while it runs.
fn with_provider<R>(
    core: &mut Core,
    f: impl FnOnce(&mut dyn PopupProvider, &mut Core) -> R,
) -> Option<R> {
    let mut p = core.registry.popup_provider.take()?;
    let r = f(p.as_mut(), core);
    if core.registry.popup_provider.is_none() {
        core.registry.popup_provider = Some(p);
    }
    Some(r)
}

/// What a popup's program is.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Program {
    /// A job of the core's (S3), by number.
    Job(u32),
    /// A resident's menu (the provider's), by number.
    Resident(u32),
}

/// A popup's answer when it closes (popup_close_cb): its program's status and, for a
/// resident's, what it wrote to its standard output.
pub type Closed = Box<dyn FnOnce(&mut Core, i32, &[u8])>;

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum Drag {
    Off,
    Move,
    Size,
}

/// A popup (struct popup_data).
pub struct PopupData {
    pub id: u64,
    pub c: ClientId,
    /// The item that waits for it to close.
    item: Option<u64>,
    pub flags: u32,
    title: Option<String>,
    style: Option<String>,
    border_style: Option<String>,
    border_cell: Cell,
    pub border_lines: BoxLines,
    /// The program's screen.
    pub screen: Screen,
    pub(crate) defaults: Cell,
    pub palette: Palette,
    pub program: Option<Program>,
    pub status: i32,
    cb: Option<Closed>,
    /// A resident's standard output, given to `cb`.
    output: Vec<u8>,
    pub(crate) md: Option<MenuData>,
    close: bool,
    /// Where and how big it is, and where and how big it was asked to be.
    pub px: u32,
    pub py: u32,
    pub sx: u32,
    pub sy: u32,
    ppx: u32,
    ppy: u32,
    psx: u32,
    psy: u32,
    dragging: Drag,
    dx: u32,
    dy: u32,
    lx: u32,
    ly: u32,
    lb: u32,
}

/// How a popup looks and where it goes (popup_display's arguments but the program's).
#[derive(Clone, Debug, Default)]
pub struct Spec {
    pub flags: u32,
    pub lines: BoxLines,
    /// The item that waits for it to close.
    pub item: Option<u64>,
    pub px: u32,
    pub py: u32,
    pub sx: u32,
    pub sy: u32,
    pub title: Option<String>,
    /// The session whose current tab's options it takes; the client's if None.
    pub session: Option<SessionId>,
    pub style: Option<String>,
    pub border_style: Option<String>,
}

/// The program a popup runs (popup_display's shellcmd, argv, env and cwd).
#[derive(Clone, Debug, Default)]
pub struct Run {
    /// A command line for the world's shell, or the program's words.
    pub shell: Option<String>,
    pub argv: Vec<String>,
    pub environment: Vec<(String, String)>,
    pub cwd: Option<String>,
}

/// A colour style's colours over `gc` (style_set then style_parse): unchanged if it doesn't
/// parse.
fn apply_colours(gc: &mut Cell, style: &str) {
    let mut sy = Style::from_cell(&DEFAULT_CELL);
    if style_parse(&mut sy, gc, style).is_ok() {
        gc.fg = sy.gc.fg;
        gc.bg = sy.gc.bg;
    }
}

/// The options place a popup takes its styles from: the session's current tab.
fn tab_place(core: &Core, s: Option<SessionId>, c: ClientId) -> Option<Place> {
    let s = s.or_else(|| core.clients.get(&c)?.session)?;
    Some(Place::Tab(core.sessions.get(&s)?.current_tab()?))
}

impl PopupData {
    /// The size of the program's screen inside the border.
    fn inner(&self) -> (u32, u32) {
        if self.border_lines == BoxLines::None {
            (self.sx, self.sy)
        } else {
            (self.sx.saturating_sub(2), self.sy.saturating_sub(2))
        }
    }

    /// Its styles from the options again (popup_reapply_styles).
    fn reapply_styles(&mut self, core: &Core) {
        let c = self.c;
        let Some(s) = core.clients.get(&c).and_then(|cl| cl.session) else {
            return;
        };
        let Some(place) = tab_place(core, Some(s), c) else {
            return;
        };
        let wl = core
            .sessions
            .get(&s)
            .and_then(|x| x.current)
            .map(|i| (s, i));
        let ft = crate::format::Tree::with_defaults(core, None, Some(c), Some(s), wl, None);
        self.defaults = seams::option_style(core, place, "popup-style", Some(&ft));
        if let Some(style) = &self.style {
            apply_colours(&mut self.defaults, style);
        }
        self.defaults.attr = 0;
        self.border_cell = seams::option_style(core, place, "popup-border-style", Some(&ft));
        if let Some(style) = &self.border_style {
            apply_colours(&mut self.border_cell, style);
        }
        self.border_cell.attr = 0;
    }

    /// Sends the program bytes.
    pub(crate) fn send(&self, core: &mut Core, bytes: &[u8]) {
        match self.program {
            Some(Program::Job(job)) => seams::job_write(core, job, bytes),
            Some(Program::Resident(menu)) => {
                with_provider(core, |p, core| p.input(core, menu, bytes));
            }
            None => {}
        }
    }

    /// Tells the program its screen's new size.
    fn resize_program(&self, core: &mut Core, sx: u32, sy: u32) {
        match self.program {
            Some(Program::Job(job)) => seams::job_resize(core, job, sx, sy),
            Some(Program::Resident(menu)) => {
                with_provider(core, |p, core| p.resize(core, menu, sx, sy));
            }
            None => {}
        }
    }

    /// Resizes the program's screen to the popup's inside, and tells the program; a size with
    /// no inside (a bordered popup under 3 by 3) is left as it was.
    fn fit_screen(&mut self, core: &mut Core, reflow: bool) {
        if self.border_lines != BoxLines::None && (self.sx <= 2 || self.sy <= 2) {
            return;
        }
        let (jx, jy) = self.inner();
        self.screen.resize(jx, jy, reflow);
        self.resize_program(core, jx, jy);
    }

    /// Follows the client's new size (popup_resize_cb): as big as asked, but no bigger than
    /// the client, moved back onto it.
    fn follow_resize(&mut self, core: &mut Core, tsx: u32, tsy: u32) {
        self.md = None;
        self.sy = self.psy.min(tsy);
        self.sx = self.psx.min(tsx);
        self.py = if self.ppy + self.sy > tsy {
            tsy - self.sy
        } else {
            self.ppy
        };
        self.px = if self.ppx + self.sx > tsx {
            tsx - self.sx
        } else {
            self.ppx
        };
        self.fit_screen(core, false);
    }

    /// A drag of the popup's border or with Meta: move it or size it (popup_handle_drag).
    fn handle_drag(&mut self, core: &mut Core, m: &crate::keys::Mouse) {
        let (tsx, tsy) = core
            .clients
            .get(&self.c)
            .map_or((0, 0), |cl| (cl.tty.sx, cl.tty.sy));
        if !mouse_drag(m.b) {
            self.dragging = Drag::Off;
        } else if self.dragging == Drag::Move {
            let px = if m.x < self.dx {
                0
            } else if m.x - self.dx + self.sx > tsx {
                tsx - self.sx
            } else {
                m.x - self.dx
            };
            let py = if m.y < self.dy {
                0
            } else if m.y - self.dy + self.sy > tsy {
                tsy - self.sy
            } else {
                m.y - self.dy
            };
            self.px = px;
            self.py = py;
            self.dx = m.x - self.px;
            self.dy = m.y - self.py;
            self.ppx = px;
            self.ppy = py;
            seams::redraw_client(core, self.c);
        } else if self.dragging == Drag::Size {
            let least = if self.border_lines == BoxLines::None {
                1
            } else {
                3
            };
            if m.x < self.px + least || m.y < self.py + least {
                return;
            }
            self.sx = m.x - self.px;
            self.sy = m.y - self.py;
            self.psx = self.sx;
            self.psy = self.sy;
            let (jx, jy) = self.inner();
            self.screen.resize(jx, jy, false);
            self.resize_program(core, jx, jy);
            seams::redraw_client(core, self.c);
        }
    }

    /// The popup's menu (popup_menu_items): close, paste, fill, centre, and into a pane; an
    /// internal popup's only close, fill and centre.
    fn open_menu(&mut self, core: &Core, m: &crate::keys::Mouse) {
        let sx = core.clients.get(&self.c).map_or(0, |cl| cl.tty.sx);
        let mut menu = Menu::new("");
        menu.add(Some("Close"), b'q' as u64, None, sx);
        if self.flags & INTERNAL == 0 {
            let paste = core
                .buffers
                .top()
                .map(|pb| format!("Paste #[underscore]{}", pb.name));
            if let Some(paste) = paste {
                menu.add(Some(&paste), b'p' as u64, None, sx);
            }
        }
        menu.add(None, KEYC_NONE, None, sx);
        menu.add(Some("Fill Space"), b'F' as u64, None, sx);
        menu.add(Some("Centre"), b'C' as u64, None, sx);
        if self.flags & INTERNAL == 0 {
            menu.add(None, KEYC_NONE, None, sx);
            menu.add(Some("To Horizontal Pane"), b'h' as u64, None, sx);
            menu.add(Some("To Vertical Pane"), b'v' as u64, None, sx);
        }
        let half = (menu.width + 4) / 2;
        let x = if m.x >= half { m.x - half } else { 0 };
        self.md = menu::prepare(core, self.c, menu, 0, 0, x, m.y, BoxLines::Default);
    }

    /// A pick from the popup's menu (popup_menu_done).
    fn menu_done(&mut self, core: &mut Core, key: u64) {
        let c = self.c;
        seams::redraw_client(core, c);
        let (tsx, tsy) = core
            .clients
            .get(&c)
            .map_or((0, 0), |cl| (cl.tty.sx, cl.tty.sy));
        match key {
            k if k == b'p' as u64 => {
                if let Some(data) = core.buffers.top().map(|pb| pb.data.clone()) {
                    self.send(core, &data);
                }
            }
            k if k == b'F' as u64 => {
                self.sx = tsx;
                self.sy = tsy;
                self.px = 0;
                self.py = 0;
                seams::redraw_client(core, c);
            }
            k if k == b'C' as u64 => {
                self.px = (tsx / 2).saturating_sub(self.sx / 2);
                self.py = (tsy / 2).saturating_sub(self.sy / 2);
                seams::redraw_client(core, c);
            }
            k if k == b'h' as u64 => self.make_pane(core, true),
            k if k == b'v' as u64 => self.make_pane(core, false),
            k if k == b'q' as u64 => self.close = true,
            _ => {}
        }
    }

    /// Moves the popup's program into a new pane beside the client's active one
    /// (popup_make_pane): its console, screen and title go with it and the popup closes. A
    /// resident's menu has no console to move.
    fn make_pane(&mut self, core: &mut Core, left_right: bool) {
        let Some(Program::Job(job)) = self.program else {
            return;
        };
        let screen = std::mem::replace(&mut self.screen, Screen::new(1, 1, 0));
        match seams::popup_to_pane(core, self.c, job, screen, left_right) {
            Ok(()) => {
                self.program = None;
                self.close = true;
            }
            Err(screen) => self.screen = screen,
        }
    }

    /// A key or mouse event (popup_key_cb): 1 closes the popup.
    fn key(&mut self, core: &mut Core, event: &KeyEvent) -> i32 {
        let c = self.c;
        let m = &event.m;

        if let Some(md) = self.md.as_mut() {
            let result = md.key(event.key, m);
            let picked = match result {
                KeyResult::Keep { redraw } => {
                    if redraw {
                        if let Some(cl) = core.clients.get_mut(&c) {
                            cl.flags |= CLIENT_REDRAWOVERLAY;
                        }
                    }
                    return 0;
                }
                KeyResult::Close => None,
                KeyResult::Chosen => md
                    .menu
                    .items
                    .get(md.choice.max(0) as usize)
                    .filter(|_| md.choice >= 0)
                    .filter(|i| i.name.as_deref().is_some_and(|n| !n.starts_with('-')))
                    .map(|i| i.key),
            };
            self.md = None;
            if let Some(key) = picked {
                self.menu_done(core, key);
            }
            if self.close {
                return 1;
            }
            seams::redraw_client(core, c);
            return 0;
        }

        let is_mouse = KeyCode(event.key).is_mouse();
        if is_mouse {
            if self.dragging != Drag::Off {
                self.handle_drag(core, m);
                return self.remember(m);
            }
            if m.x < self.px
                || m.x > self.px + self.sx - 1
                || m.y < self.py
                || m.y > self.py + self.sy - 1
            {
                if mouse_buttons(m.b) == MOUSE_BUTTON_3 {
                    self.open_menu(core, m);
                    if let Some(cl) = core.clients.get_mut(&c) {
                        cl.flags |= CLIENT_REDRAWOVERLAY;
                    }
                    return self.remember(m);
                }
                return 0;
            }
            #[derive(PartialEq)]
            enum Edge {
                None,
                Left,
                Right,
                Top,
                Bottom,
            }
            let mut border = Edge::None;
            if self.border_lines != BoxLines::None {
                if m.x == self.px {
                    border = Edge::Left;
                } else if m.x == self.px + self.sx - 1 {
                    border = Edge::Right;
                } else if m.y == self.py {
                    border = Edge::Top;
                } else if m.y == self.py + self.sy - 1 {
                    border = Edge::Bottom;
                }
            }
            if m.b & MOUSE_MASK_MODIFIERS == 0
                && mouse_buttons(m.b) == MOUSE_BUTTON_3
                && (border == Edge::Left || border == Edge::Top)
            {
                self.open_menu(core, m);
                if let Some(cl) = core.clients.get_mut(&c) {
                    cl.flags |= CLIENT_REDRAWOVERLAY;
                }
                return self.remember(m);
            }
            if m.b & MOUSE_MASK_MODIFIERS == MOUSE_MASK_META
                || (border != Edge::None && !mouse_drag(m.lb))
            {
                if !mouse_drag(m.b) {
                    return self.remember(m);
                }
                if mouse_buttons(m.lb) == MOUSE_BUTTON_1 {
                    self.dragging = Drag::Move;
                } else if mouse_buttons(m.lb) == MOUSE_BUTTON_3 {
                    self.dragging = Drag::Size;
                }
                self.dx = m.lx.wrapping_sub(self.px);
                self.dy = m.ly.wrapping_sub(self.py);
                return self.remember(m);
            }
        }

        let closes_on_exit = self.flags & (CLOSEEXIT | CLOSEEXITZERO | CLOSEEXITCANCEL) != 0;
        if (!closes_on_exit || self.program.is_none())
            && (event.key == 0x1b || event.key == b'c' as u64 | KEYC_CTRL)
        {
            return 1;
        }
        if self.program.is_none()
            && self.flags & CLOSEANYKEY != 0
            && !is_mouse
            && !KeyCode(event.key).is_paste()
        {
            return 1;
        }
        if self.program.is_some() {
            if is_mouse {
                // Inside, checked already.
                let (px, py) = if self.border_lines == BoxLines::None {
                    (m.x - self.px, m.y - self.py)
                } else {
                    (m.x - self.px - 1, m.y - self.py - 1)
                };
                if let Some(buf) = seams::input_key_get_mouse(self.screen.mode, m, px, py) {
                    self.send(core, &buf);
                }
                return 0;
            }
            // A resident's menu reads keys as sent, with no wait to see whether a lone
            // Escape starts a sequence: Escape goes as the kitty keyboard protocol's.
            if event.key == 0x1b && matches!(self.program, Some(Program::Resident(_))) {
                self.send(core, b"\x1b[27u");
                return 0;
            }
            if let Some(buf) = seams::input_key(core, self.screen.mode, event.key) {
                self.send(core, &buf);
            }
        }
        0
    }

    /// Keeps the mouse's last place and button (popup_key_cb's `out`).
    fn remember(&mut self, m: &crate::keys::Mouse) -> i32 {
        self.lx = m.x;
        self.ly = m.y;
        self.lb = m.b;
        0
    }
}

/// Runs `f` on popup `id`, out of the core's list while it runs; None if it has gone.
fn with<R>(core: &mut Core, id: u64, f: impl FnOnce(&mut Core, &mut PopupData) -> R) -> Option<R> {
    let mut pd = core.ui.popups.remove(&id)?;
    let r = f(core, &mut pd);
    core.ui.popups.insert(id, pd);
    Some(r)
}

/// The popup on a client's overlay (a handle to `core.ui.popups`).
struct PopupOverlay(u64);

impl Overlay for PopupOverlay {
    fn has_check(&self) -> bool {
        true
    }
    /// The parts of a row the popup, and its menu, leave visible (popup_check_cb).
    fn check(&self, core: &Core, c: ClientId, px: u32, py: u32, nx: u32) -> VisibleRanges {
        let Some(pd) = core.ui.popups.get(&self.0) else {
            return VisibleRanges {
                ranges: vec![(px, nx)],
            };
        };
        let Some(md) = &pd.md else {
            return overlay_range(pd.px, pd.py, pd.sx, pd.sy, px, py, nx);
        };
        // What the menu leaves, then what the popup leaves of each part.
        let mr = md.check(core, c, px, py, nx);
        let mut out = Vec::new();
        for &(rpx, rnx) in &mr.ranges {
            for (opx, onx) in overlay_range(pd.px, pd.py, pd.sx, pd.sy, rpx, py, rnx).ranges {
                if onx != 0 {
                    out.push((opx, onx));
                }
            }
        }
        VisibleRanges { ranges: out }
    }
    fn has_mode(&self) -> bool {
        true
    }
    /// The program's cursor, or the menu's (popup_mode_cb).
    fn mode(&mut self, core: &mut Core, c: ClientId) -> Option<(i32, u32, u32)> {
        let pd = core.ui.popups.get_mut(&self.0)?;
        if let Some(md) = pd.md.as_ref() {
            return Some(md.cursor());
        }
        let (dx, dy) = if pd.border_lines == BoxLines::None {
            (0, 0)
        } else {
            (1, 1)
        };
        Some((
            pd.screen.mode as i32,
            pd.px + dx + pd.screen.cx,
            pd.py + dy + pd.screen.cy,
        ))
    }
    /// Draws the box, the program's screen in it, and its menu over (popup_draw_cb).
    fn draw(&mut self, core: &mut Core, c: ClientId) {
        let id = self.0;
        let Some(mut pd) = core.ui.popups.remove(&id) else {
            return;
        };
        pd.reapply_styles(core);

        let mut s = Screen::new(pd.sx, pd.sy, 0);
        let title = pd.title.clone();
        ScreenWrite::with(&mut OwnScreen(&mut s), |w, h| {
            w.clear_screen(h, 8);
            if pd.border_lines == BoxLines::None {
                w.cursor_move(h, 0, 0, false);
                w.fast_copy(h, &pd.screen, 0, 0, pd.sx, pd.sy);
            } else if pd.sx > 2 && pd.sy > 2 {
                let mut draw = |w: &mut ScreenWrite,
                                h: &mut dyn crate::screen::write::WriteTarget,
                                gc: &Cell,
                                width: u32,
                                text: &str| {
                    seams::format_draw(w, h, gc, width, text, None);
                };
                w.draw_box(
                    h,
                    pd.sx,
                    pd.sy,
                    pd.border_lines,
                    Some(&pd.border_cell),
                    title.as_deref(),
                    Some(&mut draw),
                );
                w.cursor_move(h, 1, 1, false);
                w.fast_copy(h, &pd.screen, 0, 0, pd.sx - 2, pd.sy - 2);
            }
        });

        let mut defaults = pd.defaults;
        if defaults.fg == 8 {
            defaults.fg = pd.palette.fg;
        }
        if defaults.bg == 8 {
            defaults.bg = pd.palette.bg;
        }
        for i in 0..pd.sy {
            seams::draw_line_with(
                core,
                c,
                &s,
                0,
                i,
                pd.sx,
                pd.px,
                pd.py + i,
                &defaults,
                &pd.palette,
            );
        }
        if let Some(md) = pd.md.as_mut() {
            md.draw(core, c);
        }
        core.ui.popups.insert(id, pd);
    }
    fn key(&mut self, core: &mut Core, _c: ClientId, event: &KeyEvent) -> i32 {
        with(core, self.0, |core, pd| pd.key(core, event)).unwrap_or(1)
    }
    fn has_resize(&self) -> bool {
        true
    }
    fn resize(&mut self, core: &mut Core, c: ClientId) {
        let (tsx, tsy) = core
            .clients
            .get(&c)
            .map_or((0, 0), |cl| (cl.tty.sx, cl.tty.sy));
        with(core, self.0, |core, pd| pd.follow_resize(core, tsx, tsy));
    }
    /// It closed (popup_free_cb): its answer is given, the waiting item goes on, and its
    /// program ends.
    fn free(&mut self, core: &mut Core, _c: ClientId) {
        let Some(mut pd) = core.ui.popups.remove(&self.0) else {
            return;
        };
        if let Some(cb) = pd.cb.take() {
            cb(core, pd.status, &pd.output);
        }
        if let Some(item) = pd.item.take() {
            // A tool's popup is answered as it closes, with its status.
            seams::answer_popup_closed(core, item, pd.status, &pd.output);
            Queue::continue_item(core, item);
        }
        match pd.program.take() {
            Some(Program::Job(job)) => seams::job_free(core, job),
            Some(Program::Resident(menu)) => {
                with_provider(core, |p, core| p.stop(core, menu));
            }
            None => {}
        }
    }
}

/// Whether a client shows a popup (popup_present).
pub fn present(core: &Core, c: ClientId) -> bool {
    core.ui.popups.values().any(|pd| pd.c == c)
        && core.clients.get(&c).is_some_and(|cl| cl.overlay.is_some())
}

/// The client's popup's number, if it shows one.
pub fn of_client(core: &Core, c: ClientId) -> Option<u64> {
    if !core.clients.get(&c).is_some_and(|cl| cl.overlay.is_some()) {
        return None;
    }
    core.ui.popups.values().find(|pd| pd.c == c).map(|pd| pd.id)
}

/// Takes the item waiting for a client's popup to close, so closing it doesn't continue
/// that item (popup_take_item).
pub fn take_item(core: &mut Core, c: ClientId) -> Option<u64> {
    let id = of_client(core, c)?;
    core.ui.popups.get_mut(&id)?.item.take()
}

/// Changes the client's popup: its title, styles, lines and flags (popup_modify).
pub fn modify(
    core: &mut Core,
    c: ClientId,
    title: Option<&str>,
    style: Option<&str>,
    border_style: Option<&str>,
    lines: BoxLines,
    flags: Option<u32>,
) -> Result<(), ()> {
    let id = of_client(core, c).ok_or(())?;
    with(core, id, |core, pd| {
        if let Some(title) = title {
            pd.title = Some(title.to_string());
        }
        if let Some(bs) = border_style {
            pd.border_style = Some(bs.to_string());
            let base = pd.border_cell;
            let mut sy = Style::from_cell(&base);
            if style_parse(&mut sy, &base, bs).is_ok() {
                pd.border_cell.fg = sy.gc.fg;
                pd.border_cell.bg = sy.gc.bg;
            }
        }
        if let Some(st) = style {
            pd.style = Some(st.to_string());
            let base = pd.defaults;
            let mut sy = Style::from_cell(&base);
            if style_parse(&mut sy, &base, st).is_ok() {
                pd.defaults.fg = sy.gc.fg;
                pd.defaults.bg = sy.gc.bg;
            }
        }
        if lines != BoxLines::Default {
            if lines == BoxLines::None && pd.border_lines != lines {
                pd.screen.resize(pd.sx, pd.sy, true);
                pd.resize_program(core, pd.sx, pd.sy);
            } else if pd.border_lines == BoxLines::None && pd.border_lines != lines {
                pd.screen
                    .resize(pd.sx.saturating_sub(2), pd.sy.saturating_sub(2), true);
                pd.resize_program(core, pd.sx.saturating_sub(2), pd.sy.saturating_sub(2));
            }
            pd.border_lines = lines;
            seams::tty_resize(core, c);
        }
        if let Some(flags) = flags {
            pd.flags = flags;
        }
    });
    seams::redraw_client(core, c);
    Ok(())
}

/// A popup on client `c`, its program not yet started (popup_new): None if it doesn't fit.
fn new_popup(core: &mut Core, c: ClientId, spec: Spec, cb: Option<Closed>) -> Option<PopupData> {
    let place = tab_place(core, spec.session, c)?;
    let lines = match spec.lines {
        BoxLines::Default => {
            seams::box_lines_from(options::get_number(core, place, "popup-border-lines"))
        }
        l => l,
    };
    let (sx, sy) = (spec.sx, spec.sy);
    let (jx, jy) = if lines == BoxLines::None {
        if sx < 1 || sy < 1 {
            return None;
        }
        (sx, sy)
    } else {
        if sx < 3 || sy < 3 {
            return None;
        }
        (sx - 2, sy - 2)
    };
    let (tsx, tsy) = core
        .clients
        .get(&c)
        .map_or((0, 0), |cl| (cl.tty.sx, cl.tty.sy));
    if tsx < sx || tsy < sy {
        return None;
    }

    let mut border_cell = seams::option_style(core, place, "popup-border-style", None);
    if let Some(bs) = &spec.border_style {
        apply_colours(&mut border_cell, bs);
    }
    border_cell.attr = 0;
    let mut defaults = seams::option_style(core, place, "popup-style", None);
    if let Some(st) = &spec.style {
        apply_colours(&mut defaults, st);
    }
    defaults.attr = 0;

    let mut screen = Screen::new(jx, jy, 0);
    seams::set_default_cursor_from_options(core, &mut screen);
    let palette = seams::palette_from_options(core);

    core.ui.next_popup += 1;
    Some(PopupData {
        id: core.ui.next_popup,
        c,
        item: spec.item,
        flags: spec.flags,
        title: spec.title,
        style: spec.style,
        border_style: spec.border_style,
        border_cell,
        border_lines: lines,
        screen,
        defaults,
        palette,
        program: None,
        // The status of a program that never said: hung up.
        status: 128 + 1,
        cb,
        output: Vec::new(),
        md: None,
        close: false,
        px: spec.px,
        py: spec.py,
        sx,
        sy,
        ppx: spec.px,
        ppy: spec.py,
        psx: sx,
        psy: sy,
        dragging: Drag::Off,
        dx: 0,
        dy: 0,
        lx: 0,
        ly: 0,
        lb: 0,
    })
}

/// The pane the client's popup is over, plus one: what its program's programs answer as
/// (which-world).
fn over_pane(core: &Core, c: ClientId) -> u32 {
    crate::server::client::get_pane(core, c).map_or(0, |p| p.0 + 1)
}

/// Shows a popup whose program has started (popup_show).
fn show(core: &mut Core, pd: PopupData) -> u64 {
    let (id, c) = (pd.id, pd.c);
    core.ui.popups.insert(id, pd);
    seams::input_popup_start(core, id);
    crate::server::client::set_overlay(core, c, 0, Box::new(PopupOverlay(id)));
    id
}

/// Runs a program in a popup on client `c` (popup_display): the popup's number, or Err if it
/// doesn't fit or the program can't start.
pub fn display(
    core: &mut Core,
    c: ClientId,
    spec: Spec,
    run: Run,
    cb: Option<Closed>,
) -> Result<u64, ()> {
    display_with_stdio(core, c, spec, run, None, cb)
}

/// The same, the program's standard input and output piped where `stdio` says (the
/// palette's rows and pick) instead of the terminal.
pub fn display_with_stdio(
    core: &mut Core,
    c: ClientId,
    spec: Spec,
    run: Run,
    stdio: Option<ordos_platform::pty::PtyStdio>,
    cb: Option<Closed>,
) -> Result<u64, ()> {
    let session = spec.session;
    let item = spec.item;
    let mut pd = new_popup(core, c, spec, cb).ok_or(())?;
    let id = pd.id;
    let (jx, jy) = pd.inner();
    // A hook's or config file's: the global queue waits for it.
    let holds_queue = item.is_some_and(|i| seams::item_has_no_client(core, i));
    let Some(job) = seams::job_run_popup(core, id, &run, session, holds_queue, jx, jy, stdio)
    else {
        return Err(());
    };
    pd.program = Some(Program::Job(job));
    let over = over_pane(core, c);
    if over != 0 {
        seams::job_set_pane(core, job, over);
    }
    Ok(show(core, pd))
}

/// A popup whose program, `argv[0]`, stays running and draws its menus (popup_display_resident,
/// FZTA-25): the menu is `argv[1..]`, run by the copy already running, in `cwd`, with
/// `stdin` as its standard input; what it writes to its standard output reaches `cb`.
#[allow(clippy::too_many_arguments)]
pub fn display_resident(
    core: &mut Core,
    c: ClientId,
    spec: Spec,
    argv: &[String],
    cwd: Option<&str>,
    stdin: &[u8],
    cb: Option<Closed>,
) -> Result<u64, ()> {
    let (program, words) = argv.split_first().ok_or(())?;
    let spec = Spec {
        title: None,
        style: None,
        border_style: None,
        ..spec
    };
    let mut pd = new_popup(core, c, spec, cb).ok_or(())?;
    let id = pd.id;
    let (jx, jy) = pd.inner();
    let menu = with_provider(core, |p, core| {
        p.start(core, program, words, cwd, jx, jy, stdin, id)
    })
    .flatten()
    .ok_or(())?;
    pd.program = Some(Program::Resident(menu));
    let over = over_pane(core, c);
    if over != 0 {
        with_provider(core, |p, core| p.set_pane(core, menu, over));
    }
    Ok(show(core, pd))
}

/// What a popup's program wrote: parsed into its screen (popup_job_update_cb, and the
/// provider's popup_program_output).
pub fn program_output(core: &mut Core, popup: u64, bytes: &[u8]) {
    if bytes.is_empty() || !core.ui.popups.contains_key(&popup) {
        return;
    }
    seams::input_parse_popup(core, popup, bytes);
}

/// The status a program's wait status gives (WEXITSTATUS, WTERMSIG, else 0).
pub fn exit_status(wait_status: i32) -> i32 {
    let sig = wait_status & 0x7f;
    if sig == 0 {
        (wait_status >> 8) & 0xff
    } else if sig != 0x7f {
        sig
    } else {
        0
    }
}

/// A popup's program has ended (popup_job_complete_cb, and the provider's
/// popup_program_exited): the popup closes if its flags say so. `wait_status` is a wait
/// status; `output` what a resident wrote to its standard output.
pub fn program_exited(core: &mut Core, popup: u64, wait_status: i32, output: &[u8]) {
    program_ended(core, popup, exit_status(wait_status), output);
}

/// The same with the status worked out (an exit code, or the signal that ended it).
pub fn program_ended(core: &mut Core, popup: u64, status: i32, output: &[u8]) {
    let mut resident = None;
    let Some(close) = with(core, popup, |_, pd| {
        pd.status = status;
        pd.output.extend_from_slice(output);
        if let Some(Program::Resident(menu)) = pd.program.take() {
            resident = Some(menu);
        }
        pd.flags & CLOSEEXIT != 0
            || (pd.flags & CLOSEEXITZERO != 0 && pd.status == 0)
            || (pd.flags & CLOSEEXITCANCEL != 0 && (pd.status == 0 || pd.status == 130))
    }) else {
        return;
    };
    // A resident's menu that ended is still its provider's to close (resident_close): the
    // menu is forgotten and its resident, if replaced, can end; the popup holds no program now.
    if let Some(menu) = resident {
        with_provider(core, |p, core| p.stop(core, menu));
    }
    if close {
        if let Some(c) = core.ui.popups.get(&popup).map(|pd| pd.c) {
            seams::clear_overlay(core, c);
        }
    }
}

/// Edits `buf` in a popup running the `editor` option (popup_editor): `done` gets what was
/// saved, or None if the editor failed. Err if there is no editor or the file can't be made.
pub fn editor(
    core: &mut Core,
    c: ClientId,
    buf: &[u8],
    done: Box<dyn FnOnce(&mut Core, Option<Vec<u8>>)>,
) -> Result<(), ()> {
    let editor = options::get_string(core, Place::Server, "editor").to_string();
    if editor.is_empty() {
        return Err(());
    }
    let dir = std::env::temp_dir();
    let path = (0..100)
        .map(|n| dir.join(format!("tmux.{}{n:02}", std::process::id())))
        .find(|p| {
            std::fs::OpenOptions::new()
                .write(true)
                .create_new(true)
                .open(p)
                .is_ok()
        })
        .ok_or(())?;
    if std::fs::write(&path, buf).is_err() {
        let _ = std::fs::remove_file(&path);
        return Err(());
    }

    let (tsx, tsy) = core
        .clients
        .get(&c)
        .map_or((0, 0), |cl| (cl.tty.sx, cl.tty.sy));
    let sx = tsx * 9 / 10;
    let sy = tsy * 9 / 10;
    let spec = Spec {
        flags: INTERNAL | CLOSEEXIT,
        px: (tsx / 2) - (sx / 2),
        py: (tsy / 2) - (sy / 2),
        sx,
        sy,
        ..Default::default()
    };
    let run = Run {
        shell: Some(format!("{editor} {}", path.display())),
        cwd: Some(dir.display().to_string()),
        ..Default::default()
    };
    let p = path.clone();
    let cb: Closed = Box::new(move |core, status, _| {
        // A failed editor, or a file empty or unreadable, gives nothing.
        let saved = if status != 0 {
            None
        } else {
            std::fs::read(&p).ok().filter(|d| !d.is_empty())
        };
        let _ = std::fs::remove_file(&p);
        done(core, saved);
    });
    if display(core, c, spec, run, Some(cb)).is_err() {
        let _ = std::fs::remove_file(&path);
        return Err(());
    }
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn statuses() {
        assert_eq!(exit_status(0), 0);
        assert_eq!(exit_status(1 << 8), 1);
        assert_eq!(exit_status(130 << 8), 130);
        assert_eq!(exit_status(9), 9);
    }
}
