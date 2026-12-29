//! A mouse event to its key (server_client_check_mouse): what it is (a move, press,
//! release, drag, wheel, second, double or triple click), where (a pane, its border or
//! scrollbar, the status line and its ranges), and the key that names both. The C spells
//! each key out in a switch of some 1,500 lines; the keys are laid out in keys.h by name,
//! then button, then place, so here they are worked out from that layout.

use super::client::{flags::*, KeyEvent, MouseEvent};
use super::seams;
use crate::ids::*;
use crate::Core;
use ordos_platform::keys::*;
use std::time::Duration;

pub const MOUSE_MASK_BUTTONS: u32 = 195;
pub const MOUSE_MASK_SHIFT: u32 = 4;
pub const MOUSE_MASK_META: u32 = 8;
pub const MOUSE_MASK_CTRL: u32 = 16;
pub const MOUSE_MASK_DRAG: u32 = 32;
pub const MOUSE_MASK_MODIFIERS: u32 = MOUSE_MASK_SHIFT | MOUSE_MASK_META | MOUSE_MASK_CTRL;
pub const MOUSE_WHEEL_UP: u32 = 64;
pub const MOUSE_WHEEL_DOWN: u32 = 65;
pub const MOUSE_BUTTON_1: u32 = 0;
pub const MOUSE_BUTTON_2: u32 = 1;
pub const MOUSE_BUTTON_3: u32 = 2;
pub const MOUSE_BUTTON_6: u32 = 66;
pub const MOUSE_BUTTON_7: u32 = 67;
pub const MOUSE_BUTTON_8: u32 = 128;
pub const MOUSE_BUTTON_9: u32 = 129;
pub const MOUSE_BUTTON_10: u32 = 130;
pub const MOUSE_BUTTON_11: u32 = 131;

pub fn mouse_buttons(b: u32) -> u32 {
    b & MOUSE_MASK_BUTTONS
}
pub fn mouse_wheel(b: u32) -> bool {
    let b = mouse_buttons(b);
    b == MOUSE_WHEEL_UP || b == MOUSE_WHEEL_DOWN
}
pub fn mouse_drag(b: u32) -> bool {
    b & MOUSE_MASK_DRAG != 0
}
pub fn mouse_release(b: u32) -> bool {
    b & MOUSE_MASK_BUTTONS == 3
}

/// Multiple click timeout (KEYC_CLICK_TIMEOUT), in milliseconds.
pub const CLICK_TIMEOUT: u64 = 300;

/// Where a mouse event is (enum mouse_where), in the C's order: the click sequence
/// compares it as a number.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Where {
    Nowhere = 0,
    Pane = 1,
    Status = 2,
    StatusLeft = 3,
    StatusRight = 4,
    StatusDefault = 5,
    Border = 6,
    ScrollbarUp = 7,
    ScrollbarSlider = 8,
    ScrollbarDown = 9,
}

impl Where {
    /// Its place in each key's group of nine (KEYC_MOUSE_KEY's order).
    fn slot(self) -> Option<u64> {
        Some(match self {
            Where::Nowhere => return None,
            Where::Pane => 0,
            Where::Status => 1,
            Where::StatusLeft => 2,
            Where::StatusRight => 3,
            Where::StatusDefault => 4,
            Where::ScrollbarUp => 5,
            Where::ScrollbarSlider => 6,
            Where::ScrollbarDown => 7,
            Where::Border => 8,
        })
    }
    fn scrollbar(self) -> bool {
        matches!(
            self,
            Where::ScrollbarUp | Where::ScrollbarSlider | Where::ScrollbarDown
        )
    }
}

/// The key names in keys.h's order after KEYC_DOUBLECLICK: each a group of nine places,
/// the button ones one group per button.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum Name {
    Move,
    Down,
    Up,
    Drag,
    DragEnd,
    WheelUp,
    WheelDown,
    Second,
    Double,
    Triple,
}

/// The buttons a per-button key has, in keys.h's order.
const BUTTONS: [u32; 9] = [
    MOUSE_BUTTON_1,
    MOUSE_BUTTON_2,
    MOUSE_BUTTON_3,
    MOUSE_BUTTON_6,
    MOUSE_BUTTON_7,
    MOUSE_BUTTON_8,
    MOUSE_BUTTON_9,
    MOUSE_BUTTON_10,
    MOUSE_BUTTON_11,
];

/// The key for a name, button and place, as keys.h lays them out; None where it has none.
fn mouse_key(name: Name, button: u32, w: Where) -> Option<u64> {
    let slot = w.slot()?;
    // The first group (MOUSEMOVE) follows KEYC_DOUBLECLICK.
    let start = KEYC_DOUBLECLICK + 1;
    let per_button = |group_base: u64| -> Option<u64> {
        let b = BUTTONS.iter().position(|&x| x == button)? as u64;
        Some(group_base + b * 9 + slot)
    };
    let groups = |n: u64| start + n * 9;
    match name {
        Name::Move => Some(groups(0) + slot),
        Name::Down => per_button(groups(1)),
        Name::Up => per_button(groups(10)),
        Name::Drag => per_button(groups(19)),
        Name::DragEnd => per_button(groups(28)),
        Name::WheelUp => Some(groups(37) + slot),
        Name::WheelDown => Some(groups(38) + slot),
        Name::Second => per_button(groups(39)),
        Name::Double => per_button(groups(48)),
        Name::Triple => per_button(groups(57)),
    }
}

/// The type of event (the C's enum of types).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum Type {
    NoType,
    Move,
    Down,
    Up,
    Drag,
    Wheel,
    Second,
    Double,
    Triple,
}

/// Where in a pane a point is: the pane, its scrollbar or a border
/// (server_client_check_mouse_in_pane); with the slider's grab position.
fn mouse_in_pane(core: &Core, wp: PaneId, px: u32, py: u32) -> (Where, u32) {
    use crate::objects::tab::*;
    let Some(p) = core.pane(wp) else {
        return (Where::Nowhere, 0);
    };
    let w = p.tab;
    let sb = seams::tab_option_number(core, w, "pane-scrollbars");
    let sb_pos = seams::tab_option_number(core, w, "pane-scrollbars-position");
    let pane_status = seams::tab_option_number(core, w, "pane-border-status");
    let (sb_w, sb_pad) = if seams::window_pane_show_scrollbar(core, wp, sb) {
        (
            p.scrollbar_style.width.max(0) as u32,
            p.scrollbar_style.pad.max(0) as u32,
        )
    } else {
        (0, 0)
    };
    let line = match pane_status {
        PANE_STATUS_TOP => p.yoff.wrapping_sub(1),
        PANE_STATUS_BOTTOM => p.yoff + p.sy,
        _ => u32::MAX,
    };
    let right = sb_pos == PANE_SCROLLBARS_RIGHT;
    let left = sb_pos == PANE_SCROLLBARS_LEFT;
    let in_rows = (pane_status != PANE_STATUS_OFF && py != line && py != p.yoff + p.sy)
        || (p.yoff == 0 && py < p.sy)
        || (py >= p.yoff && py < p.yoff + p.sy);
    let in_cols = (right && px < p.xoff + p.sx + sb_pad + sb_w)
        || (left && px < (p.xoff + p.sx).wrapping_sub(sb_pad).wrapping_sub(sb_w));
    if in_rows && in_cols {
        let in_bar = (right && px >= p.xoff + p.sx + sb_pad && px < p.xoff + p.sx + sb_pad + sb_w)
            || (left
                && px >= p.xoff.wrapping_sub(sb_pad).wrapping_sub(sb_w)
                && px < p.xoff.wrapping_sub(sb_pad));
        if in_bar {
            let sl_top = p.yoff + p.sb_slider_y;
            let sl_bottom = (p.yoff + p.sb_slider_y + p.sb_slider_h).wrapping_sub(1);
            if py < sl_top {
                return (Where::ScrollbarUp, 0);
            } else if py <= sl_bottom {
                return (Where::ScrollbarSlider, py - p.sb_slider_y - p.yoff);
            }
            return (Where::ScrollbarDown, 0);
        }
        return (Where::Pane, 0);
    }
    let zoomed = core.tab(w).is_some_and(|t| t.zoomed());
    if !zoomed {
        // Try the borders.
        let panes = core.tab(w).map(|t| t.panes.clone()).unwrap_or_default();
        for f in panes.iter().filter_map(|id| core.pane(*id)) {
            let vertical = ((right && f.xoff + f.sx + sb_pad + sb_w == px)
                || (left && f.xoff + f.sx == px))
                && f.yoff <= 1 + py
                && f.yoff + f.sy >= py;
            let horizontal = f.yoff + f.sy == py && f.xoff <= 1 + px && f.xoff + f.sx >= px;
            if vertical || horizontal {
                return (Where::Border, 0);
            }
        }
    }
    (Where::Nowhere, 0)
}

/// The key a mouse event is, or KEYC_UNKNOWN for none; fills in where it was
/// (server_client_check_mouse).
pub fn check_mouse(core: &mut Core, c: ClientId, event: &mut KeyEvent) -> u64 {
    let Some(cl) = core.clients.get(&c) else {
        return KEYC_UNKNOWN;
    };
    let Some(s) = cl.session else {
        return KEYC_UNKNOWN;
    };
    let Some(w) = core.session(s).and_then(|s| s.current_tab()) else {
        return KEYC_UNKNOWN;
    };
    let drag_flag = cl.mouse.drag_flag;
    let name = cl.name.clone();
    let m = &mut event.m;
    crate::log_debug!(
        "{name} mouse {:02x} at {},{} (last {},{}) ({drag_flag})",
        m.b,
        m.x,
        m.y,
        m.lx,
        m.ly
    );

    // What type of event is this?
    let (mut ty, x, y, b);
    let mut ignore = false;
    let mut flags = cl.flags;
    if event.key == KEYC_DOUBLECLICK {
        ty = Type::Double;
        (x, y, b) = (m.x, m.y, m.b);
        ignore = true;
        crate::log_debug!("double-click at {x},{y}");
    } else if (m.sgr_type != b' ' as u32 && mouse_drag(m.sgr_b) && mouse_release(m.sgr_b))
        || (m.sgr_type == b' ' as u32
            && mouse_drag(m.b)
            && mouse_release(m.b)
            && mouse_release(m.lb))
    {
        ty = Type::Move;
        (x, y, b) = (m.x, m.y, 0);
        crate::log_debug!("move at {x},{y}");
    } else if mouse_drag(m.b) {
        ty = Type::Drag;
        if drag_flag != 0 {
            (x, y, b) = (m.x, m.y, m.b);
            if x == m.lx && y == m.ly {
                return KEYC_UNKNOWN;
            }
            crate::log_debug!("drag update at {x},{y}");
        } else {
            (x, y, b) = (m.lx, m.ly, m.lb);
            crate::log_debug!("drag start at {x},{y}");
        }
    } else if mouse_wheel(m.b) {
        ty = Type::Wheel;
        (x, y, b) = (m.x, m.y, m.b);
        crate::log_debug!("wheel at {x},{y}");
    } else if mouse_release(m.b) {
        ty = Type::Up;
        x = m.x;
        y = m.y;
        b = if m.sgr_type == b'm' as u32 {
            m.sgr_b
        } else {
            m.lb
        };
        crate::log_debug!("up at {x},{y}");
    } else {
        ty = Type::NoType;
        (x, y, b) = (m.x, m.y, m.b);
        if flags & CLIENT_DOUBLECLICK != 0 {
            core.reactor
                .cancel_timer(super::client::timer::id(super::client::timer::CLICK, c.0));
            flags &= !CLIENT_DOUBLECLICK;
            ty = Type::Second;
            crate::log_debug!("second-click at {x},{y}");
            flags |= CLIENT_TRIPLECLICK;
        } else if flags & CLIENT_TRIPLECLICK != 0 {
            core.reactor
                .cancel_timer(super::client::timer::id(super::client::timer::CLICK, c.0));
            flags &= !CLIENT_TRIPLECLICK;
            ty = Type::Triple;
            crate::log_debug!("triple-click at {x},{y}");
        }
        if ty == Type::NoType {
            ty = Type::Down;
            crate::log_debug!("down at {x},{y}");
            flags |= CLIENT_DOUBLECLICK;
        }
    }
    if let Some(cl) = core.clients.get_mut(&c) {
        cl.flags = flags;
    }

    // Save the session.
    let m = &mut event.m;
    m.session = Some(s);
    m.tab = None;
    m.pane = None;
    m.ignore = ignore;

    // On the status line?
    let (statusat, statuslines) = seams::status_at_line(core, c);
    m.status_at = (statusat >= 0).then_some(statusat as u32);
    m.status_lines = statuslines;
    let mut wh = Where::Nowhere;
    let mut sl_mpos = 0;
    let mut wp_found: Option<PaneId> = None;
    if statusat != -1 && y >= statusat as u32 && y < statusat as u32 + statuslines {
        match seams::status_get_range(core, c, x, y - statusat as u32) {
            None => wh = Where::StatusDefault,
            Some(seams::StatusRange::None) => return KEYC_UNKNOWN,
            Some(seams::StatusRange::Left) => {
                crate::log_debug!("mouse range: left");
                wh = Where::StatusLeft;
            }
            Some(seams::StatusRange::Right) => {
                crate::log_debug!("mouse range: right");
                wh = Where::StatusRight;
            }
            Some(seams::StatusRange::Pane(p)) => {
                if core.pane(p).is_none() {
                    return KEYC_UNKNOWN;
                }
                event.m.pane = Some(p);
                crate::log_debug!("mouse range: pane %{}", p.0);
                wh = Where::Status;
            }
            Some(seams::StatusRange::Tab(idx)) => {
                let Some(tab) = core
                    .session(s)
                    .and_then(|s| s.winlink(idx))
                    .map(|wl| wl.tab)
                else {
                    return KEYC_UNKNOWN;
                };
                event.m.tab = Some(tab);
                crate::log_debug!("mouse range: window @{}", tab.0);
                wh = Where::Status;
            }
            Some(seams::StatusRange::Session(fs)) => {
                if core.session(fs).is_none() {
                    return KEYC_UNKNOWN;
                }
                event.m.session = Some(fs);
                crate::log_debug!("mouse range: session ${}", fs.0);
                wh = Where::Status;
            }
            Some(seams::StatusRange::User) => wh = Where::Status,
        }
    }

    // Not on the status line: a border, pane or scrollbar.
    if wh == Where::Nowhere {
        let scrolling = core
            .clients
            .get(&c)
            .is_some_and(|cl| cl.mouse.scrolling_flag);
        if scrolling {
            wh = Where::ScrollbarSlider;
        } else {
            let px = x;
            let py = if statusat == 0 && y >= statuslines {
                y - statuslines
            } else if statusat > 0 && y >= statusat as u32 {
                statusat as u32 - 1
            } else {
                y
            };
            let (ox, oy, sx, sy) = seams::tty_window_offset(core, c);
            event.m.ox = ox;
            event.m.oy = oy;
            crate::log_debug!("mouse window @{} at {ox},{oy} ({sx}x{sy})", w.0);
            if px > sx || py > sy {
                return KEYC_UNKNOWN;
            }
            let (px, py) = (px + ox, py + oy);
            let Some(wp) = seams::window_get_active_at(core, w, px, py) else {
                return KEYC_UNKNOWN;
            };
            (wh, sl_mpos) = mouse_in_pane(core, wp, px, py);
            match wh {
                Where::Pane => crate::log_debug!("mouse {x},{y} on pane %{}", wp.0),
                Where::Border => crate::log_debug!("mouse on pane %{} border", wp.0),
                _ if wh.scrollbar() => crate::log_debug!("mouse on pane %{} scrollbar", wp.0),
                _ => {}
            }
            event.m.pane = Some(wp);
            event.m.tab = core.pane(wp).map(|p| p.tab);
            wp_found = Some(wp);
        }
    }

    // Reset the click type, or start a click timer.
    let m_b = event.m.b;
    let m_wp = event.m.pane;
    if matches!(ty, Type::Down | Type::Second | Type::Triple) {
        let cl = core.clients.get_mut(&c).unwrap();
        if ty != Type::Down
            && (m_b != cl.click_button || wh as i32 != cl.click_where || m_wp != cl.click_wp)
        {
            ty = Type::Down;
            crate::log_debug!("click sequence reset at {x},{y}");
            cl.flags &= !CLIENT_TRIPLECLICK;
            cl.flags |= CLIENT_DOUBLECLICK;
        }
        if ty != Type::Triple {
            cl.click_event = event.m;
            cl.click_button = m_b;
            cl.click_where = wh as i32;
            cl.click_wp = m_wp;
            crate::log_debug!("click timer started");
            let id = super::client::timer::id(super::client::timer::CLICK, c.0);
            core.reactor.cancel_timer(id);
            core.reactor.timer(id, Duration::from_millis(CLICK_TIMEOUT));
        }
    }

    // Stop dragging.
    let drag_flag = core
        .clients
        .get(&c)
        .map(|cl| cl.mouse.drag_flag)
        .unwrap_or(0);
    if !matches!(ty, Type::Drag | Type::Wheel | Type::Double | Type::Triple) && drag_flag != 0 {
        let release = core.clients.get(&c).and_then(|cl| cl.mouse.drag_release);
        if let Some(release) = release {
            release(core, c, &event.m);
        }
        let cl = core.clients.get_mut(&c).unwrap();
        cl.mouse.drag_update = None;
        cl.mouse.drag_release = None;
        cl.mouse.scrolling_flag = false;
        // End the drag with a MouseDragEnd key for the button that started it, where the
        // C spells one; KEYC_MOUSE otherwise.
        let ends = matches!(
            wh,
            Where::Pane
                | Where::Status
                | Where::StatusLeft
                | Where::StatusRight
                | Where::StatusDefault
                | Where::ScrollbarSlider
                | Where::Border
        );
        let key = if ends {
            mouse_key(Name::DragEnd, drag_flag - 1, wh).unwrap_or(KEYC_MOUSE)
        } else {
            KEYC_MOUSE
        };
        cl.mouse.drag_flag = 0;
        cl.mouse.slider_mpos = -1;
        return with_modifiers(key, b);
    }

    // Convert to a key binding.
    let button = mouse_buttons(b);
    let key = match ty {
        Type::NoType => None,
        Type::Move => {
            if wh == Where::Pane {
                if let Some(wp) = wp_found {
                    let active = core.tab(w).and_then(|t| t.active);
                    if Some(wp) != active
                        && seams::session_option_number(core, s, "focus-follows-mouse") != 0
                    {
                        seams::window_set_active_pane(core, w, wp, true);
                        super::fns::redraw_window_borders(core, w);
                        super::fns::status_window(core, w);
                    }
                }
            }
            if wh.scrollbar() {
                None
            } else {
                mouse_key(Name::Move, 0, wh)
            }
        }
        Type::Drag => {
            let has_update = core
                .clients
                .get(&c)
                .is_some_and(|cl| cl.mouse.drag_update.is_some());
            let key = if has_update {
                Some(KEYC_DRAGGING)
            } else {
                mouse_key(Name::Drag, button, wh)
            };
            // Begin the drag: the flag is the button plus one; grabbing the slider keeps
            // where in it.
            let cl = core.clients.get_mut(&c).unwrap();
            cl.mouse.drag_flag = button + 1;
            if !cl.mouse.scrolling_flag && wh == Where::ScrollbarSlider {
                cl.mouse.scrolling_flag = true;
                cl.mouse.slider_mpos = if statusat == 0 {
                    (sl_mpos + statuslines) as i32
                } else {
                    sl_mpos as i32
                };
            }
            key
        }
        Type::Wheel => {
            if wh.scrollbar() {
                None
            } else if button == MOUSE_WHEEL_UP {
                mouse_key(Name::WheelUp, 0, wh)
            } else {
                mouse_key(Name::WheelDown, 0, wh)
            }
        }
        Type::Up => mouse_key(Name::Up, button, wh),
        Type::Down => mouse_key(Name::Down, button, wh),
        Type::Second => mouse_key(Name::Second, button, wh),
        Type::Double => mouse_key(Name::Double, button, wh),
        Type::Triple => mouse_key(Name::Triple, button, wh),
    };
    match key {
        Some(key) => with_modifiers(key, b),
        None => KEYC_UNKNOWN,
    }
}

/// The modifiers the button byte carries (out:).
fn with_modifiers(mut key: u64, b: u32) -> u64 {
    if b & MOUSE_MASK_META != 0 {
        key |= KEYC_META;
    }
    if b & MOUSE_MASK_CTRL != 0 {
        key |= KEYC_CTRL;
    }
    if b & MOUSE_MASK_SHIFT != 0 {
        key |= KEYC_SHIFT;
    }
    crate::log_debug!("mouse key is {key:#x}");
    key
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn keys_fall_where_keys_h_puts_them() {
        assert_eq!(
            mouse_key(Name::Move, 0, Where::Pane),
            Some(KEYC_MOUSEMOVE_PANE)
        );
        assert_eq!(
            mouse_key(Name::Move, 0, Where::Border),
            Some(KEYC_MOUSEMOVE_BORDER)
        );
        assert_eq!(
            mouse_key(Name::Down, MOUSE_BUTTON_1, Where::Pane),
            Some(KEYC_MOUSEDOWN1_PANE)
        );
        assert_eq!(
            mouse_key(Name::Down, MOUSE_BUTTON_2, Where::StatusLeft),
            Some(KEYC_MOUSEDOWN2_STATUS_LEFT)
        );
        assert_eq!(
            mouse_key(Name::Up, MOUSE_BUTTON_3, Where::ScrollbarSlider),
            Some(KEYC_MOUSEUP3_SCROLLBAR_SLIDER)
        );
        assert_eq!(
            mouse_key(Name::Drag, MOUSE_BUTTON_11, Where::Border),
            Some(KEYC_MOUSEDRAG11_BORDER)
        );
        assert_eq!(
            mouse_key(Name::DragEnd, MOUSE_BUTTON_1, Where::Pane),
            Some(KEYC_MOUSEDRAGEND1_PANE)
        );
        assert_eq!(
            mouse_key(Name::WheelUp, 0, Where::Status),
            Some(KEYC_WHEELUP_STATUS)
        );
        assert_eq!(
            mouse_key(Name::WheelDown, 0, Where::StatusDefault),
            Some(KEYC_WHEELDOWN_STATUS_DEFAULT)
        );
        assert_eq!(
            mouse_key(Name::Second, MOUSE_BUTTON_6, Where::Pane),
            Some(KEYC_SECONDCLICK6_PANE)
        );
        assert_eq!(
            mouse_key(Name::Double, MOUSE_BUTTON_1, Where::Pane),
            Some(KEYC_DOUBLECLICK1_PANE)
        );
        assert_eq!(
            mouse_key(Name::Triple, MOUSE_BUTTON_11, Where::Border),
            Some(KEYC_TRIPLECLICK11_BORDER)
        );
        assert_eq!(KEYC_TRIPLECLICK11_BORDER + 1, KEYC_BSPACE);
        assert_eq!(mouse_key(Name::Down, MOUSE_WHEEL_UP, Where::Pane), None);
        assert_eq!(mouse_key(Name::Down, MOUSE_BUTTON_1, Where::Nowhere), None);
    }

    #[test]
    fn modifiers_ride_the_button_byte() {
        let k = with_modifiers(KEYC_MOUSEDOWN1_PANE, MOUSE_MASK_CTRL | MOUSE_MASK_SHIFT);
        assert_eq!(k, KEYC_MOUSEDOWN1_PANE | KEYC_CTRL | KEYC_SHIFT);
    }

    #[test]
    fn button_byte_tests() {
        assert!(mouse_wheel(MOUSE_WHEEL_DOWN | MOUSE_MASK_CTRL));
        assert!(mouse_release(3 | MOUSE_MASK_DRAG));
        assert!(mouse_drag(MOUSE_MASK_DRAG));
        assert_eq!(
            mouse_buttons(MOUSE_BUTTON_8 | MOUSE_MASK_META),
            MOUSE_BUTTON_8
        );
    }
}
