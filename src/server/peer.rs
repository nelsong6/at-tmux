//! A connection's frames (proc.c's tmuxpeer): what came in reassembled into frames, what
//! goes out framed, and the mark that ends it once what was queued has gone.

use super::proto::{self, Decoder, Frame};

pub struct Peer {
    pub conn: ordos_platform::ipc::Connection,
    decoder: Decoder,
    /// PEER_BAD: it is ending; nothing more is sent, and it goes once flushed.
    pub bad: bool,
}

impl Peer {
    pub fn new(conn: ordos_platform::ipc::Connection) -> Peer {
        crate::log_debug!("add peer {}", conn.id);
        Peer {
            conn,
            decoder: Decoder::default(),
            bad: false,
        }
    }

    /// Sends one frame (proc_send); false once the peer is bad or the write failed.
    pub fn send(&mut self, kind: u32, payload: &[u8]) -> bool {
        if self.bad {
            return false;
        }
        crate::log_debug!(
            "sending message {kind} to peer {} ({} bytes)",
            self.conn.id,
            payload.len()
        );
        let frame = proto::encode(kind, std::process::id(), payload);
        self.conn.send(&frame).is_ok()
    }

    /// Bytes as read; the whole frames they finish, or why the connection is bad.
    pub fn read(&mut self, bytes: &[u8]) -> Result<Vec<Frame>, String> {
        self.decoder.push(bytes);
        let mut frames = Vec::new();
        while let Some(f) = self.decoder.next()? {
            crate::log_debug!("peer {} message {}", self.conn.id, f.kind);
            frames.push(f);
        }
        Ok(frames)
    }

    /// Ends it once what was sent has gone (proc_kill_peer).
    pub fn kill(&mut self) {
        self.bad = true;
    }

    /// A frame begun and not finished (proc_peer_read_pending).
    pub fn read_pending(&self) -> bool {
        self.decoder.pending()
    }

    /// Closes the connection (proc_remove_peer).
    pub fn close(&mut self) {
        crate::log_debug!("remove peer {}", self.conn.id);
        self.conn.close();
    }
}
