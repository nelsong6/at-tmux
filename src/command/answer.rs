//! Typed answers (answer.c, interfaces.md 3.6): what a command gives a tool that asked. A
//! command builds its answer here and hands it to `Item::answer`, only when
//! `Item::answer_wanted`; the queue keeps the request's answer (an error stays) and gives it
//! to the requests piece's sink (Registry.answer_sink) once the request's commands are done.
//! The C's sink built these from its callbacks (server-tool.c); they are built the same way.

use crate::ids::*;
use at_language::answer::Answer as A;
pub use at_language::Answer;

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
        .map(|(name, value, hidden)| at_language::EnvironmentVariable {
            name,
            value,
            hidden,
        })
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

/// A field's value as its format callback types it (server_tool_value): one with no value
/// here is unset.
pub fn value(typed: crate::format::Typed) -> at_language::Value {
    use crate::format::Typed as T;
    use at_language::value::Value as V;
    let v = match typed {
        T::Text(v) => v.map(V::Text),
        T::Number(v) => v.map(V::Number),
        T::Flag(v) => v.map(V::Flag),
        T::Time(v) => v.map(V::Time),
        T::Pane(v) => v.map(|p| V::Pane(at_language::PaneId { id: p.0 })),
        T::Tab(v) => v.map(|t| V::Tab(at_language::TabId { id: t.0 })),
        T::Session(v) => v.map(|s| V::Session(at_language::SessionId { id: s.0 })),
    };
    at_language::Value {
        value: Some(v.unwrap_or(V::Unset(at_language::Unset {}))),
    }
}

/// The variable a language field names: FIELD_PANE_ID is `pane_id` (the glue's field names);
/// None for Unspecified.
pub fn field_name(field: at_language::Field) -> Option<String> {
    (field != at_language::Field::Unspecified).then(|| {
        field
            .as_str_name()
            .trim_start_matches("FIELD_")
            .to_ascii_lowercase()
    })
}

/// Every field of the language's table, in its order (the glue's at_glue_fields).
pub fn every_field() -> impl Iterator<Item = at_language::Field> {
    (1..).map_while(|n| at_language::Field::try_from(n).ok())
}

/// What a record reads its values from: a variable's typed value (format_record_field: None
/// if there is no such variable), and a user option's text, with its @ (format_record_lookup).
pub trait Fields {
    fn field(&self, name: &str) -> Option<crate::format::Typed>;
    fn user_option(&self, name: &str) -> Option<String>;
}

impl Fields for crate::format::Tree<'_> {
    fn field(&self, name: &str) -> Option<crate::format::Typed> {
        crate::format::Tree::field(self, name)
    }
    fn user_option(&self, name: &str) -> Option<String> {
        self.lookup(name)
    }
}

/// The record of one object (server_tool_record): the fields asked for (a Query's or List's),
/// each with its value or unset, a field there is no variable for left out; or with none
/// asked, every field that has a value.
pub fn record_of(fields: &dyn Fields, asked: &[at_language::FieldRef]) -> at_language::Record {
    use at_language::field_ref::Field as F;
    let one = |r: &at_language::FieldRef, asked: bool| -> Option<at_language::FieldValue> {
        let value = match r.field.as_ref()? {
            F::Known(known) => {
                let name = at_language::Field::try_from(*known)
                    .ok()
                    .and_then(field_name)?;
                value(fields.field(&name)?)
            }
            F::UserOption(name) => at_language::Value {
                value: Some(match fields.user_option(&format!("@{name}")) {
                    Some(text) => at_language::value::Value::Text(text),
                    None => at_language::value::Value::Unset(at_language::Unset {}),
                }),
            },
        };
        let unset = matches!(value.value, Some(at_language::value::Value::Unset(_)));
        (asked || !unset).then(|| at_language::FieldValue {
            field: Some(r.clone()),
            value: Some(value),
        })
    };
    let values = if asked.is_empty() {
        every_field()
            .filter_map(|f| {
                one(
                    &at_language::FieldRef {
                        field: Some(F::Known(f as i32)),
                    },
                    false,
                )
            })
            .collect()
    } else {
        asked.iter().filter_map(|r| one(r, true)).collect()
    };
    at_language::Record { values }
}

/// A Picker's rows as the picker program reads them: depth, name, description, hint, id and
/// tags (space separated), tab separated, a row a line (server_tool_picker_rows).
pub fn picker_rows(rows: &[at_language::Row]) -> String {
    rows.iter()
        .map(|r| {
            format!(
                "{}\t{}\t{}\t{}\t{}\t{}\n",
                r.depth,
                r.name,
                r.description,
                r.hint,
                r.id,
                r.tags.join(" ")
            )
        })
        .collect()
}

/// What the picker program printed, as a pick (server_tool_picked): the picked row's id, then
/// a tab and the text for a row that asks for text, on its first line; nothing, a failure, or
/// a first word that isn't a number is a cancel (None).
pub fn picker_output(status: i32, out: &[u8]) -> (Option<u32>, String) {
    let text = String::from_utf8_lossy(out);
    let line = &text[..text.find(['\r', '\n']).unwrap_or(text.len())];
    let (id, rest) = line.split_once('\t').unwrap_or((line, ""));
    let id = id.trim_start();
    let id = id.strip_prefix('+').unwrap_or(id);
    if status != 0 || id.is_empty() || !id.bytes().all(|b| b.is_ascii_digit()) {
        return (None, String::new());
    }
    let row = id.parse::<u64>().unwrap_or(u64::MAX) as u32;
    (Some(row), rest.to_string())
}

#[cfg(test)]
mod tests {
    use super::*;
    struct Map(
        Vec<(&'static str, crate::format::Typed)>,
        Vec<(&'static str, &'static str)>,
    );
    impl Fields for Map {
        fn field(&self, name: &str) -> Option<crate::format::Typed> {
            self.0
                .iter()
                .find(|(n, _)| *n == name)
                .map(|(_, v)| v.clone())
        }
        fn user_option(&self, name: &str) -> Option<String> {
            self.1
                .iter()
                .find(|(n, _)| *n == name)
                .map(|(_, v)| v.to_string())
        }
    }

    fn known(f: at_language::Field) -> at_language::FieldRef {
        at_language::FieldRef {
            field: Some(at_language::field_ref::Field::Known(f as i32)),
        }
    }

    fn unset() -> at_language::Value {
        at_language::Value {
            value: Some(at_language::value::Value::Unset(at_language::Unset {})),
        }
    }

    #[test]
    fn values_are_typed_and_none_is_unset() {
        use crate::format::Typed as T;
        use at_language::value::Value as V;
        assert_eq!(value(T::Number(Some(3))).value, Some(V::Number(3)));
        assert_eq!(
            value(T::Pane(Some(PaneId(4)))).value,
            Some(V::Pane(at_language::PaneId { id: 4 }))
        );
        assert_eq!(value(T::Text(None)), unset());
    }

    #[test]
    fn field_names_are_the_variables() {
        assert_eq!(
            field_name(at_language::Field::PaneId).as_deref(),
            Some("pane_id")
        );
        assert_eq!(field_name(at_language::Field::Unspecified), None);
        assert!(every_field().all(|f| f != at_language::Field::Unspecified));
    }

    /// The language's fields against sessions' variables (fields.c): every field a tool can
    /// ask for is a variable the core has.
    #[test]
    fn every_language_field_is_a_variable() {
        let missing: Vec<String> = every_field()
            .filter_map(field_name)
            .filter(|n| crate::format::fields::find(n).is_none())
            .collect();
        assert!(missing.is_empty(), "no variable for {missing:?}");
    }

    #[test]
    fn an_asked_record_has_each_asked_field_a_whole_one_only_set_ones() {
        use crate::format::Typed as T;
        use at_language::field_ref::Field as F;
        let m = Map(
            vec![
                ("pane_id", T::Pane(Some(PaneId(2)))),
                ("tab_name", T::Text(None)),
            ],
            vec![("@claude", "working")],
        );
        let asked = [
            known(at_language::Field::PaneId),
            known(at_language::Field::TabName),
            // No variable for it: left out.
            known(at_language::Field::SessionName),
            at_language::FieldRef {
                field: Some(F::UserOption("claude".into())),
            },
            at_language::FieldRef {
                field: Some(F::UserOption("none".into())),
            },
        ];
        let r = record_of(&m, &asked);
        let got: Vec<_> = r.values.iter().map(|v| v.value.clone().unwrap()).collect();
        assert_eq!(
            got,
            [
                value(T::Pane(Some(PaneId(2)))),
                unset(),
                value(T::Text(Some("working".into()))),
                unset()
            ]
        );
        let whole = record_of(&m, &[]);
        assert_eq!(whole.values.len(), 1);
        assert_eq!(
            whole.values[0].field,
            Some(known(at_language::Field::PaneId))
        );
    }

    #[test]
    fn picker_rows_are_tab_separated_lines() {
        let rows = [
            at_language::Row {
                depth: 1,
                name: "n".into(),
                description: "d".into(),
                hint: "h".into(),
                id: 7,
                tags: vec!["a".into(), "b".into()],
            },
            at_language::Row::default(),
        ];
        assert_eq!(picker_rows(&rows), "1\tn\td\th\t7\ta b\n0\t\t\t\t0\t\n");
    }

    #[test]
    fn the_pickers_output_is_a_row_and_its_text_or_a_cancel() {
        assert_eq!(picker_output(0, b"12\r\n"), (Some(12), String::new()));
        assert_eq!(
            picker_output(0, b"3\tsome text\nmore"),
            (Some(3), "some text".into())
        );
        for (status, out) in [
            (0, &b""[..]),
            (1, b"3"),
            (130, b"3"),
            (0, b"3x"),
            (0, b"\t"),
        ] {
            assert_eq!(
                picker_output(status, out),
                (None, String::new()),
                "{status} {out:?}"
            );
        }
    }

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
