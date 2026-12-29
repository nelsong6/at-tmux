//! Questions a program asks that the terminal must answer (OSC 4 ?, OSC 52 ?), sent on to a
//! client's terminal, and the replies queued behind them so the program gets its answers in
//! the order it asked (input.c's struct input_request, input_add_request,
//! input_request_reply, input_cancel_requests, the request timer).
//!
//! A client's list of the requests it was sent (c->input_requests) is not kept on the client:
//! every request carries the client it went to and a number from one counter, so a client's
//! requests in the order they were made are the panes' requests for it sorted by that number.

use super::strings::clipboard_reply;
use super::{End, InputParser, Target};
use crate::ids::ClientId;
use std::sync::atomic::{AtomicU64, Ordering};

/// INPUT_REQUEST_TIMEOUT: how long a request waits for its client, in milliseconds.
const REQUEST_TIMEOUT_MS: u64 = 500;
/// How often waiting requests are checked.
const REQUEST_TICK_MS: u64 = 100;

/// The order requests are made in, across every pane (the order of a client's list).
static NEXT_REQUEST: AtomicU64 = AtomicU64::new(1);

/// enum input_request_type.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Kind {
    Palette,
    Clipboard,
    /// A reply held behind an earlier request.
    Queue,
}

/// struct input_request.
#[derive(Clone, Debug)]
pub(crate) struct Request {
    pub seq: u64,
    pub kind: Kind,
    pub client: Option<ClientId>,
    /// get_timer() when made.
    pub t: u64,
    pub end: End,
    /// The palette index asked, or for the clipboard how the query ended.
    pub idx: i32,
    /// A queued reply's bytes.
    pub data: Vec<u8>,
}

/// What a client's terminal answered (input_request_palette_data, input_request_clipboard_data).
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum RequestReply {
    Palette { idx: i32, colour: i32 },
    Clipboard(Vec<u8>),
}

impl RequestReply {
    fn kind(&self) -> Kind {
        match self {
            RequestReply::Palette { .. } => Kind::Palette,
            RequestReply::Clipboard(_) => Kind::Clipboard,
        }
    }
}

impl InputParser {
    /// input_make_request: added at the end; the first starts the timer.
    pub(super) fn make_request(&mut self, t: &dyn Target, kind: Kind) -> &mut Request {
        let now = t.now_ms();
        if self.requests.is_empty() {
            self.request_deadline = Some(now + REQUEST_TICK_MS);
        }
        self.requests.push_back(Request {
            seq: NEXT_REQUEST.fetch_add(1, Ordering::Relaxed),
            kind,
            client: None,
            t: now,
            end: End::St,
            idx: 0,
            data: Vec::new(),
        });
        self.requests.back_mut().expect("just pushed")
    }

    /// input_add_request: asks the most recently active client showing the pane, or answers
    /// at once from a window client's palette. False when no client can be asked.
    pub(super) fn add_request(&mut self, t: &mut dyn Target, kind: Kind, idx: i32) -> bool {
        if !t.is_pane() {
            return false;
        }
        let Some(client) = t.request_client() else {
            return false;
        };
        let end = self.input_end;
        let ir = self.make_request(t, kind);
        ir.client = Some(client);
        ir.idx = idx;
        ir.end = end;
        let seq = ir.seq;

        // A window said its palette when it attached: answer from that, as its terminal's
        // reply would be (input_request_reply), among this pane's requests.
        if kind == Kind::Palette {
            if let Some(colour) = t.client_palette(client, idx) {
                if colour != -1 {
                    let reply = RequestReply::Palette { idx, colour };
                    if let Some(found) = self.find_answered(client, &reply) {
                        self.answer(t, found, &reply);
                    }
                }
                return true;
            }
        }

        match kind {
            Kind::Palette => t.client_query_palette(client, idx),
            Kind::Clipboard => t.client_query_clipboard(client),
            Kind::Queue => {}
        }
        true
    }

    /// input_request_timer_callback: requests older than 500 ms go, a queued reply sent as
    /// it goes; the timer runs on while any are left.
    pub(super) fn request_timer(&mut self, t: &mut dyn Target) {
        let now = t.now_ms();
        let mut kept = std::collections::VecDeque::new();
        for ir in std::mem::take(&mut self.requests) {
            if ir.t >= now.wrapping_sub(REQUEST_TIMEOUT_MS) {
                kept.push_back(ir);
                continue;
            }
            if ir.kind == Kind::Queue {
                t.reply(&ir.data);
            }
        }
        self.requests = kept;
        if !self.requests.is_empty() {
            self.request_deadline = Some(now + REQUEST_TICK_MS);
        }
    }

    /// The requests sent to a client, with their numbers and what they asked.
    pub(crate) fn client_requests(
        &self,
        client: ClientId,
    ) -> impl Iterator<Item = (u64, Kind, i32)> + '_ {
        self.requests
            .iter()
            .filter(move |ir| ir.client == Some(client))
            .map(|ir| (ir.seq, ir.kind, ir.idx))
    }

    fn free_request(&mut self, seq: u64) {
        self.requests.retain(|ir| ir.seq != seq);
    }

    /// [`request_reply`]'s walk over this parser's requests alone.
    fn find_answered(&mut self, client: ClientId, reply: &RequestReply) -> Option<u64> {
        let mut me = [self];
        request_reply(&mut me, client, reply).map(|(_, seq)| seq)
    }

    /// The second half of input_request_reply, on the pane whose request was answered: the
    /// queued replies before it are sent, then its answer, then those queued behind it up to
    /// the next request still waiting.
    pub(crate) fn answer(&mut self, t: &mut dyn Target, found: u64, reply: &RequestReply) {
        let mut complete = false;
        while let Some(ir) = self.requests.front() {
            if complete && ir.kind != Kind::Queue {
                break;
            }
            let ir = self.requests.pop_front().expect("front exists");
            if ir.kind == Kind::Queue {
                t.reply(&ir.data);
            } else if ir.seq == found {
                match reply {
                    RequestReply::Palette { idx, colour } => {
                        self.osc_colour_reply(t, false, 4, *idx, *colour, ir.end);
                    }
                    RequestReply::Clipboard(data) => self.clipboard_answer(t, &ir, data),
                }
                complete = true;
            }
        }
    }

    /// input_request_clipboard_reply: the client's clipboard to the program, kept as a paste
    /// buffer too when get-clipboard is buffer (3).
    fn clipboard_answer(&mut self, t: &mut dyn Target, ir: &Request, data: &[u8]) {
        let state = t.global_option("get-clipboard");
        if state == 0 || state == 1 {
            return;
        }
        if state == 3 {
            t.paste_add(data.to_vec());
        }
        let end = if ir.idx == End::Bel as i32 {
            End::Bel
        } else {
            End::St
        };
        t.reply(&clipboard_reply(data, end));
    }
}

/// input_request_reply's first half: a client's terminal answered. Its requests are walked
/// in the order they were made, those of another kind (or another palette index) given up,
/// to the one this answers. Returns which parser (an index into `parsers`) and request to
/// answer with [`InputParser::answer`], called with that pane's target.
pub fn request_reply(
    parsers: &mut [&mut InputParser],
    client: ClientId,
    reply: &RequestReply,
) -> Option<(usize, u64)> {
    let mut list: Vec<(u64, usize, Kind, i32)> = parsers
        .iter()
        .enumerate()
        .flat_map(|(i, p)| {
            p.client_requests(client)
                .map(move |(seq, k, idx)| (seq, i, k, idx))
        })
        .collect();
    list.sort_by_key(|r| r.0);

    let kind = reply.kind();
    for (seq, i, k, idx) in list {
        if k != kind {
            parsers[i].free_request(seq);
            continue;
        }
        if let RequestReply::Palette { idx: answered, .. } = reply {
            if *answered != idx {
                parsers[i].free_request(seq);
                continue;
            }
        }
        return Some((i, seq));
    }
    None
}

/// input_cancel_requests: a client going takes its requests with it.
pub fn request_cancel(parsers: &mut [&mut InputParser], client: ClientId) {
    for p in parsers.iter_mut() {
        p.requests.retain(|ir| ir.client != Some(client));
    }
}
