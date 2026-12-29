//! What a client below the server's integrity level may run (server-low.c), as the gate.
//!
//! On Windows an agent runs under the user's own account at Low integrity, so Windows
//! refuses its writes outside folders labelled Low; the server runs at the user's level, so
//! anything it ran or wrote for such a client would be the agent's write as the user. Such
//! a client opens only the server's low pipe and is marked low-trust; its requests carry
//! it, and `config load` passes it to the requests it runs.
//!
//! It may only read, or set a tab's or pane's state the agent tools keep there: nothing
//! that starts a program, writes a file, makes a pane or tab, or sends input to a pane, and
//! no argument holding `#(`, which a format would run. The options it may set are named
//! here, each value checked by what it holds, since the world's built-ins read some of
//! them into what they run.

use at_language::request::Request as R;

pub type Gate = fn(&crate::Core, &crate::command::queue::Item) -> Result<(), String>;

/// What an option a low client may set holds.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum LowValue {
    /// Text, which formats may show but not expand.
    Text,
    /// An agent's session ID: put into what runs.
    Id,
    /// An agent's folder: put into what runs.
    Path,
}

const OPTIONS: &[(&str, LowValue)] = &[
    // claude-pane: Claude Code and Codex hooks.
    ("@claude", LowValue::Text),
    ("@claude-hold", LowValue::Text),
    ("@claude-session", LowValue::Id),
    ("@claude-cwd", LowValue::Path),
    ("@codex-session", LowValue::Id),
    ("@codex-cwd", LowValue::Path),
    ("@codex-turn", LowValue::Text),
    ("@codex-end-turn", LowValue::Text),
    ("@codex-end-state", LowValue::Text),
    ("@codex-stopped-turn", LowValue::Text),
    ("@codex-monitor-bell", LowValue::Text),
    ("@agent-question-sync", LowValue::Text),
    ("@agent-question-async", LowValue::Text),
    ("@strip-active", LowValue::Id),
    // strip's panel, and strip-owner's strip.
    ("@strip-panel", LowValue::Text),
    ("@claude-closed", LowValue::Text),
    ("@strip-who", LowValue::Text),
    ("@strip-plan", LowValue::Text),
    ("@strip-pr", LowValue::Text),
    ("@strip-pr-colour", LowValue::Text),
    ("@strip-pr-url", LowValue::Text),
    ("@strip-ticket", LowValue::Text),
    ("@strip-focus-ticket", LowValue::Text),
    ("@strip-more", LowValue::Text),
    ("@strip-followups", LowValue::Text),
    ("@strip-reviews", LowValue::Text),
    ("@strip-agents", LowValue::Text),
    ("@strip-usage", LowValue::Text),
    ("@strip-ci", LowValue::Text),
];

/// Options of the world's own a low client may set: none runs or writes anything.
const REAL_OPTIONS: &[&str] = &[
    // claude-pane, while Codex works.
    "monitor-bell",
];

/// A refusal: what a client at Low integrity can't do (server_low_refuse).
fn refuse(command: &str, why: &str) -> String {
    format!("{command}: {why} (a client at Low integrity, such as an agent, can't)")
}

fn has_job(s: &str) -> bool {
    s.contains("#(")
}

/// No argument may hold a job: a format would run it as the user.
fn no_job(command: &str, strings: &[&str]) -> Result<(), String> {
    if strings.iter().any(|s| has_job(s)) {
        return Err(refuse(command, "a format with #() runs a command"));
    }
    Ok(())
}

fn value_text(v: &Option<at_language::Value>) -> Option<String> {
    use at_language::value::Value as V;
    match v.as_ref()?.value.as_ref()? {
        V::Text(t) => Some(t.clone()),
        V::Number(n) => Some(n.to_string()),
        V::Flag(f) => Some(if *f { "on" } else { "off" }.to_string()),
        V::Time(t) => Some(t.to_string()),
        V::Unset(_) => None,
        V::Pane(p) => Some(format!("%{}", p.id)),
        V::Tab(t) => Some(format!("@{}", t.id)),
        V::Session(s) => Some(format!("${}", s.id)),
    }
}

/// An option set's checks (server_low_set_option, server_low_set_pane_option) and its
/// option's (server_low_option).
fn option_set(o: &at_language::OptionSet) -> Result<(), String> {
    use at_language::OptionScope as S;
    let name = "option set";
    let value = value_text(&o.value);
    no_job(name, &[&o.name, value.as_deref().unwrap_or("")])?;
    if o.global || o.scope == S::Server as i32 {
        return Err(refuse(name, "-g and -s set what every pane reads"));
    }
    if o.append {
        return Err(refuse(name, "-a appends"));
    }
    if o.scope != S::Pane as i32 && o.scope != S::Tab as i32 {
        return Err(refuse(
            name,
            "only a window's (-w) or pane's (-p) option is allowed",
        ));
    }
    let (opt, idx) = split_index(&o.name);
    // With -F the value is a format until option set expands it, and option set checks what
    // it expands to (server_low_option after -F, as the C's cmd-set-option did); here only
    // the name and index are.
    let value = if o.expand_format {
        Some("")
    } else {
        value.as_deref()
    };
    option(opt, idx, value)
}

/// `name[i]`'s name and index.
fn split_index(name: &str) -> (&str, Option<u32>) {
    if let Some(open) = name.find('[') {
        if let Some(rest) = name[open + 1..].strip_suffix(']') {
            if let Ok(i) = rest.parse() {
                return (&name[..open], Some(i));
            }
        }
    }
    (name, None)
}

/// Why `value` is wrong for an option holding `what` (server_low_bad_value).
fn bad_value(what: LowValue, value: &str) -> Option<&'static str> {
    if value.bytes().any(|b| b < 0x20 || b == 0x7f) {
        return Some("a control character");
    }
    match what {
        LowValue::Id => {
            if value.len() > 128 {
                return Some("more than 128 characters");
            }
            if value
                .bytes()
                .any(|b| !b.is_ascii_alphanumeric() && !b"._-".contains(&b))
            {
                return Some("other than letters, digits, . _ and -");
            }
        }
        LowValue::Path => {
            if value.chars().any(|c| "\"'`;#{}$&|<>%^".contains(c)) {
                return Some("a quote or a character commands treat specially");
            }
        }
        LowValue::Text => {
            if value.contains("#(") || value.contains("#{") {
                return Some("a format, which a status line could expand");
            }
        }
    }
    None
}

/// Whether a low client may set option `name` (its format expanded) at `idx` to `value`
/// (after -F); `None` unsets (server_low_option). option set calls this again once it has
/// expanded what it will set.
pub fn option(name: &str, idx: Option<u32>, value: Option<&str>) -> Result<(), String> {
    let command = "option set";
    if idx.is_some() {
        return Err(refuse(command, "an array option's index can't be set"));
    }
    if REAL_OPTIONS.contains(&name) {
        return Ok(());
    }
    let Some(&(_, what)) = OPTIONS.iter().find(|(n, _)| *n == name) else {
        return Err(refuse(
            command,
            &format!("{name} isn't one of the options allowed"),
        ));
    };
    let Some(value) = value else { return Ok(()) };
    if let Some(bad) = bad_value(what, value) {
        return Err(refuse(command, &format!("{name}'s value has {bad}")));
    }
    Ok(())
}

/// Whether a low client may run `request` (server_low_command), by what it is.
pub fn request(core: &crate::Core, request: &crate::command::Request) -> Result<(), String> {
    match request {
        // Reading.
        R::MessageShow(m) => {
            no_job("message show", &[&m.text])?;
            if !m.input.is_empty() {
                return Err(refuse("message show", "-I sends input to a pane"));
            }
            Ok(())
        }
        R::OptionShow(o) => no_job("option show", &[o.name.as_deref().unwrap_or("")]),
        R::List(l) => no_job("list", &[&l.order]),
        R::Query(_) => Ok(()),
        // Whether a session is there: server-low.c's "session has", a read like the lists.
        R::SessionHas(_) => Ok(()),
        R::CommandList(l) => no_job(
            "command list",
            &[l.format.as_deref().unwrap_or(""), &l.command.join(" ")],
        ),
        R::KeyList(k) => no_job(
            "key list",
            &[
                k.table.as_deref().unwrap_or(""),
                k.key.as_deref().unwrap_or(""),
                k.prefix.as_deref().unwrap_or(""),
            ],
        ),
        R::PaneCapture(p) => {
            // Only -p (server_low_capture_pane): without it the capture is a paste buffer.
            if !p.print || p.buffer.is_some() {
                return Err(refuse(
                    "pane capture",
                    "only -p, printing it, is allowed; a buffer is pasted into panes",
                ));
            }
            Ok(())
        }
        // A tab's or pane's state, kept by the agent tools.
        R::OptionSet(o) => option_set(o),
        R::SetOptions(s) => s.options.iter().try_for_each(|o| option_set(o)),
        R::TabSetStatus(_) | R::SessionSetStatus(_) => Ok(()),
        R::SoundPlay(s) => no_job("sound play", &[&s.sound, s.reason.as_deref().unwrap_or("")]),
        // The C's "channel wait" was every channel verb (-S, -L, -U), typed apart here.
        R::ChannelWait(w) => no_job("channel wait", &[&w.channel]),
        R::ChannelSignal(w) => no_job("channel signal", &[&w.channel]),
        R::ChannelLock(w) => no_job("channel lock", &[&w.channel]),
        R::ChannelUnlock(w) => no_job("channel unlock", &[&w.channel]),
        // Running others of these, which are checked in turn.
        R::ConfigLoad(c) => {
            let paths: Vec<&str> = c.paths.iter().map(String::as_str).collect();
            no_job("config load", &paths)
        }
        R::Batch(b) => b
            .requests
            .iter()
            .filter_map(|r| r.request.as_ref())
            .try_for_each(|r| self::request(core, r)),
        _ => {
            let name = super::seams::request_spoken(request);
            Err(refuse(&name, "it isn't one of the commands allowed"))
        }
    }
}

/// The gate on a low client's items (command_gate_set's command half).
pub fn gate(core: &crate::Core, item: &crate::command::queue::Item) -> Result<(), String> {
    if !item.low_trust {
        return Ok(());
    }
    match item.request() {
        Some(r) => request(core, r),
        None => Ok(()),
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use at_language::{OptionScope, OptionSet, Value};

    fn core() -> crate::Core {
        crate::Core::new(ordos_platform::reactor::Reactor::new())
    }

    fn req(r: R) -> crate::command::Request {
        r
    }

    fn set(scope: OptionScope, name: &str, v: &str) -> crate::command::Request {
        req(R::OptionSet(OptionSet {
            scope: scope as i32,
            name: name.into(),
            value: Some(Value {
                value: Some(at_language::value::Value::Text(v.into())),
            }),
            ..Default::default()
        }))
    }

    #[test]
    fn agents_set_their_own_pane_and_tab_options() {
        let core = core();
        assert!(request(&core, &set(OptionScope::Pane, "@claude", "working")).is_ok());
        assert!(request(&core, &set(OptionScope::Tab, "monitor-bell", "on")).is_ok());
        assert!(request(
            &core,
            &set(OptionScope::Pane, "@claude-session", "abc-1.2_3")
        )
        .is_ok());
    }

    #[test]
    fn a_format_value_is_checked_once_expanded() {
        let core = core();
        let mut r = set(
            OptionScope::Pane,
            "@agent-question-sync",
            "#{e|+:0#{@agent-question-sync},1}",
        );
        if let R::OptionSet(o) = &mut r {
            o.expand_format = true;
        }
        assert!(
            request(&core, &r).is_ok(),
            "option set does the value's check after -F"
        );
        if let R::OptionSet(o) = &mut r {
            o.name = "@at-menu".into();
        }
        assert!(request(&core, &r)
            .unwrap_err()
            .contains("@at-menu isn't one of the options allowed"));
    }

    #[test]
    fn agents_read_and_use_channels_as_server_low_c_let_them() {
        let core = core();
        assert!(request(&core, &R::SessionHas(Default::default())).is_ok());
        let ch = |c: &str| c.to_string();
        assert!(request(
            &core,
            &R::ChannelSignal(at_language::ChannelSignal { channel: ch("c") })
        )
        .is_ok());
        assert!(request(
            &core,
            &R::ChannelLock(at_language::ChannelLock { channel: ch("c") })
        )
        .is_ok());
        assert!(request(
            &core,
            &R::ChannelUnlock(at_language::ChannelUnlock { channel: ch("c") })
        )
        .is_ok());
        let e = request(
            &core,
            &R::ChannelSignal(at_language::ChannelSignal {
                channel: ch("#(x)"),
            }),
        )
        .unwrap_err();
        assert!(e.contains("a format with #() runs a command"));
    }

    #[test]
    fn what_a_low_client_is_refused_says_why() {
        let core = core();
        let e = request(&core, &set(OptionScope::Server, "@claude", "x")).unwrap_err();
        assert_eq!(
            e,
            "option set: -g and -s set what every pane reads (a client at Low integrity, such as an agent, can't)"
        );
        let e = request(&core, &set(OptionScope::Session, "@claude", "x")).unwrap_err();
        assert!(e.contains("only a window's (-w) or pane's (-p) option is allowed"));
        let e = request(&core, &set(OptionScope::Pane, "@at-menu", "x")).unwrap_err();
        assert!(e.contains("@at-menu isn't one of the options allowed"));
        let e = request(&core, &set(OptionScope::Pane, "@claude", "#{E:x}")).unwrap_err();
        assert!(e.contains("@claude's value has a format, which a status line could expand"));
        let e = request(&core, &set(OptionScope::Pane, "@claude", "#(rm)")).unwrap_err();
        assert!(e.contains("a format with #() runs a command"));
        let e = request(&core, &set(OptionScope::Pane, "@claude-session", "a b")).unwrap_err();
        assert!(e.contains("other than letters, digits, . _ and -"));
        let e = request(&core, &set(OptionScope::Pane, "@claude-cwd", "C:\\x;y")).unwrap_err();
        assert!(e.contains("a quote or a character commands treat specially"));
        let e = request(&core, &set(OptionScope::Pane, "@claude[1]", "x")).unwrap_err();
        assert!(e.contains("an array option's index can't be set"));
        let e = request(&core, &set(OptionScope::Pane, "@claude", "a\nb")).unwrap_err();
        assert!(e.contains("a control character"));
    }

    #[test]
    fn capture_only_prints_and_messages_send_no_input() {
        let core = core();
        let p = at_language::PaneCapture {
            buffer: Some("b".into()),
            ..Default::default()
        };
        assert!(request(&core, &req(R::PaneCapture(p)))
            .unwrap_err()
            .contains("only -p"));
        assert!(request(&core, &req(R::PaneCapture(Default::default())))
            .unwrap_err()
            .contains("only -p"));
        let p = at_language::PaneCapture {
            print: true,
            ..Default::default()
        };
        assert!(request(&core, &req(R::PaneCapture(p))).is_ok());
        let m = at_language::MessageShow {
            input: b"x".to_vec(),
            ..Default::default()
        };
        assert!(request(&core, &req(R::MessageShow(m)))
            .unwrap_err()
            .contains("-I sends input"));
    }

    #[test]
    fn a_batch_is_checked_request_by_request() {
        let core = core();
        let b = at_language::Batch {
            requests: vec![
                at_language::Request {
                    request: Some(set(OptionScope::Pane, "@claude", "ok")),
                },
                at_language::Request {
                    request: Some(set(OptionScope::Pane, "@nope", "x")),
                },
            ],
        };
        assert!(request(&core, &req(R::Batch(b))).is_err());
    }
}
