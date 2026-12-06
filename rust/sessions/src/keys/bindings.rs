//! Key tables (key-bindings.c): root, prefix, copy-mode, ... Each binding's action is a typed
//! request or a compiled handler, with its note; the defaults are built in code (no text).

use std::collections::BTreeMap;

#[derive(Clone, Debug)]
pub enum Action {
    Request(super::super::command::Request),
    Handler(&'static str),
    /// Several, in order, as one (a menu entry that leaves copy mode and types a word).
    Sequence(Vec<Action>),
}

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
