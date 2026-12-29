//! Unicode keys: a character's key code is packed as tmux's `utf8_char` (utf8.c's
//! utf8_from_data and utf8_to_data), so the keyboard, the bindings and what a key sends into a
//! pane agree. The key codes themselves are `ordos_platform::keys`'.

use ordos_platform::keys::KEYC_MASK_KEY;

/// A character's key: its UTF-8 size in bits 24-28 and width plus one in bits 29-31. Up to
/// three bytes the low bits are the bytes themselves, exactly as tmux packs them; a four-byte
/// character carries its code point there, where tmux kept an index into a table of the
/// process's own (nothing outside the process could read it).
pub fn unicode(ch: char) -> u64 {
    let mut buf = [0u8; 4];
    let s: &str = ch.encode_utf8(&mut buf);
    let width = (uniseg::string_width(s) as u64).min(2);
    let bytes = s.as_bytes();
    let low = if bytes.len() <= 3 {
        bytes
            .iter()
            .enumerate()
            .fold(0u64, |v, (i, b)| v | ((*b as u64) << (8 * i)))
    } else {
        ch as u64
    };
    ((bytes.len() as u64) << 24) | ((width + 1) << 29) | low
}

/// The character a Unicode key is ([`unicode`]'s inverse), or None for a key with no size.
pub fn unicode_char(key: u64) -> Option<char> {
    let k = key & KEYC_MASK_KEY;
    let size = ((k >> 24) & 0x1f) as usize;
    match size {
        1..=3 => {
            let bytes: Vec<u8> = (0..size).map(|i| ((k >> (8 * i)) & 0xff) as u8).collect();
            let s = std::str::from_utf8(&bytes).ok()?;
            let mut chars = s.chars();
            let ch = chars.next()?;
            chars.next().is_none().then_some(ch)
        }
        4 => char::from_u32((k & 0xffffff) as u32),
        _ => None,
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use ordos_platform::keys::{KeyCode, KEYC_F1};

    #[test]
    fn unicode_packs_as_tmux_does() {
        // é is C3 A9: size 2, width 1 (stored 2), the bytes low end first.
        assert_eq!(unicode('é'), (2 << 24) | (2 << 29) | 0xa9c3);
        assert_eq!(unicode_char(unicode('é')), Some('é'));
        assert_eq!(unicode('中') >> 29, 3, "wide");
        assert_eq!(unicode_char(unicode('中')), Some('中'));
        assert_eq!(unicode_char(unicode('😀')), Some('😀'));
        assert!(KeyCode(unicode('😀')).is_unicode());
        assert!(!KeyCode('a' as u64).is_unicode());
        assert!(!KeyCode(KEYC_F1).is_unicode());
    }
}
