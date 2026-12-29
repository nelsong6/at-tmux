//! The strings a program sends: DCS (sixel, DECRQSS, passthrough), OSC (titles, path,
//! colours, hyperlinks, the clipboard, prompts), APC (kitty images, the at-protocol, titles)
//! and screen's ESC k naming the tab (input.c's input_dcs_dispatch, input_exit_osc and the
//! input_osc_* handlers, input_exit_apc, input_exit_rename).

use super::requests::Kind;
use super::{base64, End, InputParser, Target, INPUT_DISCARD};
use crate::objects::pane::{PANE_STYLECHANGED, PANE_THEMECHANGED};
use crate::screen::colour::{self, colour_default, split_rgb, COLOUR_FLAG_256};
use crate::screen::grid::line_flag;
use crate::screen::utf8;
use crate::screen::{
    mode, SCREEN_CURSOR_BAR, SCREEN_CURSOR_BLOCK, SCREEN_CURSOR_DEFAULT, SCREEN_CURSOR_UNDERLINE,
    SIXEL_COLOUR_REGISTERS,
};

/// The prefix of a DCS passed through to the terminals.
const PASSTHROUGH_PREFIX: &[u8] = b"tmux;";

impl InputParser {
    /// input_dcs_dispatch: a DCS ended by ST.
    pub(super) fn dcs_dispatch(&mut self, t: &mut dyn Target) {
        if !t.is_pane() {
            return;
        }
        if self.flags & INPUT_DISCARD != 0 {
            return;
        }
        let buf = std::mem::take(&mut self.input);

        if buf.first() == Some(&b'q') && self.interm.is_empty() {
            if self.split().is_err() {
                self.input = buf;
                return;
            }
            let p2 = self.get(1, 0, 0).max(0) as u32;
            t.sixel(&buf, p2, self.cell.cell.bg);
        }

        // DCS with the intermediate '$': DECRQSS is DCS $ q Pt ST.
        if self.interm == b"$" && buf.first() == Some(&b'q') {
            self.decrqss(t, &buf);
            self.input = buf;
            return;
        }

        let allow = t.pane_option("allow-passthrough");
        if allow != 0 && buf.starts_with(PASSTHROUGH_PREFIX) {
            t.raw_string(&buf[PASSTHROUGH_PREFIX.len()..], allow == 2);
        }
        self.input = buf;
    }

    /// input_handle_decrqss: only the cursor style (DCS $ q SP q) is answered; anything
    /// else is "not recognized".
    fn decrqss(&mut self, t: &mut dyn Target, buf: &[u8]) {
        if buf.len() < 3 || buf[1] != b' ' || buf[2] != b'q' {
            self.reply(t, true, b"\x1bP0$r\x1b\\");
            return;
        }

        let cstyle = t.cursor_style();
        let ps = if matches!(
            cstyle,
            SCREEN_CURSOR_BLOCK | SCREEN_CURSOR_UNDERLINE | SCREEN_CURSOR_BAR
        ) {
            let blinking = t.mode() & mode::CURSOR_BLINKING != 0;
            match cstyle {
                SCREEN_CURSOR_BLOCK => {
                    if blinking {
                        1
                    } else {
                        2
                    }
                }
                SCREEN_CURSOR_UNDERLINE => {
                    if blinking {
                        3
                    } else {
                        4
                    }
                }
                _ => {
                    if blinking {
                        5
                    } else {
                        6
                    }
                }
            }
        } else {
            // No style set by the program: the cursor-style option's (0 to 6).
            let p = t.pane_option("cursor-style");
            if (0..=6).contains(&p) {
                p
            } else {
                0
            }
        };
        let text = format!("\x1bP1$r q{ps} q\x1b\\");
        self.reply(t, true, text.as_bytes());
    }

    /// input_exit_osc: an OSC ended by ST or BEL.
    pub(super) fn exit_osc(&mut self, t: &mut dyn Target) {
        if self.flags & INPUT_DISCARD != 0 {
            return;
        }
        let buf = std::mem::take(&mut self.input);
        self.osc(t, &buf);
        self.input = buf;
    }

    fn osc(&mut self, t: &mut dyn Target, buf: &[u8]) {
        if buf.is_empty() || !buf[0].is_ascii_digit() {
            return;
        }
        let mut at = 0;
        let mut option: u32 = 0;
        while at < buf.len() && buf[at].is_ascii_digit() {
            option = option
                .wrapping_mul(10)
                .wrapping_add((buf[at] - b'0') as u32);
            at += 1;
        }
        match buf.get(at) {
            None => {}
            Some(b';') => at += 1,
            Some(_) => return,
        }
        let p = &buf[at..];

        match option {
            0 | 2 => {
                if t.is_pane() && t.pane_option("allow-set-title") != 0 && t.set_title(p) {
                    t.title_changed();
                }
            }
            4 => self.osc_4(t, p),
            7 => {
                if utf8::isvalid(p) {
                    let path = String::from_utf8_lossy(p).into_owned();
                    let changed = t.path().as_deref() != Some(path.as_str());
                    t.set_path(&path);
                    t.path_changed(changed);
                }
            }
            8 => self.osc_8(t, p),
            10 => self.osc_10(t, p),
            11 => self.osc_11(t, p),
            12 => self.osc_12(t, p),
            52 => self.osc_52(t, p),
            104 => self.osc_104(t, p),
            110 => self.osc_reset_fg_bg(t, p, false),
            111 => self.osc_reset_fg_bg(t, p, true),
            112 => {
                // No arguments allowed.
                if p.is_empty() {
                    t.set_cursor_colour(-1);
                }
            }
            133 => self.osc_133(t, p),
            _ => {}
        }
    }

    /// input_osc_colour_reply: OSC n ; [idx ;] rgb:rrrr/gggg/bbbb, ended as the query was.
    pub(super) fn osc_colour_reply(
        &mut self,
        t: &mut dyn Target,
        add: bool,
        n: u32,
        idx: i32,
        c: i32,
        end: End,
    ) {
        let c = if c != -1 { colour::force_rgb(c) } else { c };
        if c == -1 {
            return;
        }
        let (r, g, b) = split_rgb(c);
        let end = match end {
            End::Bel => "\x07",
            End::St => "\x1b\\",
        };
        let text = if n == 4 {
            format!("\x1b]{n};{idx};rgb:{r:02x}{r:02x}/{g:02x}{g:02x}/{b:02x}{b:02x}{end}")
        } else {
            format!("\x1b]{n};rgb:{r:02x}{r:02x}/{g:02x}{g:02x}/{b:02x}{b:02x}{end}")
        };
        self.reply(t, add, text.as_bytes());
    }

    /// input_osc_4: set or query palette entries, `idx;colour` pairs.
    fn osc_4(&mut self, t: &mut dyn Target, p: &[u8]) {
        let text = String::from_utf8_lossy(p).into_owned();
        let mut redraw = false;
        let mut s: Option<&str> = Some(&text);
        while let Some(cur) = s.filter(|c| !c.is_empty()) {
            let (idx, rest) = strtol(cur);
            let Some(rest) = rest.strip_prefix(';') else {
                break;
            };
            if !(0..256).contains(&idx) {
                break;
            }
            let idx = idx as i32;
            let (value, next) = match rest.split_once(';') {
                Some((v, n)) => (v, Some(n)),
                None => (rest, None),
            };
            s = next;
            if value == "?" {
                let c = t.palette_get(idx | COLOUR_FLAG_256);
                if c != -1 {
                    let end = self.input_end;
                    self.osc_colour_reply(t, true, 4, idx, c, end);
                } else {
                    self.add_request(t, Kind::Palette, idx);
                }
                continue;
            }
            let c = colour::parse_x11(value);
            if c == -1 {
                continue;
            }
            if t.palette_set(idx, c) {
                redraw = true;
            }
        }
        if redraw {
            t.full_redraw();
        }
    }

    /// input_osc_8: a hyperlink starts (params;uri) or ends (empty uri).
    fn osc_8(&mut self, t: &mut dyn Target, p: &[u8]) {
        let text = String::from_utf8_lossy(p).into_owned();
        let mut id: Option<String> = None;
        let mut start = 0;
        let mut end = None;
        while let Some(off) = text[start..].find([':', ';']) {
            let e = start + off;
            let param = &text[start..e];
            if param.len() >= 4 && param.starts_with("id=") {
                if id.is_some() {
                    return;
                }
                id = Some(param[3..].to_string());
            }
            // The first ; ends the parameters and starts the URI.
            if text.as_bytes()[e] == b';' {
                end = Some(e);
                break;
            }
            start = e + 1;
        }
        let Some(end) = end else {
            return;
        };
        let uri = &text[end + 1..];
        if uri.is_empty() {
            self.cell.cell.link = 0;
            return;
        }
        self.cell.cell.link = t.hyperlink(uri, id.as_deref());
    }

    /// input_osc_10: set or query the foreground.
    fn osc_10(&mut self, t: &mut dyn Target, p: &[u8]) {
        if p == b"?" {
            if !t.is_pane() {
                return;
            }
            let mut c = t.fg_control_client();
            if c == -1 {
                let d = t.default_fg();
                c = if colour_default(d) { t.pane_fg() } else { d };
            }
            let end = self.input_end;
            self.osc_colour_reply(t, true, 10, 0, c, end);
            return;
        }
        let c = colour::parse_x11(&String::from_utf8_lossy(p));
        if c == -1 {
            return;
        }
        if t.has_palette() {
            t.palette_set_fg(c);
            if t.is_pane() {
                t.pane_flags_set(PANE_STYLECHANGED);
            }
            t.full_redraw();
        }
    }

    /// input_osc_11: set or query the background.
    fn osc_11(&mut self, t: &mut dyn Target, p: &[u8]) {
        if p == b"?" {
            if !t.is_pane() {
                return;
            }
            let c = t.pane_bg();
            let end = self.input_end;
            self.osc_colour_reply(t, true, 11, 0, c, end);
            return;
        }
        let c = colour::parse_x11(&String::from_utf8_lossy(p));
        if c == -1 {
            return;
        }
        if t.has_palette() {
            t.palette_set_bg(c);
            if t.is_pane() {
                t.pane_flags_set(PANE_STYLECHANGED | PANE_THEMECHANGED);
            }
            t.full_redraw();
        }
    }

    /// input_osc_110 and input_osc_111: the foreground or background back to default.
    fn osc_reset_fg_bg(&mut self, t: &mut dyn Target, p: &[u8], bg: bool) {
        if !p.is_empty() {
            return;
        }
        if t.has_palette() {
            if bg {
                t.palette_set_bg(8);
            } else {
                t.palette_set_fg(8);
            }
            if t.is_pane() {
                t.pane_flags_set(if bg {
                    PANE_STYLECHANGED | PANE_THEMECHANGED
                } else {
                    PANE_STYLECHANGED
                });
            }
            t.full_redraw();
        }
    }

    /// input_osc_12: set or query the cursor colour.
    fn osc_12(&mut self, t: &mut dyn Target, p: &[u8]) {
        if p == b"?" {
            if t.is_pane() {
                let mut c = t.cursor_colour();
                if c == -1 {
                    c = t.default_cursor_colour();
                }
                let end = self.input_end;
                self.osc_colour_reply(t, true, 12, 0, c, end);
            }
            return;
        }
        let c = colour::parse_x11(&String::from_utf8_lossy(p));
        if c == -1 {
            return;
        }
        t.set_cursor_colour(c);
    }

    /// input_osc_133: shell integration marks a prompt (A) or output (C) starting.
    fn osc_133(&mut self, t: &mut dyn Target, p: &[u8]) {
        let hsize = t.hsize();
        let line = t.cy() + hsize;
        if line > (hsize + t.size_y()).wrapping_sub(1) {
            return;
        }
        match p.first() {
            Some(b'A') => t.line_flags_add(line, line_flag::START_PROMPT),
            Some(b'C') => t.line_flags_add(line, line_flag::START_OUTPUT),
            _ => {}
        }
    }

    /// input_osc_52_reply: a program asked for the clipboard (get-clipboard).
    fn osc_52_reply(&mut self, t: &mut dyn Target) {
        match t.global_option("get-clipboard") {
            0 => {}
            1 => {
                if let Some(data) = t.paste_top() {
                    let reply = clipboard_reply(&data, self.input_end);
                    t.reply(&reply);
                }
            }
            _ => {
                let end = self.input_end;
                self.add_request(t, Kind::Clipboard, end as i32);
            }
        }
    }

    /// input_osc_52: set the clipboard (set-clipboard on), or ask for it.
    fn osc_52(&mut self, t: &mut dyn Target, p: &[u8]) {
        if t.global_option("set-clipboard") != 2 {
            return;
        }
        let Some(semi) = p.iter().position(|&b| b == b';') else {
            return;
        };
        let end = &p[semi + 1..];
        if end.is_empty() {
            return;
        }

        const ALLOW: &[u8] = b"cpqs01234567";
        let mut flags = String::new();
        for &c in &p[..semi] {
            if ALLOW.contains(&c) && !flags.as_bytes().contains(&c) {
                flags.push(c as char);
            }
        }

        if end == b"?" {
            self.osc_52_reply(t);
            return;
        }

        // A C string: the text stops at a NUL (none reaches an OSC).
        let size = (end.len() / 4) * 3;
        if size == 0 {
            return;
        }
        let Some(out) = base64::decode(end, size) else {
            return;
        };

        if t.set_selection(&flags, &out) {
            t.paste_add(out);
        }
    }

    /// input_osc_104: palette entries (or all) back to default.
    fn osc_104(&mut self, t: &mut dyn Target, p: &[u8]) {
        if p.is_empty() {
            t.palette_clear();
            t.full_redraw();
            return;
        }
        let text = String::from_utf8_lossy(p).into_owned();
        let mut s = text.as_str();
        let mut redraw = false;
        while !s.is_empty() {
            let (idx, rest) = strtol(s);
            if !rest.is_empty() && !rest.starts_with(';') {
                break;
            }
            if !(0..256).contains(&idx) {
                break;
            }
            if t.palette_set(idx as i32, -1) {
                redraw = true;
            }
            s = rest.strip_prefix(';').unwrap_or(rest);
        }
        if redraw {
            t.full_redraw();
        }
    }

    /// input_exit_apc: an APC ended by ST.
    pub(super) fn exit_apc(&mut self, t: &mut dyn Target) {
        if self.flags & INPUT_DISCARD != 0 {
            return;
        }
        let buf = std::mem::take(&mut self.input);

        // APC G is the kitty graphics protocol, not a title.
        if t.is_pane() && buf.first() == Some(&b'G') {
            if let Some(reply) = t.kitty(&buf[1..]) {
                self.reply(t, false, &reply);
            }
            self.input = buf;
            return;
        }

        // An at-protocol request (spare-space) is the pane's, not a title.
        if t.is_pane() && t.pane_message(&buf) {
            self.input = buf;
            return;
        }

        if t.is_pane() && t.pane_option("allow-set-title") != 0 && t.set_title(&buf) {
            t.title_changed();
        }
        self.input = buf;
    }

    /// input_exit_rename: ESC k name ST names the tab (allow-rename); an empty name gives it
    /// back to automatic-rename.
    pub(super) fn exit_rename(&mut self, t: &mut dyn Target) {
        if !t.is_pane() {
            return;
        }
        if self.flags & INPUT_DISCARD != 0 {
            return;
        }
        if t.pane_option("allow-rename") == 0 {
            return;
        }
        if !utf8::isvalid(&self.input) {
            return;
        }
        if self.input.is_empty() {
            t.rename_tab(None);
        } else {
            let name = String::from_utf8_lossy(&self.input).into_owned();
            t.rename_tab(Some(&name));
        }
    }
}

/// strtol(s, &end, 10) as OSC 4 and 104 use it: leading spaces and a sign allowed, no digits
/// read as 0 with nothing consumed; the value saturates as strtol's does.
fn strtol(s: &str) -> (i64, &str) {
    let bytes = s.as_bytes();
    let mut i = 0;
    while i < bytes.len() && matches!(bytes[i], b' ' | b'\t' | b'\n' | 0x0b | 0x0c | b'\r') {
        i += 1;
    }
    let mut neg = false;
    if i < bytes.len() && (bytes[i] == b'+' || bytes[i] == b'-') {
        neg = bytes[i] == b'-';
        i += 1;
    }
    let digits = i;
    let mut v: i64 = 0;
    while i < bytes.len() && bytes[i].is_ascii_digit() {
        v = v
            .saturating_mul(10)
            .saturating_add((bytes[i] - b'0') as i64);
        i += 1;
    }
    if i == digits {
        return (0, s);
    }
    (if neg { -v } else { v }, &s[i..])
}

/// input_reply_clipboard's bytes: OSC 52 ;; base64 and the query's end.
pub(super) fn clipboard_reply(data: &[u8], end: End) -> Vec<u8> {
    let mut out = b"\x1b]52;;".to_vec();
    if !data.is_empty() {
        out.extend_from_slice(base64::encode(data).as_bytes());
    }
    out.extend_from_slice(match end {
        End::Bel => b"\x07",
        End::St => b"\x1b\\",
    });
    out
}
