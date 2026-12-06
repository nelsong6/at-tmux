#![allow(unused_variables)]
//! The real [`Host`]: the move's calls into the other pieces, over the core. What a landed
//! area exports is called here; what isn't exported yet says whose it is (its area), and is
//! filled as each lands (the integrator's ruling: the move calls R1, R2 and R3 directly).

use crate::host::*;
use at_language::{MoveAnswer, Moving};
use ordos_sessions::command::queue::{Item, Queue};
use ordos_sessions::ids::{ClientId, PaneId, Source};
use ordos_sessions::options::{self, Place};
use ordos_sessions::server::client::flags::*;
use ordos_roles::started;
use ordos_sessions::Core;
use std::cell::{Cell, RefCell};
use std::rc::Rc;

fn readiness_from(r: started::Readiness) -> Readiness {
    match r {
        started::Readiness::Started => Readiness::Started,
        started::Readiness::Told => Readiness::Told,
        started::Readiness::Connected => Readiness::Connected,
    }
}

fn readiness_to(r: Readiness) -> started::Readiness {
    match r {
        Readiness::Started => started::Readiness::Started,
        Readiness::Told => started::Readiness::Told,
        Readiness::Connected => started::Readiness::Connected,
    }
}

/// What a roles watch tells, as the move reads it (struct started_state).
fn started_from(ss: &started::StartedState) -> Started {
    Started {
        id: ss.id,
        pid: ss.pid,
        ended: ss.ended,
        reverted: ss.reverted,
        exit: ss.exit,
        how: ss.how.clone(),
        output: ss.output.clone(),
        words: ss.argv.clone(),
    }
}

/// A watch's callback for token, with what it was told during the call that asks (roles
/// delivers an ended instance's at once) and the flag that call clears once it has returned:
/// told later, it tells the move.
type Asked = (started::Watch, Rc<RefCell<Option<Started>>>, Rc<Cell<bool>>);

fn watch_cb(token: Token) -> Asked {
    let now: Rc<RefCell<Option<Started>>> = Rc::new(RefCell::new(None));
    let asking = Rc::new(Cell::new(true));
    let (slot, during) = (now.clone(), asking.clone());
    let cb: started::Watch = Box::new(move |core, ss| {
        if during.get() {
            *slot.borrow_mut() = Some(started_from(ss));
        } else {
            crate::told(core, token, &started_from(ss));
        }
    });
    (cb, now, asking)
}

pub struct CoreHost<'a> {
    core: &'a mut Core,
    /// The item running now (an exec), which a print to its id goes straight to.
    item: Option<&'a mut Item>,
}

impl<'a> CoreHost<'a> {
    pub fn new(core: &'a mut Core, item: Option<&'a mut Item>) -> Self {
        CoreHost { core, item }
    }

    /// Gives an item, the running one or a waiting one, to f.
    fn with_item(&mut self, id: u64, f: impl FnOnce(&mut Item)) {
        match self.item.as_deref_mut() {
            Some(item) if item.id == id => f(item),
            _ => Queue::with_item(self.core, id, f),
        }
    }
}

/// A move's answer as the language's Answer.
pub fn move_answer(m: MoveAnswer) -> at_language::Answer {
    at_language::Answer {
        answer: Some(at_language::answer::Answer::Move(m)),
    }
}

impl Host for CoreHost<'_> {
    fn core(&mut self) -> &mut Core {
        self.core
    }

    fn log_event(&mut self, what: &str, fields: &[(&str, Option<&str>)]) {
        ordos_sessions::server::log::event(what, fields);
    }
    fn log_debug(&mut self, text: &str) {
        ordos_sessions::server::log::debug(text);
    }
    fn message(&mut self, text: &str) {
        ordos_sessions::server::add_message(self.core, text);
    }
    fn log_level(&self) -> u32 {
        ordos_sessions::server::log::level().max(0) as u32
    }
    fn clock(&self, t: std::time::SystemTime) -> String {
        ordos_platform::handover::local_clock(t).unwrap_or_else(|| "?".into())
    }

    fn socket_path(&self) -> String {
        self.core.server.socket_path.clone()
    }
    fn socket_label(&self) -> String {
        ordos_sessions::server::start::socket_label(&self.core.server.socket_path)
    }
    fn protocol_version(&self) -> u32 {
        ordos_sessions::server::proto::PROTOCOL_VERSION
    }
    fn self_path(&self) -> Option<String> {
        ordos_platform::self_path().map(|p| p.to_string_lossy().into_owned())
    }
    fn world_file(&self) -> Option<String> {
        ordos_platform::world_file_name()
    }
    fn process_alive(&self, pid: u32) -> bool {
        ordos_platform::process_alive(pid)
    }
    fn raise_ending(&mut self, handed: &str) {
        // Flight marks the end with it ("server stopped why=handed over to <pid>").
        self.core.raise(ordos_sessions::events::Event::ServerEnding {
            handed: Some(handed.to_string()),
            why: handed.to_string(),
        });
    }
    fn move_soon(&mut self) {
        self.timer(0, std::time::Duration::ZERO);
    }
    fn timer(&mut self, token: Token, after: std::time::Duration) {
        let id = Source::Timer { kind: crate::TIMER, n: token as u32 }.encode();
        self.core.reactor.cancel_timer(id);
        self.core.reactor.timer(id, after);
    }
    fn cancel_timer(&mut self, token: Token) {
        let id = Source::Timer { kind: crate::TIMER, n: token as u32 }.encode();
        self.core.reactor.cancel_timer(id);
    }

    fn running(&mut self) -> Vec<Running> {
        ordos_roles::running::roles(self.core)
            .into_iter()
            .map(|r| Running {
                role: r.role,
                pid: r.pid,
                folder: r.folder,
                file: r.file,
                words: r.argv,
                pane: r.pane,
                client: r.client,
                resident: r.resident,
            })
            .collect()
    }
    fn instance(&self, pid: u32) -> Option<(u64, Readiness)> {
        ordos_roles::state(self.core)
            .started
            .instance_of(pid)
            .map(|(id, r)| (id, readiness_from(r)))
    }
    fn held(&self, pid: u32) -> bool {
        ordos_roles::state(self.core).started.held(pid)
    }
    fn watch(&mut self, id: u64, what: WatchFor, pid: u32, token: Token) -> Watch {
        let what = match what {
            WatchFor::Up => started::WatchFor::Up,
            WatchFor::End => started::WatchFor::End,
        };
        let (cb, now, asking) = watch_cb(token);
        let r = started::watch(self.core, id, what, pid, token, cb);
        asking.set(false);
        match r {
            0 => Watch::Watching,
            // Told at once, inside the call: the move acts on it itself.
            1 => now.borrow_mut().take().map_or(Watch::Cannot, Watch::Ended),
            _ => Watch::Cannot,
        }
    }
    fn watch_end_pid(&mut self, pid: u32, token: Token) -> Watch {
        let (cb, now, asking) = watch_cb(token);
        let r = started::watch_end_pid(self.core, pid, token, cb);
        asking.set(false);
        match r {
            0 => Watch::Watching,
            // It had ended already: its watch is not told (or was, by its record, at once).
            1 => Watch::Ended(now.borrow_mut().take().unwrap_or(Started {
                pid,
                ended: true,
                ..Default::default()
            })),
            _ => Watch::Cannot,
        }
    }
    fn unwatch(&mut self, token: Token) {
        started::record(self.core).unwatch(token);
    }
    fn expect_pane(&mut self, pane: PaneId, readiness: Readiness, token: Token) {
        let cb: started::Watch = Box::new(move |core, ss| crate::told(core, token, &started_from(ss)));
        started::record(self.core).expect_pane(pane, readiness_to(readiness), token, cb);
    }
    fn expecting(&self, token: Token) -> bool {
        ordos_roles::state(self.core).started.expecting(token)
    }
    fn start(&mut self, words: &[String], readiness: Readiness) -> Result<(u32, u64), String> {
        // A role draws even before the config ends: TERM, COLORTERM.
        let env = ordos_sessions::objects::environment::for_session(self.core, None, false).for_program();
        let req = started::StartRequest {
            argv: words,
            role: true,
            cwd: None,
            env,
            over: 0,
            readiness: readiness_to(readiness),
            asker: 0,
            front: false,
        };
        started::start(self.core, req).map(|(id, pid)| (pid, id))
    }
    fn stop(&mut self, pid: u32) {
        started::stop(pid);
    }
    fn resident_move(&mut self, pid: u32, folder: &str, token: Token) -> Result<u32, String> {
        ordos_roles::resident::move_to(
            self.core,
            pid,
            folder,
            Box::new(move |core, up, exit| {
                let ss = Started { ended: !up, exit: exit as i64, ..Default::default() };
                crate::told(core, token, &ss)
            }),
        )
    }
    fn start_window(&mut self, words: &[String]) -> Result<u32, String> {
        ordos_roles::commands::start_program_role(self.core, words).map(|(_, pid)| pid)
    }

    fn tell_moving(&mut self, pid: u32, moving: Moving) -> u32 {
        ordos_requests::tell_moving(self.core, pid, &moving)
    }
    fn answer_wait(&mut self, token: Token, answer: Result<MoveAnswer, String>) {
        ordos_sessions::waits::waited(self.core, token, answer.map(move_answer));
    }
    fn windows_coming(&mut self, n: u32) {
        ordos_window::raise::move_coming(self.core, n);
    }

    fn pane_option(&self, pane: PaneId, name: &str) -> Option<String> {
        options::get_item(self.core, Place::Pane(pane), name)?;
        Some(options::get_string(self.core, Place::Pane(pane), name).to_string())
    }
    fn pane_number(&self, pane: PaneId, name: &str) -> i64 {
        options::get_number(self.core, Place::Pane(pane), name)
    }
    fn set_pane_number(&mut self, pane: PaneId, name: &str, value: i64) {
        options::set_number(self.core, Place::Pane(pane), name, value);
    }
    fn pane_respawn(&mut self, pane: PaneId, words: &[String], item: Option<u64>) -> Result<(), String> {
        // The item asking, when it is the one running now (a respawn the move does later,
        // its old copy again, has none at hand: the C's waiting item gave only its client).
        let item = self.item.as_deref().filter(|i| Some(i.id) == item);
        ordos_sessions::objects::query::pane_respawn(self.core, pane, words.to_vec(), item)
    }
    fn pane_pid(&self, pane: PaneId) -> Option<u32> {
        self.core.pane(pane).and_then(|p| p.pid)
    }
    fn pane_is_exited(&self, pane: PaneId) -> bool {
        self.core
            .pane(pane)
            .is_some_and(|p| p.flags & ordos_sessions::objects::pane::PANE_EXITED != 0)
    }
    fn pane_exists(&self, pane: PaneId) -> bool {
        self.core.pane(pane).is_some()
    }
    fn pane_destroy(&mut self, pane: PaneId) {
        ordos_sessions::server::fns::destroy_pane(self.core, pane, true);
    }
    fn server_option(&self, name: &str) -> Option<String> {
        options::get_item(self.core, Place::Server, name)?;
        Some(options::get_string(self.core, Place::Server, name).to_string())
    }
    fn set_server_option(&mut self, name: &str, value: &str) {
        options::set_string(self.core, Place::Server, name, false, value);
    }
    fn remove_server_option(&mut self, name: &str) {
        let _ = options::remove_or_default(self.core, Place::Server, name, None);
    }

    fn client_name(&self, c: ClientId) -> String {
        self.core.client(c).map_or_else(String::new, |cl| cl.name.clone())
    }
    fn client_gone(&self, c: ClientId) -> bool {
        self.core
            .client(c)
            .is_none_or(|cl| cl.flags & (CLIENT_DEAD | CLIENT_EXIT) != 0)
    }
    fn client_focused(&self, c: ClientId) -> bool {
        self.core.client(c).is_some_and(|cl| cl.flags & CLIENT_FOCUSED != 0)
    }
    fn client_hold(&mut self, c: ClientId) {
        if let Some(cl) = self.core.clients.get_mut(&c) {
            cl.references += 1;
        }
    }
    fn client_release(&mut self, c: ClientId) {
        ordos_sessions::server::client::unref(self.core, c);
    }
    fn client_replace(&mut self, c: ClientId) {
        ordos_sessions::server::client::replace(self.core, c);
    }
    fn client_clear_overlay(&mut self, c: ClientId) {
        ordos_sessions::server::client::clear_overlay(self.core, c);
    }
    fn client_menu(&mut self, c: ClientId, title: &str, lines: &[MenuLine], token: Token) -> bool {
        let lines = lines
            .iter()
            .map(|l| (l.name.map(String::from), l.key.map(String::from)))
            .collect();
        ordos_sessions::ui::menu::centred(
            self.core,
            c,
            title,
            lines,
            Box::new(move |core, idx, key| {
                crate::notice_answered(core, token, idx.map(|i| i as usize), ordos_platform::keys::KeyCode(key))
            }),
        )
        .is_ok()
    }
    fn item_client(&mut self, item: u64) -> Option<ClientId> {
        if let Some(i) = self.item.as_deref().filter(|i| i.id == item) {
            return i.client;
        }
        let mut c = None;
        Queue::with_item(self.core, item, |i| c = i.client);
        c
    }

    fn item_print(&mut self, item: u64, text: &str) {
        self.with_item(item, |i| i.print(text));
    }
    fn item_error(&mut self, item: u64, text: &str) {
        self.with_item(item, |i| i.error(text));
    }
    fn item_answer(&mut self, item: u64, answer: MoveAnswer) {
        self.with_item(item, |i| i.answer(move_answer(answer)));
    }
    fn item_continue(&mut self, item: u64) {
        Queue::continue_item(self.core, item);
    }
}
