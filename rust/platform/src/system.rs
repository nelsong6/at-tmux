//! Facts about the machine and its user that areas above ask the OS for: the host's name
//! (format.c's #{host}), the user's name and uid (getpwuid; win32_getpwuid), the local zone's
//! offset, when this sign-in began (flight_signed_in), whether Windows is shutting down
//! (session-set.c), the session-end watch (flight_window), and a sound played (play-sound's
//! PlaySoundW).

/// The machine's name (gethostname); "" if the OS won't say.
pub fn hostname() -> String {
    #[cfg(windows)]
    {
        use windows_sys::Win32::System::SystemInformation::{ComputerNameDnsHostname, GetComputerNameExW};
        let mut buf = [0u16; 256];
        let mut len = buf.len() as u32;
        // SAFETY: buf holds len characters.
        if unsafe { GetComputerNameExW(ComputerNameDnsHostname, buf.as_mut_ptr(), &mut len) } == 0 {
            return String::new();
        }
        crate::win::from_wide(&buf[..len as usize])
    }
    #[cfg(unix)]
    {
        let mut buf = [0u8; 256];
        // SAFETY: buf holds its length.
        if unsafe { libc::gethostname(buf.as_mut_ptr() as *mut libc::c_char, buf.len()) } != 0 {
            return String::new();
        }
        let end = buf.iter().position(|b| *b == 0).unwrap_or(buf.len());
        String::from_utf8_lossy(&buf[..end]).into_owned()
    }
}

/// The user's uid: getuid on Unix, 0 on Windows (win32_getpwuid's).
pub fn uid() -> u32 {
    #[cfg(windows)]
    {
        0
    }
    #[cfg(unix)]
    {
        // SAFETY: getuid can't fail.
        unsafe { libc::getuid() }
    }
}

/// A user by name (getpwnam): its uid and name. Windows has one user per world, this
/// process's (uid 0, as uid() says), found by its name in any case.
pub fn user_by_name(name: &str) -> Option<(u32, String)> {
    #[cfg(windows)]
    {
        let me = user_name(0)?;
        me.eq_ignore_ascii_case(name).then_some((0, me))
    }
    #[cfg(unix)]
    {
        let c = std::ffi::CString::new(name).ok()?;
        // SAFETY: getpwnam takes a NUL-terminated name and returns NULL or a pointer to a
        // static entry, read at once.
        unsafe {
            let pw = libc::getpwnam(c.as_ptr());
            if pw.is_null() {
                return None;
            }
            let n = std::ffi::CStr::from_ptr((*pw).pw_name).to_string_lossy().into_owned();
            Some(((*pw).pw_uid, n))
        }
    }
}

/// The user's name: the account's on Unix (getpwuid), GetUserName on Windows, "user" if it
/// won't say (win32_getpwuid's fallback). `uid` is Unix's; Windows has one user.
pub fn user_name(uid: u32) -> Option<String> {
    #[cfg(windows)]
    {
        let _ = uid;
        use windows_sys::Win32::System::WindowsProgramming::GetUserNameW;
        let mut buf = [0u16; 257];
        let mut len = buf.len() as u32;
        // SAFETY: buf holds len characters.
        if unsafe { GetUserNameW(buf.as_mut_ptr(), &mut len) } == 0 {
            return Some("user".to_owned());
        }
        Some(crate::win::from_wide(&buf))
    }
    #[cfg(unix)]
    {
        let mut pw: libc::passwd = unsafe { std::mem::zeroed() };
        let mut out: *mut libc::passwd = std::ptr::null_mut();
        let mut buf = vec![0 as libc::c_char; 4096];
        // SAFETY: getpwuid_r fills pw from buf; out says whether it found one.
        let r = unsafe { libc::getpwuid_r(uid, &mut pw, buf.as_mut_ptr(), buf.len(), &mut out) };
        if r != 0 || out.is_null() || pw.pw_name.is_null() {
            return None;
        }
        // SAFETY: pw_name points into buf, NUL-ended.
        Some(unsafe { std::ffi::CStr::from_ptr(pw.pw_name) }.to_string_lossy().into_owned())
    }
}

/// The user's home folder: the account's on Unix, USERPROFILE on Windows (C:\ if unset, as
/// win32_getpwuid).
pub fn home() -> Option<std::path::PathBuf> {
    #[cfg(windows)]
    {
        Some(std::env::var_os("USERPROFILE").map_or_else(|| "C:\\".into(), std::path::PathBuf::from))
    }
    #[cfg(unix)]
    {
        let mut pw: libc::passwd = unsafe { std::mem::zeroed() };
        let mut out: *mut libc::passwd = std::ptr::null_mut();
        let mut buf = vec![0 as libc::c_char; 4096];
        // SAFETY: as user_name.
        let r = unsafe { libc::getpwuid_r(libc::getuid(), &mut pw, buf.as_mut_ptr(), buf.len(), &mut out) };
        if r != 0 || out.is_null() || pw.pw_dir.is_null() {
            return std::env::var_os("HOME").map(Into::into);
        }
        // SAFETY: pw_dir points into buf, NUL-ended.
        let dir = unsafe { std::ffi::CStr::from_ptr(pw.pw_dir) };
        Some(std::path::PathBuf::from(std::ffi::OsStr::new(&*dir.to_string_lossy())))
    }
}

/// The local zone's offset from UTC at unix time `t`, in seconds east (tm_gmtoff; on Windows the
/// zone's rules for that moment, daylight saving included).
pub fn utc_offset(t: i64) -> i32 {
    #[cfg(windows)]
    {
        // The C runtime's localtime read TZ first, as the CRT's _tzset does (win32-clock.sh
        // sets it); Windows' own zone only without one.
        if let Some(east) = std::env::var("TZ").ok().as_deref().and_then(crt_tz_offset) {
            return east;
        }
        use windows_sys::Win32::Foundation::{FILETIME, SYSTEMTIME};
        use windows_sys::Win32::System::Time::{FileTimeToSystemTime, SystemTimeToFileTime, SystemTimeToTzSpecificLocalTime};
        let ft_of = |secs: i64| {
            let v = (secs + 11644473600) as u64 * 10_000_000;
            FILETIME { dwLowDateTime: v as u32, dwHighDateTime: (v >> 32) as u32 }
        };
        // SAFETY: the structures are filled by the calls.
        unsafe {
            let utc_ft = ft_of(t);
            let mut utc: SYSTEMTIME = std::mem::zeroed();
            let mut local: SYSTEMTIME = std::mem::zeroed();
            if FileTimeToSystemTime(&utc_ft, &mut utc) == 0
                || SystemTimeToTzSpecificLocalTime(std::ptr::null(), &utc, &mut local) == 0
            {
                return 0;
            }
            let mut local_ft: FILETIME = std::mem::zeroed();
            if SystemTimeToFileTime(&local, &mut local_ft) == 0 {
                return 0;
            }
            let a = crate::win::filetime(local_ft) as i64;
            let b = crate::win::filetime(utc_ft) as i64;
            ((a - b) / 10_000_000) as i32
        }
    }
    #[cfg(unix)]
    {
        let tt = t as libc::time_t;
        let mut tm: libc::tm = unsafe { std::mem::zeroed() };
        // SAFETY: localtime_r fills tm.
        if unsafe { libc::localtime_r(&tt, &mut tm) }.is_null() {
            return 0;
        }
        tm.tm_gmtoff as i32
    }
}

/// A TZ value as the Microsoft C runtime reads it (_tzset): `tzn[+|-]hh[:mm[:ss]][dzn]`, the
/// zone's name of three or more letters, then the hours west of UTC. The seconds east of UTC,
/// or None when the value isn't that form. A daylight name (dzn) is not applied.
pub fn crt_tz_offset(tz: &str) -> Option<i32> {
    let b = tz.as_bytes();
    let mut i = b.iter().take_while(|c| c.is_ascii_alphabetic()).count();
    if i < 3 {
        return None;
    }
    let mut sign = 1;
    if let Some(&c) = b.get(i) {
        if c == b'+' || c == b'-' {
            sign = if c == b'-' { -1 } else { 1 };
            i += 1;
        }
    }
    let mut part = |i: &mut usize| -> Option<i32> {
        let n = b[*i..].iter().take_while(|c| c.is_ascii_digit()).count();
        if n == 0 || n > 2 {
            return None;
        }
        let v = tz[*i..*i + n].parse().ok();
        *i += n;
        v
    };
    let hours = part(&mut i)?;
    let mut west = hours * 3600;
    for unit in [60, 1] {
        if b.get(i) != Some(&b':') {
            break;
        }
        i += 1;
        west += part(&mut i)? * unit;
    }
    if b[i..].iter().any(|c| !c.is_ascii_alphabetic()) {
        return None;
    }
    Some(-sign * west)
}

#[cfg(test)]
mod crt_tz_tests {
    #[test]
    fn tz_is_hours_west_of_utc() {
        use super::crt_tz_offset as tz;
        assert_eq!(tz("PST8"), Some(-8 * 3600));
        assert_eq!(tz("PST8PDT"), Some(-8 * 3600));
        assert_eq!(tz("CLK+5:30"), Some(-(5 * 3600 + 30 * 60)));
        assert_eq!(tz("CLK-10:05"), Some(10 * 3600 + 5 * 60));
        assert_eq!(tz("CLK-0:00"), Some(0));
        assert_eq!(tz("UTC"), None);
        assert_eq!(tz("Europe/Paris"), None);
    }
}

/// When this sign-in began, unix seconds (flight_signed_in): ORDOS_FLIGHT_SIGNIN if set (the
/// tests' stand-in); Windows' logon time for this session; elsewhere the systemd-logind
/// session's start, else the boot. None if it can't be told.
pub fn logon_time() -> Option<i64> {
    if let Some(v) = std::env::var("ORDOS_FLIGHT_SIGNIN").ok().filter(|v| !v.is_empty()) {
        return v.trim().parse().ok();
    }
    #[cfg(windows)]
    {
        use windows_sys::Win32::System::RemoteDesktop::{
            WTS_CURRENT_SERVER_HANDLE, WTS_CURRENT_SESSION, WTSFreeMemory, WTSINFOW,
            WTSQuerySessionInformationW, WTSSessionInfo,
        };
        let mut buffer: windows_sys::core::PWSTR = std::ptr::null_mut();
        let mut size = 0u32;
        // SAFETY: the buffer the call allocates is a WTSINFOW, freed after reading.
        unsafe {
            if WTSQuerySessionInformationW(WTS_CURRENT_SERVER_HANDLE, WTS_CURRENT_SESSION, WTSSessionInfo, &mut buffer, &mut size) == 0 {
                return None;
            }
            let ticks = (*(buffer as *const WTSINFOW)).LogonTime;
            WTSFreeMemory(buffer as *mut std::ffi::c_void);
            (ticks > 0).then(|| ticks / 10_000_000 - 11644473600)
        }
    }
    #[cfg(unix)]
    {
        if let Ok(id) = std::fs::read_to_string("/proc/self/sessionid") {
            if let Ok(id) = id.trim().parse::<u32>() {
                if id != u32::MAX {
                    if let Ok(text) = std::fs::read_to_string(format!("/run/systemd/sessions/{id}")) {
                        let at = text
                            .lines()
                            .find_map(|l| l.strip_prefix("REALTIME="))
                            .and_then(|v| v.trim().parse::<i64>().ok())
                            .unwrap_or(0);
                        if at > 0 {
                            return Some(at / 1_000_000);
                        }
                    }
                }
            }
        }
        let text = std::fs::read_to_string("/proc/stat").ok()?;
        let at = text.lines().find_map(|l| l.strip_prefix("btime "))?.trim().parse::<i64>().ok()?;
        (at > 0).then_some(at)
    }
}

/// Whether Windows is shutting down (GetSystemMetrics(SM_SHUTTINGDOWN)); never elsewhere.
pub fn shutting_down() -> bool {
    #[cfg(windows)]
    {
        use windows_sys::Win32::UI::WindowsAndMessaging::{GetSystemMetrics, SM_SHUTTINGDOWN};
        // SAFETY: a plain query.
        unsafe { GetSystemMetrics(SM_SHUTTINGDOWN) != 0 }
    }
    #[cfg(unix)]
    {
        false
    }
}

/// Calls `ended` on a thread of its own when Windows ends the session (flight_window): a hidden
/// top-level window, since a process with none is sent no sign-out or shutdown events. The
/// answer to the first message can still be overruled, so only WM_ENDSESSION, which says the
/// end went ahead (wparam set), is believed, and not an installer closing the server
/// (ENDSESSION_CLOSEAPP). Windows may end the process as soon as `ended` returns, and this isn't
/// the server's thread. Nothing elsewhere.
pub fn on_session_end(ended: fn()) {
    #[cfg(windows)]
    session_end::start(ended);
    #[cfg(unix)]
    let _ = ended;
}

#[cfg(windows)]
mod session_end {
    use std::sync::OnceLock;
    use windows_sys::Win32::Foundation::{HWND, LPARAM, LRESULT, WPARAM};
    use windows_sys::Win32::System::LibraryLoader::GetModuleHandleW;
    use windows_sys::Win32::UI::WindowsAndMessaging::{
        CreateWindowExW, DefWindowProcW, DispatchMessageW, ENDSESSION_CLOSEAPP, GetMessageW, MSG,
        RegisterClassW, WM_ENDSESSION, WNDCLASSW, WS_POPUP,
    };

    static ENDED: OnceLock<fn()> = OnceLock::new();

    unsafe extern "system" fn window(w: HWND, message: u32, wparam: WPARAM, lparam: LPARAM) -> LRESULT {
        if message != WM_ENDSESSION {
            // SAFETY: the default handling for every other message.
            return unsafe { DefWindowProcW(w, message, wparam, lparam) };
        }
        if wparam != 0 && (lparam as u32 & ENDSESSION_CLOSEAPP) == 0 {
            if let Some(f) = ENDED.get() {
                f();
            }
        }
        0
    }

    pub fn start(ended: fn()) {
        if ENDED.set(ended).is_err() {
            return;
        }
        let _ = std::thread::Builder::new()
            .name("ordos-session-end".into())
            .stack_size(128 * 1024)
            .spawn(|| {
                let class = crate::win::wide("tmux-flight");
                // SAFETY: registers a class and makes its hidden window on this thread, then
                // pumps its messages.
                unsafe {
                    let mut wc: WNDCLASSW = std::mem::zeroed();
                    wc.lpfnWndProc = Some(window);
                    wc.hInstance = GetModuleHandleW(std::ptr::null());
                    wc.lpszClassName = class.as_ptr();
                    if RegisterClassW(&wc) == 0 {
                        return;
                    }
                    let w = CreateWindowExW(0, class.as_ptr(), std::ptr::null(), WS_POPUP, 0, 0, 0, 0,
                        std::ptr::null_mut(), std::ptr::null_mut(), wc.hInstance, std::ptr::null());
                    if w.is_null() {
                        return;
                    }
                    let mut msg: MSG = std::mem::zeroed();
                    while GetMessageW(&mut msg, std::ptr::null_mut(), 0, 0) > 0 {
                        DispatchMessageW(&msg);
                    }
                }
            });
    }
}

/// Plays a sound file without waiting, with no default sound if it can't (PlaySoundW's
/// SND_FILENAME | SND_ASYNC | SND_NODEFAULT): Windows only; elsewhere play-sound runs a player
/// as a job, which the caller starts.
pub fn play_sound(path: &std::path::Path) -> std::io::Result<()> {
    #[cfg(windows)]
    {
        use windows_sys::Win32::Media::Audio::{PlaySoundW, SND_ASYNC, SND_FILENAME, SND_NODEFAULT};
        let w = crate::win::wide(path);
        // SAFETY: a NUL-ended path; no module.
        if unsafe { PlaySoundW(w.as_ptr(), std::ptr::null_mut(), SND_FILENAME | SND_ASYNC | SND_NODEFAULT) } == 0 {
            return Err(std::io::Error::other(format!("can't play {}", path.display())));
        }
        Ok(())
    }
    #[cfg(unix)]
    {
        let _ = path;
        Err(std::io::Error::new(std::io::ErrorKind::Unsupported, "play-sound runs a player here"))
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn machine_and_user() {
        assert!(!hostname().is_empty());
        assert!(user_name(uid()).is_some_and(|n| !n.is_empty()));
        assert!(home().is_some());
        let off = utc_offset(1_700_000_000);
        assert!((-14 * 3600..=14 * 3600).contains(&off));
        assert!(!shutting_down());
    }

    #[test]
    fn sign_in_time_from_the_stand_in() {
        // No other test reads this variable.
        std::env::set_var("ORDOS_FLIGHT_SIGNIN", "1234");
        assert_eq!(logon_time(), Some(1234));
        std::env::remove_var("ORDOS_FLIGHT_SIGNIN");
        if let Some(t) = logon_time() {
            assert!(t > 1_000_000_000);
        }
    }
}
