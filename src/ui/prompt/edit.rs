//! The prompt's line editor (status.c's status_prompt_key and the functions it calls): the
//! buffer of characters and the cursor in it, emacs and vi keys, words, paste, history and
//! the place completion fills. Nothing here touches the core: what a key needs from it (the
//! options it reads, the top paste buffer, completion, a key's name) comes in an [`Env`], and
//! what the key asks of the prompt's owner (an answer, closing) comes back as [`Step`]s, in
//! the order status.c makes those calls.

use crate::screen::utf8::{self, Utf8Data, Utf8State};
use ordos_platform::keys::*;

/// The prompt's flags (tmux.h's PROMPT_*), the same numbers.
pub mod flags {
    /// One key is the answer (command-prompt -1).
    pub const SINGLE: u32 = 0x1;
    /// Digits only; any other key answers and is passed on (-N).
    pub const NUMERIC: u32 = 0x2;
    /// Each change is an answer, prefixed `=`, `-` or `+` (-i).
    pub const INCREMENTAL: u32 = 0x4;
    /// The initial text is not a format.
    pub const NOFORMAT: u32 = 0x8;
    /// The answer is the next key's name (-k).
    pub const KEY: u32 = 0x10;
    /// A single-key prompt answered `y` at once (-y with -1).
    pub const ACCEPT: u32 = 0x20;
    /// The next key is taken as typed (C-v).
    pub const QUOTENEXT: u32 = 0x40;
    /// Backspace on an empty prompt cancels it (-b).
    pub const BSPACE_EXIT: u32 = 0x80;
}
use flags::*;

/// What a prompt asks for (enum prompt_type): each kind keeps a history of its own.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Default)]
pub enum Kind {
    #[default]
    Command = 0,
    Search = 1,
    Target = 2,
    WindowTarget = 3,
}

pub const KINDS: usize = 4;
const KIND_NAMES: [&str; KINDS] = ["command", "search", "target", "window-target"];

impl Kind {
    /// A kind by its name (status_prompt_type); None for one that isn't (PROMPT_TYPE_INVALID).
    pub fn from_name(name: &str) -> Option<Kind> {
        match KIND_NAMES.iter().position(|n| *n == name)? {
            0 => Some(Kind::Command),
            1 => Some(Kind::Search),
            2 => Some(Kind::Target),
            _ => Some(Kind::WindowTarget),
        }
    }

    /// Its name (status_prompt_type_string).
    pub fn name(self) -> &'static str {
        KIND_NAMES[self as usize]
    }

    fn all() -> [Kind; KINDS] {
        [
            Kind::Command,
            Kind::Search,
            Kind::Target,
            Kind::WindowTarget,
        ]
    }
}

/// The vi mode a prompt is in (prompt_mode): typing, or vi's command keys after Escape.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Default)]
pub enum Mode {
    #[default]
    Entry,
    Command,
}

/// Every prompt's history, a list per kind, oldest first (status_prompt_hlist), shared by
/// all clients and kept in the history file.
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct History {
    pub lists: [Vec<String>; KINDS],
}

impl History {
    /// Adds a line, keeping at most `limit` (status_prompt_add_history): the same line twice
    /// in a row is kept once.
    pub fn add(&mut self, line: &str, kind: Kind, limit: usize) {
        let list = &mut self.lists[kind as usize];
        let oldsize = list.len();
        let new = !(oldsize > 0 && list[oldsize - 1] == line);
        if limit > oldsize {
            if new {
                list.push(line.to_string());
            }
            return;
        }
        let freecount = (oldsize + new as usize - limit).min(oldsize);
        if freecount == 0 {
            return;
        }
        list.drain(..freecount);
        if new && limit > 0 {
            list.push(line.to_string());
        }
    }

    /// The line before the one `idx` stands at, moving `idx` back (status_prompt_up_history):
    /// None at the oldest. `idx` 0 is the empty line after the newest.
    pub fn up(&self, idx: &mut [usize; KINDS], kind: Kind) -> Option<&str> {
        let list = &self.lists[kind as usize];
        let i = &mut idx[kind as usize];
        if list.is_empty() || *i == list.len() {
            return None;
        }
        *i += 1;
        Some(&list[list.len() - *i])
    }

    /// The line after, back to the empty line (status_prompt_down_history).
    pub fn down(&self, idx: &mut [usize; KINDS], kind: Kind) -> &str {
        let list = &self.lists[kind as usize];
        let i = &mut idx[kind as usize];
        if list.is_empty() || *i == 0 {
            return "";
        }
        *i -= 1;
        if *i == 0 {
            return "";
        }
        &list[list.len() - *i]
    }

    /// A line of the history file, `kind:line` (status_prompt_add_typed_history); a line with
    /// no kind, or one that isn't, is a command line whole (an older file's).
    pub fn add_typed(&mut self, line: &str, limit: usize) {
        match line.split_once(':') {
            Some((kind, rest)) => match Kind::from_name(kind) {
                Some(kind) => self.add(rest, kind, limit),
                None => self.add(line, Kind::Command, limit),
            },
            None => self.add(line, Kind::Command, limit),
        }
    }

    /// The history file's text (status_prompt_save_history): each kind's lines in order.
    pub fn file_text(&self) -> String {
        let mut out = String::new();
        for kind in Kind::all() {
            for line in &self.lists[kind as usize] {
                out.push_str(kind.name());
                out.push(':');
                out.push_str(line);
                out.push('\n');
            }
        }
        out
    }

    /// Reads a history file's text (status_prompt_load_history): one entry per line, the last
    /// with or without its newline (an empty line is an empty command line, as fgetln reads it).
    pub fn load_text(&mut self, text: &[u8], limit: usize) {
        for line in text.split_inclusive(|b| *b == b'\n') {
            let line = line.strip_suffix(b"\n").unwrap_or(line);
            self.add_typed(&String::from_utf8_lossy(line), limit);
        }
    }
}

/// What the history file is, from the `history-file` option (status_prompt_find_history_file):
/// none when empty, the path when absolute, under the home folder when it starts `~/`, and
/// none otherwise.
pub fn history_path(option: &str, home: Option<&str>) -> Option<String> {
    if option.is_empty() {
        return None;
    }
    if option.starts_with('/') {
        return Some(option.to_string());
    }
    let rest = option.strip_prefix("~/")?;
    Some(format!("{}/{}", home?, rest))
}

/// What a key asks of the prompt's owner, in order.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum Step {
    /// Calls the prompt's answer with `text` (None when cancelled); `done` is false for an
    /// incremental prompt's change. `close` says what follows.
    Answer {
        text: Option<String>,
        done: bool,
        close: Close,
    },
    /// Closes the prompt (status_prompt_clear).
    Clear,
}

/// What follows an answer.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Close {
    /// The prompt closes whatever the answer says (a key prompt, a numeric prompt's end).
    Always,
    /// It closes unless the answer keeps it open (the input callback returned non-zero).
    UnlessKept,
    /// It stays (an incremental change).
    Never,
}

/// What a key did.
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct Outcome {
    pub steps: Vec<Step>,
    /// The status line needs drawing again (CLIENT_REDRAWSTATUS).
    pub redraw: bool,
    /// The key was not the prompt's: it goes on to the bindings (status_prompt_key's 1).
    pub pass_on: bool,
}

/// What a key needs from the world outside the prompt.
pub trait Host {
    /// The newest paste buffer's bytes (paste_get_top).
    fn paste_top(&self) -> Option<Vec<u8>>;
    /// A key's name (key_string_lookup_key).
    fn key_name(&self, key: u64) -> String;
    /// Completes `word`, which starts at character `offset` of `editor`'s line
    /// (status_prompt_complete): the text to put in its place, or None (perhaps having
    /// opened a menu of choices).
    fn complete(&mut self, editor: &Editor, word: &str, offset: usize) -> Option<String>;
}

/// What a key needs from outside the prompt.
pub struct Env<'a> {
    /// `status-keys` is vi.
    pub vi: bool,
    /// The `word-separators` option.
    pub separators: &'a str,
    /// The `prompt-history-limit` option.
    pub history_limit: usize,
    pub history: &'a mut History,
    pub host: &'a mut dyn Host,
}

/// A prompt's line: its characters, the cursor (an index into them), and the state keys
/// change (the client's prompt_* fields).
#[derive(Clone, Debug, Default)]
pub struct Editor {
    pub buffer: Vec<Utf8Data>,
    pub index: usize,
    pub flags: u32,
    pub kind: Kind,
    pub mode: Mode,
    /// What C-w cut, which C-y puts back before the paste buffer (prompt_saved).
    pub saved: Option<Vec<Utf8Data>>,
    /// An incremental prompt's starting text, which C-r and C-s on an empty line bring back.
    pub last: Option<String>,
    /// Where each kind's history stands (prompt_hindex).
    pub hindex: [usize; KINDS],
}

fn is_space(ud: Option<&Utf8Data>) -> bool {
    ud.is_some_and(|ud| ud.size == 1 && ud.width == 1 && ud.data[0] == b' ')
}

fn in_list(separators: &str, ud: Option<&Utf8Data>) -> bool {
    ud.is_some_and(|ud| {
        ud.size == 1 && ud.width == 1 && separators.as_bytes().contains(&ud.data[0])
    })
}

impl Editor {
    /// A line holding `text`, the cursor at its end; an incremental prompt starts empty and
    /// keeps `text` for C-r and C-s (status_prompt_set).
    pub fn new(text: &str, flags: u32, kind: Kind) -> Editor {
        let mut e = Editor {
            flags,
            kind,
            ..Default::default()
        };
        if flags & INCREMENTAL != 0 {
            e.last = Some(text.to_string());
        } else {
            e.buffer = utf8::fromcstr(text);
        }
        e.index = e.buffer.len();
        e
    }

    /// The line as text (utf8_tocstr).
    pub fn text(&self) -> String {
        utf8::tocstr(&self.buffer)
    }

    /// Replaces the line, the cursor at its end, history back at the start
    /// (status_prompt_update).
    pub fn set_text(&mut self, text: &str) {
        self.buffer = utf8::fromcstr(text);
        self.index = self.buffer.len();
        self.hindex = [0; KINDS];
    }

    fn at(&self, i: usize) -> Option<&Utf8Data> {
        self.buffer.get(i)
    }

    fn space(&self, i: usize) -> bool {
        is_space(self.at(i))
    }

    fn sep(&self, separators: &str, i: usize) -> bool {
        in_list(separators, self.at(i))
    }

    /// The cursor's column and the line's width, in columns (for drawing).
    pub fn cursor_width(&self) -> (u32, u32) {
        (
            utf8::strwidth(&self.buffer, Some(self.index)),
            utf8::strwidth(&self.buffer, None),
        )
    }

    /// Forward to the start of the next word (status_prompt_forward_word): vi's w stops on
    /// the next word's first character, emacs's M-f first skips spaces.
    pub fn forward_word(&mut self, vi: bool, separators: &str) {
        let size = self.buffer.len();
        let mut idx = self.index;
        if !vi {
            while idx != size && self.space(idx) {
                idx += 1;
            }
        }
        if idx == size {
            self.index = idx;
            return;
        }
        let word_is_separators = self.sep(separators, idx) && !self.space(idx);
        loop {
            idx += 1;
            if self.space(idx) {
                if vi {
                    while idx != size && self.space(idx) {
                        idx += 1;
                    }
                }
                break;
            }
            if !(idx != size && word_is_separators == self.sep(separators, idx)) {
                break;
            }
        }
        self.index = idx;
    }

    /// Forward to the end of the word (status_prompt_end_word, vi's e and E).
    pub fn end_word(&mut self, separators: &str) {
        let size = self.buffer.len();
        let mut idx = self.index;
        if idx == size {
            return;
        }
        loop {
            idx += 1;
            if idx == size {
                self.index = idx;
                return;
            }
            if !self.space(idx) {
                break;
            }
        }
        let word_is_separators = self.sep(separators, idx);
        loop {
            idx += 1;
            if idx == size {
                break;
            }
            if !(!self.space(idx) && word_is_separators == self.sep(separators, idx)) {
                break;
            }
        }
        self.index = idx - 1;
    }

    /// The start of the word the cursor is in or after (the scan status_prompt_backward_word
    /// and C-w share).
    fn word_start(&self, separators: &str) -> usize {
        let mut idx = self.index;
        while idx != 0 {
            idx -= 1;
            if !self.space(idx) {
                break;
            }
        }
        let word_is_separators = self.sep(separators, idx);
        while idx != 0 {
            idx -= 1;
            if self.space(idx) || word_is_separators != self.sep(separators, idx) {
                idx += 1;
                break;
            }
        }
        idx
    }

    /// Back to the start of the word (status_prompt_backward_word).
    pub fn backward_word(&mut self, separators: &str) {
        self.index = self.word_start(separators);
    }

    /// Cuts back to the start of the word, keeping what it cut for C-y (C-w).
    pub fn cut_word(&mut self, separators: &str) {
        let idx = self.word_start(separators);
        self.saved = Some(self.buffer.drain(idx..self.index).collect());
        self.index = idx;
    }

    /// Puts what C-w cut back, or else the newest paste buffer up to its first control
    /// character or byte that starts no character (status_prompt_paste). False with nothing
    /// to paste.
    pub fn paste(&mut self, host: &dyn Host) -> bool {
        let ud: Vec<Utf8Data> = match &self.saved {
            Some(saved) => saved.clone(),
            None => {
                let Some(data) = host.paste_top() else {
                    return false;
                };
                paste_characters(&data)
            }
        };
        let n = ud.len();
        self.buffer.splice(self.index..self.index, ud);
        self.index += n;
        true
    }

    /// Puts `s` in place of the word the cursor is in or after (status_prompt_replace_complete),
    /// or, with `s` None, what `complete` makes of that word. False if there is no word or
    /// nothing to put.
    pub fn replace_word(&mut self, s: Option<&str>, host: &mut dyn Host) -> bool {
        let size = self.buffer.len();
        let idx = self.index.saturating_sub(1);

        let mut first = idx;
        while first > 0 && !self.space(first) {
            first -= 1;
        }
        while first < size && self.space(first) {
            first += 1;
        }
        let mut last = idx;
        while last < size && !self.space(last) {
            last += 1;
        }
        while last > 0 && self.space(last) {
            last -= 1;
        }
        if last < size {
            last += 1;
        }
        if last < first {
            return false;
        }

        let completed;
        let s = match s {
            Some(s) => s,
            None => {
                // The word, as long as it fits status.c's 64-byte buffer.
                let mut word = Vec::new();
                for ud in &self.buffer[first..last] {
                    if word.len() + ud.size as usize >= 64 {
                        return false;
                    }
                    word.extend_from_slice(ud.bytes());
                }
                let word = String::from_utf8_lossy(&word).into_owned();
                match host.complete(self, &word, first) {
                    Some(c) => {
                        completed = c;
                        &completed
                    }
                    None => return false,
                }
            }
        };

        let new = utf8::fromcstr(s);
        let n = new.len();
        self.buffer.splice(first..last, new);
        self.index = first + n;
        true
    }

    /// The command noun the word at character `offset` follows: the line's first word, when
    /// the word at `offset` is its second and `is_noun` takes the first
    /// (status_prompt_noun_before).
    pub fn noun_before(&self, offset: usize, is_noun: &dyn Fn(&str) -> bool) -> Option<String> {
        let size = self.buffer.len();
        let mut i = 0;
        while i < size && self.space(i) {
            i += 1;
        }
        let start = i;
        while i < size && !self.space(i) {
            i += 1;
        }
        let end = i;
        while i < size && self.space(i) {
            i += 1;
        }
        if end == start || end == i || i != offset {
            return None;
        }
        let word = utf8::tocstr(&self.buffer[start..end]);
        is_noun(&word).then_some(word)
    }

    /// Translates a vi key to the emacs key that does it (status_prompt_translate_key):
    /// Some(key, true) processes the key, Some(key, false) types it, None drops it. Escape
    /// and the keys that leave command mode change the mode.
    fn translate_vi(&mut self, key: u64, redraw: &mut bool) -> Option<(u64, bool)> {
        if self.mode == Mode::Entry {
            return match key {
                k if k == b'a' as u64 | KEYC_CTRL
                    || k == b'c' as u64 | KEYC_CTRL
                    || k == b'e' as u64 | KEYC_CTRL
                    || k == b'g' as u64 | KEYC_CTRL
                    || k == b'h' as u64 | KEYC_CTRL
                    || k == 0x09
                    || k == b'k' as u64 | KEYC_CTRL
                    || k == b'n' as u64 | KEYC_CTRL
                    || k == b'p' as u64 | KEYC_CTRL
                    || k == b't' as u64 | KEYC_CTRL
                    || k == b'u' as u64 | KEYC_CTRL
                    || k == b'v' as u64 | KEYC_CTRL
                    || k == b'w' as u64 | KEYC_CTRL
                    || k == b'y' as u64 | KEYC_CTRL
                    || k == b'\n' as u64
                    || k == b'\r' as u64
                    || k == KEYC_LEFT | KEYC_CTRL
                    || k == KEYC_RIGHT | KEYC_CTRL
                    || k == KEYC_BSPACE
                    || k == KEYC_DC
                    || k == KEYC_DOWN
                    || k == KEYC_END
                    || k == KEYC_HOME
                    || k == KEYC_LEFT
                    || k == KEYC_RIGHT
                    || k == KEYC_UP =>
                {
                    Some((key, true))
                }
                0x1b => {
                    self.mode = Mode::Command;
                    if self.index != 0 {
                        self.index -= 1;
                    }
                    *redraw = true;
                    None
                }
                _ => Some((key, false)),
            };
        }

        let ch = |c: u8| c as u64;
        // The keys that leave command mode, first.
        match key {
            KEYC_BSPACE => return Some((KEYC_LEFT, true)),
            k if k == ch(b'A')
                || k == ch(b'I')
                || k == ch(b'C')
                || k == ch(b's')
                || k == ch(b'a') =>
            {
                self.mode = Mode::Entry;
                *redraw = true;
            }
            k if k == ch(b'S') => {
                self.mode = Mode::Entry;
                *redraw = true;
                return Some((ch(b'u') | KEYC_CTRL, true));
            }
            k if k == ch(b'i') => {
                self.mode = Mode::Entry;
                *redraw = true;
                return None;
            }
            0x1b => return None,
            _ => {}
        }

        let to = match key {
            k if k == ch(b'A') || k == ch(b'$') => KEYC_END,
            k if k == ch(b'I') || k == ch(b'0') || k == ch(b'^') => KEYC_HOME,
            k if k == ch(b'C') || k == ch(b'D') => ch(b'k') | KEYC_CTRL,
            k if k == ch(b'X') => KEYC_BSPACE,
            k if k == ch(b'b') => ch(b'b') | KEYC_META,
            k if k == ch(b'B') => ch(b'B') | KEYC_VI,
            k if k == ch(b'd') => ch(b'u') | KEYC_CTRL,
            k if k == ch(b'e') => ch(b'e') | KEYC_VI,
            k if k == ch(b'E') => ch(b'E') | KEYC_VI,
            k if k == ch(b'w') => ch(b'w') | KEYC_VI,
            k if k == ch(b'W') => ch(b'W') | KEYC_VI,
            k if k == ch(b'p') => ch(b'y') | KEYC_CTRL,
            k if k == ch(b'q') => ch(b'c') | KEYC_CTRL,
            k if k == ch(b's') || k == KEYC_DC || k == ch(b'x') => KEYC_DC,
            k if k == KEYC_DOWN || k == ch(b'j') => KEYC_DOWN,
            k if k == KEYC_LEFT || k == ch(b'h') => KEYC_LEFT,
            k if k == ch(b'a') || k == KEYC_RIGHT || k == ch(b'l') => KEYC_RIGHT,
            k if k == KEYC_UP || k == ch(b'k') => KEYC_UP,
            k if k == ch(b'h') | KEYC_CTRL
                || k == ch(b'c') | KEYC_CTRL
                || k == ch(b'\n')
                || k == ch(b'\r') =>
            {
                key
            }
            _ => return None,
        };
        Some((to, true))
    }

    /// The character a typed key is (append_key's conversion): a C0 control two columns, as
    /// it draws as `^X`; None for a key that types nothing.
    fn typed(key: u64) -> Option<Utf8Data> {
        if key <= 0x7f {
            let mut ud = Utf8Data::one(key as u8);
            if key <= 0x1f || key == 0x7f {
                ud.width = 2;
            }
            Some(ud)
        } else if KeyCode(key).is_unicode() {
            Some(utf8::to_data((key & KEYC_MASK_KEY) as utf8::Utf8Char))
        } else {
            None
        }
    }

    /// A key typed at the prompt (status_prompt_key).
    pub fn key(&mut self, key: u64, env: &mut Env) -> Outcome {
        let mut out = Outcome::default();

        if self.flags & KEY != 0 {
            let name = env.host.key_name(key);
            out.steps.push(Step::Answer {
                text: Some(name),
                done: true,
                close: Close::Always,
            });
            return out;
        }

        if self.flags & NUMERIC != 0 {
            if (b'0' as u64..=b'9' as u64).contains(&key) {
                return self.append(key, b'=', out);
            }
            out.steps.push(Step::Answer {
                text: Some(self.text()),
                done: true,
                close: Close::Always,
            });
            out.pass_on = true;
            return out;
        }

        let mut key = key & !KEYC_MASK_FLAGS;

        if self.flags & (SINGLE | QUOTENEXT) != 0 {
            if key & KEYC_MASK_KEY == KEYC_BSPACE {
                key = 0x7f;
            } else if key & KEYC_MASK_KEY > 0x7f {
                if !KeyCode(key).is_unicode() {
                    return out;
                }
                key &= KEYC_MASK_KEY;
            } else {
                key &= if key & KEYC_CTRL != 0 {
                    0x1f
                } else {
                    KEYC_MASK_KEY
                };
            }
            self.flags &= !QUOTENEXT;
            return self.append(key, b'=', out);
        }

        if env.vi {
            match self.translate_vi(key, &mut out.redraw) {
                Some((k, true)) => key = k,
                Some((k, false)) => return self.append(k, b'=', out),
                None => return out,
            }
        }

        let size = self.buffer.len();
        let ctrl = |c: u8| c as u64 | KEYC_CTRL;
        let meta = |c: u8| c as u64 | KEYC_META;
        let vi = |c: u8| c as u64 | KEYC_VI;
        let mut prefix = b'=';

        // Each arm either breaks (the line redraws) or reaches `changed`.
        let changed = match key {
            k if k == KEYC_LEFT || k == ctrl(b'b') => {
                if self.index > 0 {
                    self.index -= 1;
                }
                false
            }
            k if k == KEYC_RIGHT || k == ctrl(b'f') => {
                if self.index < size {
                    self.index += 1;
                }
                false
            }
            k if k == KEYC_HOME || k == ctrl(b'a') => {
                self.index = 0;
                false
            }
            k if k == KEYC_END || k == ctrl(b'e') => {
                self.index = size;
                false
            }
            0x09 => self.replace_word(None, env.host),
            k if k == KEYC_BSPACE || k == ctrl(b'h') => {
                if self.flags & BSPACE_EXIT != 0 && size == 0 {
                    out.steps.push(Step::Answer {
                        text: None,
                        done: true,
                        close: Close::UnlessKept,
                    });
                    false
                } else if self.index != 0 {
                    self.buffer.remove(self.index - 1);
                    self.index -= 1;
                    true
                } else {
                    false
                }
            }
            k if k == KEYC_DC || k == ctrl(b'd') => {
                if self.index != size {
                    self.buffer.remove(self.index);
                    true
                } else {
                    false
                }
            }
            k if k == ctrl(b'u') => {
                self.buffer.clear();
                self.index = 0;
                true
            }
            k if k == ctrl(b'k') => {
                if self.index < size {
                    self.buffer.truncate(self.index);
                    true
                } else {
                    false
                }
            }
            k if k == ctrl(b'w') => {
                self.cut_word(env.separators);
                true
            }
            k if k == KEYC_RIGHT | KEYC_CTRL || k == meta(b'f') => {
                self.forward_word(false, env.separators);
                true
            }
            k if k == vi(b'E') => {
                self.end_word("");
                true
            }
            k if k == vi(b'e') => {
                self.end_word(env.separators);
                true
            }
            k if k == vi(b'W') => {
                self.forward_word(true, "");
                true
            }
            k if k == vi(b'w') => {
                self.forward_word(true, env.separators);
                true
            }
            k if k == vi(b'B') => {
                self.backward_word("");
                true
            }
            k if k == KEYC_LEFT | KEYC_CTRL || k == meta(b'b') => {
                self.backward_word(env.separators);
                true
            }
            k if k == KEYC_UP || k == ctrl(b'p') => {
                match env.history.up(&mut self.hindex, self.kind) {
                    Some(line) => {
                        let line = line.to_string();
                        self.buffer = utf8::fromcstr(&line);
                        self.index = self.buffer.len();
                        true
                    }
                    None => false,
                }
            }
            k if k == KEYC_DOWN || k == ctrl(b'n') => {
                let line = env.history.down(&mut self.hindex, self.kind).to_string();
                self.buffer = utf8::fromcstr(&line);
                self.index = self.buffer.len();
                true
            }
            k if k == ctrl(b'y') => self.paste(env.host),
            k if k == ctrl(b't') => {
                let mut idx = self.index;
                if idx < size {
                    idx += 1;
                }
                if idx >= 2 {
                    self.buffer.swap(idx - 2, idx - 1);
                    self.index = idx;
                    true
                } else {
                    false
                }
            }
            k if k == b'\r' as u64 || k == b'\n' as u64 => {
                let s = self.text();
                if !s.is_empty() {
                    env.history.add(&s, self.kind, env.history_limit);
                }
                out.steps.push(Step::Answer {
                    text: Some(s),
                    done: true,
                    close: Close::UnlessKept,
                });
                false
            }
            k if k == 0x1b || k == ctrl(b'c') || k == ctrl(b'g') => {
                out.steps.push(Step::Answer {
                    text: None,
                    done: true,
                    close: Close::UnlessKept,
                });
                false
            }
            k if k == ctrl(b'r') || k == ctrl(b's') => {
                if self.flags & INCREMENTAL == 0 {
                    false
                } else {
                    if self.buffer.is_empty() {
                        prefix = b'=';
                        self.buffer = utf8::fromcstr(self.last.as_deref().unwrap_or(""));
                        self.index = self.buffer.len();
                    } else {
                        prefix = if k == ctrl(b'r') { b'-' } else { b'+' };
                    }
                    true
                }
            }
            k if k == ctrl(b'v') => {
                self.flags |= QUOTENEXT;
                false
            }
            _ => return self.append(key, b'=', out),
        };

        out.redraw = true;
        if changed {
            self.changed(prefix, &mut out);
        }
        out
    }

    /// Types `key` at the cursor (append_key), then `changed`.
    fn append(&mut self, key: u64, prefix: u8, mut out: Outcome) -> Outcome {
        let Some(ud) = Editor::typed(key) else {
            return out;
        };
        self.buffer.insert(self.index, ud);
        self.index += 1;

        if self.flags & SINGLE != 0 {
            if self.buffer.len() != 1 {
                out.steps.push(Step::Clear);
            } else {
                out.steps.push(Step::Answer {
                    text: Some(self.text()),
                    done: true,
                    close: Close::UnlessKept,
                });
            }
        }
        out.redraw = true;
        self.changed(prefix, &mut out);
        out
    }

    /// The line changed: an incremental prompt answers with it, prefixed (`changed:`).
    fn changed(&self, prefix: u8, out: &mut Outcome) {
        if self.flags & INCREMENTAL == 0 || out.steps.contains(&Step::Clear) {
            return;
        }
        let text = format!("{}{}", prefix as char, self.text());
        out.steps.push(Step::Answer {
            text: Some(text),
            done: false,
            close: Close::Never,
        });
    }
}

/// A paste buffer's characters, up to the first control character, DEL or byte that starts
/// no character (status_prompt_paste's loop).
fn paste_characters(data: &[u8]) -> Vec<Utf8Data> {
    let mut out = Vec::new();
    let mut i = 0;
    while i != data.len() {
        let mut ud = Utf8Data::default();
        let mut more = ud.open(data[i]);
        if more == Utf8State::More {
            loop {
                i += 1;
                if i == data.len() || more != Utf8State::More {
                    break;
                }
                more = ud.append(data[i]);
            }
            if more == Utf8State::Done {
                out.push(ud);
                continue;
            }
            i -= ud.have as usize;
        }
        if data[i] <= 31 || data[i] >= 127 {
            break;
        }
        out.push(Utf8Data::one(data[i]));
        i += 1;
    }
    out
}

#[cfg(test)]
mod tests {
    use super::*;

    struct T {
        history: History,
        paste: Option<Vec<u8>>,
        vi: bool,
        completions: Vec<(String, usize)>,
        complete_with: Option<String>,
    }

    impl T {
        fn new() -> T {
            T {
                history: History::default(),
                paste: None,
                vi: false,
                completions: vec![],
                complete_with: None,
            }
        }
        fn key(&mut self, e: &mut Editor, key: u64) -> Outcome {
            let mut host = TestHost {
                paste: self.paste.clone(),
                with: self.complete_with.clone(),
                completions: &mut self.completions,
            };
            let mut env = Env {
                vi: self.vi,
                separators: "!\"#$%&'()*+,-./:;<=>?@[\\]^`{|}~",
                history_limit: 100,
                history: &mut self.history,
                host: &mut host,
            };
            e.key(key, &mut env)
        }
        fn type_str(&mut self, e: &mut Editor, s: &str) {
            for b in s.bytes() {
                self.key(e, b as u64);
            }
        }
    }

    struct TestHost<'a> {
        paste: Option<Vec<u8>>,
        with: Option<String>,
        completions: &'a mut Vec<(String, usize)>,
    }

    impl Host for TestHost<'_> {
        fn paste_top(&self) -> Option<Vec<u8>> {
            self.paste.clone()
        }
        fn key_name(&self, key: u64) -> String {
            format!("key{key}")
        }
        fn complete(&mut self, _: &Editor, word: &str, offset: usize) -> Option<String> {
            self.completions.push((word.to_string(), offset));
            self.with.clone()
        }
    }

    fn ctrl(c: u8) -> u64 {
        c as u64 | KEYC_CTRL
    }

    #[test]
    fn typing_and_moving() {
        let mut t = T::new();
        let mut e = Editor::new("", 0, Kind::Command);
        t.type_str(&mut e, "hello");
        assert_eq!((e.text().as_str(), e.index), ("hello", 5));
        t.key(&mut e, KEYC_LEFT);
        t.key(&mut e, KEYC_LEFT);
        t.key(&mut e, b'X' as u64);
        assert_eq!((e.text().as_str(), e.index), ("helXlo", 4));
        t.key(&mut e, KEYC_BSPACE);
        assert_eq!(e.text(), "hello");
        t.key(&mut e, ctrl(b'a'));
        t.key(&mut e, KEYC_DC);
        assert_eq!((e.text().as_str(), e.index), ("ello", 0));
        t.key(&mut e, ctrl(b'e'));
        t.key(&mut e, ctrl(b't'));
        assert_eq!(e.text(), "elol");
        t.key(&mut e, KEYC_HOME);
        t.key(&mut e, KEYC_RIGHT);
        t.key(&mut e, ctrl(b'k'));
        assert_eq!(e.text(), "e");
        t.key(&mut e, ctrl(b'u'));
        assert_eq!((e.text().as_str(), e.index), ("", 0));
    }

    #[test]
    fn a_control_character_typed_is_two_columns() {
        let mut t = T::new();
        let mut e = Editor::new("", 0, Kind::Command);
        t.key(&mut e, ctrl(b'v'));
        assert!(e.flags & QUOTENEXT != 0);
        t.key(&mut e, ctrl(b'x'));
        assert_eq!(e.buffer.len(), 1);
        assert_eq!((e.buffer[0].data[0], e.buffer[0].width), (0x18, 2));
        assert!(e.flags & QUOTENEXT == 0);
    }

    #[test]
    fn enter_answers_and_keeps_history() {
        let mut t = T::new();
        let mut e = Editor::new("tab new", 0, Kind::Command);
        let out = t.key(&mut e, b'\r' as u64);
        assert_eq!(
            out.steps,
            vec![Step::Answer {
                text: Some("tab new".into()),
                done: true,
                close: Close::UnlessKept
            }]
        );
        assert_eq!(t.history.lists[0], vec!["tab new".to_string()]);
        // Escape cancels.
        let out = t.key(&mut e, 0x1b);
        assert_eq!(
            out.steps,
            vec![Step::Answer {
                text: None,
                done: true,
                close: Close::UnlessKept
            }]
        );
        // Up brings the history back, down the empty line.
        let mut e = Editor::new("", 0, Kind::Command);
        t.key(&mut e, KEYC_UP);
        assert_eq!(e.text(), "tab new");
        t.key(&mut e, KEYC_UP);
        assert_eq!(e.text(), "tab new");
        t.key(&mut e, KEYC_DOWN);
        assert_eq!(e.text(), "");
        // Another kind has a history of its own.
        let mut e = Editor::new("", 0, Kind::Search);
        t.key(&mut e, KEYC_UP);
        assert_eq!(e.text(), "");
    }

    #[test]
    fn history_limit_and_repeats() {
        let mut h = History::default();
        h.add("a", Kind::Command, 2);
        h.add("a", Kind::Command, 2);
        h.add("b", Kind::Command, 2);
        h.add("c", Kind::Command, 2);
        assert_eq!(h.lists[0], vec!["b", "c"]);
        h.add("c", Kind::Command, 2);
        assert_eq!(h.lists[0], vec!["b", "c"]);
        h.add("d", Kind::Command, 1);
        assert_eq!(h.lists[0], vec!["d"]);
        h.add("e", Kind::Command, 0);
        assert!(h.lists[0].is_empty());
    }

    #[test]
    fn history_file_round_trips() {
        let mut h = History::default();
        h.load_text(
            b"command:tab new\nsearch:foo\nold line\nbogus:x\nwindow-target:2",
            10,
        );
        assert_eq!(h.lists[0], vec!["tab new", "old line", "bogus:x"]);
        assert_eq!(h.lists[1], vec!["foo"]);
        assert_eq!(h.lists[3], vec!["2"]);
        assert_eq!(
            h.file_text(),
            "command:tab new\ncommand:old line\ncommand:bogus:x\nsearch:foo\nwindow-target:2\n"
        );
        assert_eq!(history_path("", Some("/h")), None);
        assert_eq!(history_path("/x/y", None).as_deref(), Some("/x/y"));
        assert_eq!(
            history_path("~/.h", Some("/home/n")).as_deref(),
            Some("/home/n/.h")
        );
        assert_eq!(history_path("rel", Some("/h")), None);
    }

    #[test]
    fn words() {
        let sep = "-";
        let mut e = Editor::new("ab-cd  ef", 0, Kind::Command);
        e.index = 0;
        e.forward_word(false, sep);
        assert_eq!(e.index, 2);
        e.forward_word(false, sep);
        assert_eq!(e.index, 3);
        e.forward_word(false, sep);
        assert_eq!(e.index, 5);
        e.forward_word(false, sep);
        assert_eq!(e.index, 9);
        e.index = 0;
        e.forward_word(true, sep);
        assert_eq!(e.index, 2);
        e.index = 3;
        e.forward_word(true, sep);
        assert_eq!(e.index, 7);
        e.index = 0;
        e.end_word(sep);
        assert_eq!(e.index, 1);
        e.end_word(sep);
        assert_eq!(e.index, 2);
        e.end_word("");
        assert_eq!(e.index, 4);
        e.index = 9;
        e.backward_word(sep);
        assert_eq!(e.index, 7);
        e.backward_word(sep);
        assert_eq!(e.index, 3);
        e.backward_word("");
        assert_eq!(e.index, 0);
    }

    #[test]
    fn cut_word_and_paste_it_back() {
        let mut t = T::new();
        let mut e = Editor::new("pane split  ", 0, Kind::Command);
        t.key(&mut e, ctrl(b'w'));
        assert_eq!((e.text().as_str(), e.index), ("pane ", 5));
        t.key(&mut e, ctrl(b'a'));
        t.key(&mut e, ctrl(b'y'));
        assert_eq!(e.text(), "split  pane ");
        // With nothing cut, the paste buffer goes in up to a control character.
        let mut e = Editor::new("", 0, Kind::Command);
        t.paste = Some("é x\ny".as_bytes().to_vec());
        t.key(&mut e, ctrl(b'y'));
        assert_eq!(e.text(), "é x");
        assert_eq!(e.index, 3);
        // No paste buffer: nothing.
        t.paste = None;
        let mut e = Editor::new("q", 0, Kind::Command);
        t.key(&mut e, ctrl(b'y'));
        assert_eq!(e.text(), "q");
    }

    #[test]
    fn completion_replaces_the_word() {
        let mut t = T::new();
        t.complete_with = Some("split ".into());
        let mut e = Editor::new("pane sp", 0, Kind::Command);
        t.key(&mut e, 0x09);
        assert_eq!(t.completions, vec![("sp".to_string(), 5)]);
        assert_eq!((e.text().as_str(), e.index), ("pane split ", 11));
        // None leaves it.
        t.complete_with = None;
        let mut e = Editor::new("pa", 0, Kind::Command);
        t.key(&mut e, 0x09);
        assert_eq!(e.text(), "pa");
        // A menu's pick replaces the word directly.
        let mut e = Editor::new("-tmy", 0, Kind::Command);
        let mut none = Vec::new();
        let mut host = TestHost {
            paste: None,
            with: None,
            completions: &mut none,
        };
        assert!(e.replace_word(Some("-tmysession:"), &mut host));
        assert_eq!(e.text(), "-tmysession:");
    }

    #[test]
    fn noun_before() {
        let e = Editor::new("pane sp", 0, Kind::Command);
        let is_noun = |w: &str| w == "pane";
        assert_eq!(e.noun_before(5, &is_noun).as_deref(), Some("pane"));
        assert_eq!(e.noun_before(4, &is_noun), None);
        let e = Editor::new("tab sp", 0, Kind::Command);
        assert_eq!(e.noun_before(4, &is_noun), None);
    }

    #[test]
    fn single_key_prompts() {
        let mut t = T::new();
        let mut e = Editor::new("", SINGLE, Kind::Command);
        let out = t.key(&mut e, b'y' as u64);
        assert_eq!(
            out.steps,
            vec![Step::Answer {
                text: Some("y".into()),
                done: true,
                close: Close::UnlessKept
            }]
        );
        // Enter is a carriage return, a control key its control character.
        let mut e = Editor::new("", SINGLE, Kind::Command);
        let out = t.key(&mut e, b'\r' as u64);
        assert_eq!(
            out.steps[0],
            Step::Answer {
                text: Some("\r".into()),
                done: true,
                close: Close::UnlessKept
            }
        );
        let mut e = Editor::new("", SINGLE, Kind::Command);
        t.key(&mut e, ctrl(b'c'));
        assert_eq!(e.buffer[0].data[0], 3);
        // A key that types nothing does nothing.
        let mut e = Editor::new("", SINGLE, Kind::Command);
        let out = t.key(&mut e, KEYC_UP);
        assert!(out.steps.is_empty() && e.buffer.is_empty());
    }

    #[test]
    fn numeric_and_key_prompts() {
        let mut t = T::new();
        let mut e = Editor::new("3", NUMERIC, Kind::Command);
        t.key(&mut e, b'4' as u64);
        assert_eq!(e.text(), "34");
        let out = t.key(&mut e, b'j' as u64);
        assert!(out.pass_on);
        assert_eq!(
            out.steps,
            vec![Step::Answer {
                text: Some("34".into()),
                done: true,
                close: Close::Always
            }]
        );
        let mut e = Editor::new("", KEY, Kind::Command);
        let out = t.key(&mut e, 7);
        assert_eq!(
            out.steps,
            vec![Step::Answer {
                text: Some("key7".into()),
                done: true,
                close: Close::Always
            }]
        );
    }

    #[test]
    fn incremental_prompts_answer_each_change() {
        let mut t = T::new();
        let mut e = Editor::new("last", INCREMENTAL, Kind::Search);
        assert_eq!(e.text(), "");
        let out = t.key(&mut e, b'a' as u64);
        assert_eq!(
            out.steps,
            vec![Step::Answer {
                text: Some("=a".into()),
                done: false,
                close: Close::Never
            }]
        );
        let out = t.key(&mut e, ctrl(b'r'));
        assert_eq!(
            out.steps,
            vec![Step::Answer {
                text: Some("-a".into()),
                done: false,
                close: Close::Never
            }]
        );
        let out = t.key(&mut e, ctrl(b's'));
        assert_eq!(
            out.steps[0],
            Step::Answer {
                text: Some("+a".into()),
                done: false,
                close: Close::Never
            }
        );
        // On an empty line C-r brings back the starting text.
        t.key(&mut e, ctrl(b'u'));
        let out = t.key(&mut e, ctrl(b'r'));
        assert_eq!(
            out.steps,
            vec![Step::Answer {
                text: Some("=last".into()),
                done: false,
                close: Close::Never
            }]
        );
    }

    #[test]
    fn backspace_exit() {
        let mut t = T::new();
        let mut e = Editor::new("", BSPACE_EXIT, Kind::Command);
        let out = t.key(&mut e, KEYC_BSPACE);
        assert_eq!(
            out.steps,
            vec![Step::Answer {
                text: None,
                done: true,
                close: Close::UnlessKept
            }]
        );
    }

    #[test]
    fn vi_keys() {
        let mut t = T::new();
        t.vi = true;
        let mut e = Editor::new("", 0, Kind::Command);
        t.type_str(&mut e, "one two");
        t.key(&mut e, 0x1b);
        assert_eq!((e.mode, e.index), (Mode::Command, 6));
        t.key(&mut e, b'0' as u64);
        assert_eq!(e.index, 0);
        t.key(&mut e, b'w' as u64);
        assert_eq!(e.index, 4);
        t.key(&mut e, b'x' as u64);
        assert_eq!(e.text(), "one wo");
        t.key(&mut e, b'$' as u64);
        assert_eq!(e.index, 6);
        t.key(&mut e, b'b' as u64);
        assert_eq!(e.index, 4);
        t.key(&mut e, b'D' as u64);
        assert_eq!(e.text(), "one ");
        // An unbound key in command mode is dropped.
        t.key(&mut e, b'z' as u64);
        assert_eq!(e.text(), "one ");
        t.key(&mut e, b'i' as u64);
        assert_eq!(e.mode, Mode::Entry);
        t.key(&mut e, b'z' as u64);
        assert_eq!(e.text(), "one z");
        t.key(&mut e, 0x1b);
        t.key(&mut e, b'S' as u64);
        assert_eq!((e.mode, e.text().as_str()), (Mode::Entry, ""));
    }

    #[test]
    fn paste_stops_at_bad_bytes() {
        assert_eq!(utf8::tocstr(&paste_characters(b"ab\x01c")), "ab");
        assert_eq!(utf8::tocstr(&paste_characters(b"ab\xffc")), "ab");
        assert_eq!(utf8::tocstr(&paste_characters(b"a\xc3")), "a");
        assert_eq!(utf8::tocstr(&paste_characters("añb".as_bytes())), "añb");
    }
}
