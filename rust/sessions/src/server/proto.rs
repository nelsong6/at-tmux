//! The frames on a client's connection (tmux-protocol.h's messages, proc.c), and the handler
//! another piece registers for a range of types (connection.h).

pub type ConnectionHandler = fn(&mut crate::Core, crate::ids::ClientId, u32, &[u8]) -> bool;
