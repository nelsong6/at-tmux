//! A terminal's description (tty-term.c): its capabilities by [`TermCode`], from the built-in
//! terminfo (P1's, the same on every OS, as the Windows build and the cargo Linux build had
//! it) or the window's own, with features and overrides applied.
//!
//! Stated differences: a capability's value is text (a `\0` written in an override ends it,
//! as the C's string did; a `\M-` byte above 0x7f reads as U+FFFD). Asking a number or flag
//! for its string, or the reverse, was fatal in the C and is "", 0 or false here.

use super::features;
use crate::draw::TermCode;
use ordos_platform::terminfo::{self, Param};

/// TERM_* flags.
pub mod flags {
    pub const COLOURS256: i32 = 0x1;
    pub const NOAM: i32 = 0x2;
    pub const DECSLRM: i32 = 0x4;
    pub const DECFRA: i32 = 0x8;
    pub const RGBCOLOURS: i32 = 0x10;
    pub const VT100LIKE: i32 = 0x20;
    pub const SIXEL: i32 = 0x40;
}

/// One capability's value (struct tty_code).
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub enum Code {
    #[default]
    None,
    String(String),
    Number(i32),
    Flag(bool),
}

/// What a capability holds (enum tty_code_type).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum CodeType {
    None,
    String,
    Number,
    Flag,
}

/// Each code's name and type, by [`TermCode`] (tty_term_codes).
pub static CODES: [(&str, CodeType); TermCode::COUNT] = [
    ("acsc", CodeType::String),
    ("am", CodeType::Flag),
    ("AX", CodeType::Flag),
    ("bce", CodeType::Flag),
    ("bel", CodeType::String),
    ("Bidi", CodeType::String),
    ("blink", CodeType::String),
    ("bold", CodeType::String),
    ("civis", CodeType::String),
    ("clear", CodeType::String),
    ("Clmg", CodeType::String),
    ("Cmg", CodeType::String),
    ("cnorm", CodeType::String),
    ("colors", CodeType::Number),
    ("Cr", CodeType::String),
    ("Cs", CodeType::String),
    ("csr", CodeType::String),
    ("cub", CodeType::String),
    ("cub1", CodeType::String),
    ("cud", CodeType::String),
    ("cud1", CodeType::String),
    ("cuf", CodeType::String),
    ("cuf1", CodeType::String),
    ("cup", CodeType::String),
    ("cuu", CodeType::String),
    ("cuu1", CodeType::String),
    ("cvvis", CodeType::String),
    ("dch", CodeType::String),
    ("dch1", CodeType::String),
    ("dim", CodeType::String),
    ("dl", CodeType::String),
    ("dl1", CodeType::String),
    ("Dsbp", CodeType::String),
    ("Dseks", CodeType::String),
    ("Dsfcs", CodeType::String),
    ("Dsmg", CodeType::String),
    ("E3", CodeType::String),
    ("ech", CodeType::String),
    ("ed", CodeType::String),
    ("el", CodeType::String),
    ("el1", CodeType::String),
    ("enacs", CodeType::String),
    ("Enbp", CodeType::String),
    ("Eneks", CodeType::String),
    ("Enfcs", CodeType::String),
    ("Enmg", CodeType::String),
    ("fsl", CodeType::String),
    ("Hls", CodeType::String),
    ("home", CodeType::String),
    ("hpa", CodeType::String),
    ("ich", CodeType::String),
    ("ich1", CodeType::String),
    ("il", CodeType::String),
    ("il1", CodeType::String),
    ("indn", CodeType::String),
    ("invis", CodeType::String),
    ("kcbt", CodeType::String),
    ("kcub1", CodeType::String),
    ("kcud1", CodeType::String),
    ("kcuf1", CodeType::String),
    ("kcuu1", CodeType::String),
    ("kDC", CodeType::String),
    ("kDC3", CodeType::String),
    ("kDC4", CodeType::String),
    ("kDC5", CodeType::String),
    ("kDC6", CodeType::String),
    ("kDC7", CodeType::String),
    ("kdch1", CodeType::String),
    ("kDN", CodeType::String),
    ("kDN3", CodeType::String),
    ("kDN4", CodeType::String),
    ("kDN5", CodeType::String),
    ("kDN6", CodeType::String),
    ("kDN7", CodeType::String),
    ("kend", CodeType::String),
    ("kEND", CodeType::String),
    ("kEND3", CodeType::String),
    ("kEND4", CodeType::String),
    ("kEND5", CodeType::String),
    ("kEND6", CodeType::String),
    ("kEND7", CodeType::String),
    ("kf1", CodeType::String),
    ("kf10", CodeType::String),
    ("kf11", CodeType::String),
    ("kf12", CodeType::String),
    ("kf13", CodeType::String),
    ("kf14", CodeType::String),
    ("kf15", CodeType::String),
    ("kf16", CodeType::String),
    ("kf17", CodeType::String),
    ("kf18", CodeType::String),
    ("kf19", CodeType::String),
    ("kf2", CodeType::String),
    ("kf20", CodeType::String),
    ("kf21", CodeType::String),
    ("kf22", CodeType::String),
    ("kf23", CodeType::String),
    ("kf24", CodeType::String),
    ("kf25", CodeType::String),
    ("kf26", CodeType::String),
    ("kf27", CodeType::String),
    ("kf28", CodeType::String),
    ("kf29", CodeType::String),
    ("kf3", CodeType::String),
    ("kf30", CodeType::String),
    ("kf31", CodeType::String),
    ("kf32", CodeType::String),
    ("kf33", CodeType::String),
    ("kf34", CodeType::String),
    ("kf35", CodeType::String),
    ("kf36", CodeType::String),
    ("kf37", CodeType::String),
    ("kf38", CodeType::String),
    ("kf39", CodeType::String),
    ("kf4", CodeType::String),
    ("kf40", CodeType::String),
    ("kf41", CodeType::String),
    ("kf42", CodeType::String),
    ("kf43", CodeType::String),
    ("kf44", CodeType::String),
    ("kf45", CodeType::String),
    ("kf46", CodeType::String),
    ("kf47", CodeType::String),
    ("kf48", CodeType::String),
    ("kf49", CodeType::String),
    ("kf5", CodeType::String),
    ("kf50", CodeType::String),
    ("kf51", CodeType::String),
    ("kf52", CodeType::String),
    ("kf53", CodeType::String),
    ("kf54", CodeType::String),
    ("kf55", CodeType::String),
    ("kf56", CodeType::String),
    ("kf57", CodeType::String),
    ("kf58", CodeType::String),
    ("kf59", CodeType::String),
    ("kf6", CodeType::String),
    ("kf60", CodeType::String),
    ("kf61", CodeType::String),
    ("kf62", CodeType::String),
    ("kf63", CodeType::String),
    ("kf7", CodeType::String),
    ("kf8", CodeType::String),
    ("kf9", CodeType::String),
    ("kHOM", CodeType::String),
    ("kHOM3", CodeType::String),
    ("kHOM4", CodeType::String),
    ("kHOM5", CodeType::String),
    ("kHOM6", CodeType::String),
    ("kHOM7", CodeType::String),
    ("khome", CodeType::String),
    ("kIC", CodeType::String),
    ("kIC3", CodeType::String),
    ("kIC4", CodeType::String),
    ("kIC5", CodeType::String),
    ("kIC6", CodeType::String),
    ("kIC7", CodeType::String),
    ("kich1", CodeType::String),
    ("kind", CodeType::String),
    ("kLFT", CodeType::String),
    ("kLFT3", CodeType::String),
    ("kLFT4", CodeType::String),
    ("kLFT5", CodeType::String),
    ("kLFT6", CodeType::String),
    ("kLFT7", CodeType::String),
    ("kmous", CodeType::String),
    ("knp", CodeType::String),
    ("kNXT", CodeType::String),
    ("kNXT3", CodeType::String),
    ("kNXT4", CodeType::String),
    ("kNXT5", CodeType::String),
    ("kNXT6", CodeType::String),
    ("kNXT7", CodeType::String),
    ("kpp", CodeType::String),
    ("kPRV", CodeType::String),
    ("kPRV3", CodeType::String),
    ("kPRV4", CodeType::String),
    ("kPRV5", CodeType::String),
    ("kPRV6", CodeType::String),
    ("kPRV7", CodeType::String),
    ("kri", CodeType::String),
    ("kRIT", CodeType::String),
    ("kRIT3", CodeType::String),
    ("kRIT4", CodeType::String),
    ("kRIT5", CodeType::String),
    ("kRIT6", CodeType::String),
    ("kRIT7", CodeType::String),
    ("kUP", CodeType::String),
    ("kUP3", CodeType::String),
    ("kUP4", CodeType::String),
    ("kUP5", CodeType::String),
    ("kUP6", CodeType::String),
    ("kUP7", CodeType::String),
    ("Ms", CodeType::String),
    ("Nobr", CodeType::String),
    ("ol", CodeType::String),
    ("op", CodeType::String),
    ("Rect", CodeType::String),
    ("rev", CodeType::String),
    ("RGB", CodeType::Flag),
    ("ri", CodeType::String),
    ("rin", CodeType::String),
    ("rmacs", CodeType::String),
    ("rmcup", CodeType::String),
    ("rmkx", CodeType::String),
    ("Se", CodeType::String),
    ("setab", CodeType::String),
    ("setaf", CodeType::String),
    ("setal", CodeType::String),
    ("setrgbb", CodeType::String),
    ("setrgbf", CodeType::String),
    ("Setulc", CodeType::String),
    ("Setulc1", CodeType::String),
    ("sgr0", CodeType::String),
    ("sitm", CodeType::String),
    ("smacs", CodeType::String),
    ("smcup", CodeType::String),
    ("smkx", CodeType::String),
    ("Smol", CodeType::String),
    ("smso", CodeType::String),
    ("smul", CodeType::String),
    ("Smulx", CodeType::String),
    ("smxx", CodeType::String),
    ("Sxl", CodeType::Flag),
    ("Ss", CodeType::String),
    ("Swd", CodeType::String),
    ("Sync", CodeType::String),
    ("Tc", CodeType::Flag),
    ("tsl", CodeType::String),
    ("U8", CodeType::Number),
    ("vpa", CodeType::String),
    ("XT", CodeType::Flag),
];

/// A code's name (tty_term_codes[code].name).
pub fn code_name(code: TermCode) -> &'static str {
    CODES[code as usize].0
}

fn log_debug(text: &str) {
    ordos_platform::debug(text);
}

/// A terminal's description (struct tty_term).
#[derive(Clone, Debug)]
pub struct Term {
    pub name: String,
    /// The features applied (bits of [`features::FEATURES`]).
    pub features: i32,
    /// The ACS character each line-drawing key maps to, 0 where none.
    pub acs: [u8; 256],
    /// Indexed by [`TermCode`].
    pub codes: Vec<Code>,
    /// [`flags`].
    pub flags: i32,
}

/// What a terminal is described from beside its capabilities: the server's
/// `terminal-features` and `terminal-overrides` (each item as the option holds it) and the
/// client's COLORTERM.
#[derive(Clone, Copy, Debug, Default)]
pub struct TermOptions<'a> {
    pub features: &'a [String],
    pub overrides: &'a [String],
    pub colorterm: Option<&'a str>,
}

/// Strips terminfo padding (`$<...>`) from a string (tty_term_strip).
fn strip(s: &str) -> String {
    if !s.contains('$') {
        return s.to_string();
    }
    let b = s.as_bytes();
    let mut out = Vec::with_capacity(b.len());
    let mut i = 0;
    while i < b.len() {
        if b[i] == b'$' && b.get(i + 1) == Some(&b'<') {
            while i < b.len() && b[i] != b'>' {
                i += 1;
            }
            if i < b.len() && b[i] == b'>' {
                i += 1;
            }
            if i >= b.len() {
                break;
            }
        }
        out.push(b[i]);
        if out.len() == 8192 - 1 {
            break;
        }
        i += 1;
    }
    String::from_utf8_lossy(&out).into_owned()
}

/// The next `:`-separated item of an override or feature string, `::` being a literal colon,
/// moving `offset` past it (tty_term_override_next). None at the end, or for an item past the
/// C's 8191 bytes.
pub fn override_next(s: &str, offset: &mut usize) -> Option<String> {
    let b = s.as_bytes();
    let mut at = *offset;
    if at >= b.len() {
        return None;
    }
    let mut value = Vec::new();
    while at < b.len() {
        if b[at] == b':' {
            if b.get(at + 1) == Some(&b':') {
                value.push(b':');
                at += 2;
            } else {
                break;
            }
        } else {
            value.push(b[at]);
            at += 1;
        }
        if value.len() == 8192 - 1 {
            return None;
        }
    }
    *offset = if at < b.len() { at + 1 } else { at };
    Some(String::from_utf8_lossy(&value).into_owned())
}

/// Decodes vis(3) escapes (strunvis): `\E`, `\a`, `\n`, octal, `\^X`, `\M-x` and the rest.
/// None where the C returned -1.
pub fn strunvis(src: &str) -> Option<Vec<u8>> {
    #[derive(PartialEq)]
    enum S {
        Ground,
        Start,
        Meta,
        Meta1,
        Ctrl,
        Octal2,
        Octal3,
    }
    // What unvis returned: a byte (Valid), a byte and this character again (Push), nothing
    // yet, or a bad sequence.
    enum R {
        Valid,
        Push,
        Nothing,
        Bad,
    }
    let mut out = Vec::new();
    let mut state = S::Ground;
    let mut cp: u8 = 0;
    for &c in src.as_bytes() {
        loop {
            let r = match state {
                S::Ground => {
                    if c == b'\\' {
                        state = S::Start;
                        R::Nothing
                    } else {
                        cp = c;
                        R::Valid
                    }
                }
                S::Start => {
                    state = S::Ground;
                    match c {
                        b'\\' => {
                            cp = c;
                            R::Valid
                        }
                        b'0'..=b'7' => {
                            cp = c - b'0';
                            state = S::Octal2;
                            R::Nothing
                        }
                        b'M' => {
                            cp = 0o200;
                            state = S::Meta;
                            R::Nothing
                        }
                        b'^' => {
                            cp = 0;
                            state = S::Ctrl;
                            R::Nothing
                        }
                        b'n' => {
                            cp = b'\n';
                            R::Valid
                        }
                        b'r' => {
                            cp = b'\r';
                            R::Valid
                        }
                        b'b' => {
                            cp = 0x08;
                            R::Valid
                        }
                        b'a' => {
                            cp = 0x07;
                            R::Valid
                        }
                        b'v' => {
                            cp = 0x0b;
                            R::Valid
                        }
                        b't' => {
                            cp = b'\t';
                            R::Valid
                        }
                        b'f' => {
                            cp = 0x0c;
                            R::Valid
                        }
                        b's' => {
                            cp = b' ';
                            R::Valid
                        }
                        b'E' => {
                            cp = 0x1b;
                            R::Valid
                        }
                        // A hidden newline or marker.
                        b'\n' | b'$' => R::Nothing,
                        _ => R::Bad,
                    }
                }
                S::Meta => {
                    if c == b'-' {
                        state = S::Meta1;
                        R::Nothing
                    } else if c == b'^' {
                        state = S::Ctrl;
                        R::Nothing
                    } else {
                        state = S::Ground;
                        R::Bad
                    }
                }
                S::Meta1 => {
                    state = S::Ground;
                    cp |= c;
                    R::Valid
                }
                S::Ctrl => {
                    if c == b'?' {
                        cp |= 0o177;
                    } else {
                        cp |= c & 0o37;
                    }
                    state = S::Ground;
                    R::Valid
                }
                S::Octal2 => {
                    if (b'0'..=b'7').contains(&c) {
                        cp = (cp << 3).wrapping_add(c - b'0');
                        state = S::Octal3;
                        R::Nothing
                    } else {
                        state = S::Ground;
                        R::Push
                    }
                }
                S::Octal3 => {
                    state = S::Ground;
                    if (b'0'..=b'7').contains(&c) {
                        cp = (cp << 3).wrapping_add(c - b'0');
                        R::Valid
                    } else {
                        R::Push
                    }
                }
            };
            match r {
                R::Valid => {
                    out.push(cp);
                    break;
                }
                R::Push => out.push(cp),
                R::Nothing => break,
                R::Bad => return None,
            }
        }
    }
    match state {
        S::Octal2 | S::Octal3 => out.push(cp),
        S::Ground => {}
        _ => return None,
    }
    Some(out)
}

/// Text from decoded bytes as the C's string held it: up to the first NUL.
fn c_string(bytes: &[u8]) -> String {
    let end = bytes.iter().position(|&b| b == 0).unwrap_or(bytes.len());
    String::from_utf8_lossy(&bytes[..end]).into_owned()
}

fn truncate_bytes(s: &mut String, max: usize) {
    if s.len() > max {
        let mut end = max;
        while !s.is_char_boundary(end) {
            end -= 1;
        }
        s.truncate(end);
    }
}

impl Term {
    fn empty(name: &str) -> Term {
        Term {
            name: name.to_string(),
            features: 0,
            acs: [0; 256],
            codes: vec![Code::None; TermCode::COUNT],
            flags: 0,
        }
    }

    /// Applies `name=value`, `name` or `name@` items, `:`-separated (tty_term_apply).
    pub fn apply(&mut self, capabilities: &str, quiet: bool) {
        let mut offset = 0;
        while let Some(s) = override_next(capabilities, &mut offset) {
            if s.is_empty() {
                continue;
            }
            let (name, value, remove) = if let Some(eq) = s.find('=') {
                let raw = &s[eq + 1..];
                let value = match strunvis(raw) {
                    Some(v) => c_string(&v),
                    None => raw.to_string(),
                };
                (s[..eq].to_string(), value, false)
            } else if let Some(stripped) = s.strip_suffix('@') {
                (stripped.to_string(), String::new(), true)
            } else {
                (s.clone(), String::new(), false)
            };

            if !quiet {
                if remove {
                    log_debug(&format!("{} override: {}@", self.name, name));
                } else if value.is_empty() {
                    log_debug(&format!("{} override: {}", self.name, name));
                } else {
                    log_debug(&format!("{} override: {}={}", self.name, name, value));
                }
            }

            for (i, (code_name, kind)) in CODES.iter().enumerate() {
                if *code_name != name {
                    continue;
                }
                // No bidi isolates: they are bytes for a parser.
                if i == TermCode::Bidi as usize {
                    continue;
                }
                if remove {
                    self.codes[i] = Code::None;
                    continue;
                }
                match kind {
                    CodeType::None => {}
                    CodeType::String => self.codes[i] = Code::String(value.clone()),
                    CodeType::Number => {
                        if let Ok(n) = crate::options::strtonum(&value, 0, i32::MAX as i64) {
                            self.codes[i] = Code::Number(n as i32);
                        }
                    }
                    CodeType::Flag => self.codes[i] = Code::Flag(true),
                }
            }
        }
    }

    /// Applies `terminal-overrides` and works out the flags and ACS table that follow from the
    /// capabilities (tty_term_apply_overrides).
    pub fn apply_overrides(&mut self, overrides: &[String]) {
        for s in overrides {
            let mut offset = 0;
            if let Some(first) = override_next(s, &mut offset) {
                if crate::objects::fnmatch(&first, &self.name, false) {
                    let rest = s[offset..].to_string();
                    self.apply(&rest, false);
                }
            }
        }

        // Client output passes through the Windows console, which does not keep DECSLRM:
        // scrolling to clear a pane would clear whole rows, its neighbours' too. Never from
        // probes, features or a hand-over's capabilities.
        if cfg!(windows) {
            self.apply("Enmg@:Dsmg@:Clmg@:Cmg@", true);
        }

        log_debug(&format!(
            "SIXEL flag is {}",
            (self.flags & flags::SIXEL != 0) as i32
        ));

        if self.has(TermCode::Setrgbf) && self.has(TermCode::Setrgbb) {
            self.flags |= flags::RGBCOLOURS;
        } else {
            self.flags &= !flags::RGBCOLOURS;
        }
        log_debug(&format!(
            "RGBCOLOURS flag is {}",
            (self.flags & flags::RGBCOLOURS != 0) as i32
        ));

        if self.has(TermCode::Cmg) && self.has(TermCode::Clmg) {
            self.flags |= flags::DECSLRM;
        } else {
            self.flags &= !flags::DECSLRM;
        }
        log_debug(&format!(
            "DECSLRM flag is {}",
            (self.flags & flags::DECSLRM != 0) as i32
        ));

        if self.has(TermCode::Rect) {
            self.flags |= flags::DECFRA;
        } else {
            self.flags &= !flags::DECFRA;
        }
        log_debug(&format!(
            "DECFRA flag is {}",
            (self.flags & flags::DECFRA != 0) as i32
        ));

        // Without am the terminal wraps a column short; tty.c works around it.
        if !self.flag(TermCode::Am) {
            self.flags |= flags::NOAM;
        } else {
            self.flags &= !flags::NOAM;
        }
        log_debug(&format!(
            "NOAM flag is {}",
            (self.flags & flags::NOAM != 0) as i32
        ));

        // The ACS table; with none, the nearest ASCII.
        self.acs = [0; 256];
        let acs = if self.has(TermCode::Acsc) {
            self.string(TermCode::Acsc).as_bytes().to_vec()
        } else {
            b"a#j+k+l+m+n+o-p-q-r-s-t+u+v+w+x|y<z>~.".to_vec()
        };
        for pair in acs.as_chunks::<2>().0 {
            self.acs[pair[0] as usize] = pair[1];
        }
    }

    /// Describes a terminal from its capabilities (`name`, `value` each), the features asked
    /// for (`feat`, which this adds to) and the server's options (tty_term_create). The error
    /// is the C's cause.
    pub fn create(
        name: &str,
        caps: &[(String, String)],
        feat: &mut i32,
        opts: &TermOptions<'_>,
        client_name: &str,
    ) -> Result<Term, String> {
        log_debug(&format!("adding term {}", name));
        let mut term = Term::empty(name);

        for (cap, value) in caps {
            if cap.is_empty() {
                continue;
            }
            for (j, (code_name, kind)) in CODES.iter().enumerate() {
                if code_name != cap {
                    continue;
                }
                term.codes[j] = match kind {
                    CodeType::None => Code::None,
                    CodeType::String => Code::String(strip(value)),
                    CodeType::Number => match crate::options::strtonum(value, 0, i32::MAX as i64) {
                        Ok(n) => Code::Number(n as i32),
                        Err(e) => {
                            log_debug(&format!("{}: {}", code_name, e));
                            Code::None
                        }
                    },
                    CodeType::Flag => Code::Flag(value.starts_with('1')),
                };
            }
        }

        // terminal-features: on Windows the pattern is a part of the name, else fnmatch.
        for s in opts.features {
            let mut offset = 0;
            if let Some(first) = override_next(s, &mut offset) {
                let matched = if cfg!(windows) {
                    term.name.contains(first.as_str())
                } else {
                    crate::objects::fnmatch(&first, &term.name, false)
                };
                if matched {
                    features::add(feat, &s[offset..], ":");
                }
            }
        }

        if let Some(colorterm) = opts.colorterm {
            log_debug(&format!("{} COLORTERM={}", client_name, colorterm));
            if colorterm.eq_ignore_ascii_case("truecolor")
                || colorterm.eq_ignore_ascii_case("24bit")
            {
                features::add(feat, "RGB", ",");
            } else if colorterm.contains("256") {
                features::add(feat, "256", ",");
            }
        }

        // Windows Terminal and conhost always take 256 and RGB colours, and the replies that
        // would say so may come too late, so they are always on there.
        if cfg!(windows) {
            features::add(feat, "256,RGB", ",");
        }

        term.apply_overrides(opts.overrides);

        if !term.has(TermCode::Clear) {
            return Err("terminal does not support clear".to_string());
        }
        if !term.has(TermCode::Cup) {
            return Err("terminal does not support cup".to_string());
        }

        // XT, or clear starting with CSI: the terminal is VT100-like, so device attributes
        // are asked and a few features it takes or ignores are added.
        if term.flag(TermCode::Xt) || term.string(TermCode::Clear).starts_with("\x1b[") {
            term.flags |= flags::VT100LIKE;
            features::add(feat, "bpaste,focus,title", ",");
        }

        if (term.flag(TermCode::Tc) || term.has(TermCode::Rgb))
            && (!term.has(TermCode::Setrgbf) || !term.has(TermCode::Setrgbb))
        {
            features::add(feat, "RGB", ",");
        }

        if features::apply(&mut term, *feat) {
            term.apply_overrides(opts.overrides);
        }

        for code in TermCode::ALL {
            log_debug(&format!("{}{}", name, term.describe(code)));
        }
        Ok(term)
    }

    /// The window's terminal (tty-cells.c), built in: everything the window draws, so tty.c
    /// never takes a fallback for want of a capability, and no sixel. Its strings are empty:
    /// none is sent, each code becomes a cell operation (tty_term_create_cells).
    pub fn create_cells() -> Term {
        let mut term = Term::empty("at-terminal");
        for (i, (_, kind)) in CODES.iter().enumerate() {
            term.codes[i] = match kind {
                CodeType::None => Code::None,
                CodeType::String => Code::String(String::new()),
                CodeType::Number if i == TermCode::Colors as usize => Code::Number(256),
                CodeType::Number => Code::Number(1),
                CodeType::Flag if i == TermCode::Sxl as usize => Code::None,
                CodeType::Flag => Code::Flag(true),
            };
        }
        term.flags = flags::COLOURS256 | flags::RGBCOLOURS | flags::DECSLRM | flags::VT100LIKE;
        term
    }

    pub fn has(&self, code: TermCode) -> bool {
        self.codes[code as usize] != Code::None
    }

    /// A string capability, "" when missing (tty_term_string).
    pub fn string(&self, code: TermCode) -> &str {
        match &self.codes[code as usize] {
            Code::String(s) => s,
            _ => "",
        }
    }

    fn expand(&self, code: TermCode, params: &[Param<'_>]) -> Vec<u8> {
        terminfo::tparm(self.string(code), params)
    }

    /// A string capability with one number (tty_term_string_i).
    pub fn string_i(&self, code: TermCode, a: i32) -> Vec<u8> {
        self.expand(code, &[Param::Int(a as i64)])
    }

    pub fn string_ii(&self, code: TermCode, a: i32, b: i32) -> Vec<u8> {
        self.expand(code, &[Param::Int(a as i64), Param::Int(b as i64)])
    }

    pub fn string_iii(&self, code: TermCode, a: i32, b: i32, c: i32) -> Vec<u8> {
        self.expand(
            code,
            &[
                Param::Int(a as i64),
                Param::Int(b as i64),
                Param::Int(c as i64),
            ],
        )
    }

    pub fn string_s(&self, code: TermCode, a: &str) -> Vec<u8> {
        self.expand(code, &[Param::Str(a)])
    }

    pub fn string_ss(&self, code: TermCode, a: &str, b: &str) -> Vec<u8> {
        self.expand(code, &[Param::Str(a), Param::Str(b)])
    }

    /// A number capability, 0 when missing (tty_term_number).
    pub fn number(&self, code: TermCode) -> i32 {
        match self.codes[code as usize] {
            Code::Number(n) => n,
            _ => 0,
        }
    }

    /// A flag capability, false when missing (tty_term_flag).
    pub fn flag(&self, code: TermCode) -> bool {
        matches!(self.codes[code as usize], Code::Flag(true))
    }

    /// One code as the log and `server info` show it (tty_term_describe).
    pub fn describe(&self, code: TermCode) -> String {
        use crate::screen::utf8::{strvis, VIS_CSTYLE, VIS_NL, VIS_OCTAL, VIS_TAB};
        let n = code as usize;
        let name = CODES[n].0;
        let mut s = match &self.codes[n] {
            Code::None => format!("{:4}: {}: [missing]", n, name),
            Code::String(v) => {
                let mut out = strvis(v.as_bytes(), VIS_OCTAL | VIS_CSTYLE | VIS_TAB | VIS_NL);
                truncate_bytes(&mut out, 127);
                format!("{:4}: {}: (string) {}", n, name, out)
            }
            Code::Number(v) => format!("{:4}: {}: (number) {}", n, name, v),
            Code::Flag(v) => {
                format!(
                    "{:4}: {}: (flag) {}",
                    n,
                    name,
                    if *v { "true" } else { "false" }
                )
            }
        };
        truncate_bytes(&mut s, 255);
        s
    }
}

/// The capabilities of terminal `name` (tty_term_read_list): the built-in table, whatever the
/// name, as (name, value) pairs.
pub fn read_list(name: &str) -> Result<Vec<(String, String)>, String> {
    let caps = terminfo::capabilities(name)
        .ok_or_else(|| format!("missing or unsuitable terminal: {}", name))?;
    Ok(caps)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn unvis_decodes_as_the_c_did() {
        assert_eq!(strunvis(r"\E[?2004h").unwrap(), b"\x1b[?2004h");
        assert_eq!(strunvis(r"\a\n\t\s\\").unwrap(), b"\x07\n\t \\");
        assert_eq!(strunvis(r"\033x\0").unwrap(), b"\x1bx\x00");
        assert_eq!(strunvis(r"\^G\^?").unwrap(), b"\x07\x7f");
        assert_eq!(strunvis(r"\M-a").unwrap(), b"\xe1");
        assert_eq!(strunvis(r"\q"), None);
        assert_eq!(strunvis(r"ab\"), None);
    }

    #[test]
    fn override_items_split_at_single_colons() {
        let s = "xterm*:Ms=a::b:Tc";
        let mut at = 0;
        assert_eq!(override_next(s, &mut at).as_deref(), Some("xterm*"));
        assert_eq!(override_next(s, &mut at).as_deref(), Some("Ms=a:b"));
        assert_eq!(override_next(s, &mut at).as_deref(), Some("Tc"));
        assert_eq!(override_next(s, &mut at), None);
    }

    #[test]
    fn padding_is_stripped() {
        assert_eq!(strip("\x1b[H$<5>\x1b[2J"), "\x1b[H\x1b[2J");
        assert_eq!(strip("abc$<5"), "abc");
    }

    fn builtin(overrides: &[String], features: &[String]) -> (Term, i32) {
        let caps = read_list("ordos-256color").unwrap();
        let mut feat = 0;
        let opts = TermOptions {
            features,
            overrides,
            colorterm: None,
        };
        let term = Term::create("ordos-256color", &caps, &mut feat, &opts, "client-1").unwrap();
        (term, feat)
    }

    #[test]
    fn the_builtin_terminal_is_described() {
        let (term, feat) = builtin(&[], &[]);
        assert!(term.flags & flags::VT100LIKE != 0);
        // Windows always adds 256 and RGB; elsewhere the colours come from colors=256.
        assert_eq!(term.flags & flags::COLOURS256 != 0, cfg!(windows));
        assert_eq!(term.number(TermCode::Colors), 256);
        assert!(term.flag(TermCode::Am));
        assert!(term.flags & flags::NOAM == 0);
        assert_eq!(term.string_ii(TermCode::Cup, 2, 4), b"\x1b[3;5H");
        assert_eq!(term.acs[b'q' as usize], b'q');
        assert_eq!(term.features, feat);
        let names = features::names(feat);
        assert!(names.contains("bpaste") && names.contains("focus") && names.contains("title"));
        if cfg!(windows) {
            assert!(names.contains("RGB"));
            assert!(term.flags & flags::RGBCOLOURS != 0);
        }
        assert_eq!(term.describe(TermCode::Am), "   1: am: (flag) true");
        assert_eq!(
            term.describe(TermCode::Colors),
            "  13: colors: (number) 256"
        );
        assert_eq!(
            term.describe(TermCode::Cuf1),
            r"  22: cuf1: (string) \033[C"
        );
        assert_eq!(term.describe(TermCode::Ms), " 193: Ms: [missing]");
    }

    #[test]
    fn overrides_and_features_apply_by_pattern() {
        let overrides = vec![r"ordos*:Ms=\E]52;%p1%s;%p2%s\a:am@:Bidi=x".to_string()];
        // Windows matches terminal-features by part of the name, elsewhere by fnmatch.
        let pattern = if cfg!(windows) { "ordos" } else { "ordos*" };
        let features = vec![format!("{pattern}:sixel:margins")];
        let (term, _) = builtin(&overrides, &features);
        assert_eq!(
            term.string_ss(TermCode::Ms, "c", "eA=="),
            b"\x1b]52;c;eA==\x07"
        );
        assert!(!term.has(TermCode::Am));
        assert!(term.flags & flags::NOAM != 0);
        assert!(!term.has(TermCode::Bidi));
        assert!(term.flags & flags::SIXEL != 0);
        assert!(term.flag(TermCode::Sxl));
        // Windows' console keeps no DECSLRM, so margins never stay there.
        assert_eq!(term.has(TermCode::Cmg), !cfg!(windows));
        assert_eq!(term.flags & flags::DECSLRM != 0, !cfg!(windows));

        let other = vec!["xterm*:Ms=x".to_string()];
        let (term, _) = builtin(&other, &[]);
        assert!(!term.has(TermCode::Ms));
    }

    #[test]
    fn the_window_terminal_has_everything_but_sixel() {
        let term = Term::create_cells();
        assert_eq!(term.number(TermCode::Colors), 256);
        assert_eq!(term.number(TermCode::U8), 1);
        assert!(term.flag(TermCode::Am));
        assert!(!term.has(TermCode::Sxl));
        assert_eq!(term.string(TermCode::Cup), "");
        assert!(term.has(TermCode::Cup));
    }
}
