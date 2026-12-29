//! The command queue (cmd-queue.c): the global queue and one per client, items that run, wait
//! and continue, the state a run of commands shares (the current target, the event that ran
//! them, its flags, the tool request they answer), hooks, and where what a command prints or
//! fails with goes.
//!
//! An item is a typed request, a compiled handler, or a callback. Nothing here parses or
//! prints command text: a hook's action is a typed request whose program takes arguments from
//! the event it runs for (`Program.from_event`), never `#{hook_pane}`.

use super::{CmdResult, CommandEntry, Found, Request};
use crate::ids::*;
use crate::keys::bindings::Action;
use crate::keys::KeyEvent;
use at_language::Answer;
use std::collections::{BTreeMap, VecDeque};
use std::time::{Duration, Instant, SystemTime};

/// Hooks don't run for what this state's items do (a hook's own commands).
pub const STATE_NO_HOOKS: u32 = 0x4;
/// Its commands came from a client below the server's integrity level (server-low.c).
pub const STATE_LOW_TRUST: u32 = 0x8;

/// A callback item's function (cmdq_get_callback): the core and the item, for its client and
/// so it can print or fail.
pub type Callback = Box<dyn FnMut(&mut crate::Core, &mut Item) -> CmdResult>;

/// What an item runs.
pub enum Work {
    /// A typed request; its entry, once known (found from the request's command name).
    Command {
        request: Request,
        entry: Option<&'static CommandEntry>,
    },
    /// A compiled handler, by the name the registry knows it by.
    Handler(&'static str),
    /// A callback, with the name `waits_last` knows it by.
    Callback(&'static str, Callback),
}

/// What the event a hook runs for captured (notify.c's hook_* formats): the subject's numbers
/// and names as they were, so a pane gone by then (pane-exited) still names itself.
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct HookFacts {
    pub hook: String,
    pub pane: Option<PaneId>,
    pub tab: Option<TabId>,
    pub tab_name: Option<String>,
    pub session: Option<SessionId>,
    pub session_name: Option<String>,
    pub client: Option<String>,
}

/// Where a run of commands comes from, which every item of it shares (struct cmdq_state's
/// seed): what a menu or prompt keeps to run its action later "with the item's state".
#[derive(Clone, Debug, Default)]
pub struct Origin {
    pub current: Found,
    pub event: Option<KeyEvent>,
    pub flags: u32,
    /// The tool request the commands answer (server-tool.c's sink), by its number.
    pub answer: Option<u64>,
    pub hook: Option<HookFacts>,
    /// The config file and line the commands were read from.
    pub file: Option<(String, u32)>,
    /// A global key's: whether the client's terminal had the focus when it was pressed
    /// (global_key_terminal_foreground).
    pub terminal_foreground: Option<bool>,
}

/// One thing a command gave: printed, failed with, or its typed answer.
#[derive(Clone, Debug, PartialEq)]
pub enum Out {
    Print(String),
    Error(String),
    /// The error just given was a target that doesn't exist.
    NotFound,
    Answer(Answer),
}

pub struct Item {
    pub work: Work,
    /// `[pane split/7]`, for the log.
    pub name: String,
    pub client: Option<ClientId>,
    pub target_client: Option<ClientId>,
    pub source: Found,
    pub target: Found,
    /// The state's current target, which a command may change for those after it.
    pub current: Found,
    /// The key or mouse event that ran it, if a binding did (cmdq_get_event).
    pub event: Option<KeyEvent>,
    /// Ran by a client below the server's integrity level (server-low.c).
    pub low_trust: bool,
    /// The event a hook's item runs for.
    pub hook: Option<HookFacts>,
    /// The config file and line it was read from.
    pub file: Option<(String, u32)>,
    /// A global key's: whether the client's terminal had the focus.
    pub terminal_foreground: Option<bool>,
    pub id: u64,
    /// Items of one command line or file; an error drops the rest of its group.
    pub group: u32,
    /// What it gave, delivered after each run (to its client, the message log or its tool).
    pub out: Vec<Out>,
    pub number: u32,
    pub time: Option<SystemTime>,
    state: u64,
    queue: Option<ClientId>,
    fired: bool,
    waiting: bool,
}

impl Item {
    fn new(work: Work, name: String) -> Item {
        Item {
            work,
            name,
            client: None,
            target_client: None,
            source: Found::default(),
            target: Found::default(),
            current: Found::default(),
            event: None,
            low_trust: false,
            hook: None,
            file: None,
            terminal_foreground: None,
            id: 0,
            group: 0,
            out: Vec::new(),
            number: 0,
            time: None,
            state: 0,
            queue: None,
            fired: false,
            waiting: false,
        }
    }

    /// An item running a request (cmdq_get_command's one command); its entry is found when it
    /// runs.
    pub fn command(request: Request) -> Item {
        Item::new(
            Work::Command {
                request,
                entry: None,
            },
            String::new(),
        )
    }

    /// An item running a request by a known entry (the queue's own tests, a piece holding it).
    pub fn with_entry(entry: &'static CommandEntry, request: Request) -> Item {
        Item::new(
            Work::Command {
                request,
                entry: Some(entry),
            },
            format!("[{} {}]", entry.noun, entry.verb),
        )
    }

    /// A callback item (cmdq_get_callback).
    pub fn callback(name: &'static str, cb: Callback) -> Item {
        Item::new(Work::Callback(name, cb), format!("[{name}]"))
    }

    /// An item that only fails with `error` (cmdq_get_error).
    pub fn error_item(error: &str) -> Item {
        let error = error.to_string();
        Item::callback(
            "error",
            Box::new(move |_, item| {
                item.error(&error);
                CmdResult::Normal
            }),
        )
    }

    /// The items an action runs: one, or a sequence's each in order.
    fn of_action(action: Action) -> Vec<Item> {
        match action {
            Action::Request(request) => vec![Item::command(request)],
            Action::Handler(name) => vec![Item::new(Work::Handler(name), format!("[{name}]"))],
            Action::Sequence(actions) => actions.into_iter().flat_map(Item::of_action).collect(),
        }
    }

    /// The request a command item runs.
    pub fn request(&self) -> Option<&Request> {
        match &self.work {
            Work::Command { request, .. } => Some(request),
            _ => None,
        }
    }

    /// Shows text from the command (cmdq_print).
    pub fn print(&mut self, text: &str) {
        self.out.push(Out::Print(text.to_string()));
    }

    /// Shows the command's error (cmdq_error).
    pub fn error(&mut self, text: &str) {
        self.out.push(Out::Error(text.to_string()));
    }

    /// The error just given was a target not found (a tool's answer says so).
    pub fn not_found(&mut self) {
        self.out.push(Out::NotFound);
    }

    /// The command's typed answer, for a tool that asked (answer.c).
    pub fn answer(&mut self, answer: Answer) {
        self.out.push(Out::Answer(answer));
    }

    /// Whether a tool takes this item's answer (answer_wanted).
    pub fn answer_wanted(&self, core: &crate::Core) -> bool {
        core.queue
            .states
            .get(&self.state)
            .is_some_and(|s| s.answer.is_some())
    }

    /// The tool request this item's commands answer, by its number (R2 holds it).
    pub fn answer_request(&self, core: &crate::Core) -> Option<u64> {
        core.queue
            .states
            .get(&self.state)
            .and_then(|s| s.answer.as_ref().map(|(n, _)| *n))
    }

    /// What a menu, prompt or delayed action keeps to run later as this item's commands
    /// would: its current target, event and flags (never its tool's answer).
    pub fn origin(&self, core: &crate::Core) -> Origin {
        let flags = core.queue.states.get(&self.state).map_or(0, |s| s.flags);
        Origin {
            current: self.current,
            event: self.event.clone(),
            flags,
            answer: None,
            hook: self.hook.clone(),
            file: self.file.clone(),
            terminal_foreground: self.terminal_foreground,
        }
    }
}

/// A tool request's answer as its commands build it (server-tool.c's tool_answer).
#[derive(Default)]
struct AnswerSlot {
    answer: Option<Answer>,
    output: Vec<String>,
}

impl AnswerSlot {
    /// An error stays: a request one of whose commands failed is answered with that
    /// failure (server_tool_put).
    fn put(&mut self, answer: Answer) {
        if is_error(&self.answer) && !is_error(&Some(answer.clone())) {
            return;
        }
        self.answer = Some(answer);
    }

    fn finish(self) -> Answer {
        use at_language::answer::Answer as A;
        match self.answer {
            Some(a) => a,
            None if !self.output.is_empty() => Answer {
                answer: Some(A::Output(at_language::Output { lines: self.output })),
            },
            None => Answer {
                answer: Some(A::Done(at_language::Done {})),
            },
        }
    }
}

fn is_error(a: &Option<Answer>) -> bool {
    matches!(
        a,
        Some(Answer {
            answer: Some(at_language::answer::Answer::Error(_))
        })
    )
}

/// An error answer of `kind` (server_tool_new_error).
pub fn error_answer(kind: at_language::ErrorKind, message: &str) -> Answer {
    Answer {
        answer: Some(at_language::answer::Answer::Error(at_language::Error {
            kind: kind as i32,
            message: message.to_string(),
        })),
    }
}

/// The state a run of items shares (struct cmdq_state), kept while any of them is queued.
struct State {
    refs: u32,
    flags: u32,
    event: Option<KeyEvent>,
    current: Found,
    hook: Option<HookFacts>,
    file: Option<(String, u32)>,
    terminal_foreground: Option<bool>,
    answer: Option<(u64, AnswerSlot)>,
}

/// What the queue needs from the server and restore (S6, S10), handed to it at start;
/// without one, what would go there is kept in `Queue::undelivered` (tests, a server not yet
/// started).
#[derive(Clone, Copy)]
pub struct Outlet {
    /// A command's text for a client (server_client_print): a command-line client's stdout,
    /// an attached client's view.
    pub print: fn(&mut crate::Core, ClientId, &str),
    /// A command's error for a client with no session (file_error), which then exits 1.
    pub error: fn(&mut crate::Core, ClientId, &str),
    /// The message on an attached client's status line (status_message_set).
    pub status: fn(&mut crate::Core, ClientId, &str),
    /// A line in the message log (server_add_message).
    pub message: fn(&mut crate::Core, &str),
    /// A config file's error, `file:line: message` (cfg_add_cause).
    pub config_cause: fn(&mut crate::Core, &str),
    /// The log's "command failed" line (log_message).
    pub failed: fn(&mut crate::Core, Option<&str>, &str),
    /// Whether a command that waits for a restore runs now (session_set_hold): Ok(true) waits,
    /// Err fails it with the reason.
    pub restore_hold: fn(&mut crate::Core, &Item, ClientId) -> Result<bool, String>,
    /// A command ran: the session set may have changed (session_set_changed).
    pub changed: fn(&mut crate::Core),
}

/// What a command gave with no outlet to deliver it to: (client, the line as the outlet's
/// function would have had it).
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum Undelivered {
    Print(Option<ClientId>, String),
    Error(ClientId, String),
    Status(ClientId, String),
    Message(String),
    ConfigCause(String),
}

/// A command waiting to be the command flag `CMD_WAITS_RESTORE` (cmd.c's entry flags).
pub const WAITS_RESTORE: u32 = 0x40;
/// Runs the after- hook (CMD_AFTERHOOK).
pub const AFTER_HOOK: u32 = 0x4;
/// Read only: allowed for a read-only client (CMD_READONLY).
pub const READ_ONLY: u32 = 0x2;
/// Starts the server if none runs (CMD_STARTSERVER).
pub const START_SERVER: u32 = 0x1;

#[derive(Default)]
pub struct Queue {
    queues: BTreeMap<Option<ClientId>, VecDeque<Item>>,
    /// The item each queue is running, while it runs (queue->item): it is out of its queue.
    running: BTreeMap<Option<ClientId>, (u64, bool)>,
    /// Where an insert after the running item goes: after the ones inserted before it in
    /// one insert, at the queue's front for the next.
    states: BTreeMap<u64, State>,
    delayed: Vec<(
        Instant,
        u64,
        Option<ClientId>,
        Option<ClientId>,
        Origin,
        Vec<Action>,
    )>,
    next_id: u64,
    next_state: u64,
    next_group: u32,
    number: u32,
    pub outlet: Option<Outlet>,
    pub undelivered: Vec<Undelivered>,
    /// Tool answers with no sink registered: (request, answer).
    pub answered: Vec<(u64, Answer)>,
}

impl Queue {
    fn new_state(&mut self, origin: Origin) -> u64 {
        self.next_state += 1;
        let id = self.next_state;
        self.states.insert(
            id,
            State {
                refs: 0,
                flags: origin.flags,
                event: origin.event,
                current: origin.current,
                hook: origin.hook,
                file: origin.file,
                terminal_foreground: origin.terminal_foreground,
                answer: origin.answer.map(|n| (n, AnswerSlot::default())),
            },
        );
        id
    }

    fn link(&mut self, item: &mut Item, state: u64) {
        item.state = state;
        if let Some(s) = self.states.get_mut(&state) {
            s.refs += 1;
            item.current = s.current;
            item.event = s.event.clone();
            item.hook = s.hook.clone();
            item.file = s.file.clone();
            item.terminal_foreground = s.terminal_foreground;
            item.low_trust = s.flags & STATE_LOW_TRUST != 0;
        }
        self.next_id += 1;
        item.id = self.next_id;
        if item.name.is_empty() || item.name.starts_with('[') && !item.name.contains('/') {
            let base = if item.name.is_empty() {
                "[command]".to_string()
            } else {
                item.name.clone()
            };
            item.name = format!("{}/{}]", base.trim_end_matches(']'), item.id);
        }
    }

    fn new_group(&mut self) -> u32 {
        self.next_group += 1;
        self.next_group
    }

    /// The queue's items' numbers, front first (for tests and `waits_last`).
    pub fn ids(&self, client: Option<ClientId>) -> Vec<u64> {
        self.queues
            .get(&client)
            .map(|q| q.iter().map(|i| i.id).collect())
            .unwrap_or_default()
    }

    /// Appends an item to a client's queue (or the global one), run for that client, with a
    /// state of its own (cmdq_append).
    pub fn append(core: &mut crate::Core, client: Option<ClientId>, item: Item) {
        Queue::append_with(core, client, client, Origin::default(), vec![item]);
    }

    /// Appends items to queue `queue`, run for `client`, sharing one state made from `origin`
    /// and one group (cmdq_get_command and cmdq_append_to). A client's item on the global
    /// queue (`queue` None) doesn't wait behind a command holding the client's own queue
    /// (cmdq_append_server).
    pub fn append_with(
        core: &mut crate::Core,
        queue: Option<ClientId>,
        client: Option<ClientId>,
        origin: Origin,
        items: Vec<Item>,
    ) {
        let q = &mut core.queue;
        let state = q.new_state(origin);
        let group = q.new_group();
        for mut item in items {
            q.link(&mut item, state);
            if matches!(item.work, Work::Command { .. }) {
                item.group = group;
            }
            item.client = client;
            item.queue = queue;
            q.queues.entry(queue).or_default().push_back(item);
        }
        q.drop_unused_state(state);
    }

    /// Runs actions on queue `queue` (None: the server's) for `client`, with a state made
    /// from `origin`: a binding while its client shows a menu runs from the server's queue.
    pub fn run_actions_on(
        core: &mut crate::Core,
        queue: Option<ClientId>,
        client: Option<ClientId>,
        origin: Origin,
        actions: Vec<Action>,
    ) {
        let items = actions.into_iter().flat_map(Item::of_action).collect();
        Queue::append_with(core, queue, client, origin, items);
    }

    /// Runs actions (a binding's, a menu pick's, a prompt's answer) for `client` on its queue,
    /// with a state made from `origin`.
    pub fn run_actions(
        core: &mut crate::Core,
        client: Option<ClientId>,
        origin: Origin,
        actions: Vec<Action>,
    ) {
        let items = actions.into_iter().flat_map(Item::of_action).collect();
        Queue::append_with(core, client, client, origin, items);
    }

    fn drop_unused_state(&mut self, state: u64) {
        if self.states.get(&state).is_some_and(|s| s.refs == 0) {
            self.states.remove(&state);
        }
    }

    /// Inserts items after item `after` (or at the front of its queue while it runs), each
    /// after the one before, run for its client (cmdq_insert_after). `state` None shares
    /// `after`'s state.
    fn insert_items(core: &mut crate::Core, after: &Item, state: Option<u64>, items: Vec<Item>) {
        let q = &mut core.queue;
        let state = state.unwrap_or(after.state);
        let queue = q.queues.entry(after.queue).or_default();
        let mut at = queue
            .iter()
            .position(|i| i.id == after.id)
            .map_or(0, |p| p + 1);
        let mut linked = Vec::new();
        for mut item in items {
            item.client = after.client;
            item.queue = after.queue;
            linked.push(item);
        }
        for mut item in linked {
            q.link(&mut item, state);
            if matches!(item.work, Work::Command { .. }) {
                item.group = after.group;
            }
            let queue = q.queues.entry(after.queue).or_default();
            queue.insert(at, item);
            at += 1;
        }
        q.drop_unused_state(state);
    }

    /// Runs `actions` next, right after the item `after` and with its state (its client,
    /// target and event), as cmdq_insert_after does: how a handler acts.
    pub fn insert_after(core: &mut crate::Core, after: &Item, actions: Vec<Action>) {
        let items = actions.into_iter().flat_map(Item::of_action).collect();
        Queue::insert_items(core, after, None, items);
    }

    /// Inserts actions (a key's binding) after `after` with a state of their own made from
    /// `origin`: the key's event, target and flags (key_bindings_dispatch's cmdq_new_state).
    pub fn insert_after_with(
        core: &mut crate::Core,
        after: &Item,
        origin: Origin,
        actions: Vec<Action>,
    ) {
        let items = actions.into_iter().flat_map(Item::of_action).collect();
        let state = core.queue.new_state(origin);
        Queue::insert_items(core, after, Some(state), items);
    }

    /// Inserts items (a callback, a config's commands) after `after`, sharing its state.
    pub fn insert_items_after(core: &mut crate::Core, after: &Item, items: Vec<Item>) {
        Queue::insert_items(core, after, None, items);
    }

    /// The same for an item known only by its number (one that is waiting: config load's next
    /// file, a prompt's or confirm's answer, display-panes' pick), sharing its state. The
    /// number of the last item inserted, or None if `after` is no longer queued.
    pub fn insert_items_after_id(
        core: &mut crate::Core,
        after: u64,
        items: Vec<Item>,
    ) -> Option<u64> {
        let (queue, at, state, client, group) =
            core.queue.queues.iter().find_map(|(q, items)| {
                items
                    .iter()
                    .position(|i| i.id == after)
                    .map(|p| (*q, p, items[p].state, items[p].client, items[p].group))
            })?;
        let q = &mut core.queue;
        let mut at = at + 1;
        let mut last = None;
        for mut item in items {
            item.client = client;
            item.queue = queue;
            q.link(&mut item, state);
            if matches!(item.work, Work::Command { .. }) {
                item.group = group;
            }
            last = Some(item.id);
            q.queues.entry(queue).or_default().insert(at, item);
            at += 1;
        }
        q.drop_unused_state(state);
        last
    }

    /// Runs `actions` right after the item numbered `after`, with its state.
    pub fn insert_after_id(
        core: &mut crate::Core,
        after: u64,
        actions: Vec<Action>,
    ) -> Option<u64> {
        let items = actions.into_iter().flat_map(Item::of_action).collect();
        Queue::insert_items_after_id(core, after, items)
    }

    /// The same, once `delay` has passed (a compiled pause: double-click's copy waits 0.3 s
    /// so the selection shows). The item does not wait for it; the actions run on its queue
    /// for its client with its origin.
    pub fn insert_after_delay(
        core: &mut crate::Core,
        after: &Item,
        delay: Duration,
        actions: Vec<Action>,
    ) {
        let origin = after.origin(core);
        let q = &mut core.queue;
        q.next_id += 1;
        let timer = q.next_id;
        q.delayed.push((
            Instant::now() + delay,
            timer,
            after.queue,
            after.client,
            origin,
            actions,
        ));
        core.reactor.timer(timer | DELAY_TIMER, delay);
    }

    /// A delayed insert's timer fired (the loop passes every timer it doesn't own here first):
    /// its actions are queued. Returns whether the timer was the queue's.
    pub fn timer(core: &mut crate::Core, timer: u64) -> bool {
        if timer & DELAY_TIMER == 0 {
            return false;
        }
        let id = timer & !DELAY_TIMER;
        let Some(at) = core.queue.delayed.iter().position(|d| d.1 == id) else {
            return false;
        };
        let (_, _, queue, client, origin, actions) = core.queue.delayed.remove(at);
        let items = actions.into_iter().flat_map(Item::of_action).collect();
        Queue::append_with(core, queue, client, origin, items);
        true
    }

    /// Queues the hook `name`'s actions after `item` (or on the global queue), each with a
    /// state of its own that runs no hooks, for the event `facts` describes and with
    /// `current` as its target (cmdq_insert_hook). Nothing if the hook has no actions or
    /// `item`'s state runs none.
    pub fn insert_hook(
        core: &mut crate::Core,
        item: Option<&Item>,
        session: Option<SessionId>,
        current: Found,
        mut facts: HookFacts,
    ) {
        if let Some(item) = item {
            if core
                .queue
                .states
                .get(&item.state)
                .is_some_and(|s| s.flags & STATE_NO_HOOKS != 0)
            {
                return;
            }
        }
        let actions = hook_actions(core, session, &facts.hook);
        if actions.is_empty() {
            return;
        }
        // The subject is the target when the event named none.
        if facts.pane.is_none() && facts.tab.is_none() && facts.session.is_none() {
            facts.pane = current.pane;
            facts.tab = current.tab;
            facts.session = current.session;
        }
        let origin = Origin {
            current,
            event: item.and_then(|i| i.event.clone()),
            flags: STATE_NO_HOOKS,
            answer: None,
            hook: Some(facts),
            file: None,
            terminal_foreground: None,
        };
        let items: Vec<Item> = actions.into_iter().flat_map(Item::of_action).collect();
        match item {
            Some(after) => {
                let state = core.queue.new_state(origin);
                Queue::insert_items(core, after, Some(state), items);
            }
            None => Queue::append_with(core, None, None, origin, items),
        }
    }

    /// Resumes a waiting item (cmdq_continue); the loop runs it on its next pass.
    pub fn continue_item(core: &mut crate::Core, id: u64) {
        for queue in core.queue.queues.values_mut() {
            if let Some(item) = queue.iter_mut().find(|i| i.id == id) {
                item.waiting = false;
                return;
            }
        }
    }

    /// Gives a waiting item's output (something it printed, failed with or answered once it
    /// was woken) to `f`, then delivers it.
    pub fn with_item(core: &mut crate::Core, id: u64, f: impl FnOnce(&mut Item)) {
        let mut found = None;
        for (key, queue) in core.queue.queues.iter_mut() {
            if let Some(p) = queue.iter().position(|i| i.id == id) {
                found = Some((*key, p));
                break;
            }
        }
        let Some((key, p)) = found else { return };
        let mut item = core.queue.queues.get_mut(&key).unwrap().remove(p).unwrap();
        f(&mut item);
        deliver(core, &mut item);
        core.queue.queues.entry(key).or_default().insert(p, item);
    }

    /// Whether item `id` waits and is all its queue has left to run but a callback named
    /// `callback` after it (cmdq_waits_last: a command client's done callback).
    pub fn waits_last(core: &crate::Core, id: u64, callback: &str) -> bool {
        for queue in core.queue.queues.values() {
            let Some(p) = queue.iter().position(|i| i.id == id) else {
                continue;
            };
            if !queue[p].waiting {
                return false;
            }
            return match queue.get(p + 1) {
                None => true,
                Some(next) => {
                    matches!(next.work, Work::Callback(name, _) if name == callback)
                        && queue.len() == p + 2
                }
            };
        }
        false
    }

    /// A gone client's commands not run yet are dropped; its callbacks still run (so its
    /// done callback ends it). Whether anything is left on its queue (cmdq_drop_commands).
    pub fn drop_commands(core: &mut crate::Core, client: ClientId) -> bool {
        let mut removed = Vec::new();
        if let Some(queue) = core.queue.queues.get_mut(&Some(client)) {
            let mut kept = VecDeque::new();
            for item in queue.drain(..) {
                if !item.fired && !matches!(item.work, Work::Callback(..)) {
                    removed.push(item);
                } else {
                    kept.push_back(item);
                }
            }
            *queue = kept;
        }
        for item in removed {
            remove(core, item);
        }
        Queue::running(core, Some(client)).is_some() || !Queue::is_empty(core, Some(client))
    }

    /// A client's queue goes with it (cmdq_free); anything still on it is a bug the server
    /// reports, as tmux's fatal "queue not empty" did, by dropping it.
    pub fn free(core: &mut crate::Core, client: ClientId) {
        core.queue.running.remove(&Some(client));
        if let Some(q) = core.queue.queues.remove(&Some(client)) {
            for item in q {
                remove(core, item);
            }
        }
    }

    /// Whether a client's (or the global) queue is empty (cmdq_empty).
    pub fn is_empty(core: &crate::Core, client: Option<ClientId>) -> bool {
        core.queue.queues.get(&client).is_none_or(|q| q.is_empty())
            && !core.queue.running.contains_key(&client)
    }

    /// The item a queue is running, if it isn't waiting (cmdq_running).
    /// Whether the item running now runs without hooks (its state's STATE_NO_HOOKS): a
    /// hook's own commands.
    pub fn running_without_hooks(core: &crate::Core) -> bool {
        core.queue.running.values().any(|r| {
            core.queue
                .queues
                .values()
                .flat_map(|q| q.iter())
                .find(|i| i.id == r.0)
                .and_then(|i| core.queue.states.get(&i.state))
                .is_some_and(|st| st.flags & STATE_NO_HOOKS != 0)
        })
    }

    pub fn running(core: &crate::Core, client: Option<ClientId>) -> Option<u64> {
        core.queue.running.get(&client).map(|r| r.0)
    }

    /// Runs the global queue, then every client's (cmdq_next for each); the number of items
    /// run. The server loop may call `next` itself to run only clients that are identified.
    pub fn run(core: &mut crate::Core) -> u32 {
        let mut n = Queue::next(core, None);
        let clients: Vec<ClientId> = core.queue.queues.keys().flatten().copied().collect();
        for c in clients {
            n += Queue::next(core, Some(c));
        }
        n
    }

    /// Runs one queue until it is empty or its first item waits (cmdq_next); the number of
    /// items run.
    pub fn next(core: &mut crate::Core, client: Option<ClientId>) -> u32 {
        let mut items = 0;
        loop {
            let Some(queue) = core.queue.queues.get_mut(&client) else {
                break;
            };
            let Some(front) = queue.front() else { break };
            // An item waits until something outside clears the flag.
            if front.waiting {
                break;
            }
            let mut item = queue.pop_front().unwrap();

            // Items fire once; once fired, a wait is ended only from outside.
            if !item.fired {
                core.queue.running.insert(client, (item.id, false));
                let mut hold_error = None;
                if let (Some(c), Work::Command { .. }) = (client, &item.work) {
                    let entry = entry_of(core, &mut item);
                    if entry.is_some_and(|e| e.flags & WAITS_RESTORE != 0) {
                        if let Some(outlet) = core.queue.outlet {
                            match (outlet.restore_hold)(core, &item, c) {
                                Ok(true) => {
                                    item.waiting = true;
                                    core.queue.running.remove(&client);
                                    core.queue
                                        .queues
                                        .entry(client)
                                        .or_default()
                                        .push_front(item);
                                    break;
                                }
                                Ok(false) => {}
                                Err(cause) => hold_error = Some(cause),
                            }
                        }
                    }
                }
                // The state's current target as it is now: an item before may have moved it.
                if let Some(s) = core.queue.states.get(&item.state) {
                    item.current = s.current;
                }
                item.time = Some(SystemTime::now());
                core.queue.number += 1;
                item.number = core.queue.number;

                let retval = match &item.work {
                    Work::Command { .. } => {
                        let retval = match hold_error {
                            Some(cause) => {
                                item.error(&cause);
                                CmdResult::Error
                            }
                            None => fire_command(core, &mut item),
                        };
                        // An error drops the rest of the command's group.
                        if retval == CmdResult::Error {
                            remove_group(core, client, item.group);
                        }
                        retval
                    }
                    Work::Handler(name) => {
                        let name = *name;
                        fire_handler(core, &mut item, name)
                    }
                    Work::Callback(..) => {
                        let Work::Callback(name, mut cb) =
                            std::mem::replace(&mut item.work, Work::Handler("callback"))
                        else {
                            unreachable!()
                        };
                        let retval = cb(core, &mut item);
                        item.work = Work::Callback(name, cb);
                        retval
                    }
                };
                item.fired = true;
                deliver(core, &mut item);
                write_back(core, &item);
                core.queue.running.remove(&client);

                if retval == CmdResult::Wait {
                    item.waiting = true;
                    core.queue
                        .queues
                        .entry(client)
                        .or_default()
                        .push_front(item);
                    break;
                }
                items += 1;
            }
            remove(core, item);
        }
        items
    }
}

/// The bit a delayed insert's timer number carries, so the loop can tell the queue's timers.
pub const DELAY_TIMER: u64 = 1 << 62;

/// A command's after- hook: after- and its noun and verb joined by a hyphen
/// (after-pane-split) once the options table has that hook, else after- and its old name
/// (cmdq_after_hook_name).
fn after_hook_name(core: &crate::Core, entry: &CommandEntry) -> String {
    let name = format!("after-{}-{}", entry.noun, entry.verb);
    if crate::options::table_find(core, &name).is_some() {
        return name;
    }
    match entry.old_name {
        Some(old) => format!("after-{old}"),
        None => name,
    }
}

/// A hook's actions (cmdq_insert_hook's options_get): the session's hook option, or the
/// global session options' when it has none, each array item's actions in order.
fn hook_actions(core: &crate::Core, session: Option<SessionId>, name: &str) -> Vec<Action> {
    use crate::options::{get_item, Place, Value};
    let place = match session {
        Some(s) if core.sessions.contains_key(&s) => Place::Session(s),
        _ => Place::GlobalSession,
    };
    let Some((_, item)) = get_item(core, place, name) else {
        return Vec::new();
    };
    let mut actions = Vec::new();
    match &item.value {
        Value::Array(items) => {
            for v in items.values() {
                if let Value::Commands(c) = v {
                    actions.extend(c.iter().cloned());
                }
            }
        }
        Value::Commands(c) => actions.extend(c.iter().cloned()),
        _ => {}
    }
    actions
}

/// The entry a command item runs, found from its request's command name if not yet known.
fn entry_of(core: &crate::Core, item: &mut Item) -> Option<&'static CommandEntry> {
    let Work::Command { request, entry } = &mut item.work else {
        return None;
    };
    if entry.is_none() {
        let name = super::parse::request_command(request);
        let (noun, verb) = name.split_once(' ').unwrap_or((name, ""));
        *entry = core.registry.find(noun, verb);
        if let Some(e) = entry {
            if !item.name.contains(' ') {
                item.name = format!("[{} {}/{}]", e.noun, e.verb, item.id);
            }
        }
    }
    *entry
}

/// The text a command is shown by in the message log: its words.
fn command_text(item: &Item) -> String {
    match item.request() {
        Some(r) => super::parse::request_line(r),
        None => item.name.clone(),
    }
}

/// The message log's line for a command run (cmdq_add_message).
fn add_message(core: &mut crate::Core, item: &Item) {
    let text = command_text(item);
    let line = match item.client.and_then(|c| core.client(c)) {
        Some(c) => match &item.event {
            Some(e) if c.session.is_some() && e.key.0 != ordos_platform::keys::KEYC_NONE => {
                format!("{} key {}: {}", c.name, crate::keys::key_name(e.key), text)
            }
            _ => format!("{} command: {}", c.name, text),
        },
        None => format!("command: {text}"),
    };
    message(core, &line);
}

fn message(core: &mut crate::Core, line: &str) {
    match core.queue.outlet {
        Some(o) => (o.message)(core, line),
        None => core
            .queue
            .undelivered
            .push(Undelivered::Message(line.to_string())),
    }
}

/// Fills a hook's request from its event: each `Program.from_event` argument takes its field's
/// value from the event's subject (cmd_fill_event_args); one with no value is empty.
fn fill_event_args(core: &crate::Core, item: &mut Item) {
    let Some(facts) = item.hook.clone() else {
        return;
    };
    let current = item.current;
    let client = item.client;
    let Work::Command { request, .. } = &mut item.work else {
        return;
    };
    let Some(program) = program_mut(request) else {
        return;
    };
    if program.from_event.is_empty() {
        return;
    }
    let ctx = event_context(core, &facts, current, client);
    for arg in program.from_event.clone() {
        let name = at_language::Field::try_from(arg.field)
            .map(|f| {
                f.as_str_name()
                    .trim_start_matches("FIELD_")
                    .to_ascii_lowercase()
            })
            .unwrap_or_default();
        let value = event_value(core, &ctx, &facts, &name).unwrap_or_default();
        if let Some(slot) = program.argv.get_mut(arg.index as usize) {
            *slot = value;
        }
    }
}

/// The program a request runs, where it has one.
pub fn program_mut(request: &mut Request) -> Option<&mut at_language::Program> {
    use Request as R;
    match request {
        R::TabNew(r) => r.program.as_mut(),
        R::PaneSplit(r) => r.program.as_mut(),
        R::SessionNew(r) => r.program.as_mut(),
        R::PaneRespawn(r) => r.program.as_mut(),
        R::RoleStart(r) => r.program.as_mut(),
        R::OutsideOpen(r) => r.program.as_mut(),
        R::PopupOpen(r) => r.program.as_mut(),
        R::TabRespawn(r) => r.program.as_mut(),
        _ => None,
    }
}

/// What a hook's event is about (cmd_event_formats): the pane it names while it exists, else
/// the current target when the event named nothing, else its tab and session.
fn event_context(
    core: &crate::Core,
    facts: &HookFacts,
    current: Found,
    client: Option<ClientId>,
) -> crate::format::Context {
    let hooked = facts.pane.is_some() || facts.tab.is_some() || facts.session.is_some();
    let found = if let Some(p) = facts.pane.filter(|p| core.panes.contains_key(p)) {
        super::find::from_pane(core, p)
    } else if !hooked && super::find::valid(core, &current) {
        Some(current)
    } else if let Some(t) = facts.tab.filter(|t| core.tabs.contains_key(t)) {
        match facts.session.filter(|s| core.sessions.contains_key(s)) {
            Some(s) => super::find::from_session_tab(core, s, t),
            None => super::find::from_tab(core, t),
        }
    } else {
        facts
            .session
            .filter(|s| core.sessions.contains_key(s))
            .map(|s| super::find::from_session(core, s))
    };
    let found = found.unwrap_or_default();
    crate::format::Context {
        client,
        session: found.session,
        tab: found.tab,
        pane: found.pane,
    }
}

/// A field's value for a hook's action: the subject's ids and names as the event captured
/// them, else the field as the subject has it now (cmd_event_value).
fn event_value(
    core: &crate::Core,
    ctx: &crate::format::Context,
    facts: &HookFacts,
    field: &str,
) -> Option<String> {
    let captured = match field {
        "pane_id" => facts.pane.map(|p| p.to_string()),
        "window_id" | "tab_id" => facts.tab.map(|t| t.to_string()),
        "window_name" | "tab_name" => facts.tab_name.clone(),
        "session_id" => facts.session.map(|s| s.to_string()),
        "session_name" => facts.session_name.clone(),
        "client_name" => facts.client.clone(),
        _ => None,
    };
    if captured.is_some() {
        return captured;
    }
    if field.is_empty() {
        return None;
    }
    Some(crate::format::expand(core, ctx, &format!("#{{{field}}}")))
}

/// Runs a command item (cmdq_fire_command).
fn fire_command(core: &mut crate::Core, item: &mut Item) -> CmdResult {
    let saved = item.client;
    // A Batch (a key bind's `\;` chain) is its requests, run next in order with this state.
    if let Some(Request::Batch(b)) = item.request() {
        let actions = b
            .requests
            .iter()
            .filter_map(|r| r.request.clone())
            .map(Action::Request)
            .collect();
        Queue::insert_after(core, item, actions);
        return CmdResult::Normal;
    }
    fill_event_args(core, item);
    let Some(entry) = entry_of(core, item) else {
        let name = item
            .request()
            .map(super::parse::request_command)
            .unwrap_or("");
        item.error(&format!("unknown command: {name}"));
        let answer = error_answer(
            at_language::ErrorKind::ErrorUnknownRequest,
            "unknown command",
        );
        item.answer(answer);
        return CmdResult::Error;
    };

    if core.config_finished {
        add_message(core, item);
        core.raise(crate::events::Event::CommandRun {
            noun_verb: format!("{} {}", entry.noun, entry.verb),
        });
    }

    // A command from a client below the server's integrity level runs only if allowed. Its
    // commands carry the state that says so, and anything queued for it too, but a hook's,
    // which runs what the person set.
    let flags = core.queue.states.get(&item.state).map_or(0, |s| s.flags);
    if let Some(c) = saved.and_then(|c| core.client(c)) {
        if c.low_trust && flags & STATE_NO_HOOKS == 0 {
            if let Some(s) = core.queue.states.get_mut(&item.state) {
                s.flags |= STATE_LOW_TRUST;
            }
            item.low_trust = true;
        }
    }
    let retval = 'run: {
        if item.low_trust {
            if let Some(gate) = core.registry.gate {
                if let Err(cause) = gate(core, item) {
                    item.error(&cause);
                    break 'run CmdResult::Error;
                }
            }
        }

        if item.client.is_none() {
            item.client = super::find::current_client(core, item);
        }
        // A command that names a client (-c or -t) finds it itself (find::client).
        item.target_client = super::find::current_client(core, item);

        let retval = (entry.exec)(core, item);
        if let Some(o) = core.queue.outlet {
            (o.changed)(core);
        }
        if retval == CmdResult::Error {
            break 'run retval;
        }

        if entry.flags & AFTER_HOOK != 0 {
            if let Some(fs) = hook_target(core, item) {
                let hook = after_hook_name(core, entry);
                let facts = HookFacts {
                    hook,
                    ..Default::default()
                };
                Queue::insert_hook(core, Some(item), fs.session, fs, facts);
            }
        }
        retval
    };

    item.client = saved;
    if retval == CmdResult::Error {
        let fs = hook_target(core, item);
        let facts = HookFacts {
            hook: "command-error".to_string(),
            ..Default::default()
        };
        Queue::insert_hook(
            core,
            Some(item),
            fs.and_then(|f| f.session),
            fs.unwrap_or_default(),
            facts,
        );
    }
    retval
}

/// What an after- or command-error hook targets: the command's target, else the state's
/// current target, else the client's.
fn hook_target(core: &crate::Core, item: &Item) -> Option<Found> {
    if super::find::valid(core, &item.target) {
        Some(item.target)
    } else if super::find::valid(core, &item.current) {
        Some(item.current)
    } else {
        item.client.and_then(|c| super::find::from_client(core, c))
    }
}

/// Runs a handler item: the registry's handler by name.
fn fire_handler(core: &mut crate::Core, item: &mut Item, name: &str) -> CmdResult {
    if item.client.is_none() {
        item.client = super::find::current_client(core, item);
    }
    item.target_client = item.client;
    let Some(run) = core.registry.find_handler(name).map(|h| h.run) else {
        item.error(&format!("no handler: {name}"));
        return CmdResult::Error;
    };
    run(core, item)
}

/// The item's state takes what its command changed: the current target, for the items after
/// it.
fn write_back(core: &mut crate::Core, item: &Item) {
    if let Some(s) = core.queue.states.get_mut(&item.state) {
        s.current = item.current;
    }
}

/// Removes the rest of a group from a queue (cmdq_remove_group).
fn remove_group(core: &mut crate::Core, queue: Option<ClientId>, group: u32) {
    if group == 0 {
        return;
    }
    let Some(q) = core.queue.queues.get_mut(&queue) else {
        return;
    };
    let mut gone = Vec::new();
    let mut kept = VecDeque::new();
    for item in q.drain(..) {
        if item.group == group && !item.fired {
            gone.push(item);
        } else {
            kept.push_back(item);
        }
    }
    *q = kept;
    for item in gone {
        remove(core, item);
    }
}

/// An item is done: its state loses it, and a tool's answer goes once the last item of its
/// request is done (cmdq_remove).
fn remove(core: &mut crate::Core, item: Item) {
    let state = item.state;
    let Some(s) = core.queue.states.get_mut(&state) else {
        return;
    };
    s.refs = s.refs.saturating_sub(1);
    if s.refs != 0 {
        return;
    }
    let s = core.queue.states.remove(&state).unwrap();
    if let Some((request, slot)) = s.answer {
        let answer = slot.finish();
        match core.registry.answer_sink {
            Some(sink) => sink(core, request, answer),
            None => core.queue.answered.push((request, answer)),
        }
    }
}

/// Delivers what an item gave: into its tool's answer, or to its client, the message log and
/// the config's errors (cmdq_print, cmdq_error).
fn deliver(core: &mut crate::Core, item: &mut Item) {
    let out = std::mem::take(&mut item.out);
    for o in out {
        if let Some((_, slot)) = core
            .queue
            .states
            .get_mut(&item.state)
            .and_then(|s| s.answer.as_mut())
        {
            match o {
                Out::Print(text) => slot.output.push(text),
                Out::Error(msg) => {
                    slot.put(error_answer(at_language::ErrorKind::ErrorFailed, &msg));
                    log_failed(core, item, &msg);
                }
                Out::NotFound => {
                    if let Some(Answer {
                        answer: Some(at_language::answer::Answer::Error(e)),
                    }) = slot.answer.as_mut()
                    {
                        e.kind = at_language::ErrorKind::ErrorNotFound as i32;
                    }
                }
                Out::Answer(a) => slot.put(a),
            }
            continue;
        }
        match o {
            Out::Print(text) => match (core.queue.outlet, item.client) {
                (Some(outlet), Some(c)) => (outlet.print)(core, c, &text),
                (_, c) => core.queue.undelivered.push(Undelivered::Print(c, text)),
            },
            Out::Error(msg) => {
                log_failed(core, item, &msg);
                error_to(core, item, &msg);
            }
            Out::NotFound | Out::Answer(_) => {}
        }
    }
}

fn log_failed(core: &mut crate::Core, item: &mut Item, msg: &str) {
    let command = entry_of(core, item).map(|e| format!("{} {}", e.noun, e.verb));
    if let Some(o) = core.queue.outlet {
        (o.failed)(core, command.as_deref(), msg);
    }
}

/// An error with no tool to answer: the config's errors with no client, a command-line
/// client's stderr, an attached client's status line with its first letter upper case.
fn error_to(core: &mut crate::Core, item: &Item, msg: &str) {
    let outlet = core.queue.outlet;
    let Some(c) = item.client.and_then(|c| core.client(c)) else {
        message(core, &format!("command error: {msg}"));
        let (file, line) = item.file.clone().unwrap_or_default();
        let cause = format!("{file}:{line}: {msg}");
        match outlet {
            Some(o) => (o.config_cause)(core, &cause),
            None => core.queue.undelivered.push(Undelivered::ConfigCause(cause)),
        }
        return;
    };
    let (id, name, attached) = (c.id, c.name.clone(), c.session.is_some());
    if !attached {
        message(core, &format!("{name} message: {msg}"));
        match outlet {
            Some(o) => (o.error)(core, id, msg),
            None => core
                .queue
                .undelivered
                .push(Undelivered::Error(id, msg.to_string())),
        }
    } else {
        let mut upper = msg.to_string();
        if let Some(first) = upper.get(0..1) {
            let first = first.to_ascii_uppercase();
            upper.replace_range(0..1, &first);
        }
        match outlet {
            Some(o) => (o.status)(core, id, &upper),
            None => core.queue.undelivered.push(Undelivered::Status(id, upper)),
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::command::testing;
    use crate::command::{CmdResult, CommandEntry, TargetKind};
    use std::cell::RefCell;

    thread_local! {
        static RAN: RefCell<Vec<String>> = const { RefCell::new(Vec::new()) };
    }
    fn ran() -> Vec<String> {
        RAN.with(|r| r.borrow_mut().drain(..).collect())
    }
    fn note(s: String) {
        RAN.with(|r| r.borrow_mut().push(s));
    }

    /// A request whose message names the test command it is.
    fn req(text: &str) -> Request {
        Request::MessageShow(at_language::MessageShow {
            text: text.to_string(),
            ..Default::default()
        })
    }
    fn text(item: &Item) -> String {
        match item.request() {
            Some(Request::MessageShow(m)) => m.text.clone(),
            _ => String::new(),
        }
    }

    fn run_ok(core: &mut crate::Core, item: &mut Item) -> CmdResult {
        if let Some(Request::PaneSplit(p)) = item.request() {
            note(p.program.as_ref().unwrap().argv.join(","));
            return CmdResult::Normal;
        }
        let t = text(item);
        note(t.clone());
        match t.as_str() {
            "fail" => {
                item.error("it failed");
                CmdResult::Error
            }
            "wait" => CmdResult::Wait,
            "print" => {
                item.print("printed");
                CmdResult::Normal
            }
            "mark" => {
                item.current.pane = Some(PaneId(9));
                CmdResult::Normal
            }
            "seen" => {
                note(format!("current {:?}", item.current.pane));
                CmdResult::Normal
            }
            "handler" => {
                let after: &Item = item;
                Queue::insert_after(
                    core,
                    after,
                    vec![Action::Handler("h1"), Action::Handler("h2")],
                );
                CmdResult::Normal
            }
            _ => CmdResult::Normal,
        }
    }

    static CMD: CommandEntry = CommandEntry {
        piece: "sessions",
        noun: "message",
        verb: "show",
        old_name: Some("display-message"),
        alias: None,
        usage: "",
        target: TargetKind::None,
        flags: 0,
        exec: run_ok,
    };
    static HOOKED: CommandEntry = CommandEntry {
        piece: "sessions",
        noun: "key",
        verb: "bind",
        old_name: Some("bind-key"),
        alias: None,
        usage: "",
        target: TargetKind::None,
        flags: AFTER_HOOK,
        exec: run_ok,
    };

    fn items(texts: &[&str]) -> Vec<Item> {
        texts
            .iter()
            .map(|t| Item::with_entry(&CMD, req(t)))
            .collect()
    }

    fn handler(_: &mut crate::Core, item: &mut Item) -> CmdResult {
        if let Work::Handler(n) = &item.work {
            note(n.to_string());
        }
        CmdResult::Normal
    }

    fn add_handler(core: &mut crate::Core, name: &'static str) {
        core.registry.handler(crate::keys::handlers::Handler {
            name,
            note: "",
            tags: "",
            listed: false,
            run: handler,
        });
    }

    #[test]
    fn items_run_in_order_and_an_error_drops_the_rest_of_its_group() {
        let mut core = testing::core();
        Queue::append_with(
            &mut core,
            None,
            None,
            Origin::default(),
            items(&["a", "fail", "b"]),
        );
        Queue::append_with(&mut core, None, None, Origin::default(), items(&["c"]));
        assert_eq!(Queue::run(&mut core), 3);
        assert_eq!(ran(), ["a", "fail", "c"]);
        assert!(Queue::is_empty(&core, None));
        // No client: the message log and the config's errors.
        assert_eq!(
            core.queue.undelivered,
            [
                Undelivered::Message("command error: it failed".into()),
                Undelivered::ConfigCause(":0: it failed".into()),
            ]
        );
    }

    #[test]
    fn a_waiting_item_holds_its_queue_until_continued() {
        let mut core = testing::core();
        Queue::append_with(
            &mut core,
            None,
            None,
            Origin::default(),
            items(&["wait", "after"]),
        );
        Queue::run(&mut core);
        assert_eq!(ran(), ["wait"]);
        let id = core.queue.ids(None)[0];
        Queue::run(&mut core);
        assert!(ran().is_empty(), "still waiting");
        Queue::continue_item(&mut core, id);
        Queue::run(&mut core);
        assert_eq!(ran(), ["after"], "the waiting item is not run again");
        assert!(Queue::is_empty(&core, None));
    }

    #[test]
    fn a_command_moves_the_current_target_for_those_after_it() {
        let mut core = testing::core();
        Queue::append_with(
            &mut core,
            None,
            None,
            Origin::default(),
            items(&["mark", "seen"]),
        );
        Queue::append_with(&mut core, None, None, Origin::default(), items(&["seen"]));
        Queue::run(&mut core);
        assert_eq!(
            ran(),
            [
                "mark",
                "seen",
                "current Some(PaneId(9))",
                "seen",
                "current None"
            ]
        );
    }

    #[test]
    fn handlers_inserted_after_run_next_in_order() {
        let mut core = testing::core();
        add_handler(&mut core, "h1");
        add_handler(&mut core, "h2");
        Queue::append_with(
            &mut core,
            None,
            None,
            Origin::default(),
            items(&["handler", "last"]),
        );
        Queue::run(&mut core);
        assert_eq!(ran(), ["handler", "h1", "h2", "last"]);
    }

    #[test]
    fn a_sequence_runs_each_action() {
        let mut core = testing::core();
        add_handler(&mut core, "h1");
        let seq = Action::Sequence(vec![Action::Handler("h1"), Action::Handler("h1")]);
        Queue::run_actions(&mut core, None, Origin::default(), vec![seq]);
        Queue::run(&mut core);
        assert_eq!(ran(), ["h1", "h1"]);
    }

    #[test]
    fn a_tool_is_answered_once_its_commands_are_done() {
        let mut core = testing::core();
        let tool = |n| Origin {
            answer: Some(n),
            ..Default::default()
        };
        Queue::append_with(&mut core, None, None, tool(1), items(&["print", "print"]));
        Queue::append_with(&mut core, None, None, tool(2), items(&["a"]));
        Queue::append_with(&mut core, None, None, tool(3), items(&["fail"]));
        Queue::run(&mut core);
        ran();
        use at_language::answer::Answer as A;
        let answered: Vec<(u64, Option<A>)> = core
            .queue
            .answered
            .drain(..)
            .map(|(n, a)| (n, a.answer))
            .collect();
        assert_eq!(
            answered,
            [
                (
                    1,
                    Some(A::Output(at_language::Output {
                        lines: vec!["printed".into(), "printed".into()]
                    }))
                ),
                (2, Some(A::Done(at_language::Done {}))),
                (
                    3,
                    Some(A::Error(at_language::Error {
                        kind: 0,
                        message: "it failed".into()
                    }))
                ),
            ]
        );
        assert!(
            core.queue.undelivered.is_empty(),
            "a tool's errors go only to it"
        );
    }

    #[test]
    fn an_error_answer_stays() {
        let mut slot = AnswerSlot::default();
        slot.put(error_answer(at_language::ErrorKind::ErrorFailed, "x"));
        slot.put(Answer {
            answer: Some(at_language::answer::Answer::Done(at_language::Done {})),
        });
        assert!(is_error(&slot.answer));
    }

    #[test]
    fn errors_reach_a_command_line_client_or_an_attached_ones_status_line() {
        let mut core = testing::core();
        let s = testing::session(&mut core, 1, "main", 0);
        testing::tab(&mut core, s, 1, 1, "edit", 1, 1);
        let cli = testing::client(&mut core, 1, "client-1", None);
        let att = testing::client(&mut core, 2, "client-2", Some(s));
        Queue::append(&mut core, Some(cli), Item::with_entry(&CMD, req("fail")));
        Queue::append(&mut core, Some(att), Item::with_entry(&CMD, req("fail")));
        Queue::append(&mut core, Some(att), Item::with_entry(&CMD, req("print")));
        Queue::run(&mut core);
        assert_eq!(
            core.queue.undelivered,
            [
                Undelivered::Message("client-1 message: it failed".into()),
                Undelivered::Error(cli, "it failed".into()),
                Undelivered::Status(att, "It failed".into()),
                Undelivered::Print(Some(att), "printed".into()),
            ]
        );
    }

    #[test]
    fn a_low_trust_client_meets_the_gate() {
        fn refuse(_: &crate::Core, _: &Item) -> Result<(), String> {
            Err("not at Low".into())
        }
        let mut core = testing::core();
        core.registry.gate = Some(refuse);
        let c = testing::client(&mut core, 1, "client-1", None);
        core.clients.get_mut(&c).unwrap().low_trust = true;
        Queue::append(&mut core, Some(c), Item::with_entry(&CMD, req("a")));
        Queue::run(&mut core);
        assert!(ran().is_empty(), "never ran");
        assert!(core
            .queue
            .undelivered
            .contains(&Undelivered::Error(c, "not at Low".into())));
    }

    #[test]
    fn callbacks_and_waits_last() {
        let mut core = testing::core();
        let c = testing::client(&mut core, 1, "client-1", None);
        let mut q = items(&["wait"]);
        q.push(Item::callback(
            "done",
            Box::new(|_, item| {
                note(format!("done {:?}", item.client));
                CmdResult::Normal
            }),
        ));
        Queue::append_with(&mut core, Some(c), Some(c), Origin::default(), q);
        Queue::run(&mut core);
        let id = core.queue.ids(Some(c))[0];
        assert!(Queue::waits_last(&core, id, "done"));
        assert!(!Queue::waits_last(&core, id, "other"));
        // A gone client's commands go, its callbacks stay.
        Queue::append(&mut core, Some(c), Item::with_entry(&CMD, req("never")));
        assert!(Queue::drop_commands(&mut core, c));
        assert_eq!(core.queue.ids(Some(c)).len(), 2);
        Queue::continue_item(&mut core, id);
        Queue::run(&mut core);
        assert_eq!(ran(), ["wait", "done Some(ClientId(1))"]);
    }

    #[test]
    fn an_after_hook_runs_its_option_s_actions_with_the_event_filled() {
        let mut core = testing::core();
        let s = testing::session(&mut core, 1, "main", 0);
        testing::tab(&mut core, s, 1, 1, "edit", 3, 1);
        static SPLIT: CommandEntry = CommandEntry {
            piece: "sessions",
            noun: "pane",
            verb: "split",
            old_name: Some("split-window"),
            alias: None,
            usage: "",
            target: TargetKind::Pane,
            flags: 0,
            exec: run_ok,
        };
        let split = Request::PaneSplit(at_language::PaneSplit {
            program: Some(at_language::Program {
                argv: vec!["tool".into(), String::new()],
                from_event: vec![at_language::ArgFromEvent {
                    index: 1,
                    field: at_language::Field::PaneId as i32,
                }],
                ..Default::default()
            }),
            ..Default::default()
        });
        // The hook's item is given its entry here; in the server it is found by the
        // request's command name, which L1 generates.
        let hook_item = Item::with_entry(&SPLIT, split);
        let Work::Command { request, .. } = &hook_item.work else {
            unreachable!()
        };
        let entry = crate::options::table_find(&core, "after-key-bind").unwrap();
        crate::options::default(&mut core, crate::options::Place::GlobalSession, entry);
        crate::options::array_add_commands(
            &mut core,
            crate::options::Place::GlobalSession,
            "after-key-bind",
            None,
            vec![Action::Request(request.clone())],
        )
        .unwrap();
        let mut item = Item::with_entry(&HOOKED, req("bound"));
        item.target = crate::command::find::from_session(&core, s);
        Queue::append_with(&mut core, None, None, Origin::default(), vec![item]);
        // Run only the command: its hook is then queued after it.
        let first = core
            .queue
            .queues
            .get_mut(&None)
            .unwrap()
            .pop_front()
            .unwrap();
        let mut first = first;
        let r = fire_command(&mut core, &mut first);
        assert_eq!(r, CmdResult::Normal);
        assert_eq!(ran(), ["bound"]);
        let mut hook = core
            .queue
            .queues
            .get_mut(&None)
            .unwrap()
            .pop_front()
            .unwrap();
        assert_eq!(hook.hook.as_ref().unwrap().hook, "after-key-bind");
        assert_eq!(hook.hook.as_ref().unwrap().pane, Some(PaneId(3)));
        if let Work::Command { entry, .. } = &mut hook.work {
            *entry = Some(&SPLIT);
        }
        fire_command(&mut core, &mut hook);
        assert_eq!(ran(), ["tool,%3"]);
        // A hook's own commands run no hooks.
        assert!(core.queue.queues.get(&None).unwrap().is_empty());
    }

    #[test]
    fn a_batch_runs_its_requests_in_order_by_their_names() {
        let mut core = testing::core();
        core.registry.command("sessions", &CMD).unwrap();
        let batch = Request::Batch(at_language::Batch {
            requests: ["one", "two"]
                .iter()
                .map(|t| at_language::Request {
                    request: Some(req(t)),
                })
                .collect(),
        });
        Queue::append_with(
            &mut core,
            None,
            None,
            Origin::default(),
            vec![Item::command(batch), Item::command(req("three"))],
        );
        Queue::run(&mut core);
        assert_eq!(ran(), ["one", "two", "three"]);
    }
}
