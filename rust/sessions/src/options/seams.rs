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

/// Is a shell usable as default-shell (S6: tmux.c checkshell)?
pub fn check_shell(shell: &str) -> bool {
    crate::server::start::check_shell(shell)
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
pub fn push_changes(core: &mut crate::Core, name: &str, outside_panes_only: bool) {
    todo!("S3/S6/S8/S9: options_push_changes's reactions to {name}")
}

/// The command text tmux's release carried, as this build's command text
/// (S5/S10: cmd_translate_old over format_rename_old's text), or why not; and what part of it
/// was kept as it was (cmd_old_kept_take).
pub fn translate_old_text(text: &str) -> (Result<String, String>, Option<String>) {
    todo!("S5/S10: cmd_translate_old({text})")
}

/// Is the first word of text an old command's whole name (S5: cmd_find_exact with a noun)?
pub fn names_old_command(first_word: &str) -> bool {
    todo!("S5: cmd_find_exact({first_word})")
}

/// Say a hand-over problem in the world's log as an error (log.c log_message): the message
/// and its fields.
pub fn log_message(message: &str, fields: &[(&str, &str)]) {
    let fields: Vec<(&str, Option<&str>)> = fields.iter().map(|(k, v)| (*k, Some(*v))).collect();
    crate::server::log::message(message, &fields);
}
