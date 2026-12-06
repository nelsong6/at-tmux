//! A session (struct session, session.c): its tabs by index (winlinks), the current one and
//! the stack of last ones, options, environment, group.

use crate::ids::*;
use std::collections::BTreeMap;
use std::time::SystemTime;

/// A winlink's flags (WINLINK_*).
pub const WINLINK_BELL: u32 = 0x1;
pub const WINLINK_ACTIVITY: u32 = 0x2;
pub const WINLINK_SILENCE: u32 = 0x4;
pub const WINLINK_ALERTFLAGS: u32 = WINLINK_BELL | WINLINK_ACTIVITY | WINLINK_SILENCE;
/// It is on its session's last-tab stack.
pub const WINLINK_VISITED: u32 = 0x8;

/// A session's flags (SESSION_*).
pub const SESSION_ALERTED: u32 = 0x1;
pub const SESSION_CLOSING: u32 = 0x2;
/// new-session -H: left out of the sessions row.
pub const SESSION_HIDDEN: u32 = 0x4;

/// A tab in a session at an index (struct winlink). Its session and index are where it is
/// kept: a winlink is named by (session, index).
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Winlink {
    pub tab: TabId,
    pub flags: u32,
}

pub struct Session {
    pub id: SessionId,
    /// Its place in the sessions row.
    pub order: u32,
    pub name: String,
    pub cwd: String,
    pub created: SystemTime,
    pub last_attached: SystemTime,
    pub activity: SystemTime,
    pub last_activity: SystemTime,
    /// Index to winlink: tmux's winlinks tree.
    pub tabs: BTreeMap<u32, Winlink>,
    /// The current winlink's index (curw); None only while it is being made or destroyed.
    pub current: Option<u32>,
    /// The last-tab stack, most recent first (lastw).
    pub last: Vec<u32>,
    pub statusat: i32,
    pub statuslines: u32,
    pub options: crate::options::Options,
    pub flags: u32,
    pub attached: u32,
    /// The terminal's control characters it was made with (Unix: termios c_cc), copied into
    /// each pane's terminal.
    pub tio: Option<Vec<u8>>,
    pub environment: super::Environment,
}

impl Session {
    pub fn winlink(&self, idx: u32) -> Option<&Winlink> {
        self.tabs.get(&idx)
    }
    pub fn winlink_mut(&mut self, idx: u32) -> Option<&mut Winlink> {
        self.tabs.get_mut(&idx)
    }
    /// The current tab.
    pub fn current_tab(&self) -> Option<TabId> {
        self.current.and_then(|i| self.tabs.get(&i)).map(|wl| wl.tab)
    }
    pub fn hidden(&self) -> bool {
        self.flags & SESSION_HIDDEN != 0
    }
}

/// lock-after-time passed (session_lock_timer).
pub fn lock_timer(core: &mut crate::Core, session: SessionId) {
    todo!("S3: session_lock_timer")
}
