//! A subset of the kitty graphics protocol (image-kitty.c; APC G ... ST): a program places an
//! image by ID and deletes it by ID, and the screen keeps it, drawing it again over whatever is
//! written under it (image.rs). Supported:
//!
//! - `a=T` transmit and place at the cursor: f=24 (RGB) or f=32 (RGBA), s and v its size in
//!   pixels, sent directly (t=d) and uncompressed, in chunks with m=1 on all but the last; c and
//!   r the cells it fills; i the image ID, p a placement ID; C=1 leaves the cursor. With U=1 it
//!   is a virtual placement instead, kept with c by r cells and shown only where the program
//!   writes placeholders (placeholder.rs).
//! - `a=d` delete: d=i or d=I those with ID i, d=a or d=A (or none) all, virtual ones included.
//! - `a=q` ask whether a=T would take these keys, without placing.
//!
//! q=1 answers only failures and q=2 nothing; nothing is answered without i. The images reach
//! the client's terminal as sixel.

use super::sixel::SixelImage;
use crate::screen::write::{ScreenWrite, WriteTarget};

/// Most a transmission may be once decoded: a 4096-pixel square of RGBA.
const KITTY_DATA_LIMIT: u64 = 4096 * 4096 * 4;

/// Default cell size in pixels when the window doesn't know its own (DEFAULT_XPIXEL,
/// DEFAULT_YPIXEL).
pub const DEFAULT_XPIXEL: u32 = 16;
pub const DEFAULT_YPIXEL: u32 = 32;

/// A transmission still arriving in chunks, a pane's (wp->kitty_data, wp->kitty_keys).
#[derive(Clone, Debug, Default)]
pub struct KittyState {
    data: Option<Vec<u8>>,
    keys: Option<Vec<u8>>,
}

impl KittyState {
    /// Drops a transmission still arriving (image_kitty_free).
    pub fn free(&mut self) {
        self.data = None;
        self.keys = None;
    }
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
struct Keys {
    a: u8,
    d: u8,
    t: u8,
    o: u8,
    f: u32,
    i: u32,
    p: u32,
    s: u32,
    v: u32,
    c: u32,
    r: u32,
    cc: u32,
    q: u32,
    m: u32,
    u: u32,
}

/// Reads `k=v,k=v`: a key is one letter, a value a number or one letter
/// (kitty_parse_keys).
fn parse_keys(s: &[u8]) -> Option<Keys> {
    let mut k = Keys {
        a: b't',
        t: b'd',
        f: 32,
        ..Default::default()
    };
    let mut cp = 0;
    while cp < s.len() {
        if s.len() - cp < 3 || s[cp + 1] != b'=' {
            return None;
        }
        let key = s[cp];
        cp += 2;
        let n: u64 = if s[cp].is_ascii_digit() {
            let start = cp;
            while cp < s.len() && s[cp].is_ascii_digit() {
                cp += 1;
            }
            let n: u64 = std::str::from_utf8(&s[start..cp])
                .ok()?
                .parse()
                .unwrap_or(u64::MAX);
            if n > u32::MAX as u64 {
                return None;
            }
            n
        } else {
            cp += 1;
            s[cp - 1] as u64
        };
        let n32 = n as u32;
        match key {
            b'a' => k.a = n as u8,
            b'd' => k.d = n as u8,
            b't' => k.t = n as u8,
            b'o' => k.o = n as u8,
            b'f' => k.f = n32,
            b'i' => k.i = n32,
            b'p' => k.p = n32,
            b's' => k.s = n32,
            b'v' => k.v = n32,
            b'c' => k.c = n32,
            b'r' => k.r = n32,
            b'C' => k.cc = n32,
            b'q' => k.q = n32,
            b'm' => k.m = n32,
            b'U' => k.u = n32,
            // X, Y, z and the rest change nothing here.
            _ => {}
        }
        if cp < s.len() {
            if s[cp] != b',' {
                return None;
            }
            cp += 1;
        }
    }
    Some(k)
}

/// The answer, if the program asked for one: none without an ID (kitty_reply).
fn reply(k: &Keys, error: Option<&str>) -> Option<Vec<u8>> {
    if k.i == 0 || k.q >= 2 || (error.is_none() && k.q == 1) {
        return None;
    }
    let ids = if k.p != 0 {
        format!("i={},p={}", k.i, k.p)
    } else {
        format!("i={}", k.i)
    };
    Some(format!("\x1b_G{};{}\x1b\\", ids, error.unwrap_or("OK")).into_bytes())
}

/// Whether keys describe an image the screen can take; why not if not (kitty_check).
fn check(k: &Keys) -> Option<&'static str> {
    if k.t != b'd' {
        return Some("ENOTSUP:only direct transmission (t=d)");
    }
    if k.o != 0 {
        return Some("ENOTSUP:no compression");
    }
    if k.f != 24 && k.f != 32 {
        return Some("ENOTSUP:only f=24 and f=32");
    }
    if k.s == 0 || k.v == 0 {
        return Some("EINVAL:s and v are needed");
    }
    if k.s as u64 * k.v as u64 * (k.f / 8) as u64 > KITTY_DATA_LIMIT {
        return Some("EFBIG:image too large");
    }
    if k.u == 1 && (k.i == 0 || k.c == 0 || k.r == 0) {
        return Some("EINVAL:U=1 needs i, c and r");
    }
    None
}

/// Base64 as OpenBSD's b64_pton reads it: white space skipped, `=` padding required to end a
/// partial group, and the bits after the last byte zero; None otherwise.
fn b64_pton(src: &[u8]) -> Option<Vec<u8>> {
    fn val(c: u8) -> Option<u32> {
        match c {
            b'A'..=b'Z' => Some((c - b'A') as u32),
            b'a'..=b'z' => Some((c - b'a' + 26) as u32),
            b'0'..=b'9' => Some((c - b'0' + 52) as u32),
            b'+' => Some(62),
            b'/' => Some(63),
            _ => None,
        }
    }
    let space = |c: u8| c == b' ' || (9..=13).contains(&c);
    let mut out = Vec::with_capacity(src.len() / 4 * 3 + 3);
    let mut state = 0;
    let mut acc: u32 = 0;
    let mut i = 0;
    while i < src.len() {
        let c = src[i];
        i += 1;
        if space(c) {
            continue;
        }
        if c == b'=' {
            // Padding: only after two or three characters of a group.
            match state {
                0 | 1 => return None,
                2 => {
                    while i < src.len() && space(src[i]) {
                        i += 1;
                    }
                    if i >= src.len() || src[i] != b'=' {
                        return None;
                    }
                    i += 1;
                    if acc & 0xf != 0 {
                        return None;
                    }
                }
                _ => {
                    if acc & 0x3 != 0 {
                        return None;
                    }
                }
            }
            if src[i..].iter().any(|c| !space(*c)) {
                return None;
            }
            return Some(out);
        }
        let v = val(c)?;
        acc = (acc << 6) | v;
        state += 1;
        match state {
            2 => out.push((acc >> 4) as u8),
            3 => out.push((acc >> 2) as u8),
            4 => {
                out.push(acc as u8);
                state = 0;
                acc = 0;
            }
            _ => {}
        }
        acc &= 0xff;
    }
    if state != 0 {
        return None;
    }
    Some(out)
}

/// The pixels a cell is for this image: what makes it fill c by r cells (kitty_cell_size).
fn cell_size(window: (u32, u32), k: &Keys) -> (u32, u32) {
    let mut x = if window.0 != 0 {
        window.0
    } else {
        DEFAULT_XPIXEL
    };
    let mut y = if window.1 != 0 {
        window.1
    } else {
        DEFAULT_YPIXEL
    };
    if k.c != 0 {
        x = (k.s + k.c - 1) / k.c;
    }
    if k.r != 0 {
        y = (k.v + k.r - 1) / k.r;
    }
    (x, y)
}

/// Decodes a transmission and places it (kitty_place).
fn place(
    w: &mut ScreenWrite,
    h: &mut dyn WriteTarget,
    window: (u32, u32),
    k: &Keys,
    payload: &[u8],
) -> Option<&'static str> {
    if let Some(e) = check(k) {
        return Some(e);
    }
    let bpp = k.f / 8;
    let want = k.s as usize * k.v as usize * bpp as usize;
    let pixels = match b64_pton(payload) {
        Some(p) if p.len() == want => p,
        _ => return Some("EINVAL:the data is not s*v pixels"),
    };
    let (xpixel, ypixel) = cell_size(window, k);
    let Some(si) = SixelImage::from_pixels(&pixels, k.s, k.v, bpp, xpixel, ypixel) else {
        return Some("EINVAL:bad image");
    };
    if k.u == 1 {
        // The pixels stay with the image, for an at-protocol client.
        w.place_image_virtual(h, si, k.i, Some(&pixels), k.s, k.v, bpp, k.c, k.r);
    } else {
        w.place_image(h, si, k.i, k.p, k.cc == 1, Some(&pixels), k.s, k.v, bpp);
    }
    None
}

/// Runs one complete command (kitty_run).
fn run(
    w: &mut ScreenWrite,
    h: &mut dyn WriteTarget,
    window: (u32, u32),
    k: &Keys,
    payload: &[u8],
) -> Option<Vec<u8>> {
    let error = match k.a {
        b'T' => place(w, h, window, k, payload),
        b'q' => check(k),
        b'd' => {
            match k.d {
                0 | b'a' | b'A' => w.delete_images(h, true, 0),
                b'i' | b'I' => w.delete_images(h, false, k.i),
                _ => {}
            }
            // Deleting answers nothing, as in kitty.
            return None;
        }
        _ => Some("ENOTSUP:only a=T, a=d and a=q"),
    };
    reply(k, error)
}

/// A kitty graphics command, the APC string after its G, written to the screen; the answer
/// for the program, if any (image_kitty). `window` is the window's cell size in pixels, 0 if
/// unknown.
pub fn image_kitty(
    state: &mut KittyState,
    w: &mut ScreenWrite,
    h: &mut dyn WriteTarget,
    window: (u32, u32),
    buf: &[u8],
) -> Option<Vec<u8>> {
    let (keys, payload) = match buf.iter().position(|b| *b == b';') {
        Some(semi) => (&buf[..semi], &buf[semi + 1..]),
        None => (buf, &buf[buf.len()..]),
    };
    let Some(k) = parse_keys(keys) else {
        state.free();
        return None;
    };
    // A later chunk carries only m (and q); the first one's keys stand.
    if state.data.is_none() && k.m == 1 {
        state.data = Some(Vec::new());
        state.keys = Some(keys.to_vec());
    }
    if let Some(data) = &mut state.data {
        if (data.len() + payload.len()) as u64 > KITTY_DATA_LIMIT / 3 * 4 + 4 {
            let first = state
                .keys
                .as_deref()
                .and_then(parse_keys)
                .unwrap_or_default();
            state.free();
            return reply(&first, Some("EFBIG:image too large"));
        }
        data.extend_from_slice(payload);
        if k.m == 1 {
            return None;
        }
        let Some(first) = state.keys.as_deref().and_then(parse_keys) else {
            state.free();
            return None;
        };
        let data = state.data.take().unwrap_or_default();
        state.free();
        return run(w, h, window, &first, &data);
    }
    run(w, h, window, &k, payload)
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::screen::write::OwnScreen;
    use crate::screen::Screen;

    fn b64(data: &[u8]) -> String {
        const T: &[u8; 64] = b"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
        let mut s = String::new();
        for c in data.chunks(3) {
            let n = (c[0] as u32) << 16
                | (*c.get(1).unwrap_or(&0) as u32) << 8
                | *c.get(2).unwrap_or(&0) as u32;
            for i in 0..4 {
                if i <= c.len() {
                    s.push(T[(n >> (18 - 6 * i) & 63) as usize] as char);
                } else {
                    s.push('=');
                }
            }
        }
        s
    }

    fn send(s: &mut Screen, st: &mut KittyState, cmd: &str) -> Option<String> {
        let mut h = OwnScreen(s);
        let r = ScreenWrite::with(&mut h, |w, h| image_kitty(st, w, h, (0, 0), cmd.as_bytes()));
        r.map(|v| String::from_utf8(v).unwrap())
    }

    #[test]
    fn base64() {
        assert_eq!(b64_pton(b"aGVsbG8="), Some(b"hello".to_vec()));
        assert_eq!(b64_pton(b"aGVs bG8h"), Some(b"hello!".to_vec()));
        assert_eq!(b64_pton(b"aGVsbG8"), None);
        assert_eq!(b64_pton(b"aGVsbG9="), None);
        assert_eq!(b64_pton(b"a==="), None);
        assert_eq!(b64_pton(b""), Some(vec![]));
    }

    #[test]
    fn keys() {
        let k = parse_keys(b"a=T,f=24,s=2,v=1,i=7,C=1").unwrap();
        assert_eq!((k.a, k.f, k.s, k.v, k.i, k.cc), (b'T', 24, 2, 1, 7, 1));
        // A trailing comma ends the loop as tmux's does, so it is read.
        assert!(parse_keys(b"a=T,").is_some());
        assert!(parse_keys(b"a=T,f").is_none());
        assert!(parse_keys(b"aT").is_none());
        assert!(parse_keys(b"i=99999999999").is_none());
    }

    #[test]
    fn place_query_delete() {
        let mut s = Screen::new(10, 5, 0);
        let mut st = KittyState::default();
        let px = b64(&[255, 0, 0, 0, 255, 0]);
        let r = send(&mut s, &mut st, &format!("a=T,f=24,s=2,v=1,i=3;{px}"));
        assert_eq!(r.as_deref(), Some("\x1b_Gi=3;OK\x1b\\"));
        assert_eq!(s.images.images.len(), 1);
        assert!(s.images.images[0].placed);
        assert_eq!(
            s.images.images[0].pixels.as_deref().map(|p| p.len()),
            Some(6)
        );
        // The cursor moves past the image.
        assert_eq!((s.cx, s.cy), (1, 0));
        let r = send(&mut s, &mut st, "a=q,t=f,i=4");
        assert_eq!(
            r.as_deref(),
            Some("\x1b_Gi=4;ENOTSUP:only direct transmission (t=d)\x1b\\")
        );
        assert_eq!(send(&mut s, &mut st, "a=d,d=i,i=3"), None);
        assert!(s.images.images.is_empty());
        let r = send(&mut s, &mut st, "a=T,f=24,s=2,v=1,i=5,q=1;AAAA");
        assert_eq!(
            r.as_deref(),
            Some("\x1b_Gi=5;EINVAL:the data is not s*v pixels\x1b\\")
        );
    }

    #[test]
    fn chunks_and_virtual() {
        let mut s = Screen::new(10, 5, 0);
        let mut st = KittyState::default();
        let px = b64(&[1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12]);
        let (a, b) = px.split_at(8);
        assert_eq!(
            send(
                &mut s,
                &mut st,
                &format!("a=T,f=24,s=2,v=2,i=9,U=1,c=1,r=1,m=1;{a}")
            ),
            None
        );
        let r = send(&mut s, &mut st, &format!("m=0;{b}"));
        assert_eq!(r.as_deref(), Some("\x1b_Gi=9;OK\x1b\\"));
        assert_eq!(s.images.virtual_images.len(), 1);
        assert!(s.images.images.is_empty());
        let r = send(&mut s, &mut st, "a=T,f=24,s=1,v=1,i=9,U=1");
        assert_eq!(
            r.as_deref(),
            Some("\x1b_Gi=9;EINVAL:U=1 needs i, c and r\x1b\\")
        );
        send(&mut s, &mut st, "a=d");
        assert!(s.images.virtual_images.is_empty());
    }
}
