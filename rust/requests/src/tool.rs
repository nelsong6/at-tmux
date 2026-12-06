//! Tools' typed requests (server-tool.c, ATT-55). A tool's connection is a client flagged as a
//! tool: no terminal, no session, never drawn, never listed, never a target. Each REQUEST
//! (500) carries one Request and the caller's facts; it runs as the typed command it is on the
//! tool's queue, hooks included. Each request's commands share a queue state that collects its
//! answer, and a callback queued after them sends one ANSWER (501) for the request's id. A
//! Batch's requests each get their own answer, in order, sent together as one Answers.
//!
//! A Wait or LockChannel waits on its channel without holding the queue and is answered when
//! the channel is signalled or the lock taken; a WaitMove, WaitRole and WaitRoleEnded likewise
//! wait off the queue. A WaitShown or WindowPicture asks to answer later (answer_hold), and is
//! held off the queue too. A tool that goes has its waits and subscriptions ended and its
//! commands not yet run dropped; what already runs finishes and its answers go nowhere. An
//! idle tool is carried by the move with its subscriptions and waits; a running request is
//! finished first.

use crate::seams::{self, Item, Origin, Queue, WaitOn, Waited};
use crate::{events, Requests};
use at_language::request::Request as R;
use at_language::{Answer, ErrorKind};
use ordos_sessions::command::CmdResult;
use ordos_sessions::ids::*;
use ordos_sessions::restore::handover::{Reader, Writer};
use ordos_sessions::Core;
use prost::Message;

/// A held WaitShown (TOOL_HELD_SHOWN) or WindowPicture (TOOL_HELD_PICTURE), as the move
/// writes it.
pub const HELD_SHOWN: u32 = 1;
pub const HELD_PICTURE: u32 = 2;

/// The answers a request has, in its shape: one, or a Batch's each.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum Shape {
    One,
    Batch(Vec<Shape>),
}

/// One request's answer as it is built: its number on the queue state that runs it, and an
/// answer it has without the queue (one it was refused with, or a held answer that came).
#[derive(Clone, Debug, Default, PartialEq)]
pub struct Slot {
    pub number: u64,
    pub answer: Option<Answer>,
}

/// What a request does off the queue.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum What {
    /// Runs as commands, answered once they have.
    Commands,
    /// A Wait, LockChannel, WaitMove, WaitRole or WaitRoleEnded.
    Wait(WaitOn),
}

/// A request from a tool, until its commands have run or its wait ends (tool_request).
#[derive(Clone, Debug, PartialEq)]
pub struct ToolRequest {
    pub c: ClientId,
    pub id: u32,
    pub what: What,
    pub shape: Shape,
    pub slots: Vec<Slot>,
    /// Waiting on its channel, move or role: its turn on the queue has started it.
    pub waiting: bool,
    /// A held WaitShown (`true`) or WindowPicture, and the window it waits on.
    pub held: Option<(bool, u32)>,
    /// Its turn on the queue has passed.
    pub queued: bool,
}

impl ToolRequest {
    fn new(c: ClientId, id: u32, what: What) -> ToolRequest {
        ToolRequest {
            c,
            id,
            what,
            shape: Shape::One,
            slots: Vec::new(),
            waiting: false,
            held: None,
            queued: false,
        }
    }
}

// ------------------------------------------------------------------ answers

fn answer(a: at_language::answer::Answer) -> Answer {
    Answer { answer: Some(a) }
}

/// A request done, with nothing to give back (server_tool_new_done).
pub fn done() -> Answer {
    answer(at_language::answer::Answer::Done(at_language::Done {}))
}

/// An Error, with the message for a person to read (server_tool_new_error).
pub fn error(kind: ErrorKind, message: &str) -> Answer {
    answer(at_language::answer::Answer::Error(at_language::Error {
        kind: kind as i32,
        message: message.to_string(),
    }))
}

fn is_error(a: &Option<Answer>) -> bool {
    matches!(
        a,
        Some(Answer {
            answer: Some(at_language::answer::Answer::Error(_))
        })
    )
}

/// Gives an answer its result; an error stays (server_tool_put).
pub fn put(slot: &mut Option<Answer>, a: Answer) {
    if is_error(slot) && !is_error(&Some(a.clone())) {
        return;
    }
    *slot = Some(a);
}

/// The number of answers a request has: a Batch's, or one (server_tool_count).
pub fn shape(r: &at_language::Request) -> Shape {
    match &r.request {
        Some(R::Batch(b)) => Shape::Batch(b.requests.iter().map(shape).collect()),
        _ => Shape::One,
    }
}

/// A request's answer, a Batch's built from its requests' in order (server_tool_assemble).
/// `take` gives a slot's answer from the queue, if its commands gave one.
pub fn assemble(
    shape: &Shape,
    slots: &mut [Slot],
    next: &mut usize,
    take: &mut dyn FnMut(u64) -> Option<Answer>,
) -> Answer {
    if let Shape::Batch(shapes) = shape {
        let answers = shapes
            .iter()
            .map(|s| assemble(s, slots, next, take))
            .collect();
        return answer(at_language::answer::Answer::Answers(at_language::Answers {
            answers,
        }));
    }
    let Some(slot) = slots.get_mut(*next) else {
        return done();
    };
    *next += 1;
    // The queue's answer, then one that came without it (a held answer), which an error
    // the commands gave keeps out.
    let mut a = take(slot.number);
    if let Some(own) = slot.answer.take() {
        put(&mut a, own);
    }
    a.unwrap_or_else(done)
}

// ------------------------------------------------------------------ sending

/// Frames a FromSessions.
pub fn frame(id: u32, message: at_language::from_sessions::Message) -> Vec<u8> {
    at_language::FromSessions {
        id,
        message: Some(message),
    }
    .encode_to_vec()
}

/// Sends a request's answer, unless its tool has gone (server_tool_send).
pub fn send_answer(core: &mut Core, c: ClientId, id: u32, a: Answer) {
    if seams::client_dead(core, c) {
        return;
    }
    let bytes = frame(id, at_language::from_sessions::Message::Answer(a));
    if !seams::send(core, c, seams::MSG_LANGUAGE_ANSWER, &bytes) {
        let name = seams::client_name(core, c);
        seams::log_debug(&format!("{name}: answer {id} not sent"));
    }
}

/// Answers a request at once and forgets it (server_tool_finish).
fn finish(core: &mut Core, ticket: u64, a: Answer) {
    if let Some(tr) = seams::state_mut(core).requests.remove(&ticket) {
        send_answer(core, tr.c, tr.id, a);
    }
}

/// Every command of a request has run: send its answer (server_tool_answer). One held off
/// the queue is answered by its window (held_answered).
fn answer_turn(core: &mut Core, ticket: u64) -> CmdResult {
    let Some(tr) = seams::state_mut(core).requests.get_mut(&ticket) else {
        return CmdResult::Normal;
    };
    if tr.held.is_some() {
        tr.queued = true;
        return CmdResult::Normal;
    }
    let mut tr = seams::state_mut(core).requests.remove(&ticket).unwrap();
    let a = assemble(&tr.shape, &mut tr.slots, &mut 0, &mut |n| {
        seams::take_answer(core, n)
    });
    send_answer(core, tr.c, tr.id, a);
    CmdResult::Normal
}

// ------------------------------------------------------------------ running a request

/// Queues one request's commands, its answer theirs; a Batch's in order (server_tool_queue).
fn queue_one(core: &mut Core, ticket: u64, r: at_language::Request) {
    let Some(inner) = r.request else {
        refuse(
            core,
            ticket,
            error(
                ErrorKind::ErrorUnknownRequest,
                "a request the sessions role does not know",
            ),
        );
        return;
    };
    let (c, id) = {
        let tr = &seams::state(core).requests[&ticket];
        (tr.c, tr.id)
    };
    match inner {
        R::Batch(b) => {
            for r in b.requests {
                queue_one(core, ticket, r);
            }
        }
        // In a Batch: its events come with the Batch's id.
        R::Subscribe(s) => {
            let sub = seams::state_mut(core).subs.subscribe(c, id, &s.events);
            events::replay(core, &sub, &s);
            refuse(core, ticket, done());
        }
        R::Unsubscribe(u) => {
            let a = if seams::state_mut(core).subs.unsubscribe(c, u.id) {
                done()
            } else {
                error(ErrorKind::ErrorNotFound, "no such subscription")
            };
            refuse(core, ticket, a);
        }
        R::Notify(_) => refuse(
            core,
            ticket,
            error(
                ErrorKind::ErrorUnknownRequest,
                "the sessions role does not run this request yet",
            ),
        ),
        request => {
            let number = new_slot(core, ticket, None);
            let origin = Origin {
                answer: Some(number),
                ..Default::default()
            };
            Queue::append_with(core, Some(c), Some(c), origin, vec![Item::command(request)]);
        }
    }
}

/// A slot of a request answered without the queue.
fn refuse(core: &mut Core, ticket: u64, a: Answer) {
    new_slot(core, ticket, Some(a));
}

fn new_slot(core: &mut Core, ticket: u64, answer: Option<Answer>) -> u64 {
    let st = seams::state_mut(core);
    let number = st.number();
    if let Some(tr) = st.requests.get_mut(&ticket) {
        tr.slots.push(Slot { number, answer });
    }
    number
}

/// One request from a tool (server_tool_dispatch). False ends nothing; a frame that isn't a
/// request ends the connection.
pub fn dispatch(core: &mut Core, c: ClientId, kind: u32, data: &[u8]) -> bool {
    if kind != seams::MSG_LANGUAGE_REQUEST {
        return false;
    }
    if seams::client_is_identified(core, c) {
        seams::log_debug(&format!(
            "client {}: a request on a window's or tmux client's connection",
            c.0
        ));
        seams::end_connection(core, c);
        return true;
    }
    let ts = match at_language::ToSessions::decode(data) {
        Ok(ts) => ts,
        Err(_) => {
            seams::log_debug(&format!("client {}: not a request", c.0));
            seams::end_connection(core, c);
            return true;
        }
    };
    let Some(at_language::to_sessions::Message::Request(request)) = ts.message else {
        seams::log_debug(&format!("client {}: not a request", c.0));
        seams::end_connection(core, c);
        return true;
    };
    if !seams::client_is_tool(core, c) {
        identify(core, c, ts.caller.as_ref());
    } else {
        // One the move carried has its subscriptions and waits but no caller facts: its
        // next request's are kept.
        keep_caller(core, c, ts.caller.as_ref());
    }

    // Programs it starts start where it is, as from a command line.
    let cwd = ts
        .caller
        .as_ref()
        .map_or("", |f| f.working_directory.as_str());
    if !cwd.is_empty() && seams::usable_folder(cwd) {
        seams::client_set_cwd(core, c, cwd);
    } else if !seams::client_has_cwd(core, c) {
        let home = seams::home_folder().unwrap_or_else(|| "/".to_string());
        seams::client_set_cwd(core, c, &home);
    }

    let Some(r) = request.request.clone() else {
        seams::log_debug(&format!("client {}: a request with nothing in it", c.0));
        seams::end_connection(core, c);
        return true;
    };
    log_request(core, c, &r, ts.caller.as_ref());

    // Events come from now on, each with this request's id; answered once taken, so nothing
    // after the call can be missed, then the errors and changes it missed, before any live one.
    if let R::Subscribe(s) = &r {
        let sub = seams::state_mut(core).subs.subscribe(c, ts.id, &s.events);
        send_answer(core, c, ts.id, done());
        events::replay(core, &sub, s);
        return true;
    }

    // A Wait or LockChannel takes its turn on the queue but doesn't hold it: the answer goes
    // when the channel is signalled or the lock is free, and the tool's other requests run
    // meanwhile. In a Batch they are commands, which hold the Batch's queue. A WaitMove,
    // WaitRole and WaitRoleEnded likewise; a tool at Low takes the queue for its role waits,
    // whose gate refuses them as before.
    let low = seams::client_is_low_trust(core, c);
    let wait = match &r {
        R::ChannelWait(w) => Some(("server_tool_wait", WaitOn::Channel {
            channel: w.channel.clone(),
            lock: false,
        })),
        R::ChannelLock(w) => Some(("server_tool_wait", WaitOn::Channel {
            channel: w.channel.clone(),
            lock: true,
        })),
        R::OrdosWaitMove(w) => Some(("server_tool_wait_move", WaitOn::Move(w.r#move))),
        R::RoleWait(w) if !low => Some(("server_tool_wait_role", WaitOn::Role {
            instance: w.instance,
            whole: false,
        })),
        R::RoleWaitEnded(w) if !low => Some(("server_tool_wait_role", WaitOn::Role {
            instance: w.instance,
            whole: true,
        })),
        _ => None,
    };
    if let Some((name, on)) = wait {
        let ticket = add(core, ToolRequest::new(c, ts.id, What::Wait(on)));
        Queue::append(
            core,
            Some(c),
            Item::callback(name, Box::new(move |core, _| wait_turn(core, ticket))),
        );
        return true;
    }

    let mut tr = ToolRequest::new(c, ts.id, What::Commands);
    tr.shape = shape(&request);
    let ticket = add(core, tr);
    queue_one(core, ticket, request);
    Queue::append(
        core,
        Some(c),
        Item::callback(
            "server_tool_answer",
            Box::new(move |core, _| answer_turn(core, ticket)),
        ),
    );
    true
}

fn add(core: &mut Core, tr: ToolRequest) -> u64 {
    let st = seams::state_mut(core);
    let ticket = st.number();
    st.requests.insert(ticket, tr);
    ticket
}

/// The connection's first request makes it a tool's (server_tool_identify).
fn identify(core: &mut Core, c: ClientId, caller: Option<&at_language::CallerFacts>) {
    let pid = caller.map_or(-1, |f| i64::from(f.pid));
    seams::become_tool(core, c, pid);
    keep_caller(core, c, caller);
    // A role ready once it connects is up now.
    if pid > 0 {
        core.raise(ordos_sessions::events::Event::ToolConnected { pid: pid as u32 });
    }
}

/// Keeps a tool's caller facts, so what it starts can be placed where it is, unless it has
/// them (server_tool_keep_caller).
fn keep_caller(core: &mut Core, c: ClientId, caller: Option<&at_language::CallerFacts>) {
    let Some(caller) = caller else { return };
    seams::state_mut(core)
        .callers
        .entry(c)
        .or_insert_with(|| caller.clone());
}

/// The language's name for a request (its field in Request): `pane_split`, `batch`.
pub fn request_name(r: &R) -> String {
    if let Some(name) = at_language::command_name(r) {
        return name.replace(' ', "_");
    }
    match r {
        R::Batch(_) => "batch",
        R::SetOptions(_) => "set_options",
        R::Subscribe(_) => "subscribe",
        R::Unsubscribe(_) => "unsubscribe",
        R::Notify(_) => "notify",
        _ => "unknown",
    }
    .to_string()
}

/// Who asked what, one line per request at -v: `client <name>: <request> from pid <pid>` (on
/// Windows then `parent <pid>`), the pid the connection's process, else the one its caller
/// facts give. A proof reads from it which processes reached this world (TMT-5).
fn log_request(
    core: &Core,
    c: ClientId,
    r: &R,
    caller: Option<&at_language::CallerFacts>,
) {
    if seams::log_level() == 0 {
        return;
    }
    let name = seams::client_name(core, c);
    let mut pid = seams::client_pid(core, c);
    if pid <= 0 {
        if let Some(f) = caller {
            pid = i64::from(f.pid);
        }
    }
    let what = request_name(r);
    // And its parent's, read while the asker runs: most askers are gone by the time a proof
    // looks, and the parent tells whose call it was.
    if cfg!(windows) && pid > 0 {
        let parent = seams::pid_parent(pid as u32);
        seams::log_debug(&format!(
            "client {name}: {what} from pid {pid} parent {parent}"
        ));
        return;
    }
    seams::log_debug(&format!("client {name}: {what} from pid {pid}"));
}

// ------------------------------------------------------------------ waits

/// A wait's turn on the tool's queue: answered now if it needn't wait, else waiting, but the
/// queue goes on (server_tool_wait, _wait_move, _wait_role).
fn wait_turn(core: &mut Core, ticket: u64) -> CmdResult {
    let Some(tr) = seams::state(core).requests.get(&ticket).cloned() else {
        return CmdResult::Normal;
    };
    if seams::client_dead(core, tr.c) {
        seams::state_mut(core).requests.remove(&ticket);
        return CmdResult::Normal;
    }
    let What::Wait(on) = &tr.what else {
        return CmdResult::Normal;
    };
    wait_on(core, ticket, on);
    CmdResult::Normal
}

fn wait_on(core: &mut Core, ticket: u64, on: &WaitOn) {
    match seams::wait(core, ticket, on) {
        Waited::Now(Ok(a)) => finish(core, ticket, a),
        Waited::Now(Err(why)) => finish(core, ticket, error(ErrorKind::ErrorFailed, &why)),
        Waited::Later => {
            if let Some(tr) = seams::state_mut(core).requests.get_mut(&ticket) {
                tr.waiting = true;
            }
        }
    }
}

/// A wait has ended, or a held answer came: its answer, or why there is none (the C's
/// server_tool_woken, _move_answered, _role_answered and _held_answered). A held answer that
/// comes before its turn on the queue has passed waits for that turn.
pub fn waited(core: &mut Core, ticket: u64, result: Result<Answer, String>) {
    let a = result.unwrap_or_else(|why| error(ErrorKind::ErrorFailed, &why));
    let Some(tr) = seams::state_mut(core).requests.get_mut(&ticket) else {
        return;
    };
    if tr.held.is_some() {
        tr.held = None;
        if !tr.queued {
            if let Some(slot) = tr.slots.first_mut() {
                put(&mut slot.answer, a);
            }
            return;
        }
        let mut tr = seams::state_mut(core).requests.remove(&ticket).unwrap();
        let a = {
            if let Some(slot) = tr.slots.first_mut() {
                put(&mut slot.answer, a);
            }
            assemble(&tr.shape, &mut tr.slots, &mut 0, &mut |n| {
                seams::take_answer(core, n)
            })
        };
        send_answer(core, tr.c, tr.id, a);
        return;
    }
    finish(core, ticket, a);
}

/// A wait-shown or window-picture asks to answer later (answer_hold): a tool's request of its
/// own is held off the tool's queue, as a WaitMove is, so a move never waits for it. In a
/// Batch it holds the Batch's queue as before (None). The ticket comes back with the answer.
pub fn hold(core: &mut Core, item: &Item, window: u32, shown: bool) -> Option<u64> {
    let ticket = held(core, item, window, shown)?;
    let on = WaitOn::Shown { window, shown };
    if let Waited::Now(result) = seams::wait(core, ticket, &on) {
        waited(core, ticket, result);
    }
    Some(ticket)
}

/// The registry's answer_hold: hold, starting the window's wait; whether it held (a tool's lone
/// request off the queue) or the command waits on the queue itself.
pub fn answer_hold(core: &mut Core, item: &Item, window: u32, shown: bool) -> bool {
    hold(core, item, window, shown).is_some()
}

/// Marks the request an item answers as held, if it can be.
fn held(core: &mut Core, item: &Item, window: u32, shown: bool) -> Option<u64> {
    let number = seams::item_answer_request(core, item)?;
    let st = seams::state_mut(core);
    let (ticket, tr) = st
        .requests
        .iter_mut()
        .find(|(_, tr)| tr.slots.iter().any(|s| s.number == number))?;
    if tr.slots.len() != 1 || tr.held.is_some() || tr.shape != Shape::One {
        return None;
    }
    tr.held = Some((shown, window));
    Some(*ticket)
}

// ------------------------------------------------------------------ a tool that goes

/// A tool's connection has gone: its subscriptions and waits end, and its commands not run
/// yet are dropped. What already runs finishes, and the answers queued behind it go nowhere
/// (server_tool_lost).
pub fn lost(core: &mut Core, c: ClientId) {
    if !seams::client_is_tool(core, c) {
        return;
    }
    let st = seams::state_mut(core);
    st.callers.remove(&c);
    st.subs.drop_client(c);
    let mine: Vec<(u64, ToolRequest)> = st
        .requests
        .iter()
        .filter(|(_, tr)| tr.c == c)
        .map(|(t, tr)| (*t, tr.clone()))
        .collect();
    for (ticket, tr) in mine {
        if let Some((shown, window)) = tr.held {
            seams::wait_cancel(core, ticket, &WaitOn::Shown { window, shown });
            let st = seams::state_mut(core);
            // Else its turn on the queue forgets it.
            if tr.queued {
                st.requests.remove(&ticket);
            } else if let Some(t) = st.requests.get_mut(&ticket) {
                t.held = None;
            }
        } else if tr.waiting {
            if let What::Wait(on) = &tr.what {
                seams::wait_cancel(core, ticket, on);
            }
            seams::state_mut(core).requests.remove(&ticket);
        }
    }
    if Queue::drop_commands(core, c) {
        // What runs keeps the client, and so its queue, until it ends: the C's queue items each
        // held their client; here the gone list holds it, so the move waits for it (busy).
        seams::client_hold(core, c);
        seams::state_mut(core).gone.push(c);
    }
}

/// Runs the queues of tools that have gone until they are empty (server_tool_loop).
pub fn loop_pass(core: &mut Core) {
    let gone = seams::state(core).gone.clone();
    for c in gone {
        Queue::next(core, Some(c));
        if Queue::is_empty(core, Some(c)) {
            seams::state_mut(core).gone.retain(|g| *g != c);
            seams::client_release(core, c);
        }
    }
}

/// Why the move must wait for a tool, or for tools that have gone (None): a request still
/// running. An idle tool, its subscriptions and its waits are carried, each only waiting for
/// an event; a LockChannel waiting is not, since a channel's lock is not (server_tool_busy).
pub fn busy(core: &Core, c: Option<ClientId>) -> Option<String> {
    let Some(c) = c else {
        return (!seams::state(core).gone.is_empty())
            .then(|| "a request from a tool that has gone is running".to_string());
    };
    if !Queue::is_empty(core, Some(c)) {
        return Some(format!(
            "tool {} has a request running",
            seams::client_name(core, c)
        ));
    }
    let locked = seams::state(core).requests.values().any(|tr| {
        tr.c == c
            && tr.waiting
            && matches!(tr.what, What::Wait(WaitOn::Channel { lock: true, .. }))
    });
    locked.then(|| {
        format!(
            "tool {} is waiting for a lock",
            seams::client_name(core, c)
        )
    })
}

// ------------------------------------------------------------------ the move

/// A tool's subscriptions, Waits, WaitMoves, then WaitRoles and WaitRoleEnds, then its held
/// WaitShowns and WindowPictures, carried to the new build (server_tool_upgrade_save).
pub fn save(st: &Requests, c: ClientId, w: &mut Writer) {
    let subs: Vec<_> = st.subs.of(c).collect();
    w.u32(subs.len() as u32);
    for s in subs {
        w.u32(s.id);
        w.u32(s.kinds);
    }
    let mine = |f: &dyn Fn(&ToolRequest) -> bool| -> Vec<&ToolRequest> {
        st.requests.values().filter(|tr| tr.c == c && f(tr)).collect()
    };
    let waits = mine(&|tr| {
        tr.waiting && matches!(tr.what, What::Wait(WaitOn::Channel { lock: false, .. }))
    });
    w.u32(waits.len() as u32);
    for tr in waits {
        if let What::Wait(WaitOn::Channel { channel, .. }) = &tr.what {
            w.u32(tr.id);
            w.str(Some(channel));
        }
    }
    let moves = mine(&|tr| tr.waiting && matches!(tr.what, What::Wait(WaitOn::Move(_))));
    w.u32(moves.len() as u32);
    for tr in moves {
        if let What::Wait(WaitOn::Move(m)) = &tr.what {
            w.u32(tr.id);
            w.u64(*m);
        }
    }
    let roles = mine(&|tr| tr.waiting && matches!(tr.what, What::Wait(WaitOn::Role { .. })));
    w.u32(roles.len() as u32);
    for tr in roles {
        if let What::Wait(WaitOn::Role { instance, whole }) = &tr.what {
            w.u32(tr.id);
            w.u64(*instance);
            w.u32(*whole as u32);
        }
    }
    let held = mine(&|tr| tr.held.is_some() && tr.queued);
    w.u32(held.len() as u32);
    for tr in held {
        let (shown, window) = tr.held.unwrap();
        w.u32(tr.id);
        w.u32(if shown { HELD_SHOWN } else { HELD_PICTURE });
        w.u32(window);
    }
}

/// What a tool carried from the old build reads as (server_tool_upgrade_restore): each
/// request it waits on, in the order written. A build before WaitMoves, WaitRoles or held
/// answers wrote fewer lists; what it didn't write is none.
#[derive(Debug, Default, PartialEq)]
pub struct Carried {
    pub subs: Vec<(u32, u32)>,
    pub waits: Vec<(u32, String)>,
    pub moves: Vec<(u32, u64)>,
    pub roles: Vec<(u32, u64, bool)>,
    /// (id, shown, window)
    pub held: Vec<(u32, bool, u32)>,
}

fn count(r: &mut Reader<'_>) -> Result<u32, String> {
    let n = r.u32()?;
    if n as usize > r.left() {
        return Err(r.fail());
    }
    Ok(n)
}

pub fn read_carried(r: &mut Reader<'_>) -> Result<Carried, String> {
    let mut out = Carried::default();
    for _ in 0..count(r)? {
        out.subs.push((r.u32()?, r.u32()?));
    }
    for _ in 0..count(r)? {
        let id = r.u32()?;
        out.waits.push((id, r.str()?.unwrap_or_default()));
    }
    if r.left() == 0 {
        return Ok(out);
    }
    for _ in 0..count(r)? {
        out.moves.push((r.u32()?, r.u64()?));
    }
    if r.left() == 0 {
        return Ok(out);
    }
    for _ in 0..count(r)? {
        out.roles.push((r.u32()?, r.u64()?, r.u32()? != 0));
    }
    if r.left() == 0 {
        return Ok(out);
    }
    for _ in 0..count(r)? {
        let id = r.u32()?;
        let shown = r.u32()? == HELD_SHOWN;
        out.held.push((id, shown, r.u32()?));
    }
    if r.failed() {
        return Err(r.fail());
    }
    Ok(out)
}

/// A tool carried from the old build: its name, subscriptions and waits, each going on here.
pub fn restore(core: &mut Core, c: ClientId, r: &mut Reader<'_>) -> Result<(), String> {
    seams::rename_tool(core, c);
    let carried = read_carried(r)?;
    for (id, kinds) in carried.subs {
        seams::state_mut(core)
            .subs
            .list
            .push(crate::subs::Sub { c, id, kinds });
    }
    for (id, channel) in carried.waits {
        let on = WaitOn::Channel {
            channel,
            lock: false,
        };
        let ticket = add(core, ToolRequest::new(c, id, What::Wait(on.clone())));
        wait_on(core, ticket, &on);
    }
    let carry = |core: &mut Core, id: u32, on: WaitOn| {
        let mut tr = ToolRequest::new(c, id, What::Wait(on.clone()));
        tr.waiting = true;
        let ticket = add(core, tr);
        seams::wait_carried(core, ticket, &on);
    };
    for (id, m) in carried.moves {
        carry(core, id, WaitOn::Move(m));
    }
    for (id, instance, whole) in carried.roles {
        carry(core, id, WaitOn::Role { instance, whole });
    }
    // Held WaitShowns and WindowPictures: the window piece answers each once this build
    // draws.
    for (id, shown, window) in carried.held {
        let mut tr = ToolRequest::new(c, id, What::Commands);
        tr.held = Some((shown, window));
        tr.queued = true;
        let ticket = add(core, tr);
        new_slot(core, ticket, None);
        seams::wait_carried(core, ticket, &WaitOn::Shown { window, shown });
    }
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;

    fn slot(number: u64, answer: Option<Answer>) -> Slot {
        Slot { number, answer }
    }

    #[test]
    fn an_error_stays() {
        let mut a = None;
        put(&mut a, done());
        put(&mut a, error(ErrorKind::ErrorFailed, "x"));
        put(&mut a, done());
        assert!(is_error(&a));
        put(&mut a, error(ErrorKind::ErrorNotFound, "y"));
        assert_eq!(a, Some(error(ErrorKind::ErrorNotFound, "y")));
    }

    #[test]
    fn a_batch_is_answered_in_its_shape() {
        let req = |r: R| at_language::Request { request: Some(r) };
        let inner = req(R::Batch(at_language::Batch {
            requests: vec![req(R::Unsubscribe(Default::default()))],
        }));
        let batch = req(R::Batch(at_language::Batch {
            requests: vec![
                req(R::Subscribe(Default::default())),
                inner,
                at_language::Request { request: None },
            ],
        }));
        let s = shape(&batch);
        assert_eq!(
            s,
            Shape::Batch(vec![Shape::One, Shape::Batch(vec![Shape::One]), Shape::One])
        );
        let mut slots = vec![
            slot(1, None),
            slot(2, Some(error(ErrorKind::ErrorNotFound, "no such subscription"))),
            slot(3, None),
        ];
        let mut asked = Vec::new();
        let a = assemble(&s, &mut slots, &mut 0, &mut |n| {
            asked.push(n);
            (n == 1).then(|| answer(at_language::answer::Answer::Output(at_language::Output {
                lines: vec!["l".into()],
            })))
        });
        assert_eq!(asked, [1, 2, 3]);
        let Some(at_language::answer::Answer::Answers(top)) = a.answer else {
            panic!("{a:?}")
        };
        assert_eq!(top.answers.len(), 3);
        assert!(matches!(
            top.answers[0].answer,
            Some(at_language::answer::Answer::Output(_))
        ));
        let Some(at_language::answer::Answer::Answers(inner)) = &top.answers[1].answer else {
            panic!()
        };
        assert_eq!(
            inner.answers,
            [error(ErrorKind::ErrorNotFound, "no such subscription")]
        );
        assert_eq!(top.answers[2], done());
    }

    #[test]
    fn a_held_answer_goes_after_the_commands_unless_they_failed() {
        let mut slots = vec![slot(1, Some(done()))];
        let a = assemble(&Shape::One, &mut slots, &mut 0, &mut |_| {
            Some(error(ErrorKind::ErrorFailed, "f"))
        });
        assert_eq!(a, error(ErrorKind::ErrorFailed, "f"));
        let shown = answer(at_language::answer::Answer::Shown(Default::default()));
        let mut slots = vec![slot(1, Some(shown.clone()))];
        let a = assemble(&Shape::One, &mut slots, &mut 0, &mut |_| Some(done()));
        assert_eq!(a, shown);
    }

    fn sample() -> Requests {
        let mut st = Requests::default();
        let c = ClientId(4);
        st.subs.subscribe(c, 9, &[1, 2]);
        st.subs.subscribe(ClientId(5), 1, &[]);
        let mut add = |tr: ToolRequest| {
            let t = st.number();
            st.requests.insert(t, tr);
        };
        let wait = |what, waiting| {
            let mut tr = ToolRequest::new(c, 20, What::Wait(what));
            tr.waiting = waiting;
            tr
        };
        add(wait(WaitOn::Channel { channel: "ch".into(), lock: false }, true));
        // Not yet on its turn, and a lock: neither is carried.
        add(wait(WaitOn::Channel { channel: "no".into(), lock: false }, false));
        add(wait(WaitOn::Channel { channel: "lk".into(), lock: true }, true));
        add(wait(WaitOn::Move(77), true));
        add(wait(WaitOn::Role { instance: 3, whole: true }, true));
        let mut held = ToolRequest::new(c, 30, What::Commands);
        held.held = Some((false, 6));
        held.queued = true;
        add(held);
        st
    }

    #[test]
    fn a_tool_moves_byte_for_byte() {
        let st = sample();
        let mut w = Writer::new();
        save(&st, ClientId(4), &mut w);
        let mut want = Writer::new();
        want.u32(1);
        want.u32(9);
        want.u32(0b110);
        want.u32(1);
        want.u32(20);
        want.str(Some("ch"));
        want.u32(1);
        want.u32(20);
        want.u64(77);
        want.u32(1);
        want.u32(20);
        want.u64(3);
        want.u32(1);
        want.u32(1);
        want.u32(30);
        want.u32(HELD_PICTURE);
        want.u32(6);
        assert_eq!(w.bytes, want.bytes);

        let back = read_carried(&mut Reader::new(&w.bytes)).unwrap();
        assert_eq!(
            back,
            Carried {
                subs: vec![(9, 0b110)],
                waits: vec![(20, "ch".into())],
                moves: vec![(20, 77)],
                roles: vec![(20, 3, true)],
                held: vec![(30, false, 6)],
            }
        );
    }

    #[test]
    fn an_older_build_wrote_fewer_lists() {
        let mut w = Writer::new();
        w.u32(0);
        w.u32(1);
        w.u32(2);
        w.str(Some("c"));
        let back = read_carried(&mut Reader::new(&w.bytes)).unwrap();
        assert_eq!(back.waits, [(2, "c".to_string())]);
        assert!(back.moves.is_empty() && back.held.is_empty());
        // Nothing at all (a v5 tool with no bytes kept) is a tool with nothing.
        assert_eq!(read_carried(&mut Reader::new(&[])).unwrap(), Carried::default());
        // A count past the bytes is a failure.
        let mut w = Writer::new();
        w.u32(50);
        assert!(read_carried(&mut Reader::new(&w.bytes)).is_err());
    }

    #[test]
    fn request_names_are_the_languages() {
        assert_eq!(request_name(&R::Batch(Default::default())), "batch");
        assert_eq!(request_name(&R::Subscribe(Default::default())), "subscribe");
        let name = request_name(&R::PaneSplit(Default::default()));
        assert_eq!(name, "pane_split");
    }
}
