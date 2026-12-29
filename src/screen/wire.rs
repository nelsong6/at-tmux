//! The move's encoding of what S1 owns (server-upgrade.c's upw_* and upr_*), byte for byte:
//! little-endian u32 and u64, data as a u32 length and its bytes, a string as data or
//! u32::MAX for none, an object as data. A reader keeps tmux's error flag: a read past the end
//! sets it and gives zeroes, and an object that ends early reads as zeroes without it.
//!
//! The grid's, the cell's and the images' records are written here; S10 carries each as one
//! object (`Writer::data` of the bytes, which is upw_obj's encoding).

use super::grid::Cell;
use super::hyperlinks::Hyperlinks;
use super::utf8::{Utf8Data, UTF8_SIZE};

#[derive(Default, Debug)]
pub struct W(pub Vec<u8>);

impl W {
    pub fn new() -> Self {
        W(Vec::new())
    }
    pub fn u32(&mut self, v: u32) {
        self.0.extend_from_slice(&v.to_le_bytes());
    }
    pub fn u64(&mut self, v: u64) {
        self.0.extend_from_slice(&v.to_le_bytes());
    }
    pub fn data(&mut self, d: &[u8]) {
        self.u32(d.len() as u32);
        self.0.extend_from_slice(d);
    }
    pub fn str(&mut self, s: Option<&str>) {
        match s {
            None => self.u32(u32::MAX),
            Some(s) => self.data(s.as_bytes()),
        }
    }
    /// upw_obj.
    pub fn obj(&mut self, o: &W) {
        self.data(&o.0);
    }
    /// upw_utf8.
    pub fn utf8(&mut self, ud: &Utf8Data) {
        self.data(ud.bytes());
        self.u32(ud.width as u32);
    }
    /// upw_link: a hyperlink goes by its URI and ID.
    pub fn link(&mut self, hl: Option<&Hyperlinks>, link: u32) {
        match (link != 0).then(|| hl.and_then(|h| h.get(link))).flatten() {
            Some(h) => {
                self.str(Some(&h.uri));
                self.str(Some(&h.internal_id));
            }
            None => {
                self.str(None);
                self.str(None);
            }
        }
    }
    /// upw_cell.
    pub fn cell(&mut self, hl: Option<&Hyperlinks>, gc: &Cell) {
        self.utf8(&gc.data);
        self.u32(gc.attr as u32);
        self.u32(gc.flags as u32);
        self.u32(gc.fg as u32);
        self.u32(gc.bg as u32);
        self.u32(gc.us as u32);
        self.link(hl, gc.link);
    }
}

#[derive(Clone, Copy, Debug)]
pub struct R<'a> {
    pub p: &'a [u8],
    pub error: bool,
}

impl<'a> R<'a> {
    pub fn new(p: &'a [u8]) -> Self {
        R { p, error: false }
    }
    pub fn left(&self) -> usize {
        self.p.len()
    }
    /// upr_take.
    fn take(&mut self, size: usize) -> Option<&'a [u8]> {
        if self.error || size > self.p.len() {
            if !self.error && self.p.is_empty() {
                return None;
            }
            self.error = true;
            return None;
        }
        let (a, b) = self.p.split_at(size);
        self.p = b;
        Some(a)
    }
    pub fn u32(&mut self) -> u32 {
        self.take(4)
            .map_or(0, |b| u32::from_le_bytes(b.try_into().unwrap()))
    }
    pub fn u64(&mut self) -> u64 {
        self.take(8)
            .map_or(0, |b| u64::from_le_bytes(b.try_into().unwrap()))
    }
    /// upr_data: empty when absent.
    pub fn data(&mut self) -> &'a [u8] {
        let mut n = self.u32();
        if n == u32::MAX {
            n = 0;
        }
        self.take(n as usize).unwrap_or(&[])
    }
    /// upr_str.
    pub fn str(&mut self) -> Option<String> {
        if self.p.is_empty() {
            return None;
        }
        let n = self.u32();
        if n == u32::MAX || self.error {
            return None;
        }
        let p = self.take(n as usize);
        if p.is_none() && n != 0 {
            return None;
        }
        Some(String::from_utf8_lossy(p.unwrap_or(&[])).into_owned())
    }
    /// upr_obj: the object's reader, carrying this one's error.
    pub fn obj(&mut self) -> R<'a> {
        let n = self.u32();
        let p = self.take(n as usize);
        R {
            p: p.unwrap_or(&[]),
            error: self.error,
        }
    }
    /// upr_utf8.
    pub fn utf8(&mut self) -> Utf8Data {
        let mut ud = Utf8Data::default();
        let mut p = self.data();
        if p.len() > UTF8_SIZE {
            self.error = true;
            p = &[];
        }
        ud.data[..p.len()].copy_from_slice(p);
        ud.size = p.len() as u8;
        ud.have = ud.size;
        ud.width = self.u32() as u8;
        ud
    }
    /// upr_link.
    pub fn link(&mut self, hl: Option<&Hyperlinks>) -> u32 {
        let uri = self.str();
        let internal_id = self.str();
        match (uri, hl) {
            (Some(uri), Some(hl)) => hl.put(&uri, internal_id.as_deref()),
            _ => 0,
        }
    }
    /// upr_cell.
    pub fn cell(&mut self, hl: Option<&Hyperlinks>) -> Cell {
        let data = self.utf8();
        Cell {
            data,
            attr: self.u32() as u16,
            flags: self.u32() as u8,
            fg: self.u32() as i32,
            bg: self.u32() as i32,
            us: self.u32() as i32,
            link: self.link(hl),
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn short_object_reads_zeroes_without_error() {
        let mut w = W::new();
        w.u32(7);
        let mut outer = W::new();
        outer.obj(&w);
        let mut r = R::new(&outer.0);
        let mut o = r.obj();
        assert_eq!(o.u32(), 7);
        assert_eq!(o.u32(), 0);
        assert!(!o.error);
        let mut bad = R::new(&[1, 0]);
        assert_eq!(bad.u32(), 0);
        assert!(bad.error);
    }

    #[test]
    fn cell_round_trip() {
        let hl = Hyperlinks::new();
        let mut gc = Cell::default();
        gc.data = super::super::utf8::fromcstr("é")[0];
        gc.fg = 0x0200_0102;
        gc.link = hl.put("https://x", Some("id"));
        let mut w = W::new();
        w.cell(Some(&hl), &gc);
        let hl2 = Hyperlinks::new();
        let back = R::new(&w.0).cell(Some(&hl2));
        assert_eq!(back.data.bytes(), gc.data.bytes());
        assert_eq!(back.fg, gc.fg);
        assert_eq!(hl2.get(back.link).unwrap().uri, "https://x");
    }
}
