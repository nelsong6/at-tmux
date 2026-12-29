//! Every call S9 makes into an area that has not landed what it needs, each the C it stands
//! for; assembly points each at the real function. Calls into areas already in the core go
//! straight there (or through S6's `server::seams`).

use crate::ids::ClientId;
use crate::Core;

/// Bytes the client's connection has queued and not yet written (EVBUFFER_LENGTH of the
/// window's output, draw.h's queued): P1's Connection's count.
pub fn connection_queued(core: &Core, c: ClientId) -> usize {
    core.clients
        .get(&c)
        .and_then(|cl| cl.peer.as_ref())
        .map_or(0, |p| p.conn.queued())
}

/// What was sent to a client as cells, for the output taps (draw_tap_sent_cells, R4's
/// recording): each frame to every registered tap, as the C's registry did.
pub fn taps_sent_cells(core: &mut Core, c: ClientId, frames: &[Vec<u8>]) {
    let taps: Vec<_> = core
        .registry
        .draw_taps
        .iter()
        .map(|t| t.sent_window)
        .collect();
    for frame in frames {
        for f in &taps {
            f(core, c, frame);
        }
    }
}

/// What was sent to a client as bytes, for the output taps (draw_tap_sent).
pub fn taps_sent(core: &mut Core, c: ClientId, bytes: &[u8]) {
    let taps: Vec<_> = core.registry.draw_taps.iter().map(|t| t.sent).collect();
    for f in taps {
        f(core, c, bytes);
    }
}

/// What was dropped for a client, for the output taps (draw_tap_discarded).
pub fn taps_discarded(core: &mut Core, c: ClientId, n: usize) {
    let taps: Vec<_> = core
        .registry
        .draw_taps
        .iter()
        .map(|t| t.discarded)
        .collect();
    for f in taps {
        f(core, c, n);
    }
}

/// Whether any pane is waiting on this client's terminal for an answer
/// (!TAILQ_EMPTY(&c->input_requests)).
pub fn client_has_input_requests(core: &Core, c: ClientId) -> bool {
    crate::input::client_has_requests(core, c)
}

/// The terminal's clipboard, to the pane whose OSC 52 query asked
/// (input_request_reply(c, INPUT_REQUEST_CLIPBOARD, ...)).
pub fn input_request_clipboard_reply(core: &mut Core, c: ClientId, data: &[u8]) {
    crate::input::pane_request_reply(
        core,
        c,
        &crate::input::RequestReply::Clipboard(data.to_vec()),
    );
}

/// A palette colour, to the pane whose OSC 4 query asked
/// (input_request_reply(c, INPUT_REQUEST_PALETTE, ...)).
pub fn input_request_palette_reply(core: &mut Core, c: ClientId, idx: u32, colour: i32) {
    crate::input::pane_request_reply(
        core,
        c,
        &crate::input::RequestReply::Palette {
            idx: idx as i32,
            colour,
        },
    );
}

/// What the client has sent that the loop hasn't delivered yet, so the key timer decides on
/// everything that has arrived (tty_read_waiting's FIONREAD read). The reactor hands a timer
/// out before input waiting behind it, so this needs its waiting bytes for one client (P1).
pub fn read_waiting(core: &mut Core, c: ClientId) -> Vec<u8> {
    Vec::new()
}

/// A pane's palette (wp->palette): the colours its program set and pane-colours sets.
pub fn pane_palette(core: &Core, wp: crate::ids::PaneId) -> Option<crate::screen::colour::Palette> {
    core.pane(wp).map(|p| p.palette.clone())
}

/// Where the client's status lines are (status_at_line): 0 at the top, more below, -1 none.
pub fn status_at_line(core: &Core, c: ClientId) -> i32 {
    crate::ui::status::at_line(core, c)
}

/// How many status lines the client has (status_line_size).
pub fn status_line_size(core: &Core, c: ClientId) -> u32 {
    crate::ui::status::line_size(core, c)
}

/// A pane's tab-style and tab-active-style as cells, expanded as formats of the pane
/// (tty_window_pane_styles: style_add of each over its palette's colours).
pub fn pane_styles(
    core: &Core,
    wp: crate::ids::PaneId,
) -> (crate::screen::Cell, crate::screen::Cell) {
    use crate::format::{Tree, FORMAT_NOJOBS, FORMAT_PANE};
    use crate::options::{string_to_style, Place};
    use crate::screen::style::style_add;
    let Some(p) = core.pane(wp) else {
        return (
            crate::screen::grid::DEFAULT_CELL,
            crate::screen::grid::DEFAULT_CELL,
        );
    };
    let mut ft = Tree::new(core, None, None, FORMAT_PANE | wp.0, FORMAT_NOJOBS);
    ft.defaults(None, None, None, Some(wp));
    // tty_window_default_style: the default cell in the pane's palette's colours.
    let mut base = crate::screen::grid::DEFAULT_CELL;
    base.fg = p.palette.fg;
    base.bg = p.palette.bg;
    let mut active = base.clone();
    style_add(
        &mut active,
        string_to_style(core, Place::Pane(wp), "tab-active-style", Some(&ft)).as_ref(),
    );
    let mut gc = base;
    style_add(
        &mut gc,
        string_to_style(core, Place::Pane(wp), "tab-style", Some(&ft)).as_ref(),
    );
    (gc, active)
}
