//! S3's model tests: sessions, winlinks, groups and tabs on a real core with the option
//! table's defaults, no clients and no panes (a pane needs S1's screen.c, not landed yet).

use super::session::{self, WINLINK_BELL, WINLINK_VISITED};
use super::{tab, winlink, Environment};
use crate::core::Core;
use crate::ids::*;

/// A core with the option table's defaults (fill_globals), less the command options whose
/// default text needs S5's parser (not landed yet); S3 reads none of them.
fn core() -> Core {
    use crate::options::{OptionType, Place, Scope};
    let mut c = Core::new(ordos_platform::reactor::Reactor::new());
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

fn new_session(core: &mut Core, name: &str) -> SessionId {
    session::create(
        core,
        None,
        Some(name),
        "/",
        Environment::new(),
        crate::options::Options::default(),
        None,
    )
}

fn new_tab(core: &mut Core) -> TabId {
    tab::create(core, 80, 24, 0, 0)
}

fn indexes(core: &Core, s: SessionId) -> Vec<u32> {
    core.sessions[&s].tabs.keys().copied().collect()
}

#[test]
fn sessions_are_numbered_and_named() {
    let mut core = core();
    let a = session::create(
        &mut core,
        None,
        None,
        "/",
        Environment::new(),
        Default::default(),
        None,
    );
    let b = session::create(
        &mut core,
        Some("work"),
        None,
        "/",
        Environment::new(),
        Default::default(),
        None,
    );
    assert_eq!(core.sessions[&a].name, "0");
    assert_eq!(core.sessions[&b].name, "work-1");
    assert_eq!(session::find(&core, "work-1"), Some(b));
    assert_eq!(session::find_by_id_str(&core, "$0"), Some(a));
    assert_eq!(session::find_by_id_str(&core, "$9"), None);
    // The sessions row's order follows creation.
    assert!(core.sessions[&a].order < core.sessions[&b].order);
    // A name taken by number moves the number on.
    let c = session::create(
        &mut core,
        None,
        Some("3"),
        "/",
        Environment::new(),
        Default::default(),
        None,
    );
    let d = session::create(
        &mut core,
        None,
        None,
        "/",
        Environment::new(),
        Default::default(),
        None,
    );
    assert_eq!(core.sessions[&c].id, SessionId(2));
    assert_eq!(core.sessions[&d].name, "4", "3 was taken");
}

#[test]
fn names_are_checked() {
    assert_eq!(session::check_name("a:b.c").as_deref(), Some("a_b_c"));
    assert_eq!(session::check_name(""), None);
}

#[test]
fn attach_takes_free_indexes_and_refuses_used_ones() {
    let mut core = core();
    let s = new_session(&mut core, "s");
    let (t1, t2, t3) = (new_tab(&mut core), new_tab(&mut core), new_tab(&mut core));
    assert_eq!(session::attach(&mut core, s, t1, -1), Ok(0));
    assert_eq!(session::attach(&mut core, s, t2, -1), Ok(1));
    assert_eq!(
        session::attach(&mut core, s, t3, 0),
        Err("index in use: 0".to_string())
    );
    assert_eq!(session::attach(&mut core, s, t3, 5), Ok(5));
    assert_eq!(indexes(&core, s), vec![0, 1, 5]);
    assert_eq!(core.tabs[&t1].references, 1);
    assert_eq!(core.tabs[&t1].winlinks, vec![(s, 0)]);
    assert!(session::has(&core, s, t2));
    assert!(!session::is_linked(&core, s, t2));
}

#[test]
fn current_next_previous_and_last() {
    let mut core = core();
    let s = new_session(&mut core, "s");
    for _ in 0..3 {
        let t = new_tab(&mut core);
        session::attach(&mut core, s, t, -1).unwrap();
    }
    assert_eq!(session::select(&mut core, s, 0), 0);
    assert_eq!(session::select(&mut core, s, 0), 1, "already there");
    assert_eq!(session::select(&mut core, s, 9), -1, "no such tab");
    assert_eq!(session::next(&mut core, s, false), 0);
    assert_eq!(core.sessions[&s].current, Some(1));
    assert_eq!(core.sessions[&s].last, vec![0]);
    session::next(&mut core, s, false);
    session::next(&mut core, s, false);
    assert_eq!(core.sessions[&s].current, Some(0), "wraps");
    session::previous(&mut core, s, false);
    assert_eq!(core.sessions[&s].current, Some(2), "wraps back");
    assert_eq!(session::last(&mut core, s), 0);
    assert_eq!(core.sessions[&s].current, Some(0));
    // Each index is on the stack once, flagged visited.
    assert_eq!(core.sessions[&s].last, vec![2, 1]);
    assert!(core.sessions[&s].tabs[&2].flags & WINLINK_VISITED != 0);
    assert!(core.sessions[&s].tabs[&0].flags & WINLINK_VISITED == 0);
}

#[test]
fn next_with_an_alert_finds_the_alerted_tab() {
    let mut core = core();
    let s = new_session(&mut core, "s");
    for _ in 0..3 {
        let t = new_tab(&mut core);
        session::attach(&mut core, s, t, -1).unwrap();
    }
    session::select(&mut core, s, 0);
    assert_eq!(session::next(&mut core, s, true), -1, "no alerts");
    core.sessions
        .get_mut(&s)
        .unwrap()
        .tabs
        .get_mut(&2)
        .unwrap()
        .flags |= WINLINK_BELL;
    assert_eq!(session::next(&mut core, s, true), 0);
    assert_eq!(core.sessions[&s].current, Some(2));
    // Selecting it cleared the alert.
    assert_eq!(core.sessions[&s].tabs[&2].flags & WINLINK_BELL, 0);
}

#[test]
fn detaching_a_tab_destroys_it_when_nothing_else_shows_it() {
    let mut core = core();
    let s = new_session(&mut core, "s");
    let (t1, t2) = (new_tab(&mut core), new_tab(&mut core));
    session::attach(&mut core, s, t1, -1).unwrap();
    session::attach(&mut core, s, t2, -1).unwrap();
    session::select(&mut core, s, 1);
    assert!(!session::detach(&mut core, s, 1), "one tab is left");
    assert!(!core.tabs.contains_key(&t2), "destroyed");
    assert_eq!(core.sessions[&s].current, Some(0), "moved to the last tab");
    assert!(core.sessions[&s].last.is_empty());
}

#[test]
fn a_group_shares_its_tabs() {
    let mut core = core();
    let a = new_session(&mut core, "a");
    let b = new_session(&mut core, "b");
    let g = session::group_new(&mut core, "g");
    session::group_add(&mut core, &g, a);
    session::group_add(&mut core, &g, b);
    session::group_add(&mut core, &g, b);
    assert_eq!(session::group_count(&core, &g), 2, "added once");
    let t1 = new_tab(&mut core);
    session::attach(&mut core, a, t1, -1).unwrap();
    session::select(&mut core, a, 0);
    let t2 = new_tab(&mut core);
    session::attach(&mut core, a, t2, 3).unwrap();
    assert_eq!(indexes(&core, b), vec![0, 3]);
    assert_eq!(core.sessions[&b].current, Some(0));
    assert_eq!(core.tabs[&t2].references, 2);
    assert!(!session::is_linked(&core, a, t2), "only within its group");
    // Unlinking in one unlinks in the other; the tab goes with its last winlink.
    session::detach(&mut core, a, 3);
    assert_eq!(indexes(&core, b), vec![0]);
    assert!(!core.tabs.contains_key(&t2));
    // Destroying a session leaves the group with one and keeps the shared tab.
    session::destroy(&mut core, a, false, "test");
    assert!(!session::alive(&core, a));
    assert_eq!(session::group_count(&core, &g), 1);
    assert_eq!(core.tabs[&t1].references, 1);
    session::destroy(&mut core, b, false, "test");
    assert!(core.tabs.is_empty());
    assert!(
        session::group_find(&core, &g).is_none(),
        "an emptied group goes"
    );
}

#[test]
fn renumbering_keeps_order_current_and_last() {
    let mut core = core();
    let s = new_session(&mut core, "s");
    let mut tabs = Vec::new();
    for idx in [3, 7, 9] {
        let t = new_tab(&mut core);
        session::attach(&mut core, s, t, idx).unwrap();
        tabs.push(t);
    }
    session::select(&mut core, s, 7);
    session::select(&mut core, s, 9);
    session::renumber_windows(&mut core, s);
    assert_eq!(indexes(&core, s), vec![0, 1, 2]);
    assert_eq!(core.sessions[&s].current, Some(2));
    assert_eq!(core.sessions[&s].tabs[&0].tab, tabs[0]);
    assert_eq!(core.sessions[&s].last, vec![1]);
    for t in &tabs {
        assert_eq!(core.tabs[t].references, 1);
        assert_eq!(core.tabs[t].winlinks.len(), 1);
    }
}

#[test]
fn shuffle_up_makes_room() {
    let mut core = core();
    let s = new_session(&mut core, "s");
    let mut tabs = Vec::new();
    for _ in 0..3 {
        let t = new_tab(&mut core);
        session::attach(&mut core, s, t, -1).unwrap();
        tabs.push(t);
    }
    session::select(&mut core, s, 2);
    assert_eq!(winlink::shuffle_up(&mut core, s, Some(0), false), Some(1));
    assert_eq!(indexes(&core, s), vec![0, 2, 3]);
    assert_eq!(core.sessions[&s].tabs[&3].tab, tabs[2]);
    assert_eq!(
        core.sessions[&s].current,
        Some(3),
        "the current tab moved with it"
    );
    assert_eq!(core.tabs[&tabs[2]].winlinks, vec![(s, 3)]);
    assert_eq!(winlink::shuffle_up(&mut core, s, Some(0), true), Some(0));
    assert_eq!(indexes(&core, s), vec![1, 2, 3]);
}

#[test]
fn printable_flags_say_current_and_last() {
    let mut core = core();
    let s = new_session(&mut core, "s");
    for _ in 0..2 {
        let t = new_tab(&mut core);
        session::attach(&mut core, s, t, -1).unwrap();
    }
    session::select(&mut core, s, 0);
    session::select(&mut core, s, 1);
    assert_eq!(tab::printable_flags(&core, s, 1, false), "*");
    assert_eq!(tab::printable_flags(&core, s, 0, false), "-");
    core.sessions
        .get_mut(&s)
        .unwrap()
        .tabs
        .get_mut(&0)
        .unwrap()
        .flags |= super::session::WINLINK_ACTIVITY;
    assert_eq!(tab::printable_flags(&core, s, 0, true), "##-");
}

#[test]
fn next_session_passes_over_hidden_ones() {
    let mut core = core();
    let a = new_session(&mut core, "a");
    let b = new_session(&mut core, "b");
    let c = new_session(&mut core, "c");
    core.sessions.get_mut(&b).unwrap().flags |= super::session::SESSION_HIDDEN;
    let crit = super::sort::Criteria::new(super::sort::Order::Index, false);
    assert_eq!(session::next_session(&core, a, &crit), Some(c));
    assert_eq!(session::next_session(&core, c, &crit), Some(a));
    assert_eq!(session::previous_session(&core, a, &crit), Some(c));
    let byname = super::sort::Criteria::new(super::sort::Order::Name, true);
    assert_eq!(super::sort::sessions(&core, &byname), vec![c, b, a]);
}

#[test]
fn paste_buffers_name_limit_and_rename() {
    let mut core = core();
    crate::options::set_number(&mut core, crate::options::Place::Server, "buffer-limit", 2);
    super::paste::add(&mut core, None, b"one".to_vec());
    super::paste::add(&mut core, None, b"two".to_vec());
    super::paste::add(&mut core, None, b"".to_vec());
    super::paste::add(&mut core, None, b"three".to_vec());
    let names: Vec<String> = core.buffers.walk().iter().map(|b| b.name.clone()).collect();
    assert_eq!(
        names,
        vec!["buffer2", "buffer1"],
        "the oldest automatic went"
    );
    assert_eq!(
        super::paste::rename(&mut core, Some("buffer9"), Some("x")),
        Err("no buffer buffer9".into())
    );
    assert_eq!(
        super::paste::rename(&mut core, Some("buffer1"), Some("")),
        Err("new name is empty".into())
    );
    super::paste::rename(&mut core, Some("buffer1"), Some("kept")).unwrap();
    assert!(!core.buffers.get("kept").unwrap().automatic);
    assert_eq!(core.buffers.top().unwrap().name, "buffer2");
    assert_eq!(
        super::paste::set(&mut core, b"v".to_vec(), Some("")),
        Err("empty buffer name".into())
    );
    super::paste::set(&mut core, b"v".to_vec(), Some("kept")).unwrap();
    assert_eq!(core.buffers.get("kept").unwrap().data, b"v");
    assert_eq!(core.buffers.walk()[0].name, "kept", "newest first");

    // The move carries them as they are.
    let mut w = crate::restore::handover::Writer::new();
    super::paste::upgrade_save(&core, &mut w);
    let mut other = self::core();
    let mut r = crate::restore::handover::Reader::new(&w.bytes);
    super::paste::upgrade_restore(&mut other, &mut r).unwrap();
    assert_eq!(other.buffers.buffers, core.buffers.buffers);
    assert_eq!(other.buffers.next_index, core.buffers.next_index);
    assert_eq!(other.buffers.num_automatic, 1);
}

#[test]
fn environment_changes_are_told_once_config_has_finished() {
    use super::environment::{change, Change, Which};
    use std::sync::{Arc, Mutex};
    let mut core = core();
    let seen = Arc::new(Mutex::new(Vec::new()));
    let s2 = seen.clone();
    core.registry.listen(Box::new(move |_, e| {
        if let crate::events::Event::EnvironmentChanged { name, value, .. } = e {
            s2.lock().unwrap().push((name.clone(), value.clone()));
        }
    }));
    change(&mut core, Which::Global, "A", Change::Set, 0, Some("1"));
    assert!(
        seen.lock().unwrap().is_empty(),
        "the startup config's are the start"
    );
    core.config_finished = true;
    change(&mut core, Which::Global, "A", Change::Set, 0, Some("1"));
    change(&mut core, Which::Global, "A", Change::Set, 0, Some("2"));
    change(
        &mut core,
        Which::Global,
        "H",
        Change::Set,
        super::environment::HIDDEN,
        Some("x"),
    );
    change(&mut core, Which::Global, "A", Change::Remove, 0, None);
    assert_eq!(
        *seen.lock().unwrap(),
        vec![
            ("A".to_string(), Some("2".to_string())),
            ("A".to_string(), None)
        ]
    );
}

/// A pane known to the core but not in its tab's list, so the layout code can split and
/// place its cell while fix_panes (which resizes screens: S1's screen.c, not landed) skips it.
fn loose_pane(core: &mut Core, t: TabId) -> PaneId {
    let id = PaneId(core.next.pane);
    core.next.pane += 1;
    let screen = |sx, sy| crate::screen::Screen::new(sx, sy, 0);
    core.panes.insert(
        id,
        super::Pane {
            id,
            tab: t,
            active_point: 0,
            options: Default::default(),
            layout_cell: None,
            saved_layout_cell: None,
            sx: 80,
            sy: 24,
            xoff: 0,
            yoff: 0,
            flags: 0,
            sb_slider_y: 0,
            sb_slider_h: 0,
            words: Vec::new(),
            shell: None,
            cwd: None,
            start_environment: None,
            session_set_command: None,
            pid: None,
            tty: String::new(),
            status: ordos_platform::process::ExitStatus::Exited(0),
            dead_time: None,
            pty: None,
            resize_queue: Vec::new(),
            input: None,
            kitty: Default::default(),
            at_spare_row: u32::MAX,
            base: screen(80, 24),
            held: None,
            status_screen: screen(1, 1),
            status_size: 0,
            modes: Vec::new(),
            cached_cell: Default::default(),
            cached_active_cell: Default::default(),
            last_theme: Default::default(),
            searchstr: None,
            searchregex: false,
            border_cell: None,
            control_bg: -1,
            control_fg: -1,
            scrollbar_style: crate::screen::style::scrollbar_style(None),
            palette: crate::screen::colour::Palette::new(),
            pipe: None,
            pipe_output: false,
        },
    );
    id
}

fn dump(core: &Core, t: TabId) -> String {
    let root = core.tabs[&t].layout.root.unwrap();
    super::layout_custom::dump(core, t, root).unwrap()
}

#[test]
fn a_split_halves_the_cell_and_closing_merges_it_back() {
    use super::layout::{self, LayoutType};
    let mut core = core();
    let t = new_tab(&mut core);
    let p0 = loose_pane(&mut core, t);
    layout::init(&mut core, t, p0);
    assert_eq!(dump(&core, t), "b25d,80x24,0,0,0");

    let lc = layout::split_pane(&mut core, p0, LayoutType::LeftRight, None, 0).expect("room");
    let p1 = loose_pane(&mut core, t);
    layout::assign_pane(&mut core, t, lc, p1, false);
    // tmux splits 80 as 40, a border, 39.
    let text = dump(&core, t);
    assert_eq!(&text[5..], "80x24,0,0{40x24,0,0,0,39x24,41,0,1}");
    assert_eq!(
        text[..4],
        format!("{:04x}", super::layout_custom::checksum(&text[5..]))
    );

    // A split below the right pane nests a top-bottom cell: 24 rows as 12, a border, 11.
    let lc2 = layout::split_pane(&mut core, p1, LayoutType::TopBottom, None, 0).expect("room");
    let p2 = loose_pane(&mut core, t);
    layout::assign_pane(&mut core, t, lc2, p2, false);
    assert_eq!(
        &dump(&core, t)[5..],
        "80x24,0,0{40x24,0,0,0,39x24,41,0[39x12,41,0,1,39x11,41,13,2]}"
    );

    // Closing the bottom pane gives its rows back; closing the right gives its columns.
    layout::close_pane(&mut core, p2);
    assert_eq!(&dump(&core, t)[5..], "80x24,0,0{40x24,0,0,0,39x24,41,0,1}");
    layout::close_pane(&mut core, p1);
    assert_eq!(dump(&core, t), "b25d,80x24,0,0,0");
}

#[test]
fn a_split_needs_room_and_takes_a_size() {
    use super::layout::{self, LayoutType};
    let mut core = core();
    let t = tab::create(&mut core, 2, 2, 0, 0);
    let p0 = loose_pane(&mut core, t);
    layout::init(&mut core, t, p0);
    assert!(
        layout::split_pane(&mut core, p0, LayoutType::LeftRight, None, 0).is_none(),
        "2 columns can't split"
    );

    let t = new_tab(&mut core);
    let p0 = loose_pane(&mut core, t);
    layout::init(&mut core, t, p0);
    let lc = layout::split_pane(&mut core, p0, LayoutType::LeftRight, Some(10), 0).unwrap();
    let p1 = loose_pane(&mut core, t);
    layout::assign_pane(&mut core, t, lc, p1, false);
    // Pane 0 went to the 2x2 tab, so these are 1 and 2.
    assert_eq!(&dump(&core, t)[5..], "80x24,0,0{69x24,0,0,1,10x24,70,0,2}");
}

#[test]
fn a_layout_string_round_trips_and_spreads_evenly() {
    use super::layout::{self, LayoutType};
    let mut core = core();
    let t = new_tab(&mut core);
    let p0 = loose_pane(&mut core, t);
    layout::init(&mut core, t, p0);
    for _ in 0..2 {
        let lc = layout::split_pane(&mut core, p0, LayoutType::LeftRight, None, 0).unwrap();
        let p = loose_pane(&mut core, t);
        layout::assign_pane(&mut core, t, lc, p, false);
    }
    let root = core.tabs[&t].layout.root.unwrap();
    assert!(layout::spread_cell(&mut core, t, root));
    layout::fix_offsets(&mut core, t);
    // The second split went beside pane 0 (20, 19, 39 wide); spread, 80 is three of 26 and
    // two borders.
    assert_eq!(
        &dump(&core, t)[5..],
        "80x24,0,0{26x24,0,0,0,26x24,27,0,2,26x24,54,0,1}"
    );
    assert!(!layout::spread_cell(&mut core, t, root), "already even");
}

/// `pane pipe -I` alone: the pipe's job gets nothing of what the pane's program writes
/// (the C gave it /dev/null for its input); with -O it gets every byte.
#[test]
fn a_pipe_gets_the_panes_output_only_with_its_flag() {
    let mut core = core();
    new_session(&mut core, "s");
    let t = new_tab(&mut core);
    let p = loose_pane(&mut core, t);
    let job = super::job::insert_recording(&mut core);
    core.panes.get_mut(&p).unwrap().pipe = Some(job);

    core.panes.get_mut(&p).unwrap().pipe_output = false;
    super::pane::pipe_output(&mut core, p, b"not for the pipe");
    assert_eq!(super::job::recorded(&core, job), b"");

    core.panes.get_mut(&p).unwrap().pipe_output = true;
    super::pane::pipe_output(&mut core, p, b"for the pipe");
    assert_eq!(super::job::recorded(&core, job), b"for the pipe");
}
