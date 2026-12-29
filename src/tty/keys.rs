//! Keys and replies from the client's terminal (tty-keys.c): the key tree built from the
//! built-in tables, terminfo and `user-keys`; mouse, extended (CSI u) and UTF-8 keys; and the
//! terminal's replies (device attributes, XTVERSION, colours, palette, clipboard, size, the
//! in-band dialect), which are read and never typed into a pane, whole, in pieces, late or
//! with their start lost (TMUX-258).

use super::{flags as tf, seams, Tty};
use crate::draw::{DialectReply, TermCode};
use crate::ids::ClientId;
use crate::keys::Mouse;
use crate::screen::utf8::{self, Utf8Data, Utf8State};
use crate::server::client::{flags as cf, KeyEvent};
use crate::Core;
use ordos_platform::keys::*;

/// How long the rest of a reply that came in pieces is waited for, in ms.
pub const REPLY_WAIT: u32 = 1000;
/// How long a lone Escape shortly after a query waits for a reply's rest: on the laptop a
/// reply's ESC came alone and the rest 24 to 33 ms later. Short, so the Escape key stays quick.
pub const ESCAPE_WAIT: u32 = 100;

const MOUSE_PARAM_BTN_OFF: u32 = 0x20;
const MOUSE_PARAM_POS_OFF: u32 = 0x21;
const MOUSE_MASK_BUTTONS: u32 = 195;
const MOUSE_WHEEL_UP: u32 = 64;
const MOUSE_WHEEL_DOWN: u32 = 65;

fn mouse_wheel(b: u32) -> bool {
    let b = b & MOUSE_MASK_BUTTONS;
    b == MOUSE_WHEEL_UP || b == MOUSE_WHEEL_DOWN
}

fn log_debug(text: &str) {
    ordos_platform::debug(text);
}

fn shown(buf: &[u8]) -> String {
    String::from_utf8_lossy(buf).into_owned()
}

// The key tree (struct tty_key): a ternary search tree, one node a byte, kept by index.

#[derive(Clone, Debug)]
struct Node {
    ch: u8,
    key: u64,
    left: Option<usize>,
    right: Option<usize>,
    next: Option<usize>,
}

/// The tree a terminal's keys are looked up in (tty->key_tree).
#[derive(Clone, Debug, Default)]
pub struct KeyTree {
    nodes: Vec<Node>,
    root: Option<usize>,
}

#[derive(Clone, Copy)]
enum Link {
    Root,
    Left(usize),
    Right(usize),
    Next(usize),
}

impl KeyTree {
    fn get(&self, link: Link) -> Option<usize> {
        match link {
            Link::Root => self.root,
            Link::Left(i) => self.nodes[i].left,
            Link::Right(i) => self.nodes[i].right,
            Link::Next(i) => self.nodes[i].next,
        }
    }

    fn set(&mut self, link: Link, to: usize) {
        match link {
            Link::Root => self.root = Some(to),
            Link::Left(i) => self.nodes[i].left = Some(to),
            Link::Right(i) => self.nodes[i].right = Some(to),
            Link::Next(i) => self.nodes[i].next = Some(to),
        }
    }

    /// Adds the nodes for `s` (tty_keys_add1).
    fn add1(&mut self, s: &[u8], key: u64) {
        let mut link = Link::Root;
        let mut i = 0;
        loop {
            let idx = match self.get(link) {
                Some(idx) => idx,
                None => {
                    self.nodes.push(Node {
                        ch: s[i],
                        key: KEYC_UNKNOWN,
                        left: None,
                        right: None,
                        next: None,
                    });
                    let idx = self.nodes.len() - 1;
                    self.set(link, idx);
                    idx
                }
            };
            let ch = self.nodes[idx].ch;
            if s[i] == ch {
                i += 1;
                if i == s.len() {
                    self.nodes[idx].key = key;
                    return;
                }
                link = Link::Next(idx);
            } else if s[i] < ch {
                link = Link::Left(idx);
            } else {
                link = Link::Right(idx);
            }
        }
    }

    /// The node `buf` reaches and how many of its bytes that took (tty_keys_find): the node at
    /// its end, or one before it that ends a key and has nothing after.
    fn find(&self, buf: &[u8]) -> (Option<usize>, usize) {
        let mut size = 0;
        let mut cur = self.root;
        let mut b = buf;
        loop {
            if b.is_empty() {
                return (None, size);
            }
            let Some(idx) = cur else {
                return (None, size);
            };
            let n = &self.nodes[idx];
            if n.ch == b[0] {
                b = &b[1..];
                size += 1;
                if b.is_empty() || (n.next.is_none() && n.key != KEYC_UNKNOWN) {
                    return (Some(idx), size);
                }
                cur = n.next;
            } else if b[0] < n.ch {
                cur = n.left;
            } else {
                cur = n.right;
            }
        }
    }

    /// Adds a key, or replaces the one `s` reaches (tty_keys_add).
    pub fn add(&mut self, s: &[u8], key: u64) {
        if s.is_empty() {
            return;
        }
        let name = crate::keys::key_name(KeyCode(key));
        match self.find(s) {
            (None, _) => {
                log_debug(&format!("new key {}: {:#x} ({})", shown(s), key, name));
                self.add1(s, key);
            }
            (Some(idx), _) => {
                log_debug(&format!(
                    "replacing key {}: {:#x} ({})",
                    shown(s),
                    key,
                    name
                ));
                self.nodes[idx].key = key;
            }
        }
    }
}

// The built-in tables.

/// Default raw keys (tty_default_raw_keys).
static RAW_KEYS: &[(&[u8], u64)] = &[
    // Application escape.
    (b"\x1bO[", 0x1b),
    // Numeric keypad: the vt100 sequences, the terminal always in keypad_xmit mode;
    // input-keys.c translates numbers and application mode.
    (b"\x1bOo", KEYC_KP_SLASH | KEYC_KEYPAD),
    (b"\x1bOj", KEYC_KP_STAR | KEYC_KEYPAD),
    (b"\x1bOm", KEYC_KP_MINUS | KEYC_KEYPAD),
    (b"\x1bOw", KEYC_KP_SEVEN | KEYC_KEYPAD),
    (b"\x1bOx", KEYC_KP_EIGHT | KEYC_KEYPAD),
    (b"\x1bOy", KEYC_KP_NINE | KEYC_KEYPAD),
    (b"\x1bOk", KEYC_KP_PLUS | KEYC_KEYPAD),
    (b"\x1bOt", KEYC_KP_FOUR | KEYC_KEYPAD),
    (b"\x1bOu", KEYC_KP_FIVE | KEYC_KEYPAD),
    (b"\x1bOv", KEYC_KP_SIX | KEYC_KEYPAD),
    (b"\x1bOq", KEYC_KP_ONE | KEYC_KEYPAD),
    (b"\x1bOr", KEYC_KP_TWO | KEYC_KEYPAD),
    (b"\x1bOs", KEYC_KP_THREE | KEYC_KEYPAD),
    (b"\x1bOM", KEYC_KP_ENTER | KEYC_KEYPAD),
    (b"\x1bOp", KEYC_KP_ZERO | KEYC_KEYPAD),
    (b"\x1bOn", KEYC_KP_PERIOD | KEYC_KEYPAD),
    // Arrow keys.
    (b"\x1bOA", KEYC_UP | KEYC_CURSOR),
    (b"\x1bOB", KEYC_DOWN | KEYC_CURSOR),
    (b"\x1bOC", KEYC_RIGHT | KEYC_CURSOR),
    (b"\x1bOD", KEYC_LEFT | KEYC_CURSOR),
    (b"\x1b[A", KEYC_UP | KEYC_CURSOR),
    (b"\x1b[B", KEYC_DOWN | KEYC_CURSOR),
    (b"\x1b[C", KEYC_RIGHT | KEYC_CURSOR),
    (b"\x1b[D", KEYC_LEFT | KEYC_CURSOR),
    // Meta arrow keys, without IMPLIED_META so Escape+Up stays Escape+Up, not M-Up.
    (b"\x1b\x1bOA", KEYC_UP | KEYC_CURSOR | KEYC_META),
    (b"\x1b\x1bOB", KEYC_DOWN | KEYC_CURSOR | KEYC_META),
    (b"\x1b\x1bOC", KEYC_RIGHT | KEYC_CURSOR | KEYC_META),
    (b"\x1b\x1bOD", KEYC_LEFT | KEYC_CURSOR | KEYC_META),
    (b"\x1b\x1b[A", KEYC_UP | KEYC_CURSOR | KEYC_META),
    (b"\x1b\x1b[B", KEYC_DOWN | KEYC_CURSOR | KEYC_META),
    (b"\x1b\x1b[C", KEYC_RIGHT | KEYC_CURSOR | KEYC_META),
    (b"\x1b\x1b[D", KEYC_LEFT | KEYC_CURSOR | KEYC_META),
    // Other xterm keys.
    (b"\x1bOH", KEYC_HOME),
    (b"\x1bOF", KEYC_END),
    (b"\x1b\x1bOH", KEYC_HOME | KEYC_META | KEYC_IMPLIED_META),
    (b"\x1b\x1bOF", KEYC_END | KEYC_META | KEYC_IMPLIED_META),
    (b"\x1b[H", KEYC_HOME),
    (b"\x1b[F", KEYC_END),
    (b"\x1b\x1b[H", KEYC_HOME | KEYC_META | KEYC_IMPLIED_META),
    (b"\x1b\x1b[F", KEYC_END | KEYC_META | KEYC_IMPLIED_META),
    // rxvt arrow keys.
    (b"\x1bOa", KEYC_UP | KEYC_CTRL),
    (b"\x1bOb", KEYC_DOWN | KEYC_CTRL),
    (b"\x1bOc", KEYC_RIGHT | KEYC_CTRL),
    (b"\x1bOd", KEYC_LEFT | KEYC_CTRL),
    (b"\x1b[a", KEYC_UP | KEYC_SHIFT),
    (b"\x1b[b", KEYC_DOWN | KEYC_SHIFT),
    (b"\x1b[c", KEYC_RIGHT | KEYC_SHIFT),
    (b"\x1b[d", KEYC_LEFT | KEYC_SHIFT),
    // rxvt function keys.
    (b"\x1b[11~", KEYC_F1),
    (b"\x1b[12~", KEYC_F2),
    (b"\x1b[13~", KEYC_F3),
    (b"\x1b[14~", KEYC_F4),
    (b"\x1b[15~", KEYC_F5),
    (b"\x1b[17~", KEYC_F6),
    (b"\x1b[18~", KEYC_F7),
    (b"\x1b[19~", KEYC_F8),
    (b"\x1b[20~", KEYC_F9),
    (b"\x1b[21~", KEYC_F10),
    (b"\x1b[23~", KEYC_F1 | KEYC_SHIFT),
    (b"\x1b[24~", KEYC_F2 | KEYC_SHIFT),
    (b"\x1b[25~", KEYC_F3 | KEYC_SHIFT),
    (b"\x1b[26~", KEYC_F4 | KEYC_SHIFT),
    (b"\x1b[28~", KEYC_F5 | KEYC_SHIFT),
    (b"\x1b[29~", KEYC_F6 | KEYC_SHIFT),
    (b"\x1b[31~", KEYC_F7 | KEYC_SHIFT),
    (b"\x1b[32~", KEYC_F8 | KEYC_SHIFT),
    (b"\x1b[33~", KEYC_F9 | KEYC_SHIFT),
    (b"\x1b[34~", KEYC_F10 | KEYC_SHIFT),
    (b"\x1b[23$", KEYC_F11 | KEYC_SHIFT),
    (b"\x1b[24$", KEYC_F12 | KEYC_SHIFT),
    (b"\x1b[11^", KEYC_F1 | KEYC_CTRL),
    (b"\x1b[12^", KEYC_F2 | KEYC_CTRL),
    (b"\x1b[13^", KEYC_F3 | KEYC_CTRL),
    (b"\x1b[14^", KEYC_F4 | KEYC_CTRL),
    (b"\x1b[15^", KEYC_F5 | KEYC_CTRL),
    (b"\x1b[17^", KEYC_F6 | KEYC_CTRL),
    (b"\x1b[18^", KEYC_F7 | KEYC_CTRL),
    (b"\x1b[19^", KEYC_F8 | KEYC_CTRL),
    (b"\x1b[20^", KEYC_F9 | KEYC_CTRL),
    (b"\x1b[21^", KEYC_F10 | KEYC_CTRL),
    (b"\x1b[23^", KEYC_F11 | KEYC_CTRL),
    (b"\x1b[24^", KEYC_F12 | KEYC_CTRL),
    (b"\x1b[11@", KEYC_F1 | KEYC_CTRL | KEYC_SHIFT),
    (b"\x1b[12@", KEYC_F2 | KEYC_CTRL | KEYC_SHIFT),
    (b"\x1b[13@", KEYC_F3 | KEYC_CTRL | KEYC_SHIFT),
    (b"\x1b[14@", KEYC_F4 | KEYC_CTRL | KEYC_SHIFT),
    (b"\x1b[15@", KEYC_F5 | KEYC_CTRL | KEYC_SHIFT),
    (b"\x1b[17@", KEYC_F6 | KEYC_CTRL | KEYC_SHIFT),
    (b"\x1b[18@", KEYC_F7 | KEYC_CTRL | KEYC_SHIFT),
    (b"\x1b[19@", KEYC_F8 | KEYC_CTRL | KEYC_SHIFT),
    (b"\x1b[20@", KEYC_F9 | KEYC_CTRL | KEYC_SHIFT),
    (b"\x1b[21@", KEYC_F10 | KEYC_CTRL | KEYC_SHIFT),
    (b"\x1b[23@", KEYC_F11 | KEYC_CTRL | KEYC_SHIFT),
    (b"\x1b[24@", KEYC_F12 | KEYC_CTRL | KEYC_SHIFT),
    // Focus tracking.
    (b"\x1b[I", KEYC_FOCUS_IN),
    (b"\x1b[O", KEYC_FOCUS_OUT),
    // Paste keys.
    (b"\x1b[200~", KEYC_PASTE_START | KEYC_IMPLIED_META),
    (b"\x1b[201~", KEYC_PASTE_END | KEYC_IMPLIED_META),
    // Extended keys.
    (b"\x1b[1;5Z", 0x09 | KEYC_CTRL | KEYC_SHIFT),
    // Theme reporting.
    (b"\x1b[?997;1n", KEYC_REPORT_DARK_THEME),
    (b"\x1b[?997;2n", KEYC_REPORT_LIGHT_THEME),
];

/// The kitty keyboard protocol's private use keys (57358 to 57454): the keypad as the keys
/// its vt100 sequences are, a few others, and 0 for one tmux has no name for (F13 and up,
/// media, lone modifiers), dropped rather than typed into the pane.
const KITTY_FIRST: u32 = 57358;
const KITTY_LAST: u32 = 57454;

fn kitty_key(number: u32) -> u64 {
    match number {
        57399 => KEYC_KP_ZERO | KEYC_KEYPAD,
        57400 => KEYC_KP_ONE | KEYC_KEYPAD,
        57401 => KEYC_KP_TWO | KEYC_KEYPAD,
        57402 => KEYC_KP_THREE | KEYC_KEYPAD,
        57403 => KEYC_KP_FOUR | KEYC_KEYPAD,
        57404 => KEYC_KP_FIVE | KEYC_KEYPAD,
        57405 => KEYC_KP_SIX | KEYC_KEYPAD,
        57406 => KEYC_KP_SEVEN | KEYC_KEYPAD,
        57407 => KEYC_KP_EIGHT | KEYC_KEYPAD,
        57408 => KEYC_KP_NINE | KEYC_KEYPAD,
        57409 => KEYC_KP_PERIOD | KEYC_KEYPAD,
        57410 => KEYC_KP_SLASH | KEYC_KEYPAD,
        57411 => KEYC_KP_STAR | KEYC_KEYPAD,
        57412 => KEYC_KP_MINUS | KEYC_KEYPAD,
        57413 => KEYC_KP_PLUS | KEYC_KEYPAD,
        57414 => KEYC_KP_ENTER | KEYC_KEYPAD,
        57415 => b'=' as u64,
        57416 => b',' as u64,
        57417 => KEYC_LEFT | KEYC_CURSOR,
        57418 => KEYC_RIGHT | KEYC_CURSOR,
        57419 => KEYC_UP | KEYC_CURSOR,
        57420 => KEYC_DOWN | KEYC_CURSOR,
        57421 => KEYC_PPAGE,
        57422 => KEYC_NPAGE,
        57423 => KEYC_HOME,
        57424 => KEYC_END,
        57425 => KEYC_IC,
        57426 => KEYC_DC,
        _ => 0,
    }
}

/// Default xterm keys, `_` the modifier number (tty_default_xterm_keys).
static XTERM_KEYS: &[(&str, u64)] = &[
    ("\x1b[1;_P", KEYC_F1),
    ("\x1bO1;_P", KEYC_F1),
    ("\x1bO_P", KEYC_F1),
    ("\x1b[1;_Q", KEYC_F2),
    ("\x1bO1;_Q", KEYC_F2),
    ("\x1bO_Q", KEYC_F2),
    ("\x1b[1;_R", KEYC_F3),
    ("\x1bO1;_R", KEYC_F3),
    ("\x1bO_R", KEYC_F3),
    ("\x1b[1;_S", KEYC_F4),
    ("\x1bO1;_S", KEYC_F4),
    ("\x1bO_S", KEYC_F4),
    ("\x1b[15;_~", KEYC_F5),
    ("\x1b[17;_~", KEYC_F6),
    ("\x1b[18;_~", KEYC_F7),
    ("\x1b[19;_~", KEYC_F8),
    ("\x1b[20;_~", KEYC_F9),
    ("\x1b[21;_~", KEYC_F10),
    ("\x1b[23;_~", KEYC_F11),
    ("\x1b[24;_~", KEYC_F12),
    ("\x1b[1;_A", KEYC_UP),
    ("\x1b[1;_B", KEYC_DOWN),
    ("\x1b[1;_C", KEYC_RIGHT),
    ("\x1b[1;_D", KEYC_LEFT),
    ("\x1b[1;_H", KEYC_HOME),
    ("\x1b[1;_F", KEYC_END),
    ("\x1b[5;_~", KEYC_PPAGE),
    ("\x1b[6;_~", KEYC_NPAGE),
    ("\x1b[2;_~", KEYC_IC),
    ("\x1b[3;_~", KEYC_DC),
];

static XTERM_MODIFIERS: [u64; 9] = [
    0,
    0,
    KEYC_SHIFT,
    KEYC_META | KEYC_IMPLIED_META,
    KEYC_SHIFT | KEYC_META | KEYC_IMPLIED_META,
    KEYC_CTRL,
    KEYC_SHIFT | KEYC_CTRL,
    KEYC_META | KEYC_IMPLIED_META | KEYC_CTRL,
    KEYC_SHIFT | KEYC_META | KEYC_IMPLIED_META | KEYC_CTRL,
];

const M: u64 = KEYC_META | KEYC_IMPLIED_META;

/// Default terminfo keys (tty_default_code_keys).
static CODE_KEYS: &[(TermCode, u64)] = &[
    // Function keys.
    (TermCode::Kf1, KEYC_F1),
    (TermCode::Kf2, KEYC_F2),
    (TermCode::Kf3, KEYC_F3),
    (TermCode::Kf4, KEYC_F4),
    (TermCode::Kf5, KEYC_F5),
    (TermCode::Kf6, KEYC_F6),
    (TermCode::Kf7, KEYC_F7),
    (TermCode::Kf8, KEYC_F8),
    (TermCode::Kf9, KEYC_F9),
    (TermCode::Kf10, KEYC_F10),
    (TermCode::Kf11, KEYC_F11),
    (TermCode::Kf12, KEYC_F12),
    (TermCode::Kf13, KEYC_F1 | KEYC_SHIFT),
    (TermCode::Kf14, KEYC_F2 | KEYC_SHIFT),
    (TermCode::Kf15, KEYC_F3 | KEYC_SHIFT),
    (TermCode::Kf16, KEYC_F4 | KEYC_SHIFT),
    (TermCode::Kf17, KEYC_F5 | KEYC_SHIFT),
    (TermCode::Kf18, KEYC_F6 | KEYC_SHIFT),
    (TermCode::Kf19, KEYC_F7 | KEYC_SHIFT),
    (TermCode::Kf20, KEYC_F8 | KEYC_SHIFT),
    (TermCode::Kf21, KEYC_F9 | KEYC_SHIFT),
    (TermCode::Kf22, KEYC_F10 | KEYC_SHIFT),
    (TermCode::Kf23, KEYC_F11 | KEYC_SHIFT),
    (TermCode::Kf24, KEYC_F12 | KEYC_SHIFT),
    (TermCode::Kf25, KEYC_F1 | KEYC_CTRL),
    (TermCode::Kf26, KEYC_F2 | KEYC_CTRL),
    (TermCode::Kf27, KEYC_F3 | KEYC_CTRL),
    (TermCode::Kf28, KEYC_F4 | KEYC_CTRL),
    (TermCode::Kf29, KEYC_F5 | KEYC_CTRL),
    (TermCode::Kf30, KEYC_F6 | KEYC_CTRL),
    (TermCode::Kf31, KEYC_F7 | KEYC_CTRL),
    (TermCode::Kf32, KEYC_F8 | KEYC_CTRL),
    (TermCode::Kf33, KEYC_F9 | KEYC_CTRL),
    (TermCode::Kf34, KEYC_F10 | KEYC_CTRL),
    (TermCode::Kf35, KEYC_F11 | KEYC_CTRL),
    (TermCode::Kf36, KEYC_F12 | KEYC_CTRL),
    (TermCode::Kf37, KEYC_F1 | KEYC_SHIFT | KEYC_CTRL),
    (TermCode::Kf38, KEYC_F2 | KEYC_SHIFT | KEYC_CTRL),
    (TermCode::Kf39, KEYC_F3 | KEYC_SHIFT | KEYC_CTRL),
    (TermCode::Kf40, KEYC_F4 | KEYC_SHIFT | KEYC_CTRL),
    (TermCode::Kf41, KEYC_F5 | KEYC_SHIFT | KEYC_CTRL),
    (TermCode::Kf42, KEYC_F6 | KEYC_SHIFT | KEYC_CTRL),
    (TermCode::Kf43, KEYC_F7 | KEYC_SHIFT | KEYC_CTRL),
    (TermCode::Kf44, KEYC_F8 | KEYC_SHIFT | KEYC_CTRL),
    (TermCode::Kf45, KEYC_F9 | KEYC_SHIFT | KEYC_CTRL),
    (TermCode::Kf46, KEYC_F10 | KEYC_SHIFT | KEYC_CTRL),
    (TermCode::Kf47, KEYC_F11 | KEYC_SHIFT | KEYC_CTRL),
    (TermCode::Kf48, KEYC_F12 | KEYC_SHIFT | KEYC_CTRL),
    (TermCode::Kf49, KEYC_F1 | M),
    (TermCode::Kf50, KEYC_F2 | M),
    (TermCode::Kf51, KEYC_F3 | M),
    (TermCode::Kf52, KEYC_F4 | M),
    (TermCode::Kf53, KEYC_F5 | M),
    (TermCode::Kf54, KEYC_F6 | M),
    (TermCode::Kf55, KEYC_F7 | M),
    (TermCode::Kf56, KEYC_F8 | M),
    (TermCode::Kf57, KEYC_F9 | M),
    (TermCode::Kf58, KEYC_F10 | M),
    (TermCode::Kf59, KEYC_F11 | M),
    (TermCode::Kf60, KEYC_F12 | M),
    (TermCode::Kf61, KEYC_F1 | M | KEYC_SHIFT),
    (TermCode::Kf62, KEYC_F2 | M | KEYC_SHIFT),
    (TermCode::Kf63, KEYC_F3 | M | KEYC_SHIFT),
    (TermCode::Kich1, KEYC_IC),
    (TermCode::Kdch1, KEYC_DC),
    (TermCode::Khome, KEYC_HOME),
    (TermCode::Kend, KEYC_END),
    (TermCode::Knp, KEYC_NPAGE),
    (TermCode::Kpp, KEYC_PPAGE),
    (TermCode::Kcbt, KEYC_BTAB),
    // Arrow keys from terminfo.
    (TermCode::Kcuu1, KEYC_UP | KEYC_CURSOR),
    (TermCode::Kcud1, KEYC_DOWN | KEYC_CURSOR),
    (TermCode::Kcub1, KEYC_LEFT | KEYC_CURSOR),
    (TermCode::Kcuf1, KEYC_RIGHT | KEYC_CURSOR),
    // Key and modifier capabilities.
    (TermCode::Kdc2, KEYC_DC | KEYC_SHIFT),
    (TermCode::Kdc3, KEYC_DC | M),
    (TermCode::Kdc4, KEYC_DC | KEYC_SHIFT | M),
    (TermCode::Kdc5, KEYC_DC | KEYC_CTRL),
    (TermCode::Kdc6, KEYC_DC | KEYC_SHIFT | KEYC_CTRL),
    (TermCode::Kdc7, KEYC_DC | M | KEYC_CTRL),
    (TermCode::Kind, KEYC_DOWN | KEYC_SHIFT),
    (TermCode::Kdn2, KEYC_DOWN | KEYC_SHIFT),
    (TermCode::Kdn3, KEYC_DOWN | M),
    (TermCode::Kdn4, KEYC_DOWN | KEYC_SHIFT | M),
    (TermCode::Kdn5, KEYC_DOWN | KEYC_CTRL),
    (TermCode::Kdn6, KEYC_DOWN | KEYC_SHIFT | KEYC_CTRL),
    (TermCode::Kdn7, KEYC_DOWN | M | KEYC_CTRL),
    (TermCode::Kend2, KEYC_END | KEYC_SHIFT),
    (TermCode::Kend3, KEYC_END | M),
    (TermCode::Kend4, KEYC_END | KEYC_SHIFT | M),
    (TermCode::Kend5, KEYC_END | KEYC_CTRL),
    (TermCode::Kend6, KEYC_END | KEYC_SHIFT | KEYC_CTRL),
    (TermCode::Kend7, KEYC_END | M | KEYC_CTRL),
    (TermCode::Khom2, KEYC_HOME | KEYC_SHIFT),
    (TermCode::Khom3, KEYC_HOME | M),
    (TermCode::Khom4, KEYC_HOME | KEYC_SHIFT | M),
    (TermCode::Khom5, KEYC_HOME | KEYC_CTRL),
    (TermCode::Khom6, KEYC_HOME | KEYC_SHIFT | KEYC_CTRL),
    (TermCode::Khom7, KEYC_HOME | M | KEYC_CTRL),
    (TermCode::Kic2, KEYC_IC | KEYC_SHIFT),
    (TermCode::Kic3, KEYC_IC | M),
    (TermCode::Kic4, KEYC_IC | KEYC_SHIFT | M),
    (TermCode::Kic5, KEYC_IC | KEYC_CTRL),
    (TermCode::Kic6, KEYC_IC | KEYC_SHIFT | KEYC_CTRL),
    (TermCode::Kic7, KEYC_IC | M | KEYC_CTRL),
    (TermCode::Klft2, KEYC_LEFT | KEYC_SHIFT),
    (TermCode::Klft3, KEYC_LEFT | M),
    (TermCode::Klft4, KEYC_LEFT | KEYC_SHIFT | M),
    (TermCode::Klft5, KEYC_LEFT | KEYC_CTRL),
    (TermCode::Klft6, KEYC_LEFT | KEYC_SHIFT | KEYC_CTRL),
    (TermCode::Klft7, KEYC_LEFT | M | KEYC_CTRL),
    (TermCode::Knxt2, KEYC_NPAGE | KEYC_SHIFT),
    (TermCode::Knxt3, KEYC_NPAGE | M),
    (TermCode::Knxt4, KEYC_NPAGE | KEYC_SHIFT | M),
    (TermCode::Knxt5, KEYC_NPAGE | KEYC_CTRL),
    (TermCode::Knxt6, KEYC_NPAGE | KEYC_SHIFT | KEYC_CTRL),
    (TermCode::Knxt7, KEYC_NPAGE | M | KEYC_CTRL),
    (TermCode::Kprv2, KEYC_PPAGE | KEYC_SHIFT),
    (TermCode::Kprv3, KEYC_PPAGE | M),
    (TermCode::Kprv4, KEYC_PPAGE | KEYC_SHIFT | M),
    (TermCode::Kprv5, KEYC_PPAGE | KEYC_CTRL),
    (TermCode::Kprv6, KEYC_PPAGE | KEYC_SHIFT | KEYC_CTRL),
    (TermCode::Kprv7, KEYC_PPAGE | M | KEYC_CTRL),
    (TermCode::Krit2, KEYC_RIGHT | KEYC_SHIFT),
    (TermCode::Krit3, KEYC_RIGHT | M),
    (TermCode::Krit4, KEYC_RIGHT | KEYC_SHIFT | M),
    (TermCode::Krit5, KEYC_RIGHT | KEYC_CTRL),
    (TermCode::Krit6, KEYC_RIGHT | KEYC_SHIFT | KEYC_CTRL),
    (TermCode::Krit7, KEYC_RIGHT | M | KEYC_CTRL),
    (TermCode::Kri, KEYC_UP | KEYC_SHIFT),
    (TermCode::Kup2, KEYC_UP | KEYC_SHIFT),
    (TermCode::Kup3, KEYC_UP | M),
    (TermCode::Kup4, KEYC_UP | KEYC_SHIFT | M),
    (TermCode::Kup5, KEYC_UP | KEYC_CTRL),
    (TermCode::Kup6, KEYC_UP | KEYC_SHIFT | KEYC_CTRL),
    (TermCode::Kup7, KEYC_UP | M | KEYC_CTRL),
];

/// Builds a terminal's key tree from the tables, its description and `user-keys` (each item's
/// index and text) (tty_keys_build).
pub fn build(tty: &mut Tty, user_keys: &[(u32, String)]) {
    let mut tree = KeyTree::default();
    for (template, key) in XTERM_KEYS {
        for (j, modifier) in XTERM_MODIFIERS.iter().enumerate().skip(2) {
            let copy = template.replacen('_', &j.to_string(), 1);
            tree.add(copy.as_bytes(), key | modifier);
        }
    }
    for (s, key) in RAW_KEYS {
        tree.add(s, *key);
    }
    if let Some(term) = tty.term.as_ref() {
        for (code, key) in CODE_KEYS {
            let s = term.string(*code);
            if !s.is_empty() {
                tree.add(s.as_bytes(), *key);
            }
        }
    }
    for (i, s) in user_keys {
        tree.add(s.as_bytes(), KEYC_USER + *i as u64);
    }
    tty.key_tree = tree;
}

/// Frees the key tree (tty_keys_free).
pub fn free(tty: &mut Tty) {
    tty.key_tree = KeyTree::default();
}

/// A reply parser's answer: read (its size), not this, or the start of one.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum P {
    Yes(usize),
    No,
    Partial,
}

/// Looks up the next key: a known key (0), part of one (1), or none (-1), with its size
/// (tty_keys_next1).
fn next1(tty: &Tty, name: &str, buf: &[u8], expired: bool) -> (i32, u64, usize) {
    log_debug(&format!(
        "{}: next key is {} ({}) (expired={})",
        name,
        buf.len(),
        shown(buf),
        expired as i32
    ));

    // Is this a known key?
    let (tk, mut size) = tty.key_tree.find(buf);
    if let Some(idx) = tk {
        let node = &tty.key_tree.nodes[idx];
        if node.key != KEYC_UNKNOWN {
            let mut at = Some(idx);
            while let Some(i) = at {
                log_debug(&format!(
                    "{}: keys in list: {:#x}",
                    name, tty.key_tree.nodes[i].key
                ));
                at = tty.key_tree.nodes[i].next;
            }
            if node.next.is_some() && !expired {
                return (1, 0, size);
            }
            return (0, node.key, size);
        }
    }

    // Is this valid UTF-8?
    let mut ud = Utf8Data::default();
    if ud.open(buf[0]) == Utf8State::More {
        size = ud.size as usize;
        if buf.len() < size {
            return (if expired { -1 } else { 1 }, 0, size);
        }
        let mut more = Utf8State::More;
        for &b in &buf[1..size] {
            more = ud.append(b);
        }
        if more != Utf8State::Done {
            return (-1, 0, size);
        }
        let Ok(uc) = utf8::from_data(&ud) else {
            return (-1, 0, size);
        };
        log_debug(&format!(
            "{}: UTF-8 key {} {:#x}",
            name,
            shown(ud.bytes()),
            uc
        ));
        return (0, uc as u64, size);
    }
    (-1, 0, size)
}

/// The unsigned number at the start of `s` and where it stops (strtoul with base 10, no
/// sign or space handling needed by these replies).
fn leading_number(s: &[u8]) -> (u64, usize) {
    let mut n: u64 = 0;
    let mut i = 0;
    while i < s.len() && s[i].is_ascii_digit() {
        n = n.saturating_mul(10).saturating_add((s[i] - b'0') as u64);
        i += 1;
    }
    (n, i)
}

/// sscanf's `%u;%u` over `s`: how many numbers matched, and them.
fn scan_two(s: &[u8], prefix: &[u8]) -> (usize, u32, u32) {
    let Some(rest) = s.strip_prefix(prefix) else {
        return (0, 0, 0);
    };
    let (a, n) = leading_number(rest);
    if n == 0 {
        return (0, 0, 0);
    }
    let rest = &rest[n..];
    let Some(rest) = rest.strip_prefix(b";") else {
        return (1, a as u32, 0);
    };
    let (b, m) = leading_number(rest);
    if m == 0 {
        return (1, a as u32, 0);
    }
    (2, a as u32, b as u32)
}

/// A window size report, `ESC [ 8 ; rows ; cols t` or `ESC [ 4 ; height ; width t`
/// (tty_keys_winsz).
fn winsz(core: &mut Core, c: ClientId, buf: &[u8]) -> P {
    let name = client_name(core, c);
    if buf[0] != 0x1b {
        return P::No;
    }
    if buf.len() == 1 {
        return P::Partial;
    }
    if buf[1] != b'[' {
        return P::No;
    }
    if buf.len() == 2 {
        return P::Partial;
    }
    // Stop at 't' or anything that isn't a number or ';'.
    let mut end = 2;
    while end < buf.len() && end != 64 {
        if buf[end] == b't' {
            break;
        }
        if !buf[end].is_ascii_digit() && buf[end] != b';' {
            break;
        }
        end += 1;
    }
    if end == buf.len() {
        return P::Partial;
    }
    if end == 64 || buf[end] != b't' {
        return P::No;
    }
    let tmp = &buf[2..end];

    let Some(tty) = core.clients.get(&c).map(|cl| &cl.tty) else {
        return P::No;
    };
    // No key ends in t, so one not asked for is a report all the same: a second answer to the
    // one query (TMUX-258), which goes unread.
    if tty.flags & tf::WINSIZEQUERY == 0 {
        log_debug(&format!(
            "{}: discarded window size report: {}",
            name,
            shown(tmp)
        ));
        return P::Yes(end + 1);
    }

    if let (2, sy, sx) = scan_two(tmp, b"8;") {
        let (xpixel, ypixel) = (tty.xpixel, tty.ypixel);
        super::set_size(core, c, sx, sy, xpixel, ypixel);
        return P::Yes(end + 1);
    }
    if let (2, ypixel, xpixel) = scan_two(tmp, b"4;") {
        let (tsx, tsy, oxp, oyp) = (tty.sx, tty.sy, tty.xpixel, tty.ypixel);
        let char_x = if xpixel != 0 && tsx != 0 {
            xpixel / tsx
        } else {
            0
        };
        let char_y = if ypixel != 0 && tsy != 0 {
            ypixel / tsy
        } else {
            0
        };
        let changed = char_x != oxp || char_y != oyp;
        super::set_size(core, c, tsx, tsy, char_x, char_y);
        super::invalidate(core, c);
        let cellwait = match core.clients.get_mut(&c) {
            Some(cl) => {
                cl.tty.flags &= !tf::WINSIZEQUERY;
                cl.tty.flags & tf::CELLWAIT != 0
            }
            None => false,
        };
        if cellwait {
            super::cell_size_known(core, c);
        } else if changed {
            crate::server::seams::recalculate_sizes(core);
            crate::server::fns::redraw_client(core, c);
        }
        return P::Yes(end + 1);
    }

    log_debug(&format!(
        "{}: unrecognized window size sequence: {}",
        name,
        shown(tmp)
    ));
    P::No
}

fn client_name(core: &Core, c: ClientId) -> String {
    core.clients
        .get(&c)
        .map(|cl| cl.name.clone())
        .unwrap_or_default()
}

/// Reads at least one key or reply from what the terminal sent; false when there is nothing
/// to read now (tty_keys_next).
pub fn next(core: &mut Core, c: ClientId) -> bool {
    let (buf, name) = match core.clients.get(&c) {
        Some(cl) => (cl.tty.input.clone(), cl.name.clone()),
        None => return false,
    };
    if buf.is_empty() {
        return false;
    }
    log_debug(&format!(
        "{}: keys are {} ({})",
        name,
        buf.len(),
        shown(&buf)
    ));

    let mut m = Mouse::default();
    let outcome = classify(core, c, &name, &buf, &mut m);
    match outcome {
        Outcome::Complete(key, size) => complete(core, c, &name, &buf, key, size, m),
        Outcome::Discard(key, size) => {
            log_debug(&format!(
                "{}: discard key {} {:#x}",
                name,
                shown(&buf[..size]),
                key
            ));
            drain(core, c, size);
            true
        }
        Outcome::Partial => partial(core, c, &name, &buf, m),
    }
}

enum Outcome {
    Complete(u64, usize),
    Discard(u64, usize),
    Partial,
}

/// The replies, then mouse, extended and size reports, then keys (the first half of
/// tty_keys_next, up to its labels).
fn classify(core: &mut Core, c: ClientId, name: &str, buf: &[u8], m: &mut Mouse) -> Outcome {
    // A reply in a dialect (at-protocol's hello)?
    if let Some(reply) = core.registry.dialect.as_ref().map(|d| d.reply) {
        match reply(core, c, buf) {
            DialectReply::Read(size) => return Outcome::Complete(KEYC_UNKNOWN, size),
            DialectReply::NotMine => {}
            DialectReply::Partial => return Outcome::Partial,
        }
    }

    type Parser = fn(&mut Core, ClientId, &[u8]) -> P;
    let replies: [Parser; 4] = [
        clipboard,
        device_attributes,
        device_attributes2,
        extended_device_attributes,
    ];
    for parse in replies {
        match parse(core, c, buf) {
            P::Yes(size) => return Outcome::Complete(KEYC_UNKNOWN, size),
            P::No => {}
            P::Partial => return Outcome::Partial,
        }
    }

    // A colours response?
    let session = core.clients.get(&c).and_then(|cl| cl.session);
    let (r, fg, bg) = {
        let Some(cl) = core.clients.get_mut(&c) else {
            return Outcome::Partial;
        };
        let (mut fg, mut bg) = (cl.tty.fg, cl.tty.bg);
        let r = colours(&mut cl.tty, Some(&cl.name), buf, &mut fg, &mut bg);
        (r, fg, bg)
    };
    if let Some(cl) = core.clients.get_mut(&c) {
        cl.tty.fg = fg;
        cl.tty.bg = bg;
    }
    match r {
        P::Yes(size) => {
            if let Some(s) = session {
                crate::server::seams::session_theme_changed(core, s);
            }
            return Outcome::Complete(KEYC_UNKNOWN, size);
        }
        P::No => {}
        P::Partial => {
            if let Some(s) = session {
                crate::server::seams::session_theme_changed(core, s);
            }
            return Outcome::Partial;
        }
    }

    match palette(core, c, buf) {
        P::Yes(size) => return Outcome::Complete(KEYC_UNKNOWN, size),
        P::No => {}
        P::Partial => return Outcome::Partial,
    }

    // A mouse key press?
    let mouse = match core.clients.get_mut(&c) {
        Some(cl) => mouse(cl, buf, m),
        None => MouseParse::No,
    };
    match mouse {
        MouseParse::Yes(size) => return Outcome::Complete(KEYC_MOUSE, size),
        MouseParse::No => {}
        MouseParse::Ignore(size) => return Outcome::Discard(KEYC_MOUSE, size),
        MouseParse::Partial => return Outcome::Partial,
    }

    // An extended key press?
    let ext = match core.clients.get(&c) {
        Some(cl) => extended_key(&cl.tty, name, buf),
        None => (P::No, 0),
    };
    match ext {
        (P::Yes(size), key) => return Outcome::Complete(key, size),
        (P::No, _) => {}
        (P::Partial, _) => return Outcome::Partial,
    }

    // A window size report?
    match winsz(core, c, buf) {
        P::Yes(size) => return Outcome::Complete(KEYC_UNKNOWN, size),
        P::No => {}
        P::Partial => return Outcome::Partial,
    }

    // What is left of a string reply whose start was lost?
    let tail = core
        .clients
        .get(&c)
        .map_or(0, |cl| reply_tail(&cl.tty, buf));
    if tail != 0 {
        log_debug(&format!(
            "{}: discarded the end of a reply {}",
            name,
            shown(&buf[..tail])
        ));
        return Outcome::Complete(KEYC_UNKNOWN, tail);
    }

    match first_key(core, c, name, buf, false) {
        Some((key, size)) => Outcome::Complete(key, size),
        None => Outcome::Partial,
    }
}

/// From first_key: a key from the tree or UTF-8, with or without an Escape for meta, or the
/// byte itself; None if it may be the start of a longer one.
fn first_key(
    core: &Core,
    c: ClientId,
    name: &str,
    buf: &[u8],
    expired: bool,
) -> Option<(u64, usize)> {
    let tty = &core.clients.get(&c)?.tty;
    let (n, key, size) = next1(tty, name, buf, expired);
    if n == 0 {
        return Some((key, size));
    }
    if n == 1 {
        return None;
    }

    // Not a complete key: one with an escape prefix (meta)?
    if buf[0] == 0x1b && buf.len() > 1 {
        let (n, key, size) = next1(tty, name, &buf[1..], expired);
        if n == 0 {
            if key & KEYC_IMPLIED_META != 0 {
                // The Escape as well as the xterm key, whose sequence includes it
                // (\033\033[1;3D is Escape then M-Left, not just M-Left).
                return Some((0x1b, 1));
            }
            return Some((key | KEYC_META, size + 1));
        }
        if n == 1 {
            return None;
        }
    }

    // Not partial with or without the escape: pass it through, timer or not.
    let (mut key, size) = if buf[0] == 0x1b && buf.len() >= 2 {
        (buf[1] as u64 | KEYC_META, 2)
    } else {
        (buf[0] as u64, 1)
    };

    // C-Space is special.
    if key & KEYC_MASK_KEY == C0_NUL {
        key = b' ' as u64 | KEYC_CTRL | (key & KEYC_META);
    }

    // Backspace from the terminal's erase character, not terminfo's unreliable kbs.
    let bspace = tty.verase;
    if bspace != 0 {
        if key == bspace as u64 {
            log_debug(&format!("{}: key {:#x} is BSpace", name, key));
            key = KEYC_BSPACE;
        }
        if key == (bspace as u64 | KEYC_META) {
            log_debug(&format!("{}: key {:#x} is M-BSpace", name, key));
            key = KEYC_BSPACE | KEYC_META;
        }
    }

    // C0 controls with no key of their own become Ctrl keys, A-Z lowered (^A is a|CTRL).
    let mut onlykey = key & KEYC_MASK_KEY;
    if onlykey < 0x20 && onlykey != C0_HT && onlykey != C0_CR && onlykey != C0_ESC {
        onlykey |= 0x40;
        if (b'A' as u64..=b'Z' as u64).contains(&onlykey) {
            onlykey |= 0x20;
        }
        key = onlykey | KEYC_CTRL | (key & KEYC_META);
    }
    Some((key, size))
}

fn drain(core: &mut Core, c: ClientId, size: usize) {
    if let Some(cl) = core.clients.get_mut(&c) {
        let size = size.min(cl.tty.input.len());
        cl.tty.input.drain(..size);
    }
}

/// partial_key: wait for the rest, or, the timer having run out, decide.
fn partial(core: &mut Core, c: ClientId, name: &str, buf: &[u8], m: Mouse) -> bool {
    log_debug(&format!("{}: partial key {}", name, shown(buf)));
    let Some(cl) = core.clients.get(&c) else {
        return false;
    };
    let tty = &cl.tty;
    #[allow(clippy::needless_late_init)]
    let delay;

    // If the timer is going, check whether it has run out.
    if tty.flags & tf::TIMER != 0 {
        if !super::timer_pending(core, c, super::timers::KEY) {
            // What only a reply starts with is no key.
            if reply_start(buf) {
                log_debug(&format!(
                    "{}: discarded unfinished reply {}",
                    name,
                    shown(buf)
                ));
                if let Some(cl) = core.clients.get_mut(&c) {
                    cl.tty.flags &= !tf::TIMER;
                    cl.tty.input.clear();
                    super::exchanged(&mut cl.tty);
                }
                return true;
            }
            return match first_key(core, c, name, buf, true) {
                Some((key, size)) => complete(core, c, name, buf, key, size, m),
                // Expired lookups never say partial; nothing can be read.
                None => false,
            };
        }

        // The sequence has grown into what may be a reply since the timer started, its first
        // byte alone perhaps: wait for its rest from now.
        if tty.key_delay >= REPLY_WAIT || !wait_reply(tty, buf) {
            return false;
        }
        log_debug(&format!("{}: waiting for the rest of a reply", name));
        delay = REPLY_WAIT;
    } else {
        let mut d = crate::server::seams::global_option_number(core, "escape-time") as u32;
        if d == 0 {
            d = 1;
        }
        let tty = &core.clients.get(&c).expect("client").tty;
        if tty.flags & (tf::WAITFG | tf::WAITBG | tf::WINSIZEQUERY) != 0
            || tty.flags & tf::ALL_REQUEST_FLAGS != tf::ALL_REQUEST_FLAGS
            || seams::client_has_input_requests(core, c)
        {
            log_debug(&format!("{}: increasing delay for active query", name));
            if d < 500 {
                d = 500;
            }
        }
        if wait_reply(tty, buf) {
            log_debug(&format!("{}: waiting for the rest of a reply", name));
            if d < REPLY_WAIT {
                d = REPLY_WAIT;
            }
        } else if buf.len() == 1 && buf[0] == 0x1b && super::exchange_recent(tty) {
            // A reply's first byte can come alone, the rest ms later.
            log_debug(&format!("{}: waiting for what may follow Escape", name));
            if d < ESCAPE_WAIT {
                d = ESCAPE_WAIT;
            }
        }
        delay = d;
    }

    // start_timer
    if let Some(cl) = core.clients.get_mut(&c) {
        cl.tty.key_delay = delay;
        cl.tty.flags |= tf::TIMER;
    }
    super::timer_add(
        core,
        c,
        super::timers::KEY,
        std::time::Duration::from_millis(delay as u64),
    );
    false
}

/// complete_key: focus, the key fired, the bytes drained; a reply may have been the last the
/// terminal owed, so its theme is asked.
fn complete(
    core: &mut Core,
    c: ClientId,
    name: &str,
    buf: &[u8],
    key: u64,
    size: usize,
    m: Mouse,
) -> bool {
    log_debug(&format!(
        "{}: complete key {} {:#x}",
        name,
        shown(&buf[..size.min(buf.len())]),
        key
    ));

    super::timer_del(core, c, super::timers::KEY);
    if let Some(cl) = core.clients.get_mut(&c) {
        cl.tty.flags &= !tf::TIMER;
    }

    // Focus events.
    if key == KEYC_FOCUS_OUT {
        if let Some(cl) = core.clients.get_mut(&c) {
            cl.flags &= !cf::CLIENT_FOCUSED;
        }
        if let Some(w) = current_tab(core, c) {
            crate::server::seams::window_update_focus(core, w);
        }
        crate::server::seams::notify_client(core, "client-focus-out", c);
    } else if key == KEYC_FOCUS_IN {
        if let Some(cl) = core.clients.get_mut(&c) {
            cl.flags |= cf::CLIENT_FOCUSED;
        }
        crate::server::seams::window_status_seen(core);
        crate::server::seams::notify_client(core, "client-focus-in", c);
        if let Some(w) = current_tab(core, c) {
            crate::server::seams::window_update_focus(core, w);
        }
    }

    // Fire the key.
    if key != KEYC_UNKNOWN {
        let mut m = m;
        m.valid = key == KEYC_MOUSE || m.valid;
        let event = KeyEvent {
            key,
            m,
            buf: buf[..size.min(buf.len())].to_vec(),
        };
        crate::server::input::handle_key(core, c, event);
    }

    drain(core, c, size);

    // A reply: the terminal is answering, so more may follow in pieces.
    if key == KEYC_UNKNOWN {
        if let Some(cl) = core.clients.get_mut(&c) {
            super::exchanged(&mut cl.tty);
        }
        super::ask_theme(core, c, false);
    }
    true
}

fn current_tab(core: &Core, c: ClientId) -> Option<crate::ids::TabId> {
    let s = core.clients.get(&c)?.session?;
    crate::server::seams::session_current_tab(core, s)
}

/// Whether `buf` starts as only a terminal's reply does, never a key: device attributes,
/// XTVERSION, a colour, palette or clipboard report, an at-protocol message, or a size report
/// once its second number has begun (tty_keys_reply_start).
pub fn reply_start(buf: &[u8]) -> bool {
    const STARTS: [&[u8]; 8] = [
        b"\x1b[?",
        b"\x1b[>",
        b"\x1bP>|",
        b"\x1b]4;",
        b"\x1b]10;",
        b"\x1b]11;",
        b"\x1b]52;",
        b"\x1b_at;",
    ];
    if STARTS.iter().any(|s| buf.starts_with(s)) {
        return true;
    }
    if buf.len() > 4
        && buf[0] == 0x1b
        && buf[1] == b'['
        && (buf[2] == b'4' || buf[2] == b'8')
        && buf[3] == b';'
    {
        let mut end = 4;
        while end < buf.len() && buf[end].is_ascii_digit() {
            end += 1;
        }
        if end > 4 && end < buf.len() && buf[end] == b';' {
            return true;
        }
    }
    false
}

/// Whether a partial sequence waits REPLY_WAIT for its rest, not escape-time: one only a reply
/// starts with, or any other shortly after a query; never a lone Escape (tty_keys_wait_reply).
fn wait_reply(tty: &Tty, buf: &[u8]) -> bool {
    if buf.len() < 2 || buf[0] != 0x1b {
        return false;
    }
    reply_start(buf) || super::exchange_recent(tty)
}

/// The size of what is left of a reply whose start was lost, or 0 (tty_keys_reply_tail):
/// shortly after a query, digits and semicolons ended by t, c, R or n, or text ended by ST.
fn reply_tail(tty: &Tty, buf: &[u8]) -> usize {
    if !super::exchange_recent(tty) {
        return 0;
    }
    let mut i = 0;
    while i < buf.len() && i < 128 && (buf[i].is_ascii_digit() || buf[i] == b';') {
        i += 1;
    }
    if i != 0 && i < buf.len() && buf[i] != 0 && b"tcRn".contains(&buf[i]) {
        return i + 1;
    }
    let mut i = 0;
    while i < buf.len() && i < 128 && (0x20..=0x7e).contains(&buf[i]) {
        i += 1;
    }
    if i == 0 || i + 1 >= buf.len() || buf[i] != 0x1b || buf[i + 1] != b'\\' {
        return 0;
    }
    i + 2
}

/// The key timer ran out (tty_keys_callback): read what is waiting, then decide.
pub fn timer(core: &mut Core, c: ClientId) {
    let timing = core
        .clients
        .get(&c)
        .is_some_and(|cl| cl.tty.flags & tf::TIMER != 0);
    if timing {
        super::read_waiting(core, c);
        while next(core, c) {}
    }
}

/// An extended key: `ESC [ 27 ; m ; k ~`, `ESC [ k ; m u` or `ESC [ k u`
/// (tty_keys_extended_key).
fn extended_key(tty: &Tty, name: &str, buf: &[u8]) -> (P, u64) {
    if buf[0] != 0x1b {
        return (P::No, 0);
    }
    if buf.len() == 1 {
        return (P::Partial, 0);
    }
    if buf[1] != b'[' {
        return (P::No, 0);
    }
    if buf.len() == 2 {
        return (P::Partial, 0);
    }
    // Stop at '~' or anything that isn't a number or ';'.
    let mut end = 2;
    while end < buf.len() && end != 64 {
        if buf[end] == b'~' {
            break;
        }
        if !buf[end].is_ascii_digit() && buf[end] != b';' {
            break;
        }
        end += 1;
    }
    if end == buf.len() {
        return (P::Partial, 0);
    }
    if end == 64 || (buf[end] != b'~' && buf[end] != b'u') {
        return (P::No, 0);
    }
    let tmp = &buf[2..end];

    let (number, modifiers);
    if buf[end] == b'~' {
        let (n, m, k) = scan_two(tmp, b"27;");
        if n != 2 {
            return (P::No, 0);
        }
        modifiers = m;
        number = k;
    } else {
        // The kitty protocol leaves out the modifier when it is 1 (none).
        match scan_two_plain(tmp) {
            (1, k, _) => {
                if tmp.contains(&b';') {
                    return (P::No, 0);
                }
                number = k;
                modifiers = 1;
            }
            (2, k, m) => {
                number = k;
                modifiers = m;
            }
            _ => return (P::No, 0),
        }
    }
    let size = end + 1;

    // Store the key.
    let bspace = tty.verase;
    let mut nkey;
    if bspace != 0 && number == bspace as u32 {
        nkey = KEYC_BSPACE;
    } else if (KITTY_FIRST..=KITTY_LAST).contains(&number) {
        nkey = kitty_key(number);
        if nkey == 0 {
            log_debug(&format!("{}: ignoring kitty key {}", name, number));
            return (P::Yes(size), KEYC_UNKNOWN);
        }
    } else if number & !0x7f != 0 {
        // A UTF-32 codepoint into the internal form.
        match Utf8Data::from_codepoint(number).map(|ud| utf8::from_data(&ud)) {
            Some(Ok(uc)) => nkey = uc as u64,
            _ => return (P::No, 0),
        }
    } else {
        nkey = number as u64;
    }

    // The modifiers.
    if modifiers > 0 {
        let modifiers = modifiers - 1;
        if modifiers & 1 != 0 {
            nkey |= KEYC_SHIFT;
        }
        if modifiers & 2 != 0 {
            nkey |= KEYC_META | KEYC_IMPLIED_META; // Alt
        }
        if modifiers & 4 != 0 {
            nkey |= KEYC_CTRL;
        }
        if modifiers & 8 != 0 {
            nkey |= KEYC_META | KEYC_IMPLIED_META; // Meta
        }
    }

    // S-Tab is Backtab.
    if nkey & KEYC_MASK_KEY == 0x09 && nkey & KEYC_SHIFT != 0 {
        nkey = KEYC_BTAB | (nkey & !KEYC_MASK_KEY & !KEYC_SHIFT);
    }

    // Shift alone on a printable character is lost: terminals report S-a as A or S-A, and
    // restoring it would need the keyboard layout.
    let onlykey = nkey & KEYC_MASK_KEY;
    if ((onlykey > 0x20 && onlykey < 0x7f) || KeyCode(nkey).is_unicode())
        && nkey & KEYC_MASK_MODIFIERS == KEYC_SHIFT
    {
        nkey &= !KEYC_SHIFT;
    }

    if ordos_platform::log_level() != 0 {
        log_debug(&format!(
            "{}: extended key {} is {:x} ({})",
            name,
            shown(&buf[..size]),
            nkey,
            crate::keys::key_name(KeyCode(nkey))
        ));
    }
    (P::Yes(size), nkey)
}

/// sscanf's "%u;%u" with no prefix.
fn scan_two_plain(s: &[u8]) -> (usize, u32, u32) {
    scan_two(s, b"")
}

enum MouseParse {
    Yes(usize),
    No,
    /// A mouse sequence that is not wanted (an invalid position, a wheel release).
    Ignore(usize),
    Partial,
}

/// A mouse sequence: `ESC [ M b x y` (based at 32) or SGR's `ESC [ < b ; x ; y M/m`
/// (tty_keys_mouse).
fn mouse(cl: &mut crate::server::client::Client, buf: &[u8], m: &mut Mouse) -> MouseParse {
    let (mut x, mut y, mut b, mut sgr_b) = (0u32, 0u32, 0u32, 0u32);
    let mut sgr_type = b' ';

    if buf[0] != 0x1b {
        return MouseParse::No;
    }
    if buf.len() == 1 {
        return MouseParse::Partial;
    }
    if buf[1] != b'[' {
        return MouseParse::No;
    }
    if buf.len() == 2 {
        return MouseParse::Partial;
    }

    let mut size;
    if buf[2] == b'M' {
        size = 3;
        for i in 0..3 {
            if buf.len() <= size {
                return MouseParse::Partial;
            }
            let ch = buf[size] as u32;
            size += 1;
            match i {
                0 => b = ch,
                1 => x = ch,
                _ => y = ch,
            }
        }
        log_debug(&format!(
            "{}: mouse input: {}",
            cl.name,
            shown(&buf[..size])
        ));
        if b < MOUSE_PARAM_BTN_OFF || x < MOUSE_PARAM_POS_OFF || y < MOUSE_PARAM_POS_OFF {
            return MouseParse::Ignore(size);
        }
        b -= MOUSE_PARAM_BTN_OFF;
        x -= MOUSE_PARAM_POS_OFF;
        y -= MOUSE_PARAM_POS_OFF;
    } else if buf[2] == b'<' {
        size = 3;
        let mut ch;
        loop {
            if buf.len() <= size {
                return MouseParse::Partial;
            }
            ch = buf[size];
            size += 1;
            if ch == b';' {
                break;
            }
            if !ch.is_ascii_digit() {
                return MouseParse::No;
            }
            sgr_b = sgr_b.wrapping_mul(10).wrapping_add((ch - b'0') as u32);
        }
        loop {
            if buf.len() <= size {
                return MouseParse::Partial;
            }
            ch = buf[size];
            size += 1;
            if ch == b';' {
                break;
            }
            if !ch.is_ascii_digit() {
                return MouseParse::No;
            }
            x = x.wrapping_mul(10).wrapping_add((ch - b'0') as u32);
        }
        loop {
            if buf.len() <= size {
                return MouseParse::Partial;
            }
            ch = buf[size];
            size += 1;
            if ch == b'M' || ch == b'm' {
                break;
            }
            if !ch.is_ascii_digit() {
                return MouseParse::No;
            }
            y = y.wrapping_mul(10).wrapping_add((ch - b'0') as u32);
        }
        log_debug(&format!(
            "{}: mouse input (SGR): {}",
            cl.name,
            shown(&buf[..size])
        ));
        if x < 1 || y < 1 {
            return MouseParse::Ignore(size);
        }
        x -= 1;
        y -= 1;
        b = sgr_b;
        // M for press, m for release.
        sgr_type = ch;
        if sgr_type == b'm' {
            b = 3;
        }
        // Some terminals (PuTTY 0.63) send releases for wheel presses: drop them before any
        // program sees them.
        if sgr_type == b'm' && mouse_wheel(sgr_b) {
            return MouseParse::Ignore(size);
        }
    } else {
        return MouseParse::No;
    }

    m.lx = cl.mouse.last_x;
    m.x = x;
    m.ly = cl.mouse.last_y;
    m.y = y;
    m.lb = cl.mouse.last_b;
    m.b = b;
    m.sgr_type = sgr_type as u32;
    m.sgr_b = sgr_b;

    cl.mouse.last_x = x;
    cl.mouse.last_y = y;
    cl.mouse.last_b = b;
    MouseParse::Yes(size)
}

/// Decodes base64 as b64_pton did: whitespace skipped, `=` padding checked, None on error.
pub fn b64_decode(src: &[u8]) -> Option<Vec<u8>> {
    const ALPHABET: &[u8] = b"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    let mut out: Vec<u8> = Vec::new();
    let mut state = 0;
    let mut i = 0;
    let mut pad = false;
    while i < src.len() {
        let ch = src[i];
        i += 1;
        if ch == 0 {
            break;
        }
        if ch.is_ascii_whitespace() || ch == 0x0b {
            continue;
        }
        if ch == b'=' {
            pad = true;
            break;
        }
        let v = ALPHABET.iter().position(|&a| a == ch)? as u8;
        match state {
            0 => {
                out.push(v << 2);
                state = 1;
            }
            1 => {
                *out.last_mut()? |= v >> 4;
                out.push((v & 0x0f) << 4);
                state = 2;
            }
            2 => {
                let n = out.len();
                out[n - 1] |= v >> 2;
                out.push((v & 0x03) << 6);
                state = 3;
            }
            _ => {
                *out.last_mut()? |= v;
                state = 0;
            }
        }
    }
    // `out` holds a partial byte after states 1 to 3: the C's tarindex is one less.
    let partial = state != 0;
    if pad {
        let rest = &src[i..];
        let mut j = 0;
        let next = |j: &mut usize| -> u8 {
            let ch = rest.get(*j).copied().unwrap_or(0);
            *j += 1;
            ch
        };
        let mut ch = next(&mut j);
        match state {
            0 | 1 => return None,
            2 => {
                while ch != 0 && (ch.is_ascii_whitespace() || ch == 0x0b) {
                    ch = next(&mut j);
                }
                if ch != b'=' {
                    return None;
                }
                ch = next(&mut j);
                while ch != 0 {
                    if !(ch.is_ascii_whitespace() || ch == 0x0b) {
                        return None;
                    }
                    ch = next(&mut j);
                }
            }
            _ => {
                while ch != 0 {
                    if !(ch.is_ascii_whitespace() || ch == 0x0b) {
                        return None;
                    }
                    ch = next(&mut j);
                }
            }
        }
        // The bits past the last whole byte must be zero.
        if partial && *out.last()? != 0 {
            return None;
        }
    } else if state != 0 {
        return None;
    }
    if partial {
        out.pop();
    }
    Some(out)
}

/// OSC 52 from the terminal: its clipboard, to the pane that asked and, when tmux asked, a new
/// paste buffer (tty_keys_clipboard).
fn clipboard(core: &mut Core, c: ClientId, buf: &[u8]) -> P {
    const START: &[u8] = b"\x1b]52;";
    for (i, &b) in START.iter().enumerate() {
        if buf[i] != b {
            return P::No;
        }
        if buf.len() == i + 1 {
            return P::Partial;
        }
    }

    // Find the terminator, if any.
    let mut terminator = 0;
    let mut end = 5;
    while end < buf.len() {
        if buf[end] == 0x07 {
            terminator = 1;
            break;
        }
        if end > 5 && buf[end - 1] == 0x1b && buf[end] == b'\\' {
            terminator = 2;
            break;
        }
        end += 1;
    }
    if end == buf.len() {
        return P::Partial;
    }
    let size = end + 1;

    // Skip the start, and end at the terminator's start.
    let mut b = &buf[5..];
    let mut end = end - 5;
    end -= terminator - 1;

    // The second argument.
    while end != 0 && b[0] != b';' {
        b = &b[1..];
        end -= 1;
    }
    if end == 0 || end == 1 {
        return P::Yes(size);
    }
    b = &b[1..];
    end -= 1;
    let copy = &b[..end];

    // From base64.
    if (end / 4) * 3 == 0 {
        return P::Yes(size);
    }
    let Some(out) = b64_decode(copy) else {
        return P::Yes(size);
    };
    log_debug(&format!("tty_keys_clipboard: {}", shown(&out)));

    // The reply to a pane that asked, if any.
    seams::input_request_clipboard_reply(core, c, &out);

    // A buffer, if tmux asked.
    let asked = core
        .clients
        .get(&c)
        .is_some_and(|cl| cl.tty.flags & tf::OSC52QUERY != 0);
    if asked {
        crate::objects::paste::add(core, None, out);
        super::timer_del(core, c, super::timers::CLIPBOARD);
        if let Some(cl) = core.clients.get_mut(&c) {
            cl.tty.flags &= !tf::OSC52QUERY;
        }
    }
    P::Yes(size)
}

/// The numbers of a device attributes reply, as the C kept them: up to 32, each cut to a
/// signed char, 0 for one that isn't a number.
fn da_numbers(tmp: &[u8]) -> Vec<i32> {
    let mut p = Vec::new();
    for next in tmp.split(|&b| b == b';') {
        let (n, used) = leading_number(next);
        let v = if used != next.len() {
            0
        } else {
            n as u8 as i8 as i32
        };
        p.push(v);
        if p.len() == 32 {
            break;
        }
    }
    p
}

/// A device attributes reply's body: after `start` and up to a lower-case letter, which must
/// be `c`; its size and body, or the parse result.
fn da_body<'a>(buf: &'a [u8], start: &[u8]) -> Result<(usize, &'a [u8]), P> {
    for (i, &b) in start.iter().enumerate() {
        if buf[i] != b {
            return Err(P::No);
        }
        if buf.len() == i + 1 {
            return Err(P::Partial);
        }
    }
    let n = start.len();
    let mut i = 0;
    while i < 128 {
        if n + i == buf.len() {
            return Err(P::Partial);
        }
        if buf[n + i].is_ascii_lowercase() {
            break;
        }
        i += 1;
    }
    if i == 128 {
        return Err(P::No);
    }
    if buf[n + i] != b'c' {
        return Err(P::No);
    }
    Ok((n + 1 + i, &buf[n..n + i]))
}

/// Primary device attributes (tty_keys_device_attributes). One after the one used is read
/// and dropped, never typed (TMUX-258).
fn device_attributes(core: &mut Core, c: ClientId, buf: &[u8]) -> P {
    let (size, tmp) = match da_body(buf, b"\x1b[?") {
        Ok(v) => v,
        Err(p) => return p,
    };
    let Some(cl) = core.clients.get_mut(&c) else {
        return P::No;
    };
    if cl.tty.flags & tf::HAVEDA != 0 {
        log_debug(&format!(
            "{}: discarded primary DA {}",
            cl.name,
            shown(&buf[..size])
        ));
        return P::Yes(size);
    }

    let p = da_numbers(tmp);
    if (61..=65).contains(&p[0]) {
        for &f in &p[1..] {
            log_debug(&format!("{}: DA feature: {}", cl.name, f));
            match f {
                4 => super::features::add(&mut cl.term_features, "sixel", ","),
                21 => super::features::add(&mut cl.term_features, "margins", ","),
                28 => super::features::add(&mut cl.term_features, "rectfill", ","),
                52 => super::features::add(&mut cl.term_features, "clipboard", ","),
                _ => {}
            }
        }
    }
    log_debug(&format!(
        "{}: received primary DA {}",
        cl.name,
        shown(&buf[..size])
    ));

    super::update_features(core, c);
    if let Some(cl) = core.clients.get_mut(&c) {
        cl.tty.flags |= tf::HAVEDA;
    }
    super::cell_size_known(core, c);
    P::Yes(size)
}

/// Secondary device attributes (tty_keys_device_attributes2).
fn device_attributes2(core: &mut Core, c: ClientId, buf: &[u8]) -> P {
    let (size, tmp) = match da_body(buf, b"\x1b[>") {
        Ok(v) => v,
        Err(p) => return p,
    };
    let Some(cl) = core.clients.get_mut(&c) else {
        return P::No;
    };
    if cl.tty.flags & tf::HAVEDA2 != 0 {
        log_debug(&format!(
            "{}: discarded secondary DA {}",
            cl.name,
            shown(&buf[..size])
        ));
        return P::Yes(size);
    }

    // DECSLRM and DECFRA for some identification codes (64 catches VT520, though level 5 from
    // DA can't be used because of VTE).
    let p = da_numbers(tmp);
    match p[0] {
        x if x == b'M' as i32 => super::features::defaults(&mut cl.term_features, "mintty", 0),
        x if x == b'T' as i32 => super::features::defaults(&mut cl.term_features, "tmux", 0),
        x if x == b'U' as i32 => {
            super::features::defaults(&mut cl.term_features, "rxvt-unicode", 0)
        }
        _ => {}
    }
    log_debug(&format!(
        "{}: received secondary DA {}",
        cl.name,
        shown(&buf[..size])
    ));

    super::update_features(core, c);
    let lost_primary = match core.clients.get_mut(&c) {
        Some(cl) => {
            cl.tty.flags |= tf::HAVEDA2;
            cl.tty.flags & tf::HAVEDA == 0
        }
        None => false,
    };
    // A terminal answers in order, so the primary reply was lost: on Windows a process still
    // attached to the console can take it. Ask once more.
    if lost_primary {
        super::puts(core, c, b"\x1b[c");
    }
    P::Yes(size)
}

/// XTVERSION (tty_keys_extended_device_attributes).
fn extended_device_attributes(core: &mut Core, c: ClientId, buf: &[u8]) -> P {
    const START: &[u8] = b"\x1bP>|";
    for (i, &b) in START.iter().enumerate() {
        if buf[i] != b {
            return P::No;
        }
        if buf.len() == i + 1 {
            return P::Partial;
        }
    }
    // The rest up to ESC \.
    let mut i = 0;
    while i < 127 {
        if 4 + i == buf.len() {
            return P::Partial;
        }
        if buf[4 + i - 1] == 0x1b && buf[4 + i] == b'\\' {
            break;
        }
        i += 1;
    }
    if i == 127 {
        return P::No;
    }
    let size = 5 + i;
    if i == 0 {
        return P::Yes(size);
    }
    let Some(cl) = core.clients.get_mut(&c) else {
        return P::No;
    };
    if cl.tty.flags & tf::HAVEXDA != 0 {
        log_debug(&format!(
            "{}: discarded extended DA {}",
            cl.name,
            shown(&buf[..size])
        ));
        return P::Yes(size);
    }
    let tmp = &buf[4..4 + i - 1];

    let f = &mut cl.term_features;
    if tmp.starts_with(b"iTerm2 ") {
        super::features::defaults(f, "iTerm2", 0);
    } else if tmp.starts_with(b"tmux ") {
        super::features::defaults(f, "tmux", 0);
    } else if tmp.starts_with(b"ordos ") {
        super::features::defaults(f, "ordos", 0);
    } else if tmp.starts_with(b"XTerm(") {
        super::features::defaults(f, "XTerm", 0);
    } else if tmp.starts_with(b"mintty ") {
        super::features::defaults(f, "mintty", 0);
    } else if tmp.starts_with(b"foot(") {
        super::features::defaults(f, "foot", 0);
    } else if tmp.starts_with(b"Rio ") || tmp.starts_with(b"at-terminal ") {
        super::features::defaults(f, "Rio", 0);
    }
    log_debug(&format!(
        "{}: received extended DA {}",
        cl.name,
        shown(&buf[..size])
    ));

    cl.tty.term_type = Some(shown(tmp));

    super::update_features(core, c);
    if let Some(cl) = core.clients.get_mut(&c) {
        cl.tty.flags |= tf::HAVEXDA;
    }
    P::Yes(size)
}

/// The body of an OSC reply after `start`, up to ESC \ or BEL: its size and text, the ESC
/// left off.
fn osc_body<'a>(buf: &'a [u8], start: &[u8]) -> Result<(usize, &'a [u8]), P> {
    for (i, &b) in start.iter().enumerate() {
        if buf[i] != b {
            return Err(P::No);
        }
        if buf.len() == i + 1 {
            return Err(P::Partial);
        }
    }
    let n = start.len();
    let mut i = 0;
    while i < 127 {
        if n + i == buf.len() {
            return Err(P::Partial);
        }
        if buf[n + i - 1] == 0x1b && buf[n + i] == b'\\' {
            break;
        }
        if buf[n + i] == 0x07 {
            break;
        }
        i += 1;
    }
    if i == 127 {
        return Err(P::No);
    }
    let size = n + 1 + i;
    if i == 0 {
        return Ok((size, &[]));
    }
    let body = &buf[n..n + i];
    let body = if body[i - 1] == 0x1b {
        &body[..i - 1]
    } else {
        body
    };
    Ok((size, body))
}

/// OSC 10 or 11, the terminal's foreground or background (tty_keys_colours). `name` is the
/// client's for the log; cmd-refresh-client's pane colours come through here too.
pub fn colours(tty: &mut Tty, name: Option<&str>, buf: &[u8], fg: &mut i32, bg: &mut i32) -> P {
    if buf[0] != 0x1b {
        return P::No;
    }
    if buf.len() == 1 {
        return P::Partial;
    }
    if buf[1] != b']' {
        return P::No;
    }
    if buf.len() == 2 {
        return P::Partial;
    }
    if buf[2] != b'1' {
        return P::No;
    }
    if buf.len() == 3 {
        return P::Partial;
    }
    if buf[3] != b'0' && buf[3] != b'1' {
        return P::No;
    }
    let (size, tmp) = match osc_body(buf, &buf[..5]) {
        Ok(v) => v,
        Err(p) => return p,
    };
    if tmp.is_empty() && size == 6 {
        return P::Yes(size);
    }
    let text = String::from_utf8_lossy(tmp);
    let n = crate::screen::colour::parse_x11(&text);
    let who = name.map(|n| format!("{} ", n)).unwrap_or_default();
    if n != -1 && buf[3] == b'0' {
        log_debug(&format!(
            "{}fg is {}",
            who,
            crate::screen::colour::tostring(n)
        ));
        *fg = n;
        tty.flags &= !tf::WAITFG;
    } else if n != -1 {
        log_debug(&format!(
            "{}bg is {}",
            who,
            crate::screen::colour::tostring(n)
        ));
        *bg = n;
        tty.flags &= !tf::WAITBG;
    }
    P::Yes(size)
}

/// OSC 4, a palette colour (tty_keys_palette).
fn palette(core: &mut Core, c: ClientId, buf: &[u8]) -> P {
    let (size, tmp) = match osc_body(buf, b"\x1b]4;") {
        Ok(v) => v,
        Err(p) => return p,
    };
    if tmp.is_empty() {
        return P::Yes(size);
    }
    // The index.
    let (idx, used) = leading_number(tmp);
    if used == 0 || tmp.get(used) != Some(&b';') {
        return P::No;
    }
    if idx > 255 {
        return P::No;
    }
    let colour = crate::screen::colour::parse_x11(&String::from_utf8_lossy(&tmp[used + 1..]));
    if colour == -1 {
        return P::Yes(size);
    }
    seams::input_request_palette_reply(core, c, idx as u32, colour);
    P::Yes(size)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn the_tree_finds_keys_and_prefixes() {
        let mut t = KeyTree::default();
        t.add(b"\x1b[A", KEYC_UP);
        t.add(b"\x1b[1;5A", KEYC_UP | KEYC_CTRL);
        t.add(b"\x1bOA", KEYC_UP | KEYC_CURSOR);
        let (n, size) = t.find(b"\x1b[A");
        assert_eq!(t.nodes[n.unwrap()].key, KEYC_UP);
        assert_eq!(size, 3);
        // A prefix reaches a node that is no key yet.
        let (n, size) = t.find(b"\x1b[1");
        assert_eq!(t.nodes[n.unwrap()].key, KEYC_UNKNOWN);
        assert_eq!(size, 3);
        // A key with nothing after it ends the search early.
        let (n, size) = t.find(b"\x1bOAxyz");
        assert_eq!(t.nodes[n.unwrap()].key, KEYC_UP | KEYC_CURSOR);
        assert_eq!(size, 3);
        assert_eq!(t.find(b"\x1b[Z").0, None);
        // Replacing a key.
        t.add(b"\x1b[A", KEYC_DOWN);
        assert_eq!(t.nodes[t.find(b"\x1b[A").0.unwrap()].key, KEYC_DOWN);
    }

    fn tty() -> Tty {
        let mut t = Tty::new(ClientId(1));
        t.term = Some(super::super::term::Term::create_cells());
        build(
            &mut t,
            &[(0, "\x1b[99~".to_string()), (1, "\x1b[9".to_string())],
        );
        t
    }

    #[test]
    fn keys_are_looked_up_as_the_c_did() {
        let t = tty();
        assert_eq!(
            next1(&t, "c", b"\x1b[1;5A", false),
            (0, KEYC_UP | KEYC_CTRL, 6)
        );
        assert_eq!(next1(&t, "c", b"\x1b[1;3D", false), (0, KEYC_LEFT | M, 6));
        assert_eq!(
            next1(&t, "c", b"\x1b[200~", false),
            (0, KEYC_PASTE_START | KEYC_IMPLIED_META, 6)
        );
        assert_eq!(next1(&t, "c", b"\x1b[99~", false), (0, KEYC_USER, 5));
        // A key that starts a longer one is partial until expired; a prefix that is no key is
        // none here (the reply parsers before it say partial for those).
        assert_eq!(next1(&t, "c", b"\x1b[9", false).0, 1);
        assert_eq!(next1(&t, "c", b"\x1b[9", true), (0, KEYC_USER + 1, 3));
        assert_eq!(next1(&t, "c", b"\x1b[1;", false).0, -1);
        assert_eq!(next1(&t, "c", b"\x1b", false).0, -1);
        // UTF-8.
        assert_eq!(next1(&t, "c", "é".as_bytes(), false).0, 0);
        assert_eq!(next1(&t, "c", &"é".as_bytes()[..1], false).0, 1);
        assert_eq!(next1(&t, "c", &"é".as_bytes()[..1], true).0, -1);
        assert_eq!(next1(&t, "c", b"a", false).0, -1);
    }

    #[test]
    fn extended_keys_take_their_modifiers() {
        let t = tty();
        assert_eq!(
            extended_key(&t, "c", b"\x1b[97;5u"),
            (P::Yes(7), b'a' as u64 | KEYC_CTRL)
        );
        assert_eq!(extended_key(&t, "c", b"\x1b[27u"), (P::Yes(5), 27));
        assert_eq!(
            extended_key(&t, "c", b"\x1b[27;5;105~"),
            (P::Yes(11), b'i' as u64 | KEYC_CTRL)
        );
        // Shift alone on a printable is lost; S-Tab is BTab.
        assert_eq!(
            extended_key(&t, "c", b"\x1b[65;2u"),
            (P::Yes(7), b'A' as u64)
        );
        assert_eq!(extended_key(&t, "c", b"\x1b[9;2u"), (P::Yes(6), KEYC_BTAB));
        // The kitty keypad, and a key with no name dropped.
        assert_eq!(
            extended_key(&t, "c", b"\x1b[57414u"),
            (P::Yes(8), KEYC_KP_ENTER | KEYC_KEYPAD)
        );
        assert_eq!(
            extended_key(&t, "c", b"\x1b[57376u"),
            (P::Yes(8), KEYC_UNKNOWN)
        );
        assert_eq!(
            extended_key(&t, "c", b"\x1b[127u"),
            (P::Yes(6), KEYC_BSPACE)
        );
        assert_eq!(extended_key(&t, "c", b"\x1b[97;"), (P::Partial, 0));
        assert_eq!(extended_key(&t, "c", b"\x1b[97;u").0, P::No);
        assert_eq!(extended_key(&t, "c", b"\x1bOA").0, P::No);
    }

    #[test]
    fn replies_are_recognised_by_their_start() {
        assert!(reply_start(b"\x1b[?64;4c"));
        assert!(reply_start(b"\x1bP>|"));
        assert!(reply_start(b"\x1b[4;12;"));
        assert!(!reply_start(b"\x1b[4;12"));
        assert!(!reply_start(b"\x1b[1;5A"));
        let mut t = Tty::new(ClientId(1));
        assert_eq!(reply_tail(&t, b"0t"), 0);
        super::super::exchanged(&mut t);
        assert_eq!(reply_tail(&t, b"0t"), 2);
        assert_eq!(reply_tail(&t, b"2\x1b\\x"), 3);
        assert_eq!(reply_tail(&t, b"hello"), 0);
    }

    #[test]
    fn colours_and_bodies() {
        let mut t = Tty::new(ClientId(1));
        let (mut fg, mut bg) = (-1, -1);
        t.flags |= tf::WAITBG;
        let r = colours(
            &mut t,
            None,
            b"\x1b]11;rgb:0000/0000/0000\x1b\\",
            &mut fg,
            &mut bg,
        );
        assert_eq!(r, P::Yes(25));
        assert_ne!(bg, -1);
        assert_eq!(t.flags & tf::WAITBG, 0);
        assert_eq!(
            colours(&mut t, None, b"\x1b]11;rgb:00", &mut fg, &mut bg),
            P::Partial
        );
        assert_eq!(
            colours(&mut t, None, b"\x1b]12;x\x07", &mut fg, &mut bg),
            P::No
        );
        assert_eq!(
            da_body(b"\x1b[?64;4;21c", b"\x1b[?"),
            Ok((11, &b"64;4;21"[..]))
        );
        assert_eq!(da_body(b"\x1b[?64;4", b"\x1b[?"), Err(P::Partial));
        assert_eq!(da_numbers(b"64;x;300"), vec![64, 0, 44]);
    }

    #[test]
    fn base64_as_b64_pton() {
        assert_eq!(b64_decode(b"aGVsbG8=").unwrap(), b"hello");
        assert_eq!(b64_decode(b"aGVs bG8h").unwrap(), b"hello!");
        assert_eq!(b64_decode(b"aGk=").unwrap(), b"hi");
        assert_eq!(b64_decode(b"aGl="), None);
        assert_eq!(b64_decode(b"aGk"), None);
        assert_eq!(b64_decode(b"a=").as_deref(), None);
        assert_eq!(b64_decode(b"a*"), None);
    }
}
