//! menu open, popup open, picker open (cmd-display-menu.c, cmd-display-picker.c).
//!
//! Differences from the C, where nothing reads them: a menu item's action is typed (a
//! request or a handler), never command text; a picker's program is named by the capability
//! the build's role table gives it, not a format naming an option (`#{@fzt-automate}`); a
//! tool's picker rows and pick are read here, typed, where the C asked the requests piece's
//! sink. The positions' arithmetic is the C's on Linux (`long` 64 bits); on Windows, where
//! `long` is 32, a value reading a negative mouse offset differed, and only a format naming
//! one of those variables could see it.

use super::s7b_seams::{self as seams, client_flags as cf, menu_flags, popup_flags};
use crate::command::queue::{Item, Queue, AFTER_HOOK};
use crate::command::{CmdResult, CommandEntry, Request, TargetKind};
use crate::core::Core;
use crate::ids::*;
use crate::options::Place;

const PIECE: &str = "sessions";

pub static MENU: CommandEntry = CommandEntry {
    piece: PIECE,
    noun: "menu",
    verb: "open",
    old_name: Some("display-menu"),
    alias: Some("menu"),
    usage: "[-MO] [-b border-lines] [-c target-client] [-C starting-choice] [-H selected-style] [-s style] [-S border-style] [-t target-pane] [-T title] [-x position] [-y position] name [key] [command] ...",
    target: TargetKind::Pane,
    flags: AFTER_HOOK,
    exec: menu_exec,
};

pub static POPUP: CommandEntry = CommandEntry {
    piece: PIECE,
    noun: "popup",
    verb: "open",
    old_name: Some("display-popup"),
    alias: Some("popup"),
    usage: "[-BCEkN] [-b border-lines] [-c target-client] [-d start-directory] [-e environment] [-h height] [-s style] [-S border-style] [-t target-pane] [-T title] [-w width] [-x position] [-y position] [shell-command [argument ...]]",
    target: TargetKind::Pane,
    flags: AFTER_HOOK,
    exec: popup_exec,
};

pub static PICKER: CommandEntry = CommandEntry {
    piece: PIECE,
    noun: "picker",
    verb: "open",
    old_name: Some("display-picker"),
    alias: None,
    usage: "[-b border-lines] [-c target-client] [-h height] [-t target-pane] [-w width] program [argument ...]",
    target: TargetKind::Pane,
    flags: AFTER_HOOK,
    exec: picker_exec,
};

/// This module's commands.
pub static ENTRIES: &[&CommandEntry] = &[&MENU, &POPUP, &PICKER];

pub fn register(registry: &mut crate::registry::Registry) -> Result<(), String> {
    for e in ENTRIES {
        registry.command(PIECE, e)?;
    }
    Ok(())
}

// ------------------------------------------------------------------ where it opens

/// What a menu or popup's place is worked out from (cmd_display_menu_get_pos's inputs).
#[derive(Clone, Copy, Debug, Default)]
pub struct PosFacts {
    /// The client's terminal size.
    pub tty_sx: u32,
    pub tty_sy: u32,
    /// The mouse event that ran the command, if any.
    pub mouse: Option<(u32, u32)>,
    /// status_at_line: -1 for no status bar.
    pub status_at: i32,
    /// status_line_size.
    pub status_lines: u32,
    /// status-position: 0 top.
    pub status_position: i64,
    /// The target tab's range on the status bar: its line and start column.
    pub tab_range: Option<(u32, u32)>,
    /// tty_window_offset's ox and oy.
    pub ox: u32,
    pub oy: u32,
    /// The target pane's offset and size.
    pub pane: (u32, u32, u32, u32),
}

/// The popup_* format variables for a box of w by h (cmd_display_menu_get_pos), with the C's
/// unsigned arithmetic where it had it.
pub fn pos_vars(f: &PosFacts, w: u32, h: u32) -> Vec<(&'static str, String)> {
    let (sx, sy) = (f.tty_sx, f.tty_sy);
    let mut v: Vec<(&'static str, String)> = Vec::new();
    if let Some((mx, my)) = f.mouse {
        v.push(("popup_mouse_x", mx.to_string()));
        v.push(("popup_mouse_y", my.to_string()));
    }
    let mut top: i32 = f.status_at;
    if top != -1 {
        let lines = f.status_lines;
        top = if top == 0 { lines as i32 } else { 0 };
        if let Some((line, start)) = f.tab_range {
            v.push(("popup_tab_status_line_x", start.to_string()));
            if f.status_position == 0 {
                v.push(("popup_tab_status_line_y", (line + 1 + h).to_string()));
            } else {
                v.push((
                    "popup_tab_status_line_y",
                    (sy.wrapping_sub(lines).wrapping_add(line)).to_string(),
                ));
            }
        }
        if f.status_position == 0 {
            v.push(("popup_status_line_y", (lines + h).to_string()));
        } else {
            v.push(("popup_status_line_y", sy.wrapping_sub(lines).to_string()));
        }
    } else {
        top = 0;
    }
    v.push(("popup_width", w.to_string()));
    v.push(("popup_height", h.to_string()));

    let n = sx.wrapping_sub(1) as i64 / 2 - (w / 2) as i64;
    v.push(("popup_centre_x", n.max(0).to_string()));
    let n = (sy.wrapping_sub(1) / 2).wrapping_add(h / 2) as i64;
    v.push((
        "popup_centre_y",
        if n >= sy as i64 {
            sy.wrapping_sub(h) as i64
        } else {
            n
        }
        .to_string(),
    ));

    if let Some((mx, my)) = f.mouse {
        let n = mx as i64 - (w / 2) as i64;
        v.push(("popup_mouse_centre_x", n.max(0).to_string()));
        let n = my.wrapping_sub(h / 2) as i64;
        v.push((
            "popup_mouse_centre_y",
            if n + h as i64 >= sy as i64 {
                sy.wrapping_sub(h) as i64
            } else {
                n
            }
            .to_string(),
        ));
        let n = my as i64 + h as i64;
        v.push((
            "popup_mouse_top",
            if n >= sy as i64 { sy as i64 - 1 } else { n }.to_string(),
        ));
        let n = my.wrapping_sub(h) as i64;
        v.push(("popup_mouse_bottom", n.max(0).to_string()));
    }

    let (xoff, yoff, psx, psy) = f.pane;
    let n = (top as u32)
        .wrapping_add(yoff)
        .wrapping_sub(f.oy)
        .wrapping_add(h) as i64;
    v.push((
        "popup_pane_top",
        if n >= sy as i64 {
            sy.wrapping_sub(h) as i64
        } else {
            n
        }
        .to_string(),
    ));
    v.push((
        "popup_pane_bottom",
        (top as u32)
            .wrapping_add(yoff)
            .wrapping_add(psy)
            .wrapping_sub(f.oy)
            .to_string(),
    ));
    v.push(("popup_pane_left", xoff.wrapping_sub(f.ox).to_string()));
    let n = xoff as i64 + psx as i64 - f.ox as i64 - w as i64;
    v.push(("popup_pane_right", n.max(0).to_string()));
    v
}

/// strtol(p, NULL, 10): leading space, a sign and digits; 0 for none.
fn strtol(s: &str) -> i64 {
    let t = s.trim_start();
    let (neg, rest) = match t.as_bytes().first() {
        Some(b'-') => (true, &t[1..]),
        Some(b'+') => (false, &t[1..]),
        _ => (false, t),
    };
    let digits: String = rest.chars().take_while(|c| c.is_ascii_digit()).collect();
    let n = digits
        .parse::<i64>()
        .unwrap_or(if digits.is_empty() { 0 } else { i64::MAX });
    if neg {
        -n
    } else {
        n
    }
}

/// -x's letter as the variable it names (C, R, P, M, W), or the text as given.
fn x_template(x: Option<&str>) -> String {
    match x {
        None | Some("C") => "#{popup_centre_x}".into(),
        Some("R") => "#{popup_pane_right}".into(),
        Some("P") => "#{popup_pane_left}".into(),
        Some("M") => "#{popup_mouse_centre_x}".into(),
        Some("W") => "#{popup_tab_status_line_x}".into(),
        Some(other) => other.into(),
    }
}

/// -y's letter as the variable it names (C, P, M, S, W), or the text as given.
fn y_template(y: Option<&str>) -> String {
    match y {
        None | Some("C") => "#{popup_centre_y}".into(),
        Some("P") => "#{popup_pane_bottom}".into(),
        Some("M") => "#{popup_mouse_top}".into(),
        Some("S") => "#{popup_status_line_y}".into(),
        Some("W") => "#{popup_tab_status_line_y}".into(),
        Some(other) => other.into(),
    }
}

/// A position's text expanded: one variable is read from `vars` (empty when unset, as a
/// format's missing variable is), a number is itself, anything else is a format.
fn expand_pos(
    core: Option<(&Core, &crate::format::Context)>,
    vars: &[(&str, String)],
    template: &str,
) -> String {
    if let Some(name) = template
        .strip_prefix("#{")
        .and_then(|t| t.strip_suffix('}'))
    {
        if name.bytes().all(|b| b.is_ascii_alphanumeric() || b == b'_') {
            return vars
                .iter()
                .find(|(k, _)| *k == name)
                .map(|(_, v)| v.clone())
                .unwrap_or_default();
        }
    }
    if !template.contains('#') {
        return template.to_string();
    }
    match core {
        Some((core, ctx)) => seams::format_expand_with(core, ctx, vars, template, false, false),
        None => template.to_string(),
    }
}

/// The box's top left from -x and -y once expanded: x kept inside the terminal, y given as
/// the box's bottom (cmd_display_menu_get_pos's end).
pub fn place(x: &str, y: &str, sx: u32, sy: u32, w: u32, h: u32) -> (u32, u32) {
    let mut n = strtol(x);
    if n + w as i64 >= sx as i64 {
        n = sx as i64 - w as i64;
    } else if n < 0 {
        n = 0;
    }
    let px = n as u32;
    let mut n = strtol(y);
    if n < h as i64 {
        n = 0;
    } else {
        n -= h as i64;
    }
    if n + h as i64 >= sy as i64 {
        n = sy as i64 - h as i64;
    } else if n < 0 {
        n = 0;
    }
    (px, n as u32)
}

/// Where a box of w by h opens on the target client, or None if it is too big
/// (cmd_display_menu_get_pos).
fn get_pos(
    core: &Core,
    item: &Item,
    tc: ClientId,
    x: Option<&str>,
    y: Option<&str>,
    w: u32,
    h: u32,
) -> Option<(u32, u32)> {
    let client = core.client(tc)?;
    let (tty_sx, tty_sy) = (client.tty.sx, client.tty.sy);
    if w > tty_sx || h > tty_sy {
        return None;
    }
    let mouse = item
        .event
        .as_ref()
        .and_then(|e| e.mouse)
        .filter(|m| m.valid)
        .map(|m| (m.x, m.y));
    let status_at = seams::status_at_line(core, tc);
    let s = client.session;
    let (ox, oy, _, _) = seams::tty_window_offset(core, tc);
    let pane = item
        .target
        .pane
        .and_then(|p| core.pane(p))
        .map_or((0, 0, 0, 0), |p| (p.xoff, p.yoff, p.sx, p.sy));
    let facts = PosFacts {
        tty_sx,
        tty_sy,
        mouse,
        status_at,
        status_lines: if status_at != -1 {
            seams::status_line_size(core, tc)
        } else {
            0
        },
        status_position: s.map_or(0, |s| {
            crate::options::get_number(core, Place::Session(s), "status-position")
        }),
        tab_range: if status_at != -1 {
            item.target
                .tab_index
                .and_then(|idx| seams::status_tab_range(core, tc, idx))
        } else {
            None
        },
        ox,
        oy,
        pane,
    };
    let vars = pos_vars(&facts, w, h);
    let ctx = seams::target_context(item);
    let px = expand_pos(Some((core, &ctx)), &vars, &x_template(x));
    let py = expand_pos(Some((core, &ctx)), &vars, &y_template(y));
    Some(place(&px, &py, tty_sx, tty_sy, w, h))
}

/// A border's lines from -b, by the option `option`'s choices.
fn border_lines(
    core: &Core,
    item: &mut Item,
    option: &str,
    value: Option<&str>,
) -> Result<i32, ()> {
    let Some(value) = value else {
        return Ok(seams::BOX_LINES_DEFAULT);
    };
    let Some(entry) = crate::options::table_find(core, option) else {
        item.error(&format!("{option} unknown option"));
        return Err(());
    };
    match crate::options::find_choice(entry, value) {
        Ok(n) => Ok(n as i32),
        Err(cause) => {
            item.error(&format!("{option} {cause}"));
            Err(())
        }
    }
}

// ------------------------------------------------------------------ menu open

fn menu_exec(core: &mut Core, item: &mut Item) -> CmdResult {
    let Some(Request::MenuOpen(r)) = seams::request(item) else {
        return seams::wrong(item);
    };
    if seams::target(core, item, r.target.as_ref(), TargetKind::Pane, 0).is_none() {
        return CmdResult::Error;
    }
    let Ok(Some(tc)) = seams::target_client(core, item, r.client.as_ref(), false) else {
        return CmdResult::Error;
    };
    if seams::overlay_open(core, tc) {
        return CmdResult::Normal;
    }
    let mut starting_choice = 0;
    if let Some(c) = &r.starting_choice {
        if c == "-" {
            starting_choice = -1;
        } else {
            match seams::strtonum(c, 0, u32::MAX as i64) {
                Ok(n) => starting_choice = n as i32,
                Err(e) => {
                    item.error(&format!("starting choice {e}"));
                    return CmdResult::Error;
                }
            }
        }
    }
    let title = match &r.title {
        Some(t) => seams::expand_from_target(core, item, t),
        None => String::new(),
    };

    let mut entries = Vec::new();
    for mi in &r.items {
        if mi.name.is_empty() {
            entries.push(crate::ui::menu::MenuEntry {
                label: String::new(),
                key: None,
                action: None,
            });
            continue;
        }
        let Some(action) = &mi.action else {
            item.error("not enough arguments");
            return CmdResult::Error;
        };
        let action = match seams::action_from_language(core, action) {
            Ok(a) => a,
            Err(e) => {
                item.error(&e);
                return CmdResult::Error;
            }
        };
        entries.push(crate::ui::menu::MenuEntry {
            label: mi.name.clone(),
            key: (!mi.key.is_empty()).then(|| mi.key.clone()),
            action: Some(action),
        });
    }

    let Ok(lines) = border_lines(core, item, "menu-border-lines", r.border_lines.as_deref()) else {
        return CmdResult::Error;
    };
    let mut flags = 0;
    if r.stay_open {
        flags |= menu_flags::STAYOPEN;
    }
    let mouse = item
        .event
        .as_ref()
        .and_then(|e| e.mouse)
        .is_some_and(|m| m.valid);
    if !mouse && !r.mouse_click {
        flags |= menu_flags::NOMOUSE;
    }
    let mut spec = seams::MenuSpec {
        title,
        entries,
        flags,
        starting_choice,
        px: 0,
        py: 0,
        client: tc,
        lines,
        style: r.style.clone(),
        selected_style: r.selected_style.clone(),
        border_style: r.border_style.clone(),
    };
    let (count, width) = seams::menu_measure(core, item, &spec);
    if count == 0 {
        return CmdResult::Normal;
    }
    let Some((px, py)) = get_pos(
        core,
        item,
        tc,
        r.x.as_deref(),
        r.y.as_deref(),
        width + 4,
        count + 2,
    ) else {
        return CmdResult::Normal;
    };
    spec.px = px;
    spec.py = py;
    match seams::menu_display(core, item, spec) {
        Ok(()) => CmdResult::Wait,
        Err(()) => CmdResult::Normal,
    }
}

// ------------------------------------------------------------------ popup open

/// A popup's close flags from -E, -EE, -k and -N; -1 keeps a popup being changed as it is.
fn popup_close_flags(close: i32, any_key: bool, clear: bool, modify: bool) -> i32 {
    let mut flags = -1;
    if clear || !modify {
        flags = 0;
    }
    let on = |flags: i32, f: i32| if flags == -1 { f } else { flags | f };
    match at_language::PopupClose::try_from(close) {
        Ok(at_language::PopupClose::OnSuccess) => flags = on(flags, popup_flags::CLOSEEXITZERO),
        Ok(at_language::PopupClose::OnExit) => flags = on(flags, popup_flags::CLOSEEXIT),
        _ => {}
    }
    if any_key {
        flags = on(flags, popup_flags::CLOSEANYKEY);
    }
    flags
}

fn popup_exec(core: &mut Core, item: &mut Item) -> CmdResult {
    let Some(Request::PopupOpen(r)) = seams::request(item) else {
        return seams::wrong(item);
    };
    let Some(target) = seams::target(core, item, r.target.as_ref(), TargetKind::Pane, 0) else {
        return CmdResult::Error;
    };
    let Ok(Some(tc)) = seams::target_client(core, item, r.client.as_ref(), false) else {
        return CmdResult::Error;
    };
    let Some(s) = target.session else {
        return CmdResult::Error;
    };
    if r.close_existing {
        seams::clear_overlay(core, tc);
        return CmdResult::Normal;
    }
    let modify = seams::popup_present(core, tc);
    if !modify && seams::overlay_open(core, tc) {
        return CmdResult::Normal;
    }
    let (tty_sx, tty_sy) = core.client(tc).map_or((0, 0), |c| (c.tty.sx, c.tty.sy));
    let program = r.program.clone().unwrap_or_default();

    let mut shown = None;
    if !modify {
        let mut h = tty_sy / 2;
        if let Some(v) = &r.height {
            match seams::percentage(v, 1, tty_sy as i64, tty_sy) {
                Ok(n) => h = n,
                Err(e) => {
                    item.error(&format!("height {e}"));
                    return CmdResult::Error;
                }
            }
        }
        let mut w = tty_sx / 2;
        if let Some(v) = &r.width {
            match seams::percentage(v, 1, tty_sx as i64, tty_sx) {
                Ok(n) => w = n,
                Err(e) => {
                    item.error(&format!("width {e}"));
                    return CmdResult::Error;
                }
            }
        }
        w = w.min(tty_sx);
        h = h.min(tty_sy);
        let Some((px, py)) = get_pos(core, item, tc, r.x.as_deref(), r.y.as_deref(), w, h) else {
            return CmdResult::Normal;
        };
        let cwd = match program.working_directory.as_str() {
            "" => seams::client_cwd(core, Some(tc), Some(s)),
            dir => seams::expand_from_target(core, item, dir),
        };
        let count = program.argv.len();
        let mut shell_command = match count {
            0 => Some(
                crate::options::get_string(core, Place::Session(s), "default-command").to_string(),
            ),
            1 => Some(program.argv[0].clone()),
            _ => None,
        };
        let argv = if count <= 1 && shell_command.as_deref().is_none_or(str::is_empty) {
            shell_command = None;
            crate::world_shell::words()
        } else {
            program.argv.clone()
        };
        let environment = (!program.environment.is_empty()).then(|| {
            let mut env = crate::objects::Environment::new();
            for (name, value) in &program.environment {
                env.put(&format!("{name}={value}"), 0);
            }
            env
        });
        shown = Some((px, py, w, h, cwd, shell_command, argv, environment));
    }

    let lines = if r.no_border {
        seams::BOX_LINES_NONE
    } else {
        match border_lines(core, item, "popup-border-lines", r.border_lines.as_deref()) {
            Ok(l) => l,
            Err(()) => return CmdResult::Error,
        }
    };
    let title = match &r.title {
        Some(t) => seams::expand_from_target(core, item, t),
        None => String::new(),
    };
    let flags = popup_close_flags(r.close, r.any_key_closes, r.clear_close_options, modify);

    let Some((px, py, w, h, cwd, shell_command, argv, environment)) = shown else {
        seams::popup_modify(
            core,
            tc,
            &title,
            r.style.as_deref(),
            r.border_style.as_deref(),
            lines,
            flags,
        );
        return CmdResult::Normal;
    };
    let spec = seams::PopupSpec {
        flags,
        lines,
        item: item.id,
        px,
        py,
        sx: w,
        sy: h,
        environment,
        shell_command,
        argv,
        cwd,
        title,
        client: tc,
        session: s,
        style: r.style.clone(),
        border_style: r.border_style.clone(),
    };
    match seams::popup_display(core, spec) {
        Ok(()) => CmdResult::Wait,
        Err(()) => CmdResult::Normal,
    }
}

// ------------------------------------------------------------------ picker open

/// Rows as the picker reads them: depth, name, description, hint, id and tags, a tab
/// between each, the tags space separated (server_tool_picker_rows).
pub fn rows_text(rows: &[at_language::Row]) -> Vec<u8> {
    let mut out = String::new();
    for row in rows {
        out.push_str(&format!(
            "{}\t{}\t{}\t{}\t{}\t{}\n",
            row.depth,
            row.name,
            row.description,
            row.hint,
            row.id,
            row.tags.join(" ")
        ));
    }
    out.into_bytes()
}

/// A picker's pick: the picked row's id, then a tab and the text a row that asks for text
/// was given; nothing, or a failure, is a cancel (server_tool_picked).
pub fn picked(status: i32, out: &[u8]) -> at_language::PickerAnswer {
    use at_language::picker_answer::Result as R;
    let text = String::from_utf8_lossy(out);
    let line = text.split(['\r', '\n']).next().unwrap_or("");
    let (id, rest) = match line.split_once('\t') {
        Some((id, rest)) => (id, Some(rest)),
        None => (line, None),
    };
    match id.parse::<u32>() {
        Ok(row) if status == 0 && !id.is_empty() && id.bytes().all(|b| b.is_ascii_digit()) => {
            at_language::PickerAnswer {
                result: Some(R::Row(row)),
                text: rest.unwrap_or("").to_string(),
            }
        }
        _ => at_language::PickerAnswer {
            result: Some(R::Cancelled(at_language::Done {})),
            text: String::new(),
        },
    }
}

/// An open picker's facts (struct picker).
struct Picker {
    item: u64,
    /// The client that asked, whose standard input the rows were.
    c: Option<ClientId>,
    tc: ClientId,
    s: SessionId,
    lines: i32,
    px: u32,
    py: u32,
    sx: u32,
    sy: u32,
    argv: Vec<String>,
    cwd: String,
}

/// Opens the popup with the rows; the item waits until it closes. On failure the error is
/// the item's.
fn picker_open(core: &mut Core, pk: Picker, rows: Vec<u8>) -> Result<(), String> {
    if core.client(pk.tc).is_none_or(|c| c.flags & cf::DEAD != 0) {
        return Err("the client to show the picker on has gone".into());
    }
    if seams::overlay_open(core, pk.tc) {
        return Err("a popup or menu is already open".into());
    }
    let failed = format!(
        "can't open a {}x{} popup running {}",
        pk.sx,
        pk.sy,
        pk.argv.first().map_or("", |s| s.as_str())
    );
    let spec = seams::PopupSpec {
        // A picker that fails (not 0, nor 130 for a cancel) leaves the popup open on what
        // it printed until a key, as the palette's does.
        flags: popup_flags::CLOSEEXITCANCEL | popup_flags::CLOSEANYKEY,
        lines: pk.lines,
        item: pk.item,
        px: pk.px,
        py: pk.py,
        sx: pk.sx,
        sy: pk.sy,
        environment: None,
        shell_command: None,
        argv: pk.argv.clone(),
        cwd: pk.cwd.clone(),
        title: String::new(),
        client: pk.tc,
        session: pk.s,
        style: None,
        border_style: None,
    };
    let (id, c) = (pk.item, pk.c);
    let close: seams::PopupClose = Box::new(move |core, status, out| {
        // A tool's picker is answered with the pick, typed.
        let answer = at_language::Answer {
            answer: Some(at_language::answer::Answer::Picker(picked(status, &out))),
        };
        Queue::with_item(core, id, |item| item.answer(answer));
        if let Some(c) = c {
            let alive = core.client(c).is_some_and(|c| c.flags & cf::DEAD == 0);
            if status == 0 && alive && !out.is_empty() {
                seams::file_print(core, c, &out);
            }
        }
    });
    seams::popup_program(core, spec, true, rows, close).map_err(|()| failed)
}

fn picker_exec(core: &mut Core, item: &mut Item) -> CmdResult {
    let Some(Request::PickerOpen(r)) = seams::request(item) else {
        return seams::wrong(item);
    };
    let Some(target) = seams::target(core, item, r.target.as_ref(), TargetKind::Pane, 0) else {
        return CmdResult::Error;
    };
    let Ok(Some(tc)) = seams::target_client(core, item, r.client.as_ref(), false) else {
        return CmdResult::Error;
    };
    let Some(s) = target.session else {
        return CmdResult::Error;
    };
    let c = item.client;
    if seams::overlay_open(core, tc) {
        item.error("a popup or menu is already open");
        return CmdResult::Error;
    }
    let (tty_sx, tty_sy) = core.client(tc).map_or((0, 0), |c| (c.tty.sx, c.tty.sy));
    let mut h = tty_sy * 6 / 10;
    if let Some(v) = &r.height {
        match seams::percentage(v, 3, tty_sy as i64, tty_sy) {
            Ok(n) => h = n,
            Err(e) => {
                item.error(&format!("height {e}"));
                return CmdResult::Error;
            }
        }
    }
    let mut w = tty_sx * 8 / 10;
    if let Some(v) = &r.width {
        match seams::percentage(v, 3, tty_sx as i64, tty_sx) {
            Ok(n) => w = n,
            Err(e) => {
                item.error(&format!("width {e}"));
                return CmdResult::Error;
            }
        }
    }
    let Ok(lines) = border_lines(core, item, "popup-border-lines", r.border_lines.as_deref())
    else {
        return CmdResult::Error;
    };
    let Some(argv) = seams::program_for_capability(core, &r.capability, &r.args) else {
        item.error(&format!("no program has the capability {}", r.capability));
        return CmdResult::Error;
    };
    let mut pk = Picker {
        item: item.id,
        c: None,
        tc,
        s,
        lines,
        px: tty_sx.wrapping_sub(w) / 2,
        py: tty_sy.wrapping_sub(h) / 2,
        sx: w,
        sy: h,
        argv,
        cwd: seams::client_cwd(core, c.or(Some(tc)), Some(s)),
    };

    // A tool's picker gives its rows typed.
    if !r.rows.is_empty() {
        return match picker_open(core, pk, rows_text(&r.rows)) {
            Ok(()) => CmdResult::Wait,
            Err(e) => {
                item.error(&e);
                CmdResult::Error
            }
        };
    }

    // A command-line client's standard input is the rows; a client showing a session (a
    // key binding) has none, and the picker gets none.
    if let Some(cl) = c.filter(|c| {
        core.client(*c)
            .is_some_and(|c| c.session.is_none() && c.flags & cf::CONTROL == 0)
    }) {
        pk.c = Some(cl);
        let id = item.id;
        seams::file_read(
            core,
            Some(cl),
            "-",
            Box::new(move |core, result| {
                let error = match result {
                    Err(cause) => Some(format!("reading the rows: {cause}")),
                    Ok(rows) => picker_open(core, pk, rows).err(),
                };
                if let Some(e) = error {
                    Queue::with_item(core, id, |item| item.error(&e));
                    Queue::continue_item(core, id);
                }
            }),
        );
        return CmdResult::Wait;
    }
    match picker_open(core, pk, Vec::new()) {
        Ok(()) => CmdResult::Wait,
        Err(e) => {
            item.error(&e);
            CmdResult::Error
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn var<'a>(v: &'a [(&str, String)], name: &str) -> Option<&'a str> {
        v.iter().find(|(k, _)| *k == name).map(|(_, v)| v.as_str())
    }

    #[test]
    fn a_box_is_centred_and_kept_on_the_terminal() {
        let f = PosFacts {
            tty_sx: 80,
            tty_sy: 24,
            status_at: -1,
            pane: (0, 0, 80, 24),
            ..Default::default()
        };
        let v = pos_vars(&f, 20, 10);
        assert_eq!(var(&v, "popup_centre_x"), Some("29"));
        assert_eq!(var(&v, "popup_centre_y"), Some("16"));
        assert_eq!(var(&v, "popup_pane_right"), Some("60"));
        assert_eq!(var(&v, "popup_pane_bottom"), Some("24"));
        assert_eq!(var(&v, "popup_mouse_x"), None);
        let x = expand_pos(None, &v, &x_template(None));
        let y = expand_pos(None, &v, &y_template(None));
        // y is the box's bottom: 16 less its 10 rows.
        assert_eq!(place(&x, &y, 80, 24, 20, 10), (29, 6));
        // A number past the edge is pulled back; a negative one is 0.
        assert_eq!(place("75", "30", 80, 24, 20, 10), (60, 14));
        assert_eq!(place("-4", "3", 80, 24, 20, 10), (0, 0));
    }

    #[test]
    fn the_mouse_and_status_bar_give_their_variables() {
        let f = PosFacts {
            tty_sx: 100,
            tty_sy: 40,
            mouse: Some((10, 30)),
            status_at: 39,
            status_lines: 1,
            status_position: 1,
            tab_range: Some((0, 12)),
            pane: (0, 0, 100, 39),
            ..Default::default()
        };
        let v = pos_vars(&f, 30, 8);
        assert_eq!(var(&v, "popup_mouse_centre_x"), Some("0"));
        assert_eq!(var(&v, "popup_mouse_centre_y"), Some("26"));
        assert_eq!(var(&v, "popup_mouse_top"), Some("38"));
        assert_eq!(var(&v, "popup_mouse_bottom"), Some("22"));
        assert_eq!(var(&v, "popup_tab_status_line_x"), Some("12"));
        assert_eq!(var(&v, "popup_tab_status_line_y"), Some("39"));
        assert_eq!(var(&v, "popup_status_line_y"), Some("39"));
        // The status bar at the top moves the pane down by its lines.
        let top = PosFacts {
            status_at: 0,
            status_position: 0,
            ..f
        };
        let v = pos_vars(&top, 30, 8);
        assert_eq!(var(&v, "popup_pane_bottom"), Some("40"));
        assert_eq!(var(&v, "popup_status_line_y"), Some("9"));
        assert_eq!(var(&v, "popup_tab_status_line_y"), Some("9"));
        // The mouse near the top: the C's unsigned subtraction wraps, so the box goes to
        // the bottom.
        let near = PosFacts {
            mouse: Some((10, 2)),
            ..f
        };
        assert_eq!(
            var(&pos_vars(&near, 30, 8), "popup_mouse_centre_y"),
            Some("32")
        );
    }

    #[test]
    fn positions_read_as_strtol_reads_them() {
        assert_eq!(strtol("12"), 12);
        assert_eq!(strtol(" -3x"), -3);
        assert_eq!(strtol("x"), 0);
        assert_eq!(strtol(""), 0);
        assert_eq!(x_template(Some("R")), "#{popup_pane_right}");
        assert_eq!(y_template(Some("S")), "#{popup_status_line_y}");
        assert_eq!(x_template(Some("7")), "7");
    }

    #[test]
    fn close_flags_as_the_c_sets_them() {
        let none = at_language::PopupClose::Never as i32;
        let exit = at_language::PopupClose::OnExit as i32;
        let zero = at_language::PopupClose::OnSuccess as i32;
        assert_eq!(popup_close_flags(none, false, false, false), 0);
        assert_eq!(popup_close_flags(none, false, false, true), -1);
        assert_eq!(
            popup_close_flags(exit, false, false, true),
            popup_flags::CLOSEEXIT
        );
        assert_eq!(
            popup_close_flags(zero, true, false, false),
            popup_flags::CLOSEEXITZERO | popup_flags::CLOSEANYKEY
        );
        assert_eq!(popup_close_flags(none, false, true, true), 0);
    }

    #[test]
    fn rows_and_picks_as_the_requests_piece_wrote_them() {
        let rows = vec![at_language::Row {
            depth: 1,
            name: "n".into(),
            description: "d".into(),
            hint: "".into(),
            id: 4,
            tags: vec!["a".into(), "b".into()],
        }];
        assert_eq!(rows_text(&rows), b"1\tn\td\t\t4\ta b\n");
        use at_language::picker_answer::Result as R;
        assert_eq!(picked(0, b"4\n").result, Some(R::Row(4)));
        let p = picked(0, b"2\tsome text\r\n");
        assert_eq!((p.result, p.text.as_str()), (Some(R::Row(2)), "some text"));
        assert!(matches!(picked(130, b"4").result, Some(R::Cancelled(_))));
        assert!(matches!(picked(0, b"").result, Some(R::Cancelled(_))));
        assert!(matches!(picked(0, b"4x").result, Some(R::Cancelled(_))));
    }
}
