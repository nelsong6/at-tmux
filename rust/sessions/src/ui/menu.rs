//! Menus (menu.c): a list of entries drawn over a client, each with a label, a key and an
//! action. A built-in menu is built in code from live state (entry's handlers); `menu open`
//! builds one from its typed items.

use crate::keys::bindings::Action;

pub struct MenuEntry {
    /// The label; empty for a separator.
    pub label: String,
    pub key: Option<String>,
    /// None for a separator or a label shown disabled.
    pub action: Option<Action>,
}

/// Where a menu opens (menu open's -x and -y): at the mouse, the pane, the tab's place on
/// the status bar, the centre, or a cell.
#[derive(Clone, Copy, Debug)]
pub enum Place {
    Mouse,
    Pane,
    StatusTab,
    Centre,
    At(u32, u32),
}

/// Opens `entries` on the item's client, over its target pane, titled `title`.
pub fn open(
    core: &mut crate::Core,
    item: &crate::command::queue::Item,
    title: &str,
    x: Place,
    y: Place,
    entries: Vec<MenuEntry>,
) -> crate::command::CmdResult {
    todo!("S8b: menu_display with typed entries")
}
