//! Copy mode's calls into the parts of the core other areas are still converting, one function
//! each, named for the C it stands for: when the area lands, its function replaces the body
//! here (and the call sites stay). Each is either done here the way the C does it, where the
//! C is a few lines, or `todo!` naming its area.

use super::*;
use crate::screen::grid::{flag, DEFAULT_CELL};

/// screen_init (S1's Screen::new): an empty screen, its scroll region the whole height.
pub(crate) fn screen_new(sx: u32, sy: u32, hlimit: u32) -> Screen {
    // S1: Screen::new(sx, sy, hlimit) once screen.c lands; its fields as screen_init sets them.
    Screen {
        grid: Grid::new(sx, sy, hlimit),
        saved_grid: None,
        cx: 0,
        cy: 0,
        title: String::new(),
        path: String::new(),
        mode: 0,
        rupper: 0,
        rlower: sy.saturating_sub(1),
    }
}

/// screen_hlimit.
pub(crate) fn screen_hlimit(s: &Screen) -> u32 {
    s.grid.hlimit
}

/// screen_set_default_cursor(s, global_w_options): the cursor style and colour from the
/// options. S1's Screen holds no cursor style yet.
pub(crate) fn screen_set_default_cursor(core: &Core, s: &mut Screen) {
    let _ = (core, s);
}

/// screen_resize on the mode's own screen, which holds no history: its cells are drawn whole
/// from the mode's state after, so a new grid of the new size is what tmux's resize leaves.
pub(crate) fn screen_resize(s: &mut Screen, sx: u32, sy: u32, reflow: bool) {
    let _ = reflow;
    s.grid = Grid::new(sx, sy, 0);
    s.rupper = 0;
    s.rlower = sy.saturating_sub(1);
    s.cx = s.cx.min(sx.saturating_sub(1));
    s.cy = s.cy.min(sy.saturating_sub(1));
}

/// screen_resize_cursor (screen.c, S1): the backing's lines reflowed to a new width and its
/// history taking or giving lines for a new height. Nothing to do at the same size.
pub(crate) fn screen_resize_cursor(s: &mut Screen, sx: u32, sy: u32, reflow: bool, eat_empty: bool, cursor: bool) {
    if s.grid.sx == sx && s.grid.sy == sy {
        return;
    }
    let _ = (reflow, eat_empty, cursor);
    todo!("S1: screen_resize_cursor")
}

/// View mode's next line (screen_write_carriagereturn and screen_write_linefeed on the
/// backing, screen-write.c, S1).
pub(crate) fn backing_newline(s: &mut Screen) {
    let _ = s;
    todo!("S1: screen_write_carriagereturn, screen_write_linefeed")
}

/// View mode's text written as it is (screen_write_vnputs with the default cell, S1).
pub(crate) fn backing_puts(s: &mut Screen, text: &str) {
    let _ = (s, text);
    todo!("S1: screen_write_vnputs")
}

/// View mode's text as a terminal shows it (input_parse_screen, input.c, S2).
pub(crate) fn input_parse_screen(s: &mut Screen, bytes: &[u8]) {
    let _ = (s, bytes);
    todo!("S2: input_parse_screen")
}

/// window_pane_set_mode (window.c, S3): the mode current over the pane.
pub(crate) fn set_mode(core: &mut Core, pane: PaneId, mode: Box<dyn crate::ui::Mode>) {
    let _ = (core, pane, mode);
    todo!("S3: window_pane_set_mode")
}

/// window_pane_reset_mode (window.c, S3): the current mode ends.
pub(crate) fn reset_mode(core: &mut Core, pane: PaneId) {
    let _ = (core, pane);
    todo!("S3: window_pane_reset_mode")
}

/// window_set_active_pane(wp->window, wp, 0) (window.c, S3).
pub(crate) fn set_active_pane(core: &mut Core, pane: PaneId) {
    let _ = (core, pane);
    todo!("S3: window_set_active_pane")
}

/// Copy mode's drag timer (evtimer on dragtimer), its firing calling [`super::drag_timer`].
pub(crate) fn arm_drag_timer(core: &mut Core, pane: PaneId, after: std::time::Duration) {
    let _ = (core, pane, after);
    todo!("S0: a timer source for copy mode's drag (ui::copy::drag_timer)")
}

pub(crate) fn disarm_drag_timer(core: &mut Core, pane: PaneId) {
    let _ = (core, pane);
    todo!("S0: a timer source for copy mode's drag (ui::copy::drag_timer)")
}

/// format_grid_word (format.c, S4): the word at a position, by word-separators.
pub(crate) fn format_grid_word(gd: &Grid, x: u32, y: u32) -> Option<String> {
    let _ = (gd, x, y);
    todo!("S4: format_grid_word")
}

/// format_grid_line (format.c, S4).
pub(crate) fn format_grid_line(gd: &Grid, y: u32) -> Option<String> {
    let _ = (gd, y);
    todo!("S4: format_grid_line")
}

/// format_grid_hyperlink (format.c, S4), the URI by the pane's hyperlinks.
pub(crate) fn format_grid_hyperlink(core: &Core, pane: PaneId, gd: &Grid, x: u32, y: u32) -> Option<String> {
    let _ = (core, pane, gd, x, y);
    todo!("S4: format_grid_hyperlink")
}

/// A style option of the pane's tab as a cell (style_apply(gc, oo, name, ft)): its text
/// expanded as a format when it holds one, parsed over the default cell.
pub(crate) fn style_option(core: &Core, pane: PaneId, name: &str) -> Cell {
    let tab = core.pane(pane).map(|p| p.tab);
    let place = tab.map_or(crate::options::Place::GlobalTab, crate::options::Place::Tab);
    let mut text = crate::options::get_string(core, place, name).to_string();
    if text.contains("#{") {
        let ctx = crate::format::Context { pane: Some(pane), tab, ..Default::default() };
        text = crate::format::expand(core, &ctx, &text);
    }
    let mut sy = crate::screen::Style::from_cell(&DEFAULT_CELL);
    let mut gc = DEFAULT_CELL;
    if sy.parse(&DEFAULT_CELL, &text).is_ok() {
        crate::screen::style::style_apply(&mut gc, Some(&sy));
    } else {
        crate::screen::style::style_apply(&mut gc, None);
    }
    gc
}

/// copy-mode-position-format expanded for the pane with copy mode's own fields added
/// (format_create_defaults, which adds the mode's formats, then format_expand): the mode is
/// out of the pane while it draws, so it gives its fields itself. None when empty.
pub(crate) fn position_format(core: &Core, pane: PaneId, fields: &[(&'static str, String)]) -> Option<String> {
    let place = crate::options::Place::Pane(pane);
    let template = crate::options::get_string(core, place, "copy-mode-position-format");
    if template.is_empty() {
        return None;
    }
    let tab = core.pane(pane).map(|p| p.tab);
    let ctx = crate::format::Context { pane: Some(pane), tab, ..Default::default() };
    let extra: Vec<(&str, String)> = fields.iter().map(|(k, v)| (*k, v.clone())).collect();
    let expanded = crate::format::expand_with(core, &ctx, &extra, template);
    (!expanded.is_empty()).then_some(expanded)
}

/// format_draw(ctx, gc, sx, text) from the top left of the view, through S8b's writers.
pub(crate) fn format_draw(s: &mut Screen, y: u32, gc: &Cell, sx: u32, text: &str) {
    crate::ui::seams::cursor_move(s, 0, y);
    crate::ui::seams::format_draw(s, gc, sx, text, None);
}

/// Cells written into a row of the mode's screen as screen_write_cell writes them: padding
/// skipped, a wide character followed by its padding.
pub(crate) fn write_row(s: &mut Screen, py: u32, nx: u32, cells: &[(u32, Cell)]) {
    for (x, gc) in cells {
        if gc.flags & flag::PADDING != 0 {
            continue;
        }
        let w = gc.data.width as u32;
        if *x + w > nx {
            continue;
        }
        s.grid.set_cell(*x, py, gc);
        for i in 1..w {
            s.grid.set_padding(x + i, py);
        }
    }
}

/// The selection on the mode's screen (screen_set_selection, screen_clear_selection). The
/// drawers read it from the mode (`Mode::selection`) until S1's Screen holds one.
pub(crate) fn screen_set_selection(s: &mut Screen, sel: Option<&Selection>) {
    let _ = (s, sel);
}

/// The copied text to the clipboards of the terminals showing the pane
/// (screen_write_setselection: tty_cmd_setselection to each, S1 and S9).
pub(crate) fn set_clipboard(core: &mut Core, pane: PaneId, data: &[u8]) {
    let _ = (core, pane, data);
    todo!("S1: screen_write_setselection")
}

/// notify_pane (notify.c, S3): the hook and the control notification.
pub(crate) fn notify_pane(core: &mut Core, name: &str, pane: PaneId) {
    let tab = core.pane(pane).map(|p| p.tab);
    core.raise(crate::events::Event::Notification {
        name: name.to_string(),
        client: None,
        session: None,
        tab,
        pane: Some(pane),
        text: None,
    });
}

/// A screen's hyperlinks (screen->hyperlinks, S1): the URIs a grid's cells name. S1's Screen
/// holds none yet, so a hand-over carries links as their numbers alone.
pub(crate) fn screen_hyperlinks(s: &Screen) -> Option<&crate::screen::Hyperlinks> {
    let _ = s;
    None
}

/// tty_acs_get(NULL, ch) (tty-acs.c, S9): a line-drawing character's Unicode form.
pub(crate) fn acs_get(ch: u8) -> Option<&'static str> {
    let _ = ch;
    todo!("S9: tty_acs_get")
}
