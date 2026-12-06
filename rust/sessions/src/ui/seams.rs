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
    crate::objects::resize::recalculate_sizes(core)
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

// Drawing: screen-write.c (S1), format-draw.c (S4), tty-draw.c (S9) and style.c's option
// styles, called as the C calls them, on a screen whose cursor is the writer's.

use crate::screen::style::StyleRange;
use crate::screen::{Cell, Screen};

/// How a box's lines are drawn (enum box_lines).
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub enum BoxLines {
    #[default]
    Default = -1,
    Single = 0,
    Double,
    Heavy,
    Simple,
    Rounded,
    Padded,
    None,
}

impl BoxLines {
    /// From the `menu-border-lines` / `popup-border-lines` choice number.
    pub fn from_number(n: i64) -> BoxLines {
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
}

fn own<R>(s: &mut Screen, f: impl FnOnce(&mut crate::screen::write::ScreenWrite, &mut dyn crate::screen::write::WriteTarget) -> R) -> R {
    crate::screen::write::ScreenWrite::with(&mut crate::screen::write::OwnScreen(s), f)
}
fn lines_of(l: BoxLines) -> crate::screen::write::BoxLines {
    use crate::screen::write::BoxLines as B;
    match l {
        BoxLines::Default => B::Default,
        BoxLines::Single => B::Single,
        BoxLines::Double => B::Double,
        BoxLines::Heavy => B::Heavy,
        BoxLines::Simple => B::Simple,
        BoxLines::Rounded => B::Rounded,
        BoxLines::Padded => B::Padded,
        BoxLines::None => B::None,
    }
}

/// screen_write_clearscreen.
pub fn clear_screen(s: &mut Screen, bg: u32) {
    own(s, |w, h| w.clear_screen(h, bg as i32))
}
/// screen_write_cursormove (origin 0).
pub fn cursor_move(s: &mut Screen, x: u32, y: u32) {
    own(s, |w, h| w.cursor_move(h, x as i32, y as i32, false))
}
/// screen_write_putc.
pub fn putc(s: &mut Screen, gc: &Cell, ch: u8) {
    own(s, |w, h| w.putc(h, gc, ch))
}
/// screen_write_cell.
pub fn put_cell(s: &mut Screen, gc: &Cell) {
    own(s, |w, h| w.cell(h, gc))
}
/// screen_write_nputs of plain text, at most `width` columns.
pub fn nputs(s: &mut Screen, width: u32, gc: &Cell, text: &str) {
    own(s, |w, h| w.nputs(h, width as i64, gc, text))
}
/// screen_write_fast_copy of `src`'s top left `nx` by `ny`.
pub fn fast_copy(s: &mut Screen, src: &Screen, px: u32, py: u32, nx: u32, ny: u32) {
    own(s, |w, h| w.fast_copy(h, src, px, py, nx, ny))
}
/// screen_write_box.
pub fn draw_box(s: &mut Screen, nx: u32, ny: u32, lines: BoxLines, gc: Option<&Cell>, title: &str) {
    own(s, |w, h| {
        let mut fd = |w: &mut crate::screen::write::ScreenWrite, h: &mut dyn crate::screen::write::WriteTarget, gc: &Cell, n: u32, t: &str| {
            crate::format::draw::draw(w, h, gc, n, t, None)
        };
        w.draw_box(h, nx, ny, lines_of(lines), gc, (!title.is_empty()).then_some(title), Some(&mut fd))
    })
}
/// screen_write_hline.
pub fn hline(s: &mut Screen, nx: u32, left: bool, right: bool, lines: BoxLines, gc: Option<&Cell>) {
    own(s, |w, h| w.hline(h, nx, left, right, lines_of(lines), gc))
}
/// grid_compare of two screens' grids: whether they differ.
pub fn screens_differ(a: &Screen, b: &Screen) -> bool {
    a.grid.differs(&b.grid)
}
/// format_draw: `expanded` drawn from the cursor in `width` columns, its ranges kept.
pub fn format_draw(s: &mut Screen, base: &Cell, width: u32, expanded: &str, ranges: Option<&mut Vec<StyleRange>>) {
    own(s, |w, h| crate::format::draw::draw(w, h, base, width, expanded, ranges))
}
/// format_width.
pub fn format_width(expanded: &str) -> u32 {
    crate::format::draw::width(expanded)
}
/// format_trim_right.
pub fn format_trim_right(expanded: &str, limit: u32) -> String {
    crate::format::draw::trim_right(expanded, limit)
}
/// style_apply with an option's style (options and formats from `place`, the client's
/// state): the cell the option's style makes from the default cell.
pub fn option_style(core: &Core, c: ClientId, place: crate::options::Place, name: &str) -> Cell {
    todo!("S4: style_apply(gc, oo, name, ft)")
}
/// tty_draw_line: `nx` cells of `s`'s row `py` from `px`, at the client's `x`,`y`.
pub fn draw_line(core: &mut Core, c: ClientId, s: &Screen, px: u32, py: u32, nx: u32, x: u32, y: u32) {
    todo!("S9: tty_draw_line")
}
/// tty_window_offset: the client's view of its tab, (ox, oy, sx, sy).
pub fn window_offset(core: &Core, c: ClientId) -> (u32, u32, u32, u32) {
    todo!("S9: tty_window_offset")
}
