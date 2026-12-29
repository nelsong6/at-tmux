//! Drawing a line of a screen to a terminal (tty-draw.c): runs of like cells written together,
//! blank runs cleared with the cheapest code the terminal has, line sizes kept, hidden text and
//! placeholders drawn blank.

use super::cmd::Src;
use super::flags as tf;
use super::out::{ScreenCursor, T, UNKNOWN};
use crate::draw::TermCode;
use crate::screen::colour::{attr, Palette};
use crate::screen::grid::{flag, line_flag, Cell, DEFAULT_CELL};
use crate::screen::Hyperlinks;

fn log_debug(text: &str) {
    ordos_platform::debug(text);
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum State {
    First,
    Flush,
    New1,
    New2,
    Empty,
    Same,
    Pad,
    Done,
}

impl<'a> T<'a> {
    /// Clears part of a line while drawing it (tty_draw_line_clear).
    fn draw_line_clear(
        &mut self,
        px: u32,
        py: u32,
        nx: u32,
        defaults: &Cell,
        bg: u32,
        wrapped: bool,
    ) {
        if nx == 0 {
            return;
        }
        // A window clears a rectangle in the pen's background.
        if self.cells() {
            super::draw(self.core, self.c, |be, dt| be.clear(dt, px, py, nx, 1));
            return;
        }

        let mut lsx = self.tty_ref().sx;
        if super::get_line_size(self.tty_ref(), py) > 0 {
            lsx /= 2;
        }

        // Genuine BCE: escape sequences.
        if !wrapped && nx >= 10 && !self.fake_bce(defaults, bg) {
            if px + nx >= lsx && self.has(TermCode::El) {
                self.cursor(px, py);
                self.putcode(TermCode::El);
                return;
            }
            if px == 0 && self.has(TermCode::El1) {
                self.cursor(px + nx - 1, py);
                self.putcode(TermCode::El1);
                return;
            }
            if self.has(TermCode::Ech) {
                self.cursor(px, py);
                self.putcode_i(TermCode::Ech, nx as i32);
                return;
            }
        }

        // Spaces.
        if px != 0 || !wrapped {
            self.cursor(px, py);
        }
        if nx == 1 {
            self.putc(b' ');
        } else if nx == 2 {
            self.putn(b"  ", 2);
        } else {
            self.repeat_space(nx);
        }
    }

    /// Draws cells px..px+nx of screen line py at atx,aty on the terminal (tty_draw_line).
    #[allow(clippy::too_many_arguments)]
    pub fn draw_line(
        &mut self,
        s: Src<'_>,
        px: u32,
        py: u32,
        nx: u32,
        atx: u32,
        aty: u32,
        defaults: &Cell,
        palette: Option<&Palette>,
    ) {
        let (mut px, mut nx, mut atx) = (px, nx, atx);
        log_debug(&format!(
            "tty_draw_line: px={} py={} nx={} atx={} aty={}",
            px, py, nx, atx, aty
        ));

        // Nothing past the end of the terminal (TMUX-250: a whole line passes UINT_MAX).
        let tsx = self.tty_ref().sx;
        if atx >= tsx {
            return;
        }
        if nx > tsx - atx {
            nx = tsx - atx;
        }
        if nx == 0 {
            return;
        }

        let Some((ssx, line_size, cellsize, prev_wrapped, hl, cursor)) =
            s.get(self.core).map(|sc| {
                let gd = &sc.grid;
                let gl = gd.get_line(gd.hsize + py);
                let prev =
                    py != 0 && gd.get_line(gd.hsize + py - 1).flags & line_flag::WRAPPED != 0;
                (
                    sc.size_x(),
                    gl.flags & line_flag::SIZE,
                    gl.cellsize(),
                    prev,
                    sc.hyperlinks.as_ref().map(|h| h.share()),
                    ScreenCursor::of(sc),
                )
            })
        else {
            return;
        };
        let hl: Option<Hyperlinks> = hl;

        // A line across the whole row gives the row its size; anything else needs it normal.
        if atx == px && ssx == tsx {
            if px == 0 && nx >= tsx {
                self.set_line_size(aty, line_size);
            }
        } else if super::get_line_size(self.tty_ref(), aty) != 0 {
            self.set_line_size(aty, 0);
        }
        if super::get_line_size(self.tty_ref(), aty) > 0 {
            let lsx = tsx / 2;
            if atx >= lsx {
                return;
            }
            if nx > lsx - atx {
                nx = lsx - atx;
            }
        }

        // Clamp to cellsize, not cellused: background cells may follow (BCE).
        let mut ex;
        if ssx > cellsize {
            ex = cellsize;
        } else {
            ex = ssx;
            if px > ex {
                return;
            }
            if px + nx > ex {
                nx = ex - px;
            }
        }
        if ex < nx {
            ex = nx;
        }
        log_debug(&format!(
            "tty_draw_line: drawing {}-{},{} (end {}) at {},{}; defaults: fg={}, bg={}",
            px,
            px + nx,
            py,
            ex,
            atx,
            aty,
            defaults.fg,
            defaults.bg
        ));

        let cell_at = |t: &T<'_>, x: u32| -> Cell {
            s.get(t.core)
                .map_or(DEFAULT_CELL, |sc| sc.grid.view_get_cell(x, py))
        };
        let select = |t: &T<'_>, gc: &Cell| -> Option<Cell> {
            s.get(t.core).and_then(|sc| sc.select_cell(gc))
        };

        // Padding at the start: a wide character was cut. Clear it.
        let mut cx = 0;
        for i in px..px + nx {
            if cell_at(self, i).flags & flag::PADDING == 0 {
                break;
            }
            cx += 1;
        }
        if cx != 0 {
            // The previous cell's background.
            let mut i = px + 1;
            let mut gc = DEFAULT_CELL;
            while i > 0 {
                gc = cell_at(self, i - 1);
                if gc.flags & flag::PADDING == 0 {
                    break;
                }
                i -= 1;
            }
            let bg = if i == 0 {
                defaults.bg
            } else if gc.flags & flag::SELECTED != 0 {
                select(self, &gc).map_or(gc.bg, |n| n.bg)
            } else {
                gc.bg
            };
            // The C sets the attributes from its last cell, not yet set here: the default.
            self.attributes(&DEFAULT_CELL, defaults, palette, hl.as_ref());
            log_debug(&format!("tty_draw_line: clearing {} padding cells", cx));
            self.draw_line_clear(atx, aty, cx, defaults, bg as u32, false);
            if cx == nx {
                return;
            }
            atx += cx;
            px += cx;
            nx -= cx;
            ex -= cx;
        }

        // Did the previous line wrap on to this one? Not on Windows, whose console wraps a
        // row itself (TMUX: win32-wrap.sh).
        let mut wrapped = false;
        if !cfg!(windows) {
            let t = self.tty_ref();
            if py != 0 && atx == 0 && t.cx != UNKNOWN && t.cx >= t.sx && nx == t.sx && prev_wrapped
            {
                wrapped = true;
            }
        }

        // Cursor off while drawing, region and margins reset.
        let saved = self.flags() & tf::NOCURSOR;
        self.tty().flags |= tf::NOCURSOR;
        let m = self.tty_ref().mode;
        self.update_mode(m, Some(&cursor));
        self.region_off();
        self.margin_off();

        let mut last = DEFAULT_CELL;
        last.bg = defaults.bg;
        self.default_attributes(defaults, palette, 8, hl.as_ref());

        let hidden = s.hidden_text(self.core, py);

        let mut buf: Vec<u8> = Vec::with_capacity(1000);
        let mut cells: Vec<(usize, u8)> = Vec::new(); // where each cell ends and its width
        let mut width = 0u32;
        let mut last_i = 0u32;
        let mut i = 0u32;
        let mut current = State::First;
        loop {
            let mut empty = 0u32;
            #[allow(clippy::needless_late_init)]
            let next;
            let mut gcp = DEFAULT_CELL;
            if i == nx {
                next = State::Done;
            } else {
                let mut gc = cell_at(self, px + i);
                if let Some((hsx, hex)) = hidden {
                    if px + i >= hsx && px + i < hex {
                        gc = DEFAULT_CELL;
                    }
                }
                // A placeholder is blank; its image cell goes over it.
                if crate::screen::image::placeholder::placeholder_cell(&gc).is_some() {
                    gc = crate::screen::image::placeholder::placeholder_blank(&gc);
                }
                gcp = self.check_codeset(&gc);
                if gcp.flags & flag::SELECTED != 0 {
                    if let Some(n) = select(self, &gcp) {
                        gcp = n;
                    }
                }

                // The empty width.
                empty = if i >= ex {
                    1
                } else if gcp.data.width as u32 > nx - i {
                    nx - i
                } else if gcp.bg != last.bg {
                    0
                } else {
                    get_empty(&gcp, nx - i)
                };

                next = if empty != 0 {
                    State::Empty
                } else if current == State::First {
                    State::Same
                } else if gcp.flags & flag::PADDING != 0 {
                    State::Pad
                } else if gcp.looks_equal(&last) {
                    if gcp.data.size as usize > 1000 - buf.len() {
                        State::Flush
                    } else {
                        State::Same
                    }
                } else if current == State::New1 {
                    State::New2
                } else {
                    State::New1
                };
            }
            if ordos_platform::log_level() != 0 {
                log_debug(&format!(
                    "tty_draw_line: cell {} empty {}, bg {}; state: current {:?}, next {:?}",
                    px + i,
                    empty,
                    gcp.bg,
                    current,
                    next
                ));
            }

            // A change of state flushes what was collected.
            if next != current {
                if current == State::Empty {
                    self.attributes(&last, defaults, palette, hl.as_ref());
                    self.draw_line_clear(
                        atx + last_i,
                        aty,
                        i - last_i,
                        defaults,
                        last.bg as u32,
                        wrapped,
                    );
                    wrapped = false;
                } else if next != State::Same && !buf.is_empty() {
                    self.attributes(&last, defaults, palette, hl.as_ref());
                    if atx + i - width != 0 || !wrapped {
                        self.cursor(atx + i - width, aty);
                    }
                    if self.cells() {
                        let mut start = 0;
                        for &(end, w) in &cells {
                            self.putn(&buf[start..end], w as u32);
                            start = end;
                        }
                    } else if last.attr & attr::CHARSET == 0 {
                        let data = std::mem::take(&mut buf);
                        self.putn(&data, width);
                    } else {
                        let data = std::mem::take(&mut buf);
                        for &b in &data {
                            self.putc(b);
                        }
                    }
                    buf.clear();
                    width = 0;
                    cells.clear();
                    wrapped = false;
                }
                last_i = i;
            }

            // The cell, if neither empty nor padding.
            if next != State::Empty && next != State::Pad && next != State::Done {
                buf.extend_from_slice(gcp.data.bytes());
                cells.push((buf.len(), gcp.data.width));
                width += gcp.data.width as u32;
            }

            if next == State::Done {
                break;
            }
            current = next;
            last = gcp;
            if empty != 0 {
                i += empty;
            } else {
                i += gcp.data.width as u32;
            }
        }

        let t = self.tty();
        t.flags = (t.flags & !tf::NOCURSOR) | saved;
        let m = self.tty_ref().mode;
        self.update_mode(m, Some(&cursor));
    }
}

/// How many cells from here are empty (tty_draw_line_get_empty).
fn get_empty(gc: &Cell, nx: u32) -> u32 {
    if gc.data.width != 1 && gc.data.width as u32 > nx {
        nx
    } else if gc.attr == 0 && gc.link == 0 {
        if gc.flags & flag::CLEARED != 0 {
            1
        } else if gc.flags & flag::TAB != 0 {
            gc.data.width as u32
        } else if gc.data.size == 1 && gc.data.data[0] == b' ' {
            1
        } else {
            0
        }
    } else {
        0
    }
}
