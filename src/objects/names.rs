//! A tab's automatic name (names.c): automatic-rename-format expanded against the tab and its
//! active pane, at most once per NAME_INTERVAL while its active pane changes.

use super::pane::PANE_CHANGED;
use super::{log_debug, needs, opts, tab, timers};
use crate::core::Core;
use crate::ids::*;
use std::time::{Duration, Instant};

/// NAME_INTERVAL: 500 ms.
pub const NAME_INTERVAL: Duration = Duration::from_micros(500_000);

/// name_time_expired: how long until it may be named again, or none if it may now.
fn time_left(last: Option<Instant>, now: Instant) -> Option<Duration> {
    let last = last?;
    let since = now.checked_duration_since(last)?;
    if since > NAME_INTERVAL {
        return None;
    }
    let left = NAME_INTERVAL - since;
    (!left.is_zero()).then_some(left)
}

/// check_window_name: the loop calls it for each tab on its way out of a pass.
pub fn check(core: &mut Core, t: TabId) {
    let Some(w) = core.tabs.get(&t) else { return };
    let Some(active) = w.active else { return };
    if opts::tab_number(core, t, "automatic-rename") == 0 {
        return;
    }
    if core
        .panes
        .get(&active)
        .is_none_or(|wp| wp.flags & PANE_CHANGED == 0)
    {
        log_debug(&format!("{t} active pane not changed"));
        return;
    }
    log_debug(&format!("{t} active pane changed"));

    let now = Instant::now();
    if let Some(left) = time_left(w.name_time, now) {
        log_debug(&format!(
            "{t} name timer queued ({} left)",
            left.as_micros()
        ));
        // Arming again moves the timer, and the C left one already pending alone: the left
        // time can only be shorter, so the end is the same.
        super::arm(core, timers::NAME, t.0, left);
        return;
    }
    core.tabs.get_mut(&t).expect("checked above").name_time = Some(now);
    super::disarm(core, timers::NAME, t.0);
    if let Some(wp) = core.panes.get_mut(&active) {
        wp.flags &= !PANE_CHANGED;
    }

    let name = format_name(core, t);
    let old = core.tabs[&t].name.clone();
    if name != old {
        log_debug(&format!("{t} new name {name} (was {old})"));
        tab::set_name(core, t, &name);
        needs::server_redraw_window_borders(core, t);
        needs::server_status_window(core, t);
    } else {
        log_debug(&format!("{t} name not changed (still {old})"));
    }
}

/// default_window_name: from what its active pane runs, else its shell.
pub fn default_name(core: &Core, t: TabId) -> String {
    let Some(wp) = core
        .tabs
        .get(&t)
        .and_then(|w| w.active)
        .and_then(|p| core.panes.get(&p))
    else {
        return String::new();
    };
    let cmd = needs::stringify_argv(&wp.words);
    if !cmd.is_empty() {
        parse_name(&cmd)
    } else {
        parse_name(wp.shell.as_deref().unwrap_or(""))
    }
}

/// format_window_name: automatic-rename-format against the tab and its active pane.
fn format_name(core: &Core, t: TabId) -> String {
    let fmt = opts::tab_string(core, t, "automatic-rename-format");
    let ctx = crate::format::Context {
        client: None,
        session: None,
        tab: Some(t),
        pane: core.tabs.get(&t).and_then(|w| w.active),
    };
    crate::format::expand(core, &ctx, &fmt)
}

/// parse_window_name: the program's name from a command line — the first word (quotes and
/// a leading `exec`, spaces and dashes taken off), trailing characters that are neither
/// letters, digits nor punctuation dropped, and a path's last part.
pub fn parse_name(input: &str) -> String {
    let mut name = input.as_bytes();
    if name.first() == Some(&b'"') {
        name = &name[1..];
    }
    if let Some(q) = name.iter().position(|&b| b == b'"') {
        name = &name[..q];
    }
    if name.starts_with(b"exec ") {
        name = &name[5..];
    }
    while matches!(name.first(), Some(b' ') | Some(b'-')) {
        name = &name[1..];
    }
    if let Some(sp) = name.iter().position(|&b| b == b' ') {
        name = &name[..sp];
    }
    if !name.is_empty() {
        let mut end = name.len();
        while end > 1
            && !(name[end - 1].is_ascii_alphanumeric() || name[end - 1].is_ascii_punctuation())
        {
            end -= 1;
        }
        name = &name[..end];
    }

    let is_slash = |b: u8| {
        if cfg!(windows) {
            b == b'/' || b == b'\\'
        } else {
            b == b'/'
        }
    };
    if name.first().is_some_and(|&b| is_slash(b)) {
        if cfg!(windows) {
            // The last slash of either kind, when something follows it.
            if let Some(i) = name.iter().rposition(|&b| is_slash(b)) {
                if i + 1 < name.len() {
                    name = &name[i + 1..];
                }
            }
        } else {
            name = basename(name);
        }
    }
    String::from_utf8_lossy(name).into_owned()
}

/// basename(3): the last part, trailing slashes ignored; "/" for only slashes.
fn basename(p: &[u8]) -> &[u8] {
    let mut end = p.len();
    while end > 1 && p[end - 1] == b'/' {
        end -= 1;
    }
    let p = &p[..end];
    if p == b"/" {
        return p;
    }
    match p.iter().rposition(|&b| b == b'/') {
        Some(i) => &p[i + 1..],
        None => p,
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn names_from_command_lines() {
        assert_eq!(parse_name("vim file.txt"), "vim");
        assert_eq!(parse_name("exec top"), "top");
        assert_eq!(parse_name("\"htop\" -d 5"), "htop");
        assert_eq!(parse_name("--login"), "login");
        assert_eq!(parse_name(""), "");
        assert_eq!(parse_name("bash\x01\x02"), "bash");
    }

    #[cfg(not(windows))]
    #[test]
    fn unix_paths_are_their_last_part() {
        assert_eq!(parse_name("/usr/bin/zsh"), "zsh");
        assert_eq!(parse_name("/usr/bin/"), "bin");
        assert_eq!(parse_name("bin/zsh"), "bin/zsh");
    }

    #[cfg(windows)]
    #[test]
    fn windows_paths_are_their_last_part() {
        // Cut at the space, then the part after the leading backslash.
        assert_eq!(parse_name("\\Program Files\\pwsh.exe"), "Program");
        assert_eq!(parse_name("\"\\Windows\\cmd.exe\" /c x"), "cmd.exe");
        assert_eq!(parse_name("/c/x/y"), "y");
        assert_eq!(parse_name("C:\\x\\y.exe"), "C:\\x\\y.exe");
    }

    #[test]
    fn the_interval_holds_a_name() {
        let now = Instant::now();
        assert!(time_left(None, now).is_none());
        assert!(time_left(Some(now), now + Duration::from_millis(100)).is_some());
        assert!(time_left(Some(now), now + Duration::from_millis(600)).is_none());
    }
}
