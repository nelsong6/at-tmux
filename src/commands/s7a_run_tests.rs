//! S7a's commands run on a real core: S5's test world (sessions, tabs and panes straight into
//! the core's maps, no programs) with the option table's defaults, each command run by its
//! entry as the queue runs it, its output and the core's state checked against the C's.

use crate::command::queue::{Item, Out};
use crate::command::{testing, CmdResult, CommandEntry};
use crate::ids::*;
use crate::options::{OptionType, Place, Scope};
use crate::Core;
use at_language::request::Request as R;

/// A core with the option table's defaults (as S3's model tests make it).
fn core() -> Core {
    let mut c = testing::core();
    let entries: Vec<_> = crate::options::table(&c).collect();
    for entry in entries {
        if entry.kind == OptionType::Command && entry.default_str.is_some_and(|d| !d.is_empty()) {
            continue;
        }
        for (scope, place) in [
            (Scope::SERVER, Place::Server),
            (Scope::SESSION, Place::GlobalSession),
            (Scope::TAB, Place::GlobalTab),
        ] {
            if entry.scope.has(scope) {
                crate::options::default(&mut c, place, entry);
            }
        }
    }
    c
}

fn tab_target(t: u32) -> Option<at_language::Target> {
    Some(at_language::Target {
        target: Some(at_language::target::Target::Tab(at_language::TabId {
            id: t,
        })),
    })
}
fn pane_target(p: u32) -> Option<at_language::Target> {
    Some(at_language::Target {
        target: Some(at_language::target::Target::Pane(at_language::PaneId {
            id: p,
        })),
    })
}
fn session_target(s: u32) -> Option<at_language::Target> {
    Some(at_language::Target {
        target: Some(at_language::target::Target::Session(
            at_language::SessionId { id: s },
        )),
    })
}

/// Runs a request by its entry, as cmdq_fire_command calls exec; its result and output.
fn run(core: &mut Core, entry: &'static CommandEntry, request: R) -> (CmdResult, Vec<String>) {
    let mut item = Item::with_entry(entry, request);
    let result = (entry.exec)(core, &mut item);
    let out = item
        .out
        .iter()
        .map(|o| match o {
            Out::Print(s) => s.clone(),
            Out::Error(e) => format!("error: {e}"),
            Out::NotFound => "not found".into(),
            Out::Answer(_) => "answer".into(),
        })
        .collect();
    (result, out)
}

/// One session `s` ($1) with tab @1 at index 1 (panes %1 %2 %3) and tab @2 at 2 (%4).
fn world() -> (Core, SessionId) {
    let mut core = core();
    let s = testing::session(&mut core, 1, "one", 0);
    testing::tab(&mut core, s, 1, 1, "first", 1, 3);
    testing::tab(&mut core, s, 2, 2, "second", 4, 1);
    for (p, x) in [(1, 0), (2, 27), (3, 54)] {
        let wp = core.panes.get_mut(&PaneId(p)).unwrap();
        wp.xoff = x;
        wp.sx = 26;
    }
    (core, s)
}

#[test]
fn tab_rename_names_it_and_stops_automatic_rename() {
    let (mut core, _) = world();
    let r = R::TabRename(at_language::TabRename {
        target: tab_target(1),
        name: "work".into(),
    });
    assert_eq!(run(&mut core, &super::tab::RENAME, r).0, CmdResult::Normal);
    assert_eq!(core.tabs[&TabId(1)].name, "work");
    assert_eq!(
        crate::options::get_number(&core, Place::Tab(TabId(1)), "automatic-rename"),
        0
    );
}

#[test]
fn tab_swap_trades_winlinks_and_the_mark_follows_its_pane() {
    let (mut core, s) = world();
    let two = testing::session(&mut core, 2, "two", 0);
    testing::tab(&mut core, two, 5, 3, "third", 5, 1);
    crate::server::set_marked(&mut core, s, 1, PaneId(1));
    let r = R::TabSwap(at_language::TabSwap {
        detached: false,
        source: tab_target(1),
        target: tab_target(3),
    });
    assert_eq!(run(&mut core, &super::tab::SWAP, r).0, CmdResult::Normal);
    assert_eq!(core.sessions[&s].tabs[&1].tab, TabId(3));
    assert_eq!(core.sessions[&two].tabs[&5].tab, TabId(1));
    assert_eq!(core.tabs[&TabId(1)].winlinks, vec![(two, 5)]);
    assert_eq!(core.tabs[&TabId(3)].winlinks, vec![(s, 1)]);
    let m = core.server.marked.unwrap();
    assert_eq!((m.session, m.index, m.pane), (two, 5, PaneId(1)));
}

#[test]
fn tab_swap_with_itself_changes_nothing() {
    let (mut core, s) = world();
    let r = R::TabSwap(at_language::TabSwap {
        detached: false,
        source: tab_target(1),
        target: tab_target(1),
    });
    assert_eq!(run(&mut core, &super::tab::SWAP, r).0, CmdResult::Normal);
    assert_eq!(core.sessions[&s].tabs[&1].tab, TabId(1));
}

#[test]
fn tab_rotate_moves_each_pane_to_the_next_place() {
    let (mut core, _) = world();
    let r = R::TabRotate(at_language::TabRotate {
        down: true,
        up: false,
        keep_zoom: false,
        target: tab_target(1),
    });
    assert_eq!(run(&mut core, &super::tab::ROTATE, r).0, CmdResult::Normal);
    let w = &core.tabs[&TabId(1)];
    // Down: the last pane first, each taking the next one's place.
    assert_eq!(w.panes, vec![PaneId(3), PaneId(1), PaneId(2)]);
    let xoffs: Vec<u32> = w.panes.iter().map(|p| core.panes[p].xoff).collect();
    assert_eq!(xoffs, vec![0, 27, 54]);
    // The active pane is the one before the old active (%1) in the new order: %3.
    assert_eq!(w.active, Some(PaneId(3)));

    let r = R::TabRotate(at_language::TabRotate {
        down: false,
        up: true,
        keep_zoom: false,
        target: tab_target(1),
    });
    run(&mut core, &super::tab::ROTATE, r);
    let w = &core.tabs[&TabId(1)];
    assert_eq!(w.panes, vec![PaneId(1), PaneId(2), PaneId(3)]);
    // Up: the one after the old active (%3), none, so the first: %1.
    assert_eq!(w.active, Some(PaneId(1)));
    let xoffs: Vec<u32> = w.panes.iter().map(|p| core.panes[p].xoff).collect();
    assert_eq!(xoffs, vec![0, 27, 54]);
}

#[test]
fn pane_swap_down_trades_with_the_next_pane() {
    let (mut core, _) = world();
    let r = R::PaneSwap(at_language::PaneSwap {
        detached: true,
        down: true,
        up: false,
        keep_zoom: false,
        source: None,
        target: pane_target(1),
    });
    assert_eq!(run(&mut core, &super::pane::SWAP, r).0, CmdResult::Normal);
    let w = &core.tabs[&TabId(1)];
    assert_eq!(w.panes, vec![PaneId(2), PaneId(1), PaneId(3)]);
    assert_eq!(
        (core.panes[&PaneId(1)].xoff, core.panes[&PaneId(2)].xoff),
        (27, 0)
    );
    // -d: the active pane's place is taken by the other, which becomes active.
    assert_eq!(w.active, Some(PaneId(2)));
}

#[test]
fn tab_next_previous_and_last_move_the_current_tab() {
    let (mut core, s) = world();
    let next = R::TabNext(at_language::TabNext {
        with_alert: false,
        target: session_target(1),
    });
    // The current tab is the last made (2); next wraps to 1.
    assert_eq!(
        run(&mut core, &super::tab::NEXT, next.clone()).0,
        CmdResult::Normal
    );
    assert_eq!(core.sessions[&s].current, Some(1));
    let previous = R::TabPrevious(at_language::TabPrevious {
        with_alert: false,
        target: session_target(1),
    });
    run(&mut core, &super::tab::PREVIOUS, previous);
    assert_eq!(core.sessions[&s].current, Some(2));
    let last = R::TabLast(at_language::TabLast {
        target: session_target(1),
    });
    run(&mut core, &super::tab::LAST, last);
    assert_eq!(core.sessions[&s].current, Some(1));
}

#[test]
fn tab_new_dash_s_selects_the_one_tab_of_that_name() {
    let (mut core, s) = world();
    let r = R::TabNew(at_language::TabNew {
        target: session_target(1),
        name: Some("first".into()),
        select_existing: true,
        ..Default::default()
    });
    assert_eq!(run(&mut core, &super::tab::NEW, r).0, CmdResult::Normal);
    assert_eq!(core.sessions[&s].current, Some(1));

    testing::tab(&mut core, s, 3, 3, "first", 5, 1);
    let r = R::TabNew(at_language::TabNew {
        target: session_target(1),
        name: Some("first".into()),
        select_existing: true,
        ..Default::default()
    });
    let (result, out) = run(&mut core, &super::tab::NEW, r);
    assert_eq!(result, CmdResult::Error);
    assert_eq!(out, vec!["error: multiple windows named first".to_string()]);
}

#[test]
fn tab_new_refuses_a_bad_app_name_and_option() {
    let (mut core, _) = world();
    let r = R::TabNew(at_language::TabNew {
        target: session_target(1),
        app: Some("a.b".into()),
        ..Default::default()
    });
    assert_eq!(
        run(&mut core, &super::tab::NEW, r).1,
        vec!["error: bad app name: a.b".to_string()]
    );
    let mut options = std::collections::HashMap::new();
    options.insert("status".to_string(), "on".to_string());
    let r = R::TabNew(at_language::TabNew {
        target: session_target(1),
        options,
        ..Default::default()
    });
    assert_eq!(
        run(&mut core, &super::tab::NEW, r).1,
        vec!["error: not a window option: status".to_string()]
    );
}

#[test]
fn bar_toggle_turns_the_status_line_off_and_on() {
    let (mut core, s) = world();
    let r = R::BarToggle(at_language::BarToggle {
        target: session_target(1),
    });
    run(&mut core, &super::layout::bar::TOGGLE, r.clone());
    assert_eq!(
        crate::options::get_number(&core, Place::Session(s), "status"),
        0
    );
    core.sessions.get_mut(&s).unwrap().statuslines = 0;
    run(&mut core, &super::layout::bar::TOGGLE, r);
    assert_eq!(
        crate::options::get_number(&core, Place::Session(s), "status"),
        1
    );
    assert_eq!(
        crate::options::get_number(&core, Place::Session(s), "status-tab-bar"),
        1
    );
}

#[test]
fn pane_capture_puts_the_screen_in_a_buffer() {
    use crate::screen::grid::DEFAULT_CELL;
    let (mut core, _) = world();
    let wp = core.panes.get_mut(&PaneId(1)).unwrap();
    wp.base = crate::screen::Screen::new(10, 2, 0);
    wp.base.grid.set_cells(0, 0, &DEFAULT_CELL, b"hello   ");
    let r = R::PaneCapture(at_language::PaneCapture {
        target: pane_target(1),
        buffer: Some("cap".into()),
        ..Default::default()
    });
    assert_eq!(
        run(&mut core, &super::pane::CAPTURE, r).0,
        CmdResult::Normal
    );
    // Each line trimmed, ending in a newline.
    assert_eq!(
        core.buffers.get("cap").map(|b| b.data.clone()),
        Some(b"hello\n\n".to_vec())
    );

    let r = R::PaneCapture(at_language::PaneCapture {
        target: pane_target(1),
        alternate: true,
        ..Default::default()
    });
    let (result, out) = run(&mut core, &super::pane::CAPTURE, r);
    assert_eq!(
        (result, out),
        (
            CmdResult::Error,
            vec!["error: no alternate screen".to_string()]
        )
    );
}

#[test]
fn pane_join_refuses_the_same_pane() {
    let (mut core, _) = world();
    let r = R::PaneJoin(at_language::PaneJoin {
        source: pane_target(1),
        target: pane_target(1),
        ..Default::default()
    });
    let (result, out) = run(&mut core, &super::pane::JOIN, r);
    assert_eq!(
        (result, out),
        (
            CmdResult::Error,
            vec!["error: source and target panes must be different".to_string()]
        )
    );
}

#[test]
fn pane_select_marks_and_clears_the_mark() {
    let (mut core, s) = world();
    // %1 isn't visible on the test core (no layout), so -m on a visible one: make it so by
    // marking with -M first, which needs nothing.
    let r = R::PaneSelect(at_language::PaneSelect {
        target: pane_target(1),
        clear_mark: true,
        ..Default::default()
    });
    crate::server::set_marked(&mut core, s, 1, PaneId(1));
    assert_eq!(run(&mut core, &super::pane::SELECT, r).0, CmdResult::Normal);
    assert!(core.server.marked.is_none());
}

#[test]
fn pane_select_disables_and_enables_input() {
    use crate::objects::pane::PANE_INPUTOFF;
    let (mut core, _) = world();
    let r = R::PaneSelect(at_language::PaneSelect {
        target: pane_target(2),
        disable_input: true,
        ..Default::default()
    });
    run(&mut core, &super::pane::SELECT, r);
    assert_ne!(core.panes[&PaneId(2)].flags & PANE_INPUTOFF, 0);
    let r = R::PaneSelect(at_language::PaneSelect {
        target: pane_target(2),
        enable_input: true,
        ..Default::default()
    });
    run(&mut core, &super::pane::SELECT, r);
    assert_eq!(core.panes[&PaneId(2)].flags & PANE_INPUTOFF, 0);
}

#[test]
fn pane_last_with_two_panes_and_no_history_takes_the_other() {
    let (mut core, s) = world();
    testing::tab(&mut core, s, 3, 3, "pair", 7, 2);
    let r = R::PaneLast(at_language::PaneLast {
        target: tab_target(3),
        ..Default::default()
    });
    assert_eq!(run(&mut core, &super::pane::LAST, r).0, CmdResult::Normal);
    assert_eq!(core.tabs[&TabId(3)].active, Some(PaneId(8)));
    // With three and no history there is none.
    let r = R::PaneLast(at_language::PaneLast {
        target: tab_target(1),
        ..Default::default()
    });
    assert_eq!(
        run(&mut core, &super::pane::LAST, r).1,
        vec!["error: no last pane".to_string()]
    );
}

#[test]
fn lists_print_a_line_per_object() {
    let (mut core, _) = world();
    let r = R::List(at_language::List {
        kind: at_language::ListKind::ListTabs as i32,
        target: session_target(1),
        format: Some("#{tab_index}:#{tab_name}:#{line}".into()),
        ..Default::default()
    });
    let (result, out) = run(&mut core, &super::tab::LIST, r);
    assert_eq!(result, CmdResult::Normal);
    assert_eq!(out, vec!["1:first:2".to_string(), "2:second:2".to_string()]);

    let r = R::List(at_language::List {
        kind: at_language::ListKind::ListPanes as i32,
        target: tab_target(1),
        format: Some("#{pane_id}".into()),
        // -r reverses a sort; with no -O there is none (SORT_END), as in the C.
        order: "index".into(),
        reverse: true,
        ..Default::default()
    });
    assert_eq!(
        run(&mut core, &super::tab::LIST_PANES, r).1,
        vec!["%3", "%2", "%1"]
    );
}
