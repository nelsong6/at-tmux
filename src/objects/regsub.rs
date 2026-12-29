//! Regular expression substitution (regsub.c): every match of `pattern` in `text` replaced by
//! `with`, where `\0` to `\9` stand for the match's groups. Formats use it for `#{s/x/y/:...}`.
//!
//! The C compiled with POSIX extended regular expressions; this uses the regex crate, whose
//! syntax is a superset for the patterns formats use. One stated difference: after an empty
//! match the C stepped on one byte, which split a UTF-8 character; this steps one character.

use regex::{Regex, RegexBuilder};

/// What `with` turns a match into: `\N` is group N's text when the group matched something,
/// any other `\x` is `x`, and a trailing `\` is dropped (regsub_expand).
fn expand(out: &mut String, with: &str, caps: &regex::Captures<'_>) {
    let mut chars = with.chars();
    while let Some(c) = chars.next() {
        if c != '\\' {
            out.push(c);
            continue;
        }
        match chars.next() {
            Some(d @ '0'..='9') => {
                let i = d as usize - '0' as usize;
                match caps.get(i) {
                    Some(m) if !m.as_str().is_empty() => out.push_str(m.as_str()),
                    _ => out.push(d),
                }
            }
            Some(other) => out.push(other),
            // C wrote the terminating NUL and stopped.
            None => break,
        }
    }
}

/// Replaces each match of `pattern` in `text` (regsub). None if the pattern doesn't compile.
/// `icase` is REG_ICASE.
pub fn regsub(pattern: &str, with: &str, text: &str, icase: bool) -> Option<String> {
    if text.is_empty() {
        return Some(String::new());
    }
    let re: Regex = RegexBuilder::new(pattern)
        .case_insensitive(icase)
        .build()
        .ok()?;

    let mut buf = String::new();
    let end = text.len();
    let mut start = 0usize;
    let mut last = 0usize;
    let mut empty = false;

    while start <= end {
        // The C matched against text + start, so anchors see `start` as the beginning.
        let rest = &text[start..];
        let caps = match re.captures(rest) {
            Some(c) => c,
            None => {
                buf.push_str(&text[start..end]);
                break;
            }
        };
        let m0 = caps.get(0).expect("group 0 always matches");
        let (so, eo) = (m0.start(), m0.end());

        // The text since the last match.
        buf.push_str(&text[last..start + so]);

        // After an empty match, a later or non-empty one is expanded; an empty one at the
        // same place steps on one character first.
        if empty || start + so != last || so != eo {
            expand(&mut buf, with, &caps);
            last = start + eo;
            start += eo;
            empty = false;
        } else {
            last = start + eo;
            let step = text[start + eo..].chars().next().map_or(1, char::len_utf8);
            start += eo + step;
            empty = true;
        }

        // Anchored to the start: one replacement, then the rest as it is.
        if pattern.starts_with('^') {
            if start <= end {
                buf.push_str(&text[start..end]);
            }
            break;
        }
    }
    Some(buf)
}

#[cfg(test)]
mod tests {
    use super::regsub;

    #[test]
    fn replaces_every_match() {
        assert_eq!(regsub("a", "b", "banana", false).unwrap(), "bbnbnb");
    }

    #[test]
    fn groups_expand() {
        assert_eq!(regsub("(x)(y)", r"\2\1", "axyb", false).unwrap(), "ayxb");
        // A group that matched nothing leaves its digit.
        assert_eq!(regsub("a(z?)", r"[\1]", "ab", false).unwrap(), "[1]b");
    }

    #[test]
    fn anchored_replaces_once() {
        assert_eq!(regsub("^a", "X", "aaa", false).unwrap(), "Xaa");
    }

    #[test]
    fn empty_text_and_bad_pattern() {
        assert_eq!(regsub("a", "b", "", false).unwrap(), "");
        assert!(regsub("(", "b", "abc", false).is_none());
    }

    #[test]
    fn case_folds() {
        assert_eq!(regsub("A", "-", "aAb", true).unwrap(), "--b");
    }

    #[test]
    fn empty_matches_step_on() {
        // As the C traces: the first empty match steps on, every later one is expanded.
        assert_eq!(regsub("x*", "-", "abc", false).unwrap(), "a-b-c-");
    }
}
