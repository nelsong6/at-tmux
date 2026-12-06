//! The recorded byte streams (PLAN.md 1.9, S1/S2): T1's `recorded/screen.cases`, each fed to
//! an 80x24 pane of the C build on Linux, and what the pane held after it (`capture-pane -p
//! -e -J -S -`) and its state, recorded by `recorded-screen.sh` with the C's own command
//! names. `recorded/in/<case>.in` is what the pane's program wrote (the case between T1's
//! title and path markers); `recorded/screen/<case>.out` is the C's answer. Here the same
//! bytes go through the parser and S1's writer, with the pty's ONLCR (a program's LF reaches
//! tmux as CR LF) applied as Linux's line discipline did, and the capture and state are
//! printed as cmd-capture-pane.c and the formats do.

use super::pane::screen_half;
use super::*;
use crate::screen::colour::Palette;
use crate::screen::grid::{line_flag, string_flag};
use crate::screen::image::sixel::SixelImage;
use crate::screen::write::{ScreenWrite, WriteTarget};
use crate::screen::{set_cursor_style, Screen};

/// A pane's screen written for nobody, as the C's pane with no client attached.
struct Own(Screen);

impl WriteTarget for Own {
    fn screen(&mut self) -> &mut Screen {
        &mut self.0
    }
    fn is_pane(&self) -> bool {
        true
    }
    /// The option's default (on): a whole-screen clear scrolls into history.
    fn scroll_on_clear(&self) -> bool {
        true
    }
    fn alternate_screen(&self) -> bool {
        true
    }
}

/// The parser's target: S1's writer on the screen, and a pane with the options' defaults.
struct Recorded {
    sw: ScreenWrite,
    w: Own,
    palette: Palette,
}

impl Recorded {
    fn new() -> Self {
        let mut w = Own(Screen::new(80, 24, 2000));
        let sw = ScreenWrite::start(&mut w);
        Recorded { sw, w, palette: Palette::new() }
    }
    fn s(&self) -> &Screen {
        &self.w.0
    }
    fn s_mut(&mut self) -> &mut Screen {
        &mut self.w.0
    }
}

impl Target for Recorded {
    screen_half!();

    fn sixel(&mut self, data: &[u8], p2: u32, bg: i32) {
        if let Some(si) = SixelImage::parse(data, p2, 0, 0) {
            self.sw.sixel_image(&mut self.w, si, bg);
        }
    }
    fn kitty(&mut self, _data: &[u8]) -> Option<Vec<u8>> {
        None
    }
    fn set_selection(&mut self, flags: &str, data: &[u8]) -> bool {
        self.sw.set_selection(&mut self.w, flags, data);
        true
    }
    fn is_pane(&self) -> bool {
        true
    }
    fn pane_option(&self, name: &str) -> i64 {
        match name {
            "allow-set-title" | "allow-rename" | "extended-keys" | "get-clipboard" => 1,
            "set-clipboard" => 2,
            "input-buffer-size" => INPUT_BUF_DEFAULT_SIZE as i64,
            _ => 0,
        }
    }
    fn global_option(&self, name: &str) -> i64 {
        self.pane_option(name)
    }
    fn reply(&mut self, _bytes: &[u8]) {}
    fn bell(&mut self) {}
    fn title_changed(&mut self) {}
    fn path_changed(&mut self, _changed: bool) {}
    fn rename_tab(&mut self, _name: Option<&str>) {}
    fn has_palette(&self) -> bool {
        true
    }
    fn palette_get(&self, n: i32) -> i32 {
        self.palette.get(n)
    }
    fn palette_set(&mut self, n: i32, colour: i32) -> bool {
        self.palette.set(n, colour)
    }
    fn palette_clear(&mut self) {
        self.palette.clear();
    }
    fn palette_set_fg(&mut self, colour: i32) {
        self.palette.fg = colour;
    }
    fn palette_set_bg(&mut self, colour: i32) {
        self.palette.bg = colour;
    }
    fn pane_flags_set(&mut self, _flags: u32) {}
    fn pane_flags_clear(&mut self, _flags: u32) {}
    fn theme(&self) -> Theme {
        Theme::Unknown
    }
    fn set_last_theme(&mut self, _theme: Theme) {}
    fn pixel_size(&self) -> (u32, u32) {
        (0, 0)
    }
    fn fg_control_client(&self) -> i32 {
        -1
    }
    fn default_fg(&self) -> i32 {
        8
    }
    fn pane_fg(&self) -> i32 {
        -1
    }
    fn pane_bg(&self) -> i32 {
        -1
    }
    fn paste_add(&mut self, _data: Vec<u8>) {}
    fn paste_top(&self) -> Option<Vec<u8>> {
        None
    }
    fn pane_message(&mut self, _data: &[u8]) -> bool {
        false
    }
    fn version(&self) -> String {
        String::new()
    }
    fn request_client(&self) -> Option<crate::ids::ClientId> {
        None
    }
    fn client_palette(&self, _client: crate::ids::ClientId, _index: i32) -> Option<i32> {
        None
    }
    fn client_query_palette(&mut self, _client: crate::ids::ClientId, _index: i32) {}
    fn client_query_clipboard(&mut self, _client: crate::ids::ClientId) {}
    fn now_ms(&self) -> u64 {
        1_000_000
    }
}

/// The pty's ONLCR: each LF the program writes reaches the pane as CR LF.
fn onlcr(bytes: &[u8]) -> Vec<u8> {
    let mut out = Vec::with_capacity(bytes.len() * 2);
    for &b in bytes {
        if b == b'\n' {
            out.push(b'\r');
        }
        out.push(b);
    }
    out
}

/// cmd_capture_pane_history with -p -e -J -S -, then the recorder's state line.
fn capture(s: &Screen) -> String {
    let gd = &s.grid;
    let mut out = String::new();
    let mut last = None;
    let bottom = s.hsize() + s.size_y() - 1;
    for i in 0..=bottom {
        out += &gd.string_cells(0, i, s.size_x(), &mut last, string_flag::WITH_SEQUENCES, s.hyperlinks.as_ref());
        let wrapped = gd.peek_line(i).is_some_and(|gl| gl.flags & line_flag::WRAPPED != 0);
        if !wrapped {
            out.push('\n');
        }
    }
    let flag = |m: u32| (s.mode & m != 0) as i32;
    out += &format!(
        "-- cursor {},{} alternate {} cursor-shown {} insert {} keypad {},{} mouse {},{},{} origin {} wrap {} region {},{} history {} title [{}]\n",
        s.cx,
        s.cy,
        s.saved_grid.is_some() as i32,
        flag(mode::CURSOR),
        flag(mode::INSERT),
        flag(mode::KCURSOR),
        flag(mode::KKEYPAD),
        flag(mode::ALL_MOUSE_MODES),
        flag(mode::MOUSE_STANDARD),
        flag(mode::MOUSE_SGR),
        flag(mode::ORIGIN),
        flag(mode::WRAP),
        s.rupper,
        s.rlower,
        s.hsize(),
        s.title,
    );
    out
}

#[test]
fn recorded_screens_match_the_c_build() {
    let dir = std::path::Path::new(env!("CARGO_MANIFEST_DIR")).join("src/input/recorded");
    let mut names: Vec<String> = std::fs::read_dir(dir.join("in"))
        .expect("the recorded inputs")
        .map(|e| e.unwrap().file_name().to_string_lossy().trim_end_matches(".in").to_string())
        .collect();
    names.sort();
    assert_eq!(names.len(), 39, "every case in T1's screen.cases is recorded");

    let mut failed = Vec::new();
    for name in &names {
        let input = std::fs::read(dir.join("in").join(format!("{name}.in"))).unwrap();
        let want = String::from_utf8(std::fs::read(dir.join("screen").join(format!("{name}.out"))).unwrap()).unwrap();

        let mut p = InputParser::new();
        let mut t = Recorded::new();
        p.parse_into(&mut t, &onlcr(&input));
        t.sw.stop(&mut t.w);
        let got = capture(t.s());

        if got != want {
            let diff: Vec<String> = want
                .lines()
                .zip(got.lines())
                .enumerate()
                .filter(|(_, (a, b))| a != b)
                .take(3)
                .map(|(i, (a, b))| format!("  line {i}:\n    C:    {a:?}\n    Rust: {b:?}"))
                .collect();
            failed.push(format!("{name}:\n{}", diff.join("\n")));
        }
    }
    assert!(failed.is_empty(), "{} of {} differ from the C build:\n{}", failed.len(), names.len(), failed.join("\n"));
}
