//! The parser and key encoder against a recording target: what input.c does for each
//! sequence, read from the C, pinned here until the recorded byte streams (T1) and the
//! regress scripts can run against the whole server.

use super::consts::*;
use super::keys::{input_key, input_key_get_mouse, KeyEnv, MouseReport};
use super::*;
use crate::ids::ClientId;
use crate::objects::pane::{Theme, PANE_REDRAW, PANE_STYLECHANGED, PANE_THEMECHANGED};
use ordos_platform::keys::*;

/// A target that records what the parser asks of it, with just enough screen to answer.
struct Rec {
    calls: Vec<String>,
    cells: Vec<Cell>,
    replies: Vec<u8>,
    cx: u32,
    cy: u32,
    sx: u32,
    sy: u32,
    mode: u32,
    tabs: Vec<bool>,
    cstyle: i32,
    title: Vec<u8>,
    path: Option<String>,
    pane: bool,
    options: std::collections::HashMap<&'static str, i64>,
    palette: Option<[i32; 256]>,
    flags: u32,
    theme: Theme,
    pastes: Vec<Vec<u8>>,
    client: Option<ClientId>,
    client_palette: Option<i32>,
    now: u64,
    links: Vec<(String, Option<String>)>,
}

impl Rec {
    fn new() -> Rec {
        let mut options = std::collections::HashMap::new();
        for (k, v) in [
            ("allow-set-title", 1),
            ("allow-rename", 1),
            ("allow-passthrough", 0),
            ("cursor-style", 0),
            ("extended-keys", 1),
            ("get-clipboard", 1),
            ("set-clipboard", 2),
            ("input-buffer-size", INPUT_BUF_DEFAULT_SIZE as i64),
        ] {
            options.insert(k, v);
        }
        let sx = 80;
        Rec {
            calls: Vec::new(),
            cells: Vec::new(),
            replies: Vec::new(),
            cx: 0,
            cy: 0,
            sx,
            sy: 24,
            mode: MODE_CURSOR | MODE_WRAP,
            tabs: (0..sx).map(|x| x % 8 == 0 && x != 0).collect(),
            cstyle: SCREEN_CURSOR_DEFAULT,
            title: Vec::new(),
            path: None,
            pane: true,
            options,
            palette: Some([-1; 256]),
            flags: 0,
            theme: Theme::Unknown,
            pastes: Vec::new(),
            client: None,
            client_palette: None,
            now: 1_000_000,
            links: Vec::new(),
        }
    }

    fn feed(&mut self, p: &mut InputParser, bytes: &[u8]) {
        p.parse_into(self, bytes);
    }

    fn text(&self) -> String {
        self.cells.iter().filter_map(|c| char::from_u32(c.data)).collect()
    }

    fn call(&mut self, s: impl Into<String>) {
        self.calls.push(s.into());
    }

    fn calls_without_collect_end(&self) -> Vec<String> {
        self.calls.iter().filter(|c| *c != "collect_end").cloned().collect()
    }
}

impl Target for Rec {
    fn collect_add(&mut self, cell: &Cell) {
        self.cells.push(*cell);
        self.cx = (self.cx + cell.width as u32).min(self.sx);
    }
    fn collect_end(&mut self) {
        self.call("collect_end");
    }
    fn backspace(&mut self) {
        self.call("backspace");
    }
    fn linefeed(&mut self, wrapped: bool, bg: i32) {
        self.call(format!("linefeed {wrapped} {bg}"));
    }
    fn carriage_return(&mut self) {
        self.cx = 0;
        self.call("cr");
    }
    fn reverse_index(&mut self, bg: i32) {
        self.call(format!("ri {bg}"));
    }
    fn mode_set(&mut self, mode: u32) {
        self.mode |= mode;
        self.call(format!("mode_set {mode:#x}"));
    }
    fn mode_clear(&mut self, mode: u32) {
        self.mode &= !mode;
        self.call(format!("mode_clear {mode:#x}"));
    }
    fn cursor_move(&mut self, x: i32, y: i32, origin: bool) {
        if x >= 0 {
            self.cx = x as u32;
        }
        if y >= 0 {
            self.cy = y as u32;
        }
        self.call(format!("cursor_move {x} {y} {origin}"));
    }
    fn cursor_left(&mut self, n: u32) {
        self.call(format!("left {n}"));
    }
    fn cursor_right(&mut self, n: u32) {
        self.call(format!("right {n}"));
    }
    fn cursor_up(&mut self, n: u32) {
        self.call(format!("up {n}"));
    }
    fn cursor_down(&mut self, n: u32) {
        self.call(format!("down {n}"));
    }
    fn reset(&mut self) {
        self.call("reset");
    }
    fn full_redraw(&mut self) {
        self.call("full_redraw");
    }
    fn alignment_test(&mut self) {
        self.call("decaln");
    }
    fn line_size(&mut self, size: u32) {
        self.call(format!("line_size {size:#x}"));
    }
    fn clear_character(&mut self, n: u32, bg: i32) {
        self.call(format!("ech {n} {bg}"));
    }
    fn delete_character(&mut self, n: u32, bg: i32) {
        self.call(format!("dch {n} {bg}"));
    }
    fn insert_character(&mut self, n: u32, bg: i32) {
        self.call(format!("ich {n} {bg}"));
    }
    fn delete_line(&mut self, n: u32, bg: i32) {
        self.call(format!("dl {n} {bg}"));
    }
    fn insert_line(&mut self, n: u32, bg: i32) {
        self.call(format!("il {n} {bg}"));
    }
    fn scroll_region(&mut self, upper: u32, lower: u32) {
        self.call(format!("region {upper} {lower}"));
    }
    fn scroll_up(&mut self, n: u32, bg: i32) {
        self.call(format!("su {n} {bg}"));
    }
    fn scroll_down(&mut self, n: u32, bg: i32) {
        self.call(format!("sd {n} {bg}"));
    }
    fn clear_end_of_screen(&mut self, bg: i32) {
        self.call(format!("ed0 {bg}"));
    }
    fn clear_start_of_screen(&mut self, bg: i32) {
        self.call(format!("ed1 {bg}"));
    }
    fn clear_screen(&mut self, bg: i32) {
        self.call(format!("ed2 {bg}"));
    }
    fn clear_history(&mut self) {
        self.call("ed3");
    }
    fn clear_end_of_line(&mut self, bg: i32) {
        self.call(format!("el0 {bg}"));
    }
    fn clear_start_of_line(&mut self, bg: i32) {
        self.call(format!("el1 {bg}"));
    }
    fn clear_line(&mut self, bg: i32) {
        self.call(format!("el2 {bg}"));
    }
    fn alternate_on(&mut self, _cell: &Cell, cursor: bool) {
        self.call(format!("alt_on {cursor}"));
    }
    fn alternate_off(&mut self, _cell: &Cell, cursor: bool) {
        self.call(format!("alt_off {cursor}"));
    }
    fn start_sync(&mut self) {
        self.call("start_sync");
    }
    fn stop_sync(&mut self) {
        self.call("stop_sync");
    }
    fn raw_string(&mut self, data: &[u8], allow: bool) {
        self.call(format!("raw {} {allow}", String::from_utf8_lossy(data)));
    }
    fn sixel(&mut self, data: &[u8], p2: u32, bg: i32) {
        self.call(format!("sixel {} {p2} {bg}", data.len()));
    }
    fn kitty(&mut self, data: &[u8]) -> Option<Vec<u8>> {
        self.call(format!("kitty {}", String::from_utf8_lossy(data)));
        Some(b"\x1b_Gi=1;OK\x1b\\".to_vec())
    }
    fn set_selection(&mut self, flags: &str, data: &[u8]) -> bool {
        self.call(format!("selection {flags} {}", String::from_utf8_lossy(data)));
        true
    }
    fn cx(&self) -> u32 {
        self.cx
    }
    fn cy(&self) -> u32 {
        self.cy
    }
    fn set_cx(&mut self, x: u32) {
        self.cx = x;
    }
    fn size_x(&self) -> u32 {
        self.sx
    }
    fn size_y(&self) -> u32 {
        self.sy
    }
    fn mode(&self) -> u32 {
        self.mode
    }
    fn tab_is_set(&self, x: u32) -> bool {
        self.tabs.get(x as usize).copied().unwrap_or(false)
    }
    fn tab_set(&mut self, x: u32) {
        self.tabs[x as usize] = true;
    }
    fn tab_clear(&mut self, x: u32) {
        self.tabs[x as usize] = false;
    }
    fn tab_clear_all(&mut self) {
        self.tabs.iter_mut().for_each(|t| *t = false);
    }
    fn cursor_style(&self) -> i32 {
        self.cstyle
    }
    fn set_cursor_style(&mut self, n: i32) {
        self.call(format!("cstyle {n}"));
        self.cstyle = match n {
            1 | 2 => SCREEN_CURSOR_BLOCK,
            3 | 4 => SCREEN_CURSOR_UNDERLINE,
            5 | 6 => SCREEN_CURSOR_BAR,
            _ => SCREEN_CURSOR_DEFAULT,
        };
    }
    fn hsize(&self) -> u32 {
        0
    }
    fn cell_at(&self, _x: u32, _line: u32) -> Cell {
        DEFAULT_CELL
    }
    fn cells_look_equal(&self, a: &Cell, b: &Cell) -> bool {
        a.fg == b.fg && a.bg == b.bg && a.attr == b.attr && a.link == b.link
    }
    fn tab_cell(&self, cell: &Cell, width: u32) -> Cell {
        let mut c = *cell;
        c.flags |= 0x80;
        c.width = width as u8;
        c.data = '\t' as u32;
        c
    }
    fn line_flags_add(&mut self, line: u32, flags: u32) {
        self.call(format!("line_flags {line} {flags:#x}"));
    }
    fn push_title(&mut self) {
        self.call("push_title");
    }
    fn pop_title(&mut self) {
        self.call("pop_title");
    }
    fn set_title(&mut self, title: &[u8]) -> bool {
        self.title = title.to_vec();
        true
    }
    fn path(&self) -> Option<String> {
        self.path.clone()
    }
    fn set_path(&mut self, path: &str) {
        self.path = Some(path.to_string());
    }
    fn cursor_colour(&self) -> i32 {
        -1
    }
    fn default_cursor_colour(&self) -> i32 {
        colour_join_rgb(1, 2, 3)
    }
    fn set_cursor_colour(&mut self, colour: i32) {
        self.call(format!("ccolour {colour}"));
    }
    fn hyperlink(&mut self, uri: &str, id: Option<&str>) -> u32 {
        self.links.push((uri.to_string(), id.map(str::to_string)));
        self.links.len() as u32
    }
    fn char_width(&self, c: char) -> Option<u8> {
        Some(if ('\u{1100}'..='\u{115f}').contains(&c) || c == '😀' { 2 } else { 1 })
    }
    fn parse_x11(&self, text: &str) -> i32 {
        match text {
            "red" => colour_join_rgb(255, 0, 0),
            "rgb:11/22/33" => colour_join_rgb(0x11, 0x22, 0x33),
            _ => -1,
        }
    }
    fn force_rgb(&self, colour: i32) -> i32 {
        if colour & COLOUR_FLAG_RGB != 0 {
            colour
        } else {
            -1
        }
    }
    fn is_pane(&self) -> bool {
        self.pane
    }
    fn pane_option(&self, name: &str) -> i64 {
        assert!(self.pane, "a popup asked its pane's {name}");
        self.options[name]
    }
    fn global_option(&self, name: &str) -> i64 {
        self.options[name]
    }
    fn reply(&mut self, bytes: &[u8]) {
        self.replies.extend_from_slice(bytes);
    }
    fn bell(&mut self) {
        self.call("bell");
    }
    fn title_changed(&mut self) {
        self.call("title_changed");
    }
    fn path_changed(&mut self, changed: bool) {
        self.call(format!("path_changed {changed}"));
    }
    fn rename_tab(&mut self, name: Option<&str>) {
        self.call(format!("rename {name:?}"));
    }
    fn has_palette(&self) -> bool {
        self.palette.is_some()
    }
    fn palette_get(&self, n: i32) -> i32 {
        self.palette.map_or(-1, |p| p[(n & 0xff) as usize])
    }
    fn palette_set(&mut self, n: i32, colour: i32) -> bool {
        match &mut self.palette {
            Some(p) => {
                p[n as usize] = colour;
                true
            }
            None => false,
        }
    }
    fn palette_clear(&mut self) {
        self.call("palette_clear");
    }
    fn palette_set_fg(&mut self, colour: i32) {
        self.call(format!("palette_fg {colour}"));
    }
    fn palette_set_bg(&mut self, colour: i32) {
        self.call(format!("palette_bg {colour}"));
    }
    fn pane_flags_set(&mut self, flags: u32) {
        self.flags |= flags;
    }
    fn pane_flags_clear(&mut self, flags: u32) {
        self.flags &= !flags;
    }
    fn theme(&self) -> Theme {
        self.theme
    }
    fn set_last_theme(&mut self, theme: Theme) {
        self.call(format!("last_theme {theme:?}"));
    }
    fn pixel_size(&self) -> (u32, u32) {
        (10, 20)
    }
    fn fg_control_client(&self) -> i32 {
        -1
    }
    fn default_fg(&self) -> i32 {
        8
    }
    fn pane_fg(&self) -> i32 {
        colour_join_rgb(0xaa, 0xbb, 0xcc)
    }
    fn pane_bg(&self) -> i32 {
        colour_join_rgb(0, 0, 0)
    }
    fn paste_add(&mut self, data: Vec<u8>) {
        self.pastes.push(data);
    }
    fn paste_top(&self) -> Option<Vec<u8>> {
        self.pastes.last().cloned()
    }
    fn pane_message(&mut self, data: &[u8]) -> bool {
        data.starts_with(b"at;")
    }
    fn version(&self) -> String {
        "3.6a".to_string()
    }
    fn request_client(&self) -> Option<ClientId> {
        self.client
    }
    fn client_palette(&self, _client: ClientId, _index: i32) -> Option<i32> {
        self.client_palette
    }
    fn client_query_palette(&mut self, client: ClientId, index: i32) {
        self.call(format!("query_palette {} {index}", client.0));
    }
    fn client_query_clipboard(&mut self, client: ClientId) {
        self.call(format!("query_clipboard {}", client.0));
    }
    fn now_ms(&self) -> u64 {
        self.now
    }
}

fn run(bytes: &[u8]) -> (InputParser, Rec) {
    let mut p = InputParser::new();
    let mut t = Rec::new();
    t.feed(&mut p, bytes);
    (p, t)
}

#[test]
fn prints_ascii_and_utf8() {
    let (_, t) = run("ab\u{e9}\u{1100}😀".as_bytes());
    assert_eq!(t.text(), "ab\u{e9}\u{1100}😀");
    let widths: Vec<u8> = t.cells.iter().map(|c| c.width).collect();
    assert_eq!(widths, [1, 1, 1, 2, 2]);
}

#[test]
fn bad_utf8_is_one_replacement_each() {
    // A stray continuation, an invalid lead, a sequence cut by ASCII, one with a bad middle.
    let (_, t) = run(b"\x80|\xff|\xe2\x82x|\xe2x\x82\xac|\xe2\xc3\xac");
    assert_eq!(t.text(), "\u{fffd}|\u{fffd}|\u{fffd}x|\u{fffd}x\u{fffd}\u{fffd}|\u{fffd}");
}

#[test]
fn escape_mid_utf8_keeps_it_open() {
    // ESC has no handler, so the character stays started: the next continuation completes it.
    let (_, t) = run(b"\xe2\x82\x1b[m\xac");
    assert_eq!(t.text(), "\u{20ac}");
}

#[test]
fn sgr_sets_the_cell() {
    let (p, _) = run(b"\x1b[1;4;31;48;5;200;58;2;1;2;3m");
    let c = p.cell.cell;
    assert_eq!(c.attr, GRID_ATTR_BRIGHT | GRID_ATTR_UNDERSCORE);
    assert_eq!(c.fg, 1);
    assert_eq!(c.bg, 200 | COLOUR_FLAG_256);
    assert_eq!(c.us, colour_join_rgb(1, 2, 3));

    // A missing parameter is 0, a reset; 0 keeps the link.
    let (mut p, mut t) = run(b"\x1b]8;;http://x\x1b\\\x1b[1;;3m");
    assert_eq!(p.cell.cell.attr, GRID_ATTR_ITALICS);
    assert_eq!(p.cell.cell.link, 1);
    t.feed(&mut p, b"\x1b[m");
    assert_eq!(p.cell.cell, DEFAULT_CELL);
}

#[test]
fn sgr_colon_forms() {
    let (p, _) = run(b"\x1b[4:3m");
    assert_eq!(p.cell.cell.attr, GRID_ATTR_UNDERSCORE_3);
    let (p, _) = run(b"\x1b[38:2::10:20:30;48:2:1:2:3;58:5:9m");
    assert_eq!(p.cell.cell.fg, colour_join_rgb(10, 20, 30));
    assert_eq!(p.cell.cell.bg, colour_join_rgb(1, 2, 3));
    assert_eq!(p.cell.cell.us, 9 | COLOUR_FLAG_256);
    // Bad RGB leaves the colour and reads the values as SGR codes: 300 nothing, 1 bright.
    let (p, _) = run(b"\x1b[38;2;300;1;4m");
    assert_eq!(p.cell.cell.fg, 8);
    assert_eq!(p.cell.cell.attr, GRID_ATTR_BRIGHT | GRID_ATTR_UNDERSCORE);
    // 256 with a missing index is the default.
    let (p, _) = run(b"\x1b[31;38;5m");
    assert_eq!(p.cell.cell.fg, 8);
}

#[test]
fn too_many_or_too_large_parameters_drop_the_sequence() {
    let many = format!("\x1b[{}m", vec!["1"; 24].join(";"));
    let (p, _) = run(many.as_bytes());
    assert_eq!(p.cell.cell.attr, 0);
    let (p, _) = run(format!("\x1b[{}m", vec!["1"; 23].join(";")).as_bytes());
    assert_eq!(p.cell.cell.attr, GRID_ATTR_BRIGHT);
    let (p, _) = run(b"\x1b[1;2147483648m");
    assert_eq!(p.cell.cell.attr, 0);
}

#[test]
fn cursor_and_erase() {
    let (_, t) = run(b"\x1b[5;10H\x1b[3A\x1b[B\x1b[2C\x1b[D\x1b[0K\x1b[2J\x1b[3J\x1b[3;1J\x1b[2;20r");
    assert_eq!(
        t.calls_without_collect_end(),
        [
            "cursor_move 9 4 true",
            "up 3",
            "down 1",
            "right 2",
            "left 1",
            "el0 8",
            "ed2 8",
            "ed3",
            "region 1 19",
        ]
    );
}

#[test]
fn modes() {
    let (_, t) = run(b"\x1b[?1;1000;1006;2004h\x1b[?1002h\x1b[4h\x1b[?25l\x1b[?1049h\x1b[?1049l");
    assert_eq!(
        t.mode,
        MODE_WRAP | MODE_KCURSOR | MODE_MOUSE_BUTTON | MODE_MOUSE_SGR | MODE_BRACKETPASTE | MODE_INSERT
    );
    assert!(t.calls.contains(&"alt_on true".to_string()));
    assert!(t.calls.contains(&"alt_off true".to_string()));
}

#[test]
fn replies_to_queries() {
    let (_, mut t) = run(b"\x1b[c\x1b[>c\x1b[5n\x1b[6n\x1b[>q\x1b[18t\x1b[14t\x1b[16t\x1b[?2004$p");
    let mut want = b"\x1b[?1;2;4c\x1b[>84;0;0c\x1b[0n\x1b[1;1R\x1bP>|ordos 3.6a\x1b\\".to_vec();
    want.extend_from_slice(b"\x1b[8;24;80t\x1b[4;480;800t\x1b[6;20;10t\x1b[?2004;2$y");
    assert_eq!(String::from_utf8_lossy(&t.replies), String::from_utf8_lossy(&want));

    // A popup has no tab to give a pixel size from.
    t.replies.clear();
    t.pane = false;
    let mut p = InputParser::new();
    t.feed(&mut p, b"\x1b[14t\x1b[18t");
    assert_eq!(t.replies, b"\x1b[8;24;80t");
}

#[test]
fn decrqss_cursor_style() {
    let (_, t) = run(b"\x1bP$q q\x1b\\\x1b[3 q\x1bP$q q\x1b\\\x1bP$qm\x1b\\");
    assert_eq!(t.replies, b"\x1bP1$r q0 q\x1b\\\x1bP1$r q4 q\x1b\\\x1bP0$r\x1b\\");
}

#[test]
fn osc_titles_path_and_rename() {
    let (_, t) = run(b"\x1b]2;hello\x07\x1b]7;file://h/p\x1b\\\x1bkname\x1b\\\x1bk\x1b\\");
    assert_eq!(t.title, b"hello");
    assert_eq!(t.path.as_deref(), Some("file://h/p"));
    assert_eq!(
        t.calls_without_collect_end(),
        ["title_changed", "path_changed true", "rename Some(\"name\")", "rename None"]
    );
    // A path that isn't printable is ignored; a title isn't set with allow-set-title off.
    let mut t = Rec::new();
    t.options.insert("allow-set-title", 0);
    let mut p = InputParser::new();
    t.feed(&mut p, b"\x1b]0;x\x07\x1b]7;a\xffb\x07");
    assert!(t.title.is_empty() && t.path.is_none());
}

#[test]
fn osc_colours() {
    let (_, t) = run(b"\x1b]10;?\x07\x1b]11;?\x1b\\\x1b]12;?\x07\x1b]4;1;red;2;?\x07");
    assert_eq!(
        String::from_utf8_lossy(&t.replies),
        "\x1b]10;rgb:aaaa/bbbb/cccc\x07\x1b]11;rgb:0000/0000/0000\x1b\\\x1b]12;rgb:0101/0202/0303\x07"
    );
    assert_eq!(t.palette.unwrap()[1], colour_join_rgb(255, 0, 0));
    assert!(t.calls.contains(&"full_redraw".to_string()));

    let (_, t) = run(b"\x1b]11;red\x07\x1b]111\x07");
    assert_eq!(t.flags, PANE_STYLECHANGED | PANE_THEMECHANGED);
    assert_eq!(
        t.calls_without_collect_end(),
        [format!("palette_bg {}", colour_join_rgb(255, 0, 0)), "full_redraw".into(), "palette_bg 8".into(), "full_redraw".into()]
    );
}

#[test]
fn osc_palette_query_asks_the_client() {
    let mut t = Rec::new();
    t.client = Some(ClientId(3));
    let mut p = InputParser::new();
    // Entry 5 unknown: asked of client 3; DA queued behind it.
    t.feed(&mut p, b"\x1b]4;5;?\x07\x1b[c");
    assert!(t.calls.contains(&"query_palette 3 5".to_string()));
    assert!(t.replies.is_empty());

    let reply = RequestReply::Palette { idx: 5, colour: colour_join_rgb(1, 2, 3) };
    let (i, seq) = request_reply(&mut [&mut p], ClientId(3), &reply).unwrap();
    assert_eq!(i, 0);
    p.answer(&mut t, seq, &reply);
    assert_eq!(
        String::from_utf8_lossy(&t.replies),
        "\x1b]4;5;rgb:0101/0202/0303\x07\x1b[?1;2;4c"
    );
    assert!(p.requests.is_empty());
}

#[test]
fn requests_time_out_and_send_what_queued() {
    let mut t = Rec::new();
    t.client = Some(ClientId(1));
    let mut p = InputParser::new();
    t.feed(&mut p, b"\x1b]52;c;?\x07\x1b[5n");
    t.options.insert("get-clipboard", 2);
    let mut p = InputParser::new();
    t.feed(&mut p, b"\x1b]52;c;?\x07\x1b[5n");
    assert!(t.calls.contains(&"query_clipboard 1".to_string()));
    assert_eq!(p.deadline(), Some(t.now + 100));

    t.now += 100;
    p.timer(&mut t);
    assert!(t.replies.is_empty());
    assert_eq!(p.deadline(), Some(t.now + 100));
    t.now += 401;
    p.timer(&mut t);
    assert_eq!(t.replies, b"\x1b[0n");
    assert_eq!(p.deadline(), None);
}

#[test]
fn osc_52_sets_and_answers_the_clipboard() {
    let (_, t) = run(b"\x1b]52;cx;aGVsbG8=\x07");
    assert_eq!(t.calls_without_collect_end(), ["selection c hello"]);
    assert_eq!(t.pastes, [b"hello".to_vec()]);

    let (_, t) = run(b"\x1b]52;c;aGVsbG8=\x07\x1b]52;c;?\x1b\\");
    assert_eq!(t.replies, b"\x1b]52;;aGVsbG8=\x1b\\");

    // set-clipboard other than on, and bad base64, set nothing.
    let mut t = Rec::new();
    t.options.insert("set-clipboard", 1);
    let mut p = InputParser::new();
    t.feed(&mut p, b"\x1b]52;c;aGVsbG8=\x07");
    assert!(t.pastes.is_empty());
    let (_, t) = run(b"\x1b]52;c;a!==\x07");
    assert!(t.pastes.is_empty());
}

#[test]
fn osc_8_hyperlinks() {
    let (p, t) = run(b"\x1b]8;id=x:foo=1;http://a\x1b\\");
    assert_eq!(p.cell.cell.link, 1);
    assert_eq!(t.links, [("http://a".to_string(), Some("x".to_string()))]);
    let (p, _) = run(b"\x1b]8;;http://a\x1b\\\x1b]8;;\x1b\\");
    assert_eq!(p.cell.cell.link, 0);
    // Two ids: a bad sequence, no link.
    let (p, _) = run(b"\x1b]8;id=a:id=b;http://a\x1b\\");
    assert_eq!(p.cell.cell.link, 0);
}

#[test]
fn osc_133_and_104() {
    let (_, t) = run(b"\x1b]133;A\x07\x1b]133;C\x07");
    assert_eq!(t.calls_without_collect_end(), ["line_flags 0 0x8", "line_flags 0 0x10"]);
    let (_, t) = run(b"\x1b]4;3;red\x07\x1b]104;3;x\x07");
    assert_eq!(t.palette.unwrap()[3], -1);
    let (_, t) = run(b"\x1b]104\x07");
    assert_eq!(t.calls_without_collect_end(), ["palette_clear", "full_redraw"]);
}

#[test]
fn dcs_passthrough_and_sixel() {
    let (_, t) = run(b"\x1bPtmux;\x1b\x1b]0;x\x07\x1b\\");
    assert!(t.calls_without_collect_end().is_empty());
    let mut t = Rec::new();
    t.options.insert("allow-passthrough", 2);
    let mut p = InputParser::new();
    t.feed(&mut p, b"\x1bPtmux;\x1b\x1b]0;x\x07\x1b\\\x1bP0;1;0q#0~\x1b\\");
    assert_eq!(t.calls_without_collect_end(), ["raw \x1b]0;x\x07 true", "sixel 4 0 8"]);
}

#[test]
fn apc_kitty_at_protocol_and_title() {
    let (_, t) = run(b"\x1b_Ga=q\x1b\\\x1b_at;spare\x1b\\\x1b_title\x1b\\");
    assert_eq!(t.replies, b"\x1b_Gi=1;OK\x1b\\");
    assert_eq!(t.title, b"title");
    assert_eq!(t.calls_without_collect_end(), ["kitty a=q", "title_changed"]);
}

#[test]
fn rep_repeats_the_last_character() {
    let (_, t) = run(b"x\x1b[3b");
    assert_eq!(t.text(), "xxxx");
    // Not after a control.
    let (_, t) = run(b"x\r\x1b[3b");
    assert_eq!(t.text(), "x");
    // Clipped at the end of the line.
    let (_, t) = run(format!("{}x\x1b[9b", " ".repeat(77)).as_bytes());
    assert_eq!(t.text().trim(), "xx");
}

#[test]
fn charset_and_tabs() {
    let (_, t) = run(b"\x1b(0q\x0eq\x0fq\x1b)0\x0eq");
    let charset: Vec<bool> = t.cells.iter().map(|c| c.attr & GRID_ATTR_CHARSET != 0).collect();
    assert_eq!(charset, [true, false, true, true]);

    // A tab over blanks is one tab cell; with a stop set by HTS and cleared by TBC.
    let (_, t) = run(b"ab\t");
    assert_eq!(t.cells[2].width, 6);
    let (_, t) = run(b"\x1b[3g\t");
    assert_eq!(t.cells[0].width, 79);
}

#[test]
fn save_and_restore_cursor() {
    let (p, t) = run(b"\x1b[4;5H\x1b[31m\x1b7\x1b[m\x1b[H\x1b8");
    assert_eq!(p.cell.cell.fg, 1);
    assert_eq!(t.calls_without_collect_end().last().unwrap(), "cursor_move 4 3 false");
}

#[test]
fn extended_keys_modes() {
    let (_, t) = run(b"\x1b[>4;2m");
    assert_eq!(t.mode & EXTENDED_KEY_MODES, MODE_KEYS_EXTENDED_2);
    let (_, t) = run(b"\x1b[>4;2m\x1b[>4n");
    assert_eq!(t.mode & EXTENDED_KEY_MODES, 0);
    let mut t = Rec::new();
    t.options.insert("extended-keys", 2);
    let mut p = InputParser::new();
    t.feed(&mut p, b"\x1b[>4n");
    assert_eq!(t.mode & EXTENDED_KEY_MODES, MODE_KEYS_EXTENDED);
}

#[test]
fn theme_and_sync() {
    let mut t = Rec::new();
    t.theme = Theme::Dark;
    t.flags = PANE_THEMECHANGED;
    let mut p = InputParser::new();
    t.feed(&mut p, b"\x1b[?996n\x1b[?2026h\x1b[?2026l");
    assert_eq!(t.replies, b"\x1b[?997;1n");
    assert_eq!(t.flags, PANE_REDRAW);
    assert!(t.calls.contains(&"start_sync".to_string()));
}

#[test]
fn strings_time_out_to_ground() {
    let (mut p, mut t) = run(b"\x1b]0;never ended");
    assert_eq!(p.state(), State::OscString);
    assert_eq!(p.pending(), b"\x1b]0;never ended");
    assert_eq!(p.deadline(), Some(t.now + 5000));
    t.now += 5000;
    p.timer(&mut t);
    assert_eq!(p.state(), State::Ground);
    assert!(t.title.is_empty());
    t.feed(&mut p, b"ok");
    assert_eq!(t.text(), "ok");
    assert!(p.pending().is_empty());
}

#[test]
fn ground_from_can_and_sub() {
    let (p, t) = run(b"\x1b[31\x18m");
    assert_eq!(p.cell.cell.fg, 8);
    assert_eq!(t.text(), "m");
}

#[test]
fn string_past_the_buffer_size_is_discarded() {
    let mut t = Rec::new();
    t.options.insert("input-buffer-size", 64);
    let mut p = InputParser::new();
    let long = format!("\x1b]0;{}\x07", "x".repeat(80));
    t.feed(&mut p, long.as_bytes());
    assert!(t.title.is_empty());
    let short = format!("\x1b]0;{}\x07", "y".repeat(50));
    t.feed(&mut p, short.as_bytes());
    assert_eq!(t.title.len(), 50);
}

struct Links(Vec<(String, Option<String>)>);
impl handover::Links for Links {
    fn get(&self, link: u32) -> Option<(String, Option<String>)> {
        self.0.get(link as usize - 1).cloned()
    }
    fn put(&mut self, uri: &str, id: Option<&str>) -> u32 {
        self.0.push((uri.to_string(), id.map(str::to_string)));
        self.0.len() as u32
    }
}

#[test]
fn handover_round_trip_mid_sequence() {
    let (p, t) = run(b"\x1b]8;id=k;http://l\x1b\\\x1b[1;32m\x1b7\x1b[4;2");
    let mut w = crate::restore::handover::Writer { bytes: Vec::new() };
    p.handover_save(&mut w, &Links(t.links.clone()));

    // The object's length, then the cell's UTF-8 as data (a space) and width.
    let len = u32::from_le_bytes(w.bytes[0..4].try_into().unwrap()) as usize;
    assert_eq!(len, w.bytes.len() - 4);
}
