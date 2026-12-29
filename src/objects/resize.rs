//! Tab sizes from the clients showing them (resize.c): largest, smallest, latest or manual
//! (tab-size), aggressive-resize, per-client tab sizes, and the cell size in pixels.

use super::needs::{self, client_flags as cf};
use super::tab::{
    self, DEFAULT_XPIXEL, DEFAULT_YPIXEL, SIZE_LARGEST, SIZE_LATEST, SIZE_MANUAL, TAB_RESIZE,
    WINDOW_MAXIMUM, WINDOW_MINIMUM,
};
use super::{layout, log_debug, notify, opts, session};
use crate::core::Core;
use crate::ids::*;

/// resize_window: a tab to a size (clamped; unzoomed meanwhile), never smaller than its
/// layout, redrawn and told.
pub fn resize_window(core: &mut Core, t: TabId, sx: u32, sy: u32, xpixel: i32, ypixel: i32) {
    let sx = sx.clamp(WINDOW_MINIMUM, WINDOW_MAXIMUM);
    let sy = sy.clamp(WINDOW_MINIMUM, WINDOW_MAXIMUM);
    let Some(w) = core.tabs.get(&t) else { return };
    let zoomed = w.zoomed();
    if zoomed {
        tab::unzoom(core, t, true);
    }

    layout::resize(core, t, sx, sy);
    let (lsx, lsy) = core.tabs[&t]
        .layout
        .root
        .map(|r| {
            let c = core.tabs[&t].layout.get(r);
            (c.sx, c.sy)
        })
        .unwrap_or((sx, sy));
    let sx = sx.max(lsx);
    let sy = sy.max(lsy);
    tab::resize(core, t, sx, sy, xpixel, ypixel);
    log_debug(&format!(
        "resize_window: {t} resized to {sx}x{sy}; layout {lsx}x{lsy}"
    ));

    if zoomed {
        if let Some(a) = core.tabs[&t].active {
            let _ = tab::zoom(core, a);
        }
    }

    needs::tty_update_window_offset(core, t);
    needs::server_redraw_window(core, t);
    notify::tab(core, "window-layout-changed", t);
    notify::tab(core, "window-resized", t);
    if let Some(w) = core.tabs.get_mut(&t) {
        w.flags &= !TAB_RESIZE;
    }
}

/// ignore_client_size: a client whose size counts for nothing — no session, a size-less kind,
/// still waiting for its cell size, ignore-size while another doesn't, or a control client
/// that hasn't set one.
fn ignore_client_size(core: &Core, c: ClientId) -> bool {
    if needs::client_session(core, c).is_none() {
        return true;
    }
    let flags = needs::client_flags(core, c);
    if flags & cf::NOSIZEFLAGS != 0 || needs::client_cell_wait(core, c) {
        return true;
    }
    if flags & cf::IGNORESIZE != 0 {
        for loop_c in needs::clients(core) {
            if needs::client_session(core, loop_c).is_none() {
                continue;
            }
            let lf = needs::client_flags(core, loop_c);
            if lf & cf::NOSIZEFLAGS != 0 {
                continue;
            }
            if lf & cf::IGNORESIZE == 0 {
                return true;
            }
        }
    }
    flags & cf::CONTROL != 0 && flags & cf::SIZECHANGED == 0 && flags & cf::WINDOWSIZECHANGED == 0
}

/// clients_with_window: 0, 1 or 2 (more than one).
fn clients_with_window(core: &Core, t: TabId) -> u32 {
    let mut n = 0;
    for c in needs::clients(core) {
        if ignore_client_size(core, c)
            || !needs::client_session(core, c).is_some_and(|s| session::has(core, s, t))
        {
            continue;
        }
        n += 1;
        if n > 1 {
            break;
        }
    }
    n
}

type Skip = fn(&Core, ClientId, i64, bool, Option<SessionId>, Option<TabId>) -> bool;

/// The result of clients_calculate_size: the size, the cell size, and whether one was found.
struct Calc {
    sx: u32,
    sy: u32,
    xpixel: u32,
    ypixel: u32,
    found: bool,
}

/// clients_calculate_size.
fn calculate_size(
    core: &Core,
    kind: i64,
    current: bool,
    c: Option<ClientId>,
    s: Option<SessionId>,
    t: Option<TabId>,
    skip: Skip,
) -> Calc {
    let w = t.and_then(|t| core.tabs.get(&t));
    let (mut sx, mut sy) = if kind == SIZE_LARGEST {
        (0, 0)
    } else if kind == SIZE_MANUAL && w.is_some() {
        let w = w.expect("checked");
        log_debug(&format!(
            "clients_calculate_size: manual size {}x{}",
            w.manual_sx, w.manual_sy
        ));
        (w.manual_sx, w.manual_sy)
    } else {
        (u32::MAX, u32::MAX)
    };
    let (mut xpixel, mut ypixel) = (0u32, 0u32);

    let n = if kind == SIZE_LATEST {
        t.map_or(0, |t| clients_with_window(core, t))
    } else {
        0
    };

    if kind != SIZE_MANUAL {
        for lc in needs::clients(core) {
            if Some(lc) != c && ignore_client_size(core, lc) {
                continue;
            }
            if Some(lc) != c && skip(core, lc, kind, current, s, t) {
                continue;
            }
            // With several clients on it, only the latest counts.
            if kind == SIZE_LATEST && n > 1 && w.and_then(|w| w.latest) != Some(lc) {
                continue;
            }
            let cw = t.and_then(|t| needs::client_tab_size(core, lc, t));
            let (cx, cy) = match cw {
                Some((wx, wy)) if wx != 0 && wy != 0 => (wx, wy),
                _ => {
                    let (tsx, tsy, _, _) = needs::client_tty_size(core, lc);
                    (tsx, tsy.wrapping_sub(needs::status_line_size(core, lc)))
                }
            };
            if kind == SIZE_LARGEST {
                sx = sx.max(cx);
                sy = sy.max(cy);
            } else {
                sx = sx.min(cx);
                sy = sy.min(cy);
            }
            let (_, _, lx, ly) = needs::client_tty_size(core, lc);
            if lx > xpixel && ly > ypixel {
                xpixel = lx;
                ypixel = ly;
            }
            log_debug(&format!(
                "clients_calculate_size: after {lc:?} ({cx}x{cy}), size is {sx}x{sy}"
            ));
        }
    }

    // No size larger than a client's own size for this tab.
    if let Some(t) = t.filter(|t| core.tabs.contains_key(t)) {
        for lc in needs::clients(core) {
            if Some(lc) != c && ignore_client_size(core, lc) {
                continue;
            }
            if Some(lc) != c && skip(core, lc, kind, current, s, Some(t)) {
                continue;
            }
            if needs::client_flags(core, lc) & cf::WINDOWSIZECHANGED == 0 {
                continue;
            }
            let Some((wx, wy)) = needs::client_tab_size(core, lc, t) else {
                continue;
            };
            if wx != 0 && sx > wx {
                sx = wx;
            }
            if wy != 0 && sy > wy {
                sy = wy;
            }
        }
    }

    let found = if kind == SIZE_MANUAL {
        w.is_some()
    } else if kind == SIZE_LARGEST {
        sx != 0 && sy != 0
    } else {
        sx != u32::MAX && sy != u32::MAX
    };
    Calc {
        sx,
        sy,
        xpixel,
        ypixel,
        found,
    }
}

fn default_skip(
    core: &Core,
    lc: ClientId,
    _kind: i64,
    _current: bool,
    s: Option<SessionId>,
    t: Option<TabId>,
) -> bool {
    let ls = needs::client_session(core, lc);
    match t {
        Some(t) => !ls.is_some_and(|ls| session::has(core, ls, t)),
        None => ls != s,
    }
}

/// default_window_size: the size a new tab starts at — the creating client's for latest, else
/// from the clients, else default-size, else 80x24; clamped. (sx, sy, xpixel, ypixel)
pub fn default_window_size(
    core: &Core,
    c: Option<ClientId>,
    s: SessionId,
    t: Option<TabId>,
    kind: Option<i64>,
) -> (u32, u32, u32, u32) {
    let kind = kind.unwrap_or_else(|| opts::global_tab_number(core, "tab-size"));
    let (mut sx, mut sy, xpixel, ypixel);
    if kind == SIZE_LATEST && c.is_some_and(|c| !ignore_client_size(core, c)) {
        let c = c.expect("checked");
        let (tsx, tsy, tx, ty) = needs::client_tty_size(core, c);
        sx = tsx;
        sy = tsy.wrapping_sub(needs::status_line_size(core, c));
        xpixel = tx;
        ypixel = ty;
        log_debug(&format!("default_window_size: using {sx}x{sy} from {c:?}"));
    } else {
        // The creating client counts only if it isn't a control client.
        let c = c.filter(|&c| needs::client_flags(core, c) & cf::CONTROL == 0);
        let calc = calculate_size(core, kind, false, c, Some(s), t, default_skip);
        sx = calc.sx;
        sy = calc.sy;
        xpixel = calc.xpixel;
        ypixel = calc.ypixel;
        if !calc.found {
            let value = opts::session_string(core, Some(s), "default-size");
            (sx, sy) = parse_size(&value).unwrap_or((80, 24));
            log_debug(&format!(
                "default_window_size: using {sx}x{sy} from default-size"
            ));
        }
    }
    sx = sx.clamp(WINDOW_MINIMUM, WINDOW_MAXIMUM);
    sy = sy.clamp(WINDOW_MINIMUM, WINDOW_MAXIMUM);
    log_debug(&format!("default_window_size: resulting size is {sx}x{sy}"));
    (sx, sy, xpixel, ypixel)
}

/// sscanf("%ux%u").
fn parse_size(v: &str) -> Option<(u32, u32)> {
    let (a, b) = v.split_once('x')?;
    let num = |s: &str| -> Option<u32> {
        let d: String = s
            .trim_start()
            .chars()
            .take_while(|c| c.is_ascii_digit())
            .collect();
        if d.is_empty() {
            None
        } else {
            d.parse::<u64>().ok().map(|v| v as u32)
        }
    };
    if !a.trim_start().chars().all(|c| c.is_ascii_digit()) {
        return None;
    }
    Some((num(a)?, num(b)?))
}

fn recalculate_skip(
    core: &Core,
    lc: ClientId,
    _kind: i64,
    current: bool,
    _s: Option<SessionId>,
    t: Option<TabId>,
) -> bool {
    let Some(ls) = needs::client_session(core, lc) else {
        return true;
    };
    let Some(cur) = core.sessions.get(&ls).and_then(|x| x.current_tab()) else {
        return true;
    };
    match t {
        Some(t) if current => cur != t,
        Some(t) => !session::has(core, ls, t),
        None => true,
    }
}

/// cell_changed: whether the clients know a cell size other than the tab's.
fn cell_changed(wx: u32, wy: u32, x: u32, y: u32) -> bool {
    if x == 0 || y == 0 {
        return false;
    }
    let wx = if wx == 0 { DEFAULT_XPIXEL } else { wx };
    let wy = if wy == 0 { DEFAULT_YPIXEL } else { wy };
    wx != x || wy != y
}

/// recalculate_size: a tab's size from its clients, now or (unless manual) at the next
/// resize pass.
pub fn recalculate_size(core: &mut Core, t: TabId, now: bool) {
    let Some(w) = core.tabs.get(&t) else { return };
    // A tab with no pane is on its way out.
    if w.active.is_none() {
        return;
    }
    log_debug(&format!("recalculate_size: {t} is {}x{}", w.sx, w.sy));
    let kind = opts::tab_number(core, t, "tab-size");
    let current = opts::tab_number(core, t, "aggressive-resize") != 0;
    let calc = calculate_size(core, kind, current, None, None, Some(t), recalculate_skip);
    let mut changed = calc.found;
    let w = &core.tabs[&t];
    if w.flags & TAB_RESIZE != 0 {
        if !now
            && changed
            && w.new_sx == calc.sx
            && w.new_sy == calc.sy
            && !cell_changed(w.new_xpixel, w.new_ypixel, calc.xpixel, calc.ypixel)
        {
            changed = false;
        }
    } else if !now
        && changed
        && w.sx == calc.sx
        && w.sy == calc.sy
        && !cell_changed(w.xpixel, w.ypixel, calc.xpixel, calc.ypixel)
    {
        changed = false;
    }

    if !changed {
        log_debug(&format!("recalculate_size: {t} no size change"));
        needs::tty_update_window_offset(core, t);
        return;
    }
    log_debug(&format!(
        "recalculate_size: {t} new size {}x{}",
        calc.sx, calc.sy
    ));
    if now || kind == SIZE_MANUAL {
        resize_window(
            core,
            t,
            calc.sx,
            calc.sy,
            calc.xpixel as i32,
            calc.ypixel as i32,
        );
    } else {
        let w = core.tabs.get_mut(&t).expect("checked above");
        w.new_sx = calc.sx;
        w.new_sy = calc.sy;
        w.new_xpixel = calc.xpixel;
        w.new_ypixel = calc.ypixel;
        w.flags |= TAB_RESIZE;
        needs::tty_update_window_offset(core, t);
    }
}

/// recalculate_sizes.
pub fn recalculate_sizes(core: &mut Core) {
    recalculate_sizes_now(core, false);
}

/// recalculate_sizes_now: each session's attached count and status cache, each client's
/// status-off, then every tab.
pub fn recalculate_sizes_now(core: &mut Core, now: bool) {
    let sessions: Vec<SessionId> = super::session::by_name(core);
    for s in &sessions {
        core.sessions.get_mut(s).expect("listed").attached = 0;
        needs::status_update_cache(core, *s);
    }
    for c in needs::clients(core) {
        let s = needs::client_session(core, c);
        if let Some(s) = s {
            if needs::client_flags(core, c) & cf::UNATTACHEDFLAGS == 0 {
                if let Some(sess) = core.sessions.get_mut(&s) {
                    sess.attached += 1;
                }
            }
        }
        if ignore_client_size(core, c) {
            continue;
        }
        let statuslines = s
            .and_then(|s| core.sessions.get(&s))
            .map_or(0, |x| x.statuslines);
        let (_, tsy, _, _) = needs::client_tty_size(core, c);
        let off = tsy <= statuslines || needs::client_flags(core, c) & cf::CONTROL != 0;
        needs::set_client_status_off(core, c, off);
    }
    let tabs: Vec<TabId> = core.tabs.keys().copied().collect();
    for t in tabs {
        recalculate_size(core, t, now);
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn default_size_parses_as_sscanf() {
        assert_eq!(parse_size("80x24"), Some((80, 24)));
        assert_eq!(parse_size("200x50x"), Some((200, 50)));
        assert_eq!(parse_size("x24"), None);
        assert_eq!(parse_size("80"), None);
    }

    #[test]
    fn cell_change_needs_a_known_size() {
        assert!(!cell_changed(10, 20, 0, 0));
        assert!(!cell_changed(0, 0, DEFAULT_XPIXEL, DEFAULT_YPIXEL));
        assert!(cell_changed(10, 20, 9, 18));
    }
}
