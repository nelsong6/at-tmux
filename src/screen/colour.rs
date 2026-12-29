//! Colours (colour.c) and attributes (attributes.c): a colour is an `i32` as tmux holds it,
//! 0-7 and 90-97 the 16 colours, 8 default, 9 terminal, a 256-colour index with
//! [`COLOUR_FLAG_256`], 0xRRGGBB with [`COLOUR_FLAG_RGB`], -1 none.

pub const COLOUR_FLAG_256: i32 = 0x0100_0000;
pub const COLOUR_FLAG_RGB: i32 = 0x0200_0000;

/// Whether a colour is the default or the terminal's (COLOUR_DEFAULT).
pub const fn colour_default(c: i32) -> bool {
    c == 8 || c == 9
}

/// A cell's attributes (GRID_ATTR_*). Anything above 0xff is stored in an extended cell.
pub mod attr {
    pub const BRIGHT: u16 = 0x1;
    pub const DIM: u16 = 0x2;
    pub const UNDERSCORE: u16 = 0x4;
    pub const BLINK: u16 = 0x8;
    pub const REVERSE: u16 = 0x10;
    pub const HIDDEN: u16 = 0x20;
    pub const ITALICS: u16 = 0x40;
    pub const CHARSET: u16 = 0x80;
    pub const STRIKETHROUGH: u16 = 0x100;
    pub const UNDERSCORE_2: u16 = 0x200;
    pub const UNDERSCORE_3: u16 = 0x400;
    pub const UNDERSCORE_4: u16 = 0x800;
    pub const UNDERSCORE_5: u16 = 0x1000;
    pub const OVERLINE: u16 = 0x2000;
    pub const NOATTR: u16 = 0x4000;
    pub const ALL_UNDERSCORE: u16 =
        UNDERSCORE | UNDERSCORE_2 | UNDERSCORE_3 | UNDERSCORE_4 | UNDERSCORE_5;
}

/// A client's theme, as its background colour says (enum client_theme).
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub enum Theme {
    #[default]
    Unknown,
    Light,
    Dark,
}

fn dist_sq(rr: i32, gg: i32, bb: i32, r: i32, g: i32, b: i32) -> i32 {
    (rr - r) * (rr - r) + (gg - g) * (gg - g) + (bb - b) * (bb - b)
}

fn to_6cube(v: i32) -> i32 {
    if v < 48 {
        0
    } else if v < 114 {
        1
    } else {
        (v - 35) / 40
    }
}

const Q2C: [i32; 6] = [0x00, 0x5f, 0x87, 0xaf, 0xd7, 0xff];

/// The nearest colour of xterm's 256 to an RGB one (colour_find_rgb): the nearer of the
/// 6x6x6 cube's and the 24 greys'.
pub fn find_rgb(r: u8, g: u8, b: u8) -> i32 {
    let (r, g, b) = (r as i32, g as i32, b as i32);
    let (qr, qg, qb) = (to_6cube(r), to_6cube(g), to_6cube(b));
    let (cr, cg, cb) = (Q2C[qr as usize], Q2C[qg as usize], Q2C[qb as usize]);
    if cr == r && cg == g && cb == b {
        return (16 + 36 * qr + 6 * qg + qb) | COLOUR_FLAG_256;
    }
    let grey_avg = (r + g + b) / 3;
    let grey_idx = if grey_avg > 238 {
        23
    } else {
        (grey_avg - 3) / 10
    };
    let grey = 8 + 10 * grey_idx;
    let d = dist_sq(cr, cg, cb, r, g, b);
    let idx = if dist_sq(grey, grey, grey, r, g, b) < d {
        232 + grey_idx
    } else {
        16 + 36 * qr + 6 * qg + qb
    };
    idx | COLOUR_FLAG_256
}

/// An RGB colour (colour_join_rgb).
pub const fn join_rgb(r: u8, g: u8, b: u8) -> i32 {
    ((r as i32) << 16) | ((g as i32) << 8) | (b as i32) | COLOUR_FLAG_RGB
}

/// A colour's red, green and blue (colour_split_rgb).
pub const fn split_rgb(c: i32) -> (u8, u8, u8) {
    ((c >> 16) as u8, (c >> 8) as u8, c as u8)
}

/// A colour as RGB, or -1 for one that has none (colour_force_rgb).
pub fn force_rgb(c: i32) -> i32 {
    if c & COLOUR_FLAG_RGB != 0 {
        c
    } else if c & COLOUR_FLAG_256 != 0 || (0..=7).contains(&c) {
        rgb_of_256(c)
    } else if (90..=97).contains(&c) {
        rgb_of_256(8 + c - 90)
    } else {
        -1
    }
}

/// A colour's name (colour_tostring).
pub fn tostring(c: i32) -> String {
    if c == -1 {
        return "none".into();
    }
    if c & COLOUR_FLAG_RGB != 0 {
        let (r, g, b) = split_rgb(c);
        return format!("#{r:02x}{g:02x}{b:02x}");
    }
    if c & COLOUR_FLAG_256 != 0 {
        return format!("colour{}", c & 0xff);
    }
    match c {
        0 => "black",
        1 => "red",
        2 => "green",
        3 => "yellow",
        4 => "blue",
        5 => "magenta",
        6 => "cyan",
        7 => "white",
        8 => "default",
        9 => "terminal",
        90 => "brightblack",
        91 => "brightred",
        92 => "brightgreen",
        93 => "brightyellow",
        94 => "brightblue",
        95 => "brightmagenta",
        96 => "brightcyan",
        97 => "brightwhite",
        _ => "invalid",
    }
    .into()
}

/// The theme a background colour gives (colour_totheme).
pub fn totheme(c: i32) -> Theme {
    if c == -1 {
        return Theme::Unknown;
    }
    if c & COLOUR_FLAG_RGB != 0 {
        let (r, g, b) = split_rgb(c);
        return if r as i32 + g as i32 + b as i32 > 382 {
            Theme::Light
        } else {
            Theme::Dark
        };
    }
    if c & COLOUR_FLAG_256 != 0 {
        return totheme(rgb_of_256(c));
    }
    match c {
        0 | 90 => Theme::Dark,
        7 | 97 => Theme::Light,
        0..=7 => totheme(rgb_of_256(c)),
        90..=97 => totheme(rgb_of_256(8 + c - 90)),
        _ => Theme::Unknown,
    }
}

/// OpenBSD's strtonum: a whole decimal number between min and max, or its error.
pub(crate) fn strtonum(s: &str, min: i64, max: i64) -> Result<i64, &'static str> {
    let t = s.trim_start_matches([' ', '\t', '\n', '\r', '\x0b', '\x0c']);
    let (neg, digits) = match t.as_bytes().first() {
        Some(b'-') => (true, &t[1..]),
        Some(b'+') => (false, &t[1..]),
        _ => (false, t),
    };
    if digits.is_empty() || !digits.bytes().all(|b| b.is_ascii_digit()) {
        return Err("invalid");
    }
    let n: i64 = match digits.parse::<i64>() {
        Ok(n) => {
            if neg {
                -n
            } else {
                n
            }
        }
        Err(_) => return Err(if neg { "too small" } else { "too large" }),
    };
    if n < min {
        return Err("too small");
    }
    if n > max {
        return Err("too large");
    }
    Ok(n)
}

fn starts_with_ci(s: &str, prefix: &str) -> bool {
    s.len() >= prefix.len() && s.as_bytes()[..prefix.len()].eq_ignore_ascii_case(prefix.as_bytes())
}

/// A colour from its name, -1 if it names none (colour_fromstring).
pub fn fromstring(s: &str) -> i32 {
    if s.starts_with('#') && s.len() == 7 {
        if !s[1..].bytes().all(|b| b.is_ascii_hexdigit()) {
            return -1;
        }
        let h = |i: usize| u8::from_str_radix(&s[i..i + 2], 16).unwrap_or(0);
        return join_rgb(h(1), h(3), h(5));
    }
    for prefix in ["colour", "color"] {
        if starts_with_ci(s, prefix) {
            return match strtonum(&s[prefix.len()..], 0, 255) {
                Ok(n) => n as i32 | COLOUR_FLAG_256,
                Err(_) => -1,
            };
        }
    }
    if s.eq_ignore_ascii_case("default") {
        return 8;
    }
    if s.eq_ignore_ascii_case("terminal") {
        return 9;
    }
    const NAMED: [(&str, &str, i32); 16] = [
        ("black", "0", 0),
        ("red", "1", 1),
        ("green", "2", 2),
        ("yellow", "3", 3),
        ("blue", "4", 4),
        ("magenta", "5", 5),
        ("cyan", "6", 6),
        ("white", "7", 7),
        ("brightblack", "90", 90),
        ("brightred", "91", 91),
        ("brightgreen", "92", 92),
        ("brightyellow", "93", 93),
        ("brightblue", "94", 94),
        ("brightmagenta", "95", 95),
        ("brightcyan", "96", 96),
        ("brightwhite", "97", 97),
    ];
    for (name, number, c) in NAMED {
        if s.eq_ignore_ascii_case(name) || s == number {
            return c;
        }
    }
    byname(s)
}

/// A 256-colour index as RGB (colour_256toRGB; the cube and greys computed, not tabled).
pub fn rgb_of_256(c: i32) -> i32 {
    const LOW: [i32; 16] = [
        0x000000, 0x800000, 0x008000, 0x808000, 0x000080, 0x800080, 0x008080, 0xc0c0c0, 0x808080,
        0xff0000, 0x00ff00, 0xffff00, 0x0000ff, 0xff00ff, 0x00ffff, 0xffffff,
    ];
    let i = c & 0xff;
    let rgb = if i < 16 {
        LOW[i as usize]
    } else if i < 232 {
        let n = i - 16;
        (Q2C[(n / 36) as usize] << 16) | (Q2C[(n / 6 % 6) as usize] << 8) | Q2C[(n % 6) as usize]
    } else {
        let g = 8 + 10 * (i - 232);
        (g << 16) | (g << 8) | g
    };
    rgb | COLOUR_FLAG_RGB
}

/// A 256-colour index as one of the 16 (colour_256to16).
pub fn to_16_of_256(c: i32) -> i32 {
    const TABLE: [u8; 256] = [
        0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, //
        0, 4, 4, 4, 12, 12, 2, 6, 4, 4, 12, 12, 2, 2, 6, 4, //
        12, 12, 2, 2, 2, 6, 12, 12, 10, 10, 10, 10, 14, 12, 10, 10, //
        10, 10, 10, 14, 1, 5, 4, 4, 12, 12, 3, 8, 4, 4, 12, 12, //
        2, 2, 6, 4, 12, 12, 2, 2, 2, 6, 12, 12, 10, 10, 10, 10, //
        14, 12, 10, 10, 10, 10, 10, 14, 1, 1, 5, 4, 12, 12, 1, 1, //
        5, 4, 12, 12, 3, 3, 8, 4, 12, 12, 2, 2, 2, 6, 12, 12, //
        10, 10, 10, 10, 14, 12, 10, 10, 10, 10, 10, 14, 1, 1, 1, 5, //
        12, 12, 1, 1, 1, 5, 12, 12, 1, 1, 1, 5, 12, 12, 3, 3, //
        3, 7, 12, 12, 10, 10, 10, 10, 14, 12, 10, 10, 10, 10, 10, 14, //
        9, 9, 9, 9, 13, 12, 9, 9, 9, 9, 13, 12, 9, 9, 9, 9, //
        13, 12, 9, 9, 9, 9, 13, 12, 11, 11, 11, 11, 7, 12, 10, 10, //
        10, 10, 10, 14, 9, 9, 9, 9, 9, 13, 9, 9, 9, 9, 9, 13, //
        9, 9, 9, 9, 9, 13, 9, 9, 9, 9, 9, 13, 9, 9, 9, 9, //
        9, 13, 11, 11, 11, 11, 11, 15, 0, 0, 0, 0, 0, 0, 8, 8, //
        8, 8, 8, 8, 7, 7, 7, 7, 7, 7, 15, 15, 15, 15, 15, 15, //
    ];
    TABLE[(c & 0xff) as usize] as i32
}

/// A colour by its X11 name, `grey`/`gray` with a percentage among them (colour_byname).
pub fn byname(name: &str) -> i32 {
    if starts_with_ci(name, "grey") || starts_with_ci(name, "gray") {
        let rest = &name[4..];
        if rest.is_empty() {
            return 0xbebebe | COLOUR_FLAG_RGB;
        }
        let Ok(c) = strtonum(rest, 0, 100) else {
            return -1;
        };
        let c = (2.55 * c as f64).round() as i32;
        if !(0..=255).contains(&c) {
            return -1;
        }
        return join_rgb(c as u8, c as u8, c as u8);
    }
    X11.iter()
        .find(|(n, _)| n.eq_ignore_ascii_case(name))
        .map_or(-1, |(_, c)| *c | COLOUR_FLAG_RGB)
}

/// A tiny sscanf: literals match exactly, `%Nx` reads up to N hex digits, `%d` a decimal
/// integer, `%f` a float; numbers skip leading white space. Returns the numbers read before the
/// first mismatch.
fn scan(s: &str, pattern: &str) -> Vec<f64> {
    let mut out = Vec::new();
    let sb = s.as_bytes();
    let pb = pattern.as_bytes();
    let (mut i, mut p) = (0, 0);
    while p < pb.len() {
        if pb[p] != b'%' {
            if i >= sb.len() || sb[i] != pb[p] {
                break;
            }
            i += 1;
            p += 1;
            continue;
        }
        p += 1;
        let mut width = 0usize;
        while p < pb.len() && pb[p].is_ascii_digit() {
            width = width * 10 + (pb[p] - b'0') as usize;
            p += 1;
        }
        let conv = pb[p];
        p += 1;
        while i < sb.len() && sb[i].is_ascii_whitespace() {
            i += 1;
        }
        let start = i;
        let limit = if width == 0 { usize::MAX } else { width };
        match conv {
            b'x' => {
                while i < sb.len() && i - start < limit && sb[i].is_ascii_hexdigit() {
                    i += 1;
                }
                if i == start {
                    break;
                }
                out.push(u64::from_str_radix(&s[start..i], 16).unwrap_or(0) as f64);
            }
            b'd' => {
                if i < sb.len() && (sb[i] == b'-' || sb[i] == b'+') {
                    i += 1;
                }
                let d = i;
                while i < sb.len() && sb[i].is_ascii_digit() {
                    i += 1;
                }
                if i == d {
                    break;
                }
                out.push(s[start..i].parse::<i64>().unwrap_or(0) as f64);
            }
            _ => {
                if i < sb.len() && (sb[i] == b'-' || sb[i] == b'+') {
                    i += 1;
                }
                let d = i;
                while i < sb.len() && (sb[i].is_ascii_digit() || sb[i] == b'.') {
                    i += 1;
                }
                if i < sb.len() && i > d && (sb[i] == b'e' || sb[i] == b'E') {
                    let save = i;
                    i += 1;
                    if i < sb.len() && (sb[i] == b'-' || sb[i] == b'+') {
                        i += 1;
                    }
                    let e = i;
                    while i < sb.len() && sb[i].is_ascii_digit() {
                        i += 1;
                    }
                    if i == e {
                        i = save;
                    }
                }
                match (i > d).then(|| s[start..i].parse::<f64>().ok()).flatten() {
                    Some(f) => out.push(f),
                    None => break,
                }
            }
        }
    }
    out
}

/// A colour as an X11 program sends one (OSC 4, 10, 11): `rgb:RR/GG/BB`, `#RRGGBB`, `r,g,b`,
/// the 16-bit forms, `cmyk:`/`cmy:`, or a name (colour_parseX11).
pub fn parse_x11(p: &str) -> i32 {
    let len = p.len();
    let rgb = |v: &[f64], shift: u32| {
        join_rgb(
            ((v[0] as u32) >> shift) as u8,
            ((v[1] as u32) >> shift) as u8,
            ((v[2] as u32) >> shift) as u8,
        )
    };
    let v = scan(p, "rgb:%2x/%2x/%2x");
    if len == 12 && v.len() == 3 {
        return rgb(&v, 0);
    }
    let v = scan(p, "#%2x%2x%2x");
    if len == 7 && v.len() == 3 {
        return rgb(&v, 0);
    }
    let v = scan(p, "%d,%d,%d");
    if v.len() == 3 {
        return join_rgb(v[0] as i64 as u8, v[1] as i64 as u8, v[2] as i64 as u8);
    }
    let v = scan(p, "rgb:%4x/%4x/%4x");
    if len == 18 && v.len() == 3 {
        return rgb(&v, 8);
    }
    let v = scan(p, "#%4x%4x%4x");
    if len == 13 && v.len() == 3 {
        return rgb(&v, 8);
    }
    let cmyk = scan(p, "cmyk:%f/%f/%f/%f");
    let cmy = scan(p, "cmy:%f/%f/%f");
    let parsed = if cmyk.len() == 4 {
        Some((cmyk[0], cmyk[1], cmyk[2], cmyk[3]))
    } else if cmy.len() == 3 {
        Some((cmy[0], cmy[1], cmy[2], 0.0))
    } else {
        None
    };
    let unit = |x: f64| (0.0..=1.0).contains(&x);
    if let Some((c, m, y, k)) = parsed {
        if unit(c) && unit(m) && unit(y) && unit(k) {
            return join_rgb(
                ((1.0 - c) * (1.0 - k) * 255.0) as u8,
                ((1.0 - m) * (1.0 - k) * 255.0) as u8,
                ((1.0 - y) * (1.0 - k) * 255.0) as u8,
            );
        }
    }
    byname(p.trim_matches(' '))
}

/// A pane's colours (struct colour_palette): its default foreground and background, the
/// colours its program set (OSC 4) and those `pane-colours` sets.
#[derive(Clone, Debug)]
pub struct Palette {
    pub fg: i32,
    pub bg: i32,
    pub palette: Option<Box<[i32; 256]>>,
    pub default_palette: Option<Box<[i32; 256]>>,
}

impl Default for Palette {
    fn default() -> Self {
        Palette {
            fg: 8,
            bg: 8,
            palette: None,
            default_palette: None,
        }
    }
}

impl Palette {
    /// A new palette (colour_palette_init).
    pub fn new() -> Self {
        Self::default()
    }

    /// Forgets what the program set (colour_palette_clear).
    pub fn clear(&mut self) {
        self.fg = 8;
        self.bg = 8;
        self.palette = None;
    }

    /// The colour a palette gives colour `n`, or -1 (colour_palette_get).
    pub fn get(&self, n: i32) -> i32 {
        let n = if (90..=97).contains(&n) {
            8 + n - 90
        } else if n & COLOUR_FLAG_256 != 0 {
            n & !COLOUR_FLAG_256
        } else if n >= 8 {
            return -1;
        } else {
            n
        };
        let Ok(i) = usize::try_from(n) else { return -1 };
        if i > 255 {
            return -1;
        }
        if let Some(p) = &self.palette {
            if p[i] != -1 {
                return p[i];
            }
        }
        if let Some(p) = &self.default_palette {
            if p[i] != -1 {
                return p[i];
            }
        }
        -1
    }

    /// Sets colour `n` (-1 unsets it); whether anything changed (colour_palette_set).
    pub fn set(&mut self, n: i32, c: i32) -> bool {
        if !(0..=255).contains(&n) {
            return false;
        }
        if c == -1 && self.palette.is_none() {
            return false;
        }
        self.palette.get_or_insert_with(|| Box::new([-1; 256]))[n as usize] = c;
        true
    }

    /// Builds the defaults from `pane-colours`' items, (index, colour)
    /// (colour_palette_from_option; the caller reads the option).
    pub fn from_option(&mut self, items: impl IntoIterator<Item = (u32, i32)>) {
        let mut items = items.into_iter().peekable();
        if items.peek().is_none() {
            self.default_palette = None;
            return;
        }
        let p = self
            .default_palette
            .get_or_insert_with(|| Box::new([-1; 256]));
        p.fill(-1);
        for (n, c) in items {
            if n < 256 {
                p[n as usize] = c;
            }
        }
    }
}

/// A colour from 0xRRGGBB (draw_colour_rgb).
pub const fn draw_colour_rgb(rgb: u32) -> i32 {
    join_rgb((rgb >> 16) as u8, (rgb >> 8) as u8, rgb as u8)
}

/// A colour from a 256-colour index (draw_colour_indexed).
pub const fn draw_colour_indexed(idx: u32) -> i32 {
    (idx & 0xff) as i32 | COLOUR_FLAG_256
}

/// Attributes' names, comma separated, `none` for none (attributes_tostring).
pub fn attributes_tostring(a: u16) -> String {
    use attr::*;
    if a == 0 {
        return "none".into();
    }
    let names = [
        (CHARSET, "acs"),
        (BRIGHT, "bright"),
        (DIM, "dim"),
        (UNDERSCORE, "underscore"),
        (BLINK, "blink"),
        (REVERSE, "reverse"),
        (HIDDEN, "hidden"),
        (ITALICS, "italics"),
        (STRIKETHROUGH, "strikethrough"),
        (UNDERSCORE_2, "double-underscore"),
        (UNDERSCORE_3, "curly-underscore"),
        (UNDERSCORE_4, "dotted-underscore"),
        (UNDERSCORE_5, "dashed-underscore"),
        (OVERLINE, "overline"),
        (NOATTR, "noattr"),
    ];
    names
        .iter()
        .filter(|(b, _)| a & b != 0)
        .map(|(_, n)| *n)
        .collect::<Vec<_>>()
        .join(",")
}

/// Attributes from names separated by space, comma or `|`; None if any is unknown
/// (attributes_fromstring's -1).
pub fn attributes_fromstring(s: &str) -> Option<u16> {
    use attr::*;
    const DELIMS: &[char] = &[' ', ',', '|'];
    const TABLE: [(&str, u16); 15] = [
        ("acs", CHARSET),
        ("bright", BRIGHT),
        ("bold", BRIGHT),
        ("dim", DIM),
        ("underscore", UNDERSCORE),
        ("blink", BLINK),
        ("reverse", REVERSE),
        ("hidden", HIDDEN),
        ("italics", ITALICS),
        ("strikethrough", STRIKETHROUGH),
        ("double-underscore", UNDERSCORE_2),
        ("curly-underscore", UNDERSCORE_3),
        ("dotted-underscore", UNDERSCORE_4),
        ("dashed-underscore", UNDERSCORE_5),
        ("overline", OVERLINE),
    ];
    if s.is_empty() || s.starts_with(DELIMS) || s.ends_with(DELIMS) {
        return None;
    }
    if s.eq_ignore_ascii_case("default") || s.eq_ignore_ascii_case("none") {
        return Some(0);
    }
    let mut a = 0;
    for word in s.split(DELIMS).filter(|w| !w.is_empty()) {
        a |= TABLE.iter().find(|(n, _)| n.eq_ignore_ascii_case(word))?.1;
    }
    Some(a)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn rgb_table_matches_tmux() {
        assert_eq!(rgb_of_256(17), 0x00005f | COLOUR_FLAG_RGB);
        assert_eq!(rgb_of_256(59), 0x5f5f5f | COLOUR_FLAG_RGB);
        assert_eq!(rgb_of_256(110), 0x87afd7 | COLOUR_FLAG_RGB);
        assert_eq!(rgb_of_256(231), 0xffffff | COLOUR_FLAG_RGB);
        assert_eq!(rgb_of_256(232), 0x080808 | COLOUR_FLAG_RGB);
        assert_eq!(rgb_of_256(255), 0xeeeeee | COLOUR_FLAG_RGB);
        assert_eq!(rgb_of_256(7), 0xc0c0c0 | COLOUR_FLAG_RGB);
    }

    #[test]
    fn names() {
        assert_eq!(fromstring("#ff0080"), join_rgb(0xff, 0, 0x80));
        assert_eq!(fromstring("#ff008g"), -1);
        assert_eq!(fromstring("colour42"), 42 | COLOUR_FLAG_256);
        assert_eq!(fromstring("Color256"), -1);
        assert_eq!(fromstring("brightred"), 91);
        assert_eq!(fromstring("91"), 91);
        assert_eq!(fromstring("Default"), 8);
        assert_eq!(fromstring("AliceBlue"), 0xf0f8ff | COLOUR_FLAG_RGB);
        assert_eq!(fromstring("yellow4"), 0x8b8b00 | COLOUR_FLAG_RGB);
        assert_eq!(fromstring("grey50"), join_rgb(127, 127, 127));
        assert_eq!(fromstring("gray"), 0xbebebe | COLOUR_FLAG_RGB);
        assert_eq!(fromstring("nosuch"), -1);
        for c in [0, 9, 91, 42 | COLOUR_FLAG_256, join_rgb(1, 2, 3)] {
            assert_eq!(fromstring(&tostring(c)), c);
        }
        assert_eq!(tostring(-1), "none");
    }

    #[test]
    fn nearest() {
        assert_eq!(find_rgb(0, 0, 0), 16 | COLOUR_FLAG_256);
        assert_eq!(find_rgb(0x80, 0x80, 0x80), 244 | COLOUR_FLAG_256);
        assert_eq!(find_rgb(0xff, 0, 0), 196 | COLOUR_FLAG_256);
    }

    #[test]
    fn x11() {
        assert_eq!(parse_x11("rgb:ff/00/80"), join_rgb(0xff, 0, 0x80));
        assert_eq!(parse_x11("rgb:ffff/0000/8080"), join_rgb(0xff, 0, 0x80));
        assert_eq!(parse_x11("#123456"), join_rgb(0x12, 0x34, 0x56));
        assert_eq!(parse_x11("1,2,3"), join_rgb(1, 2, 3));
        assert_eq!(parse_x11("cmy:0/1/1"), join_rgb(255, 0, 0));
        assert_eq!(parse_x11("cmyk:0/0/0/1"), join_rgb(0, 0, 0));
        assert_eq!(parse_x11(" red "), byname("red"));
        assert_eq!(parse_x11("bogus"), -1);
    }

    #[test]
    fn themes() {
        assert_eq!(totheme(0), Theme::Dark);
        assert_eq!(totheme(97), Theme::Light);
        assert_eq!(totheme(join_rgb(200, 200, 200)), Theme::Light);
        assert_eq!(totheme(8), Theme::Unknown);
    }

    #[test]
    fn palette() {
        let mut p = Palette::new();
        assert_eq!(p.get(1), -1);
        assert!(!p.set(1, -1));
        assert!(p.set(1, 0x123));
        assert_eq!(p.get(1), 0x123);
        assert_eq!(p.get(1 | COLOUR_FLAG_256), 0x123);
        p.from_option([(2, 5), (300, 6)]);
        assert_eq!(p.get(2), 5);
        assert_eq!(p.get(91), -1);
        p.clear();
        assert_eq!(p.get(1), -1);
        assert_eq!(p.get(2), 5);
    }

    #[test]
    fn attributes() {
        assert_eq!(attributes_tostring(0), "none");
        assert_eq!(
            attributes_tostring(attr::BRIGHT | attr::CHARSET),
            "acs,bright"
        );
        assert_eq!(
            attributes_fromstring("bold,italics"),
            Some(attr::BRIGHT | attr::ITALICS)
        );
        assert_eq!(
            attributes_fromstring("bold|dim reverse"),
            Some(attr::BRIGHT | attr::DIM | attr::REVERSE)
        );
        assert_eq!(attributes_fromstring("bold,"), None);
        assert_eq!(attributes_fromstring("None"), Some(0));
        assert_eq!(attributes_fromstring("blah"), None);
    }
}

/// X11's colour names (colour_byname's table).
const X11: &[(&str, i32)] = &[
    ("AliceBlue", 0xf0f8ff),
    ("AntiqueWhite", 0xfaebd7),
    ("AntiqueWhite1", 0xffefdb),
    ("AntiqueWhite2", 0xeedfcc),
    ("AntiqueWhite3", 0xcdc0b0),
    ("AntiqueWhite4", 0x8b8378),
    ("BlanchedAlmond", 0xffebcd),
    ("BlueViolet", 0x8a2be2),
    ("CadetBlue", 0x5f9ea0),
    ("CadetBlue1", 0x98f5ff),
    ("CadetBlue2", 0x8ee5ee),
    ("CadetBlue3", 0x7ac5cd),
    ("CadetBlue4", 0x53868b),
    ("CornflowerBlue", 0x6495ed),
    ("DarkBlue", 0x00008b),
    ("DarkCyan", 0x008b8b),
    ("DarkGoldenrod", 0xb8860b),
    ("DarkGoldenrod1", 0xffb90f),
    ("DarkGoldenrod2", 0xeead0e),
    ("DarkGoldenrod3", 0xcd950c),
    ("DarkGoldenrod4", 0x8b6508),
    ("DarkGray", 0xa9a9a9),
    ("DarkGreen", 0x006400),
    ("DarkGrey", 0xa9a9a9),
    ("DarkKhaki", 0xbdb76b),
    ("DarkMagenta", 0x8b008b),
    ("DarkOliveGreen", 0x556b2f),
    ("DarkOliveGreen1", 0xcaff70),
    ("DarkOliveGreen2", 0xbcee68),
    ("DarkOliveGreen3", 0xa2cd5a),
    ("DarkOliveGreen4", 0x6e8b3d),
    ("DarkOrange", 0xff8c00),
    ("DarkOrange1", 0xff7f00),
    ("DarkOrange2", 0xee7600),
    ("DarkOrange3", 0xcd6600),
    ("DarkOrange4", 0x8b4500),
    ("DarkOrchid", 0x9932cc),
    ("DarkOrchid1", 0xbf3eff),
    ("DarkOrchid2", 0xb23aee),
    ("DarkOrchid3", 0x9a32cd),
    ("DarkOrchid4", 0x68228b),
    ("DarkRed", 0x8b0000),
    ("DarkSalmon", 0xe9967a),
    ("DarkSeaGreen", 0x8fbc8f),
    ("DarkSeaGreen1", 0xc1ffc1),
    ("DarkSeaGreen2", 0xb4eeb4),
    ("DarkSeaGreen3", 0x9bcd9b),
    ("DarkSeaGreen4", 0x698b69),
    ("DarkSlateBlue", 0x483d8b),
    ("DarkSlateGray", 0x2f4f4f),
    ("DarkSlateGray1", 0x97ffff),
    ("DarkSlateGray2", 0x8deeee),
    ("DarkSlateGray3", 0x79cdcd),
    ("DarkSlateGray4", 0x528b8b),
    ("DarkSlateGrey", 0x2f4f4f),
    ("DarkTurquoise", 0x00ced1),
    ("DarkViolet", 0x9400d3),
    ("DeepPink", 0xff1493),
    ("DeepPink1", 0xff1493),
    ("DeepPink2", 0xee1289),
    ("DeepPink3", 0xcd1076),
    ("DeepPink4", 0x8b0a50),
    ("DeepSkyBlue", 0x00bfff),
    ("DeepSkyBlue1", 0x00bfff),
    ("DeepSkyBlue2", 0x00b2ee),
    ("DeepSkyBlue3", 0x009acd),
    ("DeepSkyBlue4", 0x00688b),
    ("DimGray", 0x696969),
    ("DimGrey", 0x696969),
    ("DodgerBlue", 0x1e90ff),
    ("DodgerBlue1", 0x1e90ff),
    ("DodgerBlue2", 0x1c86ee),
    ("DodgerBlue3", 0x1874cd),
    ("DodgerBlue4", 0x104e8b),
    ("FloralWhite", 0xfffaf0),
    ("ForestGreen", 0x228b22),
    ("GhostWhite", 0xf8f8ff),
    ("GreenYellow", 0xadff2f),
    ("HotPink", 0xff69b4),
    ("HotPink1", 0xff6eb4),
    ("HotPink2", 0xee6aa7),
    ("HotPink3", 0xcd6090),
    ("HotPink4", 0x8b3a62),
    ("IndianRed", 0xcd5c5c),
    ("IndianRed1", 0xff6a6a),
    ("IndianRed2", 0xee6363),
    ("IndianRed3", 0xcd5555),
    ("IndianRed4", 0x8b3a3a),
    ("LavenderBlush", 0xfff0f5),
    ("LavenderBlush1", 0xfff0f5),
    ("LavenderBlush2", 0xeee0e5),
    ("LavenderBlush3", 0xcdc1c5),
    ("LavenderBlush4", 0x8b8386),
    ("LawnGreen", 0x7cfc00),
    ("LemonChiffon", 0xfffacd),
    ("LemonChiffon1", 0xfffacd),
    ("LemonChiffon2", 0xeee9bf),
    ("LemonChiffon3", 0xcdc9a5),
    ("LemonChiffon4", 0x8b8970),
    ("LightBlue", 0xadd8e6),
    ("LightBlue1", 0xbfefff),
    ("LightBlue2", 0xb2dfee),
    ("LightBlue3", 0x9ac0cd),
    ("LightBlue4", 0x68838b),
    ("LightCoral", 0xf08080),
    ("LightCyan", 0xe0ffff),
    ("LightCyan1", 0xe0ffff),
    ("LightCyan2", 0xd1eeee),
    ("LightCyan3", 0xb4cdcd),
    ("LightCyan4", 0x7a8b8b),
    ("LightGoldenrod", 0xeedd82),
    ("LightGoldenrod1", 0xffec8b),
    ("LightGoldenrod2", 0xeedc82),
    ("LightGoldenrod3", 0xcdbe70),
    ("LightGoldenrod4", 0x8b814c),
    ("LightGoldenrodYellow", 0xfafad2),
    ("LightGray", 0xd3d3d3),
    ("LightGreen", 0x90ee90),
    ("LightGrey", 0xd3d3d3),
    ("LightPink", 0xffb6c1),
    ("LightPink1", 0xffaeb9),
    ("LightPink2", 0xeea2ad),
    ("LightPink3", 0xcd8c95),
    ("LightPink4", 0x8b5f65),
    ("LightSalmon", 0xffa07a),
    ("LightSalmon1", 0xffa07a),
    ("LightSalmon2", 0xee9572),
    ("LightSalmon3", 0xcd8162),
    ("LightSalmon4", 0x8b5742),
    ("LightSeaGreen", 0x20b2aa),
    ("LightSkyBlue", 0x87cefa),
    ("LightSkyBlue1", 0xb0e2ff),
    ("LightSkyBlue2", 0xa4d3ee),
    ("LightSkyBlue3", 0x8db6cd),
    ("LightSkyBlue4", 0x607b8b),
    ("LightSlateBlue", 0x8470ff),
    ("LightSlateGray", 0x778899),
    ("LightSlateGrey", 0x778899),
    ("LightSteelBlue", 0xb0c4de),
    ("LightSteelBlue1", 0xcae1ff),
    ("LightSteelBlue2", 0xbcd2ee),
    ("LightSteelBlue3", 0xa2b5cd),
    ("LightSteelBlue4", 0x6e7b8b),
    ("LightYellow", 0xffffe0),
    ("LightYellow1", 0xffffe0),
    ("LightYellow2", 0xeeeed1),
    ("LightYellow3", 0xcdcdb4),
    ("LightYellow4", 0x8b8b7a),
    ("LimeGreen", 0x32cd32),
    ("MediumAquamarine", 0x66cdaa),
    ("MediumBlue", 0x0000cd),
    ("MediumOrchid", 0xba55d3),
    ("MediumOrchid1", 0xe066ff),
    ("MediumOrchid2", 0xd15fee),
    ("MediumOrchid3", 0xb452cd),
    ("MediumOrchid4", 0x7a378b),
    ("MediumPurple", 0x9370db),
    ("MediumPurple1", 0xab82ff),
    ("MediumPurple2", 0x9f79ee),
    ("MediumPurple3", 0x8968cd),
    ("MediumPurple4", 0x5d478b),
    ("MediumSeaGreen", 0x3cb371),
    ("MediumSlateBlue", 0x7b68ee),
    ("MediumSpringGreen", 0x00fa9a),
    ("MediumTurquoise", 0x48d1cc),
    ("MediumVioletRed", 0xc71585),
    ("MidnightBlue", 0x191970),
    ("MintCream", 0xf5fffa),
    ("MistyRose", 0xffe4e1),
    ("MistyRose1", 0xffe4e1),
    ("MistyRose2", 0xeed5d2),
    ("MistyRose3", 0xcdb7b5),
    ("MistyRose4", 0x8b7d7b),
    ("NavajoWhite", 0xffdead),
    ("NavajoWhite1", 0xffdead),
    ("NavajoWhite2", 0xeecfa1),
    ("NavajoWhite3", 0xcdb38b),
    ("NavajoWhite4", 0x8b795e),
    ("NavyBlue", 0x000080),
    ("OldLace", 0xfdf5e6),
    ("OliveDrab", 0x6b8e23),
    ("OliveDrab1", 0xc0ff3e),
    ("OliveDrab2", 0xb3ee3a),
    ("OliveDrab3", 0x9acd32),
    ("OliveDrab4", 0x698b22),
    ("OrangeRed", 0xff4500),
    ("OrangeRed1", 0xff4500),
    ("OrangeRed2", 0xee4000),
    ("OrangeRed3", 0xcd3700),
    ("OrangeRed4", 0x8b2500),
    ("PaleGoldenrod", 0xeee8aa),
    ("PaleGreen", 0x98fb98),
    ("PaleGreen1", 0x9aff9a),
    ("PaleGreen2", 0x90ee90),
    ("PaleGreen3", 0x7ccd7c),
    ("PaleGreen4", 0x548b54),
    ("PaleTurquoise", 0xafeeee),
    ("PaleTurquoise1", 0xbbffff),
    ("PaleTurquoise2", 0xaeeeee),
    ("PaleTurquoise3", 0x96cdcd),
    ("PaleTurquoise4", 0x668b8b),
    ("PaleVioletRed", 0xdb7093),
    ("PaleVioletRed1", 0xff82ab),
    ("PaleVioletRed2", 0xee799f),
    ("PaleVioletRed3", 0xcd6889),
    ("PaleVioletRed4", 0x8b475d),
    ("PapayaWhip", 0xffefd5),
    ("PeachPuff", 0xffdab9),
    ("PeachPuff1", 0xffdab9),
    ("PeachPuff2", 0xeecbad),
    ("PeachPuff3", 0xcdaf95),
    ("PeachPuff4", 0x8b7765),
    ("PowderBlue", 0xb0e0e6),
    ("RebeccaPurple", 0x663399),
    ("RosyBrown", 0xbc8f8f),
    ("RosyBrown1", 0xffc1c1),
    ("RosyBrown2", 0xeeb4b4),
    ("RosyBrown3", 0xcd9b9b),
    ("RosyBrown4", 0x8b6969),
    ("RoyalBlue", 0x4169e1),
    ("RoyalBlue1", 0x4876ff),
    ("RoyalBlue2", 0x436eee),
    ("RoyalBlue3", 0x3a5fcd),
    ("RoyalBlue4", 0x27408b),
    ("SaddleBrown", 0x8b4513),
    ("SandyBrown", 0xf4a460),
    ("SeaGreen", 0x2e8b57),
    ("SeaGreen1", 0x54ff9f),
    ("SeaGreen2", 0x4eee94),
    ("SeaGreen3", 0x43cd80),
    ("SeaGreen4", 0x2e8b57),
    ("SkyBlue", 0x87ceeb),
    ("SkyBlue1", 0x87ceff),
    ("SkyBlue2", 0x7ec0ee),
    ("SkyBlue3", 0x6ca6cd),
    ("SkyBlue4", 0x4a708b),
    ("SlateBlue", 0x6a5acd),
    ("SlateBlue1", 0x836fff),
    ("SlateBlue2", 0x7a67ee),
    ("SlateBlue3", 0x6959cd),
    ("SlateBlue4", 0x473c8b),
    ("SlateGray", 0x708090),
    ("SlateGray1", 0xc6e2ff),
    ("SlateGray2", 0xb9d3ee),
    ("SlateGray3", 0x9fb6cd),
    ("SlateGray4", 0x6c7b8b),
    ("SlateGrey", 0x708090),
    ("SpringGreen", 0x00ff7f),
    ("SpringGreen1", 0x00ff7f),
    ("SpringGreen2", 0x00ee76),
    ("SpringGreen3", 0x00cd66),
    ("SpringGreen4", 0x008b45),
    ("SteelBlue", 0x4682b4),
    ("SteelBlue1", 0x63b8ff),
    ("SteelBlue2", 0x5cacee),
    ("SteelBlue3", 0x4f94cd),
    ("SteelBlue4", 0x36648b),
    ("VioletRed", 0xd02090),
    ("VioletRed1", 0xff3e96),
    ("VioletRed2", 0xee3a8c),
    ("VioletRed3", 0xcd3278),
    ("VioletRed4", 0x8b2252),
    ("WebGray", 0x808080),
    ("WebGreen", 0x008000),
    ("WebGrey", 0x808080),
    ("WebMaroon", 0x800000),
    ("WebPurple", 0x800080),
    ("WhiteSmoke", 0xf5f5f5),
    ("X11Gray", 0xbebebe),
    ("X11Green", 0x00ff00),
    ("X11Grey", 0xbebebe),
    ("X11Maroon", 0xb03060),
    ("X11Purple", 0xa020f0),
    ("YellowGreen", 0x9acd32),
    ("alice blue", 0xf0f8ff),
    ("antique white", 0xfaebd7),
    ("aqua", 0x00ffff),
    ("aquamarine", 0x7fffd4),
    ("aquamarine1", 0x7fffd4),
    ("aquamarine2", 0x76eec6),
    ("aquamarine3", 0x66cdaa),
    ("aquamarine4", 0x458b74),
    ("azure", 0xf0ffff),
    ("azure1", 0xf0ffff),
    ("azure2", 0xe0eeee),
    ("azure3", 0xc1cdcd),
    ("azure4", 0x838b8b),
    ("beige", 0xf5f5dc),
    ("bisque", 0xffe4c4),
    ("bisque1", 0xffe4c4),
    ("bisque2", 0xeed5b7),
    ("bisque3", 0xcdb79e),
    ("bisque4", 0x8b7d6b),
    ("black", 0x000000),
    ("blanched almond", 0xffebcd),
    ("blue violet", 0x8a2be2),
    ("blue", 0x0000ff),
    ("blue1", 0x0000ff),
    ("blue2", 0x0000ee),
    ("blue3", 0x0000cd),
    ("blue4", 0x00008b),
    ("brown", 0xa52a2a),
    ("brown1", 0xff4040),
    ("brown2", 0xee3b3b),
    ("brown3", 0xcd3333),
    ("brown4", 0x8b2323),
    ("burlywood", 0xdeb887),
    ("burlywood1", 0xffd39b),
    ("burlywood2", 0xeec591),
    ("burlywood3", 0xcdaa7d),
    ("burlywood4", 0x8b7355),
    ("cadet blue", 0x5f9ea0),
    ("chartreuse", 0x7fff00),
    ("chartreuse1", 0x7fff00),
    ("chartreuse2", 0x76ee00),
    ("chartreuse3", 0x66cd00),
    ("chartreuse4", 0x458b00),
    ("chocolate", 0xd2691e),
    ("chocolate1", 0xff7f24),
    ("chocolate2", 0xee7621),
    ("chocolate3", 0xcd661d),
    ("chocolate4", 0x8b4513),
    ("coral", 0xff7f50),
    ("coral1", 0xff7256),
    ("coral2", 0xee6a50),
    ("coral3", 0xcd5b45),
    ("coral4", 0x8b3e2f),
    ("cornflower blue", 0x6495ed),
    ("cornsilk", 0xfff8dc),
    ("cornsilk1", 0xfff8dc),
    ("cornsilk2", 0xeee8cd),
    ("cornsilk3", 0xcdc8b1),
    ("cornsilk4", 0x8b8878),
    ("crimson", 0xdc143c),
    ("cyan", 0x00ffff),
    ("cyan1", 0x00ffff),
    ("cyan2", 0x00eeee),
    ("cyan3", 0x00cdcd),
    ("cyan4", 0x008b8b),
    ("dark blue", 0x00008b),
    ("dark cyan", 0x008b8b),
    ("dark goldenrod", 0xb8860b),
    ("dark gray", 0xa9a9a9),
    ("dark green", 0x006400),
    ("dark grey", 0xa9a9a9),
    ("dark khaki", 0xbdb76b),
    ("dark magenta", 0x8b008b),
    ("dark olive green", 0x556b2f),
    ("dark orange", 0xff8c00),
    ("dark orchid", 0x9932cc),
    ("dark red", 0x8b0000),
    ("dark salmon", 0xe9967a),
    ("dark sea green", 0x8fbc8f),
    ("dark slate blue", 0x483d8b),
    ("dark slate gray", 0x2f4f4f),
    ("dark slate grey", 0x2f4f4f),
    ("dark turquoise", 0x00ced1),
    ("dark violet", 0x9400d3),
    ("deep pink", 0xff1493),
    ("deep sky blue", 0x00bfff),
    ("dim gray", 0x696969),
    ("dim grey", 0x696969),
    ("dodger blue", 0x1e90ff),
    ("firebrick", 0xb22222),
    ("firebrick1", 0xff3030),
    ("firebrick2", 0xee2c2c),
    ("firebrick3", 0xcd2626),
    ("firebrick4", 0x8b1a1a),
    ("floral white", 0xfffaf0),
    ("forest green", 0x228b22),
    ("fuchsia", 0xff00ff),
    ("gainsboro", 0xdcdcdc),
    ("ghost white", 0xf8f8ff),
    ("gold", 0xffd700),
    ("gold1", 0xffd700),
    ("gold2", 0xeec900),
    ("gold3", 0xcdad00),
    ("gold4", 0x8b7500),
    ("goldenrod", 0xdaa520),
    ("goldenrod1", 0xffc125),
    ("goldenrod2", 0xeeb422),
    ("goldenrod3", 0xcd9b1d),
    ("goldenrod4", 0x8b6914),
    ("green yellow", 0xadff2f),
    ("green", 0x00ff00),
    ("green1", 0x00ff00),
    ("green2", 0x00ee00),
    ("green3", 0x00cd00),
    ("green4", 0x008b00),
    ("honeydew", 0xf0fff0),
    ("honeydew1", 0xf0fff0),
    ("honeydew2", 0xe0eee0),
    ("honeydew3", 0xc1cdc1),
    ("honeydew4", 0x838b83),
    ("hot pink", 0xff69b4),
    ("indian red", 0xcd5c5c),
    ("indigo", 0x4b0082),
    ("ivory", 0xfffff0),
    ("ivory1", 0xfffff0),
    ("ivory2", 0xeeeee0),
    ("ivory3", 0xcdcdc1),
    ("ivory4", 0x8b8b83),
    ("khaki", 0xf0e68c),
    ("khaki1", 0xfff68f),
    ("khaki2", 0xeee685),
    ("khaki3", 0xcdc673),
    ("khaki4", 0x8b864e),
    ("lavender blush", 0xfff0f5),
    ("lavender", 0xe6e6fa),
    ("lawn green", 0x7cfc00),
    ("lemon chiffon", 0xfffacd),
    ("light blue", 0xadd8e6),
    ("light coral", 0xf08080),
    ("light cyan", 0xe0ffff),
    ("light goldenrod yellow", 0xfafad2),
    ("light goldenrod", 0xeedd82),
    ("light gray", 0xd3d3d3),
    ("light green", 0x90ee90),
    ("light grey", 0xd3d3d3),
    ("light pink", 0xffb6c1),
    ("light salmon", 0xffa07a),
    ("light sea green", 0x20b2aa),
    ("light sky blue", 0x87cefa),
    ("light slate blue", 0x8470ff),
    ("light slate gray", 0x778899),
    ("light slate grey", 0x778899),
    ("light steel blue", 0xb0c4de),
    ("light yellow", 0xffffe0),
    ("lime green", 0x32cd32),
    ("lime", 0x00ff00),
    ("linen", 0xfaf0e6),
    ("magenta", 0xff00ff),
    ("magenta1", 0xff00ff),
    ("magenta2", 0xee00ee),
    ("magenta3", 0xcd00cd),
    ("magenta4", 0x8b008b),
    ("maroon", 0xb03060),
    ("maroon1", 0xff34b3),
    ("maroon2", 0xee30a7),
    ("maroon3", 0xcd2990),
    ("maroon4", 0x8b1c62),
    ("medium aquamarine", 0x66cdaa),
    ("medium blue", 0x0000cd),
    ("medium orchid", 0xba55d3),
    ("medium purple", 0x9370db),
    ("medium sea green", 0x3cb371),
    ("medium slate blue", 0x7b68ee),
    ("medium spring green", 0x00fa9a),
    ("medium turquoise", 0x48d1cc),
    ("medium violet red", 0xc71585),
    ("midnight blue", 0x191970),
    ("mint cream", 0xf5fffa),
    ("misty rose", 0xffe4e1),
    ("moccasin", 0xffe4b5),
    ("navajo white", 0xffdead),
    ("navy blue", 0x000080),
    ("navy", 0x000080),
    ("old lace", 0xfdf5e6),
    ("olive drab", 0x6b8e23),
    ("olive", 0x808000),
    ("orange red", 0xff4500),
    ("orange", 0xffa500),
    ("orange1", 0xffa500),
    ("orange2", 0xee9a00),
    ("orange3", 0xcd8500),
    ("orange4", 0x8b5a00),
    ("orchid", 0xda70d6),
    ("orchid1", 0xff83fa),
    ("orchid2", 0xee7ae9),
    ("orchid3", 0xcd69c9),
    ("orchid4", 0x8b4789),
    ("pale goldenrod", 0xeee8aa),
    ("pale green", 0x98fb98),
    ("pale turquoise", 0xafeeee),
    ("pale violet red", 0xdb7093),
    ("papaya whip", 0xffefd5),
    ("peach puff", 0xffdab9),
    ("peru", 0xcd853f),
    ("pink", 0xffc0cb),
    ("pink1", 0xffb5c5),
    ("pink2", 0xeea9b8),
    ("pink3", 0xcd919e),
    ("pink4", 0x8b636c),
    ("plum", 0xdda0dd),
    ("plum1", 0xffbbff),
    ("plum2", 0xeeaeee),
    ("plum3", 0xcd96cd),
    ("plum4", 0x8b668b),
    ("powder blue", 0xb0e0e6),
    ("purple", 0xa020f0),
    ("purple1", 0x9b30ff),
    ("purple2", 0x912cee),
    ("purple3", 0x7d26cd),
    ("purple4", 0x551a8b),
    ("rebecca purple", 0x663399),
    ("red", 0xff0000),
    ("red1", 0xff0000),
    ("red2", 0xee0000),
    ("red3", 0xcd0000),
    ("red4", 0x8b0000),
    ("rosy brown", 0xbc8f8f),
    ("royal blue", 0x4169e1),
    ("saddle brown", 0x8b4513),
    ("salmon", 0xfa8072),
    ("salmon1", 0xff8c69),
    ("salmon2", 0xee8262),
    ("salmon3", 0xcd7054),
    ("salmon4", 0x8b4c39),
    ("sandy brown", 0xf4a460),
    ("sea green", 0x2e8b57),
    ("seashell", 0xfff5ee),
    ("seashell1", 0xfff5ee),
    ("seashell2", 0xeee5de),
    ("seashell3", 0xcdc5bf),
    ("seashell4", 0x8b8682),
    ("sienna", 0xa0522d),
    ("sienna1", 0xff8247),
    ("sienna2", 0xee7942),
    ("sienna3", 0xcd6839),
    ("sienna4", 0x8b4726),
    ("silver", 0xc0c0c0),
    ("sky blue", 0x87ceeb),
    ("slate blue", 0x6a5acd),
    ("slate gray", 0x708090),
    ("slate grey", 0x708090),
    ("snow", 0xfffafa),
    ("snow1", 0xfffafa),
    ("snow2", 0xeee9e9),
    ("snow3", 0xcdc9c9),
    ("snow4", 0x8b8989),
    ("spring green", 0x00ff7f),
    ("steel blue", 0x4682b4),
    ("tan", 0xd2b48c),
    ("tan1", 0xffa54f),
    ("tan2", 0xee9a49),
    ("tan3", 0xcd853f),
    ("tan4", 0x8b5a2b),
    ("teal", 0x008080),
    ("thistle", 0xd8bfd8),
    ("thistle1", 0xffe1ff),
    ("thistle2", 0xeed2ee),
    ("thistle3", 0xcdb5cd),
    ("thistle4", 0x8b7b8b),
    ("tomato", 0xff6347),
    ("tomato1", 0xff6347),
    ("tomato2", 0xee5c42),
    ("tomato3", 0xcd4f39),
    ("tomato4", 0x8b3626),
    ("turquoise", 0x40e0d0),
    ("turquoise1", 0x00f5ff),
    ("turquoise2", 0x00e5ee),
    ("turquoise3", 0x00c5cd),
    ("turquoise4", 0x00868b),
    ("violet red", 0xd02090),
    ("violet", 0xee82ee),
    ("web gray", 0x808080),
    ("web green", 0x008000),
    ("web grey", 0x808080),
    ("web maroon", 0x800000),
    ("web purple", 0x800080),
    ("wheat", 0xf5deb3),
    ("wheat1", 0xffe7ba),
    ("wheat2", 0xeed8ae),
    ("wheat3", 0xcdba96),
    ("wheat4", 0x8b7e66),
    ("white smoke", 0xf5f5f5),
    ("white", 0xffffff),
    ("x11 gray", 0xbebebe),
    ("x11 green", 0x00ff00),
    ("x11 grey", 0xbebebe),
    ("x11 maroon", 0xb03060),
    ("x11 purple", 0xa020f0),
    ("yellow green", 0x9acd32),
    ("yellow", 0xffff00),
    ("yellow1", 0xffff00),
    ("yellow2", 0xeeee00),
    ("yellow3", 0xcdcd00),
    ("yellow4", 0x8b8b00),
];
