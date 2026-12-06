//! The live state the handlers read, in one place: what tmux's formats (`#{mouse_any_flag}`,
//! `#{pane_in_mode}`, `#{alternate_on}`, `#{tab_panes}`, `#{@claude-session}`, ...) gave the
//! scripted bindings. When S3's object model replaces the skeleton's, only this file follows it.

use ordos_sessions::command::queue::Item;
use ordos_sessions::options::{self, Place, Value};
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
    core.pane(pane).map(|p| p.base.mode).unwrap_or(0)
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
    match options::get_item(core, Place::Pane(pane), name) {
        Some((_, item)) => match &item.value {
            Value::String(s) if !s.is_empty() => Some(s.clone()),
            _ => None,
        },
        None => None,
    }
}

/// A global option's text (the server's, or the global session or tab ones), if set.
pub fn global_string(core: &Core, place: Place, name: &str) -> Option<String> {
    match options::get_item(core, place, name) {
        Some((_, item)) => match &item.value {
            Value::String(s) => Some(s.clone()),
            _ => None,
        },
        None => None,
    }
}

/// Whether an array option holds anything (`#{pane-hidden-text}` not empty).
pub fn array_has_items(core: &Core, place: Place, name: &str) -> bool {
    matches!(
        options::get_item(core, place, name),
        Some((_, item)) if matches!(&item.value, Value::Array(a) if !a.is_empty())
    )
}

/// The program running in a pane (`#{pane_current_command}`).
pub fn current_command(core: &Core, pane: PaneId) -> String {
    core.pane(pane)
        .and_then(|p| p.pty.as_ref())
        .and_then(|t| t.current_command())
        .unwrap_or_default()
}

/// The word, line and link under the mouse (`#{mouse_word}`, `#{mouse_line}`,
/// `#{mouse_hyperlink}`), for the pane menu.
pub fn mouse_word(core: &Core, item: &Item) -> Option<String> {
    mouse_text(core, item, ordos_sessions::format::seams::MouseText::Word)
}
pub fn mouse_line(core: &Core, item: &Item) -> Option<String> {
    mouse_text(core, item, ordos_sessions::format::seams::MouseText::Line)
}
pub fn mouse_hyperlink(core: &Core, item: &Item) -> Option<String> {
    mouse_text(core, item, ordos_sessions::format::seams::MouseText::Hyperlink)
}
/// The text under the event's mouse, as #{mouse_word}, #{mouse_line} and #{mouse_hyperlink}
/// read it (copy mode's view, else the pane's own screen).
fn mouse_text(core: &Core, item: &Item, what: ordos_sessions::format::seams::MouseText) -> Option<String> {
    let m = item.event.as_ref()?.mouse?;
    let pane = event_pane(item)?;
    let (x, y) = ordos_sessions::command::mouse_at(core, pane, &m, false)?;
    let text = ordos_sessions::format::seams::text_at(core, pane, x, y, what)?;
    (!text.is_empty()).then_some(text)
}

/// This world is the person's own `at` world (at-defaults' AT_SERVER: the socket's label ends
/// in `-at`, or is `at` on Unix), not a throwaway or test world.
pub fn is_at_world(core: &Core) -> bool {
    let label = &core.server.socket_path;
    label.ends_with("-at") || (cfg!(unix) && label.ends_with("/at"))
}

/// The marked pane (server.c's marked_pane).
pub fn marked_pane(core: &Core) -> Option<PaneId> {
    let m = core.server.marked?;
    core.pane(m.pane).map(|_| m.pane)
}

/// `#{pane_index}`: the pane's place in its tab, from pane-base-index.
pub fn pane_index(core: &Core, pane: PaneId) -> u32 {
    let Some(p) = core.pane(pane) else { return 0 };
    let base = options::get_number(core, Place::Pane(pane), "pane-base-index") as u32;
    let at = core
        .tab(p.tab)
        .and_then(|t| t.panes.iter().position(|x| *x == pane))
        .unwrap_or(0) as u32;
    base + at
}

/// `#{tab_index}` and `#{tab_name}` in the item's session.
pub fn tab_index_name(core: &Core, item: &Item, tab: TabId) -> (u32, String) {
    let index = item
        .current
        .session
        .and_then(|s| core.session(s))
        .and_then(|s| s.tabs.iter().find(|(_, wl)| wl.tab == tab).map(|(i, _)| *i))
        .unwrap_or(0);
    let name = core.tab(tab).map(|t| t.name.clone()).unwrap_or_default();
    (index, name)
}
