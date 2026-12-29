//! The preset layouts (layout-set.c): even-horizontal, even-vertical, main-horizontal (and
//! mirrored), main-vertical (and mirrored), tiled. Each builds a new tree from the tab's
//! panes in order.

use super::layout::{self, CellId, LayoutType};
use super::tab::PANE_MINIMUM;
use super::{needs, notify, opts, tab};
use crate::core::Core;
use crate::ids::*;

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum Arrange {
    EvenH,
    EvenV,
    MainH,
    MainHMirrored,
    MainV,
    MainVMirrored,
    Tiled,
}

const SETS: [(&str, Arrange); 7] = [
    ("even-horizontal", Arrange::EvenH),
    ("even-vertical", Arrange::EvenV),
    ("main-horizontal", Arrange::MainH),
    ("main-horizontal-mirrored", Arrange::MainHMirrored),
    ("main-vertical", Arrange::MainV),
    ("main-vertical-mirrored", Arrange::MainVMirrored),
    ("tiled", Arrange::Tiled),
];

/// layout_set_lookup: an exact name, else an unambiguous prefix.
pub fn lookup(name: &str) -> Option<u32> {
    if let Some(i) = SETS.iter().position(|(n, _)| *n == name) {
        return Some(i as u32);
    }
    let mut matched = None;
    for (i, (n, _)) in SETS.iter().enumerate() {
        if n.starts_with(name) {
            if matched.is_some() {
                return None;
            }
            matched = Some(i as u32);
        }
    }
    matched
}

fn arrange(core: &mut Core, t: TabId, layout: u32) {
    match SETS[layout as usize].1 {
        Arrange::EvenH => even(core, t, LayoutType::LeftRight),
        Arrange::EvenV => even(core, t, LayoutType::TopBottom),
        Arrange::MainH => main_h(core, t, false),
        Arrange::MainHMirrored => main_h(core, t, true),
        Arrange::MainV => main_v(core, t, false),
        Arrange::MainVMirrored => main_v(core, t, true),
        Arrange::Tiled => tiled(core, t),
    }
}

/// layout_set_select: a preset by number (past the last is the last).
pub fn select(core: &mut Core, t: TabId, layout: u32) -> u32 {
    let layout = layout.min(SETS.len() as u32 - 1);
    arrange(core, t, layout);
    if let Some(w) = core.tabs.get_mut(&t) {
        w.last_layout = layout as i32;
    }
    layout
}

/// layout_set_next.
pub fn next(core: &mut Core, t: TabId) -> u32 {
    let last = core.tabs.get(&t).map_or(-1, |w| w.last_layout);
    let mut layout = if last == -1 { 0 } else { last as u32 + 1 };
    if layout > SETS.len() as u32 - 1 {
        layout = 0;
    }
    arrange(core, t, layout);
    if let Some(w) = core.tabs.get_mut(&t) {
        w.last_layout = layout as i32;
    }
    layout
}

/// layout_set_previous.
pub fn previous(core: &mut Core, t: TabId) -> u32 {
    let last = core.tabs.get(&t).map_or(-1, |w| w.last_layout);
    let layout = if last == -1 {
        SETS.len() as u32 - 1
    } else if last == 0 {
        SETS.len() as u32 - 1
    } else {
        last as u32 - 1
    };
    arrange(core, t, layout);
    if let Some(w) = core.tabs.get_mut(&t) {
        w.last_layout = layout as i32;
    }
    layout
}

fn print(core: &Core, t: TabId, from: &str) {
    if let Some(root) = core.tabs[&t].layout.root {
        layout::print_cell(core, t, root, from, 1);
    }
}

/// A new root, the old tree freed (layout_free then layout_create_cell(NULL)).
fn new_root(core: &mut Core, t: TabId) -> CellId {
    layout::free(core, t);
    let l = &mut core.tabs.get_mut(&t).expect("a tab").layout;
    let lc = l.create(None);
    l.root = Some(lc);
    lc
}

fn new_child(core: &mut Core, t: TabId, parent: CellId) -> CellId {
    let l = &mut core.tabs.get_mut(&t).expect("a tab").layout;
    let lc = l.create(Some(parent));
    l.get_mut(parent).cells.push(lc);
    lc
}

/// The end of each preset: offsets, panes, the tab sized to the layout, told and redrawn.
fn finish(core: &mut Core, t: TabId, from: &str) {
    layout::fix_offsets(core, t);
    layout::fix_panes(core, t, None);
    print(core, t, from);
    let root = core.tabs[&t].layout.root.expect("just made");
    let (sx, sy) = {
        let c = core.tabs[&t].layout.get(root);
        (c.sx, c.sy)
    };
    tab::resize(core, t, sx, sy, -1, -1);
    notify::tab(core, "window-layout-changed", t);
    needs::server_redraw_window(core, t);
}

fn panes(core: &Core, t: TabId) -> Vec<PaneId> {
    core.tabs[&t].panes.clone()
}

/// layout_set_even: every pane side by side (or above each other), equal.
fn even(core: &mut Core, t: TabId, kind: LayoutType) {
    print(core, t, "layout_set_even");
    let n = tab::count_panes(core, t);
    if n <= 1 {
        return;
    }
    let (wsx, wsy) = (core.tabs[&t].sx, core.tabs[&t].sy);
    let lc = new_root(core, t);
    let (sx, sy) = if kind == LayoutType::LeftRight {
        ((n * (PANE_MINIMUM + 1) - 1).max(wsx), wsy)
    } else {
        (wsx, (n * (PANE_MINIMUM + 1) - 1).max(wsy))
    };
    layout::set_size(core, t, lc, sx, sy, 0, 0);
    layout::make_node(core, t, lc, kind);

    for p in panes(core, t) {
        let c = new_child(core, t, lc);
        layout::make_leaf(core, t, c, p);
        let cell = core.tabs.get_mut(&t).expect("a tab").layout.get_mut(c);
        cell.sx = wsx;
        cell.sy = wsy;
    }
    layout::spread_cell(core, t, lc);
    finish(core, t, "layout_set_even");
}

/// main-pane-height or -width as a number or percentage of `avail`, or `fallback`.
fn main_size(core: &Core, t: TabId, option: &str, avail: u32, fallback: u32) -> u32 {
    let s = opts::tab_string(core, t, option);
    needs::string_percentage(&s, 0, avail as i64, avail as i64).map_or(fallback, |v| v as u32)
}

/// The main and other sizes along `avail` (the shared part of main-h and main-v).
fn main_other(
    core: &Core,
    t: TabId,
    avail: u32,
    main_opt: &str,
    other_opt: &str,
    fallback: u32,
) -> (u32, u32) {
    let mut main = main_size(core, t, main_opt, avail, fallback);
    let other;
    if main + PANE_MINIMUM >= avail {
        main = if avail <= PANE_MINIMUM + PANE_MINIMUM {
            PANE_MINIMUM
        } else {
            avail - PANE_MINIMUM
        };
        other = PANE_MINIMUM;
    } else {
        let s = opts::tab_string(core, t, other_opt);
        match needs::string_percentage(&s, 0, avail as i64, avail as i64) {
            Err(_) | Ok(0) => other = avail - main,
            Ok(o) => {
                let o = o as u32;
                if o > avail || avail - o < main {
                    other = avail - main;
                } else {
                    other = o;
                    main = avail - o;
                }
            }
        }
    }
    (main, other)
}

/// layout_set_main_h (and mirrored): the first pane across the top (bottom), the rest side
/// by side below (above).
fn main_h(core: &mut Core, t: TabId, mirrored: bool) {
    let from = if mirrored {
        "layout_set_main_h_mirrored"
    } else {
        "layout_set_main_h"
    };
    print(core, t, from);
    let n = tab::count_panes(core, t);
    if n <= 1 {
        return;
    }
    let n = n - 1;
    let (wsx, wsy) = (core.tabs[&t].sx, core.tabs[&t].sy);
    let sy = wsy.wrapping_sub(1);
    let (mainh, otherh) = main_other(core, t, sy, "main-pane-height", "other-pane-height", 24);
    let sx = (n * (PANE_MINIMUM + 1) - 1).max(wsx);

    let lc = new_root(core, t);
    layout::set_size(core, t, lc, sx, mainh + otherh + 1, 0, 0);
    layout::make_node(core, t, lc, LayoutType::TopBottom);
    let all = panes(core, t);

    let add_main = |core: &mut Core| {
        let m = new_child(core, t, lc);
        layout::set_size(core, t, m, sx, mainh, 0, 0);
        layout::make_leaf(core, t, m, all[0]);
    };
    if !mirrored {
        add_main(core);
    }
    let other = new_child(core, t, lc);
    layout::set_size(core, t, other, sx, otherh, 0, 0);
    if n == 1 {
        layout::make_leaf(core, t, other, all[1]);
    } else {
        layout::make_node(core, t, other, LayoutType::LeftRight);
        for &p in &all[1..] {
            let c = new_child(core, t, other);
            layout::set_size(core, t, c, PANE_MINIMUM, otherh, 0, 0);
            layout::make_leaf(core, t, c, p);
        }
        layout::spread_cell(core, t, other);
    }
    if mirrored {
        add_main(core);
    }
    finish(core, t, from);
}

/// layout_set_main_v (and mirrored): the first pane down the left (right), the rest above
/// each other beside it.
fn main_v(core: &mut Core, t: TabId, mirrored: bool) {
    let from = if mirrored {
        "layout_set_main_v_mirrored"
    } else {
        "layout_set_main_v"
    };
    print(core, t, from);
    let n = tab::count_panes(core, t);
    if n <= 1 {
        return;
    }
    let n = n - 1;
    let (wsx, wsy) = (core.tabs[&t].sx, core.tabs[&t].sy);
    let sx = wsx.wrapping_sub(1);
    let (mainw, otherw) = main_other(core, t, sx, "main-pane-width", "other-pane-width", 80);
    let sy = (n * (PANE_MINIMUM + 1) - 1).max(wsy);

    let lc = new_root(core, t);
    layout::set_size(core, t, lc, mainw + otherw + 1, sy, 0, 0);
    layout::make_node(core, t, lc, LayoutType::LeftRight);
    let all = panes(core, t);

    let add_main = |core: &mut Core| {
        let m = new_child(core, t, lc);
        layout::set_size(core, t, m, mainw, sy, 0, 0);
        layout::make_leaf(core, t, m, all[0]);
    };
    if !mirrored {
        add_main(core);
    }
    let other = new_child(core, t, lc);
    layout::set_size(core, t, other, otherw, sy, 0, 0);
    if n == 1 {
        layout::make_leaf(core, t, other, all[1]);
    } else {
        layout::make_node(core, t, other, LayoutType::TopBottom);
        for &p in &all[1..] {
            let c = new_child(core, t, other);
            layout::set_size(core, t, c, otherw, PANE_MINIMUM, 0, 0);
            layout::make_leaf(core, t, c, p);
        }
        layout::spread_cell(core, t, other);
    }
    if mirrored {
        add_main(core);
    }
    finish(core, t, from);
}

/// layout_set_tiled: rows and columns as square as tiled-layout-max-columns allows, the
/// last row and column taking what is left.
pub fn tiled(core: &mut Core, t: TabId) {
    print(core, t, "layout_set_tiled");
    let n = tab::count_panes(core, t);
    if n <= 1 {
        return;
    }
    let max_columns = opts::tab_number(core, t, "tiled-layout-max-columns").max(0) as u32;
    let (mut rows, mut columns) = (1u32, 1u32);
    while rows * columns < n {
        rows += 1;
        if rows * columns < n && (max_columns == 0 || columns < max_columns) {
            columns += 1;
        }
    }
    let (wsx, wsy) = (core.tabs[&t].sx, core.tabs[&t].sy);
    let width = (wsx.wrapping_sub(columns - 1) / columns).max(PANE_MINIMUM);
    let height = (wsy.wrapping_sub(rows - 1) / rows).max(PANE_MINIMUM);

    let lc = new_root(core, t);
    let sx = ((width + 1) * columns - 1).max(wsx);
    let sy = ((height + 1) * rows - 1).max(wsy);
    layout::set_size(core, t, lc, sx, sy, 0, 0);
    layout::make_node(core, t, lc, LayoutType::TopBottom);

    let all = panes(core, t);
    let mut next = 0usize;
    for j in 0..rows {
        if next >= all.len() {
            break;
        }
        let row = new_child(core, t, lc);
        layout::set_size(core, t, row, wsx, height, 0, 0);
        if n - j * columns == 1 || columns == 1 {
            layout::make_leaf(core, t, row, all[next]);
            next += 1;
            continue;
        }
        layout::make_node(core, t, row, LayoutType::LeftRight);
        let mut i = 0u32;
        while i < columns {
            let c = new_child(core, t, row);
            layout::set_size(core, t, c, width, height, 0, 0);
            layout::make_leaf(core, t, c, all[next]);
            next += 1;
            if next >= all.len() {
                break;
            }
            i += 1;
        }
        // The row's last column takes the width left over.
        if i == columns {
            i -= 1;
        }
        let used = (i + 1) * (width + 1) - 1;
        if wsx <= used {
            continue;
        }
        let last = core.tabs[&t].layout.last(row).expect("a row of columns");
        layout::resize_adjust(core, t, last, LayoutType::LeftRight, (wsx - used) as i32);
    }

    // The last row takes the height left over.
    let used = rows * height + rows - 1;
    if wsy > used {
        let last = core.tabs[&t].layout.last(lc).expect("rows");
        layout::resize_adjust(core, t, last, LayoutType::TopBottom, (wsy - used) as i32);
    }
    finish(core, t, "layout_set_tiled");
}

#[cfg(test)]
mod tests {
    use super::lookup;

    #[test]
    fn names_and_prefixes() {
        assert_eq!(lookup("tiled"), Some(6));
        assert_eq!(lookup("even-v"), Some(1));
        assert_eq!(lookup("main-horizontal"), Some(2));
        assert_eq!(lookup("main"), None, "ambiguous");
        assert_eq!(lookup("nope"), None);
    }
}
