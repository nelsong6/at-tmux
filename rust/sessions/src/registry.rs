//! Everything a piece registers at start (interfaces.md 3; registry.c). The core keeps the
//! lists and calls through them; it never names a piece.

use crate::command::CommandEntry;
use crate::events::Listener;
use crate::keys::handlers::Handler;
use crate::options::OptionEntry;
use crate::restore::handover::HandoverPart;

#[derive(Default)]
pub struct Registry {
    pub commands: Vec<&'static CommandEntry>,
    /// Who owns each noun (kb ordos-command-names: one piece, or shared like `ordos`).
    pub nouns: Vec<(String, String)>,
    pub listeners: Vec<Listener>,
    pub options: Vec<&'static OptionEntry>,
    pub formats: Vec<(&'static str, crate::format::FormatCallback)>,
    pub handlers: Vec<Handler>,
    pub parts: Vec<Box<dyn HandoverPart>>,
    pub gate: Option<crate::server::low::Gate>,
    pub popup_provider: Option<Box<dyn crate::ui::popup::PopupProvider>>,
    pub connections: Vec<(u32, u32, crate::server::proto::ConnectionHandler)>,
    pub answer_sink: Option<Box<dyn crate::command::answer::AnswerSink>>,
}

impl Registry {
    /// A noun belongs to the first piece registering it; another piece's verb under it is
    /// refused (ordos's build checks the same before linking).
    pub fn command(&mut self, piece: &str, entry: &'static CommandEntry) -> Result<(), String> {
        todo!("S0: registry.c command_register")
    }
    pub fn listen(&mut self, listener: Listener) {
        self.listeners.push(listener);
    }
    pub fn options(&mut self, entries: &'static [OptionEntry]) {
        todo!("S0: option_table_register")
    }
    pub fn handler(&mut self, handler: Handler) {
        self.handlers.push(handler);
    }
    pub fn part(&mut self, part: Box<dyn HandoverPart>) {
        self.parts.push(part);
    }
}
