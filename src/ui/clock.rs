//! Clock mode (window-clock.c): a pane shows the time in large digits until a key is pressed,
//! drawn again as each second turns.

use super::timers;
use crate::format::time::{self, Tm};
use crate::ids::PaneId;
use crate::options::{self, Place};
use crate::screen::grid::{flag, DEFAULT_CELL};
use crate::screen::write::{OwnScreen, ScreenWrite};
use crate::screen::{mode, Screen};
use crate::Core;
use std::time::Duration;

/// The large characters, five by five (window_clock_table): 0-9, :, A, P, M.
const TABLE: [[[u8; 5]; 5]; 14] = [
    [
        [1, 1, 1, 1, 1],
        [1, 0, 0, 0, 1],
        [1, 0, 0, 0, 1],
        [1, 0, 0, 0, 1],
        [1, 1, 1, 1, 1],
    ],
    [
        [0, 0, 0, 0, 1],
        [0, 0, 0, 0, 1],
        [0, 0, 0, 0, 1],
        [0, 0, 0, 0, 1],
        [0, 0, 0, 0, 1],
    ],
    [
        [1, 1, 1, 1, 1],
        [0, 0, 0, 0, 1],
        [1, 1, 1, 1, 1],
        [1, 0, 0, 0, 0],
        [1, 1, 1, 1, 1],
    ],
    [
        [1, 1, 1, 1, 1],
        [0, 0, 0, 0, 1],
        [1, 1, 1, 1, 1],
        [0, 0, 0, 0, 1],
        [1, 1, 1, 1, 1],
    ],
    [
        [1, 0, 0, 0, 1],
        [1, 0, 0, 0, 1],
        [1, 1, 1, 1, 1],
        [0, 0, 0, 0, 1],
        [0, 0, 0, 0, 1],
    ],
    [
        [1, 1, 1, 1, 1],
        [1, 0, 0, 0, 0],
        [1, 1, 1, 1, 1],
        [0, 0, 0, 0, 1],
        [1, 1, 1, 1, 1],
    ],
    [
        [1, 1, 1, 1, 1],
        [1, 0, 0, 0, 0],
        [1, 1, 1, 1, 1],
        [1, 0, 0, 0, 1],
        [1, 1, 1, 1, 1],
    ],
    [
        [1, 1, 1, 1, 1],
        [0, 0, 0, 0, 1],
        [0, 0, 0, 0, 1],
        [0, 0, 0, 0, 1],
        [0, 0, 0, 0, 1],
    ],
    [
        [1, 1, 1, 1, 1],
        [1, 0, 0, 0, 1],
        [1, 1, 1, 1, 1],
        [1, 0, 0, 0, 1],
        [1, 1, 1, 1, 1],
    ],
    [
        [1, 1, 1, 1, 1],
        [1, 0, 0, 0, 1],
        [1, 1, 1, 1, 1],
        [0, 0, 0, 0, 1],
        [1, 1, 1, 1, 1],
    ],
    [
        [0, 0, 0, 0, 0],
        [0, 0, 1, 0, 0],
        [0, 0, 0, 0, 0],
        [0, 0, 1, 0, 0],
        [0, 0, 0, 0, 0],
    ],
    [
        [1, 1, 1, 1, 1],
        [1, 0, 0, 0, 1],
        [1, 1, 1, 1, 1],
        [1, 0, 0, 0, 1],
        [1, 0, 0, 0, 1],
    ],
    [
        [1, 1, 1, 1, 1],
        [1, 0, 0, 0, 1],
        [1, 1, 1, 1, 1],
        [1, 0, 0, 0, 0],
        [1, 0, 0, 0, 0],
    ],
    [
        [1, 0, 0, 0, 1],
        [1, 1, 0, 1, 1],
        [1, 0, 1, 0, 1],
        [1, 0, 0, 0, 1],
        [1, 0, 0, 0, 1],
    ],
];

/// The time as the clock shows it for `clock-mode-style` (0 and 2 twelve-hour, 2 and 3 with
/// seconds): the twelve-hour hour padded with a space, then AM or PM.
pub fn text(tm: &Tm, style: i64) -> String {
    if style == 0 || style == 2 {
        // %I, not %l: the Windows C runtime ended the process on %l.
        let mut tim = if style == 2 {
            time::strftime("%I:%M:%S ", tm)
        } else {
            time::strftime("%I:%M ", tm)
        };
        if tim.starts_with('0') {
            tim.replace_range(0..1, " ");
        }
        tim.push_str(if tm.hour >= 12 { "PM" } else { "AM" });
        tim
    } else if style == 3 {
        time::strftime("%H:%M:%S", tm)
    } else {
        time::strftime("%H:%M", tm)
    }
}

/// The large character a text character is, if any.
fn table_index(ch: u8) -> Option<usize> {
    match ch {
        b'0'..=b'9' => Some((ch - b'0') as usize),
        b':' => Some(10),
        b'A' => Some(11),
        b'P' => Some(12),
        b'M' => Some(13),
        _ => None,
    }
}

/// How the clock draws on a screen `sx` by `sy`: Ok with the cells to fill for the large
/// digits, or Err with where the small text goes (None if it doesn't fit either).
pub fn layout(sx: u32, sy: u32, tim: &str) -> Result<Vec<(u32, u32)>, Option<(u32, u32)>> {
    let len = tim.len() as u32;
    if sx < 6 * len || sy < 6 {
        if sx >= len && sy != 0 {
            return Err(Some(((sx / 2) - (len / 2), sy / 2)));
        }
        return Err(None);
    }
    let mut x = (sx / 2) - 3 * len;
    let y = (sy / 2) - 3;
    let mut cells = Vec::new();
    for ch in tim.bytes() {
        if let Some(idx) = table_index(ch) {
            for (j, row) in TABLE[idx].iter().enumerate() {
                for (i, on) in row.iter().enumerate() {
                    if *on != 0 {
                        cells.push((x + i as u32, y + j as u32));
                    }
                }
            }
        }
        x += 6;
    }
    Ok(cells)
}

/// A pane's clock (struct window_clock_mode_data).
pub struct Clock {
    pane: PaneId,
    screen: Screen,
    /// The time last drawn.
    tim: i64,
    /// `clock-mode-colour` and `clock-mode-style` as last read.
    colour: i32,
    style: i64,
}

/// Arms the timer for the start of the next second (window_clock_start_timer).
fn start_timer(core: &mut Core, wp: PaneId) {
    let nanos = std::time::SystemTime::now()
        .duration_since(std::time::UNIX_EPOCH)
        .map_or(0, |d| d.subsec_nanos());
    let delay = 1_000_000 - (nanos / 1000) as u64;
    let delay = if delay == 0 { 1_000_000 } else { delay };
    super::arm(core, timers::CLOCK, wp.0, Duration::from_micros(delay));
}

impl Clock {
    /// Puts a pane in clock mode (window_clock_init): the mode to push on its modes.
    pub fn start(core: &mut Core, wp: PaneId) -> Option<Box<dyn super::Mode>> {
        let p = core.panes.get(&wp)?;
        let (sx, sy) = (p.base.size_x(), p.base.size_y());
        let mut screen = Screen::new(sx, sy, 0);
        screen.mode &= !mode::CURSOR;
        let mut clock = Clock {
            pane: wp,
            screen,
            tim: time::now(),
            colour: 0,
            style: 0,
        };
        start_timer(core, wp);
        clock.read_options(core);
        clock.draw();
        Some(Box::new(clock))
    }

    fn read_options(&mut self, core: &Core) {
        let Some(tab) = core.panes.get(&self.pane).map(|p| p.tab) else {
            return;
        };
        self.colour = options::get_number(core, Place::Tab(tab), "clock-mode-colour") as i32;
        self.style = options::get_number(core, Place::Tab(tab), "clock-mode-style");
    }

    /// Draws the time (window_clock_draw_screen).
    fn draw(&mut self) {
        let tm = time::localtime(time::now());
        let tim = text(&tm, self.style);
        let (sx, sy) = (self.screen.size_x(), self.screen.size_y());
        let mut gc = DEFAULT_CELL;
        gc.flags |= flag::NOPALETTE;
        let colour = self.colour;
        ScreenWrite::with(&mut OwnScreen(&mut self.screen), |w, h| {
            w.clear_screen(h, 8);
            match layout(sx, sy, &tim) {
                Err(None) => {}
                Err(Some((x, y))) => {
                    w.cursor_move(h, x as i32, y as i32, false);
                    gc.fg = colour;
                    w.puts(h, &gc, &tim);
                }
                Ok(cells) => {
                    gc.bg = colour;
                    for (x, y) in cells {
                        w.cursor_move(h, x as i32, y as i32, false);
                        w.putc(h, &gc, b' ');
                    }
                }
            }
        });
    }
}

impl super::Mode for Clock {
    fn name(&self) -> &'static str {
        "clock-mode"
    }
    /// Any key leaves it (window_clock_key).
    fn key(&mut self, core: &mut Core, _key: &crate::keys::KeyEvent) {
        super::seams::reset_mode(core, self.pane);
    }
    fn resize(&mut self, sx: u32, sy: u32) {
        self.screen.resize(sx, sy, false);
        self.draw();
    }
    fn screen(&self) -> &Screen {
        &self.screen
    }
    /// Each second (window_clock_timer_callback): drawn again once the second has turned.
    fn timer(&mut self, core: &mut Core) {
        let t = time::now();
        if t != self.tim {
            self.tim = t;
            self.read_options(core);
            self.draw();
            if let Some(p) = core.panes.get_mut(&self.pane) {
                p.flags |= crate::objects::pane::PANE_REDRAW;
            }
        }
        start_timer(core, self.pane);
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn at(hour: i32, min: i32, sec: i32) -> Tm {
        time::broken_down((hour * 3600 + min * 60 + sec) as i64, 0, false, "UTC")
    }

    #[test]
    fn twelve_and_twenty_four_hours() {
        assert_eq!(text(&at(0, 5, 9), 0), "12:05 AM");
        assert_eq!(text(&at(12, 5, 9), 0), "12:05 PM");
        assert_eq!(text(&at(9, 5, 9), 0), " 9:05 AM");
        assert_eq!(text(&at(13, 5, 9), 2), " 1:05:09 PM");
        assert_eq!(text(&at(23, 59, 1), 1), "23:59");
        assert_eq!(text(&at(7, 0, 30), 3), "07:00:30");
    }

    #[test]
    fn large_digits_or_small_text() {
        // "12:05" is 5 characters: large needs 30 columns and 6 rows.
        assert_eq!(layout(29, 24, "12:05"), Err(Some((12, 12))));
        assert_eq!(layout(30, 5, "12:05"), Err(Some((13, 2))));
        assert_eq!(layout(4, 5, "12:05"), Err(None));
        // A 1 is its right column, at x = 15 - 3 + 4, rows 0 to 4.
        let cells = layout(30, 6, "1").unwrap();
        assert_eq!(cells, vec![(16, 0), (16, 1), (16, 2), (16, 3), (16, 4)]);
        // A space draws nothing but takes its place.
        let cells = layout(60, 10, "1 1").unwrap();
        assert_eq!(cells.first(), Some(&(25, 2)));
        assert_eq!(cells.last(), Some(&(37, 6)));
    }
}
