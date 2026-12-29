//! Base64 as OSC 52 carries the clipboard: b64_ntop and b64_pton (compat/base64.c), whose
//! rules decide which clipboard texts a program may set.

const BASE64: &[u8; 64] = b"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
const PAD: u8 = b'=';

/// isspace in the C locale.
fn is_space(c: u8) -> bool {
    matches!(c, b' ' | b'\t' | b'\n' | 0x0b | 0x0c | b'\r')
}

/// b64_ntop: padded base64.
pub fn encode(src: &[u8]) -> String {
    let mut out = String::with_capacity(src.len().div_ceil(3) * 4);
    for chunk in src.chunks(3) {
        let b = [
            chunk[0],
            *chunk.get(1).unwrap_or(&0),
            *chunk.get(2).unwrap_or(&0),
        ];
        out.push(BASE64[(b[0] >> 2) as usize] as char);
        out.push(BASE64[(((b[0] & 0x03) << 4) | (b[1] >> 4)) as usize] as char);
        if chunk.len() > 1 {
            out.push(BASE64[(((b[1] & 0x0f) << 2) | (b[2] >> 6)) as usize] as char);
        } else {
            out.push(PAD as char);
        }
        if chunk.len() > 2 {
            out.push(BASE64[(b[2] & 0x3f) as usize] as char);
        } else {
            out.push(PAD as char);
        }
    }
    out
}

/// b64_pton into a buffer of `size` bytes: None for a character outside base64, padding in
/// the wrong place, bits left over, or more than fits.
pub fn decode(src: &[u8], size: usize) -> Option<Vec<u8>> {
    let mut target = vec![0u8; size];
    let mut tarindex = 0usize;
    let mut state = 0;
    let mut i = 0;
    let mut ch = 0u8;

    while i < src.len() {
        ch = src[i];
        i += 1;
        if ch == 0 {
            break;
        }
        if is_space(ch) {
            continue;
        }
        if ch == PAD {
            break;
        }
        let pos = BASE64.iter().position(|&b| b == ch)? as u8;
        match state {
            0 => {
                if tarindex >= size {
                    return None;
                }
                target[tarindex] = pos << 2;
                state = 1;
            }
            1 => {
                if tarindex >= size {
                    return None;
                }
                target[tarindex] |= pos >> 4;
                let next = (pos & 0x0f) << 4;
                if tarindex + 1 < size {
                    target[tarindex + 1] = next;
                } else if next != 0 {
                    return None;
                }
                tarindex += 1;
                state = 2;
            }
            2 => {
                if tarindex >= size {
                    return None;
                }
                target[tarindex] |= pos >> 2;
                let next = (pos & 0x03) << 6;
                if tarindex + 1 < size {
                    target[tarindex + 1] = next;
                } else if next != 0 {
                    return None;
                }
                tarindex += 1;
                state = 3;
            }
            _ => {
                if tarindex >= size {
                    return None;
                }
                target[tarindex] |= pos;
                tarindex += 1;
                state = 0;
            }
        }
        ch = 0;
    }

    let mut next = || {
        let c = src.get(i).copied().unwrap_or(0);
        i += 1;
        c
    };
    if ch == PAD {
        let mut c = next();
        match state {
            0 | 1 => return None,
            2 => {
                // Any spaces, then a second =.
                while c != 0 && is_space(c) {
                    c = next();
                }
                if c != PAD {
                    return None;
                }
                c = next();
                while c != 0 {
                    if !is_space(c) {
                        return None;
                    }
                    c = next();
                }
            }
            _ => {
                while c != 0 {
                    if !is_space(c) {
                        return None;
                    }
                    c = next();
                }
            }
        }
        // The bits past the last whole byte must be zero, or they would be a hidden channel.
        if tarindex < size && target[tarindex] != 0 {
            return None;
        }
    } else if state != 0 {
        return None;
    }
    target.truncate(tarindex);
    Some(target)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn encode_pads() {
        assert_eq!(encode(b""), "");
        assert_eq!(encode(b"a"), "YQ==");
        assert_eq!(encode(b"ab"), "YWI=");
        assert_eq!(encode(b"abc"), "YWJj");
        assert_eq!(encode(b"hello world"), "aGVsbG8gd29ybGQ=");
    }

    #[test]
    fn decode_as_b64_pton() {
        let d = |s: &str| decode(s.as_bytes(), (s.len() / 4) * 3);
        assert_eq!(d("YQ==").as_deref(), Some(&b"a"[..]));
        assert_eq!(d("YWI=").as_deref(), Some(&b"ab"[..]));
        assert_eq!(d("YWJj").as_deref(), Some(&b"abc"[..]));
        assert_eq!(d("aGVs bG8=").as_deref(), Some(&b"hello"[..]));
        // A character outside base64, a lone =, a missing second =, bits left over.
        assert_eq!(d("YW!j"), None);
        assert_eq!(d("Y===="), None);
        assert_eq!(d("YQ=x"), None);
        assert_eq!(d("YR=="), None);
        // Unpadded and partial: not on a byte boundary.
        assert_eq!(d("YWJjZ"), None);
        // Trailing spaces after padding are allowed.
        assert_eq!(d("YQ==  ").as_deref(), Some(&b"a"[..]));
    }
}
