//! Keys (S5): names (key-string.c), the event a binding runs with, bindings and handlers.

pub mod bindings;
pub mod code;
pub mod handlers;

pub use ordos_platform::keys::KeyCode;

use ordos_platform::keys::*;

/// A key or mouse event as the client delivered it (struct key_event, struct mouse_event).
#[derive(Clone, Debug)]
pub struct KeyEvent {
    pub key: KeyCode,
    pub mouse: Option<Mouse>,
}

impl KeyEvent {
    /// A key with no mouse event.
    pub fn of_key(key: KeyCode) -> KeyEvent {
        KeyEvent { key, mouse: None }
    }
}

/// A mouse event as the client read it (struct mouse_event), every field the C keeps: the
/// position now (x, y, b), the last (lx, ly, lb) and the offset (ox, oy) it was read at, what
/// it is over by number, and the SGR report (sgr_type, sgr_b) input-keys.c re-encodes.
#[derive(Clone, Copy, Debug, Default)]
pub struct Mouse {
    pub valid: bool,
    pub ignore: bool,
    pub x: u32,
    pub y: u32,
    pub b: u32,
    pub lx: u32,
    pub ly: u32,
    pub lb: u32,
    pub ox: u32,
    pub oy: u32,
    /// The status line row it is on (statusat), and how many there are.
    pub status_at: Option<u32>,
    pub status_lines: u32,
    pub session: Option<crate::ids::SessionId>,
    pub tab: Option<crate::ids::TabId>,
    pub pane: Option<crate::ids::PaneId>,
    pub sgr_type: u32,
    pub sgr_b: u32,
}

/// The names keys are known by (key_string_table), in the table's order: a key prints as the
/// first name it has here.
static NAMES: &[(&str, u64)] = &[
    ("F1", KEYC_F1 | KEYC_IMPLIED_META),
    ("F2", KEYC_F2 | KEYC_IMPLIED_META),
    ("F3", KEYC_F3 | KEYC_IMPLIED_META),
    ("F4", KEYC_F4 | KEYC_IMPLIED_META),
    ("F5", KEYC_F5 | KEYC_IMPLIED_META),
    ("F6", KEYC_F6 | KEYC_IMPLIED_META),
    ("F7", KEYC_F7 | KEYC_IMPLIED_META),
    ("F8", KEYC_F8 | KEYC_IMPLIED_META),
    ("F9", KEYC_F9 | KEYC_IMPLIED_META),
    ("F10", KEYC_F10 | KEYC_IMPLIED_META),
    ("F11", KEYC_F11 | KEYC_IMPLIED_META),
    ("F12", KEYC_F12 | KEYC_IMPLIED_META),
    ("IC", KEYC_IC | KEYC_IMPLIED_META),
    ("Insert", KEYC_IC | KEYC_IMPLIED_META),
    ("DC", KEYC_DC | KEYC_IMPLIED_META),
    ("Delete", KEYC_DC | KEYC_IMPLIED_META),
    ("Home", KEYC_HOME | KEYC_IMPLIED_META),
    ("End", KEYC_END | KEYC_IMPLIED_META),
    ("NPage", KEYC_NPAGE | KEYC_IMPLIED_META),
    ("PageDown", KEYC_NPAGE | KEYC_IMPLIED_META),
    ("PgDn", KEYC_NPAGE | KEYC_IMPLIED_META),
    ("PPage", KEYC_PPAGE | KEYC_IMPLIED_META),
    ("PageUp", KEYC_PPAGE | KEYC_IMPLIED_META),
    ("PgUp", KEYC_PPAGE | KEYC_IMPLIED_META),
    ("BTab", KEYC_BTAB),
    ("Win", KEYC_WIN),
    ("Space", b' ' as u64),
    ("BSpace", KEYC_BSPACE),
    // C0 control characters other than Tab, Enter and Escape are never keys, but are named
    // so one shows in a log.
    ("[NUL]", 0x00),
    ("[SOH]", 0x01),
    ("[STX]", 0x02),
    ("[ETX]", 0x03),
    ("[EOT]", 0x04),
    ("[ENQ]", 0x05),
    ("[ASC]", 0x06),
    ("[BEL]", 0x07),
    ("[BS]", 0x08),
    ("Tab", 0x09),
    ("[LF]", 0x0a),
    ("[VT]", 0x0b),
    ("[FF]", 0x0c),
    ("Enter", 0x0d),
    ("[SO]", 0x0e),
    ("[SI]", 0x0f),
    ("[DLE]", 0x10),
    ("[DC1]", 0x11),
    ("[DC2]", 0x12),
    ("[DC3]", 0x13),
    ("[DC4]", 0x14),
    ("[NAK]", 0x15),
    ("[SYN]", 0x16),
    ("[ETB]", 0x17),
    ("[CAN]", 0x18),
    ("[EM]", 0x19),
    ("[SUB]", 0x1a),
    ("Escape", 0x1b),
    ("[FS]", 0x1c),
    ("[GS]", 0x1d),
    ("[RS]", 0x1e),
    ("[US]", 0x1f),
    ("Up", KEYC_UP | KEYC_CURSOR | KEYC_IMPLIED_META),
    ("Down", KEYC_DOWN | KEYC_CURSOR | KEYC_IMPLIED_META),
    ("Left", KEYC_LEFT | KEYC_CURSOR | KEYC_IMPLIED_META),
    ("Right", KEYC_RIGHT | KEYC_CURSOR | KEYC_IMPLIED_META),
    ("KP/", KEYC_KP_SLASH | KEYC_KEYPAD),
    ("KP*", KEYC_KP_STAR | KEYC_KEYPAD),
    ("KP-", KEYC_KP_MINUS | KEYC_KEYPAD),
    ("KP7", KEYC_KP_SEVEN | KEYC_KEYPAD),
    ("KP8", KEYC_KP_EIGHT | KEYC_KEYPAD),
    ("KP9", KEYC_KP_NINE | KEYC_KEYPAD),
    ("KP+", KEYC_KP_PLUS | KEYC_KEYPAD),
    ("KP4", KEYC_KP_FOUR | KEYC_KEYPAD),
    ("KP5", KEYC_KP_FIVE | KEYC_KEYPAD),
    ("KP6", KEYC_KP_SIX | KEYC_KEYPAD),
    ("KP1", KEYC_KP_ONE | KEYC_KEYPAD),
    ("KP2", KEYC_KP_TWO | KEYC_KEYPAD),
    ("KP3", KEYC_KP_THREE | KEYC_KEYPAD),
    ("KPEnter", KEYC_KP_ENTER | KEYC_KEYPAD),
    ("KP0", KEYC_KP_ZERO | KEYC_KEYPAD),
    ("KP.", KEYC_KP_PERIOD | KEYC_KEYPAD),
];

/// A name in the table, or a mouse key's (the table's KEYC_MOUSE_STRING rows), or UserN.
fn search_table(name: &str) -> u64 {
    if let Some((_, key)) = NAMES.iter().find(|(n, _)| n.eq_ignore_ascii_case(name)) {
        return *key;
    }
    if let Some((_, key)) = MOUSE_KEY_NAMES
        .iter()
        .find(|(n, _)| n.eq_ignore_ascii_case(name))
    {
        return *key;
    }
    // sscanf("User%u"): the digits after it, anything after them ignored.
    if let Some(rest) = name.strip_prefix("User") {
        if let Some(n) = scan_unsigned(rest, 10) {
            if n < KEYC_NUSER {
                return KEYC_USER + n;
            }
        }
    }
    KEYC_UNKNOWN
}

/// sscanf's %u or %x: leading white space, an optional sign, then the longest run of digits;
/// None with no digits. A minus wraps, as C's does (to a number too large for any table).
fn scan_unsigned(s: &str, radix: u32) -> Option<u64> {
    let s = s.trim_start_matches([' ', '\t', '\n', '\r', '\x0b', '\x0c']);
    let (negative, s) = match s.as_bytes().first() {
        Some(b'-') => (true, &s[1..]),
        Some(b'+') => (false, &s[1..]),
        _ => (false, s),
    };
    let s = if radix == 16 {
        s.strip_prefix("0x")
            .or_else(|| s.strip_prefix("0X"))
            .unwrap_or(s)
    } else {
        s
    };
    let digits = s.chars().take_while(|c| c.is_digit(radix)).count();
    if digits == 0 {
        return None;
    }
    let n = u64::from_str_radix(&s[..digits], radix)
        .unwrap_or(u64::MAX)
        .min(u32::MAX as u64);
    Some(if negative {
        (u32::MAX as u64 + 1 - n) & u32::MAX as u64
    } else {
        n
    })
}

/// Modifiers at the start of a name (C-, M-, S-, W-, either case); None for another letter
/// before a dash.
fn get_modifiers(name: &mut &str) -> Option<u64> {
    let mut modifiers = 0;
    loop {
        let b = name.as_bytes();
        if b.is_empty() || b.get(1) != Some(&b'-') {
            return Some(modifiers);
        }
        modifiers |= match b[0] {
            b'C' | b'c' => KEYC_CTRL,
            b'M' | b'm' => KEYC_META,
            b'S' | b's' => KEYC_SHIFT,
            b'W' | b'w' => KEYC_SUPER,
            _ => return None,
        };
        *name = &name[2..];
    }
}

/// The key a name is (key_string_lookup_string): `None` is [`KEYC_NONE`], an unknown name is
/// None.
pub fn key_from_name(name: &str) -> Option<KeyCode> {
    let key = lookup_string(name);
    (key != KEYC_UNKNOWN).then_some(KeyCode(key))
}

/// key_string_lookup_string, [`KEYC_UNKNOWN`] and all.
pub fn lookup_string(name: &str) -> u64 {
    if name.eq_ignore_ascii_case("None") {
        return KEYC_NONE;
    }
    if name.eq_ignore_ascii_case("Any") {
        return KEYC_ANY;
    }

    // A hexadecimal value.
    if let Some(hex) = name.strip_prefix("0x") {
        let Some(u) = scan_unsigned(hex, 16) else {
            return KEYC_UNKNOWN;
        };
        if u < 32 {
            return u;
        }
        return match char::from_u32(u as u32) {
            Some(ch) => code::unicode(ch),
            None => KEYC_UNKNOWN,
        };
    }

    // A short Ctrl key: ^a.
    let mut name = name;
    let mut modifiers = 0;
    let b = name.as_bytes();
    if b.first() == Some(&b'^') && b.len() > 1 {
        if b.len() == 2 {
            return (b[1].to_ascii_lowercase() as u64) | KEYC_CTRL;
        }
        modifiers |= KEYC_CTRL;
        name = &name[1..];
    }

    match get_modifiers(&mut name) {
        Some(m) => modifiers |= m,
        None => return KEYC_UNKNOWN,
    }
    if name.is_empty() {
        return KEYC_UNKNOWN;
    }

    let mut chars = name.chars();
    let first = chars.next().unwrap();
    if chars.next().is_none() {
        if first.is_ascii() {
            // A standard ASCII key.
            let key = first as u64;
            if key < 32 {
                return KEYC_UNKNOWN;
            }
            return key | modifiers;
        }
        // One UTF-8 character.
        return code::unicode(first) | modifiers;
    }

    let mut key = search_table(name);
    if key == KEYC_UNKNOWN {
        return KEYC_UNKNOWN;
    }
    if modifiers & KEYC_META == 0 {
        key &= !KEYC_IMPLIED_META;
    }
    key | modifiers
}

/// A key's name (key_string_lookup_key without flags).
pub fn key_name(key: KeyCode) -> String {
    lookup_key(key.0, false)
}

/// A key's name, with its flags in brackets after it when `with_flags` ([LKCIBS]).
pub fn lookup_key(saved: u64, with_flags: bool) -> String {
    let mut out = String::new();
    name_into(&mut out, saved);
    if with_flags && saved & KEYC_MASK_FLAGS != 0 {
        out.push('[');
        for (flag, letter) in [
            (KEYC_LITERAL, 'L'),
            (KEYC_KEYPAD, 'K'),
            (KEYC_CURSOR, 'C'),
            (KEYC_IMPLIED_META, 'I'),
            (KEYC_BUILD_MODIFIERS, 'B'),
            (KEYC_SENT, 'S'),
        ] {
            if saved & flag != 0 {
                out.push(letter);
            }
        }
        out.push(']');
    }
    out
}

fn name_into(out: &mut String, saved: u64) {
    // Literal keys are themselves.
    if saved & KEYC_LITERAL != 0 {
        out.push(char::from((saved & 0xff) as u8));
        return;
    }

    for (modifier, prefix) in [
        (KEYC_CTRL, "C-"),
        (KEYC_META, "M-"),
        (KEYC_SHIFT, "S-"),
        (KEYC_SUPER, "W-"),
    ] {
        if saved & modifier != 0 {
            out.push_str(prefix);
        }
    }
    let key = saved & KEYC_MASK_KEY;

    let special = match key {
        KEYC_NONE => Some("None"),
        KEYC_UNKNOWN => Some("Unknown"),
        KEYC_ANY => Some("Any"),
        KEYC_FOCUS_IN => Some("FocusIn"),
        KEYC_FOCUS_OUT => Some("FocusOut"),
        KEYC_PASTE_START => Some("PasteStart"),
        KEYC_PASTE_END => Some("PasteEnd"),
        KEYC_REPORT_DARK_THEME => Some("ReportDarkTheme"),
        KEYC_REPORT_LIGHT_THEME => Some("ReportLightTheme"),
        KEYC_MOUSE => Some("Mouse"),
        KEYC_DRAGGING => Some("Dragging"),
        _ => None,
    };
    if let Some(s) = special {
        out.push_str(s);
        return;
    }
    if (KEYC_USER..KEYC_USER_END).contains(&key) {
        out.push_str(&format!("User{}", key - KEYC_USER));
        return;
    }

    if let Some((name, _)) = NAMES.iter().find(|(_, k)| k & KEYC_MASK_KEY == key) {
        out.push_str(name);
        return;
    }
    if let Some((name, _)) = MOUSE_KEY_NAMES.iter().find(|(_, k)| *k == key) {
        out.push_str(name);
        return;
    }

    if KeyCode(key).is_unicode() {
        // A key with no UTF-8 size (one never packed) adds nothing, as utf8_to_data's
        // empty data does.
        if let Some(ch) = code::unicode_char(key) {
            out.push(ch);
        }
        return;
    }

    // Invalid keys are errors, the whole code shown and the modifiers dropped.
    if key > 255 {
        out.clear();
        out.push_str(&format!("Invalid#{saved:x}"));
        return;
    }

    if key > 32 && key <= 126 {
        out.push(key as u8 as char);
    } else if key == 127 {
        out.push_str("C-?");
    } else if key >= 128 {
        out.push_str(&format!("\\{key:o}"));
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn name(s: &str) -> String {
        lookup_key(lookup_string(s), false)
    }

    #[test]
    fn names_round_trip() {
        for s in [
            "a",
            "C-a",
            "M-x",
            "C-M-S-W-z",
            "F1",
            "M-F1",
            "Up",
            "C-Up",
            "Enter",
            "Escape",
            "Tab",
            "Space",
            "BSpace",
            "BTab",
            "Win",
            "KP0",
            "KPEnter",
            "User0",
            "User999",
            "MouseDown1Pane",
            "WheelUpStatus",
            "DoubleClick1Border",
            "TripleClick11StatusDefault",
            "MouseMovePane",
            "None",
            "Any",
            "é",
            "C-é",
            "IC",
            "NPage",
            "PPage",
            "~",
            "C-?",
        ] {
            assert_eq!(name(s), s, "{s}");
        }
    }

    #[test]
    fn spellings_read_as_the_key_they_name() {
        assert_eq!(name("Insert"), "IC");
        assert_eq!(name("PgDn"), "NPage");
        assert_eq!(name("pageup"), "PPage");
        assert_eq!(name("c-a"), "C-a");
        assert_eq!(name("^A"), "C-a");
        assert_eq!(name("^M-x"), "C-M-x");
        assert_eq!(name("0x41"), "A");
        assert_eq!(name("0x9"), "Tab");
        assert_eq!(name("0xe9"), "é");
        assert_eq!(name("User5x"), "User5");
        assert_eq!(name("wheelupPANE"), "WheelUpPane");
    }

    #[test]
    fn unknown_names() {
        for s in ["", "X-a", "C-", "User1000", "NoSuchKey", "0xzz", "ab"] {
            assert_eq!(lookup_string(s), KEYC_UNKNOWN, "{s}");
            assert!(key_from_name(s).is_none());
        }
        assert_eq!(key_from_name("None"), Some(KeyCode(KEYC_NONE)));
    }

    #[test]
    fn implied_meta_only_with_meta() {
        assert_eq!(lookup_string("F1"), KEYC_F1);
        assert_eq!(
            lookup_string("M-F1"),
            KEYC_F1 | KEYC_IMPLIED_META | KEYC_META
        );
        assert_eq!(lookup_string("Up"), KEYC_UP | KEYC_CURSOR);
    }

    #[test]
    fn flags_and_odd_keys() {
        assert_eq!(
            lookup_key(KEYC_F1 | KEYC_IMPLIED_META | KEYC_KEYPAD, true),
            "F1[KI]"
        );
        assert_eq!(lookup_key(b'x' as u64 | KEYC_LITERAL, true), "x[L]");
        assert_eq!(
            lookup_key(KEYC_DOUBLECLICK | KEYC_CTRL, false),
            format!("Invalid#{:x}", KEYC_DOUBLECLICK | KEYC_CTRL)
        );
        assert_eq!(lookup_key(0, false), "[NUL]");
        assert_eq!(
            lookup_key(0xe9, false),
            "",
            "no UTF-8 size: nothing, as tmux"
        );
    }
}
