//! The world's program table (at-programs.c): what the world keeps running, as each app
//! declares it in its ordos.toml and the build compiles in. A `system-window` program is a
//! window of the system session, made whole by `session system`; an `at-background` program
//! is started outside panes as a role of the world (started.rs) once the at server starts,
//! and again, if it is a `keep` program, whenever programs.conf is read and it isn't running.
//!
//! The table reaches the sessions role as one JSON object a line (the build writes it,
//! ordos's build/manifest.rs; a test server reads it from the file ORDOS_PROGRAMS_TABLE
//! names), with the world's file as each program's `entry`.
//!
//! What the C composed as command text is compiled here (kb
//! ordos-builtins-compiled-not-scripted): the system-session alias (command-alias[112], run
//! through `shell run -C`) is `session system`, which makes the windows as typed requests; and
//! `@at-programs-start` (start-program lines `shell run -C` ran) is [`start_all`], typed
//! RoleStarts. programs.conf holds only `@session-set-ready-file` now (home-sync's
//! small.rs), so the C's half that read home-sync's alias and start lines out of it, and
//! merged them with the table's, has nothing left to read and is not carried.

use crate::started::Readiness;
use at_language::request::Request as R;
use at_language::{self as l};

/// `{socket}` in a program's words is the world's socket path.
pub const SOCKET: &str = "{socket}";

/// Where a program runs.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Place {
    SystemWindow,
    AtBackground,
}

/// One program the table declares (struct at_program).
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Program {
    pub name: String,
    /// The world's file, wherever it is installed.
    pub entry: String,
    /// Its words after the entry, led by its role.
    pub args: Vec<String>,
    /// The leading words a running copy is known by (else `args`).
    pub serves: Vec<String>,
    pub restart: Vec<String>,
    pub place: Place,
    /// A system window that is part of the system session as `session system` makes it.
    pub whole: bool,
    /// Started again when it isn't running and programs.conf is read.
    pub keep: bool,
    pub order: i64,
    /// When a copy counts as up (ordos.toml's readiness).
    pub readiness: Readiness,
}

const FIELDS: [&str; 10] = [
    "name", "entry", "args", "place", "whole", "keep", "order", "serves", "restart", "readiness",
];

// ---------------------------------------------------------------------- JSON, as much as a
// declaration holds: strings, lists of strings, true and false, whole numbers.

struct Json<'a> {
    s: &'a [u8],
    p: usize,
}

impl Json<'_> {
    fn peek(&self) -> u8 {
        self.s.get(self.p).copied().unwrap_or(0)
    }
    fn space(&mut self) {
        while matches!(self.peek(), b' ' | b'\t' | b'\r' | b'\n') {
            self.p += 1;
        }
    }
    fn eat(&mut self, c: u8) -> bool {
        if self.peek() == c {
            self.p += 1;
            true
        } else {
            false
        }
    }
    fn hex(&self, at: usize) -> Option<u32> {
        let digits = self.s.get(at..at + 4)?;
        let mut v = 0;
        for &d in digits {
            v = v * 16 + (d as char).to_digit(16)?;
        }
        Some(v)
    }

    /// A string (at_json_string): the escapes JSON has; a control character, a bad escape, a
    /// lone surrogate or \u0000 is none.
    fn string(&mut self) -> Option<String> {
        if !self.eat(b'"') {
            return None;
        }
        let mut out: Vec<u8> = Vec::new();
        loop {
            let c = self.peek();
            if self.p >= self.s.len() || c < 0x20 {
                return None;
            }
            self.p += 1;
            if c == b'"' {
                break;
            }
            if c != b'\\' {
                out.push(c);
                continue;
            }
            let e = self.peek();
            self.p += 1;
            match e {
                b'"' | b'\\' | b'/' => out.push(e),
                b'b' => out.push(8),
                b'f' => out.push(12),
                b'n' => out.push(b'\n'),
                b'r' => out.push(b'\r'),
                b't' => out.push(b'\t'),
                b'u' => {
                    let mut u = self.hex(self.p)?;
                    self.p += 4;
                    if (0xd800..0xdc00).contains(&u) {
                        if self.s.get(self.p..self.p + 2) != Some(b"\\u") {
                            return None;
                        }
                        let low = self.hex(self.p + 2)?;
                        if !(0xdc00..=0xdfff).contains(&low) {
                            return None;
                        }
                        self.p += 6;
                        u = 0x10000 + ((u - 0xd800) << 10) + (low - 0xdc00);
                    } else if u == 0 || (0xdc00..0xe000).contains(&u) {
                        return None;
                    }
                    let mut buf = [0; 4];
                    out.extend_from_slice(char::from_u32(u)?.encode_utf8(&mut buf).as_bytes());
                }
                _ => return None,
            }
        }
        // The line came as text: what it held between quotes is too.
        String::from_utf8(out).ok()
    }

    fn strings(&mut self) -> Option<Vec<String>> {
        if !self.eat(b'[') {
            return None;
        }
        let mut list = Vec::new();
        self.space();
        if self.eat(b']') {
            return Some(list);
        }
        loop {
            self.space();
            list.push(self.string()?);
            self.space();
            if self.eat(b']') {
                return Some(list);
            }
            if !self.eat(b',') {
                return None;
            }
        }
    }

    fn boolean(&mut self) -> Option<bool> {
        let rest = &self.s[self.p..];
        if rest.starts_with(b"true") {
            self.p += 4;
            Some(true)
        } else if rest.starts_with(b"false") {
            self.p += 5;
            Some(false)
        } else {
            None
        }
    }

    /// A whole number (at_json_whole): digits, a leading `-`; a fraction or exponent is none.
    fn whole(&mut self) -> Option<i64> {
        let start = self.p;
        let mut q = self.p;
        if self.s.get(q) == Some(&b'-') {
            q += 1;
        }
        if !self.s.get(q).is_some_and(u8::is_ascii_digit) {
            return None;
        }
        while self.s.get(q).is_some_and(u8::is_ascii_digit) {
            q += 1;
        }
        if matches!(self.s.get(q), Some(b'.' | b'e' | b'E')) {
            return None;
        }
        let text = std::str::from_utf8(&self.s[start..q]).ok()?;
        // strtoll saturates past the range.
        let v = text.parse::<i64>().unwrap_or(if text.starts_with('-') { i64::MIN } else { i64::MAX });
        self.p = q;
        Some(v)
    }

    /// Passes any value: a field this build doesn't know (at_json_skip).
    fn skip(&mut self, depth: u32) -> Option<()> {
        if depth > 16 {
            return None;
        }
        match self.peek() {
            b'"' => {
                self.string()?;
            }
            open @ (b'[' | b'{') => {
                let close = if open == b'[' { b']' } else { b'}' };
                self.p += 1;
                self.space();
                while self.peek() != close {
                    if close == b'}' {
                        self.string()?;
                        self.space();
                        if !self.eat(b':') {
                            return None;
                        }
                        self.space();
                    }
                    self.skip(depth + 1)?;
                    self.space();
                    if self.eat(b',') {
                        self.space();
                        if self.peek() == close {
                            return None;
                        }
                    } else if self.peek() != close {
                        return None;
                    }
                }
                self.p += 1;
            }
            c => {
                if c == 0 || !b"-0123456789tfn".contains(&c) {
                    return None;
                }
                while self.p < self.s.len() && !b",]} \t\r\n".contains(&self.s[self.p]) {
                    self.p += 1;
                }
            }
        }
        Some(())
    }
}

/// Whether any word holds what a command's single quotes can't (a single quote, a line
/// break): kept from the C, since the C's table and ordos's build check the same.
fn unsafe_words(list: &[String]) -> bool {
    list.iter().any(|w| w.contains(['\'', '\r', '\n']))
}

/// One line of the table as a program, or why not (at_program_parse), in the C's words.
pub fn parse(line: &str) -> Result<Program, String> {
    const SYNTAX: &str = "it isn't one JSON object";
    let mut j = Json { s: line.as_bytes(), p: 0 };
    let mut name = None;
    let mut entry = None;
    let mut place = None;
    let (mut args, mut serves, mut restart) = (Vec::new(), Vec::new(), Vec::new());
    let (mut whole, mut keep, mut order) = (false, false, 0);
    let mut readiness = Readiness::Started;
    let mut seen = [false; FIELDS.len()];

    j.space();
    if !j.eat(b'{') {
        return Err(SYNTAX.into());
    }
    j.space();
    while j.peek() != b'}' {
        let key = j.string().ok_or(SYNTAX)?;
        j.space();
        if !j.eat(b':') {
            return Err(SYNTAX.into());
        }
        j.space();
        let field = FIELDS.iter().position(|f| *f == key);
        let ok = match field {
            Some(0) => j.string().map(|v| name = Some(v)).is_some(),
            Some(1) => j.string().map(|v| entry = Some(v)).is_some(),
            Some(2) => j.strings().map(|v| args = v).is_some(),
            Some(3) => j.string().map(|v| place = Some(v)).is_some(),
            Some(4) => j.boolean().map(|v| whole = v).is_some(),
            Some(5) => j.boolean().map(|v| keep = v).is_some(),
            Some(6) => j.whole().map(|v| order = v).is_some(),
            Some(7) => j.strings().map(|v| serves = v).is_some(),
            Some(8) => j.strings().map(|v| restart = v).is_some(),
            Some(9) => match j.string().as_deref() {
                Some("told") => {
                    readiness = Readiness::Told;
                    true
                }
                Some("connected") => {
                    readiness = Readiness::Connected;
                    true
                }
                Some("started") => {
                    readiness = Readiness::Started;
                    true
                }
                _ => false,
            },
            _ => {
                j.skip(0).ok_or(SYNTAX)?;
                true
            }
        };
        if !ok {
            return Err(format!("its {key} can't be read"));
        }
        if let Some(i) = field {
            seen[i] = true;
        }
        j.space();
        if j.eat(b',') {
            j.space();
            if j.peek() == b'}' {
                return Err(SYNTAX.into());
            }
        } else if j.peek() != b'}' {
            return Err(SYNTAX.into());
        }
    }
    j.p += 1;
    j.space();
    if j.p != j.s.len() {
        return Err(SYNTAX.into());
    }
    if let Some(i) = seen.iter().position(|s| !s) {
        return Err(format!("it has no {}", FIELDS[i]));
    }
    let (name, entry, place) = (name.unwrap(), entry.unwrap(), place.unwrap());
    let place = match place.as_str() {
        "system-window" => Place::SystemWindow,
        "at-background" => Place::AtBackground,
        other => {
            return Err(format!(
                "its place is {other}, not system-window or at-background"
            ))
        }
    };
    if name.is_empty() || entry.is_empty() {
        return Err("its name or entry is empty".into());
    }
    if place == Place::SystemWindow
        && !name
            .bytes()
            .all(|b| b.is_ascii_lowercase() || b.is_ascii_digit() || b == b'-')
    {
        return Err(format!(
            "a window's name is one word of lower-case letters, digits and -: {name}"
        ));
    }
    if entry.contains(['\'', '\r', '\n'])
        || unsafe_words(&args)
        || unsafe_words(&serves)
        || unsafe_words(&restart)
    {
        return Err(format!(
            "{name}'s entry or arguments hold a single quote or a line break"
        ));
    }
    Ok(Program { name, entry, args, serves, restart, place, whole, keep, order, readiness })
}

/// Every program in `table` (at_programs_read). A line that can't be taken is passed over
/// and said: one declaration's mistake costs only its own program. Returns the programs and
/// the lines for the server's messages.
pub fn read(table: &str) -> (Vec<Program>, Vec<String>) {
    let mut programs: Vec<Program> = Vec::new();
    let mut said = Vec::new();
    for (i, line) in table.split('\n').enumerate() {
        let number = i + 1;
        if line.trim_matches([' ', '\t', '\r']).is_empty() {
            continue;
        }
        match parse(line) {
            Err(why) => said.push(format!("programs: line {number} skipped: {why}")),
            Ok(p) if programs.iter().any(|q| q.name == p.name) => said.push(format!(
                "programs: line {number} skipped: {} is already declared",
                p.name
            )),
            Ok(p) => programs.push(p),
        }
    }
    (programs, said)
}

/// `word` with every `{socket}` the world's socket path.
pub fn fill_socket(word: &str, socket: &str) -> String {
    word.replace(SOCKET, socket)
}

/// By order, then name (at_order_cmp).
fn sorted<'a>(programs: impl Iterator<Item = &'a Program>) -> Vec<&'a Program> {
    let mut list: Vec<&Program> = programs.collect();
    list.sort_by(|a, b| a.order.cmp(&b.order).then_with(|| a.name.cmp(&b.name)));
    list
}

/// The system session's windows, by order then name: the whole system-window programs.
pub fn windows(programs: &[Program]) -> Vec<&Program> {
    sorted(programs.iter().filter(|p| p.place == Place::SystemWindow && p.whole))
}

/// The background programs, by order then name.
pub fn background(programs: &[Program]) -> Vec<&Program> {
    sorted(programs.iter().filter(|p| p.place == Place::AtBackground))
}

/// A program's words as it runs: its entry, then its arguments with the socket filled in.
pub fn argv(p: &Program, socket: &str) -> Vec<String> {
    std::iter::once(p.entry.clone())
        .chain(p.args.iter().map(|a| fill_socket(a, socket)))
        .collect()
}

fn program(argv: Vec<String>) -> l::Program {
    l::Program { argv, ..Default::default() }
}

/// A background program's start (at_program_start_for): its role started directly as the
/// world's own file (RoleStart's role), its words led by the role, up as it declares.
pub fn start_request(p: &Program, socket: &str) -> R {
    R::RoleStart(l::RoleStart {
        program: Some(program(p.args.iter().map(|a| fill_socket(a, socket)).collect())),
        role: true,
        readiness: p.readiness.language() as i32,
        ..Default::default()
    })
}

fn tab_in(session: &str, tab: &str) -> l::Target {
    l::Target {
        target: Some(l::target::Target::TabIn(l::TabIn {
            session: Some(l::tab_in::Session::SessionName(session.into())),
            tab: Some(l::tab_in::Tab::Name(tab.into())),
        })),
    }
}

fn option(scope: l::OptionScope, target: l::Target, name: &str, value: &str) -> R {
    R::OptionSet(l::OptionSet {
        scope: scope as i32,
        target: Some(target),
        name: name.into(),
        value: Some(l::Value { value: Some(l::value::Value::Text(value.into())) }),
        ..Default::default()
    })
}

/// The name of the system session.
pub const SYSTEM: &str = "system";

/// What makes the system session whole, in order (the C's system-session alias, as typed
/// requests): the session with its first window, then each other window, every window
/// marked `@<name>-window` and relaunching on exit, each pane marked with its program's
/// readiness (`@ordos-readiness`, which the move reads), and the session's bells off. Empty
/// with no system window. The caller runs them only when no session is named system.
pub fn system_session(programs: &[Program], socket: &str) -> Vec<R> {
    let windows = windows(programs);
    let mut out = Vec::new();
    for (i, p) in windows.iter().enumerate() {
        let words = program(argv(p, socket));
        if i == 0 {
            out.push(R::SessionNew(l::SessionNew {
                name: Some(SYSTEM.into()),
                tab_name: Some(p.name.clone()),
                detached: true,
                program: Some(words),
                ..Default::default()
            }));
            out.push(option(
                l::OptionScope::Tab,
                tab_in(SYSTEM, &p.name),
                &format!("@{}-window", p.name),
                "1",
            ));
            out.push(option(l::OptionScope::Tab, tab_in(SYSTEM, &p.name), "remain-on-exit", "relaunch"));
        } else {
            out.push(R::TabNew(l::TabNew {
                target: Some(l::Target {
                    target: Some(l::target::Target::SessionNamed(SYSTEM.into())),
                }),
                detached: true,
                app: Some(p.name.clone()),
                options: [("remain-on-exit".to_string(), "relaunch".to_string())].into(),
                program: Some(words),
                ..Default::default()
            }));
        }
        out.push(option(
            l::OptionScope::Pane,
            tab_in(SYSTEM, &p.name),
            "@ordos-readiness",
            p.readiness.name(),
        ));
    }
    if !out.is_empty() {
        out.push(option(
            l::OptionScope::Session,
            l::Target { target: Some(l::target::Target::SessionNamed(SYSTEM.into())) },
            "bell-action",
            "none",
        ));
    }
    out
}

/// Whether a file is a programs.conf, wherever it is (at_programs_conf).
pub fn is_programs_conf(path: &str) -> bool {
    crate::names::file_base(path) == "programs.conf"
}

// ------------------------------------------------------------------- with the core

/// Set once the at server has run its starts (at-defaults' guard).
pub const STARTED: &str = "@at-programs-started";

/// The table's programs, and the lines it skipped.
fn read_table(core: &ordos_sessions::Core) -> (Vec<Program>, Vec<String>) {
    match crate::state(core).table.as_deref() {
        Some(t) => read(t),
        None => (Vec::new(), Vec::new()),
    }
}

/// The table's programs.
pub fn table(core: &ordos_sessions::Core) -> Vec<Program> {
    read_table(core).0
}

/// Is a copy of this background program running for this server (at_program_running)? One
/// the world started and still holds whose arguments begin with the ones it serves with
/// (serves, else args): every program's file is ordos.exe and its first argument its role,
/// so the first alone would take feed's views for its listener. When its arguments name the
/// socket, it is one that names this server's.
pub fn running(record: &crate::started::Record, p: &Program, socket: &str) -> bool {
    let want = if p.serves.is_empty() { &p.args } else { &p.serves };
    let lead: Vec<String> = want.iter().map(|w| fill_socket(w, socket)).collect();
    let also = p.args.iter().find(|a| a.contains(SOCKET)).map(|a| fill_socket(a, socket));
    record.running(&lead, also.as_deref())
}

/// Queues requests on the server's own queue, in order.
fn queue(core: &mut ordos_sessions::Core, requests: Vec<R>) {
    use ordos_sessions::command::queue::{Item, Origin, Queue};
    if requests.is_empty() {
        return;
    }
    let items = requests.into_iter().map(Item::command).collect();
    Queue::append_with(core, None, None, Origin::default(), items);
}

/// The at server's starts, once (at-defaults' at_programs_start, `@at-programs-start` as typed
/// RoleStarts): each background program by order then name, then `@at-programs-started`. Run
/// by the at world's startup (E1), held behind the session set's restore (S10).
pub fn start_all(core: &mut ordos_sessions::Core) {
    use ordos_sessions::options::{set_string, Place};
    if crate::seams::user_option(core, STARTED).is_some_and(|v| !v.is_empty()) {
        return;
    }
    let (programs, said) = read_table(core);
    for line in said {
        crate::seams::message(core, &line);
    }
    let socket = crate::seams::socket_path(core);
    let starts = background(&programs).into_iter().map(|p| start_request(p, &socket)).collect();
    queue(core, starts);
    set_string(core, Place::GlobalSession, STARTED, false, "1");
}

/// A programs.conf has been sourced (at_programs_compose): what the table can't take is said,
/// and once the at server has run its starts, a keep program that isn't running is started.
pub fn compose(core: &mut ordos_sessions::Core) {
    let (programs, said) = read_table(core);
    for line in said {
        crate::seams::message(core, &line);
    }
    if crate::seams::user_option(core, STARTED).is_none_or(|v| v.is_empty()) {
        return;
    }
    let socket = crate::seams::socket_path(core);
    let mut starts = Vec::new();
    for p in background(&programs) {
        if p.keep && !running(&crate::state(core).started, p, &socket) {
            crate::seams::message(core, &format!("programs: started {}: it was not running", p.name));
            starts.push(start_request(p, &socket));
        }
    }
    queue(core, starts);
}

/// The program table reads after each programs.conf (config load's events).
pub fn register(core: &mut ordos_sessions::Core) {
    use ordos_sessions::events::Event;
    core.registry.composes_over.push(|_, path| is_programs_conf(path));
    core.registry.listen(Box::new(|core, event| {
        if let Event::ConfigSourced { path } = event {
            if is_programs_conf(path) {
                compose(core);
            }
        }
    }));
}

#[cfg(test)]
mod tests {
    use super::*;

    const LINE: &str = r#"{"name":"feed","entry":"C:\\b\\ordos.exe","args":["feed","view","-S","{socket}"],"place":"at-background","whole":false,"keep":true,"order":2,"serves":[],"restart":[],"readiness":"told"}"#;

    #[test]
    fn a_line_is_a_program() {
        let p = parse(LINE).unwrap();
        assert_eq!(p.name, "feed");
        assert_eq!(p.entry, r"C:\b\ordos.exe");
        assert_eq!(p.args, ["feed", "view", "-S", "{socket}"]);
        assert_eq!((p.place, p.keep, p.order, p.readiness), (Place::AtBackground, true, 2, Readiness::Told));
    }

    #[test]
    fn a_line_that_cant_be_taken_says_why() {
        assert_eq!(parse("[]").unwrap_err(), "it isn't one JSON object");
        assert_eq!(parse(&format!("{LINE} x")).unwrap_err(), "it isn't one JSON object");
        assert_eq!(parse(&LINE.replace(",\"order\":2", "")).unwrap_err(), "it has no order");
        assert_eq!(parse(&LINE.replace("\"order\":2", "\"order\":2.5")).unwrap_err(), "its order can't be read");
        assert_eq!(parse(&LINE.replace("told", "soon")).unwrap_err(), "its readiness can't be read");
        assert_eq!(
            parse(&LINE.replace("at-background", "desk")).unwrap_err(),
            "its place is desk, not system-window or at-background"
        );
        assert_eq!(
            parse(&LINE.replace("at-background", "system-window").replace("\"feed\",\"entry", "\"Feed\",\"entry")).unwrap_err(),
            "a window's name is one word of lower-case letters, digits and -: Feed"
        );
        assert_eq!(
            parse(&LINE.replace("\"view\"", "\"it's\"")).unwrap_err(),
            "feed's entry or arguments hold a single quote or a line break"
        );
        assert_eq!(parse(&LINE.replace("\"name\":\"feed\"", "\"name\":\"\"")).unwrap_err(), "its name or entry is empty");
        assert_eq!(parse(&LINE.replace("{\"name\"", "{\"x\":1,\"name\"")).unwrap().name, "feed", "an unknown field is passed");
        assert_eq!(parse(&LINE.replace("{\"name\"", "{\"x\":{\"a\":[1,true,null]},\"name\"")).unwrap().name, "feed");
        assert_eq!(parse(&LINE.replace("{\"name\"", "{\"x\":[1,],\"name\"")).unwrap_err(), "it isn't one JSON object");
    }

    #[test]
    fn strings_take_every_escape() {
        let p = parse(&LINE.replace("\"view\"", r#""a\u00e9\ud83d\ude00\t\/\"""#)).unwrap();
        assert_eq!(p.args[1], "aé😀\t/\"");
        assert!(parse(&LINE.replace("\"view\"", r#""\u0000""#)).is_err());
        assert!(parse(&LINE.replace("\"view\"", r#""\udc00""#)).is_err());
        assert!(parse(&LINE.replace("\"view\"", "\"a\tb\"")).is_err(), "a raw control character");
    }

    #[test]
    fn the_table_passes_over_a_bad_line_and_a_repeated_name() {
        let table = format!("{LINE}\n\n  \r\nnot json\n{LINE}\n");
        let (programs, said) = read(&table);
        assert_eq!(programs.len(), 1);
        assert_eq!(
            said,
            [
                "programs: line 4 skipped: it isn't one JSON object",
                "programs: line 5 skipped: feed is already declared"
            ]
        );
    }

    fn window(name: &str, order: i64, whole: bool) -> Program {
        let mut p = parse(LINE).unwrap();
        p.name = name.into();
        p.order = order;
        p.whole = whole;
        p.place = Place::SystemWindow;
        p.args = vec![name.into(), "{socket}".into()];
        p
    }

    #[test]
    fn the_system_session_by_order_then_name() {
        let programs = vec![window("b", 1, true), window("a", 1, true), window("z", 0, true), window("x", 0, false)];
        let reqs = system_session(&programs, "/s");
        let names: Vec<String> = reqs
            .iter()
            .filter_map(|r| match r {
                R::SessionNew(s) => s.tab_name.clone(),
                R::TabNew(t) => t.app.clone(),
                _ => None,
            })
            .collect();
        assert_eq!(names, ["z", "a", "b"], "x isn't whole");
        let R::SessionNew(first) = &reqs[0] else { panic!() };
        assert!(first.detached);
        assert_eq!(first.program.as_ref().unwrap().argv, [r"C:\b\ordos.exe", "z", "/s"]);
        assert!(matches!(reqs.last(), Some(R::OptionSet(o)) if o.name == "bell-action"));
        assert!(system_session(&[], "/s").is_empty());
    }

    #[test]
    fn a_background_start_is_a_typed_role_start() {
        let p = parse(LINE).unwrap();
        let R::RoleStart(s) = start_request(&p, "/tmp/s") else { panic!() };
        assert!(s.role);
        assert_eq!(s.readiness, l::RoleReadiness::Told as i32);
        assert_eq!(s.program.unwrap().argv, ["feed", "view", "-S", "/tmp/s"]);
    }

    #[test]
    fn programs_conf_wherever_it_is() {
        assert!(is_programs_conf(r"C:\x\at-home\programs.conf"));
        assert!(!is_programs_conf("programs.conf.old"));
    }
}
