//! The command prompt and confirm-before (status.c's prompt, cmd-confirm-before.c): a
//! question on a client's status line whose answer runs an action. A built-in asks with a
//! typed action, never command text; the command prompt and `command confirm` (S7c) ask
//! through [`set`], status_prompt_set's shape.

pub mod complete;
pub mod edit;

pub use edit::{Editor, History, Kind};

use super::seams::{self, client_flags::*};
use super::status;
use crate::command::queue::{Item, Queue};
use crate::command::{CmdResult, Found};
use crate::ids::ClientId;
use crate::keys::bindings::Action;
use crate::options::{self, Place};
use crate::tty::flags as tty_flags;
use crate::Core;

/// A prompt's kinds by name (prompt_type_strings), for `-T`.
pub const TYPE_NAMES: [&str; edit::KINDS] = ["command", "search", "target", "window-target"];

/// A kind by its name (status_prompt_type); None for one that isn't.
pub fn type_from_name(name: &str) -> Option<Kind> {
    Kind::from_name(name)
}

/// How a prompt reads its answer (status_prompt_set's flags).
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct PromptFlags {
    /// One key is the answer (-1).
    pub single: bool,
    /// Digits only; another key answers and goes on (-N).
    pub numeric: bool,
    /// Each change is an answer, prefixed `=`, `-` (C-r) or `+` (C-s) (-i).
    pub incremental: bool,
    /// The answer is the next key's name (-k).
    pub key: bool,
    /// Backspace on an empty line cancels (-e).
    pub bspace_exit: bool,
}

impl PromptFlags {
    fn bits(self) -> u32 {
        let mut f = 0;
        if self.single {
            f |= edit::flags::SINGLE;
        }
        if self.numeric {
            f |= edit::flags::NUMERIC;
        }
        if self.incremental {
            f |= edit::flags::INCREMENTAL;
        }
        if self.key {
            f |= edit::flags::KEY;
        }
        if self.bspace_exit {
            f |= edit::flags::BSPACE_EXIT;
        }
        f
    }
}

/// What a prompt does after an answer (the input callback's return, and
/// status_prompt_update).
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum PromptNext {
    Close,
    Keep,
    /// Asks the next question: a new prompt and line, the history from the start.
    Update {
        prompt: String,
        input: String,
    },
}

/// A prompt's answer (prompt_input_cb): the core, the client, the text (None if cancelled)
/// and whether it is the end (false for an incremental prompt's change). Dropping it is
/// prompt_free_cb.
pub type OnInput = Box<dyn FnMut(&mut Core, ClientId, Option<&str>, bool) -> PromptNext>;

/// A client's prompt (struct client's prompt_* fields).
pub struct Prompt {
    /// The question, drawn as a format (prompt_string).
    pub text: String,
    pub editor: Editor,
    /// What the prompt was asked for (prompt_formats' state): its target.
    pub target: Found,
    /// Taken out while it runs.
    on_input: Option<OnInput>,
    /// Which prompt this is, so an answer that asks another can tell.
    serial: u64,
}

/// Asks `prompt` on client `c`, its line starting as `input` (status_prompt_set): each answer
/// goes to `on_input`. Takes any menu or popup, message and prompt off the client first.
#[allow(clippy::too_many_arguments)]
pub fn set(
    core: &mut Core,
    c: ClientId,
    target: Found,
    prompt: &str,
    input: &str,
    flags: PromptFlags,
    kind: Kind,
    on_input: OnInput,
) {
    seams::clear_overlay(core, c);
    status::message_clear(core, c);
    clear(core, c);
    status::push_screen(core, c);

    core.ui.next_prompt += 1;
    let serial = core.ui.next_prompt;
    let bits = flags.bits();
    status::of(core, c).prompt = Some(Prompt {
        text: prompt.to_string(),
        editor: Editor::new(input, bits, kind),
        target,
        on_input: Some(on_input),
        serial,
    });

    if let Some(cl) = core.clients.get_mut(&c) {
        if !flags.incremental {
            cl.tty.flags |= tty_flags::FREEZE;
        }
        cl.flags |= CLIENT_REDRAWSTATUS;
    }

    if flags.incremental {
        answer(core, c, serial, Some("="), false);
    }
}

/// Takes the prompt off (status_prompt_clear): its answer is dropped unasked.
pub fn clear(core: &mut Core, c: ClientId) {
    let Some(st) = core.ui.clients.get_mut(&c) else {
        return;
    };
    if st.prompt.take().is_none() {
        return;
    }
    if let Some(cl) = core.clients.get_mut(&c) {
        cl.tty.flags &= !(tty_flags::NOCURSOR | tty_flags::FREEZE);
        // It was frozen and may have changed.
        cl.flags |= CLIENT_ALLREDRAWFLAGS;
    }
    status::pop_screen(core, c);
}

/// Asks the next question on the same prompt (status_prompt_update).
pub fn update(core: &mut Core, c: ClientId, prompt: &str, input: &str) {
    let Some(p) = core
        .ui
        .clients
        .get_mut(&c)
        .and_then(|st| st.prompt.as_mut())
    else {
        return;
    };
    p.text = prompt.to_string();
    p.editor.set_text(input);
    if let Some(cl) = core.clients.get_mut(&c) {
        cl.flags |= CLIENT_REDRAWSTATUS;
    }
}

/// Whether the client has a prompt (c->prompt_string != NULL).
pub fn active(core: &Core, c: ClientId) -> bool {
    core.ui
        .clients
        .get(&c)
        .is_some_and(|st| st.prompt.is_some())
}

/// The prompt's vi mode is command (prompt_mode == PROMPT_COMMAND), for its cursor's style.
pub fn command_mode(core: &Core, c: ClientId) -> bool {
    core.ui
        .clients
        .get(&c)
        .and_then(|st| st.prompt.as_ref())
        .is_some_and(|p| p.editor.mode == edit::Mode::Command)
}

/// A kind's history, oldest first.
pub fn history(core: &Core, kind: Kind) -> &[String] {
    &core.ui.history.lists[kind as usize]
}

/// Clears a kind's history, or every kind's (`prompt history clear`).
pub fn clear_history(core: &mut Core, kind: Option<Kind>) {
    match kind {
        Some(k) => core.ui.history.lists[k as usize].clear(),
        None => core.ui.history = History::default(),
    }
}

fn history_limit(core: &Core) -> usize {
    options::get_number(core, Place::Server, "prompt-history-limit").max(0) as usize
}

fn history_file(core: &Core) -> Option<String> {
    let option = options::get_string(core, Place::Server, "history-file");
    edit::history_path(option, seams::find_home().as_deref())
}

/// Reads the history file into the history (status_prompt_load_history).
pub fn load_history(core: &mut Core) {
    let Some(path) = history_file(core) else {
        return;
    };
    crate::objects::log_debug(&format!("loading history from {path}"));
    match std::fs::read(&path) {
        Ok(text) => {
            let limit = history_limit(core);
            core.ui.history.load_text(&text, limit);
        }
        Err(e) => crate::objects::log_debug(&format!("{path}: {e}")),
    }
}

/// Writes the history to the history file (status_prompt_save_history).
pub fn save_history(core: &Core) {
    let Some(path) = history_file(core) else {
        return;
    };
    crate::objects::log_debug(&format!("saving history to {path}"));
    if let Err(e) = std::fs::write(&path, core.ui.history.file_text()) {
        crate::objects::log_debug(&format!("{path}: {e}"));
    }
}

/// The client's prompt is still prompt `serial`.
fn is_current(core: &Core, c: ClientId, serial: u64) -> bool {
    core.ui
        .clients
        .get(&c)
        .and_then(|st| st.prompt.as_ref())
        .is_some_and(|p| p.serial == serial)
}

/// Gives prompt `serial` an answer; returns what it said, or None if the prompt has gone.
fn answer(
    core: &mut Core,
    c: ClientId,
    serial: u64,
    text: Option<&str>,
    done: bool,
) -> Option<PromptNext> {
    if !is_current(core, c, serial) {
        return None;
    }
    let mut on_input = status::of(core, c).prompt.as_mut()?.on_input.take()?;
    let next = on_input(core, c, text, done);
    match core
        .ui
        .clients
        .get_mut(&c)
        .and_then(|st| st.prompt.as_mut())
    {
        Some(p) if p.serial == serial => p.on_input = Some(on_input),
        // The answer asked another question, or the prompt went meanwhile: it is not ours to
        // close.
        _ => return None,
    }
    if let PromptNext::Update { prompt, input } = &next {
        update(core, c, prompt, input);
    }
    Some(next)
}

/// The world a key at the prompt reads (status_prompt_key's options, paste buffer and
/// completion).
struct Host<'a> {
    core: &'a mut Core,
    c: ClientId,
    prompt_text: String,
}

impl edit::Host for Host<'_> {
    fn paste_top(&self) -> Option<Vec<u8>> {
        self.core.buffers.top().map(|pb| pb.data.clone())
    }
    fn key_name(&self, key: u64) -> String {
        crate::keys::key_name(crate::keys::KeyCode(key))
    }
    fn complete(&mut self, editor: &Editor, word: &str, offset: usize) -> Option<String> {
        complete::complete(self.core, self.c, &self.prompt_text, editor, word, offset)
    }
}

/// A key at the client's prompt (status_prompt_key): 0 if the prompt took it, 1 if it goes on
/// to the bindings (a numeric prompt's non-digit).
pub fn key(core: &mut Core, c: ClientId, key: u64) -> i32 {
    let Some(s) = core.clients.get(&c).and_then(|cl| cl.session) else {
        return 0;
    };
    let Some(mut prompt) = core.ui.clients.get_mut(&c).and_then(|st| st.prompt.take()) else {
        return 0;
    };
    let serial = prompt.serial;

    let vi = options::get_number(core, Place::Session(s), "status-keys") == 1;
    let separators = options::get_string(core, Place::Session(s), "word-separators").to_string();
    let history_limit = history_limit(core);
    let mut history = std::mem::take(&mut core.ui.history);
    let outcome = {
        let mut host = Host {
            core,
            c,
            prompt_text: prompt.text.clone(),
        };
        let mut env = edit::Env {
            vi,
            separators: &separators,
            history_limit,
            history: &mut history,
            host: &mut host,
        };
        prompt.editor.key(key, &mut env)
    };
    core.ui.history = history;

    // Put the prompt back unless completion's menu replaced it (it can't: a menu only
    // overlays), then act on the key.
    if let Some(st) = core.ui.clients.get_mut(&c) {
        if st.prompt.is_none() {
            st.prompt = Some(prompt);
        }
    }

    if outcome.redraw {
        if let Some(cl) = core.clients.get_mut(&c) {
            cl.flags |= CLIENT_REDRAWSTATUS;
        }
    }
    for step in outcome.steps {
        match step {
            edit::Step::Clear => {
                if is_current(core, c, serial) {
                    clear(core, c);
                }
            }
            edit::Step::Answer { text, done, close } => {
                let next = answer(core, c, serial, text.as_deref(), done);
                let closes = match close {
                    edit::Close::Always => true,
                    edit::Close::UnlessKept => next == Some(PromptNext::Close),
                    edit::Close::Never => false,
                };
                if closes && is_current(core, c, serial) {
                    clear(core, c);
                }
            }
        }
    }
    outcome.pass_on as i32
}

/// What the prompt's answer runs with: the item's state, its target as the current target.
fn origin_of(core: &Core, item: &Item) -> crate::command::queue::Origin {
    let mut origin = item.origin(core);
    // The target, where the item found one: cmd-confirm-before passes its target state.
    if item.target.session.is_some() {
        origin.current = item.target;
    }
    origin
}

/// The client an item asks on: its target client, else its own.
fn asking_client(item: &Item) -> Option<ClientId> {
    item.target_client.or(item.client)
}

/// Asks `prompt` on the item's client; on `y` (or Enter with default_yes) runs `action` with
/// the item's state (cmd-confirm-before.c with a typed action). The item does not wait for
/// the answer (as confirm-before -b).
pub fn confirm(
    core: &mut Core,
    item: &Item,
    prompt: &str,
    default_yes: bool,
    action: Action,
) -> CmdResult {
    let Some(c) = asking_client(item) else {
        return CmdResult::Error;
    };
    let origin = origin_of(core, item);
    let on_input: OnInput = Box::new(move |core, c, s, _done| {
        let dead = core
            .clients
            .get(&c)
            .is_none_or(|cl| cl.flags & CLIENT_DEAD != 0);
        if let (false, Some(s)) = (dead, s) {
            let first = s.as_bytes().first().copied();
            if first == Some(b'y') || (first == Some(b'\r') && default_yes) {
                Queue::run_actions(core, Some(c), origin.clone(), vec![action.clone()]);
            }
        }
        PromptNext::Close
    });
    let flags = PromptFlags {
        single: true,
        ..Default::default()
    };
    set(
        core,
        c,
        origin_of(core, item).current,
        &format!("{prompt} "),
        "",
        flags,
        Kind::Command,
        on_input,
    );
    CmdResult::Normal
}

/// How a prompt reads its answer (command-prompt's -1, -N, -i, -k).
#[derive(Clone, Copy, Debug, Default)]
pub struct Ask {
    /// One key is the answer (-1).
    pub one_key: bool,
    /// Digits only (-N).
    pub numeric: bool,
    /// The answer is acted on as it is typed (-i, incremental search).
    pub incremental: bool,
}

/// What a prompt's answer runs: compiled code given the answer, returning the actions to run
/// with the item's state. A built-in never builds command text from an answer (`%%`).
pub type Answered =
    fn(&mut crate::Core, &crate::command::queue::Item, &str) -> Vec<crate::keys::bindings::Action>;

/// Asks `prompt` on the item's client, starting with `initial`, of type `kind` (its history:
/// "command", "search", "target", "window-target"); each answer (each change, if incremental)
/// runs `answered` (cmd-command-prompt.c with compiled answer code). An incremental answer
/// comes prefixed `=`, `-` or `+` as command-prompt -i gives it; Enter on one only closes it.
/// The item does not wait for the answer (as command-prompt -b).
pub fn ask(
    core: &mut Core,
    item: &Item,
    prompt: &str,
    initial: &str,
    kind: &str,
    how: Ask,
    answered: Answered,
) -> CmdResult {
    let Some(c) = asking_client(item) else {
        return CmdResult::Error;
    };
    let Some(kind) = Kind::from_name(kind) else {
        return CmdResult::Error;
    };
    // A prompt already showing keeps the client (cmd_command_prompt_exec).
    if active(core, c) {
        return CmdResult::Normal;
    }
    let origin = origin_of(core, item);
    let incremental = how.incremental;
    let on_input: OnInput = Box::new(move |core, c, s, done| {
        let Some(s) = s else {
            return PromptNext::Close;
        };
        if done && incremental {
            return PromptNext::Close;
        }
        let text = s.to_string();
        let run = Item::callback(
            "prompt-answer",
            Box::new(move |core, item| {
                let actions = answered(core, item, &text);
                Queue::insert_after(core, item, actions);
                CmdResult::Normal
            }),
        );
        Queue::append_with(core, Some(c), Some(c), origin.clone(), vec![run]);
        if done {
            PromptNext::Close
        } else {
            PromptNext::Keep
        }
    });
    let flags = PromptFlags {
        single: how.one_key,
        numeric: how.numeric,
        incremental: how.incremental,
        ..Default::default()
    };
    // command-prompt puts a space after a prompt it is given (cmd_command_prompt_exec).
    set(
        core,
        c,
        origin_of(core, item).current,
        &format!("{prompt} "),
        initial,
        flags,
        kind,
        on_input,
    );
    CmdResult::Normal
}

/// The prompt's cursor column, as last drawn (c->prompt_cursor).
pub fn cursor(core: &Core, c: ClientId) -> u32 {
    core.ui.clients.get(&c).map_or(0, |st| st.prompt_cursor)
}

/// The mode of the screen the prompt draws on (c->status.active->mode): its cursor style.
pub fn mode(core: &Core, c: ClientId) -> i32 {
    core.ui
        .clients
        .get(&c)
        .and_then(|st| st.active.as_ref())
        .map_or(0, |s| s.mode as i32)
}

/// Draws one character of the line, if it is in the part shown (status_prompt_redraw_character):
/// false once past it. A control character shows as `^X`.
fn draw_character(
    w: &mut crate::screen::write::ScreenWrite,
    h: &mut dyn crate::screen::write::WriteTarget,
    offset: u32,
    pwidth: u32,
    width: &mut u32,
    gc: &mut crate::screen::Cell,
    ud: &crate::screen::utf8::Utf8Data,
) -> bool {
    if *width < offset {
        *width += ud.width as u32;
        return true;
    }
    if *width >= offset + pwidth {
        return false;
    }
    *width += ud.width as u32;
    if *width > offset + pwidth {
        return false;
    }
    let ch = ud.data[0];
    if ud.size == 1 && (ch <= 0x1f || ch == 0x7f) {
        let mut d = crate::screen::utf8::Utf8Data::one(b'^');
        d.data[1] = if ch == 0x7f { b'?' } else { ch | 0x40 };
        d.size = 2;
        d.have = 2;
        d.width = 2;
        gc.data = d;
    } else {
        gc.data.copy_from(ud);
    }
    w.cell(h, gc);
    true
}

/// Draws the prompt over the status line, on the line messages take (status_prompt_redraw):
/// whether it changed. The line scrolls to keep the cursor in view.
pub fn redraw(core: &mut Core, c: ClientId) -> bool {
    use crate::screen::write::{OwnScreen, ScreenWrite};

    let (sx, sy) = core
        .clients
        .get(&c)
        .map_or((0, 0), |cl| (cl.tty.sx, cl.tty.sy));
    if sx == 0 || sy == 0 {
        return false;
    }
    let Some(s) = core.clients.get(&c).and_then(|cl| cl.session) else {
        return false;
    };
    let Some((text, editor, target)) = core
        .ui
        .clients
        .get(&c)
        .and_then(|st| st.prompt.as_ref())
        .map(|p| (p.text.clone(), p.editor.clone(), p.target))
    else {
        return false;
    };
    let lines = status::line_size(core, c).max(1);
    let promptline = status::prompt_line_at(core, c).min(lines - 1);
    let place = Place::Session(s);
    let command = editor.mode == edit::Mode::Command;
    let ccolour = options::get_number(core, place, "prompt-cursor-colour") as i32;
    let cstyle = if command {
        options::get_number(core, place, "prompt-command-cursor-style")
    } else {
        options::get_number(core, place, "prompt-cursor-style")
    } as u32;

    let (gc, prompt) = {
        let wl = target.session.zip(target.idx.or(target.tab_index));
        let mut ft = crate::format::Tree::with_defaults(
            core,
            None,
            Some(c),
            target.session,
            wl,
            target.pane,
        );
        let name = if command {
            "message-command-style"
        } else {
            "message-style"
        };
        let gc = seams::option_style(core, place, name, Some(&ft));
        ft.add("prompt-input", editor.text());
        (gc, ft.expand_time(&text))
    };
    let start = seams::format_width(&prompt).min(sx);

    let st = status::of(core, c);
    let old = st.active.take();
    let base = st.screen.take();
    let mut screen = crate::screen::Screen::new(sx, lines, 0);
    screen.set_default_cursor(ccolour, cstyle);
    let mut prompt_cursor = st.prompt_cursor;

    ScreenWrite::with(&mut OwnScreen(&mut screen), |w, h| {
        if let Some(base) = &base {
            w.fast_copy(h, base, 0, 0, sx, lines);
        }
        w.cursor_move(h, 0, promptline as i32, false);
        for _ in 0..sx {
            w.putc(h, &gc, b' ');
        }
        w.cursor_move(h, 0, promptline as i32, false);
        seams::format_draw(w, h, &gc, start, &prompt, None);
        w.cursor_move(h, start as i32, promptline as i32, false);

        let left = sx - start;
        if left == 0 {
            return;
        }
        let quote = editor.flags & edit::flags::QUOTENEXT != 0;
        let (pcursor, mut pwidth) = editor.cursor_width();
        if quote {
            pwidth += 1;
        }
        let offset = if pcursor >= left {
            // The cursor would be off the screen: draw with it at the right.
            pwidth = left;
            pcursor - left + 1
        } else {
            0
        };
        pwidth = pwidth.min(left);
        prompt_cursor = start + pcursor - offset;

        let mut gc = gc;
        let mut width = 0;
        let caret = crate::screen::utf8::Utf8Data::one(b'^');
        // The ^ that marks C-v waiting for its key, where the cursor is.
        let draw_quote = |w: &mut ScreenWrite,
                          h: &mut dyn crate::screen::write::WriteTarget,
                          width: &mut u32,
                          gc: &mut crate::screen::Cell| {
            if quote && h.screen().cx == pcursor + 1 {
                return draw_character(w, h, offset, pwidth, width, gc, &caret);
            }
            true
        };
        for ud in &editor.buffer {
            if !draw_quote(w, h, &mut width, &mut gc) {
                break;
            }
            if !draw_character(w, h, offset, pwidth, &mut width, &mut gc, ud) {
                break;
            }
        }
        draw_quote(w, h, &mut width, &mut gc);
    });

    let changed = old
        .as_ref()
        .is_none_or(|old| seams::screens_differ(&screen, old));
    let st = status::of(core, c);
    st.screen = base;
    st.active = Some(screen);
    st.prompt_cursor = prompt_cursor;
    changed
}
