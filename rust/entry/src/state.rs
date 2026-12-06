//! The live state the handlers read, in one place: what tmux's formats (`#{mouse_any_flag}`,
//! `#{pane_in_mode}`, `#{alternate_on}`, `#{tab_panes}`, `#{@claude-session}`, ...) gave the
//! scripted bindings. When S3's object model replaces the skeleton's, only this file follows it.

use ordos_sessions::command::queue::Item;
use ordos_sessions::options::OptionValue;
use ordos_sessions::{Core, PaneId, TabId};

/// draw.h's mouse modes.
pub const MODE_MOUSE_STANDARD: u32 = 0x20;
pub const MODE_MOUSE_BUTTON: u32 = 0x40;
pub const MODE_MOUSE_ALL: u32 = 0x1000;
pub const ALL_MOUSE_MODES: u32 = MODE_MOUSE_STANDARD | MODE_MOUSE_BUTTON | MODE_MOUSE_ALL;

/// The pane a mouse event is over (the `=` target), else the item's current pane.
pub fn event_pane(item: &Item) -> Option<PaneId> {
    item.event
        .as_ref()
        .and_then(|e| e.mouse)
        .and_then(|m| m.pane)
        .or(item.target.pane)
        .or(item.current.pane)
}

/// The pane the item acts on: its target, else its current pane.
pub fn item_pane(item: &Item) -> Option<PaneId> {
    item.target.pane.or(item.current.pane)
}

pub fn item_tab(core: &Core, item: &Item) -> Option<TabId> {
    item.target
        .tab
        .or(item.current.tab)
        .or_else(|| item_pane(item).and_then(|p| core.pane(p)).map(|p| p.tab))
}

fn mode(core: &Core, pane: PaneId) -> u32 {
    core.pane(pane).map(|p| p.screen.mode).unwrap_or(0)
}

/// `#{mouse_any_flag}`: the pane's program asked for the mouse.
pub fn mouse_any(core: &Core, pane: PaneId) -> bool {
    mode(core, pane) & ALL_MOUSE_MODES != 0
}

/// `#{mouse_button_flag}`: it asked for drags (1002).
pub fn mouse_button(core: &Core, pane: PaneId) -> bool {
    mode(core, pane) & MODE_MOUSE_BUTTON != 0
}

/// `#{mouse_all_flag}`: it asked for every motion (1003).
pub fn mouse_all(core: &Core, pane: PaneId) -> bool {
    mode(core, pane) & MODE_MOUSE_ALL != 0
}

/// `#{pane_in_mode}`: a mode (copy mode, the clock) is over the pane.
pub fn in_mode(core: &Core, pane: PaneId) -> bool {
    core.pane(pane).is_some_and(|p| !p.modes.is_empty())
}

/// `#{m/r:(copy|view)-mode,#{pane_mode}}`: the mode over the pane is copy or view mode.
pub fn in_copy_mode(core: &Core, pane: PaneId) -> bool {
    core.pane(pane)
        .and_then(|p| p.modes.first())
        .is_some_and(|m| matches!(m.name(), "copy-mode" | "view-mode"))
}

/// `#{alternate_on}`: the program is on the alternate screen.
pub fn alternate_on(core: &Core, pane: PaneId) -> bool {
    core.pane(pane).is_some_and(|p| p.base.saved_grid.is_some())
}

/// `#{tab_panes}`
pub fn tab_panes(core: &Core, tab: TabId) -> usize {
    core.tab(tab).map(|t| t.panes.len()).unwrap_or(0)
}

/// A user option as a pane reads it: the pane's, its tab's, then the global tab options
/// (`#{@claude-session}` in a pane's context).
pub fn user_option(core: &Core, pane: PaneId, name: &str) -> Option<String> {
    let p = core.pane(pane)?;
    let found = p
        .options
        .values
        .get(name)
        .or_else(|| core.tab(p.tab).and_then(|t| t.options.values.get(name)))
        .or_else(|| core.global_tab_options.values.get(name));
    match found {
        Some(OptionValue::String(s)) if !s.is_empty() => Some(s.clone()),
        _ => None,
    }
}

/// The program running in a pane (`#{pane_current_command}`).
pub fn current_command(core: &Core, pane: PaneId) -> String {
    todo!("S3: names.c's pane command, from the platform's process names")
}

/// The word, line and link under the mouse (`#{mouse_word}`, `#{mouse_line}`,
/// `#{mouse_hyperlink}`), for the pane menu.
pub fn mouse_word(core: &Core, item: &Item) -> Option<String> {
    todo!("S1/S8a: the grid reader's word at the mouse")
}
pub fn mouse_line(core: &Core, item: &Item) -> Option<String> {
    todo!("S1/S8a")
}
pub fn mouse_hyperlink(core: &Core, item: &Item) -> Option<String> {
    todo!("S1")
}

/// This world is the person's own `at` world (at-defaults' AT_SERVER: the socket's label ends
/// in `-at`, or is `at` on Unix), not a throwaway or test world.
pub fn is_at_world(core: &Core) -> bool {
    todo!("S6: the server's label")
}
