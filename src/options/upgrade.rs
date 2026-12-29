//! Options across the move (options.c's HAVE_SERVER_UPGRADE part): what this build's globals
//! started as, so one still at its start is left to the next build's own; an object's options
//! saved and restored; and the cutover's bridge, reading tmux's release's old names.

use super::seams;
use super::{
    array_clear, array_set, map_old_name, options_at, set_commands, set_number, set_string,
    table_find, to_string, OptionItem, OptionType, Place, Value,
};
use crate::restore::handover::{Reader, Writer};
use std::collections::BTreeMap;

/// The global options as this build started, its built-in settings applied and before any
/// configuration (options_upgrade_start, options_upgrade_users): each global tree's options
/// as text, by name. User options the build sets are kept by name; one removed by hand comes
/// back with the next build.
#[derive(Default)]
pub struct Baseline {
    trees: [BTreeMap<String, String>; 3],
}

fn tree(place: Place) -> Option<usize> {
    match place {
        Place::Server => Some(0),
        Place::GlobalSession => Some(1),
        Place::GlobalTab => Some(2),
        _ => None,
    }
}

/// Record the globals as they start (options_upgrade_baseline).
pub fn baseline(core: &mut crate::Core) {
    let mut b = Baseline::default();
    for place in [Place::Server, Place::GlobalSession, Place::GlobalTab] {
        let t = &mut b.trees[tree(place).expect("a global")];
        if let Some(oo) = options_at(core, place) {
            for o in oo.iter() {
                t.insert(o.name.clone(), to_string(o, None, false));
            }
        }
    }
    core.global_options.state.upgrade_start = Some(b);
}

/// Is a global option still as this build started it (options_upgrade_unchanged)?
fn unchanged(core: &crate::Core, place: Place, o: &OptionItem) -> bool {
    let (Some(t), Some(b)) = (
        tree(place),
        core.global_options.state.upgrade_start.as_ref(),
    ) else {
        return false;
    };
    match b.trees[t].get(&o.name) {
        None => false,
        Some(start) => to_string(o, None, false) == *start,
    }
}

/// Save the options set at a place (not inherited ones) for the server's replacement, less
/// global ones still as this build started (options_upgrade_save). Numbers go as numbers,
/// keys by name; strings, array items and commands as text, which is how they are set.
pub fn save(core: &crate::Core, place: Place, w: &mut Writer) {
    let mut o = Writer { bytes: Vec::new() };
    let items: Vec<&OptionItem> = options_at(core, place)
        .map(|oo| oo.iter().filter(|it| !unchanged(core, place, it)).collect())
        .unwrap_or_default();
    o.u32(items.len() as u32);
    for item in items {
        o.str(Some(&item.name));
        let kind = item.table.map(|t| t.kind);
        if let (Value::Array(values), true) = (&item.value, item.is_array()) {
            o.u32(3);
            o.u32(values.len() as u32);
            for (idx, _) in values {
                o.u32(*idx);
                o.str(Some(&to_string(item, Some(*idx), false)));
            }
        } else if kind == Some(OptionType::Command) {
            o.u32(2);
            o.str(Some(&to_string(item, None, false)));
        } else if kind == Some(OptionType::Key) {
            o.u32(4);
            let key = match item.value {
                Value::Number(n) => n as u64,
                _ => 0,
            };
            write_key(&mut o, key);
        } else if let (Value::Number(n), Some(_)) = (&item.value, kind) {
            o.u32(1);
            o.u64(*n as u64);
        } else {
            o.u32(0);
            o.str(Some(&to_string(item, None, false)));
        }
    }
    w.obj(&o);
}

/// Key masks (platform keys.h).
const KEYC_MASK_KEY: u64 = 0x000f_ffff_ffff_ff;
const KEYC_MASK_MODIFIERS: u64 = 0x00f0_0000_0000_00;
const KEYC_UNKNOWN: u64 = 0x000f_e000_0000_00;

/// A key by its name and its other flags (upw_key).
fn write_key(w: &mut Writer, key: u64) {
    w.str(Some(&seams::key_name(key)));
    w.u64(key & !(KEYC_MASK_KEY | KEYC_MASK_MODIFIERS));
}

/// A key by its name, or KEYC_UNKNOWN for one this build lacks (upr_key).
fn read_key(r: &mut Reader<'_>) -> Result<u64, String> {
    let name = r.str()?;
    let flags = r.u64()?;
    let name = name.ok_or("a key with no name")?;
    Ok(seams::key_from_name(&name).map_or(KEYC_UNKNOWN, |k| k | flags))
}

/// The user options an older build's built-in settings set for the conversation strip's
/// row, which at-tmux no longer draws (AGT-49): an upgrade leaves them out, so nothing is
/// left of the strip's formats.
const REMOVED: &[&str] = &[
    "@strip-session",
    "@strip-agent",
    "@strip-menu",
    "@w-who",
    "@wide",
    "@w-fu",
    "@w-ag",
    "@w-us",
    "@w-ci",
    "@w-rest0",
    "@n-pr",
    "@w-tmin",
    "@w-tfull",
    "@us-on",
    "@w-rest1",
    "@ci-on",
    "@w-rest",
    "@w-pr0",
    "@w-pr",
    "@w-plan",
    "@w-prtext",
    "@w-t1",
    "@w-ticket",
    "@w-small",
    "@c-who",
    "@c-plan",
    "@c-prtext",
    "@c-pr",
    "@c-ticket",
    "@c-small",
    "@r-small",
    "@on-copy-pr",
    "@r-copy-pr",
    "@on-copy-t",
    "@r-copy-t",
    "@r-big",
];

fn is_removed(name: &str) -> bool {
    REMOVED.contains(&name)
}

/// Name an option and its index for the log (options_upgrade_where).
fn where_(name: &str, idx: Option<u32>) -> String {
    match idx {
        None => name.to_string(),
        Some(i) => format!("{name}[{i}]"),
    }
}

/// Command text tmux's release carried, translated, or None: said in the log, as what is
/// lost if `keep` is false or kept as it was if true (options_upgrade_commands).
fn upgrade_commands(
    core: &crate::Core,
    name: &str,
    idx: Option<u32>,
    text: &str,
    keep: bool,
) -> Option<String> {
    let renamed = crate::format::rename_old(text);
    let (result, kept) = seams::translate_old_text(core, &renamed);
    if let Some(kept) = kept {
        let w = where_(name, idx);
        seams::log_message(
            "part of a setting carried over from tmux's release names a command the old way and was kept as it was, so it fails when it runs: set it again",
            &[("option", &w), ("kept", &kept)],
        );
    }
    match result {
        Ok(s) => Some(s),
        Err(cause) => {
            let w = where_(name, idx);
            let message = if keep {
                "a setting carried over from tmux's release isn't a command this build reads, so it was kept as it was and fails when it runs: set it again"
            } else {
                "a setting carried over from tmux's release isn't a command this build reads, so it no longer runs: set it again"
            };
            seams::log_message(
                message,
                &[("option", &w), ("command", text), ("error", &cause)],
            );
            None
        }
    }
}

/// A string tmux's release carried, as this build names what it holds
/// (options_upgrade_string): the variables in its formats, and for a command alias
/// (name=commands) and a user option whose text starts with an old command's name (the at
/// menu's @at-menu), its commands.
fn upgrade_string(core: &crate::Core, name: &str, idx: Option<u32>, text: &str) -> String {
    if name == "command-alias" {
        if let Some(eq) = text.find('=') {
            return match upgrade_commands(core, name, idx, &text[eq + 1..], true) {
                None => crate::format::rename_old(text),
                Some(s) => format!("{}={}", &text[..eq], s),
            };
        }
    }
    if name.starts_with('@') {
        let n = text.find([' ', '\t']).unwrap_or(text.len());
        if seams::names_old_command(core, &text[..n]) {
            if let Some(s) = upgrade_commands(core, name, idx, text, true) {
                return s;
            }
        }
    }
    crate::format::rename_old(text)
}

/// Restore options saved by [`save`] at a place (options_upgrade_restore). One the new build
/// no longer has, or no longer of the same kind, is left out and logged; `old` is set for a
/// stream from tmux's release (the cutover's bridge), read in its old names.
pub fn restore(
    core: &mut crate::Core,
    place: Place,
    r: &mut Reader<'_>,
    old: bool,
) -> Result<(), String> {
    let mut o = r.obj()?;
    let n = o.u32()?;
    for _ in 0..n {
        let read_name = o.str()?;
        let kind = o.u32()?;
        // An older build's name for an option renamed since.
        let mut name = read_name.map(|s| {
            if s.starts_with('@') {
                s
            } else {
                map_old_name(&s).to_string()
            }
        });
        let mut entry = match &name {
            Some(s) if !s.starts_with('@') => table_find(core, s),
            _ => None,
        };
        let drop = match &name {
            None => true,
            Some(s) => (!s.starts_with('@') && entry.is_none()) || is_removed(s),
        };
        if drop {
            if let Some(s) = &name {
                if old && !is_removed(s) {
                    seams::log_message(
                        "an option carried over from tmux's release is not one this build has, so it was left behind",
                        &[("option", s)],
                    );
                }
            }
            entry = None;
            name = None;
        }
        match kind {
            3 => {
                let items = o.u32()?;
                let array = match (entry, &name) {
                    (Some(e), Some(s)) if e.is_array() => {
                        let have = options_at(core, place)
                            .and_then(|oo| oo.get_only(s))
                            .is_some();
                        if have {
                            array_clear(core, place, s);
                        } else if let Some(oo) = super::options_at_mut(core, place) {
                            oo.empty(e);
                        }
                        Some((e, s.clone()))
                    }
                    _ => None,
                };
                for _ in 0..items {
                    let idx = o.u32()?;
                    let mut s = o.str()?;
                    let Some((e, name)) = &array else {
                        continue;
                    };
                    if old {
                        if let Some(text) = s.take() {
                            s = if e.kind == OptionType::Command {
                                upgrade_commands(core, name, Some(idx), &text, false)
                            } else {
                                Some(upgrade_string(core, name, Some(idx), &text))
                            };
                        }
                    }
                    if let Some(text) = s {
                        let _ = array_set(core, place, name, idx, Some(&text), false);
                    }
                }
            }
            2 => {
                let mut s = o.str()?;
                let command = entry.filter(|e| e.kind == OptionType::Command && !e.is_array());
                if let (Some(_), Some(name)) = (command, &name) {
                    if old {
                        s = s.and_then(|text| upgrade_commands(core, name, None, &text, false));
                    }
                    if let Some(text) = s {
                        if let Ok(commands) = seams::parse_commands(&text) {
                            set_commands(core, place, name, commands);
                        }
                    }
                }
            }
            1 => {
                let number = o.u64()?;
                if let (Some(e), Some(name)) = (entry, &name) {
                    if e.kind != OptionType::String
                        && e.kind != OptionType::Command
                        && !e.is_array()
                    {
                        set_number(core, place, name, number as i64);
                    }
                }
            }
            4 => {
                let key = read_key(&mut o)?;
                if let (Some(e), Some(name)) = (entry, &name) {
                    if e.kind == OptionType::Key && (key & KEYC_MASK_KEY) != KEYC_UNKNOWN {
                        set_number(core, place, name, key as i64);
                    }
                }
            }
            _ => {
                let s = o.str()?;
                if let (Some(text), Some(name)) = (s, &name) {
                    let string = name.starts_with('@')
                        || entry.is_some_and(|e| e.kind == OptionType::String && !e.is_array());
                    if string {
                        let text = if old {
                            upgrade_string(core, name, None, &text)
                        } else {
                            text
                        };
                        set_string(core, place, name, false, &text);
                    }
                }
            }
        }
    }
    Ok(())
}
