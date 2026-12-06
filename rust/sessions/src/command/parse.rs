//! The person's command line and config files: words to typed requests (one per command;
//! `;` separates commands on a command line), and requests back to words for `key list`,
//! messages and the log. The table of nouns, verbs, flags and positions is the language's
//! (tools.proto's options), so this parser and the tools agree by construction. Ported from
//! cmd-parse.y as far as a command line needs it; no blocks, no `%if`, no formats in
//! command text.

pub fn words_to_requests(words: &[String]) -> Result<Vec<super::Request>, String> {
    todo!("S5: generated from tools.proto by protoc-gen-at's Rust side (area L1)")
}

/// A config file's lines (config load): each line one command, `#` comments, `\` joins.
pub fn config_to_requests(text: &str) -> Result<Vec<super::Request>, (usize, String)> {
    todo!("S5")
}

pub fn request_to_words(request: &super::Request) -> Vec<String> {
    todo!("S5/L1")
}

/// The command a request runs, its noun and verb ("pane split", "bar toggle session"), from
/// tools.proto's options (L1 generates the table: at_language::command_name).
pub fn request_command(request: &super::Request) -> &'static str {
    todo!("L1: at_language::command_name")
}

/// A request as one line of words, quoted where a word needs it (cmd_print).
pub fn request_line(request: &super::Request) -> String {
    request_to_words(request).iter().map(|w| escape(w)).collect::<Vec<_>>().join(" ")
}

/// A word quoted so the parser reads it back as itself (args_escape).
pub fn escape(word: &str) -> String {
    todo!("S5: args_escape")
}
