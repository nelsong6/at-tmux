//! Sixel images (image-sixel.c): parsing what a program sends, scaling to a terminal's cell
//! size, printing back as sixel, and converting to and from pixels.
//!
//! A pixel holds its colour register plus one (0 is unset). Parsing keeps tmux's byte rules,
//! a `char` being signed: a byte above 0x7f is skipped as a control would be.

pub const SIXEL_WIDTH_LIMIT: u32 = 10000;
pub const SIXEL_HEIGHT_LIMIT: u32 = 10000;
pub const SIXEL_COLOUR_REGISTERS: u32 = 1024;

#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct SixelLine {
    /// The pixels; its length is tmux's `x`.
    pub data: Vec<u16>,
}

/// A sixel image (struct sixel_image).
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct SixelImage {
    pub x: u32,
    pub y: u32,
    pub xpixel: u32,
    pub ypixel: u32,
    pub set_ra: bool,
    pub ra_x: u32,
    pub ra_y: u32,
    /// Its colour registers; the length is tmux's `ncolours`.
    pub colours: Vec<u32>,
    pub used_colours: u32,
    pub p2: u32,
    dx: u32,
    dy: u32,
    dc: u32,
    pub lines: Vec<SixelLine>,
}

/// strtoul from `i`: white space, a sign, digits; (value, end). No digits leaves end at `i`.
fn strtoul(b: &[u8], i: usize) -> (u32, usize) {
    let mut j = i;
    while j < b.len() && (b[j] == b' ' || (9..=13).contains(&b[j])) {
        j += 1;
    }
    let mut neg = false;
    if j < b.len() && (b[j] == b'+' || b[j] == b'-') {
        neg = b[j] == b'-';
        j += 1;
    }
    let start = j;
    let mut v: u64 = 0;
    while j < b.len() && b[j].is_ascii_digit() {
        v = v.saturating_mul(10).saturating_add((b[j] - b'0') as u64);
        j += 1;
    }
    if j == start {
        return (0, i);
    }
    let v = v.min(u32::MAX as u64) as u32;
    (if neg { v.wrapping_neg() } else { v }, j)
}

impl SixelImage {
    fn expand_lines(&mut self, y: u32) -> Result<(), ()> {
        if y <= self.y {
            return Ok(());
        }
        if y > SIXEL_HEIGHT_LIMIT {
            return Err(());
        }
        self.lines.resize_with(y as usize, SixelLine::default);
        self.y = y;
        Ok(())
    }

    fn expand_line(&mut self, line: usize, x: u32) -> Result<(), ()> {
        if x as usize <= self.lines[line].data.len() {
            return Ok(());
        }
        if x > SIXEL_WIDTH_LIMIT {
            return Err(());
        }
        if x > self.x {
            self.x = x;
        }
        self.lines[line].data.resize(self.x as usize, 0);
        Ok(())
    }

    fn get_pixel(&self, x: u32, y: u32) -> u16 {
        self.lines
            .get(y as usize)
            .and_then(|l| l.data.get(x as usize))
            .copied()
            .unwrap_or(0)
    }

    fn set_pixel(&mut self, x: u32, y: u32, c: u16) -> Result<(), ()> {
        self.expand_lines(y + 1)?;
        self.expand_line(y as usize, x + 1)?;
        self.lines[y as usize].data[x as usize] = c;
        Ok(())
    }

    /// One sixel: six pixels down at the cursor (sixel_parse_write).
    fn write(&mut self, ch: u32) -> Result<(), ()> {
        self.expand_lines(self.dy + 6)?;
        for i in 0..6 {
            let line = (self.dy + i) as usize;
            self.expand_line(line, self.dx + 1)?;
            if ch & (1 << i) != 0 {
                self.lines[line].data[self.dx as usize] = self.dc as u16;
            }
        }
        Ok(())
    }

    /// The end of a run of digits and semicolons from `cp`.
    fn run_end(b: &[u8], cp: usize, semicolons: bool) -> usize {
        let mut last = cp;
        while last < b.len() && (b[last].is_ascii_digit() || (semicolons && b[last] == b';')) {
            last += 1;
        }
        last
    }

    /// Raster attributes, `"Pan;Pad;Ph;Pv` (sixel_parse_attributes).
    fn parse_attributes(&mut self, b: &[u8], cp: usize) -> Option<usize> {
        let last = Self::run_end(b, cp, true);
        let (_, e) = strtoul(b, cp);
        if e == last || b.get(e) != Some(&b';') {
            return Some(last);
        }
        let (_, e) = strtoul(b, e + 1);
        if e == last {
            return Some(last);
        }
        if b.get(e) != Some(&b';') {
            return None;
        }
        let (x, e) = strtoul(b, e + 1);
        if e == last || b.get(e) != Some(&b';') {
            return None;
        }
        if x > SIXEL_WIDTH_LIMIT {
            return None;
        }
        let (y, e) = strtoul(b, e + 1);
        if e != last || y > SIXEL_HEIGHT_LIMIT {
            return None;
        }
        self.x = x;
        let _ = self.expand_lines(y);
        self.set_ra = true;
        self.ra_x = x;
        self.ra_y = y;
        Some(last)
    }

    /// A colour introducer, `#Pc` or `#Pc;Pu;Px;Py;Pz` (sixel_parse_colour).
    fn parse_colour(&mut self, b: &[u8], cp: usize) -> Option<usize> {
        let last = Self::run_end(b, cp, true);
        let (c, e) = strtoul(b, cp);
        if c > SIXEL_COLOUR_REGISTERS {
            return None;
        }
        if self.used_colours <= c {
            self.used_colours = c + 1;
        }
        self.dc = c + 1;
        if e == last || b.get(e) != Some(&b';') {
            return Some(last);
        }
        let mut vals = [0u32; 4];
        let mut e = e;
        for (n, v) in vals.iter_mut().enumerate() {
            let (val, ne) = strtoul(b, e + 1);
            *v = val;
            e = ne;
            if n < 3 && (e == last || b.get(e) != Some(&b';')) {
                return None;
            }
        }
        if e != last {
            return None;
        }
        let [kind, c1, c2, c3] = vals;
        if (kind != 1 && kind != 2)
            || (kind == 1 && (c1 > 360 || c2 > 100 || c3 > 100))
            || (kind == 2 && (c1 > 100 || c2 > 100 || c3 > 100))
        {
            return None;
        }
        if c as usize + 1 > self.colours.len() {
            self.colours.resize(c as usize + 1, 0);
        }
        self.colours[c as usize] = (kind << 25) | (c1 << 16) | (c2 << 8) | c3;
        Some(last)
    }

    /// A repeat, `!Pn` and the sixel (sixel_parse_repeat).
    fn parse_repeat(&mut self, b: &[u8], cp: usize) -> Option<usize> {
        let mut last = cp;
        while last < b.len() && b[last].is_ascii_digit() {
            last += 1;
            if last - cp == 31 {
                return None;
            }
        }
        if last == cp || last == b.len() {
            return None;
        }
        let digits = std::str::from_utf8(&b[cp..last]).ok()?;
        let n = super::super::colour::strtonum(digits, 1, SIXEL_WIDTH_LIMIT as i64).ok()? as u32;
        // tmux keeps the sixel in a signed char.
        let ch = (((b[last] as i8) as i32 - 0x3f) as i8) as i32 as u32;
        last += 1;
        for _ in 0..n {
            self.write(ch).ok()?;
            self.dx += 1;
        }
        Some(last)
    }

    /// Parses a sixel image from its data after the DCS parameters, `q...` without the ST
    /// (sixel_parse).
    pub fn parse(buf: &[u8], p2: u32, xpixel: u32, ypixel: u32) -> Option<SixelImage> {
        if buf.len() < 2 || buf[0] != b'q' {
            return None;
        }
        let mut si = SixelImage {
            xpixel,
            ypixel,
            p2,
            ..Default::default()
        };
        let mut cp = 1;
        while cp < buf.len() {
            let ch = buf[cp];
            cp += 1;
            match ch {
                b'"' => cp = si.parse_attributes(buf, cp)?,
                b'#' => cp = si.parse_colour(buf, cp)?,
                b'!' => cp = si.parse_repeat(buf, cp)?,
                b'-' => {
                    si.dx = 0;
                    si.dy += 6;
                }
                b'$' => si.dx = 0,
                _ => {
                    // A control, or a byte above 0x7f (a negative char), is skipped.
                    if ch < 0x20 || ch >= 0x80 {
                        continue;
                    }
                    if !(0x3f..=0x7e).contains(&ch) {
                        return None;
                    }
                    si.write((ch - 0x3f) as u32).ok()?;
                    si.dx += 1;
                }
            }
        }
        if si.x == 0 || si.y == 0 {
            return None;
        }
        Some(si)
    }

    /// Its size in cells (sixel_size_in_cells).
    pub fn size_in_cells(&self) -> (u32, u32) {
        let x = self.x / self.xpixel + u32::from(self.x % self.xpixel != 0);
        let y = self.y / self.ypixel + u32::from(self.y % self.ypixel != 0);
        (x, y)
    }

    /// The cell size it was made for (sixel_cell_size).
    pub fn cell_size(&self) -> (u32, u32) {
        (self.xpixel, self.ypixel)
    }

    /// The part at ox,oy, sx by sy cells, made for cells xpixel by ypixel (0 keeps its own),
    /// with its colours if asked (sixel_scale).
    #[allow(clippy::too_many_arguments)]
    pub fn scale(
        &self,
        xpixel: u32,
        ypixel: u32,
        ox: u32,
        oy: u32,
        sx: u32,
        sy: u32,
        colours: bool,
    ) -> Option<SixelImage> {
        let (cx, cy) = self.size_in_cells();
        if ox >= cx || oy >= cy {
            return None;
        }
        let sx = if ox + sx >= cx { cx - ox } else { sx };
        let sy = if oy + sy >= cy { cy - oy } else { sy };
        let xpixel = if xpixel == 0 { self.xpixel } else { xpixel };
        let ypixel = if ypixel == 0 { self.ypixel } else { ypixel };

        let (pox, poy) = (ox * self.xpixel, oy * self.ypixel);
        let (psx, psy) = (sx * self.xpixel, sy * self.ypixel);
        let (tsx, tsy) = (sx * xpixel, sy * ypixel);

        let mut new = SixelImage {
            xpixel,
            ypixel,
            p2: self.p2,
            set_ra: self.set_ra,
            ..Default::default()
        };
        new.ra_x = self.ra_x.min(psx) * xpixel / self.xpixel;
        new.ra_y = self.ra_y.min(psy) * ypixel / self.ypixel;
        new.used_colours = self.used_colours;
        for y in 0..tsy {
            let py = poy + (y as f64 * psy as f64 / tsy as f64) as u32;
            for x in 0..tsx {
                let px = pox + (x as f64 * psx as f64 / tsx as f64) as u32;
                let _ = new.set_pixel(x, y, self.get_pixel(px, py));
            }
        }
        if colours && !self.colours.is_empty() {
            new.colours = self.colours.clone();
        }
        Some(new)
    }

    /// The image as sixel, `ESC P 0;<p2> q ... ESC \`, with another image's registers if
    /// given; None if it uses no colour (sixel_print).
    pub fn print(&self, map: Option<&SixelImage>) -> Option<Vec<u8>> {
        let colours = map.map_or(&self.colours, |m| &m.colours);
        let used_colours = self.used_colours as usize;
        if used_colours == 0 {
            return None;
        }
        let mut buf: Vec<u8> = Vec::with_capacity(8192);
        buf.extend_from_slice(format!("\x1bP0;{}q", self.p2).as_bytes());
        if self.set_ra {
            buf.extend_from_slice(format!("\"1;1;{};{}", self.ra_x, self.ra_y).as_bytes());
        }
        for (i, c) in colours.iter().enumerate() {
            // A register never set is left out: "#i;0;0;0;0" is no colour, and parsing
            // refuses it, so the image would be lost across the move.
            if *c == 0 {
                continue;
            }
            buf.extend_from_slice(
                format!(
                    "#{};{};{};{};{}",
                    i,
                    c >> 25,
                    (c >> 16) & 0x1ff,
                    (c >> 8) & 0xff,
                    c & 0xff
                )
                .as_bytes(),
            );
        }
        let mut chunks = vec![Chunk::default(); used_colours];
        let mut active: Vec<usize> = Vec::with_capacity(used_colours);
        let mut y = 0;
        while y < self.y {
            active.clear();
            self.compress_colours(&mut chunks, y, &mut active);
            for &c in &active {
                let chunk = &mut chunks[c];
                buf.extend_from_slice(format!("#{c}").as_bytes());
                buf.extend_from_slice(&chunk.data);
                print_repeat(&mut buf, chunk.count, chunk.pattern.wrapping_add(0x3f));
                buf.push(b'$');
                chunk.data.clear();
                chunk.next_x = 0;
                chunk.count = 0;
            }
            if buf.last() == Some(&b'$') {
                buf.pop();
            }
            buf.push(b'-');
            y += 6;
        }
        if buf.last() == Some(&b'-') {
            buf.pop();
        }
        buf.extend_from_slice(b"\x1b\\");
        Some(buf)
    }

    /// One band of six rows, into each colour's chunk (sixel_print_compress_colors).
    fn compress_colours(&self, chunks: &mut [Chunk], y: u32, active: &mut Vec<usize>) {
        for x in 0..self.x {
            let mut colors = [0u16; 6];
            for (i, slot) in colors.iter_mut().enumerate() {
                let v = self.get_pixel(x, y + i as u32);
                if y + (i as u32) < self.y && v != 0 {
                    *slot = v;
                    if let Some(ch) = chunks.get_mut(v as usize - 1) {
                        ch.next_pattern |= 1 << i;
                    }
                }
            }
            for v in colors {
                if v == 0 {
                    continue;
                }
                let c = v as usize - 1;
                let Some(chunk) = chunks.get_mut(c) else {
                    continue;
                };
                if chunk.next_x == x + 1 {
                    continue;
                }
                if chunk.next_y < y + 1 {
                    chunk.next_y = y + 1;
                    active.push(c);
                }
                let dx = x - chunk.next_x;
                if chunk.pattern != chunk.next_pattern || dx != 0 {
                    let p = chunk.pattern.wrapping_add(0x3f);
                    print_repeat(&mut chunk.data, chunk.count, p);
                    print_repeat(&mut chunk.data, dx, b'?');
                    chunk.pattern = chunk.next_pattern;
                    chunk.count = 0;
                }
                chunk.count += 1;
                chunk.next_pattern = 0;
                chunk.next_x = x + 1;
            }
        }
    }

    /// The image as RGBA a row at a time (width, height, pixels), a pixel no sixel set
    /// transparent (sixel_to_pixels).
    pub fn to_pixels(&self) -> Option<(u32, u32, Vec<u8>)> {
        if self.x == 0 || self.y == 0 {
            return None;
        }
        let mut pixels = vec![0u8; self.x as usize * self.y as usize * 4];
        let n = (self.colours.len() as u32).max(self.used_colours).max(16);
        let rgb: Vec<[u8; 3]> = (0..n).map(|c| self.register_rgb(c)).collect();
        for (y, sl) in self.lines.iter().enumerate() {
            for (x, c) in sl.data.iter().enumerate().take(self.x as usize) {
                if *c == 0 {
                    continue;
                }
                let p = (y * self.x as usize + x) * 4;
                if let Some(col) = rgb.get(*c as usize - 1) {
                    pixels[p..p + 3].copy_from_slice(col);
                }
                pixels[p + 3] = 255;
            }
        }
        Some((self.x, self.y, pixels))
    }

    /// A register as 8-bit RGB (sixel_register_rgb).
    fn register_rgb(&self, c: u32) -> [u8; 3] {
        let reg = self.colours.get(c as usize).copied().unwrap_or(0);
        let pct = |v: u32| ((v * 255 + 50) / 100) as u8;
        if reg == 0 {
            let d = DEFAULT_COLOURS[(c as usize) % 16];
            return [pct(d[0] as u32), pct(d[1] as u32), pct(d[2] as u32)];
        }
        let kind = reg >> 25;
        let (c1, c2, c3) = ((reg >> 16) & 0x1ff, (reg >> 8) & 0xff, reg & 0xff);
        if kind == 2 {
            return [pct(c1), pct(c2), pct(c3)];
        }
        // HLS, sixel's hue (0 blue) turned to the usual (0 red).
        let h = ((c1 + 240) % 360) as f64;
        let l = c2 as f64 / 100.0;
        let s = c3 as f64 / 100.0;
        if s == 0.0 {
            let v = (l * 255.0 + 0.5) as u8;
            return [v, v, v];
        }
        let m2 = if l <= 0.5 {
            l * (1.0 + s)
        } else {
            l + s - l * s
        };
        let m1 = 2.0 * l - m2;
        [
            hls_channel(m1, m2, h + 120.0),
            hls_channel(m1, m2, h),
            hls_channel(m1, m2, h - 120.0),
        ]
    }

    /// An image from RGB (bpp 3) or RGBA (bpp 4) pixels a row at a time, for cells xpixel by
    /// ypixel (sixel_from_pixels). A pixel less than half opaque is left out. Colours go in
    /// bins of 5 bits a channel; the 256 fullest become the palette, each its pixels' average,
    /// and every other bin takes the nearest.
    pub fn from_pixels(
        pixels: &[u8],
        w: u32,
        h: u32,
        bpp: u32,
        xpixel: u32,
        ypixel: u32,
    ) -> Option<SixelImage> {
        if w == 0
            || h == 0
            || w > SIXEL_WIDTH_LIMIT
            || h > SIXEL_HEIGHT_LIMIT
            || (bpp != 3 && bpp != 4)
            || xpixel == 0
            || ypixel == 0
            || pixels.len() < (w as usize * h as usize * bpp as usize)
        {
            return None;
        }
        const BITS: u32 = 5;
        const BINS: usize = 1 << (3 * BITS);
        const PALETTE: usize = 256;
        let bin_of = |p: &[u8]| {
            let shift = 8 - BITS;
            (((p[0] >> shift) as usize) << (2 * BITS))
                | (((p[1] >> shift) as usize) << BITS)
                | (p[2] >> shift) as usize
        };
        let pixel = |x: u32, y: u32| {
            let o = (y as usize * w as usize + x as usize) * bpp as usize;
            &pixels[o..o + bpp as usize]
        };
        let mut count = vec![0u64; BINS];
        let mut sum = vec![0u64; BINS * 3];
        for y in 0..h {
            for x in 0..w {
                let p = pixel(x, y);
                if bpp == 4 && p[3] < 128 {
                    continue;
                }
                let bin = bin_of(p);
                count[bin] += 1;
                for j in 0..3 {
                    sum[bin * 3 + j] += p[j] as u64;
                }
            }
        }
        let mut order: Vec<(usize, u64)> = (0..BINS)
            .filter(|i| count[*i] != 0)
            .map(|i| (i, count[i]))
            .collect();
        order.sort_by(|a, b| b.1.cmp(&a.1).then(a.0.cmp(&b.0)));
        order.truncate(PALETTE);
        let n = order.len();

        let mut si = SixelImage {
            xpixel,
            ypixel,
            p2: 1,
            set_ra: true,
            ra_x: w,
            ra_y: h,
            ..Default::default()
        };
        let nc = if n == 0 { 1 } else { n };
        si.used_colours = nc as u32;
        si.colours = vec![0; nc];

        let mut map = vec![0u32; BINS];
        let mut pal = vec![[0u32; 3]; n];
        for (i, (bin, _)) in order.iter().enumerate() {
            for j in 0..3 {
                pal[i][j] = (sum[bin * 3 + j] / count[*bin]) as u32;
            }
            si.colours[i] = sixel_rgb(pal[i][0], pal[i][1], pal[i][2]);
            map[*bin] = i as u32 + 1;
        }
        for bin in 0..BINS {
            if count[bin] == 0 || map[bin] != 0 {
                continue;
            }
            let mean: Vec<i64> = (0..3)
                .map(|j| (sum[bin * 3 + j] / count[bin]) as i64)
                .collect();
            let mut best = 0;
            let mut bestd = u64::MAX;
            for (i, p) in pal.iter().enumerate() {
                let (dr, dg, db) = (
                    mean[0] - p[0] as i64,
                    mean[1] - p[1] as i64,
                    mean[2] - p[2] as i64,
                );
                let d = (dr * dr + dg * dg + db * db) as u64;
                if d < bestd {
                    bestd = d;
                    best = i;
                }
            }
            map[bin] = best as u32 + 1;
        }

        si.x = w;
        si.y = h;
        si.lines = (0..h)
            .map(|y| SixelLine {
                data: (0..w)
                    .map(|x| {
                        let p = pixel(x, y);
                        if bpp == 4 && p[3] < 128 {
                            0
                        } else {
                            map[bin_of(p)] as u16
                        }
                    })
                    .collect(),
            })
            .collect();
        Some(si)
    }
}

#[derive(Clone, Default)]
struct Chunk {
    next_x: u32,
    next_y: u32,
    count: u32,
    pattern: u8,
    next_pattern: u8,
    data: Vec<u8>,
}

/// A run of one sixel (sixel_print_repeat).
fn print_repeat(buf: &mut Vec<u8>, count: u32, ch: u8) {
    match count {
        0 => {}
        1..=3 => buf.extend(std::iter::repeat_n(ch, count as usize)),
        _ => {
            buf.extend_from_slice(format!("!{count}").as_bytes());
            buf.push(ch);
        }
    }
}

/// A colour as a register holds it: RGB, each 0 to 100 (sixel_rgb).
fn sixel_rgb(r: u32, g: u32, b: u32) -> u32 {
    (2 << 25)
        | (((r * 100 + 127) / 255) << 16)
        | (((g * 100 + 127) / 255) << 8)
        | ((b * 100 + 127) / 255)
}

/// The VT340's registers before a program sets them, RGB 0 to 100.
const DEFAULT_COLOURS: [[u8; 3]; 16] = [
    [0, 0, 0],
    [20, 20, 80],
    [80, 13, 13],
    [20, 80, 20],
    [80, 20, 80],
    [20, 80, 80],
    [80, 80, 20],
    [53, 53, 53],
    [26, 26, 26],
    [33, 33, 60],
    [60, 26, 26],
    [33, 60, 33],
    [60, 33, 60],
    [33, 60, 60],
    [60, 60, 33],
    [80, 80, 80],
];

/// One HLS channel (sixel_hls_channel).
fn hls_channel(m1: f64, m2: f64, hue: f64) -> u8 {
    let mut hue = hue;
    if hue < 0.0 {
        hue += 360.0;
    }
    if hue >= 360.0 {
        hue -= 360.0;
    }
    let v = if hue < 60.0 {
        m1 + (m2 - m1) * hue / 60.0
    } else if hue < 180.0 {
        m2
    } else if hue < 240.0 {
        m1 + (m2 - m1) * (240.0 - hue) / 60.0
    } else {
        m1
    };
    (v * 255.0 + 0.5) as u32 as u8
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn parse_and_print_round_trip() {
        // Two colours: a 4x6 red block then 2 columns of green below, with raster attributes.
        let data = b"q\"1;1;4;12#0;2;100;0;0#1;2;0;100;0#0!4~-#1~~";
        let si = SixelImage::parse(data, 0, 2, 6).unwrap();
        assert_eq!((si.x, si.y), (4, 12));
        assert_eq!(si.size_in_cells(), (2, 2));
        assert_eq!(si.get_pixel(3, 5), 1);
        assert_eq!(si.get_pixel(1, 6), 2);
        assert_eq!(si.get_pixel(3, 6), 0);
        let out = si.print(None).unwrap();
        let text = String::from_utf8(out.clone()).unwrap();
        assert!(
            text.starts_with("\x1bP0;0q\"1;1;4;12#0;2;100;0;0#1;2;0;100;0"),
            "{text}"
        );
        assert!(text.ends_with("\x1b\\"));
        // Printing then parsing gives the same pixels.
        let q = out.iter().position(|b| *b == b'q').unwrap();
        let back = SixelImage::parse(&out[q..out.len() - 2], 0, 2, 6).unwrap();
        assert_eq!(back.lines, si.lines);
        assert_eq!(back.colours, si.colours);
    }

    #[test]
    fn bad_images() {
        assert!(SixelImage::parse(b"q", 0, 1, 1).is_none());
        assert!(SixelImage::parse(b"x~", 0, 1, 1).is_none());
        assert!(SixelImage::parse(b"q#1;3;0;0;0~", 0, 1, 1).is_none());
        assert!(SixelImage::parse(b"q!0~", 0, 1, 1).is_none());
        assert!(SixelImage::parse(b"q!10001~", 0, 1, 1).is_none());
        assert!(SixelImage::parse(b"q\"1;1;10001;1~", 0, 1, 1).is_none());
        assert!(SixelImage::parse(b"q\x80~", 0, 1, 1).is_some());
        assert!(SixelImage::parse(b"q ~", 0, 1, 1).is_none());
    }

    #[test]
    fn scaling() {
        let si = SixelImage::parse(b"q#0;2;100;0;0!8~-!8~", 0, 4, 6).unwrap();
        assert_eq!(si.size_in_cells(), (2, 2));
        let half = si.scale(2, 3, 0, 0, 2, 2, true).unwrap();
        assert_eq!((half.x, half.y), (4, 6));
        assert_eq!(half.colours, si.colours);
        let bottom = si.scale(0, 0, 0, 1, 2, 1, false).unwrap();
        assert_eq!((bottom.x, bottom.y), (8, 6));
        assert!(bottom.colours.is_empty());
        assert!(si.scale(0, 0, 2, 0, 1, 1, true).is_none());
    }

    #[test]
    fn pixels_round_trip() {
        let mut px = vec![0u8; 3 * 2 * 4];
        for (i, p) in px.chunks_mut(4).enumerate() {
            p.copy_from_slice(&[
                if i % 2 == 0 { 255 } else { 0 },
                0,
                0,
                if i == 5 { 0 } else { 255 },
            ]);
        }
        let si = SixelImage::from_pixels(&px, 3, 2, 4, 1, 1).unwrap();
        assert_eq!(si.used_colours, 2);
        let (w, h, back) = si.to_pixels().unwrap();
        assert_eq!((w, h), (3, 2));
        assert_eq!(&back[0..4], &[255, 0, 0, 255]);
        assert_eq!(&back[4..8], &[0, 0, 0, 255]);
        assert_eq!(back[5 * 4 + 3], 0);
    }

    #[test]
    fn hls_registers() {
        let si = SixelImage::parse(b"#0;1;120;50;100~", 0, 1, 1);
        assert!(si.is_none());
        let si = SixelImage::parse(b"q#0;1;120;50;100~", 0, 1, 1).unwrap();
        // Sixel hue 120 is red.
        assert_eq!(si.register_rgb(0), [255, 0, 0]);
        assert_eq!(si.register_rgb(5), [51, 204, 204]);
    }
}
