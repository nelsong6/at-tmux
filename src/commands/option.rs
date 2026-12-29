//! option: set, show (cmd-set-option.c, cmd-show-options.c). `hook set` and `hook show` are
//! the same functions over the hooks (hook.rs), as set-hook and show-hooks shared these execs.
//!
//! Stated differences from the C (nothing reads them):
//! - The option name is not expanded as a format (format_single_from_target on argument):
//!   formats are for drawing (docs/PLAN.md decision 6). `-F` still expands the value.
//! - set-window-option and show-window-options (the old -w commands) are not commands of the
//!   world; `option set -w` is.
//! - A hook's action is one typed action (a request or a handler), never parsed text.

use super::outside::{self, Run};
use crate::command::{CmdResult, CommandEntry, Found, TargetKind};
use crate::keys::bindings::Action;
use crate::options::{self, OptionItem, OptionType, Place, Scope, ScopeFlags, Value};
use crate::Core;
use at_language::request::Request;
use at_language::{value, OptionScope};

/// Which of the two commands sharing these functions runs (the C's cmd_get_entry tests).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Of {
    Options,
    Hooks,
}

/// What `option set` or `hook set` was asked, read from its typed request.
#[derive(Default)]
pub struct Set {
    pub name: String,
    pub value: Option<String>,
    /// A hook's typed action (a tool's or a person's), kept as it is.
    pub action: Option<Action>,
    pub flags: ScopeFlags,
    pub target_text: Option<String>,
    pub append: bool,
    pub expand: bool,
    pub only_if_unset: bool,
    pub quiet: bool,
    pub unset: bool,
    pub unset_in_panes: bool,
    pub run_now: bool,
}

/// An option value as the text the option reads (args_string of a value position).
pub fn value_text(v: &at_language::Value) -> Option<String> {
    Some(match v.value.as_ref()? {
        value::Value::Text(s) => s.clone(),
        value::Value::Number(n) => n.to_string(),
        value::Value::Flag(b) => if *b { "on" } else { "off" }.to_string(),
        value::Value::Time(t) => t.to_string(),
        value::Value::Unset(_) => return None,
        value::Value::Pane(p) => format!("%{}", p.id),
        value::Value::Tab(w) => format!("@{}", w.id),
        value::Value::Session(s) => format!("${}", s.id),
    })
}

/// The scope flags an OptionScope says (-s, -w, -p).
pub fn scope_flags(scope: i32, global: bool) -> ScopeFlags {
    let scope = OptionScope::try_from(scope).unwrap_or(OptionScope::Session);
    ScopeFlags {
        global,
        server: scope == OptionScope::Server,
        window: scope == OptionScope::Tab,
        pane: scope == OptionScope::Pane,
        tab_command: false,
    }
}

/// option set's request read.
pub fn read_set(r: &at_language::OptionSet) -> Set {
    let unset = r
        .value
        .as_ref()
        .is_some_and(|v| matches!(v.value, Some(value::Value::Unset(_))));
    Set {
        name: r.name.clone(),
        value: r.value.as_ref().and_then(value_text),
        action: None,
        flags: scope_flags(r.scope, r.global),
        target_text: outside::target_text(&r.target),
        append: r.append,
        expand: r.expand_format,
        only_if_unset: r.only_if_unset,
        quiet: r.quiet,
        unset,
        unset_in_panes: r.unset_in_panes,
        run_now: false,
    }
}

/// Removes or defaults the option, failing the command with its cause.
fn remove(core: &mut Core, run: &mut dyn Run, place: Place, name: &str, idx: Option<u32>) -> bool {
    match options::remove_or_default(core, place, name, idx) {
        Ok(()) => true,
        Err(cause) => {
            run.error(&cause);
            false
        }
    }
}

/// cmd_set_option_exec: set, unset or append to an option (or a hook) at the place its
/// scope and the target give.
pub fn set(core: &mut Core, run: &mut dyn Run, of: Of, args: &Set) -> CmdResult {
    let argument = args.name.as_str();

    // hook set -R: fire the hook straight away.
    if of == Of::Hooks && args.run_now {
        outside::run_hook_now(core, run, argument);
        return CmdResult::Normal;
    }

    // What changes is reported to tools once, as it ends up.
    options::change_begin(core);
    let result = set_open(core, run, of, args);
    options::change_end(core);
    result
}

fn set_open(core: &mut Core, run: &mut dyn Run, of: Of, args: &Set) -> CmdResult {
    let argument = args.name.as_str();
    let (name, idx) = match options::match_name(core, argument) {
        Ok(found) => found,
        Err(_) if args.quiet => return CmdResult::Normal,
        Err(true) => {
            run.error(&format!("ambiguous option: {argument}"));
            return CmdResult::Error;
        }
        Err(false) => {
            run.error(&format!("invalid option: {argument}"));
            return CmdResult::Error;
        }
    };
    let expanded;
    let value = match (&args.value, args.expand) {
        (Some(v), true) => {
            expanded = outside::expand(core, run, v);
            Some(expanded.as_str())
        }
        (v, _) => v.as_deref(),
    };
    // A hook's typed action is kept as it is; as text it is the action's words.
    let action_text = args.action.as_ref().map(super::key::action_text);
    let value = value.or(action_text.as_deref());

    if run.low_trust() {
        let gated = if args.unset { None } else { value };
        if let Err(cause) = outside::gate_option(core, &name, idx, gated) {
            run.error(&cause);
            return CmdResult::Error;
        }
    }

    // The scope and the options the option goes in.
    let target = run.target();
    let (place, scope) = match options::scope_from_name(
        core,
        args.flags,
        &name,
        &target,
        args.target_text.as_deref(),
    ) {
        Ok(found) => found,
        Err(_) if args.quiet => return CmdResult::Normal,
        Err(cause) => {
            run.error(&cause);
            return CmdResult::Error;
        }
    };
    let here = options::options_at(core, place).and_then(|oo| oo.get_only(&name));
    let held = here.is_some();
    let parent = options::get_item(core, place, &name).map(|(_, o)| o);
    let parent_is_array = parent.is_some_and(OptionItem::is_array);
    let parent_entry = parent.and_then(|o| o.table);

    // Array options and indexes must match up.
    if idx.is_some() && (name.starts_with('@') || !parent_is_array) {
        run.error(&format!("not an array: {argument}"));
        return CmdResult::Error;
    }

    // With -o, the option must not be set already.
    if !args.unset && args.only_if_unset {
        let already = match (here, idx) {
            (None, _) => false,
            (Some(_), None) => true,
            (Some(o), Some(i)) => options::array_get(o, i).is_some(),
        };
        if already {
            if args.quiet {
                return CmdResult::Normal;
            }
            run.error(&format!("already set: {argument}"));
            return CmdResult::Error;
        }
    }

    // -U unsets it in every pane of the tab too.
    if args.unset_in_panes && scope == Scope::TAB {
        let panes: Vec<_> = target
            .tab
            .and_then(|t| core.tabs.get(&t))
            .map(|t| t.panes.clone())
            .unwrap_or_default();
        for pane in panes {
            let has = options::options_at(core, Place::Pane(pane))
                .is_some_and(|oo| oo.get_only(&name).is_some());
            if has && !remove(core, run, Place::Pane(pane), &name, idx) {
                return CmdResult::Error;
            }
        }
    }

    if args.unset || args.unset_in_panes {
        if !held {
            return CmdResult::Normal;
        }
        if !remove(core, run, place, &name, idx) {
            return CmdResult::Error;
        }
    } else if name.starts_with('@') {
        let Some(value) = value else {
            run.error("empty value");
            return CmdResult::Error;
        };
        options::set_string(core, place, &name, args.append, value);
    } else if idx.is_none() && !parent_is_array {
        let Some(entry) = parent_entry else {
            run.error(&format!("invalid option: {argument}"));
            return CmdResult::Error;
        };
        if let Err(cause) =
            options::from_string(core, place, Some(entry), entry.name, value, args.append)
        {
            run.error(&cause);
            return CmdResult::Error;
        }
    } else {
        let Some(value) = value else {
            run.error("empty value");
            return CmdResult::Error;
        };
        let Some(entry) = parent_entry else {
            run.error(&format!("not an array: {argument}"));
            return CmdResult::Error;
        };
        if !held {
            make_empty(core, place, entry);
        }
        let done = if let (Some(action), Of::Hooks) = (&args.action, of) {
            if idx.is_none() && !args.append {
                options::array_clear(core, place, &name);
            }
            options::array_add_commands(core, place, &name, idx, vec![action.clone()])
        } else if let Some(i) = idx {
            options::array_set(core, place, &name, i, Some(value), args.append)
        } else {
            if !args.append {
                options::array_clear(core, place, &name);
            }
            options::array_assign(core, place, &name, value)
        };
        if let Err(cause) = done {
            run.error(&cause);
            return CmdResult::Error;
        }
    }

    options::push_changes(core, &name);
    CmdResult::Normal
}

/// options_empty for an array option not yet held at a place: an empty array of the table's.
fn make_empty(core: &mut Core, place: Place, entry: &'static options::OptionEntry) {
    if let Some(oo) = options::options_at_mut(core, place) {
        oo.items.insert(
            entry.name.to_string(),
            OptionItem {
                name: entry.name.to_string(),
                table: Some(entry),
                value: Value::Array(Default::default()),
            },
        );
    }
}

/// What `option show` or `hook show` was asked.
#[derive(Default)]
pub struct Show {
    pub name: Option<String>,
    pub flags: ScopeFlags,
    pub target_text: Option<String>,
    pub inherited: bool,
    pub hooks: bool,
    pub quiet: bool,
    pub value_only: bool,
}

/// option show's request read.
pub fn read_show(r: &at_language::OptionShow) -> Show {
    Show {
        name: r.name.clone(),
        flags: scope_flags(r.scope, r.global),
        target_text: outside::target_text(&r.target),
        inherited: r.inherited,
        hooks: r.hooks,
        quiet: r.quiet,
        value_only: r.value_only,
    }
}

/// Where the shown options go: printed for a person, or typed for a tool's answer.
struct Shown<'a> {
    run: &'a mut dyn Run,
    typed: Option<Vec<at_language::OptionValue>>,
}

impl Shown<'_> {
    fn line(&mut self, text: &str) {
        self.run.print(text);
    }
}

/// cmd_show_options_exec: one option (and its array's items), or every option at a place.
pub fn show(core: &Core, run: &mut dyn Run, of: Of, args: &Show) -> CmdResult {
    let typed = run.wants_answer(core).then(Vec::new);
    let mut out = Shown { run, typed };
    let result = show_into(core, &mut out, of, args);
    if let Some(options) = out.typed.take() {
        out.run.answer(at_language::Answer {
            answer: Some(at_language::answer::Answer::Options(at_language::Options {
                options,
            })),
        });
    }
    result
}

fn show_into(core: &Core, out: &mut Shown, of: Of, args: &Show) -> CmdResult {
    let target = out.run.target();
    let Some(argument) = args.name.as_deref() else {
        return match options::scope_from_flags(args.flags, &target, args.target_text.as_deref()) {
            Ok((place, scope)) => {
                show_all(core, out, of, args, scope, place);
                CmdResult::Normal
            }
            Err(_) if args.quiet => CmdResult::Normal,
            Err(cause) => {
                out.run.error(&cause);
                CmdResult::Error
            }
        };
    };

    let (name, idx) = match options::match_name(core, argument) {
        Ok(found) => found,
        Err(_) if args.quiet => return CmdResult::Normal,
        Err(true) => {
            out.run.error(&format!("ambiguous option: {argument}"));
            return CmdResult::Error;
        }
        Err(false) => {
            out.run.error(&format!("invalid option: {argument}"));
            return CmdResult::Error;
        }
    };
    let place = match options::scope_from_name(
        core,
        args.flags,
        &name,
        &target,
        args.target_text.as_deref(),
    ) {
        Ok((place, _)) => place,
        Err(_) if args.quiet => return CmdResult::Normal,
        Err(cause) => {
            out.run.error(&cause);
            return CmdResult::Error;
        }
    };
    let mut o = options::options_at(core, place).and_then(|oo| oo.get_only(&name));
    let mut parent = false;
    if args.inherited && o.is_none() {
        o = options::get_item(core, place, &name).map(|(_, o)| o);
        parent = true;
    }
    match o {
        Some(o) => print_option(core, out, args, o, idx, parent),
        None if name.starts_with('@') => {
            if args.quiet {
                return CmdResult::Normal;
            }
            out.run.error(&format!("invalid option: {argument}"));
            return CmdResult::Error;
        }
        None => {}
    }
    CmdResult::Normal
}

fn is_string(o: &OptionItem) -> bool {
    o.table.map_or(true, |t| t.kind == OptionType::String)
}

/// cmd_show_options_print: an option, or one item of its array, or with no index every item.
fn print_option(
    core: &Core,
    out: &mut Shown,
    args: &Show,
    o: &OptionItem,
    idx: Option<u32>,
    parent: bool,
) {
    let name = match idx {
        Some(i) => format!("{}[{}]", o.name, i),
        None => {
            if let Value::Array(items) = &o.value {
                if o.is_array() {
                    if items.is_empty() {
                        if !args.value_only && out.typed.is_none() {
                            out.line(&o.name);
                        }
                        return;
                    }
                    for i in items.keys() {
                        print_option(core, out, args, o, Some(*i), parent);
                    }
                    return;
                }
            }
            o.name.clone()
        }
    };

    // A tool's answer is each option, typed.
    if let Some(typed) = out.typed.as_mut() {
        typed.push(at_language::OptionValue {
            name: name.clone(),
            value: Some(typed_value(o, idx)),
            inherited: parent,
        });
        return;
    }
    let value = options::to_string(o, idx, false);
    let star = if parent { "*" } else { "" };
    if args.value_only {
        out.line(&value);
    } else if is_string(o) {
        out.line(&format!("{name}{star} {}", outside::escape(&value)));
    } else {
        out.line(&format!("{name}{star} {value}"));
    }
}

/// answer_add_option's typing: a number as a number, a flag as a flag, the rest as its text
/// with flags numeric.
fn typed_value(o: &OptionItem, idx: Option<u32>) -> at_language::Value {
    let v = match (o.table.map(|t| t.kind), &o.value, o.is_array()) {
        (Some(OptionType::Number), Value::Number(n), false) => value::Value::Number(*n),
        (Some(OptionType::Flag), Value::Number(n), false) => value::Value::Flag(*n != 0),
        _ => value::Value::Text(options::to_string(o, idx, true)),
    };
    at_language::Value { value: Some(v) }
}

/// cmd_show_options_all: the user options held here, then the table's options of this scope
/// (hooks only for hook show, and for option show only with -H), inherited ones with -A.
fn show_all(core: &Core, out: &mut Shown, of: Of, args: &Show, scope: Scope, place: Place) {
    let Some(oo) = options::options_at(core, place) else {
        return;
    };
    if of != Of::Hooks {
        for o in oo.iter().filter(|o| o.table.is_none()) {
            print_option(core, out, args, o, None, false);
        }
    }
    for entry in options::table(core) {
        if !entry.scope.has(scope) {
            continue;
        }
        let is_hook = entry.flags & options::IS_HOOK != 0;
        if (of != Of::Hooks && !args.hooks && is_hook) || (of == Of::Hooks && !is_hook) {
            continue;
        }
        let (o, parent) = match oo.get_only(entry.name) {
            Some(o) => (o, false),
            None => {
                if !args.inherited {
                    continue;
                }
                match options::get_item(core, place, entry.name) {
                    Some((_, o)) => (o, true),
                    None => continue,
                }
            }
        };
        match &o.value {
            Value::Array(items) if o.is_array() => {
                if items.is_empty() {
                    if !args.value_only && out.typed.is_none() {
                        let star = if parent { "*" } else { "" };
                        out.line(&format!("{}{star}", o.name));
                    }
                } else {
                    for i in items.keys() {
                        print_option(core, out, args, o, Some(*i), parent);
                    }
                }
            }
            _ => print_option(core, out, args, o, None, parent),
        }
    }
}

fn exec_set(core: &mut Core, item: &mut crate::command::queue::Item) -> CmdResult {
    let Some(Request::OptionSet(r)) = outside::request(item) else {
        return CmdResult::Error;
    };
    let (args, target) = (read_set(r), r.target.clone());
    if outside::resolve_target(core, item, target.as_ref(), TargetKind::Pane).is_err() {
        return CmdResult::Error;
    }
    set(core, item, Of::Options, &args)
}

fn exec_show(core: &mut Core, item: &mut crate::command::queue::Item) -> CmdResult {
    let Some(Request::OptionShow(r)) = outside::request(item) else {
        return CmdResult::Error;
    };
    let (args, target) = (read_show(r), r.target.clone());
    if outside::resolve_target(core, item, target.as_ref(), TargetKind::Pane).is_err() {
        return CmdResult::Error;
    }
    show(core, item, Of::Options, &args)
}

pub static SET: CommandEntry = CommandEntry {
    piece: "sessions",
    noun: "option",
    verb: "set",
    old_name: Some("set-option"),
    alias: Some("set"),
    usage: "[-aFgopqsuUw] [-t target-pane] option [value]",
    target: TargetKind::Pane,
    flags: outside::AFTER_HOOK,
    exec: exec_set,
};

pub static SHOW: CommandEntry = CommandEntry {
    piece: "sessions",
    noun: "option",
    verb: "show",
    old_name: Some("show-options"),
    alias: Some("show"),
    usage: "[-AgHpqsvw] [-t target-pane] [option]",
    target: TargetKind::Pane,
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

    fn set_args(name: &str, value: Option<&str>) -> Set {
        Set {
            name: name.into(),
            value: value.map(String::from),
            flags: ScopeFlags {
                server: true,
                ..Default::default()
            },
            ..Default::default()
        }
    }

    #[test]
    fn an_unknown_option_is_invalid_and_quiet_says_nothing() {
        let mut core = core();
        let mut run = Collect::default();
        assert_eq!(
            set(
                &mut core,
                &mut run,
                Of::Options,
                &set_args("no-such-thing", Some("1"))
            ),
            CmdResult::Error
        );
        assert_eq!(run.errors, ["invalid option: no-such-thing"]);
        let mut run = Collect::default();
        let mut quiet = set_args("no-such-thing", Some("1"));
        quiet.quiet = true;
        assert_eq!(
            set(&mut core, &mut run, Of::Options, &quiet),
            CmdResult::Normal
        );
        assert!(run.errors.is_empty());
    }

    #[test]
    fn a_prefix_of_two_options_is_ambiguous() {
        let mut core = core();
        let mut run = Collect::default();
        // "status-" starts status-left, status-right, ...
        set(
            &mut core,
            &mut run,
            Of::Options,
            &set_args("status-", Some("x")),
        );
        assert_eq!(run.errors, ["ambiguous option: status-"]);
    }

    #[test]
    fn an_index_on_a_user_option_is_not_an_array() {
        let mut core = core();
        let mut run = Collect::default();
        set(
            &mut core,
            &mut run,
            Of::Options,
            &set_args("@x[1]", Some("v")),
        );
        assert_eq!(run.errors, ["not an array: @x[1]"]);
    }

    #[test]
    fn a_user_option_needs_a_value() {
        let mut core = core();
        let mut run = Collect::default();
        assert_eq!(
            set(&mut core, &mut run, Of::Options, &set_args("@x", None)),
            CmdResult::Error
        );
        assert_eq!(run.errors, ["empty value"]);
    }

    #[test]
    fn a_session_option_with_no_session_says_so() {
        let mut core = core();
        let mut run = Collect::default();
        let mut args = set_args("base-index", Some("1"));
        args.flags = ScopeFlags::default();
        set(&mut core, &mut run, Of::Options, &args);
        assert_eq!(run.errors, ["no current session"]);
        let mut run = Collect::default();
        args.target_text = Some("nosuch".into());
        set(&mut core, &mut run, Of::Options, &args);
        assert_eq!(run.errors, ["no such session: nosuch"]);
    }

    #[test]
    fn unsetting_what_is_not_held_does_nothing() {
        let mut core = core();
        let mut run = Collect::default();
        let mut args = set_args("@never", None);
        args.unset = true;
        assert_eq!(
            set(&mut core, &mut run, Of::Options, &args),
            CmdResult::Normal
        );
        assert!(run.errors.is_empty());
    }

    #[test]
    fn values_read_as_their_text() {
        let v = |x| at_language::Value { value: Some(x) };
        assert_eq!(
            value_text(&v(value::Value::Flag(true))).as_deref(),
            Some("on")
        );
        assert_eq!(
            value_text(&v(value::Value::Number(-3))).as_deref(),
            Some("-3")
        );
        assert_eq!(
            value_text(&v(value::Value::Unset(Default::default()))),
            None
        );
        let r = at_language::OptionSet {
            name: "@a".into(),
            value: Some(v(value::Value::Unset(Default::default()))),
            scope: OptionScope::Server as i32,
            ..Default::default()
        };
        let s = read_set(&r);
        assert!(s.unset && s.flags.server && s.value.is_none());
    }

    #[test]
    fn show_of_an_unknown_user_option_is_invalid() {
        let core = core();
        let mut run = Collect::default();
        let args = Show {
            name: Some("@nope".into()),
            flags: ScopeFlags {
                server: true,
                ..Default::default()
            },
            ..Default::default()
        };
        assert_eq!(show(&core, &mut run, Of::Options, &args), CmdResult::Error);
        assert_eq!(run.errors, ["invalid option: @nope"]);
    }

    #[test]
    fn show_prints_a_number_and_a_flag_as_the_c_does() {
        let core = core();
        let mut run = Collect::default();
        let args = |name: &str| Show {
            name: Some(name.into()),
            flags: ScopeFlags {
                global: true,
                ..Default::default()
            },
            ..Default::default()
        };
        show(&core, &mut run, Of::Options, &args("base-index"));
        show(&core, &mut run, Of::Options, &args("mouse"));
        let mut v = args("mouse");
        v.value_only = true;
        show(&core, &mut run, Of::Options, &v);
        assert!(run.errors.is_empty(), "{:?}", run.errors);
        let base = options::get_number(&core, Place::GlobalSession, "base-index");
        let mouse = if options::get_number(&core, Place::GlobalSession, "mouse") != 0 {
            "on"
        } else {
            "off"
        };
        assert_eq!(
            run.printed,
            [
                format!("base-index {base}"),
                format!("mouse {mouse}"),
                mouse.to_string()
            ]
        );
    }

    #[test]
    fn a_tool_gets_options_typed() {
        let core = core();
        let mut run = Collect {
            tool: true,
            ..Default::default()
        };
        let args = Show {
            name: Some("mouse".into()),
            flags: ScopeFlags {
                global: true,
                ..Default::default()
            },
            ..Default::default()
        };
        show(&core, &mut run, Of::Options, &args);
        assert!(run.printed.is_empty());
        let Some(at_language::answer::Answer::Options(o)) = &run.answers[0].answer else {
            panic!("options answer");
        };
        assert_eq!(o.options[0].name, "mouse");
        assert!(matches!(
            o.options[0].value.as_ref().unwrap().value,
            Some(value::Value::Flag(_))
        ));
    }

    #[test]
    fn show_all_lists_hooks_only_for_hook_show() {
        let core = core();
        let mut run = Collect::default();
        let args = Show {
            flags: ScopeFlags {
                global: true,
                ..Default::default()
            },
            ..Default::default()
        };
        show(&core, &mut run, Of::Hooks, &args);
        assert!(!run.printed.is_empty());
        let hooks: Vec<&str> = options::table(&core)
            .filter(|e| e.flags & options::IS_HOOK != 0)
            .map(|e| e.name)
            .collect();
        for line in &run.printed {
            let name = line.split(['[', ' ']).next().unwrap();
            assert!(hooks.contains(&name), "{line} is not a hook");
        }
    }
}
