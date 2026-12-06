//! A tab (tmux's struct window, window.c): its panes, layout, active pane, size, options.

use crate::ids::*;

pub struct Tab {
    pub id: TabId,
    pub name: String,
    pub panes: Vec<PaneId>,
    pub active: Option<PaneId>,
    pub layout: super::layout::LayoutCell,
    pub sx: u32,
    pub sy: u32,
    pub options: crate::options::Options,
    pub zoomed: bool,
}
