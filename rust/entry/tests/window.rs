//! The window's connection, from the window's side (ATT-55): a throwaway sessions
//! role on a world of its own, a window attached to it over the language, and its
//! screen kept as a grid of cells from the drawing operations, with the pictures
//! placed on it. Everything is asserted on those cells and the typed messages, as
//! the window holds them.
//!
//! The test binary is its own pane program too: run with ATT55_PANE set, it is a
//! program in a pane that draws pictures, reports its input, floods or wraps (see
//! `pane`), the same on Windows and Linux. So it has no libtest harness: `main`
//! runs the tests, each in a thread, and takes a name filter as its argument.

use std::io::Write;
use std::path::PathBuf;
use std::process::{Command, Output};
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::mpsc::{self, Receiver, RecvTimeoutError};
use std::sync::Arc;
use std::time::{Duration, Instant};

use at_language::transport::{self, MSG_WINDOW};
use at_language::{
    draw_op, from_sessions, from_window, key, to_window, Attach, Colour, Colours, Detach, Effects,
    ExitReason, Focus, FromSessions, FromWindow, Key, Mouse, MouseAction, MouseButton, NamedKey,
    Paste, Resize, Theme, ToSessions, ToWindow,
};
use prost::Message;

// The move helpers the other entry tests share (ORD-45: upgrade-server became ordos move).
#[allow(dead_code)]
mod common;
use common::{move_words, next_build};

/// How long any one thing the test waits for may take.
const WAIT: Duration = Duration::from_secs(30);

type Test = (&'static str, fn());

/// Tests that fail today, skipped as libtest skips `#[ignore]` (run them with --ignored or
/// --include-ignored): the set lands with them known (ORD-45), and the window that fixes one
/// takes it off this list.
const KNOWN_FAILURES: &[(&str, &str)] = &[];

const TESTS: &[Test] = &[
    (
        "window_types_resizes_and_splits",
        window_types_resizes_and_splits,
    ),
    ("pictures_from_panes", pictures_from_panes),
    ("mouse_paste_focus_and_theme", mouse_paste_focus_and_theme),
    (
        "spare_space_background_effects",
        spare_space_background_effects,
    ),
    (
        "exit_on_detach_and_session_end",
        exit_on_detach_and_session_end,
    ),
    (
        "flood_is_bounded_and_converges",
        flood_is_bounded_and_converges,
    ),
    ("wrap_inside_margins", wrap_inside_margins),
    (
        "switch_client_with_no_client_moves_the_window",
        switch_client_with_no_client_moves_the_window,
    ),
    ("record_output_keeps_batches", record_output_keeps_batches),
    (
        "carried_across_upgrade_server",
        carried_across_upgrade_server,
    ),
    (
        "serves_under_its_own_name_after_a_move",
        serves_under_its_own_name_after_a_move,
    ),
    (
        "a_key_started_program_answers_with_its_pane",
        a_key_started_program_answers_with_its_pane,
    ),
    ("move_notice_enter_moves", move_notice_enter_moves),
    ("move_notice_esc_keeps", move_notice_esc_keeps),
    (
        "move_notice_runs_out_and_moves_behind",
        move_notice_runs_out_and_moves_behind,
    ),
    (
        "move_told_where_opens_a_window",
        move_told_where_opens_a_window,
    ),
    (
        "move_with_the_sessions_role_answers_by_wait_move",
        move_with_the_sessions_role_answers_by_wait_move,
    ),
    (
        "move_starts_a_resident_from_the_new_build",
        move_starts_a_resident_from_the_new_build,
    ),
    (
        "move_fails_a_resident_that_ends_before_it_serves",
        move_fails_a_resident_that_ends_before_it_serves,
    ),
    (
        "a_resident_that_sends_what_cant_be_read",
        a_resident_that_sends_what_cant_be_read,
    ),
    (
        "upgrade_server_with_a_menu_open",
        upgrade_server_with_a_menu_open,
    ),
    (
        "a_resident_moved_with_a_menu_open_on_its_old_copy",
        a_resident_moved_with_a_menu_open_on_its_old_copy,
    ),
    (
        "a_whole_move_with_a_menu_open",
        a_whole_move_with_a_menu_open,
    ),
    (
        "a_hand_over_with_a_pane_mid_flood",
        a_hand_over_with_a_pane_mid_flood,
    ),
    (
        "a_window_draws_after_its_sessions_move",
        a_window_draws_after_its_sessions_move,
    ),
    (
        "raise_window_tells_the_running_window",
        raise_window_tells_the_running_window,
    ),
    (
        "wait_shown_answers_once_the_window_has_shown",
        wait_shown_answers_once_the_window_has_shown,
    ),
    (
        "window_picture_asks_the_window_and_answers_its_picture",
        window_picture_asks_the_window_and_answers_its_picture,
    ),
    (
        "a_wait_shown_is_carried_by_a_move",
        a_wait_shown_is_carried_by_a_move,
    ),
    (
        "a_window_picture_cut_by_a_move_is_told_to_ask_again",
        a_window_picture_cut_by_a_move_is_told_to_ask_again,
    ),
];

fn main() {
    // The move's fake build (fake_build): started by the world as `ordos window --world
    // <name> [--behind]`, it is a window that connects and stays until its world ends it.
    let args: Vec<String> = std::env::args().collect();
    // A role ready once connected (a_whole_move_with_a_menu_open): `conn-role <world>`.
    if args.get(1).map(String::as_str) == Some("conn-role") {
        if let Some(name) = args.get(2) {
            connecting_role(name);
        }
        return;
    }
    // A menu resident (resident_build): it says it serves (a 'U' frame) and stays until its
    // world closes its pipe; from a build folder named `dies` it exits 3 before saying so.
    if args.get(1).map(String::as_str) == Some("--serve") {
        let exe = std::env::current_exe().unwrap();
        let build = exe.parent().and_then(|p| p.file_name());
        if build == Some(std::ffi::OsStr::new("dies")) {
            std::process::exit(3);
        }
        let mut out = std::io::stdout();
        // From `badkind`, `hugelen` and `midframe` it goes wrong first, then stays: a frame
        // of a kind no resident sends, one claiming 4 GiB, or a frame it never finishes.
        let first: &[u8] = match build.and_then(|b| b.to_str()) {
            Some("badkind") => &[b'Z', 0, 0, 0, 0, 0, 0, 0, 0],
            Some("hugelen") => &[b'D', 0, 0, 0, 0, 0xff, 0xff, 0xff, 0xff],
            Some("midframe") => &[b'D', 0, 0, 0, 0, 100, 0, 0, 0, b'a', b'b', b'c'],
            _ => &[],
        };
        // Its pid, for a test that can't count on seeing it listed: one that goes wrong
        // first is ended within milliseconds (resident_build_pid).
        if let Some(dir) = exe.parent() {
            let _ = std::fs::write(dir.join("pid.tmp"), std::process::id().to_string())
                .and_then(|_| std::fs::rename(dir.join("pid.tmp"), dir.join("pid")));
        }
        let _ = out.write_all(&[b'U', 0, 0, 0, 0, 0, 0, 0, 0]);
        let _ = out.write_all(first);
        let _ = out.flush();
        serve_menus(out);
        return;
    }
    if args.get(1).map(String::as_str) == Some("window") {
        if let Some(i) = args.iter().position(|a| a == "--world") {
            if let Some(name) = args.get(i + 1) {
                let window = Window::dial(name, 80, 24);
                // As a window does, it closes when its world tells it to (Exit): a
                // server ending waits for its clients to go, so staying until the
                // connection closed left both running (seen once on Linux).
                while let Ok(m) = window.messages.recv() {
                    if matches!(m.message, Some(to_window::Message::Exit(_))) {
                        break;
                    }
                }
            }
        }
        return;
    }
    if let Ok(mode) = std::env::var("ATT55_PANE") {
        if mode == "where" {
            where_am_i();
            return;
        }
        pane::run(&mode);
        return;
    }
    let filter: Vec<String> = std::env::args()
        .skip(1)
        .filter(|a| !a.starts_with('-'))
        .collect();
    // libtest's --ignored and --include-ignored, for the known failures.
    let flag = |f: &str| std::env::args().any(|a| a == f);
    let (only_ignored, with_ignored) = (flag("--ignored"), flag("--include-ignored"));
    let known = |name: &str| KNOWN_FAILURES.iter().find(|(n, _)| *n == name).map(|(_, why)| *why);
    let named: Vec<&Test> = TESTS
        .iter()
        .filter(|(name, _)| filter.is_empty() || filter.iter().any(|f| name.contains(f.as_str())))
        .collect();
    let chosen: Vec<&Test> = named
        .iter()
        .copied()
        .filter(|(name, _)| match known(name) {
            Some(_) => only_ignored || with_ignored,
            None => !only_ignored,
        })
        .collect();
    println!("\nrunning {} tests", chosen.len());
    for (name, _) in named.iter().filter(|t| !chosen.iter().any(|c| c.0 == t.0)) {
        if let Some(why) = known(name) {
            println!("test {name} ... ignored, {why}");
        }
    }
    // A few at a time: each test starts a world, panes and windows, and moves start whole new
    // builds, so all at once on a four-core PC made moves take 25 s and time out.
    let mut failed = 0;
    for batch in chosen.chunks(AT_ONCE) {
        let handles: Vec<_> = batch
            .iter()
            .map(|&&(name, f)| {
                (
                    name,
                    std::thread::Builder::new()
                        .name(name.into())
                        .spawn(f)
                        .expect("a test thread"),
                )
            })
            .collect();
        for (name, h) in handles {
            if h.join().is_ok() {
                println!("test {name} ... ok");
            } else {
                println!("test {name} ... FAILED");
                failed += 1;
            }
        }
    }
    let passed = chosen.len() - failed;
    let result = if failed == 0 { "ok" } else { "FAILED" };
    println!("\ntest result: {result}. {passed} passed; {failed} failed");
    if failed != 0 {
        std::process::exit(1);
    }
}

/// How many tests run at once.
const AT_ONCE: usize = 4;

/// How the tmux command line names a world's server.
#[derive(Clone)]
enum Endpoint {
    /// By its label, where this build puts it (-L).
    Label(String),
    /// By a socket path (-S), as a build before may have named it.
    Path(String),
}

/// A sessions role on a world of the test's own, ended when the test is.
struct World {
    name: String,
    dir: PathBuf,
    endpoint: Endpoint,
}

impl World {
    fn start(test: &str, conf: &str) -> World {
        World::start_at(test, conf, None)
    }

    /// A world served at `path` (-S) rather than under its label.
    fn start_at(test: &str, conf: &str, path: Option<&dyn Fn(&str) -> String>) -> World {
        let name = format!("att55-{test}-{}", std::process::id());
        let dir = std::env::temp_dir().join(&name);
        std::fs::create_dir_all(&dir).unwrap();
        // The panes' shell, with a prompt that ends in ">" as Windows' shells' do. On Windows it
        // is Windows' own cmd.exe, never the PC's default shell, whose profile draws the PC's
        // prompt (kb test-panes-no-shells-why, as ordos PR 10 did for the requests tests): /d
        // runs no AutoRun of the PC's, and the prompt is cmd's own.
        let shell = if cfg!(windows) {
            "option set -g default-shell 'C:\\Windows\\System32\\cmd.exe'\n\
             environment set -g PROMPT '$P$G'\n\
             option set -g default-command 'cmd.exe /d'\n"
        } else {
            "option set -g default-command \"PS1='> ' exec /bin/sh\"\n"
        };
        std::fs::write(dir.join("tmux.conf"), format!("{shell}{conf}\n")).unwrap();
        let endpoint = match path {
            Some(path) => Endpoint::Path(path(&name)),
            None => Endpoint::Label(name.clone()),
        };
        let world = World {
            name,
            dir,
            endpoint,
        };
        let conf = world.dir.join("tmux.conf");
        let out = world.tmux(&[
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
            "new-session: {}",
            String::from_utf8_lossy(&out.stderr)
        );
        world
    }

    /// The tmux command line against this world, with the regress runner's
    /// isolation (its own crash records, log and programs, never the PC's).
    fn tmux(&self, args: &[&str]) -> Output {
        let mut cmd = Command::new(env!("CARGO_BIN_EXE_ordos-dev"));
        // ATT55_LOG=1 keeps the world's folder with the server's -vv logs in it.
        if std::env::var_os("ATT55_LOG").is_some() {
            cmd.arg("-vv");
        }
        match &self.endpoint {
            Endpoint::Label(label) => cmd.arg("-L").arg(label),
            Endpoint::Path(path) => cmd.arg("-S").arg(path),
        };
        cmd.current_dir(&self.dir)
            .args(args)
            .env_remove("ORDOS")
            .env("ORDOS_FLIGHT_DIR", self.path("flight"))
            .env("ORDOS_LOG", self.path("tmux.log"))
            .env("ORDOS_OUTPUT_DIR", self.path("output"))
            .env("ORDOS_PROGRAMS_CONF", self.path("programs.conf"))
            .env_remove("ORDOS_PROGRAMS_TABLE")
            .output()
            .expect("the tmux binary")
    }

    /// A command that must succeed, and what it printed, trimmed.
    fn run(&self, args: &[&str]) -> String {
        let out = self.tmux(args);
        assert!(
            out.status.success(),
            "{args:?}: {}",
            String::from_utf8_lossy(&out.stderr)
        );
        String::from_utf8_lossy(&out.stdout).trim().to_string()
    }

    /// A format, displayed for a target.
    fn format(&self, target: &str, format: &str) -> String {
        self.run(&["message", "show", "-p", "-t", target, format])
    }

    /// A file in the world's folder, with forward slashes: tmux takes no
    /// backslash in ORDOS_PROGRAMS_CONF (as the regress runner's cygpath -m).
    fn path(&self, name: &str) -> String {
        self.dir
            .join(name)
            .display()
            .to_string()
            .replace(char::from(b'\\'), "/")
    }

    /// A new tmux window running this binary as a pane program in `mode`; its
    /// pane's ID.
    fn pane_program(&self, mode: &str) -> String {
        let me = std::env::current_exe().unwrap().display().to_string();
        self.run(&[
            "tab",
            "new",
            "-P",
            "-F",
            "#{pane_id}",
            "-t",
            "primary",
            "-e",
            &format!("ATT55_PANE={mode}"),
            &me,
        ])
    }

    /// Where a pane is in its window: top, left, width, height.
    fn pane_box(&self, pane: &str) -> (usize, usize, usize, usize) {
        let f = self.format(
            pane,
            "#{pane_top} #{pane_left} #{pane_width} #{pane_height}",
        );
        let v: Vec<usize> = f.split(' ').map(|n| n.parse().unwrap()).collect();
        (v[0], v[1], v[2], v[3])
    }

    /// The pane's text as tmux holds it, a line a row.
    fn capture(&self, pane: &str) -> Vec<String> {
        let out = self.tmux(&["pane", "capture", "-p", "-t", pane]);
        assert!(out.status.success(), "capture-pane -t {pane}");
        String::from_utf8_lossy(&out.stdout)
            .lines()
            .map(|l| l.trim_end().to_string())
            .collect()
    }

    /// Wait for the pane's text to have a line containing `text`.
    fn wait_capture(&self, pane: &str, text: &str) {
        let deadline = Instant::now() + WAIT;
        while !self.capture(pane).iter().any(|l| l.contains(text)) {
            assert!(Instant::now() < deadline, "no {text:?} in {pane}");
            std::thread::sleep(Duration::from_millis(50));
        }
    }

    /// The server's process ID.
    fn pid(&self) -> Option<u32> {
        let out = self.tmux(&["message", "show", "-p", "#{pid}"]);
        String::from_utf8_lossy(&out.stdout).trim().parse().ok()
    }
}

impl Drop for World {
    fn drop(&mut self) {
        let _ = self.tmux(&["ordos", "end"]);
        if std::env::var_os("ATT55_LOG").is_none() {
            let _ = std::fs::remove_dir_all(&self.dir);
        }
    }
}

/// The screen as the window holds it: each cell's text, "" behind a wide one,
/// and a picture's cell as "\u{1}<id>:<row>:<col>", which text written or
/// cleared over replaces, as at-terminal writes placeholders into its grid.
struct Grid {
    cols: usize,
    rows: usize,
    cells: Vec<Vec<String>>,
    /// Inside a SYNC begin with no end yet: the window shows nothing new.
    syncing: bool,
}

impl Grid {
    fn new(cols: usize, rows: usize) -> Grid {
        Grid {
            cols,
            rows,
            cells: vec![vec![" ".to_string(); cols]; rows],
            syncing: false,
        }
    }

    fn blank(&mut self, row: usize, from: usize, to: usize) {
        for c in from..to.min(self.cols) {
            self.cells[row][c] = " ".to_string();
        }
    }

    fn apply(&mut self, op: draw_op::Op) {
        match op {
            draw_op::Op::Run(run) => {
                let row = run.row as usize;
                let mut col = run.col as usize;
                for cell in run.cells {
                    if row >= self.rows || col >= self.cols {
                        break;
                    }
                    self.cells[row][col] = cell.text;
                    for spacer in 1..cell.width as usize {
                        if col + spacer < self.cols {
                            self.cells[row][col + spacer] = String::new();
                        }
                    }
                    col += cell.width.max(1) as usize;
                }
            }
            draw_op::Op::Clear(cl) => {
                for row in cl.row as usize..(cl.row + cl.rows) as usize {
                    if row < self.rows {
                        self.blank(row, cl.col as usize, (cl.col + cl.cols) as usize);
                    }
                }
            }
            draw_op::Op::Scroll(sc) => {
                let (top, bottom) = (sc.top as usize, sc.bottom as usize);
                let (left, right) = (sc.left as usize, sc.right as usize + 1);
                let n = sc.lines;
                let rows: Vec<usize> = if n > 0 {
                    (top..=bottom).collect()
                } else {
                    (top..=bottom).rev().collect()
                };
                for row in rows {
                    let src = row as i64 + n as i64;
                    if src >= top as i64 && src <= bottom as i64 {
                        let line: Vec<String> = self.cells[src as usize][left..right].to_vec();
                        self.cells[row][left..right].clone_from_slice(&line);
                    } else {
                        self.blank(row, left, right);
                    }
                }
            }
            draw_op::Op::Shift(sh) => {
                let row = sh.row as usize;
                let (col, right) = (sh.col as usize, sh.right as usize + 1);
                let n = sh.cells.unsigned_abs() as usize;
                let line = &mut self.cells[row][col..right];
                if sh.cells > 0 {
                    line.rotate_right(n.min(line.len()));
                    for c in line.iter_mut().take(n) {
                        *c = " ".to_string();
                    }
                } else {
                    line.rotate_left(n.min(line.len()));
                    let len = line.len();
                    for c in line.iter_mut().skip(len.saturating_sub(n)) {
                        *c = " ".to_string();
                    }
                }
            }
            draw_op::Op::ImagePlace(ip) => {
                for r in 0..ip.rows as usize {
                    for c in 0..ip.cols as usize {
                        let (row, col) = (ip.row as usize + r, ip.col as usize + c);
                        if row < self.rows && col < self.cols {
                            self.cells[row][col] = format!(
                                "\u{1}{}:{}:{}",
                                ip.id,
                                ip.src_row as usize + r,
                                ip.src_col as usize + c
                            );
                        }
                    }
                }
            }
            draw_op::Op::Sync(sync) => self.syncing = sync.begin,
            _ => {}
        }
    }

    fn row(&self, row: usize) -> String {
        self.cells[row].concat()
    }

    fn text(&self) -> String {
        (0..self.rows)
            .map(|r| self.row(r))
            .collect::<Vec<_>>()
            .join("\n")
    }

    /// A pane's rows as the window shows them, trimmed at the end.
    fn pane(&self, (top, left, width, height): (usize, usize, usize, usize)) -> Vec<String> {
        (top..top + height)
            .map(|r| {
                self.cells[r][left..left + width]
                    .concat()
                    .trim_end()
                    .to_string()
            })
            .collect()
    }

    /// The picture cells shown: (screen row, column, picture ID).
    fn pictures(&self) -> Vec<(usize, usize, u32)> {
        let mut out = Vec::new();
        for (r, row) in self.cells.iter().enumerate() {
            for (c, cell) in row.iter().enumerate() {
                if let Some(rest) = cell.strip_prefix('\u{1}') {
                    out.push((r, c, rest.split(':').next().unwrap().parse().unwrap()));
                }
            }
        }
        out
    }
}

/// A window attached to a world's session over the language.
struct Window {
    writer: Box<dyn Write + Send>,
    messages: Receiver<ToWindow>,
    /// While set, the window takes nothing from its connection, as a window
    /// that can't keep up.
    paused: Arc<AtomicBool>,
    grid: Grid,
    /// Every message but drawing, in order.
    seen: Vec<to_window::Message>,
    /// Each Draw's number (Draw.update), in order.
    numbers: Vec<u64>,
    /// The connection has ended.
    closed: bool,
}

/// Gap (f): a program a person's key (or the menu) starts answers with the pane it was
/// started over, not as in no pane: the window presses a key bound to `role start` (it was
/// `run-shell -b`, which left the world, ORD-45), and the program it starts asks the world
/// which pane is its own.
fn a_key_started_program_answers_with_its_pane() {
    let world = World::start("keypane", "");
    let mut window = Window::attach(&world, 80, 24);
    window.until("the window drawn", drawn);
    let out = world.dir.join("where.out");
    let exe = std::env::current_exe().unwrap().display().to_string();
    let out_text = out.display().to_string();
    for (k, v) in [
        ("ATT55_PANE", "where"),
        ("ATT55_WHERE_WORLD", world.name.as_str()),
        ("ATT55_WHERE_OUT", out_text.as_str()),
    ] {
        world.run(&["environment", "set", "-g", k, v]);
    }
    world.run(&["key", "bind", "-n", "F12", "role", "start", "--", &exe]);
    window.named_key(NamedKey::KeyF12);
    let deadline = Instant::now() + WAIT;
    let got = loop {
        if let Ok(text) = std::fs::read_to_string(&out) {
            if !text.is_empty() {
                break text;
            }
        }
        assert!(
            Instant::now() < deadline,
            "the key's program never said where it is"
        );
        std::thread::sleep(Duration::from_millis(50));
    };
    let pane = world.run(&["message", "show", "-p", "-t", "primary", "#{pane_id}"]);
    assert_eq!(
        got.trim(),
        pane.trim().trim_start_matches('%'),
        "a program the key started answers with the pane it was pressed over"
    );
}

/// A build folder for the move's tests: its `ordos` is this test binary, which started as
/// `ordos window --world <name>` connects as a window and stays (main), so the move counts
/// the window it starts as moved once it connects (kb ordos-move-moved-means-running); its
/// start is marked in the window role's log, and no window opens on the desktop.
fn fake_build(world: &World) -> std::path::PathBuf {
    let dir = world.dir.join("build");
    std::fs::create_dir_all(&dir).unwrap();
    let file = if cfg!(windows) { "ordos.exe" } else { "ordos" };
    copy_program(&std::env::current_exe().unwrap(), &dir.join(file));
    // The move starts the folder's copy under the running server's own name.
    let own = std::path::Path::new(env!("CARGO_BIN_EXE_ordos-dev")).file_name().unwrap();
    copy_program(&std::env::current_exe().unwrap(), &dir.join(own));
    dir
}

/// Moves the world's window onto `folder` on a connection of its own (the move waits for
/// the window's notice), answering on the channel.
fn move_window(
    world: &World,
    folder: &std::path::Path,
    window: &str,
    notice: Option<u32>,
    changed: &[&str],
) -> Receiver<at_language::MoveAnswer> {
    let (tx, rx) = mpsc::channel();
    let name = world.name.clone();
    let folder = folder.display().to_string();
    let window = window.to_string();
    let changed: Vec<String> = changed.iter().map(|c| c.to_string()).collect();
    std::thread::spawn(move || {
        let tool = at_language::World::connect(&name).expect("a tool's connection");
        let answer = tool
            .ordos_move(at_language::OrdosMove {
                folder,
                changed,
                message: vec![],
                window,
                notice,
                ..Default::default()
            })
            .expect("the move's answer");
        let _ = tx.send(answer);
    });
    rx
}

fn window_outcome(answer: &at_language::MoveAnswer) -> at_language::MoveOutcome {
    answer
        .roles
        .iter()
        .find(|r| r.role == "window")
        .map(|r| r.outcome())
        .expect("the window in the move's answer")
}

/// What the world started once a window is among it: the move starts a window only once the
/// one it replaces has ended (the test's window, attached from this process, ends when its
/// connection does).
fn started_window(world: &World) -> String {
    let deadline = Instant::now() + WAIT;
    loop {
        let record = started(world);
        if record.contains("--world") || Instant::now() >= deadline {
            return record;
        }
        std::thread::sleep(Duration::from_millis(200));
    }
}

/// The windows the world started, as the start marks in the window role's own log beside the
/// world's (started.c): @ordos-started holds only what still runs, and the test's fake build
/// exits at once.
fn started(world: &World) -> String {
    std::fs::read_to_string(world.path("window.log")).unwrap_or_default()
}

fn notice_shown(grid: &Grid) -> bool {
    grid.text().contains("moves to a new build")
}

/// The move's notice on a changed window, drawn by the sessions role: Enter moves now; the
/// window is told it was replaced, and the new one starts from the new build in front, as
/// the old one had the focus.
fn move_notice_enter_moves() {
    let world = World::start("notice-enter", "");
    let build = fake_build(&world);
    let mut window = Window::attach(&world, 80, 24);
    window.until("the window drawn", drawn);
    window.send(from_window::Message::Focus(Focus { focused: true }));
    let answer = move_window(&world, &build, "", Some(30), &["window"]);
    window.until("the notice", notice_shown);
    window.named_key(NamedKey::KeyEnter);
    let answer = answer.recv_timeout(WAIT).expect("the move answered");
    assert_eq!(window_outcome(&answer), at_language::MoveOutcome::MoveMoved, "{answer:?}");
    let exit = window.until_closed();
    assert_eq!(exit.reason(), ExitReason::ExitReplaced);
    let record = started_window(&world);
    assert!(record.contains(&format!("{}", build.display())), "{record}");
    assert!(record.contains("window --world"), "{record}");
    assert!(!record.contains("--behind"), "it had the focus: {record}");
}

/// Esc keeps the old window, reported as kept: it stays attached and nothing starts.
fn move_notice_esc_keeps() {
    let world = World::start("notice-esc", "");
    let build = fake_build(&world);
    let mut window = Window::attach(&world, 80, 24);
    window.until("the window drawn", drawn);
    let answer = move_window(&world, &build, "", Some(30), &["window"]);
    window.until("the notice", notice_shown);
    window.named_key(NamedKey::KeyEscape);
    let answer = answer.recv_timeout(WAIT).expect("the move answered");
    assert_eq!(window_outcome(&answer), at_language::MoveOutcome::MoveKept);
    window.until("the notice gone", |g| !notice_shown(g));
    world.run(&["session", "has", "-t", "primary"]);
    let clients = world.run(&["client", "list", "-F", "#{client_session}"]);
    assert!(clients.contains("primary"), "the window stays: {clients}");
    assert!(!started(&world).contains("--world"), "nothing started");
}

/// The notice runs out: the window moves, and comes back behind, as it didn't have the focus.
fn move_notice_runs_out_and_moves_behind() {
    let world = World::start("notice-time", "");
    let build = fake_build(&world);
    let mut window = Window::attach(&world, 80, 24);
    window.until("the window drawn", drawn);
    window.send(from_window::Message::Focus(Focus { focused: false }));
    let answer = move_window(&world, &build, "", Some(1), &["window"]);
    let answer = answer.recv_timeout(WAIT).expect("the move answered");
    assert_eq!(window_outcome(&answer), at_language::MoveOutcome::MoveMoved, "{answer:?}");
    let exit = window.until_closed();
    assert_eq!(exit.reason(), ExitReason::ExitReplaced);
    let record = started_window(&world);
    assert!(
        record.contains("--behind"),
        "it didn't have the focus: {record}"
    );
}

/// Told where the world's window goes, with none running (at-update after its bridge): one
/// opens there.
fn move_told_where_opens_a_window() {
    let world = World::start("notice-told", "");
    let build = fake_build(&world);
    let answer = move_window(&world, &build, "behind", None, &[]);
    let answer = answer.recv_timeout(WAIT).expect("the move answered");
    let record = started_window(&world);
    assert!(record.contains("window --world "), "{record} {answer:?}");
    assert!(record.contains("--behind"), "{record}");
}

/// The file a resident build's menus program is.
const MENUS: &str = if cfg!(windows) { "menus.exe" } else { "menus" };

/// A build folder whose menus program is this test binary: run with `--serve` it is a menu
/// resident (main), staying until its world closes its pipe.
fn resident_build(world: &World, name: &str) -> PathBuf {
    let dir = world.dir.join(name);
    std::fs::create_dir_all(&dir).unwrap();
    copy_program(&std::env::current_exe().unwrap(), &dir.join(MENUS));
    dir
}

/// A program file copied for a world to run. On Unix by `cp`, a process of its own: copied
/// here, its file is open for writing in this process while the test's other threads start
/// programs, and a child holding it between fork and exec makes the world's exec of the copy
/// fail with ETXTBSY (seen once, the resident never running).
fn copy_program(from: &std::path::Path, to: &std::path::Path) {
    if cfg!(windows) {
        std::fs::copy(from, to).unwrap();
    } else {
        let ok = Command::new("cp").arg(from).arg(to).status().expect("cp");
        assert!(ok.success(), "cp {} {}", from.display(), to.display());
    }
}

/// The fake resident's menus, as fzt-automate's serve.go frames them: each menu opened ('O')
/// draws `menu <id> from <build>` (a 'D' frame), and a key with Escape in it ('I') ends it
/// with 130, as a cancelled menu does (an 'X' frame); a close ('C') ends it with nothing sent.
/// It reads until its world closes its pipe.
fn serve_menus(mut out: std::io::Stdout) {
    use std::io::Read;
    let build = std::env::current_exe()
        .ok()
        .and_then(|e| e.parent()?.file_name()?.to_str().map(String::from))
        .unwrap_or_default();
    let frame = |kind: u8, id: u32, data: &[u8]| {
        let mut f = vec![kind];
        f.extend_from_slice(&id.to_le_bytes());
        f.extend_from_slice(&(data.len() as u32).to_le_bytes());
        f.extend_from_slice(data);
        f
    };
    let mut stdin = std::io::stdin();
    let mut header = [0u8; 9];
    while stdin.read_exact(&mut header).is_ok() {
        let id = u32::from_le_bytes(header[1..5].try_into().unwrap());
        let len = u32::from_le_bytes(header[5..9].try_into().unwrap()) as usize;
        let mut data = vec![0u8; len];
        if stdin.read_exact(&mut data).is_err() {
            return;
        }
        let reply = match header[0] {
            b'O' => frame(
                b'D',
                id,
                format!("\x1b[H menu {id} from {build}").as_bytes(),
            ),
            b'I' if data.contains(&0x1b) => frame(b'X', id, &130u32.to_le_bytes()),
            _ => continue,
        };
        if out.write_all(&reply).and_then(|_| out.flush()).is_err() {
            return;
        }
    }
}

/// The menus resident as list-roles has it: its pid and its build's folder.
fn resident_role(world: &World) -> Option<(u32, String)> {
    world.run(&["role", "list"]).lines().find_map(|line| {
        let mut words = line.splitn(3, ' ');
        if words.next()? != "menus" {
            return None;
        }
        let pid = words.next()?.parse().ok()?;
        Some((pid, words.next()?.to_string()))
    })
}

/// Whether process pid is running.
fn running(pid: u32) -> bool {
    if cfg!(windows) {
        let out = Command::new("tasklist")
            .args(["/FI", &format!("PID eq {pid}"), "/NH", "/FO", "CSV"])
            .output()
            .expect("tasklist");
        String::from_utf8_lossy(&out.stdout).contains(&format!("\"{pid}\""))
    } else {
        std::path::Path::new(&format!("/proc/{pid}")).exists()
    }
}

/// A menu resident is a role the move sees: list-roles names it by its program's name and
/// its build's folder; moved onto a new build, its replacement runs from that build at once,
/// answered moved with its pid, and the old copy, with no menu open on it, is ended. (fzt-automate's
/// resident no longer watches for a new release itself; join-tools-menu's request.)
fn move_starts_a_resident_from_the_new_build() {
    let world = World::start("resident", "");
    let a = resident_build(&world, "a");
    let b = resident_build(&world, "b");
    world.run(&["role", "start", "-S", &a.join(MENUS).display().to_string()]);
    let (old, folder) = resident_role(&world).expect("the resident among the roles");
    assert_eq!(folder, a.display().to_string(), "its build's folder");

    let answer = move_window(&world, &b, "", None, &["menus"])
        .recv_timeout(WAIT)
        .expect("the move answered");
    let moved = answer
        .roles
        .iter()
        .find(|r| r.role == "menus")
        .unwrap_or_else(|| panic!("the resident in the move's answer: {answer:?}"));
    assert_eq!(
        moved.outcome(),
        at_language::MoveOutcome::MoveMoved,
        "{moved:?}"
    );
    assert!(moved.new_pid != 0 && moved.new_pid != old, "{moved:?}");
    let (now, folder) = resident_role(&world).expect("its replacement among the roles");
    assert_eq!(now, moved.new_pid, "the replacement is the one listed");
    assert_eq!(folder, b.display().to_string(), "from the new build");
    assert!(running(now), "the replacement runs");
    let deadline = Instant::now() + WAIT;
    while running(old) {
        assert!(Instant::now() < deadline, "the old copy {old} still runs");
        std::thread::sleep(Duration::from_millis(100));
    }
}

/// A menu resident's replacement is up only once it says it serves (its 'U' frame), and the
/// old copy takes the menus until then: one that ends first is answered failed with its exit,
/// and the old copy, which never stopped, serves on (kb ordos-move-moved-means-running; it was
/// answered moved once spawned, and the old copy retired at once).
fn move_fails_a_resident_that_ends_before_it_serves() {
    let world = World::start("resident-dies", "");
    let a = resident_build(&world, "a");
    let dies = resident_build(&world, "dies");
    world.run(&["role", "start", "-S", &a.join(MENUS).display().to_string()]);
    let (old, _) = resident_role(&world).expect("the resident among the roles");

    let answer = move_window(&world, &dies, "", None, &["menus"])
        .recv_timeout(WAIT)
        .expect("the move answered");
    let menus = answer
        .roles
        .iter()
        .find(|r| r.role == "menus")
        .unwrap_or_else(|| panic!("the resident in the move's answer: {answer:?}"));
    assert_eq!(
        menus.outcome(),
        at_language::MoveOutcome::MoveFailed,
        "{menus:?}"
    );
    assert_eq!(menus.exit, 3, "its new copy's exit: {menus:?}");
    assert_eq!(
        menus.restored(),
        at_language::RoleRestored::Running,
        "{menus:?}"
    );
    let (now, folder) = resident_role(&world).expect("the old copy among the roles");
    assert_eq!(now, old, "the old copy serves on");
    assert_eq!(folder, a.display().to_string(), "from the old build");
    assert!(running(old), "the old copy runs");
}

/// A menu resident that sends a frame of a kind no resident sends, or one claiming more bytes
/// than any frame has, is ended, said once in the log, and the world answers at once; one that
/// stops partway through a frame is waited for (its next bytes are an event; nothing else
/// says it has stopped) while the world answers at once. Before TMUX-282 an unknown kind was
/// read past and a 4 GiB length waited for, the resident running on in both (the hub's item 5,
/// after w11's sessions role stopped answering when w12's resident sent its first 'U').
fn a_resident_that_sends_what_cant_be_read() {
    for (build, ended) in [("badkind", true), ("hugelen", true), ("midframe", false)] {
        let world = World::start(&format!("resident-{build}"), "");
        let dir = resident_build(&world, build);
        world.run(&[
            "role",
            "start",
            "-S",
            &dir.join(MENUS).display().to_string(),
        ]);
        // Its pid from the file it writes as it starts, not from list-roles: the world ends
        // one that goes wrong within milliseconds, before a listing may see it (the test
        // waited to see it listed first, so it failed on the fixed code, TMUX-283).
        let deadline = Instant::now() + WAIT;
        let pid: u32 = loop {
            if let Some(pid) = std::fs::read_to_string(dir.join("pid"))
                .ok()
                .and_then(|s| s.trim().parse().ok())
            {
                break pid;
            }
            assert!(Instant::now() < deadline, "{build}: the resident never ran");
            std::thread::sleep(Duration::from_millis(50));
        };
        if ended {
            while !world_log(&world).contains("sent what can't be read") {
                assert!(
                    Instant::now() < deadline,
                    "{build}: nothing logged: {}",
                    world_log(&world)
                );
                std::thread::sleep(Duration::from_millis(50));
            }
            while running(pid) || resident_role(&world).is_some() {
                assert!(
                    Instant::now() < deadline,
                    "{build}: the resident {pid} was not ended"
                );
                std::thread::sleep(Duration::from_millis(50));
            }
        }
        let asked = Instant::now();
        let shown = world.run(&["message", "show", "-p", "#{pid}"]);
        assert!(
            !shown.trim().is_empty(),
            "{build}: the world answered a request"
        );
        assert!(
            asked.elapsed() < Duration::from_secs(5),
            "{build}: the world answered at once, not after {:?}",
            asked.elapsed()
        );
        if !ended {
            assert!(running(pid), "{build}: the resident waits, not ended");
        }
    }
}

/// A window with a resident's menu open: F5 is bound to open one, as the at menu is, on the
/// window's own client. Returns the window, its client's name and the resident's pid.
fn window_with_a_menu(world: &World, menus: &std::path::Path) -> (Window, String, u32) {
    let menus = menus.display().to_string();
    world.run(&["role", "start", "-S", &menus]);
    let deadline = Instant::now() + WAIT;
    let pid = loop {
        if let Some((pid, _)) = resident_role(world) {
            break pid;
        }
        assert!(Instant::now() < deadline, "the resident never ran");
        std::thread::sleep(Duration::from_millis(50));
    };
    world.run(&["key", "bind", "-n", "F5", "palette", "open", "-S", &menus]);
    let mut window = Window::attach(world, 80, 24);
    window.until("the window drawn", drawn);
    let client = world.run(&["client", "list", "-F", "#{client_name}"]);
    window.named_key(NamedKey::KeyF5);
    window.until("the menu", |g| g.text().contains(" menu "));
    (window, client, pid)
}

/// What the world's log (ORDOS_LOG) holds.
fn world_log(world: &World) -> String {
    std::fs::read_to_string(world.path("tmux.log")).unwrap_or_default()
}

/// A request is answered at once: the world isn't held by what it waits for.
fn answers_at_once(world: &World, what: &str) -> String {
    let asked = Instant::now();
    let status = world.run(&["message", "show", "-p", "#{server_upgrade}"]);
    assert!(
        asked.elapsed() < Duration::from_secs(5),
        "{what}: a request took {:?}",
        asked.elapsed()
    );
    status
}

/// upgrade-server with a menu open on an attached window waits for it, and says so in the
/// world's log (which client, what is open, since when), not only in its debug log; while it
/// waits the world answers requests at once and the menu is drawn and answers Escape, and
/// closing it lets the hand-over finish (TMUX-283, the hub's item 1: a move started with a menu
/// open never finished, its log saying nothing of what it waited for).
fn upgrade_server_with_a_menu_open() {
    let world = World::start("upgrade-menu", "");
    let a = resident_build(&world, "a");
    let (mut window, client, _) = window_with_a_menu(&world, &a.join(MENUS));
    let old = world.pid().unwrap();
    // The request is taken at once; the hand-over runs once the world is quiet.
    world.run(
        &move_words(&next_build(&world.dir))
            .each_ref()
            .map(|w| w.as_str()),
    );
    // It waits for the menu, and the log says so, naming the client and what is open.
    let held = format!("client {client} has a popup open");
    let deadline = Instant::now() + WAIT;
    while !world_log(&world).contains(&held) {
        assert!(
            Instant::now() < deadline,
            "the log never said what the hand-over waits for: {}",
            world_log(&world)
        );
        std::thread::sleep(Duration::from_millis(100));
    }
    assert!(world_log(&world).contains("upgrade-server waits"));
    let status = answers_at_once(&world, "while the menu holds the hand-over");
    assert!(status.starts_with("waiting: "), "{status}");
    assert_eq!(world.pid(), Some(old), "not handed over with the menu open");
    window.until("the menu still drawn", |g| g.text().contains(" menu "));
    // Escape closes it, and the hand-over goes on at once.
    window.named_key(NamedKey::KeyEscape);
    let deadline = Instant::now() + WAIT;
    while world.pid() == Some(old) {
        assert!(
            Instant::now() < deadline,
            "not handed over once the menu closed: {}",
            world.format("primary", "#{server_upgrade}")
        );
        window.take(Duration::from_millis(100), &mut |_| {});
    }
    assert!(
        world_log(&world).contains("upgrade-server goes on"),
        "the log says the wait ended"
    );
    answers_at_once(&world, "after the hand-over");
}

/// A menu resident moved while a menu is open on its old copy: the new copy's 'U' is read and
/// the move answers moved at once, while the old copy keeps the open menu (drawn, answering
/// Escape) and the world answers requests; once the menu closes the old copy ends, and the
/// next menu is the new copy's. Nothing waits on the other in a circle (TMUX-283).
fn a_resident_moved_with_a_menu_open_on_its_old_copy() {
    let world = World::start("resident-menu-move", "");
    let a = resident_build(&world, "a");
    let b = resident_build(&world, "b");
    let (mut window, _, old) = window_with_a_menu(&world, &a.join(MENUS));
    window.until("the old copy's menu", |g| g.text().contains("from a"));

    let answer = move_window(&world, &b, "", None, &["menus"])
        .recv_timeout(WAIT)
        .expect("the move answered with a menu open");
    let menus = answer
        .roles
        .iter()
        .find(|r| r.role == "menus")
        .unwrap_or_else(|| panic!("the resident in the move's answer: {answer:?}"));
    assert_eq!(
        menus.outcome(),
        at_language::MoveOutcome::MoveMoved,
        "{menus:?}"
    );
    answers_at_once(&world, "after the move, the menu open");
    assert!(running(old), "the old copy keeps its open menu");
    window.until("the open menu still drawn", |g| g.text().contains("from a"));

    window.named_key(NamedKey::KeyEscape);
    window.until("the menu closed", |g| !g.text().contains(" menu "));
    let deadline = Instant::now() + WAIT;
    while running(old) {
        assert!(Instant::now() < deadline, "the old copy {old} still runs");
        std::thread::sleep(Duration::from_millis(100));
    }
    window.named_key(NamedKey::KeyF5);
    window.until("the new copy's menu", |g| g.text().contains("from b"));
}

/// `conn --world <name>`: a role ready once it connects (readiness CONNECTED). It connects,
/// sends one request (a connection is the world's once it asks something), and stays until
/// its world ends it.
fn connecting_role(name: &str) {
    let tool = at_language::World::connect(name).expect("connect to the world");
    let _ = tool.list(at_language::List {
        kind: at_language::ListKind::ListPanes as i32,
        scope: at_language::ListScope::All as i32,
        ..Default::default()
    });
    loop {
        std::thread::park();
    }
}

/// The move as the proofs ran it (w12 to C12): a window attached with a menu open, and the
/// sessions role, a role ready once connected and the menu resident all changed. The role's
/// new copy connects and the resident's says it serves, each answered moved, with the menu
/// open; then upgrade-server waits for the menu, saying so in the world's log, the world
/// answering requests meanwhile, and closing the menu hands over at once, wait-move giving
/// the whole answer from the new build (TMUX-283: the move sat on the role's connect and the
/// resident's 'U' for minutes with a menu open, and passed 38 of 38 with none).
fn a_whole_move_with_a_menu_open() {
    let exe = std::path::PathBuf::from(env!("CARGO_BIN_EXE_ordos-dev"));
    let here = exe.parent().unwrap();
    let world = World::start("whole-move-menu", "");
    let a = resident_build(&world, "a");
    let b = resident_build(&world, "b");
    let (ordos, conn) = if cfg!(windows) {
        ("ordos.exe", "conn.exe")
    } else {
        ("ordos", "conn")
    };
    copy_program(&exe, &b.join(ordos));
    // The move starts the new folder's copy under the running server's own name.
    copy_program(&exe, &b.join(exe.file_name().unwrap()));
    if cfg!(windows) {
        for beside in ["conpty.dll", "OpenConsole.exe"] {
            std::fs::copy(here.join(beside), b.join(beside))
                .unwrap_or_else(|e| panic!("{beside} beside {}: {e}", exe.display()));
        }
    }
    let me = std::env::current_exe().unwrap();
    copy_program(&me, &a.join(conn));
    copy_program(&me, &b.join(conn));
    let Endpoint::Label(label) = &world.endpoint else {
        panic!("a world by its name");
    };
    let tool = at_language::World::connect(label).expect("a tool's connection");
    let started = tool
        .role_start(at_language::RoleStart {
            program: Some(at_language::Program {
                argv: vec![
                    a.join(conn).display().to_string(),
                    "conn-role".into(),
                    label.clone(),
                ],
                ..Default::default()
            }),
            readiness: at_language::RoleReadiness::Connected as i32,
            ..Default::default()
        })
        .expect("start the connecting role");
    let (mut window, client, old_menus) = window_with_a_menu(&world, &a.join(MENUS));
    let old = world.pid().unwrap();

    let answer = move_window(&world, &b, "", None, &["sessions", "menus", "conn"])
        .recv_timeout(WAIT)
        .expect("the move answered with a menu open");
    let of = |a: &at_language::MoveAnswer, role: &str| {
        a.roles
            .iter()
            .find(|r| r.role == role)
            .unwrap_or_else(|| panic!("{role} in {a:?}"))
            .clone()
    };
    let menus = of(&answer, "menus");
    assert_eq!(
        menus.outcome(),
        at_language::MoveOutcome::MoveMoved,
        "{menus:?}"
    );
    let role = of(&answer, "conn");
    assert_eq!(
        role.outcome(),
        at_language::MoveOutcome::MoveMoved,
        "{role:?}"
    );
    assert_ne!(role.new_pid, started.pid, "{role:?}");
    assert_eq!(
        of(&answer, "sessions").outcome(),
        at_language::MoveOutcome::MovePending
    );

    // The sessions role's hand-over waits for the menu and says so; the world answers.
    let held = format!("client {client} has a popup open");
    let deadline = Instant::now() + WAIT;
    while !world_log(&world).contains(&held) {
        assert!(
            Instant::now() < deadline,
            "the log never said what the hand-over waits for: {}",
            world_log(&world)
        );
        std::thread::sleep(Duration::from_millis(100));
    }
    answers_at_once(&world, "the hand-over waiting on the menu");
    assert_eq!(world.pid(), Some(old), "not handed over with the menu open");
    assert!(running(old_menus), "the old resident keeps its open menu");
    window.until("the menu still drawn", |g| g.text().contains("from a"));

    window.named_key(NamedKey::KeyEscape);
    let whole = at_language::World::connect(label)
        .expect("a tool's connection")
        .ordos_wait_move(at_language::OrdosWaitMove {
            r#move: answer.r#move,
        })
        .expect("wait-move");
    assert_eq!(
        of(&whole, "sessions").outcome(),
        at_language::MoveOutcome::MoveMoved,
        "{whole:?}"
    );
    assert_ne!(world.pid(), Some(old), "the new build serves");
    answers_at_once(&world, "after the hand-over");
}

/// Ends a process the test started (a server that stopped answering), by its pid.
fn end_process(pid: u32) {
    if cfg!(windows) {
        let _ = Command::new("taskkill")
            .args(["/F", "/PID", &pid.to_string()])
            .output();
    } else {
        let _ = Command::new("kill").args(["-9", &pid.to_string()]).output();
    }
}

/// The sessions role moves while a pane's program floods output holding queries tmux answers,
/// reading its input as a program does. Once the hand-over stopped reading the pane's console,
/// the console blocked on output nobody read and took no input, and the old build wrote the
/// answers to the queries it read last into it from its one thread, waiting forever, while the
/// new build waited for the old one's state (TMUX-292: w13 to C13 after "upgrade-server goes
/// on", the old build's main thread in a write, the new one's reading, for twelve minutes, the
/// log silent). Now nothing is written to a console in the hand-over: what it hasn't taken goes
/// to the new build, which gives it first; the move finishes, the pane runs on, and each step
/// of the hand-over is in the world's log on both sides.
fn a_hand_over_with_a_pane_mid_flood() {
    let exe = std::path::PathBuf::from(env!("CARGO_BIN_EXE_ordos-dev"));
    let here = exe.parent().unwrap();
    let world = World::start("hand-over-flood", "");
    let b = world.dir.join("b");
    std::fs::create_dir_all(&b).unwrap();
    let ordos = if cfg!(windows) { "ordos.exe" } else { "ordos" };
    copy_program(&exe, &b.join(ordos));
    // The move starts the new folder's copy under the running server's own name.
    copy_program(&exe, &b.join(exe.file_name().unwrap()));
    if cfg!(windows) {
        for beside in ["conpty.dll", "OpenConsole.exe"] {
            std::fs::copy(here.join(beside), b.join(beside))
                .unwrap_or_else(|e| panic!("{beside} beside {}: {e}", exe.display()));
        }
    }
    let pane = world.pane_program("queries");
    world.wait_capture(&pane, "query line");
    let old = world.pid().unwrap();

    let answer = move_window(&world, &b, "", None, &["sessions"])
        .recv_timeout(WAIT)
        .expect("the move answered");
    let sessions = |a: &at_language::MoveAnswer| {
        a.roles
            .iter()
            .find(|r| r.role == "sessions")
            .unwrap_or_else(|| panic!("sessions in {a:?}"))
            .clone()
    };
    assert_eq!(
        sessions(&answer).outcome(),
        at_language::MoveOutcome::MovePending,
        "{answer:?}"
    );
    // The whole answer, once the new build has taken over: from a thread, so a hand-over that
    // never finishes fails the test rather than holding it.
    let (tx, rx) = mpsc::channel();
    let label = world.name.clone();
    let id = answer.r#move;
    std::thread::spawn(move || {
        let whole = match at_language::World::connect(&label) {
            Ok(tool) => tool
                .ordos_wait_move(at_language::OrdosWaitMove { r#move: id })
                .map_err(|e| format!("wait-move: {e:?}")),
            Err(e) => Err(format!("connect: {e:?}")),
        };
        let _ = tx.send(whole);
    });
    let whole = match rx.recv_timeout(WAIT) {
        Ok(whole) => whole.expect("wait-move"),
        Err(_) => {
            // The old build holds the world and answers nothing: end it, which ends the new
            // one's wait for its state, so nothing is left running.
            end_process(old);
            panic!(
                "the hand-over never finished; the world's log:\n{}",
                world_log(&world)
            );
        }
    };
    assert_eq!(
        sessions(&whole).outcome(),
        at_language::MoveOutcome::MoveMoved,
        "{whole:?}"
    );
    assert_ne!(world.pid(), Some(old), "the new build serves");
    answers_at_once(&world, "after the hand-over");
    let log = world_log(&world);
    for step in [
        "upgrade-server hands over",
        "waiting for the new build to take everything over",
        "upgrade-server takes over",
        "holds everything",
    ] {
        assert!(log.contains(step), "the log has no {step:?}:\n{log}");
    }
    // The pane's program runs on, read by the new build.
    assert_eq!(
        world.format(&pane, "#{pane_dead}"),
        "0",
        "the pane's program ended"
    );
    let before = world.capture(&pane).join("\n");
    let deadline = Instant::now() + WAIT;
    while world.capture(&pane).join("\n") == before {
        assert!(
            Instant::now() < deadline,
            "the pane's program stopped drawing"
        );
        std::thread::sleep(Duration::from_millis(100));
    }
}

/// A window attached while the sessions role moves to a new build stays attached and drawn on:
/// a line typed into it after the move runs in its pane and is drawn in it (ORD-45: across
/// the v5 bridge the window kept its connection and its keys reached the pane, but nothing
/// was drawn on it again).
fn a_window_draws_after_its_sessions_move() {
    let exe = std::path::PathBuf::from(env!("CARGO_BIN_EXE_ordos-dev"));
    let here = exe.parent().unwrap();
    let world = World::start("window-after-move", "");
    let b = world.dir.join("b");
    std::fs::create_dir_all(&b).unwrap();
    let ordos = if cfg!(windows) { "ordos.exe" } else { "ordos" };
    copy_program(&exe, &b.join(ordos));
    // The move starts the new folder's copy under the running server's own name.
    copy_program(&exe, &b.join(exe.file_name().unwrap()));
    if cfg!(windows) {
        for beside in ["conpty.dll", "OpenConsole.exe"] {
            std::fs::copy(here.join(beside), b.join(beside))
                .unwrap_or_else(|e| panic!("{beside} beside {}: {e}", exe.display()));
        }
    }
    let mut window = Window::attach(&world, 80, 24);
    window.until("the window drawn", drawn);
    window.until("a prompt", prompted);
    window.text_key("echo before-move");
    window.named_key(NamedKey::KeyEnter);
    window.until("the line typed before the move", |g| has_line(g, "before-move"));
    let old = world.pid().unwrap();

    let answer = move_window(&world, &b, "", None, &["sessions"])
        .recv_timeout(WAIT)
        .expect("the move answered");
    let (tx, rx) = mpsc::channel();
    let label = world.name.clone();
    let id = answer.r#move;
    std::thread::spawn(move || {
        let whole = at_language::World::connect(&label)
            .map_err(|e| format!("connect: {e:?}"))
            .and_then(|tool| {
                tool.ordos_wait_move(at_language::OrdosWaitMove { r#move: id })
                    .map_err(|e| format!("wait-move: {e:?}"))
            });
        let _ = tx.send(whole);
    });
    let whole = rx
        .recv_timeout(WAIT)
        .expect("the hand-over finished")
        .expect("wait-move");
    let sessions = whole
        .roles
        .iter()
        .find(|r| r.role == "sessions")
        .map(|r| r.outcome());
    assert_eq!(sessions, Some(at_language::MoveOutcome::MoveMoved), "{whole:?}");
    assert_ne!(world.pid(), Some(old), "the new build serves");

    window.text_key("echo after-move");
    window.named_key(NamedKey::KeyEnter);
    window.until("the line typed after the move, drawn", |g| has_line(g, "after-move"));
}

/// The sessions role moves in the same move as a window: the old build answers both pending
/// (the new build would start the window after its own move), and wait-move reads the whole
/// answer from the sessions role running after the move. Here the new build's sessions role
/// can't start (its file is a program that ends at once), so the old one carries on and
/// answers both failed.
fn move_with_the_sessions_role_answers_by_wait_move() {
    let world = World::start("wait-move", "");
    let build = world.dir.join("ends-at-once");
    std::fs::create_dir_all(&build).unwrap();
    if cfg!(windows) {
        let windir = std::env::var("SystemRoot").unwrap_or_else(|_| r"C:\Windows".into());
        std::fs::copy(
            std::path::Path::new(&windir).join(r"System32\whoami.exe"),
            build.join("ordos.exe"),
        )
        .unwrap();
        // The move starts the new folder's file under the running server's own name.
        std::fs::copy(build.join("ordos.exe"), build.join("ordos-dev.exe")).unwrap();
    } else {
        copy_program(std::path::Path::new("/bin/true"), &build.join("ordos"));
        copy_program(std::path::Path::new("/bin/true"), &build.join("ordos-dev"));
    }
    let mut window = Window::attach(&world, 80, 24);
    window.until("the window drawn", drawn);
    let answer = move_window(&world, &build, "", Some(1), &["sessions", "window"]);
    let answer = answer.recv_timeout(WAIT).expect("the move answered");
    let of = |a: &at_language::MoveAnswer, role: &str| {
        a.roles
            .iter()
            .find(|r| r.role == role)
            .unwrap_or_else(|| panic!("{role} in {a:?}"))
            .outcome()
    };
    assert_eq!(of(&answer, "window"), at_language::MoveOutcome::MovePending);
    assert_eq!(
        of(&answer, "sessions"),
        at_language::MoveOutcome::MovePending
    );
    assert_ne!(answer.r#move, 0, "the move's number: {answer:?}");
    let Endpoint::Label(label) = &world.endpoint else {
        panic!("a world by its name");
    };
    let tool = at_language::World::connect(label).expect("a tool's connection");
    let whole = tool
        .ordos_wait_move(at_language::OrdosWaitMove {
            r#move: answer.r#move,
        })
        .expect("wait-move");
    assert_eq!(of(&whole, "sessions"), at_language::MoveOutcome::MoveFailed);
    assert_eq!(of(&whole, "window"), at_language::MoveOutcome::MoveFailed);
}

/// `ATT55_PANE=where`: asks the world in ATT55_WHERE_WORLD which pane this process is in
/// and writes its number, or `none`, to ATT55_WHERE_OUT.
fn where_am_i() {
    let (Ok(name), Ok(out)) = (
        std::env::var("ATT55_WHERE_WORLD"),
        std::env::var("ATT55_WHERE_OUT"),
    ) else {
        return;
    };
    let line = match at_language::World::connect(&name).and_then(|tool| {
        tool.query(at_language::Query {
            target: Some(at_language::Target {
                target: Some(at_language::target::Target::Caller(at_language::Caller {})),
            }),
            fields: vec![at_language::FieldRef {
                field: Some(at_language::field_ref::Field::Known(
                    at_language::Field::PaneId as i32,
                )),
            }],
        })
    }) {
        Ok(record) => record
            .values
            .iter()
            .find_map(|fv| match &fv.value {
                Some(at_language::Value {
                    value: Some(at_language::value::Value::Pane(p)),
                }) => Some(p.id.to_string()),
                _ => None,
            })
            .unwrap_or_else(|| "none".into()),
        Err(e) => format!("error: {e}"),
    };
    let _ = std::fs::write(out, line);
}

impl Window {
    fn attach(world: &World, cols: u32, rows: u32) -> Window {
        let Endpoint::Label(label) = &world.endpoint else {
            panic!("a window dials a world by its name");
        };
        Window::dial(label, cols, rows)
    }

    fn dial(label: &str, cols: u32, rows: u32) -> Window {
        let (mut reader, writer) = transport::dial(label).expect("dial the world");
        let (tx, messages) = mpsc::channel();
        let paused = Arc::new(AtomicBool::new(false));
        let p = paused.clone();
        std::thread::spawn(move || loop {
            while p.load(Ordering::SeqCst) {
                std::thread::sleep(Duration::from_millis(10));
            }
            let Ok((typ, payload)) = transport::read_frame(&mut reader) else {
                break;
            };
            if typ != MSG_WINDOW {
                continue;
            }
            let m = FromSessions::decode(payload.as_slice()).expect("a FromSessions");
            if let Some(from_sessions::Message::Window(w)) = m.message {
                if tx.send(w).is_err() {
                    break;
                }
            }
        });
        let mut window = Window {
            writer,
            messages,
            paused,
            grid: Grid::new(cols as usize, rows as usize),
            seen: Vec::new(),
            numbers: Vec::new(),
            closed: false,
        };
        window.send(from_window::Message::Attach(Attach {
            session: "primary".into(),
            create: true,
            read_only: false,
            ignore_size: false,
            working_directory: std::env::temp_dir().display().to_string(),
            pid: std::process::id(),
            environment: vec![],
            size: Some(Resize {
                cols,
                rows,
                cell_width: 9,
                cell_height: 18,
            }),
            colours: Some(colours(Theme::Dark)),
        }));
        window
    }

    fn send(&mut self, message: from_window::Message) {
        let m = ToSessions {
            id: 0,
            caller: None,
            message: Some(at_language::to_sessions::Message::Window(FromWindow {
                message: Some(message),
            })),
        };
        let mut frame = Vec::new();
        transport::append_frame(
            &mut frame,
            MSG_WINDOW,
            std::process::id(),
            &m.encode_to_vec(),
        );
        self.writer
            .write_all(&frame)
            .and_then(|_| self.writer.flush())
            .expect("write to the world");
    }

    fn text_key(&mut self, text: &str) {
        for ch in text.chars() {
            self.send(from_window::Message::Key(Key {
                key: Some(key::Key::Text(ch.to_string())),
                shift: false,
                meta: false,
                ctrl: false,
                keypad: false,
            }));
        }
    }

    fn named_key(&mut self, named: NamedKey) {
        self.send(from_window::Message::Key(Key {
            key: Some(key::Key::Named(named as i32)),
            shift: false,
            meta: false,
            ctrl: false,
            keypad: false,
        }));
    }

    fn resize(&mut self, cols: u32, rows: u32) {
        self.grid = Grid::new(cols as usize, rows as usize);
        self.send(from_window::Message::Resize(Resize {
            cols,
            rows,
            cell_width: 9,
            cell_height: 18,
        }));
    }

    fn click(&mut self, col: u32, row: u32) {
        for action in [MouseAction::MousePress, MouseAction::MouseRelease] {
            self.send(from_window::Message::Mouse(Mouse {
                col,
                row,
                button: MouseButton::Left as i32,
                action: action as i32,
                shift: false,
                meta: false,
                ctrl: false,
            }));
        }
    }

    /// Take one message, or None when none came in time. A batch is applied
    /// whole; `each` is called after each batch the window would show (no
    /// SYNC open), to check what it shows.
    fn take(&mut self, wait: Duration, each: &mut dyn FnMut(&Grid)) -> Option<()> {
        if self.closed {
            return None;
        }
        match self.messages.recv_timeout(wait) {
            Ok(ToWindow {
                message: Some(to_window::Message::Draw(draw)),
            }) => {
                self.numbers.push(draw.update);
                for op in draw.ops.into_iter().filter_map(|op| op.op) {
                    self.grid.apply(op);
                }
                if !self.grid.syncing {
                    each(&self.grid);
                }
                Some(())
            }
            Ok(ToWindow { message: Some(m) }) => {
                // A picture dropped shows nowhere any more.
                if let to_window::Message::ImageDrop(drop) = &m {
                    let mark = format!("\u{1}{}:", drop.id);
                    for row in self.grid.cells.iter_mut() {
                        for cell in row.iter_mut().filter(|c| c.starts_with(&mark)) {
                            *cell = " ".to_string();
                        }
                    }
                }
                self.seen.push(m);
                Some(())
            }
            Ok(ToWindow { message: None }) => Some(()),
            Err(RecvTimeoutError::Timeout) => None,
            Err(RecvTimeoutError::Disconnected) => {
                self.closed = true;
                None
            }
        }
    }

    /// Apply what the world sends until `done` holds of the window.
    fn until_window(&mut self, what: &str, done: impl Fn(&Window) -> bool) {
        let deadline = Instant::now() + WAIT;
        while !done(self) {
            if let Some(to_window::Message::Exit(exit)) = self.seen.last() {
                panic!(
                    "the window was ended ({}) waiting for {what}:\n{}",
                    exit.message,
                    self.grid.text()
                );
            }
            let left = deadline.saturating_duration_since(Instant::now());
            if self.take(left, &mut |_| {}).is_none() {
                let why = if self.closed {
                    "the connection ended"
                } else {
                    "nothing more came"
                };
                panic!(
                    "{why} waiting for {what}; the window holds:\n{}",
                    self.grid.text()
                );
            }
        }
    }

    /// Apply what the world sends until the grid satisfies `done`.
    fn until(&mut self, what: &str, done: impl Fn(&Grid) -> bool) {
        self.until_window(what, |w| done(&w.grid));
    }

    /// Wait for the connection to end; the Exit it was sent first.
    fn until_closed(&mut self) -> at_language::Exit {
        let deadline = Instant::now() + WAIT;
        while !self.closed {
            assert!(Instant::now() < deadline, "the connection stayed open");
            self.take(Duration::from_millis(200), &mut |_| {});
        }
        self.seen
            .iter()
            .rev()
            .find_map(|m| match m {
                to_window::Message::Exit(e) => Some(e.clone()),
                _ => None,
            })
            .expect("an Exit before the connection closed")
    }
}

/// The window's colours, with a theme.
fn colours(theme: Theme) -> Colours {
    let default = Colour { kind: 0, value: 0 };
    Colours {
        fg: Some(default),
        bg: Some(default),
        cursor: Some(default),
        palette: (0..256u32).map(|i| (i * 0x010101) & 0xffffff).collect(),
        theme: theme as i32,
    }
}

/// A row whose text, trimmed, is exactly `text`.
fn has_line(grid: &Grid, text: &str) -> bool {
    (0..grid.rows).any(|r| grid.row(r).trim() == text)
}

/// The window is drawn: its top row (the pane's title above it) has text.
fn drawn(grid: &Grid) -> bool {
    grid.row(0).trim() != ""
}

/// A prompt is shown: a row ending in ">".
fn prompted(grid: &Grid) -> bool {
    (0..grid.rows).any(|r| grid.row(r).trim_end().ends_with('>'))
}

/// A column drawn as a vertical border on every pane row, and its index: "|"
/// with at-defaults' pane-border-lines simple, "│" with tmux's single.
fn border_column(grid: &Grid) -> Option<usize> {
    (1..grid.cols - 1)
        .find(|&c| (1..grid.rows - 1).all(|r| grid.cells[r][c] == "|" || grid.cells[r][c] == "│"))
}

/// The window shows a pane as tmux holds it.
fn shows_pane(world: &World, window: &Window, pane: &str) -> bool {
    let shown = window.grid.pane(world.pane_box(pane));
    let mut held = world.capture(pane);
    held.resize(shown.len(), String::new());
    shown == held
}

fn window_types_resizes_and_splits() {
    let world = World::start("window", "");
    let mut window = Window::attach(&world, 80, 24);
    window.until("the window drawn", drawn);

    // Typed keys reach the shell, and its output comes back as cells.
    window.until("a prompt", prompted);
    window.text_key("echo hello");
    window.named_key(NamedKey::KeyEnter);
    window.until("hello on a line of its own", |g| has_line(g, "hello"));

    // A resize redraws the whole window at its new size.
    window.resize(100, 30);
    window.until("the window drawn at 100x30", drawn);
    window.until("hello after the resize", |g| has_line(g, "hello"));

    // A split draws the border between two panes, each with its own text.
    world.run(&["pane", "split", "-h", "-t", "primary"]);
    window.until("a border between two panes", |g| border_column(g).is_some());
    window.until("both panes drawn", |g| {
        let Some(x) = border_column(g) else {
            return false;
        };
        let left = (1..g.rows).any(|r| g.cells[r][..x].concat().trim() == "hello");
        let right = (1..g.rows).any(|r| g.cells[r][x + 1..].concat().trim_end().ends_with('>'));
        left && right
    });

    window.send(from_window::Message::Detach(Detach {}));
}

/// The pictures the window was sent, by ID: (width, height, cols, rows, first pixel).
fn stored(window: &Window) -> Vec<(u32, u32, u32, u32, u32, Vec<u8>)> {
    window
        .seen
        .iter()
        .filter_map(|m| match m {
            to_window::Message::ImageStore(is) => Some((
                is.id,
                is.width,
                is.height,
                is.cols,
                is.rows,
                is.pixels.iter().take(4).copied().collect(),
            )),
            _ => None,
        })
        .collect()
}

fn pictures_from_panes() {
    let world = World::start("pictures", "option set -g status off");
    let mut window = Window::attach(&world, 80, 24);
    window.until("the window drawn", drawn);
    let pane = world.pane_program("images");
    world.wait_capture(&pane, "pictures-done");
    let (top, left, _, _) = world.pane_box(&pane);

    // A sixel image (20x24 green pixels), a kitty image placed by ID (20x20
    // red) and a kitty virtual placement shown by placeholders: each arrives
    // once as a picture by ID, then placed over the cells it covers.
    window.until_window("three pictures stored", |w| stored(w).len() >= 3);
    let pics = stored(&window);
    assert_eq!(pics.len(), 3, "each picture once: {pics:?}");
    let sixel = pics
        .iter()
        .find(|p| p.1 == 20 && p.2 == 24)
        .expect("the sixel");
    assert_eq!(sixel.5, vec![0, 255, 0, 255], "the sixel's pixels, as RGBA");
    assert_eq!((sixel.3, sixel.4), (3, 2), "the sixel's cells at 9x18");
    let reds: Vec<_> = pics.iter().filter(|p| p.1 == 20 && p.2 == 20).collect();
    assert_eq!(reds.len(), 2, "the placed and the virtual kitty pictures");
    for red in &reds {
        assert_eq!(red.5, vec![220, 30, 30, 255]);
    }

    let at = |row: usize, id: u32| {
        move |g: &Grid| {
            g.pictures()
                .iter()
                .any(|&(r, c, i)| r == top + row && c == left && i == id)
        }
    };
    window.until("the sixel placed at its row", at(1, sixel.0));
    let (a, b) = (reds[0].0, reds[1].0);
    window.until("the kitty pictures placed at their rows", |g| {
        (at(5, a)(g) && at(9, b)(g)) || (at(5, b)(g) && at(9, a)(g))
    });

    // The pictures go with their pane: each one the window holds is dropped.
    let ids: Vec<u32> = pics.iter().map(|p| p.0).collect();
    world.run(&["pane", "kill", "-t", &pane]);
    window.until_window("every picture dropped", |w| {
        ids.iter().all(|id| {
            w.seen
                .iter()
                .any(|m| matches!(m, to_window::Message::ImageDrop(d) if d.id == *id))
        })
    });
}

fn mouse_paste_focus_and_theme() {
    let world = World::start(
        "input",
        "option set -g mouse on\noption set -g focus-events on\noption set -g status off",
    );
    let mut window = Window::attach(&world, 120, 30);
    window.until("the window drawn", drawn);

    // A click selects the pane under it.
    world.run(&["pane", "split", "-h", "-t", "primary"]);
    window.until("a border between two panes", |g| border_column(g).is_some());
    assert_ne!(world.format("primary", "#{pane_left}"), "0");
    window.click(3, 5);
    let deadline = Instant::now() + WAIT;
    while world.format("primary", "#{pane_left}") != "0" {
        assert!(Instant::now() < deadline, "the click selected no pane");
        window.take(Duration::from_millis(50), &mut |_| {});
    }

    // A program that asked for bracketed paste, focus reports and theme
    // updates gets each, as a terminal would send it.
    let pane = world.pane_program("input");
    world.wait_capture(&pane, "input-ready");
    let input = |w: &Window, text: &str| w.grid.text().replace('\n', "").contains(text);

    window.send(from_window::Message::Paste(Paste {
        text: b"pasted words".to_vec(),
    }));
    window.until_window("one paste in the pane", |w| {
        input(w, "\\e[200~pasted words\\e[201~")
    });

    // A window's focus is only what it says: none until it reports it.
    assert!(!world
        .run(&["client", "list", "-F", "#{client_flags}"])
        .contains("focused"));
    window.send(from_window::Message::Focus(Focus { focused: true }));
    window.until_window("focus in in the pane", |w| input(w, "\\e[I"));
    window.send(from_window::Message::Focus(Focus { focused: false }));
    window.until_window("focus out in the pane", |w| input(w, "\\e[I\\e[O"));
    assert!(!world
        .run(&["client", "list", "-F", "#{client_flags}"])
        .contains("focused"));
    window.send(from_window::Message::Focus(Focus { focused: true }));
    window.until_window("focus in again", |w| input(w, "\\e[I\\e[O\\e[I"));
    assert!(world
        .run(&["client", "list", "-F", "#{client_flags}"])
        .contains("focused"));

    window.send(from_window::Message::Colours(colours(Theme::Light)));
    window.until_window("the light theme in the pane", |w| input(w, "\\e[?997;2n"));
}

fn spare_space_background_effects() {
    let world = World::start("spare", "option set -g status off");
    let mut window = Window::attach(&world, 80, 24);
    window.until("the window drawn", drawn);

    // The effects the window draws come back as the background its tmux
    // window was dealt, which the window's option keeps.
    let names = ["aurora", "drift"];
    window.send(from_window::Message::Effects(Effects {
        names: names.iter().map(|n| n.to_string()).collect(),
    }));
    let dealt = |w: &Window| {
        w.seen.iter().rev().find_map(|m| match m {
            to_window::Message::Background(b) if !b.effect.is_empty() => Some(b.effect.clone()),
            _ => None,
        })
    };
    window.until_window("a background", |w| dealt(w).is_some());
    let effect = dealt(&window).unwrap();
    assert!(names.contains(&effect.as_str()), "dealt {effect:?}");
    assert_eq!(
        world.run(&[
            "option",
            "show",
            "-wqv",
            "-t",
            "primary",
            "@ambience-effect"
        ]),
        effect
    );

    // A pane program's spare-space request reaches the window as the screen
    // row it comes to.
    let pane = world.pane_program("spare");
    world.wait_capture(&pane, "spare-done");
    let (top, _, _, _) = world.pane_box(&pane);
    let want = Some((top + 2) as u32);
    window.until_window("the spare-space row", |w| {
        w.seen
            .iter()
            .any(|m| matches!(m, to_window::Message::SpareSpace(s) if s.row == want))
    });
}

/// A tool's ClientSwitch naming no client moves the best client (design
/// language-and-tools 2.8): with one window attached, that window, to the
/// session named.
fn switch_client_with_no_client_moves_the_window() {
    let world = World::start("switch", "");
    let mut window = Window::attach(&world, 80, 24);
    window.until("the window drawn", drawn);
    world.run(&["session", "new", "-d", "-s", "other"]);
    let tool = at_language::World::connect(&world.name).expect("a tool's connection");

    // Gap (e): a Query on a pane names the client showing it, never the
    // tool's own connection.
    let window_client = world
        .run(&["client", "list", "-F", "#{client_session} #{client_name}"])
        .lines()
        .find_map(|l| l.trim().strip_prefix("primary ").map(str::to_string))
        .expect("the window's client");
    let pane_id = world.run(&["message", "show", "-p", "-t", "primary", "#{pane_id}"]);
    let record = tool
        .query(at_language::Query {
            target: Some(at_language::Target {
                target: Some(at_language::target::Target::Pane(at_language::PaneId {
                    id: pane_id.trim_start_matches('%').parse().unwrap(),
                })),
            }),
            fields: vec![at_language::FieldRef {
                field: Some(at_language::field_ref::Field::Known(
                    at_language::Field::ClientName as i32,
                )),
            }],
        })
        .expect("a query of the window's pane");
    let named = record.values.iter().find_map(|fv| match &fv.value {
        Some(at_language::Value {
            value: Some(at_language::value::Value::Text(t)),
        }) => Some(t.clone()),
        _ => None,
    });
    assert_eq!(
        named.as_deref(),
        Some(window_client.as_str()),
        "client_name is the window's client"
    );
    tool.client_switch(at_language::ClientSwitch {
        target: Some(at_language::Target {
            target: Some(at_language::target::Target::SessionNamed("other".into())),
        }),
        ..Default::default()
    })
    .expect("switch-client with no -c");
    let deadline = Instant::now() + WAIT;
    loop {
        let sessions = world.run(&["client", "list", "-F", "#{client_session}"]);
        // A tool's own connection shows in no session.
        let shown: Vec<&str> = sessions
            .lines()
            .map(str::trim)
            .filter(|l| !l.is_empty())
            .collect();
        if shown == ["other"] {
            break;
        }
        assert!(
            Instant::now() < deadline,
            "the window shows {sessions:?}, not other"
        );
        std::thread::sleep(Duration::from_millis(50));
    }
}

fn exit_on_detach_and_session_end() {
    let world = World::start("exit", "");

    // Detached by a command: Exit (Detached), and the connection closes.
    let mut window = Window::attach(&world, 80, 24);
    window.until("the window drawn", drawn);
    world.run(&["client", "detach", "-s", "primary"]);
    let exit = window.until_closed();
    assert_eq!(exit.reason(), ExitReason::ExitDetached);

    // The window detaching itself is answered the same way, and its
    // session stays.
    let mut window = Window::attach(&world, 80, 24);
    window.until("the window drawn", drawn);
    window.send(from_window::Message::Detach(Detach {}));
    let exit = window.until_closed();
    assert_eq!(exit.reason(), ExitReason::ExitDetached);
    world.run(&["session", "has", "-t", "primary"]);

    // The session ending ends the window's attachment.
    let mut window = Window::attach(&world, 80, 24);
    window.until("the window drawn", drawn);
    let _ = world.tmux(&["session", "kill", "-t", "primary"]);
    let exit = window.until_closed();
    assert_eq!(exit.reason(), ExitReason::ExitSessionEnded);
}

/// The most memory the process has held, in bytes.
fn peak_memory(pid: u32) -> u64 {
    #[cfg(windows)]
    {
        #[repr(C)]
        #[derive(Default)]
        struct Counters {
            cb: u32,
            page_faults: u32,
            peak_working_set: usize,
            working_set: usize,
            quota_peak_paged: usize,
            quota_paged: usize,
            quota_peak_nonpaged: usize,
            quota_nonpaged: usize,
            pagefile: usize,
            peak_pagefile: usize,
        }
        #[link(name = "kernel32")]
        unsafe extern "system" {
            fn OpenProcess(access: u32, inherit: i32, pid: u32) -> isize;
            fn K32GetProcessMemoryInfo(h: isize, c: *mut Counters, cb: u32) -> i32;
            fn CloseHandle(h: isize) -> i32;
        }
        let mut c = Counters {
            cb: std::mem::size_of::<Counters>() as u32,
            ..Default::default()
        };
        // SAFETY: the handle is checked and closed; c is the size it says.
        unsafe {
            let h = OpenProcess(0x1000, 0, pid);
            assert_ne!(h, 0, "open the server's process");
            assert_ne!(K32GetProcessMemoryInfo(h, &mut c, c.cb), 0);
            CloseHandle(h);
        }
        c.peak_pagefile as u64
    }
    #[cfg(not(windows))]
    {
        let status = std::fs::read_to_string(format!("/proc/{pid}/status")).unwrap();
        let line = status
            .lines()
            .find(|l| l.starts_with("VmHWM:"))
            .expect("VmHWM");
        let kb: u64 = line.split_whitespace().nth(1).unwrap().parse().unwrap();
        kb * 1024
    }
}

fn flood_is_bounded_and_converges() {
    let world = World::start(
        "flood",
        "option set -g status off\noption set -g history-limit 1000",
    );
    let mut window = Window::attach(&world, 80, 24);
    window.until("the window drawn", drawn);
    window.until("a prompt", prompted);
    let pid = world.pid().expect("the server's pid");
    let before = peak_memory(pid);

    // A window that takes nothing while a pane writes as fast as it can for
    // a second: tmux stops drawing for it rather than keeping what it can't
    // send.
    window.paused.store(true, Ordering::SeqCst);
    let pane = world.pane_program("flood");
    world.wait_capture(&pane, "FLOOD-END");
    let after = peak_memory(pid);
    let grown = after.saturating_sub(before);
    assert!(
        grown < 64 << 20,
        "the server grew {} MB for a window that took nothing",
        grown >> 20
    );

    // Once it takes again, it shows the pane as tmux holds it.
    window.paused.store(false, Ordering::SeqCst);
    let deadline = Instant::now() + WAIT;
    while !shows_pane(&world, &window, &pane) {
        assert!(
            Instant::now() < deadline,
            "the window never showed the pane as it is:\n{}\n---\n{}",
            window.grid.text(),
            world.capture(&pane).join("\n")
        );
        window.take(Duration::from_millis(100), &mut |_| {});
    }
}

fn wrap_inside_margins() {
    let world = World::start("wrap", "option set -g status off");
    let mut window = Window::attach(&world, 80, 24);
    window.until("the window drawn", drawn);
    window.until("a prompt", prompted);
    window.text_key("echo hello");
    window.named_key(NamedKey::KeyEnter);
    window.until("hello", |g| has_line(g, "hello"));
    let left = world.format("primary", "#{pane_id}");

    // Long lines wrapping and scrolling in the right-hand pane move only that
    // pane's columns: the left pane is as it was, and each shows as tmux
    // holds it.
    let me = std::env::current_exe().unwrap().display().to_string();
    let right = world.run(&[
        "pane",
        "split",
        "-h",
        "-P",
        "-F",
        "#{pane_id}",
        "-t",
        &left,
        "-e",
        "ATT55_PANE=wrap",
        &me,
    ]);
    world.wait_capture(&right, "WRAP-END");
    let deadline = Instant::now() + WAIT;
    while !(shows_pane(&world, &window, &right) && shows_pane(&world, &window, &left)) {
        assert!(
            Instant::now() < deadline,
            "the window never showed both panes as they are:\n{}\n--- left\n{}\n--- right\n{}",
            window.grid.text(),
            world.capture(&left).join("\n"),
            world.capture(&right).join("\n")
        );
        window.take(Duration::from_millis(100), &mut |_| {});
    }
    let (top, l, w, h) = world.pane_box(&left);
    assert!(window
        .grid
        .pane((top, l, w, h))
        .iter()
        .any(|r| r == "hello"));
}

/// The FromSessions messages in a record-output file's M frames.
fn recorded(path: &std::path::Path) -> Vec<FromSessions> {
    let data = std::fs::read(path).unwrap_or_default();
    let mut out = Vec::new();
    let mut at = 0;
    while let Some(nl) = data[at..].iter().position(|&b| b == b'\n') {
        let header = String::from_utf8_lossy(&data[at..at + nl]).to_string();
        at += nl + 1;
        let fields: Vec<&str> = header.split(' ').collect();
        let len: usize = fields.last().unwrap().parse().unwrap();
        match fields[0] {
            "M" => {
                out.push(FromSessions::decode(&data[at..at + len]).expect("a FromSessions"));
                at += len + 1;
            }
            "W" => at += len + 1,
            _ => {}
        }
    }
    out
}

fn record_output_keeps_batches() {
    let world = World::start("record", "option set -g record-output on");
    let mut window = Window::attach(&world, 80, 24);
    window.until("the window drawn", drawn);
    window.until("a prompt", prompted);
    window.text_key("echo recorded");
    window.named_key(NamedKey::KeyEnter);
    window.until("the output", |g| has_line(g, "recorded"));

    // What the window was sent is in the recording, and played back it
    // draws what the window shows.
    let dir = PathBuf::from(world.path("output"));
    let deadline = Instant::now() + WAIT;
    loop {
        let file = std::fs::read_dir(&dir)
            .ok()
            .and_then(|mut d| d.find_map(|e| e.ok()))
            .map(|e| e.path());
        let mut grid = Grid::new(80, 24);
        if let Some(file) = &file {
            for m in recorded(file) {
                if let Some(from_sessions::Message::Window(ToWindow {
                    message: Some(to_window::Message::Draw(draw)),
                })) = m.message
                {
                    for op in draw.ops.into_iter().filter_map(|op| op.op) {
                        grid.apply(op);
                    }
                }
            }
        }
        if has_line(&grid, "recorded") {
            break;
        }
        assert!(
            Instant::now() < deadline,
            "the recording ({file:?}) plays back as:\n{}",
            grid.text()
        );
        std::thread::sleep(Duration::from_millis(100));
    }
}

fn carried_across_upgrade_server() {
    let world = World::start("carry", "option set -g status off");
    let mut window = Window::attach(&world, 80, 24);
    window.until("the window drawn", drawn);
    window.until("a prompt", prompted);
    window.text_key("echo before");
    window.named_key(NamedKey::KeyEnter);
    window.until("before", |g| has_line(g, "before"));
    window.until("the prompt after it", |g| {
        let last = (0..g.rows).rev().find(|&r| g.row(r).trim() != "").unwrap();
        g.row(last).trim_end().ends_with('>')
    });
    // A pane showing pictures, which the window holds by ID.
    let pictures = world.pane_program("images");
    world.wait_capture(&pictures, "pictures-done");
    window.until_window("three pictures stored", |w| stored(w).len() >= 3);
    window.until("the pictures placed", |g| g.pictures().len() >= 10);
    // Let the window settle: nothing more for a moment.
    while window
        .take(Duration::from_millis(500), &mut |_| {})
        .is_some()
    {}
    let shown = window.grid.text();
    let stores = stored(&window).len();

    // The server moves onto the build; the window's connection is carried,
    // and every batch it is sent leaves what it shows as it was.
    let old = world.pid().unwrap();
    world.run(
        &move_words(&next_build(&world.dir))
            .each_ref()
            .map(|w| w.as_str()),
    );
    let deadline = Instant::now() + WAIT;
    let mut check = |g: &Grid| {
        assert_eq!(g.text(), shown, "the window changed across the move");
    };
    loop {
        if let Some(new) = world.pid() {
            if new != old {
                break;
            }
        }
        assert!(
            Instant::now() < deadline,
            "the server never moved: {}",
            world.format("primary", "#{server_upgrade}")
        );
        window.take(Duration::from_millis(100), &mut check);
        assert!(!window.closed, "the window's connection ended");
    }
    while window
        .take(Duration::from_millis(1000), &mut check)
        .is_some()
    {}
    assert!(!window.closed, "the window's connection ended");
    assert!(
        !window
            .seen
            .iter()
            .any(|m| matches!(m, to_window::Message::Exit(_))),
        "the window was ended"
    );
    assert_eq!(stored(&window).len(), stores, "a picture was sent again");

    // It keeps working: keys reach the pane, and a new window attaches.
    world.run(&["tab", "last", "-t", "primary"]);
    window.until("the shell's window again", |g| has_line(g, "before"));
    window.text_key("echo after");
    window.named_key(NamedKey::KeyEnter);
    window.until("after", |g| has_line(g, "after"));
    let mut second = Window::attach(&world, 80, 24);
    second.until("a second window drawn", |g| has_line(g, "after"));
}

/// This world's socket as a build before named it: tmux-<user>-<label> on
/// Windows, <tmp>/tmux-<uid>/<label> elsewhere.
fn old_endpoint(label: &str) -> String {
    #[cfg(windows)]
    {
        let user = std::env::var("USERNAME").unwrap_or_else(|_| "user".into());
        format!("tmux-{user}-{label}")
    }
    #[cfg(not(windows))]
    {
        use std::os::unix::fs::{MetadataExt, PermissionsExt};
        let tmp = std::env::temp_dir();
        let probe = tmp.join(format!("{label}.uid"));
        std::fs::write(&probe, "").unwrap();
        let uid = std::fs::metadata(&probe).unwrap().uid();
        let _ = std::fs::remove_file(&probe);
        let dir = tmp.join(format!("tmux-{uid}-att55"));
        std::fs::create_dir_all(&dir).unwrap();
        std::fs::set_permissions(&dir, std::fs::Permissions::from_mode(0o700)).unwrap();
        dir.join(label).display().to_string()
    }
}

fn serves_under_its_own_name_after_a_move() {
    let mut world = World::start_at("endpoint", "option set -g status off", Some(&old_endpoint));
    let label = world.name.clone();
    let Endpoint::Path(old) = world.endpoint.clone() else {
        unreachable!()
    };
    assert!(
        transport::dial(&label).is_err(),
        "the world is under the old name only"
    );
    let pid = world.pid().unwrap();

    // Moved onto this build, it serves under the build's own name, where a
    // window dials it, and the carried name is closed.
    world.run(
        &move_words(&next_build(&world.dir))
            .each_ref()
            .map(|w| w.as_str()),
    );
    world.endpoint = Endpoint::Label(label.clone());
    let deadline = Instant::now() + WAIT;
    while world.pid().is_none_or(|p| p == pid) {
        assert!(Instant::now() < deadline, "the server never moved");
        std::thread::sleep(Duration::from_millis(100));
    }
    let mut window = Window::dial(&label, 80, 24);
    window.until("the window drawn", drawn);
    window.until("a prompt", prompted);
    assert_ne!(world.format("primary", "#{socket_path}"), old);
    let gone = Command::new(env!("CARGO_BIN_EXE_ordos-dev"))
        .args(["-S", &old, "session", "has"])
        .env_remove("ORDOS")
        .output()
        .unwrap();
    assert!(!gone.status.success(), "the old name still answers");
}

/// The test binary as a program in a pane (ATT55_PANE), on Windows and Linux.
mod pane {
    use std::io::{Read, Write};
    use std::time::{Duration, Instant};

    const E: &str = "\x1b";
    const ST: &str = "\x1b\\";

    fn out(s: &str) {
        let mut o = std::io::stdout().lock();
        o.write_all(s.as_bytes()).unwrap();
        o.flush().unwrap();
    }

    fn idle() -> ! {
        loop {
            std::thread::sleep(Duration::from_secs(3600));
        }
    }

    fn base64(data: &[u8]) -> String {
        const A: &[u8] = b"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
        let mut s = String::new();
        for chunk in data.chunks(3) {
            let b = [
                chunk[0],
                *chunk.get(1).unwrap_or(&0),
                *chunk.get(2).unwrap_or(&0),
            ];
            let n = (b[0] as u32) << 16 | (b[1] as u32) << 8 | b[2] as u32;
            for i in 0..4 {
                if i <= chunk.len() {
                    s.push(A[(n >> (18 - 6 * i) & 63) as usize] as char);
                } else {
                    s.push('=');
                }
            }
        }
        s
    }

    /// The console as a terminal program has it: raw input with VT
    /// sequences, VT output.
    #[cfg(windows)]
    fn raw() {
        #[link(name = "kernel32")]
        unsafe extern "system" {
            fn GetStdHandle(n: u32) -> isize;
            fn GetConsoleMode(h: isize, m: *mut u32) -> i32;
            fn SetConsoleMode(h: isize, m: u32) -> i32;
        }
        // SAFETY: the standard handles, their modes read before they are set.
        unsafe {
            let mut m = 0;
            let input = GetStdHandle(-10i32 as u32);
            GetConsoleMode(input, &mut m);
            SetConsoleMode(input, (m & !0x7) | 0x200);
            let output = GetStdHandle(-11i32 as u32);
            GetConsoleMode(output, &mut m);
            SetConsoleMode(output, m | 0x4 | 0x8);
        }
    }

    #[cfg(not(windows))]
    fn raw() {
        let _ = std::process::Command::new("stty")
            .args(["raw", "-echo"])
            .stdin(std::process::Stdio::inherit())
            .status();
    }

    /// A 20x20 red square as RGBA, base64.
    fn red() -> String {
        base64(&[220, 30, 30, 255].repeat(20 * 20))
    }

    pub fn run(mode: &str) {
        raw();
        out(&format!("{E}[2J{E}[H"));
        match mode {
            "images" => {
                // A sixel at row 2: 20x24 pixels of register 1, green.
                out(&format!(
                    "{E}[2;1H{E}Pq#1;2;0;100;0#1!20~-!20~-!20~-!20~{ST}"
                ));
                // A kitty image placed by ID at row 6, staying put.
                out(&format!(
                    "{E}[6;1H{E}_Ga=T,f=32,s=20,v=20,i=9,c=2,r=1,C=1,q=2;{}{ST}",
                    red()
                ));
                // A virtual placement, shown by placeholders at row 10.
                out(&format!(
                    "{E}_Ga=T,U=1,f=32,s=20,v=20,i=7,c=2,r=1,q=2;{}{ST}",
                    red()
                ));
                let marks = ['\u{305}', '\u{30d}'];
                let mut holders = String::new();
                for col in marks {
                    holders.push('\u{10EEEE}');
                    holders.push(marks[0]);
                    holders.push(col);
                }
                out(&format!("{E}[10;1H{E}[38;2;0;0;7m{holders}{E}[0m"));
                out(&format!("{E}[13;1Hpictures-done"));
            }
            "input" => {
                out(&format!("{E}[?2004h{E}[?1004h{E}[?2031hinput-ready\r\n"));
                let mut got = String::new();
                let mut buf = [0u8; 256];
                let mut stdin = std::io::stdin();
                loop {
                    let n = stdin.read(&mut buf).unwrap_or(0);
                    if n == 0 {
                        idle();
                    }
                    for &b in &buf[..n] {
                        match b {
                            0x1b => got.push_str("\\e"),
                            b if b < 0x20 => got.push_str(&format!("^{}", (b + 64) as char)),
                            b => got.push(b as char),
                        }
                    }
                    out(&format!("{E}[3;1H{E}[J{got}"));
                }
            }
            "spare" => {
                let mut msg = vec![5u8];
                msg.extend_from_slice(&2u32.to_le_bytes());
                out(&format!("{E}_at;{}{ST}spare-done", base64(&msg)));
            }
            "queries" => {
                // Reads its input and throws it away, as a program does, and writes without
                // end: lines holding kitty graphics queries (a=q), which tmux answers into its
                // input, each answer longer than its query.
                std::thread::spawn(|| {
                    let mut buf = [0u8; 4096];
                    let mut stdin = std::io::stdin();
                    while stdin.read(&mut buf).is_ok_and(|n| n > 0) {}
                });
                let query = format!("{E}_Ga=q,i=1;{ST}");
                let mut n = 0u64;
                loop {
                    let mut chunk = String::new();
                    for _ in 0..50 {
                        n += 1;
                        chunk.push_str(&format!("{E}[Hquery line {n} "));
                        for _ in 0..40 {
                            chunk.push_str(&query);
                        }
                    }
                    out(&chunk);
                }
            }
            "flood" => {
                let start = Instant::now();
                let mut n = 0u64;
                while start.elapsed() < Duration::from_secs(1) {
                    let mut chunk = String::new();
                    for _ in 0..200 {
                        n += 1;
                        chunk.push_str(&format!("flood line {n} {}\r\n", "y".repeat(40)));
                    }
                    out(&chunk);
                }
                out(&format!("FLOOD-END {n}\r\n"));
            }
            "wrap" => {
                for line in 0..30 {
                    let text: String = (0..100)
                        .map(|i| char::from(b'a' + ((line + i) % 26) as u8))
                        .collect();
                    out(&format!("{line:02}{text}\r\n"));
                }
                out("WRAP-END\r\n");
            }
            _ => out(&format!("unknown mode {mode}")),
        }
        idle();
    }
}

/// The world's one window is the sessions role's to keep (raise-window): with it running, an
/// ask tells it to come forward (ToWindow Raise) and answers with its pid, starting none; an
/// ask for one behind leaves a running one where it is.
fn raise_window_tells_the_running_window() {
    let world = World::start("raise", "");
    let mut window = Window::attach(&world, 80, 24);
    window.until("the window drawn", drawn);
    let raised = |w: &Window| {
        w.seen
            .iter()
            .filter(|m| matches!(m, to_window::Message::Raise(_)))
            .count()
    };
    let tool = at_language::World::connect(&world.name).expect("a tool's connection");
    let shown = tool
        .window_raise(at_language::WindowRaise {
            behind: true,
            ..Default::default()
        })
        .expect("raise-window -b");
    assert!(
        !shown.started && shown.pid == std::process::id(),
        "{shown:?}"
    );
    let shown = tool
        .window_raise(at_language::WindowRaise::default())
        .expect("raise-window");
    assert!(
        !shown.started && shown.pid == std::process::id(),
        "{shown:?}"
    );
    window.until_window("told to come forward", |w| raised(w) == 1);
    assert!(!started(&world).contains("--world"), "no window started");
}

/// The sessions role numbers each Draw it sends a window from 1, rising, and wait-shown
/// answers once that window has shown the last Draw sent before the ask (Shown), with the
/// window's handle; never before, and nothing asks again or times it. A session no window
/// shows is an error, and so is a window that goes before it has shown (ORD-20).
fn wait_shown_answers_once_the_window_has_shown() {
    let world = World::start("shown", "");
    let mut window = Window::attach(&world, 80, 24);
    window.until("the window drawn", drawn);
    assert_eq!(window.numbers.first(), Some(&1), "{:?}", window.numbers);
    assert!(
        window.numbers.windows(2).all(|w| w[1] > w[0]),
        "numbers rise: {:?}",
        window.numbers
    );
    let Endpoint::Label(label) = world.endpoint.clone() else {
        panic!("a world by its name");
    };
    let ask = |session: &str| {
        let (tx, rx) = mpsc::channel();
        let label = label.clone();
        let session = session.to_string();
        std::thread::spawn(move || {
            let tool = at_language::World::connect(&label).expect("a tool's connection");
            let _ = tx.send(tool.window_wait_shown(at_language::WindowWaitShown {
                target: Some(at_language::Target {
                    target: Some(at_language::target::Target::SessionNamed(session)),
                }),
            }));
        });
        rx
    };

    // The window has shown nothing: no answer, however long it is left.
    let answer = ask("primary");
    while window
        .take(Duration::from_millis(300), &mut |_| {})
        .is_some()
    {}
    if let Ok(a) = answer.try_recv() {
        panic!("answered before the window showed anything: {a:?}");
    }
    // It tells what it has shown, as a window does after each frame.
    let deadline = Instant::now() + WAIT;
    let mut told = 0;
    let shown = loop {
        if let Ok(shown) = answer.try_recv() {
            break shown.expect("wait-shown");
        }
        let last = *window.numbers.last().unwrap();
        if last > told {
            window.send(from_window::Message::Shown(at_language::Shown {
                through: last,
                native: 77,
            }));
            told = last;
        }
        window.take(Duration::from_millis(100), &mut |_| {});
        assert!(Instant::now() < deadline, "never answered");
    };
    assert!(shown.through >= 1 && shown.through <= told, "{shown:?}");
    assert_eq!(shown.native, 77, "the window's handle");

    world.run(&["session", "new", "-d", "-s", "lonely"]);
    let lonely = ask("lonely").recv_timeout(WAIT).expect("answered");
    assert!(
        lonely
            .as_ref()
            .is_err_and(|e| e.to_string().contains("no window shows")),
        "{lonely:?}"
    );

    // Something new drawn, never shown: the window goes, and the wait is told.
    world.run(&["option", "set", "-g", "status-left", "changed"]);
    let gone = ask("primary");
    window.until("the change drawn", |g| g.text().contains("changed"));
    // Closing, as a window does: it says so (Detach).
    window.send(from_window::Message::Detach(Detach {}));
    drop(window);
    let gone = gone.recv_timeout(WAIT).expect("answered");
    assert!(gone.is_err(), "{gone:?}");
}

/// The Picture asks the window has been sent, in order.
fn pictures(w: &Window) -> Vec<at_language::Picture> {
    w.seen
        .iter()
        .filter_map(|m| match m {
            to_window::Message::Picture(p) => Some(p.clone()),
            _ => None,
        })
        .collect()
}

/// window-picture: the sessions role asks the window showing the session for the frame
/// holding the last Draw it sent before the ask (Picture, never through 0), and answers the
/// asker with what the window says it wrote (PictureTaken). A window's error is the asker's,
/// said once; a relative file is refused before any window is asked; a session no window
/// shows is an error; a window that goes before it answers fails the ask (ATT-128).
fn window_picture_asks_the_window_and_answers_its_picture() {
    let world = World::start("picture", "");
    let mut window = Window::attach(&world, 80, 24);
    window.until("the window drawn", drawn);
    let Endpoint::Label(label) = world.endpoint.clone() else {
        panic!("a world by its name");
    };
    let ask = |session: &str, file: &str| {
        let (tx, rx) = mpsc::channel();
        let label = label.clone();
        let session = session.to_string();
        let file = file.to_string();
        std::thread::spawn(move || {
            let tool = at_language::World::connect(&label).expect("a tool's connection");
            let _ = tx.send(tool.window_picture(at_language::WindowPicture {
                target: Some(at_language::Target {
                    target: Some(at_language::target::Target::SessionNamed(session)),
                }),
                file,
            }));
        });
        rx
    };
    let file = world.dir.join("p.png").display().to_string();

    // The window is asked for the frame holding the last Draw sent before the ask.
    let answer = ask("primary", &file);
    window.until_window("asked for its picture", |w| !pictures(w).is_empty());
    let asked = pictures(&window)[0].clone();
    let last = *window.numbers.last().unwrap();
    assert_eq!(asked.file, file);
    assert!(
        asked.through >= 1 && asked.through <= last,
        "{asked:?}, last Draw {last}"
    );
    // Nothing answers the asker before the window says it wrote it.
    assert!(
        answer.try_recv().is_err(),
        "answered before the window wrote it"
    );
    window.send(from_window::Message::PictureTaken(
        at_language::PictureTaken {
            through: asked.through,
            width: 640,
            height: 480,
            file: asked.file.clone(),
            error: String::new(),
        },
    ));
    let taken = answer
        .recv_timeout(WAIT)
        .expect("answered")
        .expect("window-picture");
    assert_eq!(
        (taken.through, taken.width, taken.height),
        (asked.through, 640, 480)
    );
    assert_eq!(
        (taken.file.as_str(), taken.error.as_str()),
        (file.as_str(), "")
    );

    // The window's error is the asker's.
    let answer = ask("primary", &file);
    window.until_window("asked again", |w| pictures(w).len() == 2);
    window.send(from_window::Message::PictureTaken(
        at_language::PictureTaken {
            file: file.clone(),
            error: String::from("this window keeps no frames"),
            ..Default::default()
        },
    ));
    let refused = answer.recv_timeout(WAIT).expect("answered");
    assert!(
        refused
            .as_ref()
            .is_err_and(|e| e.to_string().contains("keeps no frames")),
        "{refused:?}"
    );

    // A relative file is refused; a session no window shows is an error.
    let relative = ask("primary", "p.png")
        .recv_timeout(WAIT)
        .expect("answered");
    assert!(
        relative
            .as_ref()
            .is_err_and(|e| e.to_string().contains("not a full path")),
        "{relative:?}"
    );
    world.run(&["session", "new", "-d", "-s", "lonely"]);
    let lonely = ask("lonely", &file).recv_timeout(WAIT).expect("answered");
    assert!(
        lonely
            .as_ref()
            .is_err_and(|e| e.to_string().contains("no window shows")),
        "{lonely:?}"
    );

    // The window goes before it answers: the ask is told so. Neither ask above reached
    // the window: the third Picture is this one's.
    let gone = ask("primary", &file);
    window.until_window("asked a third time", |w| pictures(w).len() == 3);
    assert_eq!(pictures(&window)[2].file, file);
    window.send(from_window::Message::Detach(Detach {}));
    drop(window);
    let gone = gone.recv_timeout(WAIT).expect("answered");
    assert!(
        gone.as_ref()
            .is_err_and(|e| e.to_string().contains("went before it wrote")),
        "{gone:?}"
    );
}

/// A tool's WaitShown never holds a move (a request that only waits for an event is not work
/// in progress): upgrade-server carries it, and it is answered by the new build's drawing.
/// Before, it was a request running, and the hand-over waited for the window to show what the
/// old build drew. Here the window shows nothing until the new build has drawn to it, so the
/// move goes on only if the wait is carried, and the answer is of the new build's Draw.
fn a_wait_shown_is_carried_by_a_move() {
    let world = World::start("shownmove", "option set -g status off");
    let mut window = Window::attach(&world, 80, 24);
    window.until("the window drawn", drawn);
    let Endpoint::Label(label) = world.endpoint.clone() else {
        panic!("a world by its name");
    };
    let (tx, answer) = mpsc::channel();
    std::thread::spawn(move || {
        let tool = at_language::World::connect(&label).expect("a tool's connection");
        let _ = tx.send(tool.window_wait_shown(at_language::WindowWaitShown {
            target: Some(at_language::Target {
                target: Some(at_language::target::Target::SessionNamed("primary".into())),
            }),
        }));
    });
    // The ask has reached the world once a request answers after it on another tool.
    world.run(&["message", "show", "-p", "#{pid}"]);
    let old = world.pid().unwrap();
    let old_last = *window.numbers.last().unwrap();

    world.run(
        &move_words(&next_build(&world.dir))
            .each_ref()
            .map(|w| w.as_str()),
    );
    // The hand-over first: the old build may draw again while the move waits for a quiet
    // pass, so a Draw past old_last alone doesn't say which build sent it. Nothing is told
    // shown until the new build serves.
    let deadline = Instant::now() + WAIT;
    while world.pid().is_none_or(|p| p == old) {
        assert!(Instant::now() < deadline, "the server never moved");
        window.take(Duration::from_millis(100), &mut |_| {});
    }
    // The new build redraws every window as it starts: a Draw numbered past the old's.
    window.until_window("the new build's first Draw", |w| {
        w.numbers.last().is_some_and(|&n| n > old_last)
    });
    assert!(
        answer.try_recv().is_err(),
        "answered before the window showed the new build's Draw"
    );
    // The window tells what it has shown after each Draw, as a window does after each frame:
    // the new build may draw in more than one pass, and the wait's mark is its first pass's.
    let deadline = Instant::now() + WAIT;
    let mut told = 0;
    let shown = loop {
        if let Ok(shown) = answer.try_recv() {
            break shown.expect("wait-shown");
        }
        let last = *window.numbers.last().unwrap();
        if last > told {
            window.send(from_window::Message::Shown(at_language::Shown {
                through: last,
                native: 9,
            }));
            told = last;
        }
        window.take(Duration::from_millis(100), &mut |_| {});
        assert!(Instant::now() < deadline, "never answered (told {told})");
    };
    assert!(
        shown.through > old_last,
        "{shown:?}, old build's last {old_last}"
    );
    assert_ne!(world.pid(), Some(old), "answered by the old build");
    assert!(
        !world_log(&world).contains("has a request running"),
        "the hand-over waited for the wait:\n{}",
        world_log(&world)
    );
}

/// A tool's WindowPicture never holds a move either; it is answered at the hand-over with an
/// error saying ordos moved and to ask again, so a picture half taken across the move is never
/// given. The picture the old build asked for, which the window sends to the new build, is
/// dropped: a picture asked again after the move gets its own.
fn a_window_picture_cut_by_a_move_is_told_to_ask_again() {
    let world = World::start("picturemove", "option set -g status off");
    let mut window = Window::attach(&world, 80, 24);
    window.until("the window drawn", drawn);
    let Endpoint::Label(label) = world.endpoint.clone() else {
        panic!("a world by its name");
    };
    let ask = |file: &str| {
        let (tx, rx) = mpsc::channel();
        let label = label.clone();
        let file = file.to_string();
        std::thread::spawn(move || {
            let tool = at_language::World::connect(&label).expect("a tool's connection");
            let _ = tx.send(tool.window_picture(at_language::WindowPicture {
                target: Some(at_language::Target {
                    target: Some(at_language::target::Target::SessionNamed("primary".into())),
                }),
                file,
            }));
        });
        rx
    };
    let file = world.dir.join("p.png").display().to_string();
    let cut = ask(&file);
    window.until_window("asked for its picture", |w| pictures(w).len() == 1);
    let first = pictures(&window)[0].clone();
    let old = world.pid().unwrap();

    world.run(
        &move_words(&next_build(&world.dir))
            .each_ref()
            .map(|w| w.as_str()),
    );
    let cut = cut.recv_timeout(WAIT).expect("answered at the hand-over");
    assert!(
        cut.as_ref()
            .is_err_and(|e| e.to_string().contains("ask again")),
        "{cut:?}"
    );
    assert_ne!(world.pid(), Some(old), "answered by the old build");

    // Asked again; the window then sends the old ask's picture and the new one's.
    let again = ask(&file);
    window.until_window("asked again", |w| pictures(w).len() == 2);
    let second = pictures(&window)[1].clone();
    window.send(from_window::Message::PictureTaken(
        at_language::PictureTaken {
            through: first.through,
            width: 1,
            height: 1,
            file: first.file.clone(),
            error: String::new(),
        },
    ));
    window.send(from_window::Message::PictureTaken(
        at_language::PictureTaken {
            through: second.through,
            width: 640,
            height: 480,
            file: second.file.clone(),
            error: String::new(),
        },
    ));
    let taken = again
        .recv_timeout(WAIT)
        .expect("answered")
        .expect("window-picture");
    assert_eq!(
        (taken.through, taken.width, taken.height),
        (second.through, 640, 480),
        "the second ask got the old ask's picture"
    );
}
