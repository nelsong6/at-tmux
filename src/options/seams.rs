//! Every call options and formats make into another area, in one place: the C called these
//! directly (colour.c, key-string.c, cmd-parse.y, tmux.c, style.c, ...). Each says whose it
//! is; one still `todo!` is an area that hasn't landed on ord-45-rust yet, and is switched to
//! that area's function when it does.

use super::Commands;
use crate::keys::bindings::Action;

/// fatalx: the server can't go on.
pub fn fatal(text: &str) -> ! {
    crate::server::log::fatalx(text)
}

/// A key's name (S5: key_string_lookup_key).
pub fn key_name(key: u64) -> String {
    crate::keys::key_name(crate::keys::KeyCode(key))
}

/// A key by its name, or None for KEYC_UNKNOWN (S5: key_string_lookup_string).
pub fn key_from_name(name: &str) -> Option<u64> {
    crate::keys::key_from_name(name).map(|k| k.0)
}

/// A colour's name (S1: colour_tostring).
pub fn colour_to_string(colour: i32) -> String {
    crate::screen::colour::tostring(colour)
}

/// A colour from its name, or -1 (S1: colour_fromstring).
pub fn colour_from_string(name: &str) -> i32 {
    crate::screen::colour::fromstring(name)
}

/// A colour as RGB, or -1 if it has none (S1: colour_force_rgb).
pub fn colour_force_rgb(colour: i32) -> i32 {
    crate::screen::colour::force_rgb(colour)
}

/// Does a style parse (S1: style_parse over grid_default_cell)?
pub fn style_parses(text: &str) -> bool {
    crate::screen::style::style_parses(text)
}

/// Commands from text a person or config file gave (S5: cmd_parse_from_string, now words to
/// typed requests). Empty text is no commands, without asking the parser.
pub fn parse_commands(text: &str) -> Result<Commands, String> {
    if text.is_empty() {
        return Ok(Vec::new());
    }
    crate::command::parse::config_to_requests(text)
        .map(|requests| requests.into_iter().map(Action::Request).collect())
        .map_err(|(_, cause)| cause)
}

/// Commands as text, as `option show` prints them (S5: cmd_list_print): requests in their
/// words, a handler by its name, separated by " ; ".
pub fn commands_to_text(commands: &Commands) -> String {
    commands
        .iter()
        .map(|a| match a {
            Action::Request(r) => crate::command::parse::request_to_words(r).join(" "),
            Action::Handler(name) => name.to_string(),
            Action::Sequence(actions) => commands_to_text(actions),
        })
        .collect::<Vec<_>>()
        .join(" ; ")
}

/// The world's own option defaults (E1: at-defaults' at_options), by name or `name[i]`, as
/// text the option reads. Until the registry carries them (an interface asked of S0), none.
pub fn world_defaults(core: &crate::Core) -> &[(&'static str, &'static str)] {
    &core.registry.option_defaults
}

/// What options_push_changes did after a command set an option: each area that keeps
/// something worked out from an option works it out again, then the clients redraw (only what
/// draws outside panes, for an option only that reads). Whose each is:
/// - S8b: `@claude` (window_status_seen), status/status-interval (status timers), every
///   session's status cache; and the redraw.
/// - S3: user options and automatic-rename(-format) (each automatic name checked again),
///   fill-character, monitor-silence (alerts), pane-border-status and the scrollbar options
///   (layout_fix_panes), history-limit, recalculate_sizes.
/// - S1/S2: cursor-colour and cursor-style (each pane's default cursor), pane-colours
///   (palettes), codepoint-widths (the width cache), input-buffer-size.
/// - S6/S9: key-table, terminal-features/overrides, extended-keys, user-keys (each opened
///   terminal).
/// - The pieces: EVENT_OPTION_APPLIED.
/// A pane's screen takes the pane's `pane-hidden-text`, as the pane sees it (its own, its
/// tab's or the global one): the texts its rows hide (screen_hidden_text's options).
pub fn pane_hidden_text(core: &mut crate::Core, p: crate::ids::PaneId) {
    use super::{get_item, Place, Value};
    let texts: Vec<String> = match get_item(core, Place::Pane(p), "pane-hidden-text") {
        Some((_, o)) => match &o.value {
            Value::Array(a) => a
                .values()
                .filter_map(|v| match v {
                    Value::String(s) => Some(s.clone()),
                    _ => None,
                })
                .collect(),
            _ => Vec::new(),
        },
        None => Vec::new(),
    };
    if let Some(wp) = core.panes.get_mut(&p) {
        wp.base.hidden_text = texts;
    }
}

pub fn push_changes(core: &mut crate::Core, name: &str, outside_panes_only: bool) {
    use super::{get_item, get_number, Place, Value};
    use crate::objects::pane::{PANE_CHANGED, PANE_REDRAW, PANE_STYLECHANGED, PANE_THEMECHANGED};
    use crate::server::client::flags::{CLIENT_REDRAWBORDERS, CLIENT_REDRAWSTATUS};
    crate::log_debug!("options_push_changes: {name}");
    let panes: Vec<crate::ids::PaneId> = core.panes.keys().copied().collect();
    let tabs: Vec<crate::ids::TabId> = core.tabs.keys().copied().collect();
    let clients: Vec<crate::ids::ClientId> = core.clients.keys().copied().collect();

    if name == "@claude" {
        crate::objects::needs::window_status_seen(core);
    }
    // A window's automatic name is worked out again only when its active pane changed;
    // a user option the format reads, or the format itself, has every one checked
    // again (TMUX-231).
    if name.starts_with('@') || name == "automatic-rename" || name == "automatic-rename-format" {
        for t in &tabs {
            let Some(active) = core.tab(*t).and_then(|w| w.active) else {
                continue;
            };
            if get_number(core, Place::Tab(*t), "automatic-rename") != 0 {
                if let Some(wp) = core.panes.get_mut(&active) {
                    wp.flags |= PANE_CHANGED;
                }
            }
        }
    }
    if name == "cursor-colour" || name == "cursor-style" {
        for p in &panes {
            crate::objects::pane::default_cursor(core, *p);
        }
    }
    core.raise(crate::events::Event::OptionApplied {
        name: name.to_string(),
    });
    if name == "fill-character" {
        for t in &tabs {
            crate::objects::tab::set_fill_character(core, *t);
        }
    }
    if name == "key-table" {
        for c in &clients {
            crate::server::client::set_key_table(core, *c, None);
        }
    }
    if name == "terminal-features" || name == "terminal-overrides" {
        for c in &clients {
            tty_update_term(core, *c);
        }
    }
    if name == "extended-keys" {
        for c in &clients {
            tty_update_extended_keys(core, *c);
        }
    }
    if name == "user-keys" {
        for c in &clients {
            tty_keys_build(core, *c);
        }
    }
    if name == "status" || name == "status-interval" {
        crate::ui::status::timer_start_all(core);
    }
    if name == "monitor-silence" {
        crate::objects::alerts::reset_all(core);
    }
    if name == "tab-style" || name == "tab-active-style" {
        for wp in core.panes.values_mut() {
            wp.flags |= PANE_STYLECHANGED | PANE_THEMECHANGED;
        }
    }
    // The C's screen read the pane's options live (wp->base.hidden_text = wp->options); the
    // screen keeps the texts, so each pane takes them again, and is drawn again.
    if name == "pane-hidden-text" {
        for p in &panes {
            pane_hidden_text(core, *p);
            if let Some(wp) = core.panes.get_mut(p) {
                wp.flags |= PANE_REDRAW;
            }
        }
    }
    if name == "pane-colours" {
        for p in &panes {
            let items: Vec<(u32, i32)> = match get_item(core, Place::Pane(*p), "pane-colours") {
                Some((_, o)) => match &o.value {
                    Value::Array(a) => a
                        .iter()
                        .filter_map(|(i, v)| match v {
                            Value::Number(n) => Some((*i, *n as i32)),
                            _ => None,
                        })
                        .collect(),
                    _ => Vec::new(),
                },
                None => Vec::new(),
            };
            if let Some(wp) = core.panes.get_mut(p) {
                wp.palette.from_option(items);
            }
        }
    }
    if name == "pane-border-status"
        || name == "pane-scrollbars"
        || name == "pane-scrollbars-position"
    {
        for t in &tabs {
            crate::objects::layout::fix_panes(core, *t, None);
        }
    }
    if name == "pane-scrollbars-style" {
        for p in &panes {
            crate::objects::needs::pane_style_from_options(core, *p);
        }
        for t in &tabs {
            crate::objects::layout::fix_panes(core, *t, None);
        }
    }
    if name == "codepoint-widths" {
        let items: Vec<String> = match get_item(core, Place::Server, name) {
            Some((_, o)) => match &o.value {
                Value::Array(a) => a
                    .values()
                    .filter_map(|v| match v {
                        Value::String(s) => Some(s.clone()),
                        _ => None,
                    })
                    .collect(),
                _ => Vec::new(),
            },
            None => Vec::new(),
        };
        crate::screen::utf8::update_width_cache(&items);
    }
    if name == "input-buffer-size" {
        let n = get_number(core, Place::Server, name);
        input_set_buffer_size(n);
    }
    if name == "history-limit" {
        let sessions: Vec<crate::ids::SessionId> = core.sessions.keys().copied().collect();
        for s in sessions {
            crate::objects::session::update_history(core, s);
        }
    }
    let sessions: Vec<crate::ids::SessionId> = core.sessions.keys().copied().collect();
    for s in sessions {
        crate::ui::status::update_cache(core, s);
    }

    if outside_panes_only {
        // options_redraw_outside_panes: panes only where their styles changed, then the
        // status lines, and the borders for a border option or format border styles.
        for p in &panes {
            let changed = tty_window_pane_styles_changed(core, *p);
            if let Some(wp) = core.panes.get_mut(p) {
                if changed {
                    wp.flags |= PANE_REDRAW;
                }
                if !wp.modes.is_empty() {
                    wp.flags |= PANE_STYLECHANGED;
                }
            }
        }
        for c in &clients {
            let Some(s) = core.client(*c).and_then(|cl| cl.session) else {
                continue;
            };
            let tab = core.session(s).and_then(|x| x.current_tab());
            let borders = name.starts_with("pane-")
                || tab.is_some_and(|t| {
                    super::is_format(core, Place::Tab(t), "pane-border-style")
                        || super::is_format(core, Place::Tab(t), "pane-active-border-style")
                });
            if let Some(cl) = core.clients.get_mut(c) {
                cl.flags |= CLIENT_REDRAWSTATUS;
                if borders {
                    cl.flags |= CLIENT_REDRAWBORDERS;
                }
            }
        }
        return;
    }
    crate::objects::resize::recalculate_sizes(core);
    for c in &clients {
        if core.client(*c).is_some_and(|cl| cl.session.is_some()) {
            crate::server::fns::redraw_client(core, *c);
        }
    }
}

/// tty_update_term (S9: tty.c).
fn tty_update_term(core: &mut crate::Core, c: crate::ids::ClientId) {
    if core
        .client(c)
        .is_some_and(|cl| cl.tty.flags & crate::tty::flags::OPENED != 0)
    {
        crate::tty::life::update_term(core, c);
    }
}
/// tty_update_extended_keys (S9: tty.c).
fn tty_update_extended_keys(core: &mut crate::Core, c: crate::ids::ClientId) {
    if core
        .client(c)
        .is_some_and(|cl| cl.tty.flags & crate::tty::flags::OPENED != 0)
    {
        crate::tty::life::update_extended_keys(core, c);
    }
}
/// tty_keys_build (S9: tty-keys.c).
fn tty_keys_build(core: &mut crate::Core, c: crate::ids::ClientId) {
    let user_keys: Vec<(u32, String)> =
        match super::get_item(core, super::Place::Server, "user-keys") {
            Some((_, o)) => match &o.value {
                super::Value::Array(a) => a
                    .iter()
                    .filter_map(|(i, v)| match v {
                        super::Value::String(s) => Some((*i, s.clone())),
                        _ => None,
                    })
                    .collect(),
                _ => Vec::new(),
            },
            None => Vec::new(),
        };
    if let Some(cl) = core.clients.get_mut(&c) {
        if cl.tty.flags & crate::tty::flags::OPENED != 0 {
            crate::tty::keys::build(&mut cl.tty, &user_keys);
        }
    }
}
/// tty_window_pane_styles_changed (S9: tty.c).
fn tty_window_pane_styles_changed(core: &mut crate::Core, p: crate::ids::PaneId) -> bool {
    crate::tty::life::window_pane_styles_changed(core, p)
}
/// input_set_buffer_size (S2: input.c).
fn input_set_buffer_size(n: i64) {
    let _ = n;
}

/// The command text tmux's release carried, as this build's command text
/// (S5/S10: cmd_translate_old over format_rename_old's text), or why not; and what part of it
/// was kept as it was (cmd_old_kept_take).
///
/// cmd.c's bridge, over S5's parser and `command::parse::translate_old`: the text is parsed
/// with no aliases expanded, each command found by this build's name or else by its old name
/// or alias exactly (no prefix), and the command text inside its arguments translated the
/// same way: the arguments the C's entries took as commands (`key bind`'s action, a
/// confirmation's, a prompt's template, `option set`'s and `hook set`'s value, the choose
/// commands' and `pane display`'s template). An argument that is no command on its own (a
/// template such as '%%', a format that makes one) stays as it was, and if it names a command
/// the old way it is noted as kept. The whole is then read as this build's commands, as the
/// reader will read it, so a command whose flags this build no longer takes is said here.
pub fn translate_old_text(
    core: &crate::Core,
    text: &str,
) -> (Result<String, String>, Option<String>) {
    let mut kept: Option<String> = None;
    let result = old::text(core, text, &mut kept).and_then(|s| {
        crate::command::parse::config_to_requests(&s)
            .map(|_| s)
            .map_err(|(_, cause)| cause)
    });
    (result, kept)
}

/// Is the first word of text an old command's whole name, of a command with a noun (S5:
/// cmd_find_exact, then the entry's name equal to the word, not its alias)?
pub fn names_old_command(core: &crate::Core, first_word: &str) -> bool {
    core.registry
        .commands
        .iter()
        .any(|e| !e.noun.is_empty() && e.old_name == Some(first_word))
}

/// cmd.c's cmd_translate_old, cmd_translate_args, cmd_translate_value, cmd_names_old and
/// cmd_note_kept.
mod old {
    use crate::command::parse::{escape, parse_commands, split_commands, translate_old, Input};
    use at_language::words;

    /// Command text translated, or the parser's error; `kept` gathers what stayed as it was.
    pub(super) fn text(
        core: &crate::Core,
        text: &str,
        kept: &mut Option<String>,
    ) -> Result<String, String> {
        // No aliases: parse_commands only reads words; aliases are expanded when a command
        // is built, which this doesn't do (CMD_PARSE_NOALIAS).
        let cmds = parse_commands(text, &Input::default(), core)?;
        let mut out = Vec::new();
        for c in &cmds {
            let w = command(core, &c.words, kept)?;
            out.push(w.iter().map(|w| escape(w)).collect::<Vec<_>>().join(" "));
        }
        let s = out.join(" ; ");
        // Text that reads as no command at all, a format a template makes one from (#{?...}
        // is a comment to the parser), is not command text.
        if s.is_empty() && !text.trim_start_matches([' ', '\t', '\n']).is_empty() {
            return Err(format!("not a command on its own: {text}"));
        }
        Ok(s)
    }

    /// One command's words: its name as this build's, and the command text in its arguments
    /// translated (cmd_parse_build_command with CMD_PARSE_OLDNAMES).
    fn command(
        core: &crate::Core,
        given: &[String],
        kept: &mut Option<String>,
    ) -> Result<Vec<String>, String> {
        let mut w = given.to_vec();
        if let Err(cause) = words::find(&w) {
            let renamed = translate_old(core, &w);
            if renamed == w {
                return Err(cause);
            }
            w = renamed;
        }
        let Ok((c, used, flag)) = words::find(&w) else {
            return Ok(w);
        };
        // A spelling's flag is the first argument, as args_parse sees it.
        let start = positions(c.template, &w[used..]) + used;
        let _ = flag;
        let all = start..w.len();
        match c.name {
            "key bind" => {
                // The key, then the action: more than one word is one command's words (or
                // several, split at `;`), which become that command, printed.
                let action = start + 1;
                if w.len() > action + 1 {
                    let tail = w[action..].to_vec();
                    let mut parts = Vec::new();
                    let mut failed = false;
                    for part in split_commands(&tail) {
                        match command(core, &part, kept) {
                            Ok(p) => parts.push(p),
                            Err(_) => {
                                failed = true;
                                break;
                            }
                        }
                    }
                    if failed {
                        let s = tail.iter().map(|w| escape(w)).collect::<Vec<_>>().join(" ");
                        if names_old(core, &s) {
                            note(kept, &s);
                        }
                    } else {
                        w.truncate(action);
                        for (i, p) in parts.into_iter().enumerate() {
                            if i > 0 {
                                w.push(";".to_string());
                            }
                            w.extend(p);
                        }
                    }
                } else if action < w.len() {
                    value(core, &mut w[action], kept);
                }
            }
            "option set" | "hook set" => {
                if start + 1 < w.len() {
                    value(core, &mut w[start + 1], kept);
                }
            }
            "command confirm" | "command prompt" | "pane display" | "session choose"
            | "client choose" | "buffer choose" => {
                for i in all {
                    value(core, &mut w[i], kept);
                }
            }
            _ => {}
        }
        Ok(w)
    }

    /// Where a command's positions start among the words after its name: past its flags and
    /// their values (args_parse's getopt over the entry's template).
    fn positions(template: &str, words: &[String]) -> usize {
        let mut i = 0;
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
        i.min(words.len())
    }

    /// One argument's command text, translated in place if it reads (cmd_translate_value).
    fn value(core: &crate::Core, v: &mut String, kept: &mut Option<String>) {
        match text(core, v, kept) {
            Ok(s) => *v = s,
            Err(_) => {
                if names_old(core, v) {
                    note(kept, v);
                }
            }
        }
    }

    /// Note command text kept as an older build sent it (cmd_note_kept).
    fn note(kept: &mut Option<String>, text: &str) {
        *kept = Some(match kept.take() {
            None => text.to_string(),
            Some(old) => format!("{old} | {text}"),
        });
    }

    /// Whether a word is a command's noun (cmd_is_noun).
    fn is_noun(word: &str) -> bool {
        words::COMMANDS
            .iter()
            .any(|c| c.name.contains(' ') && c.name.split(' ').next() == Some(word))
            || words::SPELLINGS
                .iter()
                .any(|s| s.words.split(' ').next() == Some(word))
    }

    /// Whether text holds a word that is an old command name or alias of a command with a
    /// noun (cmd_names_old). The word after a noun is its verb (`tab new`), not the old alias
    /// it may share a spelling with (`new`, for new-session).
    pub(super) fn names_old(core: &crate::Core, text: &str) -> bool {
        let mut verb = false;
        for word in text.split([' ', '\t', '\n', ';', '{', '}', '\'', '"', ',', ':', '?']) {
            if word.is_empty() {
                continue;
            }
            if verb {
                verb = false;
                continue;
            }
            if is_noun(word) {
                verb = true;
                continue;
            }
            let old = core
                .registry
                .commands
                .iter()
                .find(|e| e.old_name == Some(word) || e.alias == Some(word));
            if old.is_some_and(|e| !e.noun.is_empty()) {
                return true;
            }
        }
        false
    }
}

/// Say a hand-over problem in the world's log as an error (log.c log_message): the message
/// and its fields.
pub fn log_message(message: &str, fields: &[(&str, &str)]) {
    let fields: Vec<(&str, Option<&str>)> = fields.iter().map(|(k, v)| (*k, Some(*v))).collect();
    crate::server::log::message(message, &fields);
}

#[cfg(test)]
mod tests {
    use super::*;

    fn core() -> crate::Core {
        let mut core = crate::command::testing::core();
        crate::commands::register(&mut core.registry);
        core
    }

    fn ok(core: &crate::Core, text: &str) -> String {
        let (r, kept) = translate_old_text(core, text);
        assert_eq!(kept, None, "{text}");
        r.unwrap_or_else(|e| panic!("{text}: {e}"))
    }

    /// Old names and aliases become this build's words; today's stay as they are.
    #[test]
    fn old_names_and_aliases() {
        let core = core();
        assert_eq!(ok(&core, "select-pane -L"), "pane select -L");
        assert_eq!(ok(&core, "selectp -t :1.2"), "pane select -t :1.2");
        assert_eq!(ok(&core, "pane select -L"), "pane select -L");
        assert_eq!(
            ok(&core, "setw -g mode-keys vi"),
            "option set -w -g mode-keys vi"
        );
        assert_eq!(
            ok(&core, "send-keys -X cancel ; display-message \"a b\""),
            "pane send-keys -X cancel ; message show \"a b\""
        );
        // An empty text is no commands.
        assert_eq!(ok(&core, ""), "");
    }

    /// The command text inside arguments: a binding's action, a confirmation's command, an
    /// option's value.
    #[test]
    fn command_text_in_arguments() {
        let core = core();
        assert_eq!(
            ok(
                &core,
                "bind-key -T root C-x confirm-before -p kill? kill-window"
            ),
            "key bind -T root C-x command confirm -p kill? \"tab kill\""
        );
        assert_eq!(
            ok(
                &core,
                r"bind-key -n C-y select-pane -U \; display-message up"
            ),
            r"key bind -n C-y pane select -U \; message show up"
        );
        assert_eq!(
            ok(&core, "confirm-before -p \"kill #W?\" \"kill-window -t 1\""),
            "command confirm -p \"kill #W?\" \"tab kill -t 1\""
        );
        assert_eq!(
            ok(&core, "set-option -g @x \"display-message hi\""),
            "option set -g @x \"message show hi\""
        );
    }

    /// A part that is no command on its own stays as it was, noted only if it names a
    /// command the old way; text that is no command at all, or names none, fails.
    #[test]
    fn kept_and_refused() {
        let core = core();
        let (r, kept) = translate_old_text(&core, "set-option -g @x \"#{?a,kill-window,}\"");
        assert_eq!(r.unwrap(), "option set -g @x \"#{?a,kill-window,}\"");
        assert_eq!(kept.as_deref(), Some("#{?a,kill-window,}"));
        let (r, kept) = translate_old_text(&core, "set-option -g status-left \"#{session_name}\"");
        assert_eq!(r.unwrap(), "option set -g status-left \"#{session_name}\"");
        assert_eq!(kept, None);
        let (r, kept) = translate_old_text(&core, "#{?a,b,}");
        assert_eq!(r.unwrap_err(), "not a command on its own: #{?a,b,}");
        assert_eq!(kept, None);
        let (r, _) = translate_old_text(&core, "no-such-command x");
        assert!(r.unwrap_err().contains("unknown command: no-such-command"));
    }

    #[test]
    fn names_old_command_is_a_whole_old_name() {
        let core = core();
        assert!(names_old_command(&core, "display-menu"));
        assert!(!names_old_command(&core, "menu"));
        assert!(!names_old_command(&core, "set-window-option"));
        assert!(!names_old_command(&core, "tab"));
    }
}
