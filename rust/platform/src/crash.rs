//! The crash handler (win32-process.c's crash half, win32-crash.c): on a crash the faulting
//! stack goes to stderr, the log and `%TEMP%\ordos-crash-<pid>.log`, with function names and
//! lines from the PDB beside the exe; without it the server died silently, with no debugger to
//! say where. A Rust panic is a crash too, written the same way.
//!
//! A fail-fast (heap corruption, a stack cookie, Rust's abort) runs nothing in the process, so
//! Windows' error reporting writes that log instead, through ordos-wer.dll beside the exe,
//! which [`install`] registers; the DLL reads [`Context`] from the failed process, so its
//! layout only changes with its magic.

use std::io::Write;
use std::path::PathBuf;

/// What the flight record keeps of a crash.
#[derive(Clone, Debug, Default)]
pub struct CrashFacts {
    pub code: u32,
    pub address: u64,
    pub dump: Option<PathBuf>,
    /// "exception 0xc0000005 at 0x7ff6...", "panic: <message> at <file:line>".
    pub what: String,
}

/// The crash log of process `pid`: `ordos-crash-<pid>.log` in the temporary folder.
pub fn log_path(pid: u32) -> PathBuf {
    std::env::temp_dir().join(format!("ordos-crash-{pid}.log"))
}

/// One line of the crash log (AHT-204): a standard log line for process `pid` at error level,
/// appended to `f` and flushed, so a handler that dies part way leaves what it wrote
/// (win32_crash_record). At most 8 fields.
pub fn record(f: &mut impl Write, pid: u32, message: &str, fields: &[(&str, &str)]) {
    let shown: Vec<(&str, &dyn std::fmt::Display)> = fields
        .iter()
        .take(8)
        .map(|(k, v)| (*k, v as &dyn std::fmt::Display))
        .collect();
    let line = logline::format(chrono::Local::now().fixed_offset(), pid, logline::Level::Error, message, &shown);
    let _ = writeln!(f, "{line}");
    let _ = f.flush();
}

/// What a dead server's crash log says, when its record says nothing (win32_crash_reason): the
/// "what" of its first line, if that is "tmux crashed". A log older than the server is an
/// earlier process with its pid. `started` is unix seconds.
pub fn crash_reason(pid: u32, started: i64) -> Option<String> {
    let path = log_path(pid);
    let modified = std::fs::metadata(&path).ok()?.modified().ok()?;
    let secs = modified.duration_since(std::time::UNIX_EPOCH).ok()?.as_secs() as i64;
    if secs < started {
        return None;
    }
    let text = std::fs::read_to_string(&path).ok()?;
    let entry = logline::parse(text.lines().next()?).ok()?;
    if entry.message != "tmux crashed" {
        return None;
    }
    entry.fields.into_iter().find(|(k, _)| k == "what").map(|(_, v)| v)
}

/// Writes a crash's report: its what, then its stack's frames, to stderr, the debug log and
/// the crash log, and tells sessions (win32_crash_report).
fn report(what: &str, facts: &CrashFacts, frames: &[(String, Option<String>)]) {
    let pid = std::process::id();
    let mut f = std::fs::File::create(log_path(pid)).ok();
    crate::crashed(facts);
    let out = format!("tmux crashed: {what}");
    eprintln!("{out}");
    crate::debug(&out);
    if let Some(f) = f.as_mut() {
        record(f, pid, "tmux crashed", &[("what", what)]);
    }
    for (i, (function, at)) in frames.iter().enumerate() {
        eprintln!("  #{i} {function}{}{}", if at.is_some() { " " } else { "" }, at.as_deref().unwrap_or(""));
        crate::debug(&format!("  #{i} {function} {}", at.as_deref().unwrap_or("")));
        if let Some(f) = f.as_mut() {
            let n = i.to_string();
            let mut fields = vec![("frame", n.as_str()), ("function", function.as_str())];
            if let Some(at) = at {
                fields.push(("at", at.as_str()));
            }
            record(f, pid, "stack frame", &fields);
        }
    }
    let _ = std::io::stderr().flush();
    #[cfg(windows)]
    windows_impl::mark_reported();
}

/// A panic's report, then the panic goes on as before (the hook that was there runs).
fn panic_hook() {
    let previous = std::panic::take_hook();
    std::panic::set_hook(Box::new(move |info| {
        let message = info
            .payload()
            .downcast_ref::<&str>()
            .map(|s| (*s).to_owned())
            .or_else(|| info.payload().downcast_ref::<String>().cloned())
            .unwrap_or_else(|| "?".to_owned());
        let what = match info.location() {
            Some(l) => format!("panic: {message} at {}:{}", l.file(), l.line()),
            None => format!("panic: {message}"),
        };
        let bt = std::backtrace::Backtrace::force_capture();
        let frames: Vec<(String, Option<String>)> = bt
            .to_string()
            .lines()
            .filter_map(|l| {
                let l = l.trim();
                if let Some(rest) = l.strip_prefix("at ") {
                    return Some((String::new(), Some(rest.to_owned())));
                }
                let (_, name) = l.split_once(": ")?;
                Some((name.to_owned(), None))
            })
            .fold(Vec::new(), |mut acc: Vec<(String, Option<String>)>, (name, at)| {
                match (name.is_empty(), acc.last_mut()) {
                    (true, Some(last)) => last.1 = at,
                    _ => acc.push((name, at)),
                }
                acc
            })
            .into_iter()
            .take(32)
            .collect();
        let facts = CrashFacts { what: what.clone(), ..Default::default() };
        report(&what, &facts, &frames);
        previous(info);
    }));
}

/// Installs the crash handlers (win32_crash_init): the panic hook everywhere; on Windows the
/// unhandled-exception filter, Windows' error reporting turned back on (a Go parent turns it off
/// and it is inherited), and ordos-wer.dll registered for fail-fasts.
pub fn install() {
    panic_hook();
    #[cfg(windows)]
    windows_impl::install();
}

/// One frame of a stack: its function, and its file:line when the symbols say.
pub type Frame = (String, Option<String>);

/// Walks a stack from a context (win32_crash_stack): in this process, or another's for the WER
/// helper, with symbols from `symbols` (the exe's real folder; empty for dbghelp's default).
#[cfg(all(windows, target_arch = "x86_64"))]
pub fn stack(
    process: windows_sys::Win32::Foundation::HANDLE,
    thread: windows_sys::Win32::Foundation::HANDLE,
    context: &windows_sys::Win32::System::Diagnostics::Debug::CONTEXT,
    symbols: &str,
) -> Vec<Frame> {
    windows_impl::stack(process, thread, context, symbols)
}

#[cfg(windows)]
mod windows_impl {
    use super::*;
    use std::cell::UnsafeCell;
    use windows_sys::Win32::Foundation::HANDLE;
    use windows_sys::Win32::System::Diagnostics::Debug::{
        CONTEXT, EXCEPTION_POINTERS, GetErrorMode, SEM_NOGPFAULTERRORBOX, SetErrorMode,
        SetUnhandledExceptionFilter,
    };

    pub const MAGIC: u32 = 0x31726577;
    const MAX_PATH: usize = 260;

    /// What a process and ordos-wer.dll share about a crash (win32-crash.h): the DLL runs in
    /// Windows' error reporting process and reads this from the failed one, and after an update
    /// it may be a newer build, so the layout only changes with the magic.
    #[repr(C)]
    pub struct Context {
        pub magic: u32,
        pub reported: i32,
        pub log: [u8; MAX_PATH],
        pub symbols: [u8; MAX_PATH],
    }

    struct Shared(UnsafeCell<Context>);
    // SAFETY: written once at install, before any crash, and its `reported` set by the one
    // thread that crashes; read only by the DLL, from outside.
    unsafe impl Sync for Shared {}

    static CONTEXT_SHARED: Shared = Shared(UnsafeCell::new(Context {
        magic: MAGIC,
        reported: 0,
        log: [0; MAX_PATH],
        symbols: [0; MAX_PATH],
    }));

    fn context() -> *mut Context {
        CONTEXT_SHARED.0.get()
    }

    fn put(dst: &mut [u8; MAX_PATH], s: &str) {
        let b = s.as_bytes();
        let n = b.len().min(MAX_PATH - 1);
        dst[..n].copy_from_slice(&b[..n]);
        dst[n] = 0;
    }

    fn get(src: &[u8; MAX_PATH]) -> String {
        let end = src.iter().position(|b| *b == 0).unwrap_or(MAX_PATH);
        String::from_utf8_lossy(&src[..end]).into_owned()
    }

    /// Last: a handler that dies part way leaves the job to ordos-wer.dll.
    pub fn mark_reported() {
        // SAFETY: one aligned i32 store.
        unsafe { std::ptr::write_volatile(&mut (*context()).reported, 1) };
    }

    unsafe extern "system" fn handler(ep: *const EXCEPTION_POINTERS) -> i32 {
        // SAFETY: Windows passes valid exception pointers to the filter.
        unsafe {
            let rec = &*(*ep).ExceptionRecord;
            let what = format!("exception 0x{:08x} at {:p}", rec.ExceptionCode as u32, rec.ExceptionAddress);
            let facts = CrashFacts {
                code: rec.ExceptionCode as u32,
                address: rec.ExceptionAddress as u64,
                dump: None,
                what: what.clone(),
            };
            #[cfg(target_arch = "x86_64")]
            let frames = {
                use windows_sys::Win32::System::Threading::{GetCurrentProcess, GetCurrentThread};
                let symbols = get(&(*context()).symbols);
                stack(GetCurrentProcess(), GetCurrentThread(), &*(*ep).ContextRecord, &symbols)
            };
            #[cfg(not(target_arch = "x86_64"))]
            let frames = Vec::new();
            report(&what, &facts, &frames);
        }
        0 // EXCEPTION_CONTINUE_SEARCH
    }

    /// The exe's real folder, not the junction it ran through: a release runs through one that
    /// home-sync moves to the next release while this server keeps running, and that release's
    /// PDB doesn't match.
    fn real_folder() -> Option<String> {
        let exe = crate::win::module_file()?;
        let real = std::fs::canonicalize(exe).ok()?;
        let folder = real.parent()?.to_string_lossy().into_owned();
        Some(folder.strip_prefix("\\\\?\\").map(str::to_owned).unwrap_or(folder))
    }

    pub fn install() {
        // SAFETY: the filter is a plain function; the error mode is this process's.
        unsafe {
            SetUnhandledExceptionFilter(Some(handler));
            SetErrorMode(GetErrorMode() & !SEM_NOGPFAULTERRORBOX);
        }
        // SAFETY: written before any crash can read it.
        let c = unsafe { &mut *context() };
        put(&mut c.log, &log_path(std::process::id()).to_string_lossy());
        if let Some(folder) = real_folder() {
            put(&mut c.symbols, &folder);
            register(&folder);
        }
    }

    /// A fail-fast runs nothing in the process, so only Windows' error reporting sees one, and
    /// only a helper listed for this user is loaded there. It is named by its real folder, so
    /// a server has the helper of its own build; a build that is gone loses its line when a new
    /// path is added (win32_crash_register).
    fn register(folder: &str) {
        use windows_sys::Win32::System::ErrorReporting::WerRegisterRuntimeExceptionModule;
        use windows_sys::Win32::System::Registry::{
            HKEY, HKEY_CURRENT_USER, KEY_QUERY_VALUE, KEY_SET_VALUE, REG_DWORD, RegCloseKey,
            RegCreateKeyExW, RegDeleteValueW, RegEnumValueW, RegQueryValueExW, RegSetValueExW,
        };
        const HELPER: &str = "ordos-wer.dll";
        let path = format!("{folder}\\{HELPER}");
        if path.len() >= MAX_PATH || !std::path::Path::new(&path).exists() {
            return;
        }
        let key_name = crate::win::wide("Software\\Microsoft\\Windows\\Windows Error Reporting\\RuntimeExceptionHelperModules");
        let wpath = crate::win::wide(&path);
        // SAFETY: registry calls on a key we open and close; names are NUL-ended.
        unsafe {
            let mut key: HKEY = std::ptr::null_mut();
            if RegCreateKeyExW(HKEY_CURRENT_USER, key_name.as_ptr(), 0, std::ptr::null(), 0,
                KEY_QUERY_VALUE | KEY_SET_VALUE, std::ptr::null(), &mut key, std::ptr::null_mut()) != 0
            {
                return;
            }
            if RegQueryValueExW(key, wpath.as_ptr(), std::ptr::null(), std::ptr::null_mut(), std::ptr::null_mut(), std::ptr::null_mut()) != 0 {
                let mut i = 0;
                loop {
                    let mut name = [0u16; MAX_PATH];
                    let mut n = MAX_PATH as u32;
                    if RegEnumValueW(key, i, name.as_mut_ptr(), &mut n, std::ptr::null(), std::ptr::null_mut(), std::ptr::null_mut(), std::ptr::null_mut()) != 0 {
                        break;
                    }
                    let s = crate::win::from_wide(&name[..n as usize]);
                    let stale = s
                        .rsplit('\\')
                        .next()
                        .is_some_and(|b| b.eq_ignore_ascii_case(HELPER))
                        && s.contains('\\')
                        && !std::path::Path::new(&s).exists();
                    if stale {
                        RegDeleteValueW(key, name.as_ptr());
                    } else {
                        i += 1;
                    }
                }
                let zero = 0u32;
                RegSetValueExW(key, wpath.as_ptr(), 0, REG_DWORD, &zero as *const u32 as *const u8, 4);
            }
            RegCloseKey(key);
            WerRegisterRuntimeExceptionModule(wpath.as_ptr(), context() as *const std::ffi::c_void);
        }
    }

    #[cfg(target_arch = "x86_64")]
    pub fn stack(process: HANDLE, thread: HANDLE, context: &CONTEXT, symbols: &str) -> Vec<Frame> {
        use windows_sys::Win32::System::Diagnostics::Debug::{
            AddrModeFlat, IMAGEHLP_LINE64, STACKFRAME64, SYMBOL_INFO, SYMOPT_LOAD_LINES,
            SYMOPT_UNDNAME, StackWalk64, SymCleanup, SymFromAddr, SymFunctionTableAccess64,
            SymGetLineFromAddr64, SymGetModuleBase64, SymInitialize, SymSetOptions,
        };
        use windows_sys::Win32::System::SystemInformation::IMAGE_FILE_MACHINE_AMD64;
        let mut frames = Vec::new();
        let sym_path = std::ffi::CString::new(symbols).unwrap_or_default();
        // SAFETY: dbghelp on a process handle we were given, with buffers sized as it asks.
        unsafe {
            let mut ctx: CONTEXT = std::ptr::read(context);
            SymSetOptions(SYMOPT_LOAD_LINES | SYMOPT_UNDNAME);
            SymInitialize(process, if symbols.is_empty() { std::ptr::null() } else { sym_path.as_ptr() as *const u8 }, 1);
            let mut frame: STACKFRAME64 = std::mem::zeroed();
            frame.AddrPC.Offset = ctx.Rip;
            frame.AddrPC.Mode = AddrModeFlat;
            frame.AddrFrame.Offset = ctx.Rbp;
            frame.AddrFrame.Mode = AddrModeFlat;
            frame.AddrStack.Offset = ctx.Rsp;
            frame.AddrStack.Mode = AddrModeFlat;
            for _ in 0..32 {
                if StackWalk64(IMAGE_FILE_MACHINE_AMD64 as u32, process, thread, &mut frame,
                    &mut ctx as *mut CONTEXT as *mut std::ffi::c_void, None,
                    Some(SymFunctionTableAccess64), Some(SymGetModuleBase64), None) == 0
                {
                    break;
                }
                // SYMBOL_INFO with room for a 255-character name after it.
                let mut buf = vec![0u64; (std::mem::size_of::<SYMBOL_INFO>() + 256).div_ceil(8)];
                let sym = buf.as_mut_ptr() as *mut SYMBOL_INFO;
                (*sym).SizeOfStruct = std::mem::size_of::<SYMBOL_INFO>() as u32;
                (*sym).MaxNameLen = 255;
                let mut disp64 = 0u64;
                let function = if SymFromAddr(process, frame.AddrPC.Offset, &mut disp64, sym) != 0 {
                    let name = std::slice::from_raw_parts((*sym).Name.as_ptr() as *const u8, (*sym).NameLen as usize);
                    String::from_utf8_lossy(name).into_owned()
                } else {
                    "?".to_owned()
                };
                let mut line: IMAGEHLP_LINE64 = std::mem::zeroed();
                line.SizeOfStruct = std::mem::size_of::<IMAGEHLP_LINE64>() as u32;
                let mut disp = 0u32;
                let at = if SymGetLineFromAddr64(process, frame.AddrPC.Offset, &mut disp, &mut line) != 0 && !line.FileName.is_null() {
                    let file = std::ffi::CStr::from_ptr(line.FileName as *const std::ffi::c_char).to_string_lossy();
                    Some(format!("{file}:{}", line.LineNumber))
                } else {
                    None
                };
                frames.push((function, at));
            }
            SymCleanup(process);
        }
        frames
    }

    /// The context the DLL reads, for the WER helper's own copy of the layout.
    #[allow(dead_code)]
    pub fn shared() -> *const Context {
        context()
    }
}

#[cfg(windows)]
pub use windows_impl::{Context, MAGIC};

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_crash_log_names_its_reason() {
        let pid = 0x7fff_fff1;
        let path = log_path(pid);
        {
            let mut f = std::fs::File::create(&path).unwrap();
            record(&mut f, pid, "tmux crashed", &[("what", "exception 0xc0000005 at 0x1234")]);
            record(&mut f, pid, "stack frame", &[("frame", "0"), ("function", "main")]);
        }
        assert_eq!(crash_reason(pid, 0).as_deref(), Some("exception 0xc0000005 at 0x1234"));
        // A log older than the server is another process's.
        assert_eq!(crash_reason(pid, i64::MAX), None);
        std::fs::write(&path, "not a log line\n").unwrap();
        assert_eq!(crash_reason(pid, 0), None);
        let _ = std::fs::remove_file(&path);
        assert_eq!(crash_reason(pid, 0), None);
    }

    #[cfg(windows)]
    #[test]
    fn the_shared_context_is_the_dlls_layout() {
        assert_eq!(std::mem::size_of::<Context>(), 4 + 4 + 260 + 260);
        assert_eq!(MAGIC, 0x31726577);
    }

    #[cfg(all(windows, target_arch = "x86_64"))]
    #[test]
    fn a_stack_walks_this_thread() {
        use windows_sys::Win32::System::Diagnostics::Debug::{CONTEXT, RtlCaptureContext};
        use windows_sys::Win32::System::Threading::{GetCurrentProcess, GetCurrentThread};
        // SAFETY: captures this thread's context into an aligned CONTEXT.
        let frames = unsafe {
            let mut ctx: CONTEXT = std::mem::zeroed();
            RtlCaptureContext(&mut ctx);
            stack(GetCurrentProcess(), GetCurrentThread(), &ctx, "")
        };
        assert!(!frames.is_empty());
    }
}
