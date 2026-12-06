//! The server (S6): the loop (server.c), its clients (server-client.c, server-fn.c), the
//! frames on a connection (proc.c, tmux-protocol.h), access (server-acl.c), the low-trust gate
//! (server-low.c), config (cfg.c), files (file.c), the log (log.c), and the client side of the
//! command line and attach (client.c, tmux.c's main).

pub mod client;
pub mod low;
pub mod proto;

/// The server's own state (S6 defines its fields).
#[derive(Default)]
pub struct State {}

/// The sessions role: starts or takes over a server and runs its loop until it ends.
pub fn run(args: Vec<std::ffi::OsString>) -> i32 {
    todo!("S6: tmux.c main's server half, server.c server_start and server_loop")
}

/// The command role's client half: a person's command line, sent typed, its answer printed.
pub fn command(args: Vec<std::ffi::OsString>) -> i32 {
    todo!("S6: client.c client_main")
}
