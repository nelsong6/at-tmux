//! S3's option reads, each S4's options API at the place tmux read it (options_get_number on
//! a pane's, tab's, session's or the global options; missing or wrong-typed is fatal there,
//! as in C).

use crate::core::Core;
use crate::ids::*;
use crate::options::{self, Place, Value};

fn session_place(session: Option<SessionId>) -> Place {
    match session {
        Some(s) => Place::Session(s),
        None => Place::GlobalSession,
    }
}

pub fn server_number(core: &Core, name: &str) -> i64 {
    options::get_number(core, Place::Server, name)
}
pub fn server_string(core: &Core, name: &str) -> String {
    options::get_string(core, Place::Server, name).to_string()
}

/// A session's option; None reads the global session options (global_s_options).
pub fn session_number(core: &Core, session: Option<SessionId>, name: &str) -> i64 {
    options::get_number(core, session_place(session), name)
}
pub fn session_string(core: &Core, session: Option<SessionId>, name: &str) -> String {
    options::get_string(core, session_place(session), name).to_string()
}

pub fn tab_number(core: &Core, tab: TabId, name: &str) -> i64 {
    options::get_number(core, Place::Tab(tab), name)
}
pub fn tab_string(core: &Core, tab: TabId, name: &str) -> String {
    options::get_string(core, Place::Tab(tab), name).to_string()
}
/// The global tab options alone (global_w_options).
pub fn global_tab_number(core: &Core, name: &str) -> i64 {
    options::get_number(core, Place::GlobalTab, name)
}

pub fn pane_number(core: &Core, pane: PaneId, name: &str) -> i64 {
    options::get_number(core, Place::Pane(pane), name)
}
pub fn pane_string(core: &Core, pane: PaneId, name: &str) -> String {
    options::get_string(core, Place::Pane(pane), name).to_string()
}

/// A session's array option's items in order (update-environment); none if it has none.
pub fn session_array(core: &Core, session: Option<SessionId>, name: &str) -> Vec<String> {
    match options::get_item(core, session_place(session), name) {
        Some((_, item)) => match &item.value {
            Value::Array(a) => a
                .values()
                .filter_map(|v| match v {
                    Value::String(s) => Some(s.clone()),
                    _ => None,
                })
                .collect(),
            _ => Vec::new(),
        },
        None => Vec::new(),
    }
}

/// options_set_number on a tab's own options.
pub fn set_tab_number(core: &mut Core, tab: TabId, name: &str, value: i64) {
    options::set_number(core, Place::Tab(tab), name, value);
}

/// Whether an object's own options hold `name` (options_get_only).
pub fn has_own(core: &Core, place: Place, name: &str) -> bool {
    options::options_at(core, place).is_some_and(|o| o.get_only(name).is_some())
}
