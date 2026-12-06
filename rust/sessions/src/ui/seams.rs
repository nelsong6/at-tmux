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

/// tty_draw_line: `nx` cells of `s`'s row `py` from `px`, at the client's `x`,`y`.
#[allow(clippy::too_many_arguments)]
pub fn draw_line(core: &mut Core, c: ClientId, s: &Screen, px: u32, py: u32, nx: u32, x: u32, y: u32) {
    todo!("S9: tty_draw_line")
}

/// tty_window_offset: the client's view of its tab, (ox, oy, sx, sy).
pub fn window_offset(core: &Core, c: ClientId) -> (u32, u32, u32, u32) {
    todo!("S9: tty_window_offset")
}
