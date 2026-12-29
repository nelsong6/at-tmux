//! Options (S4): options.c and options-table.c. Each object holds its own; the table says each
//! option's type, scope and default. at-defaults' values are defaults in the table, so
//! `option set -u` returns to them.
//!
//! What changed from the C, and why:
//! - An object's options have no parent pointer. Where tmux walked `oo->parent`, a function
//!   takes the core and a [`Place`] (the server, the global session or tab options, or a
//!   session's, tab's or pane's own) and walks pane, tab, global tab options; session, global
//!   session options; as options_create's parents were.
//! - A command option (a hook, `default-client-command`) holds typed actions, never command
//!   text (kb ordos-builtins-compiled-not-scripted); text is parsed once, where a person or a
//!   config file typed it.
//! - The batching of change reports (options_change_begin/end) and the hand-over's record of
//!   the starting values live in the server's own options ([`Options::state`]), the one global
//!   tmux kept them in.
//! - Every call into an area that isn't this one goes through [`seams`], so what S4 needs of
//!   the others is in one place.

pub mod seams;
pub mod table;
#[cfg(test)]
mod tests;
pub mod upgrade;

use crate::ids::*;
use crate::keys::bindings::Action;
use std::collections::BTreeMap;

pub use table::{OLD_NAMES, OTHER_NAMES};

/// An array option (OPTIONS_TABLE_IS_ARRAY): items by index.
pub const IS_ARRAY: u8 = 0x1;
/// A hook: an array of commands run on an event.
pub const IS_HOOK: u8 = 0x2;
/// A style: checked as one when set (unless it holds a format).
pub const IS_STYLE: u8 = 0x4;

/// An option's kind (enum options_table_type). Key, colour, flag and choice are numbers.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum OptionType {
    String,
    Number,
    Key,
    Colour,
    Flag,
    Choice,
    Command,
}

/// Where an option may live: server, session, tab, pane, or several (OPTIONS_TABLE_*).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Scope(pub u8);

impl Scope {
    pub const NONE: Scope = Scope(0);
    pub const SERVER: Scope = Scope(0x1);
    pub const SESSION: Scope = Scope(0x2);
    pub const TAB: Scope = Scope(0x4);
    pub const PANE: Scope = Scope(0x8);
    pub const TAB_PANE: Scope = Scope(0x4 | 0x8);

    pub fn has(self, other: Scope) -> bool {
        self.0 & other.0 != 0
    }
}

/// An option as the table has it (struct options_table_entry; ordos/options.h's option_entry
/// for a piece's). Fields left out of a C entry are zero, `None` or empty here.
pub struct OptionEntry {
    pub name: &'static str,
    pub kind: OptionType,
    pub scope: Scope,
    pub flags: u8,
    pub minimum: i64,
    pub maximum: i64,
    pub choices: &'static [&'static str],
    pub default_str: Option<&'static str>,
    pub default_num: i64,
    pub default_arr: Option<&'static [&'static str]>,
    pub separator: Option<&'static str>,
    pub pattern: Option<&'static str>,
    pub text: &'static str,
    pub unit: Option<&'static str>,
}

impl OptionEntry {
    pub fn is_array(&self) -> bool {
        self.flags & IS_ARRAY != 0
    }
}

/// Typed actions a command option holds: requests or compiled handlers.
pub type Commands = Vec<Action>;

/// A value (union options_value): text, a number (also a key, colour, flag or choice),
/// commands, or an array's items.
pub enum Value {
    String(String),
    Number(i64),
    Commands(Commands),
    Array(BTreeMap<u32, Value>),
}

/// One option an object holds (struct options_entry).
pub struct OptionItem {
    pub name: String,
    /// None for a user option (@name).
    pub table: Option<&'static OptionEntry>,
    pub value: Value,
}

impl OptionItem {
    fn is_string(&self) -> bool {
        self.table.map_or(true, |t| t.kind == OptionType::String)
    }
    fn is_number(&self) -> bool {
        matches!(
            self.table.map(|t| t.kind),
            Some(OptionType::Number)
                | Some(OptionType::Key)
                | Some(OptionType::Colour)
                | Some(OptionType::Flag)
                | Some(OptionType::Choice)
        )
    }
    fn is_command(&self) -> bool {
        self.table.map(|t| t.kind) == Some(OptionType::Command)
    }
    pub fn is_array(&self) -> bool {
        self.table.is_some_and(|t| t.is_array())
    }
}

/// An object's options (struct options): by name, sorted as strcmp sorts.
#[derive(Default)]
pub struct Options {
    pub items: BTreeMap<String, OptionItem>,
    /// Only the server's own options keep this: what tmux kept in options.c's globals.
    pub state: GlobalState,
}

/// Changes held while a set is open, and the hand-over's record of how the globals started.
#[derive(Default)]
pub struct GlobalState {
    changing: u32,
    changes: Vec<(Place, String)>,
    pub(crate) upgrade_start: Option<upgrade::Baseline>,
}

/// Which options: the server's, the global session or tab ones, or an object's own.
#[derive(Clone, Copy, Debug, PartialEq, Eq, PartialOrd, Ord)]
pub enum Place {
    Server,
    GlobalSession,
    GlobalTab,
    Session(SessionId),
    Tab(TabId),
    Pane(PaneId),
}

impl Place {
    /// Where these options are (option_where): the scope and, unless global, the owner.
    pub fn scope(self) -> Scope {
        match self {
            Place::Server => Scope::SERVER,
            Place::GlobalSession | Place::Session(_) => Scope::SESSION,
            Place::GlobalTab | Place::Tab(_) => Scope::TAB,
            Place::Pane(_) => Scope::PANE,
        }
    }
    pub fn is_global(self) -> bool {
        matches!(
            self,
            Place::Server | Place::GlobalSession | Place::GlobalTab
        )
    }
}

/// The options at a place, if its object exists.
pub fn options_at(core: &crate::Core, place: Place) -> Option<&Options> {
    match place {
        Place::Server => Some(&core.global_options),
        Place::GlobalSession => Some(&core.global_session_options),
        Place::GlobalTab => Some(&core.global_tab_options),
        Place::Session(id) => core.sessions.get(&id).map(|s| &s.options),
        Place::Tab(id) => core.tabs.get(&id).map(|t| &t.options),
        Place::Pane(id) => core.panes.get(&id).map(|p| &p.options),
    }
}

pub fn options_at_mut(core: &mut crate::Core, place: Place) -> Option<&mut Options> {
    match place {
        Place::Server => Some(&mut core.global_options),
        Place::GlobalSession => Some(&mut core.global_session_options),
        Place::GlobalTab => Some(&mut core.global_tab_options),
        Place::Session(id) => core.sessions.get_mut(&id).map(|s| &mut s.options),
        Place::Tab(id) => core.tabs.get_mut(&id).map(|t| &mut t.options),
        Place::Pane(id) => core.panes.get_mut(&id).map(|p| &mut p.options),
    }
}

/// The options a place's inherit from (options_get_parent): a pane's tab's, a tab's the
/// global tab options, a session's the global session options; the globals none.
pub fn parent(core: &crate::Core, place: Place) -> Option<Place> {
    match place {
        Place::Pane(id) => core.panes.get(&id).map(|p| Place::Tab(p.tab)),
        Place::Tab(_) => Some(Place::GlobalTab),
        Place::Session(_) => Some(Place::GlobalSession),
        Place::Server | Place::GlobalSession | Place::GlobalTab => None,
    }
}

/// Another spelling's option (options_map_name), or the name itself.
pub fn map_name(name: &str) -> &str {
    OTHER_NAMES
        .iter()
        .find(|(from, _)| *from == name)
        .map_or(name, |(_, to)| to)
}

/// An older build's name for an option renamed since (options_map_old_name), or
/// [`map_name`]'s.
pub fn map_old_name(name: &str) -> &str {
    OLD_NAMES
        .iter()
        .find(|(from, _)| *from == name)
        .map_or_else(|| map_name(name), |(_, to)| to)
}

/// Every option: the core's own table, then the pieces' (options_table, registry.c).
pub fn table(core: &crate::Core) -> impl Iterator<Item = &'static OptionEntry> + '_ {
    table::BUILTIN
        .iter()
        .chain(core.registry.options.iter().copied())
}

/// The table's entry for an option (options_table_find).
pub fn table_find(core: &crate::Core, name: &str) -> Option<&'static OptionEntry> {
    table(core).find(|e| e.name == name)
}

impl Options {
    pub fn new() -> Self {
        Self::default()
    }

    /// The option these options hold themselves (options_get_only), by its name or its other
    /// spelling.
    pub fn get_only(&self, name: &str) -> Option<&OptionItem> {
        self.items
            .get(name)
            .or_else(|| self.items.get(map_name(name)))
    }

    pub fn get_only_mut(&mut self, name: &str) -> Option<&mut OptionItem> {
        let key = if self.items.contains_key(name) {
            name
        } else {
            map_name(name)
        };
        self.items.get_mut(key)
    }

    /// A new, empty option of the table's (options_empty), replacing any of that name.
    fn empty(&mut self, entry: &'static OptionEntry) -> &mut OptionItem {
        let value = if entry.is_array() {
            Value::Array(BTreeMap::new())
        } else if entry.kind == OptionType::String {
            Value::String(String::new())
        } else if entry.kind == OptionType::Command {
            Value::Commands(Vec::new())
        } else {
            Value::Number(0)
        };
        self.add(entry.name, Some(entry), value)
    }

    /// Adds an option, replacing any of its name (options_add).
    fn add(
        &mut self,
        name: &str,
        table: Option<&'static OptionEntry>,
        value: Value,
    ) -> &mut OptionItem {
        if let Some(found) = self.get_only(name).map(|o| o.name.clone()) {
            self.items.remove(&found);
        }
        self.items.insert(
            name.to_string(),
            OptionItem {
                name: name.to_string(),
                table,
                value,
            },
        );
        self.items.get_mut(name).expect("just added")
    }

    /// Removes an option these options hold (options_remove).
    fn remove(&mut self, name: &str) {
        if let Some(found) = self.get_only(name).map(|o| o.name.clone()) {
            self.items.remove(&found);
        }
    }

    /// Every option held here, by name (options_first, options_next).
    pub fn iter(&self) -> impl Iterator<Item = &OptionItem> {
        self.items.values()
    }
}

/// The option at a place or inherited (options_get), with the place it was found at.
pub fn get_item<'a>(
    core: &'a crate::Core,
    mut place: Place,
    name: &str,
) -> Option<(Place, &'a OptionItem)> {
    loop {
        if let Some(o) = options_at(core, place).and_then(|oo| oo.get_only(name)) {
            return Some((place, o));
        }
        place = parent(core, place)?;
    }
}

/// A string option's value (options_get_string). Missing, or not a string, is fatal as in the
/// C: the table guarantees every global holds it.
pub fn get_string<'a>(core: &'a crate::Core, place: Place, name: &str) -> &'a str {
    match get_item(core, place, name) {
        None => seams::fatal(&format!("missing option {name}")),
        Some((_, o)) => match (&o.value, o.is_string()) {
            (Value::String(s), true) => s,
            _ => seams::fatal(&format!("option {name} is not a string")),
        },
    }
}

/// A number option's value: a number, key, colour, flag or choice (options_get_number).
pub fn get_number(core: &crate::Core, place: Place, name: &str) -> i64 {
    match get_item(core, place, name) {
        None => seams::fatal(&format!("missing option {name}")),
        Some((_, o)) => match (&o.value, o.is_number()) {
            (Value::Number(n), true) => *n,
            _ => seams::fatal(&format!("option {name} is not a number")),
        },
    }
}

/// A command option's actions (options_get_command).
pub fn get_commands<'a>(core: &'a crate::Core, place: Place, name: &str) -> &'a Commands {
    match get_item(core, place, name) {
        None => seams::fatal(&format!("missing option {name}")),
        Some((_, o)) => match (&o.value, o.is_command()) {
            (Value::Commands(c), true) => c,
            _ => seams::fatal(&format!("option {name} is not a command")),
        },
    }
}

/// Tell the pieces an option was set or unset, whatever set it (options_tell_changed).
fn tell_changed(core: &mut crate::Core, place: Place, name: &str) {
    core.raise(crate::events::Event::OptionChanged {
        name: name.to_string(),
        place,
    });
}

/// An option changed: told now, or once the open set closes (options_changed).
fn changed(core: &mut crate::Core, place: Place, name: &str) {
    let state = &mut core.global_options.state;
    if state.changing == 0 {
        tell_changed(core, place, name);
        return;
    }
    if state.changes.iter().any(|(p, n)| *p == place && n == name) {
        return;
    }
    state.changes.push((place, name.to_string()));
}

/// Open a set: its changes are reported when the last one open closes
/// (options_change_begin).
pub fn change_begin(core: &mut crate::Core) {
    core.global_options.state.changing += 1;
}

/// Close a set (options_change_end), reporting each option changed while it was open, once,
/// in the order they first changed.
pub fn change_end(core: &mut crate::Core) {
    let state = &mut core.global_options.state;
    if state.changing == 0 {
        return;
    }
    state.changing -= 1;
    if state.changing != 0 {
        return;
    }
    let changes = std::mem::take(&mut state.changes);
    for (place, name) in changes {
        tell_changed(core, place, &name);
    }
}

/// A value as text (options_value_to_string): a flag as on or off unless `numeric`.
fn value_to_string(o: &OptionItem, v: &Value, numeric: bool) -> String {
    if o.is_command() {
        return match v {
            Value::Commands(c) => seams::commands_to_text(c),
            _ => String::new(),
        };
    }
    if o.is_number() {
        let n = match v {
            Value::Number(n) => *n,
            _ => 0,
        };
        let entry = o.table.expect("a number option is the table's");
        return match entry.kind {
            OptionType::Number => n.to_string(),
            OptionType::Key => seams::key_name(n as u64),
            OptionType::Colour => seams::colour_to_string(n as i32),
            OptionType::Flag => {
                if numeric {
                    n.to_string()
                } else if n != 0 {
                    "on".to_string()
                } else {
                    "off".to_string()
                }
            }
            OptionType::Choice => entry
                .choices
                .get(n as usize)
                .copied()
                .unwrap_or("")
                .to_string(),
            _ => seams::fatal("not a number option type"),
        };
    }
    match v {
        Value::String(s) if o.is_string() => s.clone(),
        _ => String::new(),
    }
}

/// An option as text (options_to_string): an array whole (items joined by a space) when idx
/// is None, or one item ("" if it has none).
pub fn to_string(o: &OptionItem, idx: Option<u32>, numeric: bool) -> String {
    if let Value::Array(items) = &o.value {
        if o.is_array() {
            return match idx {
                None => items
                    .values()
                    .map(|v| value_to_string(o, v, numeric))
                    .collect::<Vec<_>>()
                    .join(" "),
                Some(i) => items
                    .get(&i)
                    .map_or_else(String::new, |v| value_to_string(o, v, numeric)),
            };
        }
    }
    value_to_string(o, &o.value, numeric)
}

/// A table option's default as text (options_default_to_string).
pub fn default_to_string(entry: &OptionEntry) -> String {
    match entry.kind {
        OptionType::String | OptionType::Command => entry.default_str.unwrap_or("").to_string(),
        OptionType::Number => entry.default_num.to_string(),
        OptionType::Key => seams::key_name(entry.default_num as u64),
        OptionType::Colour => seams::colour_to_string(entry.default_num as i32),
        OptionType::Flag => if entry.default_num != 0 { "on" } else { "off" }.to_string(),
        OptionType::Choice => entry.choices[entry.default_num as usize].to_string(),
    }
}

/// Make an option at a place its table default (options_default), then give the pieces their
/// say: the world's own defaults (at-defaults) replace the table's where they have one, so
/// `option set -u` returns to them.
pub fn default(core: &mut crate::Core, place: Place, entry: &'static OptionEntry) {
    let Some(oo) = options_at_mut(core, place) else {
        return;
    };
    oo.empty(entry);
    if entry.is_array() {
        match entry.default_arr {
            None => {
                let _ = array_assign(core, place, entry.name, entry.default_str.unwrap_or(""));
            }
            Some(items) => {
                for (i, item) in items.iter().enumerate() {
                    let _ = array_set(core, place, entry.name, i as u32, Some(item), false);
                }
            }
        }
    } else {
        let value = match entry.kind {
            OptionType::String => Value::String(entry.default_str.unwrap_or("").to_string()),
            // A default that doesn't parse leaves no commands, as the C left a NULL list.
            OptionType::Command => Value::Commands(
                seams::parse_commands(entry.default_str.unwrap_or("")).unwrap_or_default(),
            ),
            _ => Value::Number(entry.default_num),
        };
        if let Some(o) = options_at_mut(core, place).and_then(|oo| oo.get_only_mut(entry.name)) {
            o.value = value;
        }
    }
    apply_world_default(core, place, entry);
}

/// The world's defaults for an option (at_defaults_option, through the registry): its whole
/// value, or one of its array's items as `name[i]`. A default that doesn't read is fatal, as
/// at-defaults made it.
fn apply_world_default(core: &mut crate::Core, place: Place, entry: &'static OptionEntry) {
    let overrides: Vec<(Option<u32>, &'static str)> = seams::world_defaults(core)
        .iter()
        .filter_map(|(name, value)| {
            let rest = name.strip_prefix(entry.name)?;
            if rest.is_empty() {
                Some((None, *value))
            } else {
                let idx = rest.strip_prefix('[')?.trim_end_matches(']');
                Some((Some(idx.parse().ok()?), *value))
            }
        })
        .collect();
    for (idx, value) in overrides {
        let result = match idx {
            None => from_string(core, place, Some(entry), entry.name, Some(value), false),
            Some(i) => array_set(core, place, entry.name, i, Some(value), false),
        };
        if let Err(cause) = result {
            seams::fatal(&format!("bad at default {}: {}", entry.name, cause));
        }
    }
}

/// The global options as the table makes them: every option at its default in the server's,
/// the global session's or the global tab's options by its scope (tmux.c's start). The pieces
/// register their options first.
pub fn fill_globals(core: &mut crate::Core) {
    let entries: Vec<&'static OptionEntry> = table(core).collect();
    for entry in entries {
        if entry.scope.has(Scope::SERVER) {
            default(core, Place::Server, entry);
        }
        if entry.scope.has(Scope::SESSION) {
            default(core, Place::GlobalSession, entry);
        }
        if entry.scope.has(Scope::TAB) {
            default(core, Place::GlobalTab, entry);
        }
    }
    // The world's user options (at-defaults' `option set -g @name value`): no table entry
    // names them, so they go into the global session options as they are.
    let user: Vec<(&'static str, &'static str)> = seams::world_defaults(core)
        .iter()
        .filter(|(name, _)| name.starts_with('@') && !name.contains('['))
        .copied()
        .collect();
    for (name, value) in user {
        set_string(core, Place::GlobalSession, name, false, value);
    }
}

/// The array an option at a place holds, and its table entry.
fn array_of<'a>(
    core: &'a mut crate::Core,
    place: Place,
    name: &str,
) -> Result<(&'static OptionEntry, &'a mut BTreeMap<u32, Value>), String> {
    let o = options_at_mut(core, place)
        .and_then(|oo| oo.get_only_mut(name))
        .ok_or_else(|| "not an array".to_string())?;
    let entry = o.table.filter(|t| t.is_array()).ok_or("not an array")?;
    match &mut o.value {
        Value::Array(items) => Ok((entry, items)),
        _ => Err("not an array".to_string()),
    }
}

/// Clear an array (options_array_clear).
pub fn array_clear(core: &mut crate::Core, place: Place, name: &str) {
    let Ok((_, items)) = array_of(core, place, name) else {
        return;
    };
    items.clear();
    changed(core, place, name);
}

/// An array's item (options_array_get).
pub fn array_get<'a>(o: &'a OptionItem, idx: u32) -> Option<&'a Value> {
    match &o.value {
        Value::Array(items) if o.is_array() => items.get(&idx),
        _ => None,
    }
}

/// Set an array's item from text, or with None remove it (options_array_set): a string
/// (appended to with `append`), a colour or commands, as the option holds.
pub fn array_set(
    core: &mut crate::Core,
    place: Place,
    name: &str,
    idx: u32,
    value: Option<&str>,
    append: bool,
) -> Result<(), String> {
    let (entry, items) = array_of(core, place, name)?;
    let Some(value) = value else {
        items.remove(&idx);
        changed(core, place, name);
        return Ok(());
    };
    let new = match entry.kind {
        OptionType::Command => Value::Commands(seams::parse_commands(value)?),
        OptionType::String => match (items.get(&idx), append) {
            (Some(Value::String(old)), true) => Value::String(format!("{old}{value}")),
            _ => Value::String(value.to_string()),
        },
        OptionType::Colour => match seams::colour_from_string(value) {
            -1 => return Err(format!("bad colour: {value}")),
            n => Value::Number(n as i64),
        },
        _ => return Err("wrong array type".to_string()),
    };
    items.insert(idx, new);
    changed(core, place, name);
    Ok(())
}

/// Set a command array's item to typed actions as they are (a hook's), at an index or, with
/// None, at the first free one (options_array_add_commands).
pub fn array_add_commands(
    core: &mut crate::Core,
    place: Place,
    name: &str,
    idx: Option<u32>,
    commands: Commands,
) -> Result<(), String> {
    let (entry, items) =
        array_of(core, place, name).map_err(|_| "not a list of commands".to_string())?;
    if entry.kind != OptionType::Command {
        return Err("not a list of commands".to_string());
    }
    let i = idx.unwrap_or_else(|| first_free(items));
    items.insert(i, Value::Commands(commands));
    changed(core, place, name);
    Ok(())
}

fn first_free(items: &BTreeMap<u32, Value>) -> u32 {
    (0..u32::MAX)
        .find(|i| !items.contains_key(i))
        .unwrap_or(u32::MAX)
}

/// Set an array from text (options_array_assign): split at its separator (a space or comma
/// by default), each part going at the first free index; with an empty separator the whole
/// text is one item. Empty parts are skipped.
pub fn array_assign(
    core: &mut crate::Core,
    place: Place,
    name: &str,
    s: &str,
) -> Result<(), String> {
    let (entry, items) = array_of(core, place, name)?;
    let separator = entry.separator.unwrap_or(" ,");
    if separator.is_empty() {
        if s.is_empty() {
            return Ok(());
        }
        let i = first_free(items);
        return array_set(core, place, name, i, Some(s), false);
    }
    if s.is_empty() {
        return Ok(());
    }
    for part in s.split(|c| separator.contains(c)) {
        if part.is_empty() {
            continue;
        }
        let (_, items) = array_of(core, place, name)?;
        let i = first_free(items);
        if i == u32::MAX {
            break;
        }
        array_set(core, place, name, i, Some(part), false)?;
    }
    Ok(())
}

/// A name and its index, `name[3]` (options_parse): None if malformed.
pub fn parse(name: &str) -> Option<(String, Option<u32>)> {
    if name.is_empty() {
        return None;
    }
    let Some(open) = name.find('[') else {
        return Some((name.to_string(), None));
    };
    let rest = &name[open + 1..];
    let close = rest.find(']')?;
    if close + 1 != rest.len() || !rest[..close].ends_with(|c: char| c.is_ascii_digit()) {
        return None;
    }
    // sscanf("[%d]") reads an optional sign and digits.
    let digits = &rest[..close];
    let idx: i64 = scan_int(digits)?;
    if idx < 0 {
        return None;
    }
    Some((name[..open].to_string(), Some(idx as u32)))
}

/// sscanf's %d: leading space, an optional sign, then digits up to the first non-digit.
fn scan_int(s: &str) -> Option<i64> {
    let t = s.trim_start();
    let (neg, digits) = match t.as_bytes().first() {
        Some(b'-') => (true, &t[1..]),
        Some(b'+') => (false, &t[1..]),
        _ => (false, t),
    };
    let end = digits
        .find(|c: char| !c.is_ascii_digit())
        .unwrap_or(digits.len());
    if end == 0 {
        return None;
    }
    let n: i64 = digits[..end].parse().ok()?;
    Some(if neg { -n } else { n })
}

/// An option by `name[idx]`, at a place only or inherited (options_parse_get).
pub fn parse_get<'a>(
    core: &'a crate::Core,
    place: Place,
    s: &str,
    only: bool,
) -> Option<(&'a OptionItem, Option<u32>)> {
    let (name, idx) = parse(s)?;
    let o = if only {
        options_at(core, place)?.get_only(&name)
    } else {
        get_item(core, place, &name).map(|(_, o)| o)
    }?;
    Some((o, idx))
}

/// What an option name a person typed matches (options_match): its full name and index; a
/// user option as typed; Err(true) if it is the start of more than one option's name,
/// Err(false) if of none.
pub fn match_name(core: &crate::Core, s: &str) -> Result<(String, Option<u32>), bool> {
    let (parsed, idx) = parse(s).ok_or(false)?;
    if parsed.starts_with('@') {
        return Ok((parsed, idx));
    }
    let name = map_name(&parsed);
    let mut found: Option<&'static OptionEntry> = None;
    for entry in table(core) {
        if entry.name == name {
            found = Some(entry);
            break;
        }
        if entry.name.starts_with(name) {
            if found.is_some() {
                return Err(true);
            }
            found = Some(entry);
        }
    }
    found.map(|e| (e.name.to_string(), idx)).ok_or(false)
}

/// [`match_name`], then the option at a place only or inherited (options_match_get).
pub fn match_get<'a>(
    core: &'a crate::Core,
    place: Place,
    s: &str,
    only: bool,
) -> Result<Option<(&'a OptionItem, Option<u32>)>, bool> {
    let (name, idx) = match_name(core, s)?;
    let o = if only {
        options_at(core, place).and_then(|oo| oo.get_only(&name))
    } else {
        get_item(core, place, &name).map(|(_, o)| o)
    };
    Ok(o.map(|o| (o, idx)))
}

/// The table entry an option at a place gets when it is first set there: its parent's, which
/// is the table's for every option but a user one (options_parent_table_entry).
fn parent_table_entry(core: &crate::Core, place: Place, name: &str) -> &'static OptionEntry {
    match parent(core, place) {
        None => seams::fatal(&format!("no parent options for {name}")),
        Some(p) => match get_item(core, p, name).and_then(|(_, o)| o.table) {
            Some(entry) => entry,
            None => seams::fatal(&format!("{name} not in parent options")),
        },
    }
}

/// Set a string option, or append to it with its separator (options_set_string). A user
/// option is made if missing; another missing one is made at its default first.
pub fn set_string(core: &mut crate::Core, place: Place, name: &str, append: bool, value: &str) {
    let existing = options_at(core, place).and_then(|oo| oo.get_only(name));
    let value = match existing {
        Some(o) if append && o.is_string() => {
            let separator = if name.starts_with('@') {
                ""
            } else {
                o.table.and_then(|t| t.separator).unwrap_or("")
            };
            let old = match &o.value {
                Value::String(s) => s.as_str(),
                _ => "",
            };
            format!("{old}{separator}{value}")
        }
        _ => value.to_string(),
    };
    let missing = existing.is_none();
    if missing && name.starts_with('@') {
        if let Some(oo) = options_at_mut(core, place) {
            oo.add(name, None, Value::String(String::new()));
        }
    } else if missing {
        let entry = parent_table_entry(core, place, name);
        default(core, place, entry);
    }
    let Some(o) = options_at_mut(core, place).and_then(|oo| oo.get_only_mut(name)) else {
        return;
    };
    if !o.is_string() {
        seams::fatal(&format!("option {name} is not a string"));
    }
    o.value = Value::String(value);
    changed(core, place, name);
}

/// Set a number option: a number, key, colour, flag or choice (options_set_number).
pub fn set_number(core: &mut crate::Core, place: Place, name: &str, value: i64) {
    if name.starts_with('@') {
        seams::fatal(&format!("user option {name} must be a string"));
    }
    if options_at(core, place)
        .and_then(|oo| oo.get_only(name))
        .is_none()
    {
        let entry = parent_table_entry(core, place, name);
        default(core, place, entry);
    }
    let Some(o) = options_at_mut(core, place).and_then(|oo| oo.get_only_mut(name)) else {
        return;
    };
    if !o.is_number() {
        seams::fatal(&format!("option {name} is not a number"));
    }
    o.value = Value::Number(value);
    changed(core, place, name);
}

/// Set a command option's actions (options_set_command).
pub fn set_commands(core: &mut crate::Core, place: Place, name: &str, value: Commands) {
    if name.starts_with('@') {
        seams::fatal(&format!("user option {name} must be a string"));
    }
    if options_at(core, place)
        .and_then(|oo| oo.get_only(name))
        .is_none()
    {
        let entry = parent_table_entry(core, place, name);
        default(core, place, entry);
    }
    let Some(o) = options_at_mut(core, place).and_then(|oo| oo.get_only_mut(name)) else {
        return;
    };
    if !o.is_command() {
        seams::fatal(&format!("option {name} is not a command"));
    }
    o.value = Value::Commands(value);
    changed(core, place, name);
}

/// What a command's flags and target say about where to set or show an option
/// (options_scope_from_name's and options_scope_from_flags' inputs: -g, -p, -w, -s, and
/// whether -t was given).
#[derive(Clone, Copy, Debug, Default)]
pub struct ScopeFlags {
    pub global: bool,
    pub pane: bool,
    pub window: bool,
    pub server: bool,
    /// The command is a tab one (show-window-options, set-window-option): as -w.
    pub tab_command: bool,
}

/// Where a named option goes, by the table's scope for it (options_scope_from_name): the
/// options and the scope. A user option goes by the flags alone.
pub fn scope_from_name(
    core: &crate::Core,
    flags: ScopeFlags,
    name: &str,
    found: &crate::command::Found,
    target: Option<&str>,
) -> Result<(Place, Scope), String> {
    if name.starts_with('@') {
        return scope_from_flags(flags, found, target);
    }
    let entry = table(core)
        .find(|e| e.name == name)
        .ok_or_else(|| format!("unknown option: {name}"))?;
    let tab_scope = |found: &crate::command::Found| -> Result<(Place, Scope), String> {
        if flags.global {
            return Ok((Place::GlobalTab, Scope::TAB));
        }
        match (found.tab_index.and(found.tab), target) {
            (Some(tab), _) => Ok((Place::Tab(tab), Scope::TAB)),
            (None, Some(t)) => Err(format!("no such window: {t}")),
            (None, None) => Err("no current window".to_string()),
        }
    };
    match entry.scope {
        Scope::SERVER => Ok((Place::Server, Scope::SERVER)),
        Scope::SESSION => {
            if flags.global {
                return Ok((Place::GlobalSession, Scope::SESSION));
            }
            match (found.session, target) {
                (Some(s), _) => Ok((Place::Session(s), Scope::SESSION)),
                (None, Some(t)) => Err(format!("no such session: {t}")),
                (None, None) => Err("no current session".to_string()),
            }
        }
        Scope::TAB_PANE if flags.pane => match (found.pane, target) {
            (Some(p), _) => Ok((Place::Pane(p), Scope::PANE)),
            (None, Some(t)) => Err(format!("no such pane: {t}")),
            (None, None) => Err("no current pane".to_string()),
        },
        Scope::TAB_PANE | Scope::TAB => tab_scope(found),
        // OPTIONS_TABLE_NONE: no scope matched, and no cause.
        _ => Err(String::new()),
    }
}

/// Where an option goes by the command's flags alone (options_scope_from_flags): -s the
/// server, -p the pane, -w (or a tab command) the tab, else the session; -g the global ones.
pub fn scope_from_flags(
    flags: ScopeFlags,
    found: &crate::command::Found,
    target: Option<&str>,
) -> Result<(Place, Scope), String> {
    if flags.server {
        return Ok((Place::Server, Scope::SERVER));
    }
    if flags.pane {
        return match (found.pane, target) {
            (Some(p), _) => Ok((Place::Pane(p), Scope::PANE)),
            (None, Some(t)) => Err(format!("no such pane: {t}")),
            (None, None) => Err("no current pane".to_string()),
        };
    }
    if flags.tab_command || flags.window {
        if flags.global {
            return Ok((Place::GlobalTab, Scope::TAB));
        }
        return match (found.tab_index.and(found.tab), target) {
            (Some(tab), _) => Ok((Place::Tab(tab), Scope::TAB)),
            (None, Some(t)) => Err(format!("no such window: {t}")),
            (None, None) => Err("no current window".to_string()),
        };
    }
    if flags.global {
        return Ok((Place::GlobalSession, Scope::SESSION));
    }
    match (found.session, target) {
        (Some(s), _) => Ok((Place::Session(s), Scope::SESSION)),
        (None, Some(t)) => Err(format!("no such session: {t}")),
        (None, None) => Err("no current session".to_string()),
    }
}

/// Is a value acceptable for this option (options_from_string_check): a usable shell, the
/// table's pattern, a style that parses (unless it holds a format).
fn from_string_check(entry: Option<&OptionEntry>, value: &str) -> Result<(), String> {
    let Some(entry) = entry else {
        return Ok(());
    };
    if let Some(pattern) = entry.pattern {
        if !crate::objects::fnmatch(pattern, value, false) {
            return Err(format!("value is invalid: {value}"));
        }
    }
    if entry.flags & IS_STYLE != 0 && !value.contains("#{") && !seams::style_parses(value) {
        return Err(format!("invalid style: {value}"));
    }
    Ok(())
}

/// A flag from text (options_from_string_flag): none toggles it; 1, on, yes and 0, off, no
/// (any case) set it.
fn from_string_flag(
    core: &mut crate::Core,
    place: Place,
    name: &str,
    value: Option<&str>,
) -> Result<(), String> {
    let flag = match value {
        None | Some("") => get_number(core, place, name) == 0,
        Some(v) if v == "1" || v.eq_ignore_ascii_case("on") || v.eq_ignore_ascii_case("yes") => {
            true
        }
        Some(v) if v == "0" || v.eq_ignore_ascii_case("off") || v.eq_ignore_ascii_case("no") => {
            false
        }
        Some(v) => return Err(format!("bad value: {v}")),
    };
    set_number(core, place, name, flag as i64);
    Ok(())
}

/// A choice's number (options_find_choice): the last that matches, as the C's loop leaves it.
pub fn find_choice(entry: &OptionEntry, value: &str) -> Result<i64, String> {
    entry
        .choices
        .iter()
        .rposition(|c| *c == value)
        .map(|n| n as i64)
        .ok_or_else(|| format!("unknown value: {value}"))
}

/// A choice from text (options_from_string_choice): none toggles the first two.
fn from_string_choice(
    core: &mut crate::Core,
    entry: &OptionEntry,
    place: Place,
    name: &str,
    value: Option<&str>,
) -> Result<(), String> {
    let choice = match value {
        None => {
            let choice = get_number(core, place, name);
            if choice < 2 {
                (choice == 0) as i64
            } else {
                choice
            }
        }
        Some(v) => find_choice(entry, v)?,
    };
    set_number(core, place, name, choice);
    Ok(())
}

/// Set an option from the text a person gave (options_from_string), as its type reads it.
/// No value is allowed only for a flag or choice, which it toggles.
pub fn from_string(
    core: &mut crate::Core,
    place: Place,
    entry: Option<&'static OptionEntry>,
    name: &str,
    value: Option<&str>,
    append: bool,
) -> Result<(), String> {
    let kind = match entry {
        Some(e) => {
            if value.is_none() && e.kind != OptionType::Flag && e.kind != OptionType::Choice {
                return Err("empty value".to_string());
            }
            e.kind
        }
        None => {
            if !name.starts_with('@') {
                return Err("bad option name".to_string());
            }
            OptionType::String
        }
    };
    match kind {
        OptionType::String => {
            let old = get_string(core, place, name).to_string();
            set_string(core, place, name, append, value.unwrap_or(""));
            let new = get_string(core, place, name).to_string();
            if let Err(cause) = from_string_check(entry, &new) {
                set_string(core, place, name, false, &old);
                return Err(cause);
            }
            Ok(())
        }
        OptionType::Number => {
            let e = entry.expect("a number option is the table's");
            let v = value.unwrap_or("");
            let n = strtonum(v, e.minimum, e.maximum)
                .map_err(|errstr| format!("value is {errstr}: {v}"))?;
            set_number(core, place, name, n);
            Ok(())
        }
        OptionType::Key => {
            let v = value.unwrap_or("");
            match seams::key_from_name(v) {
                Some(key) => {
                    set_number(core, place, name, key as i64);
                    Ok(())
                }
                None => Err(format!("bad key: {v}")),
            }
        }
        OptionType::Colour => {
            let v = value.unwrap_or("");
            match seams::colour_from_string(v) {
                -1 => Err(format!("bad colour: {v}")),
                n => {
                    set_number(core, place, name, n as i64);
                    Ok(())
                }
            }
        }
        OptionType::Flag => from_string_flag(core, place, name, value),
        OptionType::Choice => from_string_choice(
            core,
            entry.expect("a choice is the table's"),
            place,
            name,
            value,
        ),
        OptionType::Command => {
            let commands = seams::parse_commands(value.unwrap_or(""))?;
            set_commands(core, place, name, commands);
            Ok(())
        }
    }
}

/// OpenBSD's strtonum: a whole decimal number within [min, max], or why not ("invalid",
/// "too small", "too large").
pub fn strtonum(s: &str, min: i64, max: i64) -> Result<i64, &'static str> {
    if min > max {
        return Err("invalid");
    }
    // strtoll: leading space, a sign, digits, and nothing after.
    let t = s.trim_start_matches([' ', '\t', '\n', '\r', '\x0b', '\x0c']);
    let (neg, digits) = match t.as_bytes().first() {
        Some(b'-') => (true, &t[1..]),
        Some(b'+') => (false, &t[1..]),
        _ => (false, t),
    };
    if digits.is_empty() || !digits.bytes().all(|b| b.is_ascii_digit()) {
        return Err("invalid");
    }
    let n = match digits.parse::<i128>() {
        Ok(n) => n,
        Err(_) => return Err(if neg { "too small" } else { "too large" }),
    };
    let n = if neg { -n } else { n };
    // strtoll clamps at its range, which strtonum reports as too small or too large.
    if n < i64::MIN as i128 || n < min as i128 {
        return Err("too small");
    }
    if n > i64::MAX as i128 || n > max as i128 {
        return Err("too large");
    }
    Ok(n as i64)
}

/// Is a string option a format, so its value follows what the format reads
/// (options_is_format)?
pub fn is_format(core: &crate::Core, place: Place, name: &str) -> bool {
    get_string(core, place, name).contains("#{")
}

/// Options that only the status line, pane borders and their status lines and the terminal
/// title read, directly or through formats: user options and these. Panes read them only
/// through tab-style and tab-active-style, and in a mode.
const OUTSIDE_PANES: &[&str] = &[
    "pane-active-border-style",
    "pane-border-format",
    "pane-border-style",
    "set-titles-string",
    "status-format",
    "status-justify",
    "status-left",
    "status-left-length",
    "status-left-style",
    "status-right",
    "status-right-length",
    "status-right-style",
    "status-single-tab",
    "status-style",
    "tab-status-activity-style",
    "tab-status-bell-style",
    "tab-status-current-format",
    "tab-status-current-style",
    "tab-status-format",
    "tab-status-last-style",
    "tab-status-separator",
    "tab-status-style",
];

/// Does only what draws outside panes read this option (options_outside_panes)?
pub fn outside_panes(name: &str) -> bool {
    name.starts_with('@') || OUTSIDE_PANES.contains(&name)
}

/// Apply an option set by a command (options_push_changes): each part of the world that
/// keeps something worked out from it works it out again, then what shows it is redrawn. The
/// parts are other areas' (objects, the screen, the terminal client, the status line), so
/// they are reached through [`seams::push_changes`].
pub fn push_changes(core: &mut crate::Core, name: &str) {
    seams::push_changes(core, name, outside_panes(name));
}

/// Unset an option (options_remove_or_default): a global one returns to its default, as one
/// change; an object's own is removed; an array's item is removed.
pub fn remove_or_default(
    core: &mut crate::Core,
    place: Place,
    name: &str,
    idx: Option<u32>,
) -> Result<(), String> {
    match idx {
        None => {
            change_begin(core);
            let entry = options_at(core, place)
                .and_then(|oo| oo.get_only(name))
                .and_then(|o| o.table);
            let real = options_at(core, place)
                .and_then(|oo| oo.get_only(name))
                .map_or_else(|| name.to_string(), |o| o.name.clone());
            match entry {
                Some(entry) if place.is_global() => default(core, place, entry),
                _ => {
                    if let Some(oo) = options_at_mut(core, place) {
                        oo.remove(&real);
                    }
                }
            }
            changed(core, place, &real);
            change_end(core);
            Ok(())
        }
        Some(i) => array_set(core, place, name, i, None, false),
    }
}

/// This build's option defaults that hold text, for the check that every default reads with
/// the old names gone (options_default_text; ORD-23): each string, command or array item
/// default, named (an array's with its index), with 'c' for a command option's and 'o' for
/// the rest.
pub fn default_texts() -> Vec<(String, char, &'static str)> {
    let mut out = Vec::new();
    for entry in table::BUILTIN {
        if let Some(items) = entry.default_arr {
            for (i, item) in items.iter().enumerate() {
                out.push((format!("{}[{}]", entry.name, i), 'o', *item));
            }
            continue;
        }
        let Some(text) = entry.default_str else {
            continue;
        };
        match entry.kind {
            OptionType::String => out.push((entry.name.to_string(), 'o', text)),
            OptionType::Command => out.push((entry.name.to_string(), 'c', text)),
            _ => {}
        }
    }
    out
}

/// A string option read as a style (options_string_to_style): over the default cell, a value
/// holding a format expanded first with the tree, if one is given. None if the option isn't a
/// string or doesn't parse. The C cached the parsed style of one holding no format; parsing
/// again is the same style.
pub fn string_to_style(
    core: &crate::Core,
    place: Place,
    name: &str,
    ft: Option<&crate::format::Tree<'_>>,
) -> Option<crate::screen::Style> {
    use crate::screen::grid::DEFAULT_CELL;
    use crate::screen::Style;
    let (_, o) = get_item(core, place, name)?;
    let Value::String(s) = &o.value else {
        return None;
    };
    if !o.is_string() {
        return None;
    }
    let mut style = Style::from_cell(&DEFAULT_CELL);
    let expanded;
    let text = match ft {
        Some(ft) if s.contains("#{") => {
            expanded = ft.expand(s);
            expanded.as_str()
        }
        _ => s.as_str(),
    };
    crate::screen::style::style_parse(&mut style, &DEFAULT_CELL, text).ok()?;
    Some(style)
}

/// Make an empty option of the table's at a place, replacing any there (options_empty): an
/// array option set item by item starts so.
pub fn empty(core: &mut crate::Core, place: Place, entry: &'static OptionEntry) {
    if let Some(oo) = options_at_mut(core, place) {
        oo.empty(entry);
    }
}

/// An option's own value at a place, typed as the table says (option_typed): a number option
/// as a number, a flag as a flag, the rest as text (a flag-less choice by its name, an array
/// whole). None when the place holds none of its own.
pub fn typed(core: &crate::Core, place: Place, name: &str) -> Option<crate::format::Typed> {
    use crate::format::Typed;
    let o = options_at(core, place)?.get_only(name)?;
    let n = match o.value {
        Value::Number(n) => n,
        _ => 0,
    };
    Some(match o.table.map(|t| t.kind) {
        Some(OptionType::Number) if !o.is_array() => Typed::Number(Some(n)),
        Some(OptionType::Flag) if !o.is_array() => Typed::Flag(Some(n != 0)),
        _ => Typed::Text(Some(to_string(o, None, false))),
    })
}
