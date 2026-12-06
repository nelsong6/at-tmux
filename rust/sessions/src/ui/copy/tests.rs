//! Copy mode's engine against grids written by hand: movement, selection, the copied text and
//! search, each checked against what tmux's C does with the same grid.

use super::*;
use crate::screen::grid::{line_flag, DEFAULT_CELL};

/// A grid of `sx` columns with `lines` written from line 0, the last `sy` showing and the rest
/// history; `wrapped` marks lines that run on into the next.
pub(crate) fn grid(sx: u32, sy: u32, lines: &[&str], wrapped: &[u32]) -> Grid {
    let total = lines.len() as u32;
    let hsize = total.saturating_sub(sy);
    let mut gd = Grid::new(sx, sy, 1000);
    gd.adjust_lines(hsize + sy);
    gd.hsize = hsize;
    for (y, line) in lines.iter().enumerate() {
        let mut x = 0;
        for ud in crate::screen::utf8::fromcstr(line) {
            let mut gc = DEFAULT_CELL;
            gc.data = ud;
            gd.set_cell(x, y as u32, &gc);
            for i in 1..ud.width as u32 {
                gd.set_padding(x + i, y as u32);
            }
            x += ud.width as u32;
        }
    }
    for y in wrapped {
        gd.get_line_mut(*y).flags |= line_flag::WRAPPED;
    }
    gd
}

/// Copy mode over a backing of `gd`, its view the grid's size, the cursor at the top left.
pub(crate) fn mode(gd: Grid, keys: ModeKeys) -> CopyMode {
    let (sx, sy) = (gd.sx, gd.sy);
    let mut backing = shim::screen_new(sx, sy, 0);
    backing.grid = gd;
    let screen = shim::screen_new(sx, sy, 0);
    CopyMode {
        kind: Kind::Copy,
        pane: PaneId(1),
        source: PaneId(1),
        prefix: 1,
        screen,
        sel: None,
        backing,
        backing_written: false,
        viewmode: false,
        oy: 0,
        selx: 0,
        sely: 0,
        endselx: 0,
        endsely: 0,
        cursordrag: CursorDrag::None,
        modekeys: keys,
        lineflag: LineSel::None,
        rectflag: false,
        scroll_exit: false,
        hide_position: false,
        selflag: SelMode::Char,
        separators: String::new(),
        dx: 0,
        dy: 0,
        selrx: 0,
        selry: 0,
        endselrx: 0,
        endselry: 0,
        cx: 0,
        cy: 0,
        lastcx: 0,
        lastsx: 0,
        mx: 0,
        my: 0,
        showmark: false,
        searchtype: SearchType::Off,
        searchdirection: false,
        searchregex: false,
        searchstr: None,
        searchmark: None,
        searchcount: -1,
        searchmore: false,
        searchall: true,
        searchx: -1,
        searchy: -1,
        searcho: -1,
        searchgen: 0,
        timeout: false,
        jumptype: JumpType::Off,
        jumpchar: None,
        keys,
        wrap_search: true,
        pane_search: None,
        dirty: false,
        drag_timer: false,
    }
}

fn text(data: &CopyMode) -> String {
    String::from_utf8(data.get_selection().unwrap_or_default()).unwrap()
}

#[test]
fn selection_copies_from_start_to_cursor() {
    let gd = grid(20, 3, &["hello world", "second line", "third"], &[]);
    let mut d = mode(gd, ModeKeys::Emacs);
    d.cx = 6;
    d.cy = 0;
    d.start_selection();
    d.cx = 3;
    d.cy = 1;
    d.update_selection(true, false);
    // emacs leaves out the cursor's character.
    assert_eq!(text(&d), "world\nsec");
    // vi keeps it.
    d.keys = ModeKeys::Vi;
    assert_eq!(text(&d), "world\nseco");
}

#[test]
fn selection_backwards_and_trailing_spaces() {
    let gd = grid(20, 3, &["abc   ", "def", ""], &[]);
    let mut d = mode(gd, ModeKeys::Emacs);
    d.cx = 2;
    d.cy = 1;
    d.start_selection();
    d.cx = 1;
    d.cy = 0;
    d.update_selection(true, false);
    // From (1,0) to (2,1); the first line's trailing spaces are not copied.
    assert_eq!(text(&d), "bc\nde");
}

#[test]
fn wrapped_line_copies_without_newline() {
    let gd = grid(5, 3, &["abcde", "fgh", ""], &[0]);
    let mut d = mode(gd, ModeKeys::Emacs);
    d.start_selection();
    d.cx = 3;
    d.cy = 1;
    d.update_selection(true, false);
    assert_eq!(text(&d), "abcdefgh");
}

#[test]
fn rectangle_takes_columns() {
    let gd = grid(10, 3, &["abcdef", "ghijkl", "mnopqr"], &[]);
    let mut d = mode(gd, ModeKeys::Emacs);
    d.rectflag = true;
    d.cx = 1;
    d.start_selection();
    d.cx = 4;
    d.cy = 2;
    d.update_selection(true, false);
    // The start's column in, the cursor's out (emacs).
    assert_eq!(text(&d), "bcd\nhij\nnop");
}

#[test]
fn cursor_moves_and_keeps_end_of_line() {
    let gd = grid(20, 3, &["long line here", "ab", "another long"], &[]);
    let mut d = mode(gd, ModeKeys::Emacs);
    d.cx = 14;
    d.cursor_down(false);
    // At the end of the short line.
    assert_eq!((d.cx, d.cy), (2, 1));
    d.cursor_down(false);
    // At the end of the next, as it was at the end of the first.
    assert_eq!((d.cx, d.cy), (12, 2));
    d.cursor_up(false);
    d.cursor_up(false);
    assert_eq!((d.cx, d.cy), (14, 0));
}

#[test]
fn scrolling_into_history() {
    let lines: Vec<String> = (0..10).map(|i| format!("line {i}")).collect();
    let refs: Vec<&str> = lines.iter().map(String::as_str).collect();
    let gd = grid(10, 3, &refs, &[]);
    let mut d = mode(gd, ModeKeys::Emacs);
    assert_eq!(d.hsize(), 7);
    d.cursor_up(false);
    assert_eq!((d.oy, d.cy), (1, 0));
    // A page of a 3-line view is one line (sy - 2).
    d.pageup1(false);
    assert_eq!(d.oy, 2);
    for _ in 0..6 {
        d.pageup1(false);
    }
    assert_eq!(d.oy, 7);
    assert!(!d.pagedown1(false, false));
    assert_eq!(d.oy, 6);
    // Paged to the bottom with scroll_exit, the mode ends.
    for _ in 0..5 {
        assert!(!d.pagedown1(false, true));
    }
    assert!(d.pagedown1(false, true));
    assert_eq!(d.oy, 0);
}

#[test]
fn words_move_by_separators() {
    let gd = grid(30, 2, &["one two-three four", ""], &[]);
    let mut d = mode(gd, ModeKeys::Emacs);
    d.cursor_next_word(" -");
    assert_eq!(d.cx, 4);
    d.cursor_next_word_end(" -", false);
    // emacs: just after the word.
    assert_eq!(d.cx, 7);
    d.cursor_previous_word(" -", true);
    assert_eq!(d.cx, 4);
}

#[test]
fn jump_to_character() {
    let gd = grid(30, 2, &["abc,def,ghi", ""], &[]);
    let mut d = mode(gd, ModeKeys::Emacs);
    d.jumpchar = Some(Utf8Data::one(b','));
    d.cursor_jump();
    assert_eq!(d.cx, 3);
    d.cursor_jump();
    assert_eq!(d.cx, 7);
    d.cursor_jump_back();
    assert_eq!(d.cx, 3);
    d.cx = 0;
    d.cursor_jump_to();
    assert_eq!(d.cx, 2);
}

#[test]
fn text_search_up_and_down() {
    let gd = grid(20, 4, &["foo bar", "baz foo", "nothing", "end foo"], &[]);
    let mut d = mode(gd, ModeKeys::Emacs);
    d.cy = 3;
    d.searchstr = Some("foo".into());
    assert!(d.search_up(false));
    assert_eq!((d.cx, d.cy), (4, 1));
    assert!(d.search_up(false));
    assert_eq!((d.cx, d.cy), (0, 0));
    // Round to the bottom.
    assert!(d.search_up(false));
    assert_eq!((d.cx, d.cy), (4, 3));
    // Down in emacs leaves the cursor after the match.
    d.cx = 0;
    d.cy = 0;
    assert!(d.search_down(false));
    assert_eq!((d.cx, d.cy), (3, 0));
    assert_eq!(d.match_at_cursor().as_deref(), Some("foo"));
}

#[test]
fn search_counts_every_match() {
    let gd = grid(20, 4, &["foo bar", "baz foo", "nothing", "end foo"], &[]);
    let mut d = mode(gd, ModeKeys::Emacs);
    d.cy = 2;
    d.searchstr = Some("foo".into());
    assert!(d.search_up(false));
    assert_eq!(d.searchcount, 3);
    assert!(!d.searchmore);
}

#[test]
fn search_ignores_case_for_lower_case() {
    let gd = grid(20, 2, &["Hello there", ""], &[]);
    let mut d = mode(gd, ModeKeys::Vi);
    d.cy = 1;
    d.searchstr = Some("hello".into());
    assert!(d.search_up(false));
    assert_eq!((d.cx, d.cy), (0, 0));
    d.cy = 1;
    d.searchstr = Some("HELLO".into());
    d.clear_marks();
    assert!(!d.search_up(false));
}

#[test]
fn regex_search_and_marks() {
    let gd = grid(20, 3, &["ab12 cd345", "x9", ""], &[]);
    let mut d = mode(gd, ModeKeys::Vi);
    d.cy = 2;
    d.searchstr = Some("[0-9]+".into());
    assert!(d.search_up(true));
    assert_eq!((d.cx, d.cy), (1, 1));
    assert!(d.search_up(true));
    assert_eq!((d.cx, d.cy), (7, 0));
    let marks = d.searchmark.as_ref().unwrap();
    // Each match marked with its own number.
    assert_ne!(marks[2], 0);
    assert_eq!(marks[2], marks[3]);
    assert_ne!(marks[7], marks[2]);
    assert_eq!(marks[4], 0);
    assert_eq!(d.match_at_cursor().as_deref(), Some("345"));
}

#[test]
fn regex_across_a_wrapped_line() {
    let gd = grid(5, 3, &["abcde", "fghij", "klm"], &[0]);
    let mut d = mode(gd, ModeKeys::Vi);
    d.cy = 2;
    d.searchstr = Some("d.*g".into());
    assert!(d.search_up(true));
    assert_eq!((d.cx, d.cy), (3, 0));
    assert_eq!(d.match_at_cursor().as_deref(), Some("defg"));
}

#[test]
fn caret_matches_only_at_a_line_start() {
    let gd = grid(20, 2, &["aa aa", ""], &[]);
    let mut d = mode(gd, ModeKeys::Vi);
    d.cy = 1;
    d.searchstr = Some("^aa".into());
    assert!(d.search_up(true));
    assert_eq!((d.cx, d.cy), (0, 0));
    // The only match again, round the grid.
    assert!(d.search_up(true));
    assert_eq!((d.cx, d.cy), (0, 0));
}

#[test]
fn wide_characters_search_and_copy() {
    let gd = grid(20, 2, &["a日本b", ""], &[]);
    let mut d = mode(gd, ModeKeys::Vi);
    d.cy = 1;
    d.searchstr = Some("本b".into());
    assert!(d.search_up(false));
    assert_eq!((d.cx, d.cy), (3, 0));
    d.clear_marks();
    d.cx = 0;
    d.cy = 0;
    d.start_selection();
    d.cx = 5;
    d.update_selection(true, false);
    assert_eq!(text(&d), "a日本b");
}

#[test]
fn search_string_cells() {
    let g = search::search_grid("a日\tb").unwrap();
    assert_eq!(g.sx, 5);
    assert_eq!(g.get_cell(1, 0).data.width, 2);
    assert!(g.get_cell(2, 0).flags & crate::screen::grid::flag::PADDING != 0);
    assert_eq!(g.get_cell(3, 0).data.data[0], b'\t');
    assert!(search::search_grid("\x01\x02").is_none());
}

#[test]
fn other_end_swaps() {
    let gd = grid(20, 3, &["abcdef", "ghijkl", ""], &[]);
    let mut d = mode(gd, ModeKeys::Emacs);
    d.cx = 1;
    d.start_selection();
    d.cx = 3;
    d.cy = 1;
    d.update_selection(true, false);
    d.other_end();
    assert_eq!((d.cx, d.cy), (1, 0));
    assert_eq!(d.cursordrag, CursorDrag::Sel);
    // Moving now moves the start.
    d.cursor_right(false);
    d.update_selection(true, false);
    assert_eq!(text(&d), "cdef\nghi");
}

#[test]
fn select_line_and_word() {
    let gd = grid(30, 2, &["  alpha beta gamma", ""], &[]);
    let mut d = mode(gd, ModeKeys::Emacs);
    d.cx = 9;
    d.lineflag = LineSel::LeftRight;
    d.selflag = SelMode::Word;
    d.separators = " ".into();
    d.dx = d.cx;
    d.dy = 0;
    d.cursor_previous_word(" ", false);
    assert_eq!(d.cx, 8);
    d.selrx = d.cx;
    d.selry = 0;
    d.start_selection();
    d.cursor_next_word_end(" ", true);
    assert_eq!(text(&d), "beta");
}

#[test]
fn mark_jumps_back_and_forth() {
    let lines: Vec<String> = (0..10).map(|i| format!("line {i}")).collect();
    let refs: Vec<&str> = lines.iter().map(String::as_str).collect();
    let gd = grid(10, 3, &refs, &[]);
    let mut d = mode(gd, ModeKeys::Emacs);
    d.mx = 2;
    d.my = 1;
    d.cx = 4;
    d.cy = 2;
    d.jump_to_mark();
    assert_eq!((d.cx, d.cy, d.oy), (2, 0, 6));
    assert_eq!((d.mx, d.my), (4, 9));
    d.jump_to_mark();
    assert_eq!((d.cx, d.cursor_line()), (4, 9));
}

#[test]
fn prompts_by_line_flags() {
    let lines: Vec<String> = (0..6).map(|i| format!("l{i}")).collect();
    let refs: Vec<&str> = lines.iter().map(String::as_str).collect();
    let mut gd = grid(10, 3, &refs, &[]);
    gd.get_line_mut(1).flags |= line_flag::START_PROMPT;
    gd.get_line_mut(4).flags |= line_flag::START_PROMPT;
    let mut d = mode(gd, ModeKeys::Emacs);
    d.cy = 2;
    d.cursor_prompt(false, false);
    assert_eq!(d.cursor_line(), 4);
    d.cursor_prompt(false, false);
    assert_eq!(d.cursor_line(), 1);
    assert_eq!((d.cy, d.oy), (0, 2));
}

/// A shell test's `[ "$(a)" = "$(b)" ]`: command substitution drops trailing newlines from both.
fn shell_eq(got: &str, want: &str) {
    assert_eq!(got.trim_end_matches('\n'), want.trim_end_matches('\n'), "copied {got:?}");
}

/// ordos's entry/regress/copy-mode-test-emacs.sh, command for command, on the grid its pane
/// holds: copy-mode-test.txt printed into a 40x10 pane with `tab-size manual` (a tab is one
/// cell of its width). Each `buffer show` is the text copy-selection copies, read here where
/// the paste buffer would take it (paste buffers need S3's server options).
#[test]
fn copy_mode_test_emacs() {
    let mut gd = grid(
        40,
        10,
        &["A line of words", "", "Another line...", "... @nd then $ym_bols[]{}", " ?? 500xyz"],
        &[],
    );
    let mut tab = DEFAULT_CELL;
    tab.set_tab(8);
    gd.set_cell(0, 1, &tab);
    for x in 1..8 {
        gd.set_padding(x, 1);
    }
    for (i, ud) in crate::screen::utf8::fromcstr("Indented line").into_iter().enumerate() {
        let mut gc = DEFAULT_CELL;
        gc.data = ud;
        gd.set_cell(8 + i as u32, 1, &gc);
    }

    let mut core = crate::command::testing::core();
    // The global word-separators as the table makes it, then set as the script sets it.
    let entry = crate::options::table_find(&core, "word-separators").unwrap();
    crate::options::default(&mut core, crate::options::Place::GlobalSession, entry);
    crate::options::set_string(&mut core, crate::options::Place::GlobalSession, "word-separators", false, "");
    let mut d = mode(gd, ModeKeys::Emacs);
    d.cx = 14;
    d.cy = 8;

    let session = Some(SessionId(1));
    let mut run = |d: &mut CopyMode, words: &[&str]| {
        let cmd = crate::ui::ModeCommand {
            words: words.iter().map(|w| w.to_string()).collect(),
            session,
            ..Default::default()
        };
        d.run_words(&mut core, &cmd)
    };
    // copy-selection: the selection's text (the new buffer, if any), then no selection.
    let mut buffer = String::new();
    let mut copy = |d: &mut CopyMode, buffer: &mut String| {
        if let Some(b) = d.get_selection() {
            *buffer = String::from_utf8(b).unwrap();
        }
        d.clear_selection();
    };

    run(&mut d, &["history-top"]);
    run(&mut d, &["start-of-line"]);

    // previous-word and previous-space don't go past the start of the text.
    run(&mut d, &["begin-selection"]);
    run(&mut d, &["previous-word"]);
    run(&mut d, &["previous-space"]);
    run(&mut d, &["previous-word"]);
    copy(&mut d, &mut buffer);
    shell_eq(&buffer, "");

    // next-word-end doesn't skip one-letter words.
    run(&mut d, &["next-word-end"]);
    run(&mut d, &["begin-selection"]);
    run(&mut d, &["previous-word"]);
    copy(&mut d, &mut buffer);
    shell_eq(&buffer, "A");

    // next-word-end wraps round indented line breaks.
    run(&mut d, &["next-word"]);
    run(&mut d, &["next-word"]);
    run(&mut d, &["next-word"]);
    run(&mut d, &["begin-selection"]);
    run(&mut d, &["next-word-end"]);
    run(&mut d, &["next-word-end"]);
    copy(&mut d, &mut buffer);
    shell_eq(&buffer, "words\n\tIndented");

    // next-word wraps round unindented line breaks.
    run(&mut d, &["next-word"]);
    run(&mut d, &["begin-selection"]);
    run(&mut d, &["next-word"]);
    copy(&mut d, &mut buffer);
    shell_eq(&buffer, "line\n");

    // next-word-end treats periods as letters.
    run(&mut d, &["next-word"]);
    run(&mut d, &["begin-selection"]);
    run(&mut d, &["next-word-end"]);
    copy(&mut d, &mut buffer);
    shell_eq(&buffer, "line...");

    // previous-word and next-word treat periods as letters.
    run(&mut d, &["previous-word"]);
    run(&mut d, &["begin-selection"]);
    run(&mut d, &["next-word"]);
    copy(&mut d, &mut buffer);
    shell_eq(&buffer, "line...\n");

    // previous-space and next-space treat periods as letters.
    run(&mut d, &["previous-space"]);
    run(&mut d, &["begin-selection"]);
    run(&mut d, &["next-space"]);
    copy(&mut d, &mut buffer);
    shell_eq(&buffer, "line...\n");

    // next-word and next-word-end treat other symbols as letters.
    run(&mut d, &["begin-selection"]);
    run(&mut d, &["next-word"]);
    run(&mut d, &["next-word"]);
    run(&mut d, &["next-word-end"]);
    run(&mut d, &["next-word-end"]);
    copy(&mut d, &mut buffer);
    shell_eq(&buffer, "... @nd then $ym_bols[]{}");

    // previous-word treats other symbols as letters, and next-word wraps round for indented
    // symbols.
    run(&mut d, &["previous-word"]);
    run(&mut d, &["begin-selection"]);
    run(&mut d, &["next-word"]);
    copy(&mut d, &mut buffer);
    shell_eq(&buffer, "$ym_bols[]{}\n ");

    // next-word-end treats digits as letters.
    run(&mut d, &["next-word-end"]);
    run(&mut d, &["begin-selection"]);
    run(&mut d, &["next-word-end"]);
    copy(&mut d, &mut buffer);
    shell_eq(&buffer, " 500xyz");

    // previous-word treats digits as letters.
    run(&mut d, &["begin-selection"]);
    run(&mut d, &["previous-word"]);
    copy(&mut d, &mut buffer);
    shell_eq(&buffer, "500xyz");

    // next-word and next-word-end stop at the end of the text.
    run(&mut d, &["begin-selection"]);
    run(&mut d, &["next-word"]);
    run(&mut d, &["next-word-end"]);
    run(&mut d, &["next-word"]);
    run(&mut d, &["next-space"]);
    run(&mut d, &["next-space-end"]);
    copy(&mut d, &mut buffer);
    shell_eq(&buffer, "500xyz");
}

#[test]
fn selection_contains() {
    let sel = Selection {
        sx: 2,
        sy: 0,
        ex: 3,
        ey: 1,
        rectangle: false,
        modekeys: ModeKeys::Emacs,
        cell: DEFAULT_CELL,
        hidden: false,
    };
    assert!(!sel.contains(1, 0));
    assert!(sel.contains(2, 0));
    assert!(sel.contains(10, 0));
    assert!(sel.contains(0, 1));
    assert!(sel.contains(2, 1));
    assert!(!sel.contains(3, 1));
    let rect = Selection { rectangle: true, ..sel };
    assert!(!rect.contains(10, 0));
    assert!(rect.contains(3, 1));
    assert!(!rect.contains(4, 1));
}
