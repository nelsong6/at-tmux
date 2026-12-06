//! What the parser writes to and asks (input.c's calls outside itself): the screen being
//! written, named as screen-write.c's functions (S1), and the pane or popup it writes for (its
//! options, palette, program, clients: S3, S4, S6, S8b). A pane's target is built from the
//! core for one pane (`InputParser::parse`); a popup's and copy mode's are theirs, and say
//! [`Target::is_pane`] false, as input.c's `wp == NULL`.

use crate::ids::ClientId;
use crate::screen::Cell;

/// A pane's theme as the terminals report it (enum client_theme).
#[derive(Clone, Copy, Debug, PartialEq, Eq, Default)]
pub enum Theme {
    #[default]
    Unknown,
    Light,
    Dark,
}

/// The pane flags input.c sets or clears (PANE_STYLECHANGED, PANE_THEMECHANGED, PANE_REDRAW).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum PaneFlag {
    StyleChanged,
    ThemeChanged,
    Redraw,
}

pub trait Target {
    // --- Writing the screen (screen-write.c) ---
    fn collect_add(&mut self, cell: &Cell);
    fn collect_end(&mut self);
    fn backspace(&mut self);
    fn linefeed(&mut self, wrapped: bool, bg: i32);
    fn carriage_return(&mut self);
    fn reverse_index(&mut self, bg: i32);
    fn mode_set(&mut self, mode: u32);
    fn mode_clear(&mut self, mode: u32);
    /// screen_write_cursormove: -1 leaves that coordinate.
    fn cursor_move(&mut self, x: i32, y: i32, origin: bool);
    fn cursor_left(&mut self, n: u32);
    fn cursor_right(&mut self, n: u32);
    fn cursor_up(&mut self, n: u32);
    fn cursor_down(&mut self, n: u32);
    fn reset(&mut self);
    fn full_redraw(&mut self);
    fn alignment_test(&mut self);
    /// screen_write_linesize: 0 or a GRID_LINE_DOUBLE_* flag.
    fn line_size(&mut self, size: u32);
    fn clear_character(&mut self, n: u32, bg: i32);
    fn delete_character(&mut self, n: u32, bg: i32);
    fn insert_character(&mut self, n: u32, bg: i32);
    fn delete_line(&mut self, n: u32, bg: i32);
    fn insert_line(&mut self, n: u32, bg: i32);
    fn scroll_region(&mut self, upper: u32, lower: u32);
    fn scroll_up(&mut self, n: u32, bg: i32);
    fn scroll_down(&mut self, n: u32, bg: i32);
    fn clear_end_of_screen(&mut self, bg: i32);
    fn clear_start_of_screen(&mut self, bg: i32);
    fn clear_screen(&mut self, bg: i32);
    fn clear_history(&mut self);
    fn clear_end_of_line(&mut self, bg: i32);
    fn clear_start_of_line(&mut self, bg: i32);
    fn clear_line(&mut self, bg: i32);
    fn alternate_on(&mut self, cell: &Cell, cursor: bool);
    fn alternate_off(&mut self, cell: &Cell, cursor: bool);
    /// screen_write_start_sync / stop_sync: the pane's synchronized output (mode 2026).
    fn start_sync(&mut self);
    fn stop_sync(&mut self);
    /// screen_write_rawstring: passthrough to the terminals (DCS tmux;).
    fn raw_string(&mut self, data: &[u8], allow_invisible_panes: bool);
    /// sixel_parse then screen_write_sixelimage, at the pane's tab's cell size.
    fn sixel(&mut self, data: &[u8], p2: u32, bg: i32);
    /// image_kitty: an APC G command; its reply, if it makes one.
    fn kitty(&mut self, data: &[u8]) -> Option<Vec<u8>>;
    /// OSC 52 setting the selection: a pane's screen_write_setselection and its
    /// pane-set-clipboard notification, or a popup's client's tty_set_selection. False when
    /// there is nobody to set it on (a popup with no client): then nothing is pasted either.
    fn set_selection(&mut self, flags: &str, data: &[u8]) -> bool;

    // --- Reading the screen (struct screen, grid.c, screen.c) ---
    fn cx(&self) -> u32;
    fn cy(&self) -> u32;
    /// Sets the cursor's column directly, as input.c does for tabs (s->cx = ...).
    fn set_cx(&mut self, x: u32);
    fn size_x(&self) -> u32;
    fn size_y(&self) -> u32;
    fn mode(&self) -> u32;
    fn tab_is_set(&self, x: u32) -> bool;
    fn tab_set(&mut self, x: u32);
    fn tab_clear(&mut self, x: u32);
    /// bit_nclear(s->tabs, 0, size_x - 1).
    fn tab_clear_all(&mut self);
    /// s->cstyle, a SCREEN_CURSOR_* value.
    fn cursor_style(&self) -> i32;
    /// screen_set_cursor_style(n, &s->cstyle, &s->mode).
    fn set_cursor_style(&mut self, n: i32);
    fn hsize(&self) -> u32;
    /// grid_get_cell on the screen's grid (line counts history).
    fn cell_at(&self, x: u32, line: u32) -> Cell;
    /// grid_cells_look_equal.
    fn cells_look_equal(&self, a: &Cell, b: &Cell) -> bool;
    /// grid_set_tab: the cell drawn for a tab `width` columns wide.
    fn tab_cell(&self, cell: &Cell, width: u32) -> Cell;
    /// Adds GRID_LINE_* flags to a line of the grid (line counts history; in range).
    fn line_flags_add(&mut self, line: u32, flags: u32);
    fn push_title(&mut self);
    fn pop_title(&mut self);
    /// screen_set_title: false (and nothing set) for text that isn't valid UTF-8.
    fn set_title(&mut self, title: &[u8]) -> bool;
    fn path(&self) -> Option<String>;
    fn set_path(&mut self, path: &str);
    /// s->ccolour, s->default_ccolour, screen_set_cursor_colour.
    fn cursor_colour(&self) -> i32;
    fn default_cursor_colour(&self) -> i32;
    fn set_cursor_colour(&mut self, colour: i32);
    /// hyperlinks_put on the screen's hyperlinks.
    fn hyperlink(&mut self, uri: &str, id: Option<&str>) -> u32;
    /// utf8_width: a character's columns, or None where utf8.c says UTF8_ERROR.
    fn char_width(&self, c: char) -> Option<u8>;
    /// colour_parseX11: -1 for a colour it doesn't know.
    fn parse_x11(&self, text: &str) -> i32;
    /// colour_force_rgb: -1 for one with no RGB.
    fn force_rgb(&self, colour: i32) -> i32;

    // --- The pane or popup (S3, S4, S6) ---
    /// input.c's `wp != NULL`: a pane, not a popup or copy mode's backing screen.
    fn is_pane(&self) -> bool;
    /// options_get_number(wp->options, name), the pane's options with inheritance. Asked only
    /// of a pane, except cursor-style, which a popup asks of the global options.
    fn pane_option(&self, name: &str) -> i64;
    /// options_get_number(global_options, name).
    fn global_option(&self, name: &str) -> i64;
    /// Writes a reply to the program (ictx->event); nothing where there is none.
    fn reply(&mut self, bytes: &[u8]);
    /// alerts_queue(wp->window, WINDOW_BELL).
    fn bell(&mut self);
    /// The pane's title changed: notify pane-title-changed, redraw borders and status.
    fn title_changed(&mut self);
    /// OSC 7 set the screen's path: the session set saves it if it changed, and a pane's
    /// borders and status are redrawn.
    fn path_changed(&mut self, changed: bool);
    /// A program named its tab with ESC k (input_exit_rename's tab part): None returns the
    /// tab to automatic-rename, Some names it and turns that off.
    fn rename_tab(&mut self, name: Option<&str>);
    /// ictx->palette != NULL.
    fn has_palette(&self) -> bool;
    fn palette_get(&self, n: i32) -> i32;
    fn palette_set(&mut self, n: i32, colour: i32) -> bool;
    fn palette_clear(&mut self);
    fn palette_set_fg(&mut self, colour: i32);
    fn palette_set_bg(&mut self, colour: i32);
    fn pane_flag_set(&mut self, flag: PaneFlag);
    fn pane_flag_clear(&mut self, flag: PaneFlag);
    /// window_pane_get_theme.
    fn theme(&self) -> Theme;
    fn set_last_theme(&mut self, theme: Theme);
    /// The pane's tab's cell size in pixels (w->xpixel, w->ypixel).
    fn pixel_size(&self) -> (u32, u32);
    /// window_pane_get_fg_control_client, tty_default_colours' fg, window_pane_get_fg,
    /// window_pane_get_bg: the colours OSC 10 and 11 answer.
    fn fg_control_client(&self) -> i32;
    fn default_fg(&self) -> i32;
    fn pane_fg(&self) -> i32;
    fn pane_bg(&self) -> i32;
    /// paste_add(NULL, ...) and paste_get_top(NULL).
    fn paste_add(&mut self, data: Vec<u8>);
    fn paste_top(&self) -> Option<Vec<u8>>;
    /// An APC raised as EVENT_PANE_MESSAGE (the at-protocol in band): true if a listener took it.
    fn pane_message(&mut self, data: &[u8]) -> bool;
    /// getversion(): the world's version, answered to XTVERSION.
    fn version(&self) -> String;

    // --- Asking the pane's clients (input_add_request) ---
    /// The client to ask: of the attached clients whose session has the pane's tab and whose
    /// terminal has started, the most recently active.
    fn request_client(&self) -> Option<ClientId>;
    /// A window client's palette, said when it attached (backend->palette): None to ask.
    fn client_palette(&self, client: ClientId, index: i32) -> Option<i32>;
    /// Writes OSC 4 ? (or OSC 52 ?) to the client's terminal and marks it exchanged.
    fn client_query_palette(&mut self, client: ClientId, index: i32);
    fn client_query_clipboard(&mut self, client: ClientId);

    /// get_timer(): the loop's clock, in milliseconds.
    fn now_ms(&self) -> u64;
}
