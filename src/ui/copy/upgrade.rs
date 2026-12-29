//! Copy and view mode across a hand-over (window-copy.c's HAVE_SERVER_UPGRADE part): the next
//! build gets the pane back in its mode, where it was, with its selection.
//!
//! The stream is tmux's: a u32 saying whether there is a mode, then the mode's fields and its
//! backing grid. The hand-over (S10) keeps what [`read`] returns for the pane until the
//! pane's tab is whole, then gives it to [`apply`] (tmux kept it on the pane, upgrade_copy).

use super::*;
use crate::restore::handover::{Reader, Writer};

/// A copy or view mode on its way across (struct window_copy_upgrade).
pub struct Pending {
    view: bool,
    selection: bool,
    rectflag: bool,
    scroll_exit: bool,
    hide_position: bool,
    showmark: bool,
    cursordrag: u32,
    lineflag: u32,
    selflag: u32,
    cx: u32,
    cy: u32,
    oy: u32,
    selx: u32,
    sely: u32,
    endselx: u32,
    endsely: u32,
    mx: u32,
    my: u32,
    backing: Screen,
}

/// Whether the hand-over can carry the pane as it is (window_copy_upgrade_carries): no mode,
/// or copy or view mode alone over its own pane.
pub fn carries(core: &Core, pane: PaneId) -> bool {
    let Some(p) = core.pane(pane) else {
        return true;
    };
    if p.modes.is_empty() {
        return true;
    }
    p.modes.len() == 1 && of(core, pane).is_some_and(|m| m.source == pane)
}

fn cursordrag_number(c: CursorDrag) -> u32 {
    match c {
        CursorDrag::None => 0,
        CursorDrag::EndSel => 1,
        CursorDrag::Sel => 2,
    }
}
fn cursordrag_from(n: u32) -> CursorDrag {
    match n {
        1 => CursorDrag::EndSel,
        2 => CursorDrag::Sel,
        _ => CursorDrag::None,
    }
}
fn lineflag_number(l: LineSel) -> u32 {
    match l {
        LineSel::None => 0,
        LineSel::LeftRight => 1,
        LineSel::RightLeft => 2,
    }
}
fn lineflag_from(n: u32) -> LineSel {
    match n {
        1 => LineSel::LeftRight,
        2 => LineSel::RightLeft,
        _ => LineSel::None,
    }
}
fn selflag_number(s: SelMode) -> u32 {
    match s {
        SelMode::Char => 0,
        SelMode::Word => 1,
        SelMode::Line => 2,
    }
}
fn selflag_from(n: u32) -> SelMode {
    match n {
        1 => SelMode::Word,
        2 => SelMode::Line,
        _ => SelMode::Char,
    }
}

/// Writes the pane's mode (window_copy_upgrade_save).
pub fn save(core: &Core, w: &mut Writer, pane: PaneId) {
    let data = of(core, pane);
    w.u32(data.is_some() as u32);
    let Some(data) = data else {
        return;
    };
    w.u32(data.viewmode as u32);
    w.u32(data.screen.sel.is_some() as u32);
    w.u32(data.rectflag as u32);
    w.u32(data.scroll_exit as u32);
    w.u32(data.hide_position as u32);
    w.u32(data.showmark as u32);
    w.u32(cursordrag_number(data.cursordrag));
    w.u32(lineflag_number(data.lineflag));
    w.u32(selflag_number(data.selflag));
    w.u32(data.cx);
    w.u32(data.cy);
    w.u32(data.oy);
    w.u32(data.selx);
    w.u32(data.sely);
    w.u32(data.endselx);
    w.u32(data.endsely);
    w.u32(data.mx);
    w.u32(data.my);
    w.u32(data.backing.cx);
    w.u32(data.backing.cy);
    let hl = core.pane(pane).and_then(|p| p.base.hyperlinks.as_ref());
    w.data(&data.backing.grid.upgrade_save(hl).0);
}

/// Reads what [`save`] wrote for a pane of `sx` by `sy` (window_copy_upgrade_read); None if
/// it had no mode. An error leaves the reader failed.
pub fn read(core: &Core, r: &mut Reader<'_>, pane: PaneId) -> Result<Option<Pending>, String> {
    if r.u32()? == 0 {
        return Ok(None);
    }
    let mut u = Pending {
        view: r.u32()? != 0,
        selection: r.u32()? != 0,
        rectflag: r.u32()? != 0,
        scroll_exit: r.u32()? != 0,
        hide_position: r.u32()? != 0,
        showmark: r.u32()? != 0,
        cursordrag: r.u32()?,
        lineflag: r.u32()?,
        selflag: r.u32()?,
        cx: r.u32()?,
        cy: r.u32()?,
        oy: r.u32()?,
        selx: r.u32()?,
        sely: r.u32()?,
        endselx: r.u32()?,
        endsely: r.u32()?,
        mx: r.u32()?,
        my: r.u32()?,
        backing: {
            let (sx, sy) = core
                .pane(pane)
                .map_or((80, 24), |p| (p.base.grid.sx, p.base.grid.sy));
            Screen::new(sx, sy, 0)
        },
    };
    u.backing.cx = r.u32()?;
    u.backing.cy = r.u32()?;
    let bytes = r.data_ref()?;
    let hl = core.pane(pane).and_then(|p| p.base.hyperlinks.as_ref());
    let mut o = crate::screen::wire::R::new(bytes);
    let Some(gd) = Grid::upgrade_restore(&mut o, hl) else {
        return Err(r.fail());
    };
    u.backing.rlower = gd.sy - 1;
    u.backing.grid = gd;
    Ok(Some(u))
}

/// Puts the pane back in its mode where it was, once its tab is whole
/// (window_copy_upgrade_apply). No client is back yet, so it draws into the mode's screen
/// alone.
pub fn apply(core: &mut Core, pane: PaneId, u: Pending) {
    let mut data = if u.view {
        CopyMode::init_view(core, pane)
    } else {
        CopyMode::init_copy(core, pane, pane, false, false)
    };
    data.backing = u.backing;
    data.rectflag = u.rectflag;
    data.scroll_exit = u.scroll_exit;
    data.hide_position = u.hide_position;
    data.showmark = u.showmark;
    data.cursordrag = cursordrag_from(u.cursordrag);
    data.lineflag = lineflag_from(u.lineflag);
    data.selflag = selflag_from(u.selflag);
    data.cx = u.cx;
    data.cy = u.cy;
    data.oy = u.oy;
    data.selx = u.selx;
    data.sely = u.sely;
    data.endselx = u.endselx;
    data.endsely = u.endsely;
    data.mx = u.mx;
    data.my = u.my;
    data.screen.cx = data.cx;
    data.screen.cy = data.cy;
    if u.selection {
        data.set_selection(false, false);
    }
    data.dirty = true;
    data.flush(core);
    shim::set_mode(core, pane, Box::new(data));
}
