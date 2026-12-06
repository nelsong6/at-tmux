//! server-window.c's behaviour, pinned.

use super::*;
use at_language::{MouseAction as WA, MouseButton as WB};
use std::cell::RefCell;

fn text(t: &str, shift: bool, meta: bool, ctrl: bool) -> Key {
    Key {
        shift,
        meta,
        ctrl,
        keypad: false,
        key: Some(key::Key::Text(t.into())),
    }
}

fn named(n: NamedKey, shift: bool, ctrl: bool) -> Key {
    Key {
        shift,
        meta: false,
        ctrl,
        keypad: false,
        key: Some(key::Key::Named(n as i32)),
    }
}

#[test]
fn typed_keys_become_the_cores_keys() {
    assert_eq!(key_code(&text("a", false, false, false)), b'a' as u64);
    // C-A is a with Ctrl, as tty-keys.c makes ^A.
    assert_eq!(key_code(&text("A", false, false, true)), b'a' as u64 | KEYC_CTRL);
    assert_eq!(key_code(&text("x", false, true, false)), b'x' as u64 | KEYC_META);
    // Shift on text is in the text.
    assert_eq!(key_code(&text("A", true, false, false)), b'A' as u64);
    assert_eq!(key_code(&named(NamedKey::KeyEnter, false, false)), C0_CR);
    assert_eq!(key_code(&named(NamedKey::KeyTab, true, false)), C0_HT | KEYC_SHIFT);
    assert_eq!(key_code(&named(NamedKey::KeyEscape, false, false)), C0_ESC);
    assert_eq!(key_code(&named(NamedKey::KeyWin, false, false)), KEYC_WIN);
    assert_eq!(key_code(&named(NamedKey::KeyBackspace, false, true)), KEYC_BSPACE | KEYC_CTRL);
    assert_eq!(key_code(&named(NamedKey::KeyKpPeriod, false, false)), KEYC_KP_PERIOD);
    assert_eq!(key_code(&named(NamedKey::KeyNone, false, false)), KEYC_UNKNOWN);
    assert_eq!(key_code(&text("", false, false, false)), KEYC_NONE);
    assert_eq!(
        key_code(&Key {
            key: None,
            ..text("a", false, false, false)
        }),
        KEYC_UNKNOWN
    );
}

#[test]
fn named_keys_from_backspace_on_follow_the_cores_order() {
    // F1 is the key after Backspace in both orders.
    assert_eq!(key_code(&named(NamedKey::KeyF1, false, false)), KEYC_BSPACE + 1);
    assert_eq!(KEYC_KP_PERIOD - KEYC_BSPACE, (NamedKey::KeyKpPeriod as i32 - NamedKey::KeyBackspace as i32) as u64);
}

#[test]
fn text_beyond_ascii_is_its_utf8_character() {
    use ordos_sessions::screen::utf8;
    let k = key_of_text("é");
    assert_ne!(k, KEYC_UNKNOWN);
    let back = utf8::to_data(k as u32);
    assert_eq!(back.bytes(), "é".as_bytes());
    // The C reads one character and stops there: what follows it is ignored.
    assert_eq!(key_of_text("\u{e9}\u{e9}"), k);
    assert_eq!(key_of_text("\u{1f600}x"), key_of_text("\u{1f600}"));
    // Longer than a character can be: unknown.
    assert_eq!(key_of_text(&"\u{1f600}".repeat(9)), KEYC_UNKNOWN);
}

#[test]
fn mouse_events_map_button_and_action() {
    let m = |b: WB, a: WA| {
        window_mouse(&at_language::Mouse {
            col: 3,
            row: 4,
            button: b as i32,
            action: a as i32,
            shift: true,
            meta: false,
            ctrl: true,
        })
    };
    let w = m(WB::Left, WA::MousePress);
    assert_eq!((w.button, w.action), (sc::MouseButton::Left, sc::MouseAction::Press));
    assert_eq!((w.col, w.row, w.shift, w.meta, w.ctrl), (3, 4, true, false, true));
    assert_eq!(m(WB::WheelLeft, WA::MouseMotion).button, sc::MouseButton::WheelLeft);
    assert_eq!(m(WB::MouseButton11, WA::MouseRelease).button, sc::MouseButton::B11);
    assert_eq!(m(WB::MouseButton11, WA::MouseRelease).action, sc::MouseAction::Release);
    assert_eq!(m(WB::None, WA::MouseMotion).button, sc::MouseButton::None);
}

#[test]
fn attach_runs_session_new_or_attach() {
    let a = |session: &str, create: bool| Attach {
        session: session.into(),
        create,
        ..Default::default()
    };
    assert_eq!(attach_words(&a("main", true)), ["session", "new", "-A", "-s", "main"]);
    assert_eq!(attach_words(&a("", true)), ["session", "new"]);
    assert_eq!(attach_words(&a("main", false)), ["session", "attach", "-t", "main"]);
    assert_eq!(attach_words(&a("", false)), ["session", "attach"]);
    // The language reads each as a request.
    for w in [a("main", true), a("", false)] {
        assert!(at_language::words::parse(&attach_words(&w)).is_ok());
    }
}

#[test]
fn a_picture_is_written_only_to_a_full_path() {
    assert!(!full_path("pic.png"));
    assert!(!full_path("./pic.png"));
    if cfg!(windows) {
        assert!(full_path("C:\\x\\pic.png"));
        assert!(full_path("d:/pic.png"));
        assert!(full_path("\\\\nas\\share\\pic.png"));
        assert!(!full_path("C:pic.png"));
        assert!(!full_path("/pic.png"));
    } else {
        assert!(full_path("/tmp/pic.png"));
    }
}

/// A core with one window client drawing through cells.
fn core_with_window() -> (Core, ClientId) {
    let mut core = Core::new(ordos_platform::reactor::Reactor::new());
    let c = ClientId(4);
    core.clients.insert(c, ordos_sessions::server::client::Client::new(c, None));
    core.clients.get_mut(&c).unwrap().flags |= ordos_sessions::server::client::flags::CLIENT_CELLS;
    create_cells(&mut core, c);
    (core, c)
}

thread_local! {
    static WAITED: RefCell<Vec<(u64, Result<Answer, String>)>> = const { RefCell::new(Vec::new()) };
}

fn waited(_: &mut Core, ticket: u64, result: Result<Answer, String>) {
    WAITED.with(|w| w.borrow_mut().push((ticket, result)));
}

fn taken() -> Vec<(u64, Result<Answer, String>)> {
    WAITED.with(|w| std::mem::take(&mut *w.borrow_mut()))
}

fn shown_of(a: &Result<Answer, String>) -> Option<(u64, u64)> {
    match a {
        Ok(Answer {
            answer: Some(answer::Answer::Shown(s)),
        }) => Some((s.through, s.native)),
        _ => None,
    }
}

#[test]
fn a_held_wait_shown_is_answered_once_the_window_shows_the_last_draw() {
    let (mut core, c) = core_with_window();
    core.registry.wait_answered = Some(waited);
    taken();
    // Nothing drawn yet: answered at the pass's end with 0.
    held_carried(&mut core, 7, c, true);
    link(&mut core).shown_waits[0].moved_picture = false;
    shown_sent(&mut core);
    let t = taken();
    assert_eq!(t.len(), 1);
    assert_eq!((t[0].0, shown_of(&t[0].1)), (7, Some((0, 0))));

    // Two Draws sent, one shown: the wait holds for the second.
    seams::with_cells(&mut core, c, |cells, _| cells.set_numbering(2, 1, 0));
    held_carried(&mut core, 8, c, true);
    shown_sent(&mut core);
    assert!(taken().is_empty());
    assert_eq!(link(&mut core).shown_waits[0].through, 2);
    // The window says it showed 2.
    let shown = ToSessions {
        id: 0,
        caller: None,
        message: Some(to_sessions::Message::Window(FromWindow {
            message: Some(from_window::Message::Shown(Shown { through: 2, native: 99 })),
        })),
    };
    assert!(dispatch(&mut core, c, &shown.encode_to_vec()));
    let t = taken();
    assert_eq!((t[0].0, shown_of(&t[0].1)), (8, Some((2, 99))));
}

#[test]
fn a_picture_a_move_cut_is_told_to_ask_again() {
    let (mut core, c) = core_with_window();
    core.registry.wait_answered = Some(waited);
    taken();
    held_carried(&mut core, 3, c, false);
    shown_sent(&mut core);
    let t = taken();
    assert_eq!(t[0].0, 3);
    assert_eq!(
        t[0].1.as_ref().unwrap_err(),
        "ordos moved while the window was taking the picture; ask again"
    );
}

#[test]
fn a_lost_window_fails_its_waits() {
    let (mut core, c) = core_with_window();
    core.registry.wait_answered = Some(waited);
    taken();
    held_carried(&mut core, 5, c, true);
    client_lost(&mut core, c);
    let t = taken();
    assert_eq!(t[0].1.as_ref().unwrap_err(), "the window went before it showed what was drawn");
    assert!(link(&mut core).shown_waits.is_empty());
}

#[test]
fn pictures_are_answered_oldest_first_and_stale_ones_dropped() {
    let (mut core, c) = core_with_window();
    core.registry.wait_answered = Some(waited);
    taken();
    // One stale (from before a move), then one asked by a tool.
    pictures_stale(&mut core, c, 1);
    link(&mut core).picture_waits.push(PictureWait {
        asker: Some(Asker::Held(11)),
        client: c,
        file: "C:\\p.png".into(),
        through: 0,
        asked: false,
    });
    seams::with_cells(&mut core, c, |cells, _| cells.set_numbering(4, 0, 0));
    shown_sent(&mut core);
    // The ask went to the window with its mark (the frame leaves through tty::draw).
    let ask = link(&mut core).picture_waits[1].clone();
    assert_eq!((ask.through, ask.asked), (4, true));
    assert_eq!(pictures_asked(&mut core, c), 2);
    let taken_msg = |through| PictureTaken {
        through,
        width: 10,
        height: 20,
        file: "C:\\p.png".into(),
        error: String::new(),
    };
    // The first answer is the stale one's: nobody is told.
    picture_taken(&mut core, c, &taken_msg(1));
    assert!(taken().is_empty());
    // An older frame than drawn fails.
    picture_taken(&mut core, c, &taken_msg(3));
    let t = taken();
    assert_eq!(t[0].0, 11);
    assert!(t[0].1.as_ref().unwrap_err().starts_with("the window wrote a frame older"));
    assert_eq!(pictures_asked(&mut core, c), 0);
}

#[test]
fn a_cancelled_held_picture_already_asked_stays_stale() {
    let (mut core, c) = core_with_window();
    link(&mut core).picture_waits.push(PictureWait {
        asker: Some(Asker::Held(2)),
        client: c,
        file: "/p".into(),
        through: 1,
        asked: true,
    });
    link(&mut core).picture_waits.push(PictureWait {
        asker: Some(Asker::Held(2)),
        client: c,
        file: "/q".into(),
        through: 0,
        asked: false,
    });
    held_cancel(&mut core, 2);
    let w = &link(&mut core).picture_waits;
    assert_eq!(w.len(), 1);
    assert_eq!(w[0].asker, None);
}

#[test]
fn the_waiter_gives_a_held_wait_its_ticket() {
    let (mut core, c) = core_with_window();
    link(&mut core).shown_waits.push(ShownWait {
        asker: Asker::HeldPending,
        moved_picture: false,
        client: c,
        through: 0,
    });
    let mut w = ShownWaiter;
    assert!(w.handles(&WaitOn::Shown { window: c.0, shown: true }));
    assert!(!w.handles(&WaitOn::Move(1)));
    assert!(matches!(
        w.wait(&mut core, 9, &WaitOn::Shown { window: c.0, shown: true }),
        Waited::Later
    ));
    assert_eq!(link(&mut core).shown_waits[0].asker, Asker::Held(9));
    // None pending for a picture: answered now.
    assert!(matches!(
        w.wait(&mut core, 10, &WaitOn::Shown { window: c.0, shown: false }),
        Waited::Now(Err(_))
    ));
}

#[test]
fn a_message_that_isnt_a_windows_is_refused() {
    let (mut core, c) = core_with_window();
    assert!(!dispatch(&mut core, c, b"\xff\xff"));
    // A window that attaches twice.
    let attach = ToSessions {
        id: 0,
        caller: None,
        message: Some(to_sessions::Message::Window(FromWindow {
            message: Some(from_window::Message::Attach(Attach::default())),
        })),
    };
    assert!(!dispatch(&mut core, c, &attach.encode_to_vec()));
    // A client that isn't a window sends a window's message.
    let d = ClientId(5);
    core.clients.insert(d, ordos_sessions::server::client::Client::new(d, None));
    let focus = ToSessions {
        id: 0,
        caller: None,
        message: Some(to_sessions::Message::Window(FromWindow {
            message: Some(from_window::Message::Focus(at_language::Focus { focused: true })),
        })),
    };
    assert!(!dispatch(&mut core, d, &focus.encode_to_vec()));
}

#[test]
fn the_move_carries_what_a_window_was_told() {
    let (mut core, c) = core_with_window();
    seams::with_cells(&mut core, c, |cells, _| {
        cells.set_palette(&[0x112233]);
        cells.set_numbering(9, 8, 77);
    });
    {
        let r = at::record(&mut core, c).unwrap();
        r.spare = 4;
        r.spare_sent = true;
        r.background = Some("rain".into());
        r.background_sent = true;
        r.effects = vec!["rain".into(), "stars".into()];
    }
    link(&mut core).picture_waits.push(PictureWait {
        asker: None,
        client: c,
        file: String::new(),
        through: 1,
        asked: true,
    });
    let mut w = Writer::new();
    WindowPart.save(&mut core, &mut w).unwrap();

    // The new build: the same client, a window, no cells yet.
    let (mut new, _) = core_with_window();
    new.clients.get_mut(&c).unwrap().tty.backend = None;
    let mut r = Reader::new(&w.bytes);
    WindowPart.restore(&mut new, &mut r, 1).unwrap();
    assert_eq!(r.left(), 0);
    let (palette, numbers) = seams::with_cells(&mut new, c, |cells, _| {
        (cells.palette(0), (cells.update, cells.shown, cells.native))
    })
    .unwrap();
    assert_eq!(palette, cells::colour_rgb(0x112233));
    assert_eq!(numbers, (9, 8, 77));
    let rec = at::find(&new, c).unwrap();
    assert_eq!((rec.spare, rec.spare_sent), (4, true));
    assert_eq!(rec.background.as_deref(), Some("rain"));
    assert_eq!(rec.effects, ["rain", "stars"]);
    assert_eq!(pictures_asked(&mut new, c), 1);

    // A window that already has cells can't be taken over twice.
    let mut r = Reader::new(&w.bytes);
    assert!(WindowPart.restore(&mut new, &mut r, 1).is_err());
}
