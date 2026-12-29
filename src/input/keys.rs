//! Keys and mouse to a program (input-keys.c), as the pane's modes ask: application cursor
//! and keypad keys, bracketed paste, extended keys (modifyOtherKeys 1 and 2, in xterm's or
//! the CSI u form), and mouse modes 1000/1002/1003 with the 1005 and 1006 encodings.

use crate::keys::Mouse;
use crate::screen::{
    mode, SCREEN_CURSOR_BAR, SCREEN_CURSOR_BLOCK, SCREEN_CURSOR_DEFAULT, SCREEN_CURSOR_UNDERLINE,
    SIXEL_COLOUR_REGISTERS,
};
use ordos_platform::keys::*;
use std::collections::BTreeMap;
use std::sync::OnceLock;

/// What encoding a key asks of the rest of the world.
pub trait KeyEnv {
    /// options_get_number(global_options, name): backspace, extended-keys-format.
    fn global_option(&self, name: &str) -> i64;
    /// utf8_to_data: the bytes of a Unicode key (a packed utf8_char, S1's).
    fn unicode_bytes(&self, uc: u32) -> Vec<u8>;
}

/// The keys with fixed sequences (input_key_defaults). A key with KEYC_BUILD_MODIFIERS
/// stands for its seven modified forms, `_` replaced by the modifier's number.
const DEFAULTS: &[(u64, &str)] = &[
    // Paste keys.
    (KEYC_PASTE_START, "\x1b[200~"),
    (KEYC_PASTE_START | KEYC_IMPLIED_META, "\x1b[200~"),
    (KEYC_PASTE_END, "\x1b[201~"),
    (KEYC_PASTE_END | KEYC_IMPLIED_META, "\x1b[201~"),
    // Function keys.
    (KEYC_F1, "\x1bOP"),
    (KEYC_F2, "\x1bOQ"),
    (KEYC_F3, "\x1bOR"),
    (KEYC_F4, "\x1bOS"),
    (KEYC_F5, "\x1b[15~"),
    (KEYC_F6, "\x1b[17~"),
    (KEYC_F7, "\x1b[18~"),
    (KEYC_F8, "\x1b[19~"),
    (KEYC_F9, "\x1b[20~"),
    (KEYC_F10, "\x1b[21~"),
    (KEYC_F11, "\x1b[23~"),
    (KEYC_F12, "\x1b[24~"),
    (KEYC_IC, "\x1b[2~"),
    (KEYC_DC, "\x1b[3~"),
    (KEYC_HOME, "\x1b[1~"),
    (KEYC_END, "\x1b[4~"),
    (KEYC_NPAGE, "\x1b[6~"),
    (KEYC_PPAGE, "\x1b[5~"),
    (KEYC_BTAB, "\x1b[Z"),
    // Arrow keys.
    (KEYC_UP | KEYC_CURSOR, "\x1bOA"),
    (KEYC_DOWN | KEYC_CURSOR, "\x1bOB"),
    (KEYC_RIGHT | KEYC_CURSOR, "\x1bOC"),
    (KEYC_LEFT | KEYC_CURSOR, "\x1bOD"),
    (KEYC_UP, "\x1b[A"),
    (KEYC_DOWN, "\x1b[B"),
    (KEYC_RIGHT, "\x1b[C"),
    (KEYC_LEFT, "\x1b[D"),
    // Keypad keys.
    (KEYC_KP_SLASH | KEYC_KEYPAD, "\x1bOo"),
    (KEYC_KP_STAR | KEYC_KEYPAD, "\x1bOj"),
    (KEYC_KP_MINUS | KEYC_KEYPAD, "\x1bOm"),
    (KEYC_KP_SEVEN | KEYC_KEYPAD, "\x1bOw"),
    (KEYC_KP_EIGHT | KEYC_KEYPAD, "\x1bOx"),
    (KEYC_KP_NINE | KEYC_KEYPAD, "\x1bOy"),
    (KEYC_KP_PLUS | KEYC_KEYPAD, "\x1bOk"),
    (KEYC_KP_FOUR | KEYC_KEYPAD, "\x1bOt"),
    (KEYC_KP_FIVE | KEYC_KEYPAD, "\x1bOu"),
    (KEYC_KP_SIX | KEYC_KEYPAD, "\x1bOv"),
    (KEYC_KP_ONE | KEYC_KEYPAD, "\x1bOq"),
    (KEYC_KP_TWO | KEYC_KEYPAD, "\x1bOr"),
    (KEYC_KP_THREE | KEYC_KEYPAD, "\x1bOs"),
    (KEYC_KP_ENTER | KEYC_KEYPAD, "\x1bOM"),
    (KEYC_KP_ZERO | KEYC_KEYPAD, "\x1bOp"),
    (KEYC_KP_PERIOD | KEYC_KEYPAD, "\x1bOn"),
    (KEYC_KP_SLASH, "/"),
    (KEYC_KP_STAR, "*"),
    (KEYC_KP_MINUS, "-"),
    (KEYC_KP_SEVEN, "7"),
    (KEYC_KP_EIGHT, "8"),
    (KEYC_KP_NINE, "9"),
    (KEYC_KP_PLUS, "+"),
    (KEYC_KP_FOUR, "4"),
    (KEYC_KP_FIVE, "5"),
    (KEYC_KP_SIX, "6"),
    (KEYC_KP_ONE, "1"),
    (KEYC_KP_TWO, "2"),
    (KEYC_KP_THREE, "3"),
    (KEYC_KP_ENTER, "\r"),
    (KEYC_KP_ZERO, "0"),
    (KEYC_KP_PERIOD, "."),
    // Keys with an embedded modifier.
    (KEYC_F1 | KEYC_BUILD_MODIFIERS, "\x1b[1;_P"),
    (KEYC_F2 | KEYC_BUILD_MODIFIERS, "\x1b[1;_Q"),
    (KEYC_F3 | KEYC_BUILD_MODIFIERS, "\x1b[1;_R"),
    (KEYC_F4 | KEYC_BUILD_MODIFIERS, "\x1b[1;_S"),
    (KEYC_F5 | KEYC_BUILD_MODIFIERS, "\x1b[15;_~"),
    (KEYC_F6 | KEYC_BUILD_MODIFIERS, "\x1b[17;_~"),
    (KEYC_F7 | KEYC_BUILD_MODIFIERS, "\x1b[18;_~"),
    (KEYC_F8 | KEYC_BUILD_MODIFIERS, "\x1b[19;_~"),
    (KEYC_F9 | KEYC_BUILD_MODIFIERS, "\x1b[20;_~"),
    (KEYC_F10 | KEYC_BUILD_MODIFIERS, "\x1b[21;_~"),
    (KEYC_F11 | KEYC_BUILD_MODIFIERS, "\x1b[23;_~"),
    (KEYC_F12 | KEYC_BUILD_MODIFIERS, "\x1b[24;_~"),
    (KEYC_UP | KEYC_BUILD_MODIFIERS, "\x1b[1;_A"),
    (KEYC_DOWN | KEYC_BUILD_MODIFIERS, "\x1b[1;_B"),
    (KEYC_RIGHT | KEYC_BUILD_MODIFIERS, "\x1b[1;_C"),
    (KEYC_LEFT | KEYC_BUILD_MODIFIERS, "\x1b[1;_D"),
    (KEYC_HOME | KEYC_BUILD_MODIFIERS, "\x1b[1;_H"),
    (KEYC_END | KEYC_BUILD_MODIFIERS, "\x1b[1;_F"),
    (KEYC_PPAGE | KEYC_BUILD_MODIFIERS, "\x1b[5;_~"),
    (KEYC_NPAGE | KEYC_BUILD_MODIFIERS, "\x1b[6;_~"),
    (KEYC_IC | KEYC_BUILD_MODIFIERS, "\x1b[2;_~"),
    (KEYC_DC | KEYC_BUILD_MODIFIERS, "\x1b[3;_~"),
];

/// input_key_modifiers: the modifiers each xterm modifier number (2 to 8) means.
const MODIFIERS: [u64; 9] = [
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

/// input_key_build: the key tree, built once.
fn tree() -> &'static BTreeMap<u64, String> {
    static TREE: OnceLock<BTreeMap<u64, String>> = OnceLock::new();
    TREE.get_or_init(|| {
        let mut tree = BTreeMap::new();
        for &(key, data) in DEFAULTS {
            if key & KEYC_BUILD_MODIFIERS == 0 {
                // RB_INSERT keeps the first of two equal keys.
                tree.entry(key).or_insert_with(|| data.to_string());
                continue;
            }
            for (j, modifiers) in MODIFIERS.iter().enumerate().skip(2) {
                let base = key & !KEYC_BUILD_MODIFIERS;
                let digit = char::from(b'0' + j as u8).to_string();
                tree.entry(base | modifiers)
                    .or_insert_with(|| data.replacen('_', &digit, 1));
            }
        }
        tree
    })
}

/// input_key_extended: a modified key as CSI 27 ; m ; k ~ (extended-keys-format xterm) or
/// CSI k ; m u (csi-u).
fn key_extended(env: &dyn KeyEnv, out: &mut Vec<u8>, key: u64) -> Result<(), ()> {
    let modifier = match key & KEYC_MASK_MODIFIERS {
        m if m == KEYC_SHIFT => '2',
        m if m == KEYC_META => '3',
        m if m == KEYC_SHIFT | KEYC_META => '4',
        m if m == KEYC_CTRL => '5',
        m if m == KEYC_SHIFT | KEYC_CTRL => '6',
        m if m == KEYC_META | KEYC_CTRL => '7',
        m if m == KEYC_SHIFT | KEYC_META | KEYC_CTRL => '8',
        _ => return Err(()),
    };

    let k = if KeyCode(key).is_unicode() {
        let bytes = env.unicode_bytes((key & KEYC_MASK_KEY) as u32);
        let c = std::str::from_utf8(&bytes)
            .ok()
            .and_then(|s| s.chars().next())
            .ok_or(())?;
        c as u64
    } else {
        key & KEYC_MASK_KEY
    };

    let text = if env.global_option("extended-keys-format") == 1 {
        format!("\x1b[27;{modifier};{k}~")
    } else {
        format!("\x1b[{k};{modifier}u")
    };
    out.extend_from_slice(text.as_bytes());
    Ok(())
}

/// input_key_vt10x: the standard mode, Ctrl+key as a C0 control (a few as printable
/// characters, as the terminals in museums did), Meta as a leading Escape.
fn key_vt10x(env: &dyn KeyEnv, out: &mut Vec<u8>, mut key: u64) -> Result<(), ()> {
    const STANDARD_MAP: [&[u8]; 2] = [
        b"1!9(0)=+;:'\",<.>/-8? 2",
        b"119900=+;;'',,..\x1f\x1f\x7f\x7f\0\0",
    ];

    if key & KEYC_META != 0 {
        out.push(0x1b);
    }

    // Standard mode has no way to give a Unicode key's modifiers, so they go.
    if KeyCode(key).is_unicode() {
        out.extend_from_slice(&env.unicode_bytes(key as u32));
        return Ok(());
    }

    // Tab, CR and LF aren't taken by the C0 mapping.
    let onlykey = key & KEYC_MASK_KEY;
    if onlykey == b'\r' as u64 || onlykey == b'\n' as u64 || onlykey == b'\t' as u64 {
        key &= !KEYC_CTRL;
    }

    // Ctrl+key to a C0 control, except some, remapped to printable ASCII. Shift needs
    // nothing: no terminal sends the base key with Shift, only the shifted key.
    if key & KEYC_CTRL != 0 {
        // strchr takes the key as a char, so only its low byte counts, and NUL finds the
        // map's end, whose counterpart is NUL.
        let c = onlykey as u8;
        let p = if c == 0 {
            Some(STANDARD_MAP[0].len())
        } else {
            STANDARD_MAP[0].iter().position(|&m| m == c)
        };
        if let Some(p) = p {
            key = STANDARD_MAP[1].get(p).copied().unwrap_or(0) as u64;
        } else if (b'3' as u64..=b'7' as u64).contains(&onlykey) {
            key = onlykey - 0x18;
        } else if (b'@' as u64..=b'~' as u64).contains(&onlykey) {
            key = onlykey & 0x1f;
        } else {
            return Err(());
        }
    }

    out.push((key & 0x7f) as u8);
    Ok(())
}

/// input_key_mode1: the keys modifyOtherKeys 1 still sends in the standard mode.
fn key_mode1(env: &dyn KeyEnv, out: &mut Vec<u8>, key: u64) -> Result<(), ()> {
    // A plain or shifted key with Meta.
    if key & (KEYC_CTRL | KEYC_META) == KEYC_META {
        return key_vt10x(env, out, key);
    }

    // As https://invisible-island.net/xterm/modified-keys-us-pc105.html has it.
    let onlykey = key & KEYC_MASK_KEY;
    if key & KEYC_CTRL != 0
        && (onlykey == b' ' as u64
            || onlykey == b'/' as u64
            || onlykey == b'@' as u64
            || onlykey == b'^' as u64
            || (b'2' as u64..=b'8' as u64).contains(&onlykey)
            || (b'@' as u64..=b'~' as u64).contains(&onlykey))
    {
        return key_vt10x(env, out, key);
    }
    Err(())
}

/// input_key: the bytes a key sends to a program whose screen has `mode`. Bytes may be
/// written before an Err (Meta's Escape, as input.c wrote them).
pub fn input_key(mode: u32, env: &dyn KeyEnv, out: &mut Vec<u8>, key: KeyCode) -> Result<(), ()> {
    let mut key = key.0;

    // Mouse keys need a pane.
    if KeyCode(key).is_mouse() {
        return Ok(());
    }

    // Literal keys go as themselves (eight bits at most).
    if key & KEYC_LITERAL != 0 {
        out.push(key as u8);
        return Ok(());
    }

    // Backspace is what the backspace option says.
    if key & KEYC_MASK_KEY == KEYC_BSPACE {
        let mut newkey = env.global_option("backspace") as u64;
        if key & KEYC_MASK_MODIFIERS == 0 {
            let mut byte = None;
            if newkey & KEYC_MASK_MODIFIERS == 0 {
                byte = Some(newkey as u8);
            } else if newkey & KEYC_MASK_MODIFIERS == KEYC_CTRL {
                newkey &= KEYC_MASK_KEY;
                if newkey == b'?' as u64 {
                    byte = Some(0x7f);
                } else if (b'@' as u64..=b'_' as u64).contains(&newkey) {
                    byte = Some((newkey - 0x40) as u8);
                } else if (b'a' as u64..=b'z' as u64).contains(&newkey) {
                    byte = Some((newkey - 0x60) as u8);
                }
            }
            // 255 was input-keys.c's "none".
            if let Some(b) = byte.filter(|&b| b != 255) {
                out.push(b);
            }
            return Ok(());
        }
        key = newkey | (key & (KEYC_MASK_FLAGS | KEYC_MASK_MODIFIERS));
    }

    // Backtab: Shift+Tab in xterm's extended mode, else no modifiers.
    if key & KEYC_MASK_KEY == KEYC_BTAB {
        if mode & mode::KEYS_EXTENDED_2 != 0 {
            key = 0x09 | (key & !KEYC_MASK_KEY) | KEYC_SHIFT;
        } else {
            key &= !KEYC_MASK_MODIFIERS;
        }
    }

    // A 7-bit key that isn't a C0 control the keyboard can't type, or a Unicode key, with
    // no modifiers.
    if key & !KEYC_MASK_KEY == 0 {
        if key == C0_HT || key == C0_CR || key == C0_ESC || (0x20..=0x7f).contains(&key) {
            out.push(key as u8);
            return Ok(());
        }
        if KeyCode(key).is_unicode() {
            out.extend_from_slice(&env.unicode_bytes(key as u32));
            return Ok(());
        }
    }

    // The VT10x keys, in application keypad or cursor mode only when the pane is.
    if mode & mode::KKEYPAD == 0 {
        key &= !KEYC_KEYPAD;
    }
    if mode & mode::KCURSOR == 0 {
        key &= !KEYC_CURSOR;
    }
    let tree = tree();
    let mut ike = tree.get(&key);
    if ike.is_none() && key & KEYC_META != 0 && key & KEYC_IMPLIED_META == 0 {
        ike = tree.get(&(key & !KEYC_META));
    }
    if ike.is_none() && key & KEYC_CURSOR != 0 {
        ike = tree.get(&(key & !KEYC_CURSOR));
    }
    if ike.is_none() && key & KEYC_KEYPAD != 0 {
        ike = tree.get(&(key & !KEYC_KEYPAD));
    }
    if let Some(data) = ike {
        if KeyCode(key).is_paste() && mode & mode::BRACKETPASTE == 0 {
            return Ok(());
        }
        if key & KEYC_META != 0 && key & KEYC_IMPLIED_META == 0 {
            out.push(0x1b);
        }
        out.extend_from_slice(data.as_bytes());
        return Ok(());
    }

    // The world's own key codes go nowhere.
    if (KEYC_BASE..KEYC_BASE_END).contains(&key) || (KEYC_USER..KEYC_USER_END).contains(&key) {
        return Ok(());
    }

    // No fixed sequence: an extended key as the pane's mode asks. Something that can't be
    // typed (Ctrl+Shift+2 rather than Ctrl+Shift+@) may come out wrong.
    match mode & mode::EXTENDED_KEY_MODES {
        // Every modified key in the extended form.
        mode::KEYS_EXTENDED_2 => key_extended(env, out, key),
        // Some still in the standard form, for programs that don't know extended keys.
        mode::KEYS_EXTENDED => {
            if key_mode1(env, out, key).is_err() {
                key_extended(env, out, key)
            } else {
                Ok(())
            }
        }
        _ => key_vt10x(env, out, key),
    }
}

/// MOUSE_PARAM_*: the X10 encoding's offsets and limits.
const MOUSE_PARAM_MAX: u32 = 0xff;
const MOUSE_PARAM_UTF8_MAX: u32 = 0x7ff;
const MOUSE_PARAM_BTN_OFF: u32 = 0x20;
const MOUSE_PARAM_POS_OFF: u32 = 0x21;

fn mouse_drag(b: u32) -> bool {
    b & 32 != 0
}
fn mouse_release(b: u32) -> bool {
    b & 195 == 3
}

/// input_key_split2: a character as at most two UTF-8 bytes (mode 1005).
fn split2(c: u32, out: &mut Vec<u8>) {
    if c > 0x7f {
        out.push(((c >> 6) | 0xc0) as u8);
        out.push(((c & 0x3f) | 0x80) as u8);
    } else {
        out.push(c as u8);
    }
}

/// input_key_get_mouse: a mouse event at (x, y) in the pane as the program's mouse mode
/// encodes it, or None when the mode doesn't want it.
pub fn input_key_get_mouse(mode: u32, m: &Mouse, x: u32, y: u32) -> Option<Vec<u8>> {
    // Motion only in button or all mode, and nothing without a mouse mode.
    if mouse_drag(m.b) && mode & mode::MOTION_MOUSE_MODES == 0 {
        return None;
    }
    if mode & mode::ALL_MOUSE_MODES == 0 {
        return None;
    }

    // A release, unless in all mode: SGR says it in its final byte; otherwise the last
    // event was a release too.
    if m.sgr_type != ' ' as u32 {
        if mouse_drag(m.sgr_b) && mouse_release(m.sgr_b) && mode & mode::MOUSE_ALL == 0 {
            return None;
        }
    } else if mouse_drag(m.b)
        && mouse_release(m.b)
        && mouse_release(m.lb)
        && mode & mode::MOUSE_ALL == 0
    {
        return None;
    }

    // SGR (1006) only when the program asked and the terminal sent it (an old release can't
    // say which button); else UTF-8 (1005) if asked, else X10.
    let mut buf = Vec::with_capacity(16);
    if m.sgr_type != ' ' as u32 && mode & mode::MOUSE_SGR != 0 {
        buf.extend_from_slice(
            format!(
                "\x1b[<{};{};{}{}",
                m.sgr_b,
                x + 1,
                y + 1,
                char::from_u32(m.sgr_type).unwrap_or(' ')
            )
            .as_bytes(),
        );
    } else if mode & mode::MOUSE_UTF8 != 0 {
        if m.b > MOUSE_PARAM_UTF8_MAX - MOUSE_PARAM_BTN_OFF
            || x > MOUSE_PARAM_UTF8_MAX - MOUSE_PARAM_POS_OFF
            || y > MOUSE_PARAM_UTF8_MAX - MOUSE_PARAM_POS_OFF
        {
            return None;
        }
        buf.extend_from_slice(b"\x1b[M");
        split2(m.b + MOUSE_PARAM_BTN_OFF, &mut buf);
        split2(x + MOUSE_PARAM_POS_OFF, &mut buf);
        split2(y + MOUSE_PARAM_POS_OFF, &mut buf);
    } else {
        if m.b + MOUSE_PARAM_BTN_OFF > MOUSE_PARAM_MAX {
            return None;
        }
        buf.extend_from_slice(b"\x1b[M");
        buf.push((m.b + MOUSE_PARAM_BTN_OFF) as u8);
        // Positions past what X10 can carry are held at its last.
        buf.push(x.saturating_add(MOUSE_PARAM_POS_OFF).min(MOUSE_PARAM_MAX) as u8);
        buf.push(y.saturating_add(MOUSE_PARAM_POS_OFF).min(MOUSE_PARAM_MAX) as u8);
    }
    Some(buf)
}

/// input_key_mouse: a mouse event for a pane, if it has a mouse mode and is visible and the
/// event is inside it; `at` is cmd_mouse_at's position in the pane (None outside).
pub fn input_key_mouse(
    mode: u32,
    m: &Mouse,
    at: Option<(u32, u32)>,
    visible: bool,
) -> Option<Vec<u8>> {
    if m.ignore || mode & mode::ALL_MOUSE_MODES == 0 {
        return None;
    }
    let (x, y) = at?;
    if !visible {
        return None;
    }
    input_key_get_mouse(mode, m, x, y)
}
