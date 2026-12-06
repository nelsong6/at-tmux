//! ordos-wer.dll (tmux-wer.c): a fail-fast (heap corruption, a stack cookie, Rust's abort) ends
//! a process without running anything in it, so no handler of its own can write the crash log.
//! Windows' error reporting still sees it, and loads this DLL into its own process while the
//! failed one waits, because the crash handler registered it (ordos_platform::crash::install).
//! The log it writes is the one the process would have: the same lines, with the failed
//! process's pid.

#![cfg_attr(not(windows), allow(unused))]

#[cfg(windows)]
mod callbacks {
    use ordos_platform::crash::{Context, MAGIC, record};
    use std::ffi::c_void;
    use windows_sys::Win32::Foundation::{E_NOTIMPL, S_OK};
    use windows_sys::core::BOOL;
    use windows_sys::Win32::System::Diagnostics::Debug::ReadProcessMemory;
    use windows_sys::Win32::System::ErrorReporting::WER_RUNTIME_EXCEPTION_INFORMATION;
    use windows_sys::Win32::System::Threading::GetProcessId;
    use windows_sys::core::{HRESULT, PWSTR};

    const STATUS_FAIL_FAST: u32 = 0xc0000409;

    fn text(b: &[u8]) -> String {
        let end = b.iter().position(|c| *c == 0).unwrap_or(b.len());
        String::from_utf8_lossy(&b[..end]).into_owned()
    }

    /// Writes the failed process's crash log, if it is ours and its own handler didn't. Not
    /// claiming the crash leaves Windows' own report and dump as they were.
    ///
    /// # Safety
    /// Called by Windows' error reporting with its documented arguments.
    #[unsafe(no_mangle)]
    pub unsafe extern "system" fn OutOfProcessExceptionEventCallback(
        context: *const c_void,
        info: *const WER_RUNTIME_EXCEPTION_INFORMATION,
        claimed: *mut BOOL,
        _event: PWSTR,
        _size: *mut u32,
        _signatures: *mut u32,
    ) -> HRESULT {
        // SAFETY: Windows passes valid pointers; the context is the failed process's address.
        unsafe {
            *claimed = 0;
            let info = &*info;
            let mut c: Context = std::mem::zeroed();
            let mut got = 0usize;
            if ReadProcessMemory(info.hProcess, context, &mut c as *mut Context as *mut c_void, std::mem::size_of::<Context>(), &mut got) == 0
                || got != std::mem::size_of::<Context>()
                || c.magic != MAGIC
                || c.reported != 0
            {
                return S_OK;
            }
            let log = text(&c.log);
            let symbols = text(&c.symbols);
            if log.is_empty() {
                return S_OK;
            }
            let Ok(mut f) = std::fs::File::create(&log) else { return S_OK };
            // The lines are the failed process's, not this one's.
            let pid = GetProcessId(info.hProcess);
            let r = &info.exceptionRecord;
            let mut what = format!("exception 0x{:08x}", r.ExceptionCode as u32);
            if r.ExceptionCode as u32 == STATUS_FAIL_FAST && r.NumberParameters > 0 {
                // The codes a Rust build ends with, named: std::process::abort is
                // FAST_FAIL_FATAL_APP_EXIT, and the C runtime's invalid-argument handler
                // FAST_FAIL_INVALID_ARG.
                let code = r.ExceptionInformation[0];
                match code {
                    7 => what.push_str(" (fail-fast code 7, fatal app exit)"),
                    5 => what.push_str(" (fail-fast code 5, invalid argument to a C runtime function)"),
                    _ => what.push_str(&format!(" (fail-fast code {code})")),
                }
            }
            what.push_str(&format!(" at {:p}", r.ExceptionAddress));
            record(&mut f, pid, "tmux crashed", &[("what", &what)]);
            #[cfg(target_arch = "x86_64")]
            for (i, (function, at)) in ordos_platform::crash::stack(info.hProcess, info.hThread, &info.context, &symbols)
                .iter()
                .enumerate()
            {
                let n = i.to_string();
                let mut fields = vec![("frame", n.as_str()), ("function", function.as_str())];
                if let Some(at) = at {
                    fields.push(("at", at.as_str()));
                }
                record(&mut f, pid, "stack frame", &fields);
            }
            S_OK
        }
    }

    /// Windows asks for this only of a module that claims the crash.
    ///
    /// # Safety
    /// Called by Windows' error reporting.
    #[unsafe(no_mangle)]
    pub unsafe extern "system" fn OutOfProcessExceptionEventSignatureCallback(
        _context: *const c_void,
        _info: *const WER_RUNTIME_EXCEPTION_INFORMATION,
        _index: u32,
        _name: PWSTR,
        _name_size: *mut u32,
        _value: PWSTR,
        _value_size: *mut u32,
    ) -> HRESULT {
        E_NOTIMPL
    }

    /// Windows asks for this only of a module that claims the crash.
    ///
    /// # Safety
    /// Called by Windows' error reporting.
    #[unsafe(no_mangle)]
    pub unsafe extern "system" fn OutOfProcessExceptionEventDebuggerLaunchCallback(
        _context: *const c_void,
        _info: *const WER_RUNTIME_EXCEPTION_INFORMATION,
        _custom: *mut BOOL,
        _command: PWSTR,
        _size: *mut u32,
        _wait: *mut BOOL,
    ) -> HRESULT {
        E_NOTIMPL
    }
}
