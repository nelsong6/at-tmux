//! server-upgrade.c's records that don't need a running server or another process: each
//! written and read back, byte for byte where the C's layout is fixed, and the bridge's v5
//! client record.

use super::*;
use crate::command::testing;

#[test]
fn environments_round_trip_and_clear() {
    let mut env = Environment::default();
    env.set("A", 0, "1");
    env.set("B", 1, "two words");
    let mut w = Writer::new();
    save_environ(&mut w, &env);
    let mut back = Environment::default();
    back.set("C", 0, "gone");
    // A name with no value clears it.
    let mut o = Writer::new();
    o.u32(1);
    o.str(Some("C"));
    o.str(None);
    o.u32(0);
    let mut w2 = Writer::new();
    w2.obj(&o);
    restore_environ(&mut Reader::new(&w2.bytes), &mut back).unwrap();
    assert!(back.find("C").is_none_or(|e| e.value.is_none()));
    restore_environ(&mut Reader::new(&w.bytes), &mut back).unwrap();
    assert_eq!(
        back.find("A").and_then(|e| e.value.clone()).as_deref(),
        Some("1")
    );
    let b = back.find("B").unwrap();
    assert_eq!((b.value.as_deref(), b.flags), (Some("two words"), 1));
}

#[test]
fn tab_stops_as_bit_alloc_bits() {
    let mut tabs = vec![false; 20];
    tabs[0] = true;
    tabs[8] = true;
    tabs[19] = true;
    let bits = tabs_bits(&tabs, 20);
    assert_eq!(bits, vec![0x01, 0x01, 0x08]);
    assert_eq!(tabs_from_bits(&bits, 20), tabs);
    // A shorter record leaves the rest off; a longer one is cut to the screen.
    assert_eq!(
        tabs_from_bits(&[0xff], 10),
        [vec![true; 8], vec![false; 2]].concat()
    );
}

#[test]
fn wait_statuses_as_the_c() {
    use ordos_platform::process::ExitStatus as E;
    assert_eq!(status_raw(E::Exited(75)), 75 << 8);
    assert_eq!(status_raw(E::Signalled(9)), 9);
    assert_eq!(status_from_raw(75 << 8), E::Exited(75));
    assert_eq!(status_from_raw(15), E::Signalled(15));
    assert_eq!(status_from_raw(0), E::Exited(0));
}

#[test]
fn palettes_round_trip() {
    let mut p = crate::screen::colour::Palette::new();
    p.fg = 3;
    p.bg = -1;
    let mut w = Writer::new();
    save_palette(&mut w, &p);
    let mut q = crate::screen::colour::Palette::new();
    restore_palette(&mut Reader::new(&w.bytes), &mut q).unwrap();
    assert_eq!((q.fg, q.bg), (3, -1));
    assert!(q.palette.is_none());

    let mut pal = Box::new([0i32; 256]);
    pal[255] = 0x0100_0000 | 0x123456;
    p.palette = Some(pal);
    let mut w = Writer::new();
    save_palette(&mut w, &p);
    assert_eq!(w.bytes.len(), 4 + 4 + 4 + 1024);
    restore_palette(&mut Reader::new(&w.bytes), &mut q).unwrap();
    assert_eq!(q.palette.unwrap()[255], 0x0100_0000 | 0x123456);
}

fn record() -> ClientRecord {
    ClientRecord {
        peer: vec![1, 2, 3],
        peer_fd: 7,
        tty: Some(vec![4]),
        tty_fd: Some(8),
        out_fd: None,
        flags: crate::server::client::flags::CLIENT_UTF8
            | crate::server::client::flags::CLIENT_CELLS,
        pid: 4242,
        term_name: Some("xterm-256color".into()),
        term_features: 0x55,
        term_type: None,
        term_caps: vec!["Tc".into(), "".into()],
        ttyname: Some("CON".into()),
        cwd: Some("C:/x".into()),
        environment: vec![
            ("TERM".into(), Some("x".into()), 0),
            ("GONE".into(), None, 0),
        ],
        created: Some(std::time::UNIX_EPOCH + std::time::Duration::from_secs(9)),
        activity: None,
        sx: 120,
        sy: 40,
        xpixel: 10,
        ypixel: 20,
        theme: 2,
        session: 3,
        last_session: u32::MAX,
        pause_age: 0,
        control: None,
        fg: -1,
        bg: 0x101010,
        id: Some(12),
    }
}

#[test]
fn client_records_round_trip() {
    let rec = record();
    let mut w = Writer::new();
    rec.write(&mut w);
    let back = ClientRecord::read(&mut Reader::new(&w.bytes), false).unwrap();
    let mut want = rec.clone();
    // Only one platform's connection fields are written.
    if cfg!(windows) {
        want.peer_fd = 0;
        want.tty_fd = None;
        want.out_fd = None;
    } else {
        want.peer = Vec::new();
        want.tty = None;
    }
    assert_eq!(back, want);
}

#[test]
fn a_v5_client_record_has_no_number_and_leaves_what_follows() {
    let mut rec = record();
    rec.id = None;
    let mut w = Writer::new();
    rec.write(&mut w);
    // v5 has no number: drop the trailing u32 the writer put, then what follows a tool's or a
    // window's record in a v5 stream.
    w.bytes.truncate(w.bytes.len() - 4);
    w.bytes.extend_from_slice(b"after");
    let mut r = Reader::new(&w.bytes);
    let back = ClientRecord::read(&mut r, true).unwrap();
    assert_eq!(back.id, None);
    assert_eq!(back.fg, -1);
    assert_eq!(r.rest(), b"after");
}

#[test]
fn a_control_clients_record_is_refused() {
    let mut rec = record();
    rec.control = Some(Vec::new());
    let mut w = Writer::new();
    rec.write(&mut w);
    assert!(ClientRecord::read(&mut Reader::new(&w.bytes), false).is_err());
}

#[test]
fn an_old_side_panel_is_read_past() {
    let mut w = Writer::new();
    w.u32(1);
    for v in [1, 2, 3, 4, 5] {
        w.u32(v);
    }
    w.str(Some("gen"));
    w.str(None);
    w.u32(2);
    for has_key in [true, false] {
        w.str(Some("item"));
        w.u32(has_key as u32);
        if has_key {
            w.str(Some("Enter"));
            w.u64(0);
        }
        w.str(Some("cmd"));
        w.str(Some("name"));
    }
    w.u32(0xabcd);
    let mut r = Reader::new(&w.bytes);
    skip_panel(&mut r).unwrap();
    assert_eq!(r.u32().unwrap(), 0xabcd);
    // None written: nothing read.
    let mut r = Reader::new(&[]);
    skip_panel(&mut r).unwrap();
}

#[test]
fn busy_clients_in_the_cs_order() {
    let base = ClientFacts {
        name: "c1".into(),
        attached: true,
        key_table: "root".into(),
        ..Default::default()
    };
    assert_eq!(client_busy(&base), None);
    let f = |g: &dyn Fn(&mut ClientFacts)| {
        let mut x = base.clone();
        g(&mut x);
        client_busy(&x)
    };
    assert_eq!(
        f(&|x| x.closing = true).as_deref(),
        Some("client c1 is closing")
    );
    assert_eq!(f(&|x| x.tool = true), None);
    assert_eq!(
        f(&|x| x.attached = false).as_deref(),
        Some("a tmux command is running")
    );
    assert_eq!(
        f(&|x| {
            x.attached = false;
            x.waits_on_channel = true
        }),
        None
    );
    assert_eq!(
        f(&|x| x.overlay = Some("popup")).as_deref(),
        Some("client c1 has a popup open")
    );
    assert_eq!(
        f(&|x| x.key_table = "copy-mode".into()).as_deref(),
        Some("client c1 is in key table copy-mode")
    );
    // The first reason wins.
    assert_eq!(
        f(&|x| {
            x.prompt = true;
            x.sending_keys = true
        })
        .as_deref(),
        Some("client c1 has a prompt open")
    );
}

#[test]
fn screens_round_trip() {
    let mut s = crate::screen::Screen::new(10, 3, 100);
    s.set_title("a title");
    s.set_path("/p");
    s.cx = 4;
    s.cy = 2;
    s.saved_cx = 1;
    s.mode = 0x30;
    s.tabs = vec![false; 10];
    s.tabs[2] = true;
    let mut w = Writer::new();
    save_screen(&mut w, &s);
    let mut back = crate::screen::Screen::new(10, 3, 0);
    restore_screen(&mut Reader::new(&w.bytes), &mut back).unwrap();
    assert_eq!(back.title, "a title");
    assert_eq!(back.path.as_deref(), Some("/p"));
    assert_eq!(
        (back.cx, back.cy, back.saved_cx, back.mode),
        (4, 2, 1, 0x30)
    );
    assert_eq!(back.tabs, s.tabs);
    assert_eq!((back.grid.sx, back.grid.sy), (10, 3));
    // A cursor past the screen is refused.
    s.cy = 3;
    let mut w = Writer::new();
    save_screen(&mut w, &s);
    let mut r = Reader::new(&w.bytes);
    assert!(restore_screen(&mut r, &mut crate::screen::Screen::new(10, 3, 0)).is_err());
    assert!(r.failed());
}

#[test]
fn layouts_round_trip_and_refuse_a_stranger() {
    let mut core = testing::core();
    let s = testing::session(&mut core, 1, "s", 0);
    let t = testing::tab(&mut core, s, 0, 5, "t", 10, 2);
    // A tab split left and right into its two panes.
    let root = core.tabs.get_mut(&t).unwrap().layout.create(None);
    objects::layout::set_size(&mut core, t, root, 81, 24, 0, 0);
    objects::layout::make_node(&mut core, t, root, LayoutType::LeftRight);
    for (p, x) in [(10, 0), (11, 41)] {
        let lc = core.tabs.get_mut(&t).unwrap().layout.create(Some(root));
        objects::layout::set_size(&mut core, t, lc, 40, 24, x, 0);
        objects::layout::make_leaf(&mut core, t, lc, PaneId(p));
        core.tabs
            .get_mut(&t)
            .unwrap()
            .layout
            .get_mut(root)
            .cells
            .push(lc);
    }
    let mut w = Writer::new();
    save_layout(&mut w, &core.tabs[&t].layout, root);
    // C's layout: type, sx, sy, xoff, yoff, pane or UINT32_MAX, children.
    assert_eq!(
        &w.bytes[..28],
        &[
            0, 0, 0, 0, 81, 0, 0, 0, 24, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 255, 255, 255, 255, 2, 0,
            0, 0
        ]
    );

    // Into a fresh arena, the panes holding no cell.
    core.tabs.get_mut(&t).unwrap().layout = Default::default();
    for p in [10, 11] {
        core.panes.get_mut(&PaneId(p)).unwrap().layout_cell = None;
    }
    let back = restore_layout(&mut core, &mut Reader::new(&w.bytes), t, None, 0).unwrap();
    let l = &core.tabs[&t].layout;
    assert_eq!(l.get(back).kind, LayoutType::LeftRight);
    let kids: Vec<Option<PaneId>> = l.get(back).cells.iter().map(|c| l.get(*c).pane).collect();
    assert_eq!(kids, vec![Some(PaneId(10)), Some(PaneId(11))]);
    assert_eq!(l.get(l.get(back).cells[1]).xoff, 41);

    // A pane read twice, or one of another tab, fails the reader.
    let mut w = Writer::new();
    for v in [2, 10, 10, 0, 0, 99, 0] {
        w.u32(v);
    }
    let mut r = Reader::new(&w.bytes);
    assert!(restore_layout(&mut core, &mut r, t, None, 0).is_err());
    assert!(r.failed());
}

#[test]
fn bindings_carry_and_defaults_stay_defaults() {
    let mut core = testing::core();
    let select = |idx: u32| {
        Action::Request(at_language::request::Request::TabSelect(
            at_language::TabSelect {
                target: Some(at_language::Target {
                    target: Some(at_language::target::Target::TabIn(at_language::TabIn {
                        session: None,
                        tab: Some(at_language::tab_in::Tab::Index(idx)),
                    })),
                }),
                ..Default::default()
            },
        ))
    };
    let k1 = crate::keys::key_from_name("F1").unwrap();
    let k2 = crate::keys::key_from_name("F2").unwrap();
    // F1's default, then a person's F2.
    bindings::add(&mut core, "root", k1, Some("one"), false, Some(select(1)));
    let t = bindings::table(&mut core, "root", false).unwrap();
    let d = t.bindings[&k1].clone();
    t.defaults.insert(k1, d);
    bindings::add(&mut core, "root", k2, None, true, Some(select(2)));

    let mut w = Writer::new();
    save_keys(&core, &mut w);

    let mut next = testing::core();
    // This build's F1 default is the same; it has an F3 default the old one didn't.
    let k3 = crate::keys::key_from_name("F3").unwrap();
    for (k, a) in [(k1, select(1)), (k3, select(3))] {
        bindings::add(&mut next, "root", k, Some("one"), false, Some(a));
        let t = bindings::table(&mut next, "root", false).unwrap();
        let d = t.bindings[&k].clone();
        t.defaults.insert(k, d);
    }
    restore_keys(&mut next, &mut Reader::new(&w.bytes), false).unwrap();
    let t = &next.bindings.tables["root"];
    assert_eq!(
        action_text(&t.bindings[&k1].action),
        action_text(&select(1))
    );
    let f2 = &t.bindings[&k2];
    assert!(f2.repeat);
    assert_eq!(action_text(&f2.action), action_text(&select(2)));
    assert!(
        t.bindings.contains_key(&k3),
        "a default new in this build is added"
    );
}

/// A client accepted on a real connection, and the connection's far end.
fn connected_client(
    core: &mut crate::Core,
    name: &str,
) -> (
    ordos_platform::ipc::Listener,
    ordos_platform::ipc::Stream,
    ClientId,
) {
    use ordos_platform::reactor::Input;
    let label = format!("ordos-s10-{name}-{}", std::process::id());
    let label = if cfg!(windows) {
        label
    } else {
        std::env::temp_dir().join(label).display().to_string()
    };
    let listener = ordos_platform::ipc::Listener::listen(&label, core.reactor.sender()).unwrap();
    let far = ordos_platform::ipc::connect(&label).unwrap();
    let conn = loop {
        if let Input::Connected(c) = core.reactor.next() {
            break c;
        }
    };
    crate::server::accept(core, conn);
    let c = *core.clients.keys().next().unwrap();
    (listener, far, c)
}

/// upgrade_save_client then upgrade_restore_client over a real connection, in this process:
/// the record carries the client's fields byte for byte, and the client made from it has its
/// number, its window's terminal at the size it had, and reads its connection again.
#[test]
fn a_client_is_recorded_and_made_again_on_its_connection() {
    use crate::server::client::flags::*;
    use ordos_platform::reactor::Input;
    use std::io::{Read, Write};

    let mut core = testing::core();
    let (_listener, mut far, old) = connected_client(&mut core, "made-again");

    // The client as identify and its window left it.
    {
        let cl = core.clients.get_mut(&old).unwrap();
        cl.flags |=
            CLIENT_IDENTIFIED | CLIENT_UTF8 | CLIENT_CELLS | CLIENT_TERMINAL | CLIENT_REDRAWWINDOW;
        cl.pid = Some(4242);
        cl.term_name = "xterm-256color".into();
        cl.term_caps = vec!["Tc".into()];
        cl.ttyname = "CON".into();
        cl.cwd = Some("C:/x y".into());
        cl.environment.set("TERM", 0, "xterm");
        cl.tty.sx = 120;
        cl.tty.sy = 40;
        cl.tty.xpixel = 10;
        cl.tty.ypixel = 20;
        cl.tty.fg = -1;
        cl.tty.bg = 0x101010;
        cl.theme = crate::server::client::Theme::Dark;
    }
    core.restore.handover.child.pid = Some(std::process::id());
    let rec = seams::client_record(&mut core, old).unwrap();
    // Only what the C's mask carries (a new client is focused): no redraw flag, and no
    // CLIENT_TERMINAL for a window.
    assert_eq!(rec.flags, CLIENT_UTF8 | CLIENT_CELLS | CLIENT_FOCUSED);
    assert_eq!(rec.theme, 2);
    assert_eq!((rec.session, rec.last_session), (u32::MAX, u32::MAX));
    assert_eq!(rec.id, Some(old.0));
    assert!(rec.tty.is_none() && rec.tty_fd.is_none());
    let mut w = Writer::new();
    rec.write(&mut w);

    // The old build's client goes; on Unix its descriptor is the new build's at that number.
    let gone = core.clients.remove(&old).unwrap();
    core.server.sources.clear();
    if cfg!(windows) {
        drop(gone);
    } else {
        std::mem::forget(gone);
    }
    crate::server::client::set_next_id(&mut core, 0);

    let back = ClientRecord::read(&mut Reader::new(&w.bytes), false).unwrap();
    let c = seams::client_from_record(&mut core, &back).unwrap();
    assert_eq!(c, old);
    let cl = core.client(c).unwrap();
    assert!(cl.has(CLIENT_IDENTIFIED) && cl.has(CLIENT_CELLS) && cl.has(CLIENT_UTF8));
    assert!(!cl.has(CLIENT_REDRAWWINDOW));
    assert_eq!(cl.name, if cfg!(windows) { "client-4242" } else { "CON" });
    assert_eq!(cl.cwd.as_deref(), Some(std::path::Path::new("C:/x y")));
    assert_eq!(
        cl.environment
            .find("TERM")
            .and_then(|e| e.value.clone())
            .as_deref(),
        Some("xterm")
    );
    assert_eq!(
        (cl.tty.sx, cl.tty.sy, cl.tty.xpixel, cl.tty.ypixel),
        (120, 40, 10, 20)
    );
    assert!(cl.tty.flags & crate::tty::flags::INHERITED != 0);
    assert_eq!((cl.tty.fg, cl.tty.bg), (-1, 0x101010));
    assert_eq!(cl.theme, crate::server::client::Theme::Dark);

    // It reads its connection again, under its number.
    far.write_all(b"hi").unwrap();
    let source = crate::ids::Source::Client(c).encode();
    let mut got = Vec::new();
    while got.len() < 2 {
        match core.reactor.next() {
            Input::ClientFrame(id, Some(b)) if id == source => got.extend(b),
            _ => {}
        }
    }
    assert_eq!(got, b"hi");
    assert_eq!(core.server.sources.get(&source), Some(&c));
    // And what it is sent reaches the far end.
    core.clients
        .get_mut(&c)
        .unwrap()
        .peer
        .as_mut()
        .unwrap()
        .conn
        .send(b"ok")
        .unwrap();
    let mut buf = [0u8; 2];
    far.read_exact(&mut buf).unwrap();
    assert_eq!(&buf, b"ok");
}

/// A record whose terminal is on a descriptor of its own, attached to a session (a plainly
/// attached C client), can't be carried: the move fails, as the C's failed tty_init did.
#[test]
fn a_client_with_its_own_terminal_descriptor_fails_the_move() {
    let mut core = testing::core();
    let (_listener, _far, old) = connected_client(&mut core, "own-terminal");
    core.restore.handover.child.pid = Some(std::process::id());
    let mut rec = seams::client_record(&mut core, old).unwrap();
    // Attached: a command client's own terminal is closed and the client carried.
    rec.session = 1;
    let gone = core.clients.remove(&old).unwrap();
    core.server.sources.clear();
    // The C's record: its terminal on a socket (Windows) or descriptor (Unix) of its own.
    #[cfg(windows)]
    {
        rec.tty = Some(rec.peer.clone());
        drop(gone);
    }
    #[cfg(unix)]
    {
        let spare = std::fs::File::open(std::env::current_exe().unwrap()).unwrap();
        rec.tty_fd = Some(std::os::fd::IntoRawFd::into_raw_fd(spare) as u32);
        std::mem::forget(gone);
    }
    let mut w = Writer::new();
    rec.write(&mut w);
    let back = ClientRecord::read(&mut Reader::new(&w.bytes), false).unwrap();
    assert!(seams::client_from_record(&mut core, &back).is_err());
    assert!(core.clients.is_empty());
}
