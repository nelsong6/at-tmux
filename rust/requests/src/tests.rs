//! The request flow on a real core: frames in through the registered handler, the tool's
//! queue run, frames out (the test outbox in place of the connection).

use crate::seams::{self, Queue, WaitOn, Waited};
use at_language::answer::Answer as A;
use at_language::from_sessions::Message as M;
use at_language::request::Request as R;
use at_language::{Answer, ErrorKind};
use ordos_sessions::events::Event;
use ordos_sessions::ids::ClientId;
use ordos_sessions::restore::handover::{HandoverPart, Reader, Writer};
use ordos_sessions::Core;
use prost::Message;
use std::cell::RefCell;

fn world() -> Core {
    let mut core = Core::new(ordos_platform::reactor::Reactor::new());
    crate::register(&mut core.registry);
    core
}

fn tool(core: &mut Core) -> ClientId {
    ordos_sessions::server::client::create(core, None)
}

fn req(r: R) -> at_language::Request {
    at_language::Request { request: Some(r) }
}

fn send(core: &mut Core, c: ClientId, id: u32, r: at_language::Request) {
    let ts = at_language::ToSessions {
        id,
        caller: Some(at_language::CallerFacts {
            pid: 4242,
            ..Default::default()
        }),
        message: Some(at_language::to_sessions::Message::Request(r)),
    };
    let handler = core.registry.connections[0].2;
    assert!(handler(core, c, seams::MSG_LANGUAGE_REQUEST, &ts.encode_to_vec()));
    for _ in 0..4 {
        Queue::run(core);
    }
}

/// What a client was sent, decoded, and taken.
fn sent(core: &mut Core, c: ClientId) -> Vec<(u32, M)> {
    let out = std::mem::take(&mut seams::state_mut(core).outbox);
    let mut mine = Vec::new();
    for (to, kind, bytes) in out {
        if to != c {
            seams::state_mut(core).outbox.push((to, kind, bytes));
            continue;
        }
        let fs = at_language::FromSessions::decode(&bytes[..]).unwrap();
        let expect = match fs.message {
            Some(M::Answer(_)) => seams::MSG_LANGUAGE_ANSWER,
            _ => seams::MSG_LANGUAGE_EVENT,
        };
        assert_eq!(kind, expect);
        mine.push((fs.id, fs.message.unwrap()));
    }
    mine
}

fn error_kind(a: &Answer) -> Option<ErrorKind> {
    match &a.answer {
        Some(A::Error(e)) => ErrorKind::try_from(e.kind).ok(),
        _ => None,
    }
}

fn done() -> Answer {
    Answer {
        answer: Some(A::Done(at_language::Done {})),
    }
}

#[test]
fn the_first_request_makes_a_tool() {
    let mut core = world();
    let c = tool(&mut core);
    send(&mut core, c, 1, req(R::Unsubscribe(at_language::Unsubscribe { id: 3 })));
    assert!(seams::client_is_tool(&core, c));
    assert_eq!(seams::client_name(&core, c), "tool-4242");
    assert_eq!(seams::state(&core).callers[&c].pid, 4242);
    assert!(seams::client_has_cwd(&core, c));
}

#[test]
fn a_subscribe_is_answered_then_sent_what_it_missed() {
    let mut core = world();
    for text in ["one", "two", "three"] {
        core.raise(Event::ErrorLogged {
            text: text.into(),
            fields: vec![("k".into(), "v".into())],
        });
    }
    let c = tool(&mut core);
    let s = at_language::Subscribe {
        events: vec![at_language::EventKind::EventErrorLogged as i32],
        errors_after: Some(1),
        environment_after: None,
    };
    send(&mut core, c, 5, req(R::Subscribe(s)));
    let got = sent(&mut core, c);
    assert_eq!(got[0], (5, M::Answer(done())));
    let texts: Vec<(u32, String, u64)> = got[1..]
        .iter()
        .map(|(id, m)| match m {
            M::Event(at_language::Event {
                event: Some(at_language::event::Event::ErrorLogged(e)),
            }) => (*id, e.message.clone(), e.number),
            other => panic!("{other:?}"),
        })
        .collect();
    assert_eq!(texts, [(5, "two".into(), 2), (5, "three".into(), 3)]);

    // A live one comes after, with the subscription's id; another kind goes nowhere.
    core.raise(Event::ErrorLogged {
        text: "four".into(),
        fields: vec![],
    });
    core.raise(Event::ChannelSignalled {
        channel: "x".into(),
    });
    let got = sent(&mut core, c);
    assert_eq!(got.len(), 1);
    assert_eq!(got[0].0, 5);
}

#[test]
fn a_batch_is_answered_once_in_order() {
    let mut core = world();
    let c = tool(&mut core);
    let batch = R::Batch(at_language::Batch {
        requests: vec![
            req(R::Unsubscribe(at_language::Unsubscribe { id: 9 })),
            at_language::Request { request: None },
            req(R::Subscribe(Default::default())),
        ],
    });
    send(&mut core, c, 7, req(batch));
    let got = sent(&mut core, c);
    assert_eq!(got.len(), 1);
    let (7, M::Answer(Answer { answer: Some(A::Answers(a)) })) = &got[0] else {
        panic!("{got:?}")
    };
    let kinds: Vec<_> = a.answers.iter().map(error_kind).collect();
    assert_eq!(
        kinds,
        [
            Some(ErrorKind::ErrorNotFound),
            Some(ErrorKind::ErrorUnknownRequest),
            None
        ]
    );
    assert_eq!(a.answers[2], done());
    // The Batch's subscription takes the Batch's id.
    assert_eq!(seams::state(&core).subs.list[0].id, 7);
    assert!(seams::state(&core).requests.is_empty());
}

#[test]
fn a_wait_nothing_serves_fails() {
    let mut core = world();
    let c = tool(&mut core);
    send(
        &mut core,
        c,
        2,
        req(R::ChannelWait(at_language::ChannelWait {
            channel: "ch".into(),
        })),
    );
    let got = sent(&mut core, c);
    let (2, M::Answer(a)) = &got[0] else { panic!() };
    assert_eq!(error_kind(a), Some(ErrorKind::ErrorFailed));
    assert!(seams::state(&core).requests.is_empty());
}

thread_local! {
    static SEEN: RefCell<Vec<String>> = const { RefCell::new(Vec::new()) };
}
fn seen() -> Vec<String> {
    SEEN.with(|s| s.borrow_mut().drain(..).collect())
}

/// Holds every move wait, noting what it is asked.
struct Moves;
impl ordos_sessions::waits::Waiter for Moves {
    fn handles(&self, on: &WaitOn) -> bool {
        matches!(on, WaitOn::Move(_))
    }
    fn wait(&mut self, _: &mut Core, ticket: u64, on: &WaitOn) -> Waited {
        SEEN.with(|s| s.borrow_mut().push(format!("wait {ticket} {on:?}")));
        Waited::Later
    }
    fn carried(&mut self, _: &mut Core, ticket: u64, _on: &ordos_sessions::waits::WaitOn) {
        SEEN.with(|s| s.borrow_mut().push(format!("carried {ticket}")));
    }
    fn cancel(&mut self, _: &mut Core, ticket: u64) {
        SEEN.with(|s| s.borrow_mut().push(format!("cancel {ticket}")));
    }
}

fn wait_move(core: &mut Core, c: ClientId, id: u32) {
    send(
        core,
        c,
        id,
        req(R::OrdosWaitMove(at_language::OrdosWaitMove { r#move: 11 })),
    );
}

#[test]
fn a_held_wait_is_answered_when_its_owner_says() {
    let mut core = world();
    core.registry.waiters.push(Box::new(Moves));
    let c = tool(&mut core);
    wait_move(&mut core, c, 3);
    // Held off the queue: the tool's next request runs meanwhile.
    send(&mut core, c, 4, req(R::Unsubscribe(Default::default())));
    let got = sent(&mut core, c);
    assert_eq!(got.len(), 1);
    assert_eq!(got[0].0, 4);
    let ticket = *seams::state(&core).requests.keys().next().unwrap();
    assert_eq!(seen(), [format!("wait {ticket} Move(11)")]);
    assert!(seams::state(&core).requests[&ticket].waiting);

    let answer = Answer {
        answer: Some(A::Move(Default::default())),
    };
    crate::answer_wait(&mut core, ticket, Ok(answer.clone()));
    assert_eq!(sent(&mut core, c), [(3, M::Answer(answer))]);
    assert!(seams::state(&core).requests.is_empty());

    // A wait that ends without an answer is a failure with its reason.
    wait_move(&mut core, c, 5);
    let ticket = *seams::state(&core).requests.keys().next().unwrap();
    ordos_sessions::waits::waited(&mut core, ticket, Err("the move failed".into()));
    let got = sent(&mut core, c);
    let (5, M::Answer(a)) = &got[0] else { panic!() };
    assert_eq!(error_kind(a), Some(ErrorKind::ErrorFailed));
    seen();
}

#[test]
fn a_tool_that_goes_takes_its_subscriptions_and_waits() {
    let mut core = world();
    core.registry.waiters.push(Box::new(Moves));
    let c = tool(&mut core);
    let other = tool(&mut core);
    send(&mut core, c, 1, req(R::Subscribe(Default::default())));
    send(&mut core, other, 1, req(R::Subscribe(Default::default())));
    wait_move(&mut core, c, 2);
    let ticket = *seams::state(&core).requests.keys().next().unwrap();
    seen();
    core.raise(Event::ClientLost(c));
    assert_eq!(seen(), [format!("cancel {ticket}")]);
    let st = seams::state(&core);
    assert!(st.requests.is_empty());
    assert!(!st.callers.contains_key(&c));
    assert_eq!(st.subs.list.len(), 1);
    assert_eq!(st.subs.list[0].c, other);
}

#[test]
fn the_move_carries_kept_events_and_each_tools_waits() {
    let mut core = world();
    core.registry.waiters.push(Box::new(Moves));
    core.raise(Event::ErrorLogged {
        text: "e".into(),
        fields: vec![],
    });
    let c = tool(&mut core);
    send(&mut core, c, 1, req(R::Subscribe(Default::default())));
    wait_move(&mut core, c, 2);
    seen();
    assert_eq!(crate::Part.busy(&core), None);
    let mut w = Writer::new();
    crate::Part.save(&mut core, &mut w).unwrap();

    // The new build: the same client, carried as a tool.
    let mut new = world();
    new.registry.waiters.push(Box::new(Moves));
    let c2 = tool(&mut new);
    assert_eq!(c2, c);
    seams::become_tool(&mut new, c, 4242);
    crate::Part
        .restore(&mut new, &mut Reader::new(&w.bytes), 1)
        .unwrap();
    let st = seams::state(&new);
    assert_eq!(st.errors.ring.len(), 1);
    assert_eq!(st.errors.next, 2);
    assert_eq!(st.subs.list.len(), 1);
    assert_eq!(st.subs.list[0].id, 1);
    let ticket = *st.requests.keys().next().unwrap();
    assert!(st.requests[&ticket].waiting);
    assert_eq!(seen(), [format!("carried {ticket}")]);

    // A client that isn't a tool here can't take one over.
    let mut bare = world();
    tool(&mut bare);
    assert!(crate::Part
        .restore(&mut bare, &mut Reader::new(&w.bytes), 1)
        .is_err());
}

#[test]
fn the_environment_is_numbered_and_kept() {
    let mut core = world();
    assert_eq!(crate::events::environment_number(&core), 0);
    core.raise(Event::EnvironmentChanged {
        session: None,
        name: "PATH".into(),
        value: Some("x".into()),
    });
    core.raise(Event::EnvironmentChanged {
        session: Some(ordos_sessions::SessionId(2)),
        name: "A".into(),
        value: None,
    });
    assert_eq!(crate::events::environment_number(&core), 2);
    let k = &seams::state(&core).env_changes;
    let last = at_language::EnvironmentChanged::decode(&k.ring[1].1[..]).unwrap();
    assert_eq!(last.name, "A");
    assert_eq!(last.value, None);
    assert_eq!(last.session, Some(at_language::SessionId { id: 2 }));
    assert_eq!(last.number, 2);
}
