//! What tty-cells.c draws, pinned: each case is the C's behaviour for the same calls.

use super::*;
use at_language::draw_op::Op;
use ordos_sessions::draw::DrawBackend;

fn term(sx: u32, sy: u32) -> DrawTerminal {
    DrawTerminal {
        sx,
        sy,
        cx: 0,
        cy: 0,
        rupper: u32::MAX,
        rlower: u32::MAX,
        rleft: u32::MAX,
        rright: u32::MAX,
        mode: mode::CURSOR,
        ccolour: -1,
        started: true,
        ..Default::default()
    }
}

fn cells() -> Cells {
    Cells::new(ClientId(1))
}

/// The ToWindow messages in what was sent.
fn sent(c: &mut Cells) -> Vec<to_window::Message> {
    c.take_outgoing()
        .into_iter()
        .map(|b| match FromSessions::decode(b.as_slice()).unwrap().message {
            Some(from_sessions::Message::Window(tw)) => tw.message.unwrap(),
            other => panic!("not a window message: {other:?}"),
        })
        .collect()
}

fn runs(ops: &[DrawOp]) -> Vec<&Run> {
    ops.iter()
        .filter_map(|o| match o.op.as_ref()? {
            Op::Run(r) => Some(r),
            _ => None,
        })
        .collect()
}

fn text(r: &Run) -> String {
    r.cells.iter().map(|c| c.text.as_str()).collect()
}

#[test]
fn cells_at_the_cursor_make_one_run_and_move_it() {
    let mut c = cells();
    let mut dt = term(10, 3);
    c.putn(&mut dt, b"abc", 3);
    assert_eq!((dt.cx, dt.cy), (3, 0));
    let ops = c.pending();
    assert_eq!(ops.len(), 1);
    let r = runs(ops)[0];
    assert_eq!((r.row, r.col, text(r)), (0, 0, "abc".to_string()));
    assert_eq!(r.cells.len(), 3, "ASCII is a cell a byte");
    // A cell elsewhere starts another run.
    dt.cx = 5;
    c.put(&mut dt, "é".as_bytes(), 1);
    assert_eq!(runs(c.pending()).len(), 2);
}

#[test]
fn wide_or_non_ascii_text_is_one_cell() {
    let mut c = cells();
    let mut dt = term(10, 3);
    c.putn(&mut dt, "日".as_bytes(), 2);
    let r = runs(c.pending())[0];
    assert_eq!(r.cells.len(), 1);
    assert_eq!(r.cells[0].width, 2);
    assert_eq!(dt.cx, 2);
}

#[test]
fn a_new_pen_starts_a_new_run_with_its_style_and_link() {
    let mut c = cells();
    let mut dt = term(10, 3);
    c.put(&mut dt, b"a", 1);
    c.attributes(&DrawPen {
        attr: attr::BRIGHT | attr::UNDERSCORE_3,
        fg: 1,
        bg: COLOUR_FLAG_RGB | 0x102030,
        us: 0,
        link_uri: Some("https://x"),
        link_id: None,
    });
    c.put(&mut dt, b"b", 1);
    let rs = runs(c.pending());
    assert_eq!(rs.len(), 2);
    let st = rs[1].style.unwrap();
    assert!(st.bright);
    assert_eq!(st.underline, Underline::Curly as i32);
    assert_eq!(st.fg, Some(colour(1)));
    assert_eq!(st.bg.unwrap().value, 0x102030);
    assert_eq!(st.underline_colour.unwrap().kind, ColourKind::ColourDefault as i32);
    let link = rs[1].link.as_ref().unwrap();
    assert_eq!((link.uri.as_str(), link.id.as_str()), ("https://x", ""));
    // The same pen again changes nothing: the run goes on.
    c.attributes(&DrawPen {
        attr: attr::BRIGHT | attr::UNDERSCORE_3,
        fg: 1,
        bg: COLOUR_FLAG_RGB | 0x102030,
        us: 0,
        link_uri: Some("https://x"),
        link_id: Some(""),
    });
    c.put(&mut dt, b"c", 1);
    assert_eq!(runs(c.pending()).len(), 2);
}

#[test]
fn a_full_row_wraps_and_marks_the_run() {
    let mut c = cells();
    let mut dt = term(3, 2);
    c.putn(&mut dt, b"abcd", 4);
    let rs = runs(c.pending());
    assert_eq!(rs.len(), 2);
    assert!(rs[0].wraps);
    assert_eq!((rs[1].row, rs[1].col, text(rs[1])), (1, 0, "d".to_string()));
}

#[test]
fn wrapping_at_the_bottom_scrolls_the_region() {
    let mut c = cells();
    let mut dt = term(3, 2);
    dt.cy = 1;
    c.putn(&mut dt, b"abcd", 4);
    let ops = c.pending();
    match ops[1].op.as_ref().unwrap() {
        Op::Scroll(s) => assert_eq!((s.top, s.bottom, s.left, s.right, s.lines), (0, 1, 0, 2, 1)),
        o => panic!("{o:?}"),
    }
    assert_eq!((dt.cx, dt.cy), (1, 1));
}

#[test]
fn inside_left_and_right_margins_a_row_wraps_at_the_right_one() {
    let mut c = cells();
    let mut dt = term(10, 3);
    dt.margins = true;
    dt.rleft = 2;
    dt.rright = 4;
    dt.cx = 2;
    c.putn(&mut dt, b"abcd", 4);
    let rs = runs(c.pending());
    assert_eq!(text(rs[0]), "abc");
    assert!(rs[0].wraps);
    assert_eq!((rs[1].row, rs[1].col), (1, 2));
}

#[test]
fn erasing_codes_clear_rectangles() {
    let mut c = cells();
    let mut dt = term(10, 4);
    dt.cx = 3;
    dt.cy = 1;
    c.code(&mut dt, TermCode::El, 0, 0, None, None);
    c.code(&mut dt, TermCode::El1, 0, 0, None, None);
    c.code(&mut dt, TermCode::Ed, 0, 0, None, None);
    c.code(&mut dt, TermCode::Ech, 2, 0, None, None);
    let clears: Vec<_> = c
        .pending()
        .iter()
        .map(|o| match o.op.as_ref().unwrap() {
            Op::Clear(cl) => (cl.col, cl.row, cl.cols, cl.rows),
            o => panic!("{o:?}"),
        })
        .collect();
    assert_eq!(
        clears,
        vec![(3, 1, 7, 1), (0, 1, 4, 1), (3, 1, 7, 1), (0, 2, 10, 2), (3, 1, 2, 1)]
    );
    c.code(&mut dt, TermCode::Clear, 0, 0, None, None);
    assert_eq!((dt.cx, dt.cy), (0, 0));
}

#[test]
fn lines_and_cells_inserted_and_deleted_scroll_and_shift() {
    let mut c = cells();
    let mut dt = term(10, 5);
    dt.cy = 1;
    dt.cx = 4;
    c.code(&mut dt, TermCode::Il, 2, 0, None, None);
    c.code(&mut dt, TermCode::Dl1, 0, 0, None, None);
    c.code(&mut dt, TermCode::Ich, 3, 0, None, None);
    c.code(&mut dt, TermCode::Dch, 0, 0, None, None);
    let ops: Vec<_> = c.pending().iter().map(|o| o.op.clone().unwrap()).collect();
    assert!(matches!(&ops[0], Op::Scroll(s) if (s.top, s.bottom, s.lines) == (1, 4, -2)));
    assert!(matches!(&ops[1], Op::Scroll(s) if (s.top, s.bottom, s.lines) == (1, 4, 1)));
    assert!(matches!(&ops[2], Op::Shift(s) if (s.row, s.col, s.right, s.cells) == (1, 4, 9, 3)));
    assert!(matches!(&ops[3], Op::Shift(s) if s.cells == -1));
}

#[test]
fn reverse_index_scrolls_only_at_the_top() {
    let mut c = cells();
    let mut dt = term(10, 5);
    dt.cy = 2;
    c.code(&mut dt, TermCode::Ri, 0, 0, None, None);
    assert_eq!(dt.cy, 1);
    assert!(c.pending().is_empty());
    dt.cy = 0;
    c.code(&mut dt, TermCode::Ri, 0, 0, None, None);
    assert!(matches!(c.pending()[0].op, Some(Op::Scroll(s)) if s.lines == -1));
}

#[test]
fn a_line_feed_moves_down_or_scrolls_at_the_bottom() {
    let mut c = cells();
    let mut dt = term(10, 3);
    c.control(&mut dt, b'\n');
    assert_eq!(dt.cy, 1);
    c.control(&mut dt, b'\r');
    assert_eq!(dt.cy, 1, "only a line feed moves");
    dt.cy = 2;
    c.control(&mut dt, b'\n');
    assert!(matches!(c.pending()[0].op, Some(Op::Scroll(s)) if s.lines == 1));
}

#[test]
fn flush_sends_one_numbered_draw_with_the_cursor() {
    let mut c = cells();
    let mut dt = term(10, 3);
    c.putn(&mut dt, b"hi", 2);
    c.flush(&mut dt);
    let m = sent(&mut c);
    assert_eq!(m.len(), 1);
    let to_window::Message::Draw(d) = &m[0] else { panic!() };
    assert_eq!(d.update, 1);
    assert!(matches!(d.ops.last().unwrap().op, Some(Op::Cursor(cu)) if (cu.col, cu.row, cu.visible) == (2, 0, true)));
    assert!(c.pending().is_empty());
    // An unmoved cursor and nothing drawn: nothing sent.
    c.flush(&mut dt);
    assert!(sent(&mut c).is_empty());
    // A second Draw is numbered on.
    c.put(&mut dt, b"x", 1);
    c.flush(&mut dt);
    let m = sent(&mut c);
    let to_window::Message::Draw(d) = &m[0] else { panic!() };
    assert_eq!(d.update, 2);
}

#[test]
fn a_batch_waits_while_the_window_hasnt_taken_the_last() {
    let mut c = cells();
    let mut dt = term(10, 3);
    c.put(&mut dt, b"a", 1);
    dt.queued = 10;
    c.flush(&mut dt);
    assert!(sent(&mut c).is_empty());
    assert!(!c.pending().is_empty());
    dt.queued = 0;
    c.flush(&mut dt);
    assert_eq!(sent(&mut c).len(), 1);
    // Nor before drawing has started.
    c.put(&mut dt, b"b", 1);
    dt.started = false;
    c.flush(&mut dt);
    assert!(sent(&mut c).is_empty());
}

#[test]
fn far_behind_it_drops_the_batch_and_asks_for_a_block() {
    let mut c = cells();
    let mut dt = term(1, 1);
    // 1 + 1*1*8 = 9 cells is the limit.
    for _ in 0..9 {
        c.put(&mut dt, b"x", 1);
        dt.cx = 0;
    }
    assert_eq!(dt.block, None);
    c.put(&mut dt, b"x", 1);
    assert_eq!(dt.block, Some((9, BLOCK_INTERVAL)));
    assert!(dt.blocked);
    assert!(c.pending().is_empty());
    // Blocked, each call drawing nothing counts as discarding.
    dt.cx = 0;
    c.put(&mut dt, b"y", 1);
    assert_eq!(dt.discarding, 1);
    // And the cursor isn't sent.
    c.flush(&mut dt);
    assert!(sent(&mut c).is_empty());
}

#[test]
fn start_clears_unless_the_window_was_carried() {
    let mut c = cells();
    let mut dt = term(4, 2);
    c.start(&mut dt);
    assert!(c.speaks);
    assert!(matches!(c.pending()[0].op, Some(Op::Clear(cl)) if (cl.cols, cl.rows) == (4, 2)));
    let mut c = cells();
    dt.inherited = true;
    c.start(&mut dt);
    assert!(c.pending().is_empty());
    assert!(!dt.inherited, "taken");
}

#[test]
fn messages_of_their_own() {
    let mut c = cells();
    let mut dt = term(4, 2);
    c.title("t");
    c.path("/p");
    c.mouse_mode(mode::MOUSE_BUTTON | mode::MOUSE_STANDARD);
    c.code(&mut dt, TermCode::Bel, 0, 0, None, None);
    c.code(&mut dt, TermCode::Ms, 0, 0, Some("c"), Some("?"));
    c.code(&mut dt, TermCode::Ms, 0, 0, Some("c"), Some("data"));
    c.selection("c", b"text");
    c.raise();
    let m = sent(&mut c);
    assert_eq!(m[0], to_window::Message::Title(Title { text: "t".into() }));
    assert_eq!(m[1], to_window::Message::WorkingDirectory(WorkingDirectory { path: "/p".into() }));
    assert_eq!(m[2], to_window::Message::Mode(Mode { mouse: MouseMode::Button as i32 }));
    assert_eq!(m[3], to_window::Message::Bell(Bell {}));
    assert_eq!(m[4], to_window::Message::ClipboardGet(ClipboardGet { request: 1 }));
    assert_eq!(
        m[5],
        to_window::Message::ClipboardSet(ClipboardSet {
            targets: "c".into(),
            text: b"text".to_vec()
        })
    );
    assert_eq!(m[6], to_window::Message::Raise(Raise {}));
    assert_eq!(m.len(), 7);
}

#[test]
fn pictures_go_before_the_batch_and_drops_after_it() {
    let mut c = cells();
    let mut dt = term(4, 2);
    c.put(&mut dt, b"a", 1);
    let place = protocol::ImagePlace {
        id: 5,
        col: 0,
        row: 0,
        src_col: 0,
        src_row: 0,
        cols: 1,
        rows: 1,
    };
    c.at(&mut dt, &Msg::ImagePlace(place)).unwrap();
    assert!(matches!(c.pending()[1].op, Some(Op::ImagePlace(p)) if p.id == 5));
    c.at(&mut dt, &Msg::ImageDrop(5)).unwrap();
    let m = sent(&mut c);
    assert!(matches!(&m[0], to_window::Message::Draw(_)), "the batch first");
    assert_eq!(m[1], to_window::Message::ImageDrop(ImageDrop { id: 5 }));
    c.at(&mut dt, &Msg::SpareSpace(protocol::SPARE_NONE)).unwrap();
    c.at(&mut dt, &Msg::SpareSpace(3)).unwrap();
    let m = sent(&mut c);
    assert_eq!(m[0], to_window::Message::SpareSpace(SpareSpace { row: None }));
    assert_eq!(m[1], to_window::Message::SpareSpace(SpareSpace { row: Some(3) }));
    assert!(c.at(&mut dt, &Msg::Hello("v".into())).is_err());
}

#[test]
fn exit_flushes_then_says_why() {
    let mut c = cells();
    let mut dt = term(4, 2);
    c.put(&mut dt, b"a", 1);
    c.exit(&mut dt, &Leaving::Detached(Some("bye".into())));
    let m = sent(&mut c);
    assert!(matches!(&m[0], to_window::Message::Draw(_)));
    assert_eq!(
        m[1],
        to_window::Message::Exit(Exit {
            reason: ExitReason::ExitDetached as i32,
            message: "bye".into()
        })
    );
    c.exit(&mut dt, &Leaving::Replaced);
    assert!(matches!(&sent(&mut c)[0], to_window::Message::Exit(e) if e.reason == ExitReason::ExitReplaced as i32));
}

#[test]
fn colours_as_the_window_takes_them() {
    let k = |c: i32| {
        let c = colour(c);
        (c.kind, c.value)
    };
    let d = ColourKind::ColourDefault as i32;
    let i = ColourKind::ColourIndexed as i32;
    assert_eq!(k(-1), (d, 0));
    assert_eq!(k(8), (d, 0));
    assert_eq!(k(9), (d, 0));
    assert_eq!(k(3), (i, 3));
    assert_eq!(k(91), (i, 9));
    assert_eq!(k(107), (i, 15));
    assert_eq!(k(COLOUR_FLAG_256 | 200), (i, 200));
    assert_eq!(k(COLOUR_FLAG_RGB | 0xabcdef), (ColourKind::ColourRgb as i32, 0xabcdef));
    assert_eq!(k(50), (d, 0));
    assert_eq!(colour_rgb(0x112233), COLOUR_FLAG_RGB | 0x112233);
    assert_eq!(colour_indexed(0x1ff), COLOUR_FLAG_256 | 0xff);
}

#[test]
fn the_palette_is_the_windows_or_unknown() {
    let mut c = cells();
    assert_eq!(c.palette(3), -1);
    c.set_palette(&[0x010203, 0x040506]);
    assert_eq!(c.palette(1), COLOUR_FLAG_RGB | 0x040506);
    assert_eq!(c.palette(2), -1);
    assert_eq!(c.palette(300), -1);
}

#[test]
fn shown_never_goes_back() {
    let mut c = cells();
    c.set_shown(5, 9);
    c.set_shown(3, 10);
    assert_eq!((c.shown, c.native), (5, 10));
}

#[test]
fn the_backend_reaches_itself() {
    let mut b: Box<dyn DrawBackend> = Box::new(cells());
    assert_eq!(b.name(), "cells");
    assert!(b.as_any_mut().downcast_mut::<Cells>().is_some());
}
