//! Tools' typed requests (ATT-55): a tool talks to a throwaway world with the
//! language's own client and transport, and every answer is asserted typed, as
//! the tool receives it. No text is parsed.

use std::collections::HashMap;
use std::time::{Duration, Instant};

use at_language::{
    answer, field_ref, request, target, value, Batch, Caller, ErrorKind, Field, FieldRef, List,
    ListKind, ListScope, NewWindow, OptionScope, PaneId, Program, Query, Record, Request,
    SetOption, ShowOptions, SplitDirection, SplitWindow, Target, Value, World as Tool, WorldError,
};

mod common;
use common::World;

/// How long the helper in a pane may take to answer.
const WAIT: Duration = Duration::from_secs(30);

fn connect(world: &World) -> Tool {
    Tool::connect(&world.name).expect("connect to the world")
}

fn known(field: Field) -> FieldRef {
    FieldRef {
        field: Some(field_ref::Field::Known(field as i32)),
    }
}

fn pane(id: u32) -> Target {
    Target {
        target: Some(target::Target::Pane(PaneId { id })),
    }
}

fn session(name: &str) -> Target {
    Target {
        target: Some(target::Target::SessionNamed(name.into())),
    }
}

fn caller() -> Target {
    Target {
        target: Some(target::Target::Caller(Caller {})),
    }
}

fn text(s: &str) -> Value {
    Value {
        value: Some(value::Value::Text(s.into())),
    }
}

/// A field's value in a record.
fn get(record: &Record, field: Field) -> Option<value::Value> {
    record
        .values
        .iter()
        .find(|fv| fv.field == Some(known(field)))
        .and_then(|fv| fv.value.clone())
        .and_then(|v| v.value)
}

fn pane_of(record: &Record, field: Field) -> u32 {
    match get(record, field) {
        Some(value::Value::Pane(PaneId { id })) => id,
        other => panic!("{field:?} is {other:?}, not a pane"),
    }
}

/// The world's first pane, by a List.
fn first_pane(tool: &Tool) -> u32 {
    let panes = tool
        .list(List {
            kind: ListKind::ListPanes as i32,
            scope: ListScope::All as i32,
            fields: vec![known(Field::PaneId)],
            ..Default::default()
        })
        .expect("list panes");
    pane_of(&panes.records[0], Field::PaneId)
}

fn kind(e: WorldError) -> ErrorKind {
    match e {
        WorldError::World { kind, .. } => kind,
        other => panic!("not an error from the world: {other}"),
    }
}

#[test]
fn query_is_typed() {
    let world = World::start("query");
    let tool = connect(&world);
    let id = first_pane(&tool);

    let record = tool
        .query(Query {
            target: Some(pane(id)),
            fields: vec![
                known(Field::PaneId),
                known(Field::PaneCurrentCommand),
                known(Field::PaneActive),
                known(Field::HistoryLimit),
            ],
        })
        .expect("query a pane");
    assert_eq!(record.values.len(), 4, "{record:?}");
    assert_eq!(pane_of(&record, Field::PaneId), id);
    match get(&record, Field::PaneCurrentCommand) {
        Some(value::Value::Text(command)) => assert!(!command.is_empty()),
        other => panic!("pane_current_command is {other:?}"),
    }
    assert_eq!(
        get(&record, Field::PaneActive),
        Some(value::Value::Flag(true))
    );
    assert!(
        matches!(get(&record, Field::HistoryLimit), Some(value::Value::Number(n)) if n > 0),
        "{record:?}"
    );
}

#[test]
fn list_panes() {
    let world = World::start("list");
    let tool = connect(&world);
    let first = first_pane(&tool);

    let made = tool
        .split_window(SplitWindow {
            target: Some(pane(first)),
            direction: SplitDirection::SplitRight as i32,
            detached: true,
            ..Default::default()
        })
        .expect("split")
        .pane
        .expect("a pane")
        .id;

    let panes = tool
        .list(List {
            kind: ListKind::ListPanes as i32,
            scope: ListScope::All as i32,
            fields: vec![known(Field::PaneId), known(Field::SessionName)],
            ..Default::default()
        })
        .expect("list panes");
    let ids: Vec<u32> = panes
        .records
        .iter()
        .map(|r| pane_of(r, Field::PaneId))
        .collect();
    assert_eq!(ids, vec![first, made]);
    for r in &panes.records {
        assert_eq!(
            get(r, Field::SessionName),
            Some(value::Value::Text("primary".into()))
        );
    }
}

#[test]
fn options_round_trip() {
    let world = World::start("options");
    let tool = connect(&world);

    tool.set_option(SetOption {
        target: Some(session("primary")),
        name: "@att55".into(),
        value: Some(text("hello there")),
        ..Default::default()
    })
    .expect("set a user option");
    tool.set_option(SetOption {
        target: Some(session("primary")),
        name: "history-limit".into(),
        value: Some(Value {
            value: Some(value::Value::Number(1234)),
        }),
        ..Default::default()
    })
    .expect("set a number option");

    let shown = tool
        .show_options(ShowOptions {
            target: Some(session("primary")),
            name: Some("@att55".into()),
            ..Default::default()
        })
        .expect("show the user option");
    assert_eq!(shown.options.len(), 1, "{shown:?}");
    assert_eq!(shown.options[0].name, "@att55");
    assert_eq!(shown.options[0].value, Some(text("hello there")));

    let shown = tool
        .show_options(ShowOptions {
            scope: OptionScope::Session as i32,
            target: Some(session("primary")),
            name: Some("history-limit".into()),
            ..Default::default()
        })
        .expect("show the number option");
    assert_eq!(
        shown.options[0].value.clone().and_then(|v| v.value),
        Some(value::Value::Number(1234))
    );
}

#[test]
fn failures_are_typed() {
    let world = World::start("errors");
    let tool = connect(&world);

    let e = tool
        .query(Query {
            target: Some(pane(9999)),
            fields: vec![known(Field::PaneId)],
        })
        .expect_err("no pane 9999");
    assert_eq!(kind(e), ErrorKind::ErrorNotFound);

    // The test is in no pane, so it is no caller.
    let e = tool
        .query(Query {
            target: Some(caller()),
            fields: vec![known(Field::PaneId)],
        })
        .expect_err("the test is in no pane");
    assert_eq!(kind(e), ErrorKind::ErrorNotFound);

    let e = tool
        .set_option(SetOption {
            target: Some(session("primary")),
            name: "no-such-option".into(),
            value: Some(text("1")),
            ..Default::default()
        })
        .expect_err("no such option");
    assert_eq!(kind(e), ErrorKind::ErrorFailed);
}

#[test]
fn batch_answers_in_order() {
    let world = World::start("batch");
    let tool = connect(&world);

    let answers = tool
        .batch(Batch {
            requests: vec![
                Request {
                    request: Some(request::Request::SetOption(SetOption {
                        target: Some(session("primary")),
                        name: "@first".into(),
                        value: Some(text("one")),
                        ..Default::default()
                    })),
                },
                Request {
                    request: Some(request::Request::ShowOptions(ShowOptions {
                        target: Some(session("primary")),
                        name: Some("@first".into()),
                        ..Default::default()
                    })),
                },
                Request {
                    request: Some(request::Request::Query(Query {
                        target: Some(pane(9999)),
                        fields: vec![known(Field::PaneId)],
                    })),
                },
            ],
        })
        .expect("a batch");
    let answers: Vec<answer::Answer> = answers
        .answers
        .into_iter()
        .map(|a| a.answer.expect("an answer"))
        .collect();
    assert_eq!(answers.len(), 3);
    assert!(
        matches!(answers[0], answer::Answer::Done(_)),
        "{:?}",
        answers[0]
    );
    match &answers[1] {
        answer::Answer::Options(o) => assert_eq!(o.options[0].value, Some(text("one"))),
        other => panic!("second answer {other:?}"),
    }
    match &answers[2] {
        answer::Answer::Error(e) => assert_eq!(e.kind(), ErrorKind::ErrorNotFound),
        other => panic!("third answer {other:?}"),
    }
}

/// The program a pane runs as a caller: started by caller_in_a_pane (its
/// world and output file given in its environment), it asks for its own pane
/// and splits it, and writes both ids. Run alone it does nothing.
#[test]
#[ignore]
fn caller_helper() {
    let (Ok(name), Ok(out)) = (
        std::env::var("ATT55_CALLER_WORLD"),
        std::env::var("ATT55_CALLER_OUT"),
    ) else {
        return;
    };
    let result = (|| -> Result<String, WorldError> {
        let tool = Tool::connect(&name)?;
        let me = tool.query(Query {
            target: Some(caller()),
            fields: vec![known(Field::PaneId)],
        })?;
        let made = tool.split_window(SplitWindow {
            target: Some(caller()),
            direction: SplitDirection::SplitBelow as i32,
            detached: true,
            ..Default::default()
        })?;
        Ok(format!(
            "{} {}",
            pane_of(&me, Field::PaneId),
            made.pane.map(|p| p.id).unwrap_or(u32::MAX)
        ))
    })();
    let line = result.unwrap_or_else(|e| format!("error {e}"));
    std::fs::write(format!("{out}.tmp"), line).unwrap();
    std::fs::rename(format!("{out}.tmp"), out).unwrap();
}

#[test]
fn caller_in_a_pane() {
    let world = World::start("caller");
    let tool = connect(&world);
    let out = world.dir.join("caller.out");
    let exe = std::env::current_exe().unwrap().display().to_string();

    // The helper runs under the pane's shell, so it is found by the pane's
    // console (Windows) or terminal (Unix), not by its own pid.
    let helper = format!("{exe} --exact caller_helper --ignored --nocapture");
    let argv = if cfg!(windows) {
        vec!["cmd.exe".into(), "/c".into(), helper]
    } else {
        vec!["/bin/sh".into(), "-c".into(), format!("{helper}; true")]
    };
    let environment = HashMap::from([
        ("ATT55_CALLER_WORLD".to_string(), world.name.clone()),
        ("ATT55_CALLER_OUT".to_string(), out.display().to_string()),
    ]);
    let made = tool
        .new_window(NewWindow {
            target: Some(session("primary")),
            detached: true,
            program: Some(Program {
                argv,
                environment,
                ..Default::default()
            }),
            ..Default::default()
        })
        .expect("a window running the helper");
    let helper_pane = made.pane.expect("the window's pane").id;

    let deadline = Instant::now() + WAIT;
    let line = loop {
        if let Ok(line) = std::fs::read_to_string(&out) {
            break line;
        }
        assert!(Instant::now() < deadline, "the helper never answered");
        std::thread::sleep(Duration::from_millis(100));
    };
    let ids: Vec<u32> = line
        .split(' ')
        .map(|s| s.parse().unwrap_or_else(|_| panic!("the helper: {line}")))
        .collect();
    assert_eq!(ids[0], helper_pane, "the caller is the pane it runs in");
    assert_ne!(ids[1], helper_pane);

    // The pane the caller split off is in the world.
    let record = tool
        .query(Query {
            target: Some(pane(ids[1])),
            fields: vec![known(Field::PaneId)],
        })
        .expect("the split pane");
    assert_eq!(pane_of(&record, Field::PaneId), ids[1]);
}
