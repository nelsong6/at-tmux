//! The escape-code terminal against a real core: what a client is sent at start, for cursor
//! moves, attributes and colours, wrapping, selections and a pane's line, and how a reply it
//! sends is read.

use super::out::T;
use super::{flags as tf, term};
use crate::command::testing;
use crate::draw::TermCode;
use crate::ids::{ClientId, PaneId};
use crate::screen::colour::{attr, COLOUR_FLAG_256};
use crate::screen::grid::DEFAULT_CELL;
use crate::screen::Screen;
use crate::Core;

fn opened() -> (Core, ClientId) {
    let mut core = testing::core();
    crate::options::fill_globals(&mut core);
    let s = testing::session(&mut core, 0, "s", 0);
    testing::tab(&mut core, s, 0, 0, "w", 0, 1);
    let c = testing::client(&mut core, 1, "client-1", Some(s));
    core.clients.get_mut(&c).unwrap().term_name = "ordos-256color".to_string();
    super::open(&mut core, c).unwrap();
    (core, c)
}

fn take(core: &mut Core, c: ClientId) -> String {
    let out = std::mem::take(&mut core.clients.get_mut(&c).unwrap().tty.output);
    String::from_utf8_lossy(&out).into_owned()
}

#[test]
fn a_terminal_is_started_as_the_c_starts_it() {
    let (mut core, c) = opened();
    let t = &core.clients[&c].tty;
    assert!(t.flags & tf::OPENED != 0 && t.flags & tf::STARTED != 0);
    assert!(t.term.as_ref().unwrap().flags & term::flags::VT100LIKE != 0);
    let out = take(&mut core, c);
    // Alternate screen, keypad, clear, the mouse off, bracketed paste, theme updates.
    assert!(
        out.starts_with("\x1b[?1049h\x1b[22;0;0t\x1b[?1h\x1b=\x1b[H\x1b[2J"),
        "{out:?}"
    );
    assert!(out.contains("\x1b[?1000l\x1b[?1002l\x1b[?1003l\x1b[?1006l\x1b[?1005l"));
    assert!(out.contains("\x1b[?2004h"));
    assert!(out.contains("\x1b[?2031h"));
    if cfg!(windows) {
        // The cell size is asked at once, and the client sizes no window until it answers.
        assert!(out.ends_with("\x1b[14t"), "{out:?}");
        let t = &core.clients[&c].tty;
        assert!(t.flags & tf::WINSIZEQUERY != 0 && t.flags & tf::CELLWAIT != 0);
    }
    // The start requests.
    super::send_requests(&mut core, c);
    assert_eq!(
        take(&mut core, c),
        "\x1b[c\x1b[>c\x1b[>q\x1b]10;?\x1b\\\x1b]11;?\x1b\\"
    );
}

#[test]
fn the_cursor_moves_the_cheapest_way() {
    let (mut core, c) = opened();
    take(&mut core, c);
    let mut t = T::new(&mut core, c).unwrap();
    t.cursor(0, 0);
    // Already there after the start's invalidate: nothing.
    t.cursor(5, 0);
    t.cursor(0, 1);
    t.cursor(4, 1);
    t.cursor(3, 1);
    t.cursor(10, 10);
    t.cursor(10, 9);
    t.cursor(200, 9);
    // The start left the position unknown (its region reset), so the first move is absolute;
    // x past the edge is clamped to 79.
    assert_eq!(
        take(&mut core, c),
        "\x1b[1;1H\x1b[5C\r\n\x1b[4C\x08\x1b[11;11H\x1b[A\x1b[69C"
    );
}

#[test]
fn attributes_and_colours_change_only_what_changed() {
    let (mut core, c) = opened();
    take(&mut core, c);
    let mut t = T::new(&mut core, c).unwrap();
    let mut gc = DEFAULT_CELL;
    gc.fg = 1;
    gc.attr = attr::BRIGHT;
    t.attributes(&gc, &DEFAULT_CELL, None, None);
    t.attributes(&gc, &DEFAULT_CELL, None, None);
    let mut gc2 = gc;
    gc2.bg = 200 | COLOUR_FLAG_256;
    t.attributes(&gc2, &DEFAULT_CELL, None, None);
    // Dropping bold resets everything, then sets the colours again.
    let mut gc3 = gc2;
    gc3.attr = 0;
    t.attributes(&gc3, &DEFAULT_CELL, None, None);
    assert_eq!(
        take(&mut core, c),
        "\x1b[31m\x1b[1m\x1b[48;5;200m\x1b(B\x1b[m\x1b[31m\x1b[48;5;200m"
    );
}

#[test]
fn characters_move_the_cursor_and_wrap() {
    let (mut core, c) = opened();
    take(&mut core, c);
    let mut t = T::new(&mut core, c).unwrap();
    t.cursor(78, 0);
    t.putc(b'a');
    t.putc(b'b');
    assert_eq!((t.tty_ref().cx, t.tty_ref().cy), (80, 0));
    t.putc(b'c');
    assert_eq!((t.tty_ref().cx, t.tty_ref().cy), (1, 1));
    t.putn("\u{1F600}".as_bytes(), 2);
    assert_eq!(t.tty_ref().cx, 3);
    assert_eq!(take(&mut core, c), "\x1b[1;79Habc\u{1F600}");
}

#[test]
fn a_selection_reaches_the_clipboard_with_the_clipboard_feature() {
    let (mut core, c) = opened();
    take(&mut core, c);
    super::set_selection(&mut core, c, "c", b"hi");
    assert_eq!(take(&mut core, c), "", "no Ms without the feature");
    let feat = core.clients[&c].term_features;
    let mut f = feat;
    super::features::add(&mut f, "clipboard", ",");
    core.clients.get_mut(&c).unwrap().term_features = f;
    super::update_features(&mut core, c);
    assert!(core.clients[&c]
        .tty
        .term
        .as_ref()
        .unwrap()
        .has(TermCode::Ms));
    take(&mut core, c);
    super::set_selection(&mut core, c, "c", b"hi");
    assert_eq!(take(&mut core, c), "\x1b]52;c;aGk=\x07");
}

#[test]
fn a_pane_line_is_drawn_in_runs() {
    let (mut core, c) = opened();
    let p = PaneId(0);
    {
        let wp = core.panes.get_mut(&p).unwrap();
        wp.base = Screen::new(80, 24, 0);
        let mut gc = DEFAULT_CELL;
        for (x, ch) in "hello".bytes().enumerate() {
            gc.data = crate::screen::Utf8Data::one(ch);
            wp.base.grid.set_cell(x as u32, 0, &gc);
        }
        gc.fg = 2;
        for (x, ch) in "go".bytes().enumerate() {
            gc.data = crate::screen::Utf8Data::one(ch);
            wp.base.grid.set_cell(6 + x as u32, 0, &gc);
        }
    }
    take(&mut core, c);
    let mut t = T::new(&mut core, c).unwrap();
    t.draw_line(
        super::cmd::Src::Pane(p),
        0,
        0,
        80,
        0,
        3,
        &DEFAULT_CELL,
        None,
    );
    let out = take(&mut core, c);
    assert!(out.contains("hello"), "{out:?}");
    assert!(out.contains("\x1b[32mgo"), "{out:?}");
    // Drawn on row 3, the rest of the line cleared with EL.
    assert!(
        out.contains("\x1b[4;1H") || out.contains("\x1b[4d"),
        "{out:?}"
    );
    assert!(out.ends_with("\x1b[K") || out.contains("\x1b[K"), "{out:?}");
}

#[test]
fn a_primary_da_reply_adds_features_once() {
    let (mut core, c) = opened();
    take(&mut core, c);
    // The cell size already answered, so window sizing (S3, S8b's status lines) isn't run.
    core.clients.get_mut(&c).unwrap().tty.flags &= !(tf::CELLWAIT | tf::WINSIZEQUERY);
    super::input(&mut core, c, b"\x1b[?64;4;21;52c");
    let cl = &core.clients[&c];
    assert!(cl.tty.flags & tf::HAVEDA != 0);
    assert!(cl.tty.input.is_empty());
    let names = super::features::names(cl.term_features);
    assert!(
        names.contains("sixel") && names.contains("clipboard") && names.contains("margins"),
        "{names}"
    );
    assert!(cl.tty.term.as_ref().unwrap().flags & term::flags::SIXEL != 0);
    // A second copy is read and dropped (TMUX-258).
    super::input(&mut core, c, b"\x1b[?62c");
    assert!(core.clients[&c].tty.input.is_empty());
}
