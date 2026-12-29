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
pub mod outside;
pub mod palette;
pub mod pane;
pub mod pane_seams;
#[cfg(test)]
mod s7a_run_tests;
pub mod s7b_seams;
pub mod session;
pub mod sound;
pub mod tab;

/// The commands' own state (S7c defines its fields; S7a and S7b add theirs).
#[derive(Default)]
pub struct State {
    /// tab new -W's waits for a pane to draw (S7a: new_window_draws).
    pub new_tab_draws: Vec<tab::NewTabDraw>,
    /// channel wait's channels (cmd-wait-for.c's wait_channels).
    pub channels: channel::Channels,
    /// config load's nesting with no client (cmd_source_file_depth).
    pub config_depth: u32,
    /// sound play's player (cmd_play_sound_job).
    pub sound: sound::State,
}

/// S7c's commands: key, option, hook, environment, config, channel, command, ordos, sound.
pub fn register_s7c(registry: &mut crate::registry::Registry) -> Result<(), String> {
    key::register(registry)?;
    option::register(registry)?;
    hook::register(registry)?;
    environment::register(registry)?;
    config::register(registry)?;
    channel::register(registry)?;
    command::register(registry)?;
    ordos::register(registry)?;
    sound::register(registry)
}

pub fn register(registry: &mut crate::registry::Registry) {
    // `ordos` takes verbs from several pieces (kb ordos-command-names).
    registry.share_noun("ordos");
    // roles adds `session system` (make-system-session) under sessions' noun (ORD-23).
    registry.allow_noun("session", "roles");
    let all: [(
        &str,
        fn(&mut crate::registry::Registry) -> Result<(), String>,
    ); 8] = [
        ("S7a", register_s7a),
        ("S7c", register_s7c),
        ("session", session::register),
        ("client", client::register),
        ("buffer", buffer::register),
        ("message", message::register),
        ("menu", menu::register),
        ("palette", palette::register),
    ];
    for (name, f) in all {
        if let Err(e) = f(registry) {
            panic!("registering the {name} commands: {e}");
        }
    }
}

/// S7a's commands: pane, tab, layout and bar (and session close and copy-name, whose C is
/// one function with the pane's and tab's).
pub fn register_s7a(registry: &mut crate::registry::Registry) -> Result<(), String> {
    for list in [
        pane::ENTRIES,
        tab::ENTRIES,
        layout::ENTRIES,
        layout::bar::ENTRIES,
    ] {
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
            .filter(|n| {
                ["pane ", "tab ", "layout ", "bar "]
                    .iter()
                    .any(|p| n.starts_with(p))
            })
            .filter(|n| !["tab find", "tab set-status"].contains(n))
            .chain(["session close", "session copy-name"])
            .collect();
        want.sort();
        let mut have: Vec<String> = registry
            .commands
            .iter()
            .map(|e| format!("{} {}", e.noun, e.verb))
            .collect();
        have.sort();
        assert_eq!(have, want);
        for e in &registry.commands {
            let name = format!("{} {}", e.noun, e.verb);
            let c = at_language::words::COMMANDS
                .iter()
                .find(|c| c.name == name)
                .unwrap();
            assert_eq!(e.usage, c.usage, "{name}'s usage");
        }
    }
}

#[cfg(test)]
mod register_tests {
    /// Every S7 area's commands register together with no noun or verb twice.
    #[test]
    fn every_command_registers_once() {
        let mut registry = crate::registry::Registry::default();
        super::register(&mut registry);
        assert!(registry.find("pane", "split").is_some());
        assert!(registry.find("session", "close").is_some());
    }
}
