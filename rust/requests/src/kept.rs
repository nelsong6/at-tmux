//! The events the sessions role keeps, numbered, so a subscriber that comes later (a view
//! started after the world, one resubscribing after a respawn, a role that asks from the
//! environment it started with) is sent what it missed before the live ones (the house's rule
//! that a reconnect replays from its cursor). Two kinds are kept: the errors it logged
//! (ErrorLogged, Subscribe.errors_after) and the changes to the world's environments
//! (EnvironmentChanged, Subscribe.environment_after). Each is numbered from 1 in its own count
//! and kept packed. The bound is 256 of each: an error line or a variable is a few hundred
//! bytes (a PATH a few thousand), so at most about a megabyte, carried across the move; a
//! burst longer than that is the same line over and over, and its latest 256 say what is
//! wrong. From server-tool.c's kept_events.

use ordos_sessions::restore::handover::{Reader, Writer};
use std::collections::VecDeque;

/// How many of each kind are kept (SERVER_TOOL_KEPT).
pub const KEPT: usize = 256;

pub struct Kept {
    /// The server option an older build carried them in (the v5 bridge).
    pub option: &'static str,
    pub kind: at_language::EventKind,
    /// Each event's number and its packed bytes, oldest first.
    pub ring: VecDeque<(u64, Vec<u8>)>,
    /// The number the next one takes.
    pub next: u64,
}

impl Kept {
    pub fn new(option: &'static str, kind: at_language::EventKind) -> Kept {
        Kept {
            option,
            kind,
            ring: VecDeque::new(),
            next: 1,
        }
    }

    /// The errors (`@ordos-errors`).
    pub fn errors() -> Kept {
        Kept::new("@ordos-errors", at_language::EventKind::EventErrorLogged)
    }
    /// The environment changes (`@ordos-environment`).
    pub fn environment() -> Kept {
        Kept::new(
            "@ordos-environment",
            at_language::EventKind::EventEnvironmentChanged,
        )
    }

    /// Keep an event, packed; the oldest goes once KEPT are (server_tool_keep).
    pub fn keep(&mut self, number: u64, bytes: Vec<u8>) {
        if self.ring.len() == KEPT {
            self.ring.pop_front();
        }
        self.ring.push_back((number, bytes));
        if number >= self.next {
            self.next = number + 1;
        }
    }

    /// Takes the next number.
    pub fn take_number(&mut self) -> u64 {
        let n = self.next;
        self.next += 1;
        n
    }

    /// The kept events numbered after `after` (all of them with None), oldest first
    /// (server_tool_replay_kept's choice).
    pub fn after(&self, after: Option<u64>) -> impl Iterator<Item = &(u64, Vec<u8>)> {
        self.ring
            .iter()
            .filter(move |(n, _)| after.is_none_or(|a| *n > a))
    }

    /// An event of this kind as it is sent, from its kept bytes (None if they don't decode).
    pub fn event(&self, bytes: &[u8]) -> Option<at_language::Event> {
        use at_language::event::Event as E;
        use prost::Message;
        let event = match self.kind {
            at_language::EventKind::EventErrorLogged => {
                E::ErrorLogged(at_language::ErrorLogged::decode(bytes).ok()?)
            }
            _ => E::EnvironmentChanged(at_language::EnvironmentChanged::decode(bytes).ok()?),
        };
        Some(at_language::Event { event: Some(event) })
    }

    /// The kept events an older build handed over in its server option (server_tool_import_kept,
    /// the v5 bridge): `next;number:hex;number:hex...`. An entry with no colon, or whose hex
    /// doesn't read, is skipped.
    pub fn import(&mut self, text: &str) {
        let mut items = text.split(';');
        let number = strtoull(items.next().unwrap_or(""));
        for item in items {
            let Some((n, hex)) = item.split_once(':') else {
                continue;
            };
            let Some(bytes) = unhex(hex) else { continue };
            self.keep(strtoull(n), bytes);
        }
        if number > self.next {
            self.next = number;
        }
    }

    /// This kind's part of the move: its next number, then each one's number and bytes
    /// (requests_part_save_kept).
    pub fn save(&self, w: &mut Writer) {
        w.u64(self.next);
        w.u32(self.ring.len() as u32);
        for (n, bytes) in &self.ring {
            w.u64(*n);
            w.data(bytes);
        }
    }

    /// requests_part_restore_kept.
    pub fn restore(&mut self, r: &mut Reader<'_>) -> Result<(), String> {
        let next = r.u64()?;
        let n = r.u32()?;
        if n as usize > r.left() {
            return Err(r.fail());
        }
        for _ in 0..n {
            let number = r.u64()?;
            let bytes = r.data()?;
            self.keep(number, bytes);
        }
        if next > self.next {
            self.next = next;
        }
        Ok(())
    }
}

/// strtoull(text, NULL, 10): the leading decimal digits after any white space, 0 for none,
/// the largest number for too many.
pub fn strtoull(text: &str) -> u64 {
    let t = text.trim_start();
    let t = t.strip_prefix('+').unwrap_or(t);
    let digits: &str = &t[..t.bytes().take_while(u8::is_ascii_digit).count()];
    if digits.is_empty() {
        return 0;
    }
    digits.parse().unwrap_or(u64::MAX)
}

/// Each pair of hex digits a byte (sscanf's %2x); an odd last digit is left out, as the C's
/// strlen / 2 leaves it.
fn unhex(hex: &str) -> Option<Vec<u8>> {
    let b = hex.as_bytes();
    (0..b.len() / 2)
        .map(|i| {
            std::str::from_utf8(&b[2 * i..2 * i + 2])
                .ok()
                .and_then(|p| u8::from_str_radix(p, 16).ok())
        })
        .collect()
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn keeps_the_latest_256_and_numbers_on() {
        let mut k = Kept::errors();
        for _ in 0..300 {
            let n = k.take_number();
            k.keep(n, vec![n as u8]);
        }
        assert_eq!(k.ring.len(), KEPT);
        assert_eq!(k.ring.front().unwrap().0, 45);
        assert_eq!(k.ring.back().unwrap().0, 300);
        assert_eq!(k.next, 301);
    }

    #[test]
    fn a_kept_number_past_next_moves_it() {
        let mut k = Kept::environment();
        k.keep(9, vec![]);
        assert_eq!(k.next, 10);
        k.keep(3, vec![]);
        assert_eq!(k.next, 10);
    }

    #[test]
    fn replays_after_a_number_or_all() {
        let mut k = Kept::errors();
        for n in 1..=5 {
            k.keep(n, vec![]);
        }
        let all: Vec<u64> = k.after(None).map(|e| e.0).collect();
        assert_eq!(all, [1, 2, 3, 4, 5]);
        let later: Vec<u64> = k.after(Some(3)).map(|e| e.0).collect();
        assert_eq!(later, [4, 5]);
        assert_eq!(k.after(Some(5)).count(), 0);
    }

    #[test]
    fn imports_the_v5_option() {
        let mut k = Kept::errors();
        k.import("12;3:0a0b;4:;bad;5:zz;6:ff");
        let got: Vec<(u64, Vec<u8>)> = k.ring.iter().cloned().collect();
        assert_eq!(got, [(3, vec![10, 11]), (4, vec![]), (6, vec![255])]);
        assert_eq!(k.next, 12);
        // A next below what it kept stays past the last.
        let mut k = Kept::errors();
        k.import("2;7:00");
        assert_eq!(k.next, 8);
    }

    #[test]
    fn moves_byte_for_byte() {
        let mut k = Kept::environment();
        k.keep(1, b"ab".to_vec());
        k.keep(2, vec![]);
        let mut w = Writer::new();
        k.save(&mut w);
        assert_eq!(
            w.bytes,
            [
                3, 0, 0, 0, 0, 0, 0, 0, 2, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 2, 0, 0, 0, b'a',
                b'b', 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0
            ]
        );
        let mut back = Kept::environment();
        back.restore(&mut Reader::new(&w.bytes)).unwrap();
        assert_eq!(back.ring, k.ring);
        assert_eq!(back.next, 3);
        // A count past what is left fails.
        let mut w = Writer::new();
        w.u64(1);
        w.u32(99);
        assert!(Kept::errors().restore(&mut Reader::new(&w.bytes)).is_err());
    }

    #[test]
    fn decodes_what_it_kept() {
        use prost::Message;
        let k = Kept::errors();
        let e = at_language::ErrorLogged {
            message: "m".into(),
            number: 4,
            ..Default::default()
        };
        let ev = k.event(&e.encode_to_vec()).unwrap();
        assert_eq!(
            ev.event,
            Some(at_language::event::Event::ErrorLogged(e))
        );
        assert!(k.event(&[0xff]).is_none());
    }

    #[test]
    fn reads_numbers_as_strtoull() {
        assert_eq!(strtoull("42x"), 42);
        assert_eq!(strtoull(" 7"), 7);
        assert_eq!(strtoull("x"), 0);
        assert_eq!(strtoull(""), 0);
        assert_eq!(strtoull("99999999999999999999999"), u64::MAX);
    }
}
