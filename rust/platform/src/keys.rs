//! Key codes (include/ordos/keys.h) and the global keyboard hook (Win, Ctrl+Win, desktop
//! Alt+Tab: osdep-windows.c; osdep-linux-keys.c, osdep-darwin-keys.c).

/// A key and its modifiers, as tmux's key_code: the key in the low bits, modifiers and mouse
/// flags above (keys.h's KEYC_* values, kept exactly: bindings and the move carry them).
#[derive(Clone, Copy, Debug, PartialEq, Eq, PartialOrd, Ord, Hash)]
pub struct KeyCode(pub u64);

/// Starts the global keyboard hook; pressed keys arrive as Input::GlobalKey.
pub fn hook_global(to_loop: std::sync::mpsc::Sender<crate::reactor::Input>) -> std::io::Result<()> {
    todo!("P1")
}
