//! Windows-only facts others ask for (osdep-windows.c, win32-compat.c): integrity levels,
//! the desktop session, the foreground window.

/// Whether the world's window is the foreground window (Win's summon).
pub fn terminal_foreground() -> bool {
    todo!("P1")
}
