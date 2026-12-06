//! Windows-only facts others ask for (osdep-windows.c, win32-compat.c): the foreground window's
//! process, and a process's parent and what it runs, for the window link and the request log.

/// The process owning the foreground window, if any (what the keyboard hook records with each
/// global key; sessions compares it with a client's terminal by job, process::same_job).
pub fn foreground_process() -> Option<u32> {
    use windows_sys::Win32::UI::WindowsAndMessaging::{GetForegroundWindow, GetWindowThreadProcessId};
    let mut pid = 0u32;
    // SAFETY: plain queries.
    unsafe {
        let w = GetForegroundWindow();
        if w.is_null() {
            return None;
        }
        GetWindowThreadProcessId(w, &mut pid);
    }
    (pid != 0).then_some(pid)
}

/// Whether the client's terminal, the process `terminal` runs under (or its job), holds the
/// foreground window (Win's summon; #{global_key_terminal_foreground}).
pub fn terminal_foreground(terminal: u32) -> bool {
    foreground_process().is_some_and(|fg| crate::process::same_job(fg, terminal))
}
