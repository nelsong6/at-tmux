//! Options tests: names and indexes, the table's types read from text with their errors,
//! inheritance through places, arrays, unset returning to the default, and change reports.

use super::*;
use crate::format::tests::{add_session, core};
use std::sync::{Arc, Mutex};

/// The globals at their defaults, but for command options (their text needs the command
/// parser, area S5/L1).
fn filled() -> crate::Core {
    let mut c = core();
    let entries: Vec<&'static OptionEntry> = table(&c)
        .filter(|e| e.kind != OptionType::Command)
        .collect();
    for e in entries {
        if e.scope.has(Scope::SERVER) {
            default(&mut c, Place::Server, e);
        }
        if e.scope.has(Scope::SESSION) {
            default(&mut c, Place::GlobalSession, e);
        }
        if e.scope.has(Scope::TAB) {
            default(&mut c, Place::GlobalTab, e);
        }
    }
    c
}

fn entry(c: &crate::Core, name: &str) -> &'static OptionEntry {
    table_find(c, name).unwrap()
}

fn set(c: &mut crate::Core, place: Place, name: &str, value: Option<&str>) -> Result<(), String> {
    let e = if name.starts_with('@') {
        None
    } else {
        Some(entry(c, name))
    };
    from_string(c, place, e, name, value, false)
}

#[test]
fn names_and_indexes() {
    assert_eq!(
        parse("status-format[2]"),
        Some(("status-format".to_string(), Some(2)))
    );
    assert_eq!(parse("status"), Some(("status".to_string(), None)));
    assert_eq!(parse(""), None);
    assert_eq!(parse("a[x]"), None);
    assert_eq!(parse("a[1]x"), None);
    assert_eq!(parse("a[-1]"), None);
    assert_eq!(map_name("cursor-color"), "cursor-colour");
    assert_eq!(map_old_name("window-status-format"), "tab-status-format");
    assert_eq!(map_old_name("cursor-color"), "cursor-colour");
    let c = core();
    assert_eq!(
        match_name(&c, "status-left-l"),
        Ok(("status-left-length".to_string(), None))
    );
    assert_eq!(
        match_name(&c, "status-left"),
        Ok(("status-left".to_string(), None))
    );
    assert_eq!(match_name(&c, "status-l"), Err(true));
    assert_eq!(match_name(&c, "nothing"), Err(false));
    assert_eq!(
        match_name(&c, "@mine[3]"),
        Ok(("@mine".to_string(), Some(3)))
    );
}

#[test]
fn strtonum_reads_as_openbsd() {
    assert_eq!(strtonum("10", 0, 20), Ok(10));
    assert_eq!(strtonum(" -3", -5, 5), Ok(-3));
    assert_eq!(strtonum("30", 0, 20), Err("too large"));
    assert_eq!(strtonum("-1", 0, 20), Err("too small"));
    assert_eq!(strtonum("1x", 0, 20), Err("invalid"));
    assert_eq!(strtonum("", 0, 20), Err("invalid"));
    assert_eq!(strtonum("99999999999999999999", 0, 20), Err("too large"));
}

#[test]
fn the_table_is_whole() {
    let c = core();
    let names: Vec<&str> = table(&c).map(|e| e.name).collect();
    let mut sorted = names.clone();
    sorted.sort();
    sorted.dedup();
    assert_eq!(sorted.len(), names.len(), "a name twice");
    for (from, to) in OTHER_NAMES.iter().chain(OLD_NAMES) {
        assert!(
            names.contains(to),
            "{from} maps to {to}, which isn't an option"
        );
    }
    for e in table::BUILTIN {
        if e.kind == OptionType::Choice {
            assert!((e.default_num as usize) < e.choices.len(), "{}", e.name);
        }
        if e.kind == OptionType::Number {
            assert!(
                e.minimum <= e.default_num && e.default_num <= e.maximum,
                "{}",
                e.name
            );
        }
    }
    let texts = default_texts();
    assert!(texts
        .iter()
        .any(|(n, k, _)| n == "status-format[2]" && *k == 'o'));
    assert!(texts
        .iter()
        .any(|(n, k, t)| n == "default-client-command" && *k == 'c' && *t == "session new"));
}

#[test]
fn defaults_read_as_text() {
    let c = filled();
    let get = |place, name| to_string(get_item(&c, place, name).unwrap().1, None, false);
    assert_eq!(get(Place::GlobalSession, "status"), "on");
    assert_eq!(
        get(Place::GlobalSession, "status-justify"),
        "absolute-centre"
    );
    assert_eq!(get(Place::GlobalSession, "mouse"), "off");
    assert_eq!(get(Place::GlobalSession, "history-limit"), "2000");
    assert_eq!(get(Place::GlobalTab, "tab-size"), "latest");
    assert_eq!(get(Place::Server, "command-alias"), "split-pane=pane split splitp=pane split server-info=message list -JT info=message list -JT choose-window=session choose -w choose-session=session choose -s");
    assert_eq!(
        get(Place::GlobalSession, "update-environment")
            .split(' ')
            .count(),
        9
    );
    let o = get_item(&c, Place::GlobalSession, "status-format")
        .unwrap()
        .1;
    assert_eq!(to_string(o, Some(1), false).len() > 10, true);
    assert_eq!(to_string(o, Some(7), false), "");
    assert_eq!(
        get_number(&c, Place::GlobalSession, "display-panes-colour"),
        4
    );
    assert_eq!(
        get_string(&c, Place::GlobalTab, "tab-status-separator"),
        "\u{2022}"
    );
}

#[test]
fn values_from_text() {
    let mut c = filled();
    let g = Place::GlobalSession;
    assert_eq!(set(&mut c, g, "history-limit", Some("5000")), Ok(()));
    assert_eq!(get_number(&c, g, "history-limit"), 5000);
    assert_eq!(
        set(&mut c, g, "history-limit", Some("-1")),
        Err("value is too small: -1".to_string())
    );
    assert_eq!(
        set(&mut c, g, "history-limit", None),
        Err("empty value".to_string())
    );
    assert_eq!(set(&mut c, g, "mouse", Some("ON")), Ok(()));
    assert_eq!(get_number(&c, g, "mouse"), 1);
    assert_eq!(set(&mut c, g, "mouse", None), Ok(()));
    assert_eq!(get_number(&c, g, "mouse"), 0);
    assert_eq!(
        set(&mut c, g, "mouse", Some("maybe")),
        Err("bad value: maybe".to_string())
    );
    assert_eq!(set(&mut c, g, "status", Some("3")), Ok(()));
    assert_eq!(get_number(&c, g, "status"), 3);
    assert_eq!(set(&mut c, g, "status", None), Ok(()));
    assert_eq!(
        get_number(&c, g, "status"),
        3,
        "a choice past the first two doesn't toggle"
    );
    assert_eq!(set(&mut c, g, "status", Some("on")), Ok(()));
    assert_eq!(set(&mut c, g, "status", None), Ok(()));
    assert_eq!(get_number(&c, g, "status"), 0);
    assert_eq!(
        set(&mut c, g, "status", Some("7")),
        Err("unknown value: 7".to_string())
    );
    assert_eq!(set(&mut c, g, "display-panes-colour", Some("red")), Ok(()));
    assert_eq!(get_number(&c, g, "display-panes-colour"), 1);
    assert_eq!(
        set(&mut c, g, "display-panes-colour", Some("nope")),
        Err("bad colour: nope".to_string())
    );
    assert_eq!(set(&mut c, g, "default-size", Some("100x30")), Ok(()));
    assert_eq!(
        set(&mut c, g, "default-size", Some("big")),
        Err("value is invalid: big".to_string())
    );
    assert_eq!(
        get_string(&c, g, "default-size"),
        "100x30",
        "a refused value leaves the old one"
    );
    assert_eq!(set(&mut c, g, "status-style", Some("fg=red,bold")), Ok(()));
    assert_eq!(
        set(&mut c, g, "status-style", Some("fg=nocolour")),
        Err("invalid style: fg=nocolour".to_string())
    );
    assert_eq!(
        set(&mut c, g, "status-style", Some("#{?x,fg=red,}")),
        Ok(()),
        "a format isn't checked"
    );
    // A user option is set as a string (option set does), never read as text: missing, the
    // C was fatal.
    set_string(&mut c, g, "@mine", false, "x");
    assert_eq!(get_string(&c, g, "@mine"), "x");
    assert_eq!(
        from_string(&mut c, g, None, "nope", Some("x"), false),
        Err("bad option name".to_string())
    );
}

#[test]
fn appending() {
    let mut c = filled();
    let g = Place::GlobalSession;
    set_string(&mut c, g, "status-left", false, "a");
    set_string(&mut c, g, "status-left", true, "b");
    assert_eq!(get_string(&c, g, "status-left"), "ab");
    set_string(&mut c, g, "status-left-style", false, "fg=red");
    set_string(&mut c, g, "status-left-style", true, "bold");
    assert_eq!(
        get_string(&c, g, "status-left-style"),
        "fg=red,bold",
        "a style's separator is a comma"
    );
    set_string(&mut c, g, "@u", true, "x");
    set_string(&mut c, g, "@u", true, "y");
    assert_eq!(get_string(&c, g, "@u"), "xy");
}

#[test]
fn places_inherit() {
    let mut c = filled();
    let s = add_session(&mut c, 1, "one");
    let at = Place::Session(s);
    assert_eq!(get_number(&c, at, "history-limit"), 2000);
    assert_eq!(
        get_item(&c, at, "history-limit").unwrap().0,
        Place::GlobalSession
    );
    set_number(&mut c, at, "history-limit", 10);
    assert_eq!(get_number(&c, at, "history-limit"), 10);
    assert_eq!(get_number(&c, Place::GlobalSession, "history-limit"), 2000);
    assert!(options_at(&c, at)
        .unwrap()
        .get_only("history-limit")
        .is_some());
    // Unset at an object removes its own; at a global returns to the default.
    remove_or_default(&mut c, at, "history-limit", None).unwrap();
    assert!(options_at(&c, at)
        .unwrap()
        .get_only("history-limit")
        .is_none());
    set_number(&mut c, Place::GlobalSession, "history-limit", 7);
    remove_or_default(&mut c, Place::GlobalSession, "history-limit", None).unwrap();
    assert_eq!(get_number(&c, Place::GlobalSession, "history-limit"), 2000);
    assert_eq!(parent(&c, at), Some(Place::GlobalSession));
    assert_eq!(parent(&c, Place::Tab(TabId(3))), Some(Place::GlobalTab));
    assert_eq!(parent(&c, Place::GlobalTab), None);
    // Another spelling reaches the same option.
    assert_eq!(get_number(&c, Place::GlobalTab, "cursor-color"), -1);
}

#[test]
fn arrays() {
    let mut c = filled();
    let g = Place::GlobalSession;
    array_clear(&mut c, g, "update-environment");
    array_assign(&mut c, g, "update-environment", "A,B C").unwrap();
    let o = get_item(&c, g, "update-environment").unwrap().1;
    assert_eq!(to_string(o, None, false), "A B C");
    array_set(&mut c, g, "update-environment", 5, Some("Z"), false).unwrap();
    array_set(&mut c, g, "update-environment", 5, Some("Y"), true).unwrap();
    array_assign(&mut c, g, "update-environment", "D").unwrap();
    let o = get_item(&c, g, "update-environment").unwrap().1;
    assert_eq!(to_string(o, Some(5), false), "ZY");
    assert_eq!(to_string(o, Some(3), false), "D", "the first free index");
    array_set(&mut c, g, "update-environment", 0, None, false).unwrap();
    let o = get_item(&c, g, "update-environment").unwrap().1;
    assert_eq!(to_string(o, None, false), "B C D ZY");
    assert_eq!(
        array_set(&mut c, g, "status-left", 0, Some("x"), false),
        Err("not an array".to_string())
    );
    // An empty separator takes the whole text as one item.
    array_assign(&mut c, Place::GlobalTab, "pane-hidden-text", "a, b").unwrap();
    let o = get_item(&c, Place::GlobalTab, "pane-hidden-text")
        .unwrap()
        .1;
    assert_eq!(to_string(o, Some(0), false), "a, b");
    array_set(
        &mut c,
        Place::GlobalTab,
        "pane-colours",
        1,
        Some("red"),
        false,
    )
    .unwrap();
    assert_eq!(
        array_set(
            &mut c,
            Place::GlobalTab,
            "pane-colours",
            2,
            Some("x"),
            false
        ),
        Err("bad colour: x".to_string())
    );
    remove_or_default(&mut c, g, "update-environment", None).unwrap();
    let o = get_item(&c, g, "update-environment").unwrap().1;
    assert!(to_string(o, None, false).starts_with("DISPLAY "));
}

#[test]
fn changes_are_told_once_per_set() {
    let mut c = filled();
    let seen = Arc::new(Mutex::new(Vec::new()));
    let s2 = seen.clone();
    c.registry.listen(Box::new(move |_, e| {
        if let crate::events::Event::OptionChanged { name, .. } = e {
            s2.lock().unwrap().push(name.clone());
        }
    }));
    set_number(&mut c, Place::GlobalSession, "history-limit", 1);
    assert_eq!(*seen.lock().unwrap(), vec!["history-limit".to_string()]);
    seen.lock().unwrap().clear();
    change_begin(&mut c);
    set_number(&mut c, Place::GlobalSession, "history-limit", 2);
    set_number(&mut c, Place::GlobalSession, "history-limit", 3);
    change_begin(&mut c);
    set_string(&mut c, Place::GlobalSession, "@a", false, "x");
    change_end(&mut c);
    assert!(seen.lock().unwrap().is_empty(), "held while a set is open");
    change_end(&mut c);
    assert_eq!(
        *seen.lock().unwrap(),
        vec!["history-limit".to_string(), "@a".to_string()]
    );
}

#[test]
fn scopes_from_flags_and_names() {
    let c = filled();
    let none = crate::command::Found::default();
    let flags = ScopeFlags::default();
    assert_eq!(
        scope_from_name(&c, flags, "history-limit", &none, None),
        Err("no current session".to_string())
    );
    assert_eq!(
        scope_from_name(&c, flags, "history-limit", &none, Some("x")),
        Err("no such session: x".to_string())
    );
    let g = ScopeFlags {
        global: true,
        ..flags
    };
    assert_eq!(
        scope_from_name(&c, g, "history-limit", &none, None),
        Ok((Place::GlobalSession, Scope::SESSION))
    );
    assert_eq!(
        scope_from_name(&c, flags, "escape-time", &none, None),
        Ok((Place::Server, Scope::SERVER))
    );
    assert_eq!(
        scope_from_name(
            &c,
            ScopeFlags {
                pane: true,
                ..flags
            },
            "remain-on-exit",
            &none,
            None
        ),
        Err("no current pane".to_string())
    );
    assert_eq!(
        scope_from_name(&c, g, "remain-on-exit", &none, None),
        Ok((Place::GlobalTab, Scope::TAB))
    );
    assert_eq!(
        scope_from_name(&c, flags, "nope", &none, None),
        Err("unknown option: nope".to_string())
    );
    let found = crate::command::Found {
        session: Some(SessionId(1)),
        tab: Some(TabId(2)),
        tab_index: Some(0),
        pane: Some(PaneId(3)),
        ..Default::default()
    };
    assert_eq!(
        scope_from_flags(
            ScopeFlags {
                window: true,
                ..flags
            },
            &found,
            None
        ),
        Ok((Place::Tab(TabId(2)), Scope::TAB))
    );
    assert_eq!(
        scope_from_flags(flags, &found, None),
        Ok((Place::Session(SessionId(1)), Scope::SESSION))
    );
    assert_eq!(
        scope_from_flags(
            ScopeFlags {
                server: true,
                ..flags
            },
            &found,
            None
        ),
        Ok((Place::Server, Scope::SERVER))
    );
}

#[test]
fn outside_panes_names() {
    assert!(outside_panes("@claude"));
    assert!(outside_panes("status-right"));
    assert!(!outside_panes("tab-style"));
}

#[test]
fn styles_from_options() {
    let mut c = filled();
    set_string(
        &mut c,
        Place::GlobalSession,
        "status-style",
        false,
        "fg=red",
    );
    let sy = string_to_style(&c, Place::GlobalSession, "status-style", None).unwrap();
    assert_eq!(sy.gc.fg, 1);
    assert!(string_to_style(&c, Place::GlobalSession, "history-limit", None).is_none());
    set_string(&mut c, Place::GlobalSession, "@c", false, "blue");
    set_string(
        &mut c,
        Place::GlobalSession,
        "status-style",
        false,
        "fg=#{@c}",
    );
    let ft = crate::format::Tree::new(&c, None, None, 0, 0);
    let sy = string_to_style(&c, Place::GlobalSession, "status-style", Some(&ft)).unwrap();
    assert_eq!(sy.gc.fg, 4);
}

#[test]
fn the_move_carries_what_changed() {
    use crate::restore::handover::{Reader, Writer};
    let mut c = filled();
    upgrade::baseline(&mut c);
    let g = Place::GlobalSession;
    set_number(&mut c, g, "history-limit", 9000);
    set_string(&mut c, g, "status-left", false, "#{window_index} left");
    set_string(&mut c, g, "@keep", false, "kept");
    set_string(&mut c, g, "@strip-agent", false, "gone");
    array_assign(&mut c, g, "update-environment", "EXTRA").unwrap();
    let mut w = Writer::default();
    upgrade::save(&c, g, &mut w);

    // The next build: its own defaults, then what the stream carries.
    let mut next = filled();
    let mut r = Reader::new(&w.bytes);
    upgrade::restore(&mut next, g, &mut r, false).unwrap();
    assert_eq!(get_number(&next, g, "history-limit"), 9000);
    assert_eq!(get_string(&next, g, "status-left"), "#{window_index} left");
    assert_eq!(get_string(&next, g, "@keep"), "kept");
    assert!(
        options_at(&next, g)
            .unwrap()
            .get_only("@strip-agent")
            .is_none(),
        "AGT-49's are left out"
    );
    let o = get_item(&next, g, "update-environment").unwrap().1;
    assert!(to_string(o, None, false).ends_with(" EXTRA"));
    // One left at its start isn't carried: the count is only what changed.
    let mut r = Reader::new(&w.bytes);
    let mut o = r.obj().unwrap();
    assert_eq!(o.u32().unwrap(), 5);
}

#[test]
fn typed_values() {
    use crate::format::Typed;
    let mut c = filled();
    let g = Place::GlobalSession;
    assert_eq!(
        typed(&c, g, "history-limit"),
        Some(Typed::Number(Some(2000)))
    );
    assert_eq!(typed(&c, g, "mouse"), Some(Typed::Flag(Some(false))));
    assert_eq!(
        typed(&c, g, "status"),
        Some(Typed::Text(Some("on".to_string())))
    );
    set_string(&mut c, g, "@x", false, "y");
    assert_eq!(typed(&c, g, "@x"), Some(Typed::Text(Some("y".to_string()))));
    let s = add_session(&mut c, 1, "one");
    assert_eq!(
        typed(&c, Place::Session(s), "history-limit"),
        None,
        "only its own"
    );
}
