//! The core's commands (S7), one module per noun, each registering its verbs. Ported from
//! the cmd-*.c files (docs/PLAN.md lists them by module). Not ported: if-shell, run-shell
//! (retired), choose-tree and customize-mode (no caller, unreachable).

pub mod buffer;
pub mod channel;
pub mod client;
pub mod command;
pub mod config;
pub mod environment;
pub mod hook;
pub mod key;
pub mod layout;
pub mod menu;
pub mod message;
pub mod option;
pub mod ordos;
pub mod palette;
pub mod pane;
pub mod pane_seams;
pub mod session;
pub mod sound;
pub mod tab;

/// The commands' own state (S7c defines its fields; S7a and S7b add theirs).
#[derive(Default)]
pub struct State {
    /// tab new -W's waits for a pane to draw (S7a: new_window_draws).
    pub new_tab_draws: Vec<tab::NewTabDraw>,
}

pub fn register(registry: &mut crate::registry::Registry) {
    todo!("S7: every module's entries")
}

/// S7a's commands: pane, tab, layout and bar (and session close and copy-name, whose C is
/// one function with the pane's and tab's).
pub fn register_s7a(registry: &mut crate::registry::Registry) -> Result<(), String> {
    for list in [pane::ENTRIES, tab::ENTRIES, layout::ENTRIES, layout::bar::ENTRIES] {
        for &entry in list {
            registry.command(entry.piece, entry)?;
        }
    }
    Ok(())
}

#[cfg(test)]
mod s7a_tests {
    /// Every pane, tab, layout and bar command the language names is S7a's, registered once
    /// with its usage, but `tab find` (dropped with the choose-tree screen) and
    /// `tab set-status` (S7b's); and session close and copy-name, which S7a's C held.
    #[test]
    fn s7a_registers_the_languages_pane_tab_layout_and_bar_commands() {
        let mut registry = crate::registry::Registry::default();
        super::register_s7a(&mut registry).unwrap();
        let mut want: Vec<&str> = at_language::words::COMMANDS
            .iter()
            .map(|c| c.name)
            .filter(|n| ["pane ", "tab ", "layout ", "bar "].iter().any(|p| n.starts_with(p)))
            .filter(|n| !["tab find", "tab set-status"].contains(n))
            .chain(["session close", "session copy-name"])
            .collect();
        want.sort();
        let mut have: Vec<String> = registry.commands.iter().map(|e| format!("{} {}", e.noun, e.verb)).collect();
        have.sort();
        assert_eq!(have, want);
        for e in &registry.commands {
            let name = format!("{} {}", e.noun, e.verb);
            let c = at_language::words::COMMANDS.iter().find(|c| c.name == name).unwrap();
            assert_eq!(e.usage, c.usage, "{name}'s usage");
        }
    }
}
