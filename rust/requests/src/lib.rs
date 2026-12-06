//! The requests piece (R2), from ordos/requests' C: server-tool.c (tool connections, Request
//! frames to the queue, answers, subscriptions and their events, kept errors and environment
//! changes, the move's part) and fields.c (the language's fields against sessions' format
//! variables, a test here). The language's generated C glue (glue.c, at-glue.c) is not ported:
//! requests decodes with prost and the commands take the typed request directly.
//!
//! It exposes nothing but what the move calls (`tell_moving`, `answer_wait`): everything else
//! reaches it through its registrations.

pub mod caller;
pub mod events;
pub mod kept;
mod seams;
pub mod subs;
pub mod tool;
#[cfg(test)]
mod tests;

use at_language::Answer;
use ordos_sessions::ids::ClientId;
use ordos_sessions::restore::handover::{is_old, Reader, Writer};
use ordos_sessions::Core;
use std::collections::BTreeMap;

/// The piece's state in the core (`core.piece::<Requests>()`): what server-tool.c kept in its
/// file's globals.
pub struct Requests {
    /// The next ticket or answer number.
    next: u64,
    /// Requests from tools until they are answered, by ticket.
    pub requests: BTreeMap<u64, tool::ToolRequest>,
    pub subs: subs::Subs,
    pub errors: kept::Kept,
    pub env_changes: kept::Kept,
    /// Each tool's caller facts, by its client.
    pub callers: BTreeMap<ClientId, at_language::CallerFacts>,
    /// Tools that have gone, their queues run until what already runs is done.
    pub gone: Vec<ClientId>,
    /// Answers the queue finished, by their number, until their request takes them.
    pub finished: BTreeMap<u64, Answer>,
    /// What the tests' clients were sent: (client, frame type, bytes).
    #[cfg(test)]
    pub outbox: Vec<(ClientId, u32, Vec<u8>)>,
}

impl Default for Requests {
    fn default() -> Self {
        Requests {
            next: 1,
            requests: BTreeMap::new(),
            subs: subs::Subs::default(),
            errors: kept::Kept::errors(),
            env_changes: kept::Kept::environment(),
            callers: BTreeMap::new(),
            gone: Vec::new(),
            finished: BTreeMap::new(),
            #[cfg(test)]
            outbox: Vec::new(),
        }
    }
}

impl Requests {
    /// A new ticket or answer number.
    pub fn number(&mut self) -> u64 {
        let n = self.next;
        self.next += 1;
        n
    }
}

/// Moving, to the subscriptions of one process's connections only: the role it is for. How
/// many got it (requests_tell_moving; the move calls it).
pub fn tell_moving(core: &mut Core, pid: u32, moving: &at_language::Moving) -> u32 {
    events::tell_moving(core, pid, moving)
}

/// A held request is answered (waits::waited's end; the move calls it for a WaitMove).
pub fn answer_wait(core: &mut Core, ticket: u64, result: Result<Answer, String>) {
    tool::waited(core, ticket, result);
}

/// A finished answer from the queue, kept for its request's answer turn (the sink).
fn sink(core: &mut Core, number: u64, answer: Answer) {
    seams::state_mut(core).finished.insert(number, answer);
}

/// requests' part of the move (interfaces.md 4.2): the kept errors and their next number, the
/// kept environment changes and theirs, then each tool client by number with its
/// subscriptions and waits. Every tool is listed, one with nothing carried too: the new build
/// names it as a tool.
struct Part;

impl ordos_sessions::restore::handover::HandoverPart for Part {
    fn name(&self) -> &'static str {
        "requests"
    }
    fn version(&self) -> u32 {
        1
    }
    fn oldest(&self) -> u32 {
        1
    }

    fn busy(&self, core: &Core) -> Option<String> {
        tool::busy(core, None).or_else(|| {
            seams::clients(core)
                .into_iter()
                .filter(|c| seams::client_is_tool(core, *c))
                .find_map(|c| tool::busy(core, Some(c)))
        })
    }

    fn save(&mut self, core: &mut Core, w: &mut Writer) -> Result<(), String> {
        let st = seams::state(core);
        st.errors.save(w);
        st.env_changes.save(w);
        let tools: Vec<ClientId> = seams::clients(core)
            .into_iter()
            .filter(|c| seams::client_is_tool(core, *c))
            .collect();
        w.u32(tools.len() as u32);
        for c in tools {
            w.u32(c.0);
            let mut o = Writer::new();
            tool::save(st, c, &mut o);
            w.obj(&o);
        }
        Ok(())
    }

    fn failed(&mut self, core: &mut Core, cause: &str) {
        events::moved(core, Some(cause));
    }

    fn restore(&mut self, core: &mut Core, r: &mut Reader<'_>, version: u32) -> Result<(), String> {
        if is_old(version) {
            return restore_old(core);
        }
        let fail = || "can't take over the tools".to_string();
        let st = seams::state_mut(core);
        st.errors.restore(r).map_err(|_| fail())?;
        st.env_changes.restore(r).map_err(|_| fail())?;
        let n = r.u32().map_err(|_| fail())?;
        if n as usize > r.left() {
            return Err(fail());
        }
        for _ in 0..n {
            let c = ClientId(r.u32().map_err(|_| fail())?);
            let mut o = r.obj().map_err(|_| fail())?;
            if !seams::client_is_tool(core, c) {
                return Err(fail());
            }
            tool::restore(core, c, &mut o).map_err(|_| fail())?;
        }
        Ok(())
    }

    fn moved(&mut self, core: &mut Core) {
        events::moved(core, None);
    }
}

/// The bridge from the C's v5 (requests_part_restore_old): the kept errors and environment
/// changes in @ordos-errors and @ordos-environment, each tool's bytes kept by the hand-over.
fn restore_old(core: &mut Core) -> Result<(), String> {
    for errors in [true, false] {
        let option = {
            let st = seams::state(core);
            if errors { st.errors.option } else { st.env_changes.option }
        };
        let Some(text) = seams::server_option(core, option) else {
            continue;
        };
        seams::remove_server_option(core, option);
        let st = seams::state_mut(core);
        let k = if errors { &mut st.errors } else { &mut st.env_changes };
        k.import(&text);
    }
    for c in seams::clients(core) {
        if !seams::client_is_tool(core, c) {
            continue;
        }
        let bytes = seams::old_client(core, c).unwrap_or_default();
        if tool::restore(core, c, &mut Reader::new(&bytes)).is_err() {
            return Err("can't take over the clients".to_string());
        }
    }
    Ok(())
}

/// requests' registrations with the core, before it starts (requests_register).
pub fn register(registry: &mut ordos_sessions::registry::Registry) {
    registry.part(Box::new(Part));
    registry.caller_pane = Some(caller::caller_pane);
    registry.connections.push((
        seams::MSG_LANGUAGE_REQUEST,
        seams::MSG_LANGUAGE_REQUEST,
        tool::dispatch,
    ));
    registry.answer_sink = Some(sink);
    registry.wait_answered = Some(tool::waited);
    registry.answer_hold = Some(tool::answer_hold);
    registry.listen(Box::new(events::listen));
    // environment_number: S3's hook takes the core once it is fn(&Core) -> u64.
}
