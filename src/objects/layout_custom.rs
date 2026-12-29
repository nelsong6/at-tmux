//! Layouts as text (layout-custom.c): `checksum,WxH,X,Y{...}` with `,pane` on leaves, `{}`
//! for left-right and `[]` for top-bottom. Dumped for `#{tab_layout}` and the session set,
//! parsed by `layout select` with a layout string.

use super::layout::{self, CellId, Layout, LayoutType};
use super::{log_debug, notify, tab};
use crate::core::Core;
use crate::ids::*;

/// layout_find_bottomright.
fn find_bottomright(l: &Layout, mut lc: CellId) -> CellId {
    while l.get(lc).kind != LayoutType::Pane {
        lc = l.last(lc).expect("a node has cells");
    }
    lc
}

/// layout_checksum: tmux's 16-bit rotate-and-add.
pub fn checksum(layout: &str) -> u16 {
    let mut csum: u16 = 0;
    for b in layout.bytes() {
        csum = (csum >> 1).wrapping_add((csum & 1) << 15);
        csum = csum.wrapping_add(b as i8 as i16 as u16);
    }
    csum
}

/// layout_append: one cell and its children. Err when it would pass 8191 bytes (the C's
/// buffer), whose dump is then none.
fn append(l: &Layout, lc: CellId, buf: &mut String) -> Result<(), ()> {
    const LIMIT: usize = 8192;
    let c = l.get(lc);
    let tmp = match c.pane {
        Some(p) => format!("{}x{},{},{},{}", c.sx, c.sy, c.xoff, c.yoff, p.0),
        None => format!("{}x{},{},{}", c.sx, c.sy, c.xoff, c.yoff),
    };
    if tmp.len() > 63 {
        return Err(());
    }
    buf.push_str(&tmp);
    if buf.len() >= LIMIT {
        return Err(());
    }
    let brackets = match c.kind {
        LayoutType::LeftRight => Some(('{', '}')),
        LayoutType::TopBottom => Some(('[', ']')),
        LayoutType::Pane => None,
    };
    if let Some((open, close)) = brackets {
        buf.push(open);
        if buf.len() >= LIMIT {
            return Err(());
        }
        for &child in &c.cells {
            append(l, child, buf)?;
            buf.push(',');
            if buf.len() >= LIMIT {
                return Err(());
            }
        }
        buf.pop();
        buf.push(close);
    }
    Ok(())
}

/// layout_dump: the tree from `root` as text, or None if too long.
pub fn dump(core: &Core, t: TabId, root: CellId) -> Option<String> {
    let l = &core.tabs.get(&t)?.layout;
    let mut buf = String::new();
    append(l, root, &mut buf).ok()?;
    Some(format!("{:04x},{buf}", checksum(&buf)))
}

/// layout_check: each child spans its parent and their sizes add up.
fn check(l: &Layout, lc: CellId) -> bool {
    let c = l.get(lc);
    let mut n = 0u32;
    match c.kind {
        LayoutType::Pane => {}
        LayoutType::LeftRight => {
            for &child in &c.cells {
                let cc = l.get(child);
                if cc.sy != c.sy || !check(l, child) {
                    return false;
                }
                n = n.wrapping_add(cc.sx + 1);
            }
            if n.wrapping_sub(1) != c.sx {
                return false;
            }
        }
        LayoutType::TopBottom => {
            for &child in &c.cells {
                let cc = l.get(child);
                if cc.sx != c.sx || !check(l, child) {
                    return false;
                }
                n = n.wrapping_add(cc.sy + 1);
            }
            if n.wrapping_sub(1) != c.sy {
                return false;
            }
        }
    }
    true
}

/// A run of digits at `at` as sscanf's %u reads it.
fn digits(s: &[u8], at: &mut usize) -> Option<u32> {
    let start = *at;
    while *at < s.len() && s[*at].is_ascii_digit() {
        *at += 1;
    }
    if *at == start {
        return None;
    }
    std::str::from_utf8(&s[start..*at])
        .ok()?
        .parse::<u64>()
        .ok()
        .map(|v| v as u32)
}

/// layout_construct: a cell (and its children) from the text at `at`.
fn construct(l: &mut Layout, parent: Option<CellId>, s: &[u8], at: &mut usize) -> Option<CellId> {
    if !s.get(*at).is_some_and(u8::is_ascii_digit) {
        return None;
    }
    let sx = digits(s, at)?;
    if s.get(*at) != Some(&b'x') {
        return None;
    }
    *at += 1;
    let sy = digits(s, at)?;
    if s.get(*at) != Some(&b',') {
        return None;
    }
    *at += 1;
    let xoff = digits(s, at)?;
    if s.get(*at) != Some(&b',') {
        return None;
    }
    *at += 1;
    let yoff = digits(s, at)?;
    // A pane number, unless what follows the comma is the next cell's size.
    if s.get(*at) == Some(&b',') {
        let saved = *at;
        *at += 1;
        while s.get(*at).is_some_and(u8::is_ascii_digit) {
            *at += 1;
        }
        if s.get(*at) == Some(&b'x') {
            *at = saved;
        }
    }

    let lc = l.create(parent);
    {
        let c = l.get_mut(lc);
        c.sx = sx;
        c.sy = sy;
        c.xoff = xoff;
        c.yoff = yoff;
    }
    match s.get(*at) {
        None | Some(b',') | Some(b'}') | Some(b']') => return Some(lc),
        Some(b'{') => l.get_mut(lc).kind = LayoutType::LeftRight,
        Some(b'[') => l.get_mut(lc).kind = LayoutType::TopBottom,
        Some(_) => {
            l.free_cell(lc);
            return None;
        }
    }
    loop {
        *at += 1;
        let Some(child) = construct(l, Some(lc), s, at) else {
            l.free_cell(lc);
            return None;
        };
        l.get_mut(lc).cells.push(child);
        if s.get(*at) != Some(&b',') {
            break;
        }
    }
    let close = match l.get(lc).kind {
        LayoutType::LeftRight => b'}',
        _ => b']',
    };
    if s.get(*at) != Some(&close) {
        l.free_cell(lc);
        return None;
    }
    *at += 1;
    Some(lc)
}

/// layout_assign: the tab's panes into the tree's leaves in order.
fn assign(core: &mut Core, t: TabId, panes: &[PaneId], next: &mut usize, lc: CellId) {
    let c = core.tabs[&t].layout.get(lc).clone();
    match c.kind {
        LayoutType::Pane => {
            if let Some(&p) = panes.get(*next) {
                layout::make_leaf(core, t, lc, p);
            }
            *next += 1;
        }
        _ => {
            for child in c.cells {
                assign(core, t, panes, next, child);
            }
        }
    }
}

/// layout_parse: arrange the tab as the text says. Err with why ("invalid layout", "have N
/// panes but need M", "size mismatch after applying layout"). With fewer panes than cells
/// the bottom-right cells close.
pub fn parse(core: &mut Core, t: TabId, text: &str) -> Result<(), String> {
    let bytes = text.as_bytes();
    // sscanf("%hx,"): up to four hex digits then a comma.
    let hex_end = bytes.iter().take_while(|b| b.is_ascii_hexdigit()).count();
    if hex_end == 0 || bytes.get(hex_end) != Some(&b',') {
        return Err("invalid layout".into());
    }
    let csum =
        u32::from_str_radix(&text[..hex_end], 16).map_err(|_| "invalid layout".to_string())? as u16;
    // The C steps over five characters whatever the digits were.
    let Some(body) = text.get(5..) else {
        return Err("invalid layout".into());
    };
    if csum != checksum(body) {
        return Err("invalid layout".into());
    }

    let body = body.as_bytes();
    let mut at = 0usize;
    let built = construct(
        &mut core.tabs.get_mut(&t).ok_or("invalid layout")?.layout,
        None,
        body,
        &mut at,
    );
    let Some(mut lc) = built else {
        return Err("invalid layout".into());
    };
    let fail = |core: &mut Core, lc: CellId, why: String| -> Result<(), String> {
        core.tabs.get_mut(&t).expect("a tab").layout.free_cell(lc);
        Err(why)
    };
    if at != body.len() {
        return fail(core, lc, "invalid layout".into());
    }

    // Fewer panes than cells: close the bottom right until they match.
    loop {
        let npanes = tab::count_panes(core, t);
        let ncells = layout::count_cells(&core.tabs[&t].layout, lc);
        if npanes > ncells {
            return fail(core, lc, format!("have {npanes} panes but need {ncells}"));
        }
        if npanes == ncells {
            break;
        }
        let child = find_bottomright(&core.tabs[&t].layout, lc);
        let mut root = Some(lc);
        layout::destroy_cell(core, t, child, &mut root);
        lc = root.expect("cells remain");
    }

    // Older tmux could write a top cell larger than its children: correct it.
    let l = &core.tabs[&t].layout;
    let c = l.get(lc).clone();
    let (mut sx, mut sy) = (0u32, 0u32);
    match c.kind {
        LayoutType::Pane => {}
        LayoutType::LeftRight => {
            for &child in &c.cells {
                let cc = l.get(child);
                sy = cc.sy + 1;
                sx += cc.sx + 1;
            }
        }
        LayoutType::TopBottom => {
            for &child in &c.cells {
                let cc = l.get(child);
                sx = cc.sx + 1;
                sy += cc.sy + 1;
            }
        }
    }
    if c.kind != LayoutType::Pane && (c.sx != sx || c.sy != sy) {
        log_debug(&format!("fix layout {},{} to {sx},{sy}", c.sx, c.sy));
        let cm = core.tabs.get_mut(&t).expect("a tab").layout.get_mut(lc);
        cm.sx = sx.wrapping_sub(1);
        cm.sy = sy.wrapping_sub(1);
    }

    if !check(&core.tabs[&t].layout, lc) {
        return fail(core, lc, "size mismatch after applying layout".into());
    }

    let (lsx, lsy) = {
        let c = core.tabs[&t].layout.get(lc);
        (c.sx, c.sy)
    };
    tab::resize(core, t, lsx, lsy, -1, -1);

    // The old tree goes and the new one takes its place.
    layout::free(core, t);
    core.tabs.get_mut(&t).expect("a tab").layout.root = Some(lc);
    let panes = core.tabs[&t].panes.clone();
    let mut next = 0;
    assign(core, t, &panes, &mut next, lc);

    layout::fix_offsets(core, t);
    layout::fix_panes(core, t, None);
    super::resize::recalculate_sizes(core);
    layout::print_cell(core, t, lc, "layout_parse", 0);
    notify::tab(core, "window-layout-changed", t);
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn checksum_matches_tmux() {
        // A real tmux layout string: "b25d,80x24,0,0,0".
        assert_eq!(format!("{:04x}", checksum("80x24,0,0,0")), "b25d");
    }

    #[test]
    fn dumps_and_constructs_round_trip() {
        let mut l = Layout::default();
        let text = b"159x48,0,0{79x48,0,0,1,79x48,80,0[79x24,80,0,2,79x23,80,25,3]}";
        let mut at = 0;
        let root = construct(&mut l, None, text, &mut at).expect("parses");
        assert_eq!(at, text.len());
        assert_eq!(count_cells_of(&l, root), 3);
        assert!(check(&l, root));
        let mut out = String::new();
        // Leaves built from text have no pane yet, so they dump without one.
        append(&l, root, &mut out).unwrap();
        assert_eq!(
            out,
            "159x48,0,0{79x48,0,0,79x48,80,0[79x24,80,0,79x23,80,25]}"
        );
    }

    fn count_cells_of(l: &Layout, lc: CellId) -> u32 {
        layout::count_cells(l, lc)
    }

    #[test]
    fn bad_text_is_refused() {
        let mut l = Layout::default();
        for bad in [&b"x"[..], b"80x24", b"80x24,0,0{", b"80x24,0,0{1x1,0,0]"] {
            let mut at = 0;
            assert!(
                construct(&mut l, None, bad, &mut at).is_none(),
                "{:?}",
                std::str::from_utf8(bad)
            );
        }
    }
}
