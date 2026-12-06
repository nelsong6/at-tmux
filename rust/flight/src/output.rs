//! record-output (tty-record.c): every byte the server sends a client's terminal, written to
//! `<socket name>.out` in the world's output folder (or ORDOS_OUTPUT_DIR) as it leaves, so a
//! screen that went wrong can be replayed. Each frame is a header line, then for a W or M frame
//! its bytes and a newline:
//!
//! ```text
//! W <unix ms> <client> <width>x<height> <length>   sent to the terminal
//! M <unix ms> <client> <width>x<height> <length>   sent to a window
//! D <unix ms> <client> <width>x<height> <length>   thrown away unsent
//! ```
//!
//! A window is sent messages in the world's language, not bytes for a terminal: an M frame's
//! bytes are one FromSessions (at-protocol's wire.proto) as it went, and a window's D frame
//! counts the drawing operations thrown away.
//!
//! A file that would pass record-output-limit becomes `<name>.out.1`, replacing the one before,
//! so at most two files exist. Turning the option off, or a new server of the same name
//! starting, deletes both; the move carries the option, and the new process appends.
//!
//! Stated difference: a failure's error text is Rust's description of the OS error (without
//! its "(os error N)"), not the C runtime's strerror.

use std::fs::{self, File, OpenOptions};
use std::io::{Seek, SeekFrom, Write};

/// The client a frame is for, as the core knows it then.
pub struct To<'a> {
    /// Its name; a client with none yet (not identified) records nothing.
    pub name: &'a str,
    pub sx: u32,
    pub sy: u32,
}

/// Where the recording goes: the server's socket path names it, in the world's folder.
pub struct Place<'a> {
    pub socket: &'a str,
    /// The world's folder `sub` (ordos_dir), made if missing.
    pub ordos_dir: &'a dyn Fn(&str) -> Option<String>,
}

/// A failure, said once: for the -v log and the world's log.
#[derive(Debug, PartialEq, Eq)]
pub struct Failed {
    pub action: &'static str,
    pub path: String,
    pub error: String,
}

impl Failed {
    /// The -v log's line.
    pub fn text(&self) -> String {
        format!(
            "record-output: can't {} {}: {}",
            self.action, self.path, self.error
        )
    }
}

/// The recording (tty-record.c's statics), with the two options as last applied.
#[derive(Default)]
pub struct Recording {
    file: Option<File>,
    path: Option<String>,
    size: u64,
    failed: bool,
    /// record-output and record-output-limit (kilobytes).
    pub enabled: bool,
    pub limit_kb: i64,
}

fn os_error(e: &std::io::Error) -> String {
    let text = e.to_string();
    match text.rfind(" (os error ") {
        Some(i) => text[..i].to_string(),
        None => text,
    }
}

impl Recording {
    fn previous(path: &str) -> String {
        format!("{path}.1")
    }

    /// The recording's path, making its folder (tty_record_find_path): ORDOS_OUTPUT_DIR or the
    /// world's `output` folder, and the socket's name after its last `/` and `\`.
    fn find_path(&mut self, at: &Place) -> Option<String> {
        if let Some(p) = &self.path {
            return Some(p.clone());
        }
        let dir = match std::env::var("ORDOS_OUTPUT_DIR") {
            Ok(d) if !d.is_empty() => d,
            _ => (at.ordos_dir)("output")?,
        };
        crate::record::mkdir(&dir);
        let name = at.socket.rsplit('/').next().unwrap_or(at.socket);
        let name = name.rsplit('\\').next().unwrap_or(name);
        let path = format!("{dir}/{name}.out");
        self.path = Some(path.clone());
        Some(path)
    }

    fn close(&mut self) {
        self.file = None;
    }

    /// Stops recording after a failure, saying why once (tty_record_fail).
    fn fail(&mut self, action: &'static str, error: String) -> Failed {
        self.close();
        self.failed = true;
        Failed {
            action,
            path: self
                .path
                .clone()
                .unwrap_or_else(|| "a recording".to_string()),
            error,
        }
    }

    fn open(&mut self, at: &Place) -> Result<(), Option<Failed>> {
        if self.file.is_some() {
            return Ok(());
        }
        if self.failed {
            return Err(None);
        }
        let Some(path) = self.find_path(at) else {
            return Err(Some(self.fail(
                "find a folder for",
                "No such file or directory".to_string(),
            )));
        };
        let mut file = match OpenOptions::new().create(true).append(true).open(&path) {
            Ok(f) => f,
            Err(e) => return Err(Some(self.fail("open", os_error(&e)))),
        };
        self.size = file.seek(SeekFrom::End(0)).unwrap_or(0);
        self.file = Some(file);
        Ok(())
    }

    /// Starts a new file when this frame would take the current one past the limit
    /// (tty_record_roll).
    fn roll(&mut self, length: u64, at: &Place) -> Result<(), Option<Failed>> {
        let limit = (self.limit_kb.max(0) as u64) * 1024;
        if self.size == 0 || self.size + length <= limit {
            return Ok(());
        }
        self.close();
        let path = self.path.clone().unwrap_or_default();
        let previous = Self::previous(&path);
        let _ = fs::remove_file(&previous);
        if let Err(e) = fs::rename(&path, &previous) {
            return Err(Some(self.fail("roll over", os_error(&e))));
        }
        self.open(at)
    }

    /// One frame (tty_record). Returns a failure to say, once.
    fn frame(
        &mut self,
        kind: char,
        to: &To,
        data: Option<&[u8]>,
        length: usize,
        now_ms: i64,
        at: &Place,
    ) -> Option<Failed> {
        if !self.enabled || to.name.is_empty() {
            return None;
        }
        if let Err(failed) = self.open(at) {
            return failed;
        }
        let header = format!("{kind} {now_ms} {} {}x{} {length}\n", to.name, to.sx, to.sy);
        if header.len() >= 256 {
            return None;
        }
        let total = header.len() as u64 + data.map_or(0, |d| d.len() as u64 + 1);
        if let Err(failed) = self.roll(total, at) {
            return failed;
        }
        let file = self.file.as_mut()?;
        let mut frame = Vec::with_capacity(total as usize);
        frame.extend_from_slice(header.as_bytes());
        if let Some(d) = data {
            frame.extend_from_slice(d);
            frame.push(b'\n');
        }
        if let Err(e) = file.write_all(&frame).and_then(|_| file.flush()) {
            return Some(self.fail("write", os_error(&e)));
        }
        self.size += total;
        None
    }

    /// Whether what is about to be sent should be copied first (tty_record_wanted).
    pub fn wanted(&self) -> bool {
        self.enabled && !self.failed
    }

    /// Bytes sent to a client's terminal (tty_record_sent).
    pub fn sent(&mut self, to: &To, data: &[u8], now_ms: i64, at: &Place) -> Option<Failed> {
        if data.is_empty() {
            return None;
        }
        self.frame('W', to, Some(data), data.len(), now_ms, at)
    }

    /// A message sent to a window, as the language encoded it (tty_record_window).
    pub fn sent_window(&mut self, to: &To, data: &[u8], now_ms: i64, at: &Place) -> Option<Failed> {
        if data.is_empty() {
            return None;
        }
        self.frame('M', to, Some(data), data.len(), now_ms, at)
    }

    /// Bytes (or a window's drawing operations) thrown away because a client couldn't keep
    /// up (tty_record_discarded).
    pub fn discarded(&mut self, to: &To, length: usize, now_ms: i64, at: &Place) -> Option<Failed> {
        if length == 0 {
            return None;
        }
        self.frame('D', to, None, length, now_ms, at)
    }

    /// Deletes the recording: the option was turned off, or a new server starts
    /// (tty_record_remove).
    pub fn remove(&mut self, at: &Place) {
        self.close();
        self.failed = false;
        let Some(path) = self.find_path(at) else {
            return;
        };
        let _ = fs::remove_file(&path);
        let _ = fs::remove_file(Self::previous(&path));
    }

    /// Applies a change to record-output (tty_record_changed).
    pub fn changed(&mut self, at: &Place) {
        if !self.enabled {
            self.remove(at);
        } else {
            self.failed = false;
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn temp(name: &str) -> String {
        let d = std::env::temp_dir().join(format!(
            "ordos-output-{name}-{}-{:?}",
            std::process::id(),
            std::thread::current().id()
        ));
        let _ = fs::remove_dir_all(&d);
        fs::create_dir_all(&d).unwrap();
        d.to_string_lossy().replace('\\', "/")
    }

    const TO: To = To {
        name: "client-12",
        sx: 80,
        sy: 24,
    };

    fn recording(on: bool, limit_kb: i64) -> Recording {
        Recording {
            enabled: on,
            limit_kb,
            ..Recording::default()
        }
    }

    fn folder(dir: &str) -> impl Fn(&str) -> Option<String> {
        let dir = dir.to_string();
        move |_: &str| Some(dir.clone())
    }

    #[test]
    fn frames_are_written_as_the_c_writes_them() {
        let dir = temp("frames");
        let f = folder(&dir);
        let at = Place {
            socket: "/tmp/ordos-1000/default",
            ordos_dir: &f,
        };
        let mut r = recording(true, 32768);
        assert!(r.wanted());
        assert_eq!(r.sent(&TO, b"\x1b[Hhi", 1_000, &at), None);
        assert_eq!(r.sent_window(&TO, b"\x08\x01", 1_001, &at), None);
        assert_eq!(r.discarded(&TO, 300, 1_002, &at), None);
        // Nothing for an empty frame or a client with no name.
        r.sent(&TO, b"", 1_003, &at);
        r.sent(
            &To {
                name: "",
                sx: 1,
                sy: 1,
            },
            b"x",
            1_004,
            &at,
        );
        let got = fs::read(format!("{dir}/default.out")).unwrap();
        assert_eq!(
            got,
            b"W 1000 client-12 80x24 5\n\x1b[Hhi\nM 1001 client-12 80x24 2\n\x08\x01\nD 1002 client-12 80x24 300\n"
        );
    }

    #[test]
    fn a_frame_past_the_limit_rolls_to_the_previous_file() {
        let dir = temp("roll");
        let f = folder(&dir);
        let at = Place {
            socket: r"C:\Users\n\ordos\sock",
            ordos_dir: &f,
        };
        let mut r = recording(true, 1);
        let big = vec![b'x'; 700];
        r.sent(&TO, &big, 1, &at);
        r.sent(&TO, &big, 2, &at);
        r.sent(&TO, &big, 3, &at);
        let now = fs::read(format!("{dir}/sock.out")).unwrap();
        let before = fs::read(format!("{dir}/sock.out.1")).unwrap();
        assert!(now.starts_with(b"W 3 "));
        assert!(before.starts_with(b"W 2 "), "the one before is replaced");
        // A new process appends to what is there (the move).
        let mut r2 = recording(true, 1024);
        r2.sent(&TO, b"y", 4, &at);
        let now = fs::read(format!("{dir}/sock.out")).unwrap();
        assert!(now.starts_with(b"W 3 ") && now.ends_with(b"W 4 client-12 80x24 1\ny\n"));

        r2.enabled = false;
        r2.changed(&at);
        assert!(!crate::record::exists(&format!("{dir}/sock.out")));
        assert!(!crate::record::exists(&format!("{dir}/sock.out.1")));
    }

    #[test]
    fn off_records_nothing() {
        let dir = temp("off");
        let f = folder(&dir);
        let mut r = recording(false, 32768);
        assert!(!r.wanted());
        r.sent(
            &TO,
            b"x",
            1,
            &Place {
                socket: "s",
                ordos_dir: &f,
            },
        );
        assert!(!crate::record::exists(&format!("{dir}/s.out")));
    }

    #[test]
    fn a_failure_is_said_once_and_stops_until_the_option_is_set_again() {
        let mut r = recording(true, 32768);
        let none = |_: &str| None;
        let nowhere = Place {
            socket: "s",
            ordos_dir: &none,
        };
        let failed = r.sent(&TO, b"x", 1, &nowhere).unwrap();
        assert_eq!(failed.action, "find a folder for");
        assert_eq!(
            failed.text(),
            "record-output: can't find a folder for a recording: No such file or directory"
        );
        assert!(!r.wanted());
        assert_eq!(r.sent(&TO, b"x", 2, &nowhere), None, "said once");
        r.changed(&nowhere);
        assert!(r.wanted(), "setting it on again tries again");
    }
}
