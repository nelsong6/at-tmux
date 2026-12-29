//! A tab (tmux's struct window, window.c): its panes in order, the active one and the stack of
//! last ones, its layout, size, options, and the winlinks that show it.

use crate::ids::*;
use std::time::{Instant, SystemTime};

/// A tab's flags (WINDOW_*).
pub const TAB_BELL: u32 = 0x1;
pub const TAB_ACTIVITY: u32 = 0x2;
pub const TAB_SILENCE: u32 = 0x4;
pub const TAB_ZOOMED: u32 = 0x8;
pub const TAB_WASZOOMED: u32 = 0x10;
pub const TAB_RESIZE: u32 = 0x20;
pub const TAB_KEEPALIVE: u32 = 0x40;
pub const TAB_ALERTFLAGS: u32 = TAB_BELL | TAB_ACTIVITY | TAB_SILENCE;

/// tab-size's values (WINDOW_SIZE_*).
pub const SIZE_LARGEST: i64 = 0;
pub const SIZE_SMALLEST: i64 = 1;
pub const SIZE_MANUAL: i64 = 2;
pub const SIZE_LATEST: i64 = 3;

/// pane-border-status's values.
pub const PANE_STATUS_OFF: i64 = 0;
pub const PANE_STATUS_TOP: i64 = 1;
pub const PANE_STATUS_BOTTOM: i64 = 2;

/// pane-scrollbars and its position.
pub const PANE_SCROLLBARS_OFF: i64 = 0;
pub const PANE_SCROLLBARS_MODAL: i64 = 1;
pub const PANE_SCROLLBARS_ALWAYS: i64 = 2;
pub const PANE_SCROLLBARS_RIGHT: i64 = 0;
pub const PANE_SCROLLBARS_LEFT: i64 = 1;

/// A tab's size bounds and default cell size (tmux.h).
pub const WINDOW_MINIMUM: u32 = 1;
pub const WINDOW_MAXIMUM: u32 = 10_000;
pub const PANE_MINIMUM: u32 = 1;
pub const DEFAULT_XPIXEL: u32 = 16;
pub const DEFAULT_YPIXEL: u32 = 32;

pub struct Tab {
    pub id: TabId,
    pub name: String,
    /// When it was last named automatically (name_time).
    pub name_time: Option<Instant>,
    pub created: SystemTime,
    pub activity: SystemTime,
    pub active: Option<PaneId>,
    /// The last-pane stack, most recent first.
    pub last_panes: Vec<PaneId>,
    /// Its panes in order.
    pub panes: Vec<PaneId>,
    /// layout-set's last arrangement, -1 for none.
    pub last_layout: i32,
    pub layout: super::layout::Layout,
    pub old_layout: Option<String>,
    pub sx: u32,
    pub sy: u32,
    pub manual_sx: u32,
    pub manual_sy: u32,
    pub xpixel: u32,
    pub ypixel: u32,
    pub new_sx: u32,
    pub new_sy: u32,
    pub new_xpixel: u32,
    pub new_ypixel: u32,
    /// session-set.c's line for it.
    pub session_set_line: Option<String>,
    /// fill-character when valid and one cell wide.
    pub fill_character: Option<String>,
    pub flags: u32,
    pub alerts_queued: bool,
    pub options: crate::options::Options,
    /// Winlinks and holds (window_add_ref); it is destroyed when they reach none.
    pub references: u32,
    /// The winlinks showing it, in the order they were made: (session, index).
    pub winlinks: Vec<(SessionId, u32)>,
    /// The client that last used it (tab-size latest).
    pub latest: Option<ClientId>,
}

impl Tab {
    pub fn zoomed(&self) -> bool {
        self.flags & TAB_ZOOMED != 0
    }
}

// ---------------------------------------------------------------- window.c: tabs

use super::pane::{self, PANE_CHANGED, PANE_CLOSING, PANE_VISITED};
use super::{layout, log_debug, needs, notify, opts};
use crate::core::Core;

/// A winlink now shows the tab (winlink_set_window's half): it is listed and referenced.
pub fn link(core: &mut Core, t: TabId, s: SessionId, idx: u32) {
    if let Some(w) = core.tabs.get_mut(&t) {
        w.winlinks.push((s, idx));
    }
    add_ref(core, t, "winlink_set_window");
}

/// A winlink no longer shows it: unlisted (the first one so named) and its reference dropped,
/// which destroys a tab nothing else holds.
pub fn unlink(core: &mut Core, t: TabId, s: SessionId, idx: u32) {
    if let Some(w) = core.tabs.get_mut(&t) {
        if let Some(at) = w.winlinks.iter().position(|&x| x == (s, idx)) {
            w.winlinks.remove(at);
        }
    }
    remove_ref(core, t, "winlink_remove");
}

/// A winlink showing it moved to another index.
pub fn relink(core: &mut Core, t: TabId, s: SessionId, from: u32, to: u32) {
    if let Some(w) = core.tabs.get_mut(&t) {
        if let Some(x) = w.winlinks.iter_mut().find(|x| **x == (s, from)) {
            x.1 = to;
        }
    }
}

/// window_add_ref.
pub fn add_ref(core: &mut Core, t: TabId, from: &str) {
    if let Some(w) = core.tabs.get_mut(&t) {
        w.references += 1;
        log_debug(&format!("window_add_ref: {t} {from}, now {}", w.references));
    }
}

/// window_remove_ref: at none the tab is destroyed.
pub fn remove_ref(core: &mut Core, t: TabId, from: &str) {
    let Some(w) = core.tabs.get_mut(&t) else {
        return;
    };
    w.references = w.references.saturating_sub(1);
    log_debug(&format!(
        "window_remove_ref: {t} {from}, now {}",
        w.references
    ));
    if w.references == 0 {
        destroy(core, t);
    }
}

/// window_find_by_id_str: `@N`.
pub fn find_by_id_str(core: &Core, s: &str) -> Option<TabId> {
    let id = TabId(super::parse_id(s, '@')?);
    core.tabs.contains_key(&id).then_some(id)
}

/// window_update_activity: now, and activity is queued as an alert.
pub fn update_activity(core: &mut Core, t: TabId) {
    if let Some(w) = core.tabs.get_mut(&t) {
        w.activity = SystemTime::now();
    }
    super::alerts::queue(core, t, TAB_ACTIVITY);
}

/// window_create: a tab with no panes yet, its options under the global tab options.
pub fn create(core: &mut Core, sx: u32, sy: u32, xpixel: u32, ypixel: u32) -> TabId {
    let xpixel = if xpixel == 0 { DEFAULT_XPIXEL } else { xpixel };
    let ypixel = if ypixel == 0 { DEFAULT_YPIXEL } else { ypixel };
    let id = TabId(core.next.tab);
    core.next.tab = core.next.tab.wrapping_add(1);
    let now = SystemTime::now();
    core.tabs.insert(
        id,
        Tab {
            id,
            name: String::new(),
            name_time: None,
            created: now,
            activity: now,
            active: None,
            last_panes: Vec::new(),
            panes: Vec::new(),
            last_layout: -1,
            layout: layout::Layout::default(),
            old_layout: None,
            sx,
            sy,
            manual_sx: sx,
            manual_sy: sy,
            xpixel,
            ypixel,
            new_sx: 0,
            new_sy: 0,
            new_xpixel: 0,
            new_ypixel: 0,
            session_set_line: None,
            fill_character: None,
            flags: 0,
            alerts_queued: false,
            options: crate::options::Options::default(),
            references: 0,
            winlinks: Vec::new(),
            latest: None,
        },
    );
    set_fill_character(core, id);
    update_activity(core, id);
    log_debug(&format!(
        "window_create: {id} create {sx}x{sy} ({xpixel}x{ypixel})"
    ));
    id
}

/// window_destroy: the tab and its panes go, told as TabClosed.
fn destroy(core: &mut Core, t: TabId) {
    log_debug(&format!("window {t} destroyed"));
    needs::session_set_window_destroyed(core, t);
    core.raise(crate::events::Event::TabClosed(t));

    unzoom(core, t, false);
    let Some(mut w) = core.tabs.remove(&t) else {
        return;
    };

    if let Some(root) = w.layout.root.take() {
        w.layout.free_cell(root);
    }
    if let Some(root) = w.layout.saved_root.take() {
        w.layout.free_cell(root);
    }

    // window_destroy_panes.
    w.last_panes.clear();
    for p in std::mem::take(&mut w.panes) {
        pane::destroy(core, p);
    }

    super::disarm(core, super::timers::NAME, t.0);
    super::disarm(core, super::timers::ALERTS_SILENCE, t.0);
    super::state_mut(core).alerts.retain(|&x| x != t);
    needs::tab_offset_timer_cancel(core, t);
}

/// window_set_name: made printable, told as window-renamed.
pub fn set_name(core: &mut Core, t: TabId, name: &str) {
    let Some(w) = core.tabs.get_mut(&t) else {
        return;
    };
    w.name = needs::stravis(name);
    notify::tab(core, "window-renamed", t);
}

/// window_resize: a new size; a pixel size of 0 is the default, -1 keeps it.
pub fn resize(core: &mut Core, t: TabId, sx: u32, sy: u32, xpixel: i32, ypixel: i32) {
    let Some(w) = core.tabs.get_mut(&t) else {
        return;
    };
    let xpixel = if xpixel == 0 {
        DEFAULT_XPIXEL as i32
    } else {
        xpixel
    };
    let ypixel = if ypixel == 0 {
        DEFAULT_YPIXEL as i32
    } else {
        ypixel
    };
    log_debug(&format!(
        "window_resize: {t} resize {sx}x{sy} ({}x{})",
        if xpixel == -1 {
            w.xpixel
        } else {
            xpixel as u32
        },
        if ypixel == -1 {
            w.ypixel
        } else {
            ypixel as u32
        }
    ));
    w.sx = sx;
    w.sy = sy;
    if xpixel != -1 {
        w.xpixel = xpixel as u32;
    }
    if ypixel != -1 {
        w.ypixel = ypixel as u32;
    }
}

/// window_has_pane.
pub fn has_pane(core: &Core, t: TabId, p: PaneId) -> bool {
    core.tabs.get(&t).is_some_and(|w| w.panes.contains(&p))
}

/// window_update_focus: its active pane's focus settled.
pub fn update_focus(core: &mut Core, t: TabId) {
    log_debug(&format!("window_update_focus: {t}"));
    let active = core.tabs.get(&t).and_then(|w| w.active);
    if let Some(p) = active {
        pane::update_focus(core, p);
    }
}

/// window_set_active_pane: the pane becomes active, the old one pushed on the last stack.
/// False if it already was.
pub fn set_active_pane(core: &mut Core, t: TabId, p: PaneId, notify_change: bool) -> bool {
    log_debug(&format!("window_set_active_pane: pane {p}"));
    let Some(w) = core.tabs.get(&t) else {
        return false;
    };
    if w.active == Some(p) {
        return false;
    }
    let lastwp = w.active;
    pane_stack_remove(core, t, p);
    if let Some(l) = lastwp {
        pane_stack_push(core, t, l);
    }

    let point = super::state(core).next_active_point;
    super::state_mut(core).next_active_point = point.wrapping_add(1);
    if let Some(w) = core.tabs.get_mut(&t) {
        w.active = Some(p);
    }
    if let Some(wp) = core.panes.get_mut(&p) {
        wp.active_point = point;
        wp.flags |= PANE_CHANGED;
    }

    if opts::server_number(core, "focus-events") != 0 {
        if let Some(l) = lastwp {
            pane::update_focus(core, l);
        }
        pane::update_focus(core, p);
    }
    needs::tty_update_window_offset(core, t);
    if notify_change {
        notify::tab(core, "window-pane-changed", t);
    }
    true
}

/// window_redraw_active_switch: if the active and inactive styles or palettes differ, the
/// panes switching between them are drawn again.
pub fn redraw_active_switch(core: &mut Core, t: TabId, p: PaneId) {
    let Some(active) = core.tabs.get(&t).and_then(|w| w.active) else {
        return;
    };
    if active == p {
        return;
    }
    for wp in [p, active] {
        let Some(pp) = core.panes.get(&wp) else {
            continue;
        };
        let (gc1, gc2) = (pp.cached_cell, pp.cached_active_cell);
        let redraw = if !needs::cells_look_equal(&gc1, &gc2) {
            true
        } else {
            needs::palette_get(core, wp, gc1.fg) != needs::palette_get(core, wp, gc2.fg)
                || needs::palette_get(core, wp, gc1.bg) != needs::palette_get(core, wp, gc2.bg)
        };
        if redraw {
            if let Some(pp) = core.panes.get_mut(&wp) {
                pp.flags |= pane::PANE_REDRAW;
            }
        }
    }
}

/// window_get_active_at: the visible pane at a cell (its scrollbar included).
pub fn get_active_at(core: &Core, t: TabId, x: u32, y: u32) -> Option<PaneId> {
    let w = core.tabs.get(&t)?;
    for &p in &w.panes {
        if !pane::visible(core, p) {
            continue;
        }
        let (xoff, yoff, sx, sy) = pane::full_size_offset(core, p);
        if x < xoff || x > xoff + sx {
            continue;
        }
        if y < yoff || y > yoff + sy {
            continue;
        }
        return Some(p);
    }
    None
}

/// window_find_string: the pane at top, bottom, left, right or a corner.
pub fn find_string(core: &Core, t: TabId, s: &str) -> Option<PaneId> {
    let w = core.tabs.get(&t)?;
    let mut top = 0u32;
    let mut bottom = w.sy.wrapping_sub(1);
    let mut x = w.sx / 2;
    let mut y = w.sy / 2;
    let status = opts::tab_number(core, t, "pane-border-status");
    if status == PANE_STATUS_TOP {
        top += 1;
    } else if status == PANE_STATUS_BOTTOM {
        bottom = bottom.wrapping_sub(1);
    }
    let right = w.sx.wrapping_sub(1);
    match s.to_ascii_lowercase().as_str() {
        "top" => y = top,
        "bottom" => y = bottom,
        "left" => x = 0,
        "right" => x = right,
        "top-left" => (x, y) = (0, top),
        "top-right" => (x, y) = (right, top),
        "bottom-left" => (x, y) = (0, bottom),
        "bottom-right" => (x, y) = (right, bottom),
        _ => return None,
    }
    get_active_at(core, t, x, y)
}

/// window_zoom: the pane fills the tab, the layout kept to come back to. Err if already
/// zoomed or alone.
pub fn zoom(core: &mut Core, p: PaneId) -> Result<(), ()> {
    let t = core.panes.get(&p).ok_or(())?.tab;
    let w = core.tabs.get(&t).ok_or(())?;
    if w.zoomed() || w.panes.len() == 1 {
        return Err(());
    }
    if w.active != Some(p) {
        set_active_pane(core, t, p, true);
    }
    let panes = core.tabs[&t].panes.clone();
    for q in panes {
        if let Some(wp) = core.panes.get_mut(&q) {
            wp.saved_layout_cell = wp.layout_cell.take();
        }
    }
    let w = core.tabs.get_mut(&t).expect("checked above");
    w.layout.saved_root = w.layout.root.take();
    layout::init(core, t, p);
    core.tabs.get_mut(&t).expect("present").flags |= TAB_ZOOMED;
    notify::tab(core, "window-layout-changed", t);
    Ok(())
}

/// window_unzoom: the kept layout back. False if it wasn't zoomed.
pub fn unzoom(core: &mut Core, t: TabId, notify_change: bool) -> bool {
    let Some(w) = core.tabs.get_mut(&t) else {
        return false;
    };
    if !w.zoomed() {
        return false;
    }
    w.flags &= !TAB_ZOOMED;
    layout::free(core, t);
    let w = core.tabs.get_mut(&t).expect("present");
    w.layout.root = w.layout.saved_root.take();
    let panes = w.panes.clone();
    for q in panes {
        if let Some(wp) = core.panes.get_mut(&q) {
            wp.layout_cell = wp.saved_layout_cell.take();
        }
    }
    layout::fix_panes(core, t, None);
    if notify_change {
        notify::tab(core, "window-layout-changed", t);
    }
    true
}

/// window_push_zoom: unzoom, remembering whether to zoom again (always, or if it was).
pub fn push_zoom(core: &mut Core, t: TabId, always: bool, flag: bool) -> bool {
    let Some(w) = core.tabs.get_mut(&t) else {
        return false;
    };
    log_debug(&format!("window_push_zoom: {t} {}", flag && w.zoomed()));
    if flag && (always || w.zoomed()) {
        w.flags |= TAB_WASZOOMED;
    } else {
        w.flags &= !TAB_WASZOOMED;
    }
    unzoom(core, t, true)
}

/// window_pop_zoom: zoom again if push_zoom said to.
pub fn pop_zoom(core: &mut Core, t: TabId) -> bool {
    let Some(w) = core.tabs.get(&t) else {
        return false;
    };
    log_debug(&format!(
        "window_pop_zoom: {t} {}",
        w.flags & TAB_WASZOOMED != 0
    ));
    if w.flags & TAB_WASZOOMED != 0 {
        if let Some(a) = w.active {
            return zoom(core, a).is_ok();
        }
    }
    false
}

/// window_add_pane: a new pane the tab's size, first, or before or after `other` (the active
/// pane by default), or at the start or end with SPAWN_FULLSIZE.
pub fn add_pane(
    core: &mut Core,
    t: TabId,
    other: Option<PaneId>,
    hlimit: u32,
    flags: u32,
) -> PaneId {
    let (sx, sy, active) = {
        let w = &core.tabs[&t];
        (w.sx, w.sy, w.active)
    };
    let other = other.or(active);
    let p = pane::create(core, t, sx, sy, hlimit);
    let w = core.tabs.get_mut(&t).expect("present");
    let before = flags & super::spawn::SPAWN_BEFORE != 0;
    let fullsize = flags & super::spawn::SPAWN_FULLSIZE != 0;
    let at = other.and_then(|o| w.panes.iter().position(|&x| x == o));
    if w.panes.is_empty() {
        log_debug(&format!("window_add_pane: {t} at start"));
        w.panes.insert(0, p);
    } else if before {
        log_debug(&format!("window_add_pane: {t} before {p}"));
        match (fullsize, at) {
            (false, Some(i)) => w.panes.insert(i, p),
            _ => w.panes.insert(0, p),
        }
    } else {
        log_debug(&format!("window_add_pane: {t} after {p}"));
        match (fullsize, at) {
            (false, Some(i)) => w.panes.insert(i + 1, p),
            _ => w.panes.push(p),
        }
    }
    p
}

/// window_lost_pane: the pane leaves; another becomes active (the last used, else the one
/// before it, else after) and the marked pane is cleared if it was this.
pub fn lost_pane(core: &mut Core, t: TabId, p: PaneId) {
    log_debug(&format!("window_lost_pane: {t} pane {p}"));
    if needs::marked_pane(core) == Some(p) {
        needs::server_clear_marked(core);
    }
    pane_stack_remove(core, t, p);
    let Some(w) = core.tabs.get_mut(&t) else {
        return;
    };
    if w.active != Some(p) {
        return;
    }
    let at = w.panes.iter().position(|&x| x == p);
    let mut active = w.last_panes.first().copied();
    if active.is_none() {
        active = at.and_then(|i| i.checked_sub(1)).map(|i| w.panes[i]);
        if active.is_none() {
            active = at.and_then(|i| w.panes.get(i + 1).copied());
        }
    }
    w.active = active;
    if let Some(a) = active {
        pane_stack_remove(core, t, a);
        if let Some(wp) = core.panes.get_mut(&a) {
            wp.flags |= PANE_CHANGED;
        }
        notify::tab(core, "window-pane-changed", t);
        update_focus(core, t);
    }
}

/// window_remove_pane: lost, out of the tab's list, destroyed.
pub fn remove_pane(core: &mut Core, t: TabId, p: PaneId) {
    lost_pane(core, t, p);
    if let Some(w) = core.tabs.get_mut(&t) {
        w.panes.retain(|&x| x != p);
    }
    pane::destroy(core, p);
}

/// window_pane_at_index: counting from pane-base-index.
pub fn pane_at_index(core: &Core, t: TabId, idx: u32) -> Option<PaneId> {
    let base = opts::tab_number(core, t, "pane-base-index").max(0) as u32;
    let w = core.tabs.get(&t)?;
    idx.checked_sub(base)
        .and_then(|i| w.panes.get(i as usize).copied())
}

/// window_pane_next_by_number: n on, wrapping.
pub fn pane_next_by_number(core: &Core, t: TabId, p: PaneId, n: u32) -> PaneId {
    let Some(w) = core.tabs.get(&t) else { return p };
    let len = w.panes.len();
    let Some(mut i) = w.panes.iter().position(|&x| x == p) else {
        return p;
    };
    for _ in 0..n {
        i = (i + 1) % len;
    }
    w.panes[i]
}

/// window_pane_previous_by_number.
pub fn pane_previous_by_number(core: &Core, t: TabId, p: PaneId, n: u32) -> PaneId {
    let Some(w) = core.tabs.get(&t) else { return p };
    let len = w.panes.len();
    let Some(mut i) = w.panes.iter().position(|&x| x == p) else {
        return p;
    };
    for _ in 0..n {
        i = if i == 0 { len - 1 } else { i - 1 };
    }
    w.panes[i]
}

/// window_pane_index: its number from pane-base-index.
pub fn pane_index(core: &Core, p: PaneId) -> Option<u32> {
    let t = core.panes.get(&p)?.tab;
    let base = opts::tab_number(core, t, "pane-base-index").max(0) as u32;
    let i = core.tabs.get(&t)?.panes.iter().position(|&x| x == p)?;
    Some(base + i as u32)
}

/// window_count_panes.
pub fn count_panes(core: &Core, t: TabId) -> u32 {
    core.tabs.get(&t).map_or(0, |w| w.panes.len() as u32)
}

/// window_destroy_panes.
pub fn destroy_panes(core: &mut Core, t: TabId) {
    let Some(w) = core.tabs.get_mut(&t) else {
        return;
    };
    let last = std::mem::take(&mut w.last_panes);
    let panes = std::mem::take(&mut w.panes);
    for p in last {
        if let Some(wp) = core.panes.get_mut(&p) {
            wp.flags &= !PANE_VISITED;
        }
    }
    for p in panes {
        pane::destroy(core, p);
    }
}

/// window_printable_flags: `#` activity (`##` escaped), `!` bell, `~` silence, `*` current,
/// `-` last, `M` marked, `Z` zoomed.
pub fn printable_flags(core: &Core, s: SessionId, idx: u32, escape: bool) -> String {
    use super::session::{WINLINK_ACTIVITY, WINLINK_BELL, WINLINK_SILENCE};
    let Some(sess) = core.sessions.get(&s) else {
        return String::new();
    };
    let Some(wl) = sess.winlink(idx) else {
        return String::new();
    };
    let mut f = String::new();
    if wl.flags & WINLINK_ACTIVITY != 0 {
        f.push('#');
        if escape {
            f.push('#');
        }
    }
    if wl.flags & WINLINK_BELL != 0 {
        f.push('!');
    }
    if wl.flags & WINLINK_SILENCE != 0 {
        f.push('~');
    }
    if sess.current == Some(idx) {
        f.push('*');
    }
    if sess.last.first() == Some(&idx) {
        f.push('-');
    }
    if needs::server_check_marked(core) && needs::marked_winlink(core) == Some((s, idx)) {
        f.push('M');
    }
    if core.tabs.get(&wl.tab).is_some_and(|w| w.zoomed()) {
        f.push('Z');
    }
    f
}

/// window_closing: every pane has been asked to close.
pub fn closing(core: &Core, t: TabId) -> bool {
    let Some(w) = core.tabs.get(&t) else {
        return false;
    };
    if w.panes.is_empty() {
        return false;
    }
    w.panes.iter().all(|p| {
        core.panes
            .get(p)
            .is_some_and(|wp| wp.flags & PANE_CLOSING != 0)
    })
}

/// window_pane_choose_best: the most recently active.
fn choose_best(core: &Core, list: &[PaneId]) -> Option<PaneId> {
    let mut best = *list.first()?;
    for &next in &list[1..] {
        if core.panes[&next].active_point > core.panes[&best].active_point {
            best = next;
        }
    }
    Some(best)
}

fn overlaps(start: u32, end: u32, lo: u32, hi: u32) -> bool {
    (start < lo && end > hi) || (start >= lo && start <= hi) || (end >= lo && end <= hi)
}

/// window_pane_find_up: the pane directly above, wrapping to the bottom.
pub fn pane_find_up(core: &Core, p: Option<PaneId>) -> Option<PaneId> {
    let p = p?;
    let t = core.panes.get(&p)?.tab;
    let w = core.tabs.get(&t)?;
    let status = opts::tab_number(core, t, "pane-border-status");
    let (xoff, yoff, sx, _) = pane::full_size_offset(core, p);
    let mut edge = yoff;
    if status == PANE_STATUS_TOP {
        if edge == 1 {
            edge = w.sy + 1;
        }
    } else if status == PANE_STATUS_BOTTOM {
        if edge == 0 {
            edge = w.sy;
        }
    } else if edge == 0 {
        edge = w.sy + 1;
    }
    let (left, right) = (xoff, xoff + sx);
    let list: Vec<PaneId> = w
        .panes
        .iter()
        .copied()
        .filter(|&n| n != p)
        .filter(|&n| {
            let (nx, ny, nsx, nsy) = pane::full_size_offset(core, n);
            ny.wrapping_add(nsy).wrapping_add(1) == edge
                && overlaps(nx, nx.wrapping_add(nsx).wrapping_sub(1), left, right)
        })
        .collect();
    choose_best(core, &list)
}

/// window_pane_find_down.
pub fn pane_find_down(core: &Core, p: Option<PaneId>) -> Option<PaneId> {
    let p = p?;
    let wp = core.panes.get(&p)?;
    let t = wp.tab;
    let w = core.tabs.get(&t)?;
    let status = opts::tab_number(core, t, "pane-border-status");
    let (_, yoff, _, sy) = pane::full_size_offset(core, p);
    let mut edge = yoff + sy + 1;
    if status == PANE_STATUS_TOP {
        if edge >= w.sy {
            edge = 1;
        }
    } else if status == PANE_STATUS_BOTTOM {
        if edge >= w.sy.wrapping_sub(1) {
            edge = 0;
        }
    } else if edge >= w.sy {
        edge = 0;
    }
    // The C takes left and right from the pane itself here, not its full size.
    let (left, right) = (wp.xoff, wp.xoff + wp.sx);
    let list: Vec<PaneId> = w
        .panes
        .iter()
        .copied()
        .filter(|&n| n != p)
        .filter(|&n| {
            let (nx, ny, nsx, _) = pane::full_size_offset(core, n);
            ny == edge && overlaps(nx, nx.wrapping_add(nsx).wrapping_sub(1), left, right)
        })
        .collect();
    choose_best(core, &list)
}

/// window_pane_find_left.
pub fn pane_find_left(core: &Core, p: Option<PaneId>) -> Option<PaneId> {
    let p = p?;
    let t = core.panes.get(&p)?.tab;
    let w = core.tabs.get(&t)?;
    let (xoff, yoff, _, sy) = pane::full_size_offset(core, p);
    let mut edge = xoff;
    if edge == 0 {
        edge = w.sx + 1;
    }
    let (top, bottom) = (yoff, yoff + sy);
    let list: Vec<PaneId> = w
        .panes
        .iter()
        .copied()
        .filter(|&n| n != p)
        .filter(|&n| {
            let (nx, ny, nsx, nsy) = pane::full_size_offset(core, n);
            nx.wrapping_add(nsx).wrapping_add(1) == edge
                && overlaps(ny, ny.wrapping_add(nsy).wrapping_sub(1), top, bottom)
        })
        .collect();
    choose_best(core, &list)
}

/// window_pane_find_right.
pub fn pane_find_right(core: &Core, p: Option<PaneId>) -> Option<PaneId> {
    let p = p?;
    let wp = core.panes.get(&p)?;
    let t = wp.tab;
    let w = core.tabs.get(&t)?;
    let (xoff, _, sx, _) = pane::full_size_offset(core, p);
    let mut edge = xoff + sx + 1;
    if edge >= w.sx {
        edge = 0;
    }
    let (top, bottom) = (wp.yoff, wp.yoff + wp.sy);
    let list: Vec<PaneId> = w
        .panes
        .iter()
        .copied()
        .filter(|&n| n != p)
        .filter(|&n| {
            let (nx, ny, _, nsy) = pane::full_size_offset(core, n);
            nx == edge && overlaps(ny, ny.wrapping_add(nsy).wrapping_sub(1), top, bottom)
        })
        .collect();
    choose_best(core, &list)
}

/// window_pane_stack_push: to the front of the tab's last-pane stack.
pub fn pane_stack_push(core: &mut Core, t: TabId, p: PaneId) {
    pane_stack_remove(core, t, p);
    let Some(wp) = core.panes.get_mut(&p) else {
        return;
    };
    wp.flags |= PANE_VISITED;
    if let Some(w) = core.tabs.get_mut(&t) {
        w.last_panes.insert(0, p);
    }
}

/// window_pane_stack_remove.
pub fn pane_stack_remove(core: &mut Core, t: TabId, p: PaneId) {
    let Some(wp) = core.panes.get_mut(&p) else {
        return;
    };
    if wp.flags & PANE_VISITED != 0 {
        wp.flags &= !PANE_VISITED;
        if let Some(w) = core.tabs.get_mut(&t) {
            w.last_panes.retain(|&x| x != p);
        }
    }
}

/// window_set_fill_character: fill-character if it is valid text one cell wide.
pub fn set_fill_character(core: &mut Core, t: TabId) {
    let value = opts::tab_string(core, t, "fill-character");
    let fill = if !value.is_empty() && needs::text_width(&value) == Some(1) {
        Some(value)
    } else {
        None
    };
    if let Some(w) = core.tabs.get_mut(&t) {
        w.fill_character = fill;
    }
}
