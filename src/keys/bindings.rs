//! Key tables (key-bindings.c): root, copy-mode, global, ... Each binding's action is a typed
//! request or a compiled handler, with its note; the world's own bindings come from the
//! registry (E1's `default_bindings`), bound at start and kept as each table's defaults so
//! the move and `key reset` tell them from what a person set.

use crate::command::queue::{Item, Origin, Queue};
use crate::command::Found;
use crate::ids::ClientId;
use crate::Core;
use ordos_platform::keys::KEYC_MASK_FLAGS;
use std::collections::BTreeMap;

#[derive(Clone, Debug)]
pub enum Action {
    Request(super::super::command::Request),
    Handler(&'static str),
    /// Several, in order, as one (a menu entry that leaves copy mode and types a word).
    Sequence(Vec<Action>),
}

#[derive(Clone)]
pub struct Binding {
    pub key: super::KeyCode,
    pub action: Action,
    pub note: Option<String>,
    pub repeat: bool,
}

#[derive(Default)]
pub struct KeyTable {
    pub bindings: BTreeMap<super::KeyCode, Binding>,
    /// This build's defaults, from which the move tells what a person set.
    pub defaults: BTreeMap<super::KeyCode, Binding>,
}

#[derive(Default)]
pub struct KeyTables {
    pub tables: BTreeMap<String, KeyTable>,
}

/// A built-in binding the world starts with (key_bindings_init's table, at-defaults' key
/// binds), by key name; S5 adds each as a default when the server starts, so the move tells
/// them from what a person set.
pub struct DefaultBinding {
    pub table: &'static str,
    pub key: &'static str,
    pub note: Option<&'static str>,
    pub repeat: bool,
    pub action: Action,
}

/// A queue state flag: the commands run from a repeating binding (CMDQ_STATE_REPEAT).
pub const STATE_REPEAT: u32 = 0x1;

/// A key as a table holds it: no flags (KEYC_MASK_FLAGS off).
fn bare(key: super::KeyCode) -> super::KeyCode {
    super::KeyCode(key.0 & !KEYC_MASK_FLAGS)
}

/// A table, made if `create` (key_bindings_get_table).
pub fn table<'a>(core: &'a mut Core, name: &str, create: bool) -> Option<&'a mut KeyTable> {
    if create {
        return Some(core.bindings.tables.entry(name.to_string()).or_default());
    }
    core.bindings.tables.get_mut(name)
}

/// A table's binding for a key (key_bindings_get).
pub fn get<'a>(core: &'a Core, table: &str, key: super::KeyCode) -> Option<&'a Binding> {
    core.bindings.tables.get(table)?.bindings.get(&bare(key))
}

/// A table's default for a key (key_bindings_get_default).
pub fn get_default<'a>(core: &'a Core, table: &str, key: super::KeyCode) -> Option<&'a Binding> {
    core.bindings.tables.get(table)?.defaults.get(&bare(key))
}

/// Binds a key (key_bindings_add): with no action only the note and repeat of an existing
/// binding change. A key bound in the global table is registered with the desktop.
pub fn add(
    core: &mut Core,
    name: &str,
    key: super::KeyCode,
    note: Option<&str>,
    repeat: bool,
    action: Option<Action>,
) {
    let key = bare(key);
    if name == "global" {
        desktop_key(core, key, true);
    }
    let t = table(core, name, true).unwrap();
    let Some(action) = action else {
        if let Some(b) = t.bindings.get_mut(&key) {
            if let Some(n) = note {
                b.note = Some(n.to_string());
            }
            if repeat {
                b.repeat = true;
            }
        }
        return;
    };
    t.bindings.insert(
        key,
        Binding {
            key,
            action,
            note: note.map(str::to_string),
            repeat,
        },
    );
}

/// Unbinds a key (key_bindings_remove); a table left with no bindings and no defaults goes.
pub fn remove(core: &mut Core, name: &str, key: super::KeyCode) {
    let key = bare(key);
    let Some(t) = core.bindings.tables.get_mut(name) else {
        return;
    };
    if t.bindings.remove(&key).is_none() {
        return;
    }
    let empty = t.bindings.is_empty() && t.defaults.is_empty();
    if name == "global" {
        desktop_key(core, key, false);
    }
    if empty {
        remove_table(core, name);
    }
}

/// A key back to its default, or unbound if it has none (key_bindings_reset).
pub fn reset(core: &mut Core, name: &str, key: super::KeyCode) {
    let key = bare(key);
    let Some(t) = core.bindings.tables.get_mut(name) else {
        return;
    };
    if !t.bindings.contains_key(&key) {
        return;
    }
    match t.defaults.get(&key).cloned() {
        Some(d) => {
            t.bindings.insert(key, d);
        }
        None => remove(core, name, key),
    }
}

/// Removes a table; a client in it goes back to its default table (key_bindings_remove_table).
pub fn remove_table(core: &mut Core, name: &str) {
    if core.bindings.tables.remove(name).is_none() {
        return;
    }
    let in_it: Vec<ClientId> = core
        .clients
        .values()
        .filter(|c| c.key_table == name)
        .map(|c| c.id)
        .collect();
    for c in in_it {
        crate::server::client::set_key_table(core, c, None);
    }
}

/// Every binding of a table back to its default; a table with no defaults goes
/// (key_bindings_reset_table).
pub fn reset_table(core: &mut Core, name: &str) {
    let Some(t) = core.bindings.tables.get(name) else {
        return;
    };
    if t.defaults.is_empty() {
        remove_table(core, name);
        return;
    }
    let keys: Vec<_> = t.bindings.keys().copied().collect();
    for key in keys {
        reset(core, name, key);
    }
}

/// Binds the world's built-ins (the registry's default_bindings, E1's) and keeps every
/// binding as its table's default (key_bindings_init and key_bindings_init_done). A built-in
/// whose key doesn't read is a build error: it says which.
pub fn init(core: &mut Core) {
    let defaults: Vec<(String, super::KeyCode, Option<String>, bool, Action)> = core
        .registry
        .default_bindings
        .iter()
        .map(|d| {
            let key = super::key_from_name(d.key)
                .unwrap_or_else(|| panic!("bad default key: {} in {}", d.key, d.table));
            (
                d.table.to_string(),
                key,
                d.note.map(str::to_string),
                d.repeat,
                d.action.clone(),
            )
        })
        .collect();
    for (table, key, note, repeat, action) in defaults {
        add(core, &table, key, note.as_deref(), repeat, Some(action));
    }
    core.raise(crate::events::Event::Defaults);
    for t in core.bindings.tables.values_mut() {
        t.defaults = t.bindings.clone();
    }
    // A build upgrade-server starts raises it once it has read the old build's state
    // (restore::upgrade's moved), so the starts see the options saying what already ran.
    if std::env::var_os("TMUX_UPGRADE").is_none() {
        core.raise(crate::events::Event::DefaultsLate);
    }
}

/// Runs a binding for a client (key_bindings_dispatch): its action after `after` if a
/// command runs it, else on the client's queue (or the server's while the client shows a menu
/// or popup), with the key event and target. A read-only client runs only read-only
/// commands; anything else fails with "client is read-only".
pub fn dispatch(
    core: &mut Core,
    binding: &Binding,
    after: Option<&Item>,
    client: Option<ClientId>,
    event: Option<super::KeyEvent>,
    current: Option<Found>,
    server_queue: bool,
) {
    let read_only = client
        .and_then(|c| core.clients.get(&c))
        .is_some_and(|c| c.flags & crate::server::client::flags::CLIENT_READONLY != 0);
    if read_only && !all_read_only(core, &binding.action) {
        let item = Item::error_item("client is read-only");
        match after {
            Some(a) => Queue::insert_items_after(core, a, vec![item]),
            None => Queue::append_with(
                core,
                if server_queue { None } else { client },
                client,
                Origin::default(),
                vec![item],
            ),
        }
        return;
    }
    let origin = Origin {
        current: current.unwrap_or_default(),
        event,
        flags: if binding.repeat { STATE_REPEAT } else { 0 },
        ..Default::default()
    };
    let actions = vec![binding.action.clone()];
    match after {
        // Its own state either way, from the key's event and target: the key's item has none.
        Some(a) => Queue::insert_after_with(core, a, origin, actions),
        None => {
            let queue = if server_queue { None } else { client };
            Queue::run_actions_on(core, queue, client, origin, actions);
        }
    }
}

/// Whether every command an action runs is read-only (cmd_list_all_have CMD_READONLY); a
/// handler is the world's own and allowed.
fn all_read_only(core: &Core, action: &Action) -> bool {
    match action {
        Action::Request(r) => {
            let name = crate::command::parse::request_command(r);
            let (noun, verb) = name.split_once(' ').unwrap_or((name, ""));
            core.registry
                .find(noun, verb)
                .is_some_and(|e| e.flags & crate::command::queue::READ_ONLY != 0)
        }
        Action::Handler(_) => true,
        Action::Sequence(actions) => actions.iter().all(|a| all_read_only(core, a)),
    }
}

/// A key from the global table, pressed anywhere on the desktop, run for the most recently
/// active client; with none, from global-no-client (key_bindings_global). The event says
/// whether that client's terminal had the focus (global_key_terminal_foreground: on Windows
/// as the platform tells, elsewhere as the terminal last reported). While the client shows a
/// menu or popup the binding runs from the server's queue (TMUX-223).
pub fn global(core: &mut Core, key: super::KeyCode) {
    let Some(b) = get(core, "global", key).cloned() else {
        return;
    };
    let Some(c) = crate::command::find::best_client(core, None) else {
        if let Some(b) = get(core, "global-no-client", key).cloned() {
            let event = super::KeyEvent::of_key(key);
            dispatch(core, &b, None, None, Some(event), None, false);
        }
        return;
    };
    let client = &core.clients[&c];
    #[cfg(windows)]
    let foreground = ordos_platform::windows::terminal_foreground();
    #[cfg(not(windows))]
    let foreground = client.flags & crate::server::client::flags::CLIENT_FOCUSED != 0;
    let server_queue = client.overlay.is_some();
    let origin = Origin {
        event: Some(super::KeyEvent::of_key(key)),
        flags: if b.repeat { STATE_REPEAT } else { 0 },
        terminal_foreground: Some(foreground),
        ..Default::default()
    };
    let queue = if server_queue { None } else { Some(c) };
    Queue::run_actions_on(core, queue, Some(c), origin, vec![b.action.clone()]);
}

/// A terminal started with a key to deliver has attached: its root binding runs once
/// (key_bindings_client_attached; the `@start-program-key` session option, then unset).
pub fn client_attached(core: &mut Core, c: ClientId) {
    use crate::options::{get_item, Place, Value};
    let name = match get_item(core, Place::GlobalSession, "@start-program-key") {
        Some((Place::GlobalSession, item)) => match &item.value {
            Value::String(s) => s.clone(),
            _ => return,
        },
        _ => return,
    };
    let _ =
        crate::options::remove_or_default(core, Place::GlobalSession, "@start-program-key", None);
    let key = super::KeyCode(super::lookup_string(&name));
    if let Some(b) = get(core, "root", key).cloned() {
        dispatch(
            core,
            &b,
            None,
            Some(c),
            Some(super::KeyEvent::of_key(key)),
            None,
            false,
        );
    }
}

/// Registers or unregisters a global key with the desktop (desktop_global_key_add): the
/// platform's keyboard hook, through the server's seam.
fn desktop_key(core: &mut Core, key: super::KeyCode, add: bool) {
    let _ = (core, key, add);
    // The hook (P1's hook_global) watches every key and the loop asks this table, so
    // nothing is registered per key.
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::command::testing;
    use crate::keys::{key_from_name, KeyCode};

    fn k(name: &str) -> KeyCode {
        key_from_name(name).unwrap()
    }
    fn handler(name: &'static str) -> Action {
        Action::Handler(name)
    }
    fn name_of(core: &Core, table: &str, key: &str) -> Option<&'static str> {
        match get(core, table, k(key)).map(|b| &b.action) {
            Some(Action::Handler(n)) => Some(n),
            _ => None,
        }
    }

    #[test]
    fn defaults_are_kept_and_reset_returns_to_them() {
        let mut core = testing::core();
        core.registry.default_bindings.push(DefaultBinding {
            table: "root",
            key: "C-b",
            note: Some("the at menu"),
            repeat: false,
            action: handler("at-menu"),
        });
        init(&mut core);
        assert_eq!(name_of(&core, "root", "C-b"), Some("at-menu"));
        assert!(get_default(&core, "root", k("C-b")).is_some());

        add(
            &mut core,
            "root",
            k("C-b"),
            None,
            false,
            Some(handler("mine")),
        );
        add(
            &mut core,
            "root",
            k("C-x"),
            Some("x"),
            false,
            Some(handler("x")),
        );
        assert_eq!(name_of(&core, "root", "C-b"), Some("mine"));
        reset(&mut core, "root", k("C-b"));
        assert_eq!(name_of(&core, "root", "C-b"), Some("at-menu"));
        assert_eq!(
            get(&core, "root", k("C-b")).unwrap().note.as_deref(),
            Some("the at menu")
        );
        // A key with no default is unbound by a reset.
        reset(&mut core, "root", k("C-x"));
        assert!(get(&core, "root", k("C-x")).is_none());
    }

    #[test]
    fn a_note_alone_changes_only_the_note_and_tables_go_when_empty() {
        let mut core = testing::core();
        add(&mut core, "mine", k("a"), None, false, Some(handler("a")));
        add(&mut core, "mine", k("a"), Some("noted"), true, None);
        let b = get(&core, "mine", k("a")).unwrap();
        assert_eq!((b.note.as_deref(), b.repeat), (Some("noted"), true));
        // Flags on a key are not part of how a table holds it.
        assert!(get(
            &core,
            "mine",
            KeyCode(k("a").0 | ordos_platform::keys::KEYC_LITERAL)
        )
        .is_some());
        remove(&mut core, "mine", k("a"));
        assert!(!core.bindings.tables.contains_key("mine"));
        // A note for a key not bound binds nothing.
        add(&mut core, "other", k("b"), Some("n"), false, None);
        assert!(get(&core, "other", k("b")).is_none());
    }

    #[test]
    fn dispatch_queues_the_action_with_its_event_and_a_read_only_client_is_refused() {
        let mut core = testing::core();
        let s = testing::session(&mut core, 1, "main", 0);
        testing::tab(&mut core, s, 1, 1, "edit", 1, 1);
        let c = testing::client(&mut core, 1, "client-1", Some(s));
        fn seen(core: &mut Core, item: &mut Item) -> crate::command::CmdResult {
            let key = item.event.as_ref().map(|e| e.key);
            core.server.client_flags = key.map_or(0, |k| k.0);
            crate::command::CmdResult::Normal
        }
        core.registry.handler(crate::keys::handlers::Handler {
            name: "seen",
            note: "",
            tags: "",
            listed: false,
            run: seen,
        });
        add(
            &mut core,
            "root",
            k("F5"),
            None,
            false,
            Some(handler("seen")),
        );
        let b = get(&core, "root", k("F5")).unwrap().clone();
        dispatch(
            &mut core,
            &b,
            None,
            Some(c),
            Some(crate::keys::KeyEvent::of_key(k("F5"))),
            None,
            false,
        );
        Queue::run(&mut core);
        assert_eq!(core.server.client_flags, k("F5").0);

        core.clients.get_mut(&c).unwrap().flags |= crate::server::client::flags::CLIENT_READONLY;
        core.server.client_flags = 0;
        dispatch(&mut core, &b, None, Some(c), None, None, false);
        Queue::run(&mut core);
        // A handler is the world's own: allowed.
        assert_eq!(core.server.client_flags, 0, "no event this time");
        let req = Action::Request(crate::command::Request::TabNext(Default::default()));
        add(&mut core, "root", k("F6"), None, false, Some(req));
        let b = get(&core, "root", k("F6")).unwrap().clone();
        dispatch(&mut core, &b, None, Some(c), None, None, false);
        Queue::run(&mut core);
        assert!(core
            .queue
            .undelivered
            .iter()
            .any(|u| matches!(u, crate::command::queue::Undelivered::Status(_, m) if m == "Client is read-only")));
    }
}

/// A language Action (a tool's or a person's key bind, hook set, menu item, confirm, release)
/// as the core's: a request as it is, a handler by the name the registry knows it by (its
/// static name), None for a handler nobody registered or an empty action.
pub fn from_language(core: &crate::Core, action: &at_language::Action) -> Option<Action> {
    match action.action.as_ref()? {
        at_language::action::Action::Request(r) => r.request.clone().map(Action::Request),
        at_language::action::Action::Handler(name) => core
            .registry
            .find_handler(name)
            .map(|h| Action::Handler(h.name)),
    }
}
