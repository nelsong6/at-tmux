//! What a client's terminal is sent (tty.c's output half): the bytes and terminal codes, the
//! cursor, scroll region and margins moved as cheaply as the terminal allows, the modes, and a
//! cell's attributes and colours. A client with a backend (the window's cells) is handed each
//! code instead of its bytes, through [`super::draw`].
//!
//! Everything here works on one client's terminal in the core, [`T`]: it is looked up for each
//! step, so a step may read the rest of the core (a pane's screen, an overlay) between them.

use super::{acs, flags as tf, term::flags as termf, Tty};
use crate::draw::{mode, CursorStyle, DrawPen, TermCode};
use crate::ids::ClientId;
use crate::screen::colour::{
    self, attr, colour_default, Palette, COLOUR_FLAG_256, COLOUR_FLAG_RGB,
};
use crate::screen::grid::{flag, Cell, DEFAULT_CELL};
use crate::screen::{Hyperlinks, Screen};
use crate::server::client::flags as cf;
use crate::Core;

/// UINT_MAX: a position or region not known.
pub const UNKNOWN: u32 = u32::MAX;

fn log_debug(text: &str) {
    ordos_platform::debug(text);
}

/// Every byte sent to any client's terminal, when the server runs at -vv (tty_log_fd):
/// `tmux-out-<pid>.log` in the folder the server runs in, which the scripts read for what a
/// client sent its terminal.
static OUT_LOG: std::sync::Mutex<Option<std::fs::File>> = std::sync::Mutex::new(None);

/// Opens the output log (tty_create_log).
pub fn create_log() {
    let name = format!("tmux-out-{}.log", std::process::id());
    if let Ok(f) = std::fs::File::create(name) {
        *OUT_LOG.lock().unwrap_or_else(|e| e.into_inner()) = Some(f);
    }
}

fn write_log(buf: &[u8]) {
    use std::io::Write;
    if let Some(f) = OUT_LOG.lock().unwrap_or_else(|e| e.into_inner()).as_mut() {
        let _ = f.write_all(buf);
    }
}

/// One client's terminal in the core (the C's struct tty *).
pub struct T<'a> {
    pub core: &'a mut Core,
    pub c: ClientId,
}

impl<'a> T<'a> {
    pub fn new(core: &'a mut Core, c: ClientId) -> Option<T<'a>> {
        if !core.clients.contains_key(&c) {
            return None;
        }
        Some(T { core, c })
    }

    pub fn tty(&mut self) -> &mut Tty {
        &mut self.core.clients.get_mut(&self.c).expect("client").tty
    }

    pub fn tty_ref(&self) -> &Tty {
        &self.core.clients.get(&self.c).expect("client").tty
    }

    pub fn client(&self) -> &crate::server::client::Client {
        self.core.clients.get(&self.c).expect("client")
    }

    pub fn name(&self) -> String {
        self.client().name.clone()
    }

    pub fn flags(&self) -> i32 {
        self.tty_ref().flags
    }

    pub fn cells(&self) -> bool {
        self.flags() & tf::CELLS != 0
    }

    pub fn has(&self, code: TermCode) -> bool {
        self.tty_ref().term.as_ref().is_some_and(|t| t.has(code))
    }

    pub fn term_flags(&self) -> i32 {
        self.tty_ref().term.as_ref().map_or(0, |t| t.flags)
    }

    pub fn use_margin(&self) -> bool {
        super::use_margin(self.tty_ref())
    }

    /// Whether the client has an overlay that checks what it covers (c->overlay_check).
    pub fn has_overlay_check(&self) -> bool {
        self.client()
            .overlay
            .as_ref()
            .is_some_and(|o| o.has_check())
    }

    fn client_utf8(&self) -> bool {
        self.client().flags & cf::CLIENT_UTF8 != 0
    }

    // Backend calls that may move the cursor (tty_backend_code, put, putn, control).

    fn backend_code(
        &mut self,
        code: TermCode,
        a: i32,
        b: i32,
        c: i32,
        sa: Option<&str>,
        sb: Option<&str>,
    ) {
        super::draw(self.core, self.c, |be, dt| {
            be.code(dt, code, a, b, c, sa, sb)
        });
    }

    fn backend_put(&mut self, data: &[u8], width: u32) {
        super::draw(self.core, self.c, |be, dt| be.put(dt, data, width));
    }

    fn backend_putn(&mut self, data: &[u8], width: u32) {
        super::draw(self.core, self.c, |be, dt| be.putn(dt, data, width));
    }

    fn backend_control(&mut self, ch: u8) {
        super::draw(self.core, self.c, |be, dt| be.control(dt, ch));
    }

    // Terminal codes (tty_putcode and its forms).

    pub fn putcode(&mut self, code: TermCode) {
        if self.cells() {
            self.backend_code(code, -1, -1, -1, None, None);
            return;
        }
        let s = self
            .tty_ref()
            .term
            .as_ref()
            .map(|t| t.string(code).as_bytes().to_vec());
        if let Some(s) = s {
            self.puts(&s);
        }
    }

    pub fn putcode_i(&mut self, code: TermCode, a: i32) {
        if a < 0 {
            return;
        }
        if self.cells() {
            self.backend_code(code, a, -1, -1, None, None);
            return;
        }
        let s = self.tty_ref().term.as_ref().map(|t| t.string_i(code, a));
        if let Some(s) = s {
            self.puts(&s);
        }
    }

    pub fn putcode_ii(&mut self, code: TermCode, a: i32, b: i32) {
        if a < 0 || b < 0 {
            return;
        }
        if self.cells() {
            self.backend_code(code, a, b, -1, None, None);
            return;
        }
        let s = self
            .tty_ref()
            .term
            .as_ref()
            .map(|t| t.string_ii(code, a, b));
        if let Some(s) = s {
            self.puts(&s);
        }
    }

    /// The C handed a backend only a and b of three (tty_putcode_iii); so does this.
    pub fn putcode_iii(&mut self, code: TermCode, a: i32, b: i32, c: i32) {
        if a < 0 || b < 0 || c < 0 {
            return;
        }
        if self.cells() {
            self.backend_code(code, a, b, -1, None, None);
            return;
        }
        let s = self
            .tty_ref()
            .term
            .as_ref()
            .map(|t| t.string_iii(code, a, b, c));
        if let Some(s) = s {
            self.puts(&s);
        }
    }

    pub fn putcode_s(&mut self, code: TermCode, a: &str) {
        if self.cells() {
            self.backend_code(code, -1, -1, -1, Some(a), None);
            return;
        }
        let s = self.tty_ref().term.as_ref().map(|t| t.string_s(code, a));
        if let Some(s) = s {
            self.puts(&s);
        }
    }

    pub fn putcode_ss(&mut self, code: TermCode, a: &str, b: &str) {
        if self.cells() {
            self.backend_code(code, -1, -1, -1, Some(a), Some(b));
            return;
        }
        let s = self
            .tty_ref()
            .term
            .as_ref()
            .map(|t| t.string_ss(code, a, b));
        if let Some(s) = s {
            self.puts(&s);
        }
    }

    /// Adds bytes to what the terminal is sent (tty_add); none reach a window, and none are
    /// kept while it is blocked, only counted.
    pub fn add(&mut self, buf: &[u8]) {
        let name = self.name();
        if self.cells() {
            log_debug(&format!(
                "{}: untyped output dropped: {}",
                name,
                String::from_utf8_lossy(buf)
            ));
            return;
        }
        let tty = self.tty();
        if tty.flags & tf::BLOCK != 0 {
            tty.discarded += buf.len();
            return;
        }
        tty.output.extend_from_slice(buf);
        tty.written += buf.len();
        log_debug(&format!("{}: {}", name, String::from_utf8_lossy(buf)));
        write_log(buf);
    }

    pub fn puts(&mut self, s: &[u8]) {
        if !s.is_empty() {
            self.add(s);
        }
    }

    fn acs_get(&self, ch: u8) -> Option<Vec<u8>> {
        acs::get(self.tty_ref().term.as_ref(), self.client_utf8(), ch)
    }

    /// One character (tty_putc): line drawing through ACS or UTF-8, the cursor moved as the
    /// terminal moves it, and on a terminal without am the bottom-right cell never written.
    pub fn putc(&mut self, ch: u8) {
        let charset = self.tty_ref().cell.attr & attr::CHARSET != 0;
        if self.cells() {
            if ch < 0x20 || ch == 0x7f {
                self.backend_control(ch);
            } else if let Some(a) = charset.then(|| self.acs_get(ch)).flatten() {
                self.backend_put(&a, 1);
            } else {
                self.backend_put(&[ch], 1);
            }
            return;
        }

        let noam = self.term_flags() & termf::NOAM != 0;
        {
            let t = self.tty_ref();
            if noam && ch >= 0x20 && ch != 0x7f && t.cy == t.sy.wrapping_sub(1) && t.cx + 1 >= t.sx
            {
                return;
            }
        }

        if charset {
            match self.acs_get(ch) {
                Some(a) => self.add(&a),
                None => self.add(&[ch]),
            }
        } else {
            self.add(&[ch]);
        }

        if ch >= 0x20 && ch != 0x7f {
            let t = self.tty();
            if t.cx >= t.sx {
                t.cx = 1;
                if t.cy != t.rlower {
                    t.cy = t.cy.wrapping_add(1);
                }
                // A terminal without am: force the cursor where it should be after a wrap.
                if noam {
                    let (cy, cx) = (t.cy as i32, t.cx as i32);
                    self.putcode_ii(TermCode::Cup, cy, cx);
                }
            } else {
                t.cx = t.cx.wrapping_add(1);
            }
        }
    }

    /// Bytes that make `width` cells (tty_putn).
    pub fn putn(&mut self, buf: &[u8], width: u32) {
        if self.cells() {
            // A line-drawing character goes as the one it draws.
            let charset = self.tty_ref().cell.attr & attr::CHARSET != 0;
            if buf.len() == 1 && charset {
                if let Some(a) = self.acs_get(buf[0]) {
                    self.backend_put(&a, 1);
                    return;
                }
            }
            self.backend_putn(buf, width);
            return;
        }
        let mut len = buf.len();
        let noam = self.term_flags() & termf::NOAM != 0;
        {
            let t = self.tty_ref();
            if noam && t.cy == t.sy.wrapping_sub(1) && t.cx as usize + len >= t.sx as usize {
                len = (t.sx as usize).saturating_sub(t.cx as usize + 1);
            }
        }
        self.add(&buf[..len]);
        let t = self.tty();
        if t.cx.wrapping_add(width) > t.sx {
            t.cx = t.cx.wrapping_add(width).wrapping_sub(t.sx);
            if t.cx <= t.sx {
                t.cy = t.cy.wrapping_add(1);
            } else {
                t.cx = UNKNOWN;
                t.cy = UNKNOWN;
            }
        } else {
            t.cx += width;
        }
    }

    /// Italics, or standout where the default terminal is screen's (tty_set_italics).
    fn set_italics(&mut self) {
        if self.has(TermCode::Sitm) {
            let s = crate::options::get_string(
                self.core,
                crate::options::Place::Server,
                "default-terminal",
            )
            .to_string();
            if s != "screen" && !s.starts_with("screen-") {
                self.putcode(TermCode::Sitm);
                return;
            }
        }
        self.putcode(TermCode::Smso);
    }

    /// The terminal's title (tty_set_title).
    pub fn set_title(&mut self, title: &str) {
        if self.cells() {
            super::draw(self.core, self.c, |be, dt| be.title(dt, title));
            return;
        }
        if !self.has(TermCode::Tsl) || !self.has(TermCode::Fsl) {
            return;
        }
        self.putcode(TermCode::Tsl);
        self.puts(title.as_bytes());
        self.putcode(TermCode::Fsl);
    }

    /// The terminal's working directory (tty_set_path).
    pub fn set_path(&mut self, path: &str) {
        if self.cells() {
            super::draw(self.core, self.c, |be, dt| be.path(dt, path));
            return;
        }
        if !self.has(TermCode::Swd) || !self.has(TermCode::Fsl) {
            return;
        }
        self.putcode(TermCode::Swd);
        self.puts(path.as_bytes());
        self.putcode(TermCode::Fsl);
    }

    /// The cursor's colour, -1 the default (tty_force_cursor_colour).
    pub fn force_cursor_colour(&mut self, c: i32) {
        let c = if c != -1 { colour::force_rgb(c) } else { c };
        if c == self.tty_ref().ccolour {
            return;
        }
        if c == -1 {
            self.putcode(TermCode::Cr);
        } else {
            let (r, g, b) = ((c >> 16) & 0xff, (c >> 8) & 0xff, c & 0xff);
            let s = format!("rgb:{:02x}/{:02x}/{:02x}", r, g, b);
            self.putcode_s(TermCode::Cs, &s);
        }
        self.tty().ccolour = c;
    }

    /// The cursor's colour and style (tty_update_cursor); the mode with the blinking the
    /// screen's style gives it.
    fn update_cursor(&mut self, m: i32, s: Option<&ScreenCursor>) -> i32 {
        let mut cmode = m;

        if let Some(s) = s {
            let ccolour = if s.ccolour == -1 {
                s.default_ccolour
            } else {
                s.ccolour
            };
            self.force_cursor_colour(ccolour);
        }

        // Cursor off: invisible.
        if cmode & mode::CURSOR == 0 {
            if self.tty_ref().mode & mode::CURSOR != 0 {
                self.putcode(TermCode::Civis);
            }
            return cmode;
        }

        // Blinking, very visible or style changed?
        let cstyle = match s {
            None => self.tty_ref().cstyle,
            Some(s) => {
                let mut cstyle = s.cstyle;
                if cstyle == CursorStyle::Default {
                    if cmode & mode::CURSOR_BLINKING_SET == 0 {
                        if s.default_mode & mode::CURSOR_BLINKING != 0 {
                            cmode |= mode::CURSOR_BLINKING;
                        } else {
                            cmode &= !mode::CURSOR_BLINKING;
                        }
                    }
                    cstyle = s.default_cstyle;
                }
                cstyle
            }
        };

        let changed = cmode ^ self.tty_ref().mode;
        if changed & mode::CURSOR_MODES == 0 && cstyle == self.tty_ref().cstyle {
            return cmode;
        }

        // An explicit style by DECSCUSR where supported, else cvvis for blinking; with no style,
        // cvvis if blinking or very visible.
        self.putcode(TermCode::Cnorm);
        let blinking = cmode & mode::CURSOR_BLINKING != 0;
        let styled = |t: &mut Self, on: i32, off: i32| {
            if t.has(TermCode::Ss) {
                t.putcode_i(TermCode::Ss, if blinking { on } else { off });
            } else if blinking {
                t.putcode(TermCode::Cvvis);
            }
        };
        match cstyle {
            CursorStyle::Default => {
                if self.tty_ref().cstyle != CursorStyle::Default {
                    if self.has(TermCode::Se) {
                        self.putcode(TermCode::Se);
                    } else {
                        self.putcode_i(TermCode::Ss, 0);
                    }
                }
                if cmode & (mode::CURSOR_BLINKING | mode::CURSOR_VERY_VISIBLE) != 0 {
                    self.putcode(TermCode::Cvvis);
                }
            }
            CursorStyle::Block => styled(self, 1, 2),
            CursorStyle::Underline => styled(self, 3, 4),
            CursorStyle::Bar => styled(self, 5, 6),
        }
        self.tty().cstyle = cstyle;
        cmode
    }

    /// Sets the terminal's modes (tty_update_mode): the cursor, and the mouse modes, cleared
    /// then applied again since terminals track the bits differently.
    pub fn update_mode(&mut self, m: i32, s: Option<&ScreenCursor>) {
        let mut m = m;
        if self.flags() & tf::NOCURSOR != 0 {
            m &= !mode::CURSOR;
        }
        if self.update_cursor(m, s) & mode::CURSOR_BLINKING != 0 {
            m |= mode::CURSOR_BLINKING;
        } else {
            m &= !mode::CURSOR_BLINKING;
        }

        let changed = m ^ self.tty_ref().mode;
        if ordos_platform::log_level() != 0 && changed != 0 {
            let name = self.name();
            log_debug(&format!(
                "{}: current mode {:#x}",
                name,
                self.tty_ref().mode
            ));
            log_debug(&format!("{}: setting mode {:#x}", name, m));
        }

        if changed & mode::ALL_MOUSE_MODES != 0 && self.cells() {
            super::draw(self.core, self.c, |be, dt| be.mouse_mode(dt, m));
        } else if changed & mode::ALL_MOUSE_MODES != 0 && self.has(TermCode::Kmous) {
            self.puts(b"\x1b[?1006l\x1b[?1000l\x1b[?1002l\x1b[?1003l");
            if m & mode::ALL_MOUSE_MODES != 0 {
                self.puts(b"\x1b[?1006h");
            }
            if m & mode::MOUSE_ALL != 0 {
                self.puts(b"\x1b[?1000h\x1b[?1002h\x1b[?1003h");
            } else if m & mode::MOUSE_BUTTON != 0 {
                self.puts(b"\x1b[?1000h\x1b[?1002h");
            } else if m & mode::MOUSE_STANDARD != 0 {
                self.puts(b"\x1b[?1000h");
            }
        }
        self.tty().mode = m;
    }

    /// A code with a count where the terminal has it, else the one-step code n times
    /// (tty_emulate_repeat).
    pub fn emulate_repeat(&mut self, code: TermCode, code1: TermCode, n: u32) {
        if self.has(code) {
            self.putcode_i(code, n as i32);
        } else {
            for _ in 0..n {
                self.putcode(code1);
            }
        }
    }

    /// n spaces, in pieces of at most 500 (tty_repeat_space).
    pub fn repeat_space(&mut self, n: u32) {
        let spaces = [b' '; 500];
        let mut n = n;
        while n > 500 {
            self.putn(&spaces, 500);
            n -= 500;
        }
        if n != 0 {
            self.putn(&spaces[..n as usize], n);
        }
    }

    /// Whether BCE is needed but the terminal hasn't it, so it must be emulated (tty_fake_bce).
    pub fn fake_bce(&self, gc: &Cell, bg: u32) -> bool {
        let has_bce = self
            .tty_ref()
            .term
            .as_ref()
            .is_some_and(|t| t.flag(TermCode::Bce));
        if has_bce {
            return false;
        }
        !colour_default(bg as i32) || !colour_default(gc.bg)
    }

    /// Starts a synchronized update (tty_sync_start).
    pub fn sync_start(&mut self) {
        let f = self.flags();
        if f & tf::BLOCK != 0 || f & tf::SYNCING != 0 {
            return;
        }
        self.tty().flags |= tf::SYNCING;
        if self.has(TermCode::Sync) {
            log_debug(&format!("{} sync start", self.name()));
            self.putcode_i(TermCode::Sync, 1);
        }
    }

    /// Ends one (tty_sync_end).
    pub fn sync_end(&mut self) {
        let f = self.flags();
        if f & tf::BLOCK != 0 || f & tf::SYNCING == 0 {
            return;
        }
        self.tty().flags &= !tf::SYNCING;
        if self.has(TermCode::Sync) {
            log_debug(&format!("{} sync end", self.name()));
            self.putcode_i(TermCode::Sync, 2);
        }
    }

    /// Gives a terminal row a line size: DECDWL, DECDHL or DECSWL. A terminal draws every row
    /// normal size while left and right margins are on, so margins go while any row is
    /// double size (tty_set_line_size).
    pub fn set_line_size(&mut self, py: u32, size: i32) {
        {
            let t = self.tty();
            if t.line_sizes.is_none() {
                if size == 0 {
                    return;
                }
                t.line_sizes = Some(vec![0; t.sy as usize]);
            }
            let sizes = t.line_sizes.as_ref().unwrap();
            if py as usize >= sizes.len() || sizes[py as usize] == size {
                return;
            }
        }

        if size > 0 && self.flags() & tf::LINESIZED == 0 {
            if self.use_margin() {
                self.margin_off();
                self.putcode(TermCode::Dsmg);
            }
            self.tty().flags |= tf::LINESIZED;
        }

        let s: &[u8] = match size {
            x if x == crate::screen::grid::line_flag::DOUBLE_WIDTH => b"\x1b#6",
            x if x == crate::screen::grid::line_flag::DOUBLE_TOP => b"\x1b#3",
            x if x == crate::screen::grid::line_flag::DOUBLE_BOTTOM => b"\x1b#4",
            _ => b"\x1b#5",
        };
        self.cursor(0, py);
        if self.cells() {
            super::draw(self.core, self.c, |be, dt| be.line_size(dt, py, size));
        } else {
            self.puts(s);
        }
        if let Some(sizes) = self.tty().line_sizes.as_mut() {
            sizes[py as usize] = size;
        }

        if size <= 0 && self.flags() & tf::LINESIZED != 0 {
            if self
                .tty_ref()
                .line_sizes
                .as_ref()
                .is_some_and(|v| v.iter().any(|&x| x > 0))
            {
                return;
            }
            self.tty().flags &= !tf::LINESIZED;
            if self.use_margin() {
                self.putcode(TermCode::Enmg);
                let t = self.tty();
                t.rleft = UNKNOWN;
                t.rright = UNKNOWN;
            }
        }
    }

    // Region, margins and cursor.

    /// The scroll region off: the whole terminal (tty_region_off).
    pub fn region_off(&mut self) {
        let sy = self.tty_ref().sy;
        self.region(0, sy.wrapping_sub(1));
    }

    /// Sets the scroll region (tty_region).
    pub fn region(&mut self, rupper: u32, rlower: u32) {
        {
            let t = self.tty_ref();
            if t.rlower == rlower && t.rupper == rupper {
                return;
            }
        }
        if !self.has(TermCode::Csr) {
            return;
        }
        {
            let t = self.tty();
            t.rupper = rupper;
            t.rlower = rlower;
        }
        // Some terminals (PuTTY) don't reset the cursor to 0,0 beyond the last column (their
        // wrap flag stays, so more output feeds a line): move to 0 first.
        let (cx, cy, sx) = {
            let t = self.tty_ref();
            (t.cx, t.cy, t.sx)
        };
        if cx >= sx {
            if cy == UNKNOWN {
                self.cursor(0, 0);
            } else {
                self.cursor(0, cy);
            }
        }
        self.putcode_ii(TermCode::Csr, rupper as i32, rlower as i32);
        let t = self.tty();
        t.cx = UNKNOWN;
        t.cy = UNKNOWN;
    }

    /// The margins off: the whole width (tty_margin_off).
    pub fn margin_off(&mut self) {
        let sx = self.tty_ref().sx;
        self.margin(0, sx.wrapping_sub(1));
    }

    /// Sets the left and right margins (tty_margin).
    pub fn margin(&mut self, rleft: u32, rright: u32) {
        if !self.use_margin() {
            return;
        }
        {
            let t = self.tty_ref();
            if t.rleft == rleft && t.rright == rright {
                return;
            }
        }
        let (ru, rl) = {
            let t = self.tty_ref();
            (t.rupper as i32, t.rlower as i32)
        };
        self.putcode_ii(TermCode::Csr, ru, rl);
        let sx = {
            let t = self.tty();
            t.rleft = rleft;
            t.rright = rright;
            t.sx
        };
        if rleft == 0 && rright == sx.wrapping_sub(1) {
            self.putcode(TermCode::Clmg);
        } else {
            self.putcode_ii(TermCode::Cmg, rleft as i32, rright as i32);
        }
        let t = self.tty();
        t.cx = UNKNOWN;
        t.cy = UNKNOWN;
    }

    /// Moves the cursor as cheaply as the terminal allows (tty_cursor).
    pub fn cursor(&mut self, cx: u32, cy: u32) {
        let mut cx = cx;
        if self.flags() & tf::BLOCK != 0 {
            return;
        }

        // A window's cells are placed where they go: only the model moves.
        if self.cells() {
            let t = self.tty();
            if cx > t.sx.wrapping_sub(1) && !(cx == t.cx && cy == t.cy) {
                cx = t.sx.wrapping_sub(1);
            }
            t.cx = cx;
            t.cy = cy;
            return;
        }

        let (thisx, thisy, sx, rupper, rlower, rleft) = {
            let t = self.tty_ref();
            (t.cx, t.cy, t.sx, t.rupper, t.rlower, t.rleft)
        };

        // In the automargin space and wanting to be there: stay. Else force it in range.
        if cx == thisx && cy == thisy && cx == sx {
            return;
        }
        if cx > sx.wrapping_sub(1) {
            log_debug(&format!(
                "tty_cursor: x too big {} > {}",
                cx,
                sx.wrapping_sub(1)
            ));
            cx = sx.wrapping_sub(1);
        }

        if cx == thisx && cy == thisy {
            return;
        }

        let use_margin = self.use_margin();
        'moved: {
            // At the very end of the line: absolute movement.
            if thisx > sx.wrapping_sub(1) {
                break 'moved;
            }

            // Home.
            if cx == 0 && cy == 0 && self.has(TermCode::Home) {
                self.putcode(TermCode::Home);
                return self.cursor_at(cx, cy);
            }

            // Zero on the next line.
            if cx == 0
                && cy == thisy.wrapping_add(1)
                && thisy != rlower
                && (!use_margin || rleft == 0)
            {
                self.putc(b'\r');
                self.putc(b'\n');
                return self.cursor_at(cx, cy);
            }

            if cy == thisy {
                // Column only.
                if cx == 0 && (!use_margin || rleft == 0) {
                    self.putc(b'\r');
                    return self.cursor_at(cx, cy);
                }
                if cx == thisx.wrapping_sub(1) && self.has(TermCode::Cub1) {
                    self.putcode(TermCode::Cub1);
                    return self.cursor_at(cx, cy);
                }
                if cx == thisx.wrapping_add(1) && self.has(TermCode::Cuf1) {
                    self.putcode(TermCode::Cuf1);
                    return self.cursor_at(cx, cy);
                }
                let change = thisx as i64 - cx as i64; // +ve left, -ve right
                if change.unsigned_abs() > cx as u64 && self.has(TermCode::Hpa) {
                    self.putcode_i(TermCode::Hpa, cx as i32);
                    return self.cursor_at(cx, cy);
                } else if change > 0 && self.has(TermCode::Cub) && !use_margin {
                    if change == 2 && self.has(TermCode::Cub1) {
                        self.putcode(TermCode::Cub1);
                        self.putcode(TermCode::Cub1);
                        return self.cursor_at(cx, cy);
                    }
                    self.putcode_i(TermCode::Cub, change as i32);
                    return self.cursor_at(cx, cy);
                } else if change < 0 && self.has(TermCode::Cuf) && !use_margin {
                    self.putcode_i(TermCode::Cuf, (-change) as i32);
                    return self.cursor_at(cx, cy);
                }
            } else if cx == thisx {
                // Row only.
                if thisy != rupper && cy == thisy.wrapping_sub(1) && self.has(TermCode::Cuu1) {
                    self.putcode(TermCode::Cuu1);
                    return self.cursor_at(cx, cy);
                }
                if thisy != rlower && cy == thisy.wrapping_add(1) && self.has(TermCode::Cud1) {
                    self.putcode(TermCode::Cud1);
                    return self.cursor_at(cx, cy);
                }
                let change = thisy as i64 - cy as i64; // +ve up, -ve down
                                                       // VPA if the change is larger than absolute or would cross the region.
                if change.unsigned_abs() > cy as u64
                    || (change < 0 && cy as i64 - change > rlower as i64)
                    || (change > 0 && (cy as i64 - change) < rupper as i64)
                {
                    if self.has(TermCode::Vpa) {
                        self.putcode_i(TermCode::Vpa, cy as i32);
                        return self.cursor_at(cx, cy);
                    }
                } else if change > 0 && self.has(TermCode::Cuu) {
                    self.putcode_i(TermCode::Cuu, change as i32);
                    return self.cursor_at(cx, cy);
                } else if change < 0 && self.has(TermCode::Cud) {
                    self.putcode_i(TermCode::Cud, (-change) as i32);
                    return self.cursor_at(cx, cy);
                }
            }
        }

        // Absolute movement.
        self.putcode_ii(TermCode::Cup, cy as i32, cx as i32);
        self.cursor_at(cx, cy);
    }

    fn cursor_at(&mut self, cx: u32, cy: u32) {
        let t = self.tty();
        t.cx = cx;
        t.cy = cy;
    }

    // Attributes and colours.

    /// The hyperlink of a cell (tty_hyperlink).
    fn hyperlink(&mut self, gc: &Cell, hl: Option<&Hyperlinks>) {
        if gc.link == self.tty_ref().cell.link {
            return;
        }
        self.tty().cell.link = gc.link;
        let Some(hl) = hl else {
            return;
        };
        match (gc.link != 0).then(|| hl.get(gc.link)).flatten() {
            None => self.putcode_ss(TermCode::Hls, "", ""),
            Some(h) => self.putcode_ss(TermCode::Hls, &h.external_id, &h.uri),
        }
    }

    /// Resets the terminal's attributes (tty_reset).
    pub fn reset(&mut self) {
        let gc = self.tty_ref().cell;
        if gc != DEFAULT_CELL {
            if gc.link != 0 {
                self.putcode_ss(TermCode::Hls, "", "");
            }
            if gc.attr & attr::CHARSET != 0
                && acs::needed(self.tty_ref().term.as_ref(), self.client_utf8())
            {
                self.putcode(TermCode::Rmacs);
            }
            self.putcode(TermCode::Sgr0);
            self.tty().cell = DEFAULT_CELL;
        }
        self.tty().last_cell = DEFAULT_CELL;
    }

    /// A cell's attributes and colours (tty_attributes), after its defaults and the palette.
    pub fn attributes(
        &mut self,
        gc: &Cell,
        defaults: &Cell,
        palette: Option<&Palette>,
        hl: Option<&Hyperlinks>,
    ) {
        let mut gc2 = *gc;
        if gc.flags & flag::NOPALETTE == 0 {
            if gc2.fg == 8 {
                gc2.fg = defaults.fg;
            }
            if gc2.bg == 8 {
                gc2.bg = defaults.bg;
            }
        }

        // A window takes the resolved look with each run of cells.
        if self.cells() {
            self.check_fg(palette, &mut gc2);
            self.check_bg(palette, &mut gc2);
            self.check_us(palette, &mut gc2);
            let link = (gc2.link != 0)
                .then(|| hl.and_then(|h| h.get(gc2.link)))
                .flatten();
            let pen = DrawPen {
                attr: gc2.attr,
                fg: gc2.fg,
                bg: gc2.bg,
                us: gc2.us,
                link_uri: link.as_ref().map(|l| l.uri.as_str()),
                link_id: link.as_ref().map(|l| l.external_id.as_str()),
            };
            super::draw(self.core, self.c, |be, dt| be.attributes(dt, &pen));
            let t = self.tty();
            t.cell = gc2;
            t.last_cell = gc2;
            return;
        }

        // The same as the last: nothing.
        {
            let l = &self.tty_ref().last_cell;
            if gc2.attr == l.attr
                && gc2.fg == l.fg
                && gc2.bg == l.bg
                && gc2.us == l.us
                && gc2.link == l.link
            {
                return;
            }
        }

        // No setab: reverse as a best effort for a non-default background.
        if !self.has(TermCode::Setab) {
            if gc2.attr & attr::REVERSE != 0 {
                if gc2.fg != 7 && !colour_default(gc2.fg) {
                    gc2.attr &= !attr::REVERSE;
                }
            } else if gc2.bg != 0 && !colour_default(gc2.bg) {
                gc2.attr |= attr::REVERSE;
            }
        }

        self.check_fg(palette, &mut gc2);
        self.check_bg(palette, &mut gc2);
        self.check_us(palette, &mut gc2);

        // Bits cleared, or the underline colour now default: reset everything.
        {
            let tc = self.tty_ref().cell;
            if tc.attr & !gc2.attr != 0 || (tc.us != gc2.us && gc2.us == 0) {
                self.reset();
            }
        }

        // The colours: may reset (so they come next) and may add attributes.
        self.colours(&gc2);

        let changed = gc2.attr & !self.tty_ref().cell.attr;
        self.tty().cell.attr = gc2.attr;

        if changed & attr::BRIGHT != 0 {
            self.putcode(TermCode::Bold);
        }
        if changed & attr::DIM != 0 {
            self.putcode(TermCode::Dim);
        }
        if changed & attr::ITALICS != 0 {
            self.set_italics();
        }
        if changed & attr::ALL_UNDERSCORE != 0 {
            if changed & attr::UNDERSCORE != 0 {
                self.putcode(TermCode::Smul);
            } else if changed & attr::UNDERSCORE_2 != 0 {
                self.putcode_i(TermCode::Smulx, 2);
            } else if changed & attr::UNDERSCORE_3 != 0 {
                self.putcode_i(TermCode::Smulx, 3);
            } else if changed & attr::UNDERSCORE_4 != 0 {
                self.putcode_i(TermCode::Smulx, 4);
            } else if changed & attr::UNDERSCORE_5 != 0 {
                self.putcode_i(TermCode::Smulx, 5);
            }
        }
        if changed & attr::BLINK != 0 {
            self.putcode(TermCode::Blink);
        }
        if changed & attr::REVERSE != 0 {
            if self.has(TermCode::Rev) {
                self.putcode(TermCode::Rev);
            } else if self.has(TermCode::Smso) {
                self.putcode(TermCode::Smso);
            }
        }
        if changed & attr::HIDDEN != 0 {
            self.putcode(TermCode::Invis);
        }
        if changed & attr::STRIKETHROUGH != 0 {
            self.putcode(TermCode::Smxx);
        }
        if changed & attr::OVERLINE != 0 {
            self.putcode(TermCode::Smol);
        }
        if changed & attr::CHARSET != 0
            && acs::needed(self.tty_ref().term.as_ref(), self.client_utf8())
        {
            self.putcode(TermCode::Smacs);
        }

        self.hyperlink(gc, hl);
        self.tty().last_cell = gc2;
    }

    /// The colours of an already checked cell (tty_colours).
    fn colours(&mut self, gc: &Cell) {
        {
            let tc = &self.tty_ref().cell;
            if gc.fg == tc.fg && gc.bg == tc.bg && gc.us == tc.us {
                return;
            }
        }

        // A default colour: without AX sgr0 (both to default), else each as needed.
        if colour_default(gc.fg) || colour_default(gc.bg) {
            let ax = self
                .tty_ref()
                .term
                .as_ref()
                .is_some_and(|t| t.flag(TermCode::Ax));
            if !ax {
                self.reset();
            } else {
                if colour_default(gc.fg) && !colour_default(self.tty_ref().cell.fg) {
                    self.puts(b"\x1b[39m");
                    self.tty().cell.fg = gc.fg;
                }
                if colour_default(gc.bg) && !colour_default(self.tty_ref().cell.bg) {
                    self.puts(b"\x1b[49m");
                    self.tty().cell.bg = gc.bg;
                }
            }
        }

        if !colour_default(gc.fg) && gc.fg != self.tty_ref().cell.fg {
            self.colours_fg(gc);
        }
        // After the foreground, which can reset.
        if !colour_default(gc.bg) && gc.bg != self.tty_ref().cell.bg {
            self.colours_bg(gc);
        }
        if gc.us != self.tty_ref().cell.us {
            self.colours_us(gc);
        }
    }

    fn colour_count(&self) -> u32 {
        let t = self.tty_ref().term.as_ref();
        if t.is_some_and(|t| t.flags & termf::COLOURS256 != 0) {
            256
        } else {
            t.map_or(0, |t| t.number(TermCode::Colors)) as u32
        }
    }

    /// The foreground through the palette and down to what the terminal has (tty_check_fg).
    fn check_fg(&self, palette: Option<&Palette>, gc: &mut Cell) {
        // The palette; bright without Nobr uses the bright entry (aixterm colour).
        if gc.flags & flag::NOPALETTE == 0 {
            let mut c = gc.fg;
            if c < 8 && gc.attr & attr::BRIGHT != 0 && !self.has(TermCode::Nobr) {
                c += 90;
            }
            let c = palette.map_or(-1, |p| p.get(c));
            if c != -1 {
                gc.fg = c;
            }
        }

        if gc.fg & COLOUR_FLAG_RGB != 0 {
            if self.term_flags() & termf::RGBCOLOURS != 0 {
                return;
            }
            let (r, g, b) = split_rgb(gc.fg);
            gc.fg = colour::find_rgb(r, g, b);
        }

        let colours = self.colour_count();
        if gc.fg & COLOUR_FLAG_256 != 0 {
            if colours >= 256 {
                return;
            }
            gc.fg = colour::to_16_of_256(gc.fg);
            if gc.fg & 8 == 0 {
                return;
            }
            gc.fg &= 7;
            if colours >= 16 {
                gc.fg += 90;
            } else if gc.fg == 0 && gc.bg == 0 {
                // Black on black or white on white is no use: change the foreground.
                gc.fg = 7;
            } else if gc.fg == 7 && gc.bg == 7 {
                gc.fg = 0;
            }
            return;
        }

        if (90..=97).contains(&gc.fg) && colours < 16 {
            gc.fg -= 90;
            gc.attr |= attr::BRIGHT;
        }
    }

    /// The background likewise (tty_check_bg); bold backgrounds don't exist portably.
    fn check_bg(&self, palette: Option<&Palette>, gc: &mut Cell) {
        if gc.flags & flag::NOPALETTE == 0 {
            let c = palette.map_or(-1, |p| p.get(gc.bg));
            if c != -1 {
                gc.bg = c;
            }
        }

        if gc.bg & COLOUR_FLAG_RGB != 0 {
            if self.term_flags() & termf::RGBCOLOURS != 0 {
                return;
            }
            let (r, g, b) = split_rgb(gc.bg);
            gc.bg = colour::find_rgb(r, g, b);
        }

        let colours = self.colour_count();
        if gc.bg & COLOUR_FLAG_256 != 0 {
            if colours >= 256 {
                return;
            }
            gc.bg = colour::to_16_of_256(gc.bg);
            if gc.bg & 8 == 0 {
                return;
            }
            gc.bg &= 7;
            if colours >= 16 {
                gc.bg += 90;
            }
            return;
        }

        if (90..=97).contains(&gc.bg) && colours < 16 {
            gc.bg -= 90;
        }
    }

    /// The underline colour (tty_check_us): RGB only where the terminal has no Setulc1.
    fn check_us(&self, palette: Option<&Palette>, gc: &mut Cell) {
        if gc.flags & flag::NOPALETTE == 0 {
            let c = palette.map_or(-1, |p| p.get(gc.us));
            if c != -1 {
                gc.us = c;
            }
        }
        if !self.has(TermCode::Setulc1) {
            let c = colour::force_rgb(gc.us);
            gc.us = if c == -1 { 8 } else { c };
        }
    }

    fn colours_fg(&mut self, gc: &Cell) {
        // From an aixterm bright colour to another: reset, as some terminals don't clear it.
        {
            let tc = &self.tty_ref().cell;
            if tc.fg >= 90 && tc.bg <= 97 && (gc.fg < 90 || gc.fg > 97) {
                self.reset();
            }
        }
        if gc.fg & COLOUR_FLAG_RGB != 0 || gc.fg & COLOUR_FLAG_256 != 0 {
            if self.try_colour(gc.fg, true) {
                self.tty().cell.fg = gc.fg;
            }
            return;
        }
        if (90..=97).contains(&gc.fg) {
            if self.term_flags() & termf::COLOURS256 != 0 {
                self.puts(format!("\x1b[{}m", gc.fg).as_bytes());
            } else {
                self.putcode_i(TermCode::Setaf, gc.fg - 90 + 8);
            }
        } else {
            self.putcode_i(TermCode::Setaf, gc.fg);
        }
        self.tty().cell.fg = gc.fg;
    }

    fn colours_bg(&mut self, gc: &Cell) {
        if gc.bg & COLOUR_FLAG_RGB != 0 || gc.bg & COLOUR_FLAG_256 != 0 {
            if self.try_colour(gc.bg, false) {
                self.tty().cell.bg = gc.bg;
            }
            return;
        }
        if (90..=97).contains(&gc.bg) {
            if self.term_flags() & termf::COLOURS256 != 0 {
                self.puts(format!("\x1b[{}m", gc.bg + 10).as_bytes());
            } else {
                self.putcode_i(TermCode::Setab, gc.bg - 90 + 8);
            }
        } else {
            self.putcode_i(TermCode::Setab, gc.bg);
        }
        self.tty().cell.bg = gc.bg;
    }

    fn colours_us(&mut self, gc: &Cell) {
        if colour_default(gc.us) {
            self.putcode(TermCode::Ol);
            self.tty().cell.us = gc.us;
            return;
        }
        // Not RGB: Setulc1, converting aixterm colours.
        if gc.us & COLOUR_FLAG_RGB == 0 {
            let mut c = gc.us;
            if c & COLOUR_FLAG_256 == 0 && (90..=97).contains(&c) {
                c -= 82;
            }
            self.putcode_i(TermCode::Setulc1, c & !COLOUR_FLAG_256);
            return;
        }
        // Setulc and setal take ncurses' one-argument direct colour.
        let (r, g, b) = split_rgb(gc.us);
        let c = 65536 * r as i32 + 256 * g as i32 + b as i32;
        if self.has(TermCode::Setulc) {
            self.putcode_i(TermCode::Setulc, c);
        } else if self.has(TermCode::Setal) && self.has(TermCode::Rgb) {
            self.putcode_i(TermCode::Setal, c);
        }
        self.tty().cell.us = gc.us;
    }

    /// A 256-colour or RGB colour; false for neither (tty_try_colour).
    fn try_colour(&mut self, colour: i32, fg: bool) -> bool {
        if colour & COLOUR_FLAG_256 != 0 {
            if fg && self.has(TermCode::Setaf) {
                self.putcode_i(TermCode::Setaf, colour & 0xff);
            } else if self.has(TermCode::Setab) {
                self.putcode_i(TermCode::Setab, colour & 0xff);
            }
            return true;
        }
        if colour & COLOUR_FLAG_RGB != 0 {
            let (r, g, b) = split_rgb(colour & 0xffffff);
            if fg && self.has(TermCode::Setrgbf) {
                self.putcode_iii(TermCode::Setrgbf, r as i32, g as i32, b as i32);
            } else if self.has(TermCode::Setrgbb) {
                self.putcode_iii(TermCode::Setrgbb, r as i32, g as i32, b as i32);
            }
            return true;
        }
        false
    }

    /// The default attributes with background `bg` (tty_default_attributes).
    pub fn default_attributes(
        &mut self,
        defaults: &Cell,
        palette: Option<&Palette>,
        bg: u32,
        hl: Option<&Hyperlinks>,
    ) {
        let mut gc = DEFAULT_CELL;
        gc.bg = bg as i32;
        self.attributes(&gc, defaults, palette, hl);
    }

    /// A cell as this terminal can show it (tty_check_codeset): a non-UTF-8 client gets line
    /// drawing as ACS and anything else wide as underscores.
    pub fn check_codeset(&self, gc: &Cell) -> Cell {
        if gc.data.size == 1 && gc.data.data[0] < 0x7f {
            return *gc;
        }
        if gc.flags & flag::TAB != 0 {
            return *gc;
        }
        if self.client_utf8() {
            return *gc;
        }
        let mut new = *gc;
        if let Some(c) = acs::reverse_get(gc.data.bytes()) {
            new.data = crate::screen::Utf8Data::one(c);
            new.attr |= attr::CHARSET;
            return new;
        }
        let size = (gc.data.width as usize).min(crate::screen::utf8::UTF8_SIZE);
        new.data.size = size as u8;
        for b in new.data.data[..size].iter_mut() {
            *b = b'_';
        }
        new
    }

    /// The parts of nx cells at px,py an overlay leaves visible (tty_check_overlay_range).
    pub fn check_overlay_range(&mut self, px: u32, py: u32, nx: u32) -> Vec<(u32, u32)> {
        let c = self.c;
        let overlay = self
            .core
            .clients
            .get_mut(&c)
            .and_then(|cl| cl.overlay.take());
        let Some(overlay) = overlay else {
            return vec![(px, nx)];
        };
        let r = if overlay.has_check() {
            overlay.check(self.core, c, px, py, nx).ranges
        } else {
            vec![(px, nx)]
        };
        if let Some(cl) = self.core.clients.get_mut(&c) {
            cl.overlay = Some(overlay);
        }
        r
    }

    /// Whether one cell is visible past an overlay (tty_check_overlay).
    pub fn check_overlay(&mut self, px: u32, py: u32) -> bool {
        self.check_overlay_range(px, py, 1)
            .iter()
            .any(|&(_, nx)| nx != 0)
    }

    /// Writes one cell (tty_cell).
    pub fn cell(
        &mut self,
        gc: &Cell,
        defaults: &Cell,
        palette: Option<&Palette>,
        hl: Option<&Hyperlinks>,
    ) {
        // Skip the last character if the terminal is stupid.
        {
            let noam = self.term_flags() & termf::NOAM != 0;
            let t = self.tty_ref();
            if noam && t.cy == t.sy.wrapping_sub(1) && t.cx == t.sx.wrapping_sub(1) {
                return;
            }
        }
        if gc.flags & flag::PADDING != 0 {
            return;
        }
        // A placeholder is blank to the terminal; its image cell goes over it.
        let blank;
        let gc = if crate::screen::image::placeholder::placeholder_cell(gc).is_some() {
            blank = crate::screen::image::placeholder::placeholder_blank(gc);
            &blank
        } else {
            gc
        };

        let gcp = self.check_codeset(gc);
        self.attributes(&gcp, defaults, palette, hl);

        // One byte goes through putc for ACS.
        if gcp.data.size == 1 {
            let ch = gcp.data.data[0];
            if ch < 0x20 || ch == 0x7f {
                return;
            }
            self.putc(ch);
            return;
        }
        self.putn(gcp.data.bytes(), gcp.data.width as u32);
    }

    /// Resets the model: nothing is known of the terminal, and a started one is put in a known
    /// state (tty_invalidate).
    pub fn invalidate(&mut self) {
        {
            let t = self.tty();
            t.cell = DEFAULT_CELL;
            t.last_cell = DEFAULT_CELL;
            t.cx = UNKNOWN;
            t.cy = UNKNOWN;
            t.rupper = UNKNOWN;
            t.rleft = UNKNOWN;
            t.rlower = UNKNOWN;
            t.rright = UNKNOWN;
        }
        if self.flags() & tf::STARTED != 0 {
            if self.use_margin() {
                self.putcode(TermCode::Enmg);
            }
            self.putcode(TermCode::Sgr0);
            self.tty().mode = mode::ALL_MODES;
            self.update_mode(mode::CURSOR, None);
            self.cursor(0, 0);
            self.region_off();
            self.margin_off();
        } else {
            self.tty().mode = mode::CURSOR;
        }
    }

    /// Sends a selection to the terminal's clipboard (tty_set_selection).
    pub fn set_selection(&mut self, flags: &str, buf: &[u8]) {
        if self.flags() & tf::STARTED == 0 {
            return;
        }
        if self.cells() {
            super::draw(self.core, self.c, |be, dt| be.selection(dt, flags, buf));
            return;
        }
        if !self.has(TermCode::Ms) {
            return;
        }
        let encoded = b64_encode(buf);
        self.tty().flags |= tf::NOBLOCK;
        self.putcode_ss(TermCode::Ms, flags, &encoded);
    }
}

/// A screen's cursor as tty_update_cursor reads it.
#[derive(Clone, Copy, Debug)]
pub struct ScreenCursor {
    pub ccolour: i32,
    pub default_ccolour: i32,
    pub cstyle: CursorStyle,
    pub default_cstyle: CursorStyle,
    pub default_mode: i32,
}

impl ScreenCursor {
    pub fn of(s: &Screen) -> ScreenCursor {
        ScreenCursor {
            ccolour: s.ccolour,
            default_ccolour: s.default_ccolour,
            cstyle: cursor_style(s.cstyle),
            default_cstyle: cursor_style(s.default_cstyle),
            default_mode: s.default_mode as i32,
        }
    }
}

/// A screen's cursor style number as the model's (enum screen_cursor_style).
pub fn cursor_style(n: i32) -> CursorStyle {
    match n {
        1 => CursorStyle::Block,
        2 => CursorStyle::Underline,
        3 => CursorStyle::Bar,
        _ => CursorStyle::Default,
    }
}

/// colour_split_rgb.
pub fn split_rgb(c: i32) -> (u8, u8, u8) {
    (
        ((c >> 16) & 0xff) as u8,
        ((c >> 8) & 0xff) as u8,
        (c & 0xff) as u8,
    )
}

/// Base64 as b64_ntop writes it.
pub fn b64_encode(src: &[u8]) -> String {
    const ALPHABET: &[u8] = b"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    let mut out = String::with_capacity(4 * src.len().div_ceil(3));
    for chunk in src.chunks(3) {
        let b = [
            chunk[0],
            *chunk.get(1).unwrap_or(&0),
            *chunk.get(2).unwrap_or(&0),
        ];
        let n = (b[0] as u32) << 16 | (b[1] as u32) << 8 | b[2] as u32;
        out.push(ALPHABET[(n >> 18) as usize & 63] as char);
        out.push(ALPHABET[(n >> 12) as usize & 63] as char);
        out.push(if chunk.len() > 1 {
            ALPHABET[(n >> 6) as usize & 63] as char
        } else {
            '='
        });
        out.push(if chunk.len() > 2 {
            ALPHABET[n as usize & 63] as char
        } else {
            '='
        });
    }
    out
}
