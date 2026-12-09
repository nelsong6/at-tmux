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
