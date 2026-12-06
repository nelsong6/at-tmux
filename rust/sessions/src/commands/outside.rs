//! What S7c's commands (key, option, hook, environment, config, channel, command, ordos,
//! sound) call in other areas, in one place, as S3's objects/needs.rs and S4's options/seams.rs
//! do: each function says whose it is and what the C called. When the owning area lands its
//! function, the body here becomes that call and nothing else in S7c changes.
//!
//! Also [`Run`]: what one of these commands needs of the queue item that runs it (its target,
//! client, trust, output, answer). The commands take `&mut dyn Run`, so their behaviour is
//! tested here without the queue (S5), and the queue item is one implementation of it.

use crate::command::queue::Item;
use crate::command::{CmdResult, Found};
use crate::ids::*;
use crate::keys::bindings::Action;
use crate::keys::KeyCode;
use crate::Core;
use at_language::target::Target as T;
use at_language::Target;

/// What a command of this area reads from, and says through, the item that runs it.
pub trait Run {
    /// cmdq_print: a line for a person (a tool's answer gets it as output).
    fn print(&mut self, text: &str);
    /// cmdq_error.
    fn error(&mut self, text: &str);
    /// cmdq_get_target: what -t found.
    fn target(&self) -> Found;
    /// cmdq_get_client: the client that sent the command, if any.
    fn client(&self) -> Option<ClientId>;
    /// cmdq_get_target_client.
    fn target_client(&self) -> Option<ClientId>;
    /// CMDQ_STATE_LOWTRUST (server-low.c).
    fn low_trust(&self) -> bool;
    /// The item's number, for continuing it once a wait is over.
    fn id(&self) -> u64;
    /// A tool asked, so a typed answer is wanted rather than printed lines (answer.c's sink).
    fn wants_answer(&self, core: &Core) -> bool;
    /// Gives the item its typed answer.
    fn answer(&mut self, answer: at_language::Answer);
}

impl Run for Item {
    fn print(&mut self, text: &str) {
        Item::print(self, text)
    }
    fn error(&mut self, text: &str) {
        Item::error(self, text)
    }
    fn target(&self) -> Found {
        self.target
    }
    fn client(&self) -> Option<ClientId> {
        self.client
    }
    fn target_client(&self) -> Option<ClientId> {
        self.target_client
    }
    fn low_trust(&self) -> bool {
        self.low_trust
    }
    fn id(&self) -> u64 {
        self.id
    }
    fn wants_answer(&self, core: &Core) -> bool {
        todo!("S5: Item::answer_wanted (cmdq_get_sink != NULL)")
    }
    fn answer(&mut self, answer: at_language::Answer) {
        todo!("S5: Item::answer")
    }
}

/// The request an item runs (S5: the skeleton's `item.request`, S5's `item.request()`).
pub fn request(item: &Item) -> &at_language::request::Request {
    &item.request
}

/// A target as a person would type it, for "no such session: %s" (args_get(args, 't')): the
/// text typed, or the number the tool named.
pub fn target_text(target: &Option<Target>) -> Option<String> {
    let t = target.as_ref()?.target.as_ref()?;
    Some(match t {
        T::Pane(p) => format!("%{}", p.id),
        T::Tab(w) => format!("@{}", w.id),
        T::Session(s) => format!("${}", s.id),
        T::Client(c) => c.name.clone(),
        T::Caller(_) => "{caller}".to_string(),
        T::SessionNamed(name) => format!("={name}"),
        T::TabIn(_) => "(a tab)".to_string(),
        T::Spec(spec) => spec.clone(),
    })
}

/// The format context of an item's target (format_create_from_target).
pub fn context(run: &dyn Run) -> crate::format::Context {
    let t = run.target();
    crate::format::Context {
        client: run.target_client().or(run.client()),
        session: t.session,
        tab: t.tab,
        pane: t.pane,
    }
}

/// format_single_from_target.
pub fn expand(core: &Core, run: &dyn Run, text: &str) -> String {
    crate::format::expand(core, &context(run), text)
}

/// A format with fields of the caller's own (format_add then format_expand): command list -F.
pub fn expand_with(core: &Core, run: &dyn Run, extra: &[(&str, String)], template: &str) -> String {
    todo!("S4: format::expand_with (asked of the integrator)")
}

// --- S5: keys, bindings, words ---

/// key_string_lookup_string: None for KEYC_NONE or KEYC_UNKNOWN as callers need.
pub fn key_from_name(name: &str) -> Option<KeyCode> {
    crate::keys::key_from_name(name)
}

/// key_string_lookup_key(key, 0).
pub fn key_name(key: KeyCode) -> String {
    crate::keys::key_name(key)
}

/// key_bindings_add: bind (or with None, a note alone) in a table, made if missing.
pub fn bind(core: &mut Core, table: &str, key: KeyCode, note: Option<&str>, repeat: bool, action: Option<Action>) {
    todo!("S5: key_bindings_add")
}

/// key_bindings_remove.
pub fn unbind(core: &mut Core, table: &str, key: KeyCode) {
    todo!("S5: key_bindings_remove")
}

/// key_bindings_remove_table.
pub fn remove_table(core: &mut Core, table: &str) {
    todo!("S5: key_bindings_remove_table")
}

/// A person's words as requests (cmd_parse_from_arguments).
pub fn words_to_requests(words: &[String]) -> Result<Vec<at_language::request::Request>, String> {
    crate::command::parse::words_to_requests(words)
}

/// A person's command text as requests (cmd_parse_from_string).
pub fn text_to_requests(text: &str) -> Result<Vec<at_language::request::Request>, String> {
    crate::command::parse::config_to_requests(text).map_err(|(_, cause)| cause)
}

/// A request in a person's words (cmd_print).
pub fn request_words(request: &at_language::request::Request) -> Vec<String> {
    crate::command::parse::request_to_words(request)
}

/// args_escape: a word quoted so a command line reads it back as one.
pub fn escape(word: &str) -> String {
    todo!("S5: args_escape")
}

/// cmd_find_words: the command the first words name, how many words it took, or why none.
pub fn find_words(core: &Core, words: &[&str]) -> Result<(&'static crate::command::CommandEntry, usize), String> {
    todo!("S5: cmd_find_words")
}

/// cmd_entry_spelling: the other spellings a command is spoken by (`channel signal` for
/// `channel wait -S`), from the language's table.
pub fn spellings(entry: &crate::command::CommandEntry) -> Vec<String> {
    todo!("S5/L1: cmd_entry_spelling")
}

/// cmdq_continue.
pub fn continue_item(core: &mut Core, id: u64) {
    crate::command::queue::Queue::continue_item(core, id)
}

/// Runs actions after an item with its state, or on a client's queue when the item didn't
/// wait (cmdq_insert_after or cmdq_append with the commands' state).
pub fn run_actions(core: &mut Core, after: Option<u64>, client: Option<ClientId>, target: Found, actions: Vec<Action>) {
    todo!("S5: Queue::run_actions (cmdq_get_command with the item's state, inserted after it)")
}

/// An error item on a client's queue (cmdq_get_error).
pub fn queue_error(core: &mut Core, client: Option<ClientId>, error: &str) {
    todo!("S5: cmdq_append(c, cmdq_get_error(error))")
}

/// server_client_command_waits_last: the item's command is all its client has left to run.
pub fn waits_last(core: &Core, id: u64) -> bool {
    todo!("S5: Queue::waits_last")
}

/// notify_hook: runs a hook now with the item's state (hook set -R).
pub fn run_hook_now(core: &mut Core, run: &dyn Run, hook: &str) {
    todo!("S5: Queue::insert_hook")
}

// --- S6: server, clients, files, config, access, log ---

/// command_gate_option (server-low.c): may a client below the server's level set this?
pub fn gate_option(core: &Core, name: &str, idx: Option<u32>, value: Option<&str>) -> Result<(), String> {
    todo!("S6: command_gate_option")
}

/// kill(getpid(), SIGTERM): the server ends as on a signal.
pub fn end_server(core: &mut Core) {
    todo!("S6: server_signal(SIGTERM)'s exit")
}

/// server_client_get_cwd(c, NULL).
pub fn client_cwd(core: &Core, client: Option<ClientId>) -> String {
    todo!("S6: server_client_get_cwd")
}

/// The client is attached to no session (c->session == NULL), so its exit code is its
/// command's.
pub fn client_detached(core: &Core, client: ClientId) -> bool {
    core.clients.get(&client).is_some_and(|c| c.session.is_none())
}

/// c->retval.
pub fn set_client_retval(core: &mut Core, client: ClientId, retval: i32) {
    todo!("S6: Client.retval")
}

/// c->flags & CLIENT_DEAD.
pub fn client_dead(core: &Core, client: ClientId) -> bool {
    todo!("S6: CLIENT_DEAD")
}

/// c->flags & CLIENT_CONTROL (a control client parses without -v's verbosity).
pub fn client_is_control(core: &Core, client: ClientId) -> bool {
    false
}

/// c->source_file_depth (S6's Client field).
pub fn client_depth(core: &mut Core, client: ClientId) -> Option<&mut u32> {
    todo!("S6: Client.source_file_depth")
}

/// A carried command client's wait is over: it exits as its command would have
/// (cmd_wait_for_carried_done: CLIENT_EXIT unless dead, then server_client_unref).
pub fn carried_wait_done(core: &mut Core, client: ClientId) {
    todo!("S6: CLIENT_EXIT, server_client_unref")
}

/// A config file's bytes, read for a client or the server (file_read): Err is the errno.
pub type FileDone = Box<dyn FnOnce(&mut Core, Result<Vec<u8>, i32>)>;
pub fn read_file(core: &mut Core, client: Option<ClientId>, path: &str, done: FileDone) {
    todo!("S6: file_read")
}

/// load_cfg_from_buffer: a config's commands queued after `after`, the last one queued, or
/// Err when the file had errors (the causes are kept for cfg_print_causes).
pub fn load_config(
    core: &mut Core,
    text: &[u8],
    path: &str,
    client: Option<ClientId>,
    after: u64,
    target: Found,
    flags: u32,
) -> Result<Option<u64>, ()> {
    todo!("S6: load_cfg_from_buffer")
}

/// Queues a step after an item (cmdq_get_callback, cmdq_insert_after): its number.
pub fn insert_callback_after(core: &mut Core, after: u64, name: &'static str, f: Box<dyn FnOnce(&mut Core, Option<ClientId>)>) -> u64 {
    todo!("S5: Item::callback inserted after")
}

/// cfg_print_causes: the config errors kept so far, said on the item's client.
pub fn print_config_causes(core: &mut Core, client: Option<ClientId>) {
    todo!("S6: cfg_print_causes")
}

/// EVENT_CONFIG_SOURCING: does a piece compose over this file (programs.conf)?
pub fn composes_over(core: &mut Core, path: &str) -> bool {
    todo!("S0/R1: Event::ConfigSourcing's answer (asked of the integrator)")
}

/// EVENT_CONFIG_SOURCED: the files a piece composes over have run.
pub fn config_composed(core: &mut Core) {
    todo!("S0/R1: Event::ConfigSourced (asked of the integrator)")
}

/// A user the server may admit (getpwnam): its uid and name.
pub fn user_lookup(name: &str) -> Option<(u32, String)> {
    todo!("S6: getpwnam (server-acl)")
}

/// The server's own user (getuid).
pub fn server_uid() -> u32 {
    todo!("S6: getuid")
}

/// server_acl_display: the access list, printed on the item.
pub fn acl_display(core: &Core, run: &mut dyn Run) {
    todo!("S6: server_acl_display")
}

/// server_acl_user_find.
pub fn acl_has(core: &Core, uid: u32) -> bool {
    todo!("S6: server_acl_user_find")
}

/// server_acl_user_allow, _deny, _allow_write, _deny_write.
pub fn acl_allow(core: &mut Core, uid: u32) {
    todo!("S6: server_acl_user_allow")
}
pub fn acl_deny(core: &mut Core, uid: u32) {
    todo!("S6: server_acl_user_deny")
}
pub fn acl_write(core: &mut Core, uid: u32, write: bool) {
    todo!("S6: server_acl_user_allow_write / deny_write")
}

/// Every client whose peer is this user exits with "access not allowed"
/// (cmd_server_access_deny's loop).
pub fn exit_clients_of(core: &mut Core, uid: u32, message: &str) {
    todo!("S6: proc_get_peer_uid, exit_message, CLIENT_EXIT")
}

/// log_event: a line in the world's log at info, with its fields.
pub fn log_event(message: &str, fields: &[(&str, Option<&str>)]) {
    todo!("S6: log_event")
}

/// log_debug.
pub fn log_debug(text: &str) {
    crate::objects::log_debug(text)
}

// --- S8b: the status line and its prompt ---

/// status_message_set(c, -1, 1, 0, 0, text).
pub fn status_message(core: &mut Core, client: ClientId, text: &str) {
    todo!("S8b: status_message_set")
}

/// window_seen: a client is looking at this tab.
pub fn tab_seen(core: &Core, tab: TabId) -> bool {
    todo!("S8b: window_seen")
}

/// How a prompt reads its answer (PROMPT_SINGLE, _NUMERIC, _INCREMENTAL, _KEY, _BSPACE_EXIT).
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct PromptFlags {
    pub single: bool,
    pub numeric: bool,
    pub incremental: bool,
    pub key: bool,
    pub bspace_exit: bool,
}

/// What a prompt does after its callback (the callback's 0 or 1, status_prompt_update).
pub enum PromptNext {
    Close,
    Keep,
    Update { prompt: String, input: String },
}

/// A prompt's callback: the client, the text (None when cancelled), and whether it is done
/// (Enter) or a change (incremental).
pub type PromptInput = Box<dyn FnMut(&mut Core, ClientId, Option<&str>, bool) -> PromptNext>;

/// status_prompt_set: asks on a client's status line.
pub fn prompt_set(
    core: &mut Core,
    client: ClientId,
    target: Found,
    prompt: &str,
    input: &str,
    flags: PromptFlags,
    kind: u32,
    on_input: PromptInput,
) {
    todo!("S8b: ui::prompt::set (asked of the integrator)")
}

/// tc->prompt_string != NULL: the client has a prompt open.
pub fn prompt_active(core: &Core, client: ClientId) -> bool {
    todo!("S8b: a client's open prompt")
}

/// status_prompt_hlist[type].
pub fn prompt_history(core: &Core, kind: u32) -> Vec<String> {
    todo!("S8b: the prompt history")
}

/// Clears one type's history, or every type's.
pub fn clear_prompt_history(core: &mut Core, kind: Option<u32>) {
    todo!("S8b: the prompt history")
}

/// The prompt types (enum prompt_type) by name, in their order (status_prompt_type_string).
pub const PROMPT_TYPES: [&str; 4] = ["command", "search", "target", "window-target"];

/// status_prompt_type: a type's number by name.
pub fn prompt_type(name: &str) -> Option<u32> {
    PROMPT_TYPES.iter().position(|t| *t == name).map(|i| i as u32)
}

/// status_prompt_type_string.
pub fn prompt_type_name(kind: u32) -> &'static str {
    PROMPT_TYPES.get(kind as usize).copied().unwrap_or("invalid")
}

// --- S3: jobs (a sound player on Linux) ---

/// job_run of a program with no shell and nothing read (JOB_NOWAIT): its job number.
pub fn start_job(core: &mut Core, argv: &[String]) -> Option<u32> {
    todo!("S3: job_run")
}

/// job_free.
pub fn free_job(core: &mut Core, job: u32) {
    todo!("S3: job_free")
}

/// Whether a command result is the C's: used by tests.
pub fn is_normal(r: CmdResult) -> bool {
    r == CmdResult::Normal
}

/// A test item: collects what a command printed and said wrong.
#[cfg(test)]
pub mod testing {
    use super::*;

    #[derive(Default)]
    pub struct Collect {
        pub printed: Vec<String>,
        pub errors: Vec<String>,
        pub target: Found,
        pub client: Option<ClientId>,
        pub target_client: Option<ClientId>,
        pub low_trust: bool,
        pub id: u64,
        pub tool: bool,
        pub answers: Vec<at_language::Answer>,
    }

    impl Run for Collect {
        fn print(&mut self, text: &str) {
            self.printed.push(text.to_string());
        }
        fn error(&mut self, text: &str) {
            self.errors.push(text.to_string());
        }
        fn target(&self) -> Found {
            self.target
        }
        fn client(&self) -> Option<ClientId> {
            self.client
        }
        fn target_client(&self) -> Option<ClientId> {
            self.target_client
        }
        fn low_trust(&self) -> bool {
            self.low_trust
        }
        fn id(&self) -> u64 {
            self.id
        }
        fn wants_answer(&self, _: &Core) -> bool {
            self.tool
        }
        fn answer(&mut self, answer: at_language::Answer) {
            self.answers.push(answer);
        }
    }

    /// A core with the option table's globals filled, as the server starts.
    pub fn core() -> Core {
        let mut core = Core::new(ordos_platform::reactor::Reactor::new());
        crate::options::fill_globals(&mut core);
        core
    }
}
