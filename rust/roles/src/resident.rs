//! Programs that stay running and draw menus for the server (resident.c, FZTA-25). Starting a
//! program in a popup for each menu cost 60 to 200 ms before it drew; one already running
//! draws in a few. A popup whose program is resident (popup open -S, the palette's -S) runs
//! `program --serve` once, with no console, and asks it for each menu over its standard input
//! and output; what the menu draws goes into the popup as a program's output would, and the
//! popup's keys go to it. fzt-automate's serve.go describes the frames.
//!
//! A resident that exits after running a while is started again at once, so the next menu
//! doesn't wait for it; one that exits soon after starting is left until a menu asks for it,
//! so a program that fails at once isn't restarted in a loop.
//!
//! In a world a resident is a role of the world's one file: `<build>/ordos[.exe] <role>
//! --serve`, the role its program's own name, the build the folder it was last started from
//! (this sessions role's own until a move says otherwise). `role list` names it, so the move
//! sees it as any role: the move starts its replacement from the new build, which is up once
//! it says it serves (a `U` frame); then the old copy is retired (no more menus; ended once
//! the menus it has end); a replacement that ends first is answered failed and the old copy
//! serves on ([`move_to`]).

use crate::{names, seams, state_mut};
use ordos_sessions::Core;
use std::time::Instant;

pub const HEADER: usize = 9;
/// The longest frame a resident sends: a menu's draw is a screen of output, far less. A
/// longer length is a resident gone wrong, not a frame to wait for.
pub const FRAME_MAX: usize = 16 << 20;
/// The end of a synchronised update, which a menu's frame may hold alone.
const SYNC_END: &[u8] = b"\x1b[?2026l";
/// A resident that ran this long before exiting is started again at once.
const RESTART_AFTER: std::time::Duration = std::time::Duration::from_secs(5);

/// Told when a move's replacement is up (true), or ended first (false) with its exit.
pub type Moved = Box<dyn FnOnce(&mut Core, bool, i32)>;

pub struct Resident {
    /// Its own number: menus and replacements name it by this.
    pub key: u64,
    pub program: String,
    /// Its build's folder; None: this role's.
    pub folder: Option<String>,
    /// The running program's job, or None.
    pub job: Option<u32>,
    pub started: Instant,
    /// Retired by a move.
    pub quit: bool,
    /// Menus open on it.
    pub menus: u32,
    /// Its last menu's pane + 1, or 0.
    pub over: u32,
    /// It said it serves (`U`).
    pub up: bool,
    /// What it sent that can't be read: it is ended.
    pub rejected: Option<String>,
    /// A move's: the copy it replaces once up.
    pub replaces: Option<u64>,
    moved: Option<Moved>,
    /// What it wrote not yet read as frames.
    input: Vec<u8>,
}

pub struct Menu {
    pub id: u32,
    pub resident: u64,
    /// The popup's program it draws for; None once it ended.
    pub popup: Option<u64>,
    /// The size last sent.
    pub sx: u32,
    pub sy: u32,
}

#[derive(Default)]
pub struct Residents {
    pub list: Vec<Resident>,
    pub menus: Vec<Menu>,
    next_menu: u32,
    next_key: u64,
}

fn put32(out: &mut Vec<u8>, v: u32) {
    out.extend_from_slice(&v.to_le_bytes());
}

fn get32(p: &[u8]) -> u32 {
    u32::from_le_bytes([p[0], p[1], p[2], p[3]])
}

/// A frame to a resident: its kind, the menu, and its data.
pub fn frame(kind: u8, id: u32, data: &[u8]) -> Vec<u8> {
    let mut out = Vec::with_capacity(HEADER + data.len());
    out.push(kind);
    put32(&mut out, id);
    put32(&mut out, data.len() as u32);
    out.extend_from_slice(data);
    out
}

/// A menu's opening (the `O` frame's data): its size, its arguments, its standard input and
/// the folder it runs for.
pub fn open_data(sx: u32, sy: u32, argv: &[String], stdin: &[u8], cwd: Option<&str>) -> Vec<u8> {
    let mut d = Vec::new();
    put32(&mut d, sx);
    put32(&mut d, sy);
    put32(&mut d, argv.len() as u32);
    for a in argv {
        put32(&mut d, a.len() as u32);
        d.extend_from_slice(a.as_bytes());
    }
    put32(&mut d, stdin.len() as u32);
    d.extend_from_slice(stdin);
    let cwd = cwd.unwrap_or("");
    put32(&mut d, cwd.len() as u32);
    d.extend_from_slice(cwd.as_bytes());
    d
}

/// One frame a resident sent.
#[derive(Debug, PartialEq, Eq)]
pub enum FromResident {
    /// What a menu draws.
    Draw(u32, Vec<u8>),
    /// It serves.
    Up,
    /// A menu ended: its code and what it printed.
    Exit(u32, i32, Vec<u8>),
}

/// Reads the whole frames at the front of `buf` (resident_update_cb's loop), leaving a frame
/// still to come; Err with why a frame can't be read (which ends the resident).
pub fn read_frames(buf: &mut Vec<u8>) -> (Vec<FromResident>, Option<String>) {
    let mut out = Vec::new();
    let mut at = 0;
    let mut rejected = None;
    while buf.len() - at >= HEADER {
        let p = &buf[at..];
        let (kind, id, len) = (p[0], get32(&p[1..]), get32(&p[5..]) as usize);
        if kind != b'D' && kind != b'U' && kind != b'X' {
            rejected = Some(format!("kind 0x{kind:02x}, which no resident sends (menu {id}, {len} bytes)"));
            break;
        }
        if len > FRAME_MAX {
            rejected = Some(format!(
                "{} for menu {id} saying {len} bytes, more than any frame's {FRAME_MAX}",
                kind as char
            ));
            break;
        }
        // The rest of a frame still to come: read once it has.
        if p.len() < HEADER + len {
            break;
        }
        let data = &p[HEADER..HEADER + len];
        match kind {
            // tcell writes the end of each synchronised update on its own; it draws nothing,
            // so it isn't drawn again for it.
            b'D' if data == SYNC_END => {}
            b'D' => out.push(FromResident::Draw(id, data.to_vec())),
            b'U' => out.push(FromResident::Up),
            _ => {
                let code = if len >= 4 { get32(data) as i32 } else { 1 };
                let rest = if len >= 4 { data[4..].to_vec() } else { Vec::new() };
                out.push(FromResident::Exit(id, code, rest));
            }
        }
        at += HEADER + len;
    }
    if rejected.is_some() {
        buf.clear();
    } else {
        buf.drain(..at);
    }
    (out, rejected)
}

/// Bytes made visible for the log: printable ASCII as it is, a backslash doubled, anything
/// else as \ooo (resident_shown).
pub fn shown(data: &[u8]) -> String {
    let mut s = String::new();
    for &b in data {
        if b == b'\\' {
            s.push_str("\\\\");
        } else if (0x20..0x7f).contains(&b) {
            s.push(b as char);
        } else {
            s.push_str(&format!("\\{}{}{}", (b >> 6) & 7, (b >> 3) & 7, b & 7));
        }
    }
    s
}

/// The role a resident is: its program's own name, without .exe (resident_role).
pub fn role(program: &str) -> String {
    let base = names::file_base(program);
    let n = base.len();
    if n > 4 && base.is_char_boundary(n - 4) && base[n - 4..].eq_ignore_ascii_case(".exe") {
        base[..n - 4].to_string()
    } else {
        base.to_string()
    }
}

fn sep() -> char {
    if cfg!(windows) {
        '\\'
    } else {
        '/'
    }
}

impl Resident {
    /// The folder it runs from: its build's; else, in a world, this sessions role's own; else
    /// its program's (resident_folder).
    fn folder(&self) -> Option<String> {
        if let Some(f) = &self.folder {
            return Some(f.clone());
        }
        let path = if seams::world_file_name().is_some() {
            seams::self_path()?.display().to_string()
        } else {
            self.program.clone()
        };
        names::file_folder(&path)
    }

    /// The words it runs with (resident_argv): in a world, its build's file with the role
    /// first; in a test build, its program (from its build's folder once a move gave it one).
    pub fn argv(&self) -> Vec<String> {
        let world = seams::world_file_name();
        let mut argv = Vec::new();
        match (&world, &self.folder) {
            (None, None) => argv.push(self.program.clone()),
            _ => match self.folder() {
                None => argv.push(self.program.clone()),
                Some(folder) => {
                    let file = world.clone().unwrap_or_else(|| names::file_base(&self.program).to_string());
                    argv.push(format!("{folder}{}{file}", sep()));
                    if world.is_some() {
                        argv.push(role(&self.program));
                    }
                }
            },
        }
        argv.push("--serve".into());
        // With -v, the resident logs each frame beside this role's own log, in its folder.
        if ordos_platform::log_level() != 0 {
            if let Ok(cwd) = std::env::current_dir() {
                argv.push("--debug-log".into());
                argv.push(cwd.display().to_string());
            }
        }
        argv
    }
}

fn residents(core: &mut Core) -> &mut Residents {
    &mut state_mut(core).residents
}

fn find(core: &mut Core, key: u64) -> Option<&mut Resident> {
    residents(core).list.iter_mut().find(|r| r.key == key)
}

/// Sends a frame to a resident (resident_send).
fn send(core: &mut Core, key: u64, kind: u8, id: u32, data: &[u8]) {
    if let Some(job) = find(core, key).and_then(|r| r.job) {
        seams::job_write(core, job, &frame(kind, id, data));
    }
}

/// Ends a resident with no menus that has been replaced, and forgets it (resident_retire).
fn retire(core: &mut Core, key: u64) {
    let rs = residents(core);
    let Some(i) = rs.list.iter().position(|r| r.key == key) else { return };
    let r = &rs.list[i];
    if !r.quit || r.menus != 0 {
        return;
    }
    let r = rs.list.remove(i);
    seams::log_debug(&format!("resident_retire: {}", r.program));
    if let Some(job) = r.job {
        seams::job_free(core, job);
    }
}

/// Starts a resident's program (resident_start).
fn start(core: &mut Core, key: u64) -> Result<(), ()> {
    let Some(r) = find(core, key) else { return Err(()) };
    let (argv, program) = (r.argv(), r.program.clone());
    match seams::job_start(core, &argv, key) {
        Ok(job) => {
            let r = find(core, key).unwrap();
            r.job = Some(job);
            r.started = Instant::now();
            r.input.clear();
            seams::log_debug(&format!("resident_start: {program}"));
            Ok(())
        }
        Err(_) => {
            seams::log_message("a resident menu program didn't start", &[("program", Some(&program))]);
            Err(())
        }
    }
}

/// The resident for `program` that takes new menus, started if need be (resident_get). A
/// move's replacement takes menus only once it is up.
fn get(core: &mut Core, program: &str) -> Option<u64> {
    let rs = residents(core);
    let key = match rs.list.iter().find(|r| !r.quit && r.replaces.is_none() && r.program == program) {
        Some(r) => r.key,
        None => {
            rs.next_key += 1;
            let key = rs.next_key;
            rs.list.push(Resident {
                key,
                program: program.to_string(),
                folder: None,
                job: None,
                started: Instant::now(),
                quit: false,
                menus: 0,
                over: 0,
                up: false,
                rejected: None,
                replaces: None,
                moved: None,
                input: Vec::new(),
            });
            key
        }
    };
    if find(core, key)?.job.is_none() && start(core, key).is_err() {
        return None;
    }
    Some(key)
}

/// Starts `program` as a resident if it isn't running, ahead of its first menu
/// (resident_prepare, `role start -S`).
pub fn prepare(core: &mut Core, program: &str) -> Result<(), ()> {
    get(core, program).map(|_| ()).ok_or(())
}

/// The pane a menu is over, + 1: the resident remembers its last, so a program it starts for
/// a pick, once the menu has closed, answers with the pane the menu was over
/// (resident_menu_set_pane).
pub fn set_pane(core: &mut Core, menu: u32, over: u32) {
    let rs = residents(core);
    if let Some(key) = rs.menus.iter().find(|m| m.id == menu).map(|m| m.resident) {
        if let Some(r) = rs.list.iter_mut().find(|r| r.key == key) {
            r.over = over;
        }
    }
}

/// The pane a resident's process answers with, + 1; 0 for none or no resident
/// (resident_over), by its job.
pub fn over(core: &mut Core, job: u32) -> u32 {
    residents(core).list.iter().find(|r| r.job == Some(job)).map_or(0, |r| r.over)
}

/// A menu's program has ended: its popup is told, with its exit code (resident_menu_exit).
fn menu_exit(core: &mut Core, menu: u32, code: i32, out: &[u8]) {
    let rs = residents(core);
    let Some(m) = rs.menus.iter_mut().find(|m| m.id == menu) else { return };
    // The job is ending: no close frame.
    let Some(popup) = m.popup.take() else { return };
    seams::popup_exited(core, popup, (code & 0xff) << 8, out);
}

/// Each running resident as a role (resident_roles): its role, pid, the folder of the build
/// it runs from, and its words.
pub fn roles(core: &mut Core) -> Vec<(String, u32, String, Vec<String>)> {
    let list: Vec<(u32, Option<String>, Vec<String>, String)> = residents(core)
        .list
        .iter()
        .filter(|r| !r.quit && r.job.is_some())
        .map(|r| (r.job.unwrap(), r.folder(), r.argv(), role(&r.program)))
        .collect();
    list.into_iter()
        .filter_map(|(job, folder, argv, role)| Some((role, seams::job_pid(core, job)?, folder?, argv)))
        .collect()
}

/// The move: a replacement for the resident whose process is `pid` starts from `folder`'s
/// build (resident_move). The old copy takes every menu until the new one says it is up;
/// then the old copy is retired, the new one takes every menu, and `cb` is told it is up. A
/// new copy that ends first is forgotten, the old copy never having stopped, and `cb` is told
/// it ended, with its exit (kb ordos-move-moved-means-running). The new copy's pid, or why
/// not, the old copy untouched.
pub fn move_to(core: &mut Core, pid: u32, folder: &str, cb: Moved) -> Result<u32, String> {
    let candidates: Vec<(u64, u32, String)> = residents(core)
        .list
        .iter()
        .filter(|r| !r.quit && r.replaces.is_none())
        .filter_map(|r| r.job.map(|j| (r.key, j, r.program.clone())))
        .collect();
    let Some((old, _, program)) = candidates
        .into_iter()
        .find(|(_, job, _)| seams::job_pid(core, *job) == Some(pid))
    else {
        return Err("the menu program is no longer running".into());
    };
    let rs = residents(core);
    rs.next_key += 1;
    let key = rs.next_key;
    rs.list.push(Resident {
        key,
        program: program.clone(),
        folder: Some(folder.to_string()),
        job: None,
        started: Instant::now(),
        quit: false,
        menus: 0,
        over: 0,
        up: false,
        rejected: None,
        replaces: Some(old),
        moved: Some(cb),
        input: Vec::new(),
    });
    if start(core, key).is_err() {
        residents(core).list.retain(|r| r.key != key);
        return Err(format!("its new copy didn't start from {folder}; the old copy carries on"));
    }
    let job = find(core, key).unwrap().job.unwrap();
    let new_pid = seams::job_pid(core, job).unwrap_or(0);
    seams::log_debug(&format!("resident_move: {program} from {folder}, pid {new_pid}, up once it says so"));
    Ok(new_pid)
}

/// The resident says it serves: a move's replacement takes over from the copy it replaces
/// (resident_up).
fn up(core: &mut Core, key: u64) {
    let Some(r) = find(core, key) else { return };
    if r.up {
        return;
    }
    r.up = true;
    seams::log_debug(&format!("resident_up: {}", r.program));
    let Some(old) = r.replaces.take() else { return };
    let cb = r.moved.take();
    if let Some(o) = find(core, old) {
        o.quit = true;
    }
    retire(core, old);
    if let Some(cb) = cb {
        cb(core, true, 0);
    }
}

/// It sent what the sessions role can't read: said once, and its process ended
/// (resident_reject). Its end comes as any resident's: its menus end, a move waiting for it
/// is answered failed with the old copy serving, and it is not started again until a menu
/// asks for it.
fn reject(core: &mut Core, key: u64, why: String) {
    let Some(r) = find(core, key) else { return };
    seams::log_message(
        "a resident menu program sent what can't be read; it is ended",
        &[("program", Some(&r.program)), ("frame", Some(&why.to_string()))],
    );
    r.rejected = Some(why);
    if let Some(job) = r.job {
        if let Some(pid) = seams::job_pid(core, job) {
            let _ = ordos_platform::process::kill(pid, ordos_platform::signal::SIGTERM);
        }
    }
}

/// What a resident wrote (resident_update_cb): what its menus draw, and their exits.
pub fn output(core: &mut Core, key: u64, bytes: &[u8]) {
    let Some(r) = find(core, key) else { return };
    if r.rejected.is_some() {
        return;
    }
    r.input.extend_from_slice(bytes);
    let mut buf = std::mem::take(&mut r.input);
    let program = r.program.clone();
    let (frames, rejected) = read_frames(&mut buf);
    if let Some(r) = find(core, key) {
        r.input = buf;
    }
    for f in frames {
        match f {
            FromResident::Draw(id, data) => {
                let popup = residents(core).menus.iter().find(|m| m.id == id).and_then(|m| m.popup);
                seams::log_debug(&format!(
                    "resident_update_cb: {program} frame D for menu {id} ({} bytes){}",
                    data.len(),
                    if popup.is_none() { ", not open" } else { "" }
                ));
                if let Some(popup) = popup {
                    seams::popup_output(core, popup, &data);
                }
            }
            FromResident::Up => up(core, key),
            FromResident::Exit(id, code, rest) => menu_exit(core, id, code, &rest),
        }
    }
    if let Some(why) = rejected {
        reject(core, key, why);
    }
    retire(core, key);
}

/// A resident has exited (resident_complete_cb): its menus end with it.
pub fn exited(core: &mut Core, key: u64, status: seams::ExitStatus) {
    let Some(r) = find(core, key) else { return };
    r.job = None;
    let code = match status {
        seams::ExitStatus::Exited(c) => c.to_string(),
        seams::ExitStatus::Signalled(s) => format!("signal {s}"),
    };
    if !r.quit {
        seams::log_message("a resident menu program exited", &[("program", Some(&r.program)), ("status", Some(&code.to_string()))]);
    }
    let menus: Vec<(u32, u64)> = residents(core)
        .menus
        .iter()
        .filter(|m| m.resident == key)
        .filter_map(|m| m.popup.map(|p| (m.id, p)))
        .collect();
    for (id, popup) in menus {
        let text = format!("\r\nThe menu's program ended ({code}).\r\n");
        seams::popup_output(core, popup, text.as_bytes());
        menu_exit(core, id, 1, &[]);
    }
    let r = find(core, key).unwrap();
    // A move's replacement that ended before it was up: the old copy serves on.
    if r.replaces.is_some() {
        let cb = r.moved.take();
        residents(core).list.retain(|r| r.key != key);
        if let Some(cb) = cb {
            cb(core, false, match status {
                seams::ExitStatus::Exited(c) => c,
                _ => -1,
            });
        }
        return;
    }
    if r.quit {
        retire(core, key);
        return;
    }
    // One that sent what can't be read waits for a menu to ask for it.
    if r.rejected.take().is_some() {
        return;
    }
    if r.started.elapsed() >= RESTART_AFTER {
        let _ = start(core, key);
    }
}

/// Opens a menu in `program`'s resident for a popup's program, sx by sy, with `argv` as its
/// arguments, `cwd` the folder it runs for and `stdin` its standard input (resident_open):
/// the menu's number, or None if the program can't be started.
#[allow(clippy::too_many_arguments)]
pub fn open(core: &mut Core, program: &str, argv: &[String], cwd: Option<&str>, sx: u32, sy: u32, stdin: &[u8], popup: u64) -> Option<u32> {
    let key = get(core, program)?;
    let rs = residents(core);
    rs.next_menu = rs.next_menu.wrapping_add(1);
    if rs.next_menu == 0 {
        rs.next_menu = 1;
    }
    let id = rs.next_menu;
    rs.menus.push(Menu { id, resident: key, popup: Some(popup), sx, sy });
    if let Some(r) = rs.list.iter_mut().find(|r| r.key == key) {
        r.menus += 1;
    }
    send(core, key, b'O', id, &open_data(sx, sy, argv, stdin, cwd));
    seams::log_debug(&format!("resident_open: menu {id} in {program}"));
    Some(id)
}

/// Sends a menu what its popup was given: keys, clicks, pastes, replies (resident_input).
pub fn input(core: &mut Core, menu: u32, data: &[u8]) {
    let Some(m) = residents(core).menus.iter().find(|m| m.id == menu) else { return };
    if m.popup.is_none() || data.is_empty() {
        return;
    }
    let key = m.resident;
    if ordos_platform::log_level() != 0 {
        let program = find(core, key).map(|r| r.program.clone()).unwrap_or_default();
        seams::log_debug(&format!("resident_input: {program} menu {menu}, {} bytes: {}", data.len(), shown(data)));
    }
    send(core, key, b'I', menu, data);
}

/// The menu's popup has a new size: told only when it differs from the size last sent
/// (resident_resize).
pub fn resize(core: &mut Core, menu: u32, sx: u32, sy: u32) {
    let Some(m) = residents(core).menus.iter_mut().find(|m| m.id == menu) else { return };
    if m.popup.is_none() || (m.sx == sx && m.sy == sy) {
        return;
    }
    m.sx = sx;
    m.sy = sy;
    let key = m.resident;
    let mut d = Vec::new();
    put32(&mut d, sx);
    put32(&mut d, sy);
    send(core, key, b'R', menu, &d);
}

/// The menu's popup is going: the resident is told if its menu is still open
/// (resident_close).
pub fn close(core: &mut Core, menu: u32) {
    let rs = residents(core);
    let Some(i) = rs.menus.iter().position(|m| m.id == menu) else { return };
    let m = rs.menus.remove(i);
    if let Some(r) = rs.list.iter_mut().find(|r| r.key == m.resident) {
        r.menus = r.menus.saturating_sub(1);
    }
    if m.popup.is_some() {
        send(core, m.resident, b'C', menu, &[]);
    }
    retire(core, m.resident);
}

/// Residents are the core's popup programs (resident_provider, popup_provider_register).
struct Provider;

impl ordos_sessions::ui::popup::PopupProvider for Provider {
    fn start(&mut self, core: &mut Core, program: &str, argv: &[String], cwd: Option<&str>, sx: u32, sy: u32, stdin: &[u8], popup: u64) -> Option<u32> {
        open(core, program, argv, cwd, sx, sy, stdin, popup)
    }
    fn input(&mut self, core: &mut Core, menu: u32, bytes: &[u8]) {
        input(core, menu, bytes);
    }
    fn resize(&mut self, core: &mut Core, menu: u32, sx: u32, sy: u32) {
        resize(core, menu, sx, sy);
    }
    fn set_pane(&mut self, core: &mut Core, menu: u32, pane_plus_one: u32) {
        set_pane(core, menu, pane_plus_one);
    }
    fn stop(&mut self, core: &mut Core, menu: u32) {
        close(core, menu);
    }
}

/// Registers residents as the core's popup programs; each resident's job tells roles what
/// it writes and when it ends (seams::job_start).
pub fn register(core: &mut Core) {
    ordos_sessions::ui::popup::register_provider(core, Box::new(Provider));
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_frame_is_kind_menu_length_data() {
        assert_eq!(frame(b'I', 7, b"ab"), [b'I', 7, 0, 0, 0, 2, 0, 0, 0, b'a', b'b']);
    }

    #[test]
    fn an_opening_carries_size_words_input_and_folder() {
        let d = open_data(80, 24, &["a".into(), "bc".into()], b"in", Some("/x"));
        let mut want = Vec::new();
        for v in [80u32, 24, 2, 1] {
            want.extend_from_slice(&v.to_le_bytes());
        }
        want.push(b'a');
        want.extend_from_slice(&2u32.to_le_bytes());
        want.extend_from_slice(b"bc");
        want.extend_from_slice(&2u32.to_le_bytes());
        want.extend_from_slice(b"in");
        want.extend_from_slice(&2u32.to_le_bytes());
        want.extend_from_slice(b"/x");
        assert_eq!(d, want);
    }

    fn sent(kind: u8, id: u32, data: &[u8]) -> Vec<u8> {
        frame(kind, id, data)
    }

    #[test]
    fn frames_are_read_whole_and_a_part_waits() {
        let mut buf = sent(b'D', 1, b"hi");
        buf.extend(sent(b'D', 1, SYNC_END));
        buf.extend(sent(b'U', 0, b""));
        let mut exit = 3u32.to_le_bytes().to_vec();
        exit.extend_from_slice(b"pick");
        buf.extend(sent(b'X', 2, &exit));
        buf.extend(sent(b'X', 4, b""));
        let partial = sent(b'D', 5, b"later");
        buf.extend_from_slice(&partial[..11]);
        let (frames, rejected) = read_frames(&mut buf);
        assert_eq!(rejected, None);
        assert_eq!(
            frames,
            [
                FromResident::Draw(1, b"hi".to_vec()),
                FromResident::Up,
                FromResident::Exit(2, 3, b"pick".to_vec()),
                FromResident::Exit(4, 1, vec![]),
            ]
        );
        assert_eq!(buf, &partial[..11]);
        buf.extend_from_slice(&partial[11..]);
        assert_eq!(read_frames(&mut buf).0, [FromResident::Draw(5, b"later".to_vec())]);
        assert!(buf.is_empty());
    }

    #[test]
    fn a_frame_no_resident_sends_is_rejected() {
        let mut buf = sent(b'Q', 9, b"x");
        let (frames, rejected) = read_frames(&mut buf);
        assert!(frames.is_empty());
        assert_eq!(rejected.unwrap(), "kind 0x51, which no resident sends (menu 9, 1 bytes)");
        assert!(buf.is_empty());
        let mut big = vec![b'D', 1, 0, 0, 0];
        big.extend_from_slice(&((FRAME_MAX + 1) as u32).to_le_bytes());
        let (_, rejected) = read_frames(&mut big);
        assert_eq!(rejected.unwrap(), format!("D for menu 1 saying {} bytes, more than any frame's {FRAME_MAX}", FRAME_MAX + 1));
    }

    #[test]
    fn bytes_shown_for_the_log() {
        assert_eq!(shown(b"a\\\x1b[\xff"), "a\\\\\\033[\\377");
    }

    #[test]
    fn a_residents_role_is_its_programs_name() {
        assert_eq!(role(r"C:\x\fzt-automate.EXE"), "fzt-automate");
        assert_eq!(role("fzt-automate"), "fzt-automate");
    }
}
