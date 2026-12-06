//! Windows helpers the platform's modules share: wide strings, owned handles, and facts about a
//! process read through its handle (its start, parent, image and command line).

use std::ffi::{OsStr, OsString, c_void};
use std::os::windows::ffi::{OsStrExt, OsStringExt};
use std::os::windows::io::{AsRawHandle, FromRawHandle, OwnedHandle, RawHandle};
use std::path::PathBuf;
use std::sync::OnceLock;

use windows_sys::Win32::Foundation::{
    DUPLICATE_SAME_ACCESS, DuplicateHandle, FILETIME, HANDLE, MAX_PATH,
    WAIT_TIMEOUT,
};
use windows_sys::Win32::Storage::FileSystem::SYNCHRONIZE;
use windows_sys::Win32::System::LibraryLoader::{GetModuleFileNameW, GetModuleHandleW, GetProcAddress};
use windows_sys::Win32::System::Performance::{QueryPerformanceCounter, QueryPerformanceFrequency};
use windows_sys::Win32::System::Threading::{
    GetCurrentProcess, GetProcessTimes, OpenProcess, PROCESS_NAME_WIN32,
    PROCESS_QUERY_LIMITED_INFORMATION, QueryFullProcessImageNameW,
    WaitForSingleObject,
};

/// `s` as a NUL-ended wide string.
pub fn wide(s: impl AsRef<OsStr>) -> Vec<u16> {
    s.as_ref().encode_wide().chain(std::iter::once(0)).collect()
}

/// A wide string up to its NUL (or the whole slice) as UTF-8, lossy.
pub fn from_wide(w: &[u16]) -> String {
    let end = w.iter().position(|c| *c == 0).unwrap_or(w.len());
    OsString::from_wide(&w[..end]).to_string_lossy().into_owned()
}

pub fn from_wide_path(w: &[u16]) -> PathBuf {
    let end = w.iter().position(|c| *c == 0).unwrap_or(w.len());
    PathBuf::from(OsString::from_wide(&w[..end]))
}

/// The last OS error as an io::Error.
pub fn last_error() -> std::io::Error {
    std::io::Error::last_os_error()
}

/// Takes ownership of a handle the OS returned; None for null or INVALID_HANDLE_VALUE.
pub fn owned(h: HANDLE) -> Option<OwnedHandle> {
    if h.is_null() || h as isize == -1 {
        return None;
    }
    // SAFETY: the caller hands over a handle it owns and nothing else closes.
    Some(unsafe { OwnedHandle::from_raw_handle(h as RawHandle) })
}

pub fn raw(h: &impl AsRawHandle) -> HANDLE {
    h.as_raw_handle() as HANDLE
}

/// A copy of `h` in this process, with the same access.
pub fn duplicate(h: HANDLE) -> std::io::Result<OwnedHandle> {
    let mut out: HANDLE = std::ptr::null_mut();
    // SAFETY: plain handle duplication within this process.
    let ok = unsafe {
        DuplicateHandle(
            GetCurrentProcess(),
            h,
            GetCurrentProcess(),
            &mut out,
            0,
            0,
            DUPLICATE_SAME_ACCESS,
        )
    };
    if ok == 0 {
        return Err(last_error());
    }
    owned(out).ok_or_else(last_error)
}

/// A copy of `h` in process `target`: its value there, which only that process may close.
pub fn duplicate_into(h: HANDLE, target: HANDLE) -> std::io::Result<u64> {
    let mut out: HANDLE = std::ptr::null_mut();
    // SAFETY: duplicates into another process; the value is meaningful only there.
    let ok = unsafe {
        DuplicateHandle(GetCurrentProcess(), h, target, &mut out, 0, 0, DUPLICATE_SAME_ACCESS)
    };
    if ok == 0 {
        return Err(last_error());
    }
    Ok(out as usize as u64)
}

/// Closes the copy [`duplicate_into`] made in process `target`, by its value there
/// (DuplicateHandle with DUPLICATE_CLOSE_SOURCE and no target).
pub fn close_in(target: HANDLE, value: u64) -> std::io::Result<()> {
    use windows_sys::Win32::Foundation::DUPLICATE_CLOSE_SOURCE;
    // SAFETY: closes a handle in `target`, which was opened with PROCESS_DUP_HANDLE; nothing
    // is made here.
    let ok = unsafe {
        DuplicateHandle(
            target,
            value as usize as HANDLE,
            std::ptr::null_mut(),
            std::ptr::null_mut(),
            0,
            0,
            DUPLICATE_CLOSE_SOURCE,
        )
    };
    if ok == 0 {
        return Err(last_error());
    }
    Ok(())
}

/// A handle value another process gave this one (the move's), now this one's to own.
pub fn adopt(value: u64) -> Option<OwnedHandle> {
    owned(value as usize as HANDLE)
}

/// Opens process `pid` with `access`.
pub fn open_process(pid: u32, access: u32) -> Option<OwnedHandle> {
    // SAFETY: OpenProcess returns a handle we own, or null.
    owned(unsafe { OpenProcess(access, 0, pid) })
}

pub fn filetime(ft: FILETIME) -> u64 {
    (ft.dwHighDateTime as u64) << 32 | ft.dwLowDateTime as u64
}

/// When the process behind `h` started (a FILETIME), or 0.
pub fn handle_start(h: HANDLE) -> u64 {
    let zero = FILETIME { dwLowDateTime: 0, dwHighDateTime: 0 };
    let (mut created, mut exited, mut kernel, mut user) = (zero, zero, zero, zero);
    // SAFETY: four FILETIMEs for the call to fill.
    if unsafe { GetProcessTimes(h, &mut created, &mut exited, &mut kernel, &mut user) } == 0 {
        return 0;
    }
    filetime(created)
}

/// When process `pid` started, or 0.
pub fn process_start(pid: u32) -> u64 {
    match open_process(pid, PROCESS_QUERY_LIMITED_INFORMATION) {
        Some(h) => handle_start(raw(&h)),
        None => 0,
    }
}

/// When the process behind `h` exited, or 0.
pub fn handle_end(h: HANDLE) -> u64 {
    let zero = FILETIME { dwLowDateTime: 0, dwHighDateTime: 0 };
    let (mut created, mut exited, mut kernel, mut user) = (zero, zero, zero, zero);
    // SAFETY: as handle_start.
    if unsafe { GetProcessTimes(h, &mut created, &mut exited, &mut kernel, &mut user) } == 0 {
        return 0;
    }
    filetime(exited)
}

/// Whether the object behind `h` is signalled (a process that has ended).
pub fn signalled(h: HANDLE) -> bool {
    // SAFETY: a zero-timeout wait on a handle we hold.
    unsafe { WaitForSingleObject(h, 0) != WAIT_TIMEOUT }
}

pub fn process_alive(pid: u32) -> bool {
    match open_process(pid, SYNCHRONIZE) {
        Some(h) => !signalled(raw(&h)),
        None => false,
    }
}

/// The full path of the image the process behind `h` runs.
pub fn handle_image(h: HANDLE) -> Option<PathBuf> {
    let mut buf = vec![0u16; 32768];
    let mut size = buf.len() as u32;
    // SAFETY: buf holds size characters.
    if unsafe { QueryFullProcessImageNameW(h, PROCESS_NAME_WIN32, buf.as_mut_ptr(), &mut size) } == 0 {
        return None;
    }
    Some(from_wide_path(&buf[..size as usize]))
}

pub fn process_image(pid: u32) -> Option<PathBuf> {
    let h = open_process(pid, PROCESS_QUERY_LIMITED_INFORMATION)?;
    handle_image(raw(&h))
}

/// This process's own file (GetModuleFileNameW).
pub fn module_file() -> Option<PathBuf> {
    let mut buf = vec![0u16; 32768];
    // SAFETY: buf holds its length in characters.
    let n = unsafe { GetModuleFileNameW(std::ptr::null_mut(), buf.as_mut_ptr(), buf.len() as u32) };
    if n == 0 || n as usize >= buf.len() {
        return None;
    }
    Some(from_wide_path(&buf[..n as usize]))
}

/// The folder this process's file is in, as a wide string with no trailing separator.
pub fn module_folder() -> Option<PathBuf> {
    module_file()?.parent().map(PathBuf::from)
}

/// Milliseconds on QueryPerformanceCounter, as win32_clock_gettime's CLOCK_MONOTONIC.
pub fn monotonic_ms() -> u64 {
    static FREQ: OnceLock<i64> = OnceLock::new();
    let freq = *FREQ.get_or_init(|| {
        let mut f = 0i64;
        // SAFETY: f is filled by the call.
        unsafe { QueryPerformanceFrequency(&mut f) };
        f.max(1)
    });
    let mut c = 0i64;
    // SAFETY: c is filled by the call.
    unsafe { QueryPerformanceCounter(&mut c) };
    let (sec, rem) = (c / freq, c % freq);
    sec as u64 * 1000 + (rem as u64 * 1_000_000_000 / freq as u64) / 1_000_000
}

type NtQueryInformationProcess =
    unsafe extern "system" fn(HANDLE, u32, *mut c_void, u32, *mut u32) -> i32;

/// ntdll's NtQueryInformationProcess, looked up once.
fn nt_query() -> Option<NtQueryInformationProcess> {
    static QUERY: OnceLock<Option<NtQueryInformationProcess>> = OnceLock::new();
    *QUERY.get_or_init(|| {
        let ntdll = wide("ntdll.dll");
        // SAFETY: ntdll is always loaded; the name is NUL-ended.
        let m = unsafe { GetModuleHandleW(ntdll.as_ptr()) };
        if m.is_null() {
            return None;
        }
        // SAFETY: the export has this signature (winternl.h).
        unsafe {
            GetProcAddress(m, c"NtQueryInformationProcess".as_ptr() as *const u8)
                .map(|f| std::mem::transmute::<_, NtQueryInformationProcess>(f))
        }
    })
}

#[repr(C)]
struct ProcessBasic {
    exit_status: isize,
    peb: *mut c_void,
    affinity: usize,
    priority: isize,
    pid: usize,
    parent: usize,
}

/// The pid of the process that started the one behind `h`, or 0.
pub fn handle_parent(h: HANDLE) -> u32 {
    let Some(query) = nt_query() else { return 0 };
    let mut info = ProcessBasic {
        exit_status: 0,
        peb: std::ptr::null_mut(),
        affinity: 0,
        priority: 0,
        pid: 0,
        parent: 0,
    };
    // SAFETY: ProcessBasicInformation (0) fills a PROCESS_BASIC_INFORMATION of this layout.
    let status = unsafe {
        query(
            h,
            0,
            &mut info as *mut ProcessBasic as *mut c_void,
            std::mem::size_of::<ProcessBasic>() as u32,
            std::ptr::null_mut(),
        )
    };
    if status != 0 { 0 } else { info.parent as u32 }
}

/// The pid of the process that started pid's, or 0 (win32_pid_parent; the request log, TMUX-301).
pub fn pid_parent(pid: u32) -> u32 {
    match open_process(pid, PROCESS_QUERY_LIMITED_INFORMATION) {
        Some(h) => handle_parent(raw(&h)),
        None => 0,
    }
}

/// UTF-8 of a wide string, tabs and line ends as spaces, cut at `max` bytes (proc_text).
pub fn proc_text(w: &[u16], max: usize) -> String {
    let mut s: String = from_wide(w)
        .chars()
        .map(|c| if matches!(c, '\t' | '\r' | '\n') { ' ' } else { c })
        .collect();
    if s.len() > max {
        let mut cut = max;
        while !s.is_char_boundary(cut) {
            cut -= 1;
        }
        s.truncate(cut);
    }
    s
}

/// The command line of the process behind `h`, as it has it (ProcessCommandLineInformation),
/// cut at `max` bytes; "" if unreadable.
pub fn handle_command_line(h: HANDLE, max: usize) -> String {
    let Some(query) = nt_query() else { return String::new() };
    let mut size = 0u32;
    // SAFETY: asks only for the size.
    unsafe { query(h, 60, std::ptr::null_mut(), 0, &mut size) };
    if size == 0 || size > 1024 * 1024 {
        return String::new();
    }
    // A UNICODE_STRING at the front, its buffer after it; usize-aligned.
    let mut buf = vec![0usize; (size as usize).div_ceil(std::mem::size_of::<usize>())];
    // SAFETY: buf holds at least size bytes.
    if unsafe { query(h, 60, buf.as_mut_ptr() as *mut c_void, size, &mut size) } != 0 {
        return String::new();
    }
    #[repr(C)]
    struct UnicodeString {
        length: u16,
        maximum: u16,
        buffer: *const u16,
    }
    // SAFETY: the call wrote a UNICODE_STRING at the start of buf, whose buffer points into buf.
    let us = unsafe { &*(buf.as_ptr() as *const UnicodeString) };
    if us.buffer.is_null() || us.length == 0 {
        return String::new();
    }
    // SAFETY: length bytes at buffer, inside buf.
    let w = unsafe { std::slice::from_raw_parts(us.buffer, us.length as usize / 2) };
    proc_text(w, max)
}

/// The base name of the program behind `h` without ".exe", "conhost" for conhost.exe
/// (win32_process_name), or None.
pub fn handle_program_name(h: HANDLE) -> Option<String> {
    let path = handle_image(h)?;
    let base = path.file_name()?.to_string_lossy().into_owned();
    if base.eq_ignore_ascii_case("conhost.exe") {
        return Some("conhost".to_owned());
    }
    Some(match base.rfind('.') {
        Some(dot) if base[dot..].eq_ignore_ascii_case(".exe") => base[..dot].to_owned(),
        _ => base,
    })
}

/// FILETIME as unix milliseconds, 0 for none (proc_ms).
pub fn filetime_unix_ms(ft: u64) -> i64 {
    const EPOCH: u64 = 116444736000000000;
    if ft < EPOCH { 0 } else { ((ft - EPOCH) / 10000) as i64 }
}

pub const MAX_PATH_LEN: usize = MAX_PATH as usize;

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn wide_round_trips() {
        let w = wide("a\u{e9}b");
        assert_eq!(*w.last().unwrap(), 0);
        assert_eq!(from_wide(&w), "a\u{e9}b");
    }

    #[test]
    fn proc_text_flattens_and_cuts() {
        let w: Vec<u16> = "a\tb\r\nc".encode_utf16().collect();
        assert_eq!(proc_text(&w, 100), "a b  c");
        assert_eq!(proc_text(&w, 3), "a b");
        let w: Vec<u16> = "\u{e9}\u{e9}".encode_utf16().collect();
        assert_eq!(proc_text(&w, 3), "\u{e9}");
    }

    #[test]
    fn own_process_facts() {
        let me = open_process(std::process::id(), PROCESS_QUERY_LIMITED_INFORMATION).unwrap();
        assert_ne!(handle_start(raw(&me)), 0);
        assert!(handle_parent(raw(&me)) != 0);
        let line = handle_command_line(raw(&me), 1 << 20);
        assert!(!line.is_empty());
        assert!(handle_program_name(raw(&me)).is_some());
        assert!(filetime_unix_ms(handle_start(raw(&me))) > 1_600_000_000_000);
        assert!(monotonic_ms() > 0);
    }
}
