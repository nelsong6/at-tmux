//! buffer: list, set, delete, load, save, show, paste (cmd-list-buffers.c, cmd-set-buffer.c,
//! cmd-load-buffer.c, cmd-save-buffer.c, cmd-paste-buffer.c). choose is the choose screens',
//! which aren't ported (PLAN 1.7), so the palette offers no folder of buffers either.
//!
//! A difference from the C, where nothing reads it: `buffer show` with no client (a config
//! file's) prints the buffer as any command's output, where the C read a client it didn't
//! have.

use super::s7b_seams as seams;
use crate::command::queue::{Item, Queue, AFTER_HOOK};
use crate::command::{CmdResult, CommandEntry, Request, TargetKind};
use crate::core::Core;
use crate::ids::*;
use at_language::ListKind;

const PIECE: &str = "sessions";

/// list-buffers' template (LIST_BUFFERS_TEMPLATE).
const LIST_BUFFERS_TEMPLATE: &str = "#{buffer_name}: #{buffer_size} bytes: \"#{buffer_sample}\"";

macro_rules! entry {
    ($name:ident, $verb:literal, $old:expr, $alias:expr, $usage:literal, $target:expr, $exec:expr) => {
        pub static $name: CommandEntry = CommandEntry {
            piece: PIECE,
            noun: "buffer",
            verb: $verb,
            old_name: $old,
            alias: $alias,
            usage: $usage,
            target: $target,
            flags: AFTER_HOOK,
            exec: $exec,
        };
    };
}

entry!(
    LIST,
    "list",
    Some("list-buffers"),
    Some("lsb"),
    "[-F format] [-f filter] [-O order]",
    TargetKind::None,
    list_exec
);
entry!(
    SET,
    "set",
    Some("set-buffer"),
    Some("setb"),
    "[-aw] [-b buffer-name] [-n new-buffer-name] [-t target-client] [data]",
    TargetKind::Client,
    set_exec
);
entry!(
    DELETE,
    "delete",
    Some("delete-buffer"),
    Some("deleteb"),
    "[-b buffer-name]",
    TargetKind::None,
    set_exec
);
entry!(
    LOAD,
    "load",
    Some("load-buffer"),
    Some("loadb"),
    "[-b buffer-name] [-t target-client] path",
    TargetKind::Client,
    load_exec
);
entry!(
    SAVE,
    "save",
    Some("save-buffer"),
    Some("saveb"),
    "[-a] [-b buffer-name] path",
    TargetKind::None,
    save_exec
);
entry!(
    SHOW,
    "show",
    Some("show-buffer"),
    Some("showb"),
    "[-b buffer-name]",
    TargetKind::None,
    save_exec
);
entry!(
    PASTE,
    "paste",
    Some("paste-buffer"),
    Some("pasteb"),
    "[-dpr] [-s separator] [-b buffer-name] [-t target-pane]",
    TargetKind::Pane,
    paste_exec
);

/// This module's commands.
pub static ENTRIES: &[&CommandEntry] = &[&LIST, &SET, &DELETE, &LOAD, &SAVE, &SHOW, &PASTE];

pub fn register(registry: &mut crate::registry::Registry) -> Result<(), String> {
    for e in ENTRIES {
        registry.command(PIECE, e)?;
    }
    Ok(())
}

fn list_exec(core: &mut Core, item: &mut Item) -> CmdResult {
    let Some(Request::List(r)) = seams::request(item) else {
        return seams::wrong(item);
    };
    if r.kind != ListKind::ListBuffers as i32 {
        return seams::wrong(item);
    }
    let mut records = super::session::list_records(core, item);
    for name in seams::sort_buffers(core, super::session::order(&r), r.reverse) {
        let ctx = crate::format::Context {
            client: item.client,
            ..Default::default()
        };
        crate::format::with_buffer(&name, || {
            super::session::list_one(
                core,
                item,
                &r,
                &ctx,
                &[],
                LIST_BUFFERS_TEMPLATE,
                &mut records,
            )
        });
    }
    super::session::list_answer(item, records);
    CmdResult::Normal
}

/// The buffer -b names (an error if it doesn't exist), or with none the newest automatic
/// one: its name.
fn named_or_top(core: &Core, item: &mut Item, name: Option<&str>) -> Option<String> {
    if let Some(name) = name {
        if core.buffers.get(name).is_some() {
            return Some(name.to_string());
        }
        item.error(&format!("unknown buffer: {name}"));
        return None;
    }
    match core.buffers.top() {
        Some(pb) => Some(pb.name.clone()),
        None => {
            item.error("no buffer");
            None
        }
    }
}

fn set_exec(core: &mut Core, item: &mut Item) -> CmdResult {
    let r = match seams::request(item) {
        Some(Request::BufferDelete(d)) => {
            let Some(name) = named_or_top(core, item, d.buffer.as_deref()) else {
                return CmdResult::Error;
            };
            crate::objects::paste::free(core, &name);
            return CmdResult::Normal;
        }
        Some(Request::BufferSet(r)) => r,
        _ => return seams::wrong(item),
    };
    let Ok(tc) = seams::target_client(core, item, r.target.as_ref(), true) else {
        return CmdResult::Error;
    };
    let bufname = r.buffer.as_deref();

    if let Some(new) = &r.new_name {
        let Some(old) = named_or_top(core, item, bufname) else {
            return CmdResult::Error;
        };
        if let Err(cause) = crate::objects::paste::rename(core, Some(&old), Some(new)) {
            item.error(&cause);
            return CmdResult::Error;
        }
        return CmdResult::Normal;
    }

    let Some(data) = &r.data else {
        item.error("no data specified");
        return CmdResult::Error;
    };
    if data.is_empty() {
        return CmdResult::Normal;
    }
    let mut bufdata = Vec::new();
    if r.append {
        if let Some(pb) = bufname.and_then(|n| core.buffers.get(n)) {
            bufdata.extend_from_slice(&pb.data);
        }
    }
    bufdata.extend_from_slice(data.as_bytes());
    if let Err(cause) = crate::objects::paste::set(core, bufdata.clone(), bufname) {
        item.error(&cause);
        return CmdResult::Error;
    }
    if let (true, Some(tc)) = (r.clipboard, tc) {
        seams::tty_set_selection(core, tc, &bufdata);
    }
    CmdResult::Normal
}

fn load_exec(core: &mut Core, item: &mut Item) -> CmdResult {
    let Some(Request::BufferLoad(r)) = seams::request(item) else {
        return seams::wrong(item);
    };
    let Ok(tc) = seams::target_client(core, item, r.target.as_ref(), true) else {
        return CmdResult::Error;
    };
    let clipboard = if r.clipboard { tc } else { None };
    let name = r.buffer.clone();
    let path = seams::expand_from_target(core, item, &r.path);
    let id = item.id;
    let shown = path.clone();
    seams::file_read(
        core,
        item.client,
        &path,
        Box::new(move |core, result| {
            match result {
                Err(cause) => {
                    Queue::with_item(core, id, |item| item.error(&format!("{cause}: {shown}")))
                }
                Ok(data) if !data.is_empty() => {
                    match crate::objects::paste::set(core, data.clone(), name.as_deref()) {
                        Err(cause) => Queue::with_item(core, id, |item| item.error(&cause)),
                        Ok(()) => {
                            let live = clipboard.filter(|c| {
                                core.client(*c).is_some_and(|c| {
                                    c.session.is_some() && c.flags & seams::client_flags::DEAD == 0
                                })
                            });
                            if let Some(c) = live {
                                seams::tty_set_selection(core, c, &data);
                            }
                        }
                    }
                }
                Ok(_) => {}
            }
            Queue::continue_item(core, id);
        }),
    );
    CmdResult::Wait
}

fn save_exec(core: &mut Core, item: &mut Item) -> CmdResult {
    let (bufname, path, append) = match seams::request(item) {
        Some(Request::BufferSave(r)) => (r.buffer, Some(r.path), r.append),
        Some(Request::BufferShow(r)) => (r.buffer, None, false),
        _ => return seams::wrong(item),
    };
    let data = match &bufname {
        None => match core.buffers.top() {
            Some(pb) => pb.data.clone(),
            None => {
                item.error("no buffers");
                return CmdResult::Error;
            }
        },
        Some(name) => match core.buffers.get(name) {
            Some(pb) => pb.data.clone(),
            None => {
                item.error(&format!("no buffer {name}"));
                return CmdResult::Error;
            }
        },
    };

    let path = match path {
        None => {
            let attached = item
                .client
                .and_then(|c| core.client(c))
                .is_none_or(|c| c.session.is_some());
            if attached {
                seams::print_data(item, &data);
                return CmdResult::Normal;
            }
            "-".to_string()
        }
        Some(p) => seams::expand_from_target(core, item, &p),
    };
    let id = item.id;
    let shown = path.clone();
    seams::file_write(
        core,
        item.client,
        &path,
        append,
        data,
        Box::new(move |core, result| {
            if let Err(cause) = result {
                Queue::with_item(core, id, |item| item.error(&format!("{cause}: {shown}")));
            }
            Queue::continue_item(core, id);
        }),
    );
    CmdResult::Wait
}

/// What a paste writes to a pane: the buffer with each newline the separator, inside the
/// bracketed paste's marks when the program asked for them.
pub fn paste_bytes(data: &[u8], separator: &[u8], bracket: bool) -> Vec<u8> {
    let mut out = Vec::with_capacity(data.len() + 12);
    if bracket {
        out.extend_from_slice(b"\x1b[200~");
    }
    let mut lines = data.split(|b| *b == b'\n').peekable();
    while let Some(line) = lines.next() {
        out.extend_from_slice(line);
        if lines.peek().is_some() {
            out.extend_from_slice(separator);
        }
    }
    if bracket {
        out.extend_from_slice(b"\x1b[201~");
    }
    out
}

fn paste_exec(core: &mut Core, item: &mut Item) -> CmdResult {
    let Some(Request::BufferPaste(r)) = seams::request(item) else {
        return seams::wrong(item);
    };
    let Some(target) = seams::target(core, item, r.target.as_ref(), TargetKind::Pane, 0) else {
        return CmdResult::Error;
    };
    let Some(wp) = target.pane.and_then(|p| core.pane(p)) else {
        return CmdResult::Error;
    };
    if wp.exited() {
        item.error("target pane has exited");
        return CmdResult::Error;
    }
    let pane = wp.id;
    let name = match &r.buffer {
        None => core.buffers.top().map(|pb| pb.name.clone()),
        Some(name) => match core.buffers.get(name) {
            Some(_) => Some(name.clone()),
            None => {
                item.error(&format!("no buffer {name}"));
                return CmdResult::Error;
            }
        },
    };
    let Some(name) = name else {
        return CmdResult::Normal;
    };

    let wp = &core.panes[&pane];
    if wp.flags & crate::objects::pane::PANE_INPUTOFF == 0 {
        let separator = match &r.separator {
            Some(s) => s.clone(),
            None if r.keep_newlines => "\n".to_string(),
            None => "\r".to_string(),
        };
        // The screen it shows: a mode's, or the program's own.
        let mode = match wp.modes.first() {
            Some(m) => m.screen().mode,
            None => wp.base.mode,
        };
        let bracket = r.bracketed && mode & seams::MODE_BRACKETPASTE != 0;
        let bytes = paste_bytes(
            &core.buffers.get(&name).unwrap().data,
            separator.as_bytes(),
            bracket,
        );
        seams::pane_write(core, pane, &bytes);
    }
    if r.delete_after {
        crate::objects::paste::free(core, &name);
    }
    CmdResult::Normal
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::command::queue::Out;

    #[test]
    fn a_paste_ends_lines_with_the_separator() {
        assert_eq!(paste_bytes(b"a\nb\nc", b"\r", false), b"a\rb\rc");
        assert_eq!(paste_bytes(b"a\nb\n", b"\r", false), b"a\rb\r");
        assert_eq!(paste_bytes(b"one", b"\r", true), b"\x1b[200~one\x1b[201~");
        assert_eq!(paste_bytes(b"x\ny", b"--", false), b"x--y");
        assert_eq!(paste_bytes(b"", b"\r", false), b"");
    }

    fn run(
        core: &mut Core,
        entry: &'static CommandEntry,
        request: Request,
    ) -> (CmdResult, Vec<Out>) {
        let mut item = Item::with_entry(entry, request);
        let r = (entry.exec)(core, &mut item);
        (r, std::mem::take(&mut item.out))
    }

    #[test]
    fn delete_and_rename_name_what_is_missing() {
        let mut core = crate::command::testing::core();
        let (r, out) = run(
            &mut core,
            &DELETE,
            Request::BufferDelete(at_language::BufferDelete {
                buffer: Some("x".into()),
            }),
        );
        assert_eq!(
            (r, out),
            (
                CmdResult::Error,
                vec![Out::Error("unknown buffer: x".into())]
            )
        );
        let (r, out) = run(
            &mut core,
            &DELETE,
            Request::BufferDelete(at_language::BufferDelete { buffer: None }),
        );
        assert_eq!(
            (r, out),
            (CmdResult::Error, vec![Out::Error("no buffer".into())])
        );
        let (r, out) = run(
            &mut core,
            &SAVE,
            Request::BufferShow(at_language::BufferShow { buffer: None }),
        );
        assert_eq!(
            (r, out),
            (CmdResult::Error, vec![Out::Error("no buffers".into())])
        );
        let (r, out) = run(
            &mut core,
            &SHOW,
            Request::BufferShow(at_language::BufferShow {
                buffer: Some("y".into()),
            }),
        );
        assert_eq!(
            (r, out),
            (CmdResult::Error, vec![Out::Error("no buffer y".into())])
        );
    }

    #[test]
    fn set_needs_data_and_empty_data_does_nothing() {
        let mut core = crate::command::testing::core();
        let set = |data: Option<&str>| {
            Request::BufferSet(at_language::BufferSet {
                data: data.map(Into::into),
                ..Default::default()
            })
        };
        let (r, out) = run(&mut core, &SET, set(None));
        assert_eq!(
            (r, out),
            (
                CmdResult::Error,
                vec![Out::Error("no data specified".into())]
            )
        );
        let (r, out) = run(&mut core, &SET, set(Some("")));
        assert_eq!((r, out), (CmdResult::Normal, vec![]));
        assert!(core.buffers.is_empty());
    }
}
