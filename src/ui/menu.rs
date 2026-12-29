//! Menus (menu.c): a list of entries drawn over a client, each with a label, a key and an
//! action. A built-in menu is built in code from live state (entry's handlers); `menu open`
//! builds one from its typed items. A menu is an overlay on its client (S6's
//! server::client::Overlay); its pick runs the entry's typed action with the state of the
//! item that opened it, or calls compiled code.

pub use super::seams::BoxLines;
use super::seams::{self, client_flags::*};
use crate::command::queue::{Item as QueueItem, Origin, Queue};
use crate::command::CmdResult;
use crate::draw::mode;
use crate::ids::ClientId;
use crate::keys::bindings::Action;
use crate::options::{self, Place as OptionPlace};
use crate::screen::style::{style_parse, Style};
use crate::screen::write::{OwnScreen, ScreenWrite, WriteTarget};
use crate::screen::{grid::DEFAULT_CELL, Cell, Screen};
use crate::server::client::{overlay_range, KeyEvent, Overlay, VisibleRanges};
use crate::server::mouse::{mouse_buttons, mouse_drag, mouse_release, mouse_wheel, MOUSE_BUTTON_1};
use crate::Core;
use ordos_platform::keys::*;

/// The menu's flags (MENU_*).
pub const NOMOUSE: u32 = 0x1;
/// Tab moves down and leaves at the bottom, Backspace leaves (a completion menu).
pub const TAB: u32 = 0x2;
/// It stays open while the mouse button is up (display-menu -O).
pub const STAYOPEN: u32 = 0x4;

pub struct MenuEntry {
    /// The label; empty for a separator.
    pub label: String,
    pub key: Option<String>,
    /// None for a separator or a label shown disabled.
    pub action: Option<Action>,
}

/// Where a menu opens (menu open's -x and -y): at the mouse, the pane (its left, or its
/// right with -x R), the tab's place on the status bar, the status line, the centre, or a
/// cell.
#[derive(Clone, Copy, Debug)]
pub enum Place {
    Mouse,
    Pane,
    PaneRight,
    StatusTab,
    StatusLine,
    Centre,
    At(u32, u32),
}

/// One line of a menu (struct menu_item): a label (None for a separator line; one starting
/// `-` is shown dimmed and can't be picked), its key and its action.
#[derive(Clone, Debug)]
pub struct Item {
    pub name: Option<String>,
    pub key: u64,
    pub action: Option<Action>,
}

impl Item {
    fn pickable(&self) -> bool {
        self.name.as_deref().is_some_and(|n| !n.starts_with('-'))
    }
}

/// A menu (struct menu): its title, lines and the widest label.
#[derive(Clone, Debug, Default)]
pub struct Menu {
    pub title: String,
    pub items: Vec<Item>,
    pub width: u32,
}

impl Menu {
    /// An empty menu (menu_create).
    pub fn new(title: &str) -> Menu {
        Menu {
            title: title.to_string(),
            items: Vec::new(),
            width: seams::format_width(title),
        }
    }

    /// Adds a line for a client `client_sx` wide (menu_add_item): None or an empty label is a
    /// separator (none first, nor two together); the key is shown at the right when it fits,
    /// and a label too long is cut with `>`.
    pub fn add(&mut self, name: Option<&str>, key: u64, action: Option<Action>, client_sx: u32) {
        let line = name.is_none_or(|n| n.is_empty());
        if line && self.items.is_empty() {
            return;
        }
        if line && self.items.last().is_some_and(|i| i.name.is_none()) {
            return;
        }
        if line {
            self.items.push(Item {
                name: None,
                key: KEYC_NONE,
                action: None,
            });
            return;
        }
        let s = name.unwrap_or("");

        let mut max_width = client_sx.wrapping_sub(4);
        let slen = s.len() as u32;
        let mut keyname = None;
        if !s.starts_with('-') && key != KEYC_UNKNOWN && key != KEYC_NONE {
            let k = crate::keys::key_name(KeyCode(key));
            let keylen = k.len() as u32 + 3;
            // The key goes in if it is shorter than a quarter of the space, or the whole
            // label and the key fit.
            if keylen <= max_width / 4 {
                max_width -= keylen;
                keyname = Some(k);
            } else if !(keylen >= max_width || slen >= max_width - keylen) {
                keyname = Some(k);
            }
        }
        let mut suffix = "";
        if slen > max_width {
            max_width = max_width.wrapping_sub(1);
            suffix = ">";
        }
        let trimmed = seams::format_trim_right(s, max_width);
        let name = match keyname {
            Some(k) => format!("{trimmed}{suffix}#[default] #[align=right]({k})"),
            None => format!("{trimmed}{suffix}"),
        };

        let mut width = seams::format_width(&name);
        if name.starts_with('-') {
            width = width.saturating_sub(1);
        }
        self.width = self.width.max(width);
        self.items.push(Item {
            name: Some(name),
            key,
            action,
        });
    }

    fn count(&self) -> u32 {
        self.items.len() as u32
    }

    fn name_at(&self, i: i32) -> Option<&str> {
        self.items.get(i as usize).and_then(|it| it.name.as_deref())
    }

    fn pickable_at(&self, i: i32) -> bool {
        self.name_at(i).is_some_and(|n| !n.starts_with('-'))
    }
}

/// A menu's answer (menu_choice_cb): the line picked and its key, or None when it closed
/// with no pick.
pub type Choice = Box<dyn FnOnce(&mut Core, ClientId, Option<(u32, u64)>)>;

/// The styles a menu overrides (display-menu's -s, -H and -S): only their colours count.
#[derive(Clone, Debug, Default)]
pub struct Styles {
    pub style: Option<String>,
    pub selected: Option<String>,
    pub border: Option<String>,
}

/// What a key did to a menu (menu_key_cb's result, before the pick runs).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum KeyResult {
    /// The menu stays; `redraw` if it changed (CLIENT_REDRAWOVERLAY).
    Keep {
        redraw: bool,
    },
    Close,
    /// The line at the choice was picked.
    Chosen,
}

/// An open menu (struct menu_data).
pub struct MenuData {
    /// The item that waits for the menu to close (display-menu's item).
    item: Option<u64>,
    pub flags: u32,
    styles: Styles,
    style_gc: Cell,
    border_style_gc: Cell,
    selected_style_gc: Cell,
    pub border_lines: BoxLines,
    /// The state its action runs with (fs and the item's event).
    origin: Option<Origin>,
    screen: Option<Screen>,
    pub px: u32,
    pub py: u32,
    pub menu: Menu,
    /// The line the cursor is on, -1 for none.
    pub choice: i32,
    cb: Option<Choice>,
}

impl MenuData {
    /// The menu's place and first choice for a client `sx` by `sy` (menu_prepare's
    /// arithmetic), None if it doesn't fit.
    #[allow(clippy::too_many_arguments)]
    pub fn new(
        menu: Menu,
        flags: u32,
        starting_choice: i32,
        px: u32,
        py: u32,
        sx: u32,
        sy: u32,
        lines: BoxLines,
    ) -> Option<MenuData> {
        let (w, h) = (menu.width + 4, menu.count() + 2);
        if sx < w || sy < h {
            return None;
        }
        let px = if px + w > sx { sx - w } else { px };
        let py = if py + h > sy { sy - h } else { py };
        let mut md = MenuData {
            item: None,
            flags,
            styles: Styles::default(),
            style_gc: DEFAULT_CELL,
            border_style_gc: DEFAULT_CELL,
            selected_style_gc: DEFAULT_CELL,
            border_lines: lines,
            origin: None,
            screen: None,
            px,
            py,
            menu,
            choice: -1,
            cb: None,
        };
        md.start_at(starting_choice);
        Some(md)
    }

    /// Without the mouse the cursor starts on a line: the first that can be picked from
    /// `starting_choice` on, or back from the last if it is past the end.
    fn start_at(&mut self, starting_choice: i32) {
        if self.flags & NOMOUSE == 0 {
            return;
        }
        let count = self.menu.count() as i32;
        if starting_choice >= count {
            let starting_choice = count - 1;
            let mut choice = starting_choice + 1;
            loop {
                if self.menu.pickable_at(choice - 1) {
                    self.choice = choice - 1;
                    break;
                }
                choice -= 1;
                if choice == 0 {
                    choice = count;
                }
                if choice == starting_choice + 1 {
                    break;
                }
            }
        } else if starting_choice >= 0 {
            let mut choice = starting_choice;
            loop {
                if self.menu.pickable_at(choice) {
                    self.choice = choice;
                    break;
                }
                choice += 1;
                if choice == count {
                    choice = 0;
                }
                if choice == starting_choice {
                    break;
                }
            }
        }
    }

    /// Its screen's mode and the cursor, on the chosen line (menu_mode_cb).
    pub fn cursor(&self) -> (i32, u32, u32) {
        let cx = self.px + 2;
        let cy = if self.choice == -1 {
            self.py
        } else {
            self.py + 1 + self.choice as u32
        };
        (self.screen.as_ref().map_or(0, |s| s.mode as i32), cx, cy)
    }

    fn not_pickable(&self, i: i32) -> bool {
        !self.menu.pickable_at(i)
    }

    /// A key or mouse event (menu_key_cb, up to `chosen`).
    pub fn key(&mut self, key: u64, m: &crate::keys::Mouse) -> KeyResult {
        let count = self.menu.count() as i32;
        let old = self.choice;

        if KeyCode(key).is_mouse() {
            if self.flags & NOMOUSE != 0 {
                if mouse_buttons(m.b) != MOUSE_BUTTON_1 {
                    return KeyResult::Close;
                }
                return KeyResult::Keep { redraw: false };
            }
            let outside = m.x < self.px
                || m.x > self.px + 4 + self.menu.width
                || m.y < self.py + 1
                || (m.y as i64) > self.py as i64 + 1 + count as i64 - 1;
            if outside {
                if self.flags & STAYOPEN == 0 {
                    // A move with no button held is not a release.
                    if mouse_release(m.b) && !mouse_drag(m.b) {
                        return KeyResult::Close;
                    }
                } else if !mouse_release(m.b) && !mouse_wheel(m.b) && !mouse_drag(m.b) {
                    return KeyResult::Close;
                }
                if self.choice != -1 {
                    self.choice = -1;
                    return KeyResult::Keep { redraw: true };
                }
                return KeyResult::Keep { redraw: false };
            }
            if self.flags & STAYOPEN == 0 {
                if mouse_release(m.b) && !mouse_drag(m.b) {
                    return KeyResult::Chosen;
                }
            } else if !mouse_wheel(m.b) && !mouse_drag(m.b) {
                return KeyResult::Chosen;
            }
            self.choice = (m.y - (self.py + 1)) as i32;
            return KeyResult::Keep {
                redraw: self.choice != old,
            };
        }

        let bare = key & !KEYC_MASK_FLAGS;
        for (i, item) in self.menu.items.iter().enumerate() {
            if !item.pickable() {
                continue;
            }
            if bare == item.key {
                self.choice = i as i32;
                return KeyResult::Chosen;
            }
        }

        let ch = |c: u8| c as u64;
        let ctrl = |c: u8| c as u64 | KEYC_CTRL;
        let up = |md: &mut MenuData| {
            let old = if old == -1 { 0 } else { old };
            loop {
                if md.choice == -1 || md.choice == 0 {
                    md.choice = count - 1;
                } else {
                    md.choice -= 1;
                }
                if !(md.not_pickable(md.choice) && md.choice != old) {
                    break;
                }
            }
            KeyResult::Keep { redraw: true }
        };
        let down = |md: &mut MenuData| {
            let old = if old == -1 { 0 } else { old };
            loop {
                if md.choice == -1 || md.choice == count - 1 {
                    md.choice = 0;
                } else {
                    md.choice += 1;
                }
                if !(md.not_pickable(md.choice) && md.choice != old) {
                    break;
                }
            }
            KeyResult::Keep { redraw: true }
        };

        match bare {
            k if k == KEYC_BTAB || k == KEYC_UP || k == ch(b'k') => up(self),
            KEYC_BSPACE if self.flags & TAB != 0 => KeyResult::Close,
            0x09 if self.flags & TAB != 0 => {
                if self.choice == count - 1 {
                    KeyResult::Close
                } else {
                    down(self)
                }
            }
            k if k == KEYC_DOWN || k == ch(b'j') => down(self),
            k if k == KEYC_PPAGE || k == ctrl(b'b') => {
                if self.choice < 6 {
                    self.choice = 0;
                } else {
                    let mut i = 5;
                    while i > 0 {
                        self.choice -= 1;
                        if self.choice != 0
                            && self
                                .menu
                                .name_at(self.choice)
                                .is_some_and(|n| !n.starts_with('-'))
                        {
                            i -= 1;
                        } else if self.choice == 0 {
                            break;
                        }
                    }
                }
                KeyResult::Keep { redraw: true }
            }
            KEYC_NPAGE => {
                if self.choice > count - 6 {
                    self.choice = count - 1;
                } else {
                    let mut i = 5;
                    while i > 0 {
                        self.choice += 1;
                        if self.choice != count - 1
                            && self
                                .menu
                                .name_at(self.choice)
                                .is_some_and(|n| !n.starts_with('-'))
                        {
                            i -= 1;
                        } else if self.choice == count - 1 {
                            break;
                        }
                    }
                }
                while self.choice > 0 && self.not_pickable(self.choice) {
                    self.choice -= 1;
                }
                KeyResult::Keep { redraw: true }
            }
            k if k == ch(b'g') || k == KEYC_HOME => {
                self.choice = 0;
                while self.choice < count - 1 && self.not_pickable(self.choice) {
                    self.choice += 1;
                }
                KeyResult::Keep { redraw: true }
            }
            k if k == ch(b'G') || k == KEYC_END => {
                self.choice = count - 1;
                while self.choice > 0 && self.not_pickable(self.choice) {
                    self.choice -= 1;
                }
                KeyResult::Keep { redraw: true }
            }
            0x0d => KeyResult::Chosen,
            k if k == 0x1b || k == ctrl(b'c') || k == ctrl(b'g') || k == ch(b'q') => {
                KeyResult::Close
            }
            _ => KeyResult::Keep { redraw: false },
        }
    }

    /// Follows the client's new size (menu_resize_cb): moved back onto it if it now hangs
    /// off.
    pub fn follow_resize(&mut self, sx: u32, sy: u32) {
        let (w, h) = (self.menu.width + 4, self.menu.count() + 2);
        if self.px + w > sx {
            self.px = sx.saturating_sub(w);
        }
        if self.py + h > sy {
            self.py = sy.saturating_sub(h);
        }
    }

    /// The menu's styles from the client's current tab's options, the menu's own colours over
    /// them (menu_reapply_styles).
    fn reapply_styles(&mut self, core: &Core, c: ClientId) {
        let Some(tab) = core
            .clients
            .get(&c)
            .and_then(|cl| cl.session)
            .and_then(|s| core.sessions.get(&s))
            .and_then(|s| s.current_tab())
        else {
            return;
        };
        let place = OptionPlace::Tab(tab);
        let session = core.clients.get(&c).and_then(|cl| cl.session);
        let wl = session
            .and_then(|s| core.sessions.get(&s))
            .and_then(|s| s.current.map(|i| (s.id, i)));
        let ft = crate::format::Tree::with_defaults(core, None, Some(c), session, wl, None);
        let with = |gc: &mut Cell, name: &str, custom: &Option<String>| {
            *gc = seams::option_style(core, place, name, Some(&ft));
            if let Some(custom) = custom {
                let mut sy = Style::from_cell(&DEFAULT_CELL);
                if style_parse(&mut sy, gc, custom).is_ok() {
                    gc.fg = sy.gc.fg;
                    gc.bg = sy.gc.bg;
                }
            }
        };
        with(&mut self.style_gc, "menu-style", &self.styles.style);
        with(
            &mut self.selected_style_gc,
            "menu-selected-style",
            &self.styles.selected,
        );
        with(
            &mut self.border_style_gc,
            "menu-border-style",
            &self.styles.border,
        );
    }

    /// Runs the pick (menu_key_cb's `chosen`): returns whether the menu closes.
    fn chosen(&mut self, core: &mut Core, c: ClientId) -> bool {
        if self.choice == -1 {
            return true;
        }
        let Some(item) = self.menu.items.get(self.choice as usize) else {
            return true;
        };
        if !item.pickable() {
            return self.flags & STAYOPEN == 0;
        }
        if let Some(cb) = self.cb.take() {
            cb(core, c, Some((self.choice as u32, item.key)));
            return true;
        }
        if let Some(action) = item.action.clone() {
            let origin = self.origin.clone().unwrap_or_default();
            Queue::run_actions(core, Some(c), origin, vec![action]);
        }
        true
    }
}

impl Overlay for MenuData {
    fn has_check(&self) -> bool {
        true
    }
    /// The parts of a row the menu leaves visible (menu_check_cb).
    fn check(&self, _: &Core, _: ClientId, px: u32, py: u32, nx: u32) -> VisibleRanges {
        overlay_range(
            self.px,
            self.py,
            self.menu.width + 4,
            self.menu.count() + 2,
            px,
            py,
            nx,
        )
    }
    fn has_mode(&self) -> bool {
        true
    }
    /// The menu's cursor, on its line (menu_mode_cb).
    fn mode(&mut self, _: &mut Core, _: ClientId) -> Option<(i32, u32, u32)> {
        Some(self.cursor())
    }
    /// Draws it (menu_draw_cb).
    fn draw(&mut self, core: &mut Core, c: ClientId) {
        self.reapply_styles(core, c);
        let Some(mut s) = self.screen.take() else {
            return;
        };
        let (w, h) = (self.menu.width + 4, self.menu.count() + 2);
        let items: Vec<Option<&str>> = self.menu.items.iter().map(|i| i.name.as_deref()).collect();
        let title = (!self.menu.title.is_empty()).then_some(self.menu.title.as_str());
        let mut draw =
            |w: &mut ScreenWrite, h: &mut dyn WriteTarget, gc: &Cell, width: u32, text: &str| {
                seams::format_draw(w, h, gc, width, text, None);
            };
        ScreenWrite::with(&mut OwnScreen(&mut s), |wr, t| {
            wr.clear_screen(t, 8);
            if self.border_lines != BoxLines::None {
                wr.draw_box(
                    t,
                    w,
                    h,
                    self.border_lines,
                    Some(&self.border_style_gc),
                    title,
                    Some(&mut draw),
                );
            }
            wr.menu(
                t,
                &items,
                self.menu.width,
                title,
                self.choice,
                self.border_lines,
                &self.style_gc,
                Some(&self.border_style_gc),
                &self.selected_style_gc,
                &mut draw,
            );
        });
        for i in 0..h {
            seams::draw_line(core, c, &s, 0, i, w, self.px, self.py + i);
        }
        self.screen = Some(s);
    }
    fn key(&mut self, core: &mut Core, c: ClientId, event: &KeyEvent) -> i32 {
        match MenuData::key(self, event.key, &event.m) {
            KeyResult::Keep { redraw } => {
                if redraw {
                    if let Some(cl) = core.clients.get_mut(&c) {
                        cl.flags |= CLIENT_REDRAWOVERLAY;
                    }
                }
                0
            }
            KeyResult::Close => 1,
            KeyResult::Chosen => {
                if self.chosen(core, c) {
                    1
                } else {
                    0
                }
            }
        }
    }
    fn has_resize(&self) -> bool {
        true
    }
    fn resize(&mut self, core: &mut Core, c: ClientId) {
        let (sx, sy) = core
            .clients
            .get(&c)
            .map_or((0, 0), |cl| (cl.tty.sx, cl.tty.sy));
        self.follow_resize(sx, sy);
    }
    /// It closed (menu_free_cb): the waiting item goes on, and an answer that wasn't given
    /// is told there was none.
    fn free(&mut self, core: &mut Core, c: ClientId) {
        if let Some(id) = self.item.take() {
            Queue::continue_item(core, id);
        }
        if let Some(cb) = self.cb.take() {
            cb(core, c, None);
        }
    }
}

/// Shows a menu on client `c` at `px`,`py` (menu_display): its pick runs the line's action
/// with `origin`, or `cb` is told it. `item` waits until it closes. Err if it doesn't fit.
#[allow(clippy::too_many_arguments)]
pub fn display(
    core: &mut Core,
    c: ClientId,
    menu: Menu,
    flags: u32,
    starting_choice: i32,
    item: Option<u64>,
    px: u32,
    py: u32,
    lines: BoxLines,
    styles: Styles,
    origin: Option<Origin>,
    cb: Option<Choice>,
) -> Result<(), ()> {
    let Some(mut md) = prepare(core, c, menu, flags, starting_choice, px, py, lines) else {
        return Err(());
    };
    md.item = item;
    md.styles = styles;
    md.origin = origin;
    md.cb = cb;
    crate::server::client::set_overlay(core, c, 0, Box::new(md));
    Ok(())
}

/// An open menu for client `c`, not yet shown (menu_prepare): placed on it, with its screen.
/// None if it doesn't fit.
#[allow(clippy::too_many_arguments)]
pub fn prepare(
    core: &Core,
    c: ClientId,
    menu: Menu,
    flags: u32,
    starting_choice: i32,
    px: u32,
    py: u32,
    lines: BoxLines,
) -> Option<MenuData> {
    let (sx, sy) = core
        .clients
        .get(&c)
        .map_or((0, 0), |cl| (cl.tty.sx, cl.tty.sy));
    let lines = match lines {
        BoxLines::Default => current_tab_place(core, c).map_or(BoxLines::Default, |p| {
            seams::box_lines_from(options::get_number(core, p, "menu-border-lines"))
        }),
        l => l,
    };
    let mut md = MenuData::new(menu, flags, starting_choice, px, py, sx, sy, lines)?;
    let (w, h) = (md.menu.width + 4, md.menu.count() + 2);
    let mut screen = Screen::new(w, h, 0);
    if flags & NOMOUSE == 0 {
        screen.mode |= (mode::MOUSE_ALL | mode::MOUSE_BUTTON) as u32;
    }
    screen.mode &= !(mode::CURSOR as u32);
    md.screen = Some(screen);
    Some(md)
}

fn current_tab_place(core: &Core, c: ClientId) -> Option<OptionPlace> {
    let s = core.clients.get(&c)?.session?;
    Some(OptionPlace::Tab(core.sessions.get(&s)?.current_tab()?))
}

/// A menu's place from typed positions (cmd_display_menu_get_pos, with what were the
/// `#{popup_*}` formats worked out directly): `w` by `h` on client `c`, its target pane and
/// tab index, the event's mouse. None if it is bigger than the client.
pub fn position(
    core: &Core,
    c: ClientId,
    pane: Option<crate::ids::PaneId>,
    tab_index: Option<u32>,
    mouse: Option<&crate::keys::Mouse>,
    x: Place,
    y: Place,
    w: u32,
    h: u32,
) -> Option<(u32, u32)> {
    let cl = core.clients.get(&c)?;
    let (tsx, tsy) = (cl.tty.sx as i64, cl.tty.sy as i64);
    let (w, h) = (w as i64, h as i64);
    if w > tsx || h > tsy {
        return None;
    }
    let mouse = mouse.filter(|m| m.valid);

    let mut top = super::status::at_line(core, c) as i64;
    let mut tab_status_x = None;
    let mut tab_status_y = None;
    let mut status_line_y = None;
    if top != -1 {
        let lines = super::status::line_size(core, c) as i64;
        top = if top == 0 { lines } else { 0 };
        let position = cl.session.map_or(0, |s| {
            options::get_number(core, OptionPlace::Session(s), "status-position")
        });
        if let (Some(st), Some(idx)) = (core.ui.clients.get(&c), tab_index) {
            'found: for (line, entry) in st.entries.iter().enumerate().take(lines as usize) {
                for sr in &entry.ranges {
                    if sr.kind == crate::screen::style::StyleRangeType::Window && sr.argument == idx
                    {
                        tab_status_x = Some(sr.start as i64);
                        tab_status_y = Some(if position == 0 {
                            line as i64 + 1 + h
                        } else {
                            tsy - lines + line as i64
                        });
                        break 'found;
                    }
                }
            }
        }
        status_line_y = Some(if position == 0 {
            lines + h
        } else {
            tsy - lines
        });
    } else {
        top = 0;
    }

    let centre_x = ((tsx - 1) / 2 - w / 2).max(0);
    let centre_y = {
        let n = (tsy - 1) / 2 + h / 2;
        if n >= tsy {
            tsy - h
        } else {
            n
        }
    };

    let mouse_centre_x = mouse.map(|m| (m.x as i64 - w / 2).max(0));
    let mouse_top = mouse.map(|m| {
        let n = m.y as i64 + h;
        if n >= tsy {
            tsy - 1
        } else {
            n
        }
    });

    let wp = pane.and_then(|p| core.panes.get(&p));
    let (ox, oy, _, _) = if wp.is_some() {
        seams::window_offset(core, c)
    } else {
        (0, 0, 0, 0)
    };
    let (ox, oy) = (ox as i64, oy as i64);
    let pane_left = wp.map(|wp| wp.xoff as i64 - ox);
    let pane_right = wp.map(|wp| (wp.xoff as i64 + wp.sx as i64 - ox - w).max(0));
    let pane_bottom = wp.map(|wp| top + wp.yoff as i64 + wp.sy as i64 - oy);

    // A value the C's format had no number for expands empty, which strtol reads as 0.
    let mut n = match x {
        Place::Centre => centre_x,
        Place::PaneRight => pane_right.unwrap_or(0),
        Place::Pane => pane_left.unwrap_or(0),
        Place::Mouse => mouse_centre_x.unwrap_or(0),
        Place::StatusTab => tab_status_x.unwrap_or(0),
        Place::StatusLine => centre_x,
        Place::At(x, _) => x as i64,
    };
    if n + w >= tsx {
        n = tsx - w;
    } else if n < 0 {
        n = 0;
    }
    let px = n as u32;

    let mut n = match y {
        Place::Centre => centre_y,
        Place::Pane | Place::PaneRight => pane_bottom.unwrap_or(0),
        Place::Mouse => mouse_top.unwrap_or(0),
        Place::StatusLine => status_line_y.unwrap_or(0),
        Place::StatusTab => tab_status_y.unwrap_or(0),
        Place::At(_, y) => y as i64,
    };
    if n < h {
        n = 0;
    } else {
        n -= h;
    }
    if n + h >= tsy {
        n = tsy - h;
    } else if n < 0 {
        n = 0;
    }
    Some((px, n as u32))
}

/// The lines of a built-in menu, for a client `sx` wide: a separator for an empty label, a
/// dimmed line for one with no action.
fn build(title: &str, entries: Vec<MenuEntry>, sx: u32) -> Menu {
    let mut m = Menu::new(title);
    for e in entries {
        if e.label.is_empty() {
            m.add(None, KEYC_NONE, None, sx);
            continue;
        }
        let key = e
            .key
            .as_deref()
            .and_then(crate::keys::key_from_name)
            .map_or(KEYC_NONE, |k| k.0);
        let label = if e.action.is_none() && !e.label.starts_with('-') {
            format!("-{}", e.label)
        } else {
            e.label
        };
        m.add(Some(&label), key, e.action, sx);
    }
    m
}

/// Opens `entries` on the item's client, over its target pane, titled `title`
/// (display-menu): the item waits until the menu closes, and a pick runs its entry's action
/// with the item's state. Nothing if the client already has a menu or popup, the menu has
/// no lines, or it doesn't fit.
pub fn open(
    core: &mut Core,
    item: &QueueItem,
    title: &str,
    x: Place,
    y: Place,
    entries: Vec<MenuEntry>,
) -> CmdResult {
    let Some(c) = item.target_client.or(item.client) else {
        return CmdResult::Error;
    };
    let Some(cl) = core.clients.get(&c) else {
        return CmdResult::Error;
    };
    if cl.overlay.is_some() {
        return CmdResult::Normal;
    }
    let sx = cl.tty.sx;
    let menu = build(title, entries, sx);
    if menu.items.is_empty() {
        return CmdResult::Normal;
    }

    let mouse = item.event.as_ref().and_then(|e| e.mouse);
    let target = item.target;
    let tab_index = target.idx.or(target.tab_index);
    let Some((px, py)) = position(
        core,
        c,
        target.pane.or(item.current.pane),
        tab_index,
        mouse.as_ref(),
        x,
        y,
        menu.width + 4,
        menu.count() + 2,
    ) else {
        return CmdResult::Normal;
    };

    let flags = if mouse.is_some_and(|m| m.valid) {
        0
    } else {
        NOMOUSE
    };
    let mut origin = item.origin(core);
    if target.session.is_some() {
        origin.current = target;
    }
    match display(
        core,
        c,
        menu,
        flags,
        0,
        Some(item.id),
        px,
        py,
        BoxLines::Default,
        Styles::default(),
        Some(origin),
        None,
    ) {
        Ok(()) => CmdResult::Wait,
        Err(()) => CmdResult::Normal,
    }
}

/// A centred menu whose pick goes to compiled code (client_menu): each line a label (None a
/// separator, `-text` not pickable) and a key; `choice` gets the line picked (None for
/// none) and its key once it closes. Err if the client isn't there or the menu doesn't fit.
pub fn centred(
    core: &mut Core,
    c: ClientId,
    title: &str,
    lines: Vec<(Option<String>, Option<String>)>,
    choice: Box<dyn FnOnce(&mut Core, Option<u32>, u64)>,
) -> Result<(), ()> {
    let Some(cl) = core.clients.get(&c) else {
        return Err(());
    };
    let (sx, sy) = (cl.tty.sx, cl.tty.sy);
    let mut m = Menu::new(title);
    for (name, key) in lines {
        let key = key
            .as_deref()
            .and_then(crate::keys::key_from_name)
            .map_or(KEYC_NONE, |k| k.0);
        m.add(name.as_deref(), key, None, sx);
    }
    let (w, h) = (m.width + 4, m.count() + 2);
    let px = if sx > w { (sx - w) / 2 } else { 0 };
    let py = if sy > h { (sy - h) / 2 } else { 0 };
    let cb: Choice = Box::new(move |core, _, picked| match picked {
        Some((idx, key)) => choice(core, Some(idx), key),
        None => choice(core, None, KEYC_NONE),
    });
    display(
        core,
        c,
        m,
        0,
        0,
        None,
        px,
        py,
        BoxLines::Default,
        Styles::default(),
        None,
        Some(cb),
    )
}

/// A centred menu whose answer is compiled code (the move's notice, R5): `on_answer` gets the
/// entry picked, or None, and its key. Entries' actions are not run.
pub fn ask(
    core: &mut Core,
    c: ClientId,
    title: &str,
    items: Vec<MenuEntry>,
    on_answer: fn(&mut Core, Option<usize>, u64),
) -> Result<(), ()> {
    let lines = items
        .into_iter()
        .map(|e| {
            let name = if e.label.is_empty() {
                None
            } else {
                Some(e.label)
            };
            (name, e.key)
        })
        .collect();
    centred(
        core,
        c,
        title,
        lines,
        Box::new(move |core, idx, key| on_answer(core, idx.map(|i| i as usize), key)),
    )
}

/// A built-in menu centred on client `c` with no command item (S10's session-set offer): a
/// pick runs its entry's action for the client, and a menu closed without one calls
/// `closed`. Err if the client isn't there or the menu doesn't fit.
pub fn show(
    core: &mut Core,
    c: ClientId,
    title: &str,
    entries: Vec<MenuEntry>,
    closed: fn(&mut Core, ClientId),
) -> Result<(), ()> {
    let Some(cl) = core.clients.get(&c) else {
        return Err(());
    };
    let (sx, sy) = (cl.tty.sx, cl.tty.sy);
    let m = build(title, entries, sx);
    let actions: Vec<Option<Action>> = m.items.iter().map(|i| i.action.clone()).collect();
    let (w, h) = (m.width + 4, m.count() + 2);
    let px = if sx > w { (sx - w) / 2 } else { 0 };
    let py = if sy > h { (sy - h) / 2 } else { 0 };
    let cb: Choice = Box::new(move |core, c, picked| match picked {
        Some((idx, _)) => {
            if let Some(Some(action)) = actions.get(idx as usize) {
                Queue::run_actions(core, Some(c), Origin::default(), vec![action.clone()]);
            }
        }
        None => closed(core, c),
    });
    display(
        core,
        c,
        m,
        0,
        0,
        None,
        px,
        py,
        BoxLines::Default,
        Styles::default(),
        None,
        Some(cb),
    )
}

#[cfg(test)]
mod tests {
    use super::*;

    fn menu(names: &[Option<&str>]) -> Menu {
        Menu {
            title: String::new(),
            items: names
                .iter()
                .enumerate()
                .map(|(i, n)| Item {
                    name: n.map(str::to_string),
                    key: if n.is_some() {
                        b'a' as u64 + i as u64
                    } else {
                        KEYC_NONE
                    },
                    action: None,
                })
                .collect(),
            width: 10,
        }
    }

    fn data(m: Menu, flags: u32, start: i32) -> MenuData {
        MenuData::new(m, flags, start, 0, 0, 80, 24, BoxLines::Single).unwrap()
    }

    fn no_mouse() -> crate::keys::Mouse {
        crate::keys::Mouse::default()
    }

    #[test]
    fn placement() {
        let m = menu(&[Some("one"), Some("two")]);
        assert!(MenuData::new(m.clone(), 0, 0, 0, 0, 13, 24, BoxLines::Single).is_none());
        assert!(MenuData::new(m.clone(), 0, 0, 0, 0, 80, 3, BoxLines::Single).is_none());
        let md = MenuData::new(m.clone(), 0, 0, 75, 23, 80, 24, BoxLines::Single).unwrap();
        assert_eq!((md.px, md.py), (66, 20));
        let mut md = MenuData::new(m, 0, 0, 66, 20, 80, 24, BoxLines::Single).unwrap();
        md.follow_resize(40, 10);
        assert_eq!((md.px, md.py), (26, 6));
        md.follow_resize(5, 2);
        assert_eq!((md.px, md.py), (0, 0));
    }

    #[test]
    fn starting_choice_skips_lines_that_cant_be_picked() {
        let names = [Some("-off"), None, Some("two"), Some("three")];
        assert_eq!(data(menu(&names), 0, 0).choice, -1);
        assert_eq!(data(menu(&names), NOMOUSE, 0).choice, 2);
        assert_eq!(data(menu(&names), NOMOUSE, 9).choice, 3);
        assert_eq!(data(menu(&names), NOMOUSE, -1).choice, -1);
        let names = [Some("one"), Some("-off")];
        assert_eq!(data(menu(&names), NOMOUSE, 1).choice, 0);
    }

    #[test]
    fn keys_move_and_pick() {
        let names = [Some("one"), None, Some("-off"), Some("four")];
        let mut md = data(menu(&names), NOMOUSE, 0);
        assert_eq!(md.choice, 0);
        assert_eq!(
            md.key(KEYC_DOWN, &no_mouse()),
            KeyResult::Keep { redraw: true }
        );
        assert_eq!(md.choice, 3);
        assert_eq!(
            md.key(b'j' as u64, &no_mouse()),
            KeyResult::Keep { redraw: true }
        );
        assert_eq!(md.choice, 0);
        assert_eq!(
            md.key(KEYC_UP, &no_mouse()),
            KeyResult::Keep { redraw: true }
        );
        assert_eq!(md.choice, 3);
        assert_eq!(
            md.key(b'g' as u64, &no_mouse()),
            KeyResult::Keep { redraw: true }
        );
        assert_eq!(md.choice, 0);
        assert_eq!(
            md.key(KEYC_END, &no_mouse()),
            KeyResult::Keep { redraw: true }
        );
        assert_eq!(md.choice, 3);
        assert_eq!(md.key(b'\r' as u64, &no_mouse()), KeyResult::Chosen);
        // A line's own key picks it; a dimmed line's doesn't.
        assert_eq!(md.key(b'a' as u64, &no_mouse()), KeyResult::Chosen);
        assert_eq!(md.choice, 0);
        assert_eq!(
            md.key(b'c' as u64, &no_mouse()),
            KeyResult::Keep { redraw: false }
        );
        assert_eq!(md.key(0x1b, &no_mouse()), KeyResult::Close);
        assert_eq!(md.key(b'q' as u64, &no_mouse()), KeyResult::Close);
        // Tab and Backspace only in a completion menu.
        assert_eq!(
            md.key(KEYC_BSPACE, &no_mouse()),
            KeyResult::Keep { redraw: false }
        );
        let mut md = data(menu(&names), NOMOUSE | TAB, 3);
        assert_eq!(md.key(0x09, &no_mouse()), KeyResult::Close);
        assert_eq!(md.key(KEYC_BSPACE, &no_mouse()), KeyResult::Close);
    }

    #[test]
    fn the_mouse() {
        let names = [Some("one"), Some("two"), Some("three")];
        let mut md = MenuData::new(menu(&names), 0, 0, 10, 5, 80, 24, BoxLines::Single).unwrap();
        let at = |x, y, b| crate::keys::Mouse {
            valid: true,
            x,
            y,
            b,
            ..Default::default()
        };
        // Moving over a line with a button held selects it.
        assert_eq!(
            md.key(KEYC_MOUSEDRAG1_PANE, &at(12, 7, 32)),
            KeyResult::Keep { redraw: true }
        );
        assert_eq!(md.choice, 1);
        // Releasing on it picks it.
        assert_eq!(md.key(KEYC_MOUSEUP1_PANE, &at(12, 7, 3)), KeyResult::Chosen);
        // Outside, a release closes it; a drag only clears the choice.
        assert_eq!(
            md.key(KEYC_MOUSEDRAG1_PANE, &at(40, 7, 32)),
            KeyResult::Keep { redraw: true }
        );
        assert_eq!(md.choice, -1);
        assert_eq!(md.key(KEYC_MOUSEUP1_PANE, &at(40, 7, 3)), KeyResult::Close);
        // Without the mouse, the first button keeps it and others close it.
        let mut md = data(menu(&names), NOMOUSE, 0);
        assert_eq!(
            md.key(KEYC_MOUSEDOWN1_PANE, &at(0, 0, 0)),
            KeyResult::Keep { redraw: false }
        );
        assert_eq!(md.key(KEYC_MOUSEDOWN3_PANE, &at(0, 0, 2)), KeyResult::Close);
    }

    #[test]
    fn pages() {
        let names: Vec<Option<&str>> = vec![Some("x"); 20];
        let mut md = data(menu(&names), NOMOUSE, 0);
        md.key(KEYC_NPAGE, &no_mouse());
        assert_eq!(md.choice, 5);
        md.key(KEYC_NPAGE, &no_mouse());
        assert_eq!(md.choice, 10);
        md.key(KEYC_PPAGE, &no_mouse());
        assert_eq!(md.choice, 5);
        md.key(KEYC_PPAGE, &no_mouse());
        assert_eq!(md.choice, 0);
        md.choice = 17;
        md.key(KEYC_NPAGE, &no_mouse());
        assert_eq!(md.choice, 19);
    }
}
