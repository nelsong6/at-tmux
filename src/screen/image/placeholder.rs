//! Unicode placeholders (image-placeholder.c; kitty graphics, TMUX-215): a program transmits
//! an image as a virtual placement (a=T with U=1, c and r the cells it fills), which draws
//! nothing itself, then writes placeholder characters where it is to show: U+10EEEE, its
//! foreground the image ID, then a diacritic for the row and one for the column of the image
//! cell. The position is part of the text, so a resize, scroll, redraw or window switch carries
//! it like any character. A placeholder is blank to the terminal, the image's cell drawn over
//! it.

use crate::screen::colour::{COLOUR_FLAG_256, COLOUR_FLAG_RGB};
use crate::screen::grid::Cell;
use crate::screen::utf8::Utf8Data;

/// U+10EEEE in UTF-8.
const PLACEHOLDER_BYTES: [u8; 4] = [0xf4, 0x8e, 0xbb, 0xae];

/// The row and column diacritics in kitty's order: combining characters of class 230 without
/// a decomposition, from Unicode 6.0.0 (kitty's gen/rowcolumn-diacritics.txt).
pub const DIACRITICS: [u32; 297] = [
    0x0305, 0x030D, 0x030E, 0x0310, 0x0312, 0x033D, 0x033E, 0x033F, 0x0346, 0x034A, 0x034B, 0x034C,
    0x0350, 0x0351, 0x0352, 0x0357, 0x035B, 0x0363, 0x0364, 0x0365, 0x0366, 0x0367, 0x0368, 0x0369,
    0x036A, 0x036B, 0x036C, 0x036D, 0x036E, 0x036F, 0x0483, 0x0484, 0x0485, 0x0486, 0x0487, 0x0592,
    0x0593, 0x0594, 0x0595, 0x0597, 0x0598, 0x0599, 0x059C, 0x059D, 0x059E, 0x059F, 0x05A0, 0x05A1,
    0x05A8, 0x05A9, 0x05AB, 0x05AC, 0x05AF, 0x05C4, 0x0610, 0x0611, 0x0612, 0x0613, 0x0614, 0x0615,
    0x0616, 0x0617, 0x0657, 0x0658, 0x0659, 0x065A, 0x065B, 0x065D, 0x065E, 0x06D6, 0x06D7, 0x06D8,
    0x06D9, 0x06DA, 0x06DB, 0x06DC, 0x06DF, 0x06E0, 0x06E1, 0x06E2, 0x06E4, 0x06E7, 0x06E8, 0x06EB,
    0x06EC, 0x0730, 0x0732, 0x0733, 0x0735, 0x0736, 0x073A, 0x073D, 0x073F, 0x0740, 0x0741, 0x0743,
    0x0745, 0x0747, 0x0749, 0x074A, 0x07EB, 0x07EC, 0x07ED, 0x07EE, 0x07EF, 0x07F0, 0x07F1, 0x07F3,
    0x0816, 0x0817, 0x0818, 0x0819, 0x081B, 0x081C, 0x081D, 0x081E, 0x081F, 0x0820, 0x0821, 0x0822,
    0x0823, 0x0825, 0x0826, 0x0827, 0x0829, 0x082A, 0x082B, 0x082C, 0x082D, 0x0951, 0x0953, 0x0954,
    0x0F82, 0x0F83, 0x0F86, 0x0F87, 0x135D, 0x135E, 0x135F, 0x17DD, 0x193A, 0x1A17, 0x1A75, 0x1A76,
    0x1A77, 0x1A78, 0x1A79, 0x1A7A, 0x1A7B, 0x1A7C, 0x1B6B, 0x1B6D, 0x1B6E, 0x1B6F, 0x1B70, 0x1B71,
    0x1B72, 0x1B73, 0x1CD0, 0x1CD1, 0x1CD2, 0x1CDA, 0x1CDB, 0x1CE0, 0x1DC0, 0x1DC1, 0x1DC3, 0x1DC4,
    0x1DC5, 0x1DC6, 0x1DC7, 0x1DC8, 0x1DC9, 0x1DCB, 0x1DCC, 0x1DD1, 0x1DD2, 0x1DD3, 0x1DD4, 0x1DD5,
    0x1DD6, 0x1DD7, 0x1DD8, 0x1DD9, 0x1DDA, 0x1DDB, 0x1DDC, 0x1DDD, 0x1DDE, 0x1DDF, 0x1DE0, 0x1DE1,
    0x1DE2, 0x1DE3, 0x1DE4, 0x1DE5, 0x1DE6, 0x1DFE, 0x20D0, 0x20D1, 0x20D4, 0x20D5, 0x20D6, 0x20D7,
    0x20DB, 0x20DC, 0x20E1, 0x20E7, 0x20E9, 0x20F0, 0x2CEF, 0x2CF0, 0x2CF1, 0x2DE0, 0x2DE1, 0x2DE2,
    0x2DE3, 0x2DE4, 0x2DE5, 0x2DE6, 0x2DE7, 0x2DE8, 0x2DE9, 0x2DEA, 0x2DEB, 0x2DEC, 0x2DED, 0x2DEE,
    0x2DEF, 0x2DF0, 0x2DF1, 0x2DF2, 0x2DF3, 0x2DF4, 0x2DF5, 0x2DF6, 0x2DF7, 0x2DF8, 0x2DF9, 0x2DFA,
    0x2DFB, 0x2DFC, 0x2DFD, 0x2DFE, 0x2DFF, 0xA66F, 0xA67C, 0xA67D, 0xA6F0, 0xA6F1, 0xA8E0, 0xA8E1,
    0xA8E2, 0xA8E3, 0xA8E4, 0xA8E5, 0xA8E6, 0xA8E7, 0xA8E8, 0xA8E9, 0xA8EA, 0xA8EB, 0xA8EC, 0xA8ED,
    0xA8EE, 0xA8EF, 0xA8F0, 0xA8F1, 0xAAB0, 0xAAB2, 0xAAB3, 0xAAB7, 0xAAB8, 0xAABE, 0xAABF, 0xAAC1,
    0xFE20, 0xFE21, 0xFE22, 0xFE23, 0xFE24, 0xFE25, 0xFE26, 0x10A0F, 0x10A38, 0x1D185, 0x1D186,
    0x1D187, 0x1D188, 0x1D189, 0x1D1AA, 0x1D1AB, 0x1D1AC, 0x1D1AD, 0x1D242, 0x1D243, 0x1D244,
];

/// Decodes one UTF-8 character: its codepoint and the bytes it took, None if malformed
/// (placeholder_decode).
fn decode(p: &[u8]) -> Option<(u32, usize)> {
    let b0 = *p.first()?;
    if b0 < 0x80 {
        return Some((b0 as u32, 1));
    }
    let (n, mut cp) = if b0 & 0xe0 == 0xc0 {
        (2, (b0 & 0x1f) as u32)
    } else if b0 & 0xf0 == 0xe0 {
        (3, (b0 & 0x0f) as u32)
    } else if b0 & 0xf8 == 0xf0 {
        (4, (b0 & 0x07) as u32)
    } else {
        return None;
    };
    if p.len() < n {
        return None;
    }
    for b in &p[1..n] {
        if b & 0xc0 != 0x80 {
            return None;
        }
        cp = (cp << 6) | (b & 0x3f) as u32;
    }
    Some((cp, n))
}

/// The image cell a placeholder shows: the image ID from its foreground, the row and column
/// from its first two diacritics, and whether it is complete (a placeholder missing a
/// diacritic or an ID is blank but shows nothing).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Placeholder {
    pub id: u32,
    pub row: u32,
    pub col: u32,
    pub complete: bool,
}

/// Whether a cell is a placeholder, and which image cell it shows (image_placeholder_cell).
pub fn placeholder_cell(gc: &Cell) -> Option<Placeholder> {
    let mut p = gc.data.bytes();
    if !p.starts_with(&PLACEHOLDER_BYTES) {
        return None;
    }
    p = &p[PLACEHOLDER_BYTES.len()..];
    let id = if gc.fg & COLOUR_FLAG_RGB != 0 {
        (gc.fg & 0xffffff) as u32
    } else if gc.fg & COLOUR_FLAG_256 != 0 {
        (gc.fg & 0xff) as u32
    } else {
        0
    };
    let mut idx = [None, None];
    for slot in idx.iter_mut() {
        let Some((cp, n)) = decode(p) else { break };
        let Some(i) = DIACRITICS.iter().position(|d| *d == cp) else {
            break;
        };
        *slot = Some(i as u32);
        p = &p[n..];
    }
    Some(Placeholder {
        id,
        row: idx[0].unwrap_or(0),
        col: idx[1].unwrap_or(0),
        complete: id != 0 && idx[0].is_some() && idx[1].is_some(),
    })
}

/// The cell as the terminal gets it: a blank with the same background
/// (image_placeholder_blank).
pub fn placeholder_blank(gc: &Cell) -> Cell {
    let mut out = *gc;
    out.data = Utf8Data::one(b' ');
    out.fg = 8;
    out.us = 8;
    out.attr = 0;
    out.link = 0;
    out
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::screen::grid::DEFAULT_CELL;
    use crate::screen::utf8::Utf8Data;

    fn cell(s: &str, fg: i32) -> Cell {
        let mut gc = DEFAULT_CELL;
        let mut ud = Utf8Data::default();
        ud.data[..s.len()].copy_from_slice(s.as_bytes());
        ud.size = s.len() as u8;
        ud.width = 1;
        gc.data = ud;
        gc.fg = fg;
        gc
    }

    #[test]
    fn placeholders() {
        let full = cell("\u{10EEEE}\u{0305}\u{030D}", 7 | COLOUR_FLAG_256);
        assert_eq!(
            placeholder_cell(&full),
            Some(Placeholder {
                id: 7,
                row: 0,
                col: 1,
                complete: true
            })
        );
        let partial = cell("\u{10EEEE}\u{0305}", 0x0200_0005);
        assert_eq!(placeholder_cell(&partial).unwrap().complete, false);
        assert_eq!(placeholder_cell(&partial).unwrap().id, 5);
        assert_eq!(placeholder_cell(&cell("x", 1)), None);
        let blank = placeholder_blank(&full);
        assert_eq!(blank.data.bytes(), b" ");
        assert_eq!(blank.fg, 8);
    }
}
