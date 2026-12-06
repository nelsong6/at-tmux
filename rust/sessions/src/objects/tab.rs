//! A tab (tmux's struct window, window.c): its panes in order, the active one and the stack of
//! last ones, its layout, size, options, and the winlinks that show it.

use crate::ids::*;
use std::time::{Instant, SystemTime};

/// A tab's flags (WINDOW_*).
pub const TAB_BELL: u32 = 0x1;
pub const TAB_ACTIVITY: u32 = 0x2;
pub const TAB_SILENCE: u32 = 0x4;
pub const TAB_ZOOMED: u32 = 0x8;
pub const TAB_WASZOOMED: u32 = 0x10;
pub const TAB_RESIZE: u32 = 0x20;
pub const TAB_KEEPALIVE: u32 = 0x40;
pub const TAB_ALERTFLAGS: u32 = TAB_BELL | TAB_ACTIVITY | TAB_SILENCE;

/// tab-size's values (WINDOW_SIZE_*).
pub const SIZE_LARGEST: i64 = 0;
pub const SIZE_SMALLEST: i64 = 1;
pub const SIZE_MANUAL: i64 = 2;
pub const SIZE_LATEST: i64 = 3;

/// pane-border-status's values.
pub const PANE_STATUS_OFF: i64 = 0;
pub const PANE_STATUS_TOP: i64 = 1;
pub const PANE_STATUS_BOTTOM: i64 = 2;

/// pane-scrollbars and its position.
pub const PANE_SCROLLBARS_OFF: i64 = 0;
pub const PANE_SCROLLBARS_MODAL: i64 = 1;
pub const PANE_SCROLLBARS_ALWAYS: i64 = 2;
pub const PANE_SCROLLBARS_RIGHT: i64 = 0;
pub const PANE_SCROLLBARS_LEFT: i64 = 1;

/// A tab's size bounds and default cell size (tmux.h).
pub const WINDOW_MINIMUM: u32 = 1;
pub const WINDOW_MAXIMUM: u32 = 10_000;
pub const PANE_MINIMUM: u32 = 1;
pub const DEFAULT_XPIXEL: u32 = 16;
pub const DEFAULT_YPIXEL: u32 = 32;

pub struct Tab {
    pub id: TabId,
    pub name: String,
    /// When it was last named automatically (name_time).
    pub name_time: Option<Instant>,
    pub created: SystemTime,
    pub activity: SystemTime,
    pub active: Option<PaneId>,
    /// The last-pane stack, most recent first.
    pub last_panes: Vec<PaneId>,
    /// Its panes in order.
    pub panes: Vec<PaneId>,
    /// layout-set's last arrangement, -1 for none.
    pub last_layout: i32,
    pub layout: super::layout::Layout,
    pub old_layout: Option<String>,
    pub sx: u32,
    pub sy: u32,
    pub manual_sx: u32,
    pub manual_sy: u32,
    pub xpixel: u32,
    pub ypixel: u32,
    pub new_sx: u32,
    pub new_sy: u32,
    pub new_xpixel: u32,
    pub new_ypixel: u32,
    /// session-set.c's line for it.
    pub session_set_line: Option<String>,
    /// fill-character when valid and one cell wide.
    pub fill_character: Option<String>,
    pub flags: u32,
    pub alerts_queued: bool,
    pub options: crate::options::Options,
    /// Winlinks and holds (window_add_ref); it is destroyed when they reach none.
    pub references: u32,
    /// The winlinks showing it, in the order they were made: (session, index).
    pub winlinks: Vec<(SessionId, u32)>,
    /// The client that last used it (tab-size latest).
    pub latest: Option<ClientId>,
}

impl Tab {
    pub fn zoomed(&self) -> bool {
        self.flags & TAB_ZOOMED != 0
    }
}
