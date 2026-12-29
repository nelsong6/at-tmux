//! Completion at the prompt (status.c's status_prompt_complete and its helpers): Tab
//! completes the word at the cursor, as a command noun or verb, an alias, an option or a
//! layout, or after `-t`/`-s` (or in a target prompt) as a session or window, showing a menu
//! when more than one fits.

use super::{edit, Editor, Kind};
use crate::ids::{ClientId, SessionId};
use crate::options::{self, Place};
use crate::ui::menu::{self, Menu};
use crate::ui::status;
use crate::Core;

const LAYOUTS: [&str; 7] = [
    "even-horizontal",
    "even-vertical",
    "main-horizontal",
    "main-horizontal-mirrored",
    "main-vertical",
    "main-vertical-mirrored",
    "tiled",
];

fn add(list: &mut Vec<String>, s: &str) {
    if !list.iter().any(|l| l == s) {
        list.push(s.to_string());
    }
}

/// Whether `word` is a command's noun (cmd_is_noun).
pub fn is_noun(core: &Core, word: &str) -> bool {
    core.registry.commands.iter().any(|e| e.noun == word)
}

/// What a word can complete to (status_prompt_complete_list): after a noun, its verbs; at the
/// start, nouns and aliases; elsewhere options and layouts too.
pub fn list(core: &Core, s: &str, at_start: bool, noun: Option<&str>) -> Vec<String> {
    let mut list = Vec::new();
    if let Some(noun) = noun {
        for e in core.registry.commands.iter().filter(|e| e.noun == noun) {
            if e.verb.starts_with(s) {
                add(&mut list, e.verb);
            }
        }
        return list;
    }
    for e in &core.registry.commands {
        if e.noun.starts_with(s) {
            add(&mut list, e.noun);
        }
    }
    if let Some(o) =
        options::options_at(core, Place::Server).and_then(|o| o.get_only("command-alias"))
    {
        for value in alias_names(o) {
            if value.starts_with(s) {
                add(&mut list, &value);
            }
        }
    }
    if at_start {
        return list;
    }
    for e in options::table(core) {
        if e.name.starts_with(s) {
            add(&mut list, e.name);
        }
    }
    for layout in LAYOUTS {
        if layout.starts_with(s) {
            add(&mut list, layout);
        }
    }
    list
}

/// The names `command-alias` defines (each item `name=value`), in index order.
fn alias_names(o: &options::OptionItem) -> Vec<String> {
    let options::Value::Array(items) = &o.value else {
        return Vec::new();
    };
    items
        .values()
        .filter_map(|v| match v {
            options::Value::String(v) => v.split_once('=').map(|(name, _)| name.to_string()),
            _ => None,
        })
        .collect()
}

/// The longest start every item shares (status_prompt_complete_prefix).
pub fn prefix(list: &[String]) -> Option<String> {
    let first = list.first()?;
    let mut n = first.len();
    for other in &list[1..] {
        n = n.min(other.len());
        n = first
            .bytes()
            .zip(other.bytes())
            .take(n)
            .take_while(|(a, b)| a == b)
            .count();
    }
    while !first.is_char_boundary(n) {
        n -= 1;
    }
    Some(first[..n].to_string())
}

/// Sessions a word can be (status_prompt_complete_session): by name, or `$N` by number; each
/// with its colon, and the start they share (after `-<flag>` if there is one).
fn sessions(core: &Core, s: &str, flag: Option<char>, list: &mut Vec<String>) -> Option<String> {
    let mut sessions: Vec<_> = core.sessions.values().collect();
    sessions.sort_by(|a, b| a.name.cmp(&b.name));
    for session in sessions {
        if s.is_empty() || session.name.starts_with(s) {
            list.push(format!("{}:", session.name));
        } else if let Some(n) = s.strip_prefix('$') {
            let id = session.id.0.to_string();
            if id.starts_with(n) {
                list.push(format!("${id}:"));
            }
        }
    }
    let out = prefix(list)?;
    Some(match flag {
        Some(f) => format!("-{f}{out}"),
        None => out,
    })
}

/// Where a completion menu goes: below the status line at the top, above it at the bottom,
/// its left edge under the word (less the border).
fn menu_place(
    core: &Core,
    c: ClientId,
    prompt_text: &str,
    offset: usize,
    height: u32,
) -> (u32, u32) {
    let lines = status::line_size(core, c);
    let sy = core.clients.get(&c).map_or(0, |cl| cl.tty.sy);
    let top = core
        .clients
        .get(&c)
        .and_then(|cl| cl.session)
        .is_some_and(|s| options::get_number(core, Place::Session(s), "status-position") == 0);
    let py = if top {
        lines
    } else {
        sy.saturating_sub(3 + height)
    };
    let mut offset = offset as u32 + crate::screen::utf8::cstrwidth(prompt_text);
    offset = offset.saturating_sub(2);
    (offset, py)
}

/// The menu of a completion's choices (status_prompt_complete_list_menu): the last ten that
/// fit, picked by 0 to 9. A pick puts the word in place.
fn list_menu(
    core: &mut Core,
    c: ClientId,
    prompt_text: &str,
    list: Vec<String>,
    offset: usize,
    flag: Option<char>,
) -> bool {
    let size = list.len() as u32;
    if size <= 1 {
        return false;
    }
    let lines = status::line_size(core, c);
    let (sx, sy) = core
        .clients
        .get(&c)
        .map_or((0, 0), |cl| (cl.tty.sx, cl.tty.sy));
    if sy.saturating_sub(lines) < 3 {
        return false;
    }
    let height = (sy - lines - 2).min(10).min(size);
    let start = size - height;

    let mut m = Menu::new("");
    for (i, name) in list[start as usize..].iter().enumerate() {
        m.add(Some(name), b'0' as u64 + i as u64, None, sx);
    }
    let (px, py) = menu_place(core, c, prompt_text, offset, height);
    let picked = Box::new(
        move |core: &mut Core, c: ClientId, choice: Option<(u32, u64)>| {
            if let Some((idx, _)) = choice {
                let s = &list[(idx + start) as usize];
                put_choice(core, c, s, flag);
            }
        },
    );
    menu::display(
        core,
        c,
        m,
        menu::NOMOUSE | menu::TAB,
        0,
        None,
        px,
        py,
        menu::BoxLines::Default,
        menu::Styles::default(),
        None,
        Some(picked),
    )
    .is_ok()
}

/// A menu pick (status_prompt_menu_callback): a window target prompt takes it whole, any
/// other in place of the word.
fn put_choice(core: &mut Core, c: ClientId, s: &str, flag: Option<char>) {
    let s = match flag {
        Some(f) => format!("-{f}{s}"),
        None => s.to_string(),
    };
    let Some(p) = core
        .ui
        .clients
        .get_mut(&c)
        .and_then(|st| st.prompt.as_mut())
    else {
        return;
    };
    let changed = if p.editor.kind == Kind::WindowTarget {
        p.editor.buffer = crate::screen::utf8::fromcstr(&s);
        p.editor.index = p.editor.buffer.len();
        true
    } else {
        struct NoHost;
        impl edit::Host for NoHost {
            fn paste_top(&self) -> Option<Vec<u8>> {
                None
            }
            fn key_name(&self, _: u64) -> String {
                String::new()
            }
            fn complete(&mut self, _: &Editor, _: &str, _: usize) -> Option<String> {
                None
            }
        }
        p.editor.replace_word(Some(&s), &mut NoHost)
    };
    if changed {
        if let Some(cl) = core.clients.get_mut(&c) {
            cl.flags |= crate::ui::seams::client_flags::CLIENT_REDRAWSTATUS;
        }
    }
}

/// The menu of a session's windows (status_prompt_complete_window_menu): those whose index
/// starts with `word`, at most ten; with one, it is the completion.
fn window_menu(
    core: &mut Core,
    c: ClientId,
    prompt_text: &str,
    kind: Kind,
    s: SessionId,
    word: &str,
    offset: usize,
    flag: Option<char>,
) -> Option<String> {
    let lines = status::line_size(core, c);
    let (sx, sy) = core
        .clients
        .get(&c)
        .map_or((0, 0), |cl| (cl.tty.sx, cl.tty.sy));
    if sy.saturating_sub(lines) < 3 {
        return None;
    }
    let mut height = (sy - lines - 2).min(10);
    let session = core.sessions.get(&s)?;

    let mut m = Menu::new("");
    let mut list = Vec::new();
    for (idx, wl) in &session.tabs {
        if !word.is_empty() && !idx.to_string().starts_with(word) {
            continue;
        }
        let name = core
            .tabs
            .get(&wl.tab)
            .map(|t| t.name.as_str())
            .unwrap_or("");
        let label = if kind == Kind::WindowTarget {
            list.push(idx.to_string());
            format!("{idx} ({name})")
        } else {
            list.push(format!("{}:{idx}", session.name));
            format!("{}:{idx} ({name})", session.name)
        };
        m.add(Some(&label), b'0' as u64 + list.len() as u64 - 1, None, sx);
        if list.len() as u32 == height {
            break;
        }
    }
    match list.len() {
        0 => return None,
        1 => {
            return Some(match flag {
                Some(f) => format!("-{f}{}", list[0]),
                None => list.swap_remove(0),
            });
        }
        _ => {}
    }
    height = height.min(list.len() as u32);
    let (px, py) = menu_place(core, c, prompt_text, offset, height);
    let picked = Box::new(
        move |core: &mut Core, c: ClientId, choice: Option<(u32, u64)>| {
            if let Some((idx, _)) = choice {
                put_choice(core, c, &list[idx as usize], flag);
            }
        },
    );
    let _ = menu::display(
        core,
        c,
        m,
        menu::NOMOUSE | menu::TAB,
        0,
        None,
        px,
        py,
        menu::BoxLines::Default,
        menu::Styles::default(),
        None,
        Some(picked),
    );
    None
}

/// Completes `word`, at character `offset` of the line (status_prompt_complete).
pub fn complete(
    core: &mut Core,
    c: ClientId,
    prompt_text: &str,
    editor: &Editor,
    word: &str,
    offset: usize,
) -> Option<String> {
    let kind = editor.kind;
    let target = matches!(kind, Kind::Target | Kind::WindowTarget);
    if word.is_empty() && !target {
        return None;
    }

    let mut list = Vec::new();
    let mut flag = None;
    let mut offset = offset;
    let mut out;

    'found: {
        if !target && !word.starts_with("-t") && !word.starts_with("-s") {
            let noun = editor.noun_before(offset, &|w| is_noun(core, w));
            list = self::list(core, word, offset == 0, noun.as_deref());
            out = match list.len() {
                0 => None,
                1 => Some(format!("{} ", list[0])),
                _ => prefix(&list),
            };
            break 'found;
        }

        let s = if target {
            word
        } else {
            flag = word[1..].chars().next();
            offset += 2;
            &word[2..]
        };

        if kind == Kind::WindowTarget {
            let session = core.clients.get(&c).and_then(|cl| cl.session)?;
            out = window_menu(core, c, prompt_text, kind, session, s, offset, None);
            break 'found;
        }

        let Some(colon) = s.find(':') else {
            out = sessions(core, s, flag, &mut list);
            break 'found;
        };

        out = None;
        if !s[colon + 1..].contains('.') {
            let session = if s.starts_with(':') {
                core.clients.get(&c).and_then(|cl| cl.session)
            } else {
                let name = &s[..colon];
                core.sessions
                    .values()
                    .find(|x| x.name == name)
                    .map(|x| x.id)
            };
            let Some(session) = session else {
                break 'found;
            };
            out = window_menu(
                core,
                c,
                prompt_text,
                kind,
                session,
                &s[colon + 1..],
                offset,
                flag,
            );
            out.as_ref()?;
        }
    }

    list.sort();
    for (i, l) in list.iter().enumerate() {
        crate::objects::log_debug(&format!("complete {i}: {l}"));
    }
    if out.as_deref() == Some(word) {
        out = None;
    }
    if out.is_none() {
        list_menu(core, c, prompt_text, list, offset, flag);
    }
    out
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn prefixes() {
        let l = |v: &[&str]| v.iter().map(|s| s.to_string()).collect::<Vec<_>>();
        assert_eq!(prefix(&[]), None);
        assert_eq!(prefix(&l(&["pane"])).as_deref(), Some("pane"));
        assert_eq!(
            prefix(&l(&["pane", "palette", "paste"])).as_deref(),
            Some("pa")
        );
        assert_eq!(prefix(&l(&["tab", "session"])).as_deref(), Some(""));
        assert_eq!(prefix(&l(&["éa", "éb"])).as_deref(), Some("é"));
        assert_eq!(prefix(&l(&["\u{e9}", "\u{e8}"])).as_deref(), Some(""));
    }
}
