//! Copy mode's calls into the parts of the core other areas are still converting, one function
//! each, named for the C it stands for: when the area lands, its function replaces the body
//! here (and the call sites stay). Each is either done here the way the C does it, where the
//! C is a few lines, or `todo!` naming its area.

use super::*;
use crate::screen::grid::{Cell, DEFAULT_CELL};
use crate::screen::write::{OwnScreen, ScreenWrite};

/// View mode's next line (screen_write_carriagereturn and screen_write_linefeed on the
/// backing, screen-write.c, S1).
pub(crate) fn backing_newline(s: &mut Screen) {
    ScreenWrite::with(&mut OwnScreen(s), |w, h| {
        w.carriage_return(h);
        w.linefeed(h, false, 8);
    });
}

/// View mode's text written as it is (screen_write_vnputs with the default cell, S1).
pub(crate) fn backing_puts(s: &mut Screen, text: &str) {
    ScreenWrite::with(&mut OwnScreen(s), |w, h| w.nputs(h, 0, &DEFAULT_CELL, text));
}

/// View mode's text as a terminal shows it (input_parse_screen, input.c, S2).
pub(crate) fn input_parse_screen(s: &mut Screen, bytes: &[u8]) {
    let _ = (s, bytes);
    todo!("S2: input_parse_screen")
}

/// window_pane_set_mode (window.c, S3): the mode current over the pane.
pub(crate) fn set_mode(core: &mut Core, pane: PaneId, mode: Box<dyn crate::ui::Mode>) {
    crate::objects::pane::set_mode(core, pane, mode);
}

/// window_pane_reset_mode (window.c, S3): the current mode ends.
pub(crate) fn reset_mode(core: &mut Core, pane: PaneId) {
    crate::objects::pane::reset_mode(core, pane);
}

/// window_set_active_pane(wp->window, wp, 0) (window.c, S3).
pub(crate) fn set_active_pane(core: &mut Core, pane: PaneId) {
    if let Some(tab) = core.pane(pane).map(|p| p.tab) {
        crate::objects::tab::set_active_pane(core, tab, pane, false);
    }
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
    use crate::screen::write::{OwnScreen, ScreenWrite};
    ScreenWrite::with(&mut OwnScreen(s), |w, h| {
        w.cursor_move(h, 0, y as i32, false);
        crate::format::draw::draw(w, h, gc, sx, text, None);
    });
}

/// The copied text to the clipboards of the terminals showing the pane
/// (screen_write_setselection: tty_cmd_setselection to each, S1 and S9).
pub(crate) fn set_clipboard(core: &mut Core, pane: PaneId, data: &[u8]) {
    let _ = (core, pane, data);
    todo!("S1: screen_write_setselection")
}

/// notify_pane (notify.c, S3): the hook and the control notification.
pub(crate) fn notify_pane(core: &mut Core, name: &str, pane: PaneId) {
    crate::objects::notify::pane(core, name, pane);
}
