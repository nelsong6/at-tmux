//! What a program's words say about it (started.c's second half, the move's): a file's folder
//! and name, the role a program runs, whether a pane's one command line is a role started as
//! its own process, and the words a pane runs as a program's.

/// Where the file name starts in `path`, after its last `/` or `\` (roles_file_base).
pub fn file_base(path: &str) -> &str {
    match path.rfind(['/', '\\']) {
        Some(i) => &path[i + 1..],
        None => path,
    }
}

/// The folder of `path`, or None for a bare name (roles_file_folder).
pub fn file_folder(path: &str) -> Option<String> {
    path.rfind(['/', '\\']).map(|i| path[..i].to_string())
}

/// `name` without a trailing `.exe` in any case.
fn strip_exe(name: &str) -> &str {
    let n = name.len();
    if n > 4 && name.is_char_boundary(n - 4) && name[n - 4..].eq_ignore_ascii_case(".exe") {
        &name[..n - 4]
    } else {
        name
    }
}

/// A file's name without `.exe`, lower-cased on Windows (roles_file_stem).
pub fn file_stem(path: &str) -> String {
    let stem = strip_exe(file_base(path));
    if cfg!(windows) {
        stem.to_ascii_lowercase()
    } else {
        stem.to_string()
    }
}

/// The file name of `path` without `.exe`, as it is (started_base). Unlike [`file_stem`] it
/// keeps its case and strips `.exe` even from a name that is only `.exe`.
pub fn base(path: &str) -> String {
    let b = file_base(path);
    match b.rfind('.') {
        Some(i) if b[i..].eq_ignore_ascii_case(".exe") => b[..i].to_string(),
        _ => b.to_string(),
    }
}

/// Whether `path` is the world's own file (ordos, ordos.exe), in any folder.
pub fn is_world_file(path: &str) -> bool {
    base(path).eq_ignore_ascii_case("ordos")
}

/// The role a start is, as a file name (started_role_name): with `role`, argv[1] (argv[0] is
/// the world's file); otherwise the program's own name. Only letters, digits, `-`, `_` and
/// `.` are kept, the rest each `_`; nothing, or a name starting with `.`, is `program`.
pub fn role_name(argv: &[String], role: bool) -> String {
    let name = if role && argv.len() > 1 {
        argv[1].clone()
    } else {
        base(argv.first().map_or("program", |s| s.as_str()))
    };
    // Byte by byte as the C's: each byte of a multi-byte character is one `_`.
    let name: String = name
        .bytes()
        .map(|b| {
            if b.is_ascii_alphanumeric() || b == b'-' || b == b'_' || b == b'.' {
                b as char
            } else {
                '_'
            }
        })
        .collect();
    if name.is_empty() || name.starts_with('.') {
        "program".to_string()
    } else {
        name
    }
}

/// One command line as words: spaces and tabs separate, double quotes group and are dropped
/// (roles_split_line).
pub fn split_line(line: &str) -> Vec<String> {
    let mut words = Vec::new();
    let mut chars = line.chars().peekable();
    loop {
        while matches!(chars.peek(), Some(' ' | '\t')) {
            chars.next();
        }
        if chars.peek().is_none() {
            return words;
        }
        let mut word = String::new();
        let mut quoted = false;
        while let Some(&c) = chars.peek() {
            if !quoted && (c == ' ' || c == '\t') {
                break;
            }
            if c == '"' {
                quoted = !quoted;
            } else {
                word.push(c);
            }
            chars.next();
        }
        words.push(word);
    }
}

/// What a pane's shell reads in a command line beyond spaces and double quotes: cmd.exe's on
/// Windows, sh's elsewhere (ROLES_SHELL_SYNTAX).
pub const SHELL_SYNTAX: &str = if cfg!(windows) {
    "&|<>^%()!\r\n"
} else {
    "&|<>;()$`\\'*?[]{}~#!\r\n"
};

/// The role a program's words run, if it is one of the world's, with the folder its file is
/// in (roles_role_of): its file is `ordos[.exe]` by a full path and its first argument the
/// role, or a name linked to ordos in a build folder (`kb.exe`). A bare name, or a command (an
/// argument starting with `-`, or none), is no role.
pub fn role_of(argv: &[String]) -> Option<(String, String)> {
    let first = argv.first()?;
    let folder = file_folder(first)?;
    let stem = file_stem(first);
    if stem != "ordos" {
        return Some((stem, folder));
    }
    match argv.get(1) {
        Some(role) if !role.is_empty() && !role.starts_with('-') => Some((role.clone(), folder)),
        _ => None,
    }
}

/// Whether a pane's one command line is a role of the world's, started as its own process
/// from its words rather than handed to the pane's shell (roles_role_line, TMUX-292): split
/// as the move splits it (balanced double quotes), it names a role, and it holds nothing the
/// shell reads (on Unix no assignment in its first word either). Then its words.
pub fn role_line(line: &str) -> Option<Vec<String>> {
    if line.matches('"').count() % 2 != 0 || line.contains(|c| SHELL_SYNTAX.contains(c)) {
        return None;
    }
    let words = split_line(line);
    if words.is_empty() || (cfg!(unix) && words[0].contains('=')) {
        return None;
    }
    role_of(&words)?;
    Some(words)
}

/// The words a pane runs, as a program's (roles_pane_words), from what the pane was given
/// (`words`) and, when it runs its shell, the shell's own words (`shell`). A pane's one word
/// is a command line, split; so is a command line followed only by empty words (the form the
/// program table's system windows were made with). A one-word line that reads as a role but
/// isn't a role line (it holds shell syntax) runs the shell, so its words are the shell's.
/// Otherwise its words as they are.
pub fn pane_words(words: &[String], shell: impl FnOnce() -> Option<Vec<String>>) -> Vec<String> {
    if words.is_empty() {
        return Vec::new();
    }
    let last = (1..words.len()).rev().find(|&i| !words[i].is_empty()).unwrap_or(0);
    if words.len() == 1 {
        if let Some(role) = role_line(&words[0]) {
            return role;
        }
    }
    if last == 0 {
        let split = split_line(&words[0]);
        if words.len() == 1 && role_of(&split).is_some() {
            return shell().unwrap_or_default();
        }
        return split;
    }
    words.iter().map(|w| program_word(w)).collect()
}

/// One of a pane's several words as its program reads it (roles_word). On Windows a tool's
/// words come quoted for the pane's command line, so each is read back as the C runtime reads
/// an argument: quotes group and go, a quote after an odd run of backslashes is one, and
/// backslashes before a quote are halved; a word with no quote is as it is. Read as given, a
/// quoted path named a file `ordos.exe"`, so the pane was no role and no move told it Moving
/// (ORD-68). Elsewhere the words are the argv itself.
fn program_word(word: &str) -> String {
    if !cfg!(windows) || !word.contains('"') {
        return word.to_string();
    }
    const SLASH: char = '\\';
    let mut out = String::with_capacity(word.len());
    let mut chars = word.chars().peekable();
    loop {
        let mut slashes = 0;
        while chars.peek() == Some(&SLASH) {
            slashes += 1;
            chars.next();
        }
        match chars.next() {
            Some('"') => {
                out.extend(std::iter::repeat_n(SLASH, slashes / 2));
                if slashes % 2 != 0 {
                    out.push('"');
                }
            }
            Some(c) => {
                out.extend(std::iter::repeat_n(SLASH, slashes));
                out.push(c);
            }
            None => {
                out.extend(std::iter::repeat_n(SLASH, slashes));
                break;
            }
        }
    }
    out
}

/// One argument of a Windows command line as Go's EscapeArg writes it (at_escape_arg): quoted
/// if it holds a space or tab, a quote escaped, backslashes doubled only before a quote; an
/// empty one is `""`.
pub fn escape_arg(s: &str) -> String {
    if s.is_empty() {
        return "\"\"".to_string();
    }
    let escape = s.contains(['"', '\\']);
    let space = s.contains([' ', '\t']);
    if !escape && !space {
        return s.to_string();
    }
    let mut out = String::new();
    if space {
        out.push('"');
    }
    let mut slashes = 0usize;
    for c in s.chars() {
        if c == '\\' {
            slashes += 1;
        } else if c == '"' {
            out.extend(std::iter::repeat_n('\\', slashes + 1));
            slashes = 0;
        } else {
            slashes = 0;
        }
        out.push(c);
    }
    if space {
        out.extend(std::iter::repeat_n('\\', slashes));
        out.push('"');
    }
    out
}

/// The words as one command line (the start's mark in its log): Windows quoting, else
/// space-joined (win32_argv_to_cmdline, words_join).
pub fn command_line(argv: &[String]) -> String {
    if cfg!(windows) {
        ordos_platform::process::quote_args(argv)
    } else {
        argv.join(" ")
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn w(words: &[&str]) -> Vec<String> {
        words.iter().map(|s| s.to_string()).collect()
    }

    /// A pane's words come quoted for its command line on Windows (a tool's, the move's
    /// respawn), and are read back as its program reads them (ORD-68).
    #[test]
    #[cfg(windows)]
    fn a_pane_from_a_folder_with_a_space_reads_as_its_program_does() {
        let given = w(&[r"C:\Program Files\at-home\ordos\current\ordos.exe", "tuimail", r#"a "b" c\"#, "plain"]);
        let quoted: Vec<String> = given.iter().map(|g| escape_arg(g)).collect();
        assert_eq!(quoted[0], r#""C:\Program Files\at-home\ordos\current\ordos.exe""#);
        assert_eq!(pane_words(&quoted, || None), given);
        assert_eq!(program_word(r#"x\\\"y"#), r#"x\"y"#);
        assert_eq!(program_word(r"C:\plain\path"), r"C:\plain\path");
    }

    #[test]
    fn folder_stem_and_base() {
        assert_eq!(file_folder(r"C:\b\ordos.exe").as_deref(), Some(r"C:\b"));
        assert_eq!(file_folder("/b/x/ordos").as_deref(), Some("/b/x"));
        assert_eq!(file_folder("kb"), None);
        assert_eq!(file_base(r"C:\b/x\Kb.EXE"), "Kb.EXE");
        assert_eq!(base(r"C:\b\Kb.EXE"), "Kb");
        assert_eq!(base(".exe"), "");
        assert_eq!(file_stem(".exe"), ".exe");
        if cfg!(windows) {
            assert_eq!(file_stem(r"C:\b\Kb.EXE"), "kb");
        }
        assert!(is_world_file(r"D:\x\ORDOS.exe"));
        assert!(!is_world_file(r"D:\x\ordos2.exe"));
    }

    #[test]
    fn a_role_name_names_a_file() {
        assert_eq!(role_name(&w(&[r"C:\b\ordos.exe", "at-claude", "x"]), true), "at-claude");
        assert_eq!(role_name(&w(&[r"C:\b\fzt-automate.exe"]), false), "fzt-automate");
        assert_eq!(role_name(&w(&["a b/c:d"]), false), "c_d");
        assert_eq!(role_name(&w(&[r"C:\b\ordos.exe", "../x"]), true), "program");
        assert_eq!(role_name(&w(&[r"C:\b\ordos.exe", "é"]), true), "__");
        assert_eq!(role_name(&[], false), "program");
    }

    #[test]
    fn a_line_splits_on_spaces_and_groups_by_quotes() {
        assert_eq!(split_line("  a \"b c\"d\te  "), w(&["a", "b cd", "e"]));
        assert_eq!(split_line(""), Vec::<String>::new());
        assert_eq!(split_line("\"\""), w(&[""]));
    }

    #[test]
    fn the_role_of_a_programs_words() {
        assert_eq!(
            role_of(&w(&[r"C:\b\ordos.exe", "feed", "view"])),
            Some(("feed".into(), r"C:\b".into()))
        );
        assert_eq!(role_of(&w(&["/b/kb"])), Some(("kb".into(), "/b".into())));
        assert_eq!(role_of(&w(&["kb"])), None);
        assert_eq!(role_of(&w(&["/b/ordos", "-L"])), None);
        assert_eq!(role_of(&w(&["/b/ordos", ""])), None);
        assert_eq!(role_of(&w(&["/b/ordos"])), None);
    }

    #[test]
    fn a_role_line_holds_no_shell_syntax() {
        let line = if cfg!(windows) {
            r#""C:\b x\ordos.exe" at-claude --host"#
        } else {
            r#""/b x/ordos" at-claude --host"#
        };
        assert_eq!(role_line(line).unwrap()[1], "at-claude");
        assert_eq!(role_line(&format!("{line} \"")), None, "unbalanced");
        assert_eq!(role_line(&format!("{line} | more")), None);
        assert_eq!(role_line("kb x"), None, "a bare name is no role");
        if cfg!(unix) {
            assert_eq!(role_line("A=1 /b/kb"), None);
        }
    }

    #[test]
    fn a_panes_words() {
        let shell = || Some(w(&["sh"]));
        assert_eq!(pane_words(&w(&["/b/kb x"]), shell), w(&["/b/kb", "x"]));
        assert_eq!(pane_words(&w(&["/b/kb x", "", ""]), shell), w(&["/b/kb", "x"]));
        // A role line the shell must read is the shell's.
        let syntax = if cfg!(windows) { "/b/kb x & y" } else { "/b/kb x; y" };
        assert_eq!(pane_words(&w(&[syntax]), shell), w(&["sh"]));
        assert_eq!(pane_words(&w(&["/b/kb", "x"]), shell), w(&["/b/kb", "x"]));
        assert_eq!(pane_words(&w(&["top"]), shell), w(&["top"]));
        assert_eq!(pane_words(&[], shell), Vec::<String>::new());
    }

    #[test]
    fn an_argument_quoted_as_go_does() {
        assert_eq!(escape_arg(""), "\"\"");
        assert_eq!(escape_arg("plain"), "plain");
        assert_eq!(escape_arg(r"C:\x y\"), r#""C:\x y\\""#);
        assert_eq!(escape_arg(r#"a"b"#), r#"a\"b"#);
        assert_eq!(escape_arg(r#"a\"b"#), r#"a\\\"b"#);
        assert_eq!(escape_arg(r"a\b"), r"a\b");
    }
}
