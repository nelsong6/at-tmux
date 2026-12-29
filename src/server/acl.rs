//! Who may connect (server-acl.c): users by number, each with write access or read-only.
//! The server's own user and root are allowed from the start. A connection is the
//! server's own user's: the world's pipe and socket let no other user's process open them.

use super::client::flags::CLIENT_READONLY;
use crate::ids::ClientId;
use crate::Core;
use std::collections::BTreeMap;

/// Read-only (SERVER_ACL_READONLY).
const READONLY: u32 = 0x1;

#[derive(Default)]
pub struct Acl {
    /// Users by number, with their flags.
    pub users: BTreeMap<u32, u32>,
}

/// This process's user (getuid): its number on Unix, 0 for the signed-in user on Windows.
pub fn uid() -> u32 {
    #[cfg(unix)]
    {
        use std::os::unix::fs::MetadataExt;
        if let Ok(m) = std::fs::metadata("/proc/self") {
            return m.uid();
        }
        if let Some(h) = super::start::find_home() {
            if let Ok(m) = std::fs::metadata(h) {
                return m.uid();
            }
        }
    }
    0
}

/// The user a client connected as (proc_get_peer_uid).
pub(crate) fn peer_uid(_core: &Core, _c: ClientId) -> Option<u32> {
    Some(uid())
}

/// Root and the server's own user are allowed (server_acl_init).
pub fn init(core: &mut Core) {
    core.server.acl.users.clear();
    let me = uid();
    if me != 0 {
        allow(core, 0);
    }
    allow(core, me);
}

/// The users allowed, as `ordos access` lists them (server_acl_display): name and (R) or (W).
pub fn display(core: &Core) -> Vec<String> {
    core.server
        .acl
        .users
        .iter()
        .filter(|(u, _)| **u != 0)
        .map(|(u, f)| {
            let name = user_name(*u).unwrap_or_else(|| "unknown".to_string());
            format!("{name} ({})", if f & READONLY != 0 { "R" } else { "W" })
        })
        .collect()
}

/// A user's name (getpwuid): /etc/passwd on Unix, the signed-in user's on Windows.
fn user_name(u: u32) -> Option<String> {
    if cfg!(windows) {
        return (u == uid()).then(super::start::user_name);
    }
    let passwd = std::fs::read_to_string("/etc/passwd").ok()?;
    passwd.lines().find_map(|line| {
        let f: Vec<&str> = line.split(':').collect();
        (f.len() > 2 && f[2].parse::<u32>().ok() == Some(u)).then(|| f[0].to_string())
    })
}

pub fn allow(core: &mut Core, u: u32) {
    core.server.acl.users.entry(u).or_insert(0);
}

pub fn deny(core: &mut Core, u: u32) {
    core.server.acl.users.remove(&u);
}

/// Gives a user write access, and its clients with it (server_acl_user_allow_write).
pub fn allow_write(core: &mut Core, u: u32) {
    let Some(f) = core.server.acl.users.get_mut(&u) else {
        return;
    };
    *f &= !READONLY;
    set_clients(core, u, false);
}

/// Makes a user read-only, and its clients with it (server_acl_user_deny_write).
pub fn deny_write(core: &mut Core, u: u32) {
    let Some(f) = core.server.acl.users.get_mut(&u) else {
        return;
    };
    *f |= READONLY;
    set_clients(core, u, true);
}

fn set_clients(core: &mut Core, u: u32, read_only: bool) {
    let ids: Vec<ClientId> = core.clients.keys().copied().collect();
    for c in ids {
        if peer_uid(core, c) != Some(u) {
            continue;
        }
        if let Some(cl) = core.clients.get_mut(&c) {
            if read_only {
                cl.flags |= CLIENT_READONLY;
            } else {
                cl.flags &= !CLIENT_READONLY;
            }
        }
    }
}

/// Whether a client's user is allowed, made read-only if its user is (server_acl_join).
pub fn join(core: &mut Core, c: ClientId) -> bool {
    let Some(u) = peer_uid(core, c) else {
        return false;
    };
    let Some(&f) = core.server.acl.users.get(&u) else {
        return false;
    };
    if f & READONLY != 0 {
        if let Some(cl) = core.clients.get_mut(&c) {
            cl.flags |= CLIENT_READONLY;
        }
    }
    true
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn the_servers_own_user_joins_and_read_only_follows_the_user() {
        let mut core = Core::new(ordos_platform::reactor::Reactor::new());
        init(&mut core);
        let c = super::super::client::create(&mut core, None);
        assert!(join(&mut core, c));
        deny_write(&mut core, uid());
        assert!(core.clients[&c].has(CLIENT_READONLY));
        allow_write(&mut core, uid());
        assert!(!core.clients[&c].has(CLIENT_READONLY));
        deny(&mut core, uid());
        assert!(!join(&mut core, c));
    }
}
