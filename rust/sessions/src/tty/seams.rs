//! Every call S9 makes into an area that has not landed what it needs, each the C it stands
//! for; assembly points each at the real function. Calls into areas already in the core go
//! straight there (or through S6's `server::seams`).

use crate::ids::ClientId;
use crate::Core;

/// Bytes the client's connection has queued and not yet written (EVBUFFER_LENGTH of the
/// window's output, draw.h's queued). P1's Connection keeps no count yet, so 0: a window
/// client is never blocked for a slow connection until it does.
pub fn connection_queued(core: &Core, c: ClientId) -> usize {
    0
}

/// What was sent to a client as cells, for the output taps (draw_tap_sent_cells, R4's
/// recording). No tap registry exists yet.
pub fn taps_sent_cells(core: &mut Core, c: ClientId, frames: &[Vec<u8>]) {}

/// What was sent to a client as bytes, for the output taps (draw_tap_sent).
pub fn taps_sent(core: &mut Core, c: ClientId, bytes: &[u8]) {}

/// What was dropped for a client, for the output taps (draw_tap_discarded).
pub fn taps_discarded(core: &mut Core, c: ClientId, n: usize) {}

/// Whether any pane is waiting on this client's terminal for an answer
/// (!TAILQ_EMPTY(&c->input_requests)).
pub fn client_has_input_requests(core: &Core, c: ClientId) -> bool {
    crate::input::client_has_requests(core, c)
}

/// The terminal's clipboard, to the pane whose OSC 52 query asked
/// (input_request_reply(c, INPUT_REQUEST_CLIPBOARD, ...)).
pub fn input_request_clipboard_reply(core: &mut Core, c: ClientId, data: &[u8]) {
    crate::input::pane_request_reply(core, c, &crate::input::RequestReply::Clipboard(data.to_vec()));
}

/// A palette colour, to the pane whose OSC 4 query asked
/// (input_request_reply(c, INPUT_REQUEST_PALETTE, ...)).
pub fn input_request_palette_reply(core: &mut Core, c: ClientId, idx: u32, colour: i32) {
    crate::input::pane_request_reply(core, c, &crate::input::RequestReply::Palette { idx: idx as i32, colour });
}

/// What the client has sent that the loop hasn't delivered yet, so the key timer decides on
/// everything that has arrived (tty_read_waiting's FIONREAD read). The reactor hands a timer
/// out before input waiting behind it, so this needs its waiting bytes for one client (P1).
pub fn read_waiting(core: &mut Core, c: ClientId) -> Vec<u8> {
    Vec::new()
}
