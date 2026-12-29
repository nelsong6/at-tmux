//! environment: set, show (cmd-set-environment.c, cmd-show-environment.c). Every change goes
//! through objects::environment::change, the one way the world's environments change.

use super::outside::{self, Run};
use crate::command::{CmdResult, CommandEntry, TargetKind};
use crate::objects::environment::{self as env, Change, Entry, Which, HIDDEN};
use crate::Core;
use at_language::request::Request;

/// The environment -g or -t names, or the error the C gives for neither.
fn which(run: &mut dyn Run, global: bool, target_text: Option<&str>) -> Option<Which> {
    if global {
        return Some(Which::Global);
    }
    match (run.target().session, target_text) {
        (Some(s), _) => Some(Which::Session(s)),
        (None, Some(t)) => {
            run.error(&format!("no such session: {t}"));
            None
        }
        (None, None) => {
            run.error("no current session");
            None
        }
    }
}

/// cmd_set_environment_exec.
pub fn set(core: &mut Core, run: &mut dyn Run, r: &at_language::EnvironmentSet) -> CmdResult {
    let name = r.name.as_str();
    if name.is_empty() {
        run.error("empty variable name");
        return CmdResult::Error;
    }
    if name.contains('=') {
        run.error("variable name contains =");
        return CmdResult::Error;
    }
    let value = match (&r.value, r.expand_format) {
        (Some(v), true) => Some(outside::expand(core, run, v)),
        (v, _) => v.clone(),
    };
    let target = outside::target_text(&r.session);
    let Some(which) = which(run, r.global, target.as_deref()) else {
        return CmdResult::Error;
    };

    if r.unset {
        if value.is_some() {
            run.error("can't specify a value with -u");
            return CmdResult::Error;
        }
        env::change(core, which, name, Change::Unset, 0, None);
    } else if r.remove {
        if value.is_some() {
            run.error("can't specify a value with -r");
            return CmdResult::Error;
        }
        env::change(core, which, name, Change::Remove, 0, None);
    } else {
        let Some(value) = value else {
            run.error("no value specified");
            return CmdResult::Error;
        };
        let flags = if r.hidden { HIDDEN } else { 0 };
        env::change(core, which, name, Change::Set, flags, Some(&value));
    }
    CmdResult::Normal
}

/// cmd_show_environment_escape: $ ` " and \ escaped, as POSIX reads them in double quotes.
pub fn shell_escape(value: &str) -> String {
    let mut out = String::with_capacity(value.len() * 2);
    for c in value.chars() {
        if matches!(c, '$' | '`' | '"' | '\\') {
            out.push('\\');
        }
        out.push(c);
    }
    out
}

/// One variable as show prints it (cmd_show_environment_print), or None when -h and its
/// hiddenness don't match. A tool's answer takes it typed instead.
fn line(e: &Entry, hidden: bool, shell: bool) -> Option<String> {
    if hidden != (e.flags & HIDDEN != 0) {
        return None;
    }
    Some(match (&e.value, shell) {
        (Some(v), false) => format!("{}={v}", e.name),
        (None, false) => format!("-{}", e.name),
        (Some(v), true) => format!("{}=\"{}\"; export {};", e.name, shell_escape(v), e.name),
        (None, true) => format!("unset {};", e.name),
    })
}

/// cmd_show_environment_exec.
pub fn show(core: &Core, run: &mut dyn Run, r: &at_language::EnvironmentShow) -> CmdResult {
    let target = outside::target_text(&r.session);
    if let Some(t) = &target {
        if run.target().session.is_none() {
            run.error(&format!("no such session: {t}"));
            return CmdResult::Error;
        }
    }
    let Some(which) = which(run, r.global, target.as_deref()) else {
        return CmdResult::Error;
    };
    let Some(environment) = env::get(core, which) else {
        return CmdResult::Error;
    };

    let entries: Vec<&Entry> = match &r.name {
        Some(name) => match environment.find(name) {
            Some(e) => vec![e],
            None => {
                run.error(&format!("unknown variable: {name}"));
                return CmdResult::Error;
            }
        },
        None => environment.iter().collect(),
    };

    if run.wants_answer(core) {
        let variables = entries
            .iter()
            .filter(|e| r.hidden == (e.flags & HIDDEN != 0))
            .map(|e| at_language::EnvironmentVariable {
                name: e.name.clone(),
                value: e.value.clone(),
                hidden: e.flags & HIDDEN != 0,
            })
            .collect();
        run.answer(at_language::Answer {
            answer: Some(at_language::answer::Answer::Environment(
                at_language::Environment { variables },
            )),
        });
        return CmdResult::Normal;
    }
    for e in entries {
        if let Some(text) = line(e, r.hidden, r.shell_form) {
            run.print(&text);
        }
    }
    CmdResult::Normal
}

fn exec_set(core: &mut Core, item: &mut crate::command::queue::Item) -> CmdResult {
    let Some(Request::EnvironmentSet(r)) = outside::request(item).cloned() else {
        return CmdResult::Error;
    };
    if outside::resolve_target(core, item, r.session.as_ref(), TargetKind::Session).is_err() {
        return CmdResult::Error;
    }
    set(core, item, &r)
}

fn exec_show(core: &mut Core, item: &mut crate::command::queue::Item) -> CmdResult {
    let Some(Request::EnvironmentShow(r)) = outside::request(item).cloned() else {
        return CmdResult::Error;
    };
    if outside::resolve_target(core, item, r.session.as_ref(), TargetKind::Session).is_err() {
        return CmdResult::Error;
    }
    show(core, item, &r)
}

pub static SET: CommandEntry = CommandEntry {
    piece: "sessions",
    noun: "environment",
    verb: "set",
    old_name: Some("set-environment"),
    alias: Some("setenv"),
    usage: "[-Fhgru] [-t target-session] variable [value]",
    target: TargetKind::Session,
    flags: outside::AFTER_HOOK,
    exec: exec_set,
};

pub static SHOW: CommandEntry = CommandEntry {
    piece: "sessions",
    noun: "environment",
    verb: "show",
    old_name: Some("show-environment"),
    alias: Some("showenv"),
    usage: "[-hgs] [-t target-session] [variable]",
    target: TargetKind::Session,
    flags: outside::AFTER_HOOK,
    exec: exec_show,
};

pub fn register(registry: &mut crate::registry::Registry) -> Result<(), String> {
    registry.command("sessions", &SET)?;
    registry.command("sessions", &SHOW)
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::commands::outside::testing::{core, Collect};

    fn set_global(core: &mut Core, name: &str, value: Option<&str>, hidden: bool) -> Collect {
        let mut run = Collect::default();
        let r = at_language::EnvironmentSet {
            name: name.into(),
            value: value.map(String::from),
            global: true,
            hidden,
            ..Default::default()
        };
        set(core, &mut run, &r);
        run
    }

    #[test]
    fn names_are_checked_before_anything_else() {
        let mut core = core();
        assert_eq!(
            set_global(&mut core, "", Some("v"), false).errors,
            ["empty variable name"]
        );
        assert_eq!(
            set_global(&mut core, "A=B", Some("v"), false).errors,
            ["variable name contains ="]
        );
        assert_eq!(
            set_global(&mut core, "A", None, false).errors,
            ["no value specified"]
        );
    }

    #[test]
    fn without_g_a_session_is_needed() {
        let mut core = core();
        let mut run = Collect::default();
        let r = at_language::EnvironmentSet {
            name: "A".into(),
            value: Some("1".into()),
            ..Default::default()
        };
        assert_eq!(set(&mut core, &mut run, &r), CmdResult::Error);
        assert_eq!(run.errors, ["no current session"]);
        let mut run = Collect::default();
        let r = at_language::EnvironmentShow {
            session: Some(at_language::Target {
                target: Some(at_language::target::Target::Spec("nope".into())),
            }),
            ..Default::default()
        };
        assert_eq!(show(&core, &mut run, &r), CmdResult::Error);
        assert_eq!(run.errors, ["no such session: nope"]);
    }

    #[test]
    fn set_show_unset_and_remove_as_the_c() {
        let mut core = core();
        set_global(&mut core, "ZED", Some("a \"$b\""), false);
        set_global(&mut core, "SECRET", Some("s"), true);
        let mut run = Collect::default();
        let r = at_language::EnvironmentSet {
            name: "GONE".into(),
            global: true,
            remove: true,
            ..Default::default()
        };
        set(&mut core, &mut run, &r);
        let r = at_language::EnvironmentSet {
            name: "X".into(),
            value: Some("v".into()),
            global: true,
            unset: true,
            ..Default::default()
        };
        set(&mut core, &mut run, &r);
        assert_eq!(run.errors, ["can't specify a value with -u"]);

        let show_all = |core: &Core, hidden: bool, shell: bool| {
            let mut run = Collect::default();
            let r = at_language::EnvironmentShow {
                global: true,
                hidden,
                shell_form: shell,
                ..Default::default()
            };
            show(core, &mut run, &r);
            run.printed
        };
        assert_eq!(show_all(&core, false, false), ["-GONE", "ZED=a \"$b\""]);
        assert_eq!(
            show_all(&core, false, true),
            ["unset GONE;", "ZED=\"a \\\"\\$b\\\"\"; export ZED;"]
        );
        assert_eq!(show_all(&core, true, false), ["SECRET=s"]);

        let mut run = Collect::default();
        let r = at_language::EnvironmentShow {
            global: true,
            name: Some("NOPE".into()),
            ..Default::default()
        };
        show(&core, &mut run, &r);
        assert_eq!(run.errors, ["unknown variable: NOPE"]);
    }

    #[test]
    fn a_tool_gets_variables_typed() {
        let mut core = core();
        set_global(&mut core, "A", Some("1"), false);
        let mut run = Collect {
            tool: true,
            ..Default::default()
        };
        show(
            &core,
            &mut run,
            &at_language::EnvironmentShow {
                global: true,
                ..Default::default()
            },
        );
        let Some(at_language::answer::Answer::Environment(e)) = &run.answers[0].answer else {
            panic!("environment answer");
        };
        assert_eq!(e.variables[0].name, "A");
        assert_eq!(e.variables[0].value.as_deref(), Some("1"));
    }
}
