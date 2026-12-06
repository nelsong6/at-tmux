//! Everything a piece registers at start (interfaces.md 3; registry.c). The core keeps the
//! lists and calls through them; it never names a piece.

use crate::command::CommandEntry;
use crate::events::Listener;
use crate::keys::handlers::Handler;
use crate::options::OptionEntry;
use crate::restore::handover::HandoverPart;

/// Where a client's request came from (requests' caller facts).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum CallerPane {
    Pane(crate::ids::PaneId),
    NoPane,
    NotHere,
}

/// The owner a shared noun records.
const SHARED: &str = "(shared)";

#[derive(Default)]
pub struct Registry {
    pub commands: Vec<&'static CommandEntry>,
    /// Who owns each noun (kb ordos-command-names: one piece, or shared like `ordos`).
    pub nouns: Vec<(String, String)>,
    pub listeners: Vec<Listener>,
    pub options: Vec<&'static OptionEntry>,
    /// The world's defaults over the table's ("name" or "name[i]", value text): at-defaults'
    /// options, which option set -u returns to (E1 adds them; S4 applies them).
    pub option_defaults: Vec<(&'static str, &'static str)>,
    /// The world's built-in key bindings (E1 adds them; S5 binds them at start, as defaults).
    pub default_bindings: Vec<crate::keys::bindings::DefaultBinding>,
    /// Whether a piece composes over a file config load reads (roles' program table over
    /// programs.conf): asked before ConfigSourcing.
    pub composes_over: Vec<fn(&crate::Core, &str) -> bool>,
    pub formats: Vec<(&'static str, crate::format::FormatCallback)>,
    pub handlers: Vec<Handler>,
    pub parts: Vec<Box<dyn HandoverPart>>,
    pub gate: Option<crate::server::low::Gate>,
    pub popup_provider: Option<Box<dyn crate::ui::popup::PopupProvider>>,
    pub connections: Vec<(u32, u32, crate::server::proto::ConnectionHandler)>,
    /// Where a tool's typed answer goes (requests: server-tool.c's sink), by request number.
    pub answer_sink: Option<fn(&mut crate::Core, u64, crate::command::answer::Answer)>,
    /// The move's restore at start (handover_restore_set): S6's start calls it when it was
    /// started as a move's new build, and listens on the socket it returns.
    pub restore: Option<fn(&mut crate::Core) -> Option<i64>>,
    /// The pieces' waits (S7c channels, R5 the move, R1 roles, R3 the window; waits.rs).
    pub waiters: Vec<Box<dyn crate::waits::Waiter>>,
    /// requests' answer to a held wait that ended (waits::waited).
    pub wait_answered: Option<fn(&mut crate::Core, u64, Result<crate::command::answer::Answer, String>)>,
    /// requests holding an item's answer until a window shows (window wait-shown).
    pub answer_hold: Option<fn(&mut crate::Core, &crate::command::queue::Item, u32, bool)>,
    /// The pane a client's process runs in (requests' caller facts; S6's process owners).
    pub caller_pane: Option<fn(&crate::Core, crate::ids::ClientId) -> CallerPane>,
    /// Whether a pane's one-string line is a role started as its own process, and its words
    /// (roles' pane_line_register; TMUX-292); with none, every line is the shell's.
    pub pane_line: Option<fn(&crate::Core, &str) -> Option<Vec<String>>>,
    /// A pane program's APC message (EVENT_PANE_MESSAGE): the first that returns true took it.
    pub pane_messages: Vec<fn(&mut crate::Core, crate::ids::PaneId, &[u8]) -> bool>,
    /// The in-band dialect the escape-code terminal speaks (the window link's).
    pub dialect: Option<crate::draw::TerminalDialect>,
}

impl Registry {
    /// A noun belongs to the first piece registering it; another piece's verb under it is
    /// refused (ordos's build checks the same before linking).
    pub fn command(&mut self, piece: &str, entry: &'static CommandEntry) -> Result<(), String> {
        if let Some((_, owner)) = self.nouns.iter().find(|(noun, _)| noun == entry.noun) {
            if owner != piece && owner != SHARED {
                return Err(format!(
                    "{piece} registers {} {}, but the noun {} is {owner}'s",
                    entry.noun, entry.verb, entry.noun
                ));
            }
        } else {
            self.nouns.push((entry.noun.to_string(), piece.to_string()));
        }
        if self
            .commands
            .iter()
            .any(|e| e.noun == entry.noun && e.verb == entry.verb)
        {
            return Err(format!("{} {} is registered twice", entry.noun, entry.verb));
        }
        self.commands.push(entry);
        Ok(())
    }

    /// Makes a noun one several pieces add verbs to (command_noun_share): `ordos`.
    pub fn share_noun(&mut self, noun: &str) {
        match self.nouns.iter_mut().find(|(n, _)| n == noun) {
            Some(entry) => entry.1 = SHARED.to_string(),
            None => self.nouns.push((noun.to_string(), SHARED.to_string())),
        }
    }

    /// The command a noun and verb name.
    pub fn find(&self, noun: &str, verb: &str) -> Option<&'static CommandEntry> {
        self.commands
            .iter()
            .copied()
            .find(|e| e.noun == noun && e.verb == verb)
    }

    pub fn listen(&mut self, listener: Listener) {
        self.listeners.push(listener);
    }

    /// A piece's options join the table before any config is read (option_table_register).
    pub fn options(&mut self, entries: &'static [OptionEntry]) {
        self.options.extend(entries.iter());
    }

    /// The handler a binding or hook names.
    pub fn find_handler(&self, name: &str) -> Option<&Handler> {
        self.handlers.iter().find(|h| h.name == name)
    }
    pub fn handler(&mut self, handler: Handler) {
        self.handlers.push(handler);
    }
    pub fn part(&mut self, part: Box<dyn HandoverPart>) {
        self.parts.push(part);
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::command::{CmdResult, CommandEntry, TargetKind};

    fn noop(_: &mut crate::Core, _: &mut crate::command::queue::Item) -> CmdResult {
        CmdResult::Normal
    }
    static SPLIT: CommandEntry = CommandEntry {
        piece: "sessions",
        noun: "pane",
        verb: "split",
        old_name: Some("split-window"),
        alias: Some("splitw"),
        usage: "",
        target: TargetKind::Pane,
        flags: 0,
        exec: noop,
    };
    static FOREIGN: CommandEntry = CommandEntry {
        piece: "roles",
        noun: "pane",
        verb: "start",
        old_name: None,
        alias: None,
        usage: "",
        target: TargetKind::None,
        flags: 0,
        exec: noop,
    };
    static MOVE: CommandEntry = CommandEntry {
        piece: "move",
        noun: "ordos",
        verb: "move",
        old_name: None,
        alias: None,
        usage: "",
        target: TargetKind::None,
        flags: 0,
        exec: noop,
    };

    #[test]
    fn a_noun_belongs_to_the_first_piece() {
        let mut r = Registry::default();
        r.command("sessions", &SPLIT).unwrap();
        assert!(r.command("roles", &FOREIGN).is_err());
        assert!(r.command("sessions", &SPLIT).is_err(), "twice");
        assert!(r.find("pane", "split").is_some());
    }

    #[test]
    fn a_shared_noun_takes_any_piece() {
        let mut r = Registry::default();
        r.share_noun("ordos");
        r.command("move", &MOVE).unwrap();
    }

    #[test]
    fn listeners_run_in_order_and_one_added_meanwhile_runs_next_time() {
        use std::sync::{Arc, Mutex};
        let seen = Arc::new(Mutex::new(Vec::new()));
        let mut core = crate::Core::new(ordos_platform::reactor::Reactor::new());
        for n in 0..2 {
            let seen = seen.clone();
            core.registry.listen(Box::new(move |core, _| {
                seen.lock().unwrap().push(n);
                if n == 1 && core.registry.listeners.is_empty() {
                    let seen = seen.clone();
                    core.registry
                        .listen(Box::new(move |_, _| seen.lock().unwrap().push(2)));
                }
            }));
        }
        core.raise(crate::events::Event::LoopPass);
        assert_eq!(*seen.lock().unwrap(), vec![0, 1]);
        core.raise(crate::events::Event::LoopPass);
        assert_eq!(*seen.lock().unwrap(), vec![0, 1, 0, 1, 2]);
    }
}
