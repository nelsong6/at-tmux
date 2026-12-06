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
    crate::objects::pane::reset_mode(core, wp)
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
    crate::format::draw::draw(w, h, base, width, expanded, ranges)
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

/// Whether two screens' grids differ (grid_compare).
pub fn screens_differ(a: &Screen, b: &Screen) -> bool {
    a.grid.differs(&b.grid)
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

/// tty_draw_line of a screen S8b owns over `defaults`, with `palette` (a popup's).
#[allow(clippy::too_many_arguments)]
pub fn draw_line_with(
    core: &mut Core,
    c: ClientId,
    s: &Screen,
    px: u32,
    py: u32,
    nx: u32,
    x: u32,
    y: u32,
    defaults: &Cell,
    palette: &crate::screen::colour::Palette,
) {
    todo!("S9: tty_draw_line(tty, s, ..., defaults, palette)")
}

/// tty_resize.
pub fn tty_resize(core: &mut Core, c: ClientId) {
    todo!("S9: tty_resize")
}

// A popup's program (S3's jobs) and its input (S2's parser and key encoding).

/// Runs a popup's program in a pseudo-console `sx` by `sy` (job_run with JOB_NOWAIT|JOB_PTY|
/// JOB_KEEPWRITE|JOB_DEFAULTSHELL, and JOB_HOLDSQUEUE when `holds_queue`): its output goes
/// to ui::popup::program_output(popup) and its end to ui::popup::program_exited(popup, wait
/// status, empty).
pub fn job_run_popup(
    core: &mut Core,
    popup: u64,
    run: &super::popup::Run,
    session: Option<crate::ids::SessionId>,
    holds_queue: bool,
    sx: u32,
    sy: u32,
    stdio: Option<ordos_platform::pty::PtyStdio>,
) -> Option<u32> {
    use crate::objects::job::{self, JOB_DEFAULTSHELL, JOB_HOLDSQUEUE, JOB_KEEPWRITE, JOB_NOWAIT, JOB_PTY};
    let environment = (!run.environment.is_empty()).then(|| {
        let mut env = crate::objects::Environment::default();
        for (name, value) in &run.environment {
            env.set(name, 0, value);
        }
        env
    });
    let mut flags = JOB_NOWAIT | JOB_PTY | JOB_KEEPWRITE | JOB_DEFAULTSHELL;
    if holds_queue {
        flags |= JOB_HOLDSQUEUE;
    }
    let r = job::Run {
        cmd: run.shell.clone(),
        argv: run.argv.clone(),
        environment,
        session,
        cwd: run.cwd.clone(),
        flags,
        sx,
        sy,
        stdio,
    };
    // Its output goes into the popup as it comes (popup_job_update_cb); its end closes it as
    // its flags say (popup_job_complete_cb).
    let update: job::JobCallback = Box::new(move |core, id| {
        let bytes = job::take_input(core, id);
        super::popup::program_output(core, popup, &bytes);
    });
    let complete: job::JobCallback = Box::new(move |core, id| {
        let status = match job::status(core, id) {
            Some(ordos_platform::process::ExitStatus::Exited(c)) => c,
            Some(ordos_platform::process::ExitStatus::Signalled(s)) => s,
            None => 0,
        };
        super::popup::program_ended(core, popup, status, &[]);
    });
    job::run(core, r, Some(update), Some(complete))
}
/// Writes to a job's input.
pub fn job_write(core: &mut Core, job: u32, bytes: &[u8]) {
    crate::objects::job::write(core, job, bytes)
}
/// Resizes a job's pseudo-console.
pub fn job_resize(core: &mut Core, job: u32, sx: u32, sy: u32) {
    crate::objects::job::resize(core, job, sx, sy)
}
/// Ends and forgets a job.
pub fn job_free(core: &mut Core, job: u32) {
    crate::objects::job::free(core, job)
}
/// The pane a job's programs answer as, plus one (job_set_pane).
pub fn job_set_pane(core: &mut Core, job: u32, pane_plus_one: u32) {
    crate::objects::job::set_pane(core, job, pane_plus_one)
}
/// Moves a popup's program into a new pane beside the client's active one
/// (popup_make_pane's window_unzoom, layout_split_pane, window_add_pane,
/// layout_assign_pane, job_transfer, the screen and title moved, default-shell,
/// window_set_active_pane): Err gives the screen back when it can't.
pub fn popup_to_pane(core: &mut Core, c: ClientId, job: u32, screen: Screen, left_right: bool) -> Result<(), Screen> {
    todo!("P1/S3: job_transfer must give the console's reader to the new pane (Source::Pane), which Pty can't yet")
}
/// A new input parser for a popup (input_init), kept by S2 for the popup's number.
pub fn input_popup_start(core: &mut Core, popup: u64) {
    todo!("S2: input_init for ui::popup's screen")
}
/// Parses a popup's program output into its screen (input_parse_screen with the popup's
/// target: its client, palette and defaults).
pub fn input_parse_popup(core: &mut Core, popup: u64, bytes: &[u8]) {
    todo!("S2: InputParser::parse_into with ui::popup's target")
}
/// A key as the program in a screen of `mode` reads it (input_key).
pub fn input_key(core: &Core, mode: u32, key: u64) -> Option<Vec<u8>> {
    todo!("S2: input::keys::input_key")
}
/// A mouse event at `x`,`y` of a screen of `mode` (input_key_get_mouse).
pub fn input_key_get_mouse(mode: u32, m: &crate::keys::Mouse, x: u32, y: u32) -> Option<Vec<u8>> {
    todo!("S2: input::keys::input_key_get_mouse")
}
/// The global tab options' cursor style and colour on a screen (screen_set_default_cursor).
pub fn set_default_cursor_from_options(core: &Core, s: &mut Screen) {
    let place = crate::options::Place::GlobalTab;
    let colour = crate::options::get_number(core, place, "cursor-colour") as i32;
    let style = crate::options::get_number(core, place, "cursor-style") as u32;
    s.set_default_cursor(colour, style);
}
/// A palette from the global tab options (colour_palette_from_option).
pub fn palette_from_options(core: &Core) -> crate::screen::colour::Palette {
    let mut p = crate::screen::colour::Palette::default();
    let items: Vec<(u32, i32)> = match crate::options::get_item(core, crate::options::Place::GlobalTab, "pane-colours") {
        Some((_, o)) => match &o.value {
            crate::options::Value::Array(items) => items
                .iter()
                .filter_map(|(n, v)| match v {
                    crate::options::Value::Number(c) => Some((*n, *c as i32)),
                    _ => None,
                })
                .collect(),
            _ => Vec::new(),
        },
        None => Vec::new(),
    };
    p.from_option(items);
    p
}
/// A tool's popup is answered as it closes, with its program's exit and what it wrote, and
/// a command-line client without a session exits with its status (answer_popup_closed, the
/// client's retval). A popup no tool asked for answers nobody.
pub fn answer_popup_closed(core: &mut Core, item: u64, status: i32, output: &[u8]) {
    let mut client = None;
    let answer = crate::command::answer::popup(status, output.to_vec());
    crate::command::queue::Queue::with_item(core, item, |it| {
        client = it.client;
        it.answer(answer);
    });
    if let Some(cl) = client.and_then(|c| core.clients.get_mut(&c)) {
        if cl.session.is_none() {
            cl.retval = status;
        }
    }
}
/// The item was queued for no client (a hook's or config file's).
pub fn item_has_no_client(core: &mut Core, item: u64) -> bool {
    let mut none = false;
    crate::command::queue::Queue::with_item(core, item, |it| none = it.client.is_none());
    none
}

/// tty_window_offset: the client's view of its tab, (ox, oy, sx, sy).
pub fn window_offset(core: &Core, c: ClientId) -> (u32, u32, u32, u32) {
    todo!("S9: tty_window_offset")
}
