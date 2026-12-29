//! palette open (cmd-display-palette.c): every command, the world's listed handlers and the
//! root and prefix tables' bindings, as rows for a picker (fzt -tiered) run in a popup. The
//! picker prints the id of the pick, with a tab and the typed text for a row that asks for
//! text, and the pick runs once the popup closes. A row that offers a choice (a menu, a
//! session, tab or buffer chooser, reorder's places) is a folder of the choices.
//!
//! A row is depth, name, description, the hint of a row that asks for text (empty for the
//! rest), id and tags, separated by tabs. A top-level row's tags are the words of its
//! commands' names and the manual sections they are in, and a handler's own tags; deeper
//! rows have none. With -S the picker is a program that stays running (resident.c): the
//! copy already running draws the palette, and the rows and pick go with the menu rather
//! than through pipes.
//!
//! Differences from the C, where nothing reads them: the world's aliases are its listed
//! handlers (command-alias, -note and -tags are gone): a handler's row runs it, its note is
//! the description, and a handler that opens a menu is a folder of that menu's entries.
//! A binding's or menu item's action is typed, so it runs as it is, never as command text
//! re-parsed; run-shell -C's folders are gone with run-shell. Text a person types into a row
//! (a prompt's answer) and a person's template (choose-tree's, choose-buffer's) are still
//! words, parsed when the pick runs. The pipes to the picker are the popup's (S8b).

use super::s7b_seams::{self as seams, popup_flags};
use crate::command::queue::{Item, Queue, AFTER_HOOK};
use crate::command::{CmdResult, CommandEntry, Found, Request, TargetKind};
use crate::core::Core;
use crate::ids::*;
use crate::keys::bindings::Action;
use std::sync::OnceLock;

const PIECE: &str = "sessions";

/// A prefix binding with no note is named by its action, cut to this.
const PALETTE_NAME_MAX: usize = 48;

pub static OPEN: CommandEntry = CommandEntry {
    piece: PIECE,
    noun: "palette",
    verb: "open",
    old_name: Some("display-palette"),
    alias: None,
    usage: "[-RS] [-b border-lines] [-c target-client] [-h height] [-t target-pane] [-w width] program [argument ...]",
    target: TargetKind::Pane,
    flags: AFTER_HOOK,
    exec: open_exec,
};

/// This module's commands.
pub static ENTRIES: &[&CommandEntry] = &[&OPEN];

pub fn register(registry: &mut crate::registry::Registry) -> Result<(), String> {
    for e in ENTRIES {
        registry.command(PIECE, e)?;
    }
    Ok(())
}

// ------------------------------------------------------------------ the manual's descriptions

/// One command's description in the manual: its first sentence and its section's tags
/// (tools/palette-descriptions.c, read from tmux.1 once rather than generated at build).
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Description {
    pub name: String,
    pub text: String,
    pub tags: String,
}

/// The inline macros whose name is dropped, leaving their words.
const DROPPED: &[&str] = &[
    "Ar", "Ic", "Ql", "Em", "Cm", "Ev", "Pa", "Va", "Xr", "Dq", "Pq", "Sq", "Op", "Ns", "No", "Li",
];

fn starts_macro(line: &str, mac: &str) -> bool {
    line.strip_prefix('.')
        .and_then(|l| l.strip_prefix(mac))
        .is_some_and(|rest| rest.is_empty() || rest.starts_with(char::is_whitespace))
}

/// Appends a line to the text, a macro line reduced to its words (append_line).
fn append_line(text: &mut String, line: &str) {
    if !text.is_empty() {
        text.push(' ');
    }
    let Some(copy) = line.strip_prefix('.') else {
        text.push_str(line);
        return;
    };
    let words: Vec<&str> = copy.split([' ', '\t']).filter(|w| !w.is_empty()).collect();
    let mut i = 0;
    while i < words.len() {
        let mut word = words[i];
        i += 1;
        if word == "Nm" {
            word = "tmux";
        } else if word == "Fl" && i < words.len() {
            if text.chars().last().is_some_and(|c| c != ' ') {
                text.push(' ');
            }
            text.push('-');
            text.push_str(words[i]);
            i += 1;
            continue;
        } else if word == "Xr" && i < words.len() {
            word = words[i];
            i += 1;
            if i < words.len() && words[i].starts_with(|c: char| c.is_ascii_digit()) {
                i += 1;
            }
        } else if DROPPED.contains(&word) {
            continue;
        }
        // Punctuation closes up to the word before it.
        let punct = word.starts_with(['.', ',', ':', ';', ')']);
        match text.chars().last() {
            Some(c) if c != ' ' && !punct => text.push(' '),
            Some(' ') if punct => {
                text.pop();
            }
            _ => {}
        }
        text.push_str(word);
    }
}

/// The first sentence of the text starting at line j (first_sentence).
fn first_sentence(lines: &[&str], j: usize) -> Option<String> {
    let mut text = String::new();
    for line in &lines[j.min(lines.len())..] {
        if starts_macro(line, "D1") && line.starts_with(".D1 Pq alias") {
            continue;
        }
        if ["It", "El", "Pp", "Bl", "Bd"]
            .iter()
            .any(|m| starts_macro(line, m))
        {
            return None;
        }
        append_line(&mut text, line);
        let b = text.as_bytes();
        if let Some(end) = (0..b.len())
            .find(|&k| b[k] == b'.' && (k + 1 == b.len() || b[k + 1].is_ascii_whitespace()))
        {
            text.truncate(end + 1);
            return Some(text);
        }
    }
    None
}

/// The tags of a .Sh line's title: its words in lower case, without "and", plurals made
/// singular (section_tags).
fn section_tags(line: &str) -> String {
    let mut tags: Vec<String> = Vec::new();
    for word in line
        .get(3..)
        .unwrap_or("")
        .split([' ', '\t'])
        .filter(|w| !w.is_empty())
    {
        let mut w = word.to_ascii_lowercase();
        if w == "and" {
            continue;
        }
        // clients and panes are plural; status and miscellaneous aren't.
        let b = w.as_bytes();
        let n = b.len();
        if n > 3 && b[n - 1] == b's' && b[n - 2] != b's' && b[n - 2] != b'u' {
            w.pop();
        }
        tags.push(w);
    }
    tags.join(" ")
}

/// Every command's description in a manual (palette-descriptions.c's main).
pub fn descriptions_of(manual: &str) -> Vec<Description> {
    let lines: Vec<&str> = manual.lines().map(|l| l.trim_end_matches('\r')).collect();
    let mut out: Vec<Description> = Vec::new();
    let mut section = String::new();
    let first_word = |s: &str| s.split_whitespace().next().map(str::to_string);
    for i in 0..lines.len() {
        let line = lines[i];
        if starts_macro(line, "Sh") {
            section = section_tags(line);
            continue;
        }
        let (name, xo) =
            if line == ".It Xo" && i + 1 < lines.len() && lines[i + 1].starts_with(".Ic ") {
                match first_word(&lines[i + 1][4..]) {
                    Some(n) => (n, true),
                    None => continue,
                }
            } else if let Some(rest) = line.strip_prefix(".It Xo Ic ") {
                match first_word(rest) {
                    Some(n) => (n, true),
                    None => continue,
                }
            } else if let Some(rest) = line.strip_prefix(".It Ic ") {
                match first_word(rest) {
                    Some(n) => (n, false),
                    None => continue,
                }
            } else {
                continue;
            };
        if out.iter().any(|d| d.name == name) {
            continue;
        }
        let mut j = i + 1;
        if xo {
            while j < lines.len() && lines[j] != ".Xc" {
                j += 1;
            }
            j += 1;
        }
        if let Some(text) = first_sentence(&lines, j) {
            out.push(Description {
                name,
                text,
                tags: section.clone(),
            });
        }
    }
    out
}

/// The manual's descriptions, read once.
fn descriptions() -> &'static [Description] {
    static D: OnceLock<Vec<Description>> = OnceLock::new();
    D.get_or_init(|| descriptions_of(include_str!("../../data/tmux.1")))
}

fn description_of(entry: &CommandEntry) -> Option<&'static Description> {
    let name = entry.old_name?;
    descriptions().iter().find(|d| d.name == name)
}

// ------------------------------------------------------------------ rows

/// What a row runs.
#[derive(Clone, Debug)]
pub enum Pick {
    /// Nothing: a folder.
    Nothing,
    /// A typed action.
    Action(Action),
    /// Words a person would type, parsed when the pick runs.
    Text(String),
    /// A template the typed text completes (`%%`), parsed when the pick runs.
    Template(String),
}

/// The palette being built and, once the popup closes, what its rows run.
pub struct Palette {
    /// The item that waits for the popup, whose state a pick runs with.
    item: u64,
    tc: ClientId,
    target: Found,
    rows: String,
    picks: Vec<Pick>,
    /// The tags of the top-level rows being added.
    tags: String,
}

/// A field with the tabs and newlines that would split the row made spaces.
fn field(out: &mut String, s: &str) {
    out.push('\t');
    out.extend(s.chars().map(|c| {
        if matches!(c, '\t' | '\n' | '\r') {
            ' '
        } else {
            c
        }
    }));
}

/// Adds the words of `s`, split at any of `seps`, to a space-separated tag list, each once.
pub fn add_tags(tags: &mut String, s: &str, seps: &[char]) {
    for word in s.split(seps).filter(|w| !w.is_empty()) {
        if tags.split(' ').any(|t| t == word) {
            continue;
        }
        if !tags.is_empty() {
            tags.push(' ');
        }
        tags.push_str(word);
    }
}

/// The palette's own substitution: %1 and the first %% take the text as typed, and %%%
/// escapes the characters a double-quoted string acts on. Unlike command prompt's, the text
/// is escaped inside double quotes too, so a typed " cannot end the string early.
pub fn template(template: &str, text: &str) -> String {
    let t: Vec<char> = template.chars().collect();
    let mut out = String::new();
    let mut replaced = false;
    let mut inquotes = false;
    let mut i = 0;
    while i < t.len() {
        let ch = t[i];
        i += 1;
        match ch {
            '\\' => {
                out.push(ch);
                if i < t.len() {
                    out.push(t[i]);
                    i += 1;
                }
                continue;
            }
            '"' => inquotes = !inquotes,
            '%' => {
                let next = t.get(i).copied();
                let take = match next {
                    Some('1') => true,
                    Some('%') if !replaced => {
                        replaced = true;
                        true
                    }
                    _ => false,
                };
                if take {
                    i += 1;
                    let mut quoted = inquotes;
                    if t.get(i) == Some(&'%') {
                        quoted = true;
                        i += 1;
                    }
                    for c in text.chars() {
                        if quoted && "\"\\$;~".contains(c) {
                            out.push('\\');
                        }
                        out.push(c);
                    }
                    continue;
                }
            }
            _ => {}
        }
        out.push(ch);
    }
    out
}

/// The required arguments in a usage, space separated, or None: what is left once the
/// bracketed (optional) parts are gone.
pub fn required(usage: &str) -> Option<String> {
    let mut out = String::new();
    let mut depth = 0;
    for c in usage.chars() {
        if c == '[' {
            depth += 1;
        } else if c == ']' && depth > 0 {
            depth -= 1;
        } else if depth == 0 && (c != ' ' || out.chars().last().is_some_and(|l| l != ' ')) {
            out.push(c);
        }
    }
    let out = out.trim_end_matches(' ').to_string();
    (!out.is_empty()).then_some(out)
}

/// Removes the #[...] style directives from a name.
pub fn strip_styles(s: &str) -> String {
    let mut out = String::new();
    let mut rest = s;
    while !rest.is_empty() {
        if rest.starts_with("#[") {
            if let Some(end) = rest.find(']') {
                rest = &rest[end + 1..];
                continue;
            }
        }
        let c = rest.chars().next().unwrap();
        out.push(c);
        rest = &rest[c.len_utf8()..];
    }
    out
}

/// A name in a foreground colour as SGR codes around it; the name alone for the default.
pub fn sgr_fg(fg: i32, name: &str) -> String {
    use crate::screen::colour::{COLOUR_FLAG_256, COLOUR_FLAG_RGB};
    if fg & COLOUR_FLAG_RGB != 0 {
        let (r, g, b) = ((fg >> 16) & 0xff, (fg >> 8) & 0xff, fg & 0xff);
        format!("\x1b[38;2;{r};{g};{b}m{name}\x1b[39m")
    } else if fg & COLOUR_FLAG_256 != 0 {
        format!("\x1b[38;5;{}m{name}\x1b[39m", fg & 0xff)
    } else if (0..=7).contains(&fg) {
        format!("\x1b[{}m{name}\x1b[39m", 30 + fg)
    } else if (90..=97).contains(&fg) {
        format!("\x1b[{fg}m{name}\x1b[39m")
    } else {
        name.to_string()
    }
}

/// A bound action's name cut for the name column (…), at a character's start.
pub fn cut_name(command: &str) -> String {
    if command.len() <= PALETTE_NAME_MAX {
        return command.to_string();
    }
    let mut cut = PALETTE_NAME_MAX - 1;
    while cut != 0 && !command.is_char_boundary(cut) {
        cut -= 1;
    }
    format!("{}\u{2026}", &command[..cut])
}

impl Palette {
    /// Adds a row; its pick is set by the caller.
    fn add(&mut self, depth: u32, name: &str, desc: &str, hint: Option<&str>, pick: Pick) {
        self.rows.push_str(&depth.to_string());
        field(&mut self.rows, name);
        field(&mut self.rows, desc);
        field(&mut self.rows, hint.unwrap_or(""));
        self.rows.push_str(&format!("\t{}", self.picks.len()));
        let tags = if depth == 0 {
            self.tags.clone()
        } else {
            String::new()
        };
        field(&mut self.rows, &tags);
        self.rows.push('\n');
        self.picks.push(pick);
    }

    /// A format expanded as menu open expands its items' names.
    fn expand(&self, core: &Core, fmt: &str) -> String {
        let ctx = crate::format::Context {
            client: Some(self.tc),
            session: self.target.session,
            tab: self.target.tab,
            pane: self.target.pane,
        };
        crate::format::expand(core, &ctx, fmt)
    }

    /// The row saying a chooser has nothing.
    fn nothing(&mut self, depth: u32, name: &str, desc: &str) {
        let text = Request::MessageShow(at_language::MessageShow {
            text: "Nothing to choose from".into(),
            ..Default::default()
        });
        self.add(depth, name, desc, None, Pick::Action(Action::Request(text)));
    }

    /// A tab's name in the colour the tab bar gives it (its Claude state, from the same
    /// format).
    fn tab_colour(&self, core: &Core, s: SessionId, t: TabId, name: &str) -> String {
        let ctx = crate::format::Context {
            client: None,
            session: Some(s),
            tab: Some(t),
            pane: None,
        };
        let expanded = crate::format::expand(core, &ctx, crate::options::table::CLAUDE_STYLE);
        let mut sy = crate::screen::style::Style::from_cell(&crate::screen::grid::DEFAULT_CELL);
        let mut rest = expanded.as_str();
        while let Some(start) = rest.find("#[") {
            let Some(end) = rest[start..].find(']') else {
                break;
            };
            let _ = sy.parse(
                &crate::screen::grid::DEFAULT_CELL,
                &rest[start + 2..start + end],
            );
            rest = &rest[start + end + 1..];
        }
        sgr_fg(sy.gc.fg, name)
    }

    /// A folder of a session's tabs, each running the template with its id. A tab's name is
    /// in the colour the tab bar gives it, the current one's in brackets.
    fn add_tabs(&mut self, core: &Core, depth: u32, tmpl: &str, by_index: bool, s: SessionId) {
        let Some(session) = core.sessions.get(&s) else {
            return;
        };
        for (idx, wl) in &session.tabs {
            let Some(w) = core.tabs.get(&wl.tab) else {
                continue;
            };
            let wname = if session.current == Some(*idx) {
                format!("[{}]", w.name)
            } else {
                w.name.clone()
            };
            let coloured = self.tab_colour(core, s, w.id, &wname);
            let (id, name, desc) = if by_index {
                (idx.to_string(), idx.to_string(), coloured)
            } else {
                (
                    w.id.to_string(),
                    format!("{idx}: {coloured}"),
                    format!("{} panes", w.panes.len()),
                )
            };
            self.add(depth, &name, &desc, None, Pick::Text(template(tmpl, &id)));
        }
    }

    /// A folder of what a menu or chooser offers, or a row saying there is nothing; false if
    /// the request opens no menu or chooser.
    fn menu(&mut self, core: &Core, depth: u32, name: &str, desc: &str, request: &Request) -> bool {
        match request {
            // With no place, reorder offers the places in a menu.
            Request::SessionReorder(r)
                if r.place.is_none() && r.target.is_none() && !r.after && !r.before =>
            {
                let menu = super::session::reorder_menu(r.source.clone());
                self.menu(core, depth, name, desc, &Request::MenuOpen(menu))
            }
            Request::MenuOpen(m) => {
                // As menu open shows it: an empty name is a separator, and an item whose
                // name expands to nothing or to -name (greyed out) is not offered.
                let mut items = Vec::new();
                for mi in &m.items {
                    if mi.name.is_empty() {
                        continue;
                    }
                    let label = strip_styles(&self.expand(core, &mi.name));
                    if label.is_empty() || label.starts_with('-') {
                        continue;
                    }
                    let Some(action) = mi
                        .action
                        .as_ref()
                        .and_then(|a| seams::action_from_language(core, a).ok())
                    else {
                        continue;
                    };
                    items.push((label, action));
                }
                self.folder(core, depth, name, desc, items);
                true
            }
            Request::BufferChoose(r) => {
                if core.buffers.is_empty() {
                    self.nothing(depth, name, desc);
                    return true;
                }
                self.add(depth, name, desc, None, Pick::Nothing);
                for pb in core.buffers.walk() {
                    let sample = crate::objects::PasteBuffers::sample(pb);
                    let pick = match &r.template {
                        Some(t) => Pick::Text(template(t, &pb.name)),
                        None => Pick::Action(Action::Request(Request::BufferPaste(
                            at_language::BufferPaste {
                                bracketed: true,
                                buffer: Some(pb.name.clone()),
                                ..Default::default()
                            },
                        ))),
                    };
                    self.add(depth + 1, &pb.name, &sample, None, pick);
                }
                true
            }
            Request::SessionChoose(r) => {
                // tmux's own default: switch to the chosen session or tab.
                let tmpl = r
                    .template
                    .clone()
                    .unwrap_or_else(|| "client switch -Zt '%%'".to_string());
                self.add(depth, name, desc, None, Pick::Nothing);
                let mut sessions: Vec<&crate::objects::Session> =
                    core.sessions.values().filter(|s| !s.hidden()).collect();
                sessions.sort_by(|a, b| a.name.cmp(&b.name));
                for s in sessions {
                    let sdesc = format!(
                        "{} windows{}",
                        s.tabs.len(),
                        if s.attached != 0 { " (attached)" } else { "" }
                    );
                    if r.sessions_collapsed {
                        self.add(
                            depth + 1,
                            &s.name,
                            &sdesc,
                            None,
                            Pick::Text(template(&tmpl, &s.id.to_string())),
                        );
                    } else {
                        self.add(depth + 1, &s.name, &sdesc, None, Pick::Nothing);
                        self.add_tabs(core, depth + 2, &tmpl, false, s.id);
                    }
                }
                true
            }
            _ => false,
        }
    }

    /// A folder of a menu's items, or the row saying there is nothing.
    fn folder(
        &mut self,
        core: &Core,
        depth: u32,
        name: &str,
        desc: &str,
        items: Vec<(String, Action)>,
    ) {
        if items.is_empty() {
            self.nothing(depth, name, desc);
            return;
        }
        self.add(depth, name, desc, None, Pick::Nothing);
        for (label, action) in items {
            self.node(core, depth + 1, &label, "", &action, true);
        }
    }

    /// A row for a command prompt that only asks for one line of text, with its hint and
    /// template; false for one that can't be asked in the picker (a key to press, several
    /// prompts, or, unless its formats were already expanded, a template that is itself a
    /// format). A prompt for a tab is a folder of the tabs.
    fn prompt(
        &mut self,
        core: &Core,
        depth: u32,
        name: &str,
        desc: &str,
        request: &Request,
        expanded: bool,
    ) -> bool {
        let Request::CommandPrompt(r) = request else {
            return false;
        };
        if r.key_name || r.one_key {
            return false;
        }
        if r.template_is_format && !expanded {
            return false;
        }
        let Some(tmpl) = &r.template else {
            return false;
        };
        if r.prompts.as_deref().is_some_and(|p| p.contains(',')) {
            return false;
        }
        let b = tmpl.as_bytes();
        if (0..b.len())
            .any(|k| b[k] == b'%' && b.get(k + 1).is_some_and(|c| (b'2'..=b'9').contains(c)))
        {
            return false;
        }
        if r.prompt_type.as_deref() == Some("window-target") {
            self.add(depth, name, desc, None, Pick::Nothing);
            if let Some(s) = self.target.session {
                self.add_tabs(core, depth + 1, tmpl, true, s);
            }
            return true;
        }
        let mut hint = match &r.prompts {
            Some(p) => p.trim_end_matches([':', ' ']).to_string(),
            None => {
                let words: Vec<String> = tmpl
                    .split(' ')
                    .filter(|w| !w.is_empty())
                    .take(3)
                    .map(str::to_string)
                    .collect();
                at_language::words::find(&words)
                    .ok()
                    .and_then(|(c, _, _)| required(c.usage))
                    .unwrap_or_else(|| "text".to_string())
            }
        };
        if let Some(init) = &r.inputs {
            hint = format!("{hint} (now {})", self.expand(core, init));
        }
        self.add(depth, name, desc, Some(&hint), Pick::Template(tmpl.clone()));
        true
    }

    /// A row for an action: one that asks for text, a folder of what a menu or chooser
    /// offers, or one that runs. `expanded` is set when its formats were already expanded,
    /// as a menu item's are.
    fn node(
        &mut self,
        core: &Core,
        depth: u32,
        name: &str,
        desc: &str,
        action: &Action,
        expanded: bool,
    ) {
        match action {
            Action::Request(r) => {
                if self.prompt(core, depth, name, desc, r, expanded)
                    || self.menu(core, depth, name, desc, r)
                {
                    return;
                }
            }
            Action::Handler(h) => {
                if let Some((_, entries)) = seams::handler_menu(core, h) {
                    let items = entries
                        .into_iter()
                        .filter(|e| !e.label.is_empty() && !e.label.starts_with('-'))
                        .filter_map(|e| Some((strip_styles(&e.label), e.action?)))
                        .collect();
                    self.folder(core, depth, name, desc, items);
                    return;
                }
            }
            Action::Sequence(_) => {}
        }
        self.add(depth, name, desc, None, Pick::Action(action.clone()));
    }

    /// The tags of the commands an action runs (palette_set_tags).
    fn set_tags(&mut self, core: &Core, action: &Action) {
        self.tags.clear();
        match action {
            Action::Request(r) => {
                if let Some(e) = entry_of(core, r) {
                    entry_tags(&mut self.tags, e);
                }
            }
            Action::Handler(h) => {
                if let Some(h) = core.registry.find_handler(h) {
                    add_tags(&mut self.tags, h.tags, &[' ', ',']);
                }
            }
            Action::Sequence(actions) => {
                let mut tags = String::new();
                for a in actions {
                    self.set_tags(core, a);
                    add_tags(&mut tags, &self.tags.clone(), &[' ']);
                }
                self.tags = tags;
            }
        }
    }

    /// Every command: one that takes nothing runs, one whose one argument is a choice is a
    /// folder of the choices, and the rest ask for their arguments.
    fn add_commands(&mut self, core: &Core) {
        for e in core.registry.commands.clone() {
            let name = format!("{} {}", e.noun, e.verb);
            self.tags.clear();
            entry_tags(&mut self.tags, e);
            let desc = description_of(e).map_or(e.usage, |d| d.text.as_str());
            let Some(req) = required(e.usage) else {
                match at_language::words::parse_text(&name) {
                    Ok(r) => match r.request {
                        Some(r) => self.node(core, 0, &name, desc, &Action::Request(r), false),
                        None => self.add(0, &name, desc, None, Pick::Text(name.clone())),
                    },
                    Err(_) => self.add(0, &name, desc, None, Pick::Text(name.clone())),
                }
                continue;
            };
            // A single required argument with fixed alternatives is a choice.
            if req.contains('|') && !req.contains(' ') {
                self.add(0, &name, desc, None, Pick::Nothing);
                for choice in req.split('|') {
                    self.add(1, choice, "", None, Pick::Text(format!("{name} {choice}")));
                }
                continue;
            }
            // One argument is quoted, so a name with spaces stays one; several are words.
            let tmpl = if req.contains(' ') {
                format!("{name} %%")
            } else {
                format!("{name} \"%%%\"")
            };
            self.add(0, &name, desc, Some(&req), Pick::Template(tmpl));
        }
    }

    /// The world's listed handlers, by name: what the aliases were.
    fn add_handlers(&mut self, core: &Core) {
        let mut handlers: Vec<(&'static str, &'static str, &'static str)> = core
            .registry
            .handlers
            .iter()
            .filter(|h| h.listed)
            .map(|h| (h.name, h.note, h.tags))
            .collect();
        handlers.sort();
        for (name, note, tags) in handlers {
            self.tags.clear();
            add_tags(&mut self.tags, tags, &[' ', ',']);
            self.node(core, 0, name, note, &Action::Handler(name), false);
        }
    }

    /// The bindings in the prefix and root tables. No key reaches the prefix table, so its
    /// bindings are named by what they do, not by their key.
    fn add_bindings(&mut self, core: &Core) {
        for (i, table) in ["prefix", "root"].iter().enumerate() {
            let Some(t) = core.bindings.tables.get(*table) else {
                continue;
            };
            for bd in t.bindings.values() {
                self.set_tags(core, &bd.action);
                let command = seams::action_text(&bd.action);
                let (name, desc) = if i == 1 {
                    let key = crate::keys::key_name(bd.key);
                    match &bd.note {
                        Some(note) => (key, format!("{note}  ({command})")),
                        None => (key, command.clone()),
                    }
                } else if let Some(note) = &bd.note {
                    (note.clone(), command.clone())
                } else if command.len() > PALETTE_NAME_MAX {
                    // The picker sizes the name column to the longest name, so a long
                    // action would push every description out of the popup.
                    (cut_name(&command), command.clone())
                } else {
                    (command.clone(), "key binding".to_string())
                };
                self.node(core, 0, &name, &desc, &bd.action, false);
            }
        }
    }
}

/// The registry's entry for a request.
fn entry_of(core: &Core, r: &Request) -> Option<&'static CommandEntry> {
    let name = at_language::words::command_name(r)?;
    let (noun, verb) = name.split_once(' ').unwrap_or((name, ""));
    core.registry.find(noun, verb)
}

/// A command's tags: the words of its name and old name, and its manual section's tags.
fn entry_tags(tags: &mut String, e: &CommandEntry) {
    add_tags(tags, &format!("{} {}", e.noun, e.verb), &[' ', '-']);
    if let Some(old) = e.old_name {
        add_tags(tags, old, &['-']);
    }
    if let Some(d) = description_of(e) {
        add_tags(tags, &d.tags, &[' ']);
    }
}

/// The pick a picker printed: the row's id and the text typed, None for no valid row.
pub fn read_pick(out: &[u8], count: usize) -> Option<(usize, String)> {
    let text = String::from_utf8_lossy(out);
    let line = text.split(['\r', '\n']).next().unwrap_or("");
    let (id, typed) = match line.split_once('\t') {
        Some((id, typed)) => (id, typed.to_string()),
        None => (line, String::new()),
    };
    if id.is_empty() || !id.bytes().all(|b| b.is_ascii_digit()) {
        return None;
    }
    let id: usize = id.parse().ok()?;
    (id < count).then_some((id, typed))
}

/// Runs the pick, if there is one, once the popup has closed.
fn close(core: &mut Core, p: Palette, status: i32, out: Vec<u8>) {
    if status != 0 {
        return;
    }
    let Some((id, typed)) = read_pick(&out, p.picks.len()) else {
        return;
    };
    let text = match &p.picks[id] {
        Pick::Nothing => return,
        Pick::Action(a) => {
            seams::insert_after_id(core, p.item, vec![a.clone()]);
            return;
        }
        Pick::Text(t) => t.clone(),
        Pick::Template(t) => template(t, &typed),
    };
    match crate::command::parse::config_to_requests(&text) {
        Ok(requests) => {
            let actions = requests.into_iter().map(Action::Request).collect();
            seams::insert_after_id(core, p.item, actions);
        }
        Err((_, error)) => seams::insert_error_after_id(core, p.item, &error),
    }
}

fn open_exec(core: &mut Core, item: &mut Item) -> CmdResult {
    let Some(Request::PaletteOpen(r)) = seams::request(item) else {
        return seams::wrong(item);
    };
    let Some(target) = seams::target(core, item, r.target.as_ref(), TargetKind::Pane, 0) else {
        return CmdResult::Error;
    };
    let Ok(Some(tc)) = seams::target_client(core, item, r.client.as_ref(), false) else {
        return CmdResult::Error;
    };
    let Some(s) = target.session else {
        return CmdResult::Error;
    };
    if seams::overlay_open(core, tc) && (!r.replace || !seams::popup_present(core, tc)) {
        return CmdResult::Normal;
    }
    let (tty_sx, tty_sy) = core.client(tc).map_or((0, 0), |c| (c.tty.sx, c.tty.sy));
    let mut h = tty_sy / 2;
    if let Some(v) = &r.height {
        match seams::percentage(v, 3, tty_sy as i64, tty_sy) {
            Ok(n) => h = n,
            Err(e) => {
                item.error(&format!("height {e}"));
                return CmdResult::Error;
            }
        }
    }
    let mut w = tty_sx / 2;
    if let Some(v) = &r.width {
        match seams::percentage(v, 3, tty_sx as i64, tty_sx) {
            Ok(n) => w = n,
            Err(e) => {
                item.error(&format!("width {e}"));
                return CmdResult::Error;
            }
        }
    }
    let lines = match &r.border_lines {
        None => seams::BOX_LINES_DEFAULT,
        Some(value) => {
            let choice = crate::options::table_find(core, "popup-border-lines")
                .ok_or_else(|| "unknown option".to_string())
                .and_then(|e| crate::options::find_choice(e, value));
            match choice {
                Ok(n) => n as i32,
                Err(cause) => {
                    item.error(&format!("popup-border-lines {cause}"));
                    return CmdResult::Error;
                }
            }
        }
    };

    let mut p = Palette {
        item: item.id,
        tc,
        target,
        rows: String::new(),
        picks: Vec::new(),
        tags: String::new(),
    };
    p.add_commands(core);
    p.add_handlers(core);
    p.add_bindings(core);

    // With -R, a popup already open is closed and this palette opens in its place.
    // Whatever waited for that popup waits for this one instead, so this command holds no
    // queue of its own.
    let mut waiting = None;
    if seams::overlay_open(core, tc) {
        waiting = seams::popup_take_item(core, tc);
        seams::clear_overlay(core, tc);
        if let Some(w) = waiting {
            p.item = w;
        }
    }

    // A picker that fails (not 0, nor 130 for a cancel) leaves the popup open on what it
    // printed until a key, so the failure is seen, not a flash.
    let argv = r.argv.clone();
    let spec = seams::PopupSpec {
        flags: popup_flags::CLOSEEXITCANCEL | popup_flags::CLOSEANYKEY,
        lines,
        item: p.item,
        px: tty_sx.wrapping_sub(w) / 2,
        py: tty_sy.wrapping_sub(h) / 2,
        sx: w,
        sy: h,
        environment: None,
        shell_command: None,
        argv: argv.clone(),
        cwd: seams::client_cwd(core, Some(tc), Some(s)),
        title: String::new(),
        client: tc,
        session: s,
        style: None,
        border_style: None,
    };
    let rows = std::mem::take(&mut p.rows).into_bytes();
    let failed = seams::popup_program(
        core,
        spec,
        r.resident,
        rows,
        Box::new(move |core, status, out| close(core, p, status, out)),
    );
    if failed.is_err() {
        item.error(&format!(
            "can't open a {w}x{h} popup running {}",
            argv.first().map_or("", |s| s.as_str())
        ));
        if let Some(waiting) = waiting {
            Queue::continue_item(core, waiting);
        }
        return CmdResult::Error;
    }
    if waiting.is_some() {
        CmdResult::Normal
    } else {
        CmdResult::Wait
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn the_template_escapes_as_the_c_does() {
        assert_eq!(
            template("tab rename \"%%%\"", "a \"b\" $c"),
            r#"tab rename "a \"b\" \$c""#
        );
        // Inside double quotes the text is escaped even with %% (unlike command prompt).
        assert_eq!(template("x \"%%\"", "a;b"), r#"x "a\;b""#);
        assert_eq!(template("x %%", "a;b"), "x a;b");
        assert_eq!(template("x %% %%", "v"), "x v %%");
        assert_eq!(template("x %1 %1", "v"), "x v v");
        assert_eq!(template(r"x \%% %%", "v"), r"x \%% v");
        assert_eq!(template("50%", "v"), "50%");
    }

    #[test]
    fn required_arguments_are_what_brackets_leave() {
        assert_eq!(
            required("[-t target-window] new-name"),
            Some("new-name".into())
        );
        assert_eq!(required("[-a] [-t target-pane]"), None);
        assert_eq!(
            required("[-t target-window] working|waiting|attention|done"),
            Some("working|waiting|attention|done".into())
        );
        assert_eq!(
            required("-p server-pid [-t target-pane] pane-file"),
            Some("-p server-pid pane-file".into())
        );
        assert_eq!(required(""), None);
    }

    #[test]
    fn tags_are_added_once_each() {
        let mut t = String::new();
        add_tags(&mut t, "session new", &[' ', '-']);
        add_tags(&mut t, "new-session", &['-']);
        add_tags(&mut t, "client session", &[' ']);
        assert_eq!(t, "session new client");
        add_tags(&mut t, "a,,b", &[' ', ',']);
        assert_eq!(t, "session new client a b");
    }

    #[test]
    fn styles_are_stripped_and_colours_are_sgr() {
        assert_eq!(strip_styles("#[fg=red]Kill#[default] pane"), "Kill pane");
        assert_eq!(strip_styles("#[unclosed"), "#[unclosed");
        assert_eq!(sgr_fg(1, "w"), "\x1b[31mw\x1b[39m");
        assert_eq!(sgr_fg(92, "w"), "\x1b[92mw\x1b[39m");
        assert_eq!(
            sgr_fg(208 | crate::screen::colour::COLOUR_FLAG_256, "w"),
            "\x1b[38;5;208mw\x1b[39m"
        );
        assert_eq!(
            sgr_fg(0x10_20_30 | crate::screen::colour::COLOUR_FLAG_RGB, "w"),
            "\x1b[38;2;16;32;48mw\x1b[39m"
        );
        assert_eq!(sgr_fg(8, "w"), "w");
    }

    #[test]
    fn a_long_name_is_cut_at_a_character() {
        let long = "x".repeat(60);
        assert_eq!(cut_name(&long), format!("{}\u{2026}", "x".repeat(47)));
        let wide = "é".repeat(30); // 60 bytes
        let cut = cut_name(&wide);
        assert!(cut.ends_with('\u{2026}'));
        assert_eq!(cut.chars().count(), 24);
        assert_eq!(cut_name("short"), "short");
    }

    #[test]
    fn rows_are_tab_separated_with_their_ids() {
        let mut p = Palette {
            item: 0,
            tc: ClientId(0),
            target: Found::default(),
            rows: String::new(),
            picks: Vec::new(),
            tags: "a b".into(),
        };
        p.add(0, "name\twith tab", "desc", Some("hint"), Pick::Nothing);
        p.add(1, "child", "", None, Pick::Text("x".into()));
        assert_eq!(
            p.rows,
            "0\tname with tab\tdesc\thint\t0\ta b\n1\tchild\t\t\t1\t\n"
        );
    }

    #[test]
    fn a_pick_names_a_row_and_its_text() {
        assert_eq!(read_pick(b"3\n", 5), Some((3, String::new())));
        assert_eq!(
            read_pick(b"2\thello world\r\n", 5),
            Some((2, "hello world".into()))
        );
        assert_eq!(read_pick(b"5", 5), None);
        assert_eq!(read_pick(b"", 5), None);
        assert_eq!(read_pick(b"x", 5), None);
    }

    #[test]
    fn the_manual_gives_first_sentences_and_section_tags() {
        let manual = ".Sh CLIENTS AND SESSIONS\n\
            .It Xo Ic attach-session\n.Op Fl d\n.Xc\n.D1 Pq alias: Ic attach\n\
            If run from outside\n.Nm ,\ncreate a client. More text.\n\
            .It Ic has-session Op Fl t Ar target-session\nReport an error and exit with 1 if the\nspecified session does not exist.\n\
            .Sh WINDOWS AND PANES\n.It Xo\n.Ic split-window\n.Xc\nCreate a new pane by splitting\n.Ar target-pane :\n.Fl h\ndoes a horizontal split.\n";
        let d = descriptions_of(manual);
        assert_eq!(
            d,
            vec![
                Description {
                    name: "attach-session".into(),
                    text: "If run from outside tmux, create a client.".into(),
                    tags: "client session".into()
                },
                Description {
                    name: "has-session".into(),
                    text:
                        "Report an error and exit with 1 if the specified session does not exist."
                            .into(),
                    tags: "client session".into()
                },
                Description {
                    name: "split-window".into(),
                    text: "Create a new pane by splitting target-pane: -h does a horizontal split."
                        .into(),
                    tags: "window pane".into()
                },
            ]
        );
    }

    #[test]
    fn the_real_manual_describes_the_palettes_commands() {
        let d = descriptions();
        assert!(d.len() > 100, "{}", d.len());
        let find = |n: &str| {
            d.iter()
                .find(|x| x.name == n)
                .map(|x| (x.text.as_str(), x.tags.as_str()))
        };
        let (text, tags) = find("new-session").unwrap();
        assert!(text.ends_with('.'), "{text}");
        assert_eq!(tags, "client session");
        assert!(find("display-palette").is_some());
    }
}
