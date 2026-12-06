//! What S8b calls in areas that haven't landed in ord-45-rust yet, each in one place so the
//! switch to the real call is one line when that area merges. Constants are the C's numbers.

use crate::ids::ClientId;
use crate::Core;

/// The client flags (S6's).
pub use crate::server::client::flags as client_flags;

/// Takes a menu or popup off a client (server_client_clear_overlay).
pub fn clear_overlay(core: &mut Core, c: ClientId) {
    crate::server::client::clear_overlay(core, c);
}

/// Records a line in the server's message log (server_add_message).
pub fn add_message(core: &mut Core, text: &str) {
    crate::server::add_message(core, text);
}

/// Takes a pane out of its mode (window_pane_reset_mode, S3).
pub fn reset_mode(core: &mut Core, wp: crate::ids::PaneId) {
    todo!("S3: window_pane_reset_mode")
}

/// Sizes every tab again for its clients (recalculate_sizes, S3).
pub fn recalculate_sizes(core: &mut Core) {
    todo!("S3: resize::recalculate_sizes")
}

/// Draws a client again in full (server_redraw_client).
pub fn redraw_client(core: &mut Core, c: ClientId) {
    crate::server::fns::redraw_client(core, c);
}

/// The user's home folder (find_home, tmux.c): USERPROFILE then HOME on Windows, HOME on
/// other systems.
pub fn find_home() -> Option<String> {
    let get = |name: &str| std::env::var(name).ok().filter(|v| !v.is_empty());
    if cfg!(windows) {
        Some(get("USERPROFILE").or_else(|| get("HOME")).unwrap_or_else(|| "C:\\".into()))
    } else {
        get("HOME")
    }
}

// Drawing: screen-write.c is S1's ScreenWrite; format-draw.c's format_draw (S4) and
// tty-draw.c's tty_draw_line (S9) are still to land.

use crate::screen::grid::DEFAULT_CELL;
use crate::screen::style::StyleRange;
use crate::screen::write::{ScreenWrite, WriteTarget};
use crate::screen::utf8::Utf8Data;
use crate::screen::{Cell, Screen};
pub use crate::screen::write::BoxLines;

/// The `menu-border-lines` / `popup-border-lines` choice as box lines (the table's order).
pub fn box_lines_from(n: i64) -> BoxLines {
    match n {
        0 => BoxLines::Single,
        1 => BoxLines::Double,
        2 => BoxLines::Heavy,
        3 => BoxLines::Simple,
        4 => BoxLines::Rounded,
        5 => BoxLines::Padded,
        6 => BoxLines::None,
        _ => BoxLines::Default,
    }
}

/// format_draw: `expanded` drawn from the cursor in `width` columns over `base`, its ranges
/// kept if asked.
pub fn format_draw(
    w: &mut ScreenWrite,
    h: &mut dyn WriteTarget,
    base: &Cell,
    width: u32,
    expanded: &str,
    ranges: Option<&mut Vec<StyleRange>>,
) {
    todo!("S4: format_draw")
}

/// format_width.
pub fn format_width(expanded: &str) -> u32 {
    crate::format::draw::width(expanded)
}

/// format_trim_right.
pub fn format_trim_right(expanded: &str, limit: u32) -> String {
    crate::format::draw::trim_right(expanded, limit)
}

/// The cell an option's style makes (style_apply with an options tree): the default cell
/// with the style's colours and attributes, a format in it expanded with `ft`.
pub fn option_style(
    core: &Core,
    place: crate::options::Place,
    name: &str,
    ft: Option<&crate::format::Tree<'_>>,
) -> Cell {
    let mut gc = DEFAULT_CELL;
    if let Some(sy) = crate::options::string_to_style(core, place, name, ft) {
        gc.fg = sy.gc.fg;
        gc.bg = sy.gc.bg;
        gc.us = sy.gc.us;
        gc.attr |= sy.gc.attr;
    }
    gc
}

/// A double-line border's character (tty_acs_double_borders).
pub fn double_borders(cell_type: usize) -> Utf8Data {
    border_char(crate::screen::write::DOUBLE_BORDERS[cell_type])
}
/// A heavy-line border's character (tty_acs_heavy_borders).
pub fn heavy_borders(cell_type: usize) -> Utf8Data {
    border_char(crate::screen::write::HEAVY_BORDERS[cell_type])
}
fn border_char(s: &str) -> Utf8Data {
    crate::screen::utf8::fromcstr(s).first().copied().unwrap_or_else(|| Utf8Data::one(b' '))
}

/// Whether two screens' grids differ (grid_compare): their heights, or any line's used
/// cells.
pub fn screens_differ(a: &Screen, b: &Screen) -> bool {
    let (ga, gb) = (&a.grid, &b.grid);
    if ga.sy != gb.sy {
        return true;
    }
    for yy in 0..ga.sy {
        let (la, lb) = (&ga.linedata[(ga.hsize + yy) as usize], &gb.linedata[(gb.hsize + yy) as usize]);
        if la.cellused != lb.cellused {
            return true;
        }
        for xx in 0..la.cellused {
            if !crate::screen::grid::cells_equal(&ga.get_cell(xx, yy), &gb.get_cell(xx, yy)) {
                return true;
            }
        }
    }
    false
}

// The terminal (tty.c and tty-draw.c, S9). A screen S8b owns (a status line, a menu) is
// lent whole; a pane's is named, so the terminal reads it from the core itself.

/// tty_draw_line: `nx` cells of `s`'s row `py` from `px`, at the client's `x`,`y`, over the
/// default cell.
#[allow(clippy::too_many_arguments)]
pub fn draw_line(core: &mut Core, c: ClientId, s: &Screen, px: u32, py: u32, nx: u32, x: u32, y: u32) {
    todo!("S9: tty_draw_line")
}
/// tty_draw_line of a pane's screen (the one it shows, a mode's included), over `defaults`
/// and with the pane's palette.
#[allow(clippy::too_many_arguments)]
pub fn draw_pane_line(
    core: &mut Core,
    c: ClientId,
    wp: crate::ids::PaneId,
    px: u32,
    py: u32,
    nx: u32,
    x: u32,
    y: u32,
    defaults: &Cell,
) {
    todo!("S9: tty_draw_line(tty, wp->screen, ..., defaults, &wp->palette)")
}
/// tty_draw_placeholders: the image placeholders of that pane line.
#[allow(clippy::too_many_arguments)]
pub fn draw_placeholders(core: &mut Core, c: ClientId, wp: crate::ids::PaneId, px: u32, py: u32, nx: u32, x: u32, y: u32) {
    todo!("S9: tty_draw_placeholders")
}
/// tty_draw_images: a pane's images.
pub fn draw_images(core: &mut Core, c: ClientId, wp: crate::ids::PaneId) {
    todo!("S9: tty_draw_images")
}
/// tty_default_colours: a pane's default cell (its window-style and window-active-style).
pub fn default_colours(core: &mut Core, wp: crate::ids::PaneId) -> Cell {
    todo!("S9: tty_default_colours")
}
/// tty_cursor.
pub fn tty_cursor(core: &mut Core, c: ClientId, x: u32, y: u32) {
    todo!("S9: tty_cursor")
}
/// tty_set_line_size.
pub fn tty_set_line_size(core: &mut Core, c: ClientId, py: u32, size: i32) {
    todo!("S9: tty_set_line_size")
}
/// tty_cell over the default cell.
pub fn tty_cell(core: &mut Core, c: ClientId, gc: &Cell) {
    todo!("S9: tty_cell")
}
/// tty_puts.
pub fn tty_puts(core: &mut Core, c: ClientId, s: &[u8]) {
    todo!("S9: tty_puts")
}
/// tty_sync_start.
pub fn tty_sync_start(core: &mut Core, c: ClientId) {
    todo!("S9: tty_sync_start")
}
/// tty_update_mode with the terminal's own mode and no screen.
pub fn tty_update_mode(core: &mut Core, c: ClientId) {
    todo!("S9: tty_update_mode(tty, tty->mode, NULL)")
}
/// tty_reset.
pub fn tty_reset(core: &mut Core, c: ClientId) {
    todo!("S9: tty_reset")
}
/// tty_term_has(tty->term, TTYC_BIDI).
pub fn term_has_bidi(core: &Core, c: ClientId) -> bool {
    todo!("S9: tty_term_has(TTYC_BIDI)")
}
/// screen_write_stop_sync for a pane whose program asked for a synchronized update.
pub fn pane_stop_sync(core: &mut Core, wp: crate::ids::PaneId) {
    todo!("S1/S2: screen_write_stop_sync(wp)")
}
/// window_copy_get_current_offset: copy mode's place in its history, (offset, size).
pub fn copy_offset(core: &Core, wp: crate::ids::PaneId) -> Option<(i32, i32)> {
    todo!("S8a: window_copy_get_current_offset")
}

/// tty_window_offset: the client's view of its tab, (ox, oy, sx, sy).
pub fn window_offset(core: &Core, c: ClientId) -> (u32, u32, u32, u32) {
    todo!("S9: tty_window_offset")
}
