//! Answers in the language's terms from what the core's commands give (server-tool.c's sink:
//! server_tool_value, _record, _captured, _picker_rows, _picked), and the field table check
//! (fields.c). Pure functions over the language's messages: the commands that call them are
//! sessions' (S7), so these are offered to sessions::command::answer (ORD-45, "Interface for
//! R2", item 10); until then they live here, pinned by their tests.

use at_language::{value::Value as V, FieldRef, FieldValue, Record, Value};

/// A field's value as its format callback types it (struct format_typed); None for a value
/// tmux never set.
#[derive(Clone, Debug, PartialEq)]
pub enum Typed {
    Text(String),
    Number(i64),
    Flag(bool),
    Time(i64),
    Pane(u32),
    Tab(u32),
    Session(u32),
}

/// A value that is not set here (server_tool_unset).
pub fn unset() -> Value {
    Value {
        value: Some(V::Unset(at_language::Unset {})),
    }
}

/// A field's value as its format callback types it (server_tool_value).
pub fn value(typed: Option<Typed>) -> Value {
    let Some(typed) = typed else { return unset() };
    let v = match typed {
        Typed::Text(t) => V::Text(t),
        Typed::Number(n) => V::Number(n),
        Typed::Flag(f) => V::Flag(f),
        Typed::Time(t) => V::Time(t),
        Typed::Pane(id) => V::Pane(at_language::PaneId { id }),
        Typed::Tab(id) => V::Tab(at_language::TabId { id }),
        Typed::Session(id) => V::Session(at_language::SessionId { id }),
    };
    Value { value: Some(v) }
}

/// The variable a language field names (the glue's at_glue_field name): FIELD_PANE_ID is
/// `pane_id`. None for Unspecified.
pub fn field_name(field: at_language::Field) -> Option<String> {
    if field == at_language::Field::Unspecified {
        return None;
    }
    Some(
        field
            .as_str_name()
            .trim_start_matches("FIELD_")
            .to_ascii_lowercase(),
    )
}

/// Every field of the language's table, in its order (requests_field_at).
pub fn every_field() -> impl Iterator<Item = at_language::Field> {
    (1..).map_while(|n| at_language::Field::try_from(n).ok())
}

/// What a record reads its values from: a variable's typed value (format_record_field: None if
/// the record has no such variable, Some(None) if it has it unset), and a user option's text
/// (format_record_lookup, with the @).
pub trait Fields {
    fn field(&self, name: &str) -> Option<Option<Typed>>;
    fn user_option(&self, name: &str) -> Option<String>;
}

/// One field's value in a record; with no value, only if asked for (server_tool_add_field).
fn add_field(record: &mut Record, fields: &dyn Fields, r: &FieldRef, asked: bool) {
    use at_language::field_ref::Field as F;
    let value = match &r.field {
        Some(F::Known(known)) => {
            let Some(name) = at_language::Field::try_from(*known)
                .ok()
                .and_then(field_name)
            else {
                return;
            };
            let Some(typed) = fields.field(&name) else {
                return;
            };
            value(typed)
        }
        Some(F::UserOption(name)) => match fields.user_option(&format!("@{name}")) {
            Some(text) => Value {
                value: Some(V::Text(text)),
            },
            None => unset(),
        },
        None => return,
    };
    if matches!(value.value, Some(V::Unset(_))) && !asked {
        return;
    }
    record.values.push(FieldValue {
        field: Some(r.clone()),
        value: Some(value),
    });
}

/// The record of one object: the fields asked for (a Query's or List's), or every field
/// that has a value (server_tool_record).
pub fn record(fields: &dyn Fields, asked: &[FieldRef]) -> Record {
    let mut record = Record::default();
    if !asked.is_empty() {
        for r in asked {
            add_field(&mut record, fields, r, true);
        }
        return record;
    }
    for f in every_field() {
        let r = FieldRef {
            field: Some(at_language::field_ref::Field::Known(f as i32)),
        };
        add_field(&mut record, fields, &r, false);
    }
    record
}

/// pane capture's lines, unless they go to a buffer (server_tool_captured): one trailing
/// line break is no line of its own; nothing captured is no lines.
pub fn captured(bytes: &[u8]) -> at_language::Captured {
    let bytes = bytes.strip_suffix(b"\n").unwrap_or(bytes);
    let lines = if bytes.is_empty() {
        Vec::new()
    } else {
        bytes
            .split(|b| *b == b'\n')
            .map(|l| at_language::CapturedLine {
                text: String::from_utf8_lossy(l).into_owned(),
            })
            .collect()
    };
    at_language::Captured {
        lines,
        rows: Vec::new(),
    }
}

/// A Picker's rows as the picker program reads them: depth, name, description, hint, id and
/// tags (space separated), tab separated, a row a line (server_tool_picker_rows).
pub fn picker_rows(rows: &[at_language::Row]) -> String {
    let mut out = String::new();
    for r in rows {
        out.push_str(&format!(
            "{}\t{}\t{}\t{}\t{}\t{}\n",
            r.depth,
            r.name,
            r.description,
            r.hint,
            r.id,
            r.tags.join(" ")
        ));
    }
    out
}

/// A Picker's pick: the picker program prints the picked row's id, then a tab and the text
/// for a row that asks for text; nothing, a failure, or a first word that isn't a number is a
/// cancel (server_tool_picked).
pub fn picked(status: i32, out: &[u8]) -> at_language::PickerAnswer {
    use at_language::picker_answer::Result as R;
    let text = String::from_utf8_lossy(out);
    let line = &text[..text.find(['\r', '\n']).unwrap_or(text.len())];
    let (id, rest) = match line.split_once('\t') {
        Some((id, rest)) => (id, Some(rest)),
        None => (line, None),
    };
    let number = id
        .trim_start()
        .strip_prefix('+')
        .unwrap_or(id.trim_start());
    let parsed = (!number.is_empty() && number.bytes().all(|b| b.is_ascii_digit()))
        .then(|| number.parse::<u64>().unwrap_or(u64::MAX));
    match parsed {
        Some(row) if status == 0 => at_language::PickerAnswer {
            text: rest.unwrap_or("").to_string(),
            result: Some(R::Row(row as u32)),
        },
        _ => at_language::PickerAnswer {
            text: String::new(),
            result: Some(R::Cancelled(at_language::Done {})),
        },
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use at_language::field_ref::Field as F;
    use std::collections::BTreeMap;

    struct Map(BTreeMap<String, Option<Typed>>, BTreeMap<String, String>);
    impl Fields for Map {
        fn field(&self, name: &str) -> Option<Option<Typed>> {
            self.0.get(name).cloned()
        }
        fn user_option(&self, name: &str) -> Option<String> {
            self.1.get(name).cloned()
        }
    }

    fn known(f: at_language::Field) -> FieldRef {
        FieldRef {
            field: Some(F::Known(f as i32)),
        }
    }

    #[test]
    fn values_are_typed_and_unset_is_unset() {
        assert_eq!(value(Some(Typed::Number(3))).value, Some(V::Number(3)));
        assert_eq!(
            value(Some(Typed::Pane(4))).value,
            Some(V::Pane(at_language::PaneId { id: 4 }))
        );
        assert_eq!(value(None), unset());
    }

    #[test]
    fn field_names_are_the_variables() {
        assert_eq!(field_name(at_language::Field::PaneId).as_deref(), Some("pane_id"));
        assert_eq!(
            field_name(at_language::Field::ActiveTabIndex).as_deref(),
            Some("active_tab_index")
        );
        assert_eq!(field_name(at_language::Field::Unspecified), None);
        assert!(every_field().count() > 100);
        assert!(every_field().all(|f| f != at_language::Field::Unspecified));
    }

    #[test]
    fn an_asked_record_has_every_field_asked_unset_or_not() {
        let mut m = Map(BTreeMap::new(), BTreeMap::new());
        m.0.insert("pane_id".into(), Some(Typed::Pane(2)));
        m.0.insert("tab_name".into(), None);
        m.1.insert("@claude".into(), "working".into());
        let asked = [
            known(at_language::Field::PaneId),
            known(at_language::Field::TabName),
            // A field the record has no variable for is left out.
            known(at_language::Field::SessionName),
            FieldRef {
                field: Some(F::UserOption("claude".into())),
            },
            FieldRef {
                field: Some(F::UserOption("none".into())),
            },
        ];
        let r = record(&m, &asked);
        let got: Vec<_> = r.values.iter().map(|v| v.value.clone().unwrap()).collect();
        assert_eq!(
            got,
            [
                value(Some(Typed::Pane(2))),
                unset(),
                value(Some(Typed::Text("working".into()))),
                unset()
            ]
        );
        assert_eq!(r.values[3].field, Some(asked[3].clone()));
    }

    #[test]
    fn a_whole_record_leaves_out_what_is_unset() {
        let mut m = Map(BTreeMap::new(), BTreeMap::new());
        m.0.insert("pane_id".into(), Some(Typed::Pane(2)));
        m.0.insert("tab_name".into(), None);
        let r = record(&m, &[]);
        assert_eq!(r.values.len(), 1);
        assert_eq!(r.values[0].field, Some(known(at_language::Field::PaneId)));
    }

    #[test]
    fn captures_lines_as_the_c() {
        let texts = |b: &[u8]| -> Vec<String> {
            captured(b).lines.into_iter().map(|l| l.text).collect()
        };
        assert_eq!(texts(b"a\nb\n"), ["a", "b"]);
        assert_eq!(texts(b"a\n\nb"), ["a", "", "b"]);
        assert_eq!(texts(b"a\n\n"), ["a", ""]);
        assert!(texts(b"\n").is_empty());
        assert!(texts(b"").is_empty());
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
    fn a_pick_is_a_row_and_its_text_or_a_cancel() {
        use at_language::picker_answer::Result as R;
        let p = picked(0, b"12\r\n");
        assert_eq!((p.result, p.text.as_str()), (Some(R::Row(12)), ""));
        let p = picked(0, b"3\tsome text\nmore");
        assert_eq!((p.result, p.text.as_str()), (Some(R::Row(3)), "some text"));
        for (status, out) in [(0, &b""[..]), (1, b"3"), (130, b"3"), (0, b"3x"), (0, b"\t")] {
            assert_eq!(
                picked(status, out).result,
                Some(R::Cancelled(at_language::Done {})),
                "{status} {out:?}"
            );
        }
    }
}
