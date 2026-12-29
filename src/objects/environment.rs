//! The environment (environ.c): global and per session, and what a started program gets.
//!
//! Names compare without case on Windows, as the system does: its "Path" is the PATH the
//! world looks for, and a separate "PATH" left panes with an empty one. A variable removed
//! with `-r` is kept with no value, so it is removed from what a program gets.

use crate::core::Core;
use crate::ids::SessionId;
use std::cmp::Ordering;
use std::collections::BTreeMap;

/// ENVIRON_HIDDEN: kept, shown by `environment show -h`, never given to a program.
pub const HIDDEN: u32 = 0x1;

/// A variable's name, ordered as environ_cmp orders them.
#[derive(Clone, Debug, Eq)]
pub struct Name(pub String);

impl Name {
    fn key(&self) -> std::borrow::Cow<'_, str> {
        if cfg!(windows) {
            std::borrow::Cow::Owned(self.0.to_ascii_lowercase())
        } else {
            std::borrow::Cow::Borrowed(&self.0)
        }
    }
}
impl PartialEq for Name {
    fn eq(&self, other: &Self) -> bool {
        self.cmp(other) == Ordering::Equal
    }
}
impl PartialOrd for Name {
    fn partial_cmp(&self, other: &Self) -> Option<Ordering> {
        Some(self.cmp(other))
    }
}
impl Ord for Name {
    fn cmp(&self, other: &Self) -> Ordering {
        // _stricmp folds to lower case; strcmp compares bytes.
        self.key().as_bytes().cmp(other.key().as_bytes())
    }
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Entry {
    /// The name as first set (a later set with other case keeps it, as the C's tree did).
    pub name: String,
    /// None: removed (`-r`).
    pub value: Option<String>,
    pub flags: u32,
}

#[derive(Default, Clone, Debug)]
pub struct Environment {
    vars: BTreeMap<Name, Entry>,
}

/// How environ_change changes a variable.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Change {
    /// To a value, with flags.
    Set,
    /// `-u`: gone from the environment.
    Unset,
    /// `-r`: removed from what programs get.
    Remove,
}

/// Which of the world's environments a change is to.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Which {
    Global,
    Session(SessionId),
}

impl Environment {
    pub fn new() -> Self {
        Self::default()
    }

    /// Every entry in name order (environ_first/environ_next).
    pub fn iter(&self) -> impl Iterator<Item = &Entry> {
        self.vars.values()
    }

    pub fn len(&self) -> usize {
        self.vars.len()
    }
    pub fn is_empty(&self) -> bool {
        self.vars.is_empty()
    }

    /// environ_find.
    pub fn find(&self, name: &str) -> Option<&Entry> {
        self.vars.get(&Name(name.to_string()))
    }

    /// environ_set.
    pub fn set(&mut self, name: &str, flags: u32, value: &str) {
        match self.vars.get_mut(&Name(name.to_string())) {
            Some(e) => {
                e.flags = flags;
                e.value = Some(value.to_string());
            }
            None => {
                self.vars.insert(
                    Name(name.to_string()),
                    Entry {
                        name: name.to_string(),
                        value: Some(value.to_string()),
                        flags,
                    },
                );
            }
        }
    }

    /// environ_clear: the variable stays, with no value (`-r`). A new one gets no flags; an
    /// existing one keeps its flags.
    pub fn clear(&mut self, name: &str) {
        match self.vars.get_mut(&Name(name.to_string())) {
            Some(e) => e.value = None,
            None => {
                self.vars.insert(
                    Name(name.to_string()),
                    Entry {
                        name: name.to_string(),
                        value: None,
                        flags: 0,
                    },
                );
            }
        }
    }

    /// environ_put: from NAME=VALUE; nothing without an `=`.
    pub fn put(&mut self, var: &str, flags: u32) {
        if let Some((name, value)) = var.split_once('=') {
            self.set(name, flags, value);
        }
    }

    /// environ_unset.
    pub fn unset(&mut self, name: &str) {
        self.vars.remove(&Name(name.to_string()));
    }

    /// environ_copy: every entry of self into dst, a removed one removed there.
    pub fn copy_into(&self, dst: &mut Environment) {
        for e in self.vars.values() {
            match &e.value {
                None => dst.clear(&e.name),
                Some(v) => dst.set(&e.name, e.flags, v),
            }
        }
    }

    /// What a program started from this environment has for `name` (environ_visible_copy):
    /// none if absent, removed or hidden.
    pub fn visible(&self, name: &str) -> Option<String> {
        let e = self.find(name)?;
        if e.flags & HIDDEN != 0 {
            return None;
        }
        e.value.clone()
    }

    /// What a started program gets (environ_push's set): every variable with a value and a
    /// name, not hidden.
    pub fn for_program(&self) -> BTreeMap<String, String> {
        self.vars
            .values()
            .filter(|e| !e.name.is_empty() && e.flags & HIDDEN == 0)
            .filter_map(|e| e.value.as_ref().map(|v| (e.name.clone(), v.clone())))
            .collect()
    }

    /// environ_log: each variable with a value, prefixed.
    pub fn log(&self, prefix: &str) {
        for e in self.vars.values() {
            if let Some(v) = &e.value {
                if !e.name.is_empty() {
                    crate::objects::log_debug(&format!("{prefix}{}={v}", e.name));
                }
            }
        }
    }
}

/// The environment `which` names, if it still exists.
pub fn get(core: &Core, which: Which) -> Option<&Environment> {
    match which {
        Which::Global => Some(&core.environment),
        Which::Session(s) => core.sessions.get(&s).map(|s| &s.environment),
    }
}

fn get_mut(core: &mut Core, which: Which) -> Option<&mut Environment> {
    match which {
        Which::Global => Some(&mut core.environment),
        Which::Session(s) => core.sessions.get_mut(&s).map(|s| &mut s.environment),
    }
}

/// The one way the world's environments change (environ_change; kb
/// ordos-environment-changed-event): environment set, a client's update-environment and a
/// config file's VAR=value all come here. When what a program would start with for `name`
/// differs after, EnvironmentChanged is raised (requests tells every subscribed role). A set
/// to the value it had and a hidden variable tell nothing; nor does anything before the
/// startup config has finished, whose assignments are the starting environment.
pub fn change(
    core: &mut Core,
    which: Which,
    name: &str,
    how: Change,
    flags: u32,
    value: Option<&str>,
) {
    let Some(env) = get_mut(core, which) else {
        return;
    };
    let before = env.visible(name);
    match how {
        Change::Set => env.set(name, flags, value.unwrap_or("")),
        Change::Unset => env.unset(name),
        Change::Remove => env.clear(name),
    }
    let after = env.visible(name);
    if !crate::objects::config_finished(core) {
        return;
    }
    if before != after {
        let session = match which {
            Which::Global => None,
            Which::Session(s) => Some(s),
        };
        core.raise(crate::events::Event::EnvironmentChanged {
            session,
            name: name.to_string(),
            value: after,
        });
    }
}

/// environ_change of a NAME=VALUE string (a config file's assignment).
pub fn change_put(core: &mut Core, which: Which, var: &str, flags: u32) {
    if let Some((name, value)) = var.split_once('=') {
        change(core, which, name, Change::Set, flags, Some(value));
    }
}

/// environ_update: the variables `update-environment` names, from a client's environment
/// into one of the world's. A pattern nothing in `src` matches removes that name.
pub fn update(core: &mut Core, patterns: &[String], src: &Environment, dst: Which) {
    for pattern in patterns {
        let mut found = false;
        let matched: Vec<(String, Option<String>)> = src
            .iter()
            .filter(|e| crate::objects::fnmatch(pattern, &e.name, false))
            .map(|e| (e.name.clone(), e.value.clone()))
            .collect();
        for (name, value) in matched {
            change(
                core,
                dst,
                &name,
                Change::Set,
                0,
                Some(value.as_deref().unwrap_or("")),
            );
            found = true;
        }
        if !found {
            change(core, dst, pattern, Change::Remove, 0, None);
        }
    }
}

/// A program's environment from the world (environ_for_session): the global one, then the
/// session's, then TERM and its kind unless `no_term`, then ORDOS (where the world is, which
/// session) and ORDOS_ENVIRONMENT (the number of the last change, to subscribe after).
pub fn for_session(core: &Core, session: Option<SessionId>, no_term: bool) -> Environment {
    let mut env = Environment::new();
    core.environment.copy_into(&mut env);
    let s = session.and_then(|s| core.sessions.get(&s));
    if let Some(s) = s {
        s.environment.copy_into(&mut env);
    }

    if !no_term {
        let term = crate::objects::opts::server_string(core, "default-terminal");
        env.set("TERM", 0, &term);
        env.set("TERM_PROGRAM", 0, "ordos");
        env.set("TERM_PROGRAM_VERSION", 0, &crate::objects::needs::version());
        env.set("COLORTERM", 0, "truecolor");
    }

    let idx: i64 = s.map_or(-1, |s| s.id.0 as i64);
    env.set(
        "ORDOS",
        0,
        &format!(
            "{},{},{}",
            crate::objects::needs::socket_path(core),
            std::process::id(),
            idx
        ),
    );
    env.set(
        "ORDOS_ENVIRONMENT",
        0,
        &crate::objects::State::environment_number(core).to_string(),
    );
    env
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn set_clear_unset() {
        let mut e = Environment::new();
        e.set("A", 0, "1");
        assert_eq!(e.find("A").unwrap().value.as_deref(), Some("1"));
        e.clear("A");
        assert!(e.find("A").unwrap().value.is_none());
        assert!(e.visible("A").is_none());
        e.unset("A");
        assert!(e.find("A").is_none());
        e.clear("B");
        assert_eq!(e.find("B").unwrap().flags, 0);
    }

    #[test]
    fn put_needs_equals() {
        let mut e = Environment::new();
        e.put("NOEQ", 0);
        assert!(e.is_empty());
        e.put("X=a=b", 0);
        assert_eq!(e.find("X").unwrap().value.as_deref(), Some("a=b"));
    }

    #[test]
    fn hidden_is_not_given() {
        let mut e = Environment::new();
        e.set("H", HIDDEN, "secret");
        e.set("V", 0, "shown");
        e.clear("R");
        assert!(e.visible("H").is_none());
        let p = e.for_program();
        assert_eq!(p.len(), 1);
        assert_eq!(p["V"], "shown");
    }

    #[test]
    fn copy_removes_removed() {
        let mut a = Environment::new();
        a.clear("GONE");
        a.set("NEW", 0, "n");
        let mut b = Environment::new();
        b.set("GONE", 0, "was");
        a.copy_into(&mut b);
        assert!(b.find("GONE").unwrap().value.is_none());
        assert_eq!(b.visible("NEW").as_deref(), Some("n"));
    }

    #[cfg(windows)]
    #[test]
    fn names_ignore_case_on_windows() {
        let mut e = Environment::new();
        e.set("Path", 0, "a");
        e.set("PATH", 0, "b");
        assert_eq!(e.len(), 1);
        assert_eq!(e.find("path").unwrap().value.as_deref(), Some("b"));
        assert_eq!(e.find("PATH").unwrap().name, "Path");
    }
}
