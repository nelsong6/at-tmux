//! What S7c's commands (key, option, hook, environment, config, channel, command, ordos,
//! sound) call in other areas, in one place, as S3's objects/needs.rs and S4's options/seams.rs
//! do: each function says whose it is and what the C called. Where the owner's function isn't
//! there yet the body is a todo naming it; when it lands, the body becomes that call and
//! nothing else in S7c changes.
//!
//! Also [`Run`]: what one of these commands needs of the queue item that runs it (its target,
//! client, trust, output, answer). The commands take `&mut dyn Run`, so their behaviour is
//! tested without a running queue; the queue's item is the one implementation that runs.

use crate::command::queue::{HookFacts, Item, Queue};
use crate::command::{CmdResult, Found, TargetKind};
use crate::ids::*;
use crate::keys::bindings::Action;
use crate::keys::KeyCode;
use crate::Core;
use at_language::Target;

pub use crate::command::queue::{AFTER_HOOK, START_SERVER};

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
    /// The queue's item itself, where one runs (hooks and inserts after it need it).
    fn item(&self) -> Option<&Item>;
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
        self.answer_wanted(core)
    }
    fn answer(&mut self, answer: at_language::Answer) {
        Item::answer(self, answer)
    }
    fn item(&self) -> Option<&Item> {
        Some(self)
    }
}

/// The request an item runs.
pub fn request(item: &Item) -> Option<&at_language::request::Request> {
    item.request()
}

/// Resolves a command's -t into the item's target, where failing finds nothing
/// (CMD_FIND_CANFAIL): the command says what's missing itself. Err when even that fails (a
/// target naming nothing), already said on the item.
pub fn resolve_target(
    core: &Core,
    item: &mut Item,
    target: Option<&Target>,
    kind: TargetKind,
) -> Result<(), ()> {
    let found = crate::command::find::resolve_flags(
        core,
        item,
        target,
        kind,
        crate::command::find::CANFAIL,
    )
    .map_err(|_| ())?;
    item.target = found;
    Ok(())
}

/// A target as a person would type it, for "no such session: %s" (args_get(args, 't')).
pub fn target_text(target: &Option<Target>) -> Option<String> {
    at_language::words::target_text(target.as_ref()?)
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
    crate::format::expand_with(core, &context(run), extra, template)
}

// --- S5 and the language: keys, bindings, words, the queue ---

/// key_string_lookup_string as bind and unbind take it: None for KEYC_NONE or KEYC_UNKNOWN.
pub fn key_from_name(name: &str) -> Option<KeyCode> {
    crate::keys::key_from_name(name).filter(|k| k.0 != ordos_platform::keys::KEYC_NONE)
}

/// key_string_lookup_string as list takes it: None only for KEYC_UNKNOWN.
pub fn key_or_none_from_name(name: &str) -> Option<KeyCode> {
    crate::keys::key_from_name(name)
}

/// key_string_lookup_key(key, 0).
pub fn key_name(key: KeyCode) -> String {
    crate::keys::key_name(key)
}

/// key_bindings_add: bind (or with None, a note alone) in a table, made if missing.
pub fn bind(
    core: &mut Core,
    table: &str,
    key: KeyCode,
    note: Option<&str>,
    repeat: bool,
    action: Option<Action>,
) {
    crate::keys::bindings::add(core, table, key, note, repeat, action)
}

/// key_bindings_remove.
pub fn unbind(core: &mut Core, table: &str, key: KeyCode) {
    crate::keys::bindings::remove(core, table, key)
}

/// key_bindings_remove_table.
pub fn remove_table(core: &mut Core, table: &str) {
    crate::keys::bindings::remove_table(core, table)
}

/// A person's command line as requests, `;` between commands (cmd_parse_from_string).
pub fn parse_line(text: &str) -> Result<Vec<at_language::request::Request>, String> {
    crate::command::parse::config_to_requests(text).map_err(|(_, cause)| cause)
}

/// args_escape: a word quoted so a command line reads it back as one (the language's
/// quoting, which its parser reads back).
pub fn escape(word: &str) -> String {
    at_language::words::join(&[word.to_string()])
}

/// cmd_find_words: the command the first words name, how many words it took, or why none.
pub fn find_words(
    words: &[String],
) -> Result<(&'static at_language::words::Command, usize), String> {
    at_language::words::find(words).map(|(c, used, _)| (c, used))
}

/// cmd_entry_spelling: the other names a command is typed by (`channel signal` for
/// `channel wait -S`).
pub fn spellings(command: &str) -> Vec<&'static str> {
    at_language::words::SPELLINGS
        .iter()
        .filter(|s| s.command == command)
        .map(|s| s.words)
        .collect()
}

/// cmdq_continue.
pub fn continue_item(core: &mut Core, id: u64) {
    Queue::continue_item(core, id)
}

/// The state a menu, prompt or wait keeps to run an action later as the item would have.
pub fn origin(core: &Core, run: &dyn Run) -> crate::command::queue::Origin {
    run.item().map(|i| i.origin(core)).unwrap_or_default()
}

/// Runs actions on a client's queue with a kept state (cmdq_get_command and cmdq_append).
pub fn run_actions(
    core: &mut Core,
    client: Option<ClientId>,
    origin: crate::command::queue::Origin,
    actions: Vec<Action>,
) {
    Queue::run_actions(core, client, origin, actions)
}

/// Runs actions right after a waiting item, with its state (cmdq_insert_after on an item
/// held by its number: a prompt's or a file's callback has only the number).
pub fn insert_after_id(core: &mut Core, after: u64, actions: Vec<Action>) {
    crate::command::queue::Queue::insert_after_id(core, after, actions);
}

/// Inserts a step after a waiting item, with its state (cmdq_get_callback, cmdq_insert_after);
/// returns the step's number, for the next insert to go after it.
pub fn insert_callback_after(
    core: &mut Core,
    after: u64,
    name: &'static str,
    f: crate::command::queue::Callback,
) -> u64 {
    let item = crate::command::queue::Item::callback(name, f);
    crate::command::queue::Queue::insert_items_after_id(core, after, vec![item]).unwrap_or(after)
}

/// An error item on a client's queue (cmdq_append(c, cmdq_get_error(error))).
pub fn queue_error(core: &mut Core, client: Option<ClientId>, error: &str) {
    Queue::append(core, client, Item::error_item(error))
}

/// server_client_command_waits_last: the item's command is all its client has left to run
/// but the command client's done callback.
pub fn waits_last(core: &Core, id: u64) -> bool {
    Queue::waits_last(core, id, COMMAND_DONE)
}

/// The name S6 gives a command client's done callback (server_client_command_done).
pub const COMMAND_DONE: &str = "command done";

/// notify_hook: runs a hook now, for the item's target (hook set -R).
pub fn run_hook_now(core: &mut Core, run: &dyn Run, hook: &str) {
    let target = run.target();
    let facts = HookFacts {
        hook: hook.to_string(),
        pane: target.pane,
        tab: target.tab,
        session: target.session,
        ..Default::default()
    };
    Queue::insert_hook(core, run.item(), target.session, target, facts)
}

// --- S6: server, clients, files, config, access, log ---

/// command_gate_option (server-low.c): may a client below the server's level set this?
pub fn gate_option(
    core: &Core,
    name: &str,
    idx: Option<u32>,
    value: Option<&str>,
) -> Result<(), String> {
    let _ = core;
    crate::server::low::option(name, idx, value)
}

/// kill(getpid(), SIGTERM): the server ends as on a signal.
pub fn end_server(core: &mut Core) {
    // server_signal's SIGTERM arm.
    core.server.exit = true;
    crate::server::send_exit(core);
}

/// server_client_get_cwd(c, NULL).
pub fn client_cwd(core: &Core, client: Option<ClientId>) -> String {
    crate::server::client::get_cwd(core, client, None)
        .to_string_lossy()
        .into_owned()
}

/// The client is attached to no session (c->session == NULL), so its exit code is its
/// command's.
pub fn client_detached(core: &Core, client: ClientId) -> bool {
    core.clients
        .get(&client)
        .is_some_and(|c| c.session.is_none())
}

/// c->retval.
pub fn set_client_retval(core: &mut Core, client: ClientId, retval: i32) {
    if let Some(cl) = core.clients.get_mut(&client) {
        cl.retval = retval;
    }
}

/// c->flags & CLIENT_DEAD.
pub fn client_dead(core: &Core, client: ClientId) -> bool {
    crate::server::client::is_dead(core, client)
}

/// c->source_file_depth (S6's Client field).
pub fn client_depth(core: &mut Core, client: ClientId) -> &mut u32 {
    &mut core
        .clients
        .get_mut(&client)
        .expect("a command's client is live while it runs")
        .source_file_depth
}

/// A carried command client's wait is over: it exits as its command would have
/// (cmd_wait_for_carried_done: CLIENT_EXIT unless dead, then server_client_unref).
pub fn carried_wait_done(core: &mut Core, client: ClientId) {
    if !crate::server::client::is_dead(core, client) {
        crate::server::client::exit(core, client);
    }
    crate::server::client::unref(core, client);
}

/// A file's bytes, read for a client or the server (file_read): Err is the errno.
pub type FileDone = Box<dyn FnOnce(&mut Core, Result<Vec<u8>, i32>)>;
pub fn read_file(core: &mut Core, client: Option<ClientId>, path: &str, done: FileDone) {
    // file_read's callback hears each piece as it comes (closed false) and the end once;
    // this seam's caller wants only the end, with the whole buffer.
    let mut done = Some(done);
    let cb: crate::server::file::FileCb = Box::new(move |core, f| {
        if !f.closed {
            return;
        }
        let Some(done) = done.take() else { return };
        let result = if f.error != 0 {
            Err(f.error)
        } else {
            Ok(std::mem::take(f.buffer))
        };
        done(core, result);
    });
    crate::server::file::read(core, client, path, Some(cb));
}

/// ENOENT, as file_read reports a file that isn't there.
pub const ENOENT: i32 = 2;

/// strerror.
pub fn strerror(errno: i32) -> String {
    std::io::Error::from_raw_os_error(errno)
        .to_string()
        .split(" (os error")
        .next()
        .unwrap_or_default()
        .to_string()
}

/// The parse flags config load passes (CMD_PARSE_QUIET, _PARSEONLY, _VERBOSE).
pub const PARSE_QUIET: u32 = 0x1;
pub const PARSE_PARSEONLY: u32 = 0x2;
pub const PARSE_VERBOSE: u32 = 0x4;

/// load_cfg_from_buffer: a config's commands queued after item `after`; the last one queued
/// (None for none), or Err when the file had errors (kept for cfg_print_causes).
pub fn load_config(
    core: &mut Core,
    text: &[u8],
    path: &str,
    client: Option<ClientId>,
    after: u64,
    target: Found,
    flags: u32,
) -> Result<Option<u64>, ()> {
    // load_cfg_from_buffer: parsed whole first, so a file with an error queues nothing; with
    // parse-only nothing runs; otherwise its commands go after `after` (or on the global queue
    // with no item), each with the file as #{current_file}'s source and `target` current.
    crate::log_debug!("loading {path}");
    let text_s = String::from_utf8_lossy(text);
    let requests = match crate::command::parse::config_to_requests_in(&text_s, &*core) {
        Ok(r) => r,
        Err((line, error)) => {
            crate::server::cfg::add_cause(core, format!("{path}:{line}: {error}"));
            return Err(());
        }
    };
    if flags & PARSE_PARSEONLY != 0 {
        return Ok(None);
    }
    if after == 0 {
        crate::server::cfg::load_buffer(core, text, path, client, None, false)?;
        return Ok(None);
    }
    let items: Vec<crate::command::queue::Item> = requests
        .into_iter()
        .map(|r| {
            let mut item = crate::command::queue::Item::command(r);
            item.current = target;
            item.file = Some((path.to_string(), 0));
            item
        })
        .collect();
    if items.is_empty() {
        return Ok(None);
    }
    Ok(crate::command::queue::Queue::insert_items_after_id(
        core, after, items,
    ))
}

/// cfg_print_causes: the config errors kept so far, said on the item.
pub fn print_config_causes(core: &mut Core, item: &mut Item) {
    crate::server::cfg::print_causes(core, item)
}

/// EVENT_CONFIG_SOURCING's answer: does a piece compose over this file (programs.conf)?
pub fn composes_over(core: &Core, path: &str) -> bool {
    core.registry.composes_over.iter().any(|f| f(core, path))
}

/// A user the server may admit (getpwnam): its uid and name.
pub fn user_lookup(name: &str) -> Option<(u32, String)> {
    ordos_platform::system::user_by_name(name)
}

/// The server's own user (getuid).
pub fn server_uid() -> u32 {
    crate::server::acl::uid()
}

/// server_acl_display: the access list, printed on the item.
pub fn acl_display(core: &Core, run: &mut dyn Run) {
    for line in crate::server::acl::display(core) {
        run.print(&line);
    }
}

/// server_acl_user_find.
pub fn acl_has(core: &Core, uid: u32) -> bool {
    core.server.acl.users.contains_key(&uid)
}

/// server_acl_user_allow, _deny, _allow_write, _deny_write.
pub fn acl_allow(core: &mut Core, uid: u32) {
    crate::server::acl::allow(core, uid)
}
pub fn acl_deny(core: &mut Core, uid: u32) {
    crate::server::acl::deny(core, uid)
}
pub fn acl_write(core: &mut Core, uid: u32, write: bool) {
    if write {
        crate::server::acl::allow_write(core, uid)
    } else {
        crate::server::acl::deny_write(core, uid)
    }
}

/// Every client whose peer is this user exits with "access not allowed"
/// (cmd_server_access_deny's loop).
pub fn exit_clients_of(core: &mut Core, uid: u32, message: &str) {
    let ids: Vec<ClientId> = core.clients.keys().copied().collect();
    for c in ids {
        if crate::server::acl::peer_uid(core, c) == Some(uid) {
            if let Some(cl) = core.clients.get_mut(&c) {
                cl.exit_message = Some(message.to_string());
                cl.flags |= crate::server::client::flags::CLIENT_EXIT;
            }
        }
    }
}

/// log_event: a line in the world's log at info, with its fields (a field None is left out).
pub fn log_event(message: &str, fields: &[(&str, Option<&str>)]) {
    crate::server::log::event(message, fields)
}

/// log_debug.
pub fn log_debug(text: &str) {
    crate::objects::log_debug(text)
}

// --- S8b: the status line and its prompt ---

/// status_message_set(c, -1, 1, 0, 0, text).
pub fn status_message(core: &mut Core, client: ClientId, text: &str) {
    crate::ui::status::message_set(core, Some(client), -1, true, false, false, text)
}

/// window_seen: a client is looking at this tab.
pub fn tab_seen(core: &Core, tab: TabId) -> bool {
    crate::commands::session::tab_seen(core, tab)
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
#[allow(clippy::too_many_arguments)]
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
    use crate::ui::prompt;
    let flags = prompt::PromptFlags {
        single: flags.single,
        numeric: flags.numeric,
        incremental: flags.incremental,
        key: flags.key,
        bspace_exit: flags.bspace_exit,
    };
    let mut on_input = on_input;
    let on_input: prompt::OnInput =
        Box::new(
            move |core, c, text, done| match on_input(core, c, text, done) {
                PromptNext::Close => prompt::PromptNext::Close,
                PromptNext::Keep => prompt::PromptNext::Keep,
                PromptNext::Update { prompt, input } => {
                    prompt::PromptNext::Update { prompt, input }
                }
            },
        );
    prompt::set(
        core,
        client,
        target,
        prompt,
        input,
        flags,
        prompt_kind(kind),
        on_input,
    )
}

/// tc->prompt_string != NULL: the client has a prompt open.
pub fn prompt_active(core: &Core, client: ClientId) -> bool {
    crate::ui::prompt::active(core, client)
}

/// status_prompt_hlist[type].
pub fn prompt_history(core: &Core, kind: u32) -> Vec<String> {
    crate::ui::prompt::history(core, prompt_kind(kind)).to_vec()
}

/// Clears one type's history, or every type's.
pub fn clear_prompt_history(core: &mut Core, kind: Option<u32>) {
    crate::ui::prompt::clear_history(core, kind.map(prompt_kind))
}

/// The prompt types (enum prompt_type) by name, in their order (status_prompt_type_string).
pub const PROMPT_TYPES: [&str; 4] = ["command", "search", "target", "window-target"];

/// status_prompt_type: a type's number by name.
pub fn prompt_type(name: &str) -> Option<u32> {
    PROMPT_TYPES
        .iter()
        .position(|t| *t == name)
        .map(|i| i as u32)
}

/// A prompt type's number as S8b's kind; one that isn't a type reads as command, and no
/// caller passes one (they come from prompt_type).
fn prompt_kind(kind: u32) -> crate::ui::prompt::Kind {
    crate::ui::prompt::Kind::from_name(prompt_type_name(kind))
        .unwrap_or(crate::ui::prompt::Kind::Command)
}

/// status_prompt_type_string.
pub fn prompt_type_name(kind: u32) -> &'static str {
    PROMPT_TYPES
        .get(kind as usize)
        .copied()
        .unwrap_or("invalid")
}

// --- P1: the platform ---

/// PlaySoundW(path, NULL, SND_FILENAME|SND_ASYNC|SND_NODEFAULT): plays a sound file without
/// waiting; false if Windows can't (a path that isn't UTF-8 included).
#[cfg(windows)]
pub fn play_sound_file(path: &str) -> bool {
    ordos_platform::system::play_sound(std::path::Path::new(path)).is_ok()
}

// --- S3: jobs (a sound player on Linux) ---

/// job_run of a program with no shell and nothing read (JOB_NOWAIT): its job number.
pub fn start_job(core: &mut Core, argv: &[String]) -> Option<u32> {
    let job = crate::objects::job::JOB_NOWAIT;
    crate::objects::job::start(core, argv.to_vec(), None, None, None, job, 0, 0)
}

/// job_free.
pub fn free_job(core: &mut Core, job: u32) {
    crate::objects::job::free(core, job)
}

/// Whether a result is a plain success (tests).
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
        fn item(&self) -> Option<&Item> {
            None
        }
    }

    /// A core with the option table's globals filled, as the server starts
    /// (options::fill_globals), less a command option whose default is command text: reading
    /// that is S5's parser, which these tests don't need.
    pub fn core() -> Core {
        use crate::options::{OptionType, Place, Scope};
        let mut core = Core::new(ordos_platform::reactor::Reactor::new());
        let entries: Vec<_> = crate::options::table(&core)
            .filter(|e| {
                !(e.kind == OptionType::Command
                    && !e.is_array()
                    && !e.default_str.unwrap_or("").is_empty())
            })
            .collect();
        for entry in entries {
            for (scope, place) in [
                (Scope::SERVER, Place::Server),
                (Scope::SESSION, Place::GlobalSession),
                (Scope::TAB, Place::GlobalTab),
            ] {
                if entry.scope.has(scope) {
                    crate::options::default(&mut core, place, entry);
                }
            }
        }
        core
    }
}
