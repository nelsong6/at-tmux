//! Waits, events and hooks (ATT-55, language-and-tools.md section 2 steps 5-7):
//! a Wait that doesn't hold its tool's requests, subscriptions that get each
//! change typed with their own id, a hook whose typed action takes the dead
//! pane from its event after the tool that armed it has gone, and what happens
//! to a tool that goes and to an idle tool when the sessions role moves.

use std::collections::HashMap;
use std::io::{Read, Write};
use std::sync::mpsc::{self, Receiver};
use std::time::{Duration, Instant};

use at_language::transport::{
    self, append_frame, read_frame, MSG_ANSWER, MSG_EVENT, MSG_REQUEST, MSG_WINDOW,
};
use at_language::{
    action, answer, event, from_sessions, from_window, request, target, to_sessions, value, Action,
    ArgFromEvent, Attach, Batch, CallerFacts, ChannelLock, ChannelSignal, ChannelSignalled,
    ChannelUnlock, ChannelWait, Colour, Colours, EnvironmentChanged, EnvironmentSet, ErrorKind,
    Event, EventKind, Field, FromSessions, FromWindow, HookScope, HookSet, Kill, KillKind, List,
    ListKind, ListScope, MoveOutcome, OptionChanged, OptionScope, OptionSet, OptionShow, OrdosMove,
    OrdosWaitMove, PaneExited, PaneSplit, Program, Query, Request, Resize, Role, RoleStart,
    RoleWaitEnded, SessionId, SessionNew, SplitDirection, Subscribe, Subscription, TabId, TabNew,
    TabRename, Target, ToSessions, Unsubscribe, Value, World as Tool,
};
use prost::Message;

mod common;
use common::{
    connect, first_pane, get, kind, known, move_words, new_build, pane, session, text, World,
};

/// How long any one thing the test waits for may take.
const WAIT: Duration = Duration::from_secs(30);

/// A tool's connection driven frame by frame, for what the generated client
/// can't show: the order answers come in on one connection, and a tool that
/// goes mid-request. Dropping it closes the connection.
struct Raw {
    read: Option<Box<dyn Read + Send>>,
    write: Box<dyn Write + Send>,
}

impl Raw {
    fn connect(world: &World) -> Raw {
        let (read, write) = transport::dial(&world.name).expect("dial the world");
        Raw {
            read: Some(read),
            write,
        }
    }

    fn send(&mut self, id: u32, r: request::Request) {
        let m = ToSessions {
            id,
            caller: Some(CallerFacts {
                pid: std::process::id(),
                ..Default::default()
            }),
            message: Some(to_sessions::Message::Request(Request { request: Some(r) })),
        };
        let mut frame = Vec::new();
        append_frame(
            &mut frame,
            MSG_REQUEST,
            std::process::id(),
            &m.encode_to_vec(),
        );
        self.write.write_all(&frame).expect("send a request");
        self.write.flush().unwrap();
    }

    /// The next answer, with its id; a test fails rather than hangs.
    fn answer(&mut self) -> (u32, answer::Answer) {
        loop {
            let mut read = self.read.take().expect("the read half");
            let (tx, rx) = mpsc::channel();
            std::thread::spawn(move || {
                let frame = read_frame(&mut read);
                let _ = tx.send((read, frame));
            });
            let (read, frame) = rx.recv_timeout(WAIT).expect("an answer in time");
            self.read = Some(read);
            let (typ, payload) = frame.expect("a frame");
            if typ != MSG_ANSWER && typ != MSG_EVENT {
                continue;
            }
            let m = FromSessions::decode(payload.as_slice()).expect("a message");
            match m.message {
                Some(from_sessions::Message::Answer(a)) => {
                    return (m.id, a.answer.expect("an answer"))
                }
                other => panic!("not an answer: {other:?}"),
            }
        }
    }
}

fn list_panes() -> request::Request {
    request::Request::List(List {
        kind: ListKind::ListPanes as i32,
        scope: ListScope::All as i32,
        fields: vec![known(Field::PaneId)],
        ..Default::default()
    })
}

fn wait(channel: &str) -> request::Request {
    request::Request::ChannelWait(ChannelWait {
        channel: channel.into(),
    })
}

fn signal(tool: &Tool, channel: &str) {
    tool.channel_signal(ChannelSignal {
        channel: channel.into(),
    })
    .expect("signal");
}

fn window(id: u32) -> Target {
    Target {
        target: Some(target::Target::Tab(TabId { id })),
    }
}

/// A Subscription's events, handed over with a time limit so a missing event
/// fails the test rather than hanging it.
fn events(sub: Subscription) -> Receiver<Event> {
    let (tx, rx) = mpsc::channel();
    std::thread::spawn(move || {
        for e in sub {
            if tx.send(e).is_err() {
                break;
            }
        }
    });
    rx
}

/// The next event that `want` picks out, passing over others.
fn next<T>(rx: &Receiver<Event>, what: &str, want: impl Fn(event::Event) -> Option<T>) -> T {
    let deadline = Instant::now() + WAIT;
    loop {
        let left = deadline.saturating_duration_since(Instant::now());
        let e = rx
            .recv_timeout(left)
            .unwrap_or_else(|_| panic!("no {what} event"));
        if let Some(t) = e.event.and_then(&want) {
            return t;
        }
    }
}

/// A program a pane runs that exits with this status.
fn exits_with(status: u32) -> Program {
    let argv = if cfg!(windows) {
        vec!["cmd.exe".into(), "/c".into(), format!("exit {status}")]
    } else {
        vec!["/bin/sh".into(), "-c".into(), format!("exit {status}")]
    };
    Program {
        argv,
        ..Default::default()
    }
}

/// Panes stay when their program exits, so pane-died fires.
fn remain_on_exit(tool: &Tool) {
    tool.option_set(OptionSet {
        scope: OptionScope::Tab as i32,
        global: true,
        name: "remain-on-exit".into(),
        value: Some(text("on")),
        ..Default::default()
    })
    .expect("remain-on-exit");
}

/// A global user option's value, if it is set.
fn user_option(tool: &Tool, name: &str) -> Option<Value> {
    let shown = tool
        .option_show(OptionShow {
            global: true,
            name: Some(name.into()),
            quiet: true,
            ..Default::default()
        })
        .expect("show a global user option");
    shown.options.into_iter().next().and_then(|o| o.value)
}

/// Waits until a global user option is set.
fn until_set(tool: &Tool, name: &str) -> Value {
    let deadline = Instant::now() + WAIT;
    loop {
        if let Some(v) = user_option(tool, name) {
            return v;
        }
        assert!(Instant::now() < deadline, "{name} was never set");
        std::thread::sleep(Duration::from_millis(50));
    }
}

/// A server fact, as text.
fn server_text(tool: &Tool, field: Field) -> String {
    let record = tool
        .query(Query {
            target: Some(session("primary")),
            fields: vec![known(field)],
        })
        .expect("a server fact");
    match get(&record, field) {
        Some(value::Value::Text(s)) => s,
        Some(value::Value::Number(n)) => n.to_string(),
        other => panic!("{field:?} is {other:?}"),
    }
}

/// A Batch that sets @started, then waits on a channel, holding its tool's
/// queue as wait-for does, then sets @after.
fn held_batch(channel: &str) -> request::Request {
    let set = |name: &str| Request {
        request: Some(request::Request::OptionSet(OptionSet {
            global: true,
            name: name.into(),
            value: Some(text("ran")),
            ..Default::default()
        })),
    };
    request::Request::Batch(Batch {
        requests: vec![
            set("@started"),
            Request {
                request: Some(wait(channel)),
            },
            set("@after"),
        ],
    })
}

#[test]
fn wait_does_not_hold_the_tools_requests() {
    let world = World::start("wait");
    let mut raw = Raw::connect(&world);

    raw.send(1, wait("ready"));
    raw.send(2, list_panes());
    let (id, a) = raw.answer();
    assert_eq!(id, 2, "the List is answered while the Wait waits");
    assert!(matches!(a, answer::Answer::Records(_)), "{a:?}");

    signal(&connect(&world), "ready");
    let (id, a) = raw.answer();
    assert_eq!(id, 1);
    assert!(matches!(a, answer::Answer::Done(_)), "{a:?}");

    // Signalled first, a Wait is answered at once.
    let tool = connect(&world);
    signal(&tool, "early");
    tool.channel_wait(ChannelWait {
        channel: "early".into(),
    })
    .expect("an early signal is kept");
}

#[test]
fn lock_waits_for_its_unlock() {
    let world = World::start("lock");
    let mut holder = Raw::connect(&world);
    let mut waiter = Raw::connect(&world);
    let lock = || {
        request::Request::ChannelLock(ChannelLock {
            channel: "lk".into(),
        })
    };

    holder.send(1, lock());
    assert_eq!(holder.answer().0, 1, "a free lock is taken at once");

    waiter.send(1, lock());
    waiter.send(2, list_panes());
    assert_eq!(waiter.answer().0, 2, "the waiter's List runs meanwhile");

    holder.send(
        2,
        request::Request::ChannelUnlock(ChannelUnlock {
            channel: "lk".into(),
        }),
    );
    assert_eq!(holder.answer().0, 2);
    let (id, a) = waiter.answer();
    assert_eq!(id, 1, "the lock passes to the waiter");
    assert!(matches!(a, answer::Answer::Done(_)), "{a:?}");
}

#[test]
fn subscriptions_get_their_events() {
    let world = World::start("events");
    let tool = connect(&world);
    let primary = tool
        .query(Query {
            target: Some(session("primary")),
            fields: vec![known(Field::SessionId)],
        })
        .expect("the session");
    let primary = match get(&primary, Field::SessionId) {
        Some(value::Value::Session(s)) => s.id,
        other => panic!("session_id is {other:?}"),
    };

    let kinds = [
        EventKind::EventTabAdded,
        EventKind::EventTabRenamed,
        EventKind::EventTabClosed,
        EventKind::EventPaneExited,
        EventKind::EventPaneClosed,
        EventKind::EventSessionAdded,
        EventKind::EventSessionClosed,
        EventKind::EventOptionChanged,
    ];
    let all = tool
        .subscribe(Subscribe {
            events: kinds.iter().map(|k| *k as i32).collect(),
            ..Default::default()
        })
        .expect("subscribe");
    let channels = tool
        .subscribe(Subscribe {
            events: vec![EventKind::EventChannelSignalled as i32],
            ..Default::default()
        })
        .expect("subscribe to channels");
    assert_ne!(all.id, channels.id);
    let all_id = all.id;
    let all = events(all);
    let channels = events(channels);

    // A window added, renamed and closed.
    let made = tool
        .tab_new(TabNew {
            target: Some(session("primary")),
            detached: true,
            name: Some("w1".into()),
            ..Default::default()
        })
        .expect("a window");
    let w = made.tab.expect("its tab").id;
    let added = next(&all, "window_added", |e| match e {
        event::Event::TabAdded(a) => Some((a.tab?.id, a.session?.id)),
        _ => None,
    });
    assert_eq!(added, (w, primary));

    tool.tab_rename(TabRename {
        target: Some(window(w)),
        name: "renamed".into(),
    })
    .expect("rename");
    // (Another window's automatic name may change meanwhile.)
    let renamed = next(&all, "window_renamed", |e| match e {
        event::Event::TabRenamed(r) if r.tab.as_ref().map(|x| x.id) == Some(w) => Some(r.name),
        _ => None,
    });
    assert_eq!(renamed, "renamed");

    // An option a command sets itself (rename-window turns the window's
    // automatic-rename off) is reported as a set-option's is, typed.
    let automatic = next(&all, "automatic-rename changed", |e| match e {
        event::Event::OptionChanged(o)
            if o.name == "automatic-rename"
                && o.target.as_ref().and_then(|t| t.target.clone())
                    == Some(target::Target::Tab(TabId { id: w })) =>
        {
            Some((o.scope, o.value))
        }
        _ => None,
    });
    assert_eq!(
        automatic,
        (
            OptionScope::Tab as i32,
            Some(Value {
                value: Some(value::Value::Flag(false))
            })
        )
    );

    // An option set on a session, and one set globally.
    tool.option_set(OptionSet {
        target: Some(session("primary")),
        name: "@att55".into(),
        value: Some(text("seen")),
        ..Default::default()
    })
    .expect("set a session's option");
    let OptionChanged {
        scope,
        target,
        name,
        value,
    } = next(&all, "option_changed", |e| match e {
        event::Event::OptionChanged(o) if o.name == "@att55" => Some(o),
        _ => None,
    });
    assert_eq!(scope, OptionScope::Session as i32);
    assert_eq!(
        target.and_then(|t| t.target),
        Some(target::Target::Session(SessionId { id: primary }))
    );
    assert_eq!((name.as_str(), value), ("@att55", Some(text("seen"))));

    remain_on_exit(&tool);
    let changed = next(&all, "option_changed", |e| match e {
        event::Event::OptionChanged(o) if o.name == "remain-on-exit" => Some(o),
        _ => None,
    });
    assert_eq!(changed.scope, OptionScope::Tab as i32);
    assert_eq!(changed.target, None, "a global option has no target");
    assert_eq!(
        (changed.name.as_str(), changed.value),
        ("remain-on-exit", Some(text("on")))
    );

    // A pane's program exits with 3; then the pane is killed.
    let dying = tool
        .pane_split(PaneSplit {
            target: Some(session("primary")),
            direction: SplitDirection::SplitRight as i32,
            detached: true,
            program: Some(exits_with(3)),
            ..Default::default()
        })
        .expect("split")
        .pane
        .expect("a pane")
        .id;
    let PaneExited {
        pane: exited,
        status,
        signal: by,
    } = next(&all, "pane_exited", |e| match e {
        event::Event::PaneExited(p) => Some(p),
        _ => None,
    });
    assert_eq!(exited.map(|p| p.id), Some(dying));
    assert_eq!((status, by.as_str()), (3, ""));

    tool.kill(Kill {
        kind: KillKind::KillPane as i32,
        target: Some(pane(dying)),
        ..Default::default()
    })
    .expect("kill the pane");
    let closed = next(&all, "pane_closed", |e| match e {
        event::Event::PaneClosed(p) => p.pane.map(|p| p.id),
        _ => None,
    });
    assert_eq!(closed, dying);

    tool.kill(Kill {
        kind: KillKind::KillTab as i32,
        target: Some(window(w)),
        ..Default::default()
    })
    .expect("kill the window");
    let closed = next(&all, "window_closed", |e| match e {
        event::Event::TabClosed(c) => c.tab.map(|c| c.id),
        _ => None,
    });
    assert_eq!(closed, w);

    // A session added and closed.
    let second = tool
        .session_new(SessionNew {
            name: Some("second".into()),
            detached: true,
            ..Default::default()
        })
        .expect("a session")
        .session
        .expect("its id")
        .id;
    let added = next(&all, "session_added", |e| match e {
        event::Event::SessionAdded(s) => s.session.map(|s| s.id),
        _ => None,
    });
    assert_eq!(added, second);
    tool.kill(Kill {
        kind: KillKind::KillSession as i32,
        target: Some(session("second")),
        ..Default::default()
    })
    .expect("kill the session");
    let gone = next(&all, "session_closed", |e| match e {
        event::Event::SessionClosed(s) => s.session.map(|s| s.id),
        _ => None,
    });
    assert_eq!(gone, second);

    // A channel signalled reaches the subscription that asked for it.
    signal(&tool, "tick");
    let ChannelSignalled { channel } = next(&channels, "channel_signalled", |e| match e {
        event::Event::ChannelSignalled(c) => Some(c),
        _ => None,
    });
    assert_eq!(channel, "tick");

    // After Unsubscribe, a rename reaches only a newer subscription.
    tool.unsubscribe(Unsubscribe { id: all_id })
        .expect("unsubscribe");
    let e = tool
        .unsubscribe(Unsubscribe { id: all_id })
        .expect_err("it is gone");
    assert_eq!(kind(e), ErrorKind::ErrorNotFound);
    let renames = events(
        tool.subscribe(Subscribe {
            events: vec![EventKind::EventTabRenamed as i32],
            ..Default::default()
        })
        .expect("subscribe again"),
    );
    tool.tab_rename(TabRename {
        target: Some(session("primary")),
        name: "again".into(),
    })
    .expect("rename");
    next(&renames, "window_renamed", |e| match e {
        event::Event::TabRenamed(r) if r.name == "again" => Some(()),
        _ => None,
    });
    // Events come before the answer of the request that made them, so one
    // for the old subscription would be here by now, behind what it had (the
    // second session's window and pane, closed with it).
    while let Ok(e) = all.recv_timeout(Duration::from_millis(500)) {
        assert!(
            !matches!(&e.event, Some(event::Event::TabRenamed(r)) if r.name == "again"),
            "an event after Unsubscribe: {e:?}"
        );
    }
}

#[test]
fn a_window_attaching_and_going_is_reported() {
    let world = World::start("clients");
    let tool = connect(&world);
    let clients = events(
        tool.subscribe(Subscribe {
            events: vec![
                EventKind::EventClientAttached as i32,
                EventKind::EventClientDetached as i32,
            ],
            ..Default::default()
        })
        .expect("subscribe"),
    );

    // A window attaches to the session (the window's own connection).
    let (reader, mut writer) = transport::dial(&world.name).expect("dial the world");
    let attach = ToSessions {
        id: 0,
        caller: None,
        message: Some(to_sessions::Message::Window(FromWindow {
            message: Some(from_window::Message::Attach(Attach {
                session: "primary".into(),
                create: true,
                working_directory: std::env::temp_dir().display().to_string(),
                pid: std::process::id(),
                size: Some(Resize {
                    cols: 80,
                    rows: 24,
                    cell_width: 9,
                    cell_height: 18,
                }),
                colours: Some(Colours {
                    fg: Some(Colour { kind: 0, value: 0 }),
                    bg: Some(Colour { kind: 0, value: 0 }),
                    cursor: Some(Colour { kind: 0, value: 0 }),
                    palette: (0..256u32).map(|i| (i * 0x010101) & 0xffffff).collect(),
                    theme: 1,
                }),
                ..Default::default()
            })),
        })),
    };
    let mut frame = Vec::new();
    append_frame(
        &mut frame,
        MSG_WINDOW,
        std::process::id(),
        &attach.encode_to_vec(),
    );
    writer.write_all(&frame).expect("attach");
    writer.flush().expect("attach");
    let (client, attached_to) = next(&clients, "client_attached", |e| match e {
        event::Event::ClientAttached(a) => Some((a.client?.name, a.session)),
        _ => None,
    });
    assert!(!client.is_empty(), "the client is named");
    assert!(attached_to.is_some(), "the session it attached to");

    // The window goes: its client detaches.
    drop(writer);
    drop(reader);
    let gone = next(&clients, "client_detached", |e| match e {
        event::Event::ClientDetached(d) => Some(d.client?.name),
        _ => None,
    });
    assert_eq!(gone, client);
}

#[test]
fn a_hook_starts_a_program_with_the_dead_pane() {
    let world = World::start("hook");

    // The arming tool sets the hook and goes before anything dies: the
    // program it names gets the dead pane's id from the event.
    {
        let arming = connect(&world);
        remain_on_exit(&arming);
        let argv: Vec<String> = [
            env!("CARGO_BIN_EXE_ordos-dev"),
            "-L",
            world.name.as_str(),
            "option",
            "set",
            "-g",
            "@died",
            "(the dead pane)",
        ]
        .iter()
        .map(|s| s.to_string())
        .collect();
        arming
            .hook_set(HookSet {
                scope: HookScope::Session as i32,
                global: true,
                hook: "pane-died".into(),
                action: Some(Box::new(Action {
                    action: Some(action::Action::Request(Box::new(Request {
                        request: Some(request::Request::RoleStart(RoleStart {
                            program: Some(Program {
                                argv,
                                from_event: vec![ArgFromEvent {
                                    index: 7,
                                    field: Field::PaneId as i32,
                                }],
                                ..Default::default()
                            }),
                            ..Default::default()
                        })),
                    }))),
                })),
                ..Default::default()
            })
            .expect("arm the hook");

        // Outside a hook there is no event to name.
        let e = arming
            .role_start(RoleStart {
                program: Some(Program {
                    argv: vec!["x".into()],
                    from_event: vec![ArgFromEvent {
                        index: 0,
                        field: Field::PaneId as i32,
                    }],
                    ..Default::default()
                }),
                ..Default::default()
            })
            .expect_err("from_event outside a hook");
        assert_eq!(kind(e), ErrorKind::ErrorInvalid);
    }

    let tool = connect(&world);
    let dying = tool
        .pane_split(PaneSplit {
            target: Some(session("primary")),
            direction: SplitDirection::SplitBelow as i32,
            detached: true,
            program: Some(exits_with(0)),
            ..Default::default()
        })
        .expect("split")
        .pane
        .expect("a pane")
        .id;
    assert_eq!(until_set(&tool, "@died"), text(&format!("%{dying}")));
}

#[test]
fn a_tool_that_goes_is_cleaned_up() {
    let world = World::start("gone");
    let other = connect(&world);

    // A tool goes with a Wait waiting: the signal finds nobody to answer.
    let mut waiting = Raw::connect(&world);
    waiting.send(1, wait("never"));
    waiting.send(2, list_panes());
    assert_eq!(waiting.answer().0, 2, "the Wait is waiting");
    drop(waiting);
    signal(&other, "never");

    // A tool goes mid-Batch: what runs finishes and the world keeps
    // answering. (Whether the signal or the going reaches the world first is
    // not the test's to know here; an_idle_tool_is_carried_by_a_move sees the
    // world hold the gone tool's request and proves the rest is dropped.)
    let mut holding = Raw::connect(&world);
    holding.send(1, held_batch("held"));
    until_set(&other, "@started");
    drop(holding);
    signal(&other, "held");
    first_pane(&other);
}

#[test]
fn an_idle_tool_is_carried_by_a_move() {
    let exe = env!("CARGO_BIN_EXE_ordos-dev");
    if cfg!(windows) {
        // Panes move only on conpty.dll's consoles (TESTING.md).
        assert!(
            common::conpty_beside_build(),
            "upgrade-server needs conpty.dll and OpenConsole.exe beside {exe}"
        );
    }
    let world = World::start("move");
    let tool = connect(&world);
    let moved = events(
        tool.subscribe(Subscribe {
            events: vec![EventKind::EventMoved as i32],
            ..Default::default()
        })
        .expect("subscribe"),
    );
    // A Wait is carried with its tool.
    let mut waiting = Raw::connect(&world);
    waiting.send(1, wait("after-move"));
    waiting.send(2, list_panes());
    assert_eq!(waiting.answer().0, 2);
    let before = server_text(&tool, Field::Pid);

    // A tool that has gone mid-Batch holds the move until what runs ends.
    let mut holding = Raw::connect(&world);
    holding.send(1, held_batch("held"));
    until_set(&tool, "@started");
    drop(holding);

    let out = world.tmux(
        &move_words(&new_build(&world))
            .each_ref()
            .map(|w| w.as_str()),
    );
    assert!(
        out.status.success(),
        "upgrade-server: {}",
        String::from_utf8_lossy(&out.stderr)
    );
    let deadline = Instant::now() + WAIT;
    loop {
        let status = server_text(&tool, Field::ServerUpgrade);
        if status.contains("a tool that has gone") {
            break;
        }
        assert!(
            Instant::now() < deadline,
            "the move isn't waiting for the gone tool: {status:?}"
        );
        std::thread::sleep(Duration::from_millis(50));
    }
    assert_eq!(server_text(&tool, Field::Pid), before, "it waited");
    // The world has seen the tool go, so the Batch's request behind its
    // wait-for is dropped: it never runs, here or after the move.
    signal(&tool, "held");

    let (role, version) = next(&moved, "moved", |e| match e {
        event::Event::Moved(m) => Some((m.role, m.version)),
        _ => None,
    });
    assert_eq!(role, Role::Sessions as i32);
    assert!(!version.is_empty());
    // The same connection, carried, talks to the new server.
    assert_ne!(server_text(&tool, Field::Pid), before, "the server moved");
    assert_eq!(user_option(&tool, "@after"), None, "a dropped request ran");

    signal(&tool, "after-move");
    let (id, a) = waiting.answer();
    assert_eq!(id, 1, "the carried Wait is answered by the new server");
    assert!(matches!(a, answer::Answer::Done(_)), "{a:?}");
}

/// A command client waiting on a channel (`channel wait`, typed in a pane or run by a script) only
/// waits for an event, so a move carries it as it carries a tool's Wait (the hub's ruling,
/// TMUX-301): before, it held the hand-over ("a tmux command is running") for as long as it
/// waited. The new build waits on the channel again, and the client exits 0 on its signal.
#[test]
fn a_command_waiting_on_a_channel_is_carried_by_a_move() {
    let world = World::start("cmdwait");
    let tool = connect(&world);
    let before = server_text(&tool, Field::Pid);
    // It signals `waiting` first, so the old build holds its wait before the move starts.
    let waiter = world
        .command(&["channel", "signal", "waiting", ";", "channel", "wait", "go"])
        .spawn()
        .expect("the waiting command");
    signal_wait(&tool, "waiting");

    upgrade_to_new_build(&world);
    assert_ne!(
        server_text(&tool, Field::Pid),
        before,
        "the new build serves"
    );
    let out = world.tmux(&["channel", "signal", "go"]);
    assert!(out.status.success(), "signal go");
    let status = exits_within(waiter, WAIT).expect("the carried channel wait never returned");
    assert!(
        status.success(),
        "the carried channel wait exits 0: {status:?}"
    );
}

/// A channel signalled with nobody waiting keeps its signal for the next wait, and a move
/// carries it (TMUX-301): a wait-for arriving after the hand-over returns at once.
#[test]
fn a_signal_before_a_move_wakes_a_wait_after_it() {
    let world = World::start("sigmove");
    let tool = connect(&world);
    let before = server_text(&tool, Field::Pid);
    let out = world.tmux(&["channel", "signal", "early"]);
    assert!(out.status.success(), "signal early");

    upgrade_to_new_build(&world);
    assert_ne!(
        server_text(&tool, Field::Pid),
        before,
        "the new build serves"
    );
    let waiter = world
        .command(&["channel", "wait", "early"])
        .spawn()
        .expect("the wait after the move");
    let status = exits_within(waiter, WAIT).expect("the signal sent before the move was lost");
    assert!(status.success(), "{status:?}");
}

/// A tool's ChannelWait on channel, answered once it is signalled (or at once if it was).
fn signal_wait(tool: &Tool, channel: &str) {
    tool.channel_wait(ChannelWait {
        channel: channel.into(),
    })
    .expect("wait");
}

/// upgrade-server onto a new build of this file, which must finish.
fn upgrade_to_new_build(world: &World) {
    let server = |w: &World| {
        String::from_utf8_lossy(&w.tmux(&["message", "show", "-p", "#{pid}"]).stdout)
            .trim()
            .to_string()
    };
    let old = server(world);
    let build = new_build(world);
    let up = world
        .command(&move_words(&build).each_ref().map(|w| w.as_str()))
        .spawn()
        .expect("ordos move");
    let status = exits_within(up, WAIT).expect("ordos move never finished");
    assert!(status.success(), "upgrade-server: {status:?}");
    // `ordos move` answers the sessions role pending and the hand-over follows: it has
    // finished once another process serves.
    let deadline = Instant::now() + WAIT;
    while server(world) == old {
        assert!(
            Instant::now() < deadline,
            "the server did not move: {}",
            String::from_utf8_lossy(&world.tmux(&["message", "show", "-p", "#{server_upgrade}"]).stdout).trim()
        );
        std::thread::sleep(Duration::from_millis(100));
    }
}

/// child's exit status if it exits within limit (a thread waits on it).
fn exits_within(
    mut child: std::process::Child,
    limit: Duration,
) -> Option<std::process::ExitStatus> {
    let (tx, rx) = mpsc::channel();
    std::thread::spawn(move || {
        let _ = tx.send(child.wait());
    });
    rx.recv_timeout(limit)
        .ok()
        .map(|r| r.expect("wait on the child"))
}

/// A tool subscribed before the sessions role hands over to its successor in a move goes on
/// hearing on the same subscription of the same client: the new build's Moved, and an error
/// logged after the hand-over, reach it with nothing asked again by the tool. upgrade-server
/// carries the connection with its subscriptions (server_tool_upgrade_save), so no client
/// connects again (join-sessions-6 item 2).
#[test]
fn a_subscription_outlives_the_sessions_roles_move() {
    let world = World::start("hears");
    let build = new_build(&world);
    let hearer = connect(&world);
    let heard = events(
        hearer
            .subscribe(Subscribe {
                events: vec![
                    EventKind::EventMoved as i32,
                    EventKind::EventErrorLogged as i32,
                ],
                ..Default::default()
            })
            .expect("subscribe"),
    );
    // Everything else on a connection of its own: the hearer sends nothing more.
    let asker = connect(&world);
    let before = server_text(&asker, Field::Pid);
    let first = asker
        .ordos_move(OrdosMove {
            folder: build.display().to_string(),
            changed: vec!["sessions".into()],
            ..Default::default()
        })
        .expect("the move's first answer");
    let role = next(&heard, "moved", |e| match e {
        event::Event::Moved(m) => Some(m.role),
        _ => None,
    });
    assert_eq!(role, Role::Sessions as i32, "the sessions role moved");
    let whole = asker
        .ordos_wait_move(OrdosWaitMove {
            r#move: first.r#move,
        })
        .expect("the move's whole answer");
    assert!(
        whole
            .roles
            .iter()
            .any(|r| r.role == "sessions" && r.outcome() == MoveOutcome::MoveMoved),
        "{whole:?}"
    );
    assert_ne!(
        server_text(&asker, Field::Pid),
        before,
        "the new build serves"
    );
    log_errors(&world, 1, 1);
    assert_eq!(
        next_error(&heard).0,
        "gone1",
        "an error logged after the hand-over"
    );
}

/// A move in which the sessions role moves: the old build answers it pending and hands over
/// with upgrade-server once it is quiet. A OrdosWaitMove reaching the old build before then is held
/// there off its tool's queue (the request behind it runs), carried with its connection, and
/// answered by the new build with the whole answer (ORD-19: the old build refused it, "no
/// move N is known to this sessions role").
#[test]
fn a_wait_move_reaching_the_old_build_is_carried() {
    let world = World::start("waitmove");
    let build = new_build(&world);
    let tool = connect(&world);
    let before = server_text(&tool, Field::Pid);
    let lock = |channel: &str| {
        request::Request::ChannelLock(ChannelLock {
            channel: channel.into(),
        })
    };

    // The old build stays busy, so its move waits: a tool waits for a lock another holds.
    let mut holder = Raw::connect(&world);
    holder.send(1, lock("hold"));
    assert_eq!(holder.answer().0, 1, "a free lock is taken at once");
    let mut locker = Raw::connect(&world);
    locker.send(1, lock("hold"));
    locker.send(2, list_panes());
    assert_eq!(locker.answer().0, 2, "the second ChannelLock waits");

    let first = tool
        .ordos_move(OrdosMove {
            folder: build.display().to_string(),
            changed: vec!["sessions".into()],
            ..Default::default()
        })
        .expect("the move's first answer");
    let sessions = |a: &at_language::MoveAnswer| {
        a.roles
            .iter()
            .find(|r| r.role == "sessions")
            .unwrap_or_else(|| panic!("sessions in {a:?}"))
            .outcome()
    };
    assert_eq!(sessions(&first), MoveOutcome::MovePending, "{first:?}");
    assert_ne!(first.r#move, 0, "the move's number: {first:?}");

    // On a connection of its own, as `ordos move` sends it: held by the old build.
    let mut waiter = Raw::connect(&world);
    waiter.send(
        1,
        request::Request::OrdosWaitMove(OrdosWaitMove {
            r#move: first.r#move,
        }),
    );
    waiter.send(2, list_panes());
    let (id, a) = waiter.answer();
    assert_eq!(
        id, 2,
        "the old build answered the OrdosWaitMove at once: {a:?}"
    );
    assert_eq!(
        server_text(&tool, Field::Pid),
        before,
        "still the old build"
    );

    // Quiet again, the old build hands over; the new build answers the carried OrdosWaitMove.
    holder.send(
        2,
        request::Request::ChannelUnlock(ChannelUnlock {
            channel: "hold".into(),
        }),
    );
    assert_eq!(holder.answer().0, 2);
    assert_eq!(locker.answer().0, 1, "the lock passes to the waiter");
    let (id, a) = waiter.answer();
    assert_eq!(id, 1, "the OrdosWaitMove's answer");
    let answer::Answer::Move(whole) = a else {
        panic!("not a move's answer: {a:?}");
    };
    assert_eq!(whole.r#move, first.r#move);
    assert_eq!(sessions(&whole), MoveOutcome::MoveMoved, "{whole:?}");
    assert_ne!(
        server_text(&tool, Field::Pid),
        before,
        "the new build answered"
    );
}

/// Run by `a_role_inside_a_world_moving_it_is_answered_moved` as `ordos -L <world> move`'s
/// move role: once the test signals mover-go it asks its world to move the sessions role onto
/// the build in ATT55_MOVER_BUILD, waits for the move's whole answer and prints each role's
/// outcome.
#[test]
#[ignore]
fn mover_helper() {
    let (Ok(world), Ok(build)) = (
        std::env::var("ATT55_MOVER_WORLD"),
        std::env::var("ATT55_MOVER_BUILD"),
    ) else {
        return;
    };
    let tool = Tool::connect(&world).expect("connect to the world");
    tool.channel_wait(ChannelWait {
        channel: "mover-go".into(),
    })
    .expect("wait for mover-go");
    let first = tool
        .ordos_move(OrdosMove {
            folder: build,
            changed: vec!["sessions".into()],
            ..Default::default()
        })
        .expect("the move's first answer");
    let whole = tool
        .ordos_wait_move(OrdosWaitMove {
            r#move: first.r#move,
        })
        .expect("the move's whole answer");
    for r in &whole.roles {
        println!("mover {} {:?}", r.role, r.outcome());
    }
}

/// A role inside a world that asks the world to move is answered moved, and so is what waits
/// on its end, as `ordos -L <world> move` runs the move role and asks RoleWaitEnded until it
/// ends (kb ordos-replicant). A RoleWaitEnded only waits for an event, so the old build holds
/// it off its tool's queue (the request behind it runs) and the move carries it with its
/// connection: the new build answers it once the role has ended, with what it printed. Before,
/// it was a request running, which the hand-over waited for while the move role waited for the
/// hand-over (proofs-5's p11 on r2: "upgrade-server waits for=tool ... has a request running").
#[test]
fn a_role_inside_a_world_moving_it_is_answered_moved() {
    let world = World::start("selfmove");
    let build = new_build(&world);
    let tool = connect(&world);
    let before = server_text(&tool, Field::Pid);
    let exe = std::env::current_exe().unwrap().display().to_string();
    let mover = tool
        .role_start(RoleStart {
            program: Some(Program {
                argv: vec![
                    exe,
                    "--exact".into(),
                    "mover_helper".into(),
                    "--ignored".into(),
                    "--nocapture".into(),
                ],
                environment: HashMap::from([
                    ("ATT55_MOVER_WORLD".to_string(), world.name.clone()),
                    ("ATT55_MOVER_BUILD".to_string(), build.display().to_string()),
                ]),
                ..Default::default()
            }),
            ..Default::default()
        })
        .expect("start the mover as a role");

    // On a connection of its own, as `ordos -L` asks: held by the old build, which answers
    // the request behind it. The mover waits for mover-go, so it has not moved yet.
    let mut asker = Raw::connect(&world);
    asker.send(
        1,
        request::Request::RoleWaitEnded(RoleWaitEnded { instance: mover.id }),
    );
    asker.send(2, list_panes());
    let (id, a) = asker.answer();
    assert_eq!(
        id, 2,
        "the old build answered the RoleWaitEnded at once: {a:?}"
    );

    signal(&tool, "mover-go");
    let (id, a) = asker.answer();
    assert_eq!(id, 1, "the RoleWaitEnded's answer");
    let answer::Answer::RoleState(state) = a else {
        panic!("not a role's state: {a:?}");
    };
    assert!(state.ended, "answered before the mover ended: {state:?}");
    if cfg!(target_os = "linux") {
        // Still the old build's child, which has exited: the new build sees its end by its
        // pidfd, and only a parent can read an exit status.
        assert!(
            state.exit == -1 && state.how.contains("exit status went with the build"),
            "ended, its status unknown: {state:?}"
        );
    } else {
        assert_eq!(state.exit, 0, "the mover passed: {state:?}");
    }
    assert!(
        state.output.contains("mover sessions MoveMoved"),
        "the mover was answered moved, and its asker got all it printed: {state:?}"
    );
    assert_ne!(
        server_text(&tool, Field::Pid),
        before,
        "the new build answered"
    );
}

/// An error the sessions role logs is told to whoever subscribed to it (ErrorLogged), as
/// the log line has it: the message, its fields in order with the world's socket last, and
/// the time; a reader no longer re-reads sessions.log (kb ordos-no-polling-between-our-pieces).
#[test]
fn an_error_logged_is_an_event() {
    let world = World::start("errlog");
    let tool = connect(&world);
    let errors = events(
        tool.subscribe(Subscribe {
            events: vec![EventKind::EventErrorLogged as i32],
            ..Default::default()
        })
        .expect("subscribe to errors"),
    );
    let out = world.tmux(&["session", "kill", "-t", "=nosuch"]);
    assert!(!out.status.success(), "the command fails");
    let logged = next(&errors, "error_logged", |e| match e {
        event::Event::ErrorLogged(l) => Some(l),
        _ => None,
    });
    assert_eq!(logged.message, "command failed", "{logged:?}");
    let keys: Vec<&str> = logged.fields.iter().map(|f| f.key.as_str()).collect();
    assert_eq!(keys, ["command", "error", "socket"], "{logged:?}");
    assert_eq!(logged.fields[0].value, "session kill", "{logged:?}");
    assert!(logged.fields[1].value.contains("nosuch"), "{logged:?}");
    assert!(logged.time > 0, "{logged:?}");
}

/// The errors `n` failing commands log, each naming its own session (`=gone<i>`).
fn log_errors(world: &World, from: u32, n: u32) {
    for i in from..from + n {
        let out = world.tmux(&["session", "kill", "-t", &format!("=gone{i}")]);
        assert!(!out.status.success(), "kill-session =gone{i} fails");
    }
}

/// The session a `log_errors` error names (`gone<i>`), if it is one.
fn gone_of(logged: &at_language::ErrorLogged) -> Option<String> {
    let error = logged.fields.iter().find(|f| f.key == "error")?;
    error
        .value
        .split(|c: char| !c.is_ascii_alphanumeric())
        .find(|w| w.starts_with("gone"))
        .map(str::to_string)
}

/// The next ErrorLogged from `log_errors`, as the session it names and its number; any other
/// error the world logs meanwhile is passed over.
fn next_error(rx: &Receiver<Event>) -> (String, u64) {
    next(rx, "error_logged", |e| match e {
        event::Event::ErrorLogged(l) => gone_of(&l).map(|g| (g, l.number)),
        _ => None,
    })
}

/// No `log_errors` error comes within a short while.
fn no_error(rx: &Receiver<Event>) {
    let deadline = Instant::now() + Duration::from_millis(1500);
    while let Some(left) = deadline.checked_duration_since(Instant::now()) {
        match rx.recv_timeout(left) {
            Ok(Event {
                event: Some(event::Event::ErrorLogged(l)),
            }) if gone_of(&l).is_some() => panic!("an error sent again or out of turn: {l:?}"),
            Ok(_) => {}
            Err(_) => return,
        }
    }
}

/// The sessions role keeps the errors it logs, numbered, so a subscriber that comes later is
/// first sent what it missed (every one kept, or those after the number it gives) and then
/// the live ones, none missed and none twice; upgrade-server carries them and their numbering
/// to the new build (the house's rule: a reconnect replays from its cursor).
#[test]
fn errors_logged_before_a_subscribe_reach_it() {
    let world = World::start("errkept");
    log_errors(&world, 1, 3);
    let tool = connect(&world);
    let subscribe = |tool: &Tool, after: Option<u64>| {
        events(
            tool.subscribe(Subscribe {
                events: vec![EventKind::EventErrorLogged as i32],
                errors_after: after,
                ..Default::default()
            })
            .expect("subscribe to errors"),
        )
    };

    // Everything kept, in order, then a live one.
    let all = subscribe(&tool, None);
    let mut seen = Vec::new();
    for _ in 0..3 {
        seen.push(next_error(&all));
    }
    let names: Vec<&str> = seen.iter().map(|(n, _)| n.as_str()).collect();
    assert_eq!(names, ["gone1", "gone2", "gone3"], "{seen:?}");
    assert!(
        seen.windows(2).all(|w| w[1].1 > w[0].1) && seen[0].1 >= 1,
        "numbered in order: {seen:?}"
    );
    log_errors(&world, 4, 1);
    let live = next_error(&all);
    assert_eq!(live.0, "gone4", "the live one next");
    assert!(live.1 > seen[2].1, "numbered after the kept ones: {live:?}");
    no_error(&all);

    // A resubscribe from the number of gone2 gets gone3 and gone4 only, then live ones.
    let tool2 = connect(&world);
    let from = subscribe(&tool2, Some(seen[1].1));
    assert_eq!(next_error(&from).0, "gone3");
    assert_eq!(next_error(&from).0, "gone4");
    log_errors(&world, 5, 1);
    let (named, last) = next_error(&from);
    assert_eq!(named, "gone5");
    no_error(&from);

    // Up to date: nothing replayed.
    let tool3 = connect(&world);
    let none = subscribe(&tool3, Some(last));
    no_error(&none);

    // Across upgrade-server (Windows needs the ConPTY files beside the build).
    let exe = env!("CARGO_BIN_EXE_ordos-dev");
    if cfg!(windows) && !(common::conpty_beside_build()) {
        panic!("upgrade-server needs conpty.dll and OpenConsole.exe beside {exe}");
    }
    let server = |w: &World| {
        String::from_utf8_lossy(&w.tmux(&["message", "show", "-p", "#{pid}"]).stdout)
            .trim()
            .to_string()
    };
    let old = server(&world);
    let out = world.tmux(
        &move_words(&new_build(&world))
            .each_ref()
            .map(|w| w.as_str()),
    );
    assert!(
        out.status.success(),
        "upgrade-server: {}",
        String::from_utf8_lossy(&out.stderr)
    );
    let deadline = Instant::now() + WAIT;
    while server(&world) == old {
        assert!(Instant::now() < deadline, "the server did not move");
        std::thread::sleep(Duration::from_millis(100));
    }
    let tool4 = connect(&world);
    let moved = subscribe(&tool4, Some(seen[2].1));
    assert_eq!(
        next_error(&moved),
        live,
        "kept across the upgrade, its number too"
    );
    assert_eq!(next_error(&moved), ("gone5".to_string(), last));
    log_errors(&world, 6, 1);
    let after = next_error(&moved);
    assert_eq!(after.0, "gone6");
    assert!(
        after.1 > last,
        "the new build numbers on from the old: {after:?}"
    );
    no_error(&moved);
}

/// The at server's background roles, started once by its program table, are the world's
/// across upgrade-server: the new build takes the running copies over and starts nothing the
/// table already started (ORD-21's D: right after the hand-over the new build ran every
/// background start again, twice, and an unchanged feed listener was replaced from the new
/// build outside the move).
#[test]
fn a_moved_sessions_role_starts_no_background_role_again() {
    let exe = env!("CARGO_BIN_EXE_ordos-dev");
    if cfg!(windows) {
        assert!(
            common::conpty_beside_build(),
            "upgrade-server needs conpty.dll and OpenConsole.exe beside {exe}"
        );
    }
    // An at server (its name ends in -at), its desktop keys unbound.
    let name = format!("att55-bg-{}-at", std::process::id());
    let dir = std::env::temp_dir().join(&name);
    std::fs::create_dir_all(&dir).unwrap();
    let world = World { name, dir };
    std::fs::write(
        world.dir.join("tmux.conf"),
        "unbind -T global Win\nunbind -T global M-Tab\nunbind -T global M-BTab\n\
         unbind -a -T global-no-client\n",
    )
    .unwrap();
    // A start runs the world's own file with the program's words (the entry names which app
    // declared it): here this build's tmux, printing its version and ending. Neither is keep,
    // so nothing the table declares is ever to be started again: any start after the
    // hand-over is the fault.
    let program = |name: &str| {
        format!(
            "{{\"name\":\"{name}\",\"entry\":\"ordos.exe\",\"args\":[\"-V\",\"{name}\"],\
             \"place\":\"at-background\",\"whole\":false,\"keep\":false,\"order\":0,\
             \"serves\":[],\"restart\":[],\"readiness\":\"started\"}}\n"
        )
    };
    std::fs::write(world.dir.join("table"), program("one") + &program("two")).unwrap();
    let conf = world.dir.join("tmux.conf");
    // The world's commands with its table, as a world's file has it compiled in: the build
    // upgrade-server starts takes its environment from the command that asks.
    let at = |args: &[&str]| {
        std::process::Command::new(exe)
            .current_dir(&world.dir)
            .args(["-L", &world.name])
            .args(args)
            .env_remove("ORDOS")
            .env("ORDOS_FLIGHT_DIR", world.path("flight"))
            .env("ORDOS_LOG", world.path("tmux.log"))
            .env("ORDOS_PROGRAMS_CONF", world.path("programs.conf"))
            .env("ORDOS_PROGRAMS_TABLE", world.dir.join("table"))
            .output()
            .expect("the tmux binary")
    };
    let out = at(&[
        "-f",
        conf.to_str().unwrap(),
        "session",
        "new",
        "-d",
        "-s",
        "primary",
        "-x",
        "80",
        "-y",
        "24",
    ]);
    assert!(
        out.status.success(),
        "start the at server: {}",
        String::from_utf8_lossy(&out.stderr)
    );
    // The world's log says each start, with the pid it started (started.c).
    let starts = || -> Vec<String> {
        std::fs::read_to_string(world.dir.join("tmux.log"))
            .unwrap_or_default()
            .lines()
            .filter(|l| l.contains(" started role="))
            .filter_map(|l| l.split(" pid=").nth(2))
            .filter_map(|rest| rest.split(' ').next())
            .map(str::to_string)
            .collect()
    };
    let deadline = Instant::now() + WAIT;
    while starts().len() < 2 {
        assert!(
            Instant::now() < deadline,
            "the table's background roles never started: {:?}",
            starts()
        );
        std::thread::sleep(Duration::from_millis(50));
    }
    let before_starts = starts();
    assert_eq!(before_starts.len(), 2, "each background role started once");

    let tool = connect(&world);
    let before = server_text(&tool, Field::Pid);
    let out = at(&move_words(&new_build(&world))
        .each_ref()
        .map(|w| w.as_str()));
    assert!(
        out.status.success(),
        "upgrade-server: {}",
        String::from_utf8_lossy(&out.stderr)
    );
    let deadline = Instant::now() + WAIT;
    while server_text(&tool, Field::Pid) == before {
        assert!(Instant::now() < deadline, "the server never moved: {}",
            server_text(&tool, Field::ServerUpgrade)
        );
        std::thread::sleep(Duration::from_millis(50));
    }
    // The new build's own start-up commands run before any client's.
    world.tmux(&["message", "show", "-p", "x"]);
    let after_starts = starts();
    assert_eq!(
        after_starts, before_starts,
        "the new build started a background role again"
    );
}

/// Sets a variable in the world's global environment.
fn set_global(tool: &Tool, name: &str, value: &str) {
    tool.environment_set(EnvironmentSet {
        global: true,
        name: name.into(),
        value: Some(value.into()),
        ..Default::default()
    })
    .expect("set-environment -g");
}

/// A subscription to the world's environment changes, from the number given (none: every
/// change the world keeps).
fn changes(tool: &Tool, after: Option<u64>) -> Receiver<Event> {
    events(
        tool.subscribe(Subscribe {
            events: vec![EventKind::EventEnvironmentChanged as i32],
            environment_after: after,
            ..Default::default()
        })
        .expect("subscribe to environment changes"),
    )
}

/// The next EnvironmentChanged.
fn next_change(rx: &Receiver<Event>) -> EnvironmentChanged {
    next(rx, "environment_changed", |e| match e {
        event::Event::EnvironmentChanged(c) => Some(c),
        _ => None,
    })
}

/// A change's variable and number.
fn named(c: EnvironmentChanged) -> (String, u64) {
    (c.name, c.number)
}

/// A change to what a program starts with in one of the world's environments is told to
/// whoever subscribed (EnvironmentChanged), numbered: a global set, a session's set with its
/// session, an unset with no value, and hiding a variable programs had. A set to the value a
/// variable has, a hidden variable's set and removing one that isn't there are no change,
/// which the next change shows by coming next with the next number (kb
/// ordos-environment-changed-event).
#[test]
fn environment_changes_reach_subscribers() {
    let world = World::start("envtold");
    let hearer = connect(&world);
    let told = changes(&hearer, None);
    let tool = connect(&world);

    set_global(&tool, "ATT55_ENV_A", "1");
    let a = next_change(&told);
    assert_eq!(
        (a.name.as_str(), a.value.as_deref(), a.session, a.number),
        ("ATT55_ENV_A", Some("1"), None, 1),
        "a global set, the world's first change: {a:?}"
    );
    assert!(a.time > 0, "{a:?}");

    // The same value again is no change: the session's set that follows is told next.
    set_global(&tool, "ATT55_ENV_A", "1");
    tool.environment_set(EnvironmentSet {
        session: Some(session("primary")),
        name: "ATT55_ENV_B".into(),
        value: Some("2".into()),
        ..Default::default()
    })
    .expect("set-environment -t primary");
    let b = next_change(&told);
    assert_eq!(
        (b.name.as_str(), b.number),
        ("ATT55_ENV_B", 2),
        "nothing told for the same value: {b:?}"
    );
    let primary = tool
        .query(Query {
            target: Some(session("primary")),
            fields: vec![known(Field::SessionId)],
        })
        .expect("primary's id");
    let id = match get(&primary, Field::SessionId) {
        Some(value::Value::Session(s)) => s.id,
        other => panic!("session_id is {other:?}"),
    };
    assert_eq!(b.session, Some(SessionId { id }), "{b:?}");

    tool.environment_set(EnvironmentSet {
        global: true,
        name: "ATT55_ENV_A".into(),
        unset: true,
        ..Default::default()
    })
    .expect("set-environment -gu");
    let gone = next_change(&told);
    assert_eq!(
        (gone.name.as_str(), gone.value.as_deref(), gone.number),
        ("ATT55_ENV_A", None, 3),
        "an unset has no value: {gone:?}"
    );

    // A hidden variable, and -r of one that isn't there: no change.
    tool.environment_set(EnvironmentSet {
        global: true,
        name: "ATT55_ENV_H".into(),
        value: Some("x".into()),
        hidden: true,
        ..Default::default()
    })
    .expect("set-environment -gh");
    tool.environment_set(EnvironmentSet {
        global: true,
        name: "ATT55_ENV_NONE".into(),
        remove: true,
        ..Default::default()
    })
    .expect("set-environment -gr");
    set_global(&tool, "ATT55_ENV_C", "3");
    let c = next_change(&told);
    assert_eq!(
        named(c.clone()),
        ("ATT55_ENV_C".to_string(), 4),
        "nothing told for the hidden set or the -r: {c:?}"
    );

    // Hiding a variable programs had takes it from what they start with.
    tool.environment_set(EnvironmentSet {
        global: true,
        name: "ATT55_ENV_C".into(),
        value: Some("3".into()),
        hidden: true,
        ..Default::default()
    })
    .expect("set-environment -gh of a visible variable");
    let hid = next_change(&told);
    assert_eq!(
        (hid.name.as_str(), hid.value.as_deref(), hid.number),
        ("ATT55_ENV_C", None, 5),
        "{hid:?}"
    );
}

/// A config file loaded after the start (source-file) that assigns a variable changes the
/// environment like any other writer, so its assignment is told; the world's own startup
/// config is its starting environment and tells nothing, so the sourced one is the world's
/// first change.
#[test]
fn a_sourced_files_assignment_reaches_a_subscriber() {
    let world = World::start("envsource");
    let hearer = connect(&world);
    let told = changes(&hearer, None);
    let conf = world.path("env.conf");
    std::fs::write(&conf, "ATT55_ENV_SOURCED=yes\n").unwrap();
    let out = world.tmux(&["config", "load", &conf]);
    assert!(
        out.status.success(),
        "source-file: {}",
        String::from_utf8_lossy(&out.stderr)
    );
    let c = next_change(&told);
    assert_eq!(
        (c.name.as_str(), c.value.as_deref(), c.session, c.number),
        ("ATT55_ENV_SOURCED", Some("yes"), None, 1),
        "{c:?}"
    );
}

/// The world keeps its environment changes, numbered, so a subscriber that comes later is
/// first sent what it missed (every one kept, or those after the number it gives, the
/// environment its program started with) and then the live ones, none missed and none twice.
#[test]
fn environment_changes_kept_for_a_later_subscriber() {
    let world = World::start("envkept");
    let tool = connect(&world);
    for (name, value) in [
        ("ATT55_ENV_1", "1"),
        ("ATT55_ENV_2", "2"),
        ("ATT55_ENV_3", "3"),
    ] {
        set_global(&tool, name, value);
    }

    let first = connect(&world);
    let all = changes(&first, None);
    let kept: Vec<(String, u64)> = (0..3).map(|_| named(next_change(&all))).collect();
    assert_eq!(
        kept,
        [
            ("ATT55_ENV_1".to_string(), 1),
            ("ATT55_ENV_2".to_string(), 2),
            ("ATT55_ENV_3".to_string(), 3)
        ],
        "every one kept, in order"
    );
    set_global(&tool, "ATT55_ENV_4", "4");
    assert_eq!(
        named(next_change(&all)),
        ("ATT55_ENV_4".to_string(), 4),
        "then the live one"
    );

    // From the environment numbered 2: the third and the fourth, then the live fifth.
    let second = connect(&world);
    let from2 = changes(&second, Some(2));
    assert_eq!(named(next_change(&from2)), ("ATT55_ENV_3".to_string(), 3));
    assert_eq!(named(next_change(&from2)), ("ATT55_ENV_4".to_string(), 4));
    set_global(&tool, "ATT55_ENV_5", "5");
    assert_eq!(
        named(next_change(&from2)),
        ("ATT55_ENV_5".to_string(), 5),
        "the live one next, none twice"
    );

    // Up to date: the first thing heard is the next live change.
    let third = connect(&world);
    let current = changes(&third, Some(5));
    set_global(&tool, "ATT55_ENV_6", "6");
    assert_eq!(
        named(next_change(&current)),
        ("ATT55_ENV_6".to_string(), 6),
        "nothing replayed"
    );
}

/// The sessions role's move (upgrade-server) carries the kept changes and their numbering to
/// the new build: a subscriber there from the first change's number gets the second, with its
/// number, and the new build numbers on from the old.
#[test]
fn environment_numbering_survives_upgrade_server() {
    let world = World::start("envmove");
    let build = new_build(&world);
    let tool = connect(&world);
    set_global(&tool, "ATT55_ENV_1", "1");
    set_global(&tool, "ATT55_ENV_2", "2");

    let asker = connect(&world);
    let first = asker
        .ordos_move(OrdosMove {
            folder: build.display().to_string(),
            changed: vec!["sessions".into()],
            ..Default::default()
        })
        .expect("the move's first answer");
    let whole = asker
        .ordos_wait_move(OrdosWaitMove {
            r#move: first.r#move,
        })
        .expect("the move's whole answer");
    assert!(
        whole
            .roles
            .iter()
            .any(|r| r.role == "sessions" && r.outcome() == MoveOutcome::MoveMoved),
        "{whole:?}"
    );

    let now = connect(&world);
    let from1 = changes(&now, Some(1));
    assert_eq!(
        named(next_change(&from1)),
        ("ATT55_ENV_2".to_string(), 2),
        "kept across the move, its number too"
    );
    set_global(&now, "ATT55_ENV_3", "3");
    assert_eq!(
        named(next_change(&from1)),
        ("ATT55_ENV_3".to_string(), 3),
        "the new build numbers on from the old"
    );
}

/// Run by `a_role_starts_with_its_environment_number`: sets @env_<who> to the
/// ORDOS_ENVIRONMENT it started with, then signals env_<who>.
#[test]
#[ignore]
fn environment_helper() {
    let (Ok(world), Ok(who)) = (
        std::env::var("ATT55_ENV_WORLD"),
        std::env::var("ATT55_ENV_WHO"),
    ) else {
        return;
    };
    let number = std::env::var("ORDOS_ENVIRONMENT").unwrap_or_else(|_| "none".into());
    let tool = Tool::connect(&world).expect("connect to the world");
    tool.option_set(OptionSet {
        global: true,
        name: format!("@env_{who}"),
        value: Some(text(&number)),
        ..Default::default()
    })
    .expect("set @env_<who>");
    signal(&tool, &format!("env_{who}"));
}

/// Every program the world starts has the number of its environment's last change in
/// ORDOS_ENVIRONMENT, a role outside panes and a pane's program alike, so it can subscribe
/// from exactly the environment it started with.
#[test]
fn a_role_starts_with_its_environment_number() {
    let world = World::start("envnumber");
    let tool = connect(&world);
    set_global(&tool, "ATT55_ENV_1", "1");
    set_global(&tool, "ATT55_ENV_2", "2");
    let exe = std::env::current_exe().unwrap().display().to_string();
    let helper = |who: &str| Program {
        argv: vec![
            exe.clone(),
            "--exact".into(),
            "environment_helper".into(),
            "--ignored".into(),
        ],
        environment: HashMap::from([
            ("ATT55_ENV_WORLD".to_string(), world.name.clone()),
            ("ATT55_ENV_WHO".to_string(), who.to_string()),
        ]),
        ..Default::default()
    };
    tool.role_start(RoleStart {
        program: Some(helper("role")),
        ..Default::default()
    })
    .expect("start the helper as a role");
    tool.tab_new(TabNew {
        target: Some(session("primary")),
        detached: true,
        program: Some(helper("pane")),
        ..Default::default()
    })
    .expect("a window running the helper");
    for who in ["role", "pane"] {
        tool.channel_wait(ChannelWait {
            channel: format!("env_{who}"),
        })
        .expect("the helper's signal");
        assert_eq!(
            user_option(&tool, &format!("@env_{who}")),
            Some(text("2")),
            "the {who} started with the environment numbered 2"
        );
    }
}
