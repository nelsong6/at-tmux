//! Format tests: the regress scripts' cases that need no server (format-strings.sh,
//! style-trim.sh's expansions, win32-strftime.sh's texts), and the engine's own behaviour.

use super::*;
use crate::objects::Session;
use crate::options::{set_string, Place};

pub(crate) fn core() -> crate::Core {
    crate::Core::new(ordos_platform::reactor::Reactor::new())
}

pub(crate) fn add_session(core: &mut crate::Core, id: u32, name: &str) -> SessionId {
    let now = std::time::SystemTime::now();
    let sid = SessionId(id);
    core.sessions.insert(
        sid,
        Session {
            id: sid,
            order: id,
            name: name.to_string(),
            cwd: String::new(),
            created: now,
            last_attached: now,
            activity: now,
            last_activity: now,
            tabs: Default::default(),
            current: None,
            last: Vec::new(),
            statusat: -1,
            statuslines: 0,
            options: Default::default(),
            flags: 0,
            attached: 0,
            tio: None,
            environment: Default::default(),
        },
    );
    sid
}

/// A core with format-strings.sh's setup: a session named Summer and @true, @false, @warm,
/// @cold; @inmode stands in for pane_in_mode, which needs a pane in copy mode.
fn summer() -> crate::Core {
    let mut c = core();
    add_session(&mut c, 0, "Summer");
    for (k, v) in [
        ("@true", "1"),
        ("@false", "0"),
        ("@warm", "Summer"),
        ("@cold", "Winter"),
    ] {
        set_string(&mut c, Place::GlobalSession, k, false, v);
    }
    c
}

fn expand_in(core: &crate::Core, in_mode: bool, fmt: &str) -> String {
    let mut ft = Tree::new(core, None, None, FORMAT_NONE, 0);
    ft.defaults(None, Some(SessionId(0)), None, None);
    ft.add("pane_in_mode_", if in_mode { "1" } else { "0" });
    // The scripts' pane_in_mode, as a variable the tree holds.
    let fmt = fmt.replace("pane_in_mode", "pane_in_mode_");
    ft.expand(&fmt)
}

fn check(fmt: &str, exp: &str) {
    let c = summer();
    assert_eq!(expand_in(&c, false, fmt), exp, "format {fmt:?}");
}

fn check_mode(fmt: &str, in_mode: &str, out_of_mode: &str) {
    let c = summer();
    assert_eq!(
        expand_in(&c, true, fmt),
        in_mode,
        "format {fmt:?} in a mode"
    );
    assert_eq!(
        expand_in(&c, false, fmt),
        out_of_mode,
        "format {fmt:?} out of a mode"
    );
}

fn check_session(fmt: &str, summer_: &str, winter: &str) {
    let mut c = summer();
    assert_eq!(
        expand_in(&c, false, fmt),
        summer_,
        "format {fmt:?} for Summer"
    );
    c.sessions.get_mut(&SessionId(0)).unwrap().name = "Winter".to_string();
    assert_eq!(
        expand_in(&c, false, fmt),
        winter,
        "format {fmt:?} for Winter"
    );
}

#[test]
fn plain_and_escapes() {
    check("abc xyz", "abc xyz");
    check("##", "#");
    check("#,", ",");
    check("{", "{");
    check("##{", "#{");
    check("#}", "}");
    check("###}", "#}");
    check("#{pane_in_mode}", "0");
}

#[test]
fn conditionals() {
    check("#{?}", "");
    check("#{?abc}", "abc");
    check_mode("#{?pane_in_mode,abc}", "abc", "");
    check_mode("#{?pane_in_mode,abc,xyz}", "abc", "xyz");
    check_mode("#{?pane_in_mode,abc,@true,xyz}", "abc", "xyz");
    check("#{?@false,abc,@false,xyz}", "");
    check("#{?@false,abc,@false,xyz,default}", "default");
    check("#{?#{@warm}}", "Summer");
    check_mode("#{?#{pane_in_mode},#{@warm}}", "Summer", "");
    check_mode("#{?#{pane_in_mode},#{@warm},#{@cold}}", "Summer", "Winter");
}

#[test]
fn escapes_in_conditionals() {
    check_mode("#{?pane_in_mode,##,xyz}", "#", "xyz");
    check_mode("#{?pane_in_mode,#,,xyz}", ",", "xyz");
    check_mode("#{?pane_in_mode,{,xyz}", "{", "xyz");
    check_mode("#{?pane_in_mode,##{,xyz}", "#{", "xyz");
    check_mode("#{?pane_in_mode,#},xyz}", "}", "xyz");
    check_mode("#{?pane_in_mode,###},xyz}", "#}", "xyz");
    check_mode("#{?pane_in_mode,abc,##}", "abc", "#");
    check_mode("#{?pane_in_mode,abc,#,}", "abc", ",");
    check_mode("#{?pane_in_mode,abc,{}", "abc", "{");
    check_mode("#{?pane_in_mode,abc,##{}", "abc", "#{");
    check_mode("#{?pane_in_mode,abc,#}}", "abc", "}");
    check_mode("#{?pane_in_mode,abc,###}}", "abc", "#}");
    check_mode("#{?pane_in_mode,{,#}}", "{", "}");
    check_mode("#{?pane_in_mode,#},{}", "}", "{");
    check_mode("#{?pane_in_mode,##{,###}}", "#{", "#}");
    check_mode("#{?pane_in_mode,###},##{}", "#}", "#{");
    check_mode(
        "#{?pane_in_mode,{abc,xyz},bonus}",
        "{abc,bonus}",
        "xyz,bonus}",
    );
    check_mode("#{?pane_in_mode,(abc,xyz),bonus}", "(abc", "");
    check_mode("#{?pane_in_mode,(abc#,xyz),bonus}", "(abc,xyz)", "bonus");
    check_mode("#{?pane_in_mode,[abc,xyz],bonus}", "[abc", "");
    check_mode("#{?pane_in_mode,[abc#,xyz],bonus}", "[abc,xyz]", "bonus");
}

#[test]
fn jobs_run_nothing() {
    // A job's first result was empty, so these are what tmux printed too.
    check("#{?pane_in_mode,#(echo #,),xyz}", "xyz");
    check_mode("#{?pane_in_mode,#(echo #,),xyz}", "", "xyz");
    check_mode("#{?pane_in_mode,#(echo ,)xyz}", "", ")xyz");
    check_mode(
        "#{?#{==:#{?pane_in_mode,#{session_name},#(echo Spring)},Summer},abc,xyz}",
        "abc",
        "xyz",
    );
}

#[test]
fn styles_in_conditionals() {
    check_mode(
        "#{?pane_in_mode,#[fg=default#,bg=default]abc,xyz}",
        "#[fg=default,bg=default]abc",
        "xyz",
    );
    check_mode(
        "#{?pane_in_mode,#[fg=default,bg=default]abc}",
        "#[fg=default",
        "bg=default]abc",
    );
}

#[test]
fn comparisons() {
    check_session("#{?#{==:#{session_name},Summer},abc,xyz}", "abc", "xyz");
    let mut c = summer();
    c.sessions.get_mut(&SessionId(0)).unwrap().name = ",".to_string();
    assert_eq!(
        expand_in(&c, false, "#{?#{==:#,,#{session_name}},abc,xyz}"),
        "abc"
    );
    check_mode(
        "#{?pane_in_mode,#{?#{==:#{session_name},Summer},ABC,XYZ},xyz}",
        "ABC",
        "xyz",
    );
    check_session(
        "#{?pane_in_mode,#{?#{==:#{session_name},Summer},ABC,XYZ},xyz}",
        "xyz",
        "xyz",
    );
    check_mode(
        "#{?pane_in_mode,abc,#{?#{==:#{session_name},Summer},ABC,XYZ}}",
        "abc",
        "ABC",
    );
    check_session(
        "#{?pane_in_mode,abc,#{?#{==:#{session_name},Summer},ABC,XYZ}}",
        "ABC",
        "XYZ",
    );
    check("#{<:a,b}", "1");
    check("#{>:a,b}", "0");
    check("#{<=:b,b}", "1");
    check("#{>=:a,b}", "0");
    check("#{!=:a,b}", "1");
    check("#{m:*mm*,Summer}", "1");
    check("#{m:S*,summer}", "0");
    check("#{m/i:S*,summer}", "1");
    check("#{m/r:^Sum+er$,Summer}", "1");
    check("#{N/s:Summer}", "1");
    check("#{N/s:Winter}", "0");
}

#[test]
fn booleans() {
    for (f, e) in [
        ("#{!!:0}", "0"),
        ("#{!!:}", "0"),
        ("#{!!:1}", "1"),
        ("#{!!:2}", "1"),
        ("#{!!:non-empty string}", "1"),
        ("#{!!:-0}", "1"),
        ("#{!!:0.0}", "1"),
        ("#{!:0}", "1"),
        ("#{!:1}", "0"),
        ("#{&&:0}", "0"),
        ("#{&&:1}", "1"),
        ("#{&&:0,0}", "0"),
        ("#{&&:0,1}", "0"),
        ("#{&&:1,0}", "0"),
        ("#{&&:1,1}", "1"),
        ("#{&&:0,0,0}", "0"),
        ("#{&&:0,1,1}", "0"),
        ("#{&&:1,0,1}", "0"),
        ("#{&&:1,1,0}", "0"),
        ("#{&&:1,1,1}", "1"),
        ("#{||:0}", "0"),
        ("#{||:1}", "1"),
        ("#{||:0,0}", "0"),
        ("#{||:0,1}", "1"),
        ("#{||:1,0}", "1"),
        ("#{||:1,1}", "1"),
        ("#{||:0,0,0}", "0"),
        ("#{||:1,0,0}", "1"),
        ("#{||:0,1,0}", "1"),
        ("#{||:0,0,1}", "1"),
        ("#{||:1,1,1}", "1"),
    ] {
        check(f, e);
    }
}

#[test]
fn literals() {
    check("#{l:#{}}", "#{}");
    check("#{l:#{pane_in_mode}}", "#{pane_in_mode_}");
    check(
        "#{l:#{?pane_in_mode,#{?#{==:#{session_name},Summer},ABC,XYZ},xyz}}",
        "#{?pane_in_mode_,#{?#{==:#{session_name},Summer},ABC,XYZ},xyz}",
    );
    check("#{l:##{}", "#{");
    check("#{l:#{#}}}", "#{#}}");
}

#[test]
fn expressions() {
    check("#{e|+:1,2}", "3");
    check("#{e|-:1,5}", "-4");
    check("#{e|*:3,4}", "12");
    check("#{e|/:7,2}", "3");
    check("#{e|/|f:7,2}", "3.50");
    check("#{e|/|f|4:7,2}", "3.5000");
    check("#{e|%:7,3}", "1");
    check("#{e|m:7,3}", "1");
    check("#{e|==:3,3}", "1");
    check("#{e|>:3,4}", "0");
    check("#{e|<=:3,4}", "1");
    check("#{e|+:a,1}", "");
    check("#{e|^:1,1}", "");
    // The default copy-mode position format's test of a time.
    check("#{?#{e|>:0,0}, ,}", "");
}

#[test]
fn modifiers() {
    check("#{a:65}", "A");
    check("#{a:200}", "");
    check("#{n:@warm}", "6");
    check("#{n:#{@warm}}", "6");
    check("#{w:@warm}", "6");
    check("#{=3:@warm}", "Sum");
    check("#{=-3:@warm}", "mer");
    check("#{=/3/...:@warm}", "Sum...");
    check("#{=/-3/...:@warm}", "...mer");
    check("#{=/10/...:@warm}", "Summer");
    check("#{p8:@warm}|", "Summer  |");
    check("#{p-8:@warm}|", "  Summer|");
    check("#{s/mm/MM/:@warm}", "SuMMer");
    check("#{s/M/x/i:@warm}", "Suxxer");
    check("#{s/(S)(u)/\\2\\1/:@warm}", "uSmmer");
    check("#{R:ab,3}", "ababab");
    check("#{R:ab,0}", "");
    check("#{q:@x}", "");
    check("#{E:@warm}", "Summer");
    check("#{T:@warm}", "Summer");
    let mut c = summer();
    set_string(&mut c, Place::GlobalSession, "@q", false, "a b#c;d");
    assert_eq!(expand_in(&c, false, "#{q:@q}"), "a\\ b\\#c\\;d");
    assert_eq!(expand_in(&c, false, "#{q/e:@q}"), "a b##c;d");
    set_string(&mut c, Place::GlobalSession, "@p", false, "/usr/lib/x.so");
    assert_eq!(expand_in(&c, false, "#{b:@p}"), "x.so");
    assert_eq!(expand_in(&c, false, "#{d:@p}"), "/usr/lib");
    set_string(&mut c, Place::GlobalSession, "@f", false, "#{@warm}!");
    assert_eq!(expand_in(&c, false, "#{@f}"), "#{@warm}!");
    assert_eq!(expand_in(&c, false, "#{E:@f}"), "Summer!");
}

#[test]
fn aliases_and_unknown() {
    check("#S", "Summer");
    check("#{session_name}", "Summer");
    check("#X", "#X");
    check("#{nothing_here}", "");
    // An unclosed #{ ends the expansion there.
    check("ab#{session_name", "ab");
    // Inside #[...] a letter is not an alias.
    check("#[fg=#Sred]#S", "#[fg=#Sred]Summer");
}

#[test]
fn loop_limit() {
    let mut c = summer();
    set_string(&mut c, Place::GlobalSession, "@r", false, "x#{E:@r}");
    let out = expand_in(&c, false, "#{E:@r}");
    assert!(out.starts_with("xxxx") && out.len() < 200, "{out}");
}

#[test]
fn session_loop() {
    let mut c = summer();
    add_session(&mut c, 1, "Winter");
    add_session(&mut c, 2, "Autumn");
    c.sessions.get_mut(&SessionId(2)).unwrap().flags |= crate::objects::session::SESSION_HIDDEN;
    assert_eq!(
        expand_in(&c, false, "#{S:#S#{?loop_last_flag,,-}}"),
        "Summer-Winter"
    );
    assert_eq!(expand_in(&c, false, "#{S/n:#S }"), "Summer Winter ");
    assert_eq!(expand_in(&c, false, "#{S/nr:#S }"), "Winter Summer ");
}

#[test]
fn style_trim() {
    // style-trim.sh's expansions (what message show prints).
    let cases: &[(&str, &[(&str, &str)])] = &[
        (
            "#0",
            &[
                ("#{V} #{w:V}", "#0 2"),
                ("#{=3:V}", "#0"),
                ("#{=-3:V}", "#0"),
            ],
        ),
        (
            "###[bg=yellow]0",
            &[
                ("#{V} #{w:V}", "###[bg=yellow]0 2"),
                ("#{=3:V}", "###[bg=yellow]0"),
                ("#{=-3:V}", "###[bg=yellow]0"),
            ],
        ),
        (
            "#0123456",
            &[
                ("#{V} #{w:V}", "#0123456 8"),
                ("#{=3:V}", "#01"),
                ("#{=-3:V}", "456"),
            ],
        ),
        (
            "##0123456",
            &[
                ("#{V} #{w:V}", "##0123456 8"),
                ("#{=3:V}", "##01"),
                ("#{=-3:V}", "456"),
            ],
        ),
        (
            "###0123456",
            &[
                ("#{V} #{w:V}", "###0123456 9"),
                ("#{=3:V}", "####0"),
                ("#{=-3:V}", "456"),
            ],
        ),
        (
            "#[bg=yellow]0123456",
            &[
                ("#{V} #{w:V}", "#[bg=yellow]0123456 7"),
                ("#{=3:V}", "#[bg=yellow]012"),
                ("#{=-3:V}", "#[bg=yellow]456"),
            ],
        ),
        (
            "##[bg=yellow]0123456",
            &[
                ("#{V} #{w:V}", "##[bg=yellow]0123456 19"),
                ("#{=3:V}", "##[b"),
                ("#{=-3:V}", "456"),
            ],
        ),
        (
            "###[bg=yellow]0123456",
            &[
                ("#{V} #{w:V}", "###[bg=yellow]0123456 8"),
                ("#{=3:V}", "###[bg=yellow]01"),
                ("#{=-3:V}", "#[bg=yellow]456"),
            ],
        ),
        (
            "####[bg=yellow]0123456",
            &[
                ("#{V} #{w:V}", "####[bg=yellow]0123456 20"),
                ("#{=3:V}", "####["),
                ("#{=-3:V}", "456"),
            ],
        ),
    ];
    let c = summer();
    for (v, checks) in cases {
        for (fmt, exp) in *checks {
            let mut ft = Tree::new(&c, None, None, FORMAT_NONE, 0);
            ft.add("V", *v);
            assert_eq!(ft.expand(fmt), *exp, "V={v:?} format {fmt:?}");
        }
    }
}

#[test]
fn widths_and_breaks() {
    assert_eq!(draw::width("abc"), 3);
    assert_eq!(draw::width("a\u{4e2d}b"), 4);
    assert_eq!(draw::width("#[fg=red]ab"), 2);
    assert_eq!(draw::trim_left("a\u{4e2d}b", 2), "a");
    assert_eq!(draw::trim_left("a\u{4e2d}b", 3), "a\u{4e2d}");
    assert_eq!(draw::trim_right("a\u{4e2d}b", 2), "b");
    assert_eq!(draw::break_at("hello world again", 12, 0), 11);
    assert_eq!(draw::break_at("hello world", 4, 0), 0);
    assert_eq!(draw::pad("ab", 4, false), "ab  ");
    assert_eq!(draw::pad("ab", 4, true), "  ab");
}

#[test]
fn old_names() {
    assert_eq!(rename_old("#{window_index}"), "#{tab_index}");
    assert_eq!(
        rename_old("#{E:window-status-format}"),
        "#{E:tab-status-format}"
    );
    assert_eq!(
        rename_old("x window_index #{session_windows}"),
        "x window_index #{session_tabs}"
    );
    assert_eq!(
        rename_old("#{?window_zoomed_flag,Z,}"),
        "#{?tab_zoomed_flag,Z,}"
    );
    assert_eq!(rename_old("#{@window_x}"), "#{@window_x}");
    assert!(names_old("#{window_name}"));
    assert!(!names_old("#{tab_name}"));
}

#[test]
fn every_alias_names_a_field() {
    for i in 0..52 {
        let (letter, text) = alias_text(i).unwrap();
        if letter.is_some() {
            let name = text.trim_start_matches("#{").trim_end_matches('}');
            assert!(
                fields::find(name).is_some(),
                "#{} names {}",
                letter.unwrap(),
                name
            );
        }
    }
    assert!(alias_text(52).is_none());
}

#[test]
fn the_field_table_is_sorted() {
    for pair in fields::TABLE.windows(2) {
        assert!(pair[0].0 < pair[1].0, "{} before {}", pair[0].0, pair[1].0);
    }
    assert_eq!(fields::TABLE.len(), 192);
}

#[test]
fn session_fields() {
    let mut c = summer();
    let s = add_session(&mut c, 5, "Five");
    let mut ft = Tree::new(&c, None, None, FORMAT_NONE, 0);
    ft.defaults(None, Some(s), None, None);
    assert_eq!(
        ft.expand("#{session_id} #{session_tabs} #{session_format} #{tab_format}"),
        "$5 0 1 0"
    );
    assert_eq!(
        ft.expand("#{session_alerts}|#{session_stack}|#{session_grouped}"),
        "||0"
    );
    assert_eq!(ft.expand("#{server_sessions} #{next_session_id}"), "2 $0");
    assert_eq!(
        ft.field("session_hidden"),
        Some(fields::Value::Flag(Some(false)))
    );
    assert_eq!(ft.field("pane_id"), Some(fields::Value::Pane(None)));
    assert_eq!(ft.field("no_such_field"), None);
}

#[test]
fn strftime_texts() {
    // 2026-12-06 03:14:18 UTC, a Sunday.
    let tm = time::broken_down(1_796_526_858, 0, false, "UTC");
    assert_eq!(
        (tm.year + 1900, tm.mon + 1, tm.mday, tm.wday),
        (2026, 12, 6, 0)
    );
    assert_eq!(time::strftime("ok %H:%M", &tm), "ok 03:14");
    assert_eq!(
        time::strftime("%Y-%m-%d %j %a %b %e", &tm),
        "2026-12-06 340 Sun Dec  6"
    );
    assert_eq!(time::strftime("100%%", &tm), "100%");
    assert_eq!(time::strftime("sale 50%Q off", &tm), "sale 50%Q off");
    assert_eq!(
        time::strftime("popup -w 90% -h 80%", &tm),
        "popup -w 90% -h 80%"
    );
    assert_eq!(time::ctime(&tm), "Sun Dec  6 03:14:18 2026");
    assert_eq!(
        time::strftime("%z %Z", &time::broken_down(0, -8 * 3600, false, "PST")),
        "-0800 PST"
    );
    #[cfg(windows)]
    {
        assert_eq!(
            time::strftime("pad %-H trailing %", &tm),
            "pad %-H trailing %"
        );
        assert_eq!(time::strftime("%#d %Ey %OH", &tm), "6 26 03");
        assert!(time::take_reports()
            .iter()
            .any(|r| r.ends_with("left as text: sale 50%Q off")));
    }
    #[cfg(not(windows))]
    {
        assert_eq!(
            time::strftime("pad %-H trailing %", &tm),
            "pad 3 trailing %"
        );
        assert_eq!(time::strftime("%#d %Ey %OH", &tm), "06 26 03");
    }
}

#[test]
fn pretty_times() {
    let now = time::broken_down(1_796_526_858, 0, false, "UTC");
    let hour_ago = time::broken_down(1_796_526_858 - 3600, 0, false, "UTC");
    assert_eq!(time::pretty_time_at(&hour_ago, &now, 3600, false), "02:14");
    let week_ago = time::broken_down(1_796_526_858 - 7 * 86_400, 0, false, "UTC");
    assert_eq!(
        time::pretty_time_at(&week_ago, &now, 7 * 86_400, false),
        "Sun29"
    );
    let months = time::broken_down(1_796_526_858 - 100 * 86_400, 0, false, "UTC");
    assert_eq!(
        time::pretty_time_at(&months, &now, 100 * 86_400, false),
        "28Aug"
    );
    let years = time::broken_down(1_796_526_858 - 800 * 86_400, 0, false, "UTC");
    assert_eq!(
        time::pretty_time_at(&years, &now, 800 * 86_400, false),
        "Sep24"
    );
}

#[test]
fn skip_finds_the_end() {
    assert_eq!(skip("a,b", ","), Some(1));
    assert_eq!(skip("#{a,b},c", ","), Some(6));
    assert_eq!(skip("#,a,b", ","), Some(3));
    assert_eq!(skip("abc", ","), None);
}

#[test]
fn a_callers_own_variables() {
    let c = summer();
    let ctx = Context {
        session: Some(SessionId(0)),
        ..Context::default()
    };
    let extra = [("command_list_name", "pane split".to_string())];
    assert_eq!(
        expand_with(&c, &ctx, &extra, "#S: #{command_list_name}"),
        "Summer: pane split"
    );
    assert_eq!(expand(&c, &ctx, "#S"), "Summer");
}
