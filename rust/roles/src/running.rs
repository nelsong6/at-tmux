//! The roles the world runs now (running.c; the conductor asks roles), and `role list`. A role
//! is a process of the world's one executable: the sessions role itself, a pane whose program
//! is `<folder>/ordos[.exe] <role> ...` (or a name linked to it), a role started outside any
//! pane (the started record), a menu resident, and a window by the connection its process
//! holds.

use crate::{names, panes, seams};
use ordos_sessions::ids::{ClientId, PaneId};
use ordos_sessions::Core;

/// One role the world runs now (struct roles_running).
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Running {
    pub role: String,
    pub pid: u32,
    pub folder: String,
    /// The file it runs, its folder's.
    pub file: String,
    pub argv: Vec<String>,
    /// The pane it runs in, if it does.
    pub pane: Option<PaneId>,
    /// For a window, the connection its process holds.
    pub client: Option<ClientId>,
    /// A menu resident.
    pub resident: bool,
}

fn running(role: String, pid: u32, folder: String, argv: Vec<String>, pane: Option<PaneId>) -> Running {
    Running {
        role,
        pid,
        folder,
        file: argv.first().map(|a| names::file_base(a).to_string()).unwrap_or_default(),
        argv,
        pane,
        client: None,
        resident: false,
    }
}

/// Every role the world runs now: this one, its panes', the ones it started, its menu
/// residents, and its windows (roles_running).
pub fn roles(core: &mut Core) -> Vec<Running> {
    let mut list = Vec::new();
    if let Some(me) = seams::self_path() {
        let me = me.display().to_string();
        if let Some(folder) = names::file_folder(&me) {
            list.push(running("sessions".into(), std::process::id(), folder, vec![me], None));
        }
    }
    // Panes in their tabs' order (tab_list, tab_panes).
    let panes: Vec<PaneId> = core.tabs.values().flat_map(|t| t.panes.iter().copied()).collect();
    for p in panes {
        if !panes::pane_running(core, p) {
            continue;
        }
        let argv = panes::pane_words(core, p);
        if let Some((role, folder)) = names::role_of(&argv) {
            let pid = core.pane(p).and_then(|x| x.pid).unwrap_or(0);
            list.push(running(role, pid, folder, argv, Some(p)));
        }
    }
    // The roles started outside panes that still run; a pane's successor is its pane's.
    let started: Vec<(u32, Vec<String>)> = crate::state(core)
        .started
        .each_running()
        .map(|(pid, argv)| (pid, argv.to_vec()))
        .collect();
    for (pid, argv) in started {
        if !seams::process_alive(pid) || panes::pane_of_pid(core, pid, true).is_some() {
            continue;
        }
        if let Some((role, folder)) = names::role_of(&argv) {
            list.push(running(role, pid, folder, argv, None));
        }
    }
    for (role, pid, folder, argv) in crate::resident::roles(core) {
        let mut r = running(role, pid, folder, argv, None);
        r.resident = true;
        list.push(r);
    }
    // A window is the connection its process holds: a role found above by its process, or
    // else a window by its connection alone, its folder the one its process's file is in.
    let clients: Vec<ClientId> = core.clients.keys().copied().collect();
    let label = seams::world_label(core);
    for c in clients {
        if !seams::is_window(core, c) || seams::is_dead(core, c) {
            continue;
        }
        let Some(pid) = seams::client_pid(core, c) else { continue };
        let i = match list.iter().position(|r| r.pid == pid) {
            Some(i) => i,
            None => {
                let Some(file) = seams::process_file(pid).map(|f| f.display().to_string()) else {
                    continue;
                };
                let Some(folder) = names::file_folder(&file) else { continue };
                let argv = vec![file, "window".into(), "--world".into(), label.clone()];
                list.push(running("window".into(), pid, folder, argv, None));
                list.len() - 1
            }
        };
        list[i].client = Some(c);
    }
    list
}

/// The role a pane's program is, if it is one of the world's.
pub fn pane_role(core: &Core, pane: PaneId) -> Option<String> {
    panes::pane_role(core, pane)
}

/// `role list`'s answer and its lines (cmd_list_roles_exec).
pub fn answer(list: &[Running]) -> (at_language::RunningRoles, Vec<String>) {
    let roles = list
        .iter()
        .map(|r| at_language::RunningRole {
            role: r.role.clone(),
            pid: r.pid,
            folder: r.folder.clone(),
            pane: r.pane.map(|p| p.0),
        })
        .collect();
    let lines = list
        .iter()
        .map(|r| format!("{} {} {}{}", r.role, r.pid, r.folder, if r.pane.is_some() { " (pane)" } else { "" }))
        .collect();
    (at_language::RunningRoles { roles }, lines)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn role_lists_lines() {
        let list = vec![
            running("sessions".into(), 1, "/b".into(), vec!["/b/ordos".into()], None),
            running("kb".into(), 2, "/b".into(), vec!["/b/kb".into()], Some(PaneId(4))),
        ];
        let (m, lines) = answer(&list);
        assert_eq!(lines, ["sessions 1 /b", "kb 2 /b (pane)"]);
        assert_eq!(m.roles[1].pane, Some(4));
        assert_eq!(list[1].file, "kb");
    }
}
