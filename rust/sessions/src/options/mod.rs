//! Options (S4): options.c and options-table.c. Each object holds its own; the tables say each
//! option's type, scope and default. at-defaults' values are defaults in the table, so
//! `option set -u` returns to them.

use std::collections::BTreeMap;

#[derive(Clone, Debug)]
pub enum OptionValue {
    String(String),
    Number(i64),
    Flag(bool),
    Choice(u32),
    Colour(i32),
    Style(String),
    Array(BTreeMap<u32, String>),
    /// A key binding's or hook's action.
    Action(String),
}

#[derive(Default, Clone)]
pub struct Options {
    pub values: BTreeMap<String, OptionValue>,
}

pub struct OptionEntry {
    pub name: &'static str,
    pub scope: Scope,
    pub default: &'static str,
    pub text: &'static str,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Scope {
    Server,
    Session,
    Tab,
    Pane,
}
