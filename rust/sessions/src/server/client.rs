//! A client (struct client): an attached window or terminal, or a tool or command line.

use crate::ids::*;

pub struct Client {
    pub id: ClientId,
    pub name: String,
    pub session: Option<SessionId>,
    pub last_session: Option<SessionId>,
    pub flags: u64,
    pub pid: Option<u32>,
    pub cwd: Option<std::path::PathBuf>,
    pub sx: u32,
    pub sy: u32,
    pub key_table: String,
    pub backend: Option<Box<dyn crate::draw::DrawBackend>>,
    pub low_trust: bool,
}
