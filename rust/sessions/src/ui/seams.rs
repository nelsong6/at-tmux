//! What S8b calls in areas that haven't landed in ord-45-rust yet, each in one place so the
//! switch to the real call is one line when that area merges. Constants are the C's numbers.

use crate::ids::ClientId;
use crate::Core;

/// The client flags S8b reads and sets (tmux.h's CLIENT_*, S6's server::client::flags).
pub mod client_flags {
    pub const CLIENT_REDRAWWINDOW: u64 = 0x8;
    pub const CLIENT_REDRAWSTATUS: u64 = 0x10;
    pub const CLIENT_DEAD: u64 = 0x200;
    pub const CLIENT_REDRAWBORDERS: u64 = 0x400;
    pub const CLIENT_CONTROL: u64 = 0x2000;
    pub const CLIENT_STATUSFORCE: u64 = 0x80000;
    pub const CLIENT_STATUSOFF: u64 = 0x800000;
    pub const CLIENT_REDRAWSTATUSALWAYS: u64 = 0x1000000;
    pub const CLIENT_REDRAWOVERLAY: u64 = 0x2000000;
    pub const CLIENT_REDRAWPANES: u64 = 0x20000000;
    pub const CLIENT_REDRAWSCROLLBARS: u64 = 0x4000000000;
    pub const CLIENT_ALLREDRAWFLAGS: u64 = CLIENT_REDRAWWINDOW
        | CLIENT_REDRAWSTATUS
        | CLIENT_REDRAWSTATUSALWAYS
        | CLIENT_REDRAWBORDERS
        | CLIENT_REDRAWOVERLAY
        | CLIENT_REDRAWPANES
        | CLIENT_REDRAWSCROLLBARS;
}

/// Takes a menu or popup off a client (server_client_clear_overlay, S6).
pub fn clear_overlay(core: &mut Core, c: ClientId) {
    todo!("S6: server::client::clear_overlay")
}

/// Records a line in the server's message log (server_add_message, S6).
pub fn add_message(core: &mut Core, text: &str) {
    todo!("S6: server_add_message")
}

/// Sizes every tab again for its clients (recalculate_sizes, S3).
pub fn recalculate_sizes(core: &mut Core) {
    todo!("S3: resize::recalculate_sizes")
}

/// Draws a client again in full (server_redraw_client, S6).
pub fn redraw_client(core: &mut Core, c: ClientId) {
    if let Some(cl) = core.clients.get_mut(&c) {
        cl.flags |= client_flags::CLIENT_ALLREDRAWFLAGS;
    }
}

/// The user's home folder (find_home, tmux.c): USERPROFILE then HOME on Windows, HOME on
/// other systems.
pub fn find_home() -> Option<String> {
    let get = |name: &str| std::env::var(name).ok().filter(|v| !v.is_empty());
    if cfg!(windows) {
        Some(get("USERPROFILE").or_else(|| get("HOME")).unwrap_or_else(|| "C:\\".into()))
    } else {
        get("HOME")
    }
}
