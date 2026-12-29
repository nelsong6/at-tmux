//! The frames on a client's connection (tmux-protocol.h's messages, proc.c's imsg framing),
//! and the handler another piece registers for a range of types (connection.h).
//!
//! A frame is one imsg: a 16-byte header of four little-endian u32s (type, length with the
//! header, peer id 0, the sender's pid), then the payload. Tools speak the same framing
//! (at-language's transport), so it stays byte for byte. imsg marks a frame carrying a
//! descriptor in the length's top bit; nothing passes descriptors any more, and the mark is
//! masked when read, as the language's reader does.

/// Protocol version (PROTOCOL_VERSION). No role checks another's: they are one build.
pub const PROTOCOL_VERSION: u32 = 8;

pub type ConnectionHandler = fn(&mut crate::Core, crate::ids::ClientId, u32, &[u8]) -> bool;

pub const MSG_VERSION: u32 = 12;

pub const MSG_IDENTIFY_FLAGS: u32 = 100;
pub const MSG_IDENTIFY_TERM: u32 = 101;
pub const MSG_IDENTIFY_TTYNAME: u32 = 102;
pub const MSG_IDENTIFY_OLDCWD: u32 = 103;
pub const MSG_IDENTIFY_STDIN: u32 = 104;
pub const MSG_IDENTIFY_ENVIRON: u32 = 105;
pub const MSG_IDENTIFY_DONE: u32 = 106;
pub const MSG_IDENTIFY_CLIENTPID: u32 = 107;
pub const MSG_IDENTIFY_CWD: u32 = 108;
pub const MSG_IDENTIFY_FEATURES: u32 = 109;
pub const MSG_IDENTIFY_STDOUT: u32 = 110;
pub const MSG_IDENTIFY_LONGFLAGS: u32 = 111;
pub const MSG_IDENTIFY_TERMINFO: u32 = 112;
pub const MSG_IDENTIFY_TTYTOKEN: u32 = 113;

pub const MSG_COMMAND: u32 = 200;
pub const MSG_DETACH: u32 = 201;
pub const MSG_DETACHKILL: u32 = 202;
pub const MSG_EXIT: u32 = 203;
pub const MSG_EXITED: u32 = 204;
pub const MSG_EXITING: u32 = 205;
pub const MSG_LOCK: u32 = 206;
pub const MSG_READY: u32 = 207;
pub const MSG_RESIZE: u32 = 208;
pub const MSG_SHELL: u32 = 209;
pub const MSG_SHUTDOWN: u32 = 210;
pub const MSG_OLDSTDERR: u32 = 211;
pub const MSG_OLDSTDIN: u32 = 212;
pub const MSG_OLDSTDOUT: u32 = 213;
pub const MSG_SUSPEND: u32 = 214;
pub const MSG_UNLOCK: u32 = 215;
pub const MSG_WAKEUP: u32 = 216;
pub const MSG_EXEC: u32 = 217;
pub const MSG_FLAGS: u32 = 218;
pub const MSG_HEARD: u32 = 219;

pub const MSG_READ_OPEN: u32 = 300;
pub const MSG_READ: u32 = 301;
pub const MSG_READ_DONE: u32 = 302;
pub const MSG_WRITE_OPEN: u32 = 303;
pub const MSG_WRITE: u32 = 304;
pub const MSG_WRITE_READY: u32 = 305;
pub const MSG_WRITE_CLOSE: u32 = 306;
pub const MSG_READ_CANCEL: u32 = 307;

/// A client's terminal bytes, both ways, and its resize: on every OS the terminal rides
/// the client's own connection (the C build used a second socket on Windows, claimed by a
/// token, and passed the descriptors elsewhere). The numbers are the C build's
/// MSG_WIN32_TTY_*.
pub const MSG_TTY_INPUT: u32 = 400;
pub const MSG_TTY_OUTPUT: u32 = 401;
pub const MSG_TTY_RESIZE: u32 = 402;

/// The world's language (at-protocol proto/at/wire.proto).
pub const MSG_LANGUAGE_REQUEST: u32 = 500;
pub const MSG_LANGUAGE_ANSWER: u32 = 501;
pub const MSG_LANGUAGE_EVENT: u32 = 502;
pub const MSG_WINDOW: u32 = 503;

/// The header's size (IMSG_HEADER_SIZE).
pub const HEADER: usize = 16;
/// The largest frame either side sends, header included (the language's MAX_FRAME).
pub const MAX_FRAME: usize = 64 << 20;
/// The largest payload (PROC_MAX_MESSAGE).
pub const MAX_PAYLOAD: usize = MAX_FRAME - HEADER;
/// The largest payload a file's data is cut to (MAX_IMSGSIZE - IMSG_HEADER_SIZE): imsg's
/// own default, which file.c chunks by whatever the peer's maximum.
pub const MAX_IMSGSIZE: usize = 16384;
/// imsg's mark for a frame carrying a descriptor, in the length's top bit.
const FD_MARK: u32 = 0x8000_0000;

/// One frame as read: its type and payload.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Frame {
    pub kind: u32,
    pub data: Vec<u8>,
}

/// Encodes one frame (imsg_compose): `pid` is the sender's.
pub fn encode(kind: u32, pid: u32, payload: &[u8]) -> Vec<u8> {
    let mut out = Vec::with_capacity(HEADER + payload.len());
    out.extend_from_slice(&kind.to_le_bytes());
    out.extend_from_slice(&((HEADER + payload.len()) as u32).to_le_bytes());
    out.extend_from_slice(&0u32.to_le_bytes());
    out.extend_from_slice(&pid.to_le_bytes());
    out.extend_from_slice(payload);
    out
}

/// Reassembles frames from bytes as they arrive, in any pieces (imsgbuf_read, imsg_get).
#[derive(Default)]
pub struct Decoder {
    held: Vec<u8>,
}

impl Decoder {
    pub fn push(&mut self, bytes: &[u8]) {
        self.held.extend_from_slice(bytes);
    }

    /// Whether part of a frame has come and not its rest (msgbuf_read_pending).
    pub fn pending(&self) -> bool {
        !self.held.is_empty()
    }

    /// The next whole frame, `Ok(None)` when its rest hasn't come, or an error for a length
    /// no frame can have: the connection is bad from there on.
    pub fn next(&mut self) -> Result<Option<Frame>, String> {
        if self.held.len() < HEADER {
            return Ok(None);
        }
        let kind = u32::from_le_bytes(self.held[0..4].try_into().unwrap());
        let len = (u32::from_le_bytes(self.held[4..8].try_into().unwrap()) & !FD_MARK) as usize;
        if !(HEADER..=MAX_FRAME).contains(&len) {
            return Err(format!("a frame of {len} bytes"));
        }
        if self.held.len() < len {
            return Ok(None);
        }
        let data = self.held[HEADER..len].to_vec();
        self.held.drain(..len);
        Ok(Some(Frame { kind, data }))
    }
}

/// A NUL-terminated string payload, as identify, detach, lock and shell send them: `None`
/// for an empty payload or one not ending in NUL (the C's "bad ... string").
pub fn c_string(data: &[u8]) -> Option<String> {
    match data.split_last() {
        Some((0, rest)) => Some(String::from_utf8_lossy(rest).into_owned()),
        _ => None,
    }
}

/// A string as a NUL-terminated payload.
pub fn to_c_string(s: &str) -> Vec<u8> {
    let mut v = s.as_bytes().to_vec();
    v.push(0);
    v
}

pub fn get_i32(data: &[u8]) -> Option<i32> {
    data.get(0..4)
        .map(|b| i32::from_le_bytes(b.try_into().unwrap()))
}

pub fn get_u64(data: &[u8]) -> Option<u64> {
    data.get(0..8)
        .map(|b| u64::from_le_bytes(b.try_into().unwrap()))
}

/// struct msg_resize_data: the client's terminal size.
pub fn resize_data(sx: u32, sy: u32) -> Vec<u8> {
    let mut v = sx.to_le_bytes().to_vec();
    v.extend_from_slice(&sy.to_le_bytes());
    v
}

pub fn get_resize(data: &[u8]) -> Option<(u32, u32)> {
    if data.len() != 8 {
        return None;
    }
    Some((
        u32::from_le_bytes(data[0..4].try_into().unwrap()),
        u32::from_le_bytes(data[4..8].try_into().unwrap()),
    ))
}

/// MSG_EXIT's payload: the exit value, then the message with its NUL if any.
pub fn exit_data(retval: i32, message: Option<&str>) -> Vec<u8> {
    let mut v = retval.to_le_bytes().to_vec();
    if let Some(m) = message {
        v.extend_from_slice(&to_c_string(m));
    }
    v
}

/// struct msg_read_open / msg_write_open: a stream, a descriptor number the client opens
/// (0, 1 or 2) or -1 for the path, write flags, then the path.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct FileOpen {
    pub stream: i32,
    pub fd: i32,
    /// Write only (msg_write_open's flags): O_APPEND when appending.
    pub flags: Option<i32>,
    pub path: String,
}

/// The C's O_APPEND as write-open carries it; only its meaning crosses, both sides agree.
pub const O_APPEND: i32 = 0x0008;

impl FileOpen {
    pub fn encode(&self) -> Vec<u8> {
        let mut v = self.stream.to_le_bytes().to_vec();
        v.extend_from_slice(&self.fd.to_le_bytes());
        if let Some(flags) = self.flags {
            v.extend_from_slice(&flags.to_le_bytes());
        }
        v.extend_from_slice(&to_c_string(&self.path));
        v
    }

    /// `write` says which of the two it is (msg_write_open has flags).
    pub fn decode(data: &[u8], write: bool) -> Option<FileOpen> {
        let head = if write { 12 } else { 8 };
        if data.len() < head {
            return None;
        }
        let path = if data.len() == head {
            "-".to_string()
        } else {
            let rest = &data[head..];
            let end = rest.iter().position(|&b| b == 0).unwrap_or(rest.len());
            String::from_utf8_lossy(&rest[..end]).into_owned()
        };
        Some(FileOpen {
            stream: get_i32(data)?,
            fd: get_i32(&data[4..])?,
            flags: if write { get_i32(&data[8..]) } else { None },
            path,
        })
    }
}

/// msg_read_data / msg_write_data: a stream, then bytes.
pub fn stream_data(stream: i32, bytes: &[u8]) -> Vec<u8> {
    let mut v = stream.to_le_bytes().to_vec();
    v.extend_from_slice(bytes);
    v
}

/// msg_read_done / msg_write_ready: a stream and an error number (0 for none).
pub fn stream_error(stream: i32, error: i32) -> Vec<u8> {
    let mut v = stream.to_le_bytes().to_vec();
    v.extend_from_slice(&error.to_le_bytes());
    v
}

pub fn get_stream_error(data: &[u8]) -> Option<(i32, i32)> {
    if data.len() != 8 {
        return None;
    }
    Some((get_i32(data)?, get_i32(&data[4..])?))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_frame_is_imsg_byte_for_byte() {
        let f = encode(MSG_LANGUAGE_REQUEST, 1234, b"abc");
        assert_eq!(
            f,
            [0xf4, 1, 0, 0, 19, 0, 0, 0, 0, 0, 0, 0, 0xd2, 4, 0, 0, b'a', b'b', b'c']
        );
    }

    #[test]
    fn frames_come_whole_from_any_pieces() {
        let mut bytes = encode(MSG_READY, 1, b"");
        bytes.extend(encode(MSG_EXIT, 1, &exit_data(2, Some("why"))));
        let mut d = Decoder::default();
        for b in &bytes[..20] {
            d.push(&[*b]);
        }
        assert_eq!(d.next().unwrap().unwrap().kind, MSG_READY);
        assert_eq!(d.next().unwrap(), None);
        assert!(d.pending());
        d.push(&bytes[20..]);
        let f = d.next().unwrap().unwrap();
        assert_eq!((f.kind, get_i32(&f.data)), (MSG_EXIT, Some(2)));
        assert_eq!(c_string(&f.data[4..]).unwrap(), "why");
        assert!(!d.pending());
    }

    #[test]
    fn a_descriptor_mark_is_masked_and_a_bad_length_refused() {
        let mut f = encode(MSG_IDENTIFY_STDIN, 1, b"");
        f[7] |= 0x80;
        let mut d = Decoder::default();
        d.push(&f);
        assert_eq!(d.next().unwrap().unwrap().kind, MSG_IDENTIFY_STDIN);
        let mut d = Decoder::default();
        d.push(&[1, 0, 0, 0, 3, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0]);
        assert!(d.next().is_err());
    }

    #[test]
    fn file_opens_round_trip_and_an_empty_path_is_stdin() {
        let w = FileOpen {
            stream: 4,
            fd: -1,
            flags: Some(O_APPEND),
            path: "C:/x y.txt".into(),
        };
        assert_eq!(FileOpen::decode(&w.encode(), true).unwrap(), w);
        let r = FileOpen::decode(&[3, 0, 0, 0, 0, 0, 0, 0], false).unwrap();
        assert_eq!((r.stream, r.fd, r.path.as_str()), (3, 0, "-"));
        assert_eq!(c_string(b"abc"), None);
        assert_eq!(c_string(b""), None);
    }
}
