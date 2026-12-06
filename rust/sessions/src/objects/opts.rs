//! Option reads with tmux's parent chain, until S4's options module gives its own (the hub
//! agreed): a pane's options fall back to its tab's, then the global tab options; a session's
//! to the global session options; the server's are the global ones. Values are read from
//! `Options.values` as S4 stores them.

use crate::core::Core;
use crate::ids::*;
use crate::options::{OptionValue, Options};

fn number_of(v: &OptionValue) -> Option<i64> {
    match v {
        OptionValue::Number(n) => Some(*n),
        OptionValue::Flag(b) => Some(*b as i64),
        OptionValue::Choice(c) => Some(*c as i64),
        OptionValue::Colour(c) => Some(*c as i64),
        _ => None,
    }
}

fn string_of(v: &OptionValue) -> Option<String> {
    match v {
        OptionValue::String(s) | OptionValue::Style(s) | OptionValue::Action(s) => Some(s.clone()),
        OptionValue::Number(n) => Some(n.to_string()),
        OptionValue::Flag(b) => Some(if *b { "on" } else { "off" }.into()),
        OptionValue::Choice(c) => Some(c.to_string()),
        OptionValue::Colour(c) => Some(c.to_string()),
        OptionValue::Array(_) => None,
    }
}

/// The first of `chain` holding `name` (options_get with its parents).
fn find<'a>(chain: &[&'a Options], name: &str) -> Option<&'a OptionValue> {
    chain.iter().find_map(|o| o.values.get(name))
}

fn pane_chain<'a>(core: &'a Core, pane: PaneId) -> Vec<&'a Options> {
    let mut chain = Vec::with_capacity(3);
    if let Some(p) = core.panes.get(&pane) {
        chain.push(&p.options);
        if let Some(t) = core.tabs.get(&p.tab) {
            chain.push(&t.options);
        }
    }
    chain.push(&core.global_tab_options);
    chain
}

fn tab_chain(core: &Core, tab: TabId) -> Vec<&Options> {
    let mut chain = Vec::with_capacity(2);
    if let Some(t) = core.tabs.get(&tab) {
        chain.push(&t.options);
    }
    chain.push(&core.global_tab_options);
    chain
}

fn session_chain(core: &Core, session: Option<SessionId>) -> Vec<&Options> {
    let mut chain = Vec::with_capacity(2);
    if let Some(s) = session.and_then(|s| core.sessions.get(&s)) {
        chain.push(&s.options);
    }
    chain.push(&core.global_session_options);
    chain
}

pub fn server_number(core: &Core, name: &str) -> i64 {
    core.global_options.values.get(name).and_then(number_of).unwrap_or(0)
}
pub fn server_string(core: &Core, name: &str) -> String {
    core.global_options.values.get(name).and_then(string_of).unwrap_or_default()
}

/// A session's option; None reads the global session options (global_s_options).
pub fn session_number(core: &Core, session: Option<SessionId>, name: &str) -> i64 {
    find(&session_chain(core, session), name).and_then(number_of).unwrap_or(0)
}
pub fn session_string(core: &Core, session: Option<SessionId>, name: &str) -> String {
    find(&session_chain(core, session), name).and_then(string_of).unwrap_or_default()
}

pub fn tab_number(core: &Core, tab: TabId, name: &str) -> i64 {
    find(&tab_chain(core, tab), name).and_then(number_of).unwrap_or(0)
}
pub fn tab_string(core: &Core, tab: TabId, name: &str) -> String {
    find(&tab_chain(core, tab), name).and_then(string_of).unwrap_or_default()
}
/// The global tab options alone (global_w_options).
pub fn global_tab_number(core: &Core, name: &str) -> i64 {
    core.global_tab_options.values.get(name).and_then(number_of).unwrap_or(0)
}

pub fn pane_number(core: &Core, pane: PaneId, name: &str) -> i64 {
    find(&pane_chain(core, pane), name).and_then(number_of).unwrap_or(0)
}
pub fn pane_string(core: &Core, pane: PaneId, name: &str) -> String {
    find(&pane_chain(core, pane), name).and_then(string_of).unwrap_or_default()
}

/// A session's array option's items in order (update-environment).
pub fn session_array(core: &Core, session: Option<SessionId>, name: &str) -> Vec<String> {
    match find(&session_chain(core, session), name) {
        Some(OptionValue::Array(a)) => a.values().cloned().collect(),
        _ => Vec::new(),
    }
}

/// options_set_number on an object's own options.
pub fn set_number(options: &mut Options, name: &str, value: i64) {
    let v = match options.values.get(name) {
        Some(OptionValue::Flag(_)) => OptionValue::Flag(value != 0),
        Some(OptionValue::Choice(_)) => OptionValue::Choice(value as u32),
        _ => OptionValue::Number(value),
    };
    options.values.insert(name.to_string(), v);
}

/// Whether an object's own options hold `name` (options_get_only).
pub fn has_own(options: &Options, name: &str) -> bool {
    options.values.contains_key(name)
}
