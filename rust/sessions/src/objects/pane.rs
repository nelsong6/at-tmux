//! A pane (struct window_pane): its program, terminal, screens, modes and options.

use crate::ids::*;
use std::time::SystemTime;

/// A pane's flags (PANE_*).
pub const PANE_REDRAW: u32 = 0x1;
pub const PANE_DROP: u32 = 0x2;
pub const PANE_FOCUSED: u32 = 0x4;
/// On its tab's last-pane stack.
pub const PANE_VISITED: u32 = 0x8;
pub const PANE_CLOSING: u32 = 0x10;
pub const PANE_INPUTOFF: u32 = 0x40;
pub const PANE_CHANGED: u32 = 0x80;
pub const PANE_EXITED: u32 = 0x100;
pub const PANE_STATUSREADY: u32 = 0x200;
pub const PANE_STATUSDRAWN: u32 = 0x400;
pub const PANE_EMPTY: u32 = 0x800;
pub const PANE_STYLECHANGED: u32 = 0x1000;
pub const PANE_THEMECHANGED: u32 = 0x2000;
pub const PANE_UNSEENCHANGES: u32 = 0x4000;
pub const PANE_REDRAWSCROLLBAR: u32 = 0x8000;
/// This run has put something on its screen.
pub const PANE_DREW: u32 = 0x10000;

/// remain-on-exit's relaunch, and the exit code that asks for one at once (EX_TEMPFAIL).
pub const REMAIN_ON_EXIT_RELAUNCH: i64 = 3;
pub const REMAIN_ON_EXIT_AGAIN: i32 = 75;

/// A terminal's theme, told or worked out from its background (enum client_theme).
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub enum Theme {
    #[default]
    Unknown,
    Light,
    Dark,
}

/// A resize waiting to reach the program (struct window_pane_resize).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct PaneResize {
    pub sx: u32,
    pub sy: u32,
    pub osx: u32,
    pub osy: u32,
}

pub struct Pane {
    pub id: PaneId,
    pub tab: TabId,
    /// Higher is more recently active.
    pub active_point: u32,
    pub options: crate::options::Options,
    pub layout_cell: Option<super::layout::CellId>,
    pub saved_layout_cell: Option<super::layout::CellId>,
    pub sx: u32,
    pub sy: u32,
    pub xoff: u32,
    pub yoff: u32,
    pub flags: u32,
    pub sb_slider_y: u32,
    pub sb_slider_h: u32,

    /// What it runs: none for the default shell, one for a command line, several words.
    pub words: Vec<String>,
    pub shell: Option<String>,
    pub cwd: Option<String>,
    /// What -e gave its program; the move's respawn gives it to the next copy.
    pub start_environment: Option<super::Environment>,
    /// session-set.c's command for it.
    pub session_set_command: Option<String>,

    /// Its program's process; None when it has none (an empty pane, a failed respawn).
    pub pid: Option<u32>,
    /// Its terminal's name ("conpty" on Windows, the pty's path on Unix).
    pub tty: String,
    /// How its program ended, once it has (valid with PANE_STATUSREADY).
    pub status: ordos_platform::process::ExitStatus,
    pub dead_time: Option<SystemTime>,

    /// Its terminal while its program's output can be read (tmux's fd != -1).
    pub pty: Option<ordos_platform::pty::Pty>,
    pub resize_queue: Vec<PaneResize>,
    /// The parser of what its program writes (ictx); None after a respawn freed it.
    pub input: Option<crate::input::InputParser>,

    /// The row of this pane its program asked the terminal's spare pixels to go above
    /// (at-protocol spare-space, ATT-37), u32::MAX for none.
    pub at_spare_row: u32,

    pub base: crate::screen::Screen,
    /// What a respawned pane showed before, drawn until its new program first changes the
    /// screen (TMUX-193).
    pub held: Option<crate::screen::Screen>,
    pub status_screen: crate::screen::Screen,
    pub status_size: usize,
    /// Its modes, the current one first.
    pub modes: Vec<Box<dyn crate::ui::Mode>>,

    pub cached_cell: crate::screen::Cell,
    pub cached_active_cell: crate::screen::Cell,
    pub last_theme: Theme,
    pub searchstr: Option<String>,
    pub searchregex: bool,
    pub border_cell: Option<crate::screen::Cell>,
    pub control_bg: i32,
    pub control_fg: i32,
    /// The scrollbar's width and padding (its style's).
    pub scrollbar_width: i32,
    pub scrollbar_pad: i32,
    /// pipe-pane's job, given what the program writes.
    pub pipe: Option<u32>,
}

impl Pane {
    /// tmux's `wp->fd != -1`: it has a terminal whose output is read.
    pub fn has_terminal(&self) -> bool {
        self.pty.is_some()
    }

    /// window_pane_exited.
    pub fn exited(&self) -> bool {
        self.pty.is_none() || self.flags & PANE_EXITED != 0
    }

    /// The screen it shows when no mode is over it: what a respawn held, else its own.
    pub fn shown_screen(&self) -> &crate::screen::Screen {
        self.held.as_ref().unwrap_or(&self.base)
    }
}
