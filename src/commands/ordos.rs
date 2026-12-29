//! ordos: end, access (cmd-kill-server.c, cmd-server-access.c); the noun is shared (other
//! pieces add verbs: `ordos move`). start-server (cmd_start_server_entry) does nothing on the
//! server: the command role starts a server for it when it finds none, and it answers once
//! there is one (`-N start-server` asks whether a server is up).

use super::outside::{self, Run};
use crate::command::{CmdResult, CommandEntry, TargetKind};
use crate::Core;
use at_language::request::Request;

/// cmd_kill_server_exec: the server ends as on SIGTERM.
pub fn end(core: &mut Core) -> CmdResult {
    outside::end_server(core);
    CmdResult::Normal
}

/// cmd_server_access_exec: list, add, deny, or give or take write access from a user.
pub fn access(core: &mut Core, run: &mut dyn Run, r: &at_language::OrdosAccess) -> CmdResult {
    if r.list {
        outside::acl_display(core, run);
        return CmdResult::Normal;
    }
    let Some(user) = r.user.as_deref() else {
        run.error("missing user argument");
        return CmdResult::Error;
    };
    let name = outside::expand(core, run, user);
    let found = if name.is_empty() {
        None
    } else {
        outside::user_lookup(&name)
    };
    let Some((uid, pw_name)) = found else {
        run.error(&format!("unknown user: {name}"));
        return CmdResult::Error;
    };
    if uid == 0 || uid == outside::server_uid() {
        run.error(&format!("{pw_name} owns the server, can't change access"));
        return CmdResult::Error;
    }
    if r.add && r.deny {
        run.error("-a and -d cannot be used together");
        return CmdResult::Error;
    }
    if r.write && r.read_only {
        run.error("-r and -w cannot be used together");
        return CmdResult::Error;
    }

    if r.deny {
        if !outside::acl_has(core, uid) {
            run.error(&format!("user {pw_name} not found"));
            return CmdResult::Error;
        }
        outside::exit_clients_of(core, uid, "access not allowed");
        outside::acl_deny(core, uid);
        return CmdResult::Normal;
    }
    if r.add {
        if outside::acl_has(core, uid) {
            run.error(&format!("user {pw_name} is already added"));
            return CmdResult::Error;
        }
        outside::acl_allow(core, uid);
        // Not done: -r or -w may come with -a.
    } else if (r.read_only || r.write) && !outside::acl_has(core, uid) {
        // -r or -w adds a user not yet added.
        outside::acl_allow(core, uid);
    }

    if r.write || r.read_only {
        if !outside::acl_has(core, uid) {
            run.error(&format!("user {pw_name} not found"));
            return CmdResult::Error;
        }
        outside::acl_write(core, uid, r.write);
    }
    CmdResult::Normal
}

fn exec_end(core: &mut Core, item: &mut crate::command::queue::Item) -> CmdResult {
    end(core)
}

fn exec_access(core: &mut Core, item: &mut crate::command::queue::Item) -> CmdResult {
    let Some(Request::OrdosAccess(r)) = outside::request(item).cloned() else {
        return CmdResult::Error;
    };
    access(core, item, &r)
}

pub static END: CommandEntry = CommandEntry {
    piece: "sessions",
    noun: "ordos",
    verb: "end",
    old_name: Some("kill-server"),
    alias: None,
    usage: "",
    target: TargetKind::None,
    flags: 0,
    exec: exec_end,
};

pub static ACCESS: CommandEntry = CommandEntry {
    piece: "sessions",
    noun: "ordos",
    verb: "access",
    old_name: Some("server-access"),
    alias: None,
    usage: "[-adlrw] [-t target-pane] [user]",
    target: TargetKind::None,
    flags: 0,
    exec: exec_access,
};

/// cmd_start_server_entry: the server is up; nothing more to do.
fn exec_start(_core: &mut Core, _item: &mut crate::command::queue::Item) -> CmdResult {
    CmdResult::Normal
}

pub static START: CommandEntry = CommandEntry {
    piece: "sessions",
    noun: "start-server",
    verb: "",
    old_name: None,
    alias: Some("start"),
    usage: "",
    target: TargetKind::None,
    flags: crate::command::entry_flags::STARTSERVER,
    exec: exec_start,
};

pub fn register(registry: &mut crate::registry::Registry) -> Result<(), String> {
    registry.share_noun("ordos");
    registry.command("sessions", &END)?;
    registry.command("sessions", &START)?;
    registry.command("sessions", &ACCESS)
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::commands::outside::testing::{core, Collect};

    #[test]
    fn access_needs_a_user() {
        let mut core = core();
        let mut run = Collect::default();
        assert_eq!(
            access(&mut core, &mut run, &at_language::OrdosAccess::default()),
            CmdResult::Error
        );
        assert_eq!(run.errors, ["missing user argument"]);
    }

    #[test]
    fn ordos_is_a_shared_noun() {
        let mut registry = crate::registry::Registry::default();
        register(&mut registry).unwrap();
        static MOVE: CommandEntry = CommandEntry {
            piece: "move",
            noun: "ordos",
            verb: "move",
            old_name: None,
            alias: None,
            usage: "",
            target: TargetKind::None,
            flags: 0,
            exec: exec_end,
        };
        registry.command("move", &MOVE).unwrap();
    }
}
