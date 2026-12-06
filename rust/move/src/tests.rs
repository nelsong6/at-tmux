//! The move's tests: a fake world (every Host call recorded, its answers set by the test)
//! and fake parts, each case pinning what conductor.c or server-move.c does.

use crate::conductor::{self, Conductor, Phase};
use crate::host::*;
use crate::world::{self, Tell, World};
use at_language::{MoveAnswer, MoveOutcome, Moving, OrdosMove, RoleMove, RoleRestored};
use ordos_platform::keys::KeyCode;
use ordos_sessions::ids::{ClientId, PaneId};
use ordos_sessions::restore::handover::{self, HandoverPart, Reader, Writer};
use ordos_sessions::Core;
use std::collections::{BTreeMap, BTreeSet};
use std::sync::{Arc, Mutex};
use std::time::Duration;

fn core() -> Core {
    Core::new(ordos_platform::reactor::Reactor::new())
}

#[derive(Default)]
struct Fake {
    log: Vec<String>,
    messages: Vec<String>,
    running: Vec<Running>,
    instances: BTreeMap<u32, (u64, Readiness)>,
    held: BTreeSet<u32>,
    /// Instances (or pids, for watch_end_pid) that have ended already.
    ended: BTreeMap<u64, Started>,
    watches: Vec<(u64, Token)>,
    unwatched: Vec<Token>,
    expects: Vec<(PaneId, Token)>,
    starts: Vec<Vec<String>>,
    next_pid: u32,
    stopped: Vec<u32>,
    moving: Vec<(u32, Moving)>,
    listening: u32,
    coming: Vec<u32>,
    remain: BTreeMap<PaneId, i64>,
    pane_pids: BTreeMap<PaneId, u32>,
    respawns: Vec<(PaneId, Vec<String>)>,
    focused: BTreeSet<ClientId>,
    menus: Vec<(ClientId, String, Token)>,
    replaced: Vec<ClientId>,
    timers: Vec<(Token, Duration)>,
    prints: Vec<(u64, String)>,
    errors: Vec<(u64, String)>,
    answers: Vec<(u64, MoveAnswer)>,
    continued: Vec<u64>,
    waited: Vec<(Token, Result<MoveAnswer, String>)>,
    windows: Vec<Vec<String>>,
    world_file: Option<String>,
    server_options: BTreeMap<String, String>,
    exited: BTreeSet<PaneId>,
    gone_panes: BTreeSet<PaneId>,
    destroyed: Vec<PaneId>,
}

struct Host1 {
    core: Core,
    f: Fake,
}

impl Host1 {
    fn new() -> Self {
        Host1 {
            core: core(),
            f: Fake { next_pid: 1000, listening: 1, world_file: Some("ordos.exe".into()), ..Default::default() },
        }
    }
}

impl Host for Host1 {
    fn core(&mut self) -> &mut Core {
        &mut self.core
    }
    fn log_event(&mut self, what: &str, fields: &[(&str, Option<&str>)]) {
        let mut line = what.to_string();
        for (k, v) in fields {
            if let Some(v) = v {
                line.push_str(&format!(" {k}={v}"));
            }
        }
        self.f.log.push(line);
    }
    fn log_debug(&mut self, _: &str) {}
    fn message(&mut self, text: &str) {
        self.f.messages.push(text.into());
    }
    fn log_level(&self) -> u32 {
        0
    }
    fn clock(&self, _: std::time::SystemTime) -> String {
        "12:00:00".into()
    }
    fn socket_path(&self) -> String {
        "/s/at".into()
    }
    fn socket_label(&self) -> String {
        "at".into()
    }
    fn protocol_version(&self) -> u32 {
        8
    }
    fn self_path(&self) -> Option<String> {
        Some("/new/ordos.exe".into())
    }
    fn world_file(&self) -> Option<String> {
        self.f.world_file.clone()
    }
    fn process_alive(&self, _: u32) -> bool {
        true
    }
    fn raise_ending(&mut self, _: &str) {}
    fn move_soon(&mut self) {
        self.f.timers.push((0, Duration::ZERO));
    }
    fn timer(&mut self, token: Token, after: Duration) {
        self.f.timers.push((token, after));
    }
    fn cancel_timer(&mut self, _: Token) {}
    fn running(&mut self) -> Vec<Running> {
        self.f.running.clone()
    }
    fn instance(&self, pid: u32) -> Option<(u64, Readiness)> {
        self.f.instances.get(&pid).copied()
    }
    fn held(&self, pid: u32) -> bool {
        self.f.held.contains(&pid)
    }
    fn watch(&mut self, id: u64, _: WatchFor, _: u32, token: Token) -> Watch {
        if let Some(ss) = self.f.ended.get(&id) {
            return Watch::Ended(ss.clone());
        }
        self.f.watches.push((id, token));
        Watch::Watching
    }
    fn watch_end_pid(&mut self, pid: u32, token: Token) -> Watch {
        self.watch(pid as u64, WatchFor::End, 0, token)
    }
    fn unwatch(&mut self, token: Token) {
        self.f.unwatched.push(token);
    }
    fn expect_pane(&mut self, pane: PaneId, _: Readiness, token: Token) {
        self.f.expects.push((pane, token));
    }
    fn expecting(&self, token: Token) -> bool {
        self.f.expects.iter().any(|(_, t)| *t == token)
    }
    fn start(&mut self, words: &[String], _: Readiness) -> Result<(u32, u64), String> {
        self.f.starts.push(words.to_vec());
        self.f.next_pid += 1;
        Ok((self.f.next_pid, self.f.next_pid as u64 + 50_000))
    }
    fn stop(&mut self, pid: u32) {
        self.f.stopped.push(pid);
    }
    fn resident_move(&mut self, _: u32, _: &str, _: Token) -> Result<u32, String> {
        Ok(4242)
    }
    fn start_window(&mut self, words: &[String]) -> Result<u32, String> {
        self.f.windows.push(words.to_vec());
        Ok(77)
    }
    fn tell_moving(&mut self, pid: u32, moving: Moving) -> u32 {
        self.f.moving.push((pid, moving));
        self.f.listening
    }
    fn answer_wait(&mut self, token: Token, answer: Result<MoveAnswer, String>) {
        self.f.waited.push((token, answer));
    }
    fn windows_coming(&mut self, n: u32) {
        self.f.coming.push(n);
    }
    fn pane_option(&self, _: PaneId, _: &str) -> Option<String> {
        None
    }
    fn pane_number(&self, pane: PaneId, _: &str) -> i64 {
        self.f.remain.get(&pane).copied().unwrap_or(0)
    }
    fn set_pane_number(&mut self, pane: PaneId, _: &str, value: i64) {
        self.f.remain.insert(pane, value);
    }
    fn pane_respawn(&mut self, pane: PaneId, words: &[String], _: Option<u64>) -> Result<(), String> {
        self.f.respawns.push((pane, words.to_vec()));
        Ok(())
    }
    fn pane_pid(&self, pane: PaneId) -> Option<u32> {
        self.f.pane_pids.get(&pane).copied()
    }
    fn pane_is_exited(&self, pane: PaneId) -> bool {
        self.f.exited.contains(&pane)
    }
    fn pane_exists(&self, pane: PaneId) -> bool {
        !self.f.gone_panes.contains(&pane)
    }
    fn pane_destroy(&mut self, pane: PaneId) {
        self.f.destroyed.push(pane);
    }
    fn server_option(&self, name: &str) -> Option<String> {
        self.f.server_options.get(name).cloned()
    }
    fn set_server_option(&mut self, name: &str, value: &str) {
        self.f.server_options.insert(name.into(), value.into());
    }
    fn remove_server_option(&mut self, name: &str) {
        self.f.server_options.remove(name);
    }
    fn client_name(&self, c: ClientId) -> String {
        format!("client-{}", c.0)
    }
    fn client_gone(&self, _: ClientId) -> bool {
        false
    }
    fn client_focused(&self, c: ClientId) -> bool {
        self.f.focused.contains(&c)
    }
    fn client_hold(&mut self, _: ClientId) {}
    fn client_release(&mut self, _: ClientId) {}
    fn client_replace(&mut self, c: ClientId) {
        self.f.replaced.push(c);
    }
    fn client_clear_overlay(&mut self, _: ClientId) {}
    fn client_menu(&mut self, c: ClientId, title: &str, _: &[MenuLine], token: Token) -> bool {
        self.f.menus.push((c, title.into(), token));
        true
    }
    fn item_client(&mut self, _: u64) -> Option<ClientId> {
        None
    }
    fn item_print(&mut self, item: u64, text: &str) {
        self.f.prints.push((item, text.into()));
    }
    fn item_error(&mut self, item: u64, text: &str) {
        self.f.errors.push((item, text.into()));
    }
    fn item_answer(&mut self, item: u64, answer: MoveAnswer) {
        self.f.answers.push((item, answer));
    }
    fn item_continue(&mut self, item: u64) {
        self.f.continued.push(item);
    }
}

// ------------------------------------------------------------------ the conductor

/// A part that writes its name and records what the conductor asks of it.
struct Part {
    name: &'static str,
    version: u32,
    oldest: u32,
    empty: bool,
    busy: Option<String>,
    calls: Arc<Mutex<Vec<String>>>,
}

impl HandoverPart for Part {
    fn name(&self) -> &'static str {
        self.name
    }
    fn version(&self) -> u32 {
        self.version
    }
    fn oldest(&self) -> u32 {
        self.oldest
    }
    fn may_start_empty(&self) -> bool {
        self.empty
    }
    fn busy(&self, _: &Core) -> Option<String> {
        self.busy.clone()
    }
    fn prepare(&mut self, _: &mut Core) -> Result<(), String> {
        self.calls.lock().unwrap().push(format!("prepare {}", self.name));
        Ok(())
    }
    fn quiesce(&mut self, _: &mut Core) -> Result<(), String> {
        self.calls.lock().unwrap().push(format!("quiesce {}", self.name));
        Ok(())
    }
    fn save(&mut self, _: &mut Core, w: &mut Writer) -> Result<(), String> {
        w.str(Some(self.name));
        Ok(())
    }
    fn failed(&mut self, _: &mut Core, cause: &str) {
        self.calls.lock().unwrap().push(format!("failed {} {cause}", self.name));
    }
    fn restore(&mut self, _: &mut Core, r: &mut Reader<'_>, version: u32) -> Result<(), String> {
        let got = r.str().map_err(|e| e.to_string())?.unwrap_or_default();
        self.calls.lock().unwrap().push(format!("restore {} {version:#x} {got}", self.name));
        Ok(())
    }
    fn adopt(&mut self, _: &mut Core) -> Result<(), String> {
        self.calls.lock().unwrap().push(format!("adopt {}", self.name));
        Ok(())
    }
    fn start(&mut self, _: &mut Core) {
        self.calls.lock().unwrap().push(format!("start {}", self.name));
    }
    fn moved(&mut self, _: &mut Core) {
        self.calls.lock().unwrap().push(format!("moved {}", self.name));
    }
    fn resume(&mut self, _: &mut Core) {
        self.calls.lock().unwrap().push(format!("resume {}", self.name));
    }
}

const NAMES: [&str; 6] = ["move", "roles", "window", "requests", "sessions", "platform"];

/// A host whose core has every part the order names, registered in an order of their own.
fn with_parts() -> (Host1, Arc<Mutex<Vec<String>>>) {
    let mut h = Host1::new();
    let calls = Arc::new(Mutex::new(Vec::new()));
    for name in NAMES {
        h.core.registry.part(Box::new(Part {
            name,
            version: 2,
            oldest: 1,
            empty: false,
            busy: None,
            calls: calls.clone(),
        }));
    }
    (h, calls)
}

fn taken(calls: &Arc<Mutex<Vec<String>>>) -> Vec<String> {
    std::mem::take(&mut *calls.lock().unwrap())
}

#[test]
fn the_order_names_every_part_and_every_part_has_a_place() {
    let (mut h, _) = with_parts();
    conductor::check_order(&h.core).unwrap();
    let calls = Arc::new(Mutex::new(Vec::new()));
    h.core.registry.part(Box::new(Part { name: "tuner", version: 1, oldest: 1, empty: false, busy: None, calls }));
    assert_eq!(
        conductor::check_order(&h.core).unwrap_err(),
        "hand-over part tuner has no place in the move's order"
    );
    let mut h = Host1::new();
    assert_eq!(
        conductor::check_order(&h.core).unwrap_err(),
        "the move's order names platform, which no piece registered"
    );
    h.core.registry.parts.clear();
}

#[test]
fn every_phase_asks_the_parts_in_its_order() {
    let (mut h, calls) = with_parts();
    conductor::prepare(&mut h.core, Phase::Quiesce).unwrap();
    conductor::resume(&mut h.core);
    conductor::failed(&mut h.core, "x");
    assert_eq!(
        taken(&calls),
        [
            "quiesce sessions",
            "resume move",
            "resume roles",
            "resume window",
            "resume requests",
            "resume sessions",
            "resume platform",
            "failed requests x",
            "failed roles x",
            "failed move x",
        ]
    );
}

#[test]
fn busy_is_the_first_reason_in_the_busy_order() {
    let mut h = Host1::new();
    let calls = Arc::new(Mutex::new(Vec::new()));
    for (name, busy) in [("requests", Some("a tool's request")), ("sessions", Some("a menu is open")), ("platform", None)] {
        h.core.registry.part(Box::new(Part { name, version: 1, oldest: 1, empty: false, busy: busy.map(String::from), calls: calls.clone() }));
    }
    assert_eq!(conductor::busy(&h.core).as_deref(), Some("a menu is open"));
}

/// The stream is the C's: the frame, then each part's name, version and bytes in the save
/// order.
#[test]
fn the_stream_is_framed_as_the_c_frames_it() {
    let (mut h, _) = with_parts();
    let mut w = Writer::new();
    conductor::save(&mut h, &mut w).unwrap();
    let mut want = Writer::new();
    want.str(Some("ordos-move"));
    want.u32(6);
    want.u32(8);
    want.u32(6);
    for name in Phase::Save.order() {
        let mut pw = Writer::new();
        pw.str(Some(name));
        want.str(Some(name));
        want.u32(2);
        want.data(&pw.bytes);
    }
    assert_eq!(w.bytes, want.bytes);
}

#[test]
fn a_stream_is_taken_over_part_by_part_in_the_restore_order() {
    let (mut old, _) = with_parts();
    let mut w = Writer::new();
    conductor::save(&mut old, &mut w).unwrap();
    let (mut new, calls) = with_parts();
    conductor::take_over(&mut new, &w.bytes).unwrap();
    conductor::started(&mut new.core);
    assert_eq!(
        taken(&calls),
        [
            "restore platform 0x2 platform",
            "restore sessions 0x2 sessions",
            "restore requests 0x2 requests",
            "restore window 0x2 window",
            "restore roles 0x2 roles",
            "restore move 0x2 move",
            "adopt platform",
            "adopt roles",
            "adopt sessions",
            "start sessions",
            "moved roles",
            "moved sessions",
            "moved requests",
            "moved move",
        ]
    );
}

fn frame(magic: &str, version: u32, protocol: u32) -> Writer {
    let mut w = Writer::new();
    w.str(Some(magic));
    w.u32(version);
    w.u32(protocol);
    w
}

#[test]
fn a_stream_this_build_cannot_read_is_refused_with_why() {
    let (mut h, _) = with_parts();
    let refuse = |h: &mut Host1, w: &Writer| conductor::take_over(h, &w.bytes).unwrap_err();
    assert_eq!(refuse(&mut h, &frame("nope", 6, 8)), "not a move's state");
    assert_eq!(refuse(&mut h, &frame("ordos-move", 7, 8)), "state version 7 is not 6");
    assert_eq!(refuse(&mut h, &frame("tmux-upgrade", 4, 8)), "state version 4 is not 5");
    assert_eq!(refuse(&mut h, &frame("ordos-move", 6, 7)), "clients use protocol 7, not 8");
    let mut w = frame("ordos-move", 6, 8);
    w.u32(1);
    w.str(Some("tuner"));
    w.u32(1);
    w.data(&[]);
    assert_eq!(refuse(&mut h, &w), "the old build handed over tuner, which this build has no piece for");
    let mut w = frame("ordos-move", 6, 8);
    w.u32(1);
    w.str(Some("roles"));
    w.u32(3);
    w.data(&[]);
    assert_eq!(refuse(&mut h, &w), "roles is version 3, this build reads 1 to 2");
    let mut w = frame("ordos-move", 6, 8);
    w.u32(1);
    w.str(Some("roles"));
    w.u32(1);
    w.data(&[]);
    assert_eq!(refuse(&mut h, &w), "the old build handed over no platform");
    let mut w = frame("ordos-move", 6, 8);
    w.u32(40);
    assert_eq!(refuse(&mut h, &w), "can't read the parts");
}

/// A part that may start empty is left as a fresh server has it.
#[test]
fn a_part_the_stream_lacks_starts_empty_if_it_may() {
    let mut h = Host1::new();
    let calls = Arc::new(Mutex::new(Vec::new()));
    for name in NAMES {
        h.core.registry.part(Box::new(Part { name, version: 1, oldest: 1, empty: name == "window", busy: None, calls: calls.clone() }));
    }
    let mut w = frame("ordos-move", 6, 8);
    let others: Vec<&str> = NAMES.iter().copied().filter(|n| *n != "window").collect();
    w.u32(others.len() as u32);
    for name in others {
        let mut pw = Writer::new();
        pw.str(Some(name));
        w.str(Some(name));
        w.u32(1);
        w.data(&pw.bytes);
    }
    conductor::take_over(&mut h, &w.bytes).unwrap();
    assert!(!taken(&calls).iter().any(|c| c.starts_with("restore window")));
}

/// The cutover's bridge: a tmux-upgrade stream's body is the sessions part's, read at
/// OLD_STREAM plus 5; every other part restores from nothing at that version.
#[test]
fn a_version_5_stream_is_the_sessions_parts_alone() {
    let (mut h, calls) = with_parts();
    let mut w = frame("tmux-upgrade", 5, 8);
    w.str(Some("the sessions role's state"));
    conductor::take_over(&mut h, &w.bytes).unwrap();
    let v = handover::OLD_STREAM | 5;
    let calls = taken(&calls);
    assert_eq!(calls[0], format!("restore platform {v:#x} "));
    assert_eq!(calls[1], format!("restore sessions {v:#x} the sessions role's state"));
    assert_eq!(calls[5], format!("restore move {v:#x} "));
}

#[test]
fn a_move_waits_for_a_quiet_moment_saying_why_once() {
    let mut h = Host1::new();
    let calls = Arc::new(Mutex::new(Vec::new()));
    h.core.registry.part(Box::new(Part { name: "sessions", version: 1, oldest: 1, empty: false, busy: Some("a menu is open".into()), calls }));
    let mut c = Conductor::default();
    assert_eq!(c.request(&mut h, "/no/such/ordos").unwrap_err(), "no such file: /no/such/ordos");
    let exe = std::env::current_exe().unwrap().to_string_lossy().into_owned();
    c.request(&mut h, &exe).unwrap();
    assert_eq!(c.status(), "waiting");
    assert_eq!(h.f.timers, [(0, Duration::ZERO)]);
    c.run_now(&mut h);
    assert_eq!(c.status(), "waiting: a menu is open");
    c.loop_pass(&mut h);
    c.loop_pass(&mut h);
    let waits: Vec<_> = h.f.log.iter().filter(|l| l.starts_with("upgrade-server waits")).collect();
    assert_eq!(waits, ["upgrade-server waits for=a menu is open since=12:00:00"]);
    // Quiet now: it goes on, saying after what, and runs from the loop.
    h.core.registry.parts.clear();
    h.f.timers.clear();
    c.loop_pass(&mut h);
    assert!(h.f.log.contains(&"upgrade-server goes on after=a menu is open".to_string()));
    assert_eq!(h.f.timers, [(0, Duration::ZERO)]);
}

/// A move that fails before the new build starts carries on, saying why in the status, the
/// message log and to the parts that wait on it.
#[test]
fn a_failed_move_carries_on_and_says_why() {
    let mut h = Host1::new();
    let calls = Arc::new(Mutex::new(Vec::new()));
    h.core.registry.part(Box::new(Part { name: "requests", version: 1, oldest: 1, empty: false, busy: None, calls: calls.clone() }));
    let mut c = Conductor::default();
    let exe = std::env::current_exe().unwrap().to_string_lossy().into_owned();
    c.request(&mut h, &exe).unwrap();
    c.run_now(&mut h);
    let why = "the move's order names platform, which no piece registered";
    assert_eq!(c.status(), format!("failed: {why}"));
    assert_eq!(h.f.messages, [format!("upgrade to {exe} failed: {why}")]);
    assert_eq!(taken(&calls), [format!("failed requests {why}")]);
    assert!(c.asked().is_none());
}

// ------------------------------------------------------------------ the world's move

fn req(folder: &str, changed: &[&str]) -> OrdosMove {
    OrdosMove {
        folder: folder.into(),
        changed: changed.iter().map(|s| s.to_string()).collect(),
        ..Default::default()
    }
}

fn role(role: &str, pid: u32, folder: &str) -> Running {
    Running {
        role: role.into(),
        pid,
        folder: folder.into(),
        file: "ordos.exe".into(),
        words: vec![format!("{folder}{}ordos.exe", world::SEP), role.into(), "--x".into()],
        ..Default::default()
    }
}

fn outcomes(m: &MoveAnswer) -> Vec<(String, &'static str, String)> {
    m.roles.iter().map(|r| (r.role.clone(), world::outcome_name(r.outcome), r.reason.clone())).collect()
}

#[test]
fn words_on_the_new_build() {
    let sep = world::SEP;
    let r = Running { role: "kb".into(), file: "kb.exe".into(), words: vec!["/old/kb.exe".into(), "search".into()], ..Default::default() };
    assert_eq!(world::new_words(&r, "/new", Some("ordos.exe")), [format!("/new{sep}ordos.exe"), "kb".into(), "search".into()]);
    let r = Running { role: "tuner".into(), file: "Ordos.EXE".into(), words: vec!["/old/Ordos.EXE".into(), "tuner".into()], ..Default::default() };
    // The same file whatever its case on Windows; on Linux another name, so the role goes
    // first. Either way it starts from the new build's world file.
    assert_eq!(world::new_words(&r, "/new", Some("ordos.exe"))[0], format!("/new{sep}ordos.exe"));
    assert_eq!(world::new_words(&r, "/new", None)[0], format!("/new{sep}Ordos.EXE"));
    assert_eq!(world::file_stem("C:\\b\\KB.exe"), if cfg!(windows) { "kb" } else { "KB" });
    assert_eq!(world::window_words(&["a".into(), "--behind".into(), "b".into()], false), "a\tb");
    assert_eq!(world::window_words(&["a".into()], true), "a\t--behind");
    assert_eq!(world::tab_words("a\tb c"), ["a", "b c"]);
}

/// The carried answer is protobuf's bytes in hex, as protobuf-c packs them (fields in number
/// order, defaults left out), so a C build and a Rust one read each other's.
#[test]
fn the_carried_answer_is_the_c_hex() {
    let m = MoveAnswer {
        roles: vec![RoleMove { role: "x".into(), outcome: MoveOutcome::MoveMoved as i32, ..Default::default() }],
        build: "b".into(),
        r#move: 3,
    };
    let text = world::answer_text(&m);
    assert_eq!(text, "3 0a050a01781001120162" .to_string() + "1803");
    assert_eq!(world::parse_answer(&text), (3, Some(m)));
    assert_eq!(world::parse_answer("7 abc"), (7, None));
    assert_eq!(world::parse_answer("x"), (0, None));
}

#[test]
fn a_move_with_nothing_to_wait_for_answers_at_once() {
    let mut h = Host1::new();
    h.f.running = vec![role("tuner", 10, "/new"), role("kb", 11, "/old"), role("feed", 12, "/old"), role("shows", 13, "/old")];
    h.f.held.insert(12);
    let mut w = World::default();
    let mut r = req("/new", &["tuner", "kb", "feed"]);
    r.kept = vec!["kb".into()];
    assert_eq!(w.move_world(&mut h, 1, &r), Ok(false));
    let (item, m) = &h.f.answers[0];
    assert_eq!(*item, 1);
    assert_eq!(m.r#move, 1);
    assert_eq!(m.build, "/new");
    let kept = "kept: it holds something a person started and stays on its build until it ends";
    assert_eq!(
        outcomes(m),
        [
            ("tuner".into(), "unchanged", String::new()),
            ("kb".into(), "kept", kept.into()),
            ("feed".into(), "kept", kept.into()),
        ]
    );
    assert_eq!(h.f.prints[0], (1, "tuner 10 unchanged".into()));
    assert_eq!(h.f.prints[1], (1, format!("kb 11 kept: {kept}")));
    // The next move is numbered on.
    assert_eq!(w.move_world(&mut h, 2, &req("/new", &[])), Ok(false));
    assert_eq!(h.f.answers[1].1.r#move, 2);
}

#[test]
fn a_bad_place_or_notice_is_refused() {
    let mut h = Host1::new();
    let mut w = World::default();
    let mut r = req("/new", &[]);
    r.window = "left".into();
    assert_eq!(w.move_world(&mut h, 1, &r).unwrap_err(), "-w is front or behind, not left");
    let mut r = req("/new", &[]);
    r.notice = Some(0);
    assert_eq!(w.move_world(&mut h, 1, &r).unwrap_err(), "notice too small");
    r.notice = Some(3601);
    assert_eq!(w.move_world(&mut h, 1, &r).unwrap_err(), "notice too large");
}

/// A pane role is respawned on the new build's file and has moved once its new copy is up.
#[test]
fn a_pane_role_moves_once_its_new_copy_is_up() {
    let mut h = Host1::new();
    let mut r = role("tuner", 20, "/old");
    r.pane = Some(PaneId(3));
    h.f.running = vec![r];
    let mut w = World::default();
    assert_eq!(w.move_world(&mut h, 5, &req("/new", &["tuner"])), Ok(true));
    let sep = world::SEP;
    assert_eq!(h.f.respawns, [(PaneId(3), vec![format!("/new{sep}ordos.exe"), "tuner".into(), "--x".into()])]);
    assert_eq!(h.f.remain[&PaneId(3)], 1, "held for its old copy");
    let (_, t) = h.f.expects[0];
    assert!(h.f.log.iter().any(|l| l.starts_with("move pending role=tuner waiting=pending since 12:00:00, waiting for its new copy to start")));
    w.told(&mut h, t, &Started { pid: 21, ..Default::default() });
    // Checked once the watch is done with it.
    let (check, _) = *h.f.timers.last().unwrap();
    assert_eq!(world::untoken(check).unwrap().0, Tell::CheckDue);
    assert!(h.f.answers.is_empty());
    w.told(&mut h, check, &Started::default());
    assert_eq!(h.f.continued, [5]);
    let m = &h.f.answers[0].1;
    assert_eq!(outcomes(m), [("tuner".into(), "moved", String::new())]);
    assert_eq!(m.roles[0].new_pid, 21);
    assert_eq!(h.f.remain[&PaneId(3)], 0, "remain-on-exit as it was");
    assert!(w.runs.is_empty());
}

/// A new copy that ends before it is up fails the role, and its old copy starts again from
/// the old build in its pane.
#[test]
fn a_failed_new_copy_brings_its_old_copy_back() {
    let mut h = Host1::new();
    let mut r = role("tuner", 20, "/old");
    r.pane = Some(PaneId(3));
    h.f.running = vec![r.clone()];
    let mut w = World::default();
    w.move_world(&mut h, 5, &req("/new", &["tuner"])).unwrap();
    let (_, t) = h.f.expects[0];
    let ended = Started { pid: 21, ended: true, exit: 2, how: "exited with status 2".into(), output: "bad config".into(), ..Default::default() };
    w.told(&mut h, t, &ended);
    let (restore, _) = *h.f.timers.last().unwrap();
    assert_eq!(world::untoken(restore).unwrap().0, Tell::Restore);
    w.told(&mut h, restore, &Started::default());
    assert_eq!(h.f.respawns[1], (PaneId(3), r.words.clone()));
    let (_, t) = *h.f.expects.last().unwrap();
    w.told(&mut h, t, &Started { pid: 22, ..Default::default() });
    let (check, _) = *h.f.timers.last().unwrap();
    w.told(&mut h, check, &Started::default());
    let m = &h.f.answers[0].1;
    assert_eq!(outcomes(m), [("tuner".into(), "failed", "its new copy exited with status 2 before it was up".into())]);
    assert_eq!(m.roles[0].exit, 2);
    assert_eq!(m.roles[0].output, "bad config");
    assert_eq!(m.roles[0].new_pid, 21);
    assert_eq!(m.roles[0].restored, RoleRestored::Running as i32);
    assert!(h.f.prints.contains(&(5, "tuner: its old build's copy runs again".into())));
}

/// A role that moves itself is told Moving; one not listening is respawned instead.
#[test]
fn a_role_that_moves_itself_is_told_moving() {
    let mut h = Host1::new();
    let mut r = role("at-claude", 30, "/old");
    r.pane = Some(PaneId(4));
    h.f.running = vec![r];
    let mut q = req("/new", &["at-claude"]);
    q.message = vec!["at-claude".into()];
    h.f.remain.insert(PaneId(4), 0);
    let mut w = World::default();
    // The move doesn't wait for it (ORD-64): answered pending at once, the command done.
    assert_eq!(w.move_world(&mut h, 1, &q), Ok(false));
    let sep = world::SEP;
    assert_eq!(h.f.moving, [(30, Moving { folder: "/new".into(), role: "at-claude".into(), exe: format!("/new{sep}ordos.exe") })]);
    assert!(h.f.respawns.is_empty());
    let waiting = "pending since 12:00:00, waiting for its successor to start; told Moving, it has started nothing yet to move it";
    assert!(h.f.log.iter().any(|l| l.contains(waiting)));
    let first = h.f.answers[0].1.clone();
    assert_eq!(
        outcomes(&first),
        [(
            "at-claude".into(),
            "pending",
            format!("it moves itself at its own moment, which the move doesn't wait for; {waiting}; ordos wait-move answers it")
        )]
    );
    assert!(h.f.continued.is_empty(), "answered in its own call, nothing to continue");
    // Its pane is held for the old copy, and marked with what it had.
    assert_eq!(h.f.remain[&PaneId(4)], 1);
    assert_eq!(h.f.server_options[world::MOVE_REMAIN], "4\t1\n");
    // wait-move answers what it has, the role pending, at once.
    assert_eq!(w.wait(1, 70), Ok(Some(first.clone())));
    // It asks the world to start its mover: the move waits for that, by count.
    let t = h.f.expects[0].1;
    w.start_asked(&mut h, 30, 600, "");
    assert!(h.f.log.last().unwrap().ends_with("or the 1 program it started to move it to end without one"));
    // Its mover ends with no successor started, its old copy still running: failed, the old
    // copy carrying on; wait-move reads it in the whole answer.
    h.f.pane_pids.insert(PaneId(4), 30);
    let mover = Started { id: 600, pid: 31, exit: 0, how: "exited with status 0".into(), words: vec!["at-claude".into(), "update".into()], ..Default::default() };
    let (_, mt) = *h.f.watches.last().unwrap();
    w.told(&mut h, mt, &mover);
    // Its pane is as it was as soon as it is answered.
    assert_eq!(h.f.remain[&PaneId(4)], 0);
    assert!(!h.f.server_options.contains_key(world::MOVE_REMAIN));
    let (check, _) = *h.f.timers.last().unwrap();
    w.told(&mut h, check, &Started::default());
    assert!(w.runs.is_empty(), "the run is whole and gone");
    assert!(w.last_done);
    let m = w.wait(1, 71).unwrap().unwrap();
    assert_eq!(
        outcomes(&m)[0].2,
        "told Moving, it started at-claude update (pid 31) to move it, which exited with status 0 without starting its successor; its old copy carries on"
    );
    assert_eq!(m.roles[0].restored, RoleRestored::Running as i32);
    assert!(h.f.unwatched.contains(&t));
    assert_eq!(h.f.answers.len(), 1, "the command was answered once");

    let mut h2 = Host1::new();
    h2.f.listening = 0;
    let mut r = role("at-claude", 30, "/old");
    r.pane = Some(PaneId(4));
    h2.f.running = vec![r];
    let mut w = World::default();
    assert_eq!(w.move_world(&mut h2, 1, &q), Ok(true));
    assert_eq!(h2.f.respawns.len(), 1, "not listening: respawned");
    assert_eq!(w.runs[0].pending, 1);
    // Its pane is marked once, with the value from before the move.
    assert_eq!(h2.f.server_options[world::MOVE_REMAIN], "4\t1\n");
}

/// The sessions role moves without waiting for a role that moves itself (ORD-64): the old
/// build answers both pending and hands over at once; the move's part carries the role (C's
/// line layout), which the new build takes, waits on and answers moved once its pane's next
/// program is up, putting its pane back. A pane an earlier move marked and no carried move
/// holds gets its value back.
#[test]
fn the_sessions_role_hands_over_with_a_role_that_moves_itself_pending() {
    let dir = std::env::temp_dir().join(format!("r5-nowait-{}", std::process::id()));
    std::fs::create_dir_all(&dir).unwrap();
    std::fs::write(dir.join("ordos.exe"), b"").unwrap();
    #[cfg(unix)]
    {
        use std::os::unix::fs::PermissionsExt;
        std::fs::set_permissions(dir.join("ordos.exe"), std::fs::Permissions::from_mode(0o755)).unwrap();
    }
    let folder = dir.to_string_lossy().into_owned();
    let mut h = Host1::new();
    let mut tui = role("tuimail", 30, "/old");
    tui.pane = Some(PaneId(4));
    h.f.running = vec![role("sessions", 1, "/old"), tui];
    h.f.remain.insert(PaneId(4), 2);
    let mut q = req(&folder, &["sessions", "tuimail"]);
    q.message = vec!["tuimail".into()];
    q.connected = vec!["tuimail".into()];
    let mut w = World::default();
    assert_eq!(w.move_world(&mut h, 9, &q), Ok(false), "answered at once");
    let first = h.f.answers[0].1.clone();
    let got: Vec<(String, &str)> = outcomes(&first).into_iter().map(|(r, o, _)| (r, o)).collect();
    assert_eq!(got, [("tuimail".into(), "pending"), ("sessions".into(), "pending")]);
    assert!(w.handing_over);
    assert!(w.upgrade.is_some(), "the conductor is asked at once");
    let ri = w.runs.iter().position(|r| Some(r.n) == w.handing_run).expect("the handing run");
    assert!(w.runs[ri].trailing);
    // A wait-move held for the new build: the old one's answer isn't settled while it hands over.
    assert_eq!(w.wait(first.r#move, 70), Ok(None));

    // The part: the answer as it stands, and the role in the C's layout.
    let pendings = w.pendings_text(&h, ri).unwrap();
    let since = h.f.server_options.clone();
    assert_eq!(since[world::MOVE_REMAIN], "4\t3\n");
    let fields: Vec<&str> = pendings.trim_end_matches('\n').split('\t').collect();
    assert_eq!(fields[..4], ["30", "5", "3", "2"], "pid, pane + 1, remain + 1, readiness (connected)");
    let old_file = format!("/old{}ordos.exe", world::SEP);
    assert_eq!(fields[5..], ["0", "-", "tuimail", old_file.as_str(), "tuimail", "--x"], "inst, movers, role, words");
    let mut bytes = Writer::new();
    crate::part::save(&mut bytes, &w, Some(&pendings));

    // The new build: the part read at version 2, the server options carried by the sessions
    // part, another pane a move marked that no carried move holds.
    let mut new = World::default();
    crate::part::read(&mut Reader::new(&bytes.bytes), &mut new, 2).unwrap();
    assert_eq!(new.carried_pendings.as_deref(), Some(&*pendings));
    new.wait_carried(first.r#move, 70);
    let mut h = Host1::new();
    h.f.server_options = since;
    h.f.server_options.get_mut(world::MOVE_REMAIN).unwrap().push_str("6\t1\n");
    h.f.remain.insert(PaneId(4), 1);
    h.f.remain.insert(PaneId(6), 1);
    new.restored(&mut h);
    // The role is waited on by its pane's next program, and said so in this build's log.
    let (pane, up) = *h.f.expects.last().unwrap();
    assert_eq!(pane, PaneId(4));
    assert!(h.f.log.iter().any(|l| l.starts_with("move pending role=tuimail")));
    // Pane 6 is put back; pane 4, held by the carried role, keeps its mark.
    assert_eq!(h.f.remain[&PaneId(6)], 0);
    assert!(h.f.log.iter().any(|l| l == "move put back pane=6 remain-on-exit=off"), "{:?}", h.f.log);
    assert_eq!(h.f.server_options[world::MOVE_REMAIN], "4\t3\n");
    assert_eq!(h.f.remain[&PaneId(4)], 1);
    // The sessions role moved, the role pending: the held wait-move is answered with that.
    let (ticket, now) = h.f.waited[0].clone();
    assert_eq!(ticket, 70);
    let got: Vec<(String, &str)> = outcomes(&now.unwrap()).into_iter().map(|(r, o, _)| (r, o)).collect();
    assert_eq!(got, [("tuimail".into(), "pending"), ("sessions".into(), "moved")]);
    // Up: moved, its pane as it was, the move whole.
    new.told(&mut h, up, &Started { pid: 31, ..Default::default() });
    assert_eq!(h.f.remain[&PaneId(4)], 2);
    assert!(!h.f.server_options.contains_key(world::MOVE_REMAIN));
    let (check, _) = *h.f.timers.last().unwrap();
    new.told(&mut h, check, &Started::default());
    assert!(new.runs.is_empty() && new.last_done);
    let whole = new.wait(first.r#move, 71).unwrap().unwrap();
    let got: Vec<(String, &str)> = outcomes(&whole).into_iter().map(|(r, o, _)| (r, o)).collect();
    assert_eq!(got, [("tuimail".into(), "moved"), ("sessions".into(), "moved")]);
    assert_eq!(whole.roles[0].new_pid, 31);
    let _ = std::fs::remove_dir_all(&dir);
}

/// A move starting while an earlier one waits on a role that moves itself takes it over: the
/// earlier answers it failed, its old copy running on, puts its pane back first, and is whole;
/// the new one marks the pane again and answers the role pending.
#[test]
fn a_later_move_takes_over_a_role_still_pending() {
    let mut h = Host1::new();
    let mut deaf = role("deaf", 30, "/old");
    deaf.pane = Some(PaneId(4));
    h.f.running = vec![deaf];
    let mut q = req("/new", &["deaf"]);
    q.message = vec!["deaf".into()];
    let mut w = World::default();
    assert_eq!(w.move_world(&mut h, 1, &q), Ok(false));
    assert_eq!(w.wait(1, 70).unwrap().unwrap().roles[0].outcome, MoveOutcome::MovePending as i32);
    assert_eq!(w.runs.len(), 1);
    assert_eq!(w.move_world(&mut h, 2, &q), Ok(false));
    let taken = "move 2 started before it moved itself, and moves it instead; its old copy carries on";
    assert!(h.f.log.iter().any(|l| l.contains("move answered role=deaf") && l.contains("outcome=failed") && l.contains(taken)), "{:?}", h.f.log);
    let second = &h.f.answers[1].1;
    assert_eq!(second.r#move, 2);
    assert_eq!(outcomes(second)[0].1, "pending");
    // The earlier run, owning its answer now, ends at its check; the pane stays marked for
    // the new one.
    let (check, _) = *h.f.timers.iter().rev().find(|(t, _)| world::untoken(*t).unwrap().0 == Tell::CheckDue).unwrap();
    w.told(&mut h, check, &Started::default());
    assert_eq!(w.runs.len(), 1);
    assert_eq!(h.f.server_options[world::MOVE_REMAIN], "4\t1\n");
    assert_eq!(h.f.remain[&PaneId(4)], 1);
    assert_eq!(w.wait(2, 71).unwrap().unwrap().roles[0].outcome, MoveOutcome::MovePending as i32);
    assert_eq!(w.wait(1, 72).unwrap_err(), "no move 1 is known to this sessions role");
}

/// The sessions role doesn't move after all while a role that moves itself is pending: the
/// sessions role fails, the role stays pending (it moves at its own moment whatever the
/// sessions role did), and this build answers it as it comes.
#[test]
fn a_failed_hand_over_leaves_a_role_that_moves_itself_pending() {
    let dir = std::env::temp_dir().join(format!("r5-nowait-fail-{}", std::process::id()));
    std::fs::create_dir_all(&dir).unwrap();
    std::fs::write(dir.join("ordos.exe"), b"").unwrap();
    #[cfg(unix)]
    {
        use std::os::unix::fs::PermissionsExt;
        std::fs::set_permissions(dir.join("ordos.exe"), std::fs::Permissions::from_mode(0o755)).unwrap();
    }
    let folder = dir.to_string_lossy().into_owned();
    let mut h = Host1::new();
    let mut tui = role("tuimail", 30, "/old");
    tui.pane = Some(PaneId(4));
    h.f.running = vec![role("sessions", 1, "/old"), tui];
    let mut q = req(&folder, &["sessions", "tuimail"]);
    q.message = vec!["tuimail".into()];
    let mut w = World::default();
    assert_eq!(w.move_world(&mut h, 9, &q), Ok(false));
    w.wait_carried(1, 70);
    w.upgrade_failed(&mut h, "the new server did not answer");
    assert!(w.handing_run.is_none() && !w.handing_over);
    let (_, now) = h.f.waited[0].clone();
    let got: Vec<(String, &str)> = outcomes(&now.unwrap()).into_iter().map(|(r, o, _)| (r, o)).collect();
    assert_eq!(got, [("tuimail".into(), "pending"), ("sessions".into(), "failed")]);
    let (_, up) = *h.f.expects.last().unwrap();
    w.told(&mut h, up, &Started { pid: 31, ..Default::default() });
    let (check, _) = *h.f.timers.last().unwrap();
    w.told(&mut h, check, &Started::default());
    let whole = w.wait(1, 71).unwrap().unwrap();
    let got: Vec<(String, &str)> = outcomes(&whole).into_iter().map(|(r, o, _)| (r, o)).collect();
    assert_eq!(got, [("tuimail".into(), "moved"), ("sessions".into(), "failed")]);
    let _ = std::fs::remove_dir_all(&dir);
}

/// A role outside panes ends, then its new copy starts from the new build.
#[test]
fn a_background_role_is_restarted() {
    let mut h = Host1::new();
    h.f.running = vec![role("feed", 40, "/old")];
    h.f.instances.insert(40, (900, Readiness::Connected));
    let mut w = World::default();
    assert_eq!(w.move_world(&mut h, 1, &req("/new", &["feed"])), Ok(true));
    assert_eq!(h.f.stopped, [40]);
    let (id, t) = h.f.watches[0];
    assert_eq!(id, 900);
    w.told(&mut h, t, &Started { ended: true, ..Default::default() });
    let sep = world::SEP;
    assert_eq!(h.f.starts, [vec![format!("/new{sep}ordos.exe"), "feed".into(), "--x".into()]]);
    assert!(h.f.log.iter().any(|l| l.contains("waiting for its new copy to connect")));
    // No record: failed at once.
    let mut h = Host1::new();
    h.f.running = vec![role("feed", 40, "/old")];
    let mut w = World::default();
    assert_eq!(w.move_world(&mut h, 1, &req("/new", &["feed"])), Ok(false));
    assert_eq!(
        outcomes(&h.f.answers[0].1)[0].2,
        "it runs outside a pane, is not listening for Moving, and the world has no record of starting it"
    );
}

/// A window gets its notice; Enter moves it, which starts the new build's window once the
/// old one has ended, moved once it connects.
#[test]
fn a_window_moves_once_its_notice_is_answered() {
    let mut h = Host1::new();
    let mut r = role("window", 50, "/old");
    r.client = Some(ClientId(2));
    h.f.running = vec![r];
    let mut w = World::default();
    assert_eq!(w.move_world(&mut h, 1, &req("/new", &["window"])), Ok(true));
    let (c, title, t) = h.f.menus[0].clone();
    assert_eq!(c, ClientId(2));
    assert_eq!(title, " This window moves to a new build in 30 seconds ");
    assert!(h.f.messages[0].ends_with("it comes back behind"), "it didn't have the focus");
    let (_, n) = world::untoken(t).unwrap();
    w.notice_choice(&mut h, n, true, KeyCode('\r' as u64));
    assert_eq!(h.f.replaced, [ClientId(2)]);
    assert_eq!(h.f.coming, [1]);
    // It starts once the old window has ended.
    let (pid, t) = *h.f.watches.last().unwrap();
    assert_eq!(pid, 50);
    w.told(&mut h, t, &Started { ended: true, ..Default::default() });
    let sep = world::SEP;
    assert_eq!(h.f.starts, [vec![format!("/new{sep}ordos.exe"), "window".into(), "--x".into(), "--behind".into()]]);
    assert_eq!(h.f.coming, [1, 0]);
    let (_, up) = *h.f.watches.last().unwrap();
    w.told(&mut h, up, &Started { pid: 51, ..Default::default() });
    let (check, _) = *h.f.timers.last().unwrap();
    w.told(&mut h, check, &Started::default());
    assert_eq!(outcomes(&h.f.answers[0].1), [("window".into(), "moved", String::new())]);
}

/// Esc keeps a window on its build.
#[test]
fn escape_keeps_a_window() {
    let mut h = Host1::new();
    let mut r = role("window", 50, "/old");
    r.client = Some(ClientId(2));
    h.f.focused.insert(ClientId(2));
    h.f.running = vec![r];
    let mut w = World::default();
    w.move_world(&mut h, 1, &req("/new", &["window"])).unwrap();
    assert!(h.f.messages[0].ends_with("it comes back in front"));
    let (_, _, t) = h.f.menus[0].clone();
    w.notice_choice(&mut h, world::untoken(t).unwrap().1, true, KeyCode(0x1b));
    assert_eq!(h.f.continued, [1]);
    assert_eq!(outcomes(&h.f.answers[0].1), [("window".into(), "kept", "kept: it stays on its build until it is closed".into())]);
    assert!(world::notice_decide(KeyCode(0x1b), false, true, false), "out of time: it moves");
    assert!(world::notice_decide(KeyCode(0), false, false, true), "gone: it moves");
}

/// The sessions role moves last: the old build answers it pending with the move's number,
/// carries the answer, and the conductor takes over; the new build completes it.
#[test]
fn the_sessions_role_moves_last_and_the_new_build_completes_its_answer() {
    let dir = std::env::temp_dir().join(format!("r5-move-{}", std::process::id()));
    std::fs::create_dir_all(&dir).unwrap();
    std::fs::write(dir.join("ordos.exe"), b"").unwrap();
    #[cfg(unix)]
    {
        use std::os::unix::fs::PermissionsExt;
        std::fs::set_permissions(dir.join("ordos.exe"), std::fs::Permissions::from_mode(0o755)).unwrap();
    }
    let folder = dir.to_string_lossy().into_owned();
    let mut h = Host1::new();
    let mut win = role("window", 50, "/old");
    win.client = Some(ClientId(2));
    h.f.running = vec![role("sessions", 1, "/old"), win];
    let mut w = World::default();
    assert_eq!(w.move_world(&mut h, 9, &req(&folder, &["sessions", "window"])), Ok(true));
    let (_, _, t) = h.f.menus[0].clone();
    w.notice_choice(&mut h, world::untoken(t).unwrap().1, true, KeyCode('\r' as u64));
    let m = h.f.answers[0].1.clone();
    assert_eq!(
        outcomes(&m),
        [
            ("window".into(), "pending", "the new build starts it after the sessions role's move; ordos wait-move answers it".into()),
            ("sessions".into(), "pending", "answered once the new build has taken over; ordos wait-move answers it".into()),
        ]
    );
    assert!(w.handing_over);
    assert_eq!(w.upgrade.as_deref(), Some(&*format!("{folder}{}ordos.exe", world::SEP)));
    assert!(w.carried_window.as_deref().unwrap().starts_with("50\t"));
    assert_eq!(w.wait_move(&mut h, 3, 1).unwrap_err(), "the sessions role is handing move 1 to its new build; send WaitMove on its own, not in a Batch or as a command");
    assert_eq!(w.wait(1, 77), Ok(None), "a tool's wait is held, to be carried");

    // The new build: the move's part carried over, the wait carried with its connection.
    let mut bytes = Writer::new();
    crate::part::save(&mut bytes, &w, None);
    let mut new = World::default();
    crate::part::read(&mut Reader::new(&bytes.bytes), &mut new, 2).unwrap();
    new.wait_carried(1, 77);
    let mut h = Host1::new();
    new.restored(&mut h);
    let (pid, t) = *h.f.watches.last().unwrap();
    assert_eq!(pid, 50, "the window starts once the old one has ended");
    new.told(&mut h, t, &Started { ended: true, ..Default::default() });
    assert_eq!(h.f.starts[0][0], "/new/ordos.exe");
    let (_, up) = *h.f.watches.last().unwrap();
    new.told(&mut h, up, &Started { pid: 51, ..Default::default() });
    let (check, _) = *h.f.timers.last().unwrap();
    new.told(&mut h, check, &Started::default());
    let (ticket, whole) = h.f.waited[0].clone();
    assert_eq!(ticket, 77);
    let whole = whole.unwrap();
    assert_eq!(
        outcomes(&whole),
        [("window".into(), "moved", String::new()), ("sessions".into(), "moved", String::new())]
    );
    assert_eq!(whole.roles[1].new_pid, std::process::id());
    assert_eq!(new.wait(1, 78).unwrap().unwrap(), whole, "once whole, at once");
    assert_eq!(new.wait(2, 78).unwrap_err(), "no move 2 is known to this sessions role");
    let _ = std::fs::remove_dir_all(&dir);
}

/// The sessions role didn't move after all: its pending roles fail and its windows come back.
#[test]
fn a_failed_sessions_move_fails_its_pending_roles() {
    let mut h = Host1::new();
    let mut w = World::default();
    let m = MoveAnswer {
        roles: vec![
            RoleMove { role: "window".into(), outcome: MoveOutcome::MovePending as i32, pid: 50, ..Default::default() },
            RoleMove { role: "sessions".into(), outcome: MoveOutcome::MovePending as i32, pid: 1, ..Default::default() },
        ],
        build: "/new".into(),
        r#move: 4,
    };
    w.carried_answer = Some(world::answer_text(&m));
    w.carried_window = Some("50\t/new/ordos.exe\twindow\n".into());
    w.wait_carried(4, 5);
    w.upgrade_failed(&mut h, "the new server did not answer");
    let whole = h.f.waited[0].1.clone().unwrap();
    assert_eq!(
        outcomes(&whole),
        [
            ("window".into(), "failed", "the sessions role did not move (the new server did not answer); this build's copy starts again".into()),
            ("sessions".into(), "failed", "the new server did not answer".into()),
        ]
    );
    assert_eq!(whole.roles[1].restored, RoleRestored::Running as i32);
    // Its window comes back from this build once the old one has ended.
    let (pid, t) = *h.f.watches.last().unwrap();
    assert_eq!(pid, 50);
    w.told(&mut h, t, &Started::default());
    assert_eq!(h.f.windows, [vec!["/new/ordos.exe".to_string(), "window".into()]]);
}

#[test]
fn tokens_round_trip() {
    for tell in [Tell::Up, Tell::StartEnded, Tell::NoticeChoice] {
        assert_eq!(world::untoken(world::token(tell, 0xabcdef)), Some((tell, 0xabcdef)));
    }
    assert_eq!(world::untoken(0), None);
}

// ------------------------------------------------------------------ the live C release's stream

/// A part that takes whatever its bytes are.
struct Sink(&'static str, Arc<Mutex<Vec<String>>>);

impl HandoverPart for Sink {
    fn name(&self) -> &'static str {
        self.0
    }
    fn version(&self) -> u32 {
        1
    }
    fn oldest(&self) -> u32 {
        1
    }
    fn save(&mut self, _: &mut Core, _: &mut Writer) -> Result<(), String> {
        Ok(())
    }
    fn restore(&mut self, _: &mut Core, r: &mut Reader<'_>, version: u32) -> Result<(), String> {
        self.1.lock().unwrap().push(format!("{} {version} {}", self.0, r.left()));
        Ok(())
    }
}

/// The stream the live C release (ordos v0.1.7) wrote moving a throwaway world onto the Rust
/// stand-in (examples/move-proof.rs; ORD-45's R5 record): its frame, its six parts in the save
/// order, and the move's own part, whose carried answer protobuf-c packed and prost reads and
/// packs again byte for byte.
#[test]
fn the_live_c_releases_stream_reads_and_is_taken_over() {
    let data: &[u8] = include_bytes!("../tests/data/c-v0.1.7-move.bin");
    let mut frame = conductor::read_frame(data).unwrap();
    assert!(!frame.old);
    assert_eq!((frame.version, frame.protocol), (6, 8));
    let parts = conductor::read_parts(&mut frame.body).unwrap();
    let names: Vec<(&str, u32)> = parts.iter().map(|p| (p.name.as_str(), p.version)).collect();
    assert_eq!(
        names,
        [("platform", 1), ("sessions", 1), ("requests", 1), ("window", 1), ("roles", 1), ("move", 1)]
    );
    assert_eq!(frame.body.left(), 0);

    let mut h = Host1::new();
    let calls = Arc::new(Mutex::new(Vec::new()));
    for name in ["platform", "sessions", "requests", "window", "roles"] {
        h.core.registry.part(Box::new(Sink(name, calls.clone())));
    }
    h.core.registry.part(Box::new(crate::part::MovePart));
    conductor::take_over(&mut h, data).unwrap();
    assert_eq!(
        taken(&calls),
        ["platform 1 776", "sessions 1 72470", "requests 1 108", "window 1 4", "roles 1 198"]
    );
    let w = h.core.piece::<World>().unwrap();
    assert_eq!(w.carried_id.as_deref(), Some("1"));
    assert_eq!(w.carried_window, None);
    let text = w.carried_answer.clone().unwrap();
    let (id, m) = world::parse_answer(&text);
    let m = m.unwrap();
    assert_eq!(id, 1);
    assert_eq!(
        outcomes(&m),
        [("sessions".into(), "pending", "answered once the new build has taken over; ordos wait-move answers it".into())]
    );
    assert_eq!(world::answer_text(&m), text);
}

/// The stream a C build with ORD-64 (ordos v0.1.14, run from its install folder) wrote moving
/// its sessions role while `deaf`, a pane role told Moving that never acts on it, was pending
/// (entry's `record_a_c_move_part_with_a_role_that_moves_itself`): its move part is version 2,
/// whose fourth string carries deaf in the C's line layout. This build reads it, and, taking
/// over, waits on deaf by its pane's next program with the sessions role answered moved, so a
/// role the C left pending is carried across builds.
#[test]
fn a_c_version_2_move_part_is_taken_over() {
    let data: &[u8] = include_bytes!("../tests/data/c-v0.1.14-move-nowait.bin");
    let mut frame = conductor::read_frame(data).unwrap();
    assert_eq!((frame.version, frame.protocol), (6, 8));
    let parts = conductor::read_parts(&mut frame.body).unwrap();
    let names: Vec<(&str, u32)> = parts.iter().map(|p| (p.name.as_str(), p.version)).collect();
    assert_eq!(
        names,
        [("platform", 1), ("sessions", 1), ("requests", 1), ("window", 1), ("roles", 1), ("move", 2)]
    );

    let mut h = Host1::new();
    let calls = Arc::new(Mutex::new(Vec::new()));
    for name in ["platform", "sessions", "requests", "window", "roles"] {
        h.core.registry.part(Box::new(Sink(name, calls.clone())));
    }
    h.core.registry.part(Box::new(crate::part::MovePart));
    conductor::take_over(&mut h, data).unwrap();
    let mut w = std::mem::take(h.core.piece_or_default::<World>());
    assert_eq!(w.carried_id.as_deref(), Some("1"));
    assert_eq!(w.carried_window, None);
    let pendings = w.carried_pendings.clone().unwrap();
    let fields: Vec<&str> = pendings.trim_end_matches('\n').split('\t').collect();
    assert_eq!(
        fields[..7],
        ["6412", "2", "1", "2", "1796579135", "0", "-"],
        "pid, pane + 1, remain-on-exit + 1, readiness (connected), since, no instance, no movers"
    );
    assert_eq!(fields[7], "deaf");
    assert!(fields[8].ends_with("\\a\\ordos.exe"), "{pendings}");
    assert_eq!(fields[9..], ["deaf", "--exact", "move_role_helper", "--ignored", "--nocapture"]);
    let text = w.carried_answer.clone().unwrap();
    let (id, m) = world::parse_answer(&text);
    let m = m.unwrap();
    assert_eq!(id, 1);
    assert_eq!(world::answer_text(&m), text, "the answer re-encodes byte for byte");
    let got: Vec<(String, &str)> = outcomes(&m).into_iter().map(|(r, o, _)| (r, o)).collect();
    assert_eq!(got, [("deaf".into(), "pending"), ("sessions".into(), "pending")]);

    // Taking over: the sessions role moved, deaf waited on by its pane's next program, the
    // move settled (only deaf pending) for wait-move.
    w.restored(&mut h);
    let (pane, up) = *h.f.expects.last().unwrap();
    assert_eq!(pane, PaneId(1));
    let ri = w.runs.iter().position(|r| r.trailing).unwrap();
    let mp = &w.runs[ri].pendings[0];
    assert_eq!((mp.role.as_str(), mp.pid, mp.remain, mp.readiness), ("deaf", 6412, 0, Readiness::Connected));
    assert_eq!(mp.since, std::time::UNIX_EPOCH + Duration::from_secs(1796579135));
    assert!(h.f.log.iter().any(|l| l.starts_with("move pending role=deaf")));
    let now = w.wait(1, 70).unwrap().unwrap();
    let got: Vec<(String, &str)> = outcomes(&now).into_iter().map(|(r, o, _)| (r, o)).collect();
    assert_eq!(got, [("deaf".into(), "pending"), ("sessions".into(), "moved")]);
    // Its pane's next program up: moved, and the move whole.
    w.told(&mut h, up, &Started { pid: 7000, ..Default::default() });
    let (check, _) = *h.f.timers.last().unwrap();
    w.told(&mut h, check, &Started::default());
    assert!(w.runs.is_empty() && w.last_done);
    assert_eq!(outcomes(&w.wait(1, 71).unwrap().unwrap())[0].1, "moved");
    // And this build writes the same line back, so a Rust build hands it on as the C did.
    let mut again = World::default();
    let mut h2 = Host1::new();
    again.carried_answer = Some(text);
    again.carried_pendings = Some(pendings.clone());
    again.restored(&mut h2);
    let ri = again.runs.iter().position(|r| r.trailing).unwrap();
    // The pane's next program not started yet: no instance, as the C wrote it.
    assert_eq!(again.pendings_text(&h2, ri).as_deref(), Some(&*pendings));
}

/// Something told while one of the move's own calls runs (a watch delivered at once, a menu
/// answered as the move closes it) runs once that call is done, never inside it.
#[test]
fn a_tell_during_a_call_runs_after_it() {
    let mut core = core();
    crate::with_world(&mut core, |w, _| w.next = 7);
    // A tell outside any call runs at once, with the state the last call left.
    crate::told(&mut core, world::token(Tell::CheckDue, 1), &Started::default());
    assert_eq!(core.piece::<World>().unwrap().next, 7);
    // One during a call is held while it runs, then run after it.
    let held = std::cell::Cell::new(0);
    crate::with_world(&mut core, |w, host| {
        crate::told(host.core(), world::token(Tell::CheckDue, 1), &Started::default());
        held.set(host.core().piece::<crate::Deferred>().map_or(0, |d| d.later.len()));
        w.next = 11;
    });
    assert_eq!(held.get(), 1);
    assert!(core.piece::<crate::Deferred>().unwrap().later.is_empty());
    assert!(!core.piece::<crate::Deferred>().unwrap().busy);
    assert_eq!(core.piece::<World>().unwrap().next, 11);
}

/// The move registers what the C's move_register did: the start from a hand-over, its
/// commands under the shared noun ordos, its part, its waits, its timers and #{server_upgrade}.
#[test]
fn the_move_registers_its_parts() {
    let mut core = core();
    crate::register(&mut core.registry);
    assert!(core.registry.restore.is_some());
    assert!(core.registry.find("ordos", "move").is_some());
    assert!(core.registry.find("ordos", "wait-move").is_some());
    assert_eq!(core.registry.parts.iter().map(|p| p.name()).collect::<Vec<_>>(), ["move"]);
    assert!(core.registry.timers.iter().any(|(k, _)| *k == crate::TIMER));
    assert!(core.registry.formats.iter().any(|(n, _)| *n == "server_upgrade"));
    let status = core.registry.formats.iter().find(|(n, _)| *n == "server_upgrade").unwrap().1;
    assert_eq!(status(&core, &Default::default()).as_deref(), Some(""));
    use ordos_sessions::waits::{wait, WaitOn, Waited};
    match wait(&mut core, 3, &WaitOn::Move(9)) {
        Waited::Now(Err(why)) => assert_eq!(why, "no move 9 is known to this sessions role"),
        _ => panic!("a move this build doesn't know is answered why at once"),
    }
}

/// The streams the live C release (ordos v0.1.7, MSVC) wrote moving a throwaway world onto the
/// Rust build (ORD-45's v5 bridge proof, recorded by examples/move-proof.rs): two sessions, three
/// tabs, a split, programs printing, 60 lines of scrollback with copy mode at 13 lines up, a
/// session set, a held `channel wait` command client and a held tool; one taken with a plain
/// terminal client attached, one after the bridge detached it. The real platform and sessions
/// parts take each over as far as a test process can: every option, key binding and buffer,
/// and the first pane's palette and screen, its grid in the C's eight-byte cells, up to its
/// console, which only the process the old build handed it to can open.
#[cfg(windows)]
#[test]
fn the_live_c_releases_bridge_streams_read_up_to_the_consoles() {
    for (name, data) in [
        ("attached", &include_bytes!("../tests/data/c-v0.1.7-bridge-attached.bin")[..]),
        ("detached", &include_bytes!("../tests/data/c-v0.1.7-bridge.bin")[..]),
    ] {
        let mut frame = conductor::read_frame(data).unwrap();
        assert_eq!((frame.old, frame.version, frame.protocol), (false, 6, 8), "{name}");
        let parts = conductor::read_parts(&mut frame.body).unwrap();
        let names: Vec<&str> = parts.iter().map(|p| p.name.as_str()).collect();
        assert_eq!(names, ["platform", "sessions", "requests", "window", "roles", "move"], "{name}");

        let mut h = Host1::new();
        ordos_sessions::commands::register(&mut h.core.registry);
        ordos_sessions::restore::upgrade::register(&mut h.core.registry);
        // As the server starts (server/mod.rs): every option at its default.
        ordos_sessions::options::fill_globals(&mut h.core);
        let calls = Arc::new(Mutex::new(Vec::new()));
        for part in ["requests", "window", "roles"] {
            h.core.registry.part(Box::new(Sink(part, calls.clone())));
        }
        h.core.registry.part(Box::new(crate::part::MovePart));
        let e = conductor::take_over(&mut h, data).unwrap_err();
        assert!(
            e.starts_with("can't rebuild the windows: pane %0 can't take over its console"),
            "{name}: {e}"
        );
        // The world's own options came across in their place.
        let history = ordos_sessions::options::get_number(&h.core, ordos_sessions::options::Place::GlobalSession, "history-limit");
        assert_eq!(history, 10000, "{name}");
        // The first pane's screen: 23 of its 60 lines scrolled off its 38 rows.
        let p = h.core.panes.values().next().unwrap();
        assert_eq!((p.base.grid.hsize, p.base.grid.sy), (23, 38), "{name}");
    }
}
