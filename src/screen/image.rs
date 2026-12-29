//! Pictures a program places in its pane (image.c, image-sixel.c, image-kitty.c,
//! image-placeholder.c): part of the screen, carried with it by the move.
//!
//! A screen keeps three lists: its images (sixel, which go when their rows are written over,
//! and placed kitty images, which stay until the program deletes them), those put aside while
//! the alternate screen is on, and virtual placements shown where placeholders are. Each list
//! keeps its 20 newest.
//!
//! An image that goes while a terminal speaking at-protocol may hold its picture is told to
//! the dialect (draw_dialect_drop in tmux): here its ID is queued process-wide, and whoever owns
//! the dialect drains the queue each loop pass ([`take_dropped_pictures`]). A screen dropped
//! drops its images the same way.

pub mod kitty;
pub mod placeholder;
pub mod sixel;

pub use placeholder::{placeholder_blank, placeholder_cell, Placeholder};
pub use sixel::SixelImage;

use super::wire::{R, W};
use std::sync::atomic::{AtomicU32, Ordering};
use std::sync::Mutex;

static DROPPED: Mutex<Vec<u32>> = Mutex::new(Vec::new());

/// A picture is going: every terminal that has it is to forget it (draw_dialect_drop).
fn drop_picture(at_id: u32) {
    DROPPED
        .lock()
        .unwrap_or_else(|e| e.into_inner())
        .push(at_id);
}

/// The pictures gone since the last call, for the at-protocol dialect to drop.
pub fn take_dropped_pictures() -> Vec<u32> {
    std::mem::take(&mut *DROPPED.lock().unwrap_or_else(|e| e.into_inner()))
}

/// The images one screen keeps: storing another frees that screen's oldest.
pub const MAX_IMAGE_COUNT: usize = 20;
/// The virtual placements one screen keeps.
pub const MAX_VIRTUAL_IMAGE_COUNT: usize = 20;

/// struct image.
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct Image {
    pub data: SixelImage,
    /// The text drawn for a terminal that takes no images; none for a virtual placement.
    pub fallback: Option<String>,
    pub px: u32,
    pub py: u32,
    pub sx: u32,
    pub sy: u32,
    /// A placed image (kitty graphics) is the program's until it deletes it: text written or
    /// cleared over it draws it again rather than freeing it. A sixel image goes with its rows.
    pub placed: bool,
    pub id: u32,
    pub placement: u32,
    /// Its pixels as the program sent them, for a client speaking at-protocol: width, height,
    /// bytes a pixel, and the cells they fill.
    pub pixels: Option<Vec<u8>>,
    pub pwidth: u32,
    pub pheight: u32,
    pub pbpp: u32,
    pub pcols: u32,
    pub prows: u32,
    /// The ID at-protocol terminals know it by, unique in the server; 0 until one is needed.
    pub at_id: u32,
    /// The number the core names it by (ImageId, what a terminal command carries for it), unique
    /// in the process; not carried by the move.
    pub serial: u32,
}

/// A screen's images. Not Clone: each image's picture is dropped once, when it goes.
#[derive(Debug, Default, PartialEq, Eq)]
pub struct Images {
    pub images: Vec<Image>,
    pub saved: Vec<Image>,
    pub virtual_images: Vec<Image>,
}

impl Drop for Images {
    /// image_free_screen and image_virtual_free_all.
    fn drop(&mut self) {
        for im in self
            .images
            .drain(..)
            .chain(self.saved.drain(..))
            .chain(self.virtual_images.drain(..))
        {
            if im.at_id != 0 {
                drop_picture(im.at_id);
            }
        }
    }
}

static AT_ID_LAST: AtomicU32 = AtomicU32::new(0);
static SERIAL_LAST: AtomicU32 = AtomicU32::new(0);

/// An at-protocol ID no other image in the server has (image_virtual_next_at_id).
pub fn next_at_id() -> u32 {
    AT_ID_LAST.fetch_add(1, Ordering::Relaxed) + 1
}

/// An ID carried by the move is in use: none given later is the same (image_at_id_taken,
/// draw_picture_id_taken).
pub fn at_id_taken(id: u32) {
    AT_ID_LAST.fetch_max(id, Ordering::Relaxed);
}

/// The text placeholder for an image sx by sy cells (image_fallback).
fn fallback(sx: u32, sy: u32) -> String {
    let label = format!("SIXEL IMAGE ({sx}x{sy})\r\n");
    let lsize = label.len() as u32 + 1;
    let mut buf = String::new();
    if sx < lsize - 3 {
        buf.push_str(&label);
    } else {
        buf.push_str(&label[..(lsize - 3) as usize]);
        buf.extend(std::iter::repeat_n('+', (sx - lsize + 3) as usize));
        buf.push_str("\r\n");
    }
    for _ in 1..sy {
        buf.extend(std::iter::repeat_n('+', sx as usize));
        buf.push_str("\r\n");
    }
    buf
}

impl Image {
    fn new(data: SixelImage, px: u32, py: u32) -> Self {
        let (sx, sy) = data.size_in_cells();
        let serial = SERIAL_LAST.fetch_add(1, Ordering::Relaxed) + 1;
        Image {
            data,
            px,
            py,
            sx,
            sy,
            serial,
            ..Default::default()
        }
    }

    /// Gives it an at-protocol ID and its pixels from its sixel if it lacks them (a placed or
    /// sixel image, or a virtual one from a build that didn't keep them); false if it has no
    /// pixels to give (image_pixels).
    pub fn ensure_pixels(&mut self) -> bool {
        if self.at_id == 0 {
            self.at_id = next_at_id();
        }
        if self.pixels.is_some() {
            return true;
        }
        let Some((w, h, px)) = self.data.to_pixels() else {
            return false;
        };
        self.pixels = Some(px);
        self.pwidth = w;
        self.pheight = h;
        self.pbpp = 4;
        let (c, r) = self.data.size_in_cells();
        self.pcols = c;
        self.prows = r;
        true
    }

    /// Whether it covers any of an area's cells (image_covers).
    fn covers(&self, px: u32, py: u32, nx: u32, ny: u32) -> bool {
        py < self.py + self.sy && py + ny > self.py && px < self.px + self.sx && px + nx > self.px
    }

    fn set_pixels(&mut self, pixels: &[u8], w: u32, h: u32, bpp: u32, cols: u32, rows: u32) {
        self.pixels = Some(pixels.to_vec());
        self.pwidth = w;
        self.pheight = h;
        self.pbpp = bpp;
        self.pcols = cols;
        self.prows = rows;
    }
}

impl Images {
    fn drop_image(&mut self, im: Image) {
        if im.at_id != 0 {
            drop_picture(im.at_id);
        }
    }

    /// Frees images[i] (image_free).
    fn free(&mut self, i: usize) {
        let im = self.images.remove(i);
        self.drop_image(im);
    }

    /// Frees the images a test picks; whether any went.
    fn free_where(&mut self, mut f: impl FnMut(&Image) -> bool) -> bool {
        let mut any = false;
        let mut i = 0;
        while i < self.images.len() {
            if f(&self.images[i]) {
                self.free(i);
                any = true;
            } else {
                i += 1;
            }
        }
        any
    }

    /// Room for another: the oldest sixel image goes, else the oldest (image_evict).
    fn evict(&mut self) {
        let i = self.images.iter().position(|im| !im.placed).unwrap_or(0);
        self.free(i);
    }

    /// Frees the screen's images; whether there were any (image_free_all).
    pub fn free_all(&mut self) -> bool {
        let redraw = !self.images.is_empty();
        while !self.images.is_empty() {
            self.free(0);
        }
        redraw
    }

    /// Puts the images aside while the alternate screen is on (image_save).
    pub fn save(&mut self) {
        let mut images = std::mem::take(&mut self.images);
        self.saved.append(&mut images);
    }

    /// Frees the alternate screen's images and brings back those put aside (image_restore).
    pub fn restore(&mut self) {
        self.free_all();
        self.images = std::mem::take(&mut self.saved);
    }

    /// Frees every image, those put aside too (image_free_screen).
    pub fn free_screen(&mut self) {
        self.restore();
        self.free_all();
    }

    /// Keeps a sixel image at the cursor (image_store); its index.
    pub fn store(&mut self, si: SixelImage, cx: u32, cy: u32) -> usize {
        let mut im = Image::new(si, cx, cy);
        im.fallback = Some(fallback(im.sx, im.sy));
        // Its at-protocol ID and pixels now (image_pixels): a window or an at-protocol terminal
        // is sent the picture by ID, and the terminal code reads screens it can't change.
        im.ensure_pixels();
        self.images.push(im);
        if self.images.len() > MAX_IMAGE_COUNT {
            self.evict();
        }
        self.images.len() - 1
    }

    /// Places an image at the cursor for the program to keep (kitty graphics): any with the
    /// same ID go first, all its placements or only the one with the same placement ID.
    /// (index, whether one went) (image_place).
    pub fn place(
        &mut self,
        si: SixelImage,
        cx: u32,
        cy: u32,
        id: u32,
        placement: u32,
    ) -> (usize, bool) {
        let mut replaced = false;
        if id != 0 {
            replaced = self.free_where(|im| {
                im.placed && im.id == id && (placement == 0 || im.placement == placement)
            });
        }
        let i = self.store(si, cx, cy);
        let im = &mut self.images[i];
        im.placed = true;
        im.id = id;
        im.placement = placement;
        (i, replaced)
    }

    /// Deletes the placed images with an ID, or all; whether any went (image_delete).
    pub fn delete(&mut self, all: bool, id: u32) -> bool {
        self.free_where(|im| im.placed && (all || im.id == id))
    }

    /// Rows written over or cleared: a sixel image on them goes, a placed one stays to be
    /// drawn again; whether to redraw (image_check_line).
    pub fn check_line(&mut self, py: u32, ny: u32) -> bool {
        let mut redraw = false;
        let mut i = 0;
        while i < self.images.len() {
            let im = &self.images[i];
            if py + ny > im.py && py < im.py + im.sy {
                redraw = true;
                if !im.placed {
                    self.free(i);
                    continue;
                }
            }
            i += 1;
        }
        redraw
    }

    /// Cells written over: as check_line for those cells (image_check_area).
    pub fn check_area(&mut self, px: u32, py: u32, nx: u32, ny: u32) -> bool {
        let mut redraw = false;
        let mut i = 0;
        while i < self.images.len() {
            let im = &self.images[i];
            if im.covers(px, py, nx, ny) {
                redraw = true;
                if !im.placed {
                    self.free(i);
                    continue;
                }
            }
            i += 1;
        }
        redraw
    }

    /// Part of rows cleared, inserted into or deleted from: a sixel image on those rows goes;
    /// a placed one is drawn again only if the cells were its own (image_check_cells).
    pub fn check_cells(&mut self, px: u32, py: u32, nx: u32, ny: u32) -> bool {
        let mut redraw = false;
        let mut i = 0;
        while i < self.images.len() {
            let im = &self.images[i];
            if im.placed {
                if im.covers(px, py, nx, ny) {
                    redraw = true;
                }
            } else if py + ny > im.py && py < im.py + im.sy {
                self.free(i);
                redraw = true;
                continue;
            }
            i += 1;
        }
        redraw
    }

    /// The screen cleared: sixel images go, placed ones stay (image_clear).
    pub fn clear(&mut self) -> bool {
        let redraw = !self.images.is_empty();
        self.free_where(|im| !im.placed);
        redraw
    }

    /// Rows upper to lower moved by delta: a placed image wholly inside moves with them and
    /// goes if they take it out; one partly inside goes, as does a sixel image on any of
    /// them (image_move_rows).
    pub fn move_rows(&mut self, upper: u32, lower: u32, delta: i32) -> bool {
        let mut redraw = false;
        let mut i = 0;
        while i < self.images.len() {
            let im = &self.images[i];
            if im.py > lower || im.py + im.sy <= upper {
                i += 1;
                continue;
            }
            redraw = true;
            let py = im.py as i32 + delta;
            if !im.placed
                || im.py < upper
                || im.py + im.sy - 1 > lower
                || py < upper as i32
                || py + im.sy as i32 - 1 > lower as i32
            {
                self.free(i);
                continue;
            }
            self.images[i].py = py as u32;
            i += 1;
        }
        redraw
    }

    /// The screen scrolled up `lines`: images move up, those wholly off go, one partly off
    /// is cut to what remains (image_scroll_up).
    pub fn scroll_up(&mut self, lines: u32) -> bool {
        let mut redraw = false;
        let mut i = 0;
        while i < self.images.len() {
            let im = &mut self.images[i];
            if im.py >= lines {
                im.py -= lines;
                redraw = true;
                i += 1;
                continue;
            }
            if im.py + im.sy <= lines {
                self.free(i);
                redraw = true;
                continue;
            }
            let sx = im.sx;
            let sy = (im.py + im.sy) - lines;
            match im.data.scale(0, 0, 0, im.sy - sy, sx, sy, true) {
                Some(new) => {
                    im.data = new;
                    im.py = 0;
                    let (cx, cy) = im.data.size_in_cells();
                    im.sx = cx;
                    im.sy = cy;
                    im.fallback = Some(fallback(im.sx, im.sy));
                }
                None => {
                    self.free(i);
                    redraw = true;
                    continue;
                }
            }
            redraw = true;
            i += 1;
        }
        redraw
    }

    // ---- Virtual placements (image-placeholder.c) ----

    /// The virtual image with an ID (image_virtual_find).
    pub fn virtual_find(&self, id: u32) -> Option<&Image> {
        self.virtual_images.iter().find(|im| im.id == id)
    }
    pub fn virtual_find_mut(&mut self, id: u32) -> Option<&mut Image> {
        self.virtual_images.iter_mut().find(|im| im.id == id)
    }

    fn virtual_free(&mut self, i: usize) {
        let im = self.virtual_images.remove(i);
        drop_picture(im.at_id);
    }

    /// Keeps an image as a virtual placement, replacing one with the same ID; the pixels (w by
    /// h, bpp bytes each, filling cols by rows) are kept for at-protocol. Whether one was
    /// replaced (image_virtual_place).
    #[allow(clippy::too_many_arguments)]
    pub fn virtual_place(
        &mut self,
        si: SixelImage,
        id: u32,
        pixels: Option<&[u8]>,
        w: u32,
        h: u32,
        bpp: u32,
        cols: u32,
        rows: u32,
    ) -> bool {
        let mut replaced = false;
        if let Some(i) = self.virtual_images.iter().position(|im| im.id == id) {
            self.virtual_free(i);
            replaced = true;
        }
        let mut im = Image::new(si, 0, 0);
        im.id = id;
        im.at_id = next_at_id();
        if let Some(p) = pixels {
            let n = w as usize * h as usize * bpp as usize;
            im.set_pixels(&p[..n.min(p.len())], w, h, bpp, cols, rows);
        }
        self.virtual_images.push(im);
        if self.virtual_images.len() > MAX_VIRTUAL_IMAGE_COUNT {
            self.virtual_free(0);
        }
        replaced
    }

    /// Deletes the virtual image with an ID, or all; whether any went (image_virtual_delete).
    pub fn virtual_delete(&mut self, all: bool, id: u32) -> bool {
        let mut any = false;
        let mut i = 0;
        while i < self.virtual_images.len() {
            if all || self.virtual_images[i].id == id {
                self.virtual_free(i);
                any = true;
            } else {
                i += 1;
            }
        }
        any
    }

    /// Frees every virtual image (image_virtual_free_all).
    pub fn virtual_free_all(&mut self) {
        while !self.virtual_images.is_empty() {
            self.virtual_free(0);
        }
    }

    // ---- The move ----

    fn save_list(o: &mut W, ids: &mut W, list: &[Image], which: u32) {
        for im in list {
            let Some(data) = im.data.print(None) else {
                continue;
            };
            let (xpixel, ypixel) = im.data.cell_size();
            o.u32(which);
            o.u32(im.px);
            o.u32(im.py);
            o.u32(im.placed as u32);
            o.u32(im.id);
            o.u32(im.placement);
            o.u32(xpixel);
            o.u32(ypixel);
            o.data(&data);
            ids.u32(im.at_id);
            ids.u32(im.pixels.is_some() as u32);
            if let Some(p) = &im.pixels {
                ids.u32(im.pwidth);
                ids.u32(im.pheight);
                ids.u32(im.pbpp);
                ids.u32(im.pcols);
                ids.u32(im.prows);
                ids.data(p);
            }
        }
    }

    /// The images for the move, each as the sixel it is drawn with, in one object; the IDs
    /// and pixels go to `ids`, one record an image written (image_upgrade_save).
    pub fn upgrade_save(&self, ids: &mut W) -> W {
        let mut o = W::new();
        Self::save_list(&mut o, ids, &self.images, 0);
        Self::save_list(&mut o, ids, &self.saved, 1);
        Self::save_list(&mut o, ids, &self.virtual_images, 2);
        o
    }

    /// The images from the move's object (image_upgrade_restore): for each record, where it
    /// went (list, index) or None if it couldn't be read, for upgrade_restore_ids.
    pub fn upgrade_restore(&mut self, r: &mut R<'_>) -> Vec<Option<(u8, usize)>> {
        let mut out = Vec::new();
        let mut o = r.obj();
        while o.left() > 0 && !o.error {
            let saved = o.u32();
            let px = o.u32();
            let py = o.u32();
            let placed = o.u32();
            let id = o.u32();
            let placement = o.u32();
            let xpixel = o.u32();
            let ypixel = o.u32();
            let data = o.data();
            if o.error {
                break;
            }
            out.push(None);
            // print writes "ESC P 0;<p2> q ... ESC \".
            let Some(q) = data.iter().position(|b| *b == b'q') else {
                continue;
            };
            if data.len() < 2 || q + 2 > data.len() {
                continue;
            }
            let p2 = match data.iter().position(|b| *b == b';') {
                Some(p) if p < q => {
                    let digits: String = data[p + 1..]
                        .iter()
                        .take_while(|b| b.is_ascii_digit())
                        .map(|b| *b as char)
                        .collect();
                    digits.parse::<u32>().unwrap_or(0)
                }
                _ => 0,
            };
            let Some(si) = SixelImage::parse(&data[q..data.len() - 2], p2, xpixel, ypixel) else {
                continue;
            };
            let mut im = Image::new(si, px, py);
            im.placed = placed != 0;
            im.id = id;
            im.placement = placement;
            let slot = out.last_mut().unwrap();
            if saved == 2 {
                self.virtual_images.push(im);
                *slot = Some((2, self.virtual_images.len() - 1));
                continue;
            }
            im.fallback = Some(fallback(im.sx, im.sy));
            if saved != 0 {
                self.saved.push(im);
                *slot = Some((1, self.saved.len() - 1));
            } else {
                self.images.push(im);
                *slot = Some((0, self.images.len() - 1));
            }
        }
        if o.error {
            r.error = true;
        }
        out
    }

    fn list_mut(&mut self, which: u8) -> &mut Vec<Image> {
        match which {
            0 => &mut self.images,
            1 => &mut self.saved,
            _ => &mut self.virtual_images,
        }
    }

    /// The IDs and pixels the restored images had, in the order written
    /// (image_upgrade_restore_ids).
    pub fn upgrade_restore_ids(&mut self, r: &mut R<'_>, list: &[Option<(u8, usize)>]) {
        let mut o = r.obj();
        for slot in list {
            if o.left() == 0 || o.error {
                break;
            }
            let id = o.u32();
            let mut pixels = None;
            if o.u32() != 0 {
                let (w, h, bpp, cols, rows) = (o.u32(), o.u32(), o.u32(), o.u32(), o.u32());
                let data = o.data();
                if !o.error
                    && w != 0
                    && h != 0
                    && (bpp == 3 || bpp == 4)
                    && cols != 0
                    && rows != 0
                    && data.len() == w as usize * h as usize * bpp as usize
                {
                    pixels = Some((data, w, h, bpp, cols, rows));
                }
            }
            let Some((which, i)) = *slot else { continue };
            let Some(im) = self.list_mut(which).get_mut(i) else {
                continue;
            };
            if let Some((data, w, h, bpp, cols, rows)) = pixels {
                im.set_pixels(data, w, h, bpp, cols, rows);
            }
            if id == 0 {
                continue;
            }
            im.at_id = id;
            at_id_taken(id);
        }
        if o.error {
            r.error = true;
        }
    }

    /// Virtual images' pixels for the move, after the screen's other state
    /// (image_upgrade_save_pixels).
    pub fn upgrade_save_pixels(&self) -> W {
        let mut o = W::new();
        for im in &self.virtual_images {
            let Some(p) = &im.pixels else { continue };
            o.u32(im.id);
            o.u32(im.pwidth);
            o.u32(im.pheight);
            o.u32(im.pbpp);
            o.u32(im.pcols);
            o.u32(im.prows);
            o.data(p);
        }
        o
    }

    /// image_upgrade_restore_pixels.
    pub fn upgrade_restore_pixels(&mut self, r: &mut R<'_>) {
        let mut o = r.obj();
        while o.left() > 0 && !o.error {
            let (id, w, h, bpp, cols, rows) =
                (o.u32(), o.u32(), o.u32(), o.u32(), o.u32(), o.u32());
            let data = o.data();
            if o.error {
                break;
            }
            let Some(im) = self.virtual_find_mut(id) else {
                continue;
            };
            if data.len() != w as usize * h as usize * bpp as usize
                || w == 0
                || h == 0
                || (bpp != 3 && bpp != 4)
                || cols == 0
                || rows == 0
            {
                continue;
            }
            im.set_pixels(data, w, h, bpp, cols, rows);
        }
        if o.error {
            r.error = true;
        }
    }
}

/// A run of neighbouring complete placeholders of one image row on a line, to draw as one
/// image (tty_draw_placeholders' search; the drawing is the terminal's).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct PlaceholderRun {
    /// Its first cell's offset from the part of the line asked about.
    pub start: u32,
    pub id: u32,
    pub row: u32,
    pub col: u32,
    pub len: u32,
}

/// The runs of placeholders on part of a visible line, px,py and nx cells, whose image the
/// screen has.
pub fn placeholder_runs(s: &super::Screen, px: u32, py: u32, nx: u32) -> Vec<PlaceholderRun> {
    use super::grid::flag;
    let mut out = Vec::new();
    if s.images.virtual_images.is_empty() {
        return out;
    }
    let gd = &s.grid;
    let complete = |x: u32| {
        let gc = gd.view_get_cell(px + x, py);
        if gc.flags & flag::PADDING != 0 {
            return None;
        }
        placeholder_cell(&gc).filter(|p| p.complete)
    };
    let mut i = 0;
    while i < nx {
        let Some(p) = complete(i) else {
            i += 1;
            continue;
        };
        let start = i;
        let mut run = 1;
        i += 1;
        while i < nx {
            match complete(i) {
                Some(n) if n.id == p.id && n.row == p.row && n.col == p.col + run => {}
                _ => break,
            }
            i += 1;
            run += 1;
        }
        if s.images.virtual_find(p.id).is_some() {
            out.push(PlaceholderRun {
                start,
                id: p.id,
                row: p.row,
                col: p.col,
                len: run,
            });
        }
    }
    out
}

#[cfg(test)]
mod tests {
    use super::*;

    fn image(cols: u32, rows: u32) -> SixelImage {
        // An image of cols by rows cells at 1x6 pixels a cell.
        let mut data = b"q#0;2;100;0;0".to_vec();
        for r in 0..rows {
            if r > 0 {
                data.push(b'-');
            }
            data.extend_from_slice(format!("!{cols}~").as_bytes());
        }
        SixelImage::parse(&data, 0, 1, 6).unwrap()
    }

    #[test]
    fn fallback_text() {
        assert_eq!(fallback(3, 2), "SIXEL IMAGE (3x2)\r\n+++\r\n");
        let wide = fallback(24, 1);
        assert_eq!(wide, "SIXEL IMAGE (24x1)++++++\r\n");
    }

    #[test]
    fn store_evicts_sixel_before_placed() {
        let mut ims = Images::default();
        ims.place(image(1, 1), 0, 0, 7, 0);
        for i in 0..20 {
            ims.store(image(1, 1), i, 1);
        }
        assert_eq!(ims.images.len(), 20);
        assert!(ims.images[0].placed);
        assert_eq!(ims.images[1].px, 1);
    }

    #[test]
    fn rows_and_clears() {
        let mut ims = Images::default();
        ims.store(image(2, 2), 0, 0);
        ims.place(image(2, 2), 5, 0, 3, 0);
        assert!(ims.check_line(1, 1));
        assert_eq!(ims.images.len(), 1);
        // Cells beside the placed image leave it alone; its own cells redraw it.
        assert!(!ims.check_cells(0, 0, 2, 1));
        assert!(ims.check_cells(5, 0, 2, 1));
        assert_eq!(ims.images.len(), 1);
        assert!(ims.move_rows(0, 10, 2));
        assert_eq!(ims.images[0].py, 2);
        assert!(ims.move_rows(0, 3, 1));
        assert!(ims.images.is_empty());
        let (_, replaced) = ims.place(image(1, 1), 0, 0, 3, 0);
        assert!(!replaced);
        let (_, replaced) = ims.place(image(1, 1), 0, 0, 3, 0);
        assert!(replaced);
        assert!(ims.clear());
        assert_eq!(ims.images.len(), 1);
        assert!(ims.delete(false, 3));
        assert!(ims.images.is_empty());
    }

    #[test]
    fn scroll_cuts() {
        let mut ims = Images::default();
        ims.store(image(1, 3), 0, 1);
        assert!(ims.scroll_up(2));
        assert_eq!((ims.images[0].py, ims.images[0].sy), (0, 2));
        assert!(ims.scroll_up(5));
        assert!(ims.images.is_empty());
    }

    #[test]
    fn alternate_screen_keeps_its_own() {
        let mut ims = Images::default();
        ims.store(image(1, 1), 0, 0);
        ims.save();
        ims.store(image(1, 1), 1, 1);
        ims.restore();
        assert_eq!(ims.images.len(), 1);
        assert_eq!(ims.images[0].px, 0);
    }

    #[test]
    fn virtual_and_dropped() {
        let mut ims = Images::default();
        assert!(!ims.virtual_place(image(2, 1), 9, Some(&[1, 2, 3]), 1, 1, 3, 2, 1));
        let first = ims.virtual_images[0].at_id;
        assert!(ims.virtual_place(image(2, 1), 9, None, 0, 0, 0, 0, 0));
        // The queue is process-wide and tests run at once: look for ours.
        assert!(take_dropped_pictures().contains(&first));
        let second = ims.virtual_images[0].at_id;
        assert!(ims.virtual_delete(true, 0));
        assert!(take_dropped_pictures().contains(&second));
        let mut kept = Images::default();
        kept.store(image(1, 1), 0, 0);
        kept.images[0].ensure_pixels();
        let third = kept.images[0].at_id;
        drop(kept);
        assert!(take_dropped_pictures().contains(&third));
    }

    #[test]
    fn move_round_trip() {
        let mut ims = Images::default();
        ims.store(image(2, 1), 1, 2);
        ims.images[0].ensure_pixels();
        ims.place(image(1, 1), 3, 0, 4, 5);
        ims.virtual_place(image(1, 1), 8, Some(&[9, 9, 9]), 1, 1, 3, 1, 1);
        let mut ids = W::new();
        let o = ims.upgrade_save(&mut ids);
        let px = ims.upgrade_save_pixels();
        let (mut a, mut b, mut c) = (W::new(), W::new(), W::new());
        a.obj(&o);
        b.obj(&px);
        c.obj(&ids);

        let mut back = Images::default();
        let list = back.upgrade_restore(&mut R::new(&a.0));
        back.upgrade_restore_pixels(&mut R::new(&b.0));
        back.upgrade_restore_ids(&mut R::new(&c.0), &list);
        assert_eq!(back.images.len(), 2);
        assert_eq!(back.images[0].data.lines, ims.images[0].data.lines);
        assert_eq!(back.images[0].at_id, ims.images[0].at_id);
        assert_eq!(back.images[0].pixels, ims.images[0].pixels);
        assert!(back.images[1].placed);
        assert_eq!((back.images[1].id, back.images[1].placement), (4, 5));
        assert_eq!(
            back.virtual_images[0].pixels.as_deref(),
            Some(&[9u8, 9, 9][..])
        );
    }
}
