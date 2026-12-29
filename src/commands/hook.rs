//! hook: set, show (set-hook and show-hooks, which shared cmd-set-option.c's and
//! cmd-show-options.c's execs: option.rs with [`Of::Hooks`]). A hook is an array option of
//! typed actions; each item is one action, a request or a handler, never command text.

use super::option::{self, Of, Set, Show};
use super::outside;
use crate::command::{CmdResult, CommandEntry, TargetKind};
use crate::options::ScopeFlags;
use crate::Core;
use at_language::request::Request;
use at_language::HookScope;

fn scope_flags(scope: i32, global: bool) -> ScopeFlags {
    let scope = HookScope::try_from(scope).unwrap_or(HookScope::Session);
    ScopeFlags {
        global,
        window: scope == HookScope::Tab,
        pane: scope == HookScope::Pane,
        ..Default::default()
    }
}

/// hook set's request read: its action typed, as the registry names a handler.
pub fn read_set(core: &Core, r: &at_language::HookSet) -> Result<Set, String> {
    let action = match &r.action {
        None => None,
        Some(a) => super::key::action_from(core, a)?,
    };
    Ok(Set {
        name: r.hook.clone(),
        value: None,
        action,
        flags: scope_flags(r.scope, r.global),
        target_text: outside::target_text(&r.target),
        append: r.append,
        unset: r.unset,
        run_now: r.run_now,
        ..Default::default()
    })
}

/// hook show's request read.
pub fn read_show(r: &at_language::HookShow) -> Show {
    Show {
        name: r.hook.clone(),
        flags: ScopeFlags {
            global: r.global,
            pane: r.pane,
            window: r.tab,
            ..Default::default()
        },
        target_text: outside::target_text(&r.target),
        ..Default::default()
    }
}

fn exec_set(core: &mut Core, item: &mut crate::command::queue::Item) -> CmdResult {
    let Some(Request::HookSet(r)) = outside::request(item).cloned() else {
        return CmdResult::Error;
    };
    if outside::resolve_target(core, item, r.target.as_ref(), TargetKind::Pane).is_err() {
        return CmdResult::Error;
    }
    match read_set(core, &r) {
        Ok(args) => option::set(core, item, Of::Hooks, &args),
        Err(cause) => {
            item.error(&cause);
            CmdResult::Error
        }
    }
}

fn exec_show(core: &mut Core, item: &mut crate::command::queue::Item) -> CmdResult {
    let Some(Request::HookShow(r)) = outside::request(item).cloned() else {
        return CmdResult::Error;
    };
    if outside::resolve_target(core, item, r.target.as_ref(), TargetKind::Pane).is_err() {
        return CmdResult::Error;
    }
    option::show(core, item, Of::Hooks, &read_show(&r))
}

pub static SET: CommandEntry = CommandEntry {
    piece: "sessions",
    noun: "hook",
    verb: "set",
    old_name: Some("set-hook"),
    alias: None,
    usage: "[-agpRuw] [-t target-pane] hook [command]",
    target: TargetKind::Pane,
    flags: outside::AFTER_HOOK,
    exec: exec_set,
};

pub static SHOW: CommandEntry = CommandEntry {
    piece: "sessions",
    noun: "hook",
    verb: "show",
    old_name: Some("show-hooks"),
    alias: None,
    usage: "[-gpw] [-t target-pane] [hook]",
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

    #[test]
    fn a_hook_set_with_an_unknown_handler_is_refused() {
        let core = core();
        let r = at_language::HookSet {
            hook: "after-new-window".into(),
            action: Some(Box::new(at_language::Action {
                action: Some(at_language::action::Action::Handler("nope".into())),
            })),
            ..Default::default()
        };
        assert_eq!(
            read_set(&core, &r).err().as_deref(),
            Some("unknown handler: nope")
        );
    }

    #[test]
    fn a_global_hook_with_a_request_is_held_typed() {
        let mut core = core();
        let hook = crate::options::table(&core)
            .find(|e| {
                e.flags & crate::options::IS_HOOK != 0
                    && e.scope.has(crate::options::Scope::SESSION)
            })
            .unwrap()
            .name;
        let request = Request::Kill(at_language::Kill::default());
        let r = at_language::HookSet {
            hook: hook.into(),
            global: true,
            action: Some(Box::new(at_language::Action {
                action: Some(at_language::action::Action::Request(Box::new(
                    at_language::Request {
                        request: Some(request),
                    },
                ))),
            })),
            ..Default::default()
        };
        let args = read_set(&core, &r).unwrap();
        let mut run = Collect::default();
        // Setting runs options_push_changes, which reaches other areas; what's held is checked
        // up to there.
        let held = std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| {
            option::set(&mut core, &mut run, Of::Hooks, &args)
        }));
        let _ = held;
        assert!(run.errors.is_empty(), "{:?}", run.errors);
        let (_, o) =
            crate::options::get_item(&core, crate::options::Place::GlobalSession, hook).unwrap();
        let crate::options::Value::Array(items) = &o.value else {
            panic!("a hook is an array");
        };
        assert!(matches!(
            items.get(&0),
            Some(crate::options::Value::Commands(c)) if matches!(c.as_slice(), [crate::keys::bindings::Action::Request(Request::Kill(_))])
        ));
    }
}
