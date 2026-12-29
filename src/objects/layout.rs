//! Layouts (layout.c, layout-set.c, layout-custom.c): the tree of cells a tab divides into.
//!
//! The tree is an arena per tab: cells by number, each knowing its parent and its children in
//! order, so the C's walks up parents and across siblings translate one for one. A tab has
//! its root and, while zoomed, the saved root of the unzoomed tree; a pane knows its cell (and
//! its saved one while zoomed).

use crate::ids::PaneId;

pub type CellId = usize;

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum LayoutType {
    LeftRight,
    TopBottom,
    /// A leaf holding a pane.
    Pane,
}

#[derive(Clone, Debug)]
pub struct LayoutCell {
    pub kind: LayoutType,
    pub parent: Option<CellId>,
    pub sx: u32,
    pub sy: u32,
    pub xoff: u32,
    pub yoff: u32,
    pub pane: Option<PaneId>,
    pub cells: Vec<CellId>,
}

/// A tab's cells.
#[derive(Clone, Debug, Default)]
pub struct Layout {
    cells: Vec<Option<LayoutCell>>,
    free: Vec<CellId>,
    pub root: Option<CellId>,
    /// The unzoomed tree while zoomed (saved_layout_root).
    pub saved_root: Option<CellId>,
}

impl Layout {
    /// layout_create_cell: a leaf with no pane, every size and offset UINT_MAX.
    pub fn create(&mut self, parent: Option<CellId>) -> CellId {
        let cell = LayoutCell {
            kind: LayoutType::Pane,
            parent,
            sx: u32::MAX,
            sy: u32::MAX,
            xoff: u32::MAX,
            yoff: u32::MAX,
            pane: None,
            cells: Vec::new(),
        };
        match self.free.pop() {
            Some(id) => {
                self.cells[id] = Some(cell);
                id
            }
            None => {
                self.cells.push(Some(cell));
                self.cells.len() - 1
            }
        }
    }

    pub fn get(&self, id: CellId) -> &LayoutCell {
        self.cells[id].as_ref().expect("a freed layout cell")
    }
    pub fn get_mut(&mut self, id: CellId) -> &mut LayoutCell {
        self.cells[id].as_mut().expect("a freed layout cell")
    }
    pub fn exists(&self, id: CellId) -> bool {
        self.cells.get(id).is_some_and(|c| c.is_some())
    }

    /// Frees a cell and its children; the panes in them are returned so their cell can be
    /// cleared (layout_free_cell set wp->layout_cell to NULL).
    pub fn free_cell(&mut self, id: CellId) -> Vec<PaneId> {
        let mut panes = Vec::new();
        self.free_into(id, &mut panes);
        panes
    }
    fn free_into(&mut self, id: CellId, panes: &mut Vec<PaneId>) {
        let cell = self.cells[id].take().expect("a freed layout cell");
        self.free.push(id);
        match cell.kind {
            LayoutType::LeftRight | LayoutType::TopBottom => {
                for child in cell.cells {
                    self.free_into(child, panes);
                }
            }
            LayoutType::Pane => panes.extend(cell.pane),
        }
    }

    pub fn first(&self, id: CellId) -> Option<CellId> {
        self.get(id).cells.first().copied()
    }
    pub fn last(&self, id: CellId) -> Option<CellId> {
        self.get(id).cells.last().copied()
    }
    fn position(&self, id: CellId) -> Option<(CellId, usize)> {
        let parent = self.get(id).parent?;
        let at = self.get(parent).cells.iter().position(|&c| c == id)?;
        Some((parent, at))
    }
    /// TAILQ_NEXT among its siblings.
    pub fn next(&self, id: CellId) -> Option<CellId> {
        let (parent, at) = self.position(id)?;
        self.get(parent).cells.get(at + 1).copied()
    }
    /// TAILQ_PREV among its siblings.
    pub fn prev(&self, id: CellId) -> Option<CellId> {
        let (parent, at) = self.position(id)?;
        if at == 0 {
            return None;
        }
        Some(self.get(parent).cells[at - 1])
    }

    /// TAILQ_REPLACE in `old`'s parent: `new` takes its place.
    fn replace_child(&mut self, parent: CellId, old: CellId, new: CellId) {
        if let Some(slot) = self.get_mut(parent).cells.iter_mut().find(|c| **c == old) {
            *slot = new;
        }
    }
}

// ---------------------------------------------------------------- layout.c

use super::tab::{PANE_MINIMUM, PANE_SCROLLBARS_LEFT, PANE_STATUS_BOTTOM, PANE_STATUS_TOP};
use super::{log_debug, notify, opts, pane};
use crate::core::Core;
use crate::ids::TabId;

/// u_int plus int, wrapping as C's arithmetic does.
fn add(v: u32, change: i32) -> u32 {
    v.wrapping_add_signed(change)
}

fn lay(core: &Core, t: TabId) -> &Layout {
    &core.tabs[&t].layout
}
fn lay_mut(core: &mut Core, t: TabId) -> &mut Layout {
    &mut core.tabs.get_mut(&t).expect("a tab's layout").layout
}

/// layout_free_cell: the cell and its children go; their panes have no cell.
pub fn free_cell(core: &mut Core, t: TabId, lc: CellId) {
    let freed = lay_mut(core, t).free_cell(lc);
    for p in freed {
        if let Some(wp) = core.panes.get_mut(&p) {
            wp.layout_cell = None;
        }
    }
}

/// layout_print_cell: the tree to the log.
pub fn print_cell(core: &Core, t: TabId, lc: CellId, hdr: &str, n: usize) {
    let c = lay(core, t).get(lc);
    let kind = match c.kind {
        LayoutType::LeftRight => "LEFTRIGHT",
        LayoutType::TopBottom => "TOPBOTTOM",
        LayoutType::Pane => "WINDOWPANE",
    };
    log_debug(&format!(
        "{hdr}:{:n$}{lc} type {kind} [parent {:?}] wp={:?} [{},{} {}x{}]",
        " ", c.parent, c.pane, c.xoff, c.yoff, c.sx, c.sy
    ));
    if c.kind != LayoutType::Pane {
        for child in c.cells.clone() {
            print_cell(core, t, child, hdr, n + 1);
        }
    }
}

/// layout_search_by_border: the cell whose border is at a cell, if any.
pub fn search_by_border(core: &Core, t: TabId, lc: CellId, x: u32, y: u32) -> Option<CellId> {
    let l = lay(core, t);
    let parent = l.get(lc);
    let mut last: Option<CellId> = None;
    for &child in &parent.cells {
        let c = l.get(child);
        if x >= c.xoff && x < c.xoff + c.sx && y >= c.yoff && y < c.yoff + c.sy {
            return search_by_border(core, t, child, x, y);
        }
        let Some(lst) = last else {
            last = Some(child);
            continue;
        };
        let lc2 = l.get(lst);
        match parent.kind {
            LayoutType::LeftRight => {
                if x < c.xoff && x >= lc2.xoff + lc2.sx {
                    return Some(lst);
                }
            }
            LayoutType::TopBottom => {
                if y < c.yoff && y >= lc2.yoff + lc2.sy {
                    return Some(lst);
                }
            }
            LayoutType::Pane => {}
        }
        last = Some(child);
    }
    None
}

/// layout_set_size.
pub fn set_size(core: &mut Core, t: TabId, lc: CellId, sx: u32, sy: u32, xoff: u32, yoff: u32) {
    let c = lay_mut(core, t).get_mut(lc);
    c.sx = sx;
    c.sy = sy;
    c.xoff = xoff;
    c.yoff = yoff;
}

/// layout_make_leaf: the cell holds the pane.
pub fn make_leaf(core: &mut Core, t: TabId, lc: CellId, p: PaneId) {
    let c = lay_mut(core, t).get_mut(lc);
    c.kind = LayoutType::Pane;
    c.cells.clear();
    c.pane = Some(p);
    if let Some(wp) = core.panes.get_mut(&p) {
        wp.layout_cell = Some(lc);
    }
}

/// layout_make_node: the cell holds cells; a pane it held has none.
pub fn make_node(core: &mut Core, t: TabId, lc: CellId, kind: LayoutType) {
    if kind == LayoutType::Pane {
        super::needs::fatal("bad layout type");
    }
    let c = lay_mut(core, t).get_mut(lc);
    c.kind = kind;
    c.cells.clear();
    if let Some(p) = c.pane.take() {
        if let Some(wp) = core.panes.get_mut(&p) {
            wp.layout_cell = None;
        }
    }
}

fn fix_offsets1(l: &mut Layout, lc: CellId) {
    let c = l.get(lc).clone();
    if c.kind == LayoutType::LeftRight {
        let mut xoff = c.xoff;
        for child in c.cells {
            let cc = l.get_mut(child);
            cc.xoff = xoff;
            cc.yoff = c.yoff;
            let (kind, sx) = (cc.kind, cc.sx);
            if kind != LayoutType::Pane {
                fix_offsets1(l, child);
            }
            xoff = xoff.wrapping_add(sx).wrapping_add(1);
        }
    } else {
        let mut yoff = c.yoff;
        for child in c.cells {
            let cc = l.get_mut(child);
            cc.xoff = c.xoff;
            cc.yoff = yoff;
            let (kind, sy) = (cc.kind, cc.sy);
            if kind != LayoutType::Pane {
                fix_offsets1(l, child);
            }
            yoff = yoff.wrapping_add(sy).wrapping_add(1);
        }
    }
}

/// layout_fix_offsets: offsets from sizes, from the root at 0,0.
pub fn fix_offsets(core: &mut Core, t: TabId) {
    let l = lay_mut(core, t);
    let Some(root) = l.root else { return };
    let c = l.get_mut(root);
    c.xoff = 0;
    c.yoff = 0;
    fix_offsets1(l, root);
}

fn cell_is_top(l: &Layout, mut lc: CellId) -> bool {
    while Some(lc) != l.root {
        let Some(next) = l.get(lc).parent else { break };
        if l.get(next).kind == LayoutType::TopBottom && l.first(next) != Some(lc) {
            return false;
        }
        lc = next;
    }
    true
}

fn cell_is_bottom(l: &Layout, mut lc: CellId) -> bool {
    while Some(lc) != l.root {
        let Some(next) = l.get(lc).parent else { break };
        if l.get(next).kind == LayoutType::TopBottom && l.last(next) != Some(lc) {
            return false;
        }
        lc = next;
    }
    true
}

/// layout_add_horizontal_border: the topmost or bottom panes give a line to the pane status.
fn add_horizontal_border(l: &Layout, lc: CellId, status: i64) -> bool {
    if status == PANE_STATUS_TOP {
        return cell_is_top(l, lc);
    }
    if status == PANE_STATUS_BOTTOM {
        return cell_is_bottom(l, lc);
    }
    false
}

/// layout_fix_panes: each pane's place and size from its cell (less a pane status line and
/// a scrollbar), resized to it. `skip` keeps its size.
pub fn fix_panes(core: &mut Core, t: TabId, skip: Option<PaneId>) {
    let Some(w) = core.tabs.get(&t) else { return };
    let status = opts::tab_number(core, t, "pane-border-status");
    let scrollbars = opts::tab_number(core, t, "pane-scrollbars");
    let sb_pos = opts::tab_number(core, t, "pane-scrollbars-position");
    let panes = w.panes.clone();
    for p in panes {
        let Some(wp) = core.panes.get(&p) else {
            continue;
        };
        let Some(lc) = wp.layout_cell else { continue };
        if Some(p) == skip {
            continue;
        }
        let l = lay(core, t);
        let c = l.get(lc);
        let (mut xoff, mut yoff, mut sx, mut sy) = (c.xoff, c.yoff, c.sx, c.sy);
        if add_horizontal_border(l, lc, status) {
            if status == PANE_STATUS_TOP {
                yoff = yoff.wrapping_add(1);
            }
            sy = sy.wrapping_sub(1);
        }
        let show = pane::show_scrollbar(core, p, scrollbars);
        let wp = core.panes.get_mut(&p).expect("checked above");
        if show {
            let sb_w = wp.scrollbar_style.width.max(1);
            let sb_pad = wp.scrollbar_style.pad.max(0);
            let min = PANE_MINIMUM as i32;
            if sb_pos == PANE_SCROLLBARS_LEFT {
                if sx as i32 - sb_w < min {
                    xoff = add(xoff, sx as i32 - min);
                    sx = PANE_MINIMUM;
                } else {
                    sx = add(sx, -sb_w - sb_pad);
                    xoff = add(xoff, sb_w + sb_pad);
                }
            } else if sx as i32 - sb_w - sb_pad < min {
                sx = PANE_MINIMUM;
            } else {
                sx = add(sx, -sb_w - sb_pad);
            }
            wp.flags |= pane::PANE_REDRAWSCROLLBAR;
        }
        wp.xoff = xoff;
        wp.yoff = yoff;
        pane::resize(core, p, sx, sy);
    }
}

/// layout_count_cells: the leaves under a cell.
pub fn count_cells(l: &Layout, lc: CellId) -> u32 {
    let c = l.get(lc);
    match c.kind {
        LayoutType::Pane => 1,
        _ => c.cells.iter().map(|&x| count_cells(l, x)).sum(),
    }
}

/// layout_resize_check: how much a cell can give up in a direction.
fn resize_check(core: &Core, t: TabId, l: &Layout, lc: CellId, kind: LayoutType) -> u32 {
    let status = opts::tab_number(core, t, "pane-border-status");
    let scrollbars = opts::tab_number(core, t, "pane-scrollbars");
    let (sb_width, sb_pad) = core
        .tabs
        .get(&t)
        .and_then(|w| w.active)
        .and_then(|a| core.panes.get(&a))
        .map_or((1, 0), |wp| {
            (wp.scrollbar_style.width, wp.scrollbar_style.pad)
        });
    let c = l.get(lc);
    if c.kind == LayoutType::Pane {
        let (available, minimum) = if kind == LayoutType::LeftRight {
            let min = if scrollbars != 0 {
                add(PANE_MINIMUM, sb_width + sb_pad)
            } else {
                PANE_MINIMUM
            };
            (c.sx, min)
        } else {
            let min = if add_horizontal_border(l, lc, status) {
                PANE_MINIMUM + 1
            } else {
                PANE_MINIMUM
            };
            (c.sy, min)
        };
        if available > minimum {
            available - minimum
        } else {
            0
        }
    } else if c.kind == kind {
        c.cells.iter().fold(0u32, |a, &x| {
            a.wrapping_add(resize_check(core, t, l, x, kind))
        })
    } else {
        c.cells
            .iter()
            .map(|&x| resize_check(core, t, l, x, kind))
            .min()
            .unwrap_or(u32::MAX)
    }
}

fn check(core: &Core, t: TabId, lc: CellId, kind: LayoutType) -> u32 {
    resize_check(core, t, lay(core, t), lc, kind)
}

/// layout_resize_adjust: a cell's size changed by `change`, its children evenly (bounded by
/// the caller to what is available).
pub fn resize_adjust(core: &mut Core, t: TabId, lc: CellId, kind: LayoutType, mut change: i32) {
    {
        let c = lay_mut(core, t).get_mut(lc);
        if kind == LayoutType::LeftRight {
            c.sx = add(c.sx, change);
        } else {
            c.sy = add(c.sy, change);
        }
    }
    let c = lay(core, t).get(lc).clone();
    if c.kind != kind {
        for child in c.cells {
            resize_adjust(core, t, child, kind, change);
        }
        return;
    }
    // Same direction: each child by one in turn until done.
    while change != 0 {
        for &child in &c.cells {
            if change == 0 {
                break;
            }
            if change > 0 {
                resize_adjust(core, t, child, kind, 1);
                change -= 1;
                continue;
            }
            if check(core, t, child, kind) > 0 {
                resize_adjust(core, t, child, kind, -1);
                change += 1;
            }
        }
    }
}

/// layout_destroy_cell: a cell goes and its space joins its neighbour (the next, or for the
/// first the one after it); a parent left with one cell is replaced by it. `root` is the
/// tree's root (the tab's, or a tree being parsed).
pub fn destroy_cell(core: &mut Core, t: TabId, lc: CellId, root: &mut Option<CellId>) {
    let Some(parent) = lay(core, t).get(lc).parent else {
        free_cell(core, t, lc);
        *root = None;
        return;
    };
    let l = lay(core, t);
    let other = if l.first(parent) == Some(lc) {
        l.next(lc)
    } else {
        l.prev(lc)
    };
    let pkind = l.get(parent).kind;
    let (lsx, lsy) = (l.get(lc).sx, l.get(lc).sy);
    if let Some(o) = other {
        if pkind == LayoutType::LeftRight {
            resize_adjust(core, t, o, pkind, lsx.wrapping_add(1) as i32);
        } else {
            resize_adjust(core, t, o, pkind, lsy.wrapping_add(1) as i32);
        }
    }

    lay_mut(core, t).get_mut(parent).cells.retain(|&x| x != lc);
    free_cell(core, t, lc);

    // A parent with one cell left is replaced by that cell.
    let l = lay(core, t);
    if l.get(parent).cells.len() == 1 {
        let only = l.get(parent).cells[0];
        let grand = l.get(parent).parent;
        let lm = lay_mut(core, t);
        lm.get_mut(parent).cells.clear();
        lm.get_mut(only).parent = grand;
        match grand {
            None => {
                let c = lm.get_mut(only);
                c.xoff = 0;
                c.yoff = 0;
                *root = Some(only);
            }
            Some(g) => lm.replace_child(g, parent, only),
        }
        free_cell(core, t, parent);
    }
}

/// layout_init: one cell the tab's size holding the pane.
pub fn init(core: &mut Core, t: TabId, p: PaneId) {
    let (sx, sy) = (core.tabs[&t].sx, core.tabs[&t].sy);
    let lc = lay_mut(core, t).create(None);
    lay_mut(core, t).root = Some(lc);
    set_size(core, t, lc, sx, sy, 0, 0);
    make_leaf(core, t, lc, p);
    fix_panes(core, t, None);
}

/// layout_free: the tab's tree goes.
pub fn free(core: &mut Core, t: TabId) {
    if let Some(root) = lay(core, t).root {
        free_cell(core, t, root);
    }
}

/// layout_resize: the whole layout to a new tab size, never below what its panes need; a
/// layout below its minimum grows by the difference.
pub fn resize(core: &mut Core, t: TabId, sx: u32, sy: u32) {
    let Some(lc) = lay(core, t).root else { return };
    let mut xchange = sx.wrapping_sub(lay(core, t).get(lc).sx) as i32;
    let xlimit = check(core, t, lc, LayoutType::LeftRight) as i32;
    if xchange < 0 && xchange < -xlimit {
        xchange = -xlimit;
    }
    if xlimit == 0 {
        let csx = lay(core, t).get(lc).sx;
        xchange = if sx <= csx {
            0
        } else {
            sx.wrapping_sub(csx) as i32
        };
    }
    if xchange != 0 {
        resize_adjust(core, t, lc, LayoutType::LeftRight, xchange);
    }

    let mut ychange = sy.wrapping_sub(lay(core, t).get(lc).sy) as i32;
    let ylimit = check(core, t, lc, LayoutType::TopBottom) as i32;
    if ychange < 0 && ychange < -ylimit {
        ychange = -ylimit;
    }
    if ylimit == 0 {
        let csy = lay(core, t).get(lc).sy;
        ychange = if sy <= csy {
            0
        } else {
            sy.wrapping_sub(csy) as i32
        };
    }
    if ychange != 0 {
        resize_adjust(core, t, lc, LayoutType::TopBottom, ychange);
    }

    fix_offsets(core, t);
    fix_panes(core, t, None);
}

/// The pane's cell and its nearest ancestor of `kind`: (the child of that ancestor on the
/// way, the ancestor).
fn parent_of_type(l: &Layout, mut lc: CellId, kind: LayoutType) -> Option<(CellId, CellId)> {
    let mut parent = l.get(lc).parent;
    while let Some(p) = parent {
        if l.get(p).kind == kind {
            return Some((lc, p));
        }
        lc = p;
        parent = l.get(lc).parent;
    }
    None
}

/// layout_resize_pane_to: a pane to an absolute size in a direction.
pub fn resize_pane_to(core: &mut Core, p: PaneId, kind: LayoutType, new_size: u32) {
    let Some(wp) = core.panes.get(&p) else { return };
    let t = wp.tab;
    let Some(lc) = wp.layout_cell else { return };
    let l = lay(core, t);
    let Some((lc, parent)) = parent_of_type(l, lc, kind) else {
        return;
    };
    let size = if kind == LayoutType::LeftRight {
        l.get(lc).sx
    } else {
        l.get(lc).sy
    };
    let change = if l.last(parent) == Some(lc) {
        size.wrapping_sub(new_size) as i32
    } else {
        new_size.wrapping_sub(size) as i32
    };
    resize_pane(core, p, kind, change, true);
}

/// layout_resize_layout: grow or shrink a cell as far as its neighbours allow, then offsets,
/// panes and window-layout-changed.
pub fn resize_layout(
    core: &mut Core,
    t: TabId,
    lc: CellId,
    kind: LayoutType,
    change: i32,
    opposite: bool,
) {
    let mut needed = change;
    while needed != 0 {
        let size = if change > 0 {
            let s = resize_pane_grow(core, t, lc, kind, needed, opposite);
            needed -= s;
            s
        } else {
            let s = resize_pane_shrink(core, t, lc, kind, needed);
            needed += s;
            s
        };
        if size == 0 {
            break;
        }
    }
    fix_offsets(core, t);
    fix_panes(core, t, None);
    notify::tab(core, "window-layout-changed", t);
}

/// layout_resize_pane: a pane by `change` in a direction (its last cell moves the border
/// before it).
pub fn resize_pane(core: &mut Core, p: PaneId, kind: LayoutType, change: i32, opposite: bool) {
    let Some(wp) = core.panes.get(&p) else { return };
    let t = wp.tab;
    let Some(lc) = wp.layout_cell else { return };
    let l = lay(core, t);
    let Some((mut lc, parent)) = parent_of_type(l, lc, kind) else {
        return;
    };
    if l.last(parent) == Some(lc) {
        match l.prev(lc) {
            Some(prev) => lc = prev,
            None => return,
        }
    }
    resize_layout(core, t, lc, kind, change, opposite);
}

/// layout_resize_pane_grow: take from the first cell after (or with `opposite`, before) that
/// can give.
fn resize_pane_grow(
    core: &mut Core,
    t: TabId,
    lc: CellId,
    kind: LayoutType,
    needed: i32,
    opposite: bool,
) -> i32 {
    let mut size = 0u32;
    let mut remove = lay(core, t).next(lc);
    while let Some(r) = remove {
        size = check(core, t, r, kind);
        if size > 0 {
            break;
        }
        remove = lay(core, t).next(r);
    }
    if opposite && remove.is_none() {
        remove = lay(core, t).prev(lc);
        while let Some(r) = remove {
            size = check(core, t, r, kind);
            if size > 0 {
                break;
            }
            remove = lay(core, t).prev(r);
        }
    }
    let Some(remove) = remove else { return 0 };
    if size > needed as u32 {
        size = needed as u32;
    }
    resize_adjust(core, t, lc, kind, size as i32);
    resize_adjust(core, t, remove, kind, -(size as i32));
    size as i32
}

/// layout_resize_pane_shrink: give from this cell or the first before it that can, to the
/// one after.
fn resize_pane_shrink(core: &mut Core, t: TabId, lc: CellId, kind: LayoutType, needed: i32) -> i32 {
    let mut remove = Some(lc);
    let mut size = 0u32;
    while let Some(r) = remove {
        size = check(core, t, r, kind);
        if size != 0 {
            break;
        }
        remove = lay(core, t).prev(r);
    }
    let Some(remove) = remove else { return 0 };
    let Some(addc) = lay(core, t).next(lc) else {
        return 0;
    };
    if size > (-needed) as u32 {
        size = (-needed) as u32;
    }
    resize_adjust(core, t, addc, kind, size as i32);
    resize_adjust(core, t, remove, kind, -(size as i32));
    size as i32
}

/// layout_assign_pane: the pane into a newly split cell, the others fixed (and it, unless
/// `do_not_resize`).
pub fn assign_pane(core: &mut Core, t: TabId, lc: CellId, p: PaneId, do_not_resize: bool) {
    make_leaf(core, t, lc, p);
    fix_panes(core, t, if do_not_resize { Some(p) } else { None });
}

/// layout_new_pane_size: a cell's share of a resized parent, in proportion to its old size.
fn new_pane_size(
    core: &Core,
    t: TabId,
    previous: u32,
    lc: CellId,
    kind: LayoutType,
    size: u32,
    count_left: u32,
    size_left: u32,
) -> u32 {
    if count_left == 1 {
        return size_left;
    }
    let available = check(core, t, lc, kind);
    let c = lay(core, t).get(lc);
    let mut min = (PANE_MINIMUM + 1).wrapping_mul(count_left - 1);
    let new_size = if kind == LayoutType::LeftRight {
        if c.sx.wrapping_sub(available) > min {
            min = c.sx.wrapping_sub(available);
        }
        ((c.sx as u64 * size as u64) / previous.max(1) as u64) as u32
    } else {
        if c.sy.wrapping_sub(available) > min {
            min = c.sy.wrapping_sub(available);
        }
        ((c.sy as u64 * size as u64) / previous.max(1) as u64) as u32
    };
    let max = size_left.wrapping_sub(min);
    let mut new_size = new_size;
    if new_size > max {
        new_size = max;
    }
    if new_size < PANE_MINIMUM {
        new_size = PANE_MINIMUM;
    }
    new_size
}

/// layout_set_size_check: whether a cell and its children fit `size`.
fn set_size_check(core: &Core, t: TabId, lc: CellId, kind: LayoutType, size: i32) -> bool {
    let c = lay(core, t).get(lc).clone();
    if c.kind == LayoutType::Pane {
        return size >= PANE_MINIMUM as i32;
    }
    let mut available = size as u32;
    let count = c.cells.len() as u32;
    if c.kind == kind {
        if available < (count * 2).wrapping_sub(1) {
            return false;
        }
        let previous = if kind == LayoutType::LeftRight {
            c.sx
        } else {
            c.sy
        };
        for (idx, &child) in c.cells.iter().enumerate() {
            let idx = idx as u32;
            let new_size = new_pane_size(
                core,
                t,
                previous,
                child,
                kind,
                size as u32,
                count - idx,
                available,
            );
            if idx == count - 1 {
                if new_size > available {
                    return false;
                }
                available -= new_size;
            } else {
                if new_size + 1 > available {
                    return false;
                }
                available -= new_size + 1;
            }
            if !set_size_check(core, t, child, kind, new_size as i32) {
                return false;
            }
        }
    } else {
        for &child in &c.cells {
            if lay(core, t).get(child).kind == LayoutType::Pane {
                continue;
            }
            if !set_size_check(core, t, child, kind, size) {
                return false;
            }
        }
    }
    true
}

/// layout_resize_child_cells: children resized to fit their cell.
fn resize_child_cells(core: &mut Core, t: TabId, lc: CellId) {
    let c = lay(core, t).get(lc).clone();
    if c.kind == LayoutType::Pane {
        return;
    }
    let count = c.cells.len() as u32;
    let mut previous = 0u32;
    for &child in &c.cells {
        let cc = lay(core, t).get(child);
        previous = previous.wrapping_add(if c.kind == LayoutType::LeftRight {
            cc.sx
        } else {
            cc.sy
        });
    }
    previous = previous.wrapping_add(count.wrapping_sub(1));
    let mut available = if c.kind == LayoutType::LeftRight {
        c.sx
    } else {
        c.sy
    };

    for (idx, &child) in c.cells.iter().enumerate() {
        let idx = idx as u32;
        let c = lay(core, t).get(lc).clone();
        if c.kind == LayoutType::TopBottom {
            let cc = lay_mut(core, t).get_mut(child);
            cc.sx = c.sx;
            cc.xoff = c.xoff;
        } else {
            let n = new_pane_size(
                core,
                t,
                previous,
                child,
                c.kind,
                c.sx,
                count - idx,
                available,
            );
            lay_mut(core, t).get_mut(child).sx = n;
            available = available.wrapping_sub(n + 1);
        }
        if c.kind == LayoutType::LeftRight {
            lay_mut(core, t).get_mut(child).sy = c.sy;
        } else {
            let n = new_pane_size(
                core,
                t,
                previous,
                child,
                c.kind,
                c.sy,
                count - idx,
                available,
            );
            lay_mut(core, t).get_mut(child).sy = n;
            available = available.wrapping_sub(n + 1);
        }
        resize_child_cells(core, t, child);
    }
}

/// layout_split_pane: split a pane's cell (or with SPAWN_FULLSIZE the whole tab) in two;
/// `size` is the new part's size, or None for half. The new cell, to be given its pane by
/// [`assign_pane`]; None when there is no room.
pub fn split_pane(
    core: &mut Core,
    p: PaneId,
    kind: LayoutType,
    size: Option<i32>,
    flags: u32,
) -> Option<CellId> {
    use super::spawn::{SPAWN_BEFORE, SPAWN_FULLSIZE};
    let wp = core.panes.get(&p)?;
    let t = wp.tab;
    let (sb_width, sb_pad) = (wp.scrollbar_style.width, wp.scrollbar_style.pad);
    let full_size = flags & SPAWN_FULLSIZE != 0;
    let before = flags & SPAWN_BEFORE != 0;
    let lc = if full_size {
        lay(core, t).root?
    } else {
        wp.layout_cell?
    };
    let status = opts::tab_number(core, t, "pane-border-status");
    let scrollbars = opts::tab_number(core, t, "pane-scrollbars");

    let c = lay(core, t).get(lc).clone();
    let (sx, sy, xoff, yoff) = (c.sx, c.sy, c.xoff, c.yoff);

    match kind {
        LayoutType::LeftRight => {
            let minimum = if scrollbars != 0 {
                add(PANE_MINIMUM * 2, sb_width + sb_pad)
            } else {
                PANE_MINIMUM * 2 + 1
            };
            if sx < minimum {
                return None;
            }
        }
        LayoutType::TopBottom => {
            let minimum = if add_horizontal_border(lay(core, t), lc, status) {
                PANE_MINIMUM * 2 + 2
            } else {
                PANE_MINIMUM * 2 + 1
            };
            if sy < minimum {
                return None;
            }
        }
        LayoutType::Pane => super::needs::fatal("bad layout type"),
    }

    let saved_size = if kind == LayoutType::LeftRight {
        sx
    } else {
        sy
    };
    let mut size2 = match size {
        None => ((saved_size + 1) / 2).wrapping_sub(1),
        Some(sz) if sz < 0 => ((saved_size + 1) / 2).wrapping_sub(1),
        Some(sz) if before => saved_size.wrapping_sub(sz as u32).wrapping_sub(1),
        Some(sz) => sz as u32,
    };
    if size2 < PANE_MINIMUM {
        size2 = PANE_MINIMUM;
    } else if size2 > saved_size.wrapping_sub(2) {
        size2 = saved_size.wrapping_sub(2);
    }
    let size1 = saved_size.wrapping_sub(1).wrapping_sub(size2);
    let new_size = if before { size2 } else { size1 };

    if full_size && !set_size_check(core, t, lc, kind, new_size as i32) {
        return None;
    }

    let mut resize_first = false;
    let lcnew;
    let parent = c.parent;
    if parent.is_some_and(|pp| lay(core, t).get(pp).kind == kind) {
        // The parent splits this way: a new cell beside this one.
        let pp = parent.expect("checked");
        lcnew = lay_mut(core, t).create(Some(pp));
        let l = lay_mut(core, t);
        let at = l
            .get(pp)
            .cells
            .iter()
            .position(|&x| x == lc)
            .expect("its parent lists it");
        let at = if before { at } else { at + 1 };
        l.get_mut(pp).cells.insert(at, lcnew);
    } else if full_size && parent.is_none() && c.kind == kind {
        // A full size pane the same way as the root: under the root, the rest made room first.
        if c.kind == LayoutType::LeftRight {
            lay_mut(core, t).get_mut(lc).sx = new_size;
            resize_child_cells(core, t, lc);
            lay_mut(core, t).get_mut(lc).sx = saved_size;
        } else if c.kind == LayoutType::TopBottom {
            lay_mut(core, t).get_mut(lc).sy = new_size;
            resize_child_cells(core, t, lc);
            lay_mut(core, t).get_mut(lc).sy = saved_size;
        }
        resize_first = true;
        lcnew = lay_mut(core, t).create(Some(lc));
        let rest = saved_size.wrapping_sub(1).wrapping_sub(new_size);
        if c.kind == LayoutType::LeftRight {
            set_size(core, t, lcnew, rest, sy, 0, 0);
        } else {
            set_size(core, t, lcnew, sx, rest, 0, 0);
        }
        let l = lay_mut(core, t);
        if before {
            l.get_mut(lc).cells.insert(0, lcnew);
        } else {
            l.get_mut(lc).cells.push(lcnew);
        }
    } else {
        // A new parent in this cell's place, holding it and the new cell.
        let lcparent = lay_mut(core, t).create(parent);
        make_node(core, t, lcparent, kind);
        set_size(core, t, lcparent, sx, sy, xoff, yoff);
        match parent {
            None => lay_mut(core, t).root = Some(lcparent),
            Some(pp) => lay_mut(core, t).replace_child(pp, lc, lcparent),
        }
        let l = lay_mut(core, t);
        l.get_mut(lc).parent = Some(lcparent);
        l.get_mut(lcparent).cells.insert(0, lc);
        lcnew = l.create(Some(lcparent));
        if before {
            l.get_mut(lcparent).cells.insert(0, lcnew);
        } else {
            l.get_mut(lcparent).cells.push(lcnew);
        }
    }
    let (lc1, lc2) = if before { (lcnew, lc) } else { (lc, lcnew) };

    if !resize_first && kind == LayoutType::LeftRight {
        set_size(core, t, lc1, size1, sy, xoff, yoff);
        let x2 = xoff.wrapping_add(lay(core, t).get(lc1).sx).wrapping_add(1);
        set_size(core, t, lc2, size2, sy, x2, yoff);
    } else if !resize_first && kind == LayoutType::TopBottom {
        set_size(core, t, lc1, sx, size1, xoff, yoff);
        let y2 = yoff.wrapping_add(lay(core, t).get(lc1).sy).wrapping_add(1);
        set_size(core, t, lc2, sx, size2, xoff, y2);
    }
    if full_size {
        if !resize_first {
            resize_child_cells(core, t, lc);
        }
        fix_offsets(core, t);
    } else {
        make_leaf(core, t, lc, p);
    }
    Some(lcnew)
}

/// layout_close_pane: its cell goes, the space to its neighbour, window-layout-changed.
pub fn close_pane(core: &mut Core, p: PaneId) {
    let Some(wp) = core.panes.get(&p) else { return };
    let t = wp.tab;
    let Some(lc) = wp.layout_cell else { return };
    let mut root = lay(core, t).root;
    destroy_cell(core, t, lc, &mut root);
    lay_mut(core, t).root = root;
    if root.is_some() {
        fix_offsets(core, t);
        fix_panes(core, t, None);
    }
    notify::tab(core, "window-layout-changed", t);
}

/// layout_spread_cell: a parent's children made equal; whether anything changed.
pub fn spread_cell(core: &mut Core, t: TabId, parent: CellId) -> bool {
    let c = lay(core, t).get(parent).clone();
    let number = c.cells.len() as u32;
    if number <= 1 {
        return false;
    }
    let status = opts::tab_number(core, t, "pane-border-status");
    let size = match c.kind {
        LayoutType::LeftRight => c.sx,
        LayoutType::TopBottom => {
            if add_horizontal_border(lay(core, t), parent, status) {
                c.sy.wrapping_sub(1)
            } else {
                c.sy
            }
        }
        LayoutType::Pane => return false,
    };
    if size < number - 1 {
        return false;
    }
    let each = (size - (number - 1)) / number;
    if each == 0 {
        return false;
    }
    // What is left after the even share.
    let mut remainder = size.wrapping_sub(number * (each + 1)).wrapping_add(1);

    let mut changed = false;
    for &lc in &c.cells {
        let mut change: i32;
        if c.kind == LayoutType::LeftRight {
            change = each as i32 - lay(core, t).get(lc).sx as i32;
            if remainder > 0 {
                change += 1;
                remainder -= 1;
            }
            resize_adjust(core, t, lc, LayoutType::LeftRight, change);
        } else {
            let mut this = if add_horizontal_border(lay(core, t), lc, status) {
                each + 1
            } else {
                each
            };
            if remainder > 0 {
                this += 1;
                remainder -= 1;
            }
            change = this as i32 - lay(core, t).get(lc).sy as i32;
            resize_adjust(core, t, lc, LayoutType::TopBottom, change);
        }
        if change != 0 {
            changed = true;
        }
    }
    changed
}

/// layout_spread_out: the first ancestor of the pane's cell whose children can be made equal.
pub fn spread_out(core: &mut Core, p: PaneId) {
    let Some(wp) = core.panes.get(&p) else { return };
    let t = wp.tab;
    let Some(lc) = wp.layout_cell else { return };
    let mut parent = lay(core, t).get(lc).parent;
    while let Some(pp) = parent {
        if spread_cell(core, t, pp) {
            fix_offsets(core, t);
            fix_panes(core, t, None);
            break;
        }
        parent = lay(core, t).get(pp).parent;
    }
}
