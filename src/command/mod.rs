//! Commands (S5): what one is, its queue item, targets, answers. A command's input is the
//! language's typed request; nothing here parses text except [`parse`], the person's command
//! line and config files. Ported from cmd.c, cmd-queue.c, arguments.c, cmd-find.c, answer.c
//! and cmd-parse.y.

pub mod answer;
pub mod find;
pub mod parse;
pub mod queue;
#[cfg(test)]
pub mod testing;

use crate::ids::*;
pub use at_language::request::Request;

/// One command: its noun and verb (`pane split`), its piece, its old tmux name and alias (kept
/// for the cutover's v5 reader only), what its target finds, and its function.
pub struct CommandEntry {
    pub piece: &'static str,
    pub noun: &'static str,
    pub verb: &'static str,
    pub old_name: Option<&'static str>,
    pub alias: Option<&'static str>,
    pub usage: &'static str,
    pub target: TargetKind,
    pub flags: u32,
    pub exec: Exec,
}

/// A command's function: the core, its queue item (the typed request is `item.request`).
pub type Exec = fn(&mut crate::Core, &mut queue::Item) -> CmdResult;

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum CmdResult {
    Normal,
    Error,
    /// Waits for something (a job, a prompt, a client); `queue::continue_item` resumes it.
    Wait,
    Stop,
}

/// What `-t` (or `-s`) finds for a command (cmd-find.c's CMD_FIND_* types and flags).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum TargetKind {
    None,
    Session,
    Tab,
    TabIndex,
    Pane,
    Client,
}

/// What a target resolved to (struct cmd_find_state): each level by number. `tab_index` is
/// the winlink's (the session's index of `tab`); `idx` is the index a target asked for, which
/// may name no tab yet (`tab new -t :5`), None where tmux's is -1.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct Found {
    pub session: Option<SessionId>,
    pub tab: Option<TabId>,
    pub tab_index: Option<u32>,
    pub pane: Option<PaneId>,
    pub idx: Option<u32>,
}

/// A mouse event's position in a pane, from the pane's top left (cmd_mouse_at): the event's,
/// or with `last` the one before it (a drag's start); None outside the pane.
pub fn mouse_at(
    core: &crate::Core,
    pane: PaneId,
    m: &crate::keys::Mouse,
    last: bool,
) -> Option<(u32, u32)> {
    let wp = core.panes.get(&pane)?;
    let (x, mut y) = if last {
        (m.lx + m.ox, m.ly + m.oy)
    } else {
        (m.x + m.ox, m.y + m.oy)
    };
    if m.status_at == Some(0) && y >= m.status_lines {
        y -= m.status_lines;
    }
    if x < wp.xoff || x >= wp.xoff + wp.sx || y < wp.yoff || y >= wp.yoff + wp.sy {
        return None;
    }
    Some((x - wp.xoff, y - wp.yoff))
}

/// The session and winlink index under a mouse event (cmd_mouse_window): its tab, or the
/// session's current one when it names none.
pub fn mouse_tab(core: &crate::Core, m: &crate::keys::Mouse) -> Option<(SessionId, u32)> {
    if !m.valid {
        return None;
    }
    let s = core.sessions.get(&m.session?)?;
    let idx = match m.tab {
        None => s.current?,
        Some(t) => {
            core.tabs.get(&t)?;
            *s.tabs.iter().find(|(_, wl)| wl.tab == t)?.0
        }
    };
    Some((s.id, idx))
}

/// The session, winlink index and pane under a mouse event (cmd_mouse_pane): its pane, or
/// the tab's active one when it names none; None for a pane not in that tab.
pub fn mouse_pane(core: &crate::Core, m: &crate::keys::Mouse) -> Option<(SessionId, u32, PaneId)> {
    let (s, idx) = mouse_tab(core, m)?;
    let tab = core.tabs.get(&core.sessions.get(&s)?.tabs.get(&idx)?.tab)?;
    let p = match m.pane {
        None => tab.active?,
        Some(p) => {
            core.panes.get(&p)?;
            if !tab.panes.contains(&p) {
                return None;
            }
            p
        }
    };
    Some((s, idx, p))
}

/// Replaces the first `%%` or `%idx` in a template by `s` (cmd_template_replace); `%%%` or
/// `%idx%` puts `s` with `"`, `\`, `$`, `;` and `~` escaped by a backslash. A person's
/// prompt template is the only text this is for.
pub fn template_replace(template: &str, s: &str, idx: u32) -> String {
    if !template.contains('%') {
        return template.to_string();
    }
    let t = template.as_bytes();
    let mut out: Vec<u8> = Vec::with_capacity(template.len() + s.len());
    let mut replaced = false;
    let mut i = 0;
    while i < t.len() {
        let ch = t[i];
        i += 1;
        if ch == b'%' {
            let next = t.get(i).copied().unwrap_or(0);
            let is_idx = (b'1'..=b'9').contains(&next) && (next - b'0') as u32 == idx;
            if is_idx || (next == b'%' && !replaced) {
                if !is_idx {
                    replaced = true;
                }
                i += 1;
                let quoted = t.get(i) == Some(&b'%');
                if quoted {
                    i += 1;
                }
                for b in s.bytes() {
                    if quoted && b"\"\\$;~".contains(&b) {
                        out.push(b'\\');
                    }
                    out.push(b);
                }
                continue;
            }
        }
        out.push(ch);
    }
    String::from_utf8(out).unwrap_or_default()
}

/// A typed size in cells (args_string_percentage): cells as given, or a percentage (0 to
/// 100) of `total`; either must lie between `min` and `max`, with strtonum's wording.
pub fn size_cells(size: &at_language::Size, min: i64, max: i64, total: i64) -> Result<i64, String> {
    use at_language::size::Size as S;
    match size.size {
        None => Err("empty".to_string()),
        Some(S::Percent(p)) => {
            if p > 100 {
                return Err("too large".to_string());
            }
            let n = total * p as i64 / 100;
            if n < min {
                Err("too small".to_string())
            } else if n > max {
                Err("too large".to_string())
            } else {
                Ok(n)
            }
        }
        Some(S::Cells(c)) => {
            let n = c as i64;
            if n < min {
                Err("too small".to_string())
            } else if n > max {
                Err("too large".to_string())
            } else {
                Ok(n)
            }
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn sizes_as_args_string_percentage() {
        use at_language::{size::Size as S, Size};
        let sz = |s| Size { size: Some(s) };
        assert_eq!(size_cells(&sz(S::Cells(10)), 1, 100, 80), Ok(10));
        assert_eq!(size_cells(&sz(S::Percent(50)), 1, 100, 81), Ok(40));
        assert_eq!(
            size_cells(&sz(S::Percent(0)), 1, 100, 80),
            Err("too small".into())
        );
        assert_eq!(
            size_cells(&sz(S::Cells(200)), 1, 100, 80),
            Err("too large".into())
        );
        assert_eq!(
            size_cells(&Size { size: None }, 1, 100, 80),
            Err("empty".into())
        );
    }

    #[test]
    fn template_replace_as_tmux() {
        assert_eq!(template_replace("rename %%", "a b", 1), "rename a b");
        assert_eq!(template_replace("x %% %%", "v", 1), "x v %%");
        assert_eq!(template_replace("say %%%", "a;b", 1), r"say a\;b");
        assert_eq!(template_replace("%1 and %2", "two", 2), "%1 and two");
        assert_eq!(template_replace("no percent", "v", 1), "no percent");
        assert_eq!(template_replace("50%", "v", 1), "50%");
    }
}

/// A command's flags (cmd_entry's CMD_*), the C's values.
pub mod entry_flags {
    pub const STARTSERVER: u32 = 0x1;
    pub const READONLY: u32 = 0x2;
    pub const AFTERHOOK: u32 = 0x4;
    pub const CLIENT_CFLAG: u32 = 0x8;
    pub const CLIENT_TFLAG: u32 = 0x10;
    pub const CLIENT_CANFAIL: u32 = 0x20;
    pub const WAITS_RESTORE: u32 = 0x40;
}

/// A word as command text (arguments.c's args_escape): `''` for an empty word, a lone special
/// character escaped, otherwise double quotes for one holding `#';${}%` or a space, single
/// quotes for one holding a double quote, with the visible escapes and a leading `~` kept
/// literal.
pub fn args_escape(s: &str) -> String {
    use crate::screen::utf8::{stravis, VIS_CSTYLE, VIS_DQ, VIS_NL, VIS_OCTAL, VIS_TAB};
    const DQUOTED: &[u8] = b" #';${}%";
    const SQUOTED: &[u8] = b" \"";
    let b = s.as_bytes();
    if b.is_empty() {
        return "''".to_string();
    }
    let quotes = if b.iter().any(|c| DQUOTED.contains(c)) {
        b'"'
    } else if b.iter().any(|c| SQUOTED.contains(c)) {
        b'\''
    } else {
        0
    };
    if b[0] != b' ' && b.len() == 1 && (quotes != 0 || b[0] == b'~') {
        return format!("\\{}", b[0] as char);
    }
    let mut flags = VIS_OCTAL | VIS_CSTYLE | VIS_TAB | VIS_NL;
    if quotes == b'"' {
        flags |= VIS_DQ;
    }
    let escaped = stravis(b, flags);
    match quotes {
        b'\'' => format!("'{escaped}'"),
        b'"' if escaped.starts_with('~') => format!("\"\\{escaped}\""),
        b'"' => format!("\"{escaped}\""),
        _ if escaped.starts_with('~') => format!("\\{escaped}"),
        _ => escaped,
    }
}

/// Words as one command line (cmd_stringify_argv): each escaped, joined by spaces.
pub fn stringify_argv(words: &[String]) -> String {
    words
        .iter()
        .map(|w| args_escape(w))
        .collect::<Vec<_>>()
        .join(" ")
}

#[cfg(test)]
mod escape_tests {
    use super::*;
    #[test]
    fn words_escape_as_the_c_does() {
        assert_eq!(args_escape(""), "''");
        assert_eq!(args_escape("plain"), "plain");
        assert_eq!(args_escape("a b"), "\"a b\"");
        assert_eq!(args_escape("say \"hi\""), "\"say \\\"hi\\\"\"");
        assert_eq!(args_escape("x\"y"), "'x\"y'");
        assert_eq!(args_escape(";"), "\\;");
        assert_eq!(args_escape("~"), "\\~");
        assert_eq!(args_escape("~/x"), "\\~/x");
        assert_eq!(
            stringify_argv(&["pwsh".into(), "-c".into(), "a b".into()]),
            "pwsh -c \"a b\""
        );
    }
}
