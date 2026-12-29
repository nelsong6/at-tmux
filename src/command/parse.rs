//! A person's command line and plain config files (cmd-parse.y as the world keeps it, PLAN.md
//! section 4): words, single and double quotes, backslash escapes, `$VAR` and `~`, `#`
//! comments, `\` continuations, CRLF, `;` between commands, and `\;` inside `key bind` making
//! its action a chain (a Batch). The words of each command become the typed request they are
//! through the language's own reader (`at_language::words`), so this parser and the tools
//! agree by construction. Not ported (a stated difference: tmux's config scripting is not the
//! world's): `%if`/`%elif`/`%else`/`%endif`, `%hidden`, `VAR=value` lines, `{ }` blocks and
//! formats in command text.

use super::Request;
use at_language::words;

/// What `$NAME`, `~` and an alias read while parsing: the server's global environment and
/// `command-alias` option, or a command-line client's own environment.
pub trait ParseEnv {
    /// A variable's value; None when unset (expands to nothing).
    fn var(&self, name: &str) -> Option<String>;
    /// `~` (user None) or `~user`'s home folder; None makes the word an error.
    fn home(&self, user: Option<&str>) -> Option<String>;
    /// An alias's command text (command-alias `name=text`).
    fn alias(&self, name: &str) -> Option<String> {
        let _ = name;
        None
    }
}

/// No variables, no homes, no aliases: option defaults and the language's own tests.
pub struct NoEnv;
impl ParseEnv for NoEnv {
    fn var(&self, _: &str) -> Option<String> {
        None
    }
    fn home(&self, _: Option<&str>) -> Option<String> {
        None
    }
}

/// A command-line client's environment (the process's own).
pub struct ProcessEnv;
impl ParseEnv for ProcessEnv {
    fn var(&self, name: &str) -> Option<String> {
        std::env::var(name).ok()
    }
    fn home(&self, user: Option<&str>) -> Option<String> {
        if user.is_some() {
            return None;
        }
        home_of(self.var("HOME"))
    }
}

/// The home folder with HOME set or not: on Windows the profile folder.
fn home_of(home: Option<String>) -> Option<String> {
    if let Some(h) = home.filter(|h| !h.is_empty()) {
        return Some(h);
    }
    #[cfg(windows)]
    {
        std::env::var("USERPROFILE").ok().filter(|h| !h.is_empty())
    }
    #[cfg(not(windows))]
    {
        None
    }
}

/// The server's: the global environment, its HOME, and the command-alias option.
impl ParseEnv for crate::Core {
    fn var(&self, name: &str) -> Option<String> {
        self.environment.find(name).and_then(|e| e.value.clone())
    }
    fn home(&self, user: Option<&str>) -> Option<String> {
        if user.is_some() {
            return None;
        }
        home_of(self.var("HOME"))
    }
    fn alias(&self, name: &str) -> Option<String> {
        use crate::options::{get_item, Place, Value};
        let (_, item) = get_item(self, Place::Server, "command-alias")?;
        let Value::Array(items) = &item.value else {
            return None;
        };
        items.values().find_map(|v| match v {
            Value::String(s) => s
                .split_once('=')
                .filter(|(n, _)| *n == name)
                .map(|(_, text)| text.to_string()),
            _ => None,
        })
    }
}

/// One command as parsed: its words and the line it was read on.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct ParsedCommand {
    pub words: Vec<String>,
    pub line: u32,
}

/// Where text comes from, for errors (`file:line: message`) and the first line's number.
#[derive(Clone, Debug, Default)]
pub struct Input {
    pub file: Option<String>,
    pub line: u32,
}

const EOF: i32 = -1;

enum Tok {
    Newline,
    Semi,
    Word(String),
    Error,
    End,
}

#[derive(Clone, Copy, PartialEq, Eq)]
enum Quote {
    Start,
    None,
    Double,
    Single,
}

/// The lexer (yylex and its helpers), over bytes as tmux reads a file.
struct Lexer<'a> {
    buf: &'a [u8],
    off: usize,
    unget: Vec<i32>,
    escapes: u32,
    line: u32,
    eof: bool,
    eol: bool,
    error: Option<String>,
    env: &'a dyn ParseEnv,
}

impl<'a> Lexer<'a> {
    fn yyerror(&mut self, msg: &str) {
        if self.error.is_none() {
            self.error = Some(msg.to_string());
        }
    }

    fn getc1(&mut self) -> i32 {
        if let Some(c) = self.unget.pop() {
            return c;
        }
        if self.off == self.buf.len() {
            return EOF;
        }
        self.off += 1;
        self.buf[self.off - 1] as i32
    }

    fn ungetc(&mut self, ch: i32) {
        if ch != EOF {
            self.unget.push(ch);
        }
    }

    /// The next character, a backslash before a line end joining the lines
    /// (yylex_getc).
    fn getc(&mut self) -> i32 {
        if self.escapes != 0 {
            self.escapes -= 1;
            return b'\\' as i32;
        }
        loop {
            let mut ch = self.getc1();
            if ch == b'\\' as i32 {
                self.escapes += 1;
                continue;
            }
            if ch == b'\r' as i32 && self.escapes % 2 == 1 {
                let next = self.getc1();
                if next == b'\n' as i32 {
                    ch = b'\n' as i32;
                } else {
                    self.ungetc(next);
                }
            }
            if ch == b'\n' as i32 && self.escapes % 2 == 1 {
                self.line += 1;
                self.escapes -= 1;
                continue;
            }
            if self.escapes != 0 {
                self.ungetc(ch);
                self.escapes -= 1;
                return b'\\' as i32;
            }
            return ch;
        }
    }

    fn is_eol(&mut self, ch: i32) -> bool {
        if ch == EOF || ch == b'\n' as i32 {
            return true;
        }
        if ch != b'\r' as i32 {
            return false;
        }
        let next = self.getc();
        self.ungetc(next);
        next == b'\n' as i32
    }

    /// A raw word up to white space or the line's end (yylex_get_word).
    fn get_word(&mut self, mut ch: i32) -> Vec<u8> {
        let mut buf = Vec::new();
        loop {
            buf.push(ch as u8);
            ch = self.getc();
            if self.is_eol(ch) || ch == b' ' as i32 || ch == b'\t' as i32 {
                break;
            }
        }
        self.ungetc(ch);
        buf
    }

    /// The next token (yylex, without conditions, formats, assignments or blocks).
    fn next(&mut self) -> Tok {
        if self.eol {
            self.line += 1;
        }
        self.eol = false;
        loop {
            let mut ch = self.getc();
            if ch == EOF {
                // Every text ends with a line end.
                if self.eof {
                    return Tok::End;
                }
                self.eof = true;
                return Tok::Newline;
            }
            if ch == b' ' as i32 || ch == b'\t' as i32 {
                continue;
            }
            if ch == b'\r' as i32 {
                ch = self.getc();
                if ch != b'\n' as i32 {
                    self.ungetc(ch);
                    ch = b'\r' as i32;
                }
            }
            if ch == b'\n' as i32 {
                self.eol = true;
                return Tok::Newline;
            }
            if ch == b';' as i32 {
                return Tok::Semi;
            }
            if ch == b'{' as i32 || ch == b'}' as i32 {
                self.yyerror("{ } blocks are not part of the world's config");
                return Tok::Error;
            }
            if ch == b'#' as i32 {
                // A comment, to the end of the line.
                let mut next = self.getc();
                while next != b'\n' as i32 && next != EOF {
                    next = self.getc();
                }
                if next == b'\n' as i32 {
                    self.line += 1;
                    return Tok::Newline;
                }
                continue;
            }
            if ch == b'%' as i32 {
                // All % or digits is a word; anything else was a condition.
                let word = self.get_word(b'%' as i32);
                if word.iter().all(|c| *c == b'%' || c.is_ascii_digit()) {
                    return Tok::Word(String::from_utf8_lossy(&word).into_owned());
                }
                let word = String::from_utf8_lossy(&word).into_owned();
                self.yyerror(&format!("{word} is not part of the world's config"));
                return Tok::Error;
            }
            return match self.token(ch) {
                Some(t) => Tok::Word(t),
                None => Tok::Error,
            };
        }
    }

    /// A backslash escape (yylex_token_escape); false is an error.
    fn token_escape(&mut self, buf: &mut Vec<u8>) -> bool {
        let mut ch = self.getc();
        if (b'4' as i32..=b'7' as i32).contains(&ch) {
            self.yyerror("invalid octal escape");
            return false;
        }
        if (b'0' as i32..=b'3' as i32).contains(&ch) {
            let o2 = self.getc();
            if (b'0' as i32..=b'7' as i32).contains(&o2) {
                let o3 = self.getc();
                if (b'0' as i32..=b'7' as i32).contains(&o3) {
                    let v = 64 * (ch - b'0' as i32) + 8 * (o2 - b'0' as i32) + (o3 - b'0' as i32);
                    buf.push(v as u8);
                    return true;
                }
            }
            self.yyerror("invalid octal escape");
            return false;
        }
        let (kind, size) = match ch {
            EOF => return false,
            c if c == b'u' as i32 => (b'u', 4),
            c if c == b'U' as i32 => (b'U', 8),
            c => {
                ch = match c as u8 {
                    b'a' => 0x07,
                    b'b' => 0x08,
                    b'e' => 0x1b,
                    b'f' => 0x0c,
                    b's' => b' ' as i32,
                    b'v' => 0x0b,
                    b'r' => b'\r' as i32,
                    b'n' => b'\n' as i32,
                    b't' => b'\t' as i32,
                    _ => c,
                };
                buf.push(ch as u8);
                return true;
            }
        };
        let mut hex = String::new();
        for _ in 0..size {
            let c = self.getc();
            if c == EOF || c == b'\n' as i32 {
                return false;
            }
            if !(c as u8).is_ascii_hexdigit() {
                self.yyerror(&format!("invalid \\{} argument", kind as char));
                return false;
            }
            hex.push(c as u8 as char);
        }
        match u32::from_str_radix(&hex, 16).ok().and_then(char::from_u32) {
            Some(c) if c != '\0' => {
                let mut b = [0u8; 4];
                buf.extend_from_slice(c.encode_utf8(&mut b).as_bytes());
                true
            }
            _ => {
                self.yyerror(&format!("invalid \\{} argument", kind as char));
                false
            }
        }
    }

    fn is_var(ch: i32, first: bool) -> bool {
        if ch == EOF || ch == b'=' as i32 {
            return false;
        }
        let c = ch as u8;
        if first && c.is_ascii_digit() {
            return false;
        }
        c.is_ascii_alphanumeric() || c == b'_'
    }

    /// `$NAME` or `${NAME}` (yylex_token_variable); false is an error.
    fn token_variable(&mut self, buf: &mut Vec<u8>) -> bool {
        let mut ch = self.getc();
        if ch == EOF {
            return false;
        }
        let brackets = ch == b'{' as i32;
        let mut name = Vec::new();
        if !brackets {
            if !Self::is_var(ch, true) {
                buf.push(b'$');
                self.ungetc(ch);
                return true;
            }
            name.push(ch as u8);
        }
        loop {
            ch = self.getc();
            if brackets && ch == b'}' as i32 {
                break;
            }
            if ch == EOF || !Self::is_var(ch, false) {
                if !brackets {
                    self.ungetc(ch);
                    break;
                }
                self.yyerror("invalid environment variable");
                return false;
            }
            if name.len() == 1022 {
                self.yyerror("environment variable is too long");
                return false;
            }
            name.push(ch as u8);
        }
        let name = String::from_utf8_lossy(&name).into_owned();
        if let Some(value) = self.env.var(&name) {
            buf.extend_from_slice(value.as_bytes());
        }
        true
    }

    /// `~` or `~user` (yylex_token_tilde); false is an error.
    fn token_tilde(&mut self, buf: &mut Vec<u8>) -> bool {
        let mut name = Vec::new();
        loop {
            let ch = self.getc();
            if self.is_eol(ch) || b"/ \t\"'".contains(&(ch as u8)) {
                self.ungetc(ch);
                break;
            }
            if name.len() == 1022 {
                self.yyerror("user name is too long");
                return false;
            }
            name.push(ch as u8);
        }
        let name = String::from_utf8_lossy(&name).into_owned();
        let home = if name.is_empty() {
            self.env.home(None)
        } else {
            self.env.home(Some(&name))
        };
        match home {
            Some(h) => {
                buf.extend_from_slice(h.as_bytes());
                true
            }
            None => false,
        }
    }

    /// A word: quotes, escapes, `$` and `~` (yylex_token).
    fn token(&mut self, mut ch: i32) -> Option<String> {
        let mut buf: Vec<u8> = Vec::new();
        let mut state = Quote::None;
        let mut last = Quote::Start;
        loop {
            if ch == EOF {
                break;
            }
            if state == Quote::None && ch == b'\r' as i32 {
                ch = self.getc();
                if ch != b'\n' as i32 {
                    self.ungetc(ch);
                    ch = b'\r' as i32;
                }
            }
            if ch == b'\n' as i32 {
                if state == Quote::None {
                    break;
                }
                self.line += 1;
            }
            if state == Quote::None && (ch == b' ' as i32 || ch == b'\t' as i32) {
                break;
            }
            if state == Quote::None && (ch == b';' as i32 || ch == b'}' as i32) {
                break;
            }

            // In quotes a line end stays; spaces after it and a comment line go.
            if ch == b'\n' as i32 && state != Quote::None {
                buf.push(b'\n');
                loop {
                    ch = self.getc();
                    if ch != b' ' as i32 && ch != b'\t' as i32 {
                        break;
                    }
                }
                if ch != b'#' as i32 {
                    continue;
                }
                ch = self.getc();
                if ch != EOF && b",#{}:".contains(&(ch as u8)) {
                    self.ungetc(ch);
                    ch = b'#' as i32;
                } else {
                    loop {
                        ch = self.getc();
                        if ch == b'\n' as i32 || ch == EOF {
                            break;
                        }
                    }
                }
                continue;
            }

            let mut skip = false;
            if ch == b'\\' as i32 && state != Quote::Single {
                if !self.token_escape(&mut buf) {
                    return None;
                }
                skip = true;
            } else if ch == b'~' as i32 && last != state && state != Quote::Single {
                if !self.token_tilde(&mut buf) {
                    return None;
                }
                skip = true;
            } else if ch == b'$' as i32 && state != Quote::Single {
                if !self.token_variable(&mut buf) {
                    return None;
                }
                skip = true;
            }
            if !skip {
                // Quotes start and end (and go).
                if ch == b'\'' as i32 && (state == Quote::None || state == Quote::Single) {
                    state = if state == Quote::None {
                        Quote::Single
                    } else {
                        Quote::None
                    };
                    ch = self.getc();
                    continue;
                }
                if ch == b'"' as i32 && (state == Quote::None || state == Quote::Double) {
                    state = if state == Quote::None {
                        Quote::Double
                    } else {
                        Quote::None
                    };
                    ch = self.getc();
                    continue;
                }
                buf.push(ch as u8);
            }
            last = state;
            ch = self.getc();
        }
        self.ungetc(ch);
        Some(String::from_utf8_lossy(&buf).into_owned())
    }
}

/// The error as it is reported: `file:line: message`, or the message alone with no file
/// (cmd_parse_get_error).
fn located(input: &Input, line: u32, msg: &str) -> String {
    match &input.file {
        Some(f) => format!("{f}:{line}: {msg}"),
        None => msg.to_string(),
    }
}

/// Text as commands' words (cmd_parse_do_buffer and the grammar without conditions or
/// blocks): statements a line each, commands on a line separated by `;`.
pub fn parse_commands(
    text: &str,
    input: &Input,
    env: &dyn ParseEnv,
) -> Result<Vec<ParsedCommand>, String> {
    parse_lines(text, input, env).map_err(|(line, msg)| located(input, line, &msg))
}

/// parse_commands, its error the line it was found on and the message alone.
fn parse_lines(
    text: &str,
    input: &Input,
    env: &dyn ParseEnv,
) -> Result<Vec<ParsedCommand>, (u32, String)> {
    let mut lx = Lexer {
        buf: text.as_bytes(),
        off: 0,
        unget: Vec::new(),
        escapes: 0,
        line: input.line,
        eof: false,
        eol: false,
        error: None,
        env,
    };
    let mut out = Vec::new();
    let mut tok = lx.next();
    let fail = |lx: &Lexer| -> (u32, String) {
        let msg = lx
            .error
            .clone()
            .unwrap_or_else(|| "syntax error".to_string());
        (lx.line, msg)
    };
    loop {
        // statement: empty, or commands; then a line end.
        match tok {
            Tok::End => return Ok(out),
            Tok::Newline => {
                tok = lx.next();
                continue;
            }
            Tok::Word(_) => {}
            Tok::Semi | Tok::Error => return Err(fail(&lx)),
        }
        // commands: command (';' command?)*
        loop {
            let mut words = Vec::new();
            while let Tok::Word(w) = tok {
                words.push(w);
                tok = lx.next();
            }
            if !words.is_empty() {
                out.push(ParsedCommand {
                    words,
                    line: lx.line,
                });
            }
            match tok {
                Tok::Semi => {
                    tok = lx.next();
                    while let Tok::Semi = tok {
                        tok = lx.next();
                    }
                    if matches!(tok, Tok::Word(_)) {
                        continue;
                    }
                }
                _ => {}
            }
            break;
        }
        match tok {
            Tok::Newline => tok = lx.next(),
            Tok::End => return Ok(out),
            _ => return Err(fail(&lx)),
        }
    }
}

/// Words as commands, split at words ending in an unescaped `;` (cmd_parse_from_arguments):
/// `a;` ends a command and is `a`, `;` alone only ends one, `a\;` is the word `a;`.
pub fn split_commands(words: &[String]) -> Vec<Vec<String>> {
    let mut out = Vec::new();
    let mut cmd: Vec<String> = Vec::new();
    for w in words {
        let mut word = w.clone();
        let mut end = false;
        if word.ends_with(';') {
            word.pop();
            if word.ends_with('\\') {
                word.pop();
                word.push(';');
            } else {
                end = true;
            }
        }
        if !end || !word.is_empty() {
            cmd.push(word);
        }
        if end {
            out.push(std::mem::take(&mut cmd));
        }
    }
    if !cmd.is_empty() {
        out.push(cmd);
    }
    out
}

/// The language's reader gives the request wrapped; the queue runs what it holds.
fn read(words: &[String]) -> Result<Request, String> {
    words::parse(words)?
        .request
        .ok_or_else(|| "an empty request".to_string())
}

/// One command's words as the request it is: an alias expanded, `key bind`'s chain
/// (`\;` in its action) made a Batch.
fn command_request(
    words: &[String],
    env: &dyn ParseEnv,
    aliases: bool,
) -> Result<Vec<Request>, String> {
    if aliases {
        if let Some(r) = expand_alias(words, env)? {
            return Ok(r);
        }
    }
    if let Ok((c, used, _)) = words::find(words) {
        if c.name == "key bind" {
            return key_bind(words, used, c.template).map(|r| vec![r]);
        }
    }
    Ok(vec![read(words)?])
}

/// `key bind` with its action words split at `;` words into several commands: the action is
/// a Batch of them (one command stays one request).
fn key_bind(words: &[String], used: usize, template: &str) -> Result<Request, String> {
    // Past the flags (and their values) is the key; after it the action's words.
    let mut i = used;
    while i < words.len() {
        let Some(rest) = words[i].strip_prefix('-') else {
            break;
        };
        if rest.is_empty() {
            break;
        }
        i += 1;
        if rest == "-" {
            break;
        }
        for (at, flag) in rest.char_indices() {
            let takes = template
                .find(flag)
                .is_some_and(|f| template[f + 1..].starts_with(':'));
            if takes {
                if at + flag.len_utf8() == rest.len() {
                    i += 1;
                }
                break;
            }
        }
    }
    let key_at = i;
    if key_at + 1 >= words.len() {
        return read(words);
    }
    let parts = split_commands(&words[key_at + 1..]);
    if parts.len() <= 1 {
        let mut one = words[..=key_at].to_vec();
        one.extend(parts.into_iter().flatten());
        return read(&one);
    }
    let mut requests = Vec::new();
    for part in &parts {
        requests.push(at_language::Request {
            request: Some(read(part)?),
        });
    }
    let mut head = words[..=key_at].to_vec();
    head.extend(parts[0].iter().cloned());
    let mut bind = read(&head)?;
    if let Request::KeyBind(kb) = &mut bind {
        kb.action = Some(Box::new(at_language::Action {
            action: Some(at_language::action::Action::Request(Box::new(
                at_language::Request {
                    request: Some(Request::Batch(at_language::Batch { requests })),
                },
            ))),
        }));
    }
    Ok(bind)
}

/// An alias in place of a command's first word (cmd_parse_expand_alias): its text's commands,
/// the command's other words added to the last. An alias named as a command is one stands in
/// for it only when given no other words (TMUX-268).
fn expand_alias(words: &[String], env: &dyn ParseEnv) -> Result<Option<Vec<Request>>, String> {
    let Some(name) = words.first() else {
        return Ok(None);
    };
    let Some(text) = env.alias(name) else {
        return Ok(None);
    };
    let mut cmds = parse_commands(&text, &Input::default(), env)?;
    if words.len() > 1 && words::command(name).is_some() {
        let same = cmds.len() == 1
            && words::find(&cmds[0].words).is_ok_and(|(c, _, _)| c.name == name.as_str());
        if !same {
            return Ok(None);
        }
    }
    let Some(last) = cmds.last_mut() else {
        return Ok(Some(Vec::new()));
    };
    last.words.extend(words[1..].iter().cloned());
    let mut out = Vec::new();
    for c in &cmds {
        out.extend(command_request(&c.words, env, false)?);
    }
    Ok(Some(out))
}

/// The requests parsed commands are, each with its line, or the first error as
/// `file:line: message` (cmd_parse_build_commands).
pub fn build(
    cmds: &[ParsedCommand],
    input: &Input,
    env: &dyn ParseEnv,
) -> Result<Vec<(Request, u32)>, String> {
    let mut out = Vec::new();
    for c in cmds {
        let requests =
            command_request(&c.words, env, true).map_err(|e| located(input, c.line, &e))?;
        out.extend(requests.into_iter().map(|r| (r, c.line)));
    }
    Ok(out)
}

/// A person's command line as typed requests: its words split at `;` (client-side, from
/// the shell's words; cmd_parse_from_arguments), each command read by the language.
pub fn words_to_requests(words: &[String]) -> Result<Vec<Request>, String> {
    let mut out = Vec::new();
    for cmd in split_commands(words) {
        out.extend(command_request(&cmd, &ProcessEnv, false)?);
    }
    Ok(out)
}

/// Command text (a config's, a prompt's) as requests with their lines, in `env`.
pub fn text_to_requests(
    text: &str,
    input: &Input,
    env: &dyn ParseEnv,
) -> Result<Vec<(Request, u32)>, String> {
    let cmds = parse_commands(text, input, env)?;
    build(&cmds, input, env)
}

/// A config's text as requests (option defaults hold such text): no variables or aliases;
/// the error with its line.
pub fn config_to_requests(text: &str) -> Result<Vec<Request>, (usize, String)> {
    config_to_requests_in(text, &NoEnv)
}

/// config_to_requests with `$VAR`, `~` and aliases read from `env`: a config file the
/// server loads reads its global environment and command-alias (the C's lexer read
/// global_environ), so `~` and `$HOME` there are the server's. An error is the line it was
/// found on, with its message.
pub fn config_to_requests_in(
    text: &str,
    env: &dyn ParseEnv,
) -> Result<Vec<Request>, (usize, String)> {
    let input = Input {
        file: None,
        line: 1,
    };
    match parse_lines(text, &input, env) {
        Err((line, e)) => Err((line as usize, e)),
        Ok(cmds) => {
            let mut out = Vec::new();
            for c in &cmds {
                match command_request(&c.words, env, false) {
                    Ok(r) => out.extend(r),
                    Err(e) => return Err((c.line as usize, e)),
                }
            }
            Ok(out)
        }
    }
}

/// A request as the words a person types for it (a Batch's separated by `;` words).
pub fn request_to_words(request: &Request) -> Vec<String> {
    words::print(&at_language::Request {
        request: Some(request.clone()),
    })
    .unwrap_or_default()
}

/// The command a request runs, its noun and verb ("pane split"); empty for a Batch and the
/// requests that are no command.
pub fn request_command(request: &Request) -> &'static str {
    at_language::command_name(request).unwrap_or("")
}

/// A request as one line of text, each word quoted where it needs it, a Batch's commands
/// joined by ` ; ` (cmd_print, cmd_list_print).
pub fn request_line(request: &Request) -> String {
    request_to_words(request)
        .iter()
        .map(|w| if w == ";" { ";".to_string() } else { escape(w) })
        .collect::<Vec<_>>()
        .join(" ")
}

/// A word quoted so the parser reads it back as itself (args_escape): in double quotes if it
/// holds any of ` #';${}%`, else single quotes if it holds a space or `"`; a lone such
/// character, or a lone `~`, backslashed; control characters as C escapes, invalid UTF-8 as
/// octal (utf8_stravis with VIS_OCTAL, VIS_CSTYLE, VIS_TAB, VIS_NL, and VIS_DQ in double
/// quotes).
pub fn escape(s: &str) -> String {
    if s.is_empty() {
        return "''".to_string();
    }
    let quote = if s.chars().any(|c| " #';${}%".contains(c)) {
        Some('"')
    } else if s.chars().any(|c| " \"".contains(c)) {
        Some('\'')
    } else {
        None
    };
    let mut chars = s.chars();
    let first = chars.next().unwrap();
    if first != ' ' && chars.next().is_none() && (quote.is_some() || first == '~') {
        return format!("\\{first}");
    }
    let escaped = stravis(s, quote == Some('"'));
    match quote {
        Some('\'') => format!("'{escaped}'"),
        Some(_) => {
            if escaped.starts_with('~') {
                format!("\"\\{escaped}\"")
            } else {
                format!("\"{escaped}\"")
            }
        }
        None => {
            if escaped.starts_with('~') {
                format!("\\{escaped}")
            } else {
                escaped
            }
        }
    }
}

/// utf8_stravis over a string's bytes: UTF-8 characters kept, the rest through vis().
fn stravis(s: &str, dq: bool) -> String {
    let b = s.as_bytes();
    let mut out = String::new();
    let mut i = 0;
    while i < b.len() {
        let c = b[i];
        if c >= 0x80 {
            // A whole UTF-8 character (the string is valid UTF-8).
            let len = s[i..].chars().next().map_or(1, char::len_utf8);
            out.push_str(&s[i..i + len]);
            i += len;
            continue;
        }
        if dq && c == b'$' && i + 1 < b.len() {
            let n = b[i + 1];
            if n.is_ascii_alphabetic() || n == b'_' || n == b'{' {
                out.push('\\');
            }
            out.push('$');
            i += 1;
            continue;
        }
        let next = b.get(i + 1).copied().unwrap_or(0);
        vis(&mut out, c, dq, next);
        i += 1;
    }
    out
}

/// vis() with VIS_OCTAL | VIS_CSTYLE | VIS_TAB | VIS_NL (and VIS_DQ).
fn vis(out: &mut String, c: u8, dq: bool, next: u8) {
    let visible = c.is_ascii_graphic() || c == b' ';
    if visible {
        if (c == b'"' && dq) || c == b'\\' {
            out.push('\\');
        }
        out.push(c as char);
        return;
    }
    let cstyle = match c {
        b'\n' => Some("\\n"),
        b'\r' => Some("\\r"),
        0x08 => Some("\\b"),
        0x07 => Some("\\a"),
        0x0b => Some("\\v"),
        b'\t' => Some("\\t"),
        0x0c => Some("\\f"),
        _ => None,
    };
    if let Some(s) = cstyle {
        out.push_str(s);
        return;
    }
    if c == 0 {
        out.push_str("\\0");
        if (b'0'..=b'7').contains(&next) {
            out.push_str("00");
        }
        return;
    }
    out.push_str(&format!("\\{}{}{}", (c >> 6) & 7, (c >> 3) & 7, c & 7));
}

/// The cutover's v5 reader: command words an older build wrote, its old command names
/// (`bind-key`, `setw`, `toggle-window-bar`) turned into the world's (`key bind`,
/// `option set -w`, `bar toggle tab`), by the commands' own old names and aliases.
pub fn translate_old(core: &crate::Core, words: &[String]) -> Vec<String> {
    let Some(first) = words.first() else {
        return Vec::new();
    };
    let fixed: &[(&str, &[&str])] = &[
        ("set-window-option", &["option", "set", "-w"]),
        ("setw", &["option", "set", "-w"]),
        ("show-window-options", &["option", "show", "-w"]),
        ("showw", &["option", "show", "-w"]),
        ("toggle-session-bar", &["bar", "toggle", "session"]),
        ("toggle-window-bar", &["bar", "toggle", "tab"]),
    ];
    let head: Option<Vec<String>> = fixed
        .iter()
        .find(|(old, _)| old == first)
        .map(|(_, new)| new.iter().map(|s| s.to_string()).collect())
        .or_else(|| {
            core.registry
                .commands
                .iter()
                .find(|e| e.old_name == Some(first.as_str()) || e.alias == Some(first.as_str()))
                .map(|e| vec![e.noun.to_string(), e.verb.to_string()])
        });
    match head {
        Some(mut new) => {
            new.extend(words[1..].iter().cloned());
            new
        }
        None => words.to_vec(),
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    struct Env;
    impl ParseEnv for Env {
        fn var(&self, name: &str) -> Option<String> {
            (name == "X").then(|| "ex".to_string())
        }
        fn home(&self, user: Option<&str>) -> Option<String> {
            user.is_none().then(|| "/home/n".to_string())
        }
        fn alias(&self, name: &str) -> Option<String> {
            (name == "two").then(|| "tab next ; tab previous".to_string())
        }
    }

    fn words(text: &str) -> Vec<Vec<String>> {
        parse_commands(text, &Input::default(), &Env)
            .unwrap()
            .into_iter()
            .map(|c| c.words)
            .collect()
    }
    fn w(s: &[&str]) -> Vec<String> {
        s.iter().map(|s| s.to_string()).collect()
    }

    #[test]
    fn words_quotes_escapes_and_expansions() {
        assert_eq!(words("a b\tc"), [w(&["a", "b", "c"])]);
        assert_eq!(words("a 'b c' \"d e\""), [w(&["a", "b c", "d e"])]);
        assert_eq!(words(r#"a "x\ty" 'x\ty'"#), [w(&["a", "x\ty", "x\\ty"])]);
        assert_eq!(words(r"a \e \101 \u00e9"), [w(&["a", "\x1b", "A", "é"])]);
        assert_eq!(
            words("a $X ${X}y '$X' \"$X\" $ z"),
            [w(&["a", "ex", "exy", "$X", "ex", "$", "z"])]
        );
        // A `$` ending the text is an error, as tmux's.
        assert!(parse_commands("a $", &Input::default(), &Env).is_err());
        // An escape of any other character is that character.
        assert_eq!(words(r"a \9 \;"), [w(&["a", "9", ";"])]);
        assert_eq!(words("a $UNSET b"), [w(&["a", "", "b"])]);
        assert_eq!(words("a ~/f x~ '~'"), [w(&["a", "/home/n/f", "x~", "~"])]);
        assert_eq!(words("a b'c'd"), [w(&["a", "bcd"])]);
        assert_eq!(words("a 50% %%"), [w(&["a", "50%", "%%"])]);
    }

    #[test]
    fn commands_lines_comments_and_continuations() {
        assert_eq!(words("a; b ;c"), [w(&["a"]), w(&["b"]), w(&["c"])]);
        assert_eq!(words("a \\; b"), [w(&["a", ";", "b"])]);
        assert_eq!(words("a ; ; b ;"), [w(&["a"]), w(&["b"])]);
        assert_eq!(words("# c\n\na # c\nb"), [w(&["a"]), w(&["b"])]);
        assert_eq!(words("a \\\n b"), [w(&["a", "b"])]);
        assert_eq!(words("a 'x\n  y'"), [w(&["a", "x\ny"])]);
        // CRLF reads as LF, a continuation too.
        let crlf: Vec<ParsedCommand> = parse_commands(
            "a \\\r\n b\r\nc\r\n",
            &Input {
                file: None,
                line: 1,
            },
            &Env,
        )
        .unwrap();
        let lf: Vec<ParsedCommand> = parse_commands(
            "a \\\n b\nc\n",
            &Input {
                file: None,
                line: 1,
            },
            &Env,
        )
        .unwrap();
        assert_eq!(crlf, lf);
        assert_eq!(
            lf.iter().map(|c| c.line).collect::<Vec<_>>(),
            [2, 3],
            "physical lines"
        );
    }

    #[test]
    fn errors_with_their_lines() {
        let input = Input {
            file: Some("f.conf".into()),
            line: 1,
        };
        let e = |t: &str| parse_commands(t, &input, &Env).unwrap_err();
        assert_eq!(e("a\n; b"), "f.conf:2: syntax error");
        assert_eq!(e("a\nb \\5"), "f.conf:2: invalid octal escape");
        // A quote left open at the end of the text just ends the word, as in tmux.
        assert_eq!(words("a 'open"), [w(&["a", "open"])]);
        assert_eq!(
            e("%if 1"),
            "f.conf:1: %if is not part of the world's config"
        );
        assert_eq!(
            e("a { b }"),
            "f.conf:1: { } blocks are not part of the world's config"
        );
        assert_eq!(e("a ${X"), "f.conf:1: invalid environment variable");
        assert_eq!(e("a \\uzz"), "f.conf:1: invalid \\u argument");
        // A config's error keeps the line it was found on; its file is the caller's to name.
        assert_eq!(
            config_to_requests("\n\n; b"),
            Err((3, "syntax error".to_string()))
        );
    }

    #[test]
    fn a_config_file_reads_the_environment_it_is_given() {
        // The words read the environment given: `~` is its home, `$X` its variable.
        let r = config_to_requests_in("option set -g @h ~/x$X", &Env).unwrap();
        assert!(format!("{r:?}").contains("/home/n/xex"), "{r:?}");
    }

    #[test]
    fn a_command_line_splits_at_semicolon_words() {
        assert_eq!(
            split_commands(&w(&["a", "b;", "c", ";", "d\\;", "e"])),
            [w(&["a", "b"]), w(&["c"]), w(&["d;", "e"])]
        );
    }

    #[test]
    fn escape_as_args_escape() {
        for (word, quoted) in [
            ("plain", "plain"),
            ("", "''"),
            ("a b", "\"a b\""),
            ("say \"hi\"", "\"say \\\"hi\\\"\""),
            ("say\"hi", "'say\"hi'"),
            (";", "\\;"),
            ("~", "\\~"),
            ("~/x", "\\~/x"),
            ("$HOME/x y", "\"\\$HOME/x y\""),
            ("tab\there", "tab\\there"),
            ("a\\b", "a\\\\b"),
            ("é", "é"),
            ("#{pane_id}", "\"#{pane_id}\""),
        ] {
            assert_eq!(escape(word), quoted, "{word:?}");
        }
    }

    #[test]
    fn requests_through_the_language() {
        let r = text_to_requests("tab next ; tab previous", &Input::default(), &Env).unwrap();
        assert_eq!(r.len(), 2);
        assert_eq!(request_command(&r[0].0), "tab next");
        let e = text_to_requests(
            "nosuch thing",
            &Input {
                file: Some("c".into()),
                line: 1,
            },
            &Env,
        )
        .unwrap_err();
        assert!(e.starts_with("c:1: unknown command"), "{e}");
        // An alias's commands, the rest of the words on the last.
        let r = text_to_requests("two", &Input::default(), &Env).unwrap();
        assert_eq!(
            r.iter()
                .map(|(r, _)| request_command(r))
                .collect::<Vec<_>>(),
            ["tab next", "tab previous"]
        );
    }

    #[test]
    fn a_key_bind_chain_is_a_batch() {
        // From the shell `\;` reaches the server as the word `\;`: not the command line's end.
        let r = words_to_requests(&w(&[
            "key", "bind", "-T", "root", "x", "tab", "next", r"\;", "tab", "previous",
        ]))
        .unwrap();
        assert_eq!(r.len(), 1);
        let Request::KeyBind(kb) = &r[0] else {
            panic!("{r:?}")
        };
        assert_eq!(kb.key, "x");
        assert_eq!(kb.key_table.as_deref(), Some("root"));
        let Some(at_language::action::Action::Request(b)) =
            kb.action.as_ref().and_then(|a| a.action.as_ref())
        else {
            panic!()
        };
        let Some(Request::Batch(batch)) = &b.request else {
            panic!("{b:?}")
        };
        assert_eq!(batch.requests.len(), 2);
        // One command stays one request.
        let r = words_to_requests(&w(&["key", "bind", "y", "tab", "next"])).unwrap();
        let Request::KeyBind(kb) = &r[0] else {
            panic!()
        };
        assert!(matches!(
            kb.action.as_ref().and_then(|a| a.action.as_ref()),
            Some(at_language::action::Action::Request(r)) if matches!(r.request, Some(Request::TabNext(_)))
        ));
        // At the top level `;` ends the command.
        assert_eq!(
            words_to_requests(&w(&["tab", "next", ";", "tab", "previous"]))
                .unwrap()
                .len(),
            2
        );
    }

    /// conf-crlf.sh's cases, as far as parsing reads them (its %if blocks are not the
    /// world's config): LF and CRLF give the same values, a bare CR is data, and an error
    /// names its physical line.
    #[test]
    fn conf_crlf_cases() {
        // The file's lines as conf-crlf.sh writes them.
        let lines = [
            r"option set -g @plain before\",
            r"after",
            r#"option set -g @double "double\"#,
            r#"quoted""#,
            r"option set -g @single 'single\",
            r"quoted'",
            r"option set -g @even two\\",
            r"option set -g @next next",
            r"# This comment continues\",
            r"option set -g @hidden should-not-be-set",
            r"option set -g @home ~",
            r"option set -g @home-sub ~/sub",
        ];
        let lf: String = lines.iter().map(|l| format!("{l}\n")).collect();
        let crlf: String = lines.iter().map(|l| format!("{l}\r\n")).collect();
        let lf = lf.as_str();
        let values = |text: &str| -> Vec<(String, String)> {
            parse_commands(
                text,
                &Input {
                    file: None,
                    line: 1,
                },
                &Env,
            )
            .unwrap()
            .into_iter()
            .map(|c| {
                (
                    c.words[3].clone(),
                    c.words.get(4).cloned().unwrap_or_default(),
                )
            })
            .collect()
        };
        let want: Vec<(String, String)> = [
            ("@plain", "beforeafter"),
            ("@double", "doublequoted"),
            ("@single", "singlequoted"),
            ("@even", "two\\"),
            ("@next", "next"),
            ("@home", "/home/n"),
            ("@home-sub", "/home/n/sub"),
        ]
        .iter()
        .map(|(a, b)| (a.to_string(), b.to_string()))
        .collect();
        assert_eq!(values(lf), want);
        assert_eq!(values(&crlf), want);

        // printf's text in conf-crlf.sh: a raw CR, the escape \r, a backslash before a raw
        // CR, and a dollar before that.
        let bare = [
            "option set -g @raw \"left\rright\"",
            r#"option set -g @escaped "left\rright""#,
            "option set -g @bare \"left\\\rright\"",
            "option set -g @dollar \"$\\\rX\"",
            r#"option set -g @dollar-expected "$\rX""#,
        ]
        .map(|l| format!("{l}\n"))
        .concat();
        let bare = bare.as_str();
        let v = values(bare);
        assert_eq!(v[0].1, "left\rright");
        assert_eq!(v[1].1, v[0].1);
        assert_eq!(v[2].1, v[0].1);
        assert_eq!(v[3].1, v[4].1);
        assert_eq!(v[3].1, "$\rX");

        let bad = "option set -g @valid before\\\r\nafter\r\nno-such-command\r\n";
        let input = Input {
            file: Some("bad.conf".into()),
            line: 1,
        };
        let e = text_to_requests(bad, &input, &Env).unwrap_err();
        assert!(e.starts_with("bad.conf:3:"), "{e}");
    }
}
