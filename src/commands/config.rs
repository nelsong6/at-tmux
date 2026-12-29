//! config: load (cmd-source-file.c). Reads each file for the client (or the server), queues
//! its commands after the item that loads it, one file after another, and waits until the
//! last is queued. A file a piece composes over (roles' program table over programs.conf) is
//! told once the files have run (Event::ConfigSourced).
//!
//! Stated differences from the C (nothing reads them):
//! - A nested load inherits no verbosity from the file it is in (cmd_get_parse_flags): a
//!   typed request carries no parse flags; `-v` is given on the load itself.
//! - Off Windows, only the path a person gave is matched as a pattern; the client's folder in
//!   front of a relative one is taken as it is (the C quoted it for glob, to the same end).

use super::outside::{self, Run};
use crate::command::queue::{Item, Queue};
use crate::command::{CmdResult, CommandEntry, Found, TargetKind};
use crate::ids::ClientId;
use crate::Core;
use at_language::request::Request;

/// CMD_SOURCE_FILE_DEPTH_LIMIT.
pub const DEPTH_LIMIT: u32 = 50;

/// One load in progress (struct cmd_source_file_data).
struct Load {
    item: u64,
    client: Option<ClientId>,
    target: Found,
    flags: u32,
    /// The last item queued: the next file's commands go after it.
    after: u64,
    retval: CmdResult,
    files: Vec<String>,
    current: usize,
    /// The file a piece composes over, once one is among them.
    programs: Option<String>,
}

/// The depth counter a load counts in: the client's, or the server's for none.
fn depth(core: &mut Core, client: Option<ClientId>) -> &mut u32 {
    match client {
        None => &mut core.commands.config_depth,
        Some(c) => outside::client_depth(core, c),
    }
}

/// Is a path absolute: `/`, or on Windows a drive (`C:`, or MSYS2's escaped `C\:`).
pub fn is_absolute(path: &str) -> bool {
    let b = path.as_bytes();
    if b.first() == Some(&b'/') {
        return true;
    }
    cfg!(windows) && b.len() >= 2 && (b[1] == b':' || (b[1] == b'\\' && b.get(2) == Some(&b':')))
}

/// The file a path names from the client's folder; on Windows MSYS2's `C\:/foo` is `C:/foo`.
pub fn pattern(cwd: &str, path: &str) -> String {
    let mut p = if is_absolute(path) {
        path.to_string()
    } else {
        format!("{cwd}/{path}")
    };
    if cfg!(windows) && p.len() >= 3 && p.as_bytes()[1] == b'\\' && p.as_bytes()[2] == b':' {
        p.remove(1);
    }
    p
}

/// glob(pattern, 0) over the part a person typed: the files matching, sorted; none matching
/// is Err(ENOENT). A path with no pattern characters is itself, if it exists.
#[cfg(not(windows))]
pub fn glob(prefix: &str, typed: &str) -> Result<Vec<String>, i32> {
    let magic = |s: &str| s.contains(['*', '?', '[']);
    let (mut paths, rest) = if is_absolute(typed) {
        (vec![String::new()], typed.trim_start_matches('/'))
    } else {
        (vec![prefix.to_string()], typed)
    };
    for part in rest.split('/').filter(|p| !p.is_empty()) {
        let mut next = Vec::new();
        for base in &paths {
            if !magic(part) {
                next.push(format!("{base}/{part}"));
                continue;
            }
            let dir = if base.is_empty() { "/" } else { base.as_str() };
            let Ok(entries) = std::fs::read_dir(dir) else {
                continue;
            };
            let mut names: Vec<String> = entries
                .filter_map(|e| e.ok()?.file_name().into_string().ok())
                .filter(|n| {
                    (!n.starts_with('.') || part.starts_with('.'))
                        && crate::objects::fnmatch(part, n, false)
                })
                .collect();
            names.sort();
            next.extend(names.into_iter().map(|n| format!("{base}/{n}")));
        }
        paths = next;
    }
    paths.retain(|p| std::path::Path::new(p).exists());
    if paths.is_empty() {
        Err(outside::ENOENT)
    } else {
        Ok(paths)
    }
}

/// cmd_source_file_exec.
pub fn load(core: &mut Core, item: &mut Item, r: &at_language::ConfigLoad) -> CmdResult {
    let client = Run::client(item);
    let d = depth(core, client);
    if *d >= DEPTH_LIMIT {
        item.error("too many nested files");
        return CmdResult::Error;
    }
    *d += 1;
    outside::log_debug(&format!("config load: depth now {}", *d));

    let mut flags = 0;
    if r.quiet {
        flags |= outside::PARSE_QUIET;
    }
    if r.parse_only {
        flags |= outside::PARSE_PARSEONLY;
    }
    if r.verbose {
        flags |= outside::PARSE_VERBOSE;
    }
    let cwd = outside::client_cwd(core, client);

    #[cfg_attr(windows, allow(unused_mut))]
    let mut retval = CmdResult::Normal;
    let mut files = Vec::new();
    let mut programs = None;
    for typed in &r.paths {
        let path = if r.expand_format {
            outside::expand(core, item, typed)
        } else {
            typed.clone()
        };
        if path == "-" {
            files.push(path);
            continue;
        }
        // What the last programs.conf set goes before this one.
        if programs.is_none() && flags & outside::PARSE_PARSEONLY == 0 {
            if outside::composes_over(core, &path) {
                programs = Some(path.clone());
            }
            core.raise(crate::events::Event::ConfigSourcing { path: path.clone() });
        }
        let pattern = pattern(&cwd, &path);
        outside::log_debug(&format!("config load: {pattern}"));
        #[cfg(windows)]
        files.push(pattern);
        #[cfg(not(windows))]
        {
            let typed_part = if is_absolute(&path) {
                pattern.clone()
            } else {
                path.clone()
            };
            match glob(&cwd, &typed_part) {
                Ok(found) => files.extend(found),
                Err(errno) => {
                    if flags & outside::PARSE_QUIET == 0 {
                        item.error(&format!("{}: {path}", outside::strerror(errno)));
                        retval = CmdResult::Error;
                    }
                }
            }
        }
    }

    let load = Load {
        item: item.id,
        client,
        target: item.target,
        flags,
        after: item.id,
        retval,
        files,
        current: 0,
        programs,
    };
    if load.files.is_empty() {
        let retval = load.retval;
        complete(core, load);
        return retval;
    }
    read_next(core, load);
    CmdResult::Wait
}

/// file_read of the load's current file, then [`done`].
fn read_next(core: &mut Core, load: Load) {
    let path = load.files[load.current].clone();
    let client = load.client;
    outside::read_file(
        core,
        client,
        &path,
        Box::new(move |core, read| done(core, load, read)),
    );
}

/// cmd_source_file_done: a file read, its commands queued; the next file, or the end.
fn done(core: &mut Core, mut load: Load, read: Result<Vec<u8>, i32>) {
    let path = load.files[load.current].clone();
    match read {
        // -q: a file that isn't there is no error (on Windows, with no glob, the read is
        // what finds it missing; TMUX-254).
        Err(errno) if errno == outside::ENOENT && load.flags & outside::PARSE_QUIET != 0 => {}
        Err(errno) => {
            let text = format!("{}: {path}", outside::strerror(errno));
            Queue::with_item(core, load.item, |item| item.error(&text));
        }
        Ok(bytes) if !bytes.is_empty() => {
            match outside::load_config(
                core,
                &bytes,
                &path,
                load.client,
                load.after,
                load.target,
                load.flags,
            ) {
                Err(()) => load.retval = CmdResult::Error,
                Ok(Some(last)) => load.after = last,
                Ok(None) => {}
            }
        }
        Ok(_) => {}
    }

    load.current += 1;
    if load.current < load.files.len() {
        read_next(core, load);
    } else {
        let item = load.item;
        complete(core, load);
        outside::continue_item(core, item);
    }
}

/// cmd_source_file_complete: tell a composing piece once its files have run, and once the
/// startup config is done, count the depth back and say the errors.
fn complete(core: &mut Core, mut load: Load) {
    if let Some(path) = load.programs.take() {
        load.after = outside::insert_callback_after(
            core,
            load.after,
            "config composed",
            Box::new(move |core, _| {
                core.raise(crate::events::Event::ConfigSourced { path: path.clone() });
                CmdResult::Normal
            }),
        );
    }
    if crate::objects::config_finished(core) {
        if load.retval == CmdResult::Error {
            if let Some(c) = load.client.filter(|c| outside::client_detached(core, *c)) {
                outside::set_client_retval(core, c, 1);
            }
        }
        outside::insert_callback_after(
            core,
            load.after,
            "config load done",
            Box::new(|core, item| {
                let client = Run::client(item);
                let d = depth(core, client);
                *d = d.saturating_sub(1);
                outside::log_debug(&format!("config load done: depth now {}", *d));
                outside::print_config_causes(core, item);
                CmdResult::Normal
            }),
        );
    }
}

fn exec(core: &mut Core, item: &mut Item) -> CmdResult {
    let Some(Request::ConfigLoad(r)) = outside::request(item).cloned() else {
        return CmdResult::Error;
    };
    if outside::resolve_target(core, item, r.target.as_ref(), TargetKind::Pane).is_err() {
        return CmdResult::Error;
    }
    load(core, item, &r)
}

pub static LOAD: CommandEntry = CommandEntry {
    piece: "sessions",
    noun: "config",
    verb: "load",
    old_name: Some("source-file"),
    alias: Some("source"),
    usage: "[-Fnqv] [-t target-pane] path ...",
    target: TargetKind::Pane,
    flags: 0,
    exec,
};

pub fn register(registry: &mut crate::registry::Registry) -> Result<(), String> {
    registry.command("sessions", &LOAD)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_relative_path_is_from_the_client_folder() {
        assert_eq!(pattern("/home/n", "a.conf"), "/home/n/a.conf");
        assert_eq!(pattern("/home/n", "/etc/a.conf"), "/etc/a.conf");
    }

    #[cfg(windows)]
    #[test]
    fn a_drive_path_is_absolute_and_msys_escapes_go() {
        assert!(is_absolute("C:/x"));
        assert!(is_absolute("C\\:/x"));
        assert_eq!(pattern("D:/w", "C\\:/foo"), "C:/foo");
        assert_eq!(pattern("D:/w", "x.conf"), "D:/w/x.conf");
    }

    #[cfg(not(windows))]
    #[test]
    fn glob_matches_files_in_order_and_none_is_enoent() {
        let dir = std::env::temp_dir().join(format!("s7c-glob-{}", std::process::id()));
        std::fs::create_dir_all(dir.join("conf.d")).unwrap();
        for f in ["b.conf", "a.conf", "c.txt", ".hidden.conf"] {
            std::fs::write(dir.join("conf.d").join(f), "").unwrap();
        }
        let base = dir.to_str().unwrap();
        let found = glob(base, "conf.d/*.conf").unwrap();
        assert_eq!(
            found,
            [
                format!("{base}/conf.d/a.conf"),
                format!("{base}/conf.d/b.conf")
            ]
        );
        assert_eq!(glob(base, "conf.d/none*.conf"), Err(outside::ENOENT));
        assert_eq!(glob(base, "missing.conf"), Err(outside::ENOENT));
        assert_eq!(
            glob(base, "conf.d/c.txt").unwrap(),
            [format!("{base}/conf.d/c.txt")]
        );
        std::fs::remove_dir_all(&dir).unwrap();
    }
}
