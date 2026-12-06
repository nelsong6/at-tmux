//! The sessions role tells whoever started it that it is listening (listening.c; kb
//! ordos-no-polling-between-our-pieces): a starter never retries its connection on a timer,
//! it is told.
//!
//! ORDOS_LISTENING names the write end of a pipe the starter made and the sessions role
//! inherited: on Windows the handle's value, elsewhere the descriptor's number, in decimal.
//! Once the role accepts connections it writes "listening\n" there and closes it. A starter
//! reads the other end: the line means connect now; the end of the pipe with no line means the
//! role ended before it listened.
//!
//! The role takes the name out of its environment before anything copies it (the world's
//! global environment, a pane, a role it starts), and keeps the pipe from being inherited, so
//! nothing it starts holds the pipe open.

use ordos_sessions::events::Event;
use ordos_sessions::Core;
use std::io::Write;

pub const NAME: &str = "ORDOS_LISTENING";
pub const LINE: &[u8] = b"listening\n";

/// The starter's pipe, until told.
#[derive(Default)]
pub struct Listening {
    pipe: Option<std::fs::File>,
}

/// The number ORDOS_LISTENING gives, as strtoull reads it whole: decimal digits only, not 0.
pub fn number(value: &str) -> Option<u64> {
    if value.is_empty() || !value.bytes().all(|b| b.is_ascii_digit()) {
        return None;
    }
    value.parse().ok().filter(|&n| n != 0)
}

/// Takes the starter's pipe, if there is one, out of the environment (listening_take).
pub fn take() -> Option<std::fs::File> {
    let pipe = std::env::var(NAME)
        .ok()
        .and_then(|v| number(&v))
        .and_then(ordos_platform::process::inherited_writer);
    std::env::remove_var(NAME);
    pipe
}

/// The sessions role listens: tells the starter, once (listening_tell).
pub fn tell(l: &mut Listening) {
    let Some(mut pipe) = l.pipe.take() else { return };
    if let Err(e) = pipe.write_all(LINE) {
        crate::seams::log_debug(&format!("can't tell the starter it listens: {e}"));
    }
}

/// Takes the pipe as roles registers, before the server reads its environment, and tells
/// the starter once the server listens.
pub fn register(core: &mut Core) {
    crate::state_mut(core).listening.pipe = take();
    core.registry.listen(Box::new(|core, event| {
        if matches!(event, Event::Listening) {
            tell(&mut crate::state_mut(core).listening);
        }
    }));
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn the_number_is_whole_decimal_and_not_zero() {
        assert_eq!(number("1234"), Some(1234));
        assert_eq!(number("0"), None);
        assert_eq!(number(""), None);
        assert_eq!(number("12x"), None);
        assert_eq!(number("-1"), None);
        assert_eq!(number("99999999999999999999999"), None);
    }

    #[test]
    fn telling_writes_the_line_once_and_closes() {
        let dir = std::env::temp_dir().join(format!("roles-listening-{}", std::process::id()));
        let path = dir.with_extension("txt");
        let mut l = Listening { pipe: Some(std::fs::File::create(&path).unwrap()) };
        tell(&mut l);
        tell(&mut l);
        assert_eq!(std::fs::read(&path).unwrap(), LINE);
        assert!(l.pipe.is_none());
        let _ = std::fs::remove_file(path);
    }
}
