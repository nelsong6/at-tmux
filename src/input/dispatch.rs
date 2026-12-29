//! C0 controls, ESC and CSI sequences (input_c0_dispatch, input_esc_dispatch,
//! input_csi_dispatch and its helpers for modes, window operations and SGR).

use super::{InputParser, Param, Target, INPUT_DISCARD, INPUT_LAST};
use crate::objects::pane::{Theme, PANE_REDRAW, PANE_THEMECHANGED};
use crate::screen::colour::{attr, join_rgb, COLOUR_FLAG_256};
use crate::screen::grid::{line_flag, DEFAULT_CELL};
use crate::screen::{
    mode, SCREEN_CURSOR_BAR, SCREEN_CURSOR_BLOCK, SCREEN_CURSOR_DEFAULT, SCREEN_CURSOR_UNDERLINE,
    SIXEL_COLOUR_REGISTERS,
};

/// The ESC sequences tmux knows (input_esc_table), by final byte and intermediates.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum Esc {
    Decaln,
    DecdhlBottom,
    DecdhlTop,
    Decdwl,
    Deckpam,
    Deckpnm,
    Decrc,
    Decsc,
    Decswl,
    Hts,
    Ind,
    Nel,
    Ri,
    Ris,
    Scsg0Off,
    Scsg0On,
    Scsg1Off,
    Scsg1On,
    St,
}

fn esc_lookup(ch: u8, interm: &[u8]) -> Option<Esc> {
    Some(match (ch, interm) {
        (b'0', b"(") => Esc::Scsg0On,
        (b'0', b")") => Esc::Scsg1On,
        (b'3', b"#") => Esc::DecdhlTop,
        (b'4', b"#") => Esc::DecdhlBottom,
        (b'5', b"#") => Esc::Decswl,
        (b'6', b"#") => Esc::Decdwl,
        (b'7', b"") => Esc::Decsc,
        (b'8', b"") => Esc::Decrc,
        (b'8', b"#") => Esc::Decaln,
        (b'=', b"") => Esc::Deckpam,
        (b'>', b"") => Esc::Deckpnm,
        (b'B', b"(") => Esc::Scsg0Off,
        (b'B', b")") => Esc::Scsg1Off,
        (b'D', b"") => Esc::Ind,
        (b'E', b"") => Esc::Nel,
        (b'H', b"") => Esc::Hts,
        (b'M', b"") => Esc::Ri,
        (b'\\', b"") => Esc::St,
        (b'c', b"") => Esc::Ris,
        _ => return None,
    })
}

/// The CSI sequences tmux knows (input_csi_table).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum Csi {
    Cbt,
    Cnl,
    Cpl,
    Cub,
    Cud,
    Cuf,
    Cup,
    Cuu,
    Da,
    DaTwo,
    Dch,
    Decscusr,
    Decstbm,
    Dl,
    Dsr,
    DsrPrivate,
    Ech,
    Ed,
    El,
    Hpa,
    Ich,
    Il,
    Modoff,
    Modset,
    QueryPrivate,
    Rcp,
    Rep,
    Rm,
    RmPrivate,
    Scp,
    Sd,
    Sgr,
    Sm,
    SmGraphics,
    SmPrivate,
    Su,
    Tbc,
    Vpa,
    Winops,
    Xda,
}

fn csi_lookup(ch: u8, interm: &[u8]) -> Option<Csi> {
    Some(match (ch, interm) {
        (b'@', b"") => Csi::Ich,
        (b'A', b"") => Csi::Cuu,
        (b'B', b"") => Csi::Cud,
        (b'C', b"") => Csi::Cuf,
        (b'D', b"") => Csi::Cub,
        (b'E', b"") => Csi::Cnl,
        (b'F', b"") => Csi::Cpl,
        (b'G', b"") => Csi::Hpa,
        (b'H', b"") => Csi::Cup,
        (b'J', b"") => Csi::Ed,
        (b'K', b"") => Csi::El,
        (b'L', b"") => Csi::Il,
        (b'M', b"") => Csi::Dl,
        (b'P', b"") => Csi::Dch,
        (b'S', b"") => Csi::Su,
        (b'S', b"?") => Csi::SmGraphics,
        (b'T', b"") => Csi::Sd,
        (b'X', b"") => Csi::Ech,
        (b'Z', b"") => Csi::Cbt,
        (b'`', b"") => Csi::Hpa,
        (b'b', b"") => Csi::Rep,
        (b'c', b"") => Csi::Da,
        (b'c', b">") => Csi::DaTwo,
        (b'd', b"") => Csi::Vpa,
        (b'f', b"") => Csi::Cup,
        (b'g', b"") => Csi::Tbc,
        (b'h', b"") => Csi::Sm,
        (b'h', b"?") => Csi::SmPrivate,
        (b'l', b"") => Csi::Rm,
        (b'l', b"?") => Csi::RmPrivate,
        (b'm', b"") => Csi::Sgr,
        (b'm', b">") => Csi::Modset,
        (b'n', b"") => Csi::Dsr,
        (b'n', b">") => Csi::Modoff,
        (b'n', b"?") => Csi::DsrPrivate,
        (b'p', b"?$") => Csi::QueryPrivate,
        (b'q', b" ") => Csi::Decscusr,
        (b'q', b">") => Csi::Xda,
        (b'r', b"") => Csi::Decstbm,
        (b's', b"") => Csi::Scp,
        (b't', b"") => Csi::Winops,
        (b'u', b"") => Csi::Rcp,
        _ => return None,
    })
}

impl InputParser {
    /// input_c0_dispatch.
    pub(super) fn c0_dispatch(&mut self, t: &mut dyn Target) {
        self.stop_utf8(t);

        match self.ch {
            0x07 => {
                if t.is_pane() {
                    t.bell();
                }
            }
            0x08 => t.backspace(),
            0x09 => self.tab(t),
            0x0a..=0x0c => {
                t.linefeed(false, self.cell.cell.bg);
                if t.mode() & mode::CRLF != 0 {
                    t.carriage_return();
                }
            }
            0x0d => t.carriage_return(),
            0x0e => self.cell.set = 1,
            0x0f => self.cell.set = 0,
            _ => {}
        }
        self.flags &= !INPUT_LAST;
    }

    /// HT: to the next tab stop, or the last column if none, never past the end of the line.
    /// Over blanks alike it writes one tab cell, so a copy gets the tab back.
    fn tab(&mut self, t: &mut dyn Target) {
        let sx = t.size_x();
        let mut cx = t.cx();
        if cx >= sx.wrapping_sub(1) {
            return;
        }
        let last = sx.wrapping_sub(1);
        let line = t.cy() + t.hsize();
        let first = t.cell_at(cx, line);
        let mut has_content = false;
        loop {
            if !has_content {
                let gc = t.cell_at(cx, line);
                if gc.data.size != 1 || gc.data.data[0] != b' ' || !gc.looks_equal(&first) {
                    has_content = true;
                }
            }
            cx += 1;
            if t.tab_is_set(cx) {
                break;
            }
            if cx >= last {
                break;
            }
        }

        let width = cx - t.cx();
        // A tab cell holds at most UTF8_SIZE columns of spaces.
        if has_content || width as usize > crate::screen::utf8::UTF8_SIZE {
            t.set_cx(cx);
        } else {
            let mut gc = t.cell_at(t.cx(), line);
            gc.set_tab(width);
            t.collect_add(&gc);
        }
    }

    /// input_esc_dispatch.
    pub(super) fn esc_dispatch(&mut self, t: &mut dyn Target) {
        if self.flags & INPUT_DISCARD != 0 {
            return;
        }
        let Some(entry) = esc_lookup(self.ch, &self.interm) else {
            return;
        };

        match entry {
            Esc::Ris => {
                t.palette_clear();
                self.reset_cell();
                t.reset();
                t.full_redraw();
            }
            Esc::Ind => t.linefeed(false, self.cell.cell.bg),
            Esc::Nel => {
                t.carriage_return();
                t.linefeed(false, self.cell.cell.bg);
            }
            Esc::Hts => {
                if t.cx() < t.size_x() {
                    t.tab_set(t.cx());
                }
            }
            Esc::Ri => t.reverse_index(self.cell.cell.bg),
            Esc::Deckpam => t.mode_set(mode::KKEYPAD),
            Esc::Deckpnm => t.mode_clear(mode::KKEYPAD),
            Esc::Decsc => self.save_state(t),
            Esc::Decrc => self.restore_state(t),
            Esc::Decaln => t.alignment_test(),
            Esc::DecdhlTop => t.line_size(line_flag::DOUBLE_TOP as u32),
            Esc::DecdhlBottom => t.line_size(line_flag::DOUBLE_BOTTOM as u32),
            Esc::Decswl => t.line_size(0),
            Esc::Decdwl => t.line_size(line_flag::DOUBLE_WIDTH as u32),
            Esc::Scsg0On => self.cell.g0set = 1,
            Esc::Scsg0Off => self.cell.g0set = 0,
            Esc::Scsg1On => self.cell.g1set = 1,
            Esc::Scsg1Off => self.cell.g1set = 0,
            // ST ends an OSC, but the state change already did.
            Esc::St => {}
        }
        self.flags &= !INPUT_LAST;
    }

    /// input_csi_dispatch.
    pub(super) fn csi_dispatch(&mut self, t: &mut dyn Target) {
        if self.flags & INPUT_DISCARD != 0 {
            return;
        }
        if self.split().is_err() {
            return;
        }
        let Some(entry) = csi_lookup(self.ch, &self.interm) else {
            return;
        };
        let bg = self.cell.cell.bg;

        match entry {
            Csi::Cbt => {
                // The previous tab stop, n times.
                let mut cx = t.cx();
                let sx = t.size_x();
                if cx > sx.wrapping_sub(1) {
                    cx = sx.wrapping_sub(1);
                }
                let mut n = self.get(0, 1, 1);
                if n != -1 {
                    while cx > 0 && n > 0 {
                        n -= 1;
                        loop {
                            cx -= 1;
                            if cx == 0 || t.tab_is_set(cx) {
                                break;
                            }
                        }
                    }
                    t.set_cx(cx);
                }
            }
            Csi::Cub => self.with_count(|n| t.cursor_left(n)),
            Csi::Cud => self.with_count(|n| t.cursor_down(n)),
            Csi::Cuf => self.with_count(|n| t.cursor_right(n)),
            Csi::Cup => {
                let n = self.get(0, 1, 1);
                let m = self.get(1, 1, 1);
                if n != -1 && m != -1 {
                    t.cursor_move(m - 1, n - 1, true);
                }
            }
            Csi::Modset => {
                if self.get(0, 0, 0) == 4 {
                    let m = self.get(1, 0, 0);
                    // The program's extended key mode, unless extended-keys is off.
                    let ek = t.global_option("extended-keys");
                    if ek != 0 {
                        t.mode_clear(mode::EXTENDED_KEY_MODES);
                        if m == 2 {
                            t.mode_set(mode::KEYS_EXTENDED_2);
                        } else if m == 1 || ek == 2 {
                            t.mode_set(mode::KEYS_EXTENDED);
                        }
                    }
                }
            }
            Csi::Modoff => {
                if self.get(0, 0, 0) == 4 {
                    // Off, unless extended-keys always holds mode 1.
                    t.mode_clear(mode::KEYS_EXTENDED | mode::KEYS_EXTENDED_2);
                    if t.global_option("extended-keys") == 2 {
                        t.mode_set(mode::KEYS_EXTENDED);
                    }
                }
            }
            Csi::Winops => self.csi_winops(t),
            Csi::Cuu => self.with_count(|n| t.cursor_up(n)),
            Csi::Cnl => self.with_count(|n| {
                t.carriage_return();
                t.cursor_down(n);
            }),
            Csi::Cpl => self.with_count(|n| {
                t.carriage_return();
                t.cursor_up(n);
            }),
            Csi::Da => {
                if self.get(0, 0, 0) == 0 {
                    self.reply(t, true, b"\x1b[?1;2;4c");
                }
            }
            Csi::DaTwo => {
                if self.get(0, 0, 0) == 0 {
                    self.reply(t, true, b"\x1b[>84;0;0c");
                }
            }
            Csi::Ech => self.with_count(|n| t.clear_character(n, bg)),
            Csi::Dch => self.with_count(|n| t.delete_character(n, bg)),
            Csi::Decstbm => {
                let n = self.get(0, 1, 1);
                let m = self.get(1, 1, t.size_y() as i32);
                if n != -1 && m != -1 {
                    t.scroll_region((n - 1) as u32, (m - 1) as u32);
                }
            }
            Csi::Dl => self.with_count(|n| t.delete_line(n, bg)),
            Csi::DsrPrivate => {
                if self.get(0, 0, 0) == 996 {
                    self.report_current_theme(t);
                }
            }
            Csi::QueryPrivate => self.csi_query_private(t),
            Csi::Dsr => match self.get(0, 0, 0) {
                5 => self.reply(t, true, b"\x1b[0n"),
                6 => {
                    let text = format!("\x1b[{};{}R", t.cy() + 1, t.cx() + 1);
                    self.reply(t, true, text.as_bytes());
                }
                _ => {}
            },
            Csi::Ed => match self.get(0, 0, 0) {
                0 => t.clear_end_of_screen(bg),
                1 => t.clear_start_of_screen(bg),
                2 => t.clear_screen(bg),
                3 => {
                    // The Linux console's clearing of history (before locking the screen).
                    if self.get(1, 0, 0) == 0 {
                        t.clear_history();
                    }
                }
                _ => {}
            },
            Csi::El => match self.get(0, 0, 0) {
                0 => t.clear_end_of_line(bg),
                1 => t.clear_start_of_line(bg),
                2 => t.clear_line(bg),
                _ => {}
            },
            Csi::Hpa => {
                let n = self.get(0, 1, 1);
                if n != -1 {
                    t.cursor_move(n - 1, -1, true);
                }
            }
            Csi::Ich => self.with_count(|n| t.insert_character(n, bg)),
            Csi::Il => self.with_count(|n| t.insert_line(n, bg)),
            Csi::Rep => self.csi_rep(t),
            Csi::Rcp => self.restore_state(t),
            Csi::Rm => self.csi_rm(t),
            Csi::RmPrivate => self.csi_rm_private(t),
            Csi::Scp => self.save_state(t),
            Csi::Sgr => self.csi_sgr(),
            Csi::Sm => self.csi_sm(t),
            Csi::SmPrivate => self.csi_sm_private(t),
            Csi::SmGraphics => self.csi_sm_graphics(t),
            Csi::Su => self.with_count(|n| t.scroll_up(n, bg)),
            Csi::Sd => self.with_count(|n| t.scroll_down(n, bg)),
            Csi::Tbc => match self.get(0, 0, 0) {
                0 => {
                    if t.cx() < t.size_x() {
                        t.tab_clear(t.cx());
                    }
                }
                3 => t.tab_clear_all(),
                _ => {}
            },
            Csi::Vpa => {
                let n = self.get(0, 1, 1);
                if n != -1 {
                    t.cursor_move(-1, n - 1, true);
                }
            }
            Csi::Decscusr => {
                let n = self.get(0, 0, 0);
                if n != -1 {
                    t.set_cursor_style(n);
                    if n == 0 {
                        // Back to the default blinking.
                        t.mode_clear(mode::CURSOR_BLINKING_SET);
                    }
                }
            }
            Csi::Xda => {
                if self.get(0, 0, 0) == 0 {
                    let text = format!("\x1bP>|ordos {}\x1b\\", t.version());
                    self.reply(t, true, text.as_bytes());
                }
            }
        }
        self.flags &= !INPUT_LAST;
    }

    /// The count most CSI sequences take: the first parameter, 1 when missing, at least 1;
    /// nothing done for a sub-parameter string.
    fn with_count(&self, f: impl FnOnce(u32)) {
        let n = self.get(0, 1, 1);
        if n != -1 {
            f(n as u32);
        }
    }

    /// REP: the last character again, n times, to the end of the line at most.
    fn csi_rep(&mut self, t: &mut dyn Target) {
        let mut n = self.get(0, 1, 1);
        if n == -1 {
            return;
        }
        let m = t.size_x() as i64 - t.cx() as i64;
        if n as i64 > m {
            n = m as i32;
        }
        if self.flags & INPUT_LAST == 0 {
            return;
        }
        let set = if self.cell.set == 0 {
            self.cell.g0set
        } else {
            self.cell.g1set
        };
        if set == 1 {
            self.cell.cell.attr |= attr::CHARSET;
        } else {
            self.cell.cell.attr &= !attr::CHARSET;
        }
        self.cell.cell.data.copy_from(&self.last);
        for _ in 0..n.max(0) {
            t.collect_add(&self.cell.cell);
        }
    }

    /// DECRQM for the private modes tmux answers.
    fn csi_query_private(&mut self, t: &mut dyn Target) {
        let mode = t.mode();
        let text = match self.get(0, 0, 0) {
            12 => {
                // Cursor blink: 1 blinking, 2 steady.
                let n = if t.cursor_style() != SCREEN_CURSOR_DEFAULT
                    || mode & mode::CURSOR_BLINKING_SET != 0
                {
                    if mode & mode::CURSOR_BLINKING != 0 {
                        1
                    } else {
                        2
                    }
                } else {
                    let p = if t.is_pane() {
                        t.pane_option("cursor-style")
                    } else {
                        t.global_option("cursor-style")
                    };
                    // Blinking for 1, 3 and 5; steady for 0, 2, 4 and 6.
                    if p == 1 || p == 3 || p == 5 {
                        1
                    } else {
                        2
                    }
                };
                format!("\x1b[?12;{n}$y")
            }
            2004 => format!("\x1b[?2004;{}$y", on_off(mode & mode::BRACKETPASTE)),
            1004 => format!("\x1b[?1004;{}$y", on_off(mode & mode::FOCUSON)),
            1006 => format!("\x1b[?1006;{}$y", on_off(mode & mode::MOUSE_SGR)),
            2031 => "\x1b[?2031;2$y".to_string(),
            _ => return,
        };
        self.reply(t, true, text.as_bytes());
    }

    /// input_csi_dispatch_rm.
    fn csi_rm(&mut self, t: &mut dyn Target) {
        for i in 0..self.params.len() {
            match self.get(i, 0, -1) {
                4 => t.mode_clear(mode::INSERT),
                34 => t.mode_set(mode::CURSOR_VERY_VISIBLE),
                _ => {}
            }
        }
    }

    /// input_csi_dispatch_rm_private.
    fn csi_rm_private(&mut self, t: &mut dyn Target) {
        for i in 0..self.params.len() {
            match self.get(i, 0, -1) {
                1 => t.mode_clear(mode::KCURSOR),
                3 => {
                    t.cursor_move(0, 0, true);
                    t.clear_screen(self.cell.cell.bg);
                }
                6 => {
                    t.mode_clear(mode::ORIGIN);
                    t.cursor_move(0, 0, true);
                }
                7 => t.mode_clear(mode::WRAP),
                12 => {
                    t.mode_clear(mode::CURSOR_BLINKING);
                    t.mode_set(mode::CURSOR_BLINKING_SET);
                }
                25 => t.mode_clear(mode::CURSOR),
                1000..=1003 => t.mode_clear(mode::ALL_MOUSE_MODES),
                1004 => t.mode_clear(mode::FOCUSON),
                1005 => t.mode_clear(mode::MOUSE_UTF8),
                1006 => t.mode_clear(mode::MOUSE_SGR),
                47 | 1047 => t.alternate_off(&mut self.cell.cell, false),
                1049 => t.alternate_off(&mut self.cell.cell, true),
                2004 => t.mode_clear(mode::BRACKETPASTE),
                2031 => {
                    t.mode_clear(mode::THEME_UPDATES);
                    if t.is_pane() {
                        t.pane_flags_clear(PANE_THEMECHANGED);
                    }
                }
                2026 => {
                    t.stop_sync();
                    if t.is_pane() {
                        t.pane_flags_set(PANE_REDRAW);
                    }
                }
                _ => {}
            }
        }
    }

    /// input_csi_dispatch_sm.
    fn csi_sm(&mut self, t: &mut dyn Target) {
        for i in 0..self.params.len() {
            match self.get(i, 0, -1) {
                4 => t.mode_set(mode::INSERT),
                34 => t.mode_clear(mode::CURSOR_VERY_VISIBLE),
                _ => {}
            }
        }
    }

    /// input_csi_dispatch_sm_private.
    fn csi_sm_private(&mut self, t: &mut dyn Target) {
        let gc = self.cell.cell;
        for i in 0..self.params.len() {
            match self.get(i, 0, -1) {
                1 => t.mode_set(mode::KCURSOR),
                3 => {
                    t.cursor_move(0, 0, true);
                    t.clear_screen(self.cell.cell.bg);
                }
                6 => {
                    t.mode_set(mode::ORIGIN);
                    t.cursor_move(0, 0, true);
                }
                7 => t.mode_set(mode::WRAP),
                12 => {
                    t.mode_set(mode::CURSOR_BLINKING);
                    t.mode_set(mode::CURSOR_BLINKING_SET);
                }
                25 => t.mode_set(mode::CURSOR),
                1000 => {
                    t.mode_clear(mode::ALL_MOUSE_MODES);
                    t.mode_set(mode::MOUSE_STANDARD);
                }
                1002 => {
                    t.mode_clear(mode::ALL_MOUSE_MODES);
                    t.mode_set(mode::MOUSE_BUTTON);
                }
                1003 => {
                    t.mode_clear(mode::ALL_MOUSE_MODES);
                    t.mode_set(mode::MOUSE_ALL);
                }
                1004 => t.mode_set(mode::FOCUSON),
                1005 => t.mode_set(mode::MOUSE_UTF8),
                1006 => t.mode_set(mode::MOUSE_SGR),
                47 | 1047 => t.alternate_on(&gc, false),
                1049 => t.alternate_on(&gc, true),
                2004 => t.mode_set(mode::BRACKETPASTE),
                2031 => {
                    t.mode_set(mode::THEME_UPDATES);
                    if t.is_pane() {
                        let theme = t.theme();
                        t.set_last_theme(theme);
                        t.pane_flags_clear(PANE_THEMECHANGED);
                    }
                }
                2026 => t.start_sync(),
                _ => {}
            }
        }
    }

    /// XTSMGRAPHICS: the sixel colour registers, or "failure" for anything else asked.
    fn csi_sm_graphics(&mut self, t: &mut dyn Target) {
        if self.params.len() > 3 {
            return;
        }
        let n = self.get(0, 0, 0);
        let m = self.get(1, 0, 0);
        let o = self.get(2, 0, 0);
        let text = if n == 1 && (m == 1 || m == 2 || m == 4) {
            format!("\x1b[?{n};0;{SIXEL_COLOUR_REGISTERS}S")
        } else {
            format!("\x1b[?{n};3;{o}S")
        };
        self.reply(t, true, text.as_bytes());
    }

    /// input_csi_dispatch_winops: sizes answered, titles pushed and popped, the rest read
    /// past.
    fn csi_winops(&mut self, t: &mut dyn Target) {
        let x = t.size_x();
        let y = t.size_y();
        let pane = t.is_pane();
        let (xpixel, ypixel) = if pane { t.pixel_size() } else { (0, 0) };

        let mut m = 0;
        loop {
            let n = self.get(m, 0, -1);
            if n == -1 {
                break;
            }
            match n {
                1 | 2 | 5 | 6 | 7 | 11 | 13 | 20 | 21 | 24 => {}
                3 | 4 | 8 => {
                    m += 1;
                    if self.get(m, 0, -1) == -1 {
                        return;
                    }
                    m += 1;
                    if self.get(m, 0, -1) == -1 {
                        return;
                    }
                }
                9 | 10 => {
                    m += 1;
                    if self.get(m, 0, -1) == -1 {
                        return;
                    }
                }
                14 => {
                    if pane {
                        let text = format!(
                            "\x1b[4;{};{}t",
                            y.wrapping_mul(ypixel),
                            x.wrapping_mul(xpixel)
                        );
                        self.reply(t, true, text.as_bytes());
                    }
                }
                15 => {
                    if pane {
                        let text = format!(
                            "\x1b[5;{};{}t",
                            y.wrapping_mul(ypixel),
                            x.wrapping_mul(xpixel)
                        );
                        self.reply(t, true, text.as_bytes());
                    }
                }
                16 => {
                    if pane {
                        let text = format!("\x1b[6;{ypixel};{xpixel}t");
                        self.reply(t, true, text.as_bytes());
                    }
                }
                18 => {
                    let text = format!("\x1b[8;{y};{x}t");
                    self.reply(t, true, text.as_bytes());
                }
                19 => {
                    let text = format!("\x1b[9;{y};{x}t");
                    self.reply(t, true, text.as_bytes());
                }
                22 => {
                    m += 1;
                    match self.get(m, 0, -1) {
                        -1 => return,
                        0 | 2 => t.push_title(),
                        _ => {}
                    }
                }
                23 => {
                    m += 1;
                    match self.get(m, 0, -1) {
                        -1 => return,
                        0 | 2 => {
                            t.pop_title();
                            if pane {
                                t.title_changed();
                            }
                        }
                        _ => {}
                    }
                }
                _ => {}
            }
            m += 1;
        }
    }

    /// input_csi_dispatch_sgr_256_do: always takes the colour's parameter.
    fn sgr_256(&mut self, fgbg: i32, c: i32) {
        let gc = &mut self.cell.cell;
        if c == -1 || c > 255 {
            if fgbg == 38 {
                gc.fg = 8;
            } else if fgbg == 48 {
                gc.bg = 8;
            }
        } else if fgbg == 38 {
            gc.fg = c | COLOUR_FLAG_256;
        } else if fgbg == 48 {
            gc.bg = c | COLOUR_FLAG_256;
        } else if fgbg == 58 {
            gc.us = c | COLOUR_FLAG_256;
        }
    }

    /// input_csi_dispatch_sgr_rgb_do: false, and nothing set, unless all three are 0-255.
    fn sgr_rgb(&mut self, fgbg: i32, r: i32, g: i32, b: i32) -> bool {
        let ok = |v: i32| (0..=255).contains(&v);
        if !ok(r) || !ok(g) || !ok(b) {
            return false;
        }
        let c = join_rgb(r as u8, g as u8, b as u8);
        let gc = &mut self.cell.cell;
        match fgbg {
            38 => gc.fg = c,
            48 => gc.bg = c,
            58 => gc.us = c,
            _ => {}
        }
        true
    }

    /// input_csi_dispatch_sgr_colon: an SGR parameter with sub-parameters (4:3, 38:2::r:g:b).
    fn sgr_colon(&mut self, s: &str) {
        let mut p = [-1i32; 8];
        let mut n = 0usize;
        for out in s.split(':') {
            if !out.is_empty() {
                let v = super::strtonum(out);
                p[n] = v.unwrap_or(0);
                n += 1;
                if v.is_none() || n == p.len() {
                    return;
                }
            } else {
                n += 1;
                if n == p.len() {
                    return;
                }
            }
        }

        if n == 0 {
            return;
        }
        let gc = &mut self.cell.cell;
        if p[0] == 4 {
            if n != 2 {
                return;
            }
            let style = match p[1] {
                0 => 0,
                1 => attr::UNDERSCORE,
                2 => attr::UNDERSCORE_2,
                3 => attr::UNDERSCORE_3,
                4 => attr::UNDERSCORE_4,
                5 => attr::UNDERSCORE_5,
                _ => return,
            };
            gc.attr &= !attr::ALL_UNDERSCORE;
            gc.attr |= style;
            return;
        }
        if n < 2 || (p[0] != 38 && p[0] != 48 && p[0] != 58) {
            return;
        }
        match p[1] {
            2 => {
                if n < 3 {
                    return;
                }
                let i = if n == 5 { 2 } else { 3 };
                if n < i + 3 {
                    return;
                }
                self.sgr_rgb(p[0], p[i], p[i + 1], p[i + 2]);
            }
            5 => {
                if n < 3 {
                    return;
                }
                self.sgr_256(p[0], p[2]);
            }
            _ => {}
        }
    }

    /// input_csi_dispatch_sgr.
    fn csi_sgr(&mut self) {
        if self.params.is_empty() {
            self.cell.cell = DEFAULT_CELL;
            return;
        }

        let mut i = 0;
        while i < self.params.len() {
            if let Param::String(s) = &self.params[i] {
                let s = s.clone();
                self.sgr_colon(&s);
                i += 1;
                continue;
            }
            let n = self.get(i, 0, 0);
            if n == -1 {
                i += 1;
                continue;
            }

            if n == 38 || n == 48 || n == 58 {
                i += 1;
                match self.get(i, 0, -1) {
                    2 => {
                        let r = self.get(i + 1, 0, -1);
                        let g = self.get(i + 2, 0, -1);
                        let b = self.get(i + 3, 0, -1);
                        if self.sgr_rgb(n, r, g, b) {
                            i += 3;
                        }
                    }
                    5 => {
                        let c = self.get(i + 1, 0, -1);
                        self.sgr_256(n, c);
                        i += 1;
                    }
                    _ => {}
                }
                i += 1;
                continue;
            }

            let gc = &mut self.cell.cell;
            match n {
                0 => {
                    let link = gc.link;
                    *gc = DEFAULT_CELL;
                    gc.link = link;
                }
                1 => gc.attr |= attr::BRIGHT,
                2 => gc.attr |= attr::DIM,
                3 => gc.attr |= attr::ITALICS,
                4 => {
                    gc.attr &= !attr::ALL_UNDERSCORE;
                    gc.attr |= attr::UNDERSCORE;
                }
                5 | 6 => gc.attr |= attr::BLINK,
                7 => gc.attr |= attr::REVERSE,
                8 => gc.attr |= attr::HIDDEN,
                9 => gc.attr |= attr::STRIKETHROUGH,
                21 => {
                    gc.attr &= !attr::ALL_UNDERSCORE;
                    gc.attr |= attr::UNDERSCORE_2;
                }
                22 => gc.attr &= !(attr::BRIGHT | attr::DIM),
                23 => gc.attr &= !attr::ITALICS,
                24 => gc.attr &= !attr::ALL_UNDERSCORE,
                25 => gc.attr &= !attr::BLINK,
                27 => gc.attr &= !attr::REVERSE,
                28 => gc.attr &= !attr::HIDDEN,
                29 => gc.attr &= !attr::STRIKETHROUGH,
                30..=37 => gc.fg = n - 30,
                39 => gc.fg = 8,
                40..=47 => gc.bg = n - 40,
                49 => gc.bg = 8,
                53 => gc.attr |= attr::OVERLINE,
                55 => gc.attr &= !attr::OVERLINE,
                59 => gc.us = 8,
                90..=97 => gc.fg = n,
                100..=107 => gc.bg = n - 10,
                _ => {}
            }
            i += 1;
        }
    }

    /// input_report_current_theme: CSI ? 997 ; 1 (dark) or 2 (light) n.
    pub(super) fn report_current_theme(&mut self, t: &mut dyn Target) {
        if !t.is_pane() {
            return;
        }
        let theme = t.theme();
        t.set_last_theme(theme);
        t.pane_flags_clear(PANE_THEMECHANGED);
        match theme {
            Theme::Dark => self.reply(t, false, b"\x1b[?997;1n"),
            Theme::Light => self.reply(t, false, b"\x1b[?997;2n"),
            Theme::Unknown => {}
        }
    }
}

fn on_off(bit: u32) -> u32 {
    if bit != 0 {
        1
    } else {
        2
    }
}
