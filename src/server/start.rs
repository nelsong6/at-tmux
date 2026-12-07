//! tmux.c: the command line every role starts from, the world's label and folder, the
//! person's shell and home. `run` and `command` (mod.rs) start here.

use std::path::{Path, PathBuf};

/// The at system's shell, used when whoever started the server names none.
#[cfg(windows)]
const AT_DEFAULT_SHELL: &str = "C:/Program Files/PowerShell/7/pwsh.exe";
/// _PATH_BSHELL.
#[cfg(windows)]
pub const PATH_BSHELL: &str = "C:\\Windows\\System32\\cmd.exe";
#[cfg(not(windows))]
pub const PATH_BSHELL: &str = "/bin/sh";

/// The version a role prints for -V (TMUX_VERSION).
pub const VERSION: &str = "3.6a";

/// What tmux_main's options said.
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct Options {
    pub flags: u64,
    pub features: i32,
    pub feature_names: Vec<String>,
    pub shell_command: Option<String>,
    pub config_files: Vec<String>,
    /// -f was given: the config's errors are shown (cfg_quiet = 0).
    pub config_named: bool,
    pub label: Option<String>,
    pub path: Option<String>,
    pub verbose: i32,
    /// The command's words, after the options.
    pub words: Vec<String>,
    /// -h or -V: what to print and the exit status.
    pub exit: Option<(String, i32)>,
    /// A world started in the foreground by name keeps serving with no session.
    pub keep_empty: bool,
}

/// The usage line (usage).
pub fn usage() -> String {
    format!(
        "usage: {} [-2CDhlNuVv] [-c shell-command] [-f file] [-L socket-name]\n            [-S socket-path] [-T features] [command [flags]]\n",
        progname()
    )
}

/// The name this program was started by (getprogname).
pub fn progname() -> String {
    std::env::args_os()
        .next()
        .map(PathBuf::from)
        .and_then(|p| p.file_stem().map(|s| s.to_string_lossy().into_owned()))
        .unwrap_or_else(|| "ordos".to_string())
}

/// Parses the options getopt("2c:CDdf:hlL:NqS:T:uUvV") takes; an error is the usage.
pub fn parse(args: &[String]) -> Result<Options, String> {
    use super::client::flags::*;
    let mut o = Options::default();
    let mut i = 0;
    while i < args.len() {
        let a = &args[i];
        if a == "--" {
            i += 1;
            break;
        }
        if !a.starts_with('-') || a == "-" {
            break;
        }
        let mut chars = a[1..].char_indices();
        while let Some((at, ch)) = chars.next() {
            let takes = matches!(ch, 'c' | 'f' | 'L' | 'S' | 'T');
            let value = if takes {
                let rest = &a[1 + at + ch.len_utf8()..];
                let v = if !rest.is_empty() {
                    rest.to_string()
                } else {
                    i += 1;
                    match args.get(i) {
                        Some(v) => v.clone(),
                        None => return Err(usage()),
                    }
                };
                Some(v)
            } else {
                None
            };
            match ch {
                '2' => o.feature_names.push("256".into()),
                'c' => o.shell_command = value.clone(),
                'D' => o.flags |= CLIENT_NOFORK,
                'C' => {
                    if o.flags & CLIENT_CONTROL != 0 {
                        o.flags |= CLIENT_CONTROLCONTROL;
                    } else {
                        o.flags |= CLIENT_CONTROL;
                    }
                }
                'd' | 'q' | 'U' => {}
                'f' => {
                    if !o.config_named {
                        o.config_named = true;
                        o.config_files.clear();
                    }
                    let v = value.clone().unwrap();
                    if cfg!(windows) && v == "/dev/null" {
                        o.config_files.push("NUL".into());
                    } else {
                        o.config_files.push(v);
                    }
                }
                'h' => {
                    o.exit = Some((usage(), 0));
                    return Ok(o);
                }
                'V' => {
                    o.exit = Some((format!("tmux {VERSION}\n"), 0));
                    return Ok(o);
                }
                'l' => o.flags |= CLIENT_LOGIN,
                'L' => o.label = value.clone(),
                'N' => o.flags |= CLIENT_NOSTARTSERVER,
                'S' => o.path = Some(socket_option(value.as_deref().unwrap())),
                'T' => o.feature_names.push(value.clone().unwrap()),
                'u' => o.flags |= CLIENT_UTF8,
                'v' => o.verbose += 1,
                _ => return Err(usage()),
            }
            if takes {
                break;
            }
        }
        i += 1;
    }
    o.words = args[i..].to_vec();
    if o.shell_command.is_some() && !o.words.is_empty() {
        return Err(usage());
    }
    if o.flags & CLIENT_NOFORK != 0 && !o.words.is_empty() {
        return Err(usage());
    }
    if o.flags & CLIENT_NOFORK != 0 && o.label.is_some() && o.path.is_none() {
        o.keep_empty = true;
    }
    Ok(o)
}

/// -S: on Windows a label, so a Unix path's directories are dropped with a warning.
fn socket_option(v: &str) -> String {
    if cfg!(windows) && v.contains('/') {
        eprintln!(
            "warning: -S \"{v}\" is a Unix-style path; on Windows the basename is used as an IPC label"
        );
        let base = &v[v.rfind('/').unwrap() + 1..];
        return if base.is_empty() {
            "default".into()
        } else {
            base.into()
        };
    }
    v.to_string()
}

/// Whether the locale says UTF-8, or ORDOS is set (a pane is a UTF-8 terminal).
pub fn utf8_environment() -> bool {
    if cfg!(windows) || std::env::var_os("ORDOS").is_some() {
        return true;
    }
    let s = ["LC_ALL", "LC_CTYPE", "LANG"]
        .iter()
        .filter_map(|v| std::env::var(v).ok())
        .find(|v| !v.is_empty())
        .unwrap_or_default()
        .to_ascii_uppercase();
    s.contains("UTF-8") || s.contains("UTF8")
}

/// The socket a label names (make_label): on Windows the pipe's own name
/// `ordos-<user>-<label>`, elsewhere `$XDG_RUNTIME_DIR/ordos/<label>` (macOS
/// `$TMPDIR/ordos-<uid>/<label>`), made with only its owner's rights.
pub fn make_label(label: Option<&str>) -> Result<String, String> {
    let label = label.unwrap_or("default");
    if cfg!(windows) {
        if let Some(bad) = label
            .chars()
            .find(|c| !(c.is_ascii_alphanumeric() || matches!(c, '.' | '_' | '-')))
        {
            return Err(format!(
                "bad label character '{bad}' (allowed: A-Z a-z 0-9 . _ -)"
            ));
        }
        let appdata = std::env::var_os("LOCALAPPDATA")
            .or_else(|| std::env::var_os("APPDATA"))
            .ok_or_else(|| "no suitable socket path".to_string())?;
        let _ = std::fs::create_dir(PathBuf::from(appdata).join("ordos"));
        return Ok(format!("ordos-{}-{label}", user_name()));
    }
    let base = socket_dir();
    unix_dir_ok(&base)?;
    Ok(format!("{}/{label}", base.display()))
}

#[cfg(windows)]
fn socket_dir() -> PathBuf {
    PathBuf::new()
}

#[cfg(all(unix, target_os = "macos"))]
fn socket_dir() -> PathBuf {
    let dir = std::env::var("TMPDIR").ok().filter(|d| !d.is_empty());
    PathBuf::from(format!(
        "{}/ordos-{}",
        dir.as_deref().unwrap_or("/tmp"),
        uid()
    ))
}

#[cfg(all(unix, not(target_os = "macos")))]
fn socket_dir() -> PathBuf {
    match std::env::var("XDG_RUNTIME_DIR")
        .ok()
        .filter(|d| !d.is_empty())
    {
        Some(d) => PathBuf::from(format!("{d}/ordos")),
        None => PathBuf::from(format!("/run/user/{}/ordos", uid())),
    }
}

#[cfg(unix)]
fn uid() -> u32 {
    use std::os::unix::fs::MetadataExt;
    // The owner of /proc/self is this process's real user; no libc call needed.
    std::fs::metadata("/proc/self")
        .map(|m| m.uid())
        .unwrap_or(0)
}

#[cfg(unix)]
fn unix_dir_ok(base: &Path) -> Result<(), String> {
    use std::os::unix::fs::{DirBuilderExt, MetadataExt, PermissionsExt};
    if let Err(e) = std::fs::DirBuilder::new().mode(0o700).create(base) {
        if e.kind() != std::io::ErrorKind::AlreadyExists {
            return Err(format!(
                "couldn't create directory {} ({e})",
                base.display()
            ));
        }
    }
    let sb = std::fs::symlink_metadata(base)
        .map_err(|e| format!("couldn't read directory {} ({e})", base.display()))?;
    if !sb.is_dir() {
        return Err(format!("{} is not a directory", base.display()));
    }
    // TMUX_SOCK_PERM: no rights for the group or others.
    if sb.uid() != uid() || sb.permissions().mode() & 0o077 != 0 {
        return Err(format!(
            "directory {} has unsafe permissions",
            base.display()
        ));
    }
    Ok(())
}

#[cfg(windows)]
fn unix_dir_ok(_: &Path) -> Result<(), String> {
    Ok(())
}

/// The signed-in user's name, as GetUserName gives it ("user" when it can't).
pub fn user_name() -> String {
    std::env::var("USERNAME")
        .ok()
        .filter(|u| !u.is_empty())
        .unwrap_or_else(|| "user".to_string())
}

/// The label a socket path was made for (socket_label): on Windows what follows
/// `-<user>-`, elsewhere the file's name.
pub fn socket_label(path: &str) -> String {
    if cfg!(windows) {
        let find = format!("-{}-", user_name());
        if let Some(at) = path.find(&find) {
            let rest = &path[at + find.len()..];
            if !rest.is_empty() {
                return rest.to_string();
            }
        }
        if let Some(at) = path.rfind('\\') {
            return path[at + 1..].to_string();
        }
    }
    match path.rfind('/') {
        Some(at) => path[at + 1..].to_string(),
        None => path.to_string(),
    }
}

/// The shell for a server whose starter names none (getshell).
pub fn get_shell() -> String {
    if let Ok(shell) = std::env::var("SHELL") {
        if cfg!(windows) && !shell.is_empty() {
            return shell;
        }
        if check_shell(&shell) {
            return shell;
        }
    }
    #[cfg(windows)]
    {
        if Path::new(AT_DEFAULT_SHELL).is_file() {
            return AT_DEFAULT_SHELL.to_string();
        }
        if let Ok(c) = std::env::var("COMSPEC") {
            if !c.is_empty() {
                return c;
            }
        }
    }
    PATH_BSHELL.to_string()
}

/// Whether `shell` can be a pane's shell (checkshell): a full path to a program that
/// isn't this one.
pub fn check_shell(shell: &str) -> bool {
    if shell.is_empty() {
        return false;
    }
    if cfg!(windows) {
        if shell.starts_with('/') {
            crate::log_debug!("ignoring Unix shell path \"{shell}\" on Windows");
            return false;
        }
    } else if !shell.starts_with('/') {
        return false;
    }
    if are_shell(shell) {
        return false;
    }
    executable(Path::new(shell))
}

#[cfg(unix)]
fn executable(p: &Path) -> bool {
    use std::os::unix::fs::PermissionsExt;
    std::fs::metadata(p).is_ok_and(|m| m.is_file() && m.permissions().mode() & 0o111 != 0)
}

#[cfg(windows)]
fn executable(p: &Path) -> bool {
    p.is_file()
}

/// Whether `shell` is this program (areshell).
fn are_shell(shell: &str) -> bool {
    let name = shell_name(shell);
    let mut prog = progname();
    if let Some(p) = prog.strip_prefix('-') {
        prog = p.to_string();
    }
    name == prog
        || Path::new(name)
            .file_stem()
            .is_some_and(|s| s.to_string_lossy() == prog)
}

/// The last part of a shell's path, either separator on Windows.
fn shell_name(shell: &str) -> &str {
    let at = if cfg!(windows) {
        shell.rfind(['/', '\\'])
    } else {
        shell.rfind('/')
    };
    match at {
        Some(at) if at + 1 < shell.len() => &shell[at + 1..],
        _ => shell,
    }
}

/// A shell's argv[0], `-` before it for a login shell (shell_argv0).
pub fn shell_argv0(shell: &str, login: bool) -> String {
    let name = shell_name(shell);
    if login {
        format!("-{name}")
    } else {
        name.to_string()
    }
}

/// The folder the client runs in (find_cwd): PWD when it names the same folder, so
/// symbolic links are kept.
pub fn find_cwd() -> Option<PathBuf> {
    let cwd = std::env::current_dir().ok()?;
    let Some(pwd) = std::env::var_os("PWD").filter(|p| !p.is_empty()) else {
        return Some(cwd);
    };
    let pwd = PathBuf::from(pwd);
    match (std::fs::canonicalize(&pwd), std::fs::canonicalize(&cwd)) {
        (Ok(a), Ok(b)) if a == b => Some(pwd),
        _ => Some(cwd),
    }
}

/// The person's home (find_home).
pub fn find_home() -> Option<PathBuf> {
    let var = |n: &str| {
        std::env::var_os(n)
            .filter(|v| !v.is_empty())
            .map(PathBuf::from)
    };
    if cfg!(windows) {
        return Some(
            var("USERPROFILE")
                .or_else(|| var("HOME"))
                .unwrap_or_else(|| PathBuf::from("C:\\")),
        );
    }
    var("HOME")
}

/// The world's own folder (ordos_dir), made if missing: `%LOCALAPPDATA%\ordos` on Windows,
/// `~/Library/Caches/ordos` on macOS, the cache folder's `ordos` elsewhere; `sub` inside it.
pub fn ordos_dir(sub: Option<&str>) -> Option<PathBuf> {
    let dir = if cfg!(windows) {
        PathBuf::from(std::env::var_os("LOCALAPPDATA").filter(|v| !v.is_empty())?).join("ordos")
    } else if cfg!(target_os = "macos") {
        find_home()?.join("Library/Caches/ordos")
    } else {
        match std::env::var("XDG_CACHE_HOME") {
            Ok(x) if x.starts_with('/') => PathBuf::from(x).join("ordos"),
            _ => {
                let cache = find_home()?.join(".cache");
                let _ = std::fs::create_dir(&cache);
                cache.join("ordos")
            }
        }
    };
    let _ = std::fs::create_dir(&dir);
    let Some(sub) = sub else { return Some(dir) };
    let path = dir.join(sub);
    let _ = std::fs::create_dir(&path);
    Some(path)
}

/// One path of a `:`-separated list (expand_path): `~/` from home, `$NAME` from the
/// global environment.
pub fn expand_path(
    path: &str,
    home: Option<&Path>,
    environ: &dyn Fn(&str) -> Option<String>,
) -> Option<String> {
    if let Some(rest) = path.strip_prefix("~/") {
        return Some(format!("{}/{rest}", home?.display()));
    }
    if let Some(rest) = path.strip_prefix('$') {
        let (name, end) = match rest.find('/') {
            Some(at) => (&rest[..at], &rest[at..]),
            None => (rest, ""),
        };
        return Some(format!("{}{end}", environ(name)?));
    }
    Some(path.to_string())
}

/// A `:`-separated list of paths, each expanded once, without duplicates (expand_paths).
pub fn expand_paths(
    s: &str,
    no_realpath: bool,
    environ: &dyn Fn(&str) -> Option<String>,
) -> Vec<String> {
    let home = find_home();
    let mut out: Vec<String> = Vec::new();
    for next in s.split(':') {
        let Some(expanded) = expand_path(next, home.as_deref(), environ) else {
            crate::log_debug!("expand_paths: invalid path: {next}");
            continue;
        };
        let path = if no_realpath {
            expanded
        } else {
            match std::fs::canonicalize(&expanded) {
                Ok(p) => p.display().to_string(),
                Err(e) => {
                    crate::log_debug!("expand_paths: realpath(\"{expanded}\") failed: {e}");
                    continue;
                }
            }
        };
        if out.contains(&path) {
            crate::log_debug!("expand_paths: duplicate path: {path}");
            continue;
        }
        out.push(path);
    }
    out
}

/// A signal's name (sig2name): its number, as Windows and Linux's libc have no names.
pub fn sig2name(signo: i32) -> String {
    signo.to_string()
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::server::client::flags::*;

    fn words(s: &str) -> Vec<String> {
        s.split_whitespace().map(String::from).collect()
    }

    #[test]
    fn options_come_before_the_command() {
        let o = parse(&words("-L t1 -f a.conf -f b.conf -vv pane list -a")).unwrap();
        assert_eq!(o.label.as_deref(), Some("t1"));
        assert_eq!(o.config_files, vec!["a.conf", "b.conf"]);
        assert!(o.config_named);
        assert_eq!(o.verbose, 2);
        assert_eq!(o.words, words("pane list -a"));
        let o = parse(&words("-Lt2 -CC")).unwrap();
        assert_eq!(o.label.as_deref(), Some("t2"));
        assert_eq!(
            o.flags & (CLIENT_CONTROL | CLIENT_CONTROLCONTROL),
            CLIENT_CONTROL | CLIENT_CONTROLCONTROL
        );
    }

    #[test]
    fn bad_option_combinations_are_the_usage() {
        assert!(parse(&words("-x")).is_err());
        assert!(parse(&words("-c")).is_err());
        assert!(parse(&words("-c ls pane list")).is_err());
        assert!(parse(&words("-D pane list")).is_err());
        let o = parse(&words("-D -L w")).unwrap();
        assert!(o.keep_empty);
        let o = parse(&words("-D -L w -S x")).unwrap();
        assert!(!o.keep_empty);
        assert_eq!(parse(&words("-V")).unwrap().exit.unwrap().1, 0);
    }

    #[test]
    fn paths_expand_from_home_and_the_environment() {
        let env = |n: &str| (n == "XDG").then(|| "/x".to_string());
        let home = Path::new("/h");
        assert_eq!(expand_path("~/a", Some(home), &env).unwrap(), "/h/a");
        assert_eq!(
            expand_path("$XDG/t.conf", Some(home), &env).unwrap(),
            "/x/t.conf"
        );
        assert_eq!(expand_path("$XDG", Some(home), &env).unwrap(), "/x");
        assert_eq!(expand_path("$NO/t", Some(home), &env), None);
        assert_eq!(expand_path("~/a", None, &env), None);
        let v = expand_paths("/a:/b:/a", true, &env);
        assert_eq!(v, vec!["/a", "/b"]);
    }

    #[test]
    fn a_shell_name_and_argv0() {
        assert_eq!(shell_argv0("/bin/bash", true), "-bash");
        assert_eq!(shell_argv0("/bin/bash", false), "bash");
        if cfg!(windows) {
            assert_eq!(shell_argv0("C:\\x\\pwsh.exe", false), "pwsh.exe");
        }
        assert!(!check_shell(""));
    }

    #[test]
    fn a_label_from_a_socket_path() {
        assert_eq!(socket_label("/run/user/1/ordos/t1"), "t1");
        if cfg!(windows) {
            let p = format!("ordos-{}-t9", user_name());
            assert_eq!(socket_label(&p), "t9");
            assert!(make_label(Some("a b"))
                .unwrap_err()
                .contains("bad label character ' '"));
        }
    }
}
