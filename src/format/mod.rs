//! Formats (S4): format.c and format-draw.c, kept for what draws (the status bars, a tab's
//! name, `message show`, `-F` on list commands), never for logic in a binding.
//!
//! What changed from the C, and why:
//! - A tree ([`Tree`]) names its client, session, winlink, tab, pane and paste buffer by
//!   number and borrows the core; expanding reads, never changes, the world.
//! - `#(command)` runs nothing and expands to nothing (decision 6 of docs/PLAN.md: formats
//!   only draw; no world format uses one, and the regress cases expect what a job's first,
//!   still empty, result gave).
//! - strftime is this crate's ([`time`]), printing what each platform's C library printed.
//! - The flight recorder's look at each format being expanded (EVENT_FORMAT_EXPANDING) is a
//!   function the flight piece sets ([`set_expanding_hook`]), since expanding holds the core
//!   only to read it.

pub mod draw;
pub mod fields;
pub mod seams;
#[cfg(test)]
pub(crate) mod tests;
pub mod time;

/// A value typed as its field's function or its option's table types it (struct
/// format_value, ordos/format.h's format_typed): what a tool's Query and List records read.
pub use fields::Value as Typed;

use crate::ids::*;
use crate::options::Place;
use std::collections::BTreeMap;
use std::sync::OnceLock;

/// A field a piece registers (format_register): its value from the core and the context.
pub type FormatCallback = fn(&crate::Core, &Context) -> Option<String>;

/// What a field is expanded for (struct format_place): the tree's client, session, tab and
/// pane.
#[derive(Default, Clone, Copy, Debug, PartialEq, Eq)]
pub struct Context {
    pub client: Option<ClientId>,
    pub session: Option<SessionId>,
    pub tab: Option<TabId>,
    pub pane: Option<PaneId>,
}

/// Tree flags (FORMAT_*).
pub const FORMAT_STATUS: u32 = 0x1;
pub const FORMAT_FORCE: u32 = 0x2;
pub const FORMAT_NOJOBS: u32 = 0x4;
pub const FORMAT_VERBOSE: u32 = 0x8;
pub const FORMAT_LAST: u32 = 0x10;
pub const FORMAT_JOBEVENT: u32 = 0x20;
/// Tags: none, or a pane's or tab's (FORMAT_PANE|id, FORMAT_WINDOW|id).
pub const FORMAT_NONE: u32 = 0;
pub const FORMAT_PANE: u32 = 0x8000_0000;
pub const FORMAT_WINDOW: u32 = 0x4000_0000;

// Modifiers (format.c's FORMAT_TIMESTRING ...).
const TIMESTRING: u32 = 0x1;
const BASENAME: u32 = 0x2;
const DIRNAME: u32 = 0x4;
const QUOTE_SHELL: u32 = 0x8;
const LITERAL: u32 = 0x10;
const EXPAND: u32 = 0x20;
const EXPANDTIME: u32 = 0x40;
const SESSIONS: u32 = 0x80;
const WINDOWS: u32 = 0x100;
const PANES: u32 = 0x200;
const PRETTY: u32 = 0x400;
const LENGTH: u32 = 0x800;
const WIDTH: u32 = 0x1000;
const QUOTE_STYLE: u32 = 0x2000;
const WINDOW_NAME: u32 = 0x4000;
const SESSION_NAME: u32 = 0x8000;
const CHARACTER: u32 = 0x10000;
const COLOUR: u32 = 0x20000;
const CLIENTS: u32 = 0x40000;
const NOT: u32 = 0x80000;
const NOT_NOT: u32 = 0x100000;
const REPEAT: u32 = 0x200000;

/// Limit on recursion.
const LOOP_LIMIT: u32 = 100;

/// Expand flags (FORMAT_EXPAND_*).
const EXPAND_TIME: u32 = 0x1;
const EXPAND_NOJOBS: u32 = 0x2;

/// What a tree was made for (enum format_type).
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub enum TreeType {
    #[default]
    Unknown,
    Session,
    Tab,
    Pane,
}

/// A variable a caller added (struct format_entry): text, a time, or a function giving text.
#[derive(Clone)]
pub enum Entry {
    Text(String),
    Time(i64),
    Callback(fn(&Tree<'_>) -> Option<String>),
}

/// A mouse event a tree's command item ran with (the tree's struct mouse_event): where it
/// was, which pane it was over, and where the client's status lines are.
#[derive(Clone, Copy, Debug, Default)]
pub struct MouseAt {
    pub valid: bool,
    pub x: u32,
    pub y: u32,
    pub b: u32,
    pub pane: Option<PaneId>,
    /// The client's status lines' first row (0 when on top, -1 for none), and how many.
    pub statusat: i32,
    pub statuslines: u32,
    /// The event as the client read it, for the commands' mouse functions.
    pub event: crate::keys::Mouse,
}

/// A format tree (struct format_tree): what a format is expanded against.
pub struct Tree<'a> {
    pub core: &'a crate::Core,
    pub kind: TreeType,
    /// format_defaults' client (ft->c), session, winlink (session, index), tab, pane.
    pub c: Option<ClientId>,
    pub s: Option<SessionId>,
    pub wl: Option<(SessionId, u32)>,
    pub w: Option<TabId>,
    pub wp: Option<PaneId>,
    /// The newest paste buffer, by name.
    pub pb: Option<String>,
    /// The client the tree was made for (ft->client).
    pub client: Option<ClientId>,
    pub flags: u32,
    pub tag: u32,
    pub m: MouseAt,
    pub entries: BTreeMap<String, Entry>,
}

/// Expansion's state (struct format_expand_state): the recursion depth, the time it reads,
/// and its flags.
#[derive(Clone)]
struct State {
    loop_: u32,
    time: Option<time::Tm>,
    flags: u32,
}

/// Single-character aliases (format_upper, format_lower).
fn alias(ch: u8) -> Option<&'static str> {
    match ch {
        b'D' => Some("pane_id"),
        b'F' => Some("tab_flags"),
        b'H' => Some("host"),
        b'I' => Some("tab_index"),
        b'P' => Some("pane_index"),
        b'S' => Some("session_name"),
        b'T' => Some("pane_title"),
        b'W' => Some("tab_name"),
        b'h' => Some("host_short"),
        _ => None,
    }
}

/// Whose a sort is and how (struct sort_criteria): sort.c's orders.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum SortOrder {
    /// The objects' own order (the sessions row's, a session's tab indexes, clients').
    Order,
    Index,
    Name,
    Activity,
    Creation,
}

#[derive(Clone, Copy, Debug)]
pub struct SortCriteria {
    pub order: SortOrder,
    pub reversed: bool,
}

static EXPANDING: OnceLock<fn(&str)> = OnceLock::new();

/// The flight recorder's look at each format before it is expanded
/// (EVENT_FORMAT_EXPANDING): set once, by the piece.
pub fn set_expanding_hook(hook: fn(&str)) {
    let _ = EXPANDING.set(hook);
}

impl<'a> Tree<'a> {
    /// A new tree (format_create): for a client, run by a command item or not, with a tag and
    /// flags. A client below the server's level runs nothing (server-low.c).
    pub fn new(
        core: &'a crate::Core,
        client: Option<ClientId>,
        item: Option<&crate::command::queue::Item>,
        tag: u32,
        flags: u32,
    ) -> Self {
        let mut ft = Tree {
            core,
            kind: TreeType::Unknown,
            c: None,
            s: None,
            wl: None,
            w: None,
            wp: None,
            pb: None,
            client,
            flags,
            tag,
            m: MouseAt::default(),
            entries: BTreeMap::new(),
        };
        let low = item.is_some_and(|i| i.low_trust)
            || client
                .and_then(|c| core.clients.get(&c))
                .is_some_and(|c| c.low_trust);
        if low {
            ft.flags |= FORMAT_NOJOBS;
        }
        if let Some(item) = item {
            // The event the item ran with (format_create_add_item); the item's own formats
            // (cmdq_merge_formats) are the queue's, added by its caller.
            if let Some(m) = item.event.as_ref().and_then(|e| e.mouse) {
                ft.m = seams::mouse_at(&m);
            }
        }
        ft
    }

    /// A tree with its defaults (format_create_defaults): made for the item's client.
    pub fn with_defaults(
        core: &'a crate::Core,
        item: Option<&crate::command::queue::Item>,
        c: Option<ClientId>,
        s: Option<SessionId>,
        wl: Option<(SessionId, u32)>,
        wp: Option<PaneId>,
    ) -> Self {
        let client = item.and_then(|i| i.client);
        let mut ft = Tree::new(core, client, item, FORMAT_NONE, 0);
        ft.defaults(c, s, wl, wp);
        ft
    }

    /// Set what the tree is for (format_defaults): what isn't given comes from what is, the
    /// session from the client, the winlink its current one, the pane its tab's active one.
    pub fn defaults(
        &mut self,
        c: Option<ClientId>,
        s: Option<SessionId>,
        wl: Option<(SessionId, u32)>,
        wp: Option<PaneId>,
    ) {
        let core = self.core;
        self.kind = if wp.is_some() {
            TreeType::Pane
        } else if wl.is_some() {
            TreeType::Tab
        } else if s.is_some() {
            TreeType::Session
        } else {
            TreeType::Unknown
        };
        let s = s.or_else(|| c.and_then(|c| core.clients.get(&c)).and_then(|c| c.session));
        let wl = wl.or_else(|| {
            let s = s?;
            Some((s, core.sessions.get(&s)?.current?))
        });
        let wp = wp.or_else(|| {
            let (sid, idx) = wl?;
            let tab = core.sessions.get(&sid)?.winlink(idx)?.tab;
            core.tabs.get(&tab)?.active
        });
        if let Some(c) = c.filter(|c| core.clients.contains_key(c)) {
            if self.s.is_none() {
                self.s = core.clients.get(&c).and_then(|c| c.session);
            }
            self.c = Some(c);
        }
        if let Some(s) = s {
            self.s = Some(s);
        }
        if let Some((sid, idx)) = wl {
            if self.w.is_none() {
                self.w = core
                    .sessions
                    .get(&sid)
                    .and_then(|s| s.winlink(idx))
                    .map(|l| l.tab);
            }
            self.wl = Some((sid, idx));
        }
        if let Some(wp) = wp {
            if self.w.is_none() {
                self.w = core.panes.get(&wp).map(|p| p.tab);
            }
            self.wp = Some(wp);
            // The pane's mode adds its own variables (wme->mode->formats): copy mode's
            // scroll_position, selection_present, copy_cursor_x and the rest.
            let fields = core
                .panes
                .get(&wp)
                .and_then(|p| p.modes.first())
                .map(|m| m.formats(core))
                .unwrap_or_default();
            for (k, v) in fields {
                self.add(k, v);
            }
        }
        self.pb = ROW_BUFFER
            .with(|b| b.borrow().clone())
            .or_else(|| core.buffers.top().map(|pb| pb.name.clone()));
    }

    /// The tree's tab (format_defaults_window).
    pub fn set_tab(&mut self, w: TabId) {
        self.w = Some(w);
    }

    /// Add a variable's text (format_add).
    pub fn add(&mut self, key: &str, value: impl Into<String>) {
        self.entries
            .insert(key.to_string(), Entry::Text(value.into()));
    }

    /// Add a variable's time, in seconds (format_add_tv).
    pub fn add_time(&mut self, key: &str, seconds: i64) {
        self.entries.insert(key.to_string(), Entry::Time(seconds));
    }

    /// Add a variable a function gives (format_add_cb).
    pub fn add_cb(&mut self, key: &str, cb: fn(&Tree<'_>) -> Option<String>) {
        self.entries.insert(key.to_string(), Entry::Callback(cb));
    }

    /// Merge another tree's added variables (format_merge).
    pub fn merge(&mut self, from: &Tree<'_>) {
        for (k, e) in &from.entries {
            if let Entry::Text(v) = e {
                self.add(k, v.clone());
            }
        }
    }

    /// The tree's pane (format_get_pane).
    pub fn pane(&self) -> Option<PaneId> {
        self.wp
    }

    /// The context a registered field is given (struct format_place).
    pub fn context(&self) -> Context {
        Context {
            client: self.c,
            session: self.s,
            tab: self.w,
            pane: self.wp,
        }
    }

    /// Each variable and its value (format_each): the fields with a value, then the tree's
    /// own.
    pub fn each(&self, mut cb: impl FnMut(&str, &str)) {
        for (key, get) in fields::TABLE {
            if let Some(v) = get(self).text() {
                cb(key, &v);
            }
        }
        for (k, e) in &self.entries {
            let v = match e {
                Entry::Text(s) => s.clone(),
                Entry::Time(t) => t.to_string(),
                Entry::Callback(f) => f(self).unwrap_or_default(),
            };
            cb(k, &v);
        }
    }

    /// Is logging on for this tree (format_logging)?
    fn logging(&self) -> bool {
        self.flags & FORMAT_VERBOSE != 0 || seams::log_enabled()
    }

    fn log(&self, es: &State, text: impl FnOnce() -> String) {
        if !self.logging() {
            return;
        }
        let s = text();
        seams::log_debug(&s);
        if self.flags & FORMAT_VERBOSE != 0 {
            // cmdq_print of "#" with the depth in spaces: the command's -v output.
            let depth = (es.loop_ as usize).min(10);
            seams::verbose(&format!("#{}{}", &"          "[..depth], s));
        }
    }

    /// Expand a format (format_expand).
    pub fn expand(&self, fmt: &str) -> String {
        let mut es = State {
            loop_: 0,
            time: None,
            flags: 0,
        };
        self.expand1(&mut es, fmt)
    }

    /// Expand a format, passing it through strftime first (format_expand_time).
    pub fn expand_time(&self, fmt: &str) -> String {
        let mut es = State {
            loop_: 0,
            time: None,
            flags: EXPAND_TIME,
        };
        self.expand1(&mut es, fmt)
    }

    /// A field's value, typed as its function gives it (format_field): None if key is not a
    /// field.
    pub fn field(&self, key: &str) -> Option<fields::Value> {
        fields::find(key).map(|get| get(self))
    }

    /// A variable's value as #{key} shows it (format_lookup): a user option, a variable added
    /// to the tree or a field.
    pub fn lookup(&self, key: &str) -> Option<String> {
        self.find(key, 0, None)
    }

    /// Find a variable (format_find_key): an option (the server's, the pane's, the tab's, the
    /// global tab ones, the session's, the global session ones), a field, a registered field,
    /// a variable added to the tree, or (unless it is to be a time) the environment.
    fn find(&self, key: &str, modifiers: u32, time_format: Option<&str>) -> Option<String> {
        let core = self.core;
        let mut places = vec![Place::Server];
        if let Some(p) = self.wp {
            places.push(Place::Pane(p));
        }
        if let Some(w) = self.w {
            places.push(Place::Tab(w));
        }
        places.push(Place::GlobalTab);
        if let Some(s) = self.s {
            places.push(Place::Session(s));
        }
        places.push(Place::GlobalSession);
        let mut found: Option<String> = None;
        let mut t: i64 = 0;
        let option = places
            .into_iter()
            .find_map(|p| crate::options::parse_get(core, p, key, false));
        let mut have = false;
        if let Some((o, idx)) = option {
            found = Some(crate::options::to_string(o, idx, true));
            have = true;
        }
        if !have {
            if let Some(get) = fields::find(key) {
                match get(self) {
                    fields::Value::Time(Some(secs)) => t = secs,
                    fields::Value::Time(None) => {}
                    v => found = v.text(),
                }
                have = true;
            }
        }
        if !have {
            if let Some((_, cb)) = core.registry.formats.iter().find(|(name, _)| *name == key) {
                found = cb(core, &self.context());
                have = true;
            }
        }
        if !have {
            if let Some(e) = self.entries.get(key) {
                match e {
                    Entry::Time(secs) => t = *secs,
                    Entry::Text(s) => found = Some(s.clone()),
                    Entry::Callback(f) => found = Some(f(self).unwrap_or_default()),
                }
                have = true;
            }
        }
        if !have && modifiers & TIMESTRING == 0 {
            if let Some(v) = seams::environment_value(core, self.s, key) {
                found = Some(v);
                have = true;
            }
        }
        if !have {
            return None;
        }

        if modifiers & TIMESTRING != 0 {
            if t == 0 {
                if let Some(f) = &found {
                    t = crate::options::strtonum(f, 0, i64::MAX).unwrap_or(0);
                }
            }
            if t == 0 {
                return None;
            }
            if modifiers & PRETTY != 0 {
                return Some(time::pretty_time(t, false, time::now()));
            }
            let tm = time::localtime(t);
            return Some(match time_format {
                Some(f) => time::strftime(f, &tm),
                None => time::ctime(&tm),
            });
        }

        let mut found = if t != 0 { t.to_string() } else { found? };
        if modifiers & BASENAME != 0 {
            found = basename(&found);
        }
        if modifiers & DIRNAME != 0 {
            found = dirname(&found);
        }
        if modifiers & QUOTE_SHELL != 0 {
            found = quote_shell(&found);
        }
        if modifiers & QUOTE_STYLE != 0 {
            found = quote_style(&found);
        }
        Some(found)
    }

    /// Expand keys in a template (format_expand1).
    fn expand1(&self, es: &mut State, fmt: &str) -> String {
        if es.loop_ == 0 {
            if let Some(hook) = EXPANDING.get() {
                hook(fmt);
            }
        }
        if fmt.is_empty() {
            return String::new();
        }
        if es.loop_ == LOOP_LIMIT {
            self.log(es, || format!("reached loop limit ({LOOP_LIMIT})"));
            return String::new();
        }
        es.loop_ += 1;
        self.log(es, || format!("expanding format: {fmt}"));

        let timed;
        let fmt = if es.flags & EXPAND_TIME != 0 && fmt.contains('%') {
            let tm = es
                .time
                .get_or_insert_with(|| time::localtime(time::now()))
                .clone();
            timed = time::strftime(fmt, &tm);
            // strftime's buffer was 8192: an empty or longer result is "too long".
            if timed.is_empty() || timed.len() >= 8192 {
                self.log(es, || "format is too long".to_string());
                es.loop_ -= 1;
                return String::new();
            }
            if timed != fmt {
                self.log(es, || format!("after time expanded: {timed}"));
            }
            timed.as_str()
        } else {
            fmt
        };

        let b = fmt.as_bytes();
        let mut buf: Vec<u8> = Vec::with_capacity(64);
        let mut i = 0;
        let mut style_end: Option<usize> = None;
        while i < b.len() {
            if b[i] != b'#' {
                buf.push(b[i]);
                i += 1;
                continue;
            }
            i += 1;
            let Some(&ch) = b.get(i) else {
                buf.push(b'#');
                break;
            };
            i += 1;
            match ch {
                b'(' => {
                    let mut brackets = 1;
                    let mut ptr = i;
                    while ptr < b.len() {
                        if b[ptr] == b'(' {
                            brackets += 1;
                        }
                        if b[ptr] == b')' {
                            brackets -= 1;
                            if brackets == 0 {
                                break;
                            }
                        }
                        ptr += 1;
                    }
                    if ptr >= b.len() || brackets != 0 {
                        break;
                    }
                    let name = &fmt[i..ptr];
                    self.log(es, || format!("found #(): {name}"));
                    // No command runs from a format (see the module's notes).
                    self.log(es, || "#() is disabled".to_string());
                    i = ptr + 1;
                    continue;
                }
                b'{' => {
                    let Some(end) = skip(&fmt[i - 2..], "}") else {
                        break;
                    };
                    let end = i - 2 + end;
                    let key = &fmt[i..end];
                    self.log(es, || format!("found #{{}}: {key}"));
                    match self.replace(es, key) {
                        Some(v) => buf.extend_from_slice(v.as_bytes()),
                        None => break,
                    }
                    i = end + 1;
                    continue;
                }
                b'[' | b'#' => {
                    // ##[ (two or more #s) is a style, left for drawing to handle.
                    let mut ptr = if ch == b'[' { i - 1 } else { i };
                    let mut n = if ch == b'[' { 1 } else { 2 };
                    while ptr < b.len() && b[ptr] == b'#' {
                        ptr += 1;
                        n += 1;
                    }
                    if ptr < b.len() && b[ptr] == b'[' {
                        style_end = skip(&fmt[i - 2..], "]").map(|e| i - 2 + e);
                        self.log(es, || format!("found #*{n}["));
                        buf.extend_from_slice(&b[i - 2..i - 2 + n + 1]);
                        i = ptr + 1;
                        continue;
                    }
                    self.log(es, || format!("found #{}", ch as char));
                    buf.push(ch);
                    continue;
                }
                b'}' | b',' => {
                    self.log(es, || format!("found #{}", ch as char));
                    buf.push(ch);
                    continue;
                }
                _ => {
                    let s = if style_end.map_or(true, |e| i > e) {
                        alias(ch)
                    } else {
                        None
                    };
                    let Some(s) = s else {
                        buf.push(b'#');
                        buf.push(ch);
                        continue;
                    };
                    self.log(es, || format!("found #{}: {}", ch as char, s));
                    match self.replace(es, s) {
                        Some(v) => buf.extend_from_slice(v.as_bytes()),
                        None => break,
                    }
                    continue;
                }
            }
        }
        let out = String::from_utf8_lossy(&buf).into_owned();
        self.log(es, || format!("result is: {out}"));
        es.loop_ -= 1;
        out
    }

    /// Build the modifier list at the start of a key (format_build_modifiers): the list and
    /// the rest after its ':', or None (and no list) if the key has none or they don't parse.
    fn build_modifiers(&self, es: &mut State, s: &str) -> Option<(Vec<Modifier>, usize)> {
        let b = s.as_bytes();
        let at = |i: usize| b.get(i).copied().unwrap_or(0);
        let is_end = |c: u8| c == b';' || c == b':';
        let mut list = Vec::new();
        let mut cp = 0;
        while cp < b.len() && b[cp] != b':' {
            if b[cp] == b';' {
                cp += 1;
            }
            let c0 = at(cp);
            // Single character modifiers with no arguments.
            if c0 != 0 && b"labcdnwETSWPL!<>".contains(&c0) && is_end(at(cp + 1)) {
                list.push(Modifier::new(&s[cp..cp + 1], Vec::new()));
                cp += 1;
                continue;
            }
            // Double character with no arguments.
            if cp + 2 <= b.len()
                && matches!(
                    &b[cp..cp + 2],
                    b"||" | b"&&" | b"!!" | b"!=" | b"==" | b"<=" | b">="
                )
                && is_end(at(cp + 2))
            {
                list.push(Modifier::new(&s[cp..cp + 2], Vec::new()));
                cp += 2;
                continue;
            }
            // Single character with arguments.
            if c0 == 0 || !b"mCLNPSst=pReqW".contains(&c0) {
                break;
            }
            let c = &s[cp..cp + 1];
            if is_end(at(cp + 1)) {
                list.push(Modifier::new(c, Vec::new()));
                cp += 1;
                continue;
            }
            let c1 = at(cp + 1);
            // A single argument with no wrapper character.
            if !c1.is_ascii_punctuation() || c1 == b'-' {
                let Some(end) = skip(&s[cp + 1..], ":;") else {
                    break;
                };
                let end = cp + 1 + end;
                let arg = self.expand1(es, &s[cp + 1..end]);
                list.push(Modifier::new(c, vec![arg]));
                cp = end;
                continue;
            }
            // Several arguments with a wrapper character.
            let wrapper = c1;
            let last = [wrapper, b';', b':'];
            let last = std::str::from_utf8(&last).unwrap_or(";:");
            cp += 1;
            let mut argv = Vec::new();
            loop {
                if at(cp) == wrapper && is_end(at(cp + 1)) {
                    cp += 1;
                    break;
                }
                let Some(end) = skip(&s[cp + 1..], last) else {
                    break;
                };
                let end = cp + 1 + end;
                cp += 1;
                argv.push(self.expand1(es, &s[cp..end]));
                cp = end;
                if is_end(at(cp)) {
                    break;
                }
            }
            list.push(Modifier::new(c, argv));
        }
        if at(cp) != b':' {
            return None;
        }
        Some((list, cp + 1))
    }

    /// Replace a key with its value (format_replace), or None if it can't be, which ends the
    /// expansion of the rest of the format.
    fn replace(&self, es: &mut State, key: &str) -> Option<String> {
        let core = self.core;
        let mut sc = SortCriteria {
            order: SortOrder::Order,
            reversed: false,
        };
        let (list, rest) = self.build_modifiers(es, key).unwrap_or((Vec::new(), 0));
        let copy = &key[rest..];

        let mut modifiers = 0u32;
        let mut limit: i32 = 0;
        let mut width: i32 = 0;
        let mut marker: Option<&str> = None;
        let mut time_format: Option<String> = None;
        let mut cmp: Option<&Modifier> = None;
        let mut search: Option<&Modifier> = None;
        let mut subs: Vec<&Modifier> = Vec::new();
        let mut mexp: Option<&Modifier> = None;
        let mut bool_op_n: Option<&Modifier> = None;
        let has = |fm: &Modifier, i: usize, c: char| fm.argv.get(i).is_some_and(|a| a.contains(c));
        for (n, fm) in list.iter().enumerate() {
            if self.logging() {
                self.log(es, || format!("modifier {} is {}", n, fm.modifier));
                for (j, a) in fm.argv.iter().enumerate() {
                    self.log(es, || format!("modifier {n} argument {j}: {a}"));
                }
            }
            let argc = fm.argv.len();
            if fm.modifier.len() == 1 {
                match fm.modifier.as_bytes()[0] {
                    b'm' | b'<' | b'>' => cmp = Some(fm),
                    b'!' => modifiers |= NOT,
                    b'C' => search = Some(fm),
                    b's' if argc >= 2 => subs.push(fm),
                    b'=' if argc >= 1 => {
                        limit =
                            crate::options::strtonum(&fm.argv[0], i32::MIN as i64, i32::MAX as i64)
                                .unwrap_or(0) as i32;
                        if argc >= 2 {
                            marker = Some(&fm.argv[1]);
                        }
                    }
                    b'p' if argc >= 1 => {
                        width =
                            crate::options::strtonum(&fm.argv[0], i32::MIN as i64, i32::MAX as i64)
                                .unwrap_or(0) as i32;
                    }
                    b'w' => modifiers |= WIDTH,
                    b'e' if (1..=3).contains(&argc) => mexp = Some(fm),
                    b'l' => modifiers |= LITERAL,
                    b'a' => modifiers |= CHARACTER,
                    b'b' => modifiers |= BASENAME,
                    b'c' => modifiers |= COLOUR,
                    b'd' => modifiers |= DIRNAME,
                    b'n' => modifiers |= LENGTH,
                    b't' => {
                        modifiers |= TIMESTRING;
                        if argc >= 1 {
                            if has(fm, 0, 'p') {
                                modifiers |= PRETTY;
                            } else if argc >= 2 && has(fm, 0, 'f') {
                                time_format = Some(strip(&fm.argv[1]));
                            }
                        }
                    }
                    b'q' => {
                        if argc < 1 {
                            modifiers |= QUOTE_SHELL;
                        } else if has(fm, 0, 'e') || has(fm, 0, 'h') {
                            modifiers |= QUOTE_STYLE;
                        }
                    }
                    b'E' => modifiers |= EXPAND,
                    b'T' => modifiers |= EXPANDTIME,
                    b'N' => {
                        if argc < 1 || has(fm, 0, 'w') {
                            modifiers |= WINDOW_NAME;
                        } else if has(fm, 0, 's') {
                            modifiers |= SESSION_NAME;
                        }
                    }
                    b'S' => {
                        modifiers |= SESSIONS;
                        sc = sort_from(fm, SortOrder::Index, |c| match c {
                            'i' => Some(SortOrder::Index),
                            'n' => Some(SortOrder::Name),
                            't' => Some(SortOrder::Activity),
                            _ => None,
                        });
                    }
                    b'W' => {
                        modifiers |= WINDOWS;
                        sc = sort_from(fm, SortOrder::Order, |c| match c {
                            'i' => Some(SortOrder::Order),
                            'n' => Some(SortOrder::Name),
                            't' => Some(SortOrder::Activity),
                            _ => None,
                        });
                    }
                    b'P' => {
                        modifiers |= PANES;
                        sc = SortCriteria {
                            order: SortOrder::Creation,
                            reversed: argc >= 1 && has(fm, 0, 'r'),
                        };
                    }
                    b'L' => {
                        modifiers |= CLIENTS;
                        sc = sort_from(fm, SortOrder::Order, |c| match c {
                            'i' => Some(SortOrder::Order),
                            'n' => Some(SortOrder::Name),
                            't' => Some(SortOrder::Activity),
                            _ => None,
                        });
                    }
                    b'R' => modifiers |= REPEAT,
                    _ => {}
                }
            } else if fm.modifier.len() == 2 {
                match fm.modifier.as_str() {
                    "||" | "&&" => bool_op_n = Some(fm),
                    "!!" => modifiers |= NOT_NOT,
                    "==" | "!=" | ">=" | "<=" => cmp = Some(fm),
                    _ => {}
                }
            }
        }

        let mut value: String;
        'done: {
            // A literal string.
            if modifiers & LITERAL != 0 {
                self.log(es, || format!("literal string is '{copy}'"));
                value = unescape(copy);
                break 'done;
            }
            // A character.
            if modifiers & CHARACTER != 0 {
                let new = self.expand1(es, copy);
                value = match crate::options::strtonum(&new, 32, 126) {
                    Ok(c) => ((c as u8) as char).to_string(),
                    Err(_) => String::new(),
                };
                break 'done;
            }
            // A colour.
            if modifiers & COLOUR != 0 {
                let new = self.expand1(es, copy);
                let c = crate::options::seams::colour_from_string(&new);
                value = if c == -1 {
                    String::new()
                } else {
                    match crate::options::seams::colour_force_rgb(c) {
                        -1 => String::new(),
                        c => format!("{:06x}", c & 0xff_ffff),
                    }
                };
                break 'done;
            }
            // A loop, operator, comparison or condition.
            if modifiers & SESSIONS != 0 {
                value = self.loop_sessions(es, copy, sc);
            } else if modifiers & WINDOWS != 0 {
                match self.loop_windows(es, copy, sc) {
                    Some(v) => value = v,
                    None => return self.fail(es, key),
                }
            } else if modifiers & PANES != 0 {
                match self.loop_panes(es, copy, sc) {
                    Some(v) => value = v,
                    None => return self.fail(es, key),
                }
            } else if modifiers & CLIENTS != 0 {
                value = self.loop_clients(es, copy, sc);
            } else if modifiers & WINDOW_NAME != 0 {
                match self.window_name(es, copy) {
                    Some(v) => value = v,
                    None => return self.fail(es, key),
                }
            } else if modifiers & SESSION_NAME != 0 {
                let name = self.expand1(es, copy);
                value = if core.sessions.values().any(|s| s.name == name) {
                    "1"
                } else {
                    "0"
                }
                .to_string();
            } else if let Some(fm) = search {
                let new = self.expand1(es, copy);
                value = match self.wp {
                    None => {
                        self.log(es, || format!("search '{new}' but no pane"));
                        "0".to_string()
                    }
                    Some(wp) => {
                        self.log(es, || format!("search '{}' pane {}", new, wp));
                        let regex = has(fm, 0, 'r');
                        let ignore = has(fm, 0, 'i');
                        seams::pane_search(core, wp, &new, regex, ignore).to_string()
                    }
                };
            } else if modifiers & REPEAT != 0 {
                let Some((left, right)) = self.choose(es, copy, true) else {
                    self.log(es, || format!("repeat syntax error: {copy}"));
                    return self.fail(es, key);
                };
                value = match crate::options::strtonum(&right, 1, 10000) {
                    Ok(n) => left.repeat(n as usize),
                    Err(_) => String::new(),
                };
            } else if modifiers & NOT != 0 {
                value = self.bool_op_1(es, copy, true);
            } else if modifiers & NOT_NOT != 0 {
                value = self.bool_op_1(es, copy, false);
            } else if let Some(fm) = bool_op_n {
                value = self.bool_op_n(es, copy, fm.modifier == "&&");
            } else if let Some(fm) = cmp {
                let Some((left, right)) = self.choose(es, copy, true) else {
                    self.log(es, || {
                        format!("compare {} syntax error: {}", fm.modifier, copy)
                    });
                    return self.fail(es, key);
                };
                self.log(es, || format!("compare {} left is: {}", fm.modifier, left));
                self.log(es, || {
                    format!("compare {} right is: {}", fm.modifier, right)
                });
                let ord = left.as_bytes().cmp(right.as_bytes());
                let result = match fm.modifier.as_str() {
                    "==" => ord.is_eq(),
                    "!=" => ord.is_ne(),
                    "<" => ord.is_lt(),
                    ">" => ord.is_gt(),
                    "<=" => ord.is_le(),
                    ">=" => ord.is_ge(),
                    _ => format_match(fm, &left, &right),
                };
                value = if result { "1" } else { "0" }.to_string();
            } else if let Some(conditions) = copy.strip_prefix('?') {
                value = self.conditional(es, conditions, modifiers, time_format.as_deref());
            } else if let Some(fm) = mexp {
                value = self.expression(fm, es, copy).unwrap_or_default();
            } else if copy.contains("#{") {
                self.log(es, || format!("expanding inner format '{copy}'"));
                value = self.expand1(es, copy);
            } else {
                match self.find(copy, modifiers, time_format.as_deref()) {
                    None => {
                        self.log(es, || format!("format '{copy}' not found"));
                        value = String::new();
                    }
                    Some(v) => {
                        self.log(es, || format!("format '{copy}' found: {v}"));
                        value = v;
                    }
                }
            }
        }

        // Expand again if required.
        if modifiers & EXPAND != 0 {
            value = self.expand1(es, &value);
        } else if modifiers & EXPANDTIME != 0 {
            let mut next = es.clone();
            next.flags |= EXPAND_TIME;
            value = self.expand1(&mut next, &value);
        }

        // Substitutions.
        for fm in subs {
            let left = self.expand1(es, &fm.argv[0]);
            let right = self.expand1(es, &fm.argv[1]);
            let icase = has(fm, 2, 'i');
            let new = crate::objects::regsub::regsub(&left, &right, &value, icase)
                .unwrap_or_else(|| value.clone());
            self.log(es, || format!("substitute '{left}' to '{right}': {new}"));
            value = new;
        }

        // Truncate.
        if limit > 0 {
            let new = draw::trim_left(&value, limit as u32);
            value = match marker {
                Some(m) if new != value => format!("{new}{m}"),
                _ => new,
            };
            self.log(es, || format!("applied length limit {limit}: {value}"));
        } else if limit < 0 {
            let new = draw::trim_right(&value, limit.unsigned_abs());
            value = match marker {
                Some(m) if new != value => format!("{m}{new}"),
                _ => new,
            };
            self.log(es, || format!("applied length limit {limit}: {value}"));
        }

        // Pad.
        if width > 0 {
            value = draw::pad(&value, width as u32, false);
            self.log(es, || format!("applied padding width {width}: {value}"));
        } else if width < 0 {
            value = draw::pad(&value, width.unsigned_abs(), true);
            self.log(es, || format!("applied padding width {width}: {value}"));
        }

        // The length or width instead.
        if modifiers & LENGTH != 0 {
            value = value.len().to_string();
            self.log(es, || format!("replacing with length: {value}"));
        }
        if modifiers & WIDTH != 0 {
            value = draw::width(&value).to_string();
            self.log(es, || format!("replacing with width: {value}"));
        }

        self.log(es, || format!("replaced '{key}' with '{value}'"));
        Some(value)
    }

    fn fail(&self, es: &State, key: &str) -> Option<String> {
        self.log(es, || format!("failed {key}"));
        None
    }

    /// A conditional (format_replace's '?'): for each pair of condition and value, the value
    /// of the first condition that holds; else the last unpaired one, or "".
    fn conditional(
        &self,
        es: &mut State,
        s: &str,
        modifiers: u32,
        time_format: Option<&str>,
    ) -> String {
        let mut cp = s;
        loop {
            let Some(end) = skip(cp, ",") else {
                self.log(es, || {
                    format!("no condition matched in '{s}'; using last arg")
                });
                return self.expand1(es, cp);
            };
            let condition = &cp[..end];
            self.log(es, || format!("condition is: {condition}"));
            let found = match self.find(condition, modifiers, time_format) {
                Some(f) => {
                    self.log(es, || format!("condition '{condition}' found: {f}"));
                    f
                }
                None => {
                    // Not a variable: expand it, and if that changes nothing, it is false.
                    let f = self.expand1(es, condition);
                    if f == condition {
                        self.log(es, || {
                            format!("condition '{condition}' not found; assuming false")
                        });
                        String::new()
                    } else {
                        f
                    }
                }
            };
            cp = &cp[end + 1..];
            let next = skip(cp, ",");
            if is_true(&found) {
                self.log(es, || format!("condition '{condition}' is true"));
                return match next {
                    None => self.expand1(es, cp),
                    Some(e) => self.expand1(es, &cp[..e]),
                };
            }
            self.log(es, || format!("condition '{condition}' is false"));
            match next {
                None => {
                    self.log(es, || {
                        format!("no condition matched in '{s}'; using empty string")
                    });
                    return String::new();
                }
                Some(e) => cp = &cp[e + 1..],
            }
        }
    }

    /// Left and right alternatives separated by a comma (format_choose), expanded or not.
    fn choose(&self, es: &mut State, s: &str, expand: bool) -> Option<(String, String)> {
        let cp = skip(s, ",")?;
        let (left, right) = (&s[..cp], &s[cp + 1..]);
        if expand {
            Some((self.expand1(es, left), self.expand1(es, right)))
        } else {
            Some((left.to_string(), right.to_string()))
        }
    }

    /// "!" and "!!" (format_bool_op_1).
    fn bool_op_1(&self, es: &mut State, fmt: &str, not: bool) -> String {
        let expanded = self.expand1(es, fmt);
        let result = is_true(&expanded) != not;
        if result { "1" } else { "0" }.to_string()
    }

    /// "&&" and "||" over any number of operands, stopping at the first that decides
    /// (format_bool_op_n).
    fn bool_op_n(&self, es: &mut State, fmt: &str, and: bool) -> String {
        let mut result = and;
        let mut cp = fmt;
        while if and { result } else { !result } {
            let end = skip(cp, ",");
            let raw = match end {
                None => cp,
                Some(e) => &cp[..e],
            };
            let expanded = self.expand1(es, raw);
            self.log(es, || {
                format!(
                    "operator {} has operand: {}",
                    if and { "&&" } else { "||" },
                    expanded
                )
            });
            if and {
                result = result && is_true(&expanded);
            } else {
                result = result || is_true(&expanded);
            }
            match end {
                None => break,
                Some(e) => cp = &cp[e + 1..],
            }
        }
        if result { "1" } else { "0" }.to_string()
    }

    /// Arithmetic and numeric comparison (format_replace_expression): e|op|flags|precision.
    fn expression(&self, mexp: &Modifier, es: &mut State, copy: &str) -> Option<String> {
        #[derive(PartialEq)]
        enum Op {
            Add,
            Sub,
            Mul,
            Div,
            Mod,
            Eq,
            Ne,
            Gt,
            Ge,
            Lt,
            Le,
        }
        let op = match mexp.argv[0].as_str() {
            "+" => Op::Add,
            "-" => Op::Sub,
            "*" => Op::Mul,
            "/" => Op::Div,
            "%" | "m" => Op::Mod,
            "==" => Op::Eq,
            "!=" => Op::Ne,
            ">" => Op::Gt,
            "<" => Op::Lt,
            ">=" => Op::Ge,
            "<=" => Op::Le,
            other => {
                self.log(es, || {
                    format!("expression has no valid operator: '{other}'")
                });
                return None;
            }
        };
        let argc = mexp.argv.len();
        let mut use_fp = false;
        let mut prec: i64 = 0;
        if argc >= 2 && mexp.argv[1].contains('f') {
            use_fp = true;
            prec = 2;
        }
        if argc >= 3 {
            match crate::options::strtonum(&mexp.argv[2], i32::MIN as i64, i32::MAX as i64) {
                Ok(p) => prec = p,
                Err(e) => {
                    self.log(es, || {
                        format!("expression precision {}: {}", e, mexp.argv[2])
                    });
                    return None;
                }
            }
        }
        // %.*f with a negative precision is as if none were given (6).
        let prec = if prec < 0 { 6 } else { prec as usize };
        let Some((left, right)) = self.choose(es, copy, true) else {
            self.log(es, || "expression syntax error".to_string());
            return None;
        };
        let Some(mut ml) = strtod(&left) else {
            self.log(es, || format!("expression left side is invalid: {left}"));
            return None;
        };
        let Some(mut mr) = strtod(&right) else {
            self.log(es, || format!("expression right side is invalid: {right}"));
            return None;
        };
        if !use_fp {
            ml = (ml as i64) as f64;
            mr = (mr as i64) as f64;
        }
        self.log(es, || format!("expression left side is: {ml:.prec$}"));
        self.log(es, || format!("expression right side is: {mr:.prec$}"));
        let b = |v: bool| if v { 1.0 } else { 0.0 };
        let result = match op {
            Op::Add => ml + mr,
            Op::Sub => ml - mr,
            Op::Mul => ml * mr,
            Op::Div => ml / mr,
            Op::Mod => ml % mr,
            Op::Eq => b((ml - mr).abs() < 1e-9),
            Op::Ne => b((ml - mr).abs() > 1e-9),
            Op::Gt => b(ml > mr),
            Op::Ge => b(ml >= mr),
            Op::Lt => b(ml < mr),
            Op::Le => b(ml <= mr),
        };
        let shown = if use_fp {
            result
        } else {
            (result as i64) as f64
        };
        let value = printf_f(shown, prec);
        self.log(es, || format!("expression result is {value}"));
        Some(value)
    }

    /// Does a tab of this name exist in the tree's session (format_window_name)?
    fn window_name(&self, es: &mut State, fmt: &str) -> Option<String> {
        let Some(s) = self.s.and_then(|s| self.core.sessions.get(&s)) else {
            self.log(es, || "window name but no session".to_string());
            return None;
        };
        let name = self.expand1(es, fmt);
        let found = s
            .tabs
            .values()
            .any(|wl| self.core.tabs.get(&wl.tab).is_some_and(|t| t.name == name));
        Some(if found { "1" } else { "0" }.to_string())
    }

    /// A child tree for a loop's object, expanded with the loop's state.
    fn expand_child(
        &self,
        es: &mut State,
        c: Option<ClientId>,
        tag: u32,
        last: bool,
        defaults: (
            Option<ClientId>,
            Option<SessionId>,
            Option<(SessionId, u32)>,
            Option<PaneId>,
        ),
        fmt: &str,
    ) -> String {
        let flags = self.flags | if last { FORMAT_LAST } else { 0 };
        let mut nft = Tree {
            core: self.core,
            kind: TreeType::Unknown,
            c: None,
            s: None,
            wl: None,
            w: None,
            wp: None,
            pb: None,
            client: c,
            flags,
            tag,
            m: self.m,
            // The command item's own variables go with it (format_create's item).
            entries: self.entries.clone(),
        };
        nft.defaults(defaults.0, defaults.1, defaults.2, defaults.3);
        let mut next = es.clone();
        let out = nft.expand1(&mut next, fmt);
        es.time = next.time;
        out
    }

    /// Loop over sessions (format_loop_sessions): hidden ones left out, and a client on one
    /// has the session it is grouped with as its own.
    fn loop_sessions(&self, es: &mut State, fmt: &str, sc: SortCriteria) -> String {
        let (all, active) = match self.choose(es, fmt, false) {
            Some((a, b)) => (a, Some(b)),
            None => (fmt.to_string(), None),
        };
        let shown = self
            .c
            .and_then(|c| self.core.clients.get(&c))
            .and_then(|c| seams::session_shown(self.core, c.session));
        let list = seams::sorted_sessions(self.core, sc);
        let visible: Vec<SessionId> = list
            .into_iter()
            .filter(|s| self.core.sessions.get(s).is_some_and(|s| !s.hidden()))
            .collect();
        let mut value = String::new();
        for (i, s) in visible.iter().enumerate() {
            self.log(es, || format!("session loop: {s}"));
            let use_ = match &active {
                Some(a) if Some(*s) == shown => a,
                _ => &all,
            };
            let last = i + 1 == visible.len();
            let out = self.expand_child(
                es,
                self.client,
                FORMAT_NONE,
                last,
                (self.c, Some(*s), None, None),
                use_,
            );
            value.push_str(&out);
        }
        value
    }

    /// Loop over the tree's session's tabs (format_loop_windows).
    fn loop_windows(&self, es: &mut State, fmt: &str, sc: SortCriteria) -> Option<String> {
        let Some(sid) = self.s.filter(|s| self.core.sessions.contains_key(s)) else {
            self.log(es, || "window loop but no session".to_string());
            return None;
        };
        let (all, active) = match self.choose(es, fmt, false) {
            Some((a, b)) => (a, Some(b)),
            None => (fmt.to_string(), None),
        };
        let current = self.core.sessions.get(&sid).and_then(|s| s.current);
        let list = seams::sorted_winlinks(self.core, sid, sc);
        let mut value = String::new();
        for (i, idx) in list.iter().enumerate() {
            let Some(tab) = self
                .core
                .sessions
                .get(&sid)
                .and_then(|s| s.winlink(*idx))
                .map(|l| l.tab)
            else {
                continue;
            };
            self.log(es, || format!("window loop: {idx} {tab}"));
            let use_ = match &active {
                Some(a) if Some(*idx) == current => a,
                _ => &all,
            };
            let last = i + 1 == list.len();
            let out = self.expand_child(
                es,
                self.client,
                FORMAT_WINDOW | tab.0,
                last,
                (self.c, Some(sid), Some((sid, *idx)), None),
                use_,
            );
            value.push_str(&out);
        }
        Some(value)
    }

    /// Loop over the tree's tab's panes (format_loop_panes).
    fn loop_panes(&self, es: &mut State, fmt: &str, sc: SortCriteria) -> Option<String> {
        let Some(w) = self.w.and_then(|w| self.core.tabs.get(&w)) else {
            self.log(es, || "pane loop but no window".to_string());
            return None;
        };
        let (all, active) = match self.choose(es, fmt, false) {
            Some((a, b)) => (a, Some(b)),
            None => (fmt.to_string(), None),
        };
        let list = seams::sorted_panes(self.core, w.id, sc);
        let mut value = String::new();
        for (i, wp) in list.iter().enumerate() {
            self.log(es, || format!("pane loop: {wp}"));
            let use_ = match &active {
                Some(a) if Some(*wp) == w.active => a,
                _ => &all,
            };
            let last = i + 1 == list.len();
            let out = self.expand_child(
                es,
                self.client,
                FORMAT_PANE | wp.0,
                last,
                (self.c, self.s, self.wl, Some(*wp)),
                use_,
            );
            value.push_str(&out);
        }
        Some(value)
    }

    /// Loop over clients (format_loop_clients).
    fn loop_clients(&self, es: &mut State, fmt: &str, sc: SortCriteria) -> String {
        let list = seams::sorted_clients(self.core, sc);
        let mut value = String::new();
        for (i, c) in list.iter().enumerate() {
            let name = self
                .core
                .clients
                .get(c)
                .map(|c| c.name.clone())
                .unwrap_or_default();
            self.log(es, || format!("client loop: {name}"));
            let last = i + 1 == list.len();
            let out = self.expand_child(
                es,
                Some(*c),
                0,
                last,
                (Some(*c), self.s, self.wl, self.wp),
                fmt,
            );
            value.push_str(&out);
        }
        value
    }
}

/// A modifier and its expanded arguments (struct format_modifier).
struct Modifier {
    modifier: String,
    argv: Vec<String>,
}

impl Modifier {
    fn new(m: &str, argv: Vec<String>) -> Self {
        Modifier {
            modifier: m.to_string(),
            argv,
        }
    }
}

/// A loop's sort from its argument's letters: i, n, t pick the order (the first found in that
/// order of preference), r reverses; none is the default.
fn sort_from(
    fm: &Modifier,
    default: SortOrder,
    pick: impl Fn(char) -> Option<SortOrder>,
) -> SortCriteria {
    let Some(arg) = fm.argv.first() else {
        return SortCriteria {
            order: default,
            reversed: false,
        };
    };
    let order = ['i', 'n', 't']
        .into_iter()
        .find(|c| arg.contains(*c))
        .and_then(&pick)
        .unwrap_or(default);
    SortCriteria {
        order,
        reversed: arg.contains('r'),
    }
}

/// Match against an fnmatch(3) pattern or, with r, a regular expression (format_match); i
/// ignores case.
fn format_match(fm: &Modifier, pattern: &str, text: &str) -> bool {
    let s = fm.argv.first().map_or("", String::as_str);
    if !s.contains('r') {
        return crate::objects::fnmatch(pattern, text, s.contains('i'));
    }
    regex::RegexBuilder::new(pattern)
        .case_insensitive(s.contains('i'))
        .build()
        .is_ok_and(|r| r.is_match(text))
}

/// Is this true (format_true): anything but "" and "0".
pub fn is_true(s: &str) -> bool {
    !s.is_empty() && s != "0"
}

/// Skip to the first of `end`'s characters outside any #{...} and past escapes
/// (format_skip): its byte offset, or None.
pub fn skip(s: &str, end: &str) -> Option<usize> {
    let b = s.as_bytes();
    let e = end.as_bytes();
    let mut brackets: i32 = 0;
    let mut i = 0;
    while i < b.len() {
        if b[i] == b'#' && b.get(i + 1) == Some(&b'{') {
            brackets += 1;
        }
        if b[i] == b'#' && i + 1 < b.len() && b",#{}:".contains(&b[i + 1]) {
            i += 2;
            continue;
        }
        if b[i] == b'}' {
            brackets -= 1;
        }
        if e.contains(&b[i]) && brackets == 0 {
            return Some(i);
        }
        i += 1;
    }
    None
}

/// Unescape escaped characters outside #{...} (format_unescape).
fn unescape(s: &str) -> String {
    let b = s.as_bytes();
    let mut out = Vec::with_capacity(b.len());
    let mut brackets: i32 = 0;
    let mut i = 0;
    while i < b.len() {
        if b[i] == b'#' && b.get(i + 1) == Some(&b'{') {
            brackets += 1;
        }
        if brackets == 0 && b[i] == b'#' && i + 1 < b.len() && b",#{}:".contains(&b[i + 1]) {
            out.push(b[i + 1]);
            i += 2;
            continue;
        }
        if b[i] == b'}' {
            brackets -= 1;
        }
        out.push(b[i]);
        i += 1;
    }
    String::from_utf8_lossy(&out).into_owned()
}

/// Remove escaped characters, keeping those inside #{...} (format_strip).
fn strip(s: &str) -> String {
    let b = s.as_bytes();
    let mut out = Vec::with_capacity(b.len());
    let mut brackets: i32 = 0;
    for i in 0..b.len() {
        if b[i] == b'#' && b.get(i + 1) == Some(&b'{') {
            brackets += 1;
        }
        if b[i] == b'#' && i + 1 < b.len() && b",#{}:".contains(&b[i + 1]) {
            if brackets != 0 {
                out.push(b[i]);
            }
            continue;
        }
        if b[i] == b'}' {
            brackets -= 1;
        }
        out.push(b[i]);
    }
    String::from_utf8_lossy(&out).into_owned()
}

/// Quote shell special characters (format_quote_shell).
fn quote_shell(s: &str) -> String {
    let mut out = String::with_capacity(s.len() * 2);
    for c in s.chars() {
        if "|&;<>()$`\\\"'*?[# =%".contains(c) {
            out.push('\\');
        }
        out.push(c);
    }
    out
}

/// Double every # (format_quote_style).
fn quote_style(s: &str) -> String {
    s.replace('#', "##")
}

/// basename(3), as the platform's C library gave it.
fn basename(path: &str) -> String {
    #[cfg(windows)]
    {
        let sep = |c: char| c == '/' || c == '\\';
        if path.is_empty() {
            return ".".to_string();
        }
        let t = path.trim_end_matches(sep);
        if t.is_empty() {
            // win32_basename of "/" stops at the first character and steps past it.
            return String::new();
        }
        return t.rsplit(sep).next().unwrap_or(t).to_string();
    }
    #[cfg(not(windows))]
    {
        if path.is_empty() {
            return ".".to_string();
        }
        let t = path.trim_end_matches('/');
        if t.is_empty() {
            return "/".to_string();
        }
        t.rsplit('/').next().unwrap_or(t).to_string()
    }
}

/// dirname(3), as the platform's C library gave it.
fn dirname(path: &str) -> String {
    #[cfg(windows)]
    {
        let sep = |c: char| c == '/' || c == '\\';
        if path.is_empty() {
            return ".".to_string();
        }
        let b = path.as_bytes();
        let mut p = b.len() - 1;
        while p > 0 && sep(b[p] as char) {
            p -= 1;
        }
        while p > 0 && !sep(b[p] as char) {
            p -= 1;
        }
        if p == 0 {
            return if sep(b[0] as char) {
                path[..1].to_string()
            } else {
                ".".to_string()
            };
        }
        return path[..p].to_string();
    }
    #[cfg(not(windows))]
    {
        if path.is_empty() {
            return ".".to_string();
        }
        let t = path.trim_end_matches('/');
        if t.is_empty() {
            return "/".to_string();
        }
        match t.rfind('/') {
            None => ".".to_string(),
            Some(i) => {
                let d = t[..i].trim_end_matches('/');
                if d.is_empty() {
                    "/".to_string()
                } else {
                    d.to_string()
                }
            }
        }
    }
}

/// strtod over a whole string: None if anything is left after the number.
fn strtod(s: &str) -> Option<f64> {
    let t = s.trim_start_matches([' ', '\t', '\n', '\r', '\x0b', '\x0c']);
    if t.is_empty() {
        // strtod of "" reads nothing, which leaves the end at the start: "".
        return if s.is_empty() { Some(0.0) } else { None };
    }
    let lower = t.to_ascii_lowercase();
    if let Some(hex) = lower
        .strip_prefix("0x")
        .or_else(|| lower.strip_prefix("+0x"))
    {
        return i64::from_str_radix(hex, 16).ok().map(|v| v as f64);
    }
    if let Some(hex) = lower.strip_prefix("-0x") {
        return i64::from_str_radix(hex, 16).ok().map(|v| -(v as f64));
    }
    match lower.as_str() {
        "inf" | "+inf" | "infinity" | "+infinity" => return Some(f64::INFINITY),
        "-inf" | "-infinity" => return Some(f64::NEG_INFINITY),
        "nan" | "+nan" | "-nan" => return Some(f64::NAN),
        _ => {}
    }
    t.parse::<f64>().ok()
}

/// printf's %.*f.
fn printf_f(v: f64, prec: usize) -> String {
    if v.is_nan() {
        return if v.is_sign_negative() { "-nan" } else { "nan" }.to_string();
    }
    if v.is_infinite() {
        return if v < 0.0 { "-inf" } else { "inf" }.to_string();
    }
    format!("{v:.prec$}")
}

/// Expand a single format for a target (format_single): a tree with its defaults, the
/// command item's client its own.
pub fn single(
    core: &crate::Core,
    item: Option<&crate::command::queue::Item>,
    fmt: &str,
    c: Option<ClientId>,
    s: Option<SessionId>,
    wl: Option<(SessionId, u32)>,
    wp: Option<PaneId>,
) -> String {
    Tree::with_defaults(core, item, c, s, wl, wp).expand(fmt)
}

thread_local! {
    /// The paste buffer a list's row is about (format_defaults_paste_buffer): `buffer list`
    /// expands each row with it, where every other tree has the newest.
    static ROW_BUFFER: std::cell::RefCell<Option<String>> = const { std::cell::RefCell::new(None) };
}

/// Runs `f` with every format tree made meanwhile about the paste buffer `name`.
pub fn with_buffer<R>(name: &str, f: impl FnOnce() -> R) -> R {
    let before = ROW_BUFFER.with(|b| b.replace(Some(name.to_string())));
    let r = f();
    ROW_BUFFER.with(|b| *b.borrow_mut() = before);
    r
}

/// Expand a format for a context: the skeleton's entry point, as [`single`] with no item.
pub fn expand(core: &crate::Core, ctx: &Context, template: &str) -> String {
    expand_with(core, ctx, &[], template)
}

/// Expand a format for a context, strftime's sequences too (format_create, format_defaults,
/// format_expand_time): what pipe-pane expands its command with.
pub fn expand_time(core: &crate::Core, ctx: &Context, template: &str) -> String {
    let wl = winlink_of(core, ctx);
    Tree::with_defaults(core, None, ctx.client, ctx.session, wl, ctx.pane).expand_time(template)
}

/// Expand a format for a context with variables of the caller's own added to its tree
/// (format_add before format_expand): a list command's per-row fields, `command list -F`'s
/// command_list_name and the rest.
pub fn expand_with(
    core: &crate::Core,
    ctx: &Context,
    extra: &[(&str, String)],
    template: &str,
) -> String {
    let wl = winlink_of(core, ctx);
    let mut ft = Tree::with_defaults(core, None, ctx.client, ctx.session, wl, ctx.pane);
    for (k, v) in extra {
        ft.add(k, v.clone());
    }
    ft.expand(template)
}

/// The winlink a context's session shows its tab at, if it does.
fn winlink_of(core: &crate::Core, ctx: &Context) -> Option<(SessionId, u32)> {
    ctx.session.and_then(|s| {
        let tab = ctx.tab?;
        let sess = core.sessions.get(&s)?;
        sess.tabs
            .iter()
            .find(|(_, l)| l.tab == tab)
            .map(|(idx, _)| (s, *idx))
    })
}

/// A format variable's old name as this build names it (format_old_variable; ORD-23): an
/// option or hook renamed since, by the table of old option names; or a variable whose words,
/// split at _, have window for tab (window_name, session_windows), or None if it is neither. A
/// user option is its own name.
fn old_variable(word: &str) -> Option<String> {
    if word.starts_with('@') {
        return None;
    }
    if let Some((_, to)) = crate::options::OLD_NAMES
        .iter()
        .find(|(from, _)| *from == word)
    {
        return Some(to.to_string());
    }
    if !word.contains('_') {
        return None;
    }
    let mut changed = false;
    let parts: Vec<&str> = word
        .split('_')
        .map(|part| match part {
            "window" => {
                changed = true;
                "tab"
            }
            "windows" => {
                changed = true;
                "tabs"
            }
            other => other,
        })
        .collect();
    changed.then(|| parts.join("_"))
}

/// Text an older build sent (the cutover's bridge, the v5 reader), with each variable inside
/// a #{...} named as this build names it (format_rename_old): tmux's release names a tab a
/// window (#{window_index}, #{E:window-status-format}). Text outside #{...} is left as it is.
pub fn rename_old(text: &str) -> String {
    let b = text.as_bytes();
    let mut out = String::with_capacity(text.len());
    let mut depth = 0u32;
    let mut i = 0;
    let is_word = |c: u8| c.is_ascii_alphanumeric() || c == b'_' || c == b'-' || c == b'@';
    while i < b.len() {
        if b[i] == b'#' && b.get(i + 1) == Some(&b'{') {
            depth += 1;
            out.push_str("#{");
            i += 2;
        } else if depth != 0 && b[i] == b'}' {
            depth -= 1;
            out.push('}');
            i += 1;
        } else if depth != 0 && is_word(b[i]) {
            let end = i + b[i..].iter().take_while(|c| is_word(**c)).count();
            let word = &text[i..end];
            out.push_str(&old_variable(word).unwrap_or_else(|| word.to_string()));
            i = end;
        } else {
            let n = text[i..].chars().next().map_or(1, char::len_utf8);
            out.push_str(&text[i..i + n]);
            i += n;
        }
    }
    out
}

/// Whether text names a format variable or option the old way (format_names_old; ORD-23).
pub fn names_old(text: &str) -> bool {
    rename_old(text) != text
}

/// The idx'th single-character alias's variable as a format (#W is #{tab_name}), its letter
/// (format_alias_text): Some((None, "")) for an unused letter, None past the last.
pub fn alias_text(idx: u32) -> Option<(Option<char>, String)> {
    let letter = if idx < 26 {
        (b'A' + idx as u8) as char
    } else if idx < 52 {
        (b'a' + (idx - 26) as u8) as char
    } else {
        return None;
    };
    Some(match alias(letter as u8) {
        None => (None, String::new()),
        Some(name) => (Some(letter), format!("#{{{name}}}")),
    })
}
