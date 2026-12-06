//! The world's jobs on Windows (osdep-windows.c): each program the sessions role starts (a
//! pane's, a popup's, a job's, a role's) runs in a Windows job of its own, which every process
//! it starts joins and none may leave, so naming what a pane runs asks the job for its few
//! processes instead of walking every process on the machine (a snapshot of the whole table
//! took ~8 ms a pane, TMUX-132). The job is named for its first program's pid and start, so a
//! build the server moves to finds the same one.
//!
//! The job is also the program's lifetime (kb ordos-container-is-lifetime): it ends everything
//! in it when its program ends or its pane closes ([`end`]), or when the last handle to it
//! closes: the sessions role's, so a world that ends leaves nothing running. The new build
//! opens every job by its name before the old one exits ([`keep`]). The one way out is a
//! program handed to Windows (hand-outside), which never enters a job of the world's, and a
//! Windows program past the fence, which is kept when its job ends ([`end`]).
//!
//! A thread of its own keeps what each pane is running (TMUX-266): each job tells a completion
//! port when a process joins or leaves it, and only then is its pane named again; a name that
//! changed wakes the server (SIGUSR1) to redraw what shows it. The same notifications keep the
//! world's record of every process started under a role or pane ([`processes`]; kb
//! ordos-records-processes-per-role). Nothing re-reads on a timer.

use std::collections::VecDeque;
use std::ffi::c_void;
use std::os::windows::fs::OpenOptionsExt;
use std::os::windows::io::OwnedHandle;
use std::path::Path;
use std::sync::{Mutex, MutexGuard, OnceLock};

use windows_sys::Win32::Foundation::{
    ERROR_ALREADY_EXISTS, ERROR_MORE_DATA, GetLastError, HANDLE, INVALID_HANDLE_VALUE,
};
use windows_sys::Win32::Storage::FileSystem::{
    BY_HANDLE_FILE_INFORMATION, GetFileInformationByHandle, SYNCHRONIZE,
};
use windows_sys::Win32::System::Diagnostics::Debug::IMAGE_SUBSYSTEM_WINDOWS_GUI;
use windows_sys::Win32::System::Diagnostics::ToolHelp::{
    CreateToolhelp32Snapshot, PROCESSENTRY32W, Process32FirstW, Process32NextW, TH32CS_SNAPPROCESS,
};
use windows_sys::Win32::System::IO::{CreateIoCompletionPort, GetQueuedCompletionStatus, OVERLAPPED};
use windows_sys::Win32::System::JobObjects::{
    AssignProcessToJobObject, CreateJobObjectW, IsProcessInJob,
    JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE, JOBOBJECT_ASSOCIATE_COMPLETION_PORT,
    JOBOBJECT_BASIC_ACCOUNTING_INFORMATION, JOBOBJECT_EXTENDED_LIMIT_INFORMATION,
    JobObjectAssociateCompletionPortInformation, JobObjectBasicAccountingInformation,
    JobObjectBasicProcessIdList, JobObjectExtendedLimitInformation, OpenJobObjectW,
    QueryInformationJobObject, SetInformationJobObject, TerminateJobObject,
};
use windows_sys::Win32::System::ProcessStatus::{K32GetProcessMemoryInfo, PROCESS_MEMORY_COUNTERS, PROCESS_MEMORY_COUNTERS_EX};
use windows_sys::Win32::System::SystemServices::{
    JOB_OBJECT_MSG_ABNORMAL_EXIT_PROCESS, JOB_OBJECT_MSG_ACTIVE_PROCESS_ZERO,
    JOB_OBJECT_MSG_EXIT_PROCESS, JOB_OBJECT_MSG_NEW_PROCESS,
};
use windows_sys::Win32::System::Threading::{
    GetExitCodeProcess, INFINITE, PROCESS_QUERY_LIMITED_INFORMATION, PROCESS_SET_QUOTA,
    PROCESS_TERMINATE, PROCESS_VM_READ, TerminateProcess, WaitForSingleObject,
};

use crate::State;
use crate::win::{self, owned, raw};

/// OpenJobObjectW's access: everything (JOB_OBJECT_ALL_ACCESS).
const JOB_OBJECT_ALL_ACCESS: u32 = 0x1F001F;

struct PaneJob {
    pid: u32,
    start: u64,
    process: OwnedHandle,
    job: OwnedHandle,
    /// Its first program's name for it; a successor keeps it.
    name: String,
    /// Its notifications' key, from its name.
    key: usize,
    /// It tells this server's port.
    told: bool,
}

/// The table is the server's and the naming thread's.
static JOBS: Mutex<Vec<PaneJob>> = Mutex::new(Vec::new());

/// What each pane asked about runs (None: nothing could be named).
static NAMES: Mutex<Vec<(u32, Option<String>)>> = Mutex::new(Vec::new());

/// The completion port every job of the world's tells; a job takes one port, once, so the
/// build the server moves to is handed this one.
static PORT: Mutex<Option<OwnedHandle>> = Mutex::new(None);
static NAMES_THREAD: OnceLock<()> = OnceLock::new();

/// The programs whose jobs tell another server's port, as the older build knew them.
static UNTOLD: Mutex<Vec<u32>> = Mutex::new(Vec::new());

fn lock<T>(m: &Mutex<T>) -> MutexGuard<'_, T> {
    m.lock().unwrap_or_else(|e| e.into_inner())
}

/// A job's notifications' key: FNV-1a of its name's UTF-16 units, never 0 (win32_job_key).
fn job_key(name: &str) -> usize {
    let mut h: u64 = 14695981039346656037;
    for c in name.encode_utf16() {
        h ^= c as u64;
        h = h.wrapping_mul(1099511628211);
    }
    if h == 0 { 1 } else { h as usize }
}

/// The port's raw handle, made if none (and its thread started).
fn names_start() -> Option<HANDLE> {
    let mut port = lock(&PORT);
    if port.is_none() {
        // SAFETY: a new port with no file; one concurrent thread.
        *port = owned(unsafe {
            CreateIoCompletionPort(INVALID_HANDLE_VALUE, std::ptr::null_mut(), 0, 1)
        });
    }
    let h = port.as_ref().map(raw)?;
    drop(port);
    NAMES_THREAD.get_or_init(|| {
        let h = h as usize;
        let _ = std::thread::Builder::new()
            .name("ordos-pane-names".into())
            .stack_size(256 * 1024)
            .spawn(move || names_thread(h as HANDLE));
    });
    Some(h)
}

/// Has `job` tell the port when a process joins or leaves it: whether it does. A job an older
/// build made already tells the port that build handed over (and refuses another), which is
/// this one; a job another server made (a moved pane's) tells that server's, never this one's.
fn job_tell(job: HANDLE, key: usize, existed: bool) -> bool {
    let Some(port) = names_start() else { return false };
    let acp = JOBOBJECT_ASSOCIATE_COMPLETION_PORT {
        CompletionKey: key as *mut c_void,
        CompletionPort: port,
    };
    // SAFETY: acp is the structure this information class takes.
    let ok = unsafe {
        SetInformationJobObject(
            job,
            JobObjectAssociateCompletionPortInformation,
            &acp as *const _ as *const c_void,
            std::mem::size_of_val(&acp) as u32,
        )
    };
    ok != 0 || existed
}

/// The move: the port, copied into the new build (`child`), the moved panes' jobs that tell
/// another server's port, and the ended process records, as entries of the state the move
/// carries (win32_pane_names_export). The format of the state is the C's.
pub fn names_export(child: &crate::process::Process, state: &mut dyn State) {
    untold_export(state);
    let port = lock(&PORT).as_ref().map(raw);
    let Some(port) = port else { return };
    let Ok(value) = win::duplicate_into(port, child.raw()) else { return };
    state.set("@ordos-names-port", value.to_string());
    procs_export(state);
}

fn untold_export(state: &mut dyn State) {
    let list: Vec<String> = lock(&JOBS)
        .iter()
        .filter(|j| !j.told)
        .map(|j| j.pid.to_string())
        .collect();
    if !list.is_empty() {
        state.set("@ordos-untold-jobs", list.join(","));
    }
}

fn untold_import(state: &mut dyn State) {
    let Some(text) = state.get("@ordos-untold-jobs") else { return };
    let mut untold = lock(&UNTOLD);
    for part in text.split(',') {
        let digits: String = part.chars().take_while(char::is_ascii_digit).collect();
        match digits.parse::<u32>() {
            Ok(pid) => untold.push(pid),
            Err(_) => break,
        }
    }
    drop(untold);
    state.remove("@ordos-untold-jobs");
}

/// Whether the older build's job for `pid` told another server's port (taken off the list).
fn untold_take(pid: u32) -> bool {
    let mut untold = lock(&UNTOLD);
    match untold.iter().position(|p| *p == pid) {
        Some(i) => {
            untold.swap_remove(i);
            true
        }
        None => false,
    }
}

/// The new build: the port the older build handed over, if it did, before any job is held
/// (win32_pane_names_import), with its records.
pub fn names_import(state: &mut dyn State) {
    untold_import(state);
    let Some(text) = state.get("@ordos-names-port") else { return };
    {
        let mut port = lock(&PORT);
        if port.is_none() && !text.is_empty() {
            *port = text.parse::<u64>().ok().and_then(win::adopt);
        }
    }
    state.remove("@ordos-names-port");
    procs_import(state);
}

/// Puts `pid` in `job` if it is still the process that started at `start` (0: any).
fn job_assign(job: HANDLE, pid: u32, start: u64) {
    let Some(h) = win::open_process(
        pid,
        PROCESS_SET_QUOTA | PROCESS_TERMINATE | PROCESS_QUERY_LIMITED_INFORMATION,
    ) else {
        return;
    };
    if start == 0 || win::handle_start(raw(&h)) == start {
        // SAFETY: both handles are ours.
        unsafe { AssignProcessToJobObject(job, raw(&h)) };
    }
}

/// Puts a program that was running before it had a job, and everything under it, in its job,
/// from one look at the process table. A child counts only if it started after its parent, or
/// its parent pid was reused.
fn job_adopt(job: HANDLE, pid: u32, start: u64) {
    let mut all: Vec<(u32, u32)> = Vec::new();
    // SAFETY: a snapshot we own, walked with an entry of the right size.
    unsafe {
        let Some(snap) = owned(CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0)) else { return };
        let mut pe: PROCESSENTRY32W = std::mem::zeroed();
        pe.dwSize = std::mem::size_of::<PROCESSENTRY32W>() as u32;
        let mut ok = Process32FirstW(raw(&snap), &mut pe);
        while ok != 0 {
            all.push((pe.th32ProcessID, pe.th32ParentProcessID));
            ok = Process32NextW(raw(&snap), &mut pe);
        }
    }
    let mut starts = vec![0u64; all.len()];
    let mut tree: Vec<(u32, u64)> = vec![(pid, start)];
    let mut i = 0;
    while i < tree.len() {
        let (parent, parent_start) = tree[i];
        for j in 0..all.len() {
            if all[j].1 != parent || all[j].0 == parent {
                continue;
            }
            if starts[j] == 0 {
                starts[j] = win::process_start(all[j].0);
            }
            if starts[j] == 0 || starts[j] < parent_start {
                continue;
            }
            all[j].1 = 0; // Not again.
            tree.push((all[j].0, starts[j]));
        }
        i += 1;
    }
    for (p, s) in tree {
        job_assign(job, p, s);
    }
}

/// Forgets the jobs of programs that have ended.
fn prune(jobs: &mut Vec<PaneJob>) {
    jobs.retain(|j| !win::signalled(raw(&j.process)));
}

/// The job the world holds for `pid`'s program, never made here: a pid whose program has
/// ended may be another process's now.
fn find(jobs: &[PaneJob], pid: u32) -> Option<usize> {
    jobs.iter()
        .position(|j| j.pid == pid && !win::signalled(raw(&j.process)))
}

fn set_kill_on_close(job: HANDLE, on: bool) {
    // SAFETY: a zeroed structure is "no limits"; the flag is the one we want.
    unsafe {
        let mut limits: JOBOBJECT_EXTENDED_LIMIT_INFORMATION = std::mem::zeroed();
        if on {
            limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        }
        SetInformationJobObject(
            job,
            JobObjectExtendedLimitInformation,
            &limits as *const _ as *const c_void,
            std::mem::size_of_val(&limits) as u32,
        );
    }
}

/// The job of the program `pid`, made if it has none (a program still suspended goes in alone,
/// otherwise what it has started is adopted); or with `given`, the job of that name a running
/// build holds (an older one handing over, or the server a pane moved from): opened, never
/// made, and only if the job says `pid` is in it, so a successor (whose pid and start are not
/// in the name) is found (TMUX-282) and a pid reused by a stranger gets none (cebc3980).
/// Called with the table locked; returns the entry's index.
fn job_named(jobs: &mut Vec<PaneJob>, pid: u32, suspended: bool, given: Option<&str>) -> Option<usize> {
    let process = win::open_process(pid, SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION)?;
    let start = win::handle_start(raw(&process));
    if let Some(i) = jobs.iter().position(|j| j.pid == pid && j.start == start) {
        return Some(i);
    }
    prune(jobs);

    let (name, job, existed) = match given {
        Some(given) => {
            let w = win::wide(given);
            // SAFETY: opens a job by name; the handle is ours.
            let job = owned(unsafe { OpenJobObjectW(JOB_OBJECT_ALL_ACCESS, 0, w.as_ptr()) })?;
            let mut inside = 0;
            // SAFETY: both handles are ours.
            if unsafe { IsProcessInJob(raw(&process), raw(&job), &mut inside) } == 0 || inside == 0 {
                return None;
            }
            (given.to_owned(), job, true)
        }
        None => {
            let name = format!("Local\\tmux-pane-{pid}-{start}");
            let w = win::wide(&name);
            // SAFETY: makes (or opens) a named job; the handle is ours.
            let h = unsafe { CreateJobObjectW(std::ptr::null(), w.as_ptr()) };
            // SAFETY: read straight after the call.
            let existed = unsafe { GetLastError() } == ERROR_ALREADY_EXISTS;
            (name, owned(h)?, existed)
        }
    };
    // Set on a job that already exists too: one an older build made, the cutover's tmux.exe
    // included, allowed breakaway and outlived its handles.
    set_kill_on_close(raw(&job), true);
    let key = job_key(&name);
    let mut told = job_tell(raw(&job), key, existed);
    if existed && untold_take(pid) {
        told = false;
    }
    if existed {
        // An older build's job told its port of what joined it; read it now.
        procs_read_job(raw(&job), key, pid);
    } else if suspended {
        job_assign(raw(&job), pid, start);
    } else {
        job_adopt(raw(&job), pid, start);
    }
    jobs.push(PaneJob { pid, start, process, job, name, key, told });
    Some(jobs.len() - 1)
}

/// Gives a program made suspended its job before it starts anything; false when it has none,
/// and then it must not run (win32_pane_job_start).
pub fn start(pid: u32) -> bool {
    job_named(&mut lock(&JOBS), pid, true, None).is_some()
}

/// Holds the job of a program an older build started, by its name: the new build does this for
/// every one before the old build exits, so no job loses its last handle (win32_pane_job_keep).
pub fn keep(pid: u32) {
    job_named(&mut lock(&JOBS), pid, false, None);
}

/// [`keep`] for a job named `name`, which a successor holds (win32_pane_job_keep_named).
pub fn keep_named(pid: u32, name: &str) {
    job_named(&mut lock(&JOBS), pid, false, Some(name));
}

/// Puts `next`, made suspended, in `owner`'s job as its successor: the job is `next`'s from now
/// on, so `owner`'s end ends nothing (win32_pane_job_join).
pub fn join(owner: u32, next: u32) -> bool {
    let Some(h) = win::open_process(
        next,
        PROCESS_SET_QUOTA | PROCESS_TERMINATE | PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE,
    ) else {
        return false;
    };
    let mut jobs = lock(&JOBS);
    let Some(j) = jobs.iter_mut().find(|j| j.pid == owner) else { return false };
    // SAFETY: both handles are ours.
    if unsafe { AssignProcessToJobObject(raw(&j.job), raw(&h)) } == 0 {
        return false;
    }
    let Ok(process) = win::duplicate(raw(&h)) else { return false };
    j.process = process;
    j.pid = next;
    j.start = win::handle_start(raw(&h));
    true
}

/// The job whose program is `from` is `to`'s again (a successor that died before it was up;
/// its asker `to` is in the same job) (win32_pane_job_rekey).
pub fn rekey(from: u32, to: u32) -> bool {
    let Some(process) = win::open_process(to, SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION) else {
        return false;
    };
    let mut jobs = lock(&JOBS);
    let Some(j) = jobs.iter_mut().find(|j| j.pid == from) else { return false };
    j.start = win::handle_start(raw(&process));
    j.process = process;
    j.pid = to;
    true
}

/// The name of `pid`'s job, as the move carries it, or "" (win32_pane_job_name).
pub fn name(pid: u32) -> String {
    lock(&JOBS)
        .iter()
        .find(|j| j.pid == pid)
        .map(|j| j.name.clone())
        .unwrap_or_default()
}

/// A pane moving to another server takes its job with it (kb ordos-container-is-lifetime): a
/// handle to it is copied into `child`, the receiving server, which holds it from then, and this
/// server forgets it without ending anything. The job's name and the copy's value there, for
/// [`take`]; None if `pid` has no job here (win32_pane_job_hand).
pub fn hand(pid: u32, child: &crate::process::Process) -> Option<(String, u64)> {
    let mut jobs = lock(&JOBS);
    let i = jobs.iter().position(|j| j.pid == pid)?;
    let value = win::duplicate_into(raw(&jobs[i].job), child.raw()).ok()?;
    let j = jobs.swap_remove(i);
    Some((j.name, value))
}

/// A move that didn't happen: closes the copy of a job's handle [`hand`] gave process
/// `child` (its value there), so nothing of the job stays in it. The job itself is taken back
/// with [`keep_named`] (server-upgrade.c's DuplicateHandle with DUPLICATE_CLOSE_SOURCE).
pub fn close_given(child: &crate::process::Process, handle: u64) -> bool {
    handle != 0 && win::close_in(child.raw(), handle).is_ok()
}

/// The receiving side of [`hand`]: hold the moved pane's job by its name as this server's own,
/// then close the copy the old server gave. The job keeps telling the port of the server that
/// made it, so this server names the pane from the job each time it is asked, never from a
/// copy kept for notifications that won't come (win32_pane_job_take).
pub fn take(pid: u32, name: &str, handle: u64) {
    if name.is_empty() {
        keep(pid);
    } else {
        keep_named(pid, name);
    }
    if handle != 0 {
        drop(win::adopt(handle));
    }
    for j in lock(&JOBS).iter_mut().filter(|j| j.pid == pid) {
        j.told = false;
    }
}

/// Whether `pid`'s job tells this server when a process joins or leaves it.
fn told(pid: u32) -> bool {
    lock(&JOBS).iter().find(|j| j.pid == pid).is_some_and(|j| j.told)
}

/// Whether `path`'s program is a Windows program: its image's subsystem (the PE optional
/// header's) is the Windows GUI's, not the console's.
fn image_is_gui(path: &Path) -> bool {
    use std::io::{Read, Seek, SeekFrom};
    let Ok(mut f) = std::fs::File::open(path) else { return false };
    let mut dos = [0u8; 64];
    if f.read_exact(&mut dos).is_err() || &dos[..2] != b"MZ" {
        return false;
    }
    let offset = u32::from_le_bytes([dos[0x3c], dos[0x3d], dos[0x3e], dos[0x3f]]);
    let mut nt = [0u8; 4 + 20 + 70];
    if f.seek(SeekFrom::Start(offset as u64)).is_err() || f.read_exact(&mut nt).is_err() {
        return false;
    }
    if &nt[..4] != b"PE\0\0" {
        return false;
    }
    // Subsystem: 68 bytes into the optional header, PE32 or PE32+.
    let subsystem = u16::from_le_bytes([nt[4 + 20 + 68], nt[4 + 20 + 69]]);
    subsystem == IMAGE_SUBSYSTEM_WINDOWS_GUI
}

/// A file's volume and index, its identity across hard links.
fn file_identity(path: &Path) -> Option<(u32, u32, u32)> {
    let f = std::fs::OpenOptions::new().access_mode(0).open(path).ok()?;
    // SAFETY: info is filled by the call on a file we hold open.
    unsafe {
        let mut info: BY_HANDLE_FILE_INFORMATION = std::mem::zeroed();
        if GetFileInformationByHandle(raw(&f), &mut info) == 0 {
            return None;
        }
        Some((info.dwVolumeSerialNumber, info.nFileIndexHigh, info.nFileIndexLow))
    }
}

/// Whether `path` is the world's own file: ordos.exe or a hard link to it.
fn image_is_world(path: &Path) -> bool {
    static WORLD: OnceLock<Option<(u32, u32, u32)>> = OnceLock::new();
    if path
        .file_name()
        .is_some_and(|b| b.to_string_lossy().eq_ignore_ascii_case("ordos.exe"))
    {
        return true;
    }
    let Some(world) = *WORLD.get_or_init(|| win::module_file().and_then(|f| file_identity(&f))) else {
        return false;
    };
    file_identity(path) == Some(world)
}

/// The pids in a job, or None.
fn job_pids(job: HANDLE) -> Option<Vec<u32>> {
    let mut room = 64usize;
    loop {
        // The header's two counts fill the first u64; the list's ULONG_PTRs follow.
        let mut buf = vec![0u64; 1 + room];
        // SAFETY: buf is room ids plus the header, as the size says.
        let ok = unsafe {
            QueryInformationJobObject(
                job,
                JobObjectBasicProcessIdList,
                buf.as_mut_ptr() as *mut c_void,
                (buf.len() * 8) as u32,
                std::ptr::null_mut(),
            )
        };
        if ok != 0 {
            let n = (buf[0] >> 32) as usize;
            return Some(buf[1..1 + n.min(room)].iter().map(|p| *p as u32).collect());
        }
        // SAFETY: read straight after the call.
        if unsafe { GetLastError() } != ERROR_MORE_DATA {
            return None;
        }
        room *= 4;
    }
}

/// Ends what is in `job`, except what is handed to Windows (kb
/// ordos-windows-apps-handed-to-windows): a Windows program past the fence (a Windows GUI image
/// that isn't the world's own file) and what it started. A guest shell can't ask the world to
/// hand its notepad over, so the world reads it from the job when the job ends: the facts it
/// reads don't change, so a build that adopted the job decides as the one that made it would.
/// What is kept stays in a job nobody holds, which no longer ends it.
fn end_keeping_apps(job: HANDLE) {
    let mut any = false;
    for _pass in 0..8 {
        let Some(list) = job_pids(job) else { break };
        let mut kept: Vec<(u32, u64)> = Vec::new();
        // The Windows programs...
        for &pid in &list {
            let Some(h) = win::open_process(pid, PROCESS_QUERY_LIMITED_INFORMATION) else {
                continue;
            };
            if let Some(path) = win::handle_image(raw(&h)) {
                if image_is_gui(&path) && !image_is_world(&path) {
                    kept.push((pid, win::handle_start(raw(&h))));
                }
            }
        }
        // ...then what descends from them, to a fixed point.
        loop {
            let mut changed = false;
            for &pid in &list {
                if kept.iter().any(|(k, _)| *k == pid) {
                    continue;
                }
                let Some(h) = win::open_process(pid, PROCESS_QUERY_LIMITED_INFORMATION) else {
                    continue;
                };
                let parent = win::handle_parent(raw(&h));
                let start = win::handle_start(raw(&h));
                if kept.iter().any(|(k, ks)| *k == parent && *ks <= start) {
                    kept.push((pid, start));
                    changed = true;
                }
            }
            if !changed {
                break;
            }
        }
        if !kept.is_empty() {
            any = true;
        }
        // Everything else ends; again for anything it started as it went.
        let mut ended = false;
        if !any {
            // SAFETY: a job we hold.
            unsafe { TerminateJobObject(job, 1) };
        } else {
            for &pid in &list {
                if kept.iter().any(|(k, _)| *k == pid) {
                    continue;
                }
                let Some(h) = win::open_process(
                    pid,
                    PROCESS_TERMINATE | SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION,
                ) else {
                    continue;
                };
                // By the job's word, not the pid: one that ended since may be a stranger's.
                let mut inside = 0;
                // SAFETY: handles we hold.
                if unsafe { IsProcessInJob(raw(&h), job, &mut inside) } == 0 || inside == 0 {
                    continue;
                }
                if !win::signalled(raw(&h)) {
                    // SAFETY: a process of the job's, ours to end.
                    unsafe {
                        TerminateProcess(raw(&h), 1);
                        WaitForSingleObject(raw(&h), 1000);
                    }
                    ended = true;
                }
            }
        }
        if !any || !ended {
            break;
        }
    }
    if any {
        // Closing the world's handle no longer ends what is kept.
        set_kill_on_close(job, false);
    }
}

/// The program `pid` has ended, or its pane has closed: ends everything left in its job but
/// what is handed to Windows, and forgets it. A program with no job is left alone.
pub fn end(pid: u32) {
    if pid == 0 {
        return;
    }
    let mut jobs = lock(&JOBS);
    if let Some(i) = jobs.iter().position(|j| j.pid == pid) {
        let j = jobs.swap_remove(i);
        end_keeping_apps(raw(&j.job));
    }
}

/// The world is ending: every job of its ends as one whose program ended, keeping the Windows
/// programs handed to Windows (win32_pane_jobs_end_all).
pub fn end_all() {
    let mut jobs = lock(&JOBS);
    while let Some(j) = jobs.pop() {
        end_keeping_apps(raw(&j.job));
    }
}

/// Every process in `pid`'s job (its program's included), never a process-table scan.
pub fn pids(pid: u32) -> Vec<u32> {
    let jobs = lock(&JOBS);
    match jobs.iter().find(|j| j.pid == pid) {
        Some(j) => job_pids(raw(&j.job)).unwrap_or_default(),
        None => Vec::new(),
    }
}

/// The program whose job of the world's holds `pid` (a pane's, a role's, a job's or a popup's),
/// or None: the world's own record of what it runs, read from its jobs (win32_job_holder).
pub fn holder(pid: u32) -> Option<u32> {
    if pid == 0 {
        return None;
    }
    let h = win::open_process(pid, PROCESS_QUERY_LIMITED_INFORMATION)?;
    let jobs = lock(&JOBS);
    if jobs.iter().any(|j| j.pid == pid) {
        return Some(pid);
    }
    jobs.iter()
        .find(|j| {
            let mut inside = 0;
            // SAFETY: handles we hold.
            unsafe { IsProcessInJob(raw(&h), raw(&j.job), &mut inside) != 0 && inside != 0 }
        })
        .map(|j| j.pid)
}

/// Whether `a` and `b` are one process or in one job of the world's (win32_pid_same_job).
pub fn same_job(a: u32, b: u32) -> bool {
    if a == 0 || b == 0 {
        return false;
    }
    if a == b {
        return true;
    }
    matches!((holder(a), holder(b)), (Some(x), Some(y)) if x == y)
}

/// The program whose job's notifications come with `key`, or 0.
fn job_of_key(key: usize) -> u32 {
    lock(&JOBS).iter().find(|j| j.key == key).map_or(0, |j| j.pid)
}

// The world's record of every process started under a role or a pane, from the jobs' own
// notifications. Ended processes are kept to PROC_KEEP_ENDED in the world and PROC_KEEP_JOB of
// any one job, oldest first out, each command line cut at PROC_LINE_MAX: enough to trace what a
// role ran lately in under 3 MB, and one busy role can't push every other's history out.

const PROC_KEEP_ENDED: usize = 2048;
const PROC_KEEP_JOB: usize = 256;
const PROC_LINE_MAX: usize = 1024;

struct ProcRec {
    pid: u32,
    parent: u32,
    owner: u32,
    key: usize,
    start: u64,
    end: u64,
    exit: u32,
    image: String,
    line: String,
    /// While it runs.
    handle: Option<OwnedHandle>,
}

#[derive(Default)]
struct Procs {
    running: Vec<ProcRec>,
    /// Oldest first.
    ended: VecDeque<ProcRec>,
}

static PROCS: Mutex<Procs> = Mutex::new(Procs {
    running: Vec::new(),
    ended: VecDeque::new(),
});

/// Drops the oldest ended records past the bounds; `key`'s job is the one that grew.
fn procs_trim(p: &mut Procs, key: usize) {
    let n = p.ended.iter().filter(|r| r.key == key).count();
    if n > PROC_KEEP_JOB {
        if let Some(i) = p.ended.iter().position(|r| r.key == key) {
            p.ended.remove(i);
        }
    }
    while p.ended.len() > PROC_KEEP_ENDED {
        p.ended.pop_front();
    }
}

/// `p.running[i]` has ended: its end and exit code, kept with the ended.
fn procs_end(p: &mut Procs, i: usize) {
    let mut r = p.running.remove(i);
    if let Some(h) = r.handle.take() {
        let mut code = 0u32;
        // SAFETY: a process handle we hold.
        if unsafe { GetExitCodeProcess(raw(&h), &mut code) } == 0 {
            code = 0;
        }
        r.exit = code;
        r.end = win::handle_end(raw(&h));
    }
    let key = r.key;
    p.ended.push_back(r);
    procs_trim(p, key);
}

/// Records `pid`, which has joined the job whose notifications come with `key` and whose
/// program is `owner`. Once only: a process adopted into a job is told by its job and read from
/// it both.
fn procs_add(pid: u32, key: usize, owner: u32) {
    let h = win::open_process(pid, PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE);
    let start = h.as_ref().map_or(0, |h| win::handle_start(raw(h)));
    if lock(&PROCS).running.iter().any(|r| r.pid == pid && r.start == start) {
        return;
    }
    let mut r = ProcRec {
        pid,
        parent: 0,
        owner,
        key,
        start,
        end: 0,
        exit: 0,
        image: String::new(),
        line: String::new(),
        handle: None,
    };
    let Some(h) = h else {
        // It ended before it could be read: what is known is kept.
        let mut p = lock(&PROCS);
        p.ended.push_back(r);
        procs_trim(&mut p, key);
        return;
    };
    r.parent = win::handle_parent(raw(&h));
    r.image = win::handle_image(raw(&h))
        .map(|p| {
            let w: Vec<u16> = std::os::windows::ffi::OsStrExt::encode_wide(p.as_os_str()).collect();
            win::proc_text(&w, win::MAX_PATH_LEN * 3)
        })
        .unwrap_or_default();
    r.line = win::handle_command_line(raw(&h), PROC_LINE_MAX);
    r.handle = Some(h);
    lock(&PROCS).running.push(r);
}

/// A job told the naming thread a process joined or left it.
fn procs_note(message: u32, key: usize, pid: u32) {
    match message {
        JOB_OBJECT_MSG_NEW_PROCESS => procs_add(pid, key, job_of_key(key)),
        JOB_OBJECT_MSG_EXIT_PROCESS | JOB_OBJECT_MSG_ABNORMAL_EXIT_PROCESS => {
            let mut p = lock(&PROCS);
            if let Some(i) = p.running.iter().position(|r| r.pid == pid && r.key == key) {
                procs_end(&mut p, i);
            }
        }
        _ => {}
    }
}

/// What is already in a job this build takes from an older one.
fn procs_read_job(job: HANDLE, key: usize, owner: u32) {
    for pid in job_pids(job).unwrap_or_default() {
        procs_add(pid, key, owner);
    }
}

/// A process the world recorded under a role or pane (list-processes; struct world_process).
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct WorldProcess {
    pub pid: u32,
    pub parent: u32,
    /// Its job's program.
    pub owner: u32,
    /// Its job's notifications' key.
    pub key: u64,
    /// Unix ms.
    pub started: i64,
    /// Unix ms, 0 while it runs.
    pub ended_at: i64,
    pub ended: bool,
    pub exit: i64,
    pub image: String,
    pub line: String,
}

/// Every process recorded, ended (oldest first) then running, each with the program whose job
/// holds it now if the world still holds the job. A process seen to have ended is ended here,
/// in case its job's word of it was lost (win32_processes).
pub fn processes() -> Vec<WorldProcess> {
    let mut out = Vec::new();
    {
        let mut p = lock(&PROCS);
        let mut i = 0;
        while i < p.running.len() {
            if p.running[i].handle.as_ref().is_some_and(|h| win::signalled(raw(h))) {
                procs_end(&mut p, i);
            } else {
                i += 1;
            }
        }
        for r in &p.ended {
            out.push(WorldProcess {
                pid: r.pid,
                parent: r.parent,
                owner: r.owner,
                key: r.key as u64,
                started: win::filetime_unix_ms(r.start),
                ended_at: win::filetime_unix_ms(r.end),
                ended: true,
                exit: r.exit as i64,
                image: r.image.clone(),
                line: r.line.clone(),
            });
        }
        for r in &p.running {
            out.push(WorldProcess {
                pid: r.pid,
                parent: r.parent,
                owner: r.owner,
                key: r.key as u64,
                started: win::filetime_unix_ms(r.start),
                ended_at: 0,
                ended: false,
                exit: 0,
                image: r.image.clone(),
                line: r.line.clone(),
            });
        }
    }
    // The job's program now: a successor takes its asker's job.
    for w in &mut out {
        let owner = job_of_key(w.key as usize);
        if owner != 0 {
            w.owner = owner;
        }
    }
    out
}

/// What one job of the world's uses (role-usage; struct world_usage).
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct WorldUsage {
    /// Its program.
    pub owner: u32,
    pub cpu_ms: i64,
    /// Private bytes of what runs in it now.
    pub memory: u64,
    pub peak: u64,
    pub running: u32,
    pub started: u32,
}

/// What each job uses, from its accounting (win32_usages).
pub fn usages() -> Vec<WorldUsage> {
    let mut jobs = lock(&JOBS);
    prune(&mut jobs);
    jobs.iter()
        .map(|j| {
            let mut u = WorldUsage { owner: j.pid, ..Default::default() };
            // SAFETY: each query fills the structure its class names.
            unsafe {
                let mut acct: JOBOBJECT_BASIC_ACCOUNTING_INFORMATION = std::mem::zeroed();
                if QueryInformationJobObject(
                    raw(&j.job),
                    JobObjectBasicAccountingInformation,
                    &mut acct as *mut _ as *mut c_void,
                    std::mem::size_of_val(&acct) as u32,
                    std::ptr::null_mut(),
                ) != 0
                {
                    u.cpu_ms = (acct.TotalUserTime + acct.TotalKernelTime) / 10000;
                    u.running = acct.ActiveProcesses;
                    u.started = acct.TotalProcesses;
                }
                let mut limits: JOBOBJECT_EXTENDED_LIMIT_INFORMATION = std::mem::zeroed();
                if QueryInformationJobObject(
                    raw(&j.job),
                    JobObjectExtendedLimitInformation,
                    &mut limits as *mut _ as *mut c_void,
                    std::mem::size_of_val(&limits) as u32,
                    std::ptr::null_mut(),
                ) != 0
                {
                    u.peak = limits.PeakJobMemoryUsed as u64;
                }
            }
            for pid in job_pids(raw(&j.job)).unwrap_or_default() {
                let Some(h) = win::open_process(pid, PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_VM_READ)
                else {
                    continue;
                };
                // SAFETY: pmc is the EX form, its size given.
                unsafe {
                    let mut pmc: PROCESS_MEMORY_COUNTERS_EX = std::mem::zeroed();
                    if K32GetProcessMemoryInfo(
                        raw(&h),
                        &mut pmc as *mut _ as *mut PROCESS_MEMORY_COUNTERS,
                        std::mem::size_of_val(&pmc) as u32,
                    ) != 0
                    {
                        u.memory += pmc.PrivateUsage as u64;
                    }
                }
            }
            u
        })
        .collect()
}

/// The move: the ended records, as a state entry the new build reads (win32_proc_export):
/// one line each, key owner pid parent start end exit image line, tab-separated.
fn procs_export(state: &mut dyn State) {
    let p = lock(&PROCS);
    let mut text = String::new();
    for r in &p.ended {
        text.push_str(&format!(
            "{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}\n",
            r.key, r.owner, r.pid, r.parent, r.start, r.end, r.exit, r.image, r.line
        ));
    }
    drop(p);
    state.set("@ordos-processes", text);
}

/// The ended records the older build handed over (win32_proc_import).
fn procs_import(state: &mut dyn State) {
    let Some(text) = state.get("@ordos-processes") else { return };
    let mut p = lock(&PROCS);
    for line in text.split('\n') {
        let f: Vec<&str> = line.splitn(9, '\t').collect();
        if f.len() != 9 {
            continue;
        }
        let n = |s: &str| s.parse::<u64>().unwrap_or(0);
        p.ended.push_back(ProcRec {
            key: n(f[0]) as usize,
            owner: n(f[1]) as u32,
            pid: n(f[2]) as u32,
            parent: n(f[3]) as u32,
            start: n(f[4]),
            end: n(f[5]),
            exit: n(f[6]) as u32,
            image: f[7].to_owned(),
            line: f[8].to_owned(),
            handle: None,
        });
    }
    drop(p);
    state.remove("@ordos-processes");
}

/// The name of what a pane runs, from its job: the program's newest child in its job (a child
/// must have started after it, or its parent pid was reused; conhost.exe, ConPTY's host, isn't
/// one), else the program itself. On Unix tmux names the terminal's foreground process group;
/// this is the equivalent, so Claude Code stays "claude" while it runs commands of its own
/// (win32_pane_command). None if `pid` has no job.
pub fn pane_command(pid: u32) -> Option<String> {
    if pid == 0 {
        return None;
    }
    // The table may change once unlocked: work from handles of our own.
    let (job, process, owner, owner_start) = {
        let jobs = lock(&JOBS);
        let j = &jobs[find(&jobs, pid)?];
        (win::duplicate(raw(&j.job)).ok()?, win::duplicate(raw(&j.process)).ok()?, j.pid, j.start)
    };
    let mut best: Option<(OwnedHandle, u64)> = None;
    for child in job_pids(raw(&job)).unwrap_or_default() {
        if child == owner {
            continue;
        }
        let Some(h) = win::open_process(child, PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE) else {
            continue;
        };
        // The job tells of an exit while the process is still listed.
        if win::signalled(raw(&h)) {
            continue;
        }
        let start = win::handle_start(raw(&h));
        let best_start = best.as_ref().map_or(0, |(_, s)| *s);
        if win::handle_parent(raw(&h)) != owner || start < owner_start || start <= best_start {
            continue;
        }
        match win::handle_program_name(raw(&h)) {
            Some(n) if n != "conhost" => best = Some((h, start)),
            _ => {}
        }
    }
    best.and_then(|(h, _)| win::handle_program_name(raw(&h)))
        .or_else(|| win::handle_program_name(raw(&process)))
}

/// Keeps `name` as what `pid` runs: whether that changed what was kept. With `add` false a pid
/// nobody has asked about is not kept.
fn name_keep(pid: u32, name: Option<&str>, add: bool) -> bool {
    let mut names = lock(&NAMES);
    let i = match names.iter().position(|(p, _)| *p == pid) {
        Some(i) => i,
        None if add => {
            names.push((pid, None));
            names.len() - 1
        }
        None => return false,
    };
    let changed = names[i].1.as_deref() != name;
    names[i].1 = name.map(str::to_owned);
    changed
}

fn name_forget(pid: u32) {
    lock(&NAMES).retain(|(p, _)| *p != pid);
}

/// The naming thread: told by a job when a process joins or leaves it, names that job's pane
/// again if anything has asked about it, and wakes the server when the name changed.
fn names_thread(port: HANDLE) {
    loop {
        let mut message = 0u32;
        let mut key = 0usize;
        let mut data: *mut OVERLAPPED = std::ptr::null_mut();
        // SAFETY: the port lives as long as the process.
        let ok = unsafe { GetQueuedCompletionStatus(port, &mut message, &mut key, &mut data, INFINITE) };
        if ok == 0 {
            if data.is_null() {
                break; // The port is gone.
            }
            continue;
        }
        let what = data as usize as u32;
        // The world's record of what runs under each role and pane.
        procs_note(message, key, what);
        let pid = job_of_key(key);
        if pid == 0 {
            continue;
        }
        match message {
            JOB_OBJECT_MSG_ACTIVE_PROCESS_ZERO => {
                name_forget(pid);
                continue;
            }
            JOB_OBJECT_MSG_NEW_PROCESS | JOB_OBJECT_MSG_EXIT_PROCESS | JOB_OBJECT_MSG_ABNORMAL_EXIT_PROCESS => {}
            _ => continue,
        }
        if !lock(&NAMES).iter().any(|(p, _)| *p == pid) {
            continue;
        }
        let name = pane_command(pid);
        if name_keep(pid, name.as_deref(), false) {
            crate::signal::notify(crate::signal::SIGUSR1);
        }
    }
}

/// [`pane_command`] for #{pane_current_command}: kept by the naming thread, named on the
/// server's thread only for a pane never asked about (win32_pane_command_kept).
pub fn pane_command_kept(pid: u32) -> Option<String> {
    if pid == 0 {
        return None;
    }
    if let Some((_, name)) = lock(&NAMES).iter().find(|(p, _)| *p == pid) {
        return name.clone();
    }
    let name = pane_command(pid);
    // A job that tells another server (a moved pane's) is named each time.
    if !told(pid) {
        return name;
    }
    name_keep(pid, name.as_deref(), true);
    names_start();
    name
}

/// [`pane_command`] for many panes (win32_pane_commands).
pub fn pane_commands(pids: &[u32]) -> Vec<Option<String>> {
    pids.iter().map(|p| pane_command(*p)).collect()
}

#[cfg(test)]
mod tests {
    use super::*;

    /// A copy given to a process (here this one, as the move's child would be) is closed in
    /// it: its value there no longer names the object, and a second close finds nothing.
    #[test]
    fn a_handle_given_to_a_process_is_closed_there() {
        use windows_sys::Win32::Foundation::CompareObjectHandles;
        use windows_sys::Win32::System::Threading::CreateEventW;
        // SAFETY: an unnamed event this test owns.
        let event = win::owned(unsafe { CreateEventW(std::ptr::null(), 1, 0, std::ptr::null()) }).unwrap();
        let child = crate::process::Process::open(std::process::id()).unwrap();
        let given = win::duplicate_into(raw(&event), child.raw()).unwrap();
        // SAFETY: two handle values of this process.
        assert_ne!(unsafe { CompareObjectHandles(raw(&event), given as usize as _) }, 0);
        assert!(close_given(&child, given));
        // SAFETY: as above; a closed or reused value is not the event.
        assert_eq!(unsafe { CompareObjectHandles(raw(&event), given as usize as _) }, 0);
        assert!(!close_given(&child, 0));
    }

    #[test]
    fn job_keys_are_fnv1a_of_utf16_never_zero() {
        // FNV-1a 64 of "" is the offset basis.
        assert_eq!(job_key("") as u64, 14695981039346656037);
        let k = job_key("Local\\tmux-pane-1234-5678");
        assert_ne!(k, 0);
        assert_eq!(k, job_key("Local\\tmux-pane-1234-5678"));
        assert_ne!(k, job_key("Local\\tmux-pane-1234-5679"));
        // One step by hand: 'a' (0x61).
        let h = (14695981039346656037u64 ^ 0x61).wrapping_mul(1099511628211);
        assert_eq!(job_key("a") as u64, h);
    }

    #[test]
    fn kept_names_change_only_when_they_differ() {
        let pid = 0xFFFF_FFF0;
        assert!(!name_keep(pid, Some("pwsh"), false), "not asked about: not kept");
        assert!(name_keep(pid, Some("pwsh"), true));
        assert!(!name_keep(pid, Some("pwsh"), false));
        assert!(name_keep(pid, Some("claude"), false));
        assert!(name_keep(pid, None, false));
        assert!(!name_keep(pid, None, false));
        name_forget(pid);
        assert!(!name_keep(pid, Some("x"), false));
    }

    struct Map(std::collections::BTreeMap<String, String>);
    impl State for Map {
        fn get(&self, name: &str) -> Option<String> {
            self.0.get(name).cloned()
        }
        fn set(&mut self, name: &str, value: String) {
            self.0.insert(name.to_owned(), value);
        }
        fn remove(&mut self, name: &str) {
            self.0.remove(name);
        }
    }

    #[test]
    fn untold_list_round_trips() {
        let mut m = Map(Default::default());
        m.set("@ordos-untold-jobs", "12,34,x".to_owned());
        untold_import(&mut m);
        assert!(m.get("@ordos-untold-jobs").is_none());
        assert!(untold_take(34));
        assert!(!untold_take(34));
        assert!(untold_take(12));
    }

    #[test]
    fn records_import_reads_the_c_lines() {
        let mut m = Map(Default::default());
        m.set(
            "@ordos-processes",
            "7\t100\t200\t99\t133000000000000000\t133000000010000000\t3\tC:\\a.exe\ta b\tc\nbad\n"
                .to_owned(),
        );
        procs_import(&mut m);
        let found = processes().into_iter().find(|w| w.pid == 200).expect("imported");
        assert_eq!(found.parent, 99);
        assert_eq!(found.exit, 3);
        assert_eq!(found.image, "C:\\a.exe");
        assert_eq!(found.line, "a b\tc");
        assert!(found.ended);
        assert_eq!(found.ended_at - found.started, 1000);
    }

    #[test]
    fn gui_and_console_images() {
        let windir = std::env::var("SystemRoot").unwrap_or_else(|_| "C:\\Windows".into());
        assert!(image_is_gui(&Path::new(&windir).join("notepad.exe")));
        assert!(!image_is_gui(&Path::new(&windir).join("System32").join("cmd.exe")));
        assert!(image_is_world(Path::new("C:\\x\\ordos.exe")));
        assert!(image_is_world(&std::env::current_exe().unwrap()));
        assert!(!image_is_world(&Path::new(&windir).join("System32").join("cmd.exe")));
    }
}
