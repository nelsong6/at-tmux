//! message: show, list (cmd-display-message.c, cmd-show-messages.c). A tool's Query is
//! message show's typed form: the target's fields as a record.
//!
//! Differences from the C, where nothing reads them: control mode is gone, so message show
//! has no `%message` line for a control client; -I's input arrives with the request (the
//! command role reads its standard input first), so the command doesn't wait for it.

use super::s7b_seams as seams;
use crate::command::find;
use crate::command::queue::{Item, AFTER_HOOK};
use crate::command::{CmdResult, CommandEntry, Request, TargetKind};
use crate::core::Core;

const PIECE: &str = "sessions";

/// display-message's default (DISPLAY_MESSAGE_TEMPLATE).
const DISPLAY_MESSAGE_TEMPLATE: &str =
    "[#{session_name}] #{tab_index}:#{tab_name}, current pane #{pane_index} - (%H:%M %d-%b-%y)";

/// show-messages' line (SHOW_MESSAGES_TEMPLATE).
const SHOW_MESSAGES_TEMPLATE: &str = "#{t/p:message_time}: #{message_text}";

pub static SHOW: CommandEntry = CommandEntry {
    piece: PIECE,
    noun: "message",
    verb: "show",
    old_name: Some("display-message"),
    alias: Some("display"),
    usage: "[-aCIlNpv] [-c target-client] [-d delay] [-F format] [-t target-pane] [message]",
    target: TargetKind::Pane,
    flags: AFTER_HOOK,
    exec: show_exec,
};

pub static LIST: CommandEntry = CommandEntry {
    piece: PIECE,
    noun: "message",
    verb: "list",
    old_name: Some("show-messages"),
    alias: Some("showmsgs"),
    usage: "[-JT] [-t target-client]",
    target: TargetKind::Client,
    flags: AFTER_HOOK,
    exec: list_exec,
};

/// This module's commands.
pub static ENTRIES: &[&CommandEntry] = &[&SHOW, &LIST];

pub fn register(registry: &mut crate::registry::Registry) -> Result<(), String> {
    for e in ENTRIES {
        registry.command(PIECE, e)?;
    }
    Ok(())
}

fn query(core: &mut Core, item: &mut Item, q: at_language::Query) -> CmdResult {
    let Some(target) = seams::target(
        core,
        item,
        q.target.as_ref(),
        TargetKind::Pane,
        find::CANFAIL,
    ) else {
        return CmdResult::Error;
    };
    let c = target
        .session
        .and_then(|s| find::best_client(core, Some(s)));
    let ctx = crate::format::Context {
        client: c,
        session: target.session,
        tab: target.tab,
        pane: target.pane,
    };
    let record = seams::format_record(core, &ctx, &q.fields);
    item.answer(at_language::Answer {
        answer: Some(at_language::answer::Answer::Record(record)),
    });
    CmdResult::Normal
}

fn show_exec(core: &mut Core, item: &mut Item) -> CmdResult {
    let r = match seams::request(item) {
        Some(Request::MessageShow(r)) => r,
        Some(Request::Query(q)) => return query(core, item, q),
        _ => return seams::wrong(item),
    };
    let Some(target) = seams::target(
        core,
        item,
        r.target.as_ref(),
        TargetKind::Pane,
        find::CANFAIL,
    ) else {
        return CmdResult::Error;
    };
    let Ok(tc) = seams::target_client(core, item, r.client.as_ref(), true) else {
        return CmdResult::Error;
    };
    let (s, wp) = (target.session, target.pane);

    if r.input_from_stdin || !r.input.is_empty() {
        let Some(wp) = wp else {
            return CmdResult::Normal;
        };
        return match seams::pane_start_input(core, wp, &r.input) {
            Err(cause) => {
                item.error(&cause);
                CmdResult::Error
            }
            Ok(_) => CmdResult::Normal,
        };
    }

    if r.format.is_some() && !r.text.is_empty() {
        item.error("only one of -F or argument must be given");
        return CmdResult::Error;
    }
    let delay = r.duration_ms.map_or(-1, |d| d as i32);
    let template = if !r.text.is_empty() {
        r.text.as_str()
    } else {
        r.format.as_deref().unwrap_or(DISPLAY_MESSAGE_TEMPLATE)
    };

    // -c names the client the message shows on; it is the formats' client too if it shows
    // the target's session, else the session's best client is.
    let c = match tc {
        Some(tc) if core.client(tc).and_then(|c| c.session) == s => Some(tc),
        _ => s.and_then(|s| find::best_client(core, Some(s))),
    };
    let ctx = crate::format::Context {
        client: c,
        session: s,
        tab: target.tab,
        pane: wp,
    };

    if r.all {
        for (key, value) in seams::format_each(core, &ctx, r.verbose) {
            item.print(&format!("{key}={value}"));
        }
        return CmdResult::Normal;
    }

    let msg = if r.literal {
        template.to_string()
    } else {
        seams::format_expand_with(core, &ctx, &[], template, true, r.verbose)
    };
    if item.client.is_none() {
        item.error(&msg);
    } else if r.print {
        item.print(&msg);
    } else if let Some(tc) = tc {
        seams::status_message_set(core, tc, delay, r.ignore_keys, r.keep_updating, &msg);
    }
    CmdResult::Normal
}

/// The terminal descriptions' lines (cmd_show_messages_terminals): whether there were any.
fn terminals(
    core: &Core,
    item: &mut Item,
    only: Option<crate::ids::ClientId>,
    mut blank: bool,
) -> bool {
    let terms = seams::terminal_descriptions(core, only);
    for (n, (name, client, flags, codes)) in terms.iter().enumerate() {
        if blank {
            item.print("");
            blank = false;
        }
        item.print(&format!(
            "Terminal {n}: {name} for {client}, flags=0x{flags:x}:"
        ));
        for line in codes {
            item.print(line);
        }
    }
    !terms.is_empty()
}

fn list_exec(core: &mut Core, item: &mut Item) -> CmdResult {
    let Some(Request::MessageList(r)) = seams::request(item) else {
        return seams::wrong(item);
    };
    let Ok(tc) = seams::target_client(core, item, r.target.as_ref(), true) else {
        return CmdResult::Error;
    };
    let mut done = false;
    let mut blank = false;
    if r.terminals {
        let only = if r.target.is_some() { tc } else { None };
        blank = terminals(core, item, only, blank);
        done = true;
    }
    if r.jobs {
        for line in seams::job_summary(core, blank) {
            item.print(&line);
        }
        done = true;
    }
    if done {
        return CmdResult::Normal;
    }

    let ctx = seams::target_context(item);
    for (text, number, time) in seams::message_log(core).into_iter().rev() {
        let secs = time
            .duration_since(std::time::UNIX_EPOCH)
            .map_or(0, |d| d.as_secs());
        let vars = [
            ("message_text", text),
            ("message_number", number.to_string()),
            ("message_time", secs.to_string()),
        ];
        let line =
            seams::format_expand_with(core, &ctx, &vars, SHOW_MESSAGES_TEMPLATE, false, false);
        item.print(&line);
    }
    CmdResult::Normal
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::command::queue::Out;

    #[test]
    fn a_format_and_text_together_are_refused() {
        let mut core = crate::command::testing::core();
        let s = crate::command::testing::session(&mut core, 0, "a", 1);
        crate::command::testing::tab(&mut core, s, 1, 1, "w", 1, 1);
        let request = Request::MessageShow(at_language::MessageShow {
            text: "x".into(),
            format: Some("y".into()),
            ..Default::default()
        });
        let mut item = Item::with_entry(&SHOW, request);
        assert_eq!(show_exec(&mut core, &mut item), CmdResult::Error);
        assert_eq!(
            item.out,
            [Out::Error(
                "only one of -F or argument must be given".into()
            )]
        );
    }
}
