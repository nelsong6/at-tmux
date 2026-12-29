//! Drawing a client's screen (screen-redraw.c): the borders between panes, the panes, their
//! status lines and scrollbars, the status line and the overlay. Which cell is which part of
//! a border is worked out from a [`Geometry`] of the client's tab, so it is pure and tested;
//! the drawing goes through the terminal (S9).

use super::seams::{self, client_flags::*};
use super::status;
use crate::ids::{ClientId, PaneId};
use crate::options::{self, Place};
use crate::screen::colour::attr;
use crate::screen::grid::DEFAULT_CELL;
use crate::screen::utf8::Utf8Data;
use crate::screen::write::{cell_type::*, OwnScreen, ScreenWrite, CELL_BORDERS, SIMPLE_BORDERS};
use crate::screen::{Cell, Screen};
use crate::Core;

/// `pane-border-status` (PANE_STATUS_*).
pub const PANE_STATUS_OFF: u32 = 0;
pub const PANE_STATUS_TOP: u32 = 1;
pub const PANE_STATUS_BOTTOM: u32 = 2;
/// `pane-scrollbars` (PANE_SCROLLBARS_*).
pub const PANE_SCROLLBARS_OFF: u32 = 0;
pub const PANE_SCROLLBARS_MODAL: u32 = 1;
pub const PANE_SCROLLBARS_ALWAYS: u32 = 2;
/// `pane-scrollbars-position`.
pub const PANE_SCROLLBARS_RIGHT: u32 = 0;
pub const PANE_SCROLLBARS_LEFT: u32 = 1;
/// `pane-border-indicators` (PANE_BORDER_*).
pub const PANE_BORDER_OFF: i64 = 0;
pub const PANE_BORDER_COLOUR: i64 = 1;
pub const PANE_BORDER_ARROWS: i64 = 2;
pub const PANE_BORDER_BOTH: i64 = 3;
/// `pane-border-lines` (enum pane_lines).
pub const PANE_LINES_SINGLE: u32 = 0;
pub const PANE_LINES_DOUBLE: u32 = 1;
pub const PANE_LINES_HEAVY: u32 = 2;
pub const PANE_LINES_SIMPLE: u32 = 3;
pub const PANE_LINES_NUMBER: u32 = 4;
pub const PANE_LINES_SPACES: u32 = 5;

const START_ISOLATE: &[u8] = b"\xe2\x81\xa6";
const END_ISOLATE: &[u8] = b"\xe2\x81\xa9";
/// The arrow a border shows by its pane (BORDER_MARKERS), by [`Border`].
const BORDER_MARKERS: &[u8; 6] = b"  +,.-";

/// Where a cell is beside a pane (enum screen_redraw_border_type).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Border {
    Outside = 0,
    Inside,
    Left,
    Right,
    Top,
    Bottom,
}

/// A pane as the borders see it.
#[derive(Clone, Debug)]
pub struct PaneGeom {
    pub id: PaneId,
    pub xoff: u32,
    pub yoff: u32,
    pub sx: u32,
    pub sy: u32,
    /// window_pane_visible: every pane, or only the active one of a zoomed tab.
    pub visible: bool,
    /// window_pane_show_scrollbar.
    pub scrollbar: bool,
    /// Its scrollbar's width and padding (wp->scrollbar_style).
    pub sb_width: u32,
    pub sb_pad: u32,
    /// The width its pane status line was last drawn at.
    pub status_size: u32,
}

impl PaneGeom {
    /// The scrollbar's width and padding if it shows, else 0.
    fn sb_w(&self) -> u32 {
        if self.scrollbar {
            self.sb_width + self.sb_pad
        } else {
            0
        }
    }
}

/// A client's tab as the borders see it (screen_redraw_ctx with the window).
#[derive(Clone, Debug, Default)]
pub struct Geometry {
    pub sx: u32,
    pub sy: u32,
    /// In the tab's order.
    pub panes: Vec<PaneGeom>,
    /// The client's pane (server_client_get_pane), an index into `panes`.
    pub active: usize,
    pub pane_status: u32,
    pub pane_scrollbars: u32,
    pub pane_scrollbars_pos: u32,
    /// `pane-border-indicators`.
    pub indicators: i64,
}

impl Geometry {
    /// Whether the tab has just two panes, side by side (`direction` 0) or one above the
    /// other (1) (screen_redraw_two_panes).
    pub fn two_panes(&self, direction: u32) -> bool {
        let Some(wp) = self.panes.get(1) else {
            return false;
        };
        if self.panes.len() > 2 {
            return false;
        }
        if direction == 0 && wp.xoff == 0 {
            return false;
        }
        if direction == 1 && wp.yoff == 0 {
            return false;
        }
        true
    }

    /// Where a cell is beside pane `wp` (screen_redraw_pane_border). Arithmetic wraps as the
    /// C's unsigned does.
    pub fn pane_border(&self, wp: &PaneGeom, px: u32, py: u32) -> Border {
        let ex = wp.xoff.wrapping_add(wp.sx);
        let ey = wp.yoff.wrapping_add(wp.sy);
        let pane_status = self.pane_status;
        let sb_pos = if self.pane_scrollbars != 0 {
            self.pane_scrollbars_pos
        } else {
            0
        };

        // Inside the pane.
        if px >= wp.xoff && px < ex && py >= wp.yoff && py < ey {
            return Border::Inside;
        }

        // The pane indicator.
        let (hsplit, vsplit) = match self.indicators {
            PANE_BORDER_COLOUR | PANE_BORDER_BOTH => (self.two_panes(0), self.two_panes(1)),
            _ => (false, false),
        };

        let sb_w = wp.sb_w();

        // Left and right borders: the wp->sy / 2 test colours only half the active pane's
        // border when there are two panes.
        if (wp.yoff == 0 || py >= wp.yoff.wrapping_sub(1)) && py <= ey {
            if sb_pos == PANE_SCROLLBARS_LEFT {
                if wp.xoff.wrapping_sub(sb_w) == 0
                    && px == wp.sx.wrapping_add(sb_w)
                    && (!hsplit || py <= wp.sy / 2)
                {
                    return Border::Right;
                }
                if wp.xoff.wrapping_sub(sb_w) != 0 {
                    if px == wp.xoff.wrapping_sub(sb_w).wrapping_sub(1)
                        && (!hsplit || py > wp.sy / 2)
                    {
                        return Border::Left;
                    }
                    if px
                        == wp
                            .xoff
                            .wrapping_add(wp.sx)
                            .wrapping_add(sb_w)
                            .wrapping_sub(1)
                    {
                        return Border::Right;
                    }
                }
            } else {
                if wp.xoff == 0 && px == wp.sx.wrapping_add(sb_w) && (!hsplit || py <= wp.sy / 2) {
                    return Border::Right;
                }
                if wp.xoff != 0 {
                    if px == wp.xoff - 1 && (!hsplit || py > wp.sy / 2) {
                        return Border::Left;
                    }
                    if px == wp.xoff.wrapping_add(wp.sx).wrapping_add(sb_w) {
                        return Border::Right;
                    }
                }
            }
        }

        // Top and bottom borders.
        if vsplit && pane_status == PANE_STATUS_OFF && sb_w == 0 {
            if wp.yoff == 0 && py == ey && px <= wp.sx / 2 {
                return Border::Bottom;
            }
            if wp.yoff != 0 && py == wp.yoff - 1 && px > wp.sx / 2 {
                return Border::Top;
            }
        } else if sb_pos == PANE_SCROLLBARS_LEFT {
            if (wp.xoff.wrapping_sub(sb_w) == 0 || px >= wp.xoff.wrapping_sub(sb_w))
                && (px <= ex || (sb_w != 0 && px < ex.wrapping_add(sb_w)))
            {
                if wp.yoff != 0 && py == wp.yoff - 1 {
                    return Border::Top;
                }
                if py == ey {
                    return Border::Bottom;
                }
            }
        } else if (wp.xoff == 0 || px >= wp.xoff)
            && (px <= ex || (sb_w != 0 && px < ex.wrapping_add(sb_w)))
        {
            if pane_status != PANE_STATUS_BOTTOM && wp.yoff != 0 && py == wp.yoff - 1 {
                return Border::Top;
            }
            if pane_status != PANE_STATUS_TOP && py == ey {
                return Border::Bottom;
            }
        }

        Border::Outside
    }

    /// Whether a cell is on a border (screen_redraw_cell_border).
    pub fn cell_border(&self, px: u32, py: u32) -> bool {
        let mut sy = self.sy;
        if self.pane_status == PANE_STATUS_BOTTOM {
            sy = sy.wrapping_sub(1);
        }
        // Outside the tab, or on its edge.
        if px > self.sx || py > sy {
            return false;
        }
        if px == self.sx || py == sy {
            return true;
        }
        for wp in self.panes.iter().filter(|wp| wp.visible) {
            match self.pane_border(wp, px, py) {
                Border::Inside => return false,
                Border::Outside => {}
                _ => return true,
            }
        }
        false
    }

    /// What kind of border cell this is, from which of the cells around it are borders
    /// (screen_redraw_type_of_cell).
    pub fn type_of_cell(&self, px: u32, py: u32) -> usize {
        let pane_status = self.pane_status;
        let sx = self.sx;
        let mut sy = self.sy;
        if pane_status == PANE_STATUS_BOTTOM {
            sy = sy.wrapping_sub(1);
        }
        if px > sx || py > sy {
            return OUTSIDE;
        }

        // Left (8), right (4), top (2) and bottom (1) neighbours that are borders.
        let mut borders = 0;
        if px == 0 || self.cell_border(px - 1, py) {
            borders |= 8;
        }
        if px <= sx && self.cell_border(px + 1, py) {
            borders |= 4;
        }
        if pane_status == PANE_STATUS_TOP {
            if py != 0 && self.cell_border(px, py - 1) {
                borders |= 2;
            }
            if self.cell_border(px, py + 1) {
                borders |= 1;
            }
        } else if pane_status == PANE_STATUS_BOTTOM {
            if py == 0 || self.cell_border(px, py - 1) {
                borders |= 2;
            }
            if py != sy && self.cell_border(px, py + 1) {
                borders |= 1;
            }
        } else {
            if py == 0 || self.cell_border(px, py - 1) {
                borders |= 2;
            }
            if self.cell_border(px, py + 1) {
                borders |= 1;
            }
        }

        // One bit alone makes no border.
        match borders {
            15 => JOIN,
            14 => BOTTOMJOIN,
            13 => TOPJOIN,
            12 => LEFTRIGHT,
            11 => RIGHTJOIN,
            10 => BOTTOMRIGHT,
            9 => TOPRIGHT,
            7 => LEFTJOIN,
            6 => BOTTOMLEFT,
            5 => TOPLEFT,
            3 => TOPBOTTOM,
            _ => OUTSIDE,
        }
    }

    /// The panes in order from the client's, round to the one before it.
    fn from_active(&self) -> impl Iterator<Item = (usize, &PaneGeom)> {
        let n = self.panes.len();
        (0..n).map(move |i| {
            let i = (self.active + i) % n;
            (i, &self.panes[i])
        })
    }

    /// What a cell is (screen_redraw_check_cell): inside a pane, its scrollbar, a border of
    /// some kind or outside; and the last visible pane looked at.
    pub fn check_cell(&self, px: u32, py: u32) -> (usize, Option<usize>) {
        let pane_status = self.pane_status;
        let (sx, sy) = (self.sx, self.sy);

        if px > sx || py > sy {
            return (OUTSIDE, None);
        }
        if px == sx || py == sy {
            return (self.type_of_cell(px, py), None);
        }

        if pane_status != PANE_STATUS_OFF {
            for (_, wp) in self.from_active().filter(|(_, wp)| wp.visible) {
                // The C adds the tab's height here, not the pane's.
                let line = if pane_status == PANE_STATUS_TOP {
                    wp.yoff.wrapping_sub(1)
                } else {
                    wp.yoff.wrapping_add(sy)
                };
                let right = (wp.xoff + 2 + wp.status_size).wrapping_sub(1);
                if py == line && px >= wp.xoff + 2 && px <= right {
                    return (INSIDE, None);
                }
            }
        }

        let mut last = None;
        for (i, wp) in self.from_active().filter(|(_, wp)| wp.visible) {
            last = Some(i);

            if wp.scrollbar {
                let line = if pane_status == PANE_STATUS_TOP {
                    wp.yoff.wrapping_sub(1)
                } else {
                    wp.yoff + wp.sy
                };
                let sb_w = wp.sb_width + wp.sb_pad;
                // Could py be in a scrollbar: 0 to sy at the top, else yoff to yoff + sy.
                if (pane_status != 0 && py != line)
                    || (wp.yoff == 0 && py < wp.sy)
                    || (py >= wp.yoff && py < wp.yoff + wp.sy)
                {
                    let right = self.pane_scrollbars_pos == PANE_SCROLLBARS_RIGHT
                        && px >= wp.xoff + wp.sx
                        && px < wp.xoff + wp.sx + sb_w;
                    let left = self.pane_scrollbars_pos == PANE_SCROLLBARS_LEFT
                        && px >= wp.xoff.wrapping_sub(sb_w)
                        && px < wp.xoff;
                    if right || left {
                        return (SCROLLBAR, last);
                    }
                }
            }

            match self.pane_border(wp, px, py) {
                Border::Inside => return (INSIDE, last),
                Border::Outside => continue,
                _ => return (self.type_of_cell(px, py), last),
            }
        }
        (OUTSIDE, last)
    }

    /// Whether a cell is a border of pane `wp` (screen_redraw_check_is).
    pub fn check_is(&self, px: u32, py: u32, wp: &PaneGeom) -> bool {
        !matches!(
            self.pane_border(wp, px, py),
            Border::Inside | Border::Outside
        )
    }
}

/// A border cell's character (screen_redraw_border_set): the tab's fill character outside
/// the panes, else as `pane-border-lines` says (`number` shows the pane's index).
fn border_set(
    fill: Option<&Utf8Data>,
    pane_index: Option<u32>,
    pane_lines: u32,
    cell_type: usize,
    gc: &mut Cell,
) {
    if cell_type == OUTSIDE {
        if let Some(fill) = fill {
            gc.data = *fill;
            return;
        }
    }
    match pane_lines {
        PANE_LINES_NUMBER => {
            if cell_type == OUTSIDE {
                gc.attr |= attr::CHARSET;
                gc.data = Utf8Data::one(CELL_BORDERS[OUTSIDE]);
                return;
            }
            gc.attr &= !attr::CHARSET;
            gc.data = match pane_index {
                Some(idx) => Utf8Data::one(b'0' + (idx % 10) as u8),
                None => Utf8Data::one(b'*'),
            };
        }
        PANE_LINES_DOUBLE => {
            gc.attr &= !attr::CHARSET;
            gc.data = seams::double_borders(cell_type);
        }
        PANE_LINES_HEAVY => {
            gc.attr &= !attr::CHARSET;
            gc.data = seams::heavy_borders(cell_type);
        }
        PANE_LINES_SIMPLE => {
            gc.attr &= !attr::CHARSET;
            gc.data = Utf8Data::one(SIMPLE_BORDERS[cell_type]);
        }
        PANE_LINES_SPACES => {
            gc.attr &= !attr::CHARSET;
            gc.data = Utf8Data::one(b' ');
        }
        _ => {
            gc.attr |= attr::CHARSET;
            gc.data = Utf8Data::one(CELL_BORDERS[cell_type]);
        }
    }
}

/// What a redraw works with (struct screen_redraw_ctx).
pub struct Ctx {
    pub c: ClientId,
    pub statuslines: u32,
    pub statustop: bool,
    pub pane_lines: u32,
    /// The client's view of its tab.
    pub ox: u32,
    pub oy: u32,
    pub sx: u32,
    pub sy: u32,
    pub geometry: Geometry,
    no_pane_gc: Option<Cell>,
}

/// window_pane_mode != WINDOW_PANE_NO_MODE: copy mode or view mode is on the pane.
fn in_copy_mode(core: &Core, wp: PaneId) -> bool {
    core.panes
        .get(&wp)
        .and_then(|p| p.modes.first())
        .is_some_and(|m| matches!(m.name(), "copy-mode" | "view-mode"))
}

/// window_pane_show_scrollbar.
fn show_scrollbar(core: &Core, wp: PaneId, sb_option: u32) -> bool {
    let Some(p) = core.panes.get(&wp) else {
        return false;
    };
    if p.base.is_alternate() {
        return false;
    }
    sb_option == PANE_SCROLLBARS_ALWAYS
        || (sb_option == PANE_SCROLLBARS_MODAL && in_copy_mode(core, wp))
}

/// The client's tab: its session, winlink index and tab.
fn client_tab(core: &Core, c: ClientId) -> Option<(crate::ids::SessionId, u32, crate::ids::TabId)> {
    let s = core.clients.get(&c)?.session?;
    let session = core.sessions.get(&s)?;
    let idx = session.current?;
    Some((s, idx, session.winlink(idx)?.tab))
}

/// The geometry of the client's tab.
fn geometry(
    core: &Core,
    c: ClientId,
    pane_status: u32,
    pane_scrollbars: u32,
    pos: u32,
) -> Geometry {
    let Some((_, _, tab)) = client_tab(core, c) else {
        return Geometry::default();
    };
    let Some(w) = core.tabs.get(&tab) else {
        return Geometry::default();
    };
    let zoomed = w.flags & crate::objects::tab::TAB_ZOOMED != 0;
    let active = crate::server::client::get_pane(core, c);
    let panes: Vec<PaneGeom> = w
        .panes
        .iter()
        .filter_map(|id| core.panes.get(id))
        .map(|p| {
            let style =
                options::string_to_style(core, Place::Pane(p.id), "pane-scrollbars-style", None);
            let sb = crate::screen::style::scrollbar_style(style.as_ref());
            PaneGeom {
                id: p.id,
                xoff: p.xoff,
                yoff: p.yoff,
                sx: p.sx,
                sy: p.sy,
                visible: !zoomed || w.active == Some(p.id),
                scrollbar: show_scrollbar(core, p.id, pane_scrollbars),
                sb_width: sb.width.max(0) as u32,
                sb_pad: sb.pad.max(0) as u32,
                status_size: p.status_size as u32,
            }
        })
        .collect();
    let active = active
        .and_then(|a| panes.iter().position(|p| p.id == a))
        .unwrap_or(0);
    Geometry {
        sx: w.sx,
        sy: w.sy,
        panes,
        active,
        pane_status,
        pane_scrollbars,
        pane_scrollbars_pos: pos,
        indicators: options::get_number(core, Place::Tab(tab), "pane-border-indicators"),
    }
}

/// Sets up a redraw (screen_redraw_set_context).
pub fn set_context(core: &Core, c: ClientId) -> Option<Ctx> {
    let (s, _, tab) = client_tab(core, c)?;
    let mut lines = status::line_size(core, c);
    if status::message_active(core, c) || super::prompt::active(core, c) {
        lines = lines.max(1);
    }
    let statustop =
        lines != 0 && options::get_number(core, Place::Session(s), "status-position") == 0;
    let wo = Place::Tab(tab);
    let pane_status = options::get_number(core, wo, "pane-border-status") as u32;
    let pane_lines = options::get_number(core, wo, "pane-border-lines") as u32;
    let pane_scrollbars = options::get_number(core, wo, "pane-scrollbars") as u32;
    let pos = options::get_number(core, wo, "pane-scrollbars-position") as u32;
    let (ox, oy, sx, sy) = seams::window_offset(core, c);
    Some(Ctx {
        c,
        statuslines: lines,
        statustop,
        pane_lines,
        ox,
        oy,
        sx,
        sy,
        geometry: geometry(core, c, pane_status, pane_scrollbars, pos),
        no_pane_gc: None,
    })
}

/// Draws a pane's border status line into its status screen (screen_redraw_make_pane_status):
/// whether it changed.
fn make_pane_status(core: &mut Core, ctx: &Ctx, gi: usize) -> bool {
    let c = ctx.c;
    let geo = &ctx.geometry;
    let wpg = &geo.panes[gi];
    let wp = wpg.id;
    let Some((s, idx, tab)) = client_tab(core, c) else {
        return false;
    };
    let sb_w = wpg.sb_w();

    let width = if wpg.sx < 4 { 0 } else { wpg.sx + sb_w - 2 };
    let (gc, expanded, fill, index) = {
        let ft = crate::format::Tree::new(
            core,
            Some(c),
            None,
            crate::format::FORMAT_PANE | wp.0,
            crate::format::FORMAT_STATUS,
        );
        let mut ft = ft;
        ft.defaults(Some(c), Some(s), Some((s, idx)), Some(wp));
        let name = if Some(wp) == crate::server::client::get_pane(core, c) {
            "pane-active-border-style"
        } else {
            "pane-border-style"
        };
        let gc = seams::option_style(core, Place::Tab(tab), name, Some(&ft));
        let fmt = options::get_string(core, Place::Pane(wp), "pane-border-format").to_string();
        let expanded = ft.expand_time(&fmt);
        (
            gc,
            expanded,
            fill_character(core, tab),
            pane_index(core, tab, wp),
        )
    };
    let mut gc = gc;

    let Some(p) = core.panes.get_mut(&wp) else {
        return false;
    };
    p.status_size = width as usize;
    let old = std::mem::replace(&mut p.status_screen, Screen::new(width, 1, 0));
    let mut screen = std::mem::replace(&mut p.status_screen, Screen::new(0, 0, 0));
    screen.mode = 0;

    ScreenWrite::with(&mut OwnScreen(&mut screen), |w, h| {
        for i in 0..width {
            let px = wpg.xoff + 2 + i;
            let py = if geo.pane_status == PANE_STATUS_TOP {
                wpg.yoff.wrapping_sub(1)
            } else {
                wpg.yoff + wpg.sy
            };
            let cell_type = geo.type_of_cell(px, py);
            border_set(fill.as_ref(), index, ctx.pane_lines, cell_type, &mut gc);
            w.cell(h, &gc);
        }
        gc.attr &= !attr::CHARSET;
        w.cursor_move(h, 0, 0, false);
        seams::format_draw(w, h, &gc, width, &expanded, None);
    });

    let changed = seams::screens_differ(&screen, &old);
    if let Some(p) = core.panes.get_mut(&wp) {
        p.status_screen = screen;
    }
    changed
}

/// The tab's `fill-character`, as a character.
fn fill_character(core: &Core, tab: crate::ids::TabId) -> Option<Utf8Data> {
    let fill = core.tabs.get(&tab)?.fill_character.as_ref()?;
    crate::screen::utf8::fromcstr(fill).first().copied()
}

/// A pane's index in its tab (window_pane_index), from `pane-base-index`.
fn pane_index(core: &Core, tab: crate::ids::TabId, wp: PaneId) -> Option<u32> {
    let w = core.tabs.get(&tab)?;
    let base = options::get_number(core, Place::Tab(tab), "pane-base-index") as u32;
    w.panes
        .iter()
        .position(|p| *p == wp)
        .map(|i| base + i as u32)
}

/// Draws one row of a pane's chrome, clipped to the client's view (screen_redraw_draw_pane_row).
fn draw_pane_row(core: &mut Core, ctx: &Ctx, s: &Screen, size: u32, xoff: u32, yoff: u32) {
    if xoff + size <= ctx.ox || xoff >= ctx.ox + ctx.sx || yoff < ctx.oy || yoff >= ctx.oy + ctx.sy
    {
        return;
    }
    let (i, x, width) = if xoff >= ctx.ox && xoff + size <= ctx.ox + ctx.sx {
        // All visible.
        (0, xoff - ctx.ox, size)
    } else if xoff < ctx.ox && xoff + size > ctx.ox + ctx.sx {
        // Neither edge visible.
        (ctx.ox, 0, ctx.sx)
    } else if xoff < ctx.ox {
        // The left not visible.
        let i = ctx.ox - xoff;
        (i, 0, size - i)
    } else {
        // The right not visible.
        let x = xoff - ctx.ox;
        (0, x, size - x)
    };
    let mut yoff = yoff;
    if ctx.statustop {
        yoff += ctx.statuslines;
    }
    seams::draw_line(core, ctx.c, s, i, 0, width, x, yoff - ctx.oy);
}

/// Draws every visible pane's status line (screen_redraw_draw_pane_status).
fn draw_pane_status(core: &mut Core, ctx: &Ctx) {
    for wpg in ctx.geometry.panes.iter().filter(|p| p.visible) {
        let yoff = if ctx.geometry.pane_status == PANE_STATUS_TOP {
            wpg.yoff.wrapping_sub(1)
        } else {
            wpg.yoff + wpg.sy
        };
        let Some(p) = core.panes.get_mut(&wpg.id) else {
            continue;
        };
        let s = std::mem::replace(&mut p.status_screen, Screen::new(0, 0, 0));
        let size = p.status_size as u32;
        draw_pane_row(core, ctx, &s, size, wpg.xoff + 2, yoff);
        if let Some(p) = core.panes.get_mut(&wpg.id) {
            p.status_screen = s;
        }
    }
    seams::tty_cursor(core, ctx.c, 0, 0);
}

/// Draws the status line, message or prompt, and the pane status lines, into their screens;
/// clears the flags of what didn't change (screen_redraw_update).
fn update(core: &mut Core, ctx: &mut Ctx, mut flags: u64) -> u64 {
    let c = ctx.c;
    let redraw = if status::message_active(core, c) {
        status::message_redraw(core, c)
    } else if super::prompt::active(core, c) {
        super::prompt::redraw(core, c)
    } else {
        status::redraw(core, c)
    };
    if !redraw && flags & CLIENT_REDRAWSTATUSALWAYS == 0 {
        flags &= !CLIENT_REDRAWSTATUS;
    }

    if core.clients.get(&c).is_some_and(|cl| cl.overlay.is_some()) {
        flags |= CLIENT_REDRAWOVERLAY;
    }

    if ctx.geometry.pane_status != PANE_STATUS_OFF {
        let mut redraw = false;
        for gi in 0..ctx.geometry.panes.len() {
            if make_pane_status(core, ctx, gi) {
                redraw = true;
            }
        }
        // The status lines' widths are the panes' now.
        for wpg in ctx.geometry.panes.iter_mut() {
            if let Some(p) = core.panes.get(&wpg.id) {
                wpg.status_size = p.status_size as u32;
            }
        }
        if redraw {
            flags |= CLIENT_REDRAWBORDERS;
        }
    }
    flags
}

/// Draws a client's screen as its flags ask (screen_redraw_screen).
pub fn screen(core: &mut Core, c: ClientId) {
    let Some(flags) = core.clients.get(&c).map(|cl| cl.flags) else {
        return;
    };
    if flags & CLIENT_SUSPENDED != 0 {
        return;
    }
    let Some(mut ctx) = set_context(core, c) else {
        return;
    };

    let flags = update(core, &mut ctx, flags);
    if flags & CLIENT_ALLREDRAWFLAGS == 0 {
        return;
    }

    seams::tty_sync_start(core, c);
    seams::tty_update_mode(core, c);

    if flags & (CLIENT_REDRAWWINDOW | CLIENT_REDRAWBORDERS) != 0 {
        crate::objects::log_debug(&format!("{}: redrawing borders", client_name(core, c)));
        draw_borders(core, &mut ctx);
        if ctx.geometry.pane_status != PANE_STATUS_OFF {
            draw_pane_status(core, &ctx);
        }
        draw_pane_scrollbars(core, &ctx);
    }
    if flags & CLIENT_REDRAWWINDOW != 0 {
        crate::objects::log_debug(&format!("{}: redrawing panes", client_name(core, c)));
        draw_panes(core, &ctx);
        draw_pane_scrollbars(core, &ctx);
    }
    if ctx.statuslines != 0 && flags & (CLIENT_REDRAWSTATUS | CLIENT_REDRAWSTATUSALWAYS) != 0 {
        crate::objects::log_debug(&format!("{}: redrawing status", client_name(core, c)));
        draw_status(core, &ctx);
    }
    if flags & CLIENT_REDRAWOVERLAY != 0 {
        if let Some(mut overlay) = core.clients.get_mut(&c).and_then(|cl| cl.overlay.take()) {
            crate::objects::log_debug(&format!("{}: redrawing overlay", client_name(core, c)));
            overlay.draw(core, c);
            if let Some(cl) = core.clients.get_mut(&c) {
                if cl.overlay.is_none() {
                    cl.overlay = Some(overlay);
                }
            }
        }
    }

    seams::tty_reset(core, c);
}

fn client_name(core: &Core, c: ClientId) -> String {
    core.clients
        .get(&c)
        .map(|cl| cl.name.clone())
        .unwrap_or_default()
}

/// Draws one pane and its scrollbar (screen_redraw_pane).
pub fn pane(core: &mut Core, c: ClientId, wp: PaneId, scrollbar_only: bool) {
    let Some(ctx) = set_context(core, c) else {
        return;
    };
    let Some(wpg) = ctx.geometry.panes.iter().find(|p| p.id == wp).cloned() else {
        return;
    };
    if !wpg.visible {
        return;
    }
    seams::tty_sync_start(core, c);
    seams::tty_update_mode(core, c);
    if !scrollbar_only {
        draw_pane(core, &ctx, &wpg);
    }
    if wpg.scrollbar {
        draw_pane_scrollbar(core, &ctx, &wpg);
    }
    seams::tty_reset(core, c);
}

/// The style of a pane's borders, made once a redraw (screen_redraw_draw_borders_style).
fn borders_style(core: &mut Core, ctx: &Ctx, x: u32, y: u32, gi: usize) -> Cell {
    let wpg = &ctx.geometry.panes[gi];
    if let Some(gc) = core.panes.get(&wpg.id).and_then(|p| p.border_cell) {
        return gc;
    }
    let Some((s, idx, tab)) = client_tab(core, ctx.c) else {
        return DEFAULT_CELL;
    };
    let active = &ctx.geometry.panes[ctx.geometry.active];
    let name = if ctx.geometry.check_is(x, y, active) {
        "pane-active-border-style"
    } else {
        "pane-border-style"
    };
    let gc = {
        let ft = crate::format::Tree::with_defaults(
            core,
            None,
            Some(ctx.c),
            Some(s),
            Some((s, idx)),
            Some(wpg.id),
        );
        seams::option_style(core, Place::Tab(tab), name, Some(&ft))
    };
    if let Some(p) = core.panes.get_mut(&wpg.id) {
        p.border_cell = Some(gc);
    }
    gc
}

/// The arrow a border shows beside the active pane, if `pane-border-indicators` asks
/// (screen_redraw_draw_border_arrows).
fn border_arrows(
    core: &Core,
    ctx: &Ctx,
    i: u32,
    j: u32,
    cell_type: usize,
    gi: Option<usize>,
    gc: &mut Cell,
) {
    let geo = &ctx.geometry;
    let Some(gi) = gi else {
        return;
    };
    let wp = &geo.panes[gi];
    let active = &geo.panes[geo.active];
    let (x, y) = (ctx.ox + i, ctx.oy + j);
    if i != wp.xoff + 1 && j != wp.yoff + 1 {
        return;
    }
    if geo.indicators != PANE_BORDER_ARROWS && geo.indicators != PANE_BORDER_BOTH {
        return;
    }
    let mut border = geo.pane_border(active, x, y);
    if border == Border::Inside {
        return;
    }
    let first = geo.active == 0;
    let mut arrows = false;
    if i == wp.xoff + 1 {
        if border == Border::Outside {
            if geo.two_panes(1) {
                border = if first { Border::Bottom } else { Border::Top };
                arrows = true;
            }
        } else if cell_type == LEFTRIGHT
            || (cell_type == TOPJOIN && border == Border::Bottom)
            || (cell_type == BOTTOMJOIN && border == Border::Top)
        {
            arrows = true;
        }
    }
    if j == wp.yoff + 1 {
        if border == Border::Outside {
            if geo.two_panes(0) {
                border = if first { Border::Right } else { Border::Left };
                arrows = true;
            }
        } else if cell_type == TOPBOTTOM
            || (cell_type == LEFTJOIN && border == Border::Right)
            || (cell_type == RIGHTJOIN && border == Border::Left)
        {
            arrows = true;
        }
    }
    let _ = core;
    if arrows {
        gc.attr |= attr::CHARSET;
        gc.data = Utf8Data::one(BORDER_MARKERS[border as usize]);
    }
}

/// The parts of `nx` cells at `px`,`py` the client's overlay leaves visible
/// (tty_check_overlay_range).
fn overlay_ranges(core: &Core, c: ClientId, px: u32, py: u32, nx: u32) -> Vec<(u32, u32)> {
    match core.clients.get(&c).and_then(|cl| cl.overlay.as_ref()) {
        Some(o) if o.has_check() => o.check(core, c, px, py, nx).ranges,
        _ => vec![(px, nx)],
    }
}

/// Draws one border cell (screen_redraw_draw_borders_cell).
fn draw_borders_cell(core: &mut Core, ctx: &mut Ctx, i: u32, j: u32) {
    let c = ctx.c;
    let (x, y) = (ctx.ox + i, ctx.oy + j);

    if core
        .clients
        .get(&c)
        .and_then(|cl| cl.overlay.as_ref())
        .is_some_and(|o| o.has_check())
        && overlay_ranges(core, c, x, y, 1)
            .iter()
            .all(|&(_, nx)| nx == 0)
    {
        return;
    }

    let (cell_type, gi) = ctx.geometry.check_cell(x, y);
    if cell_type == INSIDE || cell_type == SCROLLBAR {
        return;
    }
    let Some((s, idx, tab)) = client_tab(core, c) else {
        return;
    };

    let mut gc = match gi {
        None => {
            if ctx.no_pane_gc.is_none() {
                let ft = crate::format::Tree::with_defaults(
                    core,
                    None,
                    Some(c),
                    Some(s),
                    Some((s, idx)),
                    None,
                );
                let mut gc = DEFAULT_CELL;
                if let Some(sy) =
                    options::string_to_style(core, Place::Tab(tab), "pane-border-style", Some(&ft))
                {
                    crate::screen::style::style_add(&mut gc, Some(&sy));
                }
                ctx.no_pane_gc = Some(gc);
            }
            ctx.no_pane_gc.unwrap_or(DEFAULT_CELL)
        }
        Some(gi) => {
            let mut gc = borders_style(core, ctx, x, y, gi);
            if let Some(m) = core.server.marked {
                if crate::server::is_marked(core, s, idx, m.pane) {
                    if let Some(mg) = ctx.geometry.panes.iter().find(|p| p.id == m.pane) {
                        if ctx.geometry.check_is(x, y, mg) {
                            gc.attr ^= attr::REVERSE;
                        }
                    }
                }
            }
            gc
        }
    };
    let index = gi.and_then(|gi| pane_index(core, tab, ctx.geometry.panes[gi].id));
    border_set(
        fill_character(core, tab).as_ref(),
        index,
        ctx.pane_lines,
        cell_type,
        &mut gc,
    );

    let utf8 = core
        .clients
        .get(&c)
        .is_some_and(|cl| cl.flags & CLIENT_UTF8 != 0);
    let isolates = cell_type == TOPBOTTOM && utf8 && seams::term_has_bidi(core, c);

    let row = if ctx.statustop {
        ctx.statuslines + j
    } else {
        j
    };
    seams::tty_set_line_size(core, c, row, 0);
    seams::tty_cursor(core, c, i, row);
    if isolates {
        seams::tty_puts(core, c, END_ISOLATE);
    }
    border_arrows(core, ctx, i, j, cell_type, gi, &mut gc);
    seams::tty_cell(core, c, &gc);
    if isolates {
        seams::tty_puts(core, c, START_ISOLATE);
    }
}

/// Draws the borders (screen_redraw_draw_borders).
fn draw_borders(core: &mut Core, ctx: &mut Ctx) {
    for wpg in &ctx.geometry.panes {
        if let Some(p) = core.panes.get_mut(&wpg.id) {
            p.border_cell = None;
        }
    }
    let (sx, sy) = core
        .clients
        .get(&ctx.c)
        .map_or((0, 0), |cl| (cl.tty.sx, cl.tty.sy));
    for j in 0..sy.saturating_sub(ctx.statuslines) {
        for i in 0..sx {
            draw_borders_cell(core, ctx, i, j);
        }
    }
}

/// Draws the visible panes (screen_redraw_draw_panes).
fn draw_panes(core: &mut Core, ctx: &Ctx) {
    for wpg in ctx.geometry.panes.iter().filter(|p| p.visible) {
        draw_pane(core, ctx, wpg);
    }
}

/// Draws the status line, or the message or prompt over it (screen_redraw_draw_status).
fn draw_status(core: &mut Core, ctx: &Ctx) {
    let c = ctx.c;
    let sy = core.clients.get(&c).map_or(0, |cl| cl.tty.sy);
    let y = if ctx.statustop {
        0
    } else {
        sy - ctx.statuslines
    };
    let Some(st) = core.ui.clients.get_mut(&c) else {
        return;
    };
    // The active screen: the message's or prompt's while one shows.
    let (screen, active) = match st.active.take() {
        Some(s) => (s, true),
        None => match st.screen.take() {
            Some(s) => (s, false),
            None => return,
        },
    };
    for i in 0..ctx.statuslines {
        seams::draw_line(core, c, &screen, 0, i, u32::MAX, 0, y + i);
    }
    let st = super::status::of(core, c);
    if active {
        st.active = Some(screen);
    } else {
        st.screen = Some(screen);
    }
}

/// Draws one pane (screen_redraw_draw_pane).
fn draw_pane(core: &mut Core, ctx: &Ctx, wpg: &PaneGeom) {
    let c = ctx.c;
    let wp = wpg.id;
    if core
        .panes
        .get(&wp)
        .is_some_and(|p| p.base.mode & crate::screen::mode::SYNC != 0)
    {
        seams::pane_stop_sync(core, wp);
    }
    if wpg.xoff + wpg.sx <= ctx.ox || wpg.xoff >= ctx.ox + ctx.sx {
        return;
    }
    let top = if ctx.statustop { ctx.statuslines } else { 0 };
    for j in 0..wpg.sy {
        if wpg.yoff + j < ctx.oy || wpg.yoff + j >= ctx.oy + ctx.sy {
            continue;
        }
        let y = top + wpg.yoff + j - ctx.oy;
        let (_, x, width) = if wpg.xoff >= ctx.ox && wpg.xoff + wpg.sx <= ctx.ox + ctx.sx {
            (0, wpg.xoff - ctx.ox, wpg.sx)
        } else if wpg.xoff < ctx.ox && wpg.xoff + wpg.sx > ctx.ox + ctx.sx {
            (ctx.ox, 0, ctx.sx)
        } else if wpg.xoff < ctx.ox {
            let i = ctx.ox - wpg.xoff;
            (i, 0, wpg.sx - i)
        } else {
            let x = wpg.xoff - ctx.ox;
            (0, x, ctx.sx - x)
        };

        let defaults = seams::default_colours(core, wp);
        for (px, nx) in overlay_ranges(core, c, x, y, width) {
            if nx != 0 {
                let from = px.wrapping_sub(wpg.xoff);
                seams::draw_pane_line(core, c, wp, from, j, nx, px, y, &defaults);
                seams::draw_placeholders(core, c, wp, from, j, nx, px, y);
            }
        }
    }
    seams::draw_images(core, c, wp);
}

/// Draws every visible pane's scrollbar (screen_redraw_draw_pane_scrollbars).
fn draw_pane_scrollbars(core: &mut Core, ctx: &Ctx) {
    for wpg in ctx
        .geometry
        .panes
        .iter()
        .filter(|p| p.scrollbar && p.visible)
    {
        draw_pane_scrollbar(core, ctx, wpg);
    }
}

/// Where a scrollbar's slider is: its height and top (screen_redraw_draw_pane_scrollbar's
/// arithmetic). Without a mode it sits at the bottom, sized to the screen's share of its
/// history; in copy mode it follows the view.
pub fn slider(sb_h: u32, history: Option<(u32, u32)>, copy: Option<(i32, i32)>) -> (u32, u32) {
    let (mut slider_h, mut slider_y) = match (history, copy) {
        (Some((size_y, hsize)), None) => {
            let total_height = size_y + hsize;
            let percent_view = sb_h as f64 / total_height as f64;
            let slider_h = (sb_h as f64 * percent_view) as u32;
            (slider_h, sb_h - slider_h)
        }
        (_, Some((cm_y, cm_size))) => {
            let total_height = cm_size as f64 + sb_h as f64;
            let percent_view = sb_h as f64 / (cm_size as f64 + sb_h as f64);
            let slider_h = (sb_h as f64 * percent_view) as u32;
            let slider_y = ((sb_h + 1) as f64 * (cm_y as f64 / total_height)) as u32;
            (slider_h, slider_y)
        }
        _ => (0, 0),
    };
    if slider_h < 1 {
        slider_h = 1;
    }
    if slider_y >= sb_h {
        slider_y = sb_h.wrapping_sub(1);
    }
    (slider_h, slider_y)
}

/// Draws a pane's scrollbar (screen_redraw_draw_pane_scrollbar).
fn draw_pane_scrollbar(core: &mut Core, ctx: &Ctx, wpg: &PaneGeom) {
    let wp = wpg.id;
    let sb_h = wpg.sy;
    let (history, copy) = if !in_copy_mode(core, wp) {
        if ctx.geometry.pane_scrollbars == PANE_SCROLLBARS_MODAL {
            return;
        }
        let Some(p) = core.panes.get(&wp) else {
            return;
        };
        let s = p.shown_screen();
        (Some((s.size_y(), s.hsize())), None)
    } else {
        match seams::copy_offset(core, wp) {
            Some(o) => (None, Some(o)),
            None => return,
        }
    };
    let (slider_h, slider_y) = slider(sb_h, history, copy);

    let (sb_w, sb_pad) = (wpg.sb_width as i64, wpg.sb_pad as i64);
    let sb_x = if ctx.geometry.pane_scrollbars_pos == PANE_SCROLLBARS_LEFT {
        wpg.xoff as i64 - sb_w - sb_pad - ctx.ox as i64
    } else {
        wpg.xoff as i64 + wpg.sx as i64 - ctx.ox as i64
    };
    let sb_y = wpg.yoff as i64 - ctx.oy as i64;
    draw_scrollbar(core, ctx, wpg, sb_x, sb_y, sb_h, slider_h, slider_y);

    if let Some(p) = core.panes.get_mut(&wp) {
        p.sb_slider_y = slider_y;
        p.sb_slider_h = slider_h;
    }
}

/// Draws a scrollbar's cells (screen_redraw_draw_scrollbar).
#[allow(clippy::too_many_arguments)]
fn draw_scrollbar(
    core: &mut Core,
    ctx: &Ctx,
    wpg: &PaneGeom,
    sb_x: i64,
    sb_y: i64,
    sb_h: u32,
    slider_h: u32,
    slider_y: u32,
) {
    let c = ctx.c;
    let (mut sb_y, mut sy) = (sb_y, ctx.sy as i64);
    if ctx.statustop {
        sb_y += ctx.statuslines as i64;
        sy += ctx.statuslines as i64;
    }
    let (ox, oy, sx) = (ctx.ox as i64, ctx.oy as i64, ctx.sx as i64);
    let (xoff, yoff) = (wpg.xoff as i64, wpg.yoff as i64);
    let (sb_w, sb_pad) = (wpg.sb_width as i64, wpg.sb_pad as i64);

    let style = options::string_to_style(core, Place::Pane(wpg.id), "pane-scrollbars-style", None);
    let gc = crate::screen::style::scrollbar_style(style.as_ref()).gc;
    let mut slgc = gc;
    slgc.fg = gc.bg;
    slgc.bg = gc.fg;

    let mut imax = sb_w + sb_pad;
    if imax + sb_x > sx {
        imax = sx - sb_x;
    }
    let mut jmax = sb_h as i64;
    if jmax + sb_y > sy {
        jmax = sy - sb_y;
    }

    for j in 0..jmax.max(0) {
        let py = sb_y + j;
        for i in 0..imax.max(0) {
            let px = sb_x + i;
            if px < xoff - ox - sb_w - sb_pad
                || px >= sx
                || px < 0
                || py < yoff - oy - 1
                || py >= sy
                || py < 0
            {
                continue;
            }
            seams::tty_set_line_size(core, c, py as u32, 0);
            seams::tty_cursor(core, c, px as u32, py as u32);
            let pad = if ctx.geometry.pane_scrollbars_pos == PANE_SCROLLBARS_LEFT {
                i >= sb_w && i < sb_w + sb_pad
            } else {
                i < sb_pad
            };
            if pad {
                seams::tty_cell(core, c, &DEFAULT_CELL);
            } else if (j as u32) >= slider_y && (j as u32) < slider_y + slider_h {
                seams::tty_cell(core, c, &slgc);
            } else {
                seams::tty_cell(core, c, &gc);
            }
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn pane(id: u32, xoff: u32, yoff: u32, sx: u32, sy: u32) -> PaneGeom {
        PaneGeom {
            id: PaneId(id),
            xoff,
            yoff,
            sx,
            sy,
            visible: true,
            scrollbar: false,
            sb_width: 0,
            sb_pad: 0,
            status_size: 0,
        }
    }

    /// An 80x24 tab split left and right at column 40: panes 0-39 and 41-79, border at 40.
    fn side_by_side() -> Geometry {
        Geometry {
            sx: 80,
            sy: 24,
            panes: vec![pane(0, 0, 0, 40, 24), pane(1, 41, 0, 39, 24)],
            ..Default::default()
        }
    }

    /// Three panes: the top full width (rows 0-11), the bottom split at column 40.
    fn three() -> Geometry {
        Geometry {
            sx: 80,
            sy: 24,
            panes: vec![
                pane(0, 0, 0, 80, 12),
                pane(1, 0, 13, 40, 11),
                pane(2, 41, 13, 39, 11),
            ],
            ..Default::default()
        }
    }

    #[test]
    fn borders_of_two_panes_side_by_side() {
        let g = side_by_side();
        assert_eq!(g.pane_border(&g.panes[0], 5, 5), Border::Inside);
        assert_eq!(g.pane_border(&g.panes[0], 40, 5), Border::Right);
        assert_eq!(g.pane_border(&g.panes[1], 40, 5), Border::Left);
        assert_eq!(g.pane_border(&g.panes[1], 5, 5), Border::Outside);
        assert!(g.cell_border(40, 0));
        assert!(!g.cell_border(39, 0));
        assert!(g.cell_border(80, 3));
        assert!(!g.cell_border(81, 3));
        assert_eq!(g.check_cell(40, 10), (TOPBOTTOM, Some(0)));
        assert_eq!(g.check_cell(10, 10), (INSIDE, Some(0)));
        assert_eq!(g.check_cell(50, 10), (INSIDE, Some(1)));
        assert_eq!(g.check_cell(90, 10), (OUTSIDE, None));
    }

    #[test]
    fn joins() {
        let g = three();
        // The horizontal border is row 12; the vertical one column 40 below it.
        assert_eq!(g.type_of_cell(10, 12), LEFTRIGHT);
        assert_eq!(g.type_of_cell(40, 12), TOPJOIN);
        assert_eq!(g.type_of_cell(40, 18), TOPBOTTOM);
        assert_eq!(g.type_of_cell(40, 24), BOTTOMJOIN);
        assert_eq!(g.check_cell(40, 12).0, TOPJOIN);
        assert_eq!(g.check_cell(20, 5).0, INSIDE);
    }

    #[test]
    fn colour_indicators_split_the_border_between_two_panes() {
        let mut g = side_by_side();
        g.indicators = PANE_BORDER_COLOUR;
        // The first pane owns the top half of the shared border, the second the bottom.
        assert_eq!(g.pane_border(&g.panes[0], 40, 5), Border::Right);
        assert_eq!(g.pane_border(&g.panes[0], 40, 20), Border::Outside);
        assert_eq!(g.pane_border(&g.panes[1], 40, 20), Border::Left);
        assert_eq!(g.pane_border(&g.panes[1], 40, 5), Border::Outside);
        assert!(g.two_panes(0));
        assert!(!g.two_panes(1));
    }

    #[test]
    fn a_zoomed_tab_shows_only_its_active_pane() {
        let mut g = side_by_side();
        g.panes[1].visible = false;
        g.panes[0].sx = 80;
        assert_eq!(g.check_cell(50, 3), (INSIDE, Some(0)));
    }

    #[test]
    fn scrollbars_are_their_own_cells() {
        let mut g = side_by_side();
        g.pane_scrollbars = PANE_SCROLLBARS_ALWAYS;
        g.panes[0].sx = 39;
        g.panes[0].scrollbar = true;
        g.panes[0].sb_width = 1;
        assert_eq!(g.check_cell(39, 5), (SCROLLBAR, Some(0)));
        assert_eq!(g.pane_border(&g.panes[0], 40, 5), Border::Right);
    }

    #[test]
    fn pane_status_lines_are_inside() {
        let mut g = three();
        g.pane_status = PANE_STATUS_TOP;
        g.panes[1].status_size = 20;
        // Pane 1's status line is row 12, from column 2 to 21.
        assert_eq!(g.check_cell(5, 12), (INSIDE, None));
        assert_eq!(g.check_cell(30, 12).0, LEFTRIGHT);
    }

    #[test]
    fn border_characters() {
        let mut gc = DEFAULT_CELL;
        border_set(None, None, PANE_LINES_SINGLE, TOPBOTTOM, &mut gc);
        assert_eq!(
            (gc.data.bytes(), gc.attr & attr::CHARSET != 0),
            (&b"x"[..], true)
        );
        border_set(None, Some(13), PANE_LINES_NUMBER, TOPBOTTOM, &mut gc);
        assert_eq!(
            (gc.data.bytes(), gc.attr & attr::CHARSET != 0),
            (&b"3"[..], false)
        );
        border_set(None, None, PANE_LINES_NUMBER, TOPBOTTOM, &mut gc);
        assert_eq!(gc.data.bytes(), b"*");
        border_set(None, None, PANE_LINES_SIMPLE, LEFTRIGHT, &mut gc);
        assert_eq!(gc.data.bytes(), b"-");
        border_set(None, None, PANE_LINES_SPACES, LEFTRIGHT, &mut gc);
        assert_eq!(gc.data.bytes(), b" ");
        let fill = Utf8Data::one(b'.');
        border_set(Some(&fill), None, PANE_LINES_SINGLE, OUTSIDE, &mut gc);
        assert_eq!(gc.data.bytes(), b".");
    }

    #[test]
    fn sliders() {
        // No mode: at the bottom, as tall as the screen's share of screen and history.
        assert_eq!(slider(10, Some((10, 90)), None), (1, 9));
        assert_eq!(slider(10, Some((10, 10)), None), (5, 5));
        assert_eq!(slider(10, Some((10, 0)), None), (10, 0));
        // Copy mode at the top of a long history, and at its bottom.
        assert_eq!(slider(10, None, Some((0, 90))), (1, 0));
        assert_eq!(slider(10, None, Some((90, 90))), (1, 9));
    }
}
