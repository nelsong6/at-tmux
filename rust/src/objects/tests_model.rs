//! S3's model tests left for chunk 5: paste buffers, the environment's changes and a pane's pipe,
//! on a real core with the option table's defaults. The rest are C (test/model_test.c, ix/sessions
//! chunk 4, ORD-297).

use super::{session, tab, Environment};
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
