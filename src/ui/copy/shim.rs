//! Copy mode's calls into the parts of the core other areas are still converting, one function
//! each, named for the C it stands for: when the area lands, its function replaces the body
//! here (and the call sites stay). Each is either done here the way the C does it, where the
//! C is a few lines, or `todo!` naming its area.

use super::*;
use crate::screen::grid::{Cell, DEFAULT_CELL};
use crate::screen::set_cursor_style;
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
    // input_init(NULL, NULL, NULL, NULL), input_parse_screen, input_free: a parser of its own
    // over the backing, with no pane, palette or client.
    if bytes.is_empty() {
        return;
    }
    let mut w = OwnScreen(s);
    let sw = ScreenWrite::start(&mut w);
    let mut t = ViewTarget { sw, w };
    crate::input::InputParser::new().parse_into(&mut t, bytes);
    let ViewTarget { mut sw, mut w } = t;
    sw.stop(&mut w);
}

/// input.c's context with `wp` NULL over view mode's backing (screen_write_start_callback
/// with no callback): what reaches a pane, a palette or a client is nobody's here.
struct ViewTarget<'s> {
    sw: ScreenWrite,
    w: OwnScreen<'s>,
}

impl ViewTarget<'_> {
    fn s(&self) -> &Screen {
        self.w.0
    }
    fn s_mut(&mut self) -> &mut Screen {
        self.w.0
    }
}

impl crate::input::Target for ViewTarget<'_> {
    crate::input::pane::screen_half!();

    /// A sixel image is placed at a pane's tab's cell size: with no pane, none.
    fn sixel(&mut self, _data: &[u8], _p2: u32, _bg: i32) {}
    fn kitty(&mut self, _data: &[u8]) -> Option<Vec<u8>> {
        None
    }
    fn set_selection(&mut self, _flags: &str, _data: &[u8]) -> bool {
        false
    }
    fn is_pane(&self) -> bool {
        false
    }
    fn pane_option(&self, _name: &str) -> i64 {
        0
    }
    /// The option table's default: the backing has no core to read the global value from.
    fn global_option(&self, name: &str) -> i64 {
        crate::options::table::BUILTIN
            .iter()
            .find(|e| e.name == name)
            .map_or(0, |e| e.default_num)
    }
    fn reply(&mut self, _bytes: &[u8]) {}
    fn bell(&mut self) {}
    fn title_changed(&mut self) {}
    fn path_changed(&mut self, _changed: bool) {}
    fn rename_tab(&mut self, _name: Option<&str>) {}
    fn has_palette(&self) -> bool {
        false
    }
    fn palette_get(&self, _n: i32) -> i32 {
        -1
    }
    fn palette_set(&mut self, _n: i32, _colour: i32) -> bool {
        false
    }
    fn palette_clear(&mut self) {}
    fn palette_set_fg(&mut self, _colour: i32) {}
    fn palette_set_bg(&mut self, _colour: i32) {}
    fn pane_flags_set(&mut self, _flags: u32) {}
    fn pane_flags_clear(&mut self, _flags: u32) {}
    fn theme(&self) -> crate::objects::pane::Theme {
        crate::objects::pane::Theme::Unknown
    }
    fn set_last_theme(&mut self, _theme: crate::objects::pane::Theme) {}
    fn pixel_size(&self) -> (u32, u32) {
        (0, 0)
    }
    fn fg_control_client(&self) -> i32 {
        -1
    }
    fn default_fg(&self) -> i32 {
        8
    }
    fn pane_fg(&self) -> i32 {
        -1
    }
    fn pane_bg(&self) -> i32 {
        -1
    }
    fn paste_add(&mut self, _data: Vec<u8>) {}
    fn paste_top(&self) -> Option<Vec<u8>> {
        None
    }
    fn pane_message(&mut self, _data: &[u8]) -> bool {
        false
    }
    fn version(&self) -> String {
        crate::server::start::VERSION.to_string()
    }
    fn request_client(&self) -> Option<ClientId> {
        None
    }
    fn client_palette(&self, _client: ClientId, _index: i32) -> Option<i32> {
        None
    }
    fn client_query_palette(&mut self, _client: ClientId, _index: i32) {}
    fn client_query_clipboard(&mut self, _client: ClientId) {}
    fn now_ms(&self) -> u64 {
        ordos_platform::timer_ms()
    }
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
    crate::ui::arm(core, crate::ui::timers::COPY_DRAG, pane.0, after);
}

pub(crate) fn disarm_drag_timer(core: &mut Core, pane: PaneId) {
    core.reactor.cancel_timer(
        crate::ids::Source::Timer {
            kind: crate::ui::timers::COPY_DRAG,
            n: pane.0,
        }
        .encode(),
    );
}

/// format_grid_word (format.c, S4): the word at a position, by word-separators.
pub(crate) fn format_grid_word(core: &Core, gd: &Grid, x: u32, y: u32) -> Option<String> {
    crate::format::seams::grid_word(core, gd, x, y)
}

/// format_grid_line (format.c, S4).
pub(crate) fn format_grid_line(gd: &Grid, y: u32) -> Option<String> {
    crate::format::seams::grid_line(gd, y)
}

/// format_grid_hyperlink (format.c, S4), the URI by the pane's hyperlinks.
pub(crate) fn format_grid_hyperlink(
    core: &Core,
    pane: PaneId,
    gd: &Grid,
    x: u32,
    y: u32,
) -> Option<String> {
    // wp->screen's hyperlinks: the copy's screen shares the pane's set.
    let hyperlinks = core.pane(pane).and_then(|p| p.base.hyperlinks.as_ref());
    crate::format::seams::grid_hyperlink(gd, x, y, hyperlinks)
}

/// A style option of the pane's tab as a cell (style_apply(gc, oo, name, ft)): its text
/// expanded as a format when it holds one, parsed over the default cell.
pub(crate) fn style_option(core: &Core, pane: PaneId, name: &str) -> Cell {
    let tab = core.pane(pane).map(|p| p.tab);
    let place = tab.map_or(crate::options::Place::GlobalTab, crate::options::Place::Tab);
    let mut text = crate::options::get_string(core, place, name).to_string();
    if text.contains("#{") {
        let ctx = crate::format::Context {
            pane: Some(pane),
            tab,
            ..Default::default()
        };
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
pub(crate) fn position_format(
    core: &Core,
    pane: PaneId,
    fields: &[(&'static str, String)],
) -> Option<String> {
    let place = crate::options::Place::Pane(pane);
    let template = crate::options::get_string(core, place, "copy-mode-position-format");
    if template.is_empty() {
        return None;
    }
    let tab = core.pane(pane).map(|p| p.tab);
    let ctx = crate::format::Context {
        pane: Some(pane),
        tab,
        ..Default::default()
    };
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
    // screen_write_start_pane(&ctx, wp, NULL): the pane's write, reaching its clients.
    if !core.panes.contains_key(&pane) {
        return;
    }
    let mut w = crate::input::PaneWrite::new(core, pane, true);
    ScreenWrite::with(&mut w, |sw, h| sw.set_selection(h, "", data));
}

/// notify_pane (notify.c, S3): the hook and the control notification.
pub(crate) fn notify_pane(core: &mut Core, name: &str, pane: PaneId) {
    crate::objects::notify::pane(core, name, pane);
}
