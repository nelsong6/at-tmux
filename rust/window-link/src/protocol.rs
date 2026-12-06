//! at-protocol (dep/at-protocol's at_protocol.c, ATT-7): the in-band language the sessions role
//! and a terminal that speaks it say to each other inside the terminal stream, as an APC string
//! `ESC _ at; <base64 bytes> ESC \`. Pictures go by ID: stored once with the grid of cells the
//! whole picture fills, then placed by ID, any cells of that grid at any screen cells, and
//! dropped by ID.
//!
//! The bytes before base64: a kind byte, then its fields, each number four bytes little-endian;
//! a hello's version and a background's effect are a length byte and the bytes; a picture's
//! pixels follow their length; the effects are their count, then the names' length and the
//! names, each ended by '\0'.

/// An APC string starting with this is one of ours.
pub const PREFIX: &str = "at;";
/// The most a hello's version may be, bytes.
pub const VERSION_MAX: usize = 63;
/// The most an effect's name may be, bytes.
pub const EFFECT_MAX: usize = 63;
/// A spare-space's row when the spare pixels go nowhere in particular.
pub const SPARE_NONE: u32 = 0xffff_ffff;

/// The version of the language this build speaks: the language's commit the build pinned
/// (at_language::VERSION, read from the language's checkout as the crate builds), never typed
/// by hand. Two sides whose versions differ don't speak.
pub fn version() -> &'static str {
    at_language::VERSION
}

/// A message's kind, by its byte on the wire.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
#[repr(u8)]
pub enum Kind {
    Hello = 1,
    ImageStore = 2,
    ImagePlace = 3,
    ImageDrop = 4,
    SpareSpace = 5,
    Background = 6,
    Effects = 7,
}

impl Kind {
    /// Its name, for logs (at_proto_kind_name).
    pub fn name(self) -> &'static str {
        match self {
            Kind::Hello => "hello",
            Kind::ImageStore => "image-store",
            Kind::ImagePlace => "image-place",
            Kind::ImageDrop => "image-drop",
            Kind::SpareSpace => "spare-space",
            Kind::Background => "background",
            Kind::Effects => "effects",
        }
    }
}

/// How a picture's pixels are laid out: its bytes a pixel.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
#[repr(u8)]
pub enum Pixels {
    Rgb = 3,
    Rgba = 4,
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct ImageStore {
    /// Never 0.
    pub id: u32,
    pub width: u32,
    pub height: u32,
    /// The cells the whole picture fills, a grid a placement names cells of.
    pub cols: u32,
    pub rows: u32,
    pub format: Pixels,
    /// width * height * format bytes, rows top down.
    pub pixels: Vec<u8>,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct ImagePlace {
    pub id: u32,
    /// The first screen cell, from 0.
    pub col: u32,
    pub row: u32,
    /// The first cell of the picture's grid shown.
    pub src_col: u32,
    pub src_row: u32,
    /// The cells shown, from both.
    pub cols: u32,
    pub rows: u32,
}

/// One message (at_proto_msg).
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum Msg {
    /// The version this side speaks.
    Hello(String),
    ImageStore(ImageStore),
    ImagePlace(ImagePlace),
    ImageDrop(u32),
    /// Where the spare pixels go (ATT-37): above this row, or [`SPARE_NONE`].
    SpareSpace(u32),
    /// The effect behind the window on screen (ATT-43), empty for none.
    Background(String),
    /// The effects a terminal can draw (ATT-43), none empty.
    Effects(Vec<String>),
}

impl Msg {
    pub fn kind(&self) -> Kind {
        match self {
            Msg::Hello(_) => Kind::Hello,
            Msg::ImageStore(_) => Kind::ImageStore,
            Msg::ImagePlace(_) => Kind::ImagePlace,
            Msg::ImageDrop(_) => Kind::ImageDrop,
            Msg::SpareSpace(_) => Kind::SpareSpace,
            Msg::Background(_) => Kind::Background,
            Msg::Effects(_) => Kind::Effects,
        }
    }
}

/// What a decode found (at_proto_decode's 1, 0 and -1).
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum Decoded {
    Ours(Msg),
    /// An APC that isn't ours (another protocol's, to be passed on).
    NotOurs,
    /// One of ours that is malformed.
    Malformed,
}

/// Whether names holds exactly count good effect names, each ended by '\0' (check_effects).
fn check_effects(count: u32, names: &[u8]) -> bool {
    let mut i = 0;
    let mut seen = 0u32;
    while i < names.len() {
        let n = names[i..].iter().position(|&b| b == 0);
        match n {
            Some(n) if n != 0 && n <= EFFECT_MAX => {
                i += n + 1;
                seen += 1;
            }
            _ => return false,
        }
    }
    seen == count
}

fn put_u32(b: &mut Vec<u8>, v: u32) {
    b.extend_from_slice(&v.to_le_bytes());
}

/// A message's bytes before base64 (message_bytes), or None for one that can't be sent.
fn message_bytes(msg: &Msg) -> Option<Vec<u8>> {
    let mut b = Vec::new();
    match msg {
        Msg::Hello(version) => {
            let v = c_str(version.as_bytes());
            if v.len() > VERSION_MAX {
                return None;
            }
            b.push(Kind::Hello as u8);
            b.push(v.len() as u8);
            b.extend_from_slice(v);
        }
        Msg::ImageStore(s) => {
            if s.id == 0 || s.width == 0 || s.height == 0 || s.cols == 0 || s.rows == 0 {
                return None;
            }
            let want = s.width as u64 * s.height as u64 * s.format as u64;
            if s.pixels.len() as u64 != want || want > u32::MAX as u64 {
                return None;
            }
            b.push(Kind::ImageStore as u8);
            for v in [s.id, s.width, s.height, s.cols, s.rows] {
                put_u32(&mut b, v);
            }
            b.push(s.format as u8);
            put_u32(&mut b, want as u32);
            b.extend_from_slice(&s.pixels);
        }
        Msg::ImagePlace(p) => {
            if p.id == 0 || p.cols == 0 || p.rows == 0 {
                return None;
            }
            b.push(Kind::ImagePlace as u8);
            for v in [p.id, p.col, p.row, p.src_col, p.src_row, p.cols, p.rows] {
                put_u32(&mut b, v);
            }
        }
        Msg::ImageDrop(id) => {
            if *id == 0 {
                return None;
            }
            b.push(Kind::ImageDrop as u8);
            put_u32(&mut b, *id);
        }
        Msg::SpareSpace(row) => {
            b.push(Kind::SpareSpace as u8);
            put_u32(&mut b, *row);
        }
        Msg::Background(effect) => {
            let e = c_str(effect.as_bytes());
            if e.len() > EFFECT_MAX {
                return None;
            }
            b.push(Kind::Background as u8);
            b.push(e.len() as u8);
            b.extend_from_slice(e);
        }
        Msg::Effects(names) => {
            let mut joined = Vec::new();
            for n in names {
                joined.extend_from_slice(n.as_bytes());
                joined.push(0);
            }
            if joined.len() > u32::MAX as usize || !check_effects(names.len() as u32, &joined) {
                return None;
            }
            b.push(Kind::Effects as u8);
            put_u32(&mut b, names.len() as u32);
            put_u32(&mut b, joined.len() as u32);
            b.extend_from_slice(&joined);
        }
    }
    Some(b)
}

/// The C's strings end at their first NUL: what a field holds as the C would send it.
fn c_str(b: &[u8]) -> &[u8] {
    match b.iter().position(|&c| c == 0) {
        Some(n) => &b[..n],
        None => b,
    }
}

const B64: &[u8; 64] = b"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

fn base64_encode(input: &[u8], out: &mut Vec<u8>) {
    let mut chunks = input.chunks_exact(3);
    for c in &mut chunks {
        let v = (c[0] as u32) << 16 | (c[1] as u32) << 8 | c[2] as u32;
        out.extend_from_slice(&[
            B64[(v >> 18) as usize],
            B64[(v >> 12 & 63) as usize],
            B64[(v >> 6 & 63) as usize],
            B64[(v & 63) as usize],
        ]);
    }
    match *chunks.remainder() {
        [a] => {
            let v = (a as u32) << 16;
            out.extend_from_slice(&[B64[(v >> 18) as usize], B64[(v >> 12 & 63) as usize], b'=', b'=']);
        }
        [a, b] => {
            let v = (a as u32) << 16 | (b as u32) << 8;
            out.extend_from_slice(&[
                B64[(v >> 18) as usize],
                B64[(v >> 12 & 63) as usize],
                B64[(v >> 6 & 63) as usize],
                b'=',
            ]);
        }
        _ => {}
    }
}

fn base64_value(c: u8) -> Option<u8> {
    match c {
        b'A'..=b'Z' => Some(c - b'A'),
        b'a'..=b'z' => Some(c - b'a' + 26),
        b'0'..=b'9' => Some(c - b'0' + 52),
        b'+' => Some(62),
        b'/' => Some(63),
        _ => None,
    }
}

/// The bytes of base64 text, or None for text that isn't base64 (padding only at the end).
fn base64_decode(input: &[u8]) -> Option<Vec<u8>> {
    if input.len() % 4 != 0 {
        return None;
    }
    let mut out = Vec::with_capacity(input.len() / 4 * 3);
    let n = input.len();
    for (i, q) in input.chunks_exact(4).enumerate() {
        let last = (i + 1) * 4 == n;
        let a = base64_value(q[0])?;
        let b = base64_value(q[1])?;
        let c = if q[2] == b'=' { None } else { Some(base64_value(q[2])?) };
        let d = if q[3] == b'=' { None } else { Some(base64_value(q[3])?) };
        if (c.is_none() && d.is_some()) || ((c.is_none() || d.is_none()) && !last) {
            return None;
        }
        out.push(a << 2 | b >> 4);
        if let Some(c) = c {
            out.push(b << 4 | c >> 2);
            if let Some(d) = d {
                out.push(c << 6 | d);
            }
        }
    }
    Some(out)
}

/// A message as the whole APC string, ESC _ ... ESC \ (at_proto_encode); None for one that
/// can't be sent: a picture whose pixels aren't width * height * format bytes, an ID of 0, a
/// version or effect too long, an empty or too long effect name.
pub fn encode(msg: &Msg) -> Option<Vec<u8>> {
    let bytes = message_bytes(msg)?;
    let mut s = Vec::with_capacity(2 + PREFIX.len() + bytes.len().div_ceil(3) * 4 + 2);
    s.extend_from_slice(b"\x1b_");
    s.extend_from_slice(PREFIX.as_bytes());
    base64_encode(&bytes, &mut s);
    s.extend_from_slice(b"\x1b\\");
    Some(s)
}

/// Reads a message's fields, every number little-endian.
struct Reader<'a> {
    p: &'a [u8],
    failed: bool,
}

impl<'a> Reader<'a> {
    fn u8(&mut self) -> u8 {
        match self.p.split_first() {
            Some((&b, rest)) => {
                self.p = rest;
                b
            }
            None => {
                self.failed = true;
                0
            }
        }
    }
    fn u32(&mut self) -> u32 {
        if self.p.len() < 4 {
            self.failed = true;
            return 0;
        }
        let v = u32::from_le_bytes([self.p[0], self.p[1], self.p[2], self.p[3]]);
        self.p = &self.p[4..];
        v
    }
    fn bytes(&mut self, n: usize) -> Option<&'a [u8]> {
        if self.p.len() < n {
            self.failed = true;
            return None;
        }
        let (b, rest) = self.p.split_at(n);
        self.p = rest;
        Some(b)
    }
}

/// An APC string's contents, the bytes between ESC _ and ESC \ (at_proto_decode).
pub fn decode(apc: &[u8]) -> Decoded {
    let Some(text) = apc.strip_prefix(PREFIX.as_bytes()) else {
        return Decoded::NotOurs;
    };
    match decode_bytes(text) {
        Some(msg) => Decoded::Ours(msg),
        None => Decoded::Malformed,
    }
}

fn decode_bytes(text: &[u8]) -> Option<Msg> {
    let bytes = base64_decode(text)?;
    let mut r = Reader {
        p: &bytes,
        failed: false,
    };
    let kind = r.u8();
    let msg = match kind {
        1 => {
            let n = r.u8() as usize;
            if n > VERSION_MAX {
                return None;
            }
            let v = r.bytes(n)?;
            // The C keeps it as a C string: up to its first NUL.
            Msg::Hello(String::from_utf8_lossy(c_str(v)).into_owned())
        }
        2 => {
            let id = r.u32();
            let width = r.u32();
            let height = r.u32();
            let cols = r.u32();
            let rows = r.u32();
            let format = r.u8();
            let plen = r.u32();
            if r.failed || id == 0 || width == 0 || height == 0 || cols == 0 || rows == 0 {
                return None;
            }
            let format = match format {
                3 => Pixels::Rgb,
                4 => Pixels::Rgba,
                _ => return None,
            };
            let want = width as u64 * height as u64 * format as u64;
            if plen as u64 != want {
                return None;
            }
            let pixels = r.bytes(plen as usize)?.to_vec();
            Msg::ImageStore(ImageStore {
                id,
                width,
                height,
                cols,
                rows,
                format,
                pixels,
            })
        }
        3 => {
            let p = ImagePlace {
                id: r.u32(),
                col: r.u32(),
                row: r.u32(),
                src_col: r.u32(),
                src_row: r.u32(),
                cols: r.u32(),
                rows: r.u32(),
            };
            if p.id == 0 || p.cols == 0 || p.rows == 0 {
                return None;
            }
            Msg::ImagePlace(p)
        }
        4 => {
            let id = r.u32();
            if id == 0 {
                return None;
            }
            Msg::ImageDrop(id)
        }
        5 => Msg::SpareSpace(r.u32()),
        6 => {
            let n = r.u8() as usize;
            if n > EFFECT_MAX {
                return None;
            }
            let e = r.bytes(n)?;
            // A NUL inside it is malformed (its strlen must be its length).
            if e.contains(&0) {
                return None;
            }
            Msg::Background(String::from_utf8_lossy(e).into_owned())
        }
        7 => {
            let count = r.u32();
            let plen = r.u32();
            if r.failed {
                return None;
            }
            let names = r.bytes(plen as usize)?;
            if !check_effects(count, names) {
                return None;
            }
            Msg::Effects(
                names
                    .split(|&b| b == 0)
                    .take(count as usize)
                    .map(|n| String::from_utf8_lossy(n).into_owned())
                    .collect(),
            )
        }
        _ => return None,
    };
    if r.failed || !r.p.is_empty() {
        return None;
    }
    Some(msg)
}

#[cfg(test)]
mod tests {
    use super::*;

    fn round(msg: Msg) {
        let s = encode(&msg).expect("encodes");
        assert!(s.starts_with(b"\x1b_at;") && s.ends_with(b"\x1b\\"));
        assert_eq!(decode(&s[2..s.len() - 2]), Decoded::Ours(msg));
    }

    #[test]
    fn every_kind_round_trips() {
        round(Msg::Hello("cad0ee9b".into()));
        round(Msg::Hello(String::new()));
        round(Msg::ImageStore(ImageStore {
            id: 7,
            width: 2,
            height: 1,
            cols: 1,
            rows: 1,
            format: Pixels::Rgba,
            pixels: vec![1, 2, 3, 4, 5, 6, 7, 8],
        }));
        round(Msg::ImagePlace(ImagePlace {
            id: 3,
            col: 1,
            row: 2,
            src_col: 0,
            src_row: 1,
            cols: 4,
            rows: 2,
        }));
        round(Msg::ImageDrop(9));
        round(Msg::SpareSpace(SPARE_NONE));
        round(Msg::SpareSpace(12));
        round(Msg::Background("rain".into()));
        round(Msg::Background(String::new()));
        round(Msg::Effects(vec!["rain".into(), "stars".into()]));
        round(Msg::Effects(vec![]));
    }

    #[test]
    fn bytes_are_the_cs() {
        // hello "ab": kind 1, length 2, "ab" -> AQJhYg==.
        assert_eq!(encode(&Msg::Hello("ab".into())).unwrap(), b"\x1b_at;AQJhYg==\x1b\\");
        // spare-space 5: 05 05 00 00 00 -> BQUAAAA=.
        assert_eq!(encode(&Msg::SpareSpace(5)).unwrap(), b"\x1b_at;BQUAAAA=\x1b\\");
        // drop 1: 04 01 00 00 00.
        assert_eq!(encode(&Msg::ImageDrop(1)).unwrap(), b"\x1b_at;BAEAAAA=\x1b\\");
    }

    #[test]
    fn what_cant_be_sent_isnt() {
        assert!(encode(&Msg::ImageDrop(0)).is_none());
        assert!(encode(&Msg::Hello("x".repeat(64))).is_none());
        assert!(encode(&Msg::Background("x".repeat(64))).is_none());
        assert!(encode(&Msg::Effects(vec![String::new()])).is_none());
        assert!(encode(&Msg::ImagePlace(ImagePlace {
            id: 1,
            col: 0,
            row: 0,
            src_col: 0,
            src_row: 0,
            cols: 0,
            rows: 1
        }))
        .is_none());
        assert!(encode(&Msg::ImageStore(ImageStore {
            id: 1,
            width: 2,
            height: 2,
            cols: 1,
            rows: 1,
            format: Pixels::Rgb,
            pixels: vec![0; 11],
        }))
        .is_none());
    }

    #[test]
    fn decoding_tells_ours_from_others_and_malformed() {
        assert_eq!(decode(b"Gf=100"), Decoded::NotOurs);
        assert_eq!(decode(b"at"), Decoded::NotOurs);
        assert_eq!(decode(b"at;"), Decoded::Malformed);
        assert_eq!(decode(b"at;!!!!"), Decoded::Malformed);
        assert_eq!(decode(b"at;AQJhYg"), Decoded::Malformed, "not a multiple of 4");
        assert_eq!(decode(b"at;AQ==AQ=="), Decoded::Malformed, "padding inside");
        // Trailing bytes after a whole message: BQUAAAAA (05 05 00 00 00 00).
        assert_eq!(decode(b"at;BQUAAAAA"), Decoded::Malformed);
        // Kind 8 is none.
        assert_eq!(decode(b"at;CA=="), Decoded::Malformed);
        // A background with a NUL inside: 06 02 'a' 00.
        assert_eq!(decode(b"at;BgJhAA=="), Decoded::Malformed);
    }

    #[test]
    fn effects_must_be_count_good_names() {
        assert!(check_effects(2, b"a\0bc\0"));
        assert!(!check_effects(1, b"a\0bc\0"));
        assert!(!check_effects(1, b"a"));
        assert!(!check_effects(1, b"\0"));
        assert!(check_effects(0, b""));
        let long = [vec![b'x'; 64], vec![0]].concat();
        assert!(!check_effects(1, &long));
    }

    #[test]
    fn the_version_is_the_pinned_commit_and_fits_a_hello() {
        let v = version();
        assert_eq!(v.len(), 40, "{v}");
        assert!(v.bytes().all(|b| b.is_ascii_hexdigit()), "{v}");
        assert!(v.len() <= VERSION_MAX);
    }
}
