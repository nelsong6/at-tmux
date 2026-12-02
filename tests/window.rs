//! The window's connection, from the window's side (ATT-55): a throwaway sessions
//! role on a world of its own, a window attached to it over the language, and its
//! screen kept as a grid of cells from the six drawing operations. Everything is
//! asserted on those cells, as the window holds them.

use std::io::Write;
use std::path::PathBuf;
use std::process::{Command, Output};
use std::sync::mpsc::{self, Receiver, RecvTimeoutError};
use std::time::{Duration, Instant};

use at_language::transport::{self, MSG_WINDOW};
use at_language::{
    draw_op, from_sessions, from_window, key, to_sessions, to_window, Attach, Colour, Colours,
    FromSessions, FromWindow, Key, NamedKey, Resize, ToSessions, ToWindow,
};
use prost::Message;

/// How long any one thing the test waits for may take.
const WAIT: Duration = Duration::from_secs(30);

/// A sessions role on a world of the test's own, ended when the test is.
struct World {
    name: String,
    dir: PathBuf,
}

impl World {
    fn start(test: &str) -> World {
        let name = format!("att55-{test}-{}", std::process::id());
        let dir = std::env::temp_dir().join(&name);
        std::fs::create_dir_all(&dir).unwrap();
        // The panes' shell, with a prompt that ends in ">" as Windows' shells' do.
        let conf = if cfg!(windows) {
            ""
        } else {
            "set -g default-command \"PS1='> ' exec /bin/sh\"\n"
        };
        std::fs::write(dir.join("tmux.conf"), conf).unwrap();
        let world = World { name, dir };
        let conf = world.dir.join("tmux.conf");
        let out = world.tmux(&[
            "-f",
            conf.to_str().unwrap(),
            "new-session",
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
        let mut cmd = Command::new(env!("CARGO_BIN_EXE_tmux"));
        // ATT55_LOG=1 keeps the world's folder with the server's -vv logs in it.
        if std::env::var_os("ATT55_LOG").is_some() {
            cmd.arg("-vv");
        }
        cmd.current_dir(&self.dir)
            .arg("-L")
            .arg(&self.name)
            .args(args)
            .env_remove("TMUX")
            .env("TMUX_FLIGHT_DIR", self.path("flight"))
            .env("TMUX_LOG", self.path("tmux.log"))
            .env("TMUX_PROGRAMS_CONF", self.path("programs.conf"))
            .env("TMUX_PROGRAMS_D", self.path("programs.d"))
            .output()
            .expect("the tmux binary")
    }
}

impl World {
    /// A file in the world's folder, with forward slashes: tmux takes no
    /// backslash in TMUX_PROGRAMS_CONF (as the regress runner's cygpath -m).
    fn path(&self, name: &str) -> String {
        self.dir
            .join(name)
            .display()
            .to_string()
            .replace(char::from(b'\\'), "/")
    }
}

impl Drop for World {
    fn drop(&mut self) {
        let _ = self.tmux(&["kill-server"]);
        if std::env::var_os("ATT55_LOG").is_none() {
            let _ = std::fs::remove_dir_all(&self.dir);
        }
    }
}

/// The screen as the window holds it: each cell's text, "" behind a wide one.
struct Grid {
    cols: usize,
    rows: usize,
    cells: Vec<Vec<String>>,
}

impl Grid {
    fn new(cols: usize, rows: usize) -> Grid {
        Grid {
            cols,
            rows,
            cells: vec![vec![" ".to_string(); cols]; rows],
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
}

/// A window attached to a world's session over the language.
struct Window {
    writer: Box<dyn Write + Send>,
    messages: Receiver<ToWindow>,
    grid: Grid,
}

impl Window {
    fn attach(world: &World, cols: u32, rows: u32) -> Window {
        let (mut reader, writer) = transport::dial(&world.name).expect("dial the world");
        let (tx, messages) = mpsc::channel();
        std::thread::spawn(move || {
            while let Ok((typ, payload)) = transport::read_frame(&mut reader) {
                if typ != MSG_WINDOW {
                    continue;
                }
                let m = FromSessions::decode(payload.as_slice()).expect("a FromSessions");
                if let Some(from_sessions::Message::Window(w)) = m.message {
                    if tx.send(w).is_err() {
                        break;
                    }
                }
            }
        });
        let mut window = Window {
            writer,
            messages,
            grid: Grid::new(cols as usize, rows as usize),
        };
        let default = Colour { kind: 0, value: 0 };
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
            colours: Some(Colours {
                fg: Some(default),
                bg: Some(default),
                cursor: Some(default),
                palette: (0..256u32).map(|i| (i * 0x010101) & 0xffffff).collect(),
                theme: 1,
            }),
        }));
        window
    }

    fn send(&mut self, message: from_window::Message) {
        let m = ToSessions {
            id: 0,
            caller: None,
            message: Some(to_sessions::Message::Window(FromWindow {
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

    /// Apply what the world sends until the grid satisfies `done`.
    fn until(&mut self, what: &str, done: impl Fn(&Grid) -> bool) {
        let deadline = Instant::now() + WAIT;
        while !done(&self.grid) {
            let left = deadline.saturating_duration_since(Instant::now());
            match self.messages.recv_timeout(left) {
                Ok(ToWindow {
                    message: Some(to_window::Message::Draw(draw)),
                }) => {
                    for op in draw.ops.into_iter().filter_map(|op| op.op) {
                        self.grid.apply(op);
                    }
                }
                Ok(ToWindow {
                    message: Some(to_window::Message::Exit(exit)),
                }) => {
                    panic!(
                        "the window was ended ({}) waiting for {what}:\n{}",
                        exit.message,
                        self.grid.text()
                    )
                }
                Ok(_) => {}
                Err(RecvTimeoutError::Timeout) => {
                    panic!(
                        "no {what} after {WAIT:?}; the window holds:\n{}",
                        self.grid.text()
                    )
                }
                Err(RecvTimeoutError::Disconnected) => {
                    panic!(
                        "the connection ended waiting for {what}:\n{}",
                        self.grid.text()
                    )
                }
            }
        }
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

/// A column drawn as a vertical border on every pane row, and its index: "|"
/// with at-defaults' pane-border-lines simple, "│" with tmux's single.
fn border_column(grid: &Grid) -> Option<usize> {
    (1..grid.cols - 1)
        .find(|&c| (1..grid.rows - 1).all(|r| grid.cells[r][c] == "|" || grid.cells[r][c] == "│"))
}

#[test]
fn window_types_resizes_and_splits() {
    let world = World::start("window");
    let mut window = Window::attach(&world, 80, 24);
    window.until("the window drawn", drawn);

    // Typed keys reach the shell, and its output comes back as cells.
    window.until("a prompt", |g| {
        (0..g.rows).any(|r| g.row(r).trim_end().ends_with('>'))
    });
    window.text_key("echo hello");
    window.named_key(NamedKey::KeyEnter);
    window.until("hello on a line of its own", |g| has_line(g, "hello"));

    // A resize redraws the whole window at its new size.
    window.resize(100, 30);
    window.until("the window drawn at 100x30", drawn);
    window.until("hello after the resize", |g| has_line(g, "hello"));

    // A split draws the border between two panes, each with its own text.
    let out = world.tmux(&["split-window", "-h", "-t", "primary"]);
    assert!(
        out.status.success(),
        "split-window: {}",
        String::from_utf8_lossy(&out.stderr)
    );
    window.until("a border between two panes", |g| border_column(g).is_some());
    window.until("both panes drawn", |g| {
        let Some(x) = border_column(g) else {
            return false;
        };
        let left = (1..g.rows).any(|r| g.cells[r][..x].concat().trim() == "hello");
        let right = (1..g.rows).any(|r| g.cells[r][x + 1..].concat().trim_end().ends_with('>'));
        left && right
    });

    window.send(from_window::Message::Detach(at_language::Detach {}));
}
