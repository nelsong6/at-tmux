//! Copy mode's commands (window_copy_cmd_table and window_copy_command): what `send-keys -X`
//! runs in copy or view mode, each with its flags and argument count, and whether it clears
//! the search marks.

use super::*;
use crate::ui::ModeCommand;

/// What a command leaves for the caller (enum window_copy_cmd_action).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Outcome {
    /// It moved something: at least the position indicator is drawn again.
    Nothing,
    Redraw,
    /// The mode is over.
    Cancel,
}

/// Whether a command clears the search marks (enum window_copy_cmd_clear).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum Clear {
    Always,
    Never,
    EmacsOnly,
}

/// A command's words parsed (struct args for the command's own args_parse): its flags and its
/// arguments.
#[derive(Clone, Debug, Default)]
pub struct Command {
    pub flags: Vec<char>,
    pub args: Vec<String>,
}

impl Command {
    fn has(&self, flag: char) -> bool {
        self.flags.contains(&flag)
    }
    fn arg(&self, n: usize) -> Option<&str> {
        self.args.get(n).map(String::as_str)
    }
}

/// A command's state while it runs (struct window_copy_cmd_state).
pub(crate) struct State<'a> {
    pub args: &'a Command,
    pub mouse: Option<&'a crate::keys::Mouse>,
    pub client: Option<ClientId>,
    pub session: Option<SessionId>,
}

type CmdFn = fn(&mut CopyMode, &mut Core, &State<'_>) -> Outcome;

struct Entry {
    command: &'static str,
    template: &'static str,
    min: usize,
    max: usize,
    clear: Clear,
    f: CmdFn,
}

macro_rules! e {
    ($c:expr, $t:expr, $min:expr, $max:expr, $clear:ident, $f:expr) => {
        Entry {
            command: $c,
            template: $t,
            min: $min,
            max: $max,
            clear: Clear::$clear,
            f: $f,
        }
    };
}

/// window_copy_cmd_table, in its order.
static TABLE: &[Entry] = &[
    e!("append-selection", "", 0, 0, Always, cmd_append_selection),
    e!(
        "append-selection-and-cancel",
        "",
        0,
        0,
        Always,
        cmd_append_selection_and_cancel
    ),
    e!(
        "back-to-indentation",
        "",
        0,
        0,
        Always,
        cmd_back_to_indentation
    ),
    e!("begin-selection", "", 0, 0, Always, cmd_begin_selection),
    e!("bottom-line", "", 0, 0, EmacsOnly, cmd_bottom_line),
    e!("cancel", "", 0, 0, Always, cmd_cancel),
    e!("clear-selection", "", 0, 0, Always, cmd_clear_selection),
    e!("copy-end-of-line", "CP", 0, 1, Always, cmd_copy_end_of_line),
    e!(
        "copy-end-of-line-and-cancel",
        "CP",
        0,
        1,
        Always,
        cmd_copy_end_of_line_and_cancel
    ),
    e!(
        "copy-pipe-end-of-line",
        "CP",
        0,
        2,
        Always,
        cmd_copy_pipe_end_of_line
    ),
    e!(
        "copy-pipe-end-of-line-and-cancel",
        "CP",
        0,
        2,
        Always,
        cmd_copy_pipe_end_of_line_and_cancel
    ),
    e!("copy-line", "CP", 0, 1, Always, cmd_copy_line),
    e!(
        "copy-line-and-cancel",
        "CP",
        0,
        1,
        Always,
        cmd_copy_line_and_cancel
    ),
    e!("copy-pipe-line", "CP", 0, 2, Always, cmd_copy_pipe_line),
    e!(
        "copy-pipe-line-and-cancel",
        "CP",
        0,
        2,
        Always,
        cmd_copy_pipe_line_and_cancel
    ),
    e!(
        "copy-pipe-no-clear",
        "CP",
        0,
        2,
        Never,
        cmd_copy_pipe_no_clear
    ),
    e!("copy-pipe", "CP", 0, 2, Always, cmd_copy_pipe),
    e!(
        "copy-pipe-and-cancel",
        "CP",
        0,
        2,
        Always,
        cmd_copy_pipe_and_cancel
    ),
    e!(
        "copy-selection-no-clear",
        "CP",
        0,
        1,
        Never,
        cmd_copy_selection_no_clear
    ),
    e!("copy-selection", "CP", 0, 1, Always, cmd_copy_selection),
    e!(
        "copy-selection-and-cancel",
        "CP",
        0,
        1,
        Always,
        cmd_copy_selection_and_cancel
    ),
    e!("cursor-down", "", 0, 0, EmacsOnly, cmd_cursor_down),
    e!(
        "cursor-down-and-cancel",
        "",
        0,
        0,
        Always,
        cmd_cursor_down_and_cancel
    ),
    e!("cursor-left", "", 0, 0, EmacsOnly, cmd_cursor_left),
    e!("cursor-right", "", 0, 0, EmacsOnly, cmd_cursor_right),
    e!("cursor-up", "", 0, 0, EmacsOnly, cmd_cursor_up),
    e!(
        "cursor-centre-vertical",
        "",
        0,
        0,
        EmacsOnly,
        cmd_centre_vertical
    ),
    e!(
        "cursor-centre-horizontal",
        "",
        0,
        0,
        EmacsOnly,
        cmd_centre_horizontal
    ),
    e!("end-of-line", "", 0, 0, EmacsOnly, cmd_end_of_line),
    e!("goto-line", "", 1, 1, EmacsOnly, cmd_goto_line),
    e!("halfpage-down", "", 0, 0, EmacsOnly, cmd_halfpage_down),
    e!(
        "halfpage-down-and-cancel",
        "",
        0,
        0,
        Always,
        cmd_halfpage_down_and_cancel
    ),
    e!("halfpage-up", "", 0, 0, EmacsOnly, cmd_halfpage_up),
    e!("history-bottom", "", 0, 0, EmacsOnly, cmd_history_bottom),
    e!("history-top", "", 0, 0, EmacsOnly, cmd_history_top),
    e!("jump-again", "", 0, 0, EmacsOnly, cmd_jump_again),
    e!("jump-backward", "", 1, 1, EmacsOnly, cmd_jump_backward),
    e!("jump-forward", "", 1, 1, EmacsOnly, cmd_jump_forward),
    e!("jump-reverse", "", 0, 0, EmacsOnly, cmd_jump_reverse),
    e!(
        "jump-to-backward",
        "",
        1,
        1,
        EmacsOnly,
        cmd_jump_to_backward
    ),
    e!("jump-to-forward", "", 1, 1, EmacsOnly, cmd_jump_to_forward),
    e!("jump-to-mark", "", 0, 0, Always, cmd_jump_to_mark),
    e!("next-prompt", "o", 0, 0, Always, cmd_next_prompt),
    e!("previous-prompt", "o", 0, 0, Always, cmd_previous_prompt),
    e!("middle-line", "", 0, 0, EmacsOnly, cmd_middle_line),
    e!(
        "next-matching-bracket",
        "",
        0,
        0,
        Always,
        cmd_next_matching_bracket
    ),
    e!("next-paragraph", "", 0, 0, EmacsOnly, cmd_next_paragraph),
    e!("next-space", "", 0, 0, EmacsOnly, cmd_next_space),
    e!("next-space-end", "", 0, 0, EmacsOnly, cmd_next_space_end),
    e!("next-word", "", 0, 0, EmacsOnly, cmd_next_word),
    e!("next-word-end", "", 0, 0, EmacsOnly, cmd_next_word_end),
    e!("other-end", "", 0, 0, EmacsOnly, cmd_other_end),
    e!("page-down", "", 0, 0, EmacsOnly, cmd_page_down),
    e!(
        "page-down-and-cancel",
        "",
        0,
        0,
        Always,
        cmd_page_down_and_cancel
    ),
    e!("page-up", "", 0, 0, EmacsOnly, cmd_page_up),
    e!("pipe-no-clear", "", 0, 1, Never, cmd_pipe_no_clear),
    e!("pipe", "", 0, 1, Always, cmd_pipe),
    e!("pipe-and-cancel", "", 0, 1, Always, cmd_pipe_and_cancel),
    e!(
        "previous-matching-bracket",
        "",
        0,
        0,
        Always,
        cmd_previous_matching_bracket
    ),
    e!(
        "previous-paragraph",
        "",
        0,
        0,
        EmacsOnly,
        cmd_previous_paragraph
    ),
    e!("previous-space", "", 0, 0, EmacsOnly, cmd_previous_space),
    e!("previous-word", "", 0, 0, EmacsOnly, cmd_previous_word),
    e!("rectangle-on", "", 0, 0, Always, cmd_rectangle_on),
    e!("rectangle-off", "", 0, 0, Always, cmd_rectangle_off),
    e!("rectangle-toggle", "", 0, 0, Always, cmd_rectangle_toggle),
    e!("refresh-from-pane", "", 0, 0, Always, cmd_refresh_from_pane),
    e!("scroll-bottom", "", 0, 0, Always, cmd_scroll_bottom),
    e!("scroll-down", "", 0, 0, EmacsOnly, cmd_scroll_down),
    e!(
        "scroll-down-and-cancel",
        "",
        0,
        0,
        Always,
        cmd_scroll_down_and_cancel
    ),
    e!("scroll-middle", "", 0, 0, Always, cmd_scroll_middle),
    e!("scroll-to-mouse", "e", 0, 0, EmacsOnly, cmd_scroll_to_mouse),
    e!("scroll-top", "", 0, 0, Always, cmd_scroll_top),
    e!("scroll-up", "", 0, 0, EmacsOnly, cmd_scroll_up),
    e!("search-again", "", 0, 0, Always, cmd_search_again),
    e!("search-backward", "", 0, 1, Always, cmd_search_backward),
    e!(
        "search-backward-text",
        "",
        0,
        1,
        Always,
        cmd_search_backward_text
    ),
    e!(
        "search-backward-incremental",
        "",
        1,
        1,
        Always,
        cmd_search_backward_incremental
    ),
    e!("search-forward", "", 0, 1, Always, cmd_search_forward),
    e!(
        "search-forward-text",
        "",
        0,
        1,
        Always,
        cmd_search_forward_text
    ),
    e!(
        "search-forward-incremental",
        "",
        1,
        1,
        Always,
        cmd_search_forward_incremental
    ),
    e!("search-reverse", "", 0, 0, Always, cmd_search_reverse),
    e!("select-line", "", 0, 0, Always, cmd_select_line),
    e!("select-word", "", 0, 0, Always, cmd_select_word),
    // tmux's entry has clear 0, which is CLEAR_ALWAYS.
    e!("selection-mode", "", 0, 1, Always, cmd_selection_mode),
    e!("set-mark", "", 0, 0, Always, cmd_set_mark),
    e!("start-of-line", "", 0, 0, EmacsOnly, cmd_start_of_line),
    e!("stop-selection", "", 0, 0, Always, cmd_stop_selection),
    e!("toggle-position", "", 0, 0, Never, cmd_toggle_position),
    e!("top-line", "", 0, 0, EmacsOnly, cmd_top_line),
];

/// Every command copy mode takes, for completion and checks.
pub fn names() -> impl Iterator<Item = &'static str> {
    TABLE.iter().map(|e| e.command)
}

/// Parses a command's words after its name as args_parse does with its template: flags first
/// (`-CP` or `-C -P`, ended by `--` or the first word not a flag), then its arguments; Err for
/// an unknown flag or the wrong number of arguments.
fn parse(template: &str, min: usize, max: usize, words: &[String]) -> Result<Command, String> {
    let mut out = Command::default();
    let mut i = 0;
    while i < words.len() {
        let w = &words[i];
        let Some(rest) = w.strip_prefix('-') else {
            break;
        };
        if rest.is_empty() {
            break;
        }
        i += 1;
        if rest == "-" {
            break;
        }
        for flag in rest.chars() {
            if flag == '?' {
                return Err(String::new());
            }
            if !flag.is_ascii_alphanumeric() {
                return Err(format!("invalid flag -{flag}"));
            }
            if !template.contains(flag) {
                return Err(format!("unknown flag -{flag}"));
            }
            out.flags.push(flag);
        }
    }
    out.args = words[i..].to_vec();
    if out.args.len() < min {
        return Err(format!("too few arguments (need at least {min})"));
    }
    if out.args.len() > max {
        return Err(format!("too many arguments (need at most {max})"));
    }
    Ok(out)
}

/// MOUSE_WHEEL: a wheel event, not a press, drag or release.
fn mouse_wheel(b: u32) -> bool {
    let b = b & 195;
    b == 64 || b == 65
}

impl CopyMode {
    /// Runs a command sent by `send-keys -X` (window_copy_command): an unknown command, or one
    /// whose flags or arguments don't parse, does nothing. The mouse, if it ran the command and
    /// isn't the wheel, first moves the cursor to it. A command that isn't a search clears the
    /// marks (vi keeps them for the movement commands).
    pub(crate) fn run_words(&mut self, core: &mut Core, cmd: &ModeCommand) -> Outcome {
        if let Some(n) = cmd.count {
            self.prefix = n;
        }
        let Some(command) = cmd.words.first() else {
            return Outcome::Nothing;
        };
        let mouse = cmd.mouse.as_ref().filter(|m| m.valid);
        if let Some(m) = mouse {
            if !mouse_wheel(m.b) {
                self.move_mouse(core, m);
            }
        }

        let mut action = Outcome::Nothing;
        let mut clear = Clear::Never;
        if let Some(entry) = TABLE.iter().find(|e| e.command == command) {
            match parse(entry.template, entry.min, entry.max, &cmd.words[1..]) {
                Ok(args) => {
                    let cs = State {
                        args: &args,
                        mouse,
                        client: cmd.client,
                        session: cmd.session,
                    };
                    clear = entry.clear;
                    action = (entry.f)(self, core, &cs);
                }
                Err(e) => {
                    crate::objects::log_debug(&format!("window_copy_command: {command}: {e}"))
                }
            }
        }

        if !command.starts_with("search-") && self.searchmark.is_some() {
            if clear == Clear::EmacsOnly && self.keys == ModeKeys::Vi {
                clear = Clear::Never;
            }
            if clear != Clear::Never {
                self.clear_marks();
                self.searchx = -1;
                self.searchy = -1;
            }
            if action == Outcome::Nothing {
                action = Outcome::Redraw;
            }
        }
        self.prefix = 1;
        if action != Outcome::Cancel {
            // The view (or, for Nothing, its first line with the indicator) draws again.
            self.dirty = true;
        }
        action
    }

    /// The mouse moved the cursor (window_copy_move_mouse).
    fn move_mouse(&mut self, core: &Core, m: &crate::keys::Mouse) {
        if crate::command::mouse_pane(core, m).is_none_or(|(_, _, p)| p != self.pane) {
            return;
        }
        if let Some((x, y)) = crate::command::mouse_at(core, self.pane, m, false) {
            self.update_cursor(x, y);
        }
    }

    /// A search string from the command's first argument, if it has one that isn't empty
    /// (window_copy_expand_search_string; no format expansion).
    fn expand_search_string(&mut self, cs: &State<'_>) -> bool {
        match cs.args.arg(0) {
            Some(ss) if !ss.is_empty() => {
                self.searchstr = Some(ss.to_string());
                true
            }
            _ => false,
        }
    }
}

fn np(data: &CopyMode) -> u32 {
    data.prefix
}

fn cmd_append_selection(data: &mut CopyMode, core: &mut Core, cs: &State<'_>) -> Outcome {
    if cs.session.is_some() {
        data.append_selection(core);
    }
    data.clear_selection();
    Outcome::Redraw
}

fn cmd_append_selection_and_cancel(
    data: &mut CopyMode,
    core: &mut Core,
    cs: &State<'_>,
) -> Outcome {
    if cs.session.is_some() {
        data.append_selection(core);
    }
    data.clear_selection();
    Outcome::Cancel
}

fn cmd_back_to_indentation(data: &mut CopyMode, core: &mut Core, _: &State<'_>) -> Outcome {
    data.cursor_back_to_indentation();
    Outcome::Nothing
}

fn cmd_begin_selection(data: &mut CopyMode, core: &mut Core, cs: &State<'_>) -> Outcome {
    if let Some(m) = cs.mouse {
        // The drag is the client's from here (window_copy_start_drag).
        match crate::command::mouse_pane(core, m) {
            Some((_, _, p)) if p != data.pane => start_drag(core, cs.client, m),
            Some(_) => data.start_drag_here(core, cs.client, m),
            None => {}
        }
        return Outcome::Nothing;
    }
    data.lineflag = LineSel::None;
    data.selflag = SelMode::Char;
    data.start_selection();
    Outcome::Redraw
}

fn cmd_stop_selection(data: &mut CopyMode, _: &mut Core, _: &State<'_>) -> Outcome {
    data.cursordrag = CursorDrag::None;
    data.lineflag = LineSel::None;
    data.selflag = SelMode::Char;
    Outcome::Nothing
}

fn cmd_bottom_line(data: &mut CopyMode, core: &mut Core, _: &State<'_>) -> Outcome {
    data.cx = 0;
    data.cy = data.sy() - 1;
    data.update_selection(true, false);
    Outcome::Redraw
}

fn cmd_cancel(_: &mut CopyMode, _: &mut Core, _: &State<'_>) -> Outcome {
    Outcome::Cancel
}

fn cmd_clear_selection(data: &mut CopyMode, _: &mut Core, _: &State<'_>) -> Outcome {
    data.clear_selection();
    Outcome::Redraw
}

/// The buffer prefix and command for the copy commands: copy-pipe's are (command, prefix),
/// the others' (prefix). The command is never run (copy-pipe copies only).
fn copy_args(cs: &State<'_>, pipe: bool) -> Option<String> {
    let count = cs.args.args.len();
    if pipe {
        if count == 2 {
            return cs.args.arg(1).map(str::to_string);
        }
        None
    } else if count == 1 {
        cs.args.arg(0).map(str::to_string)
    } else {
        None
    }
}

/// window_copy_do_copy_end_of_line: from the cursor to the end of the line (and the next
/// count-1 lines), copied; the cursor and view back where they were unless cancelling.
fn do_copy_end_of_line(
    data: &mut CopyMode,
    core: &mut Core,
    cs: &State<'_>,
    pipe: bool,
    cancel: bool,
) -> Outcome {
    let prefix = copy_args(cs, pipe);
    let set_paste = !cs.args.has('P');
    let set_clip = !cs.args.has('C');
    let (ocx, ocy, ooy) = (data.cx, data.cy, data.oy);

    data.start_selection();
    let mut n = np(data);
    while n > 1 {
        data.cursor_down(false);
        n -= 1;
    }
    data.cursor_end_of_line();

    if cs.session.is_some() {
        data.copy_selection(core, prefix.as_deref(), set_paste, set_clip);
        if cancel {
            return Outcome::Cancel;
        }
    }
    data.clear_selection();
    data.cx = ocx;
    data.cy = ocy;
    data.oy = ooy;
    Outcome::Redraw
}

fn cmd_copy_end_of_line(data: &mut CopyMode, core: &mut Core, cs: &State<'_>) -> Outcome {
    do_copy_end_of_line(data, core, cs, false, false)
}
fn cmd_copy_end_of_line_and_cancel(
    data: &mut CopyMode,
    core: &mut Core,
    cs: &State<'_>,
) -> Outcome {
    do_copy_end_of_line(data, core, cs, false, true)
}
fn cmd_copy_pipe_end_of_line(data: &mut CopyMode, core: &mut Core, cs: &State<'_>) -> Outcome {
    do_copy_end_of_line(data, core, cs, true, false)
}
fn cmd_copy_pipe_end_of_line_and_cancel(
    data: &mut CopyMode,
    core: &mut Core,
    cs: &State<'_>,
) -> Outcome {
    do_copy_end_of_line(data, core, cs, true, true)
}

/// window_copy_do_copy_line: the whole cursor line (and the next count-1), copied.
fn do_copy_line(
    data: &mut CopyMode,
    core: &mut Core,
    cs: &State<'_>,
    pipe: bool,
    cancel: bool,
) -> Outcome {
    let prefix = copy_args(cs, pipe);
    let set_paste = !cs.args.has('P');
    let set_clip = !cs.args.has('C');
    let (ocx, ocy, ooy) = (data.cx, data.cy, data.oy);

    data.selflag = SelMode::Char;
    data.cursor_start_of_line();
    data.start_selection();
    let mut n = np(data);
    while n > 1 {
        data.cursor_down(false);
        n -= 1;
    }
    data.cursor_end_of_line();

    if cs.session.is_some() {
        data.copy_selection(core, prefix.as_deref(), set_paste, set_clip);
        if cancel {
            return Outcome::Cancel;
        }
    }
    data.clear_selection();
    data.cx = ocx;
    data.cy = ocy;
    data.oy = ooy;
    Outcome::Redraw
}

fn cmd_copy_line(data: &mut CopyMode, core: &mut Core, cs: &State<'_>) -> Outcome {
    do_copy_line(data, core, cs, false, false)
}
fn cmd_copy_line_and_cancel(data: &mut CopyMode, core: &mut Core, cs: &State<'_>) -> Outcome {
    do_copy_line(data, core, cs, false, true)
}
fn cmd_copy_pipe_line(data: &mut CopyMode, core: &mut Core, cs: &State<'_>) -> Outcome {
    do_copy_line(data, core, cs, true, false)
}
fn cmd_copy_pipe_line_and_cancel(data: &mut CopyMode, core: &mut Core, cs: &State<'_>) -> Outcome {
    do_copy_line(data, core, cs, true, true)
}

fn cmd_copy_selection_no_clear(data: &mut CopyMode, core: &mut Core, cs: &State<'_>) -> Outcome {
    let prefix = cs.args.arg(0).map(str::to_string);
    let set_paste = !cs.args.has('P');
    let set_clip = !cs.args.has('C');
    if cs.session.is_some() {
        data.copy_selection(core, prefix.as_deref(), set_paste, set_clip);
    }
    Outcome::Nothing
}

fn cmd_copy_selection(data: &mut CopyMode, core: &mut Core, cs: &State<'_>) -> Outcome {
    cmd_copy_selection_no_clear(data, core, cs);
    data.clear_selection();
    Outcome::Redraw
}

fn cmd_copy_selection_and_cancel(data: &mut CopyMode, core: &mut Core, cs: &State<'_>) -> Outcome {
    cmd_copy_selection_no_clear(data, core, cs);
    data.clear_selection();
    Outcome::Cancel
}

fn cmd_cursor_down(data: &mut CopyMode, _: &mut Core, _: &State<'_>) -> Outcome {
    for _ in 0..np(data) {
        data.cursor_down(false);
    }
    Outcome::Nothing
}

fn cmd_cursor_down_and_cancel(data: &mut CopyMode, _: &mut Core, _: &State<'_>) -> Outcome {
    let cy = data.cy;
    for _ in 0..np(data) {
        data.cursor_down(false);
    }
    if cy == data.cy && data.oy == 0 {
        return Outcome::Cancel;
    }
    Outcome::Nothing
}

fn cmd_cursor_left(data: &mut CopyMode, core: &mut Core, _: &State<'_>) -> Outcome {
    for _ in 0..np(data) {
        data.cursor_left();
    }
    Outcome::Nothing
}

fn cmd_cursor_right(data: &mut CopyMode, core: &mut Core, _: &State<'_>) -> Outcome {
    for _ in 0..np(data) {
        let all = data.screen.sel.is_some() && data.rectflag;
        data.cursor_right(all);
    }
    Outcome::Nothing
}

/// Scrolls the cursor's line to row `to` of the view (window_copy_cmd_scroll_to).
fn scroll_to_row(data: &mut CopyMode, core: &mut Core, to: u32) -> Outcome {
    let scroll_up = data.cy as i64 - to as i64;
    let delta = scroll_up.unsigned_abs() as u32;
    // oy is how far down it can scroll, data.oy how far up.
    let oy = data.hsize() - data.oy;
    if scroll_up > 0 && data.oy >= delta {
        data.scroll_up(delta);
        data.cy -= delta;
    } else if scroll_up < 0 && oy >= delta {
        data.scroll_down(delta);
        data.cy += delta;
    }
    data.update_selection(false, false);
    Outcome::Redraw
}

fn cmd_scroll_bottom(data: &mut CopyMode, core: &mut Core, _: &State<'_>) -> Outcome {
    let bottom = data.sy() - 1;
    scroll_to_row(data, core, bottom)
}

fn cmd_scroll_middle(data: &mut CopyMode, core: &mut Core, _: &State<'_>) -> Outcome {
    let mid = (data.sy() - 1) / 2;
    scroll_to_row(data, core, mid)
}

fn cmd_scroll_top(data: &mut CopyMode, core: &mut Core, _: &State<'_>) -> Outcome {
    scroll_to_row(data, core, 0)
}

fn cmd_scroll_to_mouse(data: &mut CopyMode, core: &mut Core, cs: &State<'_>) -> Outcome {
    let scroll_exit = cs.args.has('e');
    let (Some(client), Some(m)) = (cs.client, cs.mouse) else {
        return Outcome::Nothing;
    };
    let mpos = core.clients.get(&client).map_or(0, |c| c.mouse.slider_mpos);
    shim::set_active_pane(core, data.pane);
    if data.scroll1(core, mpos, m.y, scroll_exit) {
        return Outcome::Cancel;
    }
    Outcome::Nothing
}

fn cmd_cursor_up(data: &mut CopyMode, _: &mut Core, _: &State<'_>) -> Outcome {
    for _ in 0..np(data) {
        data.cursor_up(false);
    }
    Outcome::Nothing
}

fn cmd_centre_vertical(data: &mut CopyMode, core: &mut Core, _: &State<'_>) -> Outcome {
    let sy = core.pane(data.pane).map_or(data.sy(), |p| p.sy);
    data.update_cursor(data.cx, sy / 2);
    data.update_selection(true, false);
    Outcome::Redraw
}

fn cmd_centre_horizontal(data: &mut CopyMode, core: &mut Core, _: &State<'_>) -> Outcome {
    let sx = core.pane(data.pane).map_or(data.sx(), |p| p.sx);
    data.update_cursor(sx / 2, data.cy);
    data.update_selection(true, false);
    Outcome::Redraw
}

fn cmd_end_of_line(data: &mut CopyMode, core: &mut Core, _: &State<'_>) -> Outcome {
    data.cursor_end_of_line();
    Outcome::Nothing
}

fn cmd_halfpage_down(data: &mut CopyMode, _: &mut Core, _: &State<'_>) -> Outcome {
    for _ in 0..np(data) {
        if data.pagedown1(true, data.scroll_exit) {
            return Outcome::Cancel;
        }
    }
    Outcome::Nothing
}

fn cmd_halfpage_down_and_cancel(data: &mut CopyMode, _: &mut Core, _: &State<'_>) -> Outcome {
    for _ in 0..np(data) {
        if data.pagedown1(true, true) {
            return Outcome::Cancel;
        }
    }
    Outcome::Nothing
}

fn cmd_halfpage_up(data: &mut CopyMode, _: &mut Core, _: &State<'_>) -> Outcome {
    for _ in 0..np(data) {
        data.pageup1(true);
    }
    Outcome::Nothing
}

fn cmd_toggle_position(data: &mut CopyMode, _: &mut Core, _: &State<'_>) -> Outcome {
    data.hide_position = !data.hide_position;
    Outcome::Redraw
}

fn cmd_history_bottom(data: &mut CopyMode, core: &mut Core, _: &State<'_>) -> Outcome {
    let oy = data.cursor_line();
    if data.lineflag == LineSel::RightLeft && oy == data.endsely {
        data.other_end();
    }
    data.cy = data.sy() - 1;
    data.cx = data.find_length(data.hsize() + data.cy);
    data.oy = 0;
    if data.searchmark.is_some() && !data.timeout {
        data.search_marks(None, data.searchregex, true);
    }
    data.update_selection(true, false);
    Outcome::Redraw
}

fn cmd_history_top(data: &mut CopyMode, core: &mut Core, _: &State<'_>) -> Outcome {
    let oy = data.cursor_line();
    if data.lineflag == LineSel::LeftRight && oy == data.sely {
        data.other_end();
    }
    data.cy = 0;
    data.cx = 0;
    data.oy = data.hsize();
    if data.searchmark.is_some() && !data.timeout {
        data.search_marks(None, data.searchregex, true);
    }
    data.update_selection(true, false);
    Outcome::Redraw
}

fn cmd_jump_again(data: &mut CopyMode, core: &mut Core, _: &State<'_>) -> Outcome {
    for _ in 0..np(data) {
        match data.jumptype {
            JumpType::Forward => data.cursor_jump(),
            JumpType::Backward => data.cursor_jump_back(),
            JumpType::ToForward => data.cursor_jump_to(),
            JumpType::ToBackward => data.cursor_jump_to_back(),
            JumpType::Off => {}
        }
    }
    Outcome::Nothing
}

fn cmd_jump_reverse(data: &mut CopyMode, core: &mut Core, _: &State<'_>) -> Outcome {
    for _ in 0..np(data) {
        match data.jumptype {
            JumpType::Forward => data.cursor_jump_back(),
            JumpType::Backward => data.cursor_jump(),
            JumpType::ToForward => data.cursor_jump_to_back(),
            JumpType::ToBackward => data.cursor_jump_to(),
            JumpType::Off => {}
        }
    }
    Outcome::Nothing
}

fn cmd_middle_line(data: &mut CopyMode, core: &mut Core, _: &State<'_>) -> Outcome {
    data.cx = 0;
    data.cy = (data.sy() - 1) / 2;
    data.update_selection(true, false);
    Outcome::Redraw
}

const OPEN: &[u8] = b"{[(";
const CLOSE: &[u8] = b"}])";

/// The single ASCII byte of a cell, if it is one and not padding.
fn bracket_byte(data: &CopyMode, px: u32, py: u32) -> Option<u8> {
    let gc = data.gd().get_cell(px, py);
    if gc.data.size != 1 || gc.flags & crate::screen::grid::flag::PADDING != 0 {
        None
    } else {
        Some(gc.data.data[0])
    }
}

fn cmd_previous_matching_bracket(data: &mut CopyMode, core: &mut Core, _: &State<'_>) -> Outcome {
    for _ in 0..np(data) {
        // The cursor's position and line length.
        let mut px = data.cx;
        let mut py = data.cursor_line();
        let mut xx = data.find_length(py);
        if xx == 0 {
            break;
        }

        // The current character; if not a bracket, the previous; if still not, as
        // previous-word.
        let mut tried = false;
        let (found, start) = loop {
            let cp = bracket_byte(data, px, py)
                .and_then(|c| CLOSE.iter().position(|b| *b == c).map(|i| (c, i)));
            match cp {
                Some((c, i)) => break (Some(c), OPEN[i]),
                None => {
                    if data.modekeys == ModeKeys::Emacs {
                        if !tried && px > 0 {
                            px -= 1;
                            tried = true;
                            continue;
                        }
                        data.cursor_previous_word("}])", true);
                    }
                    break (None, 0);
                }
            }
        };
        let Some(found) = found else {
            continue;
        };

        // Back until the matching bracket.
        let mut n = 1;
        let mut failed = false;
        loop {
            if px == 0 {
                if py == 0 {
                    failed = true;
                    break;
                }
                loop {
                    py -= 1;
                    xx = data.find_length(py);
                    if !(xx == 0 && py > 0) {
                        break;
                    }
                }
                if xx == 0 && py == 0 {
                    failed = true;
                    break;
                }
                px = xx - 1;
            } else {
                px -= 1;
            }
            if let Some(c) = bracket_byte(data, px, py) {
                if c == found {
                    n += 1;
                } else if c == start {
                    n -= 1;
                }
            }
            if n == 0 {
                break;
            }
        }
        if !failed {
            data.scroll_to(px, py, false);
        }
    }
    Outcome::Nothing
}

fn cmd_next_matching_bracket(data: &mut CopyMode, core: &mut Core, cs: &State<'_>) -> Outcome {
    for _ in 0..np(data) {
        let mut px = data.cx;
        let mut py = data.cursor_line();
        let mut xx = data.find_length(py);
        let yy = data.hsize() + data.backing.grid.sy - 1;
        if xx == 0 {
            break;
        }

        // The current character; if not a bracket, the next; if still not, as next-word.
        let mut tried = false;
        let mut vi_done = false;
        let found_end = loop {
            let c = bracket_byte(data, px, py);
            let mut cp = None;
            if let Some(found) = c {
                // In vi, a closing bracket first: to its opening one if there is one, else
                // back where the cursor was.
                if CLOSE.contains(&found) && data.modekeys == ModeKeys::Vi {
                    let sx = data.cx;
                    let sy = data.cursor_line();
                    data.scroll_to(px, py, false);
                    let saved = data.prefix;
                    data.prefix = 1;
                    cmd_previous_matching_bracket(data, core, cs);
                    data.prefix = saved;
                    let px2 = data.cx;
                    let py2 = data.cursor_line();
                    if bracket_byte(data, px2, py2).is_some_and(|c| CLOSE.contains(&c)) {
                        data.scroll_to(sx, sy, false);
                    }
                    vi_done = true;
                    break None;
                }
                cp = OPEN
                    .iter()
                    .position(|b| *b == found)
                    .map(|i| (found, CLOSE[i]));
            }
            if let Some(f) = cp {
                break Some(f);
            }
            if data.modekeys == ModeKeys::Emacs {
                if !tried && px <= xx {
                    px += 1;
                    tried = true;
                    continue;
                }
                data.cursor_next_word_end("{[(", false);
                break None;
            }
            // vi looks on for a bracket to the end of the line.
            if px > xx {
                if py == yy {
                    break None;
                }
                let gl = data.gd().get_line(py);
                if gl.flags & crate::screen::grid::line_flag::WRAPPED == 0 {
                    break None;
                }
                if gl.cellsize() > data.gd().sx {
                    break None;
                }
                px = 0;
                py += 1;
                xx = data.find_length(py);
            } else {
                px += 1;
            }
        };
        if vi_done {
            break;
        }
        let Some((found, end)) = found_end else {
            continue;
        };

        // Forward until the matching bracket.
        let mut n = 1;
        let mut failed = false;
        loop {
            if px > xx {
                if py == yy {
                    failed = true;
                    break;
                }
                px = 0;
                py += 1;
                xx = data.find_length(py);
            } else {
                px += 1;
            }
            if let Some(c) = bracket_byte(data, px, py) {
                if c == found {
                    n += 1;
                } else if c == end {
                    n -= 1;
                }
            }
            if n == 0 {
                break;
            }
        }
        if !failed {
            data.scroll_to(px, py, false);
        }
    }
    Outcome::Nothing
}

fn cmd_next_paragraph(data: &mut CopyMode, core: &mut Core, _: &State<'_>) -> Outcome {
    for _ in 0..np(data) {
        data.next_paragraph();
    }
    Outcome::Nothing
}

fn cmd_next_space(data: &mut CopyMode, core: &mut Core, _: &State<'_>) -> Outcome {
    for _ in 0..np(data) {
        data.cursor_next_word("");
    }
    Outcome::Nothing
}

fn cmd_next_space_end(data: &mut CopyMode, core: &mut Core, _: &State<'_>) -> Outcome {
    for _ in 0..np(data) {
        data.cursor_next_word_end("", false);
    }
    Outcome::Nothing
}

fn cmd_next_word(data: &mut CopyMode, core: &mut Core, cs: &State<'_>) -> Outcome {
    let separators = word_separators(core, cs.session);
    for _ in 0..np(data) {
        data.cursor_next_word(&separators);
    }
    Outcome::Nothing
}

fn cmd_next_word_end(data: &mut CopyMode, core: &mut Core, cs: &State<'_>) -> Outcome {
    let separators = word_separators(core, cs.session);
    for _ in 0..np(data) {
        data.cursor_next_word_end(&separators, false);
    }
    Outcome::Nothing
}

fn cmd_other_end(data: &mut CopyMode, core: &mut Core, _: &State<'_>) -> Outcome {
    data.selflag = SelMode::Char;
    if !np(data).is_multiple_of(2) {
        data.other_end();
    }
    Outcome::Nothing
}

fn cmd_selection_mode(data: &mut CopyMode, core: &mut Core, cs: &State<'_>) -> Outcome {
    let s = cs.args.arg(0);
    match s {
        None => data.selflag = SelMode::Char,
        Some(s) if s.eq_ignore_ascii_case("char") || s.eq_ignore_ascii_case("c") => {
            data.selflag = SelMode::Char
        }
        Some(s) if s.eq_ignore_ascii_case("word") || s.eq_ignore_ascii_case("w") => {
            data.separators = word_separators(core, cs.session);
            data.selflag = SelMode::Word;
        }
        Some(s) if s.eq_ignore_ascii_case("line") || s.eq_ignore_ascii_case("l") => {
            data.selflag = SelMode::Line
        }
        Some(_) => {}
    }
    Outcome::Nothing
}

fn cmd_page_down(data: &mut CopyMode, _: &mut Core, _: &State<'_>) -> Outcome {
    for _ in 0..np(data) {
        if data.pagedown1(false, data.scroll_exit) {
            return Outcome::Cancel;
        }
    }
    Outcome::Nothing
}

fn cmd_page_down_and_cancel(data: &mut CopyMode, _: &mut Core, _: &State<'_>) -> Outcome {
    for _ in 0..np(data) {
        if data.pagedown1(false, true) {
            return Outcome::Cancel;
        }
    }
    Outcome::Nothing
}

fn cmd_page_up(data: &mut CopyMode, _: &mut Core, _: &State<'_>) -> Outcome {
    for _ in 0..np(data) {
        data.pageup1(false);
    }
    Outcome::Nothing
}

fn cmd_previous_paragraph(data: &mut CopyMode, core: &mut Core, _: &State<'_>) -> Outcome {
    for _ in 0..np(data) {
        data.previous_paragraph();
    }
    Outcome::Nothing
}

fn cmd_previous_space(data: &mut CopyMode, core: &mut Core, _: &State<'_>) -> Outcome {
    for _ in 0..np(data) {
        data.cursor_previous_word("", true);
    }
    Outcome::Nothing
}

fn cmd_previous_word(data: &mut CopyMode, core: &mut Core, cs: &State<'_>) -> Outcome {
    let separators = word_separators(core, cs.session);
    for _ in 0..np(data) {
        data.cursor_previous_word(&separators, true);
    }
    Outcome::Nothing
}

fn cmd_rectangle_on(data: &mut CopyMode, core: &mut Core, _: &State<'_>) -> Outcome {
    data.lineflag = LineSel::None;
    data.rectangle_set(true);
    Outcome::Nothing
}

fn cmd_rectangle_off(data: &mut CopyMode, core: &mut Core, _: &State<'_>) -> Outcome {
    data.lineflag = LineSel::None;
    data.rectangle_set(false);
    Outcome::Nothing
}

fn cmd_rectangle_toggle(data: &mut CopyMode, core: &mut Core, _: &State<'_>) -> Outcome {
    data.lineflag = LineSel::None;
    let on = !data.rectflag;
    data.rectangle_set(on);
    Outcome::Nothing
}

fn cmd_scroll_down(data: &mut CopyMode, _: &mut Core, _: &State<'_>) -> Outcome {
    for _ in 0..np(data) {
        data.cursor_down(true);
    }
    if data.scroll_exit && data.oy == 0 {
        return Outcome::Cancel;
    }
    Outcome::Nothing
}

fn cmd_scroll_down_and_cancel(data: &mut CopyMode, _: &mut Core, _: &State<'_>) -> Outcome {
    for _ in 0..np(data) {
        data.cursor_down(true);
    }
    if data.oy == 0 {
        return Outcome::Cancel;
    }
    Outcome::Nothing
}

fn cmd_scroll_up(data: &mut CopyMode, _: &mut Core, _: &State<'_>) -> Outcome {
    for _ in 0..np(data) {
        data.cursor_up(true);
    }
    Outcome::Nothing
}

fn cmd_search_again(data: &mut CopyMode, core: &mut Core, _: &State<'_>) -> Outcome {
    let regex = data.searchregex;
    for _ in 0..np(data) {
        match data.searchtype {
            SearchType::Up => {
                data.search_up(regex);
            }
            SearchType::Down => {
                data.search_down(regex);
            }
            SearchType::Off => {}
        }
    }
    Outcome::Nothing
}

fn cmd_search_reverse(data: &mut CopyMode, core: &mut Core, _: &State<'_>) -> Outcome {
    let regex = data.searchregex;
    for _ in 0..np(data) {
        match data.searchtype {
            SearchType::Up => {
                data.search_down(regex);
            }
            SearchType::Down => {
                data.search_up(regex);
            }
            SearchType::Off => {}
        }
    }
    Outcome::Nothing
}

fn cmd_select_line(data: &mut CopyMode, core: &mut Core, _: &State<'_>) -> Outcome {
    data.lineflag = LineSel::LeftRight;
    data.rectflag = false;
    data.selflag = SelMode::Line;
    data.dx = data.cx;
    data.dy = data.cursor_line();

    data.cursor_start_of_line();
    data.selrx = data.cx;
    data.selry = data.cursor_line();
    data.endselry = data.selry;
    data.start_selection();
    data.cursor_end_of_line();
    data.endselry = data.cursor_line();
    data.endselrx = data.find_length(data.endselry);
    let mut n = np(data);
    while n > 1 {
        data.cursor_down(false);
        data.cursor_end_of_line();
        n -= 1;
    }
    Outcome::Redraw
}

fn cmd_select_word(data: &mut CopyMode, core: &mut Core, cs: &State<'_>) -> Outcome {
    data.lineflag = LineSel::LeftRight;
    data.rectflag = false;
    data.selflag = SelMode::Word;
    data.dx = data.cx;
    data.dy = data.cursor_line();

    data.separators = word_separators(core, cs.session);
    let separators = data.separators.clone();
    data.cursor_previous_word(&separators, false);
    let px = data.cx;
    let py = data.cursor_line();
    data.selrx = px;
    data.selry = py;
    data.start_selection();

    // A word of one character.
    let mut nextx = px + 1;
    let mut nexty = py;
    if data.gd().get_line(nexty).flags & crate::screen::grid::line_flag::WRAPPED != 0
        && nextx > data.backing.grid.sx - 1
    {
        nextx = 0;
        nexty += 1;
    }
    if px >= data.find_length(py)
        || !data.in_set(nextx, nexty, crate::screen::grid_reader::WHITESPACE)
    {
        data.cursor_next_word_end(&separators, true);
    } else {
        data.update_cursor(px, data.cy);
        if data.update_selection(true, true) {
            data.dirty = true;
        }
    }
    data.endselrx = data.cx;
    data.endselry = data.cursor_line();
    if data.dy > data.endselry {
        data.dy = data.endselry;
        data.dx = data.endselrx;
    } else if data.dx > data.endselrx {
        data.dx = data.endselrx;
    }
    Outcome::Redraw
}

fn cmd_set_mark(data: &mut CopyMode, _: &mut Core, _: &State<'_>) -> Outcome {
    data.mx = data.cx;
    data.my = data.cursor_line();
    data.showmark = true;
    Outcome::Redraw
}

fn cmd_start_of_line(data: &mut CopyMode, core: &mut Core, _: &State<'_>) -> Outcome {
    data.cursor_start_of_line();
    Outcome::Nothing
}

fn cmd_top_line(data: &mut CopyMode, core: &mut Core, _: &State<'_>) -> Outcome {
    data.cx = 0;
    data.cy = 0;
    data.update_selection(true, false);
    Outcome::Redraw
}

fn cmd_copy_pipe_no_clear(data: &mut CopyMode, core: &mut Core, cs: &State<'_>) -> Outcome {
    let prefix = cs.args.arg(1).map(str::to_string);
    let set_paste = !cs.args.has('P');
    let set_clip = !cs.args.has('C');
    // tmux's copy-pipe got the selection even with no session, and copied it.
    data.copy_selection(core, prefix.as_deref(), set_paste, set_clip);
    Outcome::Nothing
}

fn cmd_copy_pipe(data: &mut CopyMode, core: &mut Core, cs: &State<'_>) -> Outcome {
    cmd_copy_pipe_no_clear(data, core, cs);
    data.clear_selection();
    Outcome::Redraw
}

fn cmd_copy_pipe_and_cancel(data: &mut CopyMode, core: &mut Core, cs: &State<'_>) -> Outcome {
    cmd_copy_pipe_no_clear(data, core, cs);
    data.clear_selection();
    Outcome::Cancel
}

/// pipe: tmux gave the selection to a shell command and kept nothing; the world runs no shell,
/// so it does nothing but what follows it.
fn cmd_pipe_no_clear(_: &mut CopyMode, _: &mut Core, _: &State<'_>) -> Outcome {
    Outcome::Nothing
}

fn cmd_pipe(data: &mut CopyMode, core: &mut Core, cs: &State<'_>) -> Outcome {
    cmd_pipe_no_clear(data, core, cs);
    data.clear_selection();
    Outcome::Redraw
}

fn cmd_pipe_and_cancel(data: &mut CopyMode, core: &mut Core, cs: &State<'_>) -> Outcome {
    cmd_pipe_no_clear(data, core, cs);
    data.clear_selection();
    Outcome::Cancel
}

fn cmd_goto_line(data: &mut CopyMode, core: &mut Core, cs: &State<'_>) -> Outcome {
    if let Some(a) = cs.args.arg(0) {
        if !a.is_empty() {
            data.goto_line(a);
        }
    }
    Outcome::Nothing
}

/// The jump commands: the character to jump to, then `count` jumps.
fn jump(data: &mut CopyMode, core: &mut Core, cs: &State<'_>, kind: JumpType) -> Outcome {
    let Some(a) = cs.args.arg(0) else {
        return Outcome::Nothing;
    };
    if a.is_empty() {
        return Outcome::Nothing;
    }
    data.jumptype = kind;
    data.jumpchar = crate::screen::utf8::fromcstr(a).into_iter().next();
    for _ in 0..np(data) {
        match kind {
            JumpType::Backward => data.cursor_jump_back(),
            JumpType::Forward => data.cursor_jump(),
            JumpType::ToBackward => data.cursor_jump_to_back(),
            JumpType::ToForward => data.cursor_jump_to(),
            JumpType::Off => {}
        }
    }
    Outcome::Nothing
}

fn cmd_jump_backward(data: &mut CopyMode, core: &mut Core, cs: &State<'_>) -> Outcome {
    jump(data, core, cs, JumpType::Backward)
}
fn cmd_jump_forward(data: &mut CopyMode, core: &mut Core, cs: &State<'_>) -> Outcome {
    jump(data, core, cs, JumpType::Forward)
}
fn cmd_jump_to_backward(data: &mut CopyMode, core: &mut Core, cs: &State<'_>) -> Outcome {
    jump(data, core, cs, JumpType::ToBackward)
}
fn cmd_jump_to_forward(data: &mut CopyMode, core: &mut Core, cs: &State<'_>) -> Outcome {
    jump(data, core, cs, JumpType::ToForward)
}

fn cmd_jump_to_mark(data: &mut CopyMode, core: &mut Core, _: &State<'_>) -> Outcome {
    data.jump_to_mark();
    Outcome::Nothing
}

fn cmd_next_prompt(data: &mut CopyMode, core: &mut Core, cs: &State<'_>) -> Outcome {
    data.cursor_prompt(true, cs.args.has('o'));
    Outcome::Nothing
}

fn cmd_previous_prompt(data: &mut CopyMode, core: &mut Core, cs: &State<'_>) -> Outcome {
    data.cursor_prompt(false, cs.args.has('o'));
    Outcome::Nothing
}

/// The four plain searches: the string from the argument (or the last one), searched `count`
/// times, as a regular expression or as text.
fn plain_search(
    data: &mut CopyMode,
    core: &mut Core,
    cs: &State<'_>,
    down: bool,
    regex: bool,
) -> Outcome {
    if !data.expand_search_string(cs) {
        return Outcome::Nothing;
    }
    if data.searchstr.is_some() {
        data.searchtype = if down {
            SearchType::Down
        } else {
            SearchType::Up
        };
        data.searchregex = regex;
        data.timeout = false;
        for _ in 0..np(data) {
            if down {
                data.search_down(regex);
            } else {
                data.search_up(regex);
            }
        }
    }
    Outcome::Nothing
}

fn cmd_search_backward(data: &mut CopyMode, core: &mut Core, cs: &State<'_>) -> Outcome {
    plain_search(data, core, cs, false, true)
}
fn cmd_search_backward_text(data: &mut CopyMode, core: &mut Core, cs: &State<'_>) -> Outcome {
    plain_search(data, core, cs, false, false)
}
fn cmd_search_forward(data: &mut CopyMode, core: &mut Core, cs: &State<'_>) -> Outcome {
    plain_search(data, core, cs, true, true)
}
fn cmd_search_forward_text(data: &mut CopyMode, core: &mut Core, cs: &State<'_>) -> Outcome {
    plain_search(data, core, cs, true, false)
}

/// The incremental searches: the prompt's answer as it is typed, its first character saying
/// which way (`=` the command's own, `-` up, `+` down); the cursor goes back to where the
/// search started when the text changes.
fn incremental(data: &mut CopyMode, core: &mut Core, cs: &State<'_>, forward: bool) -> Outcome {
    let arg0 = cs.args.arg(0).unwrap_or("");
    let mut action = Outcome::Nothing;
    data.timeout = false;
    crate::objects::log_debug(&format!(
        "window_copy_cmd_search_{}_incremental: {arg0}",
        if forward { "forward" } else { "backward" }
    ));

    let mut chars = arg0.chars();
    let prefix = chars.next().unwrap_or('\0');
    let text = chars.as_str();
    if data.searchx == -1 || data.searchy == -1 {
        data.searchx = data.cx as i32;
        data.searchy = data.cy as i32;
        data.searcho = data.oy as i32;
    } else if data.searchstr.as_deref().is_some_and(|ss| ss != text) {
        data.cx = data.searchx as u32;
        data.cy = data.searchy as u32;
        data.oy = data.searcho as u32;
        action = Outcome::Redraw;
    }
    if text.is_empty() {
        data.clear_marks();
        return Outcome::Redraw;
    }
    let up = match prefix {
        '=' => !forward,
        '-' => true,
        '+' => false,
        _ => return action,
    };
    data.searchtype = if up { SearchType::Up } else { SearchType::Down };
    data.searchregex = false;
    data.searchstr = Some(text.to_string());
    let found = if up {
        data.search_up(false)
    } else {
        data.search_down(false)
    };
    if !found {
        data.clear_marks();
        return Outcome::Redraw;
    }
    action
}

fn cmd_search_backward_incremental(
    data: &mut CopyMode,
    core: &mut Core,
    cs: &State<'_>,
) -> Outcome {
    incremental(data, core, cs, false)
}
fn cmd_search_forward_incremental(data: &mut CopyMode, core: &mut Core, cs: &State<'_>) -> Outcome {
    incremental(data, core, cs, true)
}

fn cmd_refresh_from_pane(data: &mut CopyMode, core: &mut Core, _: &State<'_>) -> Outcome {
    if data.viewmode {
        return Outcome::Nothing;
    }
    data.refresh_from(core);
    Outcome::Redraw
}

#[cfg(test)]
mod parse_tests {
    use super::parse;

    fn w(words: &[&str]) -> Vec<String> {
        words.iter().map(|s| s.to_string()).collect()
    }

    #[test]
    fn flags_then_arguments() {
        let c = parse("CP", 0, 2, &w(&["-CP", "cmd", "pre"])).unwrap();
        assert_eq!(c.flags, vec!['C', 'P']);
        assert_eq!(c.args, w(&["cmd", "pre"]));
        let c = parse("CP", 0, 1, &w(&["-C", "-P"])).unwrap();
        assert_eq!(c.flags, vec!['C', 'P']);
        assert!(c.args.is_empty());
    }

    #[test]
    fn a_dash_argument_needs_its_double_dash() {
        // As tmux: an incremental search's answer starts with - or +, so it comes after --.
        assert!(parse("", 1, 1, &w(&["-abc"])).is_err());
        let c = parse("", 1, 1, &w(&["--", "-abc"])).unwrap();
        assert_eq!(c.args, w(&["-abc"]));
        // A lone - is an argument.
        let c = parse("", 1, 1, &w(&["-"])).unwrap();
        assert_eq!(c.args, w(&["-"]));
        // + needs nothing.
        let c = parse("", 1, 1, &w(&["+abc"])).unwrap();
        assert_eq!(c.args, w(&["+abc"]));
    }

    #[test]
    fn counts_are_checked() {
        assert!(parse("", 1, 1, &w(&[])).is_err());
        assert!(parse("", 0, 0, &w(&["x"])).is_err());
        assert!(parse("o", 0, 0, &w(&["-x"])).is_err());
    }
}
