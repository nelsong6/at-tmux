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

#[derive(Clone, Copy, Debug, Default)]
pub struct Mouse {
    pub x: u32,
    pub y: u32,
    pub b: u32,
    pub pane: Option<crate::ids::PaneId>,
    pub status_at: Option<u32>,
}

pub fn key_name(key: KeyCode) -> String {
    todo!("S5: key_string_lookup_key")
}
pub fn key_from_name(name: &str) -> Option<KeyCode> {
    todo!("S5: key_string_lookup_string")
}
