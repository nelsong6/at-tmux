//! Tools' typed requests (ATT-55): a tool talks to a throwaway world with the
//! language's own client and transport, and every answer is asserted typed, as
//! the tool receives it. No text is parsed.

use std::collections::{BTreeSet, HashMap};
use std::io::Write;
use std::time::{Duration, Instant};

use at_language::transport::{self, MSG_WINDOW};
use at_language::{
    answer, from_window, request, to_sessions, value, Attach, Batch, Colour, Colours, ErrorKind,
    Field, FieldRef, FromWindow, Keep, List, ListKind, ListScope, OptionScope, OptionSet,
    OptionShow, PaneSplit, Program, Query, Record, Request, Resize, RoleStart, SplitDirection,
    TabNew, ToSessions, Value, ValueType, World as Tool, WorldError,
};
use prost::Message;

mod common;
use common::{
    caller, connect, first_pane, get, kind, known, move_words, new_build, pane, pane_of, session,
    text, World,
};

/// How long the helper in a pane may take to answer.
const WAIT: Duration = Duration::from_secs(30);

/// At -v the sessions role logs each request a tool sends, before it runs it, as `client
/// <name>: <request> from pid <pid>` (on Windows then `parent <pid>`), so a proof can read
/// which processes asked a world what (p11: no request in the host's log came from a process
/// inside a replicant).
#[test]
fn each_request_is_logged_with_who_asked_at_v() {
    let world = World::start_verbose("asklog");
    let tool = connect(&world);
    tool.query(Query {
        target: Some(session("primary")),
        fields: vec![known(Field::SessionName)],
    })
    .expect("query");
    // Logged before it ran, so in the log by the time it is answered.
    let mut logs = String::new();
    for entry in std::fs::read_dir(&world.dir).unwrap() {
        let path = entry.unwrap().path();
        let name = path.file_name().unwrap().to_string_lossy().to_string();
        if name.contains("server") && name.ends_with(".log") {
            logs.push_str(&std::fs::read_to_string(&path).unwrap_or_default());
        }
    }
    let asked = format!(": query from pid {}", std::process::id());
    let line = logs
        .lines()
        .find(|l| l.contains("client tool-") && l.contains(&asked));
    assert!(
        line.is_some(),
        "no line naming this process's query in the server's -v log:\n{logs}"
    );
    // On Windows the asker's parent too, read while it runs (a `replicant run` is gone by
    // the time a proof looks): this test's is cargo's, so never 0.
    if cfg!(windows) {
        let parent = line
            .unwrap()
            .split(" parent ")
            .nth(1)
            .and_then(|p| p.trim().parse::<u32>().ok());
        assert!(
            matches!(parent, Some(p) if p != 0),
            "the line names this process's parent: {line:?}"
        );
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

/// `#{at_protocol_version}` is the at-protocol commit this build was made with (the REF its
/// port pins, which build.rs compiles in), never empty: the window's hello and the regress
/// scripts compare it, and an empty one names no build (TMUX-283).
#[test]
fn at_protocol_version_is_the_builds() {
    // The window link's pin, which build.rs names (at_protocol_port).
    let port = &common::test_env("ORDOS_TEST_AT_PROTOCOL_PORT");
    let port = std::fs::read_to_string(&port).expect("the at-protocol port");
    let pinned = port
        .lines()
        .find_map(|l| l.strip_prefix("set(REF ")?.strip_suffix(')'))
        .map(str::trim)
        .expect("the port's REF");
    assert!(!pinned.is_empty(), "the port pins no commit");
    let world = World::start("atversion");
    let out = world.tmux(&["message", "show", "-p", "#{at_protocol_version}"]);
    assert!(out.status.success(), "{out:?}");
    let shown = String::from_utf8_lossy(&out.stdout).trim().to_string();
    assert_eq!(shown, pinned, "the format is the build's at-protocol");
}

/// A caller that finds the world's pipe busy (its one instance answering another caller)
/// waits for it and is the world's own, not Low: the Rust client took any failure to open
/// it for a refusal and used the low pipe, where the world rightly took it for Low, so one of
/// two moves sent at once was refused move-world "as an agent" (TMUX-283). Here the test
/// holds the pipe while a second caller dials, then lets it go; that caller then runs what a
/// Low caller can't (a new tab; it ran a command through ShellRun, which left the world,
/// ORD-45).
#[test]
#[cfg(windows)]
fn a_caller_that_finds_the_pipe_busy_is_not_low() {
    let world = World::start("busypipe");
    let user = std::env::var("USERNAME").expect("USERNAME");
    let pipe = format!(r"\\.\pipe\ordos-{user}-{}", world.name);
    let held = std::fs::File::open(&pipe).expect("the world's pipe");
    let (dialing, dialed) = std::sync::mpsc::channel();
    let (tx, rx) = std::sync::mpsc::channel();
    let name = world.name.clone();
    std::thread::spawn(move || {
        let _ = dialing.send(());
        let tool = Tool::connect(&name).expect("connect");
        let _ = tx.send(tool.tab_new(TabNew {
            detached: true,
            ..Default::default()
        }));
    });
    dialed.recv().expect("the caller started");
    // The caller's open of the pipe can't be seen from here; a second is far more than it
    // takes, so the old client had gone to the low pipe by then. The fixed one passes
    // whatever the timing: it waits for the pipe, which is let go next.
    std::thread::sleep(Duration::from_secs(1));
    drop(held);
    let answer = rx
        .recv_timeout(WAIT)
        .expect("the caller was answered once the pipe was free");
    assert!(
        answer.is_ok(),
        "a caller that found the pipe busy was taken for Low: {answer:?}"
    );
}

#[test]
fn list_panes() {
    let world = World::start("list");
    let tool = connect(&world);
    let first = first_pane(&tool);

    let made = tool
        .pane_split(PaneSplit {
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

    tool.option_set(OptionSet {
        target: Some(session("primary")),
        name: "@att55".into(),
        value: Some(text("hello there")),
        ..Default::default()
    })
    .expect("set a user option");
    tool.option_set(OptionSet {
        target: Some(session("primary")),
        name: "history-limit".into(),
        value: Some(Value {
            value: Some(value::Value::Number(1234)),
        }),
        ..Default::default()
    })
    .expect("set a number option");

    let shown = tool
        .option_show(OptionShow {
            target: Some(session("primary")),
            name: Some("@att55".into()),
            ..Default::default()
        })
        .expect("show the user option");
    assert_eq!(shown.options.len(), 1, "{shown:?}");
    assert_eq!(shown.options[0].name, "@att55");
    assert_eq!(shown.options[0].value, Some(text("hello there")));

    let shown = tool
        .option_show(OptionShow {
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
        .option_set(OptionSet {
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
                    request: Some(request::Request::OptionSet(OptionSet {
                        target: Some(session("primary")),
                        name: "@first".into(),
                        value: Some(text("one")),
                        ..Default::default()
                    })),
                },
                Request {
                    request: Some(request::Request::OptionShow(OptionShow {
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
        let made = tool.pane_split(PaneSplit {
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
        .tab_new(TabNew {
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

/// Run by `caller_outside_a_pane`: writes the pane its caller target names,
/// or "none" for a caller the world started outside any pane. With
/// ATT55_WHERE_SPAWN set it first starts itself again with no console and no
/// terminal (detached on Windows, setsid elsewhere), so only its parent pids
/// can tie it to a pane, as an agent's tools on a console of their own.
#[test]
#[ignore]
fn caller_where() {
    let (Ok(name), Ok(out)) = (
        std::env::var("ATT55_WHERE_WORLD"),
        std::env::var("ATT55_WHERE_OUT"),
    ) else {
        return;
    };
    if std::env::var_os("ATT55_WHERE_SPAWN").is_some() {
        let exe = std::env::current_exe().unwrap();
        let mut cmd = if cfg!(windows) {
            std::process::Command::new(&exe)
        } else {
            let mut c = std::process::Command::new("setsid");
            c.arg("-w").arg(&exe);
            c
        };
        cmd.args(["--exact", "caller_where", "--ignored"])
            .env_remove("ATT55_WHERE_SPAWN")
            .stdin(std::process::Stdio::null())
            .stdout(std::process::Stdio::null())
            .stderr(std::process::Stdio::null());
        #[cfg(windows)]
        {
            use std::os::windows::process::CommandExt;
            cmd.creation_flags(0x0000_0008); // DETACHED_PROCESS: no console
        }
        let _ = cmd.status();
        return;
    }
    let line = match Tool::connect(&name).and_then(|tool| {
        tool.query(Query {
            target: Some(caller()),
            fields: vec![known(Field::PaneId)],
        })
    }) {
        Ok(record) => match get(&record, Field::PaneId) {
            Some(value::Value::Pane(p)) => p.id.to_string(),
            None | Some(value::Value::Unset(_)) => "none".into(),
            other => format!("error {other:?}"),
        },
        Err(e) => format!("error {e}"),
    };
    std::fs::write(format!("{out}.tmp"), line).unwrap();
    std::fs::rename(format!("{out}.tmp"), out).unwrap();
}

/// The line a caller_where wrote.
fn read_where(out: &std::path::Path) -> String {
    let deadline = Instant::now() + WAIT;
    loop {
        if let Ok(line) = std::fs::read_to_string(out) {
            return line;
        }
        assert!(Instant::now() < deadline, "caller_where never answered");
        std::thread::sleep(Duration::from_millis(100));
    }
}

#[test]
fn caller_outside_a_pane() {
    let world = World::start("where");
    let tool = connect(&world);
    let exe = std::env::current_exe().unwrap().display().to_string();
    let helper = format!("{exe} --exact caller_where --ignored");

    // A program the world starts from a command line (role start) is in this world
    // but in no pane: its record has no pane, where before it was refused. (It was a
    // run-shell -b job; run-shell left the world, ORD-45.)
    let job_out = world.dir.join("job.out");
    for (k, v) in [
        ("ATT55_WHERE_WORLD", world.name.clone()),
        ("ATT55_WHERE_OUT", job_out.display().to_string()),
    ] {
        let set = world.tmux(&["environment", "set", "-g", k, &v]);
        assert!(set.status.success(), "set-environment {k}");
    }
    let run = world.tmux(&[
        "role",
        "start",
        "--",
        &exe,
        "--exact",
        "caller_where",
        "--ignored",
    ]);
    assert!(run.status.success(), "role start");
    assert_eq!(
        read_where(&job_out),
        "none",
        "a started program's caller has no pane"
    );

    // A program a pane's program started on no console and no terminal is
    // found by its parent pids: the pane it came from.
    let spawn_out = world.dir.join("spawn.out");
    let environment = HashMap::from([
        ("ATT55_WHERE_WORLD".to_string(), world.name.clone()),
        (
            "ATT55_WHERE_OUT".to_string(),
            spawn_out.display().to_string(),
        ),
        ("ATT55_WHERE_SPAWN".to_string(), "1".to_string()),
    ]);
    let argv = if cfg!(windows) {
        vec!["cmd.exe".into(), "/c".into(), helper.clone()]
    } else {
        vec!["/bin/sh".into(), "-c".into(), format!("{helper}; sleep 30")]
    };
    let made = tool
        .tab_new(TabNew {
            target: Some(session("primary")),
            detached: true,
            program: Some(Program {
                argv,
                environment,
                ..Default::default()
            }),
            ..Default::default()
        })
        .expect("a window running the spawner");
    let spawner = made.pane.expect("the window's pane").id;
    assert_eq!(
        read_where(&spawn_out),
        spawner.to_string(),
        "a detached program answers as the pane its parent runs in"
    );
}

/// Program.keep is the new pane's remain-on-exit, set as the pane is made: a
/// program that fails at once leaves its pane with KEEP_FAILED, from
/// TabNew and from PaneSplit, and closes it with KEEP_NONE.
#[test]
fn keep_holds_a_failed_program() {
    let world = World::start("keep");
    let tool = connect(&world);
    let failing = || {
        if cfg!(windows) {
            vec!["cmd.exe".into(), "/c".into(), "exit 3".into()]
        } else {
            vec!["/bin/sh".into(), "-c".into(), "exit 3".into()]
        }
    };
    let program = |keep: Keep| Program {
        argv: failing(),
        keep: keep as i32,
        ..Default::default()
    };
    // Some(true) dead and kept, None gone, from the panes the world lists.
    let state = |pane: u32| -> Option<bool> {
        let out = world.tmux(&["pane", "list", "-a", "-F", "#{pane_id} #{pane_dead}"]);
        String::from_utf8_lossy(&out.stdout).lines().find_map(|l| {
            l.trim()
                .strip_prefix(&format!("%{pane} "))
                .map(|d| d == "1")
        })
    };
    let dead = |pane: u32| {
        let deadline = Instant::now() + WAIT;
        loop {
            match state(pane) {
                Some(true) => return true,
                None => return false,
                Some(false) => {}
            }
            assert!(Instant::now() < deadline, "%{pane} neither died nor went");
            std::thread::sleep(Duration::from_millis(100));
        }
    };

    let kept = tool
        .tab_new(TabNew {
            target: Some(session("primary")),
            detached: true,
            program: Some(program(Keep::Failed)),
            ..Default::default()
        })
        .expect("a window whose program fails")
        .pane
        .unwrap()
        .id;
    assert!(dead(kept), "KEEP_FAILED keeps a new window's failed pane");

    let split = tool
        .pane_split(PaneSplit {
            target: Some(pane(first_pane(&tool))),
            detached: true,
            program: Some(program(Keep::Failed)),
            ..Default::default()
        })
        .expect("a split whose program fails")
        .pane
        .unwrap()
        .id;
    assert!(dead(split), "KEEP_FAILED keeps a split's failed pane");

    let gone = tool
        .tab_new(TabNew {
            target: Some(session("primary")),
            detached: true,
            program: Some(program(Keep::None)),
            ..Default::default()
        })
        .expect("a window whose program fails, not kept")
        .pane
        .unwrap()
        .id;
    assert!(!dead(gone), "KEEP_NONE closes the pane");
}

/// Run by `start_program_environment_and_folder`: writes an environment
/// variable it was given and the folder it started in.
#[test]
#[ignore]
fn start_helper() {
    let Ok(out) = std::env::var("ATT55_SP_OUT") else {
        return;
    };
    let line = format!(
        "{}|{}",
        std::env::var("ATT55_SP_X").unwrap_or_default(),
        std::env::current_dir().unwrap().display()
    );
    std::fs::write(format!("{out}.tmp"), line).unwrap();
    std::fs::rename(format!("{out}.tmp"), out).unwrap();
}

/// RoleStart's environment and working_directory reach the program
/// (start-program -e and -c).
#[test]
fn start_program_environment_and_folder() {
    let world = World::start("startprog");
    let tool = connect(&world);
    let out = world.dir.join("sp.out");
    let folder = world.dir.join("here dir");
    std::fs::create_dir_all(&folder).unwrap();
    let exe = std::env::current_exe().unwrap().display().to_string();
    tool.role_start(RoleStart {
        program: Some(Program {
            argv: vec![
                exe,
                "--exact".into(),
                "start_helper".into(),
                "--ignored".into(),
            ],
            working_directory: folder.display().to_string(),
            environment: HashMap::from([
                ("ATT55_SP_OUT".to_string(), out.display().to_string()),
                ("ATT55_SP_X".to_string(), "a b".to_string()),
            ]),
            ..Default::default()
        }),
        ..Default::default()
    })
    .expect("start-program");
    let deadline = Instant::now() + WAIT;
    let line = loop {
        if let Ok(line) = std::fs::read_to_string(&out) {
            break line;
        }
        assert!(Instant::now() < deadline, "the started program never wrote");
        std::thread::sleep(Duration::from_millis(100));
    };
    let (x, dir) = line.split_once('|').unwrap();
    assert_eq!(x, "a b", "the environment reached the program");
    assert_eq!(
        std::fs::canonicalize(dir).unwrap(),
        std::fs::canonicalize(&folder).unwrap(),
        "it started in the folder named"
    );
}

/// Run by `new_window_e_path_reaches_the_pane`: writes the PATH it was given.
#[test]
#[ignore]
fn path_helper() {
    let Ok(out) = std::env::var("ATT55_PATH_OUT") else {
        return;
    };
    let path = std::env::var("PATH").unwrap_or_default();
    std::fs::write(format!("{out}.tmp"), path).unwrap();
    std::fs::rename(format!("{out}.tmp"), out).unwrap();
}

/// new-window -e PATH=x from the command line: the pane's PATH is x. A command-line client's
/// own PATH replaces the session's for its panes (so `new-window myprogram` finds it), but
/// never a PATH the caller gave with -e (upstream tmux replaced that too).
#[test]
fn new_window_e_path_reaches_the_pane() {
    let world = World::start("epath");
    let out = world.dir.join("path.out");
    let exe = std::env::current_exe().unwrap().display().to_string();
    let path = world.dir.join("only-this").display().to_string();
    let run = world.tmux(&[
        "tab",
        "new",
        "-d",
        "-e",
        &format!("PATH={path}"),
        "-e",
        &format!("ATT55_PATH_OUT={}", out.display()),
        &exe,
        "--exact",
        "path_helper",
        "--ignored",
    ]);
    assert!(
        run.status.success(),
        "new-window: {}",
        String::from_utf8_lossy(&run.stderr)
    );
    let deadline = Instant::now() + WAIT;
    let seen = loop {
        if let Ok(seen) = std::fs::read_to_string(&out) {
            break seen;
        }
        assert!(Instant::now() < deadline, "the pane's program never wrote");
        std::thread::sleep(Duration::from_millis(100));
    };
    assert_eq!(seen, path, "the pane's PATH");
}

/// Every field of the language, from its enum.
fn every_field() -> Vec<Field> {
    (1..4096).filter_map(|i| Field::try_from(i).ok()).collect()
}

/// The type a value is, as the language names it; None when it is unset.
fn type_of(v: &value::Value) -> Option<ValueType> {
    match v {
        value::Value::Text(_) => Some(ValueType::Text),
        value::Value::Number(_) => Some(ValueType::Number),
        value::Value::Flag(_) => Some(ValueType::Flag),
        value::Value::Time(_) => Some(ValueType::Time),
        value::Value::Pane(_) => Some(ValueType::Pane),
        value::Value::Tab(_) => Some(ValueType::Tab),
        value::Value::Session(_) => Some(ValueType::Session),
        value::Value::Unset(_) => None,
    }
}

/// A window attached to the world over its connection, so the world has a
/// client: kept until it is dropped, its drawing read and thrown away.
fn attach(world: &World) -> Box<dyn Write + Send> {
    let (mut reader, mut writer) = transport::dial(&world.name).expect("dial the world");
    std::thread::spawn(move || while transport::read_frame(&mut reader).is_ok() {});
    let default = Colour { kind: 0, value: 0 };
    let m = ToSessions {
        id: 0,
        caller: None,
        message: Some(to_sessions::Message::Window(FromWindow {
            message: Some(from_window::Message::Attach(Attach {
                session: "primary".into(),
                create: true,
                read_only: false,
                ignore_size: false,
                working_directory: std::env::temp_dir().display().to_string(),
                pid: std::process::id(),
                environment: vec![],
                size: Some(Resize {
                    cols: 80,
                    rows: 24,
                    cell_width: 9,
                    cell_height: 18,
                }),
                colours: Some(Colours {
                    fg: Some(default),
                    bg: Some(default),
                    cursor: Some(default),
                    palette: (0..256u32).map(|i| (i * 0x010101) & 0xffffff).collect(),
                    theme: 1,
                }),
            })),
        })),
    };
    let mut frame = Vec::new();
    transport::append_frame(
        &mut frame,
        MSG_WINDOW,
        std::process::id(),
        &m.encode_to_vec(),
    );
    writer
        .write_all(&frame)
        .and_then(|_| writer.flush())
        .expect("attach");
    writer
}

/// Fields nothing in the test's world has a value for: each needs a mouse
/// event, a client that has switched sessions, a pane killed by a signal, or a
/// window larger than its client; and on Windows, a shell that reports its
/// folder (OSC 7): the world's panes there run programs, never a shell.
fn never_set() -> Vec<Field> {
    let mut v = vec![
        Field::ClientLastSession,
        Field::MouseHyperlink,
        Field::MouseLine,
        Field::MousePane,
        Field::MouseStatusLine,
        Field::MouseStatusRange,
        Field::MouseWord,
        Field::MouseX,
        Field::MouseY,
        Field::PaneDeadSignal,
        Field::TabOffsetX,
        Field::TabOffsetY,
    ];
    if cfg!(windows) {
        v.push(Field::PaneCurrentPath);
    }
    v
}

/// Every field of the language is served with the type its definition
/// declares, for live panes (one in copy mode, one dead), windows, sessions (two
/// in a group), a client and a buffer: a List of each kind asked for every
/// field. The fields none of them has a value for are exactly never_set().
#[test]
fn every_field_is_typed() {
    let world = World::start("fields");
    let tool = connect(&world);
    let _window = attach(&world);
    let out = world.tmux(&["buffer", "set", "-b", "att55", "hello"]);
    assert!(out.status.success(), "set-buffer");

    let fields = every_field();
    assert_eq!(fields.len(), 192, "the language's fields");
    let asked: Vec<FieldRef> = fields.iter().map(|f| known(*f)).collect();
    // Panes and windows of the whole server; sessions, clients and buffers
    // are the server's already (their commands have no -a).
    let list = |kind: ListKind| {
        let scope = match kind {
            ListKind::ListPanes | ListKind::ListTabs => ListScope::All,
            _ => ListScope::Target,
        };
        tool.list(List {
            kind: kind as i32,
            scope: scope as i32,
            fields: asked.clone(),
            ..Default::default()
        })
        .unwrap_or_else(|e| panic!("list {kind:?}: {e}"))
        .records
    };

    // The window's client is there once its attach has run.
    let deadline = Instant::now() + WAIT;
    while list(ListKind::ListClients).is_empty() {
        assert!(Instant::now() < deadline, "the window never attached");
        std::thread::sleep(Duration::from_millis(100));
    }

    // A session grouped with primary, its first pane in copy mode, and a
    // pane whose program has exited, in the window the client shows (a dead
    // pane has a time once its status is drawn).
    // On Windows the dead pane's program is started from its own words, never a shell line:
    // the test's helper role threelines, which prints and exits 4.
    #[cfg(windows)]
    let helper = fake_role_build(&world, "dead").join("ordos.exe");
    #[cfg(windows)]
    let helper = helper.display().to_string();
    #[cfg(windows)]
    let exits: Vec<&str> = vec![
        &helper,
        "threelines",
        "--exact",
        "move_role_helper",
        "--ignored",
        "--nocapture",
    ];
    #[cfg(not(windows))]
    let exits: Vec<&str> = vec!["exit 3"];
    let dead_tab = [&["tab", "new", "-t", "primary", "-n", "dead"][..], &exits].concat();
    let first = format!("%{}", first_pane(&tool));
    for args in [
        &["session", "new", "-d", "-s", "grouped", "-t", "primary"][..],
        &["pane", "copy-mode", "-t", &first],
        &["option", "set", "-g", "remain-on-exit", "on"],
        &dead_tab,
    ] {
        let out = world.tmux(args);
        assert!(
            out.status.success(),
            "{args:?}: {}",
            String::from_utf8_lossy(&out.stderr)
        );
    }
    let dead_time = |records: &[Record]| {
        records
            .iter()
            .any(|r| matches!(get(r, Field::PaneDeadTime), Some(value::Value::Time(_))))
    };
    while !dead_time(&list(ListKind::ListPanes)) {
        assert!(Instant::now() < deadline, "the dead pane never drew");
        std::thread::sleep(Duration::from_millis(100));
    }

    let mut set = BTreeSet::new();
    let mut wrong = Vec::new();
    for kind in [
        ListKind::ListPanes,
        ListKind::ListTabs,
        ListKind::ListSessions,
        ListKind::ListClients,
        ListKind::ListBuffers,
    ] {
        let records = list(kind);
        assert!(!records.is_empty(), "no {kind:?}");
        for record in &records {
            assert_eq!(record.values.len(), fields.len(), "{kind:?}: every field");
            for field in &fields {
                let (name, declared) = field.info().expect("a field's name and type");
                let Some(v) = get(record, *field) else {
                    panic!("{kind:?}: {name} has no value, not even unset");
                };
                match type_of(&v) {
                    None => {}
                    Some(t) if t == declared => {
                        set.insert(*field as i32);
                    }
                    Some(t) => wrong.push(format!("{kind:?}: {name} is {t:?}, not {declared:?}")),
                }
            }
        }
    }
    assert!(wrong.is_empty(), "{wrong:#?}");

    let never: BTreeSet<&str> = fields
        .iter()
        .filter(|f| !set.contains(&(**f as i32)))
        .map(|f| f.info().unwrap().0)
        .collect();
    let expected: BTreeSet<&str> = never_set().iter().map(|f| f.info().unwrap().0).collect();
    assert_eq!(never, expected, "the fields nothing here has a value for");
}

/// The agent sounds' mute (toggle-agent-sounds and looper's switch) holds back a sound asked
/// for through the language as it does one typed: its switch is the play-sound alias
/// (HOMECFG-210: the alias itself is the state), which no typed request ever went through, so
/// sound play reads it. A missing file is an error while sounds play, and held while muted.
#[test]
fn a_sound_asked_for_through_the_language_is_held_while_muted() {
    let world = World::start("mute");
    let tool = connect(&world);
    let missing = at_language::SoundPlay {
        sound: "/no-such-sound.wav".into(),
        ..Default::default()
    };
    assert!(
        tool.sound_play(missing.clone()).is_err(),
        "a missing file is an error while sounds play"
    );
    let set = world.tmux(&[
        "option",
        "set",
        "-s",
        "command-alias[90]",
        "play-sound=sound play -s muted",
    ]);
    assert!(set.status.success(), "mute");
    tool.sound_play(missing.clone())
        .expect("a sound asked for while muted is held back, not played");
    let unset = world.tmux(&["option", "set", "-su", "command-alias[90]"]);
    assert!(unset.status.success(), "unmute");
    assert!(
        tool.sound_play(missing).is_err(),
        "once unmuted, sounds play again"
    );
}

/// Gap (d): a tool makes the system session whole with a typed request, which no alias can
/// be: SessionSystem runs the system-session alias the sessions role composes from the
/// declared programs, and is answered once the session is there; a second asks for nothing
/// new.
#[test]
fn make_system_session_is_a_request() {
    let world = World::start("system");
    let tool = connect(&world);
    let alias = "command-alias[112]";
    let set = world.tmux(&[
        "option", "set",
        "-s",
        alias,
        "system-session=shell if -F '#{S:#{?#{==:#{session_name},system},1,}}' {} { session new -d -s system -n first ; tab new -d -t system: -n second }",
    ]);
    assert!(set.status.success(), "set the alias");
    tool.session_system(at_language::SessionSystem {})
        .expect("the system session made");
    let windows = world.tmux(&["tab", "list", "-t", "=system", "-F", "#{tab_name}"]);
    let names = String::from_utf8_lossy(&windows.stdout).into_owned();
    assert_eq!(
        names.lines().collect::<Vec<_>>(),
        ["first", "second"],
        "{names}"
    );
    tool.session_system(at_language::SessionSystem {})
        .expect("made whole again");
    let again = world.tmux(&["tab", "list", "-t", "=system", "-F", "#{tab_name}"]);
    assert_eq!(String::from_utf8_lossy(&again.stdout), names, "nothing new");
}

/// Run by `successor_*`: as stage `first` it starts a long-lived child, asks
/// the world for its own successor (this same test, stage `next`, ready once
/// told), waits on it, writes `<instance> <ready> <child pid>` and exits; as
/// `next` it says it is up, writes its pid and stays.
#[test]
#[ignore]
#[cfg(windows)]
// The child is never waited on: it must outlive this process, in the role's job.
#[allow(clippy::zombie_processes)]
fn succession_helper() {
    use std::os::windows::process::CommandExt;

    let (Ok(name), Ok(out), Ok(stage)) = (
        std::env::var("ATT55_SUC_WORLD"),
        std::env::var("ATT55_SUC_OUT"),
        std::env::var("ATT55_SUC_STAGE"),
    ) else {
        return;
    };
    let write = |suffix: &str, line: String| {
        let path = format!("{out}.{suffix}");
        std::fs::write(format!("{path}.tmp"), line).unwrap();
        std::fs::rename(format!("{path}.tmp"), path).unwrap();
    };
    let tool = Tool::connect(&name).expect("connect");
    if stage == "next" {
        // Copy a handle out of the asker, as at-claude's new host takes
        // claude's: the world's jobs leave a role's processes free to.
        let copied = copy_handle(
            std::env::var("ATT55_SUC_ASKER").unwrap().parse().unwrap(),
            std::env::var("ATT55_SUC_HANDLE").unwrap().parse().unwrap(),
        );
        tool.role_ready(at_language::RoleReady {})
            .expect("role-ready");
        write("next", format!("{} {copied}", std::process::id()));
        std::thread::sleep(Duration::from_secs(300));
        return;
    }
    // No console window of its own when the role has none (CREATE_NO_WINDOW).
    let child = std::process::Command::new("ping")
        .args(["-n", "300", "127.0.0.1"])
        .stdout(std::process::Stdio::null())
        .creation_flags(0x0800_0000)
        .spawn()
        .expect("a child");
    // A handle of the asker's own for the successor to copy.
    let held = std::fs::File::open(std::env::current_exe().unwrap()).unwrap();
    let mut program = succession_program(&name, std::path::Path::new(&out));
    program.environment.extend([
        ("ATT55_SUC_STAGE".to_string(), "next".to_string()),
        (
            "ATT55_SUC_ASKER".to_string(),
            std::process::id().to_string(),
        ),
        (
            "ATT55_SUC_HANDLE".to_string(),
            (std::os::windows::io::AsRawHandle::as_raw_handle(&held) as usize).to_string(),
        ),
    ]);
    let started = tool
        .role_start(RoleStart {
            program: Some(program),
            successor: true,
            readiness: at_language::RoleReadiness::Told as i32,
            ..Default::default()
        })
        .expect("start the successor");
    let state = tool
        .role_wait(at_language::RoleWait {
            instance: started.id,
        })
        .expect("wait-role");
    write(
        "first",
        format!("{} {} {}", started.id, state.ready, child.id()),
    );
}

/// Whether handle, a handle of process pid's, can be copied into this one
/// (OpenProcess with PROCESS_DUP_HANDLE, then DuplicateHandle).
#[cfg(windows)]
fn copy_handle(pid: u32, handle: usize) -> bool {
    type Handle = *mut std::ffi::c_void;
    #[link(name = "kernel32")]
    extern "system" {
        fn OpenProcess(access: u32, inherit: i32, pid: u32) -> Handle;
        fn GetCurrentProcess() -> Handle;
        fn DuplicateHandle(
            from: Handle,
            handle: Handle,
            to: Handle,
            out: *mut Handle,
            access: u32,
            inherit: i32,
            options: u32,
        ) -> i32;
        fn CloseHandle(h: Handle) -> i32;
    }
    const PROCESS_DUP_HANDLE: u32 = 0x40;
    const DUPLICATE_SAME_ACCESS: u32 = 2;
    // SAFETY: plain Win32 calls on handles this function opens and closes.
    unsafe {
        let process = OpenProcess(PROCESS_DUP_HANDLE, 0, pid);
        if process.is_null() {
            return false;
        }
        let mut out: Handle = std::ptr::null_mut();
        let ok = DuplicateHandle(
            process,
            handle as Handle,
            GetCurrentProcess(),
            &mut out,
            0,
            0,
            DUPLICATE_SAME_ACCESS,
        ) != 0;
        if ok {
            CloseHandle(out);
        }
        CloseHandle(process);
        ok
    }
}

/// The helper's program: this test binary, stage `first`, in world name.
#[cfg(windows)]
fn succession_program(name: &str, out: &std::path::Path) -> Program {
    let exe = std::env::current_exe().unwrap().display().to_string();
    Program {
        argv: vec![
            exe,
            "--exact".into(),
            "succession_helper".into(),
            "--ignored".into(),
        ],
        environment: HashMap::from([
            ("ATT55_SUC_WORLD".to_string(), name.to_string()),
            ("ATT55_SUC_OUT".to_string(), out.display().to_string()),
            ("ATT55_SUC_STAGE".to_string(), "first".to_string()),
        ]),
        ..Default::default()
    }
}

/// Whether process pid is running (tasklist names it).
#[cfg(windows)]
fn running(pid: u32) -> bool {
    let out = std::process::Command::new("tasklist")
        .args(["/FI", &format!("PID eq {pid}"), "/NH", "/FO", "CSV"])
        .output()
        .expect("tasklist");
    String::from_utf8_lossy(&out.stdout).contains(&format!("\"{pid}\""))
}

/// The file out.suffix's contents, once written.
#[cfg(windows)]
fn wait_file(out: &std::path::Path, suffix: &str) -> String {
    let path = format!("{}.{suffix}", out.display());
    let deadline = Instant::now() + WAIT;
    loop {
        if let Ok(line) = std::fs::read_to_string(&path) {
            return line;
        }
        assert!(Instant::now() < deadline, "{suffix} never wrote");
        std::thread::sleep(Duration::from_millis(100));
    }
}

/// Whether pid exits within limit: a wait on its process object, which Windows
/// signals when it ends (true too if it had already gone).
#[cfg(windows)]
fn exits_within(pid: u32, limit: Duration) -> bool {
    type Handle = *mut std::ffi::c_void;
    #[link(name = "kernel32")]
    unsafe extern "system" {
        fn OpenProcess(access: u32, inherit: i32, pid: u32) -> Handle;
        fn WaitForSingleObject(h: Handle, ms: u32) -> u32;
        fn CloseHandle(h: Handle) -> i32;
    }
    const SYNCHRONIZE: u32 = 0x0010_0000;
    // SAFETY: the handle is checked and closed.
    unsafe {
        let h = OpenProcess(SYNCHRONIZE, 0, pid);
        if h.is_null() {
            return true;
        }
        let ms = u32::try_from(limit.as_millis()).unwrap_or(u32::MAX);
        let ended = WaitForSingleObject(h, ms) == 0;
        CloseHandle(h);
        ended
    }
}

/// Whether pid ends within WAIT.
#[cfg(windows)]
fn gone(pid: u32) -> bool {
    let deadline = Instant::now() + WAIT;
    while running(pid) {
        if Instant::now() >= deadline {
            return false;
        }
        std::thread::sleep(Duration::from_millis(100));
    }
    true
}

/// A role the world started asks for its successor (RoleStart successor):
/// the successor is the same instance and runs in the role's job, so the asker
/// exits and what it started keeps running; ending the role ends both.
#[test]
#[cfg(windows)]
fn successor_of_a_role_keeps_its_job() {
    let world = World::start("sucrole");
    let tool = connect(&world);
    let out = world.dir.join("suc");
    let first = tool
        .role_start(RoleStart {
            program: Some(succession_program(&world.name, &out)),
            ..Default::default()
        })
        .expect("start the role");
    let line = wait_file(&out, "first");
    let next_line = wait_file(&out, "next");
    let (next, copied) = next_line.trim().split_once(' ').unwrap();
    let next: u32 = next.parse().unwrap();
    assert_eq!(
        copied, "true",
        "the successor copied a handle out of its asker"
    );
    let words: Vec<&str> = line.split(' ').collect();
    assert_eq!(
        words[0],
        first.id.to_string(),
        "the successor is the same instance"
    );
    assert_eq!(words[1], "true", "the asker's wait answered ready");
    let child: u32 = words[2].parse().unwrap();
    assert!(gone(first.pid), "the asker exited");
    assert!(running(next), "the successor runs");
    assert!(
        running(child),
        "the asker's child outlived it, in the role's job"
    );
    let state = tool
        .role_wait(at_language::RoleWait { instance: first.id })
        .expect("wait-role");
    assert_eq!(
        state.instance.map(|i| i.pid),
        Some(next),
        "the role's process is the successor"
    );
    // Ending the role's process ends its job: the child too.
    let _ = std::process::Command::new("taskkill")
        .args(["/PID", &next.to_string(), "/F"])
        .output();
    assert!(gone(next), "the successor ended");
    assert!(gone(child), "the role's job ended with it");
}

/// A pane's program asks for its successor: it runs on the pane's console, in
/// the pane's job, as the pane's program; the pane outlives the asker, and
/// kill-pane ends the successor and what the asker started.
#[test]
#[cfg(windows)]
fn successor_of_a_pane_program_keeps_the_pane() {
    let world = World::start("sucpane");
    let tool = connect(&world);
    let out = world.dir.join("suc");
    let made = tool
        .tab_new(TabNew {
            target: Some(session("primary")),
            detached: true,
            program: Some(succession_program(&world.name, &out)),
            ..Default::default()
        })
        .expect("a window running the helper");
    let id = made.pane.expect("the window's pane").id;
    let line = wait_file(&out, "first");
    let next_line = wait_file(&out, "next");
    let (next, copied) = next_line.trim().split_once(' ').unwrap();
    let next: u32 = next.parse().unwrap();
    assert_eq!(
        copied, "true",
        "the successor copied a handle out of its asker"
    );
    let words: Vec<&str> = line.split(' ').collect();
    assert_eq!(words[1], "true", "the asker's wait answered ready");
    let child: u32 = words[2].parse().unwrap();
    let shown = world.tmux(&[
        "pane",
        "list",
        "-a",
        "-F",
        "#{pane_id} #{pane_pid} #{pane_dead}",
    ]);
    let shown = String::from_utf8_lossy(&shown.stdout).to_string();
    assert!(
        shown.contains(&format!("%{id} {next} 0")),
        "the pane lives on with the successor as its program: {shown}"
    );
    assert!(running(next) && running(child));
    world.tmux(&["pane", "kill", "-t", &format!("%{id}")]);
    assert!(gone(next), "kill-pane ended the successor");
    assert!(gone(child), "and what the first program started");
}

/// The cutover's bridge (interfaces.md 4.5): tmux's last release writes a version 5 stream,
/// and this build reads it. The release's tmux.exe serves a world with a pane running a
/// program that printed a marker; its upgrade-server hands the world to this build, which
/// keeps the session, the pane, its program and what it printed, and is the server after.
/// The release is ORDOS_V5_TMUX, or the at-home install's (a PC running the live world has
/// it); the world is the test's own socket, never the live one.
#[test]
#[cfg(windows)]
#[ignore = "needs tmux's last release: ORDOS_V5_TMUX, or the at-home install"]
fn a_v5_stream_from_tmuxs_release_restores() {
    let old = std::env::var("ORDOS_V5_TMUX")
        .unwrap_or_else(|_| r"C:\Program Files\at-home\tmux\current\tmux.exe".into());
    assert!(
        std::path::Path::new(&old).exists(),
        "no release tmux at {old} (set ORDOS_V5_TMUX)"
    );
    let exe = env!("CARGO_BIN_EXE_ordos-dev");
    assert!(
        common::conpty_beside_build(),
        "upgrade-server needs conpty.dll and OpenConsole.exe beside {exe}"
    );
    let label = format!("att55-v5-{}", std::process::id());
    let dir = std::env::temp_dir().join(&label);
    std::fs::create_dir_all(&dir).unwrap();
    std::fs::write(dir.join("tmux.conf"), "").unwrap();
    let slashed = |name: &str| {
        dir.join(name)
            .display()
            .to_string()
            .replace(char::from(b'\\'), "/")
    };
    let run = |bin: &str, args: &[&str]| -> std::process::Output {
        std::process::Command::new(bin)
            .current_dir(&dir)
            .args(args)
            .env_remove("ORDOS")
            .env("ORDOS_FLIGHT_DIR", slashed("flight"))
            .env("ORDOS_LOG", slashed("tmux.log"))
            .env("ORDOS_PROGRAMS_CONF", slashed("programs.conf"))
            .env_remove("ORDOS_PROGRAMS_TABLE")
            .output()
            .expect("run tmux")
    };
    let text = |out: &std::process::Output| String::from_utf8_lossy(&out.stdout).trim().to_string();

    // The release's world: one session, its pane a shell that printed the marker.
    let conf = slashed("tmux.conf");
    let out = run(
        &old,
        &[
            "-L",
            &label,
            "-f",
            &conf,
            "new-session",
            "-d",
            "-s",
            "primary",
            "-x",
            "80",
            "-y",
            "24",
            "cmd.exe /k echo v5-bridge-marker",
        ],
    );
    assert!(
        out.status.success(),
        "the release's new-session: {}",
        String::from_utf8_lossy(&out.stderr)
    );
    let socket = text(&run(
        &old,
        &["-L", &label, "display-message", "-p", "#{socket_path}"],
    ));
    assert!(!socket.is_empty(), "the release's world has no socket path");

    // Whatever happens, the world ends with the test: the release's by its socket, this
    // build's by the label, since a moved server serves under this build's own name for it
    // (ordos-<user>-<label>, not the release's tmux-<user>-<label>; fdbb4260).
    struct End(String, String, String, String);
    impl Drop for End {
        fn drop(&mut self) {
            // The release ends by its own name, this build by noun and verb.
            let ends: [(&String, &str, &String, &[&str]); 2] = [
                (&self.0, "-S", &self.2, &["kill-server"]),
                (&self.1, "-L", &self.3, &["ordos", "end"]),
            ];
            for (bin, how, at, end) in ends {
                let _ = std::process::Command::new(bin)
                    .args([how, at.as_str()])
                    .args(end)
                    .env_remove("ORDOS")
                    .output();
            }
        }
    }
    let _end = End(old.clone(), exe.to_string(), socket.clone(), label.clone());

    let deadline = Instant::now() + WAIT;
    loop {
        let shown = text(&run(
            &old,
            &["-S", &socket, "capture-pane", "-p", "-t", "primary"],
        ));
        if shown.contains("v5-bridge-marker") {
            break;
        }
        assert!(
            Instant::now() < deadline,
            "the release's pane never printed: {shown}"
        );
        std::thread::sleep(Duration::from_millis(100));
    }

    // What a person set on the release, in its old names, each kind the stream carries as
    // command text or formats (ORD-23: the old names are gone from this build, so the v5
    // reader translates them; old-names-v5.md).
    let release = |args: &[&str]| {
        let mut all = vec!["-S", socket.as_str()];
        all.extend_from_slice(args);
        let out = run(&old, &all);
        assert!(
            out.status.success(),
            "the release's {args:?}: {}",
            String::from_utf8_lossy(&out.stderr)
        );
    };
    // A changed binding, one whose command holds a command, one with a format.
    release(&["bind-key", "-T", "root", "F7", "split-window", "-h"]);
    release(&[
        "bind-key",
        "-T",
        "root",
        "F8",
        "confirm-before",
        "-p",
        "kill?",
        "kill-window",
    ]);
    release(&[
        "bind-key",
        "-T",
        "root",
        "F9",
        "display-message",
        "#{window_name}",
    ]);
    // A template that is no command until it is filled in, naming one the old way: kept as
    // it was, and said.
    release(&[
        "bind-key",
        "-T",
        "root",
        "F11",
        "command-prompt",
        "-p",
        "go",
        "#{?#{==:%%,y},kill-window,}",
    ]);
    // A hook under its old name, an alias, an alias that is no command, a status format,
    // and a user option holding a command (as the at menu's @at-menu does).
    release(&[
        "set-hook",
        "-g",
        "after-split-window",
        "set-option -g @hook-ran yes",
    ]);
    release(&[
        "set-option",
        "-s",
        "command-alias[200]",
        "bridge-split=split-window -d",
    ]);
    release(&[
        "set-option",
        "-s",
        "command-alias[201]",
        "bridge-bad=kill-window {",
    ]);
    release(&[
        "set-option",
        "-g",
        "status-right",
        "#{window_name} #{session_windows}",
    ]);
    release(&[
        "set-option",
        "-g",
        "@bridge-menu",
        "display-message -p \"#{window_id}\"",
    ]);

    let before = text(&run(
        &old,
        &["-S", &socket, "display-message", "-p", "#{pid}"],
    ));
    let program = text(&run(
        &old,
        &[
            "-S",
            &socket,
            "display-message",
            "-p",
            "-t",
            "primary",
            "#{pane_pid}",
        ],
    ));
    let pane = text(&run(
        &old,
        &[
            "-S",
            &socket,
            "display-message",
            "-p",
            "-t",
            "primary",
            "#{pane_id}",
        ],
    ));

    // The release hands the world to this build.
    let up = run(&old, &["-S", &socket, "upgrade-server", exe]);
    assert!(
        up.status.success(),
        "the release's upgrade-server: {}",
        String::from_utf8_lossy(&up.stderr)
    );
    // The release's server exits once this build has said it holds everything:
    // wait on that, never by asking the world, since every client connecting
    // is one more reason for the release to wait for a quiet moment (a client
    // asking every 100 ms kept it "waiting: a client is connecting").
    if !exits_within(before.parse().unwrap(), WAIT) {
        let status = text(&run(
            &old,
            &["-S", &socket, "display-message", "-p", "#{server_upgrade}"],
        ));
        panic!(
            "this build never took the world over (the release's server {before}, its status {status:?})"
        );
    }
    // This build serves the world under its own name for the label.
    let asked = run(exe, &["-L", &label, "message", "show", "-p", "#{pid}"]);
    let now = text(&asked);
    if now.is_empty() || now == before {
        // This build's flight record is <label>-<pid>.rec: whether that process still runs
        // tells "it ended" from "it runs but isn't reachable by the label's name". The world
        // folder is kept for reading; the world's log has each hand-over step (TMUX-292).
        let flight = dir.join("flight");
        let mut records: Vec<(String, String)> = Vec::new();
        for folder in [flight.clone(), flight.join("ended")] {
            if let Ok(entries) = std::fs::read_dir(&folder) {
                for e in entries.flatten() {
                    if e.path().is_file() {
                        let name = e.file_name().to_string_lossy().to_string();
                        let body = std::fs::read_to_string(e.path()).unwrap_or_default();
                        records.push((name, body));
                    }
                }
            }
        }
        let ours = records.iter().find_map(|(name, _)| {
            let pid = name.strip_suffix(".rec")?.rsplit_once('-')?.1;
            if pid == before {
                return None;
            }
            pid.parse::<u32>().ok()
        });
        let state = match ours {
            Some(pid) if !exits_within(pid, Duration::ZERO) => {
                format!("this build ({pid}) is still running")
            }
            Some(pid) => format!("this build ({pid}) has ended"),
            None => "no flight record names this build".to_string(),
        };
        let log = std::fs::read_to_string(dir.join("tmux.log")).unwrap_or_default();
        panic!(
            "this build doesn't serve the world by its label after the release's server              exited: {now:?} (exit {:?}, stderr {:?}); {state}; the world folder {} is kept;              flight records {records:#?}; the world's log:
{log}",
            asked.status.code(),
            String::from_utf8_lossy(&asked.stderr),
            dir.display()
        );
    }
    let path = text(&run(
        exe,
        &["-L", &label, "message", "show", "-p", "#{socket_path}"],
    ));
    assert_ne!(
        path, socket,
        "this build serves under its own name, not the release's"
    );

    // The same session, pane and program, and what the program printed.
    assert_eq!(
        text(&run(
            exe,
            &[
                "-L",
                &label,
                "message",
                "show",
                "-p",
                "-t",
                "primary",
                "#{pane_id}"
            ]
        )),
        pane,
        "the pane is the release's"
    );
    assert_eq!(
        text(&run(
            exe,
            &[
                "-L",
                &label,
                "message",
                "show",
                "-p",
                "-t",
                "primary",
                "#{pane_pid}"
            ]
        )),
        program,
        "the pane's program is the release's"
    );
    assert!(
        running(program.parse().unwrap()),
        "the pane's program outlived the release"
    );
    let shown = text(&run(
        exe,
        &["-L", &label, "pane", "capture", "-p", "-t", "primary"],
    ));
    assert!(
        shown.contains("v5-bridge-marker"),
        "the screen came across: {shown}"
    );
    // The program still takes input in this build.
    let sent = run(
        exe,
        &[
            "-L",
            &label,
            "pane",
            "send-keys",
            "-t",
            "primary",
            "echo after-bridge",
            "Enter",
        ],
    );
    assert!(sent.status.success(), "pane send-keys on this build");
    let deadline = Instant::now() + WAIT;
    loop {
        let shown = text(&run(
            exe,
            &["-L", &label, "pane", "capture", "-p", "-t", "primary"],
        ));
        if shown.matches("after-bridge").count() >= 2 {
            break;
        }
        assert!(
            Instant::now() < deadline,
            "the pane's program never answered: {shown}"
        );
        std::thread::sleep(Duration::from_millis(100));
    }

    // What the release carried in its old names reads as this build names it.
    let now = |args: &[&str]| {
        let mut all = vec!["-L", label.as_str()];
        all.extend_from_slice(args);
        let out = run(exe, &all);
        assert!(
            out.status.success(),
            "this build's {args:?}: {}",
            String::from_utf8_lossy(&out.stderr)
        );
        text(&out)
    };
    let log = || std::fs::read_to_string(dir.join("tmux.log")).unwrap_or_default();
    let key = |k: &str| now(&["key", "list", "-T", "root", k]);
    let f7 = key("F7");
    assert!(f7.contains("pane split -h"), "F7's binding: {f7}");
    let f8 = key("F8");
    assert!(
        f8.contains("command confirm") && f8.contains("tab kill") && !f8.contains("kill-window"),
        "F8's binding, its command's command too: {f8}"
    );
    let f9 = key("F9");
    assert!(
        f9.contains("message show") && f9.contains("#{tab_name}"),
        "F9's binding and its format: {f9}"
    );
    let f11 = key("F11");
    assert!(
        f11.contains("command prompt") && f11.contains("kill-window"),
        "F11's template kept as it was: {f11}"
    );
    let said = log();
    assert!(
        said.lines()
            .any(|l| l.contains("part of a key binding carried over") && l.contains("F11")),
        "the kept template is in the world's log as an error:\n{said}"
    );
    let hook = now(&["hook", "show", "-g", "after-pane-split"]);
    assert!(
        hook.contains("option set -g @hook-ran yes"),
        "the hook, under its new name: {hook}"
    );
    assert_eq!(
        now(&["option", "show", "-sv", "command-alias[200]"]),
        "bridge-split=pane split -d"
    );
    assert_eq!(
        now(&["option", "show", "-sv", "command-alias[201]"]),
        "bridge-bad=kill-window {",
        "an alias that is no command is kept as it was"
    );
    assert!(
        said.lines().any(|l| l.contains("command-alias[201]")),
        "and said in the world's log:\n{said}"
    );
    let status = now(&["option", "show", "-gv", "status-right"]);
    assert_eq!(status, "#{tab_name} #{session_tabs}");
    assert_eq!(
        now(&[
            "message",
            "show",
            "-p",
            "-t",
            "primary",
            "#{T:status-right}"
        ]),
        now(&[
            "message",
            "show",
            "-p",
            "-t",
            "primary",
            "#{tab_name} #{session_tabs}"
        ]),
        "the status format expands"
    );
    let menu = now(&["option", "show", "-gv", "@bridge-menu"]);
    assert!(
        menu.contains("message show") && menu.contains("#{tab_id}"),
        "a user option's command: {menu}"
    );
    // The alias and the hook run: the alias splits, and the split's hook sets its option.
    now(&["bridge-split", "-t", "primary"]);
    assert_eq!(
        now(&["pane", "list", "-t", "primary"]).lines().count(),
        2,
        "the alias split the tab"
    );
    assert_eq!(
        now(&["option", "show", "-gv", "@hook-ran"]),
        "yes",
        "the hook ran"
    );
    let _ = std::fs::remove_dir_all(&dir);
}

/// A process held by a handle taken while it runs, so a pid used again can't be taken for it,
/// and whose end is waited on as the event it is (WaitForSingleObject), never by running
/// tasklist in a loop.
#[cfg(windows)]
struct Held(*mut std::ffi::c_void);

#[cfg(windows)]
#[link(name = "kernel32")]
extern "system" {
    #[link_name = "OpenProcess"]
    fn held_open(access: u32, inherit: i32, pid: u32) -> *mut std::ffi::c_void;
    #[link_name = "WaitForSingleObject"]
    fn held_wait(h: *mut std::ffi::c_void, ms: u32) -> u32;
    #[link_name = "CloseHandle"]
    fn held_close(h: *mut std::ffi::c_void) -> i32;
}

#[cfg(windows)]
impl Held {
    /// The running process pid; panics, saying what, if it isn't running.
    fn running(pid: u32, what: &str) -> Held {
        const SYNCHRONIZE: u32 = 0x0010_0000;
        // SAFETY: a plain Win32 call; the handle is closed on drop.
        let h = unsafe { held_open(SYNCHRONIZE, 0, pid) };
        let held = Held(h);
        assert!(!h.is_null() && held.alive(), "{what} ({pid}) isn't running");
        held
    }
    /// The process pid, or None if there is none (it ended and went already).
    fn open(pid: u32) -> Option<Held> {
        const SYNCHRONIZE: u32 = 0x0010_0000;
        // SAFETY: a plain Win32 call; the handle is closed on drop.
        let h = unsafe { held_open(SYNCHRONIZE, 0, pid) };
        (!h.is_null()).then_some(Held(h))
    }
    fn alive(&self) -> bool {
        // SAFETY: a handle this struct holds. WAIT_TIMEOUT (258): still running.
        unsafe { held_wait(self.0, 0) == 258 }
    }
    /// Whether it ends within WAIT.
    fn ends(&self) -> bool {
        // SAFETY: as above. WAIT_OBJECT_0 (0): it ended.
        unsafe { held_wait(self.0, WAIT.as_millis() as u32) == 0 }
    }
}

#[cfg(windows)]
impl Drop for Held {
    fn drop(&mut self) {
        if !self.0.is_null() {
            // SAFETY: the handle this struct opened.
            unsafe { held_close(self.0) };
        }
    }
}

/// A role's successor and a pane program's successor, each started before an upgrade-server,
/// are alive after the old build has exited, in the job the new build holds: ending each
/// still ends what its first program started. Each job is named for its first program, so
/// the new build took the successor's job by that name only for a process with that start,
/// refused the successor, and the old build's exit closed the job's last handle (TMUX-282:
/// at-claude's host, started as a successor 5 s before the rehearsal's hand-over, died with
/// its claude). The job is now opened, never made, and taken only if it holds the process.
/// Each process is held from before the upgrade and asked directly: tasklist, run in a loop
/// beside a loaded runner's regress, once said a running successor wasn't (TMUX-292: failed
/// once on 6e07c81e, passed on b61a5372 with nothing between on this path).
#[test]
#[cfg(windows)]
fn a_successor_outlives_the_sessions_roles_upgrade() {
    let exe = env!("CARGO_BIN_EXE_ordos-dev");
    assert!(
        common::conpty_beside_build(),
        "upgrade-server needs conpty.dll and OpenConsole.exe beside {exe}"
    );
    let world = World::start("sucup");
    let tool = connect(&world);
    let role_out = world.dir.join("sucrole");
    let pane_out = world.dir.join("sucpane");
    let first = tool
        .role_start(RoleStart {
            program: Some(succession_program(&world.name, &role_out)),
            ..Default::default()
        })
        .expect("start the role");
    let made = tool
        .tab_new(TabNew {
            target: Some(session("primary")),
            detached: true,
            program: Some(succession_program(&world.name, &pane_out)),
            ..Default::default()
        })
        .expect("a window running the helper");
    let pane_id = made.pane.expect("the window's pane").id;
    // Each successor's pid and the child its first program left in the job.
    let mut copies = Vec::new();
    for out in [&role_out, &pane_out] {
        let line = wait_file(out, "first");
        let next: u32 = wait_file(out, "next")
            .trim()
            .split_once(' ')
            .unwrap()
            .0
            .parse()
            .unwrap();
        let child: u32 = line.trim().split(' ').nth(2).unwrap().parse().unwrap();
        copies.push((next, child));
    }
    assert!(gone(first.pid), "the role's first program exited");

    let pid = |w: &World| -> u32 {
        String::from_utf8_lossy(&w.tmux(&["message", "show", "-p", "#{pid}"]).stdout)
            .trim()
            .parse()
            .unwrap()
    };
    let before = pid(&world);
    // Every process the test asks about, held while it runs, before the upgrade.
    let old = Held::running(before, "the old build");
    let held: Vec<(Held, Held)> = ["the role's", "the pane's"]
        .iter()
        .zip(&copies)
        .map(|(what, (next, child))| {
            (
                Held::running(*next, &format!("{what} successor, before the upgrade")),
                Held::running(*child, &format!("{what} job's child, before the upgrade")),
            )
        })
        .collect();
    let up = world.tmux(
        &move_words(&new_build(&world))
            .each_ref()
            .map(|w| w.as_str()),
    );
    assert!(
        up.status.success(),
        "upgrade-server: {}",
        String::from_utf8_lossy(&up.stderr)
    );
    assert!(old.ends(), "the old build exited");
    for (what, (next, child)) in ["the role's", "the pane's"].iter().zip(&held) {
        assert!(next.alive(), "{what} successor outlived the old build");
        assert!(child.alive(), "{what} job outlived the old build");
    }
    let state = tool
        .role_wait(at_language::RoleWait { instance: first.id })
        .expect("wait-role on the new build");
    assert_eq!(
        state.instance.map(|i| i.pid),
        Some(copies[0].0),
        "the new build's record has the successor as the role's process"
    );
    // The new build holds each job: ending its program ends what is in it.
    let _ = std::process::Command::new("taskkill")
        .args(["/PID", &copies[0].0.to_string(), "/F"])
        .output();
    assert!(held[0].1.ends(), "the role's job ended with its successor");
    world.tmux(&["pane", "kill", "-t", &format!("%{pane_id}")]);
    assert!(held[1].0.ends(), "kill-pane ended the pane's successor");
    assert!(held[1].1.ends(), "and its job");
}

/// Run by `move_waits_for_each_new_copy` as a role of a fake build (this test binary copied
/// to `<build>\ordos.exe`, the role its first argument): it connects to its world (named in
/// the world's global environment, which a respawn and a restart keep), which is when it
/// counts as up, says what it is so a pane shows it, and stays. Run from the build named
/// `b`, the roles `crasher` and `bgcrash` print why and exit (3, 4) without connecting.
#[test]
#[ignore]
#[cfg(windows)]
fn move_role_helper() {
    let exe = std::env::current_exe().unwrap();
    if exe.file_name().and_then(|n| n.to_str()) != Some("ordos.exe") {
        return;
    }
    let Some(role) = std::env::args().nth(1) else {
        return;
    };
    let build = exe
        .parent()
        .and_then(|p| p.file_name())
        .map(|n| n.to_string_lossy().to_string())
        .unwrap_or_default();
    // For role wait -e: `threelines` prints three lines and exits 4; `lingers` prints one,
    // then marks that it has (lingers.printed beside its build), and stays until it is ended.
    if role == "threelines" {
        for line in ["one", "two", "three"] {
            println!("threelines {line}");
        }
        std::process::exit(4);
    }
    if role == "lingers" {
        println!("lingers waits");
        std::fs::write(exe.with_file_name("lingers.printed"), "").unwrap();
        std::thread::sleep(Duration::from_secs(300));
        return;
    }
    if build == "b" && (role == "crasher" || role == "bgcrash") {
        println!("{role} can't start: no such thing");
        std::thread::sleep(Duration::from_secs(1));
        std::process::exit(if role == "crasher" { 3 } else { 4 });
    }
    // Run from b, `brief` says so and exits 5 at once, as a command that runs and exits.
    if role == "brief" && build == "b" {
        println!("{role} ran from {build} and ends");
        std::process::exit(5);
    }
    // A copy that never connects: up only for a start that declared itself up once started.
    if role == "quiet" || role == "brief" {
        println!("{role} up from {build}");
        std::thread::sleep(Duration::from_secs(300));
        return;
    }
    // Started by `selfmover` to move it, `nomover` says why it can't and exits 1 without
    // starting a successor, as at-claude's update did in the rehearsal (TMUX-282).
    if role == "nomover" {
        println!("no window that can be updated");
        std::process::exit(1);
    }
    let name = std::env::var("ATT55_MV_WORLD").expect("the world's name");
    // `envshow` puts the ATT55_START its start gave it in @envshow_<build>, then signals
    // envshow-<build>.
    if role == "envshow" {
        let start = std::env::var("ATT55_START").unwrap_or_else(|_| "none".into());
        let tool = Tool::connect(&name).expect("connect");
        tool.option_set(OptionSet {
            global: true,
            name: format!("@envshow_{build}"),
            value: Some(text(&start)),
            ..Default::default()
        })
        .expect("set @envshow_<build>");
        tool.channel_signal(at_language::ChannelSignal {
            channel: format!("envshow-{build}"),
        })
        .expect("signal envshow-<build>");
        println!("{role} up from {build} with {start}");
        std::thread::sleep(Duration::from_secs(300));
        return;
    }
    // `selfmover` moves itself (ordos.toml move = "message"): told Moving, it asks the world
    // to start the new build's `nomover` to move it, as at-claude starts its update, and
    // carries on.
    if role == "selfmover" {
        let tool = Tool::connect(&name).expect("connect");
        let sub = tool
            .subscribe(at_language::Subscribe {
                events: vec![at_language::EventKind::EventMoving as i32],
                ..Default::default()
            })
            .expect("subscribe");
        println!("{role} up from {build}");
        for ev in sub {
            if let Some(at_language::event::Event::Moving(m)) = ev.event {
                let exe = std::path::PathBuf::from(&m.exe);
                let _ = tool.role_start(RoleStart {
                    program: Some(role_program(exe.parent().unwrap(), "nomover")),
                    mover: true,
                    ..Default::default()
                });
            }
        }
        std::thread::sleep(Duration::from_secs(300));
        return;
    }
    // `helpedmover`, from a, moves itself too: told Moving, it first starts a helper through
    // the world, not marked as its mover (`nomover`, which exits 1 at once), waits for the
    // helper's process to end, then starts its successor from the new build (-N) and exits,
    // as a role that starts a program on its way to moving starts one that isn't its move.
    if role == "helpedmover" && build == "a" {
        let tool = Tool::connect(&name).expect("connect");
        let sub = tool
            .subscribe(at_language::Subscribe {
                events: vec![at_language::EventKind::EventMoving as i32],
                ..Default::default()
            })
            .expect("subscribe");
        println!("{role} up from {build}");
        for ev in sub {
            if let Some(at_language::event::Event::Moving(m)) = ev.event {
                let exe = std::path::PathBuf::from(&m.exe);
                let new = exe.parent().unwrap();
                let helper = tool
                    .role_start(RoleStart {
                        program: Some(role_program(new, "nomover")),
                        ..Default::default()
                    })
                    .expect("start the helper");
                // Held only if it hasn't ended already: either way it has ended after this.
                if let Some(held) = Held::open(helper.pid) {
                    assert!(held.ends(), "the helper ended");
                }
                println!("{role} helper ended");
                tool.role_start(RoleStart {
                    program: Some(role_program(new, "helpedmover")),
                    successor: true,
                    ..Default::default()
                })
                .expect("start the successor");
                std::process::exit(0);
            }
        }
        return;
    }
    // From a, `safemover`, `latemover` and `hostmover` move themselves at a moment of their own, as tuimail
    // (when safe) and at-claude's host (at the end of a Claude turn) do: told Moving, each waits
    // until the test puts go-<role> in the world's folder, then moves onto the build b beside
    // a. `safemover` and `latemover` respawn their own pane onto b, as tuimail does. `hostmover` starts its
    // update through the world, marked as its mover (-M), then its own successor from b in its
    // pane (-N), and exits, as at-claude's host does. From b each is the plain role below.
    if (role == "safemover" || role == "latemover" || role == "hostmover") && build == "a" {
        let tool = Tool::connect(&name).expect("connect");
        let sub = tool
            .subscribe(at_language::Subscribe {
                events: vec![at_language::EventKind::EventMoving as i32],
                ..Default::default()
            })
            .expect("subscribe");
        println!("{role} up from {build}");
        let world_dir = exe.parent().unwrap().parent().unwrap().to_path_buf();
        let b = world_dir.join("b");
        for ev in sub {
            let Some(at_language::event::Event::Moving(_)) = ev.event else {
                continue;
            };
            println!("{role} told moving");
            while !world_dir.join(format!("go-{role}")).exists() {
                std::thread::sleep(Duration::from_millis(50));
            }
            let tool = Tool::connect(&name).expect("connect after the world's move");
            if role != "hostmover" {
                let _ = tool.pane_respawn(at_language::PaneRespawn {
                    target: Some(caller()),
                    kill: true,
                    program: Some(role_program(&b, role.as_str())),
                });
                std::thread::sleep(Duration::from_secs(300));
                return;
            }
            tool.role_start(RoleStart {
                program: Some(role_program(&b, "quiet")),
                mover: true,
                ..Default::default()
            })
            .expect("start its update");
            tool.role_start(RoleStart {
                program: Some(role_program(&b, role.as_str())),
                successor: true,
                ..Default::default()
            })
            .expect("start its successor");
            std::process::exit(0);
        }
        return;
    }
    // `deaf` moves itself (it listens for Moving) but never acts on it.
    if role == "deaf" {
        let tool = Tool::connect(&name).expect("connect");
        let _sub = tool
            .subscribe(at_language::Subscribe {
                events: vec![at_language::EventKind::EventMoving as i32],
                ..Default::default()
            })
            .expect("subscribe");
        println!("{role} up from {build}");
        std::thread::sleep(Duration::from_secs(300));
        return;
    }
    // `toldready` is up once it listens (readiness told), as at-claude's window: it subscribes
    // to Moving, then says it is up on the same connection, printing whether the world took
    // that, and prints each Moving it is told.
    if role == "toldready" {
        let tool = Tool::connect(&name).expect("connect");
        let sub = tool
            .subscribe(at_language::Subscribe {
                events: vec![at_language::EventKind::EventMoving as i32],
                ..Default::default()
            })
            .expect("subscribe");
        match tool.role_ready(at_language::RoleReady {}) {
            Ok(_) => println!("{role} ready taken from {build}"),
            Err(e) => println!("{role} ready refused: {e:?}"),
        }
        for ev in sub {
            if let Some(at_language::event::Event::Moving(_)) = ev.event {
                println!("{role} told moving");
            }
        }
        std::thread::sleep(Duration::from_secs(300));
        return;
    }
    // `late` is up once it tells (its start declares told): from a at once, from b only once
    // the test signals late-go. A wait that fails ends it instead, so it never tells early.
    if role == "late" {
        let tool = Tool::connect(&name).expect("connect");
        if build == "b" {
            tool.channel_wait(at_language::ChannelWait {
                channel: "late-go".into(),
            })
            .expect("wait for late-go");
        }
        tool.role_ready(at_language::RoleReady {})
            .expect("tell it is up");
        println!("{role} up from {build}");
        std::thread::sleep(Duration::from_secs(300));
        return;
    }
    // Connected as the world counts it: its first request carries who it is.
    let tool = Tool::connect(&name).expect("connect");
    let _ = tool.query(Query {
        target: Some(caller()),
        fields: vec![known(Field::PaneId)],
    });
    println!("{role} up from {build}");
    std::thread::sleep(Duration::from_secs(300));
}

/// role wait -e (RoleWaitEnded; kb ordos-replicant, how `ordos -L <name> <role>` runs a role
/// inside a replicant): a role that prints three lines and exits 4 is answered ended, exit 4,
/// with all three. One that is up and running is answered only once it has ended, with what
/// it printed: a plain role wait answers it ready at once, so an answer that says ended
/// shows -e waited (if the end came before the ask reached the world, it is answered ended
/// at once, which passes too: that half describes).
#[test]
#[cfg(windows)]
fn role_wait_e_answers_once_the_role_has_ended_with_all_it_printed() {
    let world = World::start("waitend");
    let tool = connect(&world);
    let build = fake_role_build(&world, "e");
    // Started outside panes from the fake build's own file (a role start would run the
    // world's own file, whose words begin with the role's name), as the move's tests do.
    let start = |role: &str| {
        connect(&world)
            .role_start(RoleStart {
                program: Some(role_program(&build, role)),
                ..Default::default()
            })
            .expect("role start")
    };
    let three = start("threelines");
    let state = tool
        .role_wait_ended(at_language::RoleWaitEnded { instance: three.id })
        .expect("role wait -e");
    assert!(state.ended, "answered before it ended: {state:?}");
    assert_eq!(state.exit, 4, "{state:?}");
    for line in ["one", "two", "three"] {
        assert!(
            state.output.contains(&format!("threelines {line}")),
            "its output lacks line {line}: {:?}",
            state.output
        );
    }
    let lingers = start("lingers");
    let ready = tool
        .role_wait(at_language::RoleWait {
            instance: lingers.id,
        })
        .expect("role wait");
    assert!(ready.ready && !ready.ended, "{ready:?}");
    // Ready is not printed: it is ended only once its line is out, so the answer must hold it.
    let deadline = Instant::now() + WAIT;
    while !build.join("lingers.printed").exists() {
        assert!(Instant::now() < deadline, "lingers never printed");
        std::thread::sleep(Duration::from_millis(50));
    }
    std::thread::scope(|s| {
        let waiting = s.spawn(|| {
            connect(&world).role_wait_ended(at_language::RoleWaitEnded {
                instance: lingers.id,
            })
        });
        let killed = std::process::Command::new("taskkill")
            .args(["/f", "/pid", &lingers.pid.to_string()])
            .output()
            .expect("taskkill");
        assert!(killed.status.success(), "ending lingers by its pid");
        let state = waiting.join().unwrap().expect("role wait -e");
        assert!(state.ended, "answered before it ended: {state:?}");
        assert!(state.output.contains("lingers waits"), "{state:?}");
    });
}

/// A fake build: this test binary as `<world>\<name>\ordos.exe`.
#[cfg(windows)]
fn fake_role_build(world: &World, name: &str) -> std::path::PathBuf {
    let dir = world.dir.join(name);
    std::fs::create_dir_all(&dir).unwrap();
    std::fs::copy(std::env::current_exe().unwrap(), dir.join("ordos.exe")).unwrap();
    dir
}

/// The words that run role from build: libtest takes the role as a filter matching nothing.
#[cfg(windows)]
fn role_program(build: &std::path::Path, role: &str) -> Program {
    Program {
        argv: vec![
            build.join("ordos.exe").display().to_string(),
            role.into(),
            "--exact".into(),
            "move_role_helper".into(),
            "--ignored".into(),
            "--nocapture".into(),
        ],
        ..Default::default()
    }
}

/// The pid of pane id's program.
#[cfg(windows)]
fn pane_pid(world: &World, id: u32) -> u32 {
    let out = world.tmux(&[
        "message",
        "show",
        "-p",
        "-t",
        &format!("%{id}"),
        "#{pane_pid}",
    ]);
    String::from_utf8_lossy(&out.stdout).trim().parse().unwrap()
}

/// Until pane id shows text, or WAIT.
#[cfg(windows)]
fn until_shown(world: &World, id: u32, text: &str) {
    let deadline = Instant::now() + WAIT;
    loop {
        let shown = world.tmux(&["pane", "capture", "-p", "-t", &format!("%{id}")]);
        let shown = String::from_utf8_lossy(&shown.stdout).to_string();
        if shown.contains(text) {
            return;
        }
        let state = world.tmux(&[
            "pane",
            "list",
            "-a",
            "-F",
            "#{pane_id} #{pane_pid} #{pane_dead} #{pane_start_command}",
        ]);
        assert!(
            Instant::now() < deadline,
            "pane %{id} never showed {text}: {shown}
{}",
            String::from_utf8_lossy(&state.stdout)
        );
        std::thread::sleep(Duration::from_millis(100));
    }
}

/// The move answers a role moved only once its new copy is up as it declares (here every
/// role connects, `Move.connected`), and failed with its exit and output when it ends first;
/// then its old copy starts again from the old build, which is still the world's (kb
/// ordos-move-moved-means-running; hub reading of ordos.md 5.2), answered `restored`. In a
/// pane and outside panes alike; nothing of a replaced copy is left.
#[test]
#[cfg(windows)]
fn move_waits_for_each_new_copy() {
    let world = World::start("moveup");
    let tool = connect(&world);
    world.tmux(&["environment", "set", "-g", "ATT55_MV_WORLD", &world.name]);
    let a = fake_role_build(&world, "a");
    let b = fake_role_build(&world, "b");
    let mut panes = HashMap::new();
    for role in ["drawer", "crasher"] {
        let made = tool
            .tab_new(TabNew {
                target: Some(session("primary")),
                detached: true,
                program: Some(role_program(&a, role)),
                ..Default::default()
            })
            .expect("a window running the role");
        let id = made.pane.expect("its pane").id;
        until_shown(&world, id, &format!("{role} up from a"));
        panes.insert(role, id);
    }
    let mut bg = HashMap::new();
    for role in ["bg", "bgcrash"] {
        let started = tool
            .role_start(RoleStart {
                program: Some(role_program(&a, role)),
                readiness: at_language::RoleReadiness::Connected as i32,
                ..Default::default()
            })
            .expect("start the background role");
        let up = tool
            .role_wait(at_language::RoleWait {
                instance: started.id,
            })
            .expect("wait-role");
        assert!(up.ready, "{role} up before the move: {up:?}");
        bg.insert(role, started.pid);
    }
    let old: HashMap<&str, u32> = panes
        .iter()
        .map(|(r, id)| (*r, pane_pid(&world, *id)))
        .collect();

    let roles: Vec<String> = ["drawer", "crasher", "bg", "bgcrash"]
        .iter()
        .map(|r| r.to_string())
        .collect();
    let answer = tool
        .ordos_move(at_language::OrdosMove {
            folder: b.display().to_string(),
            changed: roles.clone(),
            connected: roles,
            ..Default::default()
        })
        .expect("the move's answer");
    let of = |role: &str| {
        answer
            .roles
            .iter()
            .find(|r| r.role == role)
            .unwrap_or_else(|| panic!("{role} in the move's answer: {answer:?}"))
            .clone()
    };
    use at_language::{MoveOutcome, RoleRestored};

    let drawer = of("drawer");
    assert_eq!(drawer.outcome(), MoveOutcome::MoveMoved, "{drawer:?}");
    assert!(drawer.new_pid != 0 && running(drawer.new_pid));
    until_shown(&world, panes["drawer"], "drawer up from b");

    let crasher = of("crasher");
    assert_eq!(crasher.outcome(), MoveOutcome::MoveFailed, "{crasher:?}");
    assert_eq!(crasher.exit, 3, "its new copy's exit: {crasher:?}");
    assert!(
        crasher.output.contains("crasher can't start"),
        "what its pane showed: {crasher:?}"
    );
    assert_eq!(
        crasher.restored(),
        RoleRestored::Running,
        "its old copy is up again: {crasher:?}"
    );
    until_shown(&world, panes["crasher"], "crasher up from a");

    let bgm = of("bg");
    assert_eq!(bgm.outcome(), MoveOutcome::MoveMoved, "{bgm:?}");
    assert!(bgm.new_pid != 0 && running(bgm.new_pid));

    let bgcrash = of("bgcrash");
    assert_eq!(bgcrash.outcome(), MoveOutcome::MoveFailed, "{bgcrash:?}");
    assert_eq!(bgcrash.exit, 4, "{bgcrash:?}");
    assert!(
        bgcrash.output.contains("bgcrash can't start"),
        "{bgcrash:?}"
    );
    assert_eq!(bgcrash.restored(), RoleRestored::Running, "{bgcrash:?}");

    // Nothing of a replaced copy is left.
    for (role, pid) in old.iter().chain(bg.iter()) {
        assert!(gone(*pid), "{role}'s old copy ended");
    }
}

/// A pane's program the move restarts keeps the environment it was started with (`new-window
/// -e`, the language's Program.environment), as `split-window -e` and `new-session -e` gave
/// it: tuimail's pane, started with TM_DATA_DIR, was respawned without it, and its new copy and
/// its restored old one both exited 1 (proofs-5's p11 on r2). The sessions role's own move
/// (upgrade-server) carries it with the pane, so a later move still has it. A role that moves
/// itself (tuimail) respawns its own pane with its argv and no environment, which replaced the
/// start environment with an empty one, so on r4 tuimail's new copy and restored old one still
/// exited 1: a respawn keeps the pane's start environment and adds its own -e to it.
#[test]
#[cfg(windows)]
fn a_pane_the_move_restarts_keeps_its_start_environment() {
    let exe = env!("CARGO_BIN_EXE_ordos-dev");
    assert!(
        common::conpty_beside_build(),
        "upgrade-server needs conpty.dll and OpenConsole.exe beside {exe}"
    );
    let world = World::start("moveenv");
    let tool = connect(&world);
    world.tmux(&["environment", "set", "-g", "ATT55_MV_WORLD", &world.name]);
    let a = fake_role_build(&world, "a");
    let b = fake_role_build(&world, "b");
    let shown = |build: &str| {
        tool.channel_wait(at_language::ChannelWait {
            channel: format!("envshow-{build}"),
        })
        .expect("wait for envshow");
        let out = world.tmux(&["option", "show", "-gv", &format!("@envshow_{build}")]);
        String::from_utf8_lossy(&out.stdout).trim().to_string()
    };
    let c = fake_role_build(&world, "c");
    let mut program = role_program(&a, "envshow");
    program.environment = HashMap::from([("ATT55_START".to_string(), "kept".to_string())]);
    let made = tool
        .tab_new(TabNew {
            target: Some(session("primary")),
            detached: true,
            program: Some(program),
            ..Default::default()
        })
        .expect("a window running envshow with ATT55_START");
    let envshow_pane = made.pane.expect("the window's pane").id;
    assert_eq!(shown("a"), "kept", "its start gave it ATT55_START");

    let up = world.tmux(
        &move_words(&new_build(&world))
            .each_ref()
            .map(|w| w.as_str()),
    );
    assert!(
        up.status.success(),
        "upgrade-server: {}",
        String::from_utf8_lossy(&up.stderr)
    );
    let answer = tool
        .ordos_move(at_language::OrdosMove {
            folder: b.display().to_string(),
            changed: vec!["envshow".into()],
            ..Default::default()
        })
        .expect("the move's answer");
    let moved = answer
        .roles
        .iter()
        .find(|r| r.role == "envshow")
        .unwrap_or_else(|| panic!("envshow in the move's answer: {answer:?}"));
    assert_eq!(
        moved.outcome(),
        at_language::MoveOutcome::MoveMoved,
        "{moved:?}"
    );
    assert_eq!(
        shown("b"),
        "kept",
        "the move's new copy was started with the pane's start environment"
    );

    // A role that moves itself respawns its own pane onto the new build with its argv and no
    // environment (RespawnPane, respawn-pane -k: tuimail told Moving, proofs-5's p11 on r4,
    // "no home directory found; set TM_DATA_DIR"): the pane's start environment still goes.
    tool.pane_respawn(at_language::PaneRespawn {
        target: Some(pane(envshow_pane)),
        kill: true,
        program: Some(role_program(&c, "envshow")),
    })
    .expect("envshow respawned onto c with no environment of its own");
    assert_eq!(
        shown("c"),
        "kept",
        "a respawn with no -e was started with the pane's start environment"
    );
}

/// A pane exported from one world into another keeps running when the pane that showed it
/// ends and when the world it came from moves. `replicant show` runs in a pane of your ordos
/// (the shower): the replicant's build exports its pane from there (export-pane), and your
/// ordos adopts it beside the shower (split-window -M); the shower then ends. proofs-5's p11:
/// t1's cmd.exe, shown in the host, exited 1 about a second after the shower ended (r1) and a
/// second after t1's hand-over (r2), while it survived the host's own move (TMUX-300). A plain
/// export and B's upgrade-server didn't reproduce it (114f833d), nor did the shower
/// (a6c7b910), so the worlds stand as they did on r4 (TMUX-301): B's sessions role runs inside
/// a role of A, as a replicant's runs inside its holder, a role of your ordos (so B and its
/// panes' programs are in A's job for that role); after the export A moves (the host moved
/// onto r4B in step 6), then B moves (t1's move in step 7), each by a Move naming the
/// sessions role, as `ordos move` asks. Both worlds log at -v; with ATT55_LOG set their
/// folders, the logs in them, are kept and named on stderr. The pane is asked after each
/// step: alive, its shell runs a tmux that sets @shown alive; dead, its pane-died hook sets
/// @shown died; each then signals shownend.
#[test]
#[cfg(windows)]
fn a_shown_pane_outlives_its_shower_and_the_move_of_the_world_it_came_from() {
    let exe = env!("CARGO_BIN_EXE_ordos-dev");
    assert!(
        common::conpty_beside_build(),
        "upgrade-server needs conpty.dll and OpenConsole.exe beside {exe}"
    );
    let a = World::start_verbose("showa");
    let tool = connect(&a);
    let b = world_in_role(&a, &tool, "showb");
    eprintln!("world A {} in {}", a.name, a.dir.display());
    eprintln!(
        "world B {} in {}, inside a role of A",
        b.name,
        b.dir.display()
    );
    let line = |world: &World, args: &[&str]| {
        let out = world.tmux(args);
        assert!(
            out.status.success(),
            "{args:?} in {}: {}",
            world.name,
            String::from_utf8_lossy(&out.stderr)
        );
        String::from_utf8_lossy(&out.stdout).trim().to_string()
    };

    // B's pane runs cmd.exe, as t1's shown pane did.
    let shown = line(
        &b,
        &["tab", "new", "-d", "-P", "-F", "#{pane_id}", "cmd.exe"],
    );
    let shown_id: u32 = shown.trim_start_matches('%').parse().unwrap();
    until_shown(&b, shown_id, ">");
    let a_pid = line(&a, &["message", "show", "-p", "#{pid}"]);

    // The shower, a pane of A: it exports B's pane and splits itself with it, then ends once
    // told. In a batch file a literal % is doubled; ORDOS_PANE is the shower's own pane.
    let file = b.path("moved-pane");
    let adopted_file = a.dir.join("adopted.txt");
    let script = a.dir.join("shower.cmd");
    let pane_format = "#{pane_id}";
    std::fs::write(
        &script,
        format!(
            "@echo off\r\n\
             \"{exe}\" -L {an} channel wait go\r\n\
             \"{exe}\" -L {bn} pane export -p {a_pid} -t %%{shown_id} \"{file}\"\r\n\
             \"{exe}\" -L {an} pane split -d -t %ORDOS_PANE% -M \"{file}\" -P -F \"{pane_format}\" > \"{adopted}\"\r\n\
             \"{exe}\" -L {an} channel signal shower-did\r\n\
             \"{exe}\" -L {an} channel wait go2\r\n",
            an = a.name,
            bn = b.name,
            adopted = adopted_file.display(),
        ),
    )
    .unwrap();
    let shower = line(
        &a,
        &[
            "tab",
            "new",
            "-d",
            "-P",
            "-F",
            "#{pane_id}",
            "cmd.exe",
            "/c",
            &script.display().to_string(),
        ],
    );
    let shower_pid = pane_pid(&a, shower.trim_start_matches('%').parse().unwrap());
    line(&a, &["channel", "signal", "go"]);
    tool.channel_wait(at_language::ChannelWait {
        channel: "shower-did".into(),
    })
    .expect("wait for the shower's export and split");
    let adopted = std::fs::read_to_string(&adopted_file)
        .expect("the shower wrote the adopted pane")
        .trim()
        .to_string();
    let adopted_id: u32 = adopted.trim_start_matches('%').parse().unwrap();
    let program = pane_pid(&a, adopted_id);
    eprintln!(
        "the shown pane {adopted} in A runs pid {program}; the shower {shower} pid {shower_pid}"
    );
    line(
        &a,
        &[
            "option",
            "set",
            "-p",
            "-t",
            &adopted,
            "remain-on-exit",
            "on",
        ],
    );
    line(
        &a,
        &[
            "hook",
            "set",
            "-p",
            "-t",
            &adopted,
            "pane-died",
            "option set -g @shown died",
        ],
    );
    line(
        &a,
        &[
            "hook",
            "set",
            "-ap",
            "-t",
            &adopted,
            "pane-died",
            "channel signal shownend",
        ],
    );
    line(
        &a,
        &[
            "pane",
            "send-keys",
            "-t",
            &adopted,
            "echo BEFORE_MOVE",
            "Enter",
        ],
    );
    until_shown(&a, adopted_id, "\nBEFORE_MOVE");

    let probe = format!(
        "\"{exe}\" -L {} option set -g @shown alive ; channel signal shownend",
        a.name
    );
    let ask = |step: &str| {
        line(&a, &["option", "set", "-g", "@shown", "unasked"]);
        line(&a, &["pane", "send-keys", "-t", &adopted, &probe, "Enter"]);
        tool.channel_wait(at_language::ChannelWait {
            channel: "shownend".into(),
        })
        .expect("wait for shownend");
        let outcome = line(&a, &["option", "show", "-gv", "@shown"]);
        if outcome == "alive" {
            return;
        }
        let status = a.tmux(&[
            "message",
            "show",
            "-p",
            "-t",
            &adopted,
            "dead #{pane_dead} status #{pane_dead_status}",
        ]);
        let screen = a.tmux(&["pane", "capture", "-p", "-t", &adopted]);
        let mut logs = String::new();
        for world in [&a, &b] {
            for entry in std::fs::read_dir(&world.dir).unwrap() {
                let path = entry.unwrap().path();
                let name = path.file_name().unwrap().to_string_lossy().to_string();
                if !name.ends_with(".log") {
                    continue;
                }
                let text = std::fs::read_to_string(&path).unwrap_or_default();
                for l in text.lines().filter(|l| {
                    l.contains(&program.to_string()) || l.contains(&adopted) || l.contains(&shown)
                }) {
                    logs.push_str(&format!("{name}: {l}\n"));
                }
            }
        }
        panic!(
            "the shown pane {adopted} (pid {program}) {outcome} after {step}: {}\nscreen:\n{}\nlog lines naming it:\n{logs}",
            String::from_utf8_lossy(&status.stdout).trim(),
            String::from_utf8_lossy(&screen.stdout)
        );
    };

    // The shower ends (r1's trigger), then A moves (r4's step 6), then B (step 7).
    line(&a, &["channel", "signal", "go2"]);
    assert!(
        exits_within(shower_pid, WAIT),
        "the shower {shower_pid} never ended"
    );
    ask("the shower ended");
    move_sessions(&a, &tool);
    ask("A's move");
    // On r4 the pane died 7 ms after `replicant run t1 move` began, as t1 started the move
    // role (`ordos -L t1 move`: a RoleStart with role, then RoleWaitEnded), long before
    // t1's hand-over; t1 had started and ended roles before (go-standin, the inner start).
    // So B starts a role that ends, then one more, as ordos -L does. A role is a word the
    // world's own file runs (here tmux.exe, so a command that asks B and exits 0; cmd.exe was
    // no role, so on r12 each start ended at once with "unknown command").
    let tool_b = connect(&b);
    for step in ["a role in B ended", "another role started in B"] {
        let started = tool_b
            .role_start(RoleStart {
                program: Some(Program {
                    argv: vec!["session".into(), "has".into()],
                    working_directory: b.dir.display().to_string(),
                    ..Default::default()
                }),
                role: true,
                ..Default::default()
            })
            .expect("start a role in B");
        let ended = tool_b
            .role_wait_ended(at_language::RoleWaitEnded {
                instance: started.id,
            })
            .expect("the role's end");
        assert_eq!(ended.exit, 0, "the role ran: {ended:?}");
        ask(step);
    }
    // On r4 the shown pane died 7 ms after p11's focus-out let tuimail respawn onto the new
    // build, whose copy exited at once and was restored (item a's fault, gone on r5, where the
    // pane lived): so a pane role of B fails its move and its old copy is restored.
    b.tmux(&["environment", "set", "-g", "ATT55_MV_WORLD", &b.name]);
    let role_a = fake_role_build(&b, "a");
    let role_b = fake_role_build(&b, "b");
    let made = tool_b
        .tab_new(TabNew {
            target: Some(session("primary")),
            detached: true,
            program: Some(role_program(&role_a, "crasher")),
            ..Default::default()
        })
        .expect("crasher in B");
    let crasher_pane = made.pane.expect("its pane").id;
    until_shown(&b, crasher_pane, "crasher up from a");
    // Up only once it connects, as move_waits_for_each_new_copy declares: undeclared, a new
    // copy is up once started, so b's crasher was answered moved before it exited (r14).
    let answer = tool_b
        .ordos_move(at_language::OrdosMove {
            folder: role_b.display().to_string(),
            changed: vec!["crasher".into()],
            connected: vec!["crasher".into()],
            ..Default::default()
        })
        .expect("the move's answer");
    let crasher = answer
        .roles
        .iter()
        .find(|r| r.role == "crasher")
        .unwrap_or_else(|| panic!("crasher in the move's answer: {answer:?}"));
    assert_eq!(
        crasher.outcome(),
        at_language::MoveOutcome::MoveFailed,
        "{crasher:?}"
    );
    assert_eq!(crasher.exit, 3, "its new copy's exit: {crasher:?}");
    assert_eq!(
        crasher.restored(),
        at_language::RoleRestored::Running,
        "{crasher:?}"
    );
    until_shown(&b, crasher_pane, "crasher up from a");
    ask("a pane role's failed move in B and its restore");
    move_sessions(&b, &tool_b);
    ask("B's move");
}

/// A world whose sessions role is started by a role of a: the role's cmd.exe runs a batch
/// file that starts it (its client's CREATE_BREAKAWAY_FROM_JOB is refused, as the role's job
/// allows none, so the server stays in that job), signals `<name>-up` in a, then waits, as a
/// replicant's holder does, on something outside the world (Windows' `waitfor` on a signal
/// nobody sends), so the role lives until a ends it. Not on a's `channel wait`: a command running
/// in a holds a's hand-over (runner-4's r11 hung there). Its server logs at -v in its folder,
/// with World::tmux's isolation.
#[cfg(windows)]
fn world_in_role(a: &World, tool: &Tool, test: &str) -> World {
    let exe = env!("CARGO_BIN_EXE_ordos-dev");
    let name = format!("att55-{test}-{}", std::process::id());
    let world = World {
        dir: std::env::temp_dir().join(&name),
        name,
    };
    std::fs::create_dir_all(&world.dir).unwrap();
    std::fs::write(world.dir.join("tmux.conf"), "").unwrap();
    let script = world.dir.join("start.cmd");
    let held = format!("att55{}{}", test.replace('-', ""), std::process::id());
    std::fs::write(
        &script,
        format!(
            "@echo off\r\n\
             set ORDOS=\r\n\
             set ORDOS_PANE=\r\n\
             set ORDOS_FLIGHT_DIR={flight}\r\n\
             set ORDOS_LOG={log}\r\n\
             set ORDOS_PROGRAMS_CONF={programs}\r\n\
             set ORDOS_PROGRAMS_TABLE=\r\n\
             \"{exe}\" -v -L {bn} -f \"{conf}\" session new -d -s primary -x 80 -y 24\r\n\
             \"{exe}\" -L {an} channel signal {bn}-up\r\n\
             waitfor {held}\r\n",
            flight = world.path("flight"),
            log = world.path("tmux.log"),
            programs = world.path("programs.conf"),
            conf = world.path("tmux.conf"),
            an = a.name,
            bn = world.name,
        ),
    )
    .unwrap();
    tool.role_start(RoleStart {
        program: Some(Program {
            argv: vec!["cmd.exe".into(), "/c".into(), script.display().to_string()],
            working_directory: world.dir.display().to_string(),
            ..Default::default()
        }),
        ..Default::default()
    })
    .expect("start the role that starts the world");
    tool.channel_wait(at_language::ChannelWait {
        channel: format!("{}-up", world.name),
    })
    .expect("wait for the world's start");
    let out = world.tmux(&["session", "has", "-t", "primary"]);
    assert!(
        out.status.success(),
        "the world started inside a role of {}: {}",
        a.name,
        String::from_utf8_lossy(&out.stderr)
    );
    world
}

/// world's sessions role moves onto a new build as `ordos move` asks it (an OrdosMove naming the
/// sessions role), and its old build ends. The old build answers the sessions role pending and
/// hands over once quiet; the OrdosWaitMove, carried with the tool's connection, is answered by the
/// new build with the whole answer, as ordos move waits for it.
#[cfg(windows)]
fn move_sessions(world: &World, tool: &Tool) {
    let old = world.tmux(&["message", "show", "-p", "#{pid}"]);
    let old: u32 = String::from_utf8_lossy(&old.stdout).trim().parse().unwrap();
    let first = tool
        .ordos_move(at_language::OrdosMove {
            folder: common::new_build(world).display().to_string(),
            changed: vec!["sessions".into()],
            ..Default::default()
        })
        .expect("the move's first answer");
    let answer = tool
        .ordos_wait_move(at_language::OrdosWaitMove {
            r#move: first.r#move,
        })
        .expect("the move's whole answer");
    assert!(
        answer
            .roles
            .iter()
            .any(|r| r.role == "sessions" && r.outcome() == at_language::MoveOutcome::MoveMoved),
        "{} moved: {answer:?}",
        world.name
    );
    assert!(
        exits_within(old, WAIT),
        "{}'s old build {old} never ended after its move",
        world.name
    );
}

/// A role may have several starts that declare different readiness (feed's listener is up
/// once it connects, its views once started), so the move judges each copy by its own start:
/// a system window's pane carries its start's (@ordos-readiness, which at-programs.c sets),
/// and that wins over the readiness the move is told for the role. Here the role is told
/// `connected` and its pane's copy never connects, yet it is moved once started.
#[test]
#[cfg(windows)]
fn move_judges_each_copy_by_its_own_start() {
    let world = World::start("perstart");
    let tool = connect(&world);
    world.tmux(&["environment", "set", "-g", "ATT55_MV_WORLD", &world.name]);
    let a = fake_role_build(&world, "a");
    let b = fake_role_build(&world, "b");
    let made = tool
        .tab_new(TabNew {
            target: Some(session("primary")),
            detached: true,
            program: Some(role_program(&a, "quiet")),
            ..Default::default()
        })
        .expect("a window running the role");
    let id = made.pane.expect("its pane").id;
    until_shown(&world, id, "quiet up from a");
    let pane_target = format!("%{id}");
    let out = world.tmux(&[
        "option",
        "set",
        "-p",
        "-t",
        &pane_target,
        "@ordos-readiness",
        "started",
    ]);
    assert!(out.status.success(), "mark the pane's start");
    let answer = tool
        .ordos_move(at_language::OrdosMove {
            folder: b.display().to_string(),
            changed: vec!["quiet".into()],
            connected: vec!["quiet".into()],
            ..Default::default()
        })
        .expect("the move's answer");
    let quiet = answer
        .roles
        .iter()
        .find(|r| r.role == "quiet")
        .unwrap_or_else(|| panic!("quiet in the move's answer: {answer:?}"));
    assert_eq!(
        quiet.outcome(),
        at_language::MoveOutcome::MoveMoved,
        "judged by its own start, not the role's: {quiet:?}"
    );
    until_shown(&world, id, "quiet up from b");
}

/// A copy declared up once started (`started`, the default: a command that runs and exits)
/// is moved as soon as its new copy is launched, with nothing waited for and no clock: one
/// that exits at once is still answered moved, with its pid, and what it printed and its exit
/// are in the role's own log beside the world's (kb ordos-keeps-background-output), not in
/// the move's answer (join-sessions-6, item 1).
#[test]
#[cfg(windows)]
fn move_counts_a_started_copy_up_once_launched() {
    let world = World::start("launched");
    let tool = connect(&world);
    world.tmux(&["environment", "set", "-g", "ATT55_MV_WORLD", &world.name]);
    let a = fake_role_build(&world, "a");
    let b = fake_role_build(&world, "b");
    let started = tool
        .role_start(RoleStart {
            program: Some(role_program(&a, "brief")),
            ..Default::default()
        })
        .expect("start the role, up once started");
    let answer = tool
        .ordos_move(at_language::OrdosMove {
            folder: b.display().to_string(),
            changed: vec!["brief".into()],
            ..Default::default()
        })
        .expect("the move's answer");
    let brief = answer
        .roles
        .iter()
        .find(|r| r.role == "brief")
        .unwrap_or_else(|| panic!("brief in the move's answer: {answer:?}"));
    assert_eq!(
        brief.outcome(),
        at_language::MoveOutcome::MoveMoved,
        "launched is up: {brief:?}"
    );
    assert!(
        brief.new_pid != 0 && brief.new_pid != started.pid,
        "its new copy's pid: {brief:?}"
    );
    assert!(gone(started.pid), "its old copy ended");
    let log = world.dir.join("brief.log");
    let ended = format!("brief, pid {}, exited with status 5", brief.new_pid);
    let deadline = Instant::now() + WAIT;
    loop {
        let text = std::fs::read_to_string(&log).unwrap_or_default();
        if text.contains("brief ran from b and ends") && text.contains(&ended) {
            break;
        }
        assert!(
            Instant::now() < deadline,
            "the role's log lacks the new copy's output and exit ({ended}): {text}"
        );
        std::thread::sleep(Duration::from_millis(100));
    }
}

/// A role holding something a person started is left on its build by the move and answered
/// kept: one started held (RoleStart.held, tmux-throwaway's hold) and one its ordos.toml
/// declares so (Move.kept). Neither copy is touched.
#[test]
#[cfg(windows)]
fn move_keeps_a_role_holding_a_persons() {
    let world = World::start("kept");
    let tool = connect(&world);
    world.tmux(&["environment", "set", "-g", "ATT55_MV_WORLD", &world.name]);
    let a = fake_role_build(&world, "a");
    let b = fake_role_build(&world, "b");
    let mut pids = HashMap::new();
    for (role, held) in [("holder", true), ("declared", false)] {
        let started = tool
            .role_start(RoleStart {
                program: Some(role_program(&a, role)),
                readiness: at_language::RoleReadiness::Connected as i32,
                held,
                ..Default::default()
            })
            .expect("start the role");
        let up = tool
            .role_wait(at_language::RoleWait {
                instance: started.id,
            })
            .expect("wait-role");
        assert!(up.ready, "{role} up before the move: {up:?}");
        pids.insert(role, started.pid);
    }
    let roles: Vec<String> = vec!["holder".into(), "declared".into()];
    let answer = tool
        .ordos_move(at_language::OrdosMove {
            folder: b.display().to_string(),
            changed: roles.clone(),
            connected: roles,
            kept: vec!["declared".into()],
            ..Default::default()
        })
        .expect("the move's answer");
    for role in ["holder", "declared"] {
        let rm = answer
            .roles
            .iter()
            .find(|r| r.role == role)
            .unwrap_or_else(|| panic!("{role} in the move's answer: {answer:?}"));
        assert_eq!(
            rm.outcome(),
            at_language::MoveOutcome::MoveKept,
            "{role}: {rm:?}"
        );
        assert!(running(pids[role]), "{role}'s copy still runs");
    }
}

/// Run by `innermost_world_wins` in a pane: `inner <name>` starts a world of that name from
/// the pane it runs in and stays (the world lives in the pane's job, so the pane must not
/// end); `which` asks which world it is in (`connect_caller`) and prints the answer.
#[test]
#[ignore]
#[cfg(windows)]
fn world_helper() {
    let args: Vec<String> = std::env::args().collect();
    match args.get(1).map(String::as_str) {
        Some("inner") => {
            let inner = World {
                name: args[2].clone(),
                dir: std::env::temp_dir().join(&args[2]),
            };
            std::fs::create_dir_all(&inner.dir).unwrap();
            std::fs::write(inner.dir.join("tmux.conf"), "").unwrap();
            let conf = inner.dir.join("tmux.conf");
            let out = inner.tmux(&[
                "-f",
                conf.to_str().unwrap(),
                "session",
                "new",
                "-d",
                "-s",
                "primary",
            ]);
            println!(
                "inner world started: {} {}",
                out.status,
                String::from_utf8_lossy(&out.stderr)
            );
            // Its world goes with this pane: keep it until the test ends it.
            std::mem::forget(inner);
        }
        Some("which") => match at_language::World::connect_caller() {
            Ok(mine) => println!("mine {} {:?}", mine.name, mine.pane),
            Err(e) => println!("none: {e}"),
        },
        _ => return,
    }
    std::thread::sleep(Duration::from_secs(300));
}

/// Innermost world wins: a throwaway world started from a pane of another world has its
/// sessions role, and so everything it starts, inside that pane's job, so both worlds claim
/// a program in the throwaway world's pane. The tool resolves to the throwaway world's pane
/// (the one started last, connect_caller), not to the outer world or an error.
#[test]
#[cfg(windows)]
fn innermost_world_wins() {
    let outer = World::start("outer");
    let tool = connect(&outer);
    let exe = std::env::current_exe().unwrap().display().to_string();
    let inner = World {
        name: format!("att55-inner-{}", std::process::id()),
        dir: std::env::temp_dir().join(format!("att55-inner-{}", std::process::id())),
    };
    // Its commands run in its folder, which must be there before it is.
    std::fs::create_dir_all(&inner.dir).unwrap();
    tool.tab_new(TabNew {
        target: Some(session("primary")),
        detached: true,
        program: Some(Program {
            argv: vec![
                exe.clone(),
                "inner".into(),
                inner.name.clone(),
                "--exact".into(),
                "world_helper".into(),
                "--ignored".into(),
                "--nocapture".into(),
            ],
            ..Default::default()
        }),
        ..Default::default()
    })
    .expect("a window starting the inner world");
    let deadline = Instant::now() + WAIT;
    while !inner
        .tmux(&["session", "has", "-t", "primary"])
        .status
        .success()
    {
        assert!(Instant::now() < deadline, "the inner world never started");
        std::thread::sleep(Duration::from_millis(100));
    }
    let made = inner.tmux(&[
        "tab",
        "new",
        "-d",
        "-P",
        "-F",
        "#{pane_id}",
        &exe,
        "which",
        "--exact",
        "world_helper",
        "--ignored",
        "--nocapture",
    ]);
    let id: u32 = String::from_utf8_lossy(&made.stdout)
        .trim()
        .trim_start_matches('%')
        .parse()
        .expect("the inner pane's id");
    until_shown(&inner, id, "mine ");
    let shown = inner.tmux(&["pane", "capture", "-p", "-J", "-t", &format!("%{id}")]);
    let shown = String::from_utf8_lossy(&shown.stdout).to_string();
    assert!(
        shown.contains(&format!("mine {} Some({id})", inner.name)),
        "the tool in the inner world's pane resolved elsewhere: {shown}"
    );
}

/// What a pane runs is told by its job (osdep-windows.c): asked once, its name follows the
/// processes that join and leave the pane's job, with no timer re-reading it.
#[test]
#[cfg(windows)]
fn pane_command_follows_its_job() {
    let world = World::start("names");
    let tool = connect(&world);
    let made = tool
        .tab_new(TabNew {
            target: Some(session("primary")),
            detached: true,
            program: Some(Program {
                argv: vec!["cmd.exe".into(), "/q".into(), "/k".into()],
                ..Default::default()
            }),
            ..Default::default()
        })
        .expect("a window running cmd");
    let id = made.pane.expect("its pane").id;
    let command = || {
        let out = world.tmux(&[
            "message",
            "show",
            "-p",
            "-t",
            &format!("%{id}"),
            "#{pane_current_command}",
        ]);
        String::from_utf8_lossy(&out.stdout).trim().to_lowercase()
    };
    let until = |want: &str| {
        let deadline = Instant::now() + WAIT;
        loop {
            let got = command();
            if got == want {
                return;
            }
            assert!(Instant::now() < deadline, "the pane runs {got}, not {want}");
            std::thread::sleep(Duration::from_millis(100));
        }
    };
    until("cmd");
    world.tmux(&[
        "pane",
        "send-keys",
        "-t",
        &format!("%{id}"),
        "ping -n 4 127.0.0.1",
        "Enter",
    ]);
    // It runs about three seconds, then ends by itself.
    until("ping");
    until("cmd");
}

/// Run by `a_windows_app_outlives_its_pane` as a pane's program, standing in for a shell a
/// person types in: it starts a Windows program (charmap) and a long-lived console one
/// (ping) as its children, writes both pids and stays.
#[test]
#[ignore]
#[cfg(windows)]
// Its children are never waited on: they are what the test watches.
#[allow(clippy::zombie_processes)]
fn shell_helper() {
    let Ok(out) = std::env::var("ATT55_APPS_OUT") else {
        return;
    };
    let app = std::process::Command::new("charmap.exe")
        .spawn()
        .expect("charmap");
    let child = std::process::Command::new("ping")
        .args(["-n", "300", "127.0.0.1"])
        .stdout(std::process::Stdio::null())
        .spawn()
        .expect("ping");
    let line = format!("{} {}", app.id(), child.id());
    std::fs::write(format!("{out}.tmp"), line).unwrap();
    std::fs::rename(format!("{out}.tmp"), &out).unwrap();
    std::thread::sleep(Duration::from_secs(300));
}

/// A Windows program started from a pane is handed to Windows (kb
/// ordos-windows-apps-handed-to-windows): the pane's end ends its console children and
/// leaves the Windows program running, and the world's end leaves it running too.
#[test]
#[cfg(windows)]
fn a_windows_app_outlives_its_pane() {
    let world = World::start("apps");
    let tool = connect(&world);
    let out = world.dir.join("apps.out");
    let exe = std::env::current_exe().unwrap().display().to_string();
    let made = tool
        .tab_new(TabNew {
            target: Some(session("primary")),
            detached: true,
            program: Some(Program {
                argv: vec![
                    exe,
                    "--exact".into(),
                    "shell_helper".into(),
                    "--ignored".into(),
                ],
                environment: HashMap::from([(
                    "ATT55_APPS_OUT".to_string(),
                    out.display().to_string(),
                )]),
                ..Default::default()
            }),
            ..Default::default()
        })
        .expect("a window running the helper");
    let id = made.pane.expect("its pane").id;
    let deadline = Instant::now() + WAIT;
    let line = loop {
        if let Ok(line) = std::fs::read_to_string(&out) {
            break line;
        }
        assert!(Instant::now() < deadline, "the helper never wrote");
        std::thread::sleep(Duration::from_millis(100));
    };
    let pids: Vec<u32> = line.split(' ').map(|p| p.parse().unwrap()).collect();
    let (app, child) = (pids[0], pids[1]);
    assert!(running(app) && running(child));
    world.tmux(&["pane", "kill", "-t", &format!("%{id}")]);
    assert!(gone(child), "the pane's console child ended with it");
    assert!(running(app), "the Windows program was handed to Windows");
    world.tmux(&["ordos", "end"]);
    std::thread::sleep(Duration::from_secs(1));
    let still = running(app);
    let _ = std::process::Command::new("taskkill")
        .args(["/PID", &app.to_string(), "/F"])
        .output();
    assert!(still, "the world's end left the Windows program running");
}

/// Run by `a_role_started_from_a_pane_resolves_to_it` at each stage: `starter` (a pane's
/// program) asks the world to start this test as a role; `role` writes the pane its caller
/// target names, starts `child` as its own child and asks for its successor `next`; `child`
/// and `next` each write the pane they resolve to.
#[test]
#[ignore]
#[cfg(windows)]
#[allow(clippy::zombie_processes)]
fn over_helper() {
    let (Ok(name), Ok(out), Ok(stage)) = (
        std::env::var("ATT55_OVER_WORLD"),
        std::env::var("ATT55_OVER_OUT"),
        std::env::var("ATT55_OVER_STAGE"),
    ) else {
        return;
    };
    let tool = Tool::connect(&name).expect("connect");
    let me = |tool: &Tool| match tool.query(Query {
        target: Some(caller()),
        fields: vec![known(Field::PaneId)],
    }) {
        Ok(r) => pane_of(&r, Field::PaneId).to_string(),
        Err(e) => format!("error {e}"),
    };
    let write = |stage: &str, line: String| {
        let path = format!("{out}.{stage}");
        std::fs::write(format!("{path}.tmp"), line).unwrap();
        std::fs::rename(format!("{path}.tmp"), path).unwrap();
    };
    let exe = std::env::current_exe().unwrap().display().to_string();
    let program = |stage: &str| Program {
        argv: vec![
            exe.clone(),
            "--exact".into(),
            "over_helper".into(),
            "--ignored".into(),
        ],
        environment: HashMap::from([
            ("ATT55_OVER_WORLD".to_string(), name.clone()),
            ("ATT55_OVER_OUT".to_string(), out.clone()),
            ("ATT55_OVER_STAGE".to_string(), stage.to_string()),
        ]),
        ..Default::default()
    };
    match stage.as_str() {
        "starter" => {
            tool.role_start(RoleStart {
                program: Some(program("role")),
                ..Default::default()
            })
            .expect("start the role");
            std::thread::sleep(Duration::from_secs(300));
        }
        "role" => {
            write("role", me(&tool));
            std::process::Command::new(&exe)
                .args(["--exact", "over_helper", "--ignored"])
                .env("ATT55_OVER_STAGE", "child")
                .spawn()
                .expect("the role's child");
            // Its successor once the child has answered.
            let child = format!("{out}.child");
            let deadline = Instant::now() + WAIT;
            while std::fs::metadata(&child).is_err() && Instant::now() < deadline {
                std::thread::sleep(Duration::from_millis(50));
            }
            tool.role_start(RoleStart {
                program: Some(program("next")),
                successor: true,
                ..Default::default()
            })
            .expect("start the successor");
        }
        "child" | "next" => {
            write(&stage, me(&tool));
            std::thread::sleep(Duration::from_secs(300));
        }
        _ => {}
    }
}

/// A role a pane's program asks the world to start (at-claude's host, started by its window)
/// is the pane's: it, what it starts and its successor each resolve their caller to that
/// pane, as they did when the window started the host itself.
#[test]
#[cfg(windows)]
fn a_role_started_from_a_pane_resolves_to_it() {
    let world = World::start("over");
    let tool = connect(&world);
    let out = world.dir.join("over");
    let exe = std::env::current_exe().unwrap().display().to_string();
    let made = tool
        .tab_new(TabNew {
            target: Some(session("primary")),
            detached: true,
            program: Some(Program {
                argv: vec![
                    exe,
                    "--exact".into(),
                    "over_helper".into(),
                    "--ignored".into(),
                ],
                environment: HashMap::from([
                    ("ATT55_OVER_WORLD".to_string(), world.name.clone()),
                    ("ATT55_OVER_OUT".to_string(), out.display().to_string()),
                    ("ATT55_OVER_STAGE".to_string(), "starter".to_string()),
                ]),
                ..Default::default()
            }),
            ..Default::default()
        })
        .expect("a window running the starter");
    let id = made.pane.expect("its pane").id.to_string();
    for stage in ["role", "child", "next"] {
        assert_eq!(
            wait_file(&out, stage).trim(),
            id,
            "the {stage} resolves to the pane the role was started from"
        );
    }
}

/// Run by `a_carried_connection_places_what_it_starts`: as `holder` (a pane's program) it
/// connects, asks for its own pane, writes it, waits on `carry-go` on the same connection,
/// then starts `placed` on that connection, which writes the pane its own caller resolves to.
#[test]
#[ignore]
#[cfg(windows)]
fn carried_helper() {
    let (Ok(name), Ok(out), Ok(stage)) = (
        std::env::var("ATT55_CARRY_WORLD"),
        std::env::var("ATT55_CARRY_OUT"),
        std::env::var("ATT55_CARRY_STAGE"),
    ) else {
        return;
    };
    let tool = Tool::connect(&name).expect("connect");
    let me = match tool.query(Query {
        target: Some(caller()),
        fields: vec![known(Field::PaneId)],
    }) {
        Ok(r) => match get(&r, Field::PaneId) {
            Some(value::Value::Pane(p)) => p.id.to_string(),
            other => format!("no pane: {other:?}"),
        },
        Err(e) => format!("error {e}"),
    };
    let path = format!("{out}.{stage}");
    std::fs::write(format!("{path}.tmp"), me).unwrap();
    std::fs::rename(format!("{path}.tmp"), path).unwrap();
    if stage == "holder" {
        tool.channel_wait(at_language::ChannelWait {
            channel: "carry-go".into(),
        })
        .expect("carry-go on the carried connection");
        let exe = std::env::current_exe().unwrap().display().to_string();
        tool.role_start(RoleStart {
            program: Some(Program {
                argv: vec![
                    exe,
                    "--exact".into(),
                    "carried_helper".into(),
                    "--ignored".into(),
                ],
                environment: HashMap::from([
                    ("ATT55_CARRY_WORLD".to_string(), name.clone()),
                    ("ATT55_CARRY_OUT".to_string(), out.clone()),
                    ("ATT55_CARRY_STAGE".to_string(), "placed".to_string()),
                ]),
                ..Default::default()
            }),
            ..Default::default()
        })
        .expect("start placed on the carried connection");
    }
    std::thread::sleep(Duration::from_secs(300));
}

/// A connection upgrade-server carries is the same tool to the new build: a role it starts
/// after the hand-over is placed in its pane, as one it started before would be (the new
/// build had its subscriptions and Waits but not its caller facts, so it placed nothing:
/// join-sessions-6 item 2).
#[test]
#[cfg(windows)]
fn a_carried_connection_places_what_it_starts() {
    let exe = env!("CARGO_BIN_EXE_ordos-dev");
    assert!(
        common::conpty_beside_build(),
        "upgrade-server needs conpty.dll and OpenConsole.exe beside {exe}"
    );
    let world = World::start("carried");
    let tool = connect(&world);
    let out = world.dir.join("carry");
    let me = std::env::current_exe().unwrap().display().to_string();
    let made = tool
        .tab_new(TabNew {
            target: Some(session("primary")),
            detached: true,
            program: Some(Program {
                argv: vec![
                    me,
                    "--exact".into(),
                    "carried_helper".into(),
                    "--ignored".into(),
                ],
                environment: HashMap::from([
                    ("ATT55_CARRY_WORLD".to_string(), world.name.clone()),
                    ("ATT55_CARRY_OUT".to_string(), out.display().to_string()),
                    ("ATT55_CARRY_STAGE".to_string(), "holder".to_string()),
                ]),
                ..Default::default()
            }),
            ..Default::default()
        })
        .expect("a window running the holder");
    let id = made.pane.expect("its pane").id.to_string();
    assert_eq!(wait_file(&out, "holder").trim(), id, "the holder's pane");

    let pid = |w: &World| {
        String::from_utf8_lossy(&w.tmux(&["message", "show", "-p", "#{pid}"]).stdout)
            .trim()
            .to_string()
    };
    let before = pid(&world);
    let up = world.tmux(
        &move_words(&new_build(&world))
            .each_ref()
            .map(|w| w.as_str()),
    );
    assert!(
        up.status.success(),
        "upgrade-server: {}",
        String::from_utf8_lossy(&up.stderr)
    );
    let deadline = Instant::now() + WAIT;
    while pid(&world) == before {
        assert!(Instant::now() < deadline, "the server did not move");
        std::thread::sleep(Duration::from_millis(100));
    }
    tool.channel_signal(at_language::ChannelSignal {
        channel: "carry-go".into(),
    })
    .expect("signal carry-go");
    assert_eq!(
        wait_file(&out, "placed").trim(),
        id,
        "what the carried connection started is placed in its pane"
    );
}

/// The words of a pane or role program run by cmd.
#[cfg(windows)]
fn cmd_program(line: &str) -> Program {
    Program {
        argv: vec!["cmd.exe".into(), "/c".into(), line.into()],
        ..Default::default()
    }
}

/// The world records every process started under a pane or a role from the jobs that hold
/// them (kb ordos-records-processes-per-role): which pane or role each is, its parent, image
/// and command line, when it started and ended and its exit; each job's accounting gives what
/// the pane or role uses; and the record is kept across upgrade-server.
#[test]
#[cfg(windows)]
fn processes_are_recorded_per_pane_and_role() {
    use at_language::{ProcessRecord, RoleProcesses, RoleUsage};

    let exe = env!("CARGO_BIN_EXE_ordos-dev");
    assert!(
        common::conpty_beside_build(),
        "upgrade-server needs conpty.dll and OpenConsole.exe beside {exe}"
    );
    let world = World::start("procs");
    let tool = connect(&world);
    let made = tool
        .tab_new(TabNew {
            target: Some(session("primary")),
            detached: true,
            program: Some(cmd_program("whoami >NUL & ping -n 120 127.0.0.1 >NUL")),
            ..Default::default()
        })
        .expect("a window");
    let id = made.pane.expect("its pane").id;
    let of_pane = |tool: &Tool| {
        tool.role_processes(RoleProcesses {
            pane: Some(id),
            ..Default::default()
        })
        .expect("list-processes")
        .processes
    };
    let image = |r: &ProcessRecord, name: &str| r.image.to_lowercase().ends_with(name);
    let deadline = Instant::now() + WAIT;
    let all = loop {
        let all = of_pane(&tool);
        let ended = all
            .iter()
            .any(|r| image(r, "whoami.exe") && r.exit.is_some());
        let pinging = all.iter().any(|r| image(r, "ping.exe"));
        if ended && pinging {
            break all;
        }
        assert!(Instant::now() < deadline, "never recorded: {all:?}");
        std::thread::sleep(Duration::from_millis(100));
    };
    let cmd = all
        .iter()
        .find(|r| image(r, "cmd.exe"))
        .unwrap_or_else(|| panic!("the pane's program: {all:?}"));
    assert_eq!(cmd.pid, pane_pid(&world, id), "{cmd:?}");
    assert!(cmd.exit.is_none() && cmd.ended == 0, "{cmd:?}");
    let whoami = all.iter().find(|r| image(r, "whoami.exe")).unwrap();
    assert_eq!(whoami.parent, cmd.pid, "{whoami:?}");
    assert_eq!(whoami.exit, Some(0), "{whoami:?}");
    assert_eq!(whoami.pane, Some(id), "{whoami:?}");
    assert_eq!(whoami.owner, cmd.pid, "{whoami:?}");
    assert!(
        whoami.started > 0 && whoami.ended >= whoami.started,
        "{whoami:?}"
    );
    assert!(
        cmd.command_line.contains("whoami"),
        "its command line: {cmd:?}"
    );
    // Which pane a process is, asked by its pid.
    let asked = tool
        .role_processes(RoleProcesses {
            pid: Some(whoami.pid),
            ..Default::default()
        })
        .expect("list-processes -p")
        .processes;
    assert!(asked.iter().any(|r| r.pane == Some(id)), "{asked:?}");

    // A role the world started outside panes: its own record and instance.
    let started = tool
        .role_start(RoleStart {
            program: Some(cmd_program("ping -n 120 127.0.0.1 >NUL")),
            ..Default::default()
        })
        .expect("start a role");
    let deadline = Instant::now() + WAIT;
    let role = loop {
        let all = tool
            .role_processes(RoleProcesses {
                running: true,
                ..Default::default()
            })
            .expect("list-processes -R")
            .processes;
        let me = all.iter().find(|r| r.pid == started.pid);
        let child = all
            .iter()
            .any(|r| r.owner == started.pid && image(r, "ping.exe"));
        if let (Some(me), true) = (me, child) {
            assert_eq!(me.instance, started.id, "{me:?}");
            assert_eq!(me.pane, None, "{me:?}");
            assert!(!me.role.is_empty(), "{me:?}");
            break me.role.clone();
        }
        assert!(
            Instant::now() < deadline,
            "the started role {} and its child among: {all:?}",
            started.pid
        );
        std::thread::sleep(Duration::from_millis(100));
    };
    // Asked by its role, every process under it.
    let of_role = tool
        .role_processes(RoleProcesses {
            role: role.clone(),
            ..Default::default()
        })
        .expect("list-processes -r")
        .processes;
    assert!(
        of_role.iter().any(|r| r.pid == started.pid)
            && of_role
                .iter()
                .any(|r| image(r, "ping.exe") && r.owner == started.pid),
        "{role}: {of_role:?}"
    );

    // What each uses, from its job.
    let usages = tool.role_usage(RoleUsage {}).expect("role-usage").usages;
    let used = usages
        .iter()
        .find(|u| u.pane == Some(id))
        .unwrap_or_else(|| panic!("the pane's use: {usages:?}"));
    assert!(
        used.running >= 2 && used.started >= 3 && used.memory > 0 && used.peak_memory > 0,
        "{used:?}"
    );
    assert!(
        usages
            .iter()
            .any(|u| u.pid == started.pid && u.role == role),
        "the role's use: {usages:?}"
    );

    // Kept across upgrade-server: the ended from the old build, the running read from the jobs.
    let before = pane_pid(&world, id);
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
    let tool = connect(&world);
    let after = of_pane(&tool);
    assert_eq!(pane_pid(&world, id), before);
    assert!(
        after
            .iter()
            .any(|r| r.pid == whoami.pid && r.exit == Some(0) && r.parent == cmd.pid),
        "the ended process after the move: {after:?}"
    );
    assert!(
        after
            .iter()
            .any(|r| r.pid == cmd.pid && r.exit.is_none() && r.command_line.contains("whoami")),
        "the running program after the move: {after:?}"
    );
}

/// A tool's program words reach the program whole: the language quotes each word of a Program
/// for a Windows command line (a pane's words are joined as given), and start-program reads
/// them back before starting it, so a word with a space is not quoted twice.
#[test]
#[cfg(windows)]
fn a_started_programs_words_reach_it_whole() {
    let world = World::start("words");
    let tool = connect(&world);
    let out = world.dir.join("words.out");
    tool.role_start(RoleStart {
        program: Some(Program {
            argv: vec![
                "cmd.exe".into(),
                "/c".into(),
                format!("echo two words>{}", out.display()),
            ],
            ..Default::default()
        }),
        ..Default::default()
    })
    .expect("start-program");
    let deadline = Instant::now() + WAIT;
    let text = loop {
        if let Ok(text) = std::fs::read_to_string(&out) {
            if !text.is_empty() {
                break text;
            }
        }
        assert!(Instant::now() < deadline, "the program never wrote");
        std::thread::sleep(Duration::from_millis(100));
    };
    assert_eq!(text.trim(), "two words");
}

#[cfg(windows)]
#[link(name = "kernel32")]
extern "system" {
    fn GetConsoleWindow() -> isize;
}

/// Run by `a_started_roles_console_child_gets_no_window` as a role the world starts: it says
/// whether it has a console window, then runs itself as a console program would be run (no
/// creation flags, as Go's os/exec and Rust's Command do), which says the same.
#[test]
#[ignore]
#[cfg(windows)]
fn console_helper() {
    let Ok(out) = std::env::var("ATT55_CONSOLE_OUT") else {
        return;
    };
    let window = unsafe { GetConsoleWindow() };
    let me = if std::env::var_os("ATT55_CONSOLE_CHILD").is_some() {
        "child"
    } else {
        "role"
    };
    let mut f = std::fs::OpenOptions::new()
        .create(true)
        .append(true)
        .open(&out)
        .unwrap();
    writeln!(f, "{me} {window}").unwrap();
    drop(f);
    if me == "role" {
        let _ = std::process::Command::new(std::env::current_exe().unwrap())
            .args(["--exact", "console_helper", "--ignored", "--nocapture"])
            .env("ATT55_CONSOLE_CHILD", "1")
            .status();
    }
}

/// A role the world starts outside panes has a console with no window, which a console
/// program it starts shares: none gets a console window of its own to flash over the screen
/// (kb no-popups-why). Started with no console (DETACHED_PROCESS), each did.
#[test]
#[cfg(windows)]
fn a_started_roles_console_child_gets_no_window() {
    let world = World::start("console");
    let tool = connect(&world);
    let out = world.dir.join("console.out");
    world.tmux(&[
        "environment",
        "set",
        "-g",
        "ATT55_CONSOLE_OUT",
        &out.display().to_string(),
    ]);
    tool.role_start(RoleStart {
        program: Some(Program {
            argv: vec![
                std::env::current_exe().unwrap().display().to_string(),
                "--exact".into(),
                "console_helper".into(),
                "--ignored".into(),
                "--nocapture".into(),
            ],
            ..Default::default()
        }),
        ..Default::default()
    })
    .expect("start the role");
    let deadline = Instant::now() + WAIT;
    let text = loop {
        let text = std::fs::read_to_string(&out).unwrap_or_default();
        if text.lines().count() >= 2 {
            break text;
        }
        assert!(
            Instant::now() < deadline,
            "the role and its child said: {text}"
        );
        std::thread::sleep(Duration::from_millis(100));
    };
    assert!(text.lines().any(|l| l == "role 0"), "{text}");
    assert!(
        text.lines().any(|l| l == "child 0"),
        "no console window of its own: {text}"
    );
}

/// Ctrl+C pressed in a pane ends its program, however the world was started: a starter in a
/// new process group (an SSH session's, as this suite's on a build PC) marks Ctrl+C ignored,
/// and the sessions role clears the mark before any pane inherits it.
#[test]
#[cfg(windows)]
fn ctrl_c_in_a_pane_ends_its_program() {
    let world = World::start("ctrlc");
    let tool = connect(&world);
    let made = tool
        .tab_new(TabNew {
            target: Some(session("primary")),
            detached: true,
            program: Some(Program {
                argv: vec!["cmd.exe".into()],
                ..Default::default()
            }),
            ..Default::default()
        })
        .expect("a window running cmd");
    let id = made.pane.expect("its pane").id;
    let target = format!("%{id}");
    until_shown(&world, id, ">");
    world.tmux(&[
        "pane",
        "send-keys",
        "-t",
        &target,
        "ping -n 60 127.0.0.1",
        "Enter",
    ]);
    until_shown(&world, id, "Reply from");
    world.tmux(&["pane", "send-keys", "-t", &target, "C-c"]);
    until_shown(&world, id, "Control-C");
}

/// Only a start meant to come to the front may take the foreground: the window opened in front
/// (raise-window), never one opened behind (-b), a role start-program starts, or the move's
/// restarts. The world's log says each start's decision (front=1 or 0); that Windows then
/// lets that one process, and no other, take the foreground is AllowSetForegroundWindow's.
#[test]
fn only_a_window_opened_in_front_may_take_the_foreground() {
    let world = World::start("front");
    let fronts = || -> Vec<(String, String)> {
        std::fs::read_to_string(world.dir.join("tmux.log"))
            .unwrap_or_default()
            .lines()
            .filter(|l| l.contains(" started role="))
            .map(|l| {
                let field = |name: &str| {
                    l.split(&format!(" {name}="))
                        .nth(1)
                        .and_then(|rest| rest.split(' ').next())
                        .unwrap_or("")
                        .to_string()
                };
                (field("role"), field("front"))
            })
            .collect()
    };
    // This build's file is no window: each window it starts ends before it connects, which
    // answers raise-window (with an error) once the start is logged.
    world.tmux(&["window", "raise", "-b"]);
    world.tmux(&["window", "raise"]);
    let out = world.tmux(&["role", "start", "-R", "--", "-V"]);
    assert!(
        out.status.success(),
        "start-program: {}",
        String::from_utf8_lossy(&out.stderr)
    );
    let deadline = Instant::now() + WAIT;
    while fronts().len() < 3 {
        assert!(Instant::now() < deadline, "three starts: {:?}", fronts());
        std::thread::sleep(Duration::from_millis(50));
    }
    let seen = fronts();
    assert_eq!(seen[0], ("window".to_string(), "0".to_string()), "behind");
    assert_eq!(seen[1], ("window".to_string(), "1".to_string()), "in front");
    assert_eq!(seen[2].1, "0", "a role start-program starts: {seen:?}");
}

/// Move `id`'s answer once no copy of `role` is pending in it: the move answers a role that
/// moves itself pending (ORD-64), and wait-move answers what has come since, asked again until
/// it has come (or WAIT).
#[cfg(windows)]
fn settled(world: &World, id: u64, role: &str) -> at_language::MoveAnswer {
    let deadline = Instant::now() + WAIT;
    loop {
        let answer = connect(world)
            .ordos_wait_move(at_language::OrdosWaitMove { r#move: id })
            .expect("wait-move");
        if answer
            .roles
            .iter()
            .filter(|r| r.role == role)
            .all(|r| r.outcome() != at_language::MoveOutcome::MovePending)
        {
            return answer;
        }
        assert!(
            Instant::now() < deadline,
            "{role} still pending in move {id}: {answer:?}"
        );
        std::thread::sleep(Duration::from_millis(100));
    }
}

/// A role that moves itself (`message`) is told Moving and starts a program through the world,
/// marked as its mover (-M), to move it; when that program ends without starting the role's
/// successor, the move answers the role failed, with that program's exit and output, and its
/// old copy carries on, never having stopped (ordos.md 5.2). In a pane and outside panes
/// alike. Before TMUX-282 nothing
/// watched that program, so the move waited in silence for a successor that never came (the
/// rehearsal from the live release: at-claude's update exited 1 and the move logged nothing
/// for six minutes). While it waits, the world's log says which role and what for. The move
/// itself doesn't wait for such a role (ORD-64): it answers it pending, and the move's whole
/// answer (wait-move) says failed.
#[test]
#[cfg(windows)]
fn move_fails_a_role_whose_mover_ends_without_a_successor() {
    let world = World::start("unmoved");
    let tool = connect(&world);
    world.tmux(&["environment", "set", "-g", "ATT55_MV_WORLD", &world.name]);
    let a = fake_role_build(&world, "a");
    let b = fake_role_build(&world, "b");
    let made = tool
        .tab_new(TabNew {
            target: Some(session("primary")),
            detached: true,
            program: Some(role_program(&a, "selfmover")),
            ..Default::default()
        })
        .expect("a window running the role");
    let pane_id = made.pane.expect("its pane").id;
    until_shown(&world, pane_id, "selfmover up from a");
    let in_pane = pane_pid(&world, pane_id);
    let started = tool
        .role_start(RoleStart {
            program: Some(role_program(&a, "selfmover")),
            readiness: at_language::RoleReadiness::Connected as i32,
            ..Default::default()
        })
        .expect("start the role outside panes");
    let up = tool
        .role_wait(at_language::RoleWait {
            instance: started.id,
        })
        .expect("wait-role");
    assert!(up.ready, "up before the move: {up:?}");

    let (tx, rx) = std::sync::mpsc::channel();
    let name = world.name.clone();
    let folder = b.display().to_string();
    std::thread::spawn(move || {
        let tool = Tool::connect(&name).expect("connect");
        let _ = tx.send(tool.ordos_move(at_language::OrdosMove {
            folder,
            changed: vec!["selfmover".into()],
            message: vec!["selfmover".into()],
            connected: vec!["selfmover".into()],
            ..Default::default()
        }));
    });
    let first = rx
        .recv_timeout(WAIT)
        .expect("the move answered: it waited for a role that moves itself")
        .expect("the move");
    let answer = settled(&world, first.r#move, "selfmover");
    let copies: Vec<_> = answer
        .roles
        .iter()
        .filter(|r| r.role == "selfmover")
        .collect();
    assert_eq!(copies.len(), 2, "both copies answered: {answer:?}");
    for copy in copies {
        assert_eq!(
            copy.outcome(),
            at_language::MoveOutcome::MoveFailed,
            "{copy:?}"
        );
        assert_eq!(copy.exit, 1, "its mover's exit: {copy:?}");
        assert!(
            copy.output.contains("no window that can be updated"),
            "its mover's output: {copy:?}"
        );
        assert_eq!(
            copy.restored(),
            at_language::RoleRestored::Running,
            "its old copy carries on: {copy:?}"
        );
        assert!(running(copy.pid), "its old copy runs: {copy:?}");
    }
    assert_eq!(
        pane_pid(&world, pane_id),
        in_pane,
        "the pane's program is the copy it was"
    );
    let log = std::fs::read_to_string(world.dir.join("tmux.log")).unwrap_or_default();
    assert!(
        log.lines()
            .any(|l| l.contains("move pending") && l.contains("role=selfmover")),
        "the world's log said what the move waited for"
    );
}

/// Only a start a role marks as its mover (`role start -M`, RoleStart.mover) is its move: a
/// role told Moving that starts a helper through the world unmarked, which exits 1, then
/// starts its successor, is moved, and the helper's end fails nothing. Before the mark the
/// move counted everything such a role started, so the helper's end, with no successor yet,
/// answered the role failed with the helper's exit and output.
#[test]
#[cfg(windows)]
fn a_helper_a_moving_role_starts_is_not_its_mover() {
    let world = World::start("helped");
    let tool = connect(&world);
    world.tmux(&["environment", "set", "-g", "ATT55_MV_WORLD", &world.name]);
    let a = fake_role_build(&world, "a");
    let b = fake_role_build(&world, "b");
    let started = tool
        .role_start(RoleStart {
            program: Some(role_program(&a, "helpedmover")),
            readiness: at_language::RoleReadiness::Connected as i32,
            ..Default::default()
        })
        .expect("start the role outside panes");
    let up = tool
        .role_wait(at_language::RoleWait {
            instance: started.id,
        })
        .expect("wait-role");
    assert!(up.ready, "up before the move: {up:?}");

    let answer = tool
        .ordos_move(at_language::OrdosMove {
            folder: b.display().to_string(),
            changed: vec!["helpedmover".into()],
            message: vec!["helpedmover".into()],
            connected: vec!["helpedmover".into()],
            ..Default::default()
        })
        .expect("the move's answer");
    // Answered pending, as a role that moves itself is (ORD-64); its move is in the whole answer.
    let answer = settled(&world, answer.r#move, "helpedmover");
    let copy = answer
        .roles
        .iter()
        .find(|r| r.role == "helpedmover")
        .unwrap_or_else(|| panic!("helpedmover in the move's answer: {answer:?}"));
    assert_eq!(
        copy.outcome(),
        at_language::MoveOutcome::MoveMoved,
        "the helper isn't its move: {copy:?}"
    );
    let log = std::fs::read_to_string(world.dir.join("tmux.log")).unwrap_or_default();
    assert!(
        !log.lines()
            .any(|l| l.contains("move mover ended") && l.contains("nomover")),
        "the move watched the helper as a mover"
    );
}

/// A pane made from one command string that is a role of the world's (`"<a>\ordos.exe" deaf
/// ...`) runs the role as its own process, not through the shell: moved as a role that moves
/// itself, it is told Moving and its pane is not respawned. Before TMUX-292 it went through
/// cmd.exe while the move read the role in it, so Moving went to the shell's pid, which nothing
/// had subscribed with, and the pane was respawned (at-claude's window closed, ending its host
/// and a running turn). The same string with shell syntax in it (`... 2>&1`), a shell line the
/// move must read as the shell's, is not tested: no shell is in the world yet, and one from the
/// PC is a guest no test trusts (kb ordos-shells-not-trusted); it comes back with a world's
/// shell (OO-1).
#[test]
#[cfg(windows)]
fn a_role_in_one_string_is_its_own_process() {
    let world = World::start("onestring");
    world.tmux(&["environment", "set", "-g", "ATT55_MV_WORLD", &world.name]);
    let a = fake_role_build(&world, "a");
    let b = fake_role_build(&world, "b");
    let line = format!(
        "\"{}\" deaf --exact move_role_helper --ignored --nocapture",
        a.join("ordos.exe").display()
    );
    let out = world.tmux(&[
        "tab",
        "new",
        "-d",
        "-P",
        "-F",
        "#{pane_id}",
        "-t",
        "primary",
        &line,
    ]);
    assert!(
        out.status.success(),
        "new-window: {}",
        String::from_utf8_lossy(&out.stderr)
    );
    let direct: u32 = String::from_utf8_lossy(&out.stdout)
        .trim()
        .trim_start_matches('%')
        .parse()
        .expect("the pane's id");
    until_shown(&world, direct, "deaf up from a");
    let direct_pid = pane_pid(&world, direct);

    // The move tells the role in the pane Moving (deaf never acts on it, so the move waits for
    // its successor and says so), and leaves the pane's program as it was.
    let name = world.name.clone();
    let folder = b.display().to_string();
    std::thread::spawn(move || {
        if let Ok(tool) = Tool::connect(&name) {
            let _ = tool.ordos_move(at_language::OrdosMove {
                folder,
                changed: vec!["deaf".into()],
                message: vec!["deaf".into()],
                connected: vec!["deaf".into()],
                ..Default::default()
            });
        }
    });
    let log = || std::fs::read_to_string(world.dir.join("tmux.log")).unwrap_or_default();
    let deadline = Instant::now() + WAIT;
    while !log()
        .lines()
        .any(|l| l.contains("move pending") && l.contains("role=deaf"))
    {
        assert!(
            Instant::now() < deadline,
            "the move never waited on deaf:\n{}",
            log()
        );
        std::thread::sleep(Duration::from_millis(100));
    }
    let pending: Vec<String> = log()
        .lines()
        .filter(|l| l.contains("move pending") && l.contains("role=deaf"))
        .map(String::from)
        .collect();
    assert!(
        pending.iter().all(|l| l.contains("told Moving")),
        "the role was told Moving, not respawned: {pending:#?}"
    );
    assert_eq!(
        pane_pid(&world, direct),
        direct_pid,
        "the plain pane was respawned"
    );

    // The pane's program is the role.
    let roles = String::from_utf8_lossy(&world.tmux(&["role", "list"]).stdout).to_string();
    assert!(
        roles
            .lines()
            .any(|l| l.starts_with(&format!("deaf {direct_pid} "))),
        "the plain pane's program is the role: {roles}"
    );
}

/// A role in a pane made by a plain new-window (no readiness, so no start record), which is
/// up once it listens for Moving (readiness told, as at-claude's window): its role-ready is
/// taken, and the move tells it Moving and leaves its pane alone. Before TMUX-292 the world
/// refused role-ready from a process it kept no start record for ("this process is no role
/// the world started"); at-claude's window took that for "can't listen" and dropped its Moving
/// subscription, so the move respawned it (w17 to C17: every at-claude window's conversation
/// lost).
#[test]
#[cfg(windows)]
fn a_pane_role_with_no_start_record_is_up_when_it_says_so() {
    let world = World::start("toldready");
    world.tmux(&["environment", "set", "-g", "ATT55_MV_WORLD", &world.name]);
    let a = fake_role_build(&world, "a");
    let b = fake_role_build(&world, "b");
    let words = role_program(&a, "toldready").argv;
    let mut args = vec![
        "tab",
        "new",
        "-d",
        "-P",
        "-F",
        "#{pane_id}",
        "-t",
        "primary",
        "--",
    ];
    args.extend(words.iter().map(String::as_str));
    let out = world.tmux(&args);
    assert!(
        out.status.success(),
        "new-window: {}",
        String::from_utf8_lossy(&out.stderr)
    );
    let pane: u32 = String::from_utf8_lossy(&out.stdout)
        .trim()
        .trim_start_matches('%')
        .parse()
        .expect("the pane's id");
    until_shown(&world, pane, "toldready ready ");
    let shown = world.tmux(&["pane", "capture", "-p", "-t", &format!("%{pane}")]);
    let shown = String::from_utf8_lossy(&shown.stdout).to_string();
    assert!(
        shown.contains("toldready ready taken from a"),
        "the world refused the pane's role-ready: {shown}"
    );
    let pid = pane_pid(&world, pane);

    let name = world.name.clone();
    let folder = b.display().to_string();
    std::thread::spawn(move || {
        if let Ok(tool) = Tool::connect(&name) {
            let _ = tool.ordos_move(at_language::OrdosMove {
                folder,
                changed: vec!["toldready".into()],
                message: vec!["toldready".into()],
                told: vec!["toldready".into()],
                ..Default::default()
            });
        }
    });
    until_shown(&world, pane, "toldready told moving");
    assert_eq!(pane_pid(&world, pane), pid, "the pane was respawned");
    let log = std::fs::read_to_string(world.dir.join("tmux.log")).unwrap_or_default();
    assert!(
        log.lines().any(|l| l.contains("move pending")
            && l.contains("role=toldready")
            && l.contains("told Moving")),
        "the move waits on the role it told: {log}"
    );
}

/// A role whose world file is in a folder with a space (C:\Program Files\...) is a role all
/// the same: its pane's words are read as the C runtime splits them, so `role list` lists it by
/// its role, and a move tells it Moving (ORD-68: the quoted path read as several words, so
/// the role wasn't seen and nothing told it).
#[test]
#[cfg(windows)]
fn a_role_in_a_folder_with_a_space_is_listed_and_told_moving() {
    let world = World::start("spaced");
    world.tmux(&["environment", "set", "-g", "ATT55_MV_WORLD", &world.name]);
    let a = fake_role_build(&world, "build a");
    let b = fake_role_build(&world, "build b");
    let words = role_program(&a, "toldready").argv;
    let mut args = vec!["tab", "new", "-d", "-P", "-F", "#{pane_id}", "-t", "primary", "--"];
    args.extend(words.iter().map(String::as_str));
    let out = world.tmux(&args);
    assert!(out.status.success(), "new-window: {}", String::from_utf8_lossy(&out.stderr));
    let pane: u32 = String::from_utf8_lossy(&out.stdout)
        .trim()
        .trim_start_matches('%')
        .parse()
        .expect("the pane's id");
    until_shown(&world, pane, "toldready ready ");

    let listed = world.tmux(&["role", "list"]);
    let listed = String::from_utf8_lossy(&listed.stdout).to_string();
    assert!(
        listed.lines().any(|l| l.starts_with("toldready ") && l.ends_with("(pane)") && l.contains("build a")),
        "role list doesn't list the role from the spaced folder: {listed}"
    );

    let name = world.name.clone();
    let folder = b.display().to_string();
    std::thread::spawn(move || {
        if let Ok(tool) = Tool::connect(&name) {
            let _ = tool.ordos_move(at_language::OrdosMove {
                folder,
                changed: vec!["toldready".into()],
                message: vec!["toldready".into()],
                told: vec!["toldready".into()],
                ..Default::default()
            });
        }
    });
    until_shown(&world, pane, "toldready told moving");
}

/// Two moves in turn tell one role Moving, whose copy then ends, when the world already keeps
/// more than 64 ended starts. Neither move waits for it (ORD-64): each answers it pending. The
/// second takes it over from the first, which answers it failed ("move 2 started before it moved
/// itself") and stops watching it, so no two moves ever wait on one copy; the second answers
/// it failed once it ends, and the world serves on. Before ORD-64 both moves waited on the
/// copy at once, and its record was kept until every watch was told (TMUX-282: it was freed
/// and then read); the 65 ended starts still run the path where a watch told forgets the
/// oldest ended starts.
#[test]
#[cfg(windows)]
fn a_role_ending_under_two_moves_past_the_kept_starts() {
    let world = World::start("twomoves");
    let tool = connect(&world);
    world.tmux(&["environment", "set", "-g", "ATT55_MV_WORLD", &world.name]);
    let a = fake_role_build(&world, "a");
    let b = fake_role_build(&world, "b");
    let deaf = tool
        .role_start(RoleStart {
            program: Some(role_program(&a, "deaf")),
            readiness: at_language::RoleReadiness::Connected as i32,
            ..Default::default()
        })
        .expect("start the role");
    let up = tool
        .role_wait(at_language::RoleWait { instance: deaf.id })
        .expect("wait-role");
    assert!(up.ready, "up before the moves: {up:?}");
    // 65 ended starts, all newer than the role's. Each is up once it connects, which it never
    // does, so wait-role answers only at its end.
    for _ in 0..65 {
        let brief = tool
            .role_start(RoleStart {
                program: Some(role_program(&a, "nomover")),
                readiness: at_language::RoleReadiness::Connected as i32,
                ..Default::default()
            })
            .expect("start one that ends");
        let state = tool
            .role_wait(at_language::RoleWait { instance: brief.id })
            .expect("wait for its end");
        assert!(state.ended, "{state:?}");
    }
    let mut answers = Vec::new();
    for _ in 0..2 {
        let answer = tool
            .ordos_move(at_language::OrdosMove {
                folder: b.display().to_string(),
                changed: vec!["deaf".into()],
                message: vec!["deaf".into()],
                connected: vec!["deaf".into()],
                ..Default::default()
            })
            .expect("the move");
        let copy = answer
            .roles
            .iter()
            .find(|r| r.role == "deaf")
            .unwrap_or_else(|| panic!("deaf in {answer:?}"));
        assert_eq!(
            copy.outcome(),
            at_language::MoveOutcome::MovePending,
            "{copy:?}"
        );
        answers.push(answer);
    }
    let log = || std::fs::read_to_string(world.dir.join("tmux.log")).unwrap_or_default();
    let taken = format!("move {} started before it moved itself", answers[1].r#move);
    assert!(
        log().lines().any(|l| l.contains("move answered")
            && l.contains("role=deaf")
            && l.contains("outcome=failed")
            && l.contains(&taken)),
        "the first move answered deaf failed when the second took it over:\n{}",
        log()
    );
    let _ = std::process::Command::new("taskkill")
        .args(["/PID", &deaf.pid.to_string(), "/F"])
        .output();
    let whole = settled(&world, answers[1].r#move, "deaf");
    let copy = whole
        .roles
        .iter()
        .find(|r| r.role == "deaf")
        .unwrap_or_else(|| panic!("deaf in {whole:?}"));
    assert_eq!(
        copy.outcome(),
        at_language::MoveOutcome::MoveFailed,
        "{copy:?}"
    );
    assert_eq!(copy.pid, deaf.pid, "about the copy that ended: {copy:?}");
    let out = world.tmux(&["message", "show", "-p", "#{pid}"]);
    assert!(out.status.success(), "the world serves on");
}

/// A restarted role is pending until the world is told it is up, however long that takes: no
/// clock fails it (kb timer-where-event-exists; it failed after 30 s), and the world's log
/// says what it waits for and since when. Here the new copy tells only once the test lets it,
/// so the move is still pending when the test looks, and answered moved once it tells.
/// The role's start declares told: the move judges a copy by its start's readiness, not the
/// move's -t (move_judges_each_copy_by_its_own_start), so a start declaring connected made the
/// new copy up at its first request, and the test passed only when it looked first (ORD-48).
#[test]
#[cfg(windows)]
fn move_waits_for_a_role_that_tells_late() {
    let world = World::start("late");
    let tool = connect(&world);
    world.tmux(&["environment", "set", "-g", "ATT55_MV_WORLD", &world.name]);
    let a = fake_role_build(&world, "a");
    let b = fake_role_build(&world, "b");
    let started = tool
        .role_start(RoleStart {
            program: Some(role_program(&a, "late")),
            readiness: at_language::RoleReadiness::Told as i32,
            ..Default::default()
        })
        .expect("start the role");
    let up = tool
        .role_wait(at_language::RoleWait {
            instance: started.id,
        })
        .expect("wait-role");
    assert!(up.ready, "up before the move: {up:?}");

    let (tx, rx) = std::sync::mpsc::channel();
    let name = world.name.clone();
    let folder = b.display().to_string();
    std::thread::spawn(move || {
        let tool = Tool::connect(&name).expect("connect");
        let _ = tx.send(tool.ordos_move(at_language::OrdosMove {
            folder,
            changed: vec!["late".into()],
            told: vec!["late".into()],
            ..Default::default()
        }));
    });
    let deadline = Instant::now() + WAIT;
    loop {
        let log = std::fs::read_to_string(world.dir.join("tmux.log")).unwrap_or_default();
        if log
            .lines()
            .any(|l| l.contains("move pending") && l.contains("role=late"))
        {
            break;
        }
        assert!(Instant::now() < deadline, "the move never said it waits");
        std::thread::sleep(Duration::from_millis(50));
    }
    assert!(rx.try_recv().is_err(), "answered before the role told");
    tool.channel_signal(at_language::ChannelSignal {
        channel: "late-go".into(),
    })
    .expect("let it tell");
    let answer = rx
        .recv_timeout(WAIT)
        .expect("the move's answer")
        .expect("the move");
    let late = answer
        .roles
        .iter()
        .find(|r| r.role == "late")
        .unwrap_or_else(|| panic!("late in {answer:?}"));
    assert_eq!(
        late.outcome(),
        at_language::MoveOutcome::MoveMoved,
        "{late:?}"
    );
}

/// The sessions role moves without waiting for roles that move themselves (ORD-46): on the
/// PCs, tuimail (moving when safe), an at-claude host (at the end of its window's Claude turn)
/// and an `at-claude -restore` pane (which never answered) held the sessions role's move with
/// no clock, so the server was never asked to move and at-update ended `ordos move` at its
/// limit. Here three panes run such roles: `safemover` moves itself only when the test lets it,
/// by respawning its pane; `hostmover` likewise starts its update as its mover and then its
/// successor in its pane; `deaf` never acts on Moving. The first answer has every one of
/// them pending and the sessions role pending; the old build hands over at once and ends,
/// and wait-move then answers the sessions role moved with the three still pending, carried
/// to the new build, whose log says what each waits for. Let go, each of the first two moves
/// itself onto b and the new build answers it moved; `deaf` stays pending, its old copy
/// running, and nothing in the move ever failed it. Then a move that leaves the sessions role
/// alone (a release changing only tuimail, ORD-64) names `latemover`, a fourth such pane, and
/// `deaf`: it answers both pending at once, so `ordos move` returns, the first move answers
/// `deaf` failed as this one takes it over, and once let go `latemover` moves itself and
/// wait-move answers it moved.
#[test]
#[cfg(windows)]
fn the_sessions_role_moves_without_waiting_for_roles_that_move_themselves() {
    use at_language::MoveOutcome;
    let exe = env!("CARGO_BIN_EXE_ordos-dev");
    assert!(
        common::conpty_beside_build(),
        "upgrade-server needs conpty.dll and OpenConsole.exe beside {exe}"
    );
    let world = World::start("nowait");
    let tool = connect(&world);
    world.tmux(&["environment", "set", "-g", "ATT55_MV_WORLD", &world.name]);
    let a = fake_role_build(&world, "a");
    fake_role_build(&world, "b");
    let movers = ["safemover", "hostmover", "deaf"];
    let mut panes = HashMap::new();
    for role in ["safemover", "hostmover", "deaf", "latemover"] {
        let made = tool
            .tab_new(TabNew {
                target: Some(session("primary")),
                detached: true,
                program: Some(role_program(&a, role)),
                ..Default::default()
            })
            .expect("a window running the role");
        let id = made.pane.expect("its pane").id;
        until_shown(&world, id, &format!("{role} up from a"));
        panes.insert(role, id);
    }
    let deaf_pid = pane_pid(&world, panes["deaf"]);
    let old = world.tmux(&["message", "show", "-p", "#{pid}"]);
    let old: u32 = String::from_utf8_lossy(&old.stdout).trim().parse().unwrap();

    let of = |answer: &at_language::MoveAnswer, role: &str| {
        answer
            .roles
            .iter()
            .find(|r| r.role == role)
            .unwrap_or_else(|| panic!("{role} in the move's answer: {answer:?}"))
            .clone()
    };
    // Each ask on its own thread, so one that waits on the roles fails here, not never.
    let ask = |what: &'static str, f: Box<dyn FnOnce() -> at_language::MoveAnswer + Send>| {
        let (tx, rx) = std::sync::mpsc::channel();
        std::thread::spawn(move || {
            let _ = tx.send(f());
        });
        rx.recv_timeout(WAIT)
            .unwrap_or_else(|_| panic!("{what} waited on the roles that move themselves"))
    };
    let name = world.name.clone();
    let folder = common::new_build(&world).display().to_string();
    let message: Vec<String> = movers.iter().map(|r| r.to_string()).collect();
    let mut changed = message.clone();
    changed.push("sessions".into());
    let first = ask(
        "the move's first answer",
        Box::new(move || {
            Tool::connect(&name)
                .expect("connect")
                .ordos_move(at_language::OrdosMove {
                    folder,
                    changed,
                    message: message.clone(),
                    connected: message,
                    ..Default::default()
                })
                .expect("the move")
        }),
    );
    assert_eq!(of(&first, "sessions").outcome(), MoveOutcome::MovePending);
    for role in movers {
        let rm = of(&first, role);
        assert_eq!(rm.outcome(), MoveOutcome::MovePending, "{rm:?}");
        assert!(rm.reason.contains("told Moving"), "{rm:?}");
    }
    let id = first.r#move;
    let name = world.name.clone();
    let wait = move || {
        Tool::connect(&name)
            .expect("connect")
            .ordos_wait_move(at_language::OrdosWaitMove { r#move: id })
            .expect("wait-move")
    };
    let whole = ask("wait-move", Box::new(wait.clone()));
    assert_eq!(
        of(&whole, "sessions").outcome(),
        MoveOutcome::MoveMoved,
        "{whole:?}"
    );
    for role in movers {
        assert_eq!(
            of(&whole, role).outcome(),
            MoveOutcome::MovePending,
            "{whole:?}"
        );
    }
    assert!(exits_within(old, WAIT), "the old build {old} never ended");
    // The new build waits on each: its log says so once it starts taking over.
    let log = std::fs::read_to_string(world.dir.join("tmux.log")).unwrap_or_default();
    let after = log
        .find("upgrade-server takes over")
        .map(|at| &log[at..])
        .unwrap_or_else(|| panic!("the new build never took over:\n{log}"));
    for role in movers {
        assert!(
            after
                .lines()
                .any(|l| l.contains("move pending") && l.contains(&format!("role={role}"))),
            "the new build doesn't wait on {role}:\n{after}"
        );
    }

    // Let go, each moves itself onto b, and the new build answers it moved.
    for role in ["safemover", "hostmover"] {
        std::fs::write(world.dir.join(format!("go-{role}")), "").unwrap();
        until_shown(&world, panes[role], &format!("{role} up from b"));
        let deadline = Instant::now() + WAIT;
        loop {
            let now = ask("wait-move", Box::new(wait.clone()));
            let rm = of(&now, role);
            if rm.outcome() == MoveOutcome::MoveMoved {
                assert!(rm.new_pid != 0 && running(rm.new_pid), "{rm:?}");
                break;
            }
            assert_eq!(rm.outcome(), MoveOutcome::MovePending, "{rm:?}");
            assert!(
                Instant::now() < deadline,
                "{role} never answered moved: {now:?}"
            );
            std::thread::sleep(Duration::from_millis(100));
        }
    }
    // The carried move put safemover's pane back as it was once done with it.
    let out = world.tmux(&[
        "option",
        "show",
        "-pv",
        "-t",
        &format!("%{}", panes["safemover"]),
        "remain-on-exit",
    ]);
    assert_ne!(
        String::from_utf8_lossy(&out.stdout).trim(),
        "on",
        "safemover's pane kept the remain-on-exit its move set"
    );
    let last = ask("wait-move", Box::new(wait));
    assert_eq!(
        of(&last, "deaf").outcome(),
        MoveOutcome::MovePending,
        "{last:?}"
    );
    assert!(running(deaf_pid), "deaf's old copy runs on");
    assert_eq!(
        pane_pid(&world, panes["deaf"]),
        deaf_pid,
        "deaf's pane is as it was"
    );

    // A move that leaves the sessions role alone answers its roles that move themselves pending
    // at once too.
    let name = world.name.clone();
    let folder = world.dir.join("b").display().to_string();
    let second = ask(
        "a move without the sessions role",
        Box::new(move || {
            let roles = vec!["latemover".to_string(), "deaf".to_string()];
            Tool::connect(&name)
                .expect("connect")
                .ordos_move(at_language::OrdosMove {
                    folder,
                    changed: roles.clone(),
                    message: roles.clone(),
                    connected: roles,
                    ..Default::default()
                })
                .expect("the second move")
        }),
    );
    assert!(
        second.roles.iter().all(|r| r.role != "sessions"),
        "{second:?}"
    );
    for role in ["latemover", "deaf"] {
        assert_eq!(
            of(&second, role).outcome(),
            MoveOutcome::MovePending,
            "{second:?}"
        );
    }
    let log = std::fs::read_to_string(world.dir.join("tmux.log")).unwrap_or_default();
    let taken = format!("move {} started before it moved itself", second.r#move);
    assert!(
        log.lines().any(|l| l.contains("move answered")
            && l.contains("role=deaf")
            && l.contains("outcome=failed")
            && l.contains(&taken)),
        "the first move answered deaf failed as the second took it over:\n{log}"
    );
    std::fs::write(world.dir.join("go-latemover"), "").unwrap();
    until_shown(&world, panes["latemover"], "latemover up from b");
    let whole = settled(&world, second.r#move, "latemover");
    let rm = of(&whole, "latemover");
    assert_eq!(rm.outcome(), MoveOutcome::MoveMoved, "{rm:?}");
    assert!(rm.new_pid != 0 && running(rm.new_pid), "{rm:?}");
    assert_eq!(
        of(&whole, "deaf").outcome(),
        MoveOutcome::MovePending,
        "{whole:?}"
    );
    assert!(running(deaf_pid), "deaf's old copy runs on");
}

/// A move sets remain-on-exit on a pane it waits on and puts the pane's own value back when
/// done; one that ends with its build never does. It marks the pane (@ordos-move-remain), and
/// the build that takes over puts back each marked pane no move it carries holds (ORD-64).
/// Here a move leaves `deaf` pending (it never acts on Moving), then the sessions role is moved
/// with upgrade-server directly, not by the move: the new build puts `deaf`'s pane back.
/// This build has no upgrade-server (the sessions role moves only as `ordos move` names it), so
/// the old build is the C's with ORD-64 (ATT55_C_ORDOS names its ordos.exe, run from its own
/// build or install folder) and this build takes over from it: what the C marked, the Rust puts
/// back. Run by hand (never in CI: it needs that build).
#[test]
#[ignore]
#[cfg(windows)]
fn a_hand_over_puts_back_the_remain_on_exit_a_move_left_set() {
    let exe = env!("CARGO_BIN_EXE_ordos-dev");
    assert!(
        common::conpty_beside_build(),
        "upgrade-server needs conpty.dll and OpenConsole.exe beside {exe}"
    );
    let c = std::path::PathBuf::from(
        std::env::var_os("ATT55_C_ORDOS")
            .expect("ATT55_C_ORDOS names a C build's ordos.exe with ORD-64 (v0.1.14)"),
    );
    let world = World::start_from("putback", &c);
    let tool = connect(&world);
    world
        .command_of(&c, &["environment", "set", "-g", "ATT55_MV_WORLD", &world.name])
        .output()
        .expect("the C build");
    let a = fake_role_build(&world, "a");
    let b = fake_role_build(&world, "b");
    let made = tool
        .tab_new(TabNew {
            target: Some(session("primary")),
            detached: true,
            program: Some(role_program(&a, "deaf")),
            ..Default::default()
        })
        .expect("a window running deaf");
    let pane = made.pane.expect("its pane").id;
    until_shown(&world, pane, "deaf up from a");
    // Asked of each build with its own command line.
    let remain_of = |exe: &std::path::Path| {
        let out = world
            .command_of(
                exe,
                &[
                    "option",
                    "show",
                    "-pv",
                    "-t",
                    &format!("%{pane}"),
                    "remain-on-exit",
                ],
            )
            .output()
            .expect("option show");
        String::from_utf8_lossy(&out.stdout).trim().to_string()
    };
    let remain = || remain_of(std::path::Path::new(exe));
    assert_ne!(remain_of(&c), "on", "deaf's pane before the move");
    let answer = tool
        .ordos_move(at_language::OrdosMove {
            folder: b.display().to_string(),
            changed: vec!["deaf".into()],
            message: vec!["deaf".into()],
            connected: vec!["deaf".into()],
            ..Default::default()
        })
        .expect("the move");
    assert!(
        answer
            .roles
            .iter()
            .any(|r| r.role == "deaf" && r.outcome() == at_language::MoveOutcome::MovePending),
        "{answer:?}"
    );
    assert_eq!(remain_of(&c), "on", "the move holds deaf's pane");

    let old = world
        .command_of(&c, &["message", "show", "-p", "#{pid}"])
        .output()
        .expect("the C build");
    let old: u32 = String::from_utf8_lossy(&old.stdout).trim().parse().unwrap();
    let new = common::new_build(&world);
    let up = world
        .command_of(
            &c,
            &["upgrade-server", &new.join("ordos.exe").display().to_string()],
        )
        .output()
        .expect("the C build's upgrade-server");
    assert!(
        up.status.success(),
        "upgrade-server: {}",
        String::from_utf8_lossy(&up.stderr)
    );
    assert!(exits_within(old, WAIT), "the old build never handed over");
    let deadline = Instant::now() + WAIT;
    while remain() == "on" {
        assert!(
            Instant::now() < deadline,
            "the new build left deaf's pane as the move set it"
        );
        std::thread::sleep(Duration::from_millis(100));
    }
    let log = std::fs::read_to_string(world.dir.join("tmux.log")).unwrap_or_default();
    assert!(
        log.lines()
            .any(|l| l.contains("move put back") && l.contains(&format!("pane={pane}"))),
        "the new build said what it put back:\n{log}"
    );
}

/// Run by `an_old_builds_stacked_moves_end_with_a_straight_hand_over` as an `ordos move` that
/// at-update ends at its limit: it asks the world in ATT55_STACK_WORLD to move its sessions
/// role and `safemover` onto ATT55_STACK_BUILD, and waits for an answer the old build never
/// gives while `safemover` hasn't moved.
#[test]
#[ignore]
#[cfg(windows)]
fn stacked_move_helper() {
    let (Ok(world), Ok(build)) = (
        std::env::var("ATT55_STACK_WORLD"),
        std::env::var("ATT55_STACK_BUILD"),
    ) else {
        return;
    };
    let tool = Tool::connect(&world).expect("connect");
    let _ = tool.ordos_move(at_language::OrdosMove {
        folder: build,
        changed: vec!["sessions".into(), "safemover".into()],
        message: vec!["safemover".into()],
        connected: vec!["safemover".into()],
        ..Default::default()
    });
}

/// A world whose sessions role is a build from before ORD-64 (an installed release, run from
/// its own folder: ATT55_OLD_ORDOS names its ordos.exe), holding two moves at once, each
/// waiting on `safemover` with no clock, as nelsonpc, upstairspc, nelsonlaptop and treadmill
/// held one per release on 2026-12-06 (their `ordos move` ended by at-update): the new build's
/// `ordos move` finds that build's record names no conductor, and asks its sessions role to
/// hand itself straight to the new build with that build's own `upgrade-server`, as
/// src/moving.rs does. The old build takes the request but waits: the stacked moves' own
/// requests, from tools that have gone, still run. Each ends once its role answers it, one
/// pane program each (safemover moving itself, then its pane started again), and once both
/// have, the old build hands over.
/// Run by hand on a PC with that release installed (never in CI: it needs the release).
#[test]
#[ignore]
#[cfg(windows)]
fn an_old_builds_stacked_moves_end_with_a_straight_hand_over() {
    let old = std::path::PathBuf::from(
        std::env::var_os("ATT55_OLD_ORDOS")
            .expect("ATT55_OLD_ORDOS names an installed ordos.exe from before ORD-64"),
    );
    let exe = env!("CARGO_BIN_EXE_ordos-dev");
    assert!(
        common::conpty_beside_build(),
        "upgrade-server needs conpty.dll and OpenConsole.exe beside {exe}"
    );
    // Its record names no conductor, which is what `ordos move` reads.
    let record = std::process::Command::new(&old)
        .args(["version", "--record"])
        .output()
        .expect("the old build's record");
    let record = String::from_utf8_lossy(&record.stdout).to_string();
    assert!(record.contains("\"roles\""), "a record: {record}");
    assert!(
        !record.contains("\"conductor\""),
        "the old build names a conductor"
    );

    let world = World::start_from("oldstack", &old);
    let tool = connect(&world);
    let a = fake_role_build(&world, "a");
    let b = fake_role_build(&world, "b");
    let new = common::new_build(&world);
    // Its world named in its start environment, which its respawn onto b keeps: the old
    // build's command line may not be this one's, so nothing here asks it but the language.
    let mut program = role_program(&a, "safemover");
    program.environment = HashMap::from([("ATT55_MV_WORLD".to_string(), world.name.clone())]);
    let made = tool
        .tab_new(TabNew {
            target: Some(session("primary")),
            detached: true,
            program: Some(program),
            ..Default::default()
        })
        .expect("a window running safemover");
    let pane = made.pane.expect("its pane").id;
    until_shown(&world, pane, "safemover up from a");
    // Asked in the language, which `ordos move` speaks to the old build too.
    let server = |what: &str| {
        let record = connect(&world)
            .query(Query {
                target: Some(session("primary")),
                fields: vec![known(Field::Pid)],
            })
            .unwrap_or_else(|e| panic!("{what}'s pid: {e:?}"));
        match get(&record, Field::Pid) {
            Some(at_language::value::Value::Number(n)) => n as u32,
            other => panic!("{what}'s pid is {other:?}"),
        }
    };
    let old_pid = server("the old build");

    // Two moves, each its own `ordos move`, each left waiting on safemover, then ended.
    let log = || std::fs::read_to_string(world.dir.join("tmux.log")).unwrap_or_default();
    let mut movers = Vec::new();
    for n in 1..=2 {
        movers.push(
            std::process::Command::new(std::env::current_exe().unwrap())
                .args(["--exact", "stacked_move_helper", "--ignored"])
                .env("ATT55_STACK_WORLD", &world.name)
                .env("ATT55_STACK_BUILD", new.display().to_string())
                .stdout(std::process::Stdio::null())
                .spawn()
                .expect("an ordos move"),
        );
        let deadline = Instant::now() + WAIT;
        while log()
            .lines()
            .filter(|l| l.contains("move pending") && l.contains("role=safemover"))
            .count()
            < n
        {
            assert!(
                Instant::now() < deadline,
                "move {n} never waited on safemover:\n{}",
                log()
            );
            std::thread::sleep(Duration::from_millis(100));
        }
    }
    for mut m in movers {
        let _ = m.kill();
        let _ = m.wait();
    }

    // The new build's `ordos move` hands the old build's sessions role straight to it.
    let out = world
        .command_of(
            &old,
            &[
                "upgrade-server",
                &new.join("ordos.exe").display().to_string(),
            ],
        )
        .output()
        .expect("the old build's upgrade-server");
    assert!(
        out.status.success(),
        "upgrade-server: {}",
        String::from_utf8_lossy(&out.stderr)
    );
    // The old build takes the request but doesn't hand over: the stacked moves' own
    // requests, whose `ordos move` has ended, still run, and it waits for them.
    let deadline = Instant::now() + WAIT;
    while !log().lines().any(|l| {
        l.contains("upgrade-server waits")
            && l.contains("a request from a tool that has gone is running")
    }) {
        assert!(
            Instant::now() < deadline,
            "the old build never said what its hand-over waits for:\n{}",
            log()
        );
        std::thread::sleep(Duration::from_millis(100));
    }
    assert!(
        running(old_pid),
        "the old build handed over with its moves running"
    );

    // Each stacked move ends once its role answers it, one pane program each: safemover moves
    // itself onto b, which answers the first move; the old build still waits on the second.
    std::fs::write(world.dir.join("go-safemover"), "").unwrap();
    until_shown(&world, pane, "safemover up from b");
    let deadline = Instant::now() + WAIT;
    while log()
        .lines()
        .filter(|l| l.contains("move answered") && l.contains("role=safemover"))
        .count()
        < 1
    {
        assert!(
            Instant::now() < deadline,
            "the first move never answered safemover"
        );
        std::thread::sleep(Duration::from_millis(100));
    }
    assert!(
        running(old_pid),
        "the old build handed over with its second move running"
    );
    // The pane's next program answers the second: its role started again, as it is.
    let mut program = role_program(&b, "safemover");
    program.environment = HashMap::from([("ATT55_MV_WORLD".to_string(), world.name.clone())]);
    tool.pane_respawn(at_language::PaneRespawn {
        target: Some(common::pane(pane)),
        kill: true,
        program: Some(program),
    })
    .expect("safemover's pane started again");
    assert!(
        exits_within(old_pid, WAIT),
        "the old build never handed over once its moves had answered:\n{}",
        log()
    );
    let new_pid = server("the new build");
    assert_ne!(new_pid, old_pid);
    println!(
        "safemover's pane's remain-on-exit after the hand-over: {}",
        String::from_utf8_lossy(
            &world
                .tmux(&[
                    "option",
                    "show",
                    "-pv",
                    "-t",
                    &format!("%{pane}"),
                    "remain-on-exit"
                ])
                .stdout
        )
        .trim()
    );
}

/// Records the stream a C build with ORD-64 writes when its sessions role moves while a role
/// that moves itself is pending, for the move's unit test of the cross-build read
/// (rust/move/tests/data, `a_c_version_2_move_part_is_taken_over`). The world runs on the C
/// build ATT55_C_ORDOS names (v0.1.14, run from its own build or install folder); `deaf`, a
/// pane role that never acts on Moving, is told Moving; the move's new build is the move's
/// stand-in (ATT55_MOVE_PROOF names move-proof.exe, rust/move/examples), which keeps the
/// stream it was handed (`state.bin` beside it) and doesn't take over, so the C carries on: it
/// answers the sessions role failed and `deaf` still pending. The stream is copied to
/// ATT55_RECORD_OUT. Run by hand (never in CI: it needs that build).
#[test]
#[ignore]
#[cfg(windows)]
fn record_a_c_move_part_with_a_role_that_moves_itself() {
    use at_language::MoveOutcome;
    let env = |name: &str| {
        std::path::PathBuf::from(std::env::var_os(name).unwrap_or_else(|| panic!("{name} is needed")))
    };
    let (c, proof, out) = (env("ATT55_C_ORDOS"), env("ATT55_MOVE_PROOF"), env("ATT55_RECORD_OUT"));
    let world = World::start_from("record", &c);
    let tool = connect(&world);
    world
        .command_of(&c, &["environment", "set", "-g", "ATT55_MV_WORLD", &world.name])
        .output()
        .expect("the C build");
    let a = fake_role_build(&world, "a");
    let made = tool
        .tab_new(TabNew {
            target: Some(session("primary")),
            detached: true,
            program: Some(role_program(&a, "deaf")),
            ..Default::default()
        })
        .expect("a window running deaf");
    let pane = made.pane.expect("its pane").id;
    let deadline = Instant::now() + WAIT;
    loop {
        let shown = world
            .command_of(&c, &["pane", "capture", "-p", "-t", &format!("%{pane}")])
            .output()
            .expect("the C build");
        if String::from_utf8_lossy(&shown.stdout).contains("deaf up from a") {
            break;
        }
        assert!(Instant::now() < deadline, "deaf never came up");
        std::thread::sleep(Duration::from_millis(100));
    }
    let probe = world.dir.join("probe");
    std::fs::create_dir_all(&probe).unwrap();
    std::fs::copy(&proof, probe.join("ordos.exe")).unwrap();
    let first = tool
        .ordos_move(at_language::OrdosMove {
            folder: probe.display().to_string(),
            changed: vec!["sessions".into(), "deaf".into()],
            message: vec!["deaf".into()],
            connected: vec!["deaf".into()],
            ..Default::default()
        })
        .expect("the move");
    let of = |m: &at_language::MoveAnswer, role: &str| {
        m.roles
            .iter()
            .find(|r| r.role == role)
            .unwrap_or_else(|| panic!("{role} in {m:?}"))
            .outcome()
    };
    assert_eq!(of(&first, "deaf"), MoveOutcome::MovePending, "{first:?}");
    assert_eq!(of(&first, "sessions"), MoveOutcome::MovePending, "{first:?}");
    let state = probe.join("state.bin");
    let deadline = Instant::now() + WAIT;
    while !state.exists() {
        assert!(Instant::now() < deadline, "the stand-in was never handed the stream");
        std::thread::sleep(Duration::from_millis(100));
    }
    // The stand-in refused: the C answers the sessions role failed, deaf still pending.
    let whole = connect(&world)
        .ordos_wait_move(at_language::OrdosWaitMove { r#move: first.r#move })
        .expect("wait-move");
    assert_eq!(of(&whole, "sessions"), MoveOutcome::MoveFailed, "{whole:?}");
    assert_eq!(of(&whole, "deaf"), MoveOutcome::MovePending, "{whole:?}");
    std::thread::sleep(Duration::from_millis(500));
    std::fs::copy(&state, &out).expect("the stream copied out");
    println!(
        "recorded {} bytes; the stand-in read: {}",
        std::fs::metadata(&out).unwrap().len(),
        std::fs::read_to_string(probe.join("read.txt")).unwrap_or_default()
    );
    world.command_of(&c, &["ordos", "end"]).output().ok();
}

/// A sessions role starts whatever TEMP is: libevent's socketpair on Windows makes a pair of
/// Unix sockets at a file in TEMP, whose path must fit sun_path (108 bytes), and now takes the
/// loopback pair when it doesn't (dep/libevent evutil.c). Before, the server and the client
/// ended at start ("evsig_init_: socketpair"), as a replicant's sessions role did under its own
/// TEMP, <state>/<name>/home/Temp (proofs-5's p7b on r2, exit 1).
#[cfg(windows)]
#[test]
fn a_server_starts_under_a_temp_longer_than_a_unix_socket_path() {
    let name = format!("att55-longtemp-{}", std::process::id());
    let dir = std::env::temp_dir().join(&name);
    let mut temp = dir.clone();
    while temp.display().to_string().len() <= 140 {
        temp = temp.join("a-folder-for-a-long-temp-path");
    }
    std::fs::create_dir_all(&temp).unwrap();
    let conf = dir.join("tmux.conf");
    std::fs::write(&conf, "").unwrap();
    let slashed = |p: std::path::PathBuf| p.display().to_string().replace(char::from(b'\\'), "/");
    let tmux = |args: &[&str]| {
        std::process::Command::new(env!("CARGO_BIN_EXE_ordos-dev"))
            .current_dir(&dir)
            .arg("-L")
            .arg(&name)
            .args(args)
            .env_remove("ORDOS")
            .env("TEMP", &temp)
            .env("TMP", &temp)
            .env("ORDOS_FLIGHT_DIR", slashed(dir.join("flight")))
            .env("ORDOS_LOG", slashed(dir.join("tmux.log")))
            .env("ORDOS_PROGRAMS_CONF", slashed(dir.join("programs.conf")))
            .env_remove("ORDOS_PROGRAMS_TABLE")
            .output()
            .expect("the tmux binary")
    };
    let started = tmux(&[
        "-f",
        &slashed(conf.clone()),
        "session",
        "new",
        "-d",
        "-s",
        "primary",
    ]);
    let listed = tmux(&["session", "list", "-F", "#{session_name}"]);
    let _ = tmux(&["ordos", "end"]);
    let _ = std::fs::remove_dir_all(&dir);
    assert!(
        started.status.success(),
        "session new under a {}-character TEMP: {}",
        temp.display().to_string().len(),
        String::from_utf8_lossy(&started.stderr)
    );
    assert!(
        String::from_utf8_lossy(&listed.stdout).contains("primary"),
        "session list: {} {}",
        String::from_utf8_lossy(&listed.stdout),
        String::from_utf8_lossy(&listed.stderr)
    );
}
