//! The binary the regress scripts and the window tests run while the conversion is built
//! (`ordos-dev <role or command> ...`), standing in for ordos.exe.

fn main() {
    let args: Vec<std::ffi::OsString> = std::env::args_os().skip(1).collect();
    // The crash scripts start a thread at ordos_test_fault by its name in the PDB: kept in the
    // binary however the linker prunes.
    std::hint::black_box(ordos_test_fault as extern "system" fn(*const u8) -> u32);
    if let Some(status) = table_role(&args) {
        std::process::exit(status);
    }
    ordos_sessions::server::set_register(ordos_entry::register_all);
    ordos_sessions::server::client_hooks::set_lost_server(ordos_flight::lost_server);
    ordos_sessions::server::client_hooks::set_crashed(ordos_flight::crashed);
    std::process::exit(ordos_sessions::server::command(args));
}

/// A role ordos.exe has compiled in and this binary hasn't (fzt-automate, for the session
/// set's compiled resume `<world file> fzt-automate resume-claude <id>`): when the first word
/// names a program in the table ORDOS_PROGRAMS_TABLE names, that program's entry runs with the
/// table's words after its role and this call's words after that, and its status is this
/// binary's. The tests define their stand-ins there; ordos.exe never takes this path.
fn table_role(args: &[std::ffi::OsString]) -> Option<i32> {
    let role = args.first()?.to_str()?;
    if role.is_empty() || role.starts_with('-') {
        return None;
    }
    let table = std::fs::read_to_string(std::env::var_os("ORDOS_PROGRAMS_TABLE")?).ok()?;
    let (programs, _) = ordos_roles::programs::read(&table);
    let p = programs.into_iter().find(|p| p.name == role)?;
    // The table's words are led by the role itself, as the world's are.
    let lead = p.args.iter().skip(usize::from(p.args.first().is_some_and(|a| a == role)));
    let status = std::process::Command::new(&p.entry)
        .args(lead)
        .args(&args[1..])
        .status();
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
