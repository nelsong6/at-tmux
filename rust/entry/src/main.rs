//! The binary the regress scripts and the window tests run while the conversion is built
//! (`ordos-dev <role or command> ...`), standing in for ordos.exe.

fn main() {
    let args: Vec<std::ffi::OsString> = std::env::args_os().skip(1).collect();
    // The crash scripts start a thread at ordos_test_fault by its name in the PDB: kept in the
    // binary however the linker prunes.
    std::hint::black_box(ordos_test_fault as extern "system" fn(*const u8) -> u32);
    // `ordos-dev --stacks PID`: every thread's stack in that process (a hung test server's,
    // which the regress runner reads before ending it).
    if args.first().is_some_and(|a| a == "--stacks") {
        let pid = args.get(1).and_then(|p| p.to_str()).and_then(|p| p.parse().ok()).unwrap_or(0);
        std::process::exit(stacks(pid));
    }
    if let Some(status) = table_role(&args) {
        std::process::exit(status);
    }
    // The tests name their program table by file; ordos.exe hands in the one compiled into it.
    ordos_entry::set_programs_table(
        std::env::var_os("ORDOS_PROGRAMS_TABLE").and_then(|f| std::fs::read_to_string(f).ok()),
    );
    ordos_sessions::server::set_register(ordos_entry::register_all);
    ordos_sessions::server::client_hooks::set_lost_server(ordos_flight::lost_server);
    ordos_sessions::server::client_hooks::set_crashed(ordos_flight::crashed);
    std::process::exit(ordos_sessions::server::command(args));
}

/// A role ordos.exe has compiled in and this binary hasn't (fzt-automate, for the session
/// set's compiled resume `<world file> fzt-automate resume-claude <id>`, and the at menu's
/// resident program): when this binary's own file name (a copy named `fzt-automate.exe` on the
/// test's PATH, as the world finds its role) or else its first word names a program in the
/// table ORDOS_PROGRAMS_TABLE names, that program's entry runs with the table's words after its
/// role and this call's remaining words after that, and its status is this binary's. The tests
/// define their stand-ins there; ordos.exe never takes this path.
fn table_role(args: &[std::ffi::OsString]) -> Option<i32> {
    let table = std::fs::read_to_string(std::env::var_os("ORDOS_PROGRAMS_TABLE")?).ok()?;
    let (programs, _) = ordos_roles::programs::read(&table);
    let stem = std::env::current_exe()
        .ok()
        .and_then(|p| p.file_stem().and_then(|s| s.to_str()).map(str::to_owned))
        .unwrap_or_default();
    let (p, rest) = match programs.iter().find(|p| p.name == stem) {
        Some(p) => (p, args),
        None => {
            let role = args.first()?.to_str()?;
            if role.is_empty() || role.starts_with('-') {
                return None;
            }
            (programs.iter().find(|p| p.name == role)?, &args[1..])
        }
    };
    // The table's words are led by the role itself, as the world's are.
    let lead = p.args.iter().skip(usize::from(p.args.first().is_some_and(|a| *a == p.name)));
    let status = std::process::Command::new(&p.entry).args(lead).args(rest).status();
    Some(match status {
        Ok(s) => s.code().unwrap_or(1),
        Err(e) => {
            eprintln!("can't start {}: {e}", p.entry);
            1
        }
    })
}

/// Faults reading `p`: the crash scripts (win32-crash.ps1) start a thread here with an
/// argument of 1, as the C's tests started one at xstrdup. The dev binary only.
#[no_mangle]
pub extern "system" fn ordos_test_fault(p: *const u8) -> u32 {
    // SAFETY: none; reading a bad address is the point.
    u32::from(unsafe { std::ptr::read_volatile(p) })
}

/// Prints every thread's stack in process `pid`, each suspended while it is read, with the
/// symbols beside its exe (P1's stack walk, the WER helper's). Windows only; 1 if it can't.
#[cfg(all(windows, target_arch = "x86_64"))]
fn stacks(pid: u32) -> i32 {
    use windows_sys::Win32::Foundation::{CloseHandle, INVALID_HANDLE_VALUE};
    use windows_sys::Win32::System::Diagnostics::Debug::{GetThreadContext, CONTEXT};
    use windows_sys::Win32::System::Diagnostics::ToolHelp::{
        CreateToolhelp32Snapshot, Thread32First, Thread32Next, TH32CS_SNAPTHREAD, THREADENTRY32,
    };
    use windows_sys::Win32::System::Threading::{
        OpenProcess, OpenThread, QueryFullProcessImageNameW, ResumeThread, SuspendThread,
        PROCESS_QUERY_INFORMATION, PROCESS_VM_READ, THREAD_GET_CONTEXT, THREAD_QUERY_INFORMATION,
        THREAD_SUSPEND_RESUME,
    };
    // SAFETY: OS calls on handles this function opens and closes; the context is the OS's to fill.
    unsafe {
        let process = OpenProcess(PROCESS_QUERY_INFORMATION | PROCESS_VM_READ, 0, pid);
        if process.is_null() {
            eprintln!("--stacks: can't open process {pid}");
            return 1;
        }
        let mut name = [0u16; 1024];
        let mut len = name.len() as u32;
        let exe = if QueryFullProcessImageNameW(process, 0, name.as_mut_ptr(), &mut len) != 0 {
            String::from_utf16_lossy(&name[..len as usize])
        } else {
            String::new()
        };
        let folder = std::path::Path::new(&exe).parent().map(|p| p.display().to_string()).unwrap_or_default();
        // ORDOS_SYMBOLS adds folders to search (the regress runner's copy of the exe has its
        // PDB only in the build's folder).
        let folder = match std::env::var("ORDOS_SYMBOLS") {
            Ok(more) if !more.is_empty() => format!("{folder};{more}"),
            _ => folder,
        };
        println!("process {pid} {exe}");
        let snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
        if snap == INVALID_HANDLE_VALUE {
            CloseHandle(process);
            return 1;
        }
        let mut te: THREADENTRY32 = std::mem::zeroed();
        te.dwSize = std::mem::size_of::<THREADENTRY32>() as u32;
        let mut more = Thread32First(snap, &mut te) != 0;
        while more {
            if te.th32OwnerProcessID == pid {
                let tid = te.th32ThreadID;
                let thread = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, 0, tid);
                if !thread.is_null() {
                    SuspendThread(thread);
                    let mut ctx: CONTEXT = std::mem::zeroed();
                    // CONTEXT_FULL on x64.
                    ctx.ContextFlags = 0x0010_000B;
                    println!("thread {tid}:");
                    if GetThreadContext(thread, &mut ctx) != 0 {
                        for (function, at) in ordos_platform::crash::stack(process, thread, &ctx, &folder) {
                            println!("  {function} {}", at.unwrap_or_default());
                        }
                    }
                    ResumeThread(thread);
                    CloseHandle(thread);
                }
            }
            more = Thread32Next(snap, &mut te) != 0;
        }
        CloseHandle(snap);
        CloseHandle(process);
    }
    0
}

#[cfg(not(all(windows, target_arch = "x86_64")))]
fn stacks(_pid: u32) -> i32 {
    eprintln!("--stacks: Windows x86_64 only");
    1
}
