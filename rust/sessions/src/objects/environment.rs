//! The environment (environ.c): global and per session; what a started program gets.

use std::collections::BTreeMap;

#[derive(Default, Clone)]
pub struct Environment {
    /// None is a variable removed (`-r`), kept so it is removed from what a program gets.
    pub vars: BTreeMap<String, Option<String>>,
}
