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

/// Whether a global key went down with the client's terminal in front: the client `client`
/// runs under the process `foreground` (the key's Input::GlobalKey foreground) or in its job
/// (key_bindings_global's win32_pid_same_job(c->pid, foreground)).
pub fn terminal_foreground_for(client: u32, foreground: u32) -> bool {
    crate::process::same_job(client, foreground)
}

/// The skeleton's form, which can't know the client or the key: false. Call
/// [`terminal_foreground_for`] with the best client's pid and the key's foreground process.
#[deprecated(note = "use terminal_foreground_for(client_pid, the GlobalKey's foreground)")]
pub fn terminal_foreground() -> bool {
    false
}
