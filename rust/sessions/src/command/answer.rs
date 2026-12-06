//! Typed answers (answer.c, interfaces.md 3.6): what a command gives a tool that asked. A
//! command builds its answer here and hands it to `Item::answer`, only when
//! `Item::answer_wanted`; the queue keeps the request's answer (an error stays) and gives it
//! to the requests piece's sink (Registry.answer_sink) once the request's commands are done.
//! The C's sink built these from its callbacks (server-tool.c); they are built the same way.

pub use at_language::Answer;
use at_language::answer::Answer as A;
use crate::ids::*;

fn of(a: A) -> Answer {
    Answer { answer: Some(a) }
}

/// Done, with nothing to give back.
pub fn done() -> Answer {
    of(A::Done(at_language::Done {}))
}

/// A failure of `kind`, its message for a person.
pub fn error(kind: at_language::ErrorKind, message: &str) -> Answer {
    super::queue::error_answer(kind, message)
}

/// The pane a command made (answer_new_pane).
pub fn new_pane(pane: PaneId) -> Answer {
    of(A::NewPane(at_language::NewPaneAnswer {
        pane: Some(at_language::PaneId { id: pane.0 }),
    }))
}

/// The tab `tab new` or `pane break` made or found, its index and pane (answer_new_window):
/// the tab's active pane when none is named.
pub fn tab_new(core: &crate::Core, tab: TabId, index: u32, pane: Option<PaneId>) -> Answer {
    let pane = pane.or_else(|| core.tab(tab).and_then(|t| t.active));
    of(A::TabNew(at_language::TabNewAnswer {
        tab: Some(at_language::TabId { id: tab.0 }),
        pane: pane.map(|p| at_language::PaneId { id: p.0 }),
        index,
    }))
}

/// The session `session new` made, or found with -A, its current tab and that tab's active
/// pane (answer_new_session).
pub fn session_new(core: &crate::Core, session: SessionId) -> Answer {
    let tab = core.session(session).and_then(|s| s.current_tab());
    let pane = tab.and_then(|t| core.tab(t)).and_then(|t| t.active);
    of(A::SessionNew(at_language::SessionNewAnswer {
        session: Some(at_language::SessionId { id: session.0 }),
        tab: tab.map(|t| at_language::TabId { id: t.0 }),
        pane: pane.map(|p| at_language::PaneId { id: p.0 }),
    }))
}

/// `pane capture`'s text as its lines, a last line end dropped (server_tool_captured).
pub fn captured(buf: &[u8]) -> Answer {
    let buf = buf.strip_suffix(b"\n").unwrap_or(buf);
    let lines = if buf.is_empty() {
        Vec::new()
    } else {
        buf.split(|b| *b == b'\n')
            .map(|l| at_language::CapturedLine {
                text: String::from_utf8_lossy(l).into_owned(),
            })
            .collect()
    };
    of(A::Captured(at_language::Captured {
        lines,
        rows: Vec::new(),
    }))
}

/// A popup closed: its program's exit and what it wrote (answer_popup_closed).
pub fn popup(exit: i32, output: Vec<u8>) -> Answer {
    of(A::Popup(at_language::PopupAnswer { exit, output }))
}

/// A picker's answer (answer_picked): the row picked, or cancelled (130), and its text.
pub fn picked(row: Option<u32>, text: String) -> Answer {
    use at_language::picker_answer::Result as R;
    of(A::Picker(at_language::PickerAnswer {
        text,
        result: Some(match row {
            Some(r) => R::Row(r),
            None => R::Cancelled(at_language::Done {}),
        }),
    }))
}

/// One option's value as a tool reads it: a number or flag option as such, else its text
/// (answer_add_option).
pub enum OptionTyped {
    Number(i64),
    Flag(bool),
    Text(String),
}

/// `option show`'s options (answer_options and answer_add_option): name, value, and whether
/// it came from a parent.
pub fn options(entries: Vec<(String, OptionTyped, bool)>) -> Answer {
    use at_language::value::Value as V;
    let options = entries
        .into_iter()
        .map(|(name, typed, inherited)| at_language::OptionValue {
            name,
            value: Some(at_language::Value {
                value: Some(match typed {
                    OptionTyped::Number(n) => V::Number(n),
                    OptionTyped::Flag(f) => V::Flag(f),
                    OptionTyped::Text(t) => V::Text(t),
                }),
            }),
            inherited,
        })
        .collect();
    of(A::Options(at_language::Options { options }))
}

/// `environment show`'s variables (answer_environment and answer_add_variable): a removed
/// one has no value.
pub fn environment(vars: Vec<(String, Option<String>, bool)>) -> Answer {
    let variables = vars
        .into_iter()
        .map(|(name, value, hidden)| at_language::EnvironmentVariable { name, value, hidden })
        .collect();
    of(A::Environment(at_language::Environment { variables }))
}

/// Records for a Query or List (answer_query, answer_list, answer_add_record), each built
/// from its fields' values by the formats (S4).
pub fn records(records: Vec<at_language::Record>) -> Answer {
    of(A::Records(at_language::Records { records }))
}

/// One record: a Query's answer.
pub fn record(record: at_language::Record) -> Answer {
    of(A::Record(record))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn captured_lines_as_the_sink_split_them() {
        let lines = |b: &[u8]| match captured(b).answer {
            Some(A::Captured(c)) => c.lines.into_iter().map(|l| l.text).collect::<Vec<_>>(),
            _ => panic!(),
        };
        assert_eq!(lines(b"a\nb\n"), ["a", "b"]);
        assert_eq!(lines(b"a\n\nb"), ["a", "", "b"]);
        assert_eq!(lines(b"\n"), Vec::<String>::new());
        assert_eq!(lines(b""), Vec::<String>::new());
        assert_eq!(lines(b"\n\n"), ["", ""]);
    }
}
