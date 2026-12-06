//! Keys (S5): names (key-string.c), the event a binding runs with, bindings and handlers.

pub mod bindings;
pub mod handlers;

pub use ordos_platform::keys::KeyCode;

/// A key or mouse event as the client delivered it (struct key_event, struct mouse_event).
#[derive(Clone, Debug)]
pub struct KeyEvent {
    pub key: KeyCode,
    pub mouse: Option<Mouse>,
}

/// A mouse event as the client read it (struct mouse_event), every field the C keeps: the
/// position now (x, y, b), the last (lx, ly, lb) and the offset (ox, oy) it was read at, what
/// it is over by number, and the SGR report (sgr_type, sgr_b) input-keys.c re-encodes.
#[derive(Clone, Copy, Debug, Default)]
pub struct Mouse {
    pub valid: bool,
    pub ignore: bool,
    pub x: u32,
    pub y: u32,
    pub b: u32,
    pub lx: u32,
    pub ly: u32,
    pub lb: u32,
    pub ox: u32,
    pub oy: u32,
    /// The status line row it is on (statusat), and how many there are.
    pub status_at: Option<u32>,
    pub status_lines: u32,
    pub session: Option<crate::ids::SessionId>,
    pub tab: Option<crate::ids::TabId>,
    pub pane: Option<crate::ids::PaneId>,
    pub sgr_type: u32,
    pub sgr_b: u32,
}

pub fn key_name(key: KeyCode) -> String {
    todo!("S5: key_string_lookup_key")
}
pub fn key_from_name(name: &str) -> Option<KeyCode> {
    todo!("S5: key_string_lookup_string")
}
