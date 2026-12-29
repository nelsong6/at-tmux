//! A pane's output (S2): input.c's parser of what programs write (VT, OSC, DCS, APC, sixel
//! and kitty images, the at-protocol in band), and input-keys.c's encoding of keys and mouse
//! for a program ([`keys`]).
//!
//! The parser is Paul Williams' DEC ANSI parser (vt100.net/emu/dec_ansi_parser) as tmux has
//! it: 7-bit, with UTF-8; OSC (not APC) also ended by BEL; an APC state like OSC's; screen's
//! `ESC k ... ST` naming the tab; ESC inside DCS doubled to pass any bytes through.
//!
//! Everything it changes or asks outside itself goes through a [`Target`]: the screen being
//! written (screen-write.c) and the pane, popup or copy mode it writes for. Its two timers (a
//! string left unfinished for 5 s goes back to ground; requests to clients answered or given
//! up after 500 ms, checked every 100 ms) are deadlines the loop reads with
//! [`InputParser::deadline`] and fires with [`InputParser::timer`].
//!
//! Stated differences from input.c (nothing reads them): no debug log lines; the input buffer
//! limit (input-buffer-size) is read from the option when the buffer grows rather than pushed
//! by options.c; a parser restored mid-UTF-8 character continues it rather than ending the
//! server on its next byte.

mod base64;
mod dispatch;
pub mod handover;
pub mod keys;
pub mod pane;
#[cfg(test)]
mod recorded;
mod requests;
mod seams;
mod strings;
pub mod target;
#[cfg(test)]
mod tests;

use crate::objects::pane::Theme;
use crate::screen::colour::attr;
use crate::screen::grid::DEFAULT_CELL;
use crate::screen::utf8::{Utf8Data, Utf8State};
use crate::screen::{
    mode, SCREEN_CURSOR_BAR, SCREEN_CURSOR_BLOCK, SCREEN_CURSOR_DEFAULT, SCREEN_CURSOR_UNDERLINE,
    SIXEL_COLOUR_REGISTERS,
};
pub use pane::{
    cancel_requests, client_has_requests, key_pane, request_reply as pane_request_reply,
    reset_pane, timer_pane, PaneTarget, PaneWrite,
};
pub use requests::{request_cancel, request_reply, RequestReply};
pub use target::Target;

use crate::screen::Cell;

/// INPUT_BUF_START: the string buffer's first size, and the size it returns to at ground.
const INPUT_BUF_START: usize = 32;
/// INPUT_BUF_DEFAULT_SIZE: input-buffer-size's default.
pub const INPUT_BUF_DEFAULT_SIZE: usize = 1_048_576;
/// How long a string (DCS, OSC, APC, ESC k) may wait for its end.
const GROUND_TIMEOUT_MS: u64 = 5000;

/// How a string ended (enum input_end_type); its reply ends the same way.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Default)]
pub enum End {
    #[default]
    St,
    Bel,
}

/// The parser's states (struct input_state), named as tmux names them: the move carries the
/// name of the one a pane's parser is in.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum State {
    Ground,
    EscEnter,
    EscIntermediate,
    CsiEnter,
    CsiParameter,
    CsiIntermediate,
    CsiIgnore,
    DcsEnter,
    DcsParameter,
    DcsIntermediate,
    DcsHandler,
    DcsEscape,
    DcsIgnore,
    OscString,
    ApcString,
    RenameString,
    ConsumeSt,
}

impl State {
    pub const ALL: [State; 17] = [
        State::Ground,
        State::EscEnter,
        State::EscIntermediate,
        State::CsiEnter,
        State::CsiParameter,
        State::CsiIntermediate,
        State::CsiIgnore,
        State::DcsEnter,
        State::DcsParameter,
        State::DcsIntermediate,
        State::DcsHandler,
        State::DcsEscape,
        State::DcsIgnore,
        State::OscString,
        State::ApcString,
        State::RenameString,
        State::ConsumeSt,
    ];

    pub fn name(self) -> &'static str {
        match self {
            State::Ground => "ground",
            State::EscEnter => "esc_enter",
            State::EscIntermediate => "esc_intermediate",
            State::CsiEnter => "csi_enter",
            State::CsiParameter => "csi_parameter",
            State::CsiIntermediate => "csi_intermediate",
            State::CsiIgnore => "csi_ignore",
            State::DcsEnter => "dcs_enter",
            State::DcsParameter => "dcs_parameter",
            State::DcsIntermediate => "dcs_intermediate",
            State::DcsHandler => "dcs_handler",
            State::DcsEscape => "dcs_escape",
            State::DcsIgnore => "dcs_ignore",
            State::OscString => "osc_string",
            State::ApcString => "apc_string",
            State::RenameString => "rename_string",
            State::ConsumeSt => "consume_st",
        }
    }

    pub fn from_name(name: &str) -> Option<State> {
        State::ALL.iter().copied().find(|s| s.name() == name)
    }
}

/// What a byte runs (the transition tables' handlers).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum Handler {
    None,
    C0,
    Print,
    Intermediate,
    Parameter,
    Input,
    EscDispatch,
    CsiDispatch,
    DcsDispatch,
    TopBitSet,
    EndBel,
}

/// The transition a byte takes from a state (input.c's tables, INPUT_STATE_ANYWHERE first).
fn transition(state: State, ch: u8) -> (Handler, Option<State>) {
    use Handler as H;
    use State as S;

    // INPUT_STATE_ANYWHERE: every state but dcs_handler and dcs_escape.
    if !matches!(state, S::DcsHandler | S::DcsEscape) {
        match ch {
            0x18 | 0x1a => return (H::C0, Some(S::Ground)),
            0x1b => return (H::None, Some(S::EscEnter)),
            _ => {}
        }
    }
    let c0 = matches!(ch, 0x00..=0x17 | 0x19 | 0x1c..=0x1f);
    match state {
        S::Ground => match ch {
            _ if c0 => (H::C0, None),
            0x20..=0x7e => (H::Print, None),
            0x7f => (H::None, None),
            _ => (H::TopBitSet, None),
        },
        S::EscEnter => match ch {
            _ if c0 => (H::C0, None),
            0x20..=0x2f => (H::Intermediate, Some(S::EscIntermediate)),
            0x50 => (H::None, Some(S::DcsEnter)),
            0x58 | 0x5e => (H::None, Some(S::ConsumeSt)),
            0x5b => (H::None, Some(S::CsiEnter)),
            0x5d => (H::None, Some(S::OscString)),
            0x5f => (H::None, Some(S::ApcString)),
            0x6b => (H::None, Some(S::RenameString)),
            0x30..=0x7e => (H::EscDispatch, Some(S::Ground)),
            _ => (H::None, None),
        },
        S::EscIntermediate => match ch {
            _ if c0 => (H::C0, None),
            0x20..=0x2f => (H::Intermediate, None),
            0x30..=0x7e => (H::EscDispatch, Some(S::Ground)),
            _ => (H::None, None),
        },
        S::CsiEnter => match ch {
            _ if c0 => (H::C0, None),
            0x20..=0x2f => (H::Intermediate, Some(S::CsiIntermediate)),
            0x30..=0x3b => (H::Parameter, Some(S::CsiParameter)),
            0x3c..=0x3f => (H::Intermediate, Some(S::CsiParameter)),
            0x40..=0x7e => (H::CsiDispatch, Some(S::Ground)),
            _ => (H::None, None),
        },
        S::CsiParameter => match ch {
            _ if c0 => (H::C0, None),
            0x20..=0x2f => (H::Intermediate, Some(S::CsiIntermediate)),
            0x30..=0x3b => (H::Parameter, None),
            0x3c..=0x3f => (H::None, Some(S::CsiIgnore)),
            0x40..=0x7e => (H::CsiDispatch, Some(S::Ground)),
            _ => (H::None, None),
        },
        S::CsiIntermediate => match ch {
            _ if c0 => (H::C0, None),
            0x20..=0x2f => (H::Intermediate, None),
            0x30..=0x3f => (H::None, Some(S::CsiIgnore)),
            0x40..=0x7e => (H::CsiDispatch, Some(S::Ground)),
            _ => (H::None, None),
        },
        S::CsiIgnore => match ch {
            _ if c0 => (H::C0, None),
            0x40..=0x7e => (H::None, Some(S::Ground)),
            _ => (H::None, None),
        },
        S::DcsEnter => match ch {
            _ if c0 => (H::None, None),
            0x20..=0x2f => (H::Intermediate, Some(S::DcsIntermediate)),
            0x30..=0x39 | 0x3b => (H::Parameter, Some(S::DcsParameter)),
            0x3a => (H::None, Some(S::DcsIgnore)),
            0x3c..=0x3f => (H::Intermediate, Some(S::DcsParameter)),
            0x40..=0x7e => (H::Input, Some(S::DcsHandler)),
            _ => (H::None, None),
        },
        S::DcsParameter => match ch {
            _ if c0 => (H::None, None),
            0x20..=0x2f => (H::Intermediate, Some(S::DcsIntermediate)),
            0x30..=0x39 | 0x3b => (H::Parameter, None),
            0x3a | 0x3c..=0x3f => (H::None, Some(S::DcsIgnore)),
            0x40..=0x7e => (H::Input, Some(S::DcsHandler)),
            _ => (H::None, None),
        },
        S::DcsIntermediate => match ch {
            _ if c0 => (H::None, None),
            0x20..=0x2f => (H::Intermediate, None),
            0x30..=0x3f => (H::None, Some(S::DcsIgnore)),
            0x40..=0x7e => (H::Input, Some(S::DcsHandler)),
            _ => (H::None, None),
        },
        S::DcsHandler => match ch {
            0x1b => (H::None, Some(S::DcsEscape)),
            _ => (H::Input, None),
        },
        S::DcsEscape => match ch {
            0x5c => (H::DcsDispatch, Some(S::Ground)),
            _ => (H::Input, Some(S::DcsHandler)),
        },
        S::DcsIgnore => (H::None, None),
        S::OscString => match ch {
            0x07 => (H::EndBel, Some(S::Ground)),
            0x20..=0xff => (H::Input, None),
            _ => (H::None, None),
        },
        S::ApcString | S::RenameString => match ch {
            0x20..=0xff => (H::Input, None),
            _ => (H::None, None),
        },
        S::ConsumeSt => (H::None, None),
    }
}

/// The cell being written and the character sets (struct input_cell).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct InputCell {
    pub cell: Cell,
    /// SO/SI: 1 when G1 is in use.
    pub set: u32,
    /// 1 when G0 (G1) is the line-drawing set.
    pub g0set: u32,
    pub g1set: u32,
}

impl Default for InputCell {
    fn default() -> Self {
        InputCell {
            cell: DEFAULT_CELL,
            set: 0,
            g0set: 0,
            g1set: 0,
        }
    }
}

/// A CSI or DCS parameter (struct input_param).
#[derive(Clone, Debug, PartialEq, Eq)]
enum Param {
    Missing,
    Number(i32),
    String(String),
}

/// INPUT_DISCARD and INPUT_LAST.
const INPUT_DISCARD: u32 = 0x1;
const INPUT_LAST: u32 = 0x2;
/// Most parameters a sequence may have (param_list's size).
const MAX_PARAMS: usize = 24;
/// interm_buf's and param_buf's sizes: one less is kept, the last byte being C's NUL.
const INTERM_SIZE: usize = 4;
const PARAM_SIZE: usize = 64;

/// A pane's parser (struct input_ctx): what it has read of a sequence, the cell it writes with,
/// what DECSC saved, and its requests to clients.
pub struct InputParser {
    pub(crate) cell: InputCell,
    pub(crate) old_cell: InputCell,
    pub(crate) old_cx: u32,
    pub(crate) old_cy: u32,
    pub(crate) old_mode: u32,

    pub(crate) interm: Vec<u8>,
    pub(crate) param: Vec<u8>,
    pub(crate) input: Vec<u8>,
    /// The string buffer's size as input.c grows it (input_space), which decides when a
    /// string is too long and is discarded.
    pub(crate) input_space: usize,
    pub(crate) input_end: End,

    params: Vec<Param>,

    pub(crate) utf8data: Utf8Data,
    pub(crate) utf8started: bool,

    pub(crate) ch: u8,
    pub(crate) last: Utf8Data,

    pub(crate) state: State,
    pub(crate) flags: u32,

    pub(crate) requests: std::collections::VecDeque<requests::Request>,
    request_deadline: Option<u64>,

    /// Everything read since the parser was last in ground (capture-pane -P).
    pub(crate) since_ground: Vec<u8>,
    ground_deadline: Option<u64>,
}

impl Default for InputParser {
    fn default() -> Self {
        Self::new()
    }
}

impl InputParser {
    /// input_init: a parser in ground with the default cell.
    pub fn new() -> Self {
        let mut ictx = InputParser {
            cell: InputCell::default(),
            old_cell: InputCell::default(),
            old_cx: 0,
            old_cy: 0,
            old_mode: 0,
            interm: Vec::new(),
            param: Vec::new(),
            input: Vec::new(),
            input_space: INPUT_BUF_START,
            input_end: End::St,
            params: Vec::new(),
            utf8data: Utf8Data::default(),
            utf8started: false,
            ch: 0,
            last: Utf8Data::default(),
            state: State::Ground,
            flags: 0,
            requests: Default::default(),
            request_deadline: None,
            since_ground: Vec::new(),
            ground_deadline: None,
        };
        ictx.reset_cell();
        ictx.clear();
        ictx
    }

    /// Parses bytes through a target (input_parse, and input_parse_screen for popups and
    /// copy mode).
    pub fn parse_into(&mut self, t: &mut dyn Target, buf: &[u8]) {
        if buf.is_empty() {
            return;
        }
        for &ch in buf {
            self.ch = ch;
            let (handler, next) = transition(self.state, ch);

            // Any state but print stops the current collection: checking whether the
            // attributes changed for every character would cost more.
            if handler != Handler::Print {
                t.collect_end();
            }

            self.run(handler, t);
            if let Some(state) = next {
                self.set_state(state, t);
            }
            if self.state != State::Ground {
                self.since_ground.push(ch);
            }
        }
    }

    fn run(&mut self, handler: Handler, t: &mut dyn Target) {
        match handler {
            Handler::None => {}
            Handler::C0 => self.c0_dispatch(t),
            Handler::Print => self.print(t),
            Handler::Intermediate => self.intermediate(),
            Handler::Parameter => self.parameter(),
            Handler::Input => self.input_byte(t),
            Handler::EscDispatch => self.esc_dispatch(t),
            Handler::CsiDispatch => self.csi_dispatch(t),
            Handler::DcsDispatch => self.dcs_dispatch(t),
            Handler::TopBitSet => self.top_bit_set(t),
            Handler::EndBel => self.input_end = End::Bel,
        }
    }

    /// input_set_state: the old state's exit, then the new one's entry.
    fn set_state(&mut self, state: State, t: &mut dyn Target) {
        match self.state {
            State::OscString => self.exit_osc(t),
            State::ApcString => self.exit_apc(t),
            State::RenameString => self.exit_rename(t),
            _ => {}
        }
        self.state = state;
        match state {
            State::Ground => self.ground(),
            State::EscEnter | State::CsiEnter => self.clear(),
            State::DcsEnter
            | State::OscString
            | State::ApcString
            | State::RenameString
            | State::ConsumeSt => self.enter_string(t),
            _ => {}
        }
    }

    /// input_reset: the default cell, ground, and with `clear` the pane's screen reset
    /// (send-keys -R). `t` is the pane's target.
    pub fn reset(&mut self, t: &mut dyn Target, clear: bool) {
        self.reset_cell();
        if clear && t.is_pane() {
            t.reset();
        }
        self.clear();
        self.state = State::Ground;
        self.flags = 0;
    }

    /// input_free's part beyond dropping: the pane's synchronized output ends.
    pub fn free(self, t: &mut dyn Target) {
        t.stop_sync();
    }

    /// input_pending: what was read since the parser was last in ground.
    pub fn pending(&self) -> &[u8] {
        &self.since_ground
    }

    /// The state the parser is in.
    pub fn state(&self) -> State {
        self.state
    }

    /// When the loop must call [`InputParser::timer`] next, in get_timer milliseconds.
    pub fn deadline(&self) -> Option<u64> {
        match (self.ground_deadline, self.request_deadline) {
            (Some(a), Some(b)) => Some(a.min(b)),
            (a, b) => a.or(b),
        }
    }

    /// Runs whichever timer is due: a string waiting 5 s for its end goes back to ground
    /// (input_ground_timer_callback); requests older than 500 ms are given up, a queued
    /// reply sent (input_request_timer_callback).
    pub fn timer(&mut self, t: &mut dyn Target) {
        let now = t.now_ms();
        if self.ground_deadline.is_some_and(|d| now >= d) {
            self.ground_deadline = None;
            self.reset(t, false);
        }
        if self.request_deadline.is_some_and(|d| now >= d) {
            self.request_deadline = None;
            self.request_timer(t);
        }
    }

    /// input_reset_cell.
    fn reset_cell(&mut self) {
        self.cell = InputCell::default();
        self.old_cell = self.cell;
        self.old_cx = 0;
        self.old_cy = 0;
    }

    /// input_save_state (DECSC, CSI s).
    fn save_state(&mut self, t: &dyn Target) {
        self.old_cell = self.cell;
        self.old_cx = t.cx();
        self.old_cy = t.cy();
        self.old_mode = t.mode();
    }

    /// input_restore_state (DECRC, CSI u).
    fn restore_state(&mut self, t: &mut dyn Target) {
        self.cell = self.old_cell;
        if self.old_mode & mode::ORIGIN != 0 {
            t.mode_set(mode::ORIGIN);
        } else {
            t.mode_clear(mode::ORIGIN);
        }
        t.cursor_move(self.old_cx as i32, self.old_cy as i32, false);
    }

    /// input_clear: forget the sequence read so far.
    fn clear(&mut self) {
        self.ground_deadline = None;
        self.interm.clear();
        self.param.clear();
        self.input.clear();
        self.input_end = End::St;
        self.flags &= !INPUT_DISCARD;
    }

    /// input_ground: entering ground forgets what was read and shrinks the string buffer.
    fn ground(&mut self) {
        self.ground_deadline = None;
        self.since_ground.clear();
        if self.input_space > INPUT_BUF_START {
            self.input_space = INPUT_BUF_START;
            self.input = Vec::new();
        }
    }

    /// input_enter_dcs, input_enter_osc, input_enter_apc, input_enter_rename (consume_st's
    /// too): a string starts, and has 5 s to end.
    fn enter_string(&mut self, t: &dyn Target) {
        self.clear();
        self.ground_deadline = Some(t.now_ms() + GROUND_TIMEOUT_MS);
        self.flags &= !INPUT_LAST;
    }

    /// input_stop_utf8: a character cut short is written as U+FFFD.
    fn stop_utf8(&mut self, t: &mut dyn Target) {
        if self.utf8started {
            let mut rc = Utf8Data {
                size: 3,
                have: 3,
                width: 1,
                ..Utf8Data::default()
            };
            rc.data[..3].copy_from_slice(b"\xef\xbf\xbd");
            self.cell.cell.data.copy_from(&rc);
            t.collect_add(&self.cell.cell);
        }
        self.utf8started = false;
    }

    /// input_print: a printable ASCII character, in the line-drawing set if the set in use
    /// is.
    fn print(&mut self, t: &mut dyn Target) {
        self.stop_utf8(t);
        let set = if self.cell.set == 0 {
            self.cell.g0set
        } else {
            self.cell.g1set
        };
        if set == 1 {
            self.cell.cell.attr |= attr::CHARSET;
        } else {
            self.cell.cell.attr &= !attr::CHARSET;
        }
        self.cell.cell.data.set(self.ch);
        t.collect_add(&self.cell.cell);

        self.last.copy_from(&self.cell.cell.data);
        self.flags |= INPUT_LAST;
        self.cell.cell.attr &= !attr::CHARSET;
    }

    /// input_intermediate.
    fn intermediate(&mut self) {
        if self.interm.len() == INTERM_SIZE - 1 {
            self.flags |= INPUT_DISCARD;
        } else {
            self.interm.push(self.ch);
        }
    }

    /// input_parameter.
    fn parameter(&mut self) {
        if self.param.len() == PARAM_SIZE - 1 {
            self.flags |= INPUT_DISCARD;
        } else {
            self.param.push(self.ch);
        }
    }

    /// input_input: a string's byte, unless the string has outgrown input-buffer-size.
    fn input_byte(&mut self, t: &dyn Target) {
        let mut available = self.input_space;
        if self.input.len() + 1 >= available {
            let limit = usize::try_from(t.global_option("input-buffer-size"))
                .unwrap_or(INPUT_BUF_DEFAULT_SIZE);
            while self.input.len() + 1 >= available {
                available *= 2;
                if available > limit {
                    self.flags |= INPUT_DISCARD;
                    return;
                }
                self.input_space = available;
            }
        }
        self.input.push(self.ch);
    }

    /// input_top_bit_set: a byte of a UTF-8 character.
    fn top_bit_set(&mut self, t: &mut dyn Target) {
        self.flags &= !INPUT_LAST;

        if !self.utf8started {
            self.utf8started = true;
            if self.utf8data.open(self.ch) != Utf8State::More {
                self.stop_utf8(t);
            }
            return;
        }
        match self.utf8data.append(self.ch) {
            Utf8State::More => return,
            Utf8State::Error => {
                self.stop_utf8(t);
                return;
            }
            Utf8State::Done => {}
        }
        self.utf8started = false;

        self.cell.cell.data.copy_from(&self.utf8data);
        t.collect_add(&self.cell.cell);

        self.last.copy_from(&self.cell.cell.data);
        self.flags |= INPUT_LAST;
    }

    /// input_split: the parameter text as a list; Err for a number past INT_MAX or more than
    /// 23 parameters.
    fn split(&mut self) -> Result<(), ()> {
        self.params.clear();
        if self.param.is_empty() {
            return Ok(());
        }
        let text = String::from_utf8_lossy(&self.param).into_owned();
        for out in text.split(';') {
            let ip = if out.is_empty() {
                Param::Missing
            } else if out.contains(':') {
                Param::String(out.to_string())
            } else {
                Param::Number(strtonum(out).ok_or(())?)
            };
            self.params.push(ip);
            if self.params.len() == MAX_PARAMS {
                return Err(());
            }
        }
        Ok(())
    }

    /// input_get: parameter `index`, `default` when missing, at least `min`, -1 for a
    /// string.
    fn get(&self, index: usize, min: i32, default: i32) -> i32 {
        match self.params.get(index) {
            None | Some(Param::Missing) => default,
            Some(Param::String(_)) => -1,
            Some(Param::Number(n)) => (*n).max(min),
        }
    }

    /// input_reply: a reply to the program, queued behind requests waiting for clients when
    /// `add` (so replies keep the order the program asked in).
    fn reply(&mut self, t: &mut dyn Target, add: bool, text: &[u8]) {
        if add && !self.requests.is_empty() {
            self.make_request(t, requests::Kind::Queue).data = text.to_vec();
        } else {
            t.reply(text);
        }
    }
}

/// strtonum(s, 0, INT_MAX): digits only reach here.
fn strtonum(s: &str) -> Option<i32> {
    let n: u64 = s.parse().ok()?;
    i32::try_from(n).ok()
}
