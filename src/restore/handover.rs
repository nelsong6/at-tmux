//! The hand-over's encoding and the part interface (handover.h, handover.c, server-upgrade.c's
//! upw_* and upr_*; interfaces.md 4.2).
//!
//! The encoding, byte for byte as the C builds write it (a stream crosses builds both ways,
//! and the cutover reads a version 5 stream tmux's release wrote): a number is little-endian
//! u32 or u64; data is its length as a u32, then its bytes; a string is data, or u32::MAX for
//! none; an object is data holding its own fields. Every field is read from a reader of its
//! object, so a newer reader sees zeroes for fields an older writer did not have.
//!
//! A reader keeps tmux's two cases apart: reading past the end of an object that has ended
//! (nothing left) gives zeroes and no error, as a field an older writer didn't have; a read
//! that finds part of what it wants (a short stream) is an error, and every read after it is
//! too (`Err`), which tmux's sticky `error` flag was.

use std::collections::BTreeMap;

/// What a short or malformed read says.
pub const SHORT: &str = "the hand-over is short or malformed";

/// A part's restore called for its share of a stream from before parts (the cutover's bridge
/// from tmux's upgrade-server, stream version 5): the version it is given is this plus that
/// stream's (HANDOVER_OLD_STREAM).
pub const OLD_STREAM: u32 = 0x8000_0000;

/// HANDOVER_IS_OLD.
pub fn is_old(version: u32) -> bool {
    version & OLD_STREAM != 0
}

/// A writer: the bytes written so far (handover_writer, an evbuffer in the C).
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct Writer {
    pub bytes: Vec<u8>,
}

/// A reader over a stream or an object's bytes (handover_reader, struct upgrade_reader). `at`
/// past the end of `bytes` means a read failed (tmux's `error`).
#[derive(Clone, Copy, Debug)]
pub struct Reader<'a> {
    pub bytes: &'a [u8],
    pub at: usize,
}

impl Writer {
    /// handover_writer_new, handover_object_new.
    pub fn new() -> Self {
        Writer { bytes: Vec::new() }
    }
    /// upw_u32.
    pub fn u32(&mut self, v: u32) {
        self.bytes.extend_from_slice(&v.to_le_bytes());
    }
    /// upw_u64.
    pub fn u64(&mut self, v: u64) {
        self.bytes.extend_from_slice(&v.to_le_bytes());
    }
    /// upw_str: none is u32::MAX.
    pub fn str(&mut self, v: Option<&str>) {
        match v {
            None => self.u32(u32::MAX),
            Some(s) => self.data(s.as_bytes()),
        }
    }
    /// upw_data.
    pub fn data(&mut self, v: &[u8]) {
        self.u32(v.len() as u32);
        self.bytes.extend_from_slice(v);
    }
    /// upw_obj, handover_put_object: an object written as its length, then its bytes.
    pub fn obj(&mut self, o: &Writer) {
        self.data(&o.bytes);
    }
    /// upw_time: a time as seconds and microseconds since the epoch, none as zero (tmux's
    /// timeval of zero, which it reads back as unset).
    pub fn time(&mut self, t: Option<std::time::SystemTime>) {
        let d = t
            .and_then(|t| t.duration_since(std::time::UNIX_EPOCH).ok())
            .unwrap_or_default();
        self.u64(d.as_secs());
        self.u64(d.subsec_micros() as u64);
    }
}

impl<'a> Reader<'a> {
    /// handover_reader_new.
    pub fn new(bytes: &'a [u8]) -> Self {
        Reader { bytes, at: 0 }
    }
    /// handover_failed: a read so far was short or malformed.
    pub fn failed(&self) -> bool {
        self.at > self.bytes.len()
    }
    /// handover_left: how many bytes are left to read.
    pub fn left(&self) -> usize {
        self.bytes.len().saturating_sub(self.at)
    }
    /// What is left, unread (an old build's bytes after a record, the bridge keeps).
    pub fn rest(&self) -> &'a [u8] {
        if self.failed() {
            return &[];
        }
        &self.bytes[self.at..]
    }
    /// Marks the reader failed (tmux's `r->error = 1`), for a value that read but is wrong.
    pub fn fail(&mut self) -> String {
        self.at = usize::MAX;
        SHORT.to_string()
    }
    /// Reads past what is left (skips it), as the bridge does once it has kept it.
    pub fn skip_rest(&mut self) {
        if !self.failed() {
            self.at = self.bytes.len();
        }
    }

    /// upr_take: None when the object has ended (zeroes, no error); an error when only part
    /// of it is there.
    fn take(&mut self, size: usize) -> Result<Option<&'a [u8]>, String> {
        if self.failed() {
            return Err(SHORT.to_string());
        }
        let left = self.left();
        if size > left {
            if left == 0 {
                return Ok(None);
            }
            return Err(self.fail());
        }
        let p = &self.bytes[self.at..self.at + size];
        self.at += size;
        Ok(Some(p))
    }

    /// upr_u32.
    pub fn u32(&mut self) -> Result<u32, String> {
        Ok(self
            .take(4)?
            .map_or(0, |b| u32::from_le_bytes(b.try_into().unwrap())))
    }
    /// upr_u64.
    pub fn u64(&mut self) -> Result<u64, String> {
        Ok(self
            .take(8)?
            .map_or(0, |b| u64::from_le_bytes(b.try_into().unwrap())))
    }
    /// upr_str: None for none, and for a string an older writer didn't write.
    pub fn str(&mut self) -> Result<Option<String>, String> {
        if self.failed() {
            return Err(SHORT.to_string());
        }
        if self.left() == 0 {
            return Ok(None);
        }
        let n = self.u32()?;
        if n == u32::MAX {
            return Ok(None);
        }
        match self.take(n as usize)? {
            Some(p) => Ok(Some(String::from_utf8_lossy(p).into_owned())),
            None if n != 0 => Ok(None),
            None => Ok(Some(String::new())),
        }
    }
    /// upr_data: empty for none.
    pub fn data(&mut self) -> Result<Vec<u8>, String> {
        Ok(self.data_ref()?.to_vec())
    }
    /// upr_data without copying.
    pub fn data_ref(&mut self) -> Result<&'a [u8], String> {
        let mut n = self.u32()?;
        if n == u32::MAX {
            n = 0;
        }
        Ok(self.take(n as usize)?.unwrap_or(&[]))
    }
    /// upr_obj, handover_get_object: the next object's reader. An object an older writer
    /// didn't write reads as empty, every field zero.
    pub fn obj(&mut self) -> Result<Reader<'a>, String> {
        let n = self.u32()?;
        Ok(Reader::new(self.take(n as usize)?.unwrap_or(&[])))
    }
    /// upr_time: None for tmux's zero timeval.
    pub fn time(&mut self) -> Result<Option<std::time::SystemTime>, String> {
        let sec = self.u64()?;
        let usec = self.u64()?;
        if sec == 0 && usec == 0 {
            return Ok(None);
        }
        let d = std::time::Duration::from_secs(sec) + std::time::Duration::from_micros(usec);
        Ok(std::time::UNIX_EPOCH.checked_add(d))
    }
}

/// The new build's process, which the platform copies handles into (struct handover_child).
/// On Linux and macOS the new build is started from this one after the parts are saved and
/// inherits every descriptor at the same number: a part lists each it hands over with
/// [`State::keep_fd`].
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct Child {
    /// Its process id; None on Unix until the parts are saved (tmux's -1).
    pub pid: Option<u32>,
    /// Its process handle on Windows, as the platform gives it.
    pub process: Option<u64>,
}

/// handover.c's process state: what one build hands the next beside the parts' bytes.
#[derive(Default)]
pub struct State {
    /// The new build being handed to, while a move saves.
    pub child: Child,
    /// handover_keep_fd: the descriptors the new build inherits at the same number (Unix).
    pub kept_fds: Vec<i32>,
    /// handover_old_client_keep: in the bridge, the bytes a version 5 stream held after a
    /// client's own record (a tool's subscriptions, a window's drawing state), by client
    /// number, until sessions starts.
    pub old_clients: BTreeMap<u32, Vec<u8>>,
    /// handover_platform_state_*: the records the platform keeps across a move (the names
    /// port, the jobs not yet told, the ended processes), by name.
    pub platform: BTreeMap<String, String>,
    /// In the bridge, the pipes a v5 stream carried in sessions' part, which the platform's
    /// part takes over at adopt.
    pub bridge_pipes: Option<ordos_platform::ipc::ListenerHandoff>,
}

impl State {
    /// handover_keep_fd.
    pub fn keep_fd(&mut self, fd: i32) {
        self.kept_fds.push(fd);
    }
    /// handover_kept_reset.
    pub fn kept_reset(&mut self) {
        self.kept_fds.clear();
    }
    /// handover_old_client_keep.
    pub fn old_client_keep(&mut self, client: u32, data: &[u8]) {
        self.old_clients.insert(client, data.to_vec());
    }
    /// handover_old_client: the bytes kept for a client, None if there were none.
    pub fn old_client(&self, client: u32) -> Option<&[u8]> {
        self.old_clients.get(&client).map(Vec::as_slice)
    }
    /// handover_old_clear.
    pub fn old_clear(&mut self) {
        self.old_clients.clear();
    }
    /// handover_platform_state_get.
    pub fn platform_get(&self, name: &str) -> Option<&str> {
        self.platform.get(name).map(String::as_str)
    }
    /// handover_platform_state_set.
    pub fn platform_set(&mut self, name: &str, value: &str) {
        self.platform.insert(name.to_string(), value.to_string());
    }
    /// handover_platform_state_remove.
    pub fn platform_remove(&mut self, name: &str) {
        self.platform.remove(name);
    }
}

/// One piece's part (struct handover_part). The old build's calls come first (busy, prepare,
/// quiesce, save, then resume or failed if the move doesn't happen); the new build's after
/// (restore, adopt, start once the old build has gone, moved once everything is up). The new
/// build's process is `core.restore.handover.child` while save runs.
pub trait HandoverPart {
    /// "sessions", "roles".
    fn name(&self) -> &'static str;
    /// The version this build writes.
    fn version(&self) -> u32;
    /// The oldest it reads.
    fn oldest(&self) -> u32;
    /// Restoring from nothing is allowed.
    fn may_start_empty(&self) -> bool {
        false
    }
    /// What would be lost if the move happened now, or None.
    fn busy(&self, core: &crate::Core) -> Option<String> {
        None
    }
    /// Before the new build starts.
    fn prepare(&mut self, core: &mut crate::Core) -> Result<(), String> {
        Ok(())
    }
    /// Stop taking input.
    fn quiesce(&mut self, core: &mut crate::Core) -> Result<(), String> {
        Ok(())
    }
    fn save(&mut self, core: &mut crate::Core, w: &mut Writer) -> Result<(), String>;
    /// The move failed: tell whoever waits.
    fn failed(&mut self, core: &mut crate::Core, cause: &str) {}
    fn restore(
        &mut self,
        core: &mut crate::Core,
        r: &mut Reader<'_>,
        version: u32,
    ) -> Result<(), String>;
    /// Hold what must outlive the old build.
    fn adopt(&mut self, core: &mut crate::Core) -> Result<(), String> {
        Ok(())
    }
    /// The old build has gone.
    fn start(&mut self, core: &mut crate::Core) {}
    /// Everything is up.
    fn moved(&mut self, core: &mut crate::Core) {}
    /// The move failed: carry on.
    fn resume(&mut self, core: &mut crate::Core) {}
}

/// The platform reads and writes its records through the hand-over's state.
impl ordos_platform::State for State {
    fn get(&self, name: &str) -> Option<String> {
        self.platform.get(name).cloned()
    }
    fn set(&mut self, name: &str, value: String) {
        self.platform.insert(name.to_string(), value);
    }
    fn remove(&mut self, name: &str) {
        self.platform.remove(name);
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    /// What the C writes for a u32, a u64, a string, none, data and an object (upw_*).
    #[test]
    fn writes_as_the_c() {
        let mut w = Writer::new();
        w.u32(0x0102_0304);
        w.u64(5);
        w.str(Some("ab"));
        w.str(None);
        w.data(&[]);
        let mut o = Writer::new();
        o.u32(7);
        w.obj(&o);
        assert_eq!(
            w.bytes,
            [
                4, 3, 2, 1, 5, 0, 0, 0, 0, 0, 0, 0, 2, 0, 0, 0, b'a', b'b', 0xff, 0xff, 0xff, 0xff,
                0, 0, 0, 0, 4, 0, 0, 0, 7, 0, 0, 0
            ]
        );
    }

    #[test]
    fn reads_back() {
        let mut w = Writer::new();
        w.u32(9);
        w.u64(u64::MAX - 1);
        w.str(Some("héllo"));
        w.str(None);
        w.str(Some(""));
        w.data(b"xyz");
        let mut o = Writer::new();
        o.str(Some("in"));
        w.obj(&o);
        let mut r = Reader::new(&w.bytes);
        assert_eq!(r.u32().unwrap(), 9);
        assert_eq!(r.u64().unwrap(), u64::MAX - 1);
        assert_eq!(r.str().unwrap().as_deref(), Some("héllo"));
        assert_eq!(r.str().unwrap(), None);
        assert_eq!(r.str().unwrap().as_deref(), Some(""));
        assert_eq!(r.data().unwrap(), b"xyz");
        let mut ob = r.obj().unwrap();
        assert_eq!(ob.str().unwrap().as_deref(), Some("in"));
        assert_eq!(r.left(), 0);
        assert!(!r.failed());
    }

    /// A field an older writer didn't have reads as zero, with no error.
    #[test]
    fn ended_object_reads_zeroes() {
        let mut o = Writer::new();
        o.u32(1);
        let mut r = Reader::new(&o.bytes);
        assert_eq!(r.u32().unwrap(), 1);
        assert_eq!(r.u32().unwrap(), 0);
        assert_eq!(r.u64().unwrap(), 0);
        assert_eq!(r.str().unwrap(), None);
        assert!(r.data().unwrap().is_empty());
        assert_eq!(r.obj().unwrap().left(), 0);
        assert_eq!(r.time().unwrap(), None);
        assert!(!r.failed());
    }

    /// Part of a field is an error, and every read after it is too.
    #[test]
    fn short_read_fails_and_sticks() {
        let mut r = Reader::new(&[1, 2]);
        assert!(r.u32().is_err());
        assert!(r.failed());
        assert_eq!(r.left(), 0);
        assert!(r.u32().is_err());
        assert!(r.str().is_err());
        // A string whose length runs past the end.
        let mut w = Writer::new();
        w.u32(10);
        w.bytes.extend_from_slice(b"abc");
        let mut r = Reader::new(&w.bytes);
        assert!(r.str().is_err());
    }

    #[test]
    fn time_round_trips() {
        let t = std::time::UNIX_EPOCH + std::time::Duration::new(1_700_000_000, 123_456_000);
        let mut w = Writer::new();
        w.time(Some(t));
        w.time(None);
        let mut r = Reader::new(&w.bytes);
        assert_eq!(r.time().unwrap(), Some(t));
        assert_eq!(r.time().unwrap(), None);
    }

    #[test]
    fn rest_and_skip() {
        let mut r = Reader::new(&[1, 0, 0, 0, 9, 9]);
        r.u32().unwrap();
        assert_eq!(r.rest(), &[9, 9]);
        r.skip_rest();
        assert_eq!(r.left(), 0);
        assert!(!r.failed());
    }

    #[test]
    fn state_records() {
        let mut s = State::default();
        s.old_client_keep(3, b"abc");
        assert_eq!(s.old_client(3), Some(&b"abc"[..]));
        assert_eq!(s.old_client(4), None);
        s.old_clear();
        assert_eq!(s.old_client(3), None);
        s.platform_set("a", "1");
        s.platform_set("a", "2");
        assert_eq!(s.platform_get("a"), Some("2"));
        s.platform_remove("a");
        assert_eq!(s.platform_get("a"), None);
        s.keep_fd(5);
        assert_eq!(s.kept_fds, [5]);
        s.kept_reset();
        assert!(s.kept_fds.is_empty());
    }
}
