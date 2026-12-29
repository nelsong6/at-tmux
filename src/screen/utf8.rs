//! UTF-8 characters as the grid keeps them (utf8.c, utf8-combined.c).
//!
//! A character the grid stores is a `Utf8Char`: up to three bytes held inline, or the index of
//! a longer sequence (a four-byte character or a combined one) in the process's table, with its
//! size and width in the top bits. The table and the width overrides (`codepoint-widths`) are
//! process-wide, as in tmux: an append-only intern table any grid's cells may name, so copying
//! a cell between grids never translates it. Widths come from uniseg where tmux's Windows build
//! took them from utf8proc (private use counts 1, as there).

use std::collections::{BTreeMap, HashMap};
use std::sync::{Mutex, OnceLock, RwLock};

/// The most bytes one character (with whatever combines with it) can hold.
pub const UTF8_SIZE: usize = 32;

/// A character as the grid stores it (size, width and inline bytes or a table index).
pub type Utf8Char = u32;

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Utf8State {
    More,
    Done,
    Error,
}

/// An expanded character: its bytes, how many have arrived, how many it needs, and its width
/// (0xff while the sequence is known to be invalid).
#[derive(Clone, Copy, PartialEq, Eq)]
pub struct Utf8Data {
    pub data: [u8; UTF8_SIZE],
    pub have: u8,
    pub size: u8,
    pub width: u8,
}

impl Default for Utf8Data {
    fn default() -> Self {
        Utf8Data {
            data: [0; UTF8_SIZE],
            have: 0,
            size: 0,
            width: 0,
        }
    }
}

impl std::fmt::Debug for Utf8Data {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        write!(
            f,
            "Utf8Data({:?}, w{})",
            String::from_utf8_lossy(self.bytes()),
            self.width
        )
    }
}

impl Utf8Data {
    /// The bytes it holds.
    pub fn bytes(&self) -> &[u8] {
        &self.data[..(self.size as usize).min(UTF8_SIZE)]
    }

    /// A single one-column character (utf8_set).
    pub fn one(ch: u8) -> Self {
        let mut ud = Utf8Data {
            data: [0; UTF8_SIZE],
            have: 1,
            size: 1,
            width: 1,
        };
        ud.data[0] = ch;
        ud
    }

    /// Sets it to a single one-column character (utf8_set).
    pub fn set(&mut self, ch: u8) {
        *self = Utf8Data::one(ch);
    }

    /// Copies another, zeroing what follows its bytes (utf8_copy).
    pub fn copy_from(&mut self, from: &Utf8Data) {
        *self = *from;
        for b in self.data.iter_mut().skip(self.size as usize) {
            *b = 0;
        }
    }

    /// Opens a sequence on its first byte (utf8_open): More if it starts one, Error if not.
    ///
    /// C2-DF start a two-byte sequence, E0-EF three, F0-F4 four.
    pub fn open(&mut self, ch: u8) -> Utf8State {
        *self = Utf8Data::default();
        self.size = match ch {
            0xc2..=0xdf => 2,
            0xe0..=0xef => 3,
            0xf0..=0xf4 => 4,
            _ => return Utf8State::Error,
        };
        self.append(ch);
        Utf8State::More
    }

    /// Appends a byte, closing the character if it is the last (utf8_append).
    pub fn append(&mut self, ch: u8) -> Utf8State {
        self.append_inner(ch, false)
    }

    fn append_inner(&mut self, ch: u8, no_width: bool) -> Utf8State {
        assert!(self.have < self.size, "UTF-8 character overflow");
        assert!(
            (self.size as usize) <= UTF8_SIZE,
            "UTF-8 character size too large"
        );

        if self.have != 0 && (ch & 0xc0) != 0x80 {
            self.width = 0xff;
        }
        self.data[self.have as usize] = ch;
        self.have += 1;
        if self.have != self.size {
            return Utf8State::More;
        }
        if !no_width {
            if self.width == 0xff {
                return Utf8State::Error;
            }
            match width(self) {
                Some(w) => self.width = w as u8,
                None => return Utf8State::Error,
            }
        }
        Utf8State::Done
    }

    /// A character from a codepoint (utf8_fromwc), with its width.
    pub fn from_codepoint(wc: u32) -> Option<Self> {
        let c = char::from_u32(wc)?;
        if wc == 0 {
            return None;
        }
        let mut ud = Utf8Data::default();
        let n = c.encode_utf8(&mut ud.data).len() as u8;
        ud.size = n;
        ud.have = n;
        ud.width = width(&ud)? as u8;
        Some(ud)
    }

    /// The first codepoint it holds (utf8_towc).
    pub fn codepoint(&self) -> Option<u32> {
        codepoint(self.bytes())
    }

    /// Ends in a zero width joiner (utf8_has_zwj).
    pub fn has_zwj(&self) -> bool {
        self.size >= 3 && self.bytes().ends_with(b"\xe2\x80\x8d")
    }
    /// Is a zero width joiner, U+200D (utf8_is_zwj).
    pub fn is_zwj(&self) -> bool {
        self.bytes() == b"\xe2\x80\x8d"
    }
    /// Is variation selector 16, U+FE0F (utf8_is_vs).
    pub fn is_vs(&self) -> bool {
        self.bytes() == b"\xef\xb8\x8f"
    }
    /// Is the Hangul filler U+3164 (utf8_is_hangul_filler).
    pub fn is_hangul_filler(&self) -> bool {
        self.bytes() == b"\xe3\x85\xa4"
    }
}

/// The first codepoint of a byte sequence, if it starts with a valid, non-NUL one.
fn codepoint(b: &[u8]) -> Option<u32> {
    let n = match b.first()? {
        0x00..=0x7f => 1,
        0xc0..=0xdf => 2,
        0xe0..=0xef => 3,
        0xf0..=0xf7 => 4,
        _ => return None,
    };
    let s = std::str::from_utf8(b.get(..n)?).ok()?;
    let c = s.chars().next()? as u32;
    (c != 0).then_some(c)
}

// ---- The width overrides (codepoint-widths) ----

const DEFAULT_WIDTHS: &[(u32, u32)] = &[
    (0x0261D, 2),
    (0x026F9, 2),
    (0x0270A, 2),
    (0x0270B, 2),
    (0x0270C, 2),
    (0x0270D, 2),
    (0x1F1E6, 1),
    (0x1F1E7, 1),
    (0x1F1E8, 1),
    (0x1F1E9, 1),
    (0x1F1EA, 1),
    (0x1F1EB, 1),
    (0x1F1EC, 1),
    (0x1F1ED, 1),
    (0x1F1EE, 1),
    (0x1F1EF, 1),
    (0x1F1F0, 1),
    (0x1F1F1, 1),
    (0x1F1F2, 1),
    (0x1F1F3, 1),
    (0x1F1F4, 1),
    (0x1F1F5, 1),
    (0x1F1F6, 1),
    (0x1F1F7, 1),
    (0x1F1F8, 1),
    (0x1F1F9, 1),
    (0x1F1FA, 1),
    (0x1F1FB, 1),
    (0x1F1FC, 1),
    (0x1F1FD, 1),
    (0x1F1FE, 1),
    (0x1F1FF, 1),
    (0x1F385, 2),
    (0x1F3C2, 2),
    (0x1F3C3, 2),
    (0x1F3C4, 2),
    (0x1F3C7, 2),
    (0x1F3CA, 2),
    (0x1F3CB, 2),
    (0x1F3CC, 2),
    (0x1F3FB, 2),
    (0x1F3FC, 2),
    (0x1F3FD, 2),
    (0x1F3FE, 2),
    (0x1F3FF, 2),
    (0x1F442, 2),
    (0x1F443, 2),
    (0x1F446, 2),
    (0x1F447, 2),
    (0x1F448, 2),
    (0x1F449, 2),
    (0x1F44A, 2),
    (0x1F44B, 2),
    (0x1F44C, 2),
    (0x1F44D, 2),
    (0x1F44E, 2),
    (0x1F44F, 2),
    (0x1F450, 2),
    (0x1F466, 2),
    (0x1F467, 2),
    (0x1F468, 2),
    (0x1F469, 2),
    (0x1F46B, 2),
    (0x1F46C, 2),
    (0x1F46D, 2),
    (0x1F46E, 2),
    (0x1F470, 2),
    (0x1F471, 2),
    (0x1F472, 2),
    (0x1F473, 2),
    (0x1F474, 2),
    (0x1F475, 2),
    (0x1F476, 2),
    (0x1F477, 2),
    (0x1F478, 2),
    (0x1F47C, 2),
    (0x1F481, 2),
    (0x1F482, 2),
    (0x1F483, 2),
    (0x1F485, 2),
    (0x1F486, 2),
    (0x1F487, 2),
    (0x1F48F, 2),
    (0x1F491, 2),
    (0x1F4AA, 2),
    (0x1F574, 2),
    (0x1F575, 2),
    (0x1F57A, 2),
    (0x1F590, 2),
    (0x1F595, 2),
    (0x1F596, 2),
    (0x1F645, 2),
    (0x1F646, 2),
    (0x1F647, 2),
    (0x1F64B, 2),
    (0x1F64C, 2),
    (0x1F64D, 2),
    (0x1F64E, 2),
    (0x1F64F, 2),
    (0x1F6A3, 2),
    (0x1F6B4, 2),
    (0x1F6B5, 2),
    (0x1F6B6, 2),
    (0x1F6C0, 2),
    (0x1F6CC, 2),
    (0x1F90C, 2),
    (0x1F90F, 2),
    (0x1F918, 2),
    (0x1F919, 2),
    (0x1F91A, 2),
    (0x1F91B, 2),
    (0x1F91C, 2),
    (0x1F91D, 2),
    (0x1F91E, 2),
    (0x1F91F, 2),
    (0x1F926, 2),
    (0x1F930, 2),
    (0x1F931, 2),
    (0x1F932, 2),
    (0x1F933, 2),
    (0x1F934, 2),
    (0x1F935, 2),
    (0x1F936, 2),
    (0x1F937, 2),
    (0x1F938, 2),
    (0x1F939, 2),
    (0x1F93D, 2),
    (0x1F93E, 2),
    (0x1F977, 2),
    (0x1F9B5, 2),
    (0x1F9B6, 2),
    (0x1F9B8, 2),
    (0x1F9B9, 2),
    (0x1F9BB, 2),
    (0x1F9CD, 2),
    (0x1F9CE, 2),
    (0x1F9CF, 2),
    (0x1F9D1, 2),
    (0x1F9D2, 2),
    (0x1F9D3, 2),
    (0x1F9D4, 2),
    (0x1F9D5, 2),
    (0x1F9D6, 2),
    (0x1F9D7, 2),
    (0x1F9D8, 2),
    (0x1F9D9, 2),
    (0x1F9DA, 2),
    (0x1F9DB, 2),
    (0x1F9DC, 2),
    (0x1F9DD, 2),
    (0x1FAC3, 2),
    (0x1FAC4, 2),
    (0x1FAC5, 2),
    (0x1FAF0, 2),
    (0x1FAF1, 2),
    (0x1FAF2, 2),
    (0x1FAF3, 2),
    (0x1FAF4, 2),
    (0x1FAF5, 2),
    (0x1FAF6, 2),
    (0x1FAF7, 2),
    (0x1FAF8, 2),
];

fn width_cache() -> &'static RwLock<BTreeMap<u32, u32>> {
    static CACHE: OnceLock<RwLock<BTreeMap<u32, u32>>> = OnceLock::new();
    CACHE.get_or_init(|| RwLock::new(DEFAULT_WIDTHS.iter().copied().collect()))
}

/// One `codepoint-widths` item, `U+XXXX=W` or `c=W` (utf8_add_to_width_cache); a bad one is
/// skipped.
fn parse_width_item(s: &str) -> Option<(u32, u32)> {
    let (cp, w) = s.split_once('=')?;
    let width: u32 = match w.parse::<i64>() {
        Ok(n) if (0..=2).contains(&n) && !w.starts_with('+') => n as u32,
        _ => return None,
    };
    let wc = if let Some(hex) = cp.strip_prefix("U+") {
        if hex.is_empty() {
            return None;
        }
        let n = u64::from_str_radix(hex, 16).ok()?;
        if n == 0 || n > 0x10ffff {
            return None;
        }
        n as u32
    } else {
        let ud = fromcstr_inner(cp.as_bytes(), true);
        if ud.len() != 1 {
            return None;
        }
        ud[0].codepoint()?
    };
    Some((wc, width))
}

/// Rebuilds the width overrides from the defaults and the server's `codepoint-widths` items
/// (utf8_update_width_cache; the caller reads the option).
pub fn update_width_cache<S: AsRef<str>>(items: &[S]) {
    let mut cache: BTreeMap<u32, u32> = DEFAULT_WIDTHS.iter().copied().collect();
    for item in items {
        if let Some((wc, w)) = parse_width_item(item.as_ref()) {
            cache.insert(wc, w);
        }
    }
    *width_cache().write().unwrap_or_else(|e| e.into_inner()) = cache;
}

/// The width of a codepoint as a pane counts it: an override, else private use 1, else
/// uniseg's monospace width.
pub fn codepoint_width(wc: u32) -> u32 {
    if let Some(w) = width_cache()
        .read()
        .unwrap_or_else(|e| e.into_inner())
        .get(&wc)
    {
        return *w;
    }
    let Some(c) = char::from_u32(wc) else {
        return 1;
    };
    if is_private_use(wc) {
        return 1;
    }
    if (0x80..=0x9f).contains(&wc) || wc < 0x20 || wc == 0x7f {
        return 0;
    }
    let mut buf = [0u8; 4];
    uniseg::string_width(c.encode_utf8(&mut buf)) as u32
}

fn is_private_use(wc: u32) -> bool {
    (0xe000..=0xf8ff).contains(&wc)
        || (0xf0000..=0xffffd).contains(&wc)
        || (0x100000..=0x10fffd).contains(&wc)
}

/// The width of a character (utf8_width).
fn width(ud: &Utf8Data) -> Option<u32> {
    let wc = ud.codepoint()?;
    Some(codepoint_width(wc))
}

// ---- The table of long sequences ----

#[derive(Default)]
struct Table {
    by_data: HashMap<Vec<u8>, u32>,
    by_index: Vec<Vec<u8>>,
}

fn table() -> &'static Mutex<Table> {
    static TABLE: OnceLock<Mutex<Table>> = OnceLock::new();
    TABLE.get_or_init(|| Mutex::new(Table::default()))
}

fn put_item(data: &[u8]) -> Option<u32> {
    let mut t = table().lock().unwrap_or_else(|e| e.into_inner());
    if let Some(i) = t.by_data.get(data) {
        return Some(*i);
    }
    if t.by_index.len() == 0xffffff + 1 {
        return None;
    }
    let index = t.by_index.len() as u32;
    t.by_index.push(data.to_vec());
    t.by_data.insert(data.to_vec(), index);
    Some(index)
}

const fn get_size(uc: Utf8Char) -> u8 {
    ((uc >> 24) & 0x1f) as u8
}
const fn get_width(uc: Utf8Char) -> u8 {
    ((uc >> 29).wrapping_sub(1)) as u8
}
const fn set_size(size: u8) -> Utf8Char {
    (size as u32) << 24
}
const fn set_width(width: u8) -> Utf8Char {
    ((width as u32) + 1) << 29
}

/// A stored character from an expanded one (utf8_from_data). Err holds the stand-in stored
/// when it can't be kept (blanks of its width).
pub fn from_data(ud: &Utf8Data) -> Result<Utf8Char, Utf8Char> {
    assert!(ud.width <= 2, "invalid UTF-8 width: {}", ud.width);
    let fail = || {
        Err(match ud.width {
            0 => set_size(0) | set_width(0),
            1 => set_size(1) | set_width(1) | 0x20,
            _ => set_size(1) | set_width(1) | 0x2020,
        })
    };
    if ud.size as usize > UTF8_SIZE {
        return fail();
    }
    let index = if ud.size <= 3 {
        ((ud.data[2] as u32) << 16) | ((ud.data[1] as u32) << 8) | (ud.data[0] as u32)
    } else {
        match put_item(ud.bytes()) {
            Some(i) => i,
            None => return fail(),
        }
    };
    Ok(set_size(ud.size) | set_width(ud.width) | index)
}

/// The expanded character a stored one names (utf8_to_data).
pub fn to_data(uc: Utf8Char) -> Utf8Data {
    let mut ud = Utf8Data::default();
    ud.size = get_size(uc);
    ud.have = ud.size;
    ud.width = get_width(uc);
    if ud.size <= 3 {
        ud.data[2] = (uc >> 16) as u8;
        ud.data[1] = ((uc >> 8) & 0xff) as u8;
        ud.data[0] = (uc & 0xff) as u8;
    } else {
        let index = (uc & 0xffffff) as usize;
        let t = table().lock().unwrap_or_else(|e| e.into_inner());
        let n = ud.size as usize;
        match t.by_index.get(index) {
            Some(d) => ud.data[..n].copy_from_slice(&d[..n]),
            None => ud.data[..n].fill(b' '),
        }
    }
    ud
}

/// A stored character from one ASCII byte (utf8_build_one).
pub const fn build_one(ch: u8) -> Utf8Char {
    set_size(1) | set_width(1) | ch as u32
}

// ---- Combining (utf8-combined.c) ----

/// Whether two characters combine into one cell (utf8_should_combine): regional indicator
/// pairs, and a skin tone modifier after the emoji it modifies.
pub fn should_combine(with: &Utf8Data, add: &Utf8Data) -> bool {
    let (Some(w), Some(a)) = (with.codepoint(), add.codepoint()) else {
        return false;
    };
    if (0x1F1E6..=0x1F1FF).contains(&a) && (0x1F1E6..=0x1F1FF).contains(&w) {
        return true;
    }
    const MODIFIED: &[u32] = &[
        0x1F44B, 0x1F44C, 0x1F44D, 0x1F44E, 0x1F44F, 0x1F450, 0x1F466, 0x1F467, 0x1F468, 0x1F469,
        0x1F46E, 0x1F470, 0x1F471, 0x1F472, 0x1F473, 0x1F474, 0x1F475, 0x1F476, 0x1F477, 0x1F478,
        0x1F47C, 0x1F481, 0x1F482, 0x1F483, 0x1F485, 0x1F486, 0x1F487, 0x1F4AA, 0x1F575, 0x1F57A,
        0x1F590, 0x1F595, 0x1F596, 0x1F645, 0x1F646, 0x1F647, 0x1F64B, 0x1F64C, 0x1F64D, 0x1F64E,
        0x1F64F, 0x1F6B4, 0x1F6B5, 0x1F6B6, 0x1F926, 0x1F937, 0x1F938, 0x1F939, 0x1F93D, 0x1F93E,
        0x1F9B5, 0x1F9B6, 0x1F9B8, 0x1F9B9, 0x1F9CD, 0x1F9CE, 0x1F9CF, 0x1F9D1, 0x1F9D2, 0x1F9D3,
        0x1F9D4, 0x1F9D5, 0x1F9D6, 0x1F9D7, 0x1F9D8, 0x1F9D9, 0x1F9DA, 0x1F9DB, 0x1F9DC, 0x1F9DD,
        0x1F9DE, 0x1F9DF,
    ];
    MODIFIED.contains(&a) && (0x1F3FB..=0x1F3FF).contains(&w)
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum HangulJamoState {
    NotHangulJamo,
    Choseong,
    Composable,
    NotComposable,
}

#[derive(Clone, Copy, PartialEq, Eq)]
enum JamoClass {
    None,
    Choseong,
    Jungseong,
    Jongseong,
}

/// The class of the three-byte character at `s` (hanguljamo_get_subclass and _get_class).
fn jamo_class(s: &[u8]) -> JamoClass {
    use JamoClass::*;
    match (s[0], s[1], s[2]) {
        (0xe1, 0x84, 0x80..=0xbf) => Choseong,
        (0xe1, 0x85, 0x80..=0x9f) => Choseong,
        (0xe1, 0x85, 0xa0..=0xbf) => Jungseong,
        (0xe1, 0x86, 0x80..=0xa7) => Jungseong,
        (0xe1, 0x86, 0xa8..=0xbf) => Jongseong,
        (0xe1, 0x87, 0x80..=0xbf) => Jongseong,
        (0xea, 0xa5, 0xa0..=0xbc) => Choseong,
        (0xed, 0x9e, 0xb0..=0xbf) => Jungseong,
        (0xed, 0x9f, 0x80..=0x86) => Jungseong,
        (0xed, 0x9f, 0x8b..=0xbb) => Jongseong,
        _ => None,
    }
}

/// Whether `ud` is a Hangul jamo and composes with the character before it, `prev`
/// (hanguljamo_check_state).
pub fn hanguljamo_check_state(prev: &Utf8Data, ud: &Utf8Data) -> HangulJamoState {
    if ud.size != 3 {
        return HangulJamoState::NotHangulJamo;
    }
    let tail = |want: JamoClass| {
        if prev.size < 3 {
            return HangulJamoState::NotComposable;
        }
        let p = prev.bytes();
        if jamo_class(&p[p.len() - 3..]) == want {
            HangulJamoState::Composable
        } else {
            HangulJamoState::NotComposable
        }
    };
    match jamo_class(ud.bytes()) {
        JamoClass::Choseong => HangulJamoState::Choseong,
        JamoClass::Jungseong => tail(JamoClass::Choseong),
        JamoClass::Jongseong => tail(JamoClass::Jungseong),
        JamoClass::None => HangulJamoState::NotHangulJamo,
    }
}

// ---- Strings ----

pub const VIS_OCTAL: i32 = 0x01;
pub const VIS_CSTYLE: i32 = 0x02;
pub const VIS_SP: i32 = 0x04;
pub const VIS_TAB: i32 = 0x08;
pub const VIS_NL: i32 = 0x10;
pub const VIS_WHITE: i32 = VIS_SP | VIS_TAB | VIS_NL;
pub const VIS_SAFE: i32 = 0x20;
pub const VIS_NOSLASH: i32 = 0x40;
pub const VIS_GLOB: i32 = 0x100;
pub const VIS_DQ: i32 = 0x200;
pub const VIS_ALL: i32 = 0x400;

fn isgraph(c: u8) -> bool {
    (0x21..=0x7e).contains(&c)
}

/// vis(3) of one byte, appended to `dst`.
pub fn vis(dst: &mut Vec<u8>, c: u8, flag: i32, nextc: u8) {
    let glob = |c: u8| c == b'*' || c == b'?' || c == b'[' || c == b'#';
    let visible = (c == b'\\' || flag & VIS_ALL == 0)
        && ((c.is_ascii() && (!glob(c) || flag & VIS_GLOB == 0) && isgraph(c))
            || (flag & VIS_SP == 0 && c == b' ')
            || (flag & VIS_TAB == 0 && c == b'\t')
            || (flag & VIS_NL == 0 && c == b'\n')
            || (flag & VIS_SAFE != 0 && (c == 8 || c == 7 || c == b'\r' || isgraph(c))));
    if visible {
        if (c == b'"' && flag & VIS_DQ != 0) || (c == b'\\' && flag & VIS_NOSLASH == 0) {
            dst.push(b'\\');
        }
        dst.push(c);
        return;
    }
    if flag & VIS_CSTYLE != 0 {
        let esc = match c {
            b'\n' => Some(b'n'),
            b'\r' => Some(b'r'),
            8 => Some(b'b'),
            7 => Some(b'a'),
            0x0b => Some(b'v'),
            b'\t' => Some(b't'),
            0x0c => Some(b'f'),
            b' ' => Some(b's'),
            0 => Some(b'0'),
            _ => None,
        };
        if let Some(e) = esc {
            dst.push(b'\\');
            dst.push(e);
            if c == 0 && (b'0'..=b'7').contains(&nextc) {
                dst.extend_from_slice(b"00");
            }
            return;
        }
    }
    if (c & 0o177) == b' ' || flag & VIS_OCTAL != 0 || (flag & VIS_GLOB != 0 && glob(c)) {
        dst.push(b'\\');
        dst.push((c >> 6 & 0o7) + b'0');
        dst.push((c >> 3 & 0o7) + b'0');
        dst.push((c & 0o7) + b'0');
        return;
    }
    if flag & VIS_NOSLASH == 0 {
        dst.push(b'\\');
    }
    let mut c = c;
    if c & 0o200 != 0 {
        c &= 0o177;
        dst.push(b'M');
    }
    if c < 0x20 || c == 0x7f {
        dst.push(b'^');
        dst.push(if c == 0x7f { b'?' } else { c + b'@' });
    } else {
        dst.push(b'-');
        dst.push(c);
    }
}

/// Reads the character starting at `src[i]`: Some((character, its length)) if a whole valid
/// multi-byte one starts there, else None (the byte stands alone).
fn read_at(src: &[u8], i: usize, stop_at_nul: bool) -> Option<(Utf8Data, usize)> {
    let mut ud = Utf8Data::default();
    if ud.open(src[i]) != Utf8State::More {
        return None;
    }
    let mut more = Utf8State::More;
    let mut j = i + 1;
    while j < src.len() && more == Utf8State::More {
        if stop_at_nul && src[j] == 0 {
            break;
        }
        more = ud.append(src[j]);
        j += 1;
    }
    (more == Utf8State::Done).then_some((ud, ud.have as usize))
}

/// Encodes a string as vis(3) does, keeping valid UTF-8 characters (utf8_strvis).
pub fn strvis(src: &[u8], flag: i32) -> String {
    let mut dst = Vec::with_capacity(src.len() * 4);
    let end = src.len();
    let mut i = 0;
    while i < end {
        if let Some((ud, n)) = read_at(src, i, false) {
            dst.extend_from_slice(ud.bytes());
            i += n;
            continue;
        }
        if flag & VIS_DQ != 0 && src[i] == b'$' && i + 1 < end {
            let n = src[i + 1];
            if n.is_ascii_alphabetic() || n == b'_' || n == b'{' {
                dst.push(b'\\');
            }
            dst.push(b'$');
        } else if i + 1 < end {
            vis(&mut dst, src[i], flag, src[i + 1]);
        } else {
            vis(&mut dst, src[i], flag, 0);
        }
        i += 1;
    }
    String::from_utf8(dst).unwrap_or_else(|e| String::from_utf8_lossy(e.as_bytes()).into_owned())
}

/// The same, of a whole string (utf8_stravis, utf8_stravisx).
pub fn stravis(src: impl AsRef<[u8]>, flag: i32) -> String {
    strvis(src.as_ref(), flag)
}

/// Whether a string holds nothing but printable ASCII and valid UTF-8 (utf8_isvalid).
pub fn isvalid(s: impl AsRef<[u8]>) -> bool {
    let s = s.as_ref();
    let s = &s[..s.iter().position(|b| *b == 0).unwrap_or(s.len())];
    let mut i = 0;
    while i < s.len() {
        if let Some((_, n)) = read_at(s, i, false) {
            i += n;
            continue;
        }
        if Utf8Data::default().open(s[i]) == Utf8State::More {
            return false;
        }
        if s[i] < 0x20 || s[i] > 0x7e {
            return false;
        }
        i += 1;
    }
    true
}

/// A string with each UTF-8 character turned into `_` for each column it takes, and anything
/// not printable ASCII into `_` (utf8_sanitize).
pub fn sanitize(src: impl AsRef<[u8]>) -> String {
    let src = until_nul(src.as_ref());
    let mut dst = String::with_capacity(src.len());
    let mut i = 0;
    while i < src.len() {
        if let Some((ud, n)) = read_at(src, i, true) {
            for _ in 0..ud.width {
                dst.push('_');
            }
            i += n;
            continue;
        }
        let c = src[i];
        dst.push(if c > 0x1f && c < 0x7f { c as char } else { '_' });
        i += 1;
    }
    dst
}

fn until_nul(s: &[u8]) -> &[u8] {
    &s[..s.iter().position(|b| *b == 0).unwrap_or(s.len())]
}

/// The width of a list of characters, of its first `n` if given (utf8_strwidth).
pub fn strwidth(s: &[Utf8Data], n: Option<usize>) -> u32 {
    let take = n.unwrap_or(s.len()).min(s.len());
    s[..take].iter().map(|ud| ud.width as u32).sum()
}

fn fromcstr_inner(src: &[u8], no_width: bool) -> Vec<Utf8Data> {
    let src = until_nul(src);
    let mut dst = Vec::with_capacity(src.len());
    let mut i = 0;
    while i < src.len() {
        let mut ud = Utf8Data::default();
        if ud.open(src[i]) == Utf8State::More {
            let mut more = Utf8State::More;
            let mut j = i + 1;
            while j < src.len() && more == Utf8State::More {
                more = ud.append_inner(src[j], no_width);
                j += 1;
            }
            if more == Utf8State::Done {
                dst.push(ud);
                i = j;
                continue;
            }
        }
        dst.push(Utf8Data::one(src[i]));
        i += 1;
    }
    dst
}

/// A string as a list of characters (utf8_fromcstr); a byte that starts no valid character
/// stands alone, one column wide.
pub fn fromcstr(src: impl AsRef<[u8]>) -> Vec<Utf8Data> {
    fromcstr_inner(src.as_ref(), false)
}

/// A list of characters as a string (utf8_tocstr).
pub fn tocstr(src: &[Utf8Data]) -> String {
    let mut out = Vec::new();
    for ud in src {
        out.extend_from_slice(ud.bytes());
    }
    String::from_utf8(out).unwrap_or_else(|e| String::from_utf8_lossy(e.as_bytes()).into_owned())
}

/// The columns a string takes: UTF-8 characters by their width, printable bytes one, control
/// characters and stray high bytes none (utf8_cstrwidth).
pub fn cstrwidth(s: impl AsRef<[u8]>) -> u32 {
    let s = until_nul(s.as_ref());
    let mut width = 0;
    let mut i = 0;
    while i < s.len() {
        if let Some((ud, n)) = read_at(s, i, false) {
            width += ud.width as u32;
            i += n;
            continue;
        }
        let c = s[i];
        if c > 0x1f && c != 0x7f && c < 0x80 {
            width += 1;
        }
        i += 1;
    }
    width
}

/// Pads a string with spaces on the right to `width` columns (utf8_padcstr).
pub fn padcstr(s: &str, width: u32) -> String {
    let n = cstrwidth(s);
    if n >= width {
        return s.to_string();
    }
    let mut out = String::with_capacity(s.len() + (width - n) as usize);
    out.push_str(s);
    out.extend(std::iter::repeat_n(' ', (width - n) as usize));
    out
}

/// Pads a string with spaces on the left to `width` columns (utf8_rpadcstr).
pub fn rpadcstr(s: &str, width: u32) -> String {
    let n = cstrwidth(s);
    if n >= width {
        return s.to_string();
    }
    let mut out: String = std::iter::repeat_n(' ', (width - n) as usize).collect();
    out.push_str(s);
    out
}

/// Whether a string holds a character (utf8_cstrhas).
pub fn cstrhas(s: impl AsRef<[u8]>, ud: &Utf8Data) -> bool {
    fromcstr(s).iter().any(|l| l.bytes() == ud.bytes())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn stored_round_trip() {
        for s in ["a", "é", "€", "😀", "🇬🇧", "👍🏽"] {
            let ud = fromcstr(s);
            let mut one = ud[0];
            if ud.len() > 1 {
                // Combined by the writer; store the whole sequence as one cell would.
                one.size = s.len() as u8;
                one.data[..s.len()].copy_from_slice(s.as_bytes());
            }
            let uc = from_data(&one).unwrap();
            let back = to_data(uc);
            assert_eq!(back.bytes(), one.bytes(), "{s}");
            assert_eq!(back.width, one.width, "{s}");
        }
        assert_eq!(build_one(b'x'), from_data(&Utf8Data::one(b'x')).unwrap());
    }

    #[test]
    fn widths() {
        assert_eq!(cstrwidth("abc"), 3);
        assert_eq!(cstrwidth("世界"), 4);
        assert_eq!(cstrwidth("😀"), 2);
        assert_eq!(cstrwidth("\x01a\x7f"), 1);
        assert_eq!(cstrwidth(b"a\xffb"), 2);
        assert_eq!(codepoint_width(0xe000), 1);
        assert_eq!(codepoint_width(0x301), 0);
        assert_eq!(codepoint_width(0x1F1E6), 1);
        assert_eq!(codepoint_width(0x261D), 2);
    }

    #[test]
    fn width_overrides() {
        update_width_cache(&["U+2603=2", "x=2", "U+0=1", "U+110000=1", "U+41=3", "bad"]);
        assert_eq!(codepoint_width(0x2603), 2);
        assert_eq!(codepoint_width(b'x' as u32), 2);
        assert_eq!(codepoint_width(0x41), 1);
        update_width_cache::<&str>(&[]);
        assert_eq!(codepoint_width(b'x' as u32), 1);
    }

    #[test]
    fn invalid_sequences() {
        let v = fromcstr(b"a\xc3(b");
        assert_eq!(v.len(), 4);
        assert_eq!(v[1].bytes(), b"\xc3");
        assert!(!isvalid(b"a\xc3(b"));
        assert!(isvalid("é ok"));
        assert!(!isvalid("tab\t"));
        assert_eq!(sanitize("a世\x01"), "a___");
    }

    #[test]
    fn vis_encoding() {
        assert_eq!(
            strvis(b"a\nb", VIS_OCTAL | VIS_CSTYLE | VIS_TAB | VIS_NL),
            "a\\nb"
        );
        assert_eq!(strvis(b"\x01", VIS_OCTAL), "\\001");
        assert_eq!(strvis(b"\x01", 0), "\\^A");
        assert_eq!(strvis(b"\x81", 0), "\\M^A");
        assert_eq!(strvis(b"$HOME \"x\"", VIS_DQ), "\\$HOME \\\"x\\\"");
        assert_eq!(strvis("é\\".as_bytes(), 0), "é\\\\");
    }

    #[test]
    fn padding() {
        assert_eq!(padcstr("世", 4), "世  ");
        assert_eq!(rpadcstr("ab", 4), "  ab");
        assert_eq!(padcstr("abcde", 4), "abcde");
    }

    #[test]
    fn combining() {
        let flag_a = fromcstr("🇬")[0];
        let flag_b = fromcstr("🇧")[0];
        assert!(should_combine(&flag_a, &flag_b));
        let tone = fromcstr("🏽")[0];
        let thumb = fromcstr("👍")[0];
        assert!(should_combine(&tone, &thumb));
        assert!(!should_combine(&thumb, &tone));
        let cho = fromcstr("\u{1100}")[0];
        let jung = fromcstr("\u{1161}")[0];
        assert_eq!(
            hanguljamo_check_state(&cho, &jung),
            HangulJamoState::Composable
        );
        assert_eq!(
            hanguljamo_check_state(&jung, &jung),
            HangulJamoState::NotComposable
        );
        assert_eq!(
            hanguljamo_check_state(&jung, &cho),
            HangulJamoState::Choseong
        );
        assert!(fromcstr("\u{200d}")[0].is_zwj());
        assert!(fromcstr("\u{fe0f}")[0].is_vs());
    }
}
