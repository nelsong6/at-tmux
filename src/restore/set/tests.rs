//! session-set.c's behaviour that doesn't need a running server: the files' format, both ways
//! and across versions, the programs a pane comes back with, and the typed requests a restore
//! and a reopen make.

use super::*;

fn s(v: &[&str]) -> Vec<String> {
    v.iter().map(|x| x.to_string()).collect()
}

#[test]
fn fields_escape_and_split_back() {
    let mut out = String::new();
    field(&mut out, Some("a\tb\nc\rd\\e"));
    field(&mut out, None);
    field(&mut out, Some("plain"));
    assert_eq!(out, "\ta\\tb\\nc\\rd\\\\e\t\tplain");
    assert_eq!(split(&out[1..]), s(&["a\tb\nc\rd\\e", "", "plain"]));
    // A backslash before anything else is that thing; a trailing one is kept.
    assert_eq!(unfield("x\\qy\\"), "xqy\\");
}

#[test]
fn strtoll_reads_leading_digits() {
    assert_eq!(strtoll("12ab"), 12);
    assert_eq!(strtoll(" -3"), -3);
    assert_eq!(strtoll("x"), 0);
    assert_eq!(strtoll(""), 0);
}

/// win32-background-restore.sh's version 2 snapshot.
const V2: &str = "tmux-session-set 2\nstart\t1\npid\t1\nseen\t1\nclosed\t0\nrestoring\t0\nattached\tv2\nsocket\tv2\nwindow\t1\t60\t20\tv2\tC:/\t1\t0\tone\tLAYOUT\t0\t@x-window=1\tC:/\t\t\t\n";

#[test]
fn reads_a_version_2_snapshot_as_today() {
    let snap = parse_snap(V2).unwrap();
    assert_eq!(snap.start, 1);
    assert_eq!(snap.attached, "v2");
    assert_eq!(snap.socket, "v2");
    assert_eq!(snap.windows.len(), 1);
    let w = &snap.windows[0];
    assert_eq!(w.len(), WINDOW_PANES + PANE_FIELDS);
    assert_eq!(w[WINDOW_MARKS], "@x-window=1");
    assert_eq!(w[WINDOW_EFFECT], "");
    assert_eq!(w[WINDOW_PANES], "C:/");
}

#[test]
fn reads_a_version_1_snapshot_with_three_fields_a_pane() {
    let text = "tmux-session-set 1\r\nstart\t5\r\nwindow\t0\t80\t24\tmain\t/h\t1\t1\tsh\tL\t0\t/a\tid1\tclaude\t/b\t\tbash\r\n";
    let snap = parse_snap(text).unwrap();
    let w = &snap.windows[0];
    assert_eq!(w.len(), WINDOW_PANES + 2 * PANE_FIELDS);
    assert_eq!(&w[WINDOW_MARKS..WINDOW_PANES], &s(&["", ""])[..]);
    assert_eq!(
        &w[WINDOW_PANES..WINDOW_PANES + 4],
        &s(&["/a", "id1", "claude", ""])[..]
    );
    assert_eq!(&w[WINDOW_PANES + 4..], &s(&["/b", "", "bash", ""])[..]);
    assert_eq!(snap.attached, "");
}

#[test]
fn refuses_what_is_not_a_snapshot() {
    assert!(parse_snap("").is_none());
    assert!(parse_snap("tmux-session-set 9\nstart\t1\n").is_none());
    // No start time.
    assert!(parse_snap("tmux-session-set 3\npid\t4\n").is_none());
    // A window line with a bad field count.
    assert!(parse_snap("tmux-session-set 3\nstart\t1\nwindow\t1\t2\n").is_none());
}

#[test]
fn field_counts() {
    assert!(fields_ok(17, WINDOW_MARKS, 3));
    assert!(fields_ok(21, WINDOW_MARKS, 3));
    assert!(!fields_ok(18, WINDOW_MARKS, 3));
    assert!(fields_ok(16, WINDOW_MARKS, 2));
    assert!(fields_ok(14, WINDOW_MARKS, 1));
    assert!(!fields_ok(15, WINDOW_MARKS, 1));
}

#[test]
fn closed_windows_upgrade_and_push() {
    // A version 1 closed-windows (no version line): marks at 8, three fields a pane.
    let v1 = "100\tmain\t/h\t2\t1\tsh\tL\t0\t/a\t\tbash\nbad line\n";
    let body = parse_closed(v1);
    let lines: Vec<&str> = body.lines().collect();
    assert_eq!(lines.len(), 1);
    let f = split(lines[0]);
    assert_eq!(f.len(), CLOSED_PANES + PANE_FIELDS);
    assert_eq!(f[0], "100");
    assert_eq!(f[CLOSED_PANES], "/a");
    // Today's reads as is.
    assert_eq!(parse_closed(&format!("{VERSION}\nX\n")), "X\n");

    let mut body = String::new();
    for i in 0..30 {
        body = closed_push(&body, i, &format!("\tline{i}"));
    }
    let lines: Vec<&str> = body.lines().collect();
    assert_eq!(lines.len(), CLOSED_MAX);
    assert_eq!(lines[0], "29\tline29");
    assert_eq!(lines[CLOSED_MAX - 1], "5\tline5");
}

#[test]
fn program_names() {
    assert_eq!(
        program_name("C:\\Program Files\\Git\\bin\\bash.EXE"),
        "bash"
    );
    assert_eq!(program_name("/usr/bin/zsh"), "zsh");
    assert_eq!(program_name("a.b.exe"), "a.b");
    assert_eq!(line_program("\"C:/x y/claude.exe\" --resume"), "claude");
    assert_eq!(line_program("codex --no-daemon"), "codex");
    assert_eq!(line_program("'/opt/a b/z' q"), "z");
}

#[test]
fn agents_resume_by_their_ids() {
    let p = resume_program("abc").unwrap();
    assert_eq!(
        &p.argv[1..],
        &s(&["fzt-automate", "resume-claude", "abc"])[..]
    );
    assert_eq!(p.argv[0], ordos_platform::world_file().to_string_lossy());
    let p = resume_program("codex:xyz").unwrap();
    assert_eq!(&p.argv[1..], &s(&["--no-daemon", "resume", "xyz"])[..]);
    assert!(p.argv[0].starts_with("codex"));
    assert!(resume_program("").is_none());

    let (p, rerun) = pane_program("/w", "abc", "ignored");
    assert_eq!(p.working_directory, "/w");
    assert!(!rerun);
    let (p, rerun) = pane_program("/w", "", "vim 'a b'");
    assert_eq!(p.argv, s(&["vim", "a b"]));
    assert!(rerun);
    let (p, rerun) = pane_program("/w", "", "");
    assert!(p.argv.is_empty());
    assert!(!rerun);
}

#[test]
fn marks_become_options() {
    let o = tab_options("@a-window=1\nremain-on-exit=relaunch", "aurora");
    assert_eq!(o.get("@a-window").map(String::as_str), Some("1"));
    assert_eq!(
        o.get("remain-on-exit").map(String::as_str),
        Some("relaunch")
    );
    assert_eq!(
        o.get(AMBIENCE_EFFECT_OPTION).map(String::as_str),
        Some("aurora")
    );
    assert!(tab_options("", "").is_empty());
    assert!(marks_relaunch("@a-window=1\nremain-on-exit=relaunch"));
    assert!(!marks_relaunch("x-remain-on-exit=relaunch"));
    assert!(!marks_relaunch("remain-on-exit=relaunch2"));
}

/// A version 3 snapshot of two sessions: work (two tabs, the second current, its first pane
/// a rerun program, a split resuming Claude) and primary (one tab, zoomed).
fn two_sessions() -> Snap {
    parse_snap(concat!(
        "tmux-session-set 3\nstart\t9\npid\t2\nseen\t3\nclosed\t0\nstopped\t0\nrestoring\t0\nattached\twork\nsocket\t/tmp/x/at\n",
        "window\t2\t100\t30\twork\t/w\t1\t1\tone\tL1\t0\t\t\t/w\t\tbash\t\n",
        "window\t1\t100\t30\twork\t/w\t2\t0\ttwo\tL2\t1\t@m-window=1\tfx\t/a\t\tvim\tvim x\t/b\tid9\tnode\t\n",
        "window\t1\t80\t20\tprimary\t/p\t1\t3\tz\tL3\t0\t\t\t/p\t\tsh\t\n",
    ))
    .unwrap()
}

#[test]
fn a_restore_makes_each_tab_in_a_step_of_its_own() {
    let snap = two_sessions();
    assert_eq!(snap_sessions(&snap), s(&["primary", "work"]));
    let taken = |n: &str| n == "work";
    let p = plan(&[snap], &taken, None, "restoring-1", Some("client-7"), 0);
    assert_eq!(p.made, s(&["primary", "work-2"]));
    assert_eq!(
        p.show.as_deref(),
        Some("work-2"),
        "attached was work, which came back as work-2"
    );

    let windows: Vec<&StepWindow> = p.steps.iter().filter_map(|s| s.window.as_ref()).collect();
    assert_eq!(windows.len(), 3);
    assert_eq!(
        (
            windows[0].session.as_str(),
            windows[0].idx,
            windows[0].panes
        ),
        ("primary", 1, 1)
    );
    assert_eq!((windows[1].session.as_str(), windows[1].idx), ("work-2", 1));
    assert_eq!(
        (windows[2].name.as_str(), windows[2].idx, windows[2].panes),
        ("two", 2, 2)
    );

    // The first step of a session makes it, at the saved size, in its folder.
    let R::SessionNew(n) = &p.steps[0].requests[0] else {
        panic!("{:?}", p.steps[0].requests[0])
    };
    assert_eq!(n.name.as_deref(), Some("primary"));
    assert_eq!(
        (n.width.as_deref(), n.height.as_deref()),
        (Some("80"), Some("20"))
    );
    assert!(n.detached);
    // Primary's tab is zoomed and named automatically (flags 3): no rename.
    assert!(p.steps[0].select.as_ref().unwrap().zoomed);
    assert!(!p.steps[0]
        .requests
        .iter()
        .any(|r| matches!(r, R::TabRename(t) if t.name == "z")));

    // work-2's second tab: a rerun program kept on failure, its marks and effect, a split
    // resuming Claude, its layout, its second pane active.
    let step = p
        .steps
        .iter()
        .find(|s| s.window.as_ref().is_some_and(|w| w.name == "two"))
        .unwrap();
    let R::TabNew(t) = &step.requests[0] else {
        panic!()
    };
    assert_eq!(t.program.as_ref().unwrap().argv, s(&["vim", "x"]));
    assert_eq!(t.program.as_ref().unwrap().working_directory, "/a");
    assert!(t.keep_shell_on_failure && t.detached);
    assert_eq!(t.options.get("@m-window").map(String::as_str), Some("1"));
    assert_eq!(
        t.options.get(AMBIENCE_EFFECT_OPTION).map(String::as_str),
        Some("fx")
    );
    assert!(matches!(&step.requests[1], R::OptionSet(o) if o.name == "remain-on-exit"));
    let R::PaneSplit(sp) = &step.requests[2] else {
        panic!()
    };
    assert_eq!(
        &sp.program.as_ref().unwrap().argv[1..],
        &s(&["fzt-automate", "resume-claude", "id9"])[..]
    );
    assert!(matches!(&step.requests[3], R::LayoutSelect(l) if l.layout.as_deref() == Some("L2")));
    assert_eq!(step.select.as_ref().unwrap().pane, 1);

    // Then work-2's last and current tab, the stand-in's end, and the client's switch.
    let tail: Vec<&R> = p
        .steps
        .iter()
        .rev()
        .take(4)
        .flat_map(|s| &s.requests)
        .collect();
    assert!(matches!(tail[0], R::ClientSwitch(c) if c.target == session_named("work-2")));
    assert!(matches!(tail[1], R::Kill(k) if k.target == tab_in("work-2", 0)));
    assert!(matches!(tail[2], R::TabSelect(t) if t.target == tab_in("work-2", 2)));
    assert!(matches!(tail[3], R::TabSelect(t) if t.target == tab_in("work-2", 1)));
}

#[test]
fn a_replaced_session_steps_aside_and_primary_stays_when_the_set_has_none() {
    let mut snap = two_sessions();
    snap.windows.retain(|w| w[4] != "primary");
    let p = plan(
        &[snap],
        &|n| n == "primary",
        Some("primary"),
        "restoring-1",
        None,
        1,
    );
    assert_eq!(p.made, s(&["work"]));
    assert_eq!(p.show.as_deref(), Some("work"));
    assert!(matches!(&p.steps[0].requests[0], R::SessionRename(r) if r.name == "restoring-1"));
    let last = &p.steps.last().unwrap().requests[0];
    assert!(
        matches!(last, R::SessionRename(r) if r.name == "primary" && r.target == session_named("restoring-1"))
    );
    // With a primary in the set, the stand-in goes.
    let p = plan(
        &[two_sessions()],
        &|_| false,
        Some("primary"),
        "restoring-1",
        None,
        1,
    );
    assert!(matches!(&p.steps.last().unwrap().requests[0], R::Kill(_)));
    // A name the replace has is free to take.
    assert_eq!(p.made, s(&["primary", "work"]));
}

#[test]
fn a_reopen_brings_a_tab_back_in_its_place() {
    let line =
        "7\twork\t/w\t2\t2\tname\tLAY\t1\t@m-window=1\t\t/a\t\tvim\tvim a\t/b\tcodex:q\tcodex\t";
    let f = split(line);
    assert!(fields_ok(f.len(), CLOSED_MARKS, 3));
    // The session is there, its tabs at 1 and 4: the tab goes after 1.
    let a = reopen_requests(&f, Some(vec![1, 4]), 0, true);
    let Action::Request(R::TabNew(t)) = &a[0] else {
        panic!("{a:?}")
    };
    assert!(t.after && !t.detached && t.keep_shell_on_failure);
    assert_eq!(t.target, tab_in("work", 1));
    assert!(matches!(&a[1], Action::Request(R::OptionSet(_))));
    let Action::Request(R::PaneSplit(sp)) = &a[2] else {
        panic!()
    };
    assert_eq!(
        &sp.program.as_ref().unwrap().argv[1..],
        &s(&["--no-daemon", "resume", "q"])[..]
    );
    assert!(matches!(&a[3], Action::Request(R::LayoutSelect(_))));
    // Not automatically named: renamed.
    assert!(matches!(&a[4], Action::Request(R::TabRename(r)) if r.name == "name"));
    assert!(matches!(a[5], Action::Handler(REOPEN_SELECT)));
    assert!(matches!(&a[6], Action::Request(R::ClientSwitch(_))));
    assert_eq!(a.len(), 7);

    // The session has gone: it is made again, and its stand-in tab killed after.
    let a = reopen_requests(&f, None, 1, false);
    assert!(
        matches!(&a[0], Action::Request(R::SessionNew(n)) if n.name.as_deref() == Some("work"))
    );
    assert!(matches!(&a[1], Action::Request(R::TabNew(t)) if t.target == session_named("work")));
    assert!(
        matches!(a.last().unwrap(), Action::Request(R::Kill(k)) if k.target == tab_in("work", 1))
    );
}

#[test]
fn the_offer_says_how_the_server_ended_and_what_comes_back() {
    let e = ended(
        seams::Ending::Crashed,
        Some("r#1".into()),
        Some("boom #2".into()),
        0,
    );
    assert_eq!(e.title, " Server crashed ");
    assert_eq!(
        e.line.as_deref(),
        Some("-The tmux server crashed: boom ##2")
    );
    assert_eq!(e.report.as_deref(), Some("-Report: r##1"));
    let e = ended(seams::Ending::Unknown, None, None, 5);
    assert_eq!(e.title, " Server shut down ");
    assert!(e.report.is_none());
    let e = ended(seams::Ending::Unknown, None, None, 0);
    assert_eq!(e.logged, "after a stop with no report");

    let lines = offer_lines(&two_sessions(), &e, "09:05 AM", "today");
    assert_eq!(lines[1], "-Last saved 9:05 AM today");
    assert_eq!(lines[2], "");
    assert_eq!(lines[3], format!("-{:<20}2 windows, 1 Claude", "work"));
    assert_eq!(lines[4], format!("-{:<20}1 window", "primary"));
}

#[test]
fn prune_keeps_the_newest() {
    let dir = std::env::temp_dir().join(format!("s10-prune-{}", std::process::id()));
    let _ = std::fs::remove_dir_all(&dir);
    std::fs::create_dir_all(&dir).unwrap();
    for i in 0..(ARCHIVE_MAX + 3) {
        std::fs::write(dir.join(format!("a-{i:03}.set")), "x").unwrap();
    }
    std::fs::write(dir.join("other.txt"), "x").unwrap();
    prune(&dir);
    let left: Vec<String> = std::fs::read_dir(&dir)
        .unwrap()
        .map(|e| e.unwrap().file_name().to_string_lossy().into_owned())
        .collect();
    assert_eq!(left.len(), ARCHIVE_MAX + 1);
    // Same second: the names last in order stay.
    assert!(left.contains(&"a-052.set".to_string()));
    assert!(!left.contains(&"a-000.set".to_string()));
    let _ = std::fs::remove_dir_all(&dir);
}

/// ORD-114: a server that took over a running one lost nothing, so it offers the previous set
/// to no client; the offer the old build was showing comes back on the client it was on, and
/// holds no later hand-over while it is open.
#[test]
fn an_upgraded_server_offers_only_the_offer_it_carried() {
    use crate::command::testing;
    let folder = std::env::temp_dir().join(format!("ss-carried-{}", std::process::id()));
    let _ = std::fs::remove_dir_all(&folder);
    let mut core = testing::core();
    core.server.socket_path = "carried".into();
    options::set_string(
        &mut core,
        Place::GlobalSession,
        "@session-set-dir",
        false,
        &folder.to_string_lossy(),
    );
    options::set_string(
        &mut core,
        Place::GlobalSession,
        "@session-set-signin",
        false,
        "9999999999",
    );
    let s = testing::session(&mut core, 1, "main", 0);
    let a = testing::client(&mut core, 1, "client-1", Some(s));
    let b = testing::client(&mut core, 2, "client-2", Some(s));
    let dir = dir(&core).unwrap();
    let previous = snapshot_path(&core, &dir, "-previous");
    std::fs::write(&previous, V2).unwrap();

    // Handed over with no offer open: a client attaching is offered nothing.
    upgraded(&mut core, None);
    offer_try(&mut core);
    assert_eq!(state(&core).offer_client, None);
    assert!(core.clients.values().all(|c| c.overlay.is_none()));

    // Handed over while the offer was open on client-2: it comes back there, and only there.
    upgraded(&mut core, Some("client-2".into()));
    offer_try(&mut core);
    assert_eq!(state(&core).offer_client, Some(b));
    assert!(state(&core).offer_carried.is_none());
    assert!(core.client(a).unwrap().overlay.is_none());
    assert!(core.client(b).unwrap().overlay.is_some());

    // It is carried again by the next hand-over, so it holds none.
    assert_eq!(offer_carry(&core).as_deref(), Some("client-2"));
    assert_eq!(seams::client_facts(&core, b).overlay, None);
    assert!(previous.exists());

    // A carried offer whose client has gone is dropped.
    state_mut(&mut core).offer_client = None;
    upgraded(&mut core, Some("client-9".into()));
    offer_try(&mut core);
    assert!(state(&core).offer_carried.is_none());
    assert_eq!(state(&core).offer_client, None);
    let _ = std::fs::remove_dir_all(&folder);
}
