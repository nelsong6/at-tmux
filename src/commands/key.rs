//! key: bind, unbind, list (cmd-bind-key.c, cmd-unbind-key.c, cmd-list-keys.c). A binding's
//! action is a typed request or a compiled handler (keys::bindings::Action), never command
//! text: the language reads a person's words to it (`key bind C-x pane kill`, or
//! `key bind C-x handler close-pane`).
//!
//! Stated differences from the C (nothing reads them):
//! - A binding's action as `key list` prints it is the language's words for the request
//!   (words::print), a handler as `handler <name>`, and a sequence's parts joined by ` \; `;
//!   the C printed its command list.

use super::outside::{self, Run};
use crate::command::{CmdResult, CommandEntry, TargetKind};
use crate::keys::bindings::Action;
use crate::keys::KeyCode;
use crate::screen::utf8;
use crate::Core;
use at_language::request::Request;
use ordos_platform::keys::{KEYC_MASK_KEY, KEYC_MASK_MODIFIERS, KEYC_NONE};

/// A typed action from the language as a binding holds it: a request, or a handler the
/// registry knows (its name is the registry's). None for an action naming nothing.
pub fn action_from(core: &Core, a: &at_language::Action) -> Result<Option<Action>, String> {
    use at_language::action::Action as A;
    match &a.action {
        None => Ok(None),
        Some(A::Request(r)) => match &r.request {
            Some(request) => Ok(Some(Action::Request(request.clone()))),
            None => Err("no command".to_string()),
        },
        Some(A::Handler(name)) => core
            .registry
            .find_handler(name)
            .map(|h| Some(Action::Handler(h.name)))
            .ok_or_else(|| format!("unknown handler: {name}")),
    }
}

/// An action as the words a person types for it, as one line (cmd_list_print with
/// CMD_LIST_PRINT_ESCAPED): a request's words, `handler <name>`, a sequence's parts joined by
/// ` \; `.
pub fn action_text(action: &Action) -> String {
    match action {
        Action::Request(r) => {
            let request = at_language::Request {
                request: Some(r.clone()),
            };
            at_language::words::print_text(&request)
                .unwrap_or_else(|| at_language::command_name(r).unwrap_or("").to_string())
        }
        Action::Handler(name) => format!("{} {}", at_language::words::HANDLER, name),
        Action::Sequence(actions) => actions
            .iter()
            .map(action_text)
            .collect::<Vec<_>>()
            .join(" \\; "),
    }
}

/// cmd_bind_key_exec.
pub fn bind(core: &mut Core, run: &mut dyn Run, r: &at_language::KeyBind) -> CmdResult {
    let Some(key) = outside::key_from_name(&r.key) else {
        run.error(&format!("unknown key: {}", r.key));
        return CmdResult::Error;
    };
    let table = match (&r.key_table, r.root_table) {
        (Some(t), _) => t.as_str(),
        (None, true) => "root",
        (None, false) => "prefix",
    };
    let action = match r.action.as_ref().map(|a| action_from(core, a)) {
        None => None,
        Some(Ok(action)) => action,
        Some(Err(cause)) => {
            run.error(&cause);
            return CmdResult::Error;
        }
    };
    outside::bind(core, table, key, r.note.as_deref(), r.repeats, action);
    CmdResult::Normal
}

/// cmd_unbind_key_exec.
pub fn unbind(core: &mut Core, run: &mut dyn Run, r: &at_language::KeyUnbind) -> CmdResult {
    let quiet = r.quiet;
    let fail = |run: &mut dyn Run, text: &str| {
        if !quiet {
            run.error(text);
        }
        CmdResult::Error
    };
    let exists = |core: &Core, table: &str| core.bindings.tables.contains_key(table);

    if r.all {
        if r.key.is_some() {
            return fail(run, "key given with -a");
        }
        let table = match (&r.key_table, r.root_table) {
            (Some(t), _) => t.clone(),
            (None, true) => "root".to_string(),
            (None, false) => "prefix".to_string(),
        };
        if !exists(core, &table) {
            return fail(run, &format!("table {table} doesn't exist"));
        }
        outside::remove_table(core, &table);
        return CmdResult::Normal;
    }

    let Some(keystr) = r.key.as_deref() else {
        return fail(run, "missing key");
    };
    let Some(key) = outside::key_from_name(keystr) else {
        return fail(run, &format!("unknown key: {keystr}"));
    };
    let table = match (&r.key_table, r.root_table) {
        (Some(t), _) => {
            if !exists(core, t) {
                return fail(run, &format!("table {t} doesn't exist"));
            }
            t.clone()
        }
        (None, true) => "root".to_string(),
        (None, false) => "prefix".to_string(),
    };
    outside::unbind(core, &table, key);
    CmdResult::Normal
}

/// A binding as list shows it: its key, note, action text and whether it repeats.
struct Row {
    key: KeyCode,
    note: Option<String>,
    action: String,
    repeat: bool,
}

/// A table's bindings in key order (key_bindings_first, _next).
fn rows(core: &Core, table: &str) -> Option<Vec<Row>> {
    let t = core.bindings.tables.get(table)?;
    Some(
        t.bindings
            .values()
            .map(|b| Row {
                key: b.key,
                note: b.note.clone(),
                action: action_text(&b.action),
                repeat: b.repeat,
            })
            .collect(),
    )
}

fn has_note(row: &Row) -> bool {
    row.note.as_deref().is_some_and(|n| !n.is_empty())
}

/// cmd_list_keys_get_width: the widest key with a note in a table.
fn notes_width(core: &Core, table: &str, only: Option<KeyCode>) -> u32 {
    rows(core, table)
        .unwrap_or_default()
        .iter()
        .filter(|r| only.is_none_or(|k| r.key == k) && !r.key.is_mouse() && has_note(r))
        .map(|r| utf8::cstrwidth(outside::key_name(r.key)))
        .max()
        .unwrap_or(0)
}

/// What key list says (-1 to the client's status line, else printed).
struct Say<'a> {
    run: &'a mut dyn Run,
    status: Option<crate::ids::ClientId>,
}

impl Say<'_> {
    fn line(&mut self, core: &mut Core, text: &str) {
        match self.status {
            Some(client) => outside::status_message(core, client, text),
            None => self.run.print(text),
        }
    }
}

/// cmd_list_keys_print_notes: each binding with a note (with -a, every one, its action
/// standing for its note), the key padded to `width`; whether any was.
fn print_notes(
    core: &mut Core,
    say: &mut Say,
    r: &at_language::KeyList,
    table: &str,
    width: u32,
    only: Option<KeyCode>,
    prefix: &str,
) -> bool {
    let mut found = false;
    for row in rows(core, table).unwrap_or_default() {
        if only.is_some_and(|k| row.key != k)
            || row.key.is_mouse()
            || (!has_note(&row) && !r.include_unnoted)
        {
            continue;
        }
        found = true;
        let key = outside::key_name(row.key);
        let note = if has_note(&row) {
            row.note.clone().unwrap_or_default()
        } else {
            row.action.clone()
        };
        let padded = utf8::padcstr(&key, width + 1);
        say.line(core, &format!("{prefix}{padded}{note}"));
        if r.first_only {
            break;
        }
    }
    found
}

/// cmd_list_keys_get_prefix: -P's text, or the prefix key's name and a space.
fn prefix_text(core: &Core, r: &at_language::KeyList) -> (Option<KeyCode>, String) {
    let n = crate::options::get_number(core, crate::options::Place::GlobalSession, "prefix") as u64;
    let prefix = (n != KEYC_NONE).then_some(KeyCode(n));
    let text = match (&r.prefix, prefix) {
        (Some(p), _) => p.clone(),
        (None, Some(k)) => format!("{} ", outside::key_name(k)),
        (None, None) => String::new(),
    };
    (prefix, text)
}

/// cmd_list_keys_exec: every binding as the `key bind` line that makes it, or with -N each
/// noted key and its note.
pub fn list(core: &mut Core, run: &mut dyn Run, r: &at_language::KeyList) -> CmdResult {
    let status = if r.first_only {
        run.target_client()
    } else {
        None
    };
    let mut say = Say { run, status };

    let mut only = None;
    if let Some(keystr) = r.key.as_deref() {
        match outside::key_or_none_from_name(keystr) {
            None => {
                say.run.error(&format!("invalid key: {keystr}"));
                return CmdResult::Error;
            }
            Some(k) => only = Some(KeyCode(k.0 & (KEYC_MASK_KEY | KEYC_MASK_MODIFIERS))),
        }
    }
    let tablename = r.table.as_deref();
    if let Some(t) = tablename {
        if !core.bindings.tables.contains_key(t) {
            say.run.error(&format!("table {t} doesn't exist"));
            return CmdResult::Error;
        }
    }

    let found = if r.notes_only {
        match tablename {
            None => {
                let (mut prefix, start) = prefix_text(core, r);
                let mut width = notes_width(core, "root", only);
                if prefix.is_some() {
                    let w = notes_width(core, "prefix", only);
                    if w == 0 {
                        prefix = None;
                    } else if w > width {
                        width = w;
                    }
                }
                let empty = utf8::padcstr("", utf8::cstrwidth(&start));
                let mut found = print_notes(core, &mut say, r, "root", width, only, &empty);
                if prefix.is_some() && print_notes(core, &mut say, r, "prefix", width, only, &start)
                {
                    found = true;
                }
                found
            }
            Some(t) => {
                let start = r.prefix.clone().unwrap_or_default();
                let width = notes_width(core, t, only);
                print_notes(core, &mut say, r, t, width, only, &start)
            }
        }
    } else {
        list_bindings(core, &mut say, r, tablename, only)
    };

    if only.is_some() && !found {
        say.run
            .error(&format!("unknown key: {}", r.key.as_deref().unwrap_or("")));
        return CmdResult::Error;
    }
    CmdResult::Normal
}

/// Every binding (of one table, or of one key) as `key bind [-r] -T table key action`, the
/// columns padded to their widest; whether any was.
fn list_bindings(
    core: &mut Core,
    say: &mut Say,
    r: &at_language::KeyList,
    tablename: Option<&str>,
    only: Option<KeyCode>,
) -> bool {
    let tables: Vec<(String, Vec<Row>)> = core
        .bindings
        .tables
        .keys()
        .filter(|name| tablename.is_none_or(|t| t == name.as_str()))
        .map(|name| (name.clone(), rows(core, name).unwrap_or_default()))
        .collect();

    let (mut repeat, mut table_width, mut key_width) = (false, 0, 0);
    for (name, rows) in &tables {
        for row in rows.iter().filter(|row| only.is_none_or(|k| row.key == k)) {
            repeat |= row.repeat;
            table_width = table_width.max(utf8::cstrwidth(name));
            key_width = key_width.max(utf8::cstrwidth(outside::escape(&outside::key_name(
                row.key,
            ))));
        }
    }

    let mut found = false;
    for (name, rows) in &tables {
        for row in rows.iter().filter(|row| only.is_none_or(|k| row.key == k)) {
            found = true;
            let key = outside::escape(&outside::key_name(row.key));
            let r_flag = match (repeat, row.repeat) {
                (false, _) => "",
                (true, true) => "-r ",
                (true, false) => "   ",
            };
            let line = format!(
                "{r_flag}-T {} {} {}",
                utf8::padcstr(name, table_width),
                utf8::padcstr(&key, key_width),
                row.action
            );
            say.line(core, &format!("key bind {line}"));
            if r.first_only {
                break;
            }
        }
    }
    found
}

fn exec_bind(core: &mut Core, item: &mut crate::command::queue::Item) -> CmdResult {
    let Some(Request::KeyBind(r)) = outside::request(item).cloned() else {
        return CmdResult::Error;
    };
    bind(core, item, &r)
}

fn exec_unbind(core: &mut Core, item: &mut crate::command::queue::Item) -> CmdResult {
    let Some(Request::KeyUnbind(r)) = outside::request(item).cloned() else {
        return CmdResult::Error;
    };
    unbind(core, item, &r)
}

fn exec_list(core: &mut Core, item: &mut crate::command::queue::Item) -> CmdResult {
    let Some(Request::KeyList(r)) = outside::request(item).cloned() else {
        return CmdResult::Error;
    };
    list(core, item, &r)
}

pub static BIND: CommandEntry = CommandEntry {
    piece: "sessions",
    noun: "key",
    verb: "bind",
    old_name: Some("bind-key"),
    alias: Some("bind"),
    usage: "[-nr] [-T key-table] [-N note] key [command [argument ...]]",
    target: TargetKind::None,
    flags: outside::AFTER_HOOK,
    exec: exec_bind,
};

pub static UNBIND: CommandEntry = CommandEntry {
    piece: "sessions",
    noun: "key",
    verb: "unbind",
    old_name: Some("unbind-key"),
    alias: Some("unbind"),
    usage: "[-anq] [-T key-table] key",
    target: TargetKind::None,
    flags: outside::AFTER_HOOK,
    exec: exec_unbind,
};

pub static LIST: CommandEntry = CommandEntry {
    piece: "sessions",
    noun: "key",
    verb: "list",
    old_name: Some("list-keys"),
    alias: Some("lsk"),
    usage: "[-1aN] [-P prefix-string] [-T key-table] [key]",
    target: TargetKind::None,
    flags: outside::START_SERVER | outside::AFTER_HOOK,
    exec: exec_list,
};

pub fn register(registry: &mut crate::registry::Registry) -> Result<(), String> {
    registry.command("sessions", &BIND)?;
    registry.command("sessions", &UNBIND)?;
    registry.command("sessions", &LIST)
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::commands::outside::testing::{core, Collect};
    use crate::keys::bindings::{Binding, KeyTable};

    fn add(
        core: &mut Core,
        table: &str,
        key: &str,
        action: Action,
        note: Option<&str>,
        repeat: bool,
    ) {
        let key = crate::keys::key_from_name(key).unwrap();
        core.bindings
            .tables
            .entry(table.to_string())
            .or_insert_with(KeyTable::default)
            .bindings
            .insert(
                key,
                Binding {
                    key,
                    action,
                    note: note.map(String::from),
                    repeat,
                },
            );
    }

    fn kill() -> Action {
        Action::Request(Request::Kill(at_language::Kill::default()))
    }

    #[test]
    fn an_unknown_key_is_refused() {
        let mut core = core();
        let mut run = Collect::default();
        let r = at_language::KeyBind {
            key: "NoSuchKey".into(),
            ..Default::default()
        };
        assert_eq!(bind(&mut core, &mut run, &r), CmdResult::Error);
        assert_eq!(run.errors, ["unknown key: NoSuchKey"]);
    }

    #[test]
    fn an_unknown_handler_is_refused() {
        let mut core = core();
        let mut run = Collect::default();
        let r = at_language::KeyBind {
            key: "C-x".into(),
            action: Some(Box::new(at_language::Action {
                action: Some(at_language::action::Action::Handler("no-such".into())),
            })),
            ..Default::default()
        };
        assert_eq!(bind(&mut core, &mut run, &r), CmdResult::Error);
        assert_eq!(run.errors, ["unknown handler: no-such"]);
    }

    #[test]
    fn unbind_says_why_unless_quiet() {
        let mut core = core();
        let mut run = Collect::default();
        let all_with_key = at_language::KeyUnbind {
            all: true,
            key: Some("a".into()),
            ..Default::default()
        };
        unbind(&mut core, &mut run, &all_with_key);
        let no_key = at_language::KeyUnbind::default();
        unbind(&mut core, &mut run, &no_key);
        let no_table = at_language::KeyUnbind {
            all: true,
            key_table: Some("nope".into()),
            ..Default::default()
        };
        unbind(&mut core, &mut run, &no_table);
        let bad = at_language::KeyUnbind {
            key: Some("NoSuchKey".into()),
            ..Default::default()
        };
        unbind(&mut core, &mut run, &bad);
        assert_eq!(
            run.errors,
            [
                "key given with -a",
                "missing key",
                "table nope doesn't exist",
                "unknown key: NoSuchKey"
            ]
        );
        let mut quiet = Collect::default();
        let r = at_language::KeyUnbind {
            quiet: true,
            ..Default::default()
        };
        assert_eq!(unbind(&mut core, &mut quiet, &r), CmdResult::Error);
        assert!(quiet.errors.is_empty());
    }

    #[test]
    fn list_pads_tables_and_keys_and_marks_repeats() {
        let mut core = core();
        add(
            &mut core,
            "root",
            "C-b",
            Action::Handler("at-menu"),
            None,
            false,
        );
        add(&mut core, "copy-mode", "Up", kill(), None, true);
        let mut run = Collect::default();
        assert_eq!(
            list(&mut core, &mut run, &at_language::KeyList::default()),
            CmdResult::Normal
        );
        let kill_text = action_text(&kill());
        assert_eq!(
            run.printed,
            [
                format!("key bind -r -T copy-mode Up  {kill_text}"),
                "key bind    -T root      C-b handler at-menu".to_string(),
            ]
        );
    }

    #[test]
    fn list_of_one_key_not_bound_is_unknown() {
        let mut core = core();
        add(
            &mut core,
            "root",
            "C-b",
            Action::Handler("at-menu"),
            None,
            false,
        );
        let mut run = Collect::default();
        let r = at_language::KeyList {
            key: Some("C-x".into()),
            ..Default::default()
        };
        assert_eq!(list(&mut core, &mut run, &r), CmdResult::Error);
        assert_eq!(run.errors, ["unknown key: C-x"]);
        let r = at_language::KeyList {
            table: Some("nope".into()),
            ..Default::default()
        };
        let mut run = Collect::default();
        list(&mut core, &mut run, &r);
        assert_eq!(run.errors, ["table nope doesn't exist"]);
    }

    #[test]
    fn notes_list_root_then_prefix_with_their_prefix() {
        let mut core = core();
        add(
            &mut core,
            "root",
            "C-b",
            Action::Handler("at-menu"),
            Some("Open the at menu"),
            false,
        );
        add(&mut core, "root", "C-w", kill(), None, false);
        add(&mut core, "prefix", "x", kill(), Some("Kill"), false);
        let mut run = Collect::default();
        let r = at_language::KeyList {
            notes_only: true,
            prefix: Some("P ".into()),
            ..Default::default()
        };
        list(&mut core, &mut run, &r);
        // The prefix option decides whether the prefix table is listed; -P only its text.
        let prefix =
            crate::options::get_number(&core, crate::options::Place::GlobalSession, "prefix")
                as u64;
        let mut want = vec!["  C-b Open the at menu".to_string()];
        if prefix != KEYC_NONE {
            want.push("P x   Kill".to_string());
        }
        assert_eq!(run.printed, want);

        // -a lists a key with no note by its action.
        let mut run = Collect::default();
        let r = at_language::KeyList {
            notes_only: true,
            include_unnoted: true,
            table: Some("root".into()),
            ..Default::default()
        };
        list(&mut core, &mut run, &r);
        assert_eq!(
            run.printed,
            [
                "C-b Open the at menu".to_string(),
                format!("C-w {}", action_text(&kill()))
            ]
        );
    }

    #[test]
    fn a_sequence_prints_its_parts_between_escaped_semicolons() {
        let a = Action::Sequence(vec![Action::Handler("a"), Action::Handler("b")]);
        assert_eq!(action_text(&a), "handler a \\; handler b");
    }
}
