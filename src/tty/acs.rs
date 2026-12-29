//! Line drawing (tty-acs.c): the VT100 alternate character set as UTF-8, back again, and the
//! double, heavy and rounded border sets.

use super::term::Term;
use crate::draw::TermCode;
use crate::screen::Utf8Data;

/// ACS keys to UTF-8, sorted by key (tty_acs_table).
static TABLE: [(u8, &str); 36] = [
    (b'+', "\u{2192}"), // arrow pointing right
    (b',', "\u{2190}"), // arrow pointing left
    (b'-', "\u{2191}"), // arrow pointing up
    (b'.', "\u{2193}"), // arrow pointing down
    (b'0', "\u{25ae}"), // solid square block
    (b'`', "\u{25c6}"), // diamond
    (b'a', "\u{2592}"), // checker board (stipple)
    (b'b', "\u{2409}"),
    (b'c', "\u{240c}"),
    (b'd', "\u{240d}"),
    (b'e', "\u{240a}"),
    (b'f', "\u{00b0}"), // degree symbol
    (b'g', "\u{00b1}"), // plus/minus
    (b'h', "\u{2424}"),
    (b'i', "\u{240b}"),
    (b'j', "\u{2518}"), // lower right corner
    (b'k', "\u{2510}"), // upper right corner
    (b'l', "\u{250c}"), // upper left corner
    (b'm', "\u{2514}"), // lower left corner
    (b'n', "\u{253c}"), // large plus or crossover
    (b'o', "\u{23ba}"), // scan line 1
    (b'p', "\u{23bb}"), // scan line 3
    (b'q', "\u{2500}"), // horizontal line
    (b'r', "\u{23bc}"), // scan line 7
    (b's', "\u{23bd}"), // scan line 9
    (b't', "\u{251c}"), // tee pointing right
    (b'u', "\u{2524}"), // tee pointing left
    (b'v', "\u{2534}"), // tee pointing up
    (b'w', "\u{252c}"), // tee pointing down
    (b'x', "\u{2502}"), // vertical line
    (b'y', "\u{2264}"), // less-than-or-equal-to
    (b'z', "\u{2265}"), // greater-than-or-equal-to
    (b'{', "\u{03c0}"), // greek pi
    (b'|', "\u{2260}"), // not-equal
    (b'}', "\u{00a3}"), // UK pound sign
    (b'~', "\u{00b7}"), // bullet
];

/// UTF-8 to ACS keys, two-byte and three-byte, sorted by bytes (tty_acs_reverse2, 3).
static REVERSE2: [(&str, u8); 1] = [("\u{00b7}", b'~')];
static REVERSE3: [(&str, u8); 32] = [
    ("\u{2500}", b'q'),
    ("\u{2501}", b'q'),
    ("\u{2502}", b'x'),
    ("\u{2503}", b'x'),
    ("\u{250c}", b'l'),
    ("\u{250f}", b'k'),
    ("\u{2510}", b'k'),
    ("\u{2513}", b'l'),
    ("\u{2514}", b'm'),
    ("\u{2517}", b'm'),
    ("\u{2518}", b'j'),
    ("\u{251b}", b'j'),
    ("\u{251c}", b't'),
    ("\u{2523}", b't'),
    ("\u{2524}", b'u'),
    ("\u{252b}", b'u'),
    ("\u{2533}", b'w'),
    ("\u{2534}", b'v'),
    ("\u{253b}", b'v'),
    ("\u{253c}", b'n'),
    ("\u{254b}", b'n'),
    ("\u{2550}", b'q'),
    ("\u{2551}", b'x'),
    ("\u{2554}", b'l'),
    ("\u{2557}", b'k'),
    ("\u{255a}", b'm'),
    ("\u{255d}", b'j'),
    ("\u{2560}", b't'),
    ("\u{2563}", b'u'),
    ("\u{2566}", b'w'),
    ("\u{2569}", b'v'),
    ("\u{256c}", b'n'),
];

/// The border sets by cell type (CELL_*): none, then the 12 kinds a border cell can be.
static DOUBLE: [&str; 13] = [
    "", "\u{2551}", "\u{2550}", "\u{2554}", "\u{2557}", "\u{255a}", "\u{255d}", "\u{2566}",
    "\u{2569}", "\u{2560}", "\u{2563}", "\u{256c}", "\u{00b7}",
];
static HEAVY: [&str; 13] = [
    "", "\u{2503}", "\u{2501}", "\u{250f}", "\u{2513}", "\u{2517}", "\u{251b}", "\u{2533}",
    "\u{253b}", "\u{2523}", "\u{252b}", "\u{254b}", "\u{00b7}",
];
// As the C has them: the rounded set's top and bottom tees and cross are the heavy ones.
static ROUNDED: [&str; 13] = [
    "", "\u{2502}", "\u{2500}", "\u{256d}", "\u{256e}", "\u{2570}", "\u{256f}", "\u{2533}",
    "\u{253b}", "\u{251c}", "\u{2524}", "\u{254b}", "\u{00b7}",
];

fn border(set: &[&str; 13], cell_type: usize) -> Utf8Data {
    let s = set[cell_type].as_bytes();
    let mut ud = Utf8Data::default();
    ud.data[..s.len()].copy_from_slice(s);
    ud.size = s.len() as u8;
    ud.have = 0;
    ud.width = if s.is_empty() { 0 } else { 1 };
    ud
}

/// A border cell in the double style (tty_acs_double_borders).
pub fn double_borders(cell_type: usize) -> Utf8Data {
    border(&DOUBLE, cell_type)
}

/// A border cell in the heavy style (tty_acs_heavy_borders).
pub fn heavy_borders(cell_type: usize) -> Utf8Data {
    border(&HEAVY, cell_type)
}

/// A border cell in the rounded style (tty_acs_rounded_borders).
pub fn rounded_borders(cell_type: usize) -> Utf8Data {
    border(&ROUNDED, cell_type)
}

/// Whether this terminal draws lines with ACS rather than UTF-8 (tty_acs_needed): when U8 is
/// present and zero (a way to turn UTF-8 line drawing off), or the client isn't UTF-8.
pub fn needed(term: Option<&Term>, client_utf8: bool) -> bool {
    let Some(term) = term else {
        return false;
    };
    if term.has(TermCode::U8) && term.number(TermCode::U8) == 0 {
        return true;
    }
    !client_utf8
}

/// What to send for ACS key `ch` (tty_acs_get): the terminal's ACS character when ACS is
/// needed, else its UTF-8; none when it has neither.
pub fn get(term: Option<&Term>, client_utf8: bool, ch: u8) -> Option<Vec<u8>> {
    if needed(term, client_utf8) {
        let c = term?.acs[ch as usize];
        if c == 0 {
            return None;
        }
        return Some(vec![c]);
    }
    TABLE
        .binary_search_by_key(&ch, |(k, _)| *k)
        .ok()
        .map(|i| TABLE[i].1.as_bytes().to_vec())
}

/// The ACS key for a UTF-8 line-drawing character, if it is one (tty_acs_reverse_get).
pub fn reverse_get(s: &[u8]) -> Option<u8> {
    let table: &[(&str, u8)] = match s.len() {
        2 => &REVERSE2,
        3 => &REVERSE3,
        _ => return None,
    };
    table
        .binary_search_by(|(k, _)| k.as_bytes().cmp(s))
        .ok()
        .map(|i| table[i].1)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn tables_are_sorted_for_the_search() {
        assert!(TABLE.windows(2).all(|w| w[0].0 < w[1].0));
        assert!(REVERSE3
            .windows(2)
            .all(|w| w[0].0.as_bytes() < w[1].0.as_bytes()));
    }

    #[test]
    fn utf8_clients_get_utf8_and_others_acs() {
        let term = Term::create_cells();
        assert_eq!(get(Some(&term), true, b'q').unwrap(), "\u{2500}".as_bytes());
        assert_eq!(get(Some(&term), true, b'Q'), None);
        // The window's terminal has no ACS characters.
        assert_eq!(get(Some(&term), false, b'q'), None);
        assert!(!needed(None, false));
    }

    #[test]
    fn line_drawing_reverses_to_its_key() {
        assert_eq!(reverse_get("\u{2550}".as_bytes()), Some(b'q'));
        assert_eq!(reverse_get("\u{00b7}".as_bytes()), Some(b'~'));
        assert_eq!(reverse_get(b"q"), None);
        assert_eq!(reverse_get("\u{2501}x".as_bytes()), None);
    }

    #[test]
    fn borders_are_one_cell() {
        let ud = heavy_borders(2);
        assert_eq!(ud.bytes(), "\u{2501}".as_bytes());
        assert_eq!((ud.size, ud.width), (3, 1));
        assert_eq!(rounded_borders(3).bytes(), "\u{256d}".as_bytes());
        assert_eq!(double_borders(12).size, 2);
        assert_eq!(double_borders(0).size, 0);
    }
}
