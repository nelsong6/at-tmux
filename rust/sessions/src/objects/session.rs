//! A session (struct session, session.c): its tabs by index (winlinks), current and last,
//! options, environment, group.

use crate::ids::*;
use std::collections::BTreeMap;

pub struct Session {
    pub id: SessionId,
    pub name: String,
    pub cwd: std::path::PathBuf,
    /// Index to tab: tmux's winlinks.
    pub tabs: BTreeMap<u32, TabId>,
    pub current: Option<u32>,
    pub last: Vec<u32>,
    pub options: crate::options::Options,
    pub environment: super::Environment,
    pub created: std::time::SystemTime,
    pub attached: u32,
}
