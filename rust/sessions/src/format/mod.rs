//! Formats (S4): format.c and format-draw.c, kept for what draws (the status bars, a tab's
//! name, `message show`, `-F` on list commands), never for logic in a binding.

pub mod draw;

/// A field a piece registers (format_register): its value from the core and the context.
pub type FormatCallback = fn(&crate::Core, &Context) -> Option<String>;

/// What a format is expanded against (format_create's client, session, tab, pane).
#[derive(Default, Clone, Copy)]
pub struct Context {
    pub client: Option<crate::ids::ClientId>,
    pub session: Option<crate::ids::SessionId>,
    pub tab: Option<crate::ids::TabId>,
    pub pane: Option<crate::ids::PaneId>,
}

pub fn expand(core: &crate::Core, ctx: &Context, template: &str) -> String {
    todo!("S4: format_expand")
}

/// A format variable's old name as this build names it (format_old_variable; ORD-23): an
/// option or hook renamed since, by the table of old option names; or a variable whose words,
/// split at _, have window for tab (window_name, session_windows), or None if it is neither. A
/// user option is its own name.
fn old_variable(word: &str) -> Option<String> {
    if word.starts_with('@') {
        return None;
    }
    if let Some((_, to)) = crate::options::OLD_NAMES.iter().find(|(from, _)| *from == word) {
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
