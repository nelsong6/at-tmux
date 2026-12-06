//! The built-in terminfo (win32-terminfo.c): xterm-256color's capabilities and tparm, compiled
//! in instead of ncurses, on every OS, so no machine needs a terminfo database. The mirror's
//! escape-code client (S9, tty-term.c) reads it.

/// A capability's value.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Value {
    String(&'static str),
    Number(i32),
    Flag(bool),
}

/// The table, in the C's order (tty_term_read_list reads it in order).
pub static TABLE: &[(&str, Value)] = &[
    // Boolean capabilities.
    ("am", Value::Flag(true)),
    ("bce", Value::Flag(true)),
    ("AX", Value::Flag(true)),
    ("hs", Value::Flag(false)),
    ("mir", Value::Flag(true)),
    ("xenl", Value::Flag(true)),
    // Numeric capabilities.
    ("colors", Value::Number(256)),
    ("cols", Value::Number(80)),
    ("lines", Value::Number(24)),
    ("pairs", Value::Number(32767)),
    // Cursor movement.
    ("cup", Value::String("\x1b[%i%p1%d;%p2%dH")),
    ("cub1", Value::String("\x08")),
    ("cub", Value::String("\x1b[%p1%dD")),
    ("cud1", Value::String("\x0a")),
    ("cud", Value::String("\x1b[%p1%dB")),
    ("cuf1", Value::String("\x1b[C")),
    ("cuf", Value::String("\x1b[%p1%dC")),
    ("cuu1", Value::String("\x1b[A")),
    ("cuu", Value::String("\x1b[%p1%dA")),
    ("home", Value::String("\x1b[H")),
    ("hpa", Value::String("\x1b[%i%p1%dG")),
    // Scrolling.
    ("csr", Value::String("\x1b[%i%p1%d;%p2%dr")),
    ("indn", Value::String("\x1b[%p1%dS")),
    ("ind", Value::String("\x0a")),
    ("ri", Value::String("\x1bM")),
    ("rin", Value::String("\x1b[%p1%dT")),
    // Editing.
    ("clear", Value::String("\x1b[H\x1b[2J")),
    ("ed", Value::String("\x1b[J")),
    ("el", Value::String("\x1b[K")),
    ("el1", Value::String("\x1b[1K")),
    ("ech", Value::String("\x1b[%p1%dX")),
    ("dch1", Value::String("\x1b[P")),
    ("dch", Value::String("\x1b[%p1%dP")),
    ("dl1", Value::String("\x1b[M")),
    ("dl", Value::String("\x1b[%p1%dM")),
    ("ich", Value::String("\x1b[%p1%d@")),
    ("il1", Value::String("\x1b[L")),
    ("il", Value::String("\x1b[%p1%dL")),
    // Attributes.
    ("bold", Value::String("\x1b[1m")),
    ("dim", Value::String("\x1b[2m")),
    ("sitm", Value::String("\x1b[3m")),
    ("smul", Value::String("\x1b[4m")),
    ("blink", Value::String("\x1b[5m")),
    ("rev", Value::String("\x1b[7m")),
    ("invis", Value::String("\x1b[8m")),
    ("smxx", Value::String("\x1b[9m")),
    ("sgr0", Value::String("\x1b(B\x1b[m")),
    ("ritm", Value::String("\x1b[23m")),
    ("rmul", Value::String("\x1b[24m")),
    ("rmxx", Value::String("\x1b[29m")),
    // Colours.
    (
        "setaf",
        Value::String("\x1b[%?%p1%{8}%<%t3%p1%d%e%p1%{16}%<%t9%p1%{8}%-%d%e38;5;%p1%d%;m"),
    ),
    (
        "setab",
        Value::String("\x1b[%?%p1%{8}%<%t4%p1%d%e%p1%{16}%<%t10%p1%{8}%-%d%e48;5;%p1%d%;m"),
    ),
    ("op", Value::String("\x1b[39;49m")),
    // Cursor visibility.
    ("civis", Value::String("\x1b[?25l")),
    ("cnorm", Value::String("\x1b[?12l\x1b[?25h")),
    ("cvvis", Value::String("\x1b[?12;25h")),
    // Alternate screen.
    ("smcup", Value::String("\x1b[?1049h\x1b[22;0;0t")),
    ("rmcup", Value::String("\x1b[?1049l\x1b[23;0;0t")),
    // Keypad.
    ("smkx", Value::String("\x1b[?1h\x1b=")),
    ("rmkx", Value::String("\x1b[?1l\x1b>")),
    // Tabs.
    ("ht", Value::String("\x09")),
    ("tbc", Value::String("\x1b[3g")),
    ("hts", Value::String("\x1bH")),
    // Bell.
    ("bel", Value::String("\x07")),
    // Misc.
    ("cr", Value::String("\x0d")),
    ("E3", Value::String("\x1b[3J")),
    ("enacs", Value::String("")),
    ("smacs", Value::String("\x1b(0")),
    ("rmacs", Value::String("\x1b(B")),
    // ACS characters (box drawing).
    (
        "acsc",
        Value::String("``aaffggiijjkkllmmnnooppqqrrssttuuvvwwxxyyzz{{||}}~~"),
    ),
    // Status line.
    ("tsl", Value::String("\x1b]0;")),
    ("fsl", Value::String("\x07")),
    // Key codes.
    ("kcub1", Value::String("\x1bOD")),
    ("kcuf1", Value::String("\x1bOC")),
    ("kcuu1", Value::String("\x1bOA")),
    ("kcud1", Value::String("\x1bOB")),
    ("kbs", Value::String("\x7f")),
    ("kdch1", Value::String("\x1b[3~")),
    ("khome", Value::String("\x1bOH")),
    ("kend", Value::String("\x1bOF")),
    ("kpp", Value::String("\x1b[5~")),
    ("knp", Value::String("\x1b[6~")),
    ("kich1", Value::String("\x1b[2~")),
    ("kcbt", Value::String("\x1b[Z")),
    ("kf1", Value::String("\x1bOP")),
    ("kf2", Value::String("\x1bOQ")),
    ("kf3", Value::String("\x1bOR")),
    ("kf4", Value::String("\x1bOS")),
    ("kf5", Value::String("\x1b[15~")),
    ("kf6", Value::String("\x1b[17~")),
    ("kf7", Value::String("\x1b[18~")),
    ("kf8", Value::String("\x1b[19~")),
    ("kf9", Value::String("\x1b[20~")),
    ("kf10", Value::String("\x1b[21~")),
    ("kf11", Value::String("\x1b[23~")),
    ("kf12", Value::String("\x1b[24~")),
    // Mouse; tty_update_mode() enables mouse reporting only if this is set.
    ("kmous", Value::String("\x1b[<")),
    // Bracketed paste.
    ("Enbp", Value::String("\x1b[?2004h")),
    ("Dsbp", Value::String("\x1b[?2004l")),
    // Extended key sequences (modifiers).
    ("Eneks", Value::String("\x1b[>4;1m")),
    ("Dseks", Value::String("\x1b[>4;0m")),
    // Focus events.
    ("Enfcs", Value::String("\x1b[?1004h")),
    ("Dsfcs", Value::String("\x1b[?1004l")),
    // Cursor style (DECSCUSR).
    ("Cs", Value::String("\x1b[%p1%d q")),
    ("Cr", Value::String("\x1b[2 q")),
    // Hyperlinks.
    ("Hls", Value::String("\x1b]8;%p1%s;%p2%s\x1b\\")),
];

/// A capability by name (win32_terminfo_find).
pub fn find(name: &str) -> Option<Value> {
    TABLE.iter().find(|(n, _)| *n == name).map(|(_, v)| *v)
}

/// The capabilities as tty_term_read_list made them for every terminal name: "name=value",
/// numbers and flags in decimal. The built-in table is the same whatever `term` is.
pub fn capabilities(term: &str) -> Option<Vec<(String, String)>> {
    let _ = term;
    Some(
        TABLE
            .iter()
            .map(|(name, value)| {
                let v = match value {
                    Value::String(s) => (*s).to_owned(),
                    Value::Number(n) => n.to_string(),
                    Value::Flag(f) => (*f as i32).to_string(),
                };
                ((*name).to_owned(), v)
            })
            .collect(),
    )
}

/// One tparm argument: a number, or a string (Hls's two, %s).
#[derive(Clone, Copy, Debug)]
pub enum Param<'a> {
    Int(i64),
    Str(&'a str),
}

#[derive(Clone, Copy)]
enum Slot<'a> {
    Int(i64),
    Str(&'a str),
}

impl Slot<'_> {
    fn int(self) -> i64 {
        match self {
            Slot::Int(n) => n,
            Slot::Str(_) => 0,
        }
    }
}

const STACK_SIZE: usize = 32;
const BUF_SIZE: usize = 4096;

/// Expands a parameterised capability (tparm): %p1-%p9, %d, %c, %s, %{nn}, %i, %%, + - * /,
/// < > =, !, and %? %t %e %; conditionals. A parameter not given is 0; an unknown sequence is
/// written as it is; the output stops short of the C's 4096-byte buffer as the C's did.
pub fn tparm(cap: &str, params: &[Param]) -> Vec<u8> {
    let mut p: [Slot; 9] = [Slot::Int(0); 9];
    for (i, a) in params.iter().take(9).enumerate() {
        p[i] = match *a {
            Param::Int(n) => Slot::Int(n),
            Param::Str(s) => Slot::Str(s),
        };
    }
    let s = cap.as_bytes();
    let mut out: Vec<u8> = Vec::new();
    let mut stack: Vec<Slot> = Vec::with_capacity(STACK_SIZE);
    let pop = |stack: &mut Vec<Slot>| stack.pop().map_or(0, Slot::int);
    let mut i = 0;
    while i < s.len() && out.len() < BUF_SIZE - 16 {
        if s[i] != b'%' {
            out.push(s[i]);
            i += 1;
            continue;
        }
        i += 1;
        if i >= s.len() {
            break;
        }
        match s[i] {
            b'%' => out.push(b'%'),
            b'p' => {
                i += 1;
                if i < s.len() && (b'1'..=b'9').contains(&s[i]) && stack.len() < STACK_SIZE {
                    stack.push(p[(s[i] - b'1') as usize]);
                }
            }
            b'd' => {
                let n = pop(&mut stack) as i32;
                out.extend_from_slice(n.to_string().as_bytes());
            }
            b'c' => out.push(pop(&mut stack) as u8),
            b's' => {
                if let Some(Slot::Str(v)) = stack.pop() {
                    for b in v.bytes() {
                        if out.len() >= BUF_SIZE - 1 {
                            break;
                        }
                        out.push(b);
                    }
                }
            }
            b'{' => {
                let mut j = i + 1;
                let mut n: i64 = 0;
                while j < s.len() && s[j].is_ascii_digit() {
                    n = n * 10 + (s[j] - b'0') as i64;
                    j += 1;
                }
                if j < s.len() && s[j] == b'}' {
                    if stack.len() < STACK_SIZE {
                        stack.push(Slot::Int(n));
                    }
                    i = j;
                } else {
                    // Malformed: what follows the { is read as text.
                    i = j - 1;
                }
            }
            b'i' => {
                p[0] = Slot::Int(p[0].int() + 1);
                p[1] = Slot::Int(p[1].int() + 1);
            }
            op @ (b'+' | b'-' | b'*' | b'/' | b'<' | b'>' | b'=') => {
                if stack.len() >= 2 {
                    let b = stack.pop().unwrap().int();
                    let a = stack.pop().unwrap().int();
                    stack.push(Slot::Int(match op {
                        b'+' => a.wrapping_add(b),
                        b'-' => a.wrapping_sub(b),
                        b'*' => a.wrapping_mul(b),
                        b'/' if b != 0 => a / b,
                        b'/' => a,
                        b'<' => (a < b) as i64,
                        b'>' => (a > b) as i64,
                        _ => (a == b) as i64,
                    }));
                }
            }
            b'!' => {
                if let Some(top) = stack.pop() {
                    stack.push(Slot::Int((top.int() == 0) as i64));
                }
            }
            b'?' | b';' => {}
            b't' => {
                if pop(&mut stack) as i32 == 0 {
                    i = skip(s, i, true);
                }
            }
            b'e' => i = skip(s, i, false),
            other => {
                out.push(b'%');
                if out.len() < BUF_SIZE - 1 {
                    out.push(other);
                }
            }
        }
        i += 1;
    }
    out
}

/// From the 't' or 'e' at `i`, the index of the matching %e (when `to_else`) or %; at this
/// depth, on its letter; at the end of the string, the last byte (the C's `p--`).
fn skip(s: &[u8], mut i: usize, to_else: bool) -> usize {
    let mut depth = 0;
    loop {
        i += 1;
        if i >= s.len() {
            return s.len() - 1;
        }
        if s[i] != b'%' {
            continue;
        }
        i += 1;
        if i >= s.len() {
            return s.len() - 1;
        }
        match s[i] {
            b'?' => depth += 1,
            b';' if depth == 0 => return i,
            b';' => depth -= 1,
            b'e' if to_else && depth == 0 => return i,
            _ => {}
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn tp(cap: &str, params: &[Param]) -> String {
        String::from_utf8(tparm(cap, params)).unwrap()
    }

    #[test]
    fn cursor_moves_are_one_based() {
        let cup = match find("cup") {
            Some(Value::String(s)) => s,
            _ => panic!(),
        };
        assert_eq!(tp(cup, &[Param::Int(4), Param::Int(9)]), "\x1b[5;10H");
        assert_eq!(tp("\x1b[%p1%dD", &[Param::Int(3)]), "\x1b[3D");
    }

    #[test]
    fn colours_choose_their_form() {
        let setaf = match find("setaf") {
            Some(Value::String(s)) => s,
            _ => panic!(),
        };
        assert_eq!(tp(setaf, &[Param::Int(1)]), "\x1b[31m");
        assert_eq!(tp(setaf, &[Param::Int(9)]), "\x1b[91m");
        assert_eq!(tp(setaf, &[Param::Int(200)]), "\x1b[38;5;200m");
        let setab = match find("setab") {
            Some(Value::String(s)) => s,
            _ => panic!(),
        };
        assert_eq!(tp(setab, &[Param::Int(7)]), "\x1b[47m");
        assert_eq!(tp(setab, &[Param::Int(15)]), "\x1b[107m");
        assert_eq!(tp(setab, &[Param::Int(16)]), "\x1b[48;5;16m");
    }

    #[test]
    fn strings_and_literals() {
        assert_eq!(
            tp("\x1b]8;%p1%s;%p2%s\x1b\\", &[Param::Str("id=1"), Param::Str("https://x")]),
            "\x1b]8;id=1;https://x\x1b\\"
        );
        assert_eq!(tp("100%%", &[]), "100%");
        assert_eq!(tp("%p1%c", &[Param::Int(65)]), "A");
        assert_eq!(tp("a%zb", &[]), "a%zb");
        assert_eq!(tp("%p1%!%d", &[Param::Int(0)]), "1");
        assert_eq!(tp("%{12}%{5}%-%d", &[]), "7");
        assert_eq!(tp("%{12}%{0}%/%d", &[]), "12");
        assert_eq!(tp("%p1%d", &[]), "0");
    }

    #[test]
    fn nested_conditionals() {
        let cap = "%?%p1%t%?%p2%tA%eB%;%eC%;";
        assert_eq!(tp(cap, &[Param::Int(1), Param::Int(1)]), "A");
        assert_eq!(tp(cap, &[Param::Int(1), Param::Int(0)]), "B");
        assert_eq!(tp(cap, &[Param::Int(0), Param::Int(1)]), "C");
    }

    #[test]
    fn capabilities_as_the_list_reads_them() {
        let caps = capabilities("xterm-256color").unwrap();
        assert_eq!(caps.len(), TABLE.len());
        assert_eq!(caps[0], ("am".to_owned(), "1".to_owned()));
        assert!(caps.contains(&("hs".to_owned(), "0".to_owned())));
        assert!(caps.contains(&("colors".to_owned(), "256".to_owned())));
        assert!(caps.contains(&("enacs".to_owned(), String::new())));
        assert_eq!(find("Cr"), Some(Value::String("\x1b[2 q")));
        assert_eq!(find("nope"), None);
    }
}
