//! The window's messages to the sessions role (server-window.c, ATT-55): the window takes a
//! terminal client's place, but has no console. Its Attach carries what a terminal client's
//! identify sequence and command did; its input is typed (keys as the core's keys, mouse
//! events, paste, focus, its size) and goes straight to where tty-keys.c would have delivered
//! what it parsed. Its drawing is cells.rs. Also here: `window wait-shown` and
//! `window picture`, and the window's part of the move.

use at_language::{
    answer, from_window, key, to_sessions, Answer, Attach, Colours, FromWindow, Key, NamedKey,
    PictureTaken, Shown, ToSessions,
};
use ordos_platform::keys::*;
use ordos_sessions::command::queue::{Item, Queue};
use ordos_sessions::command::{CmdResult, CommandEntry, Request, TargetKind};
use ordos_sessions::ids::*;
use ordos_sessions::restore::handover::{self, HandoverPart, Reader, Writer};
use ordos_sessions::server::client::{self as sc, Theme, WindowFacts, WindowMouse};
use ordos_sessions::waits::{WaitOn, Waited, Waiter};
use ordos_sessions::Core;
use prost::Message;

use crate::cells::{self, Cells};
use crate::{at, seams};

/// Who waits for an answer: a queue item (a person's command line, a binding), or a tool's
/// request held off its queue by requests, by its ticket (answer.h's held answers).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Asker {
    Item(u64),
    /// Held, its ticket not yet given (requests gives it as it holds the answer).
    HeldPending,
    Held(u64),
}

/// A wait-shown (struct shown_wait).
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct ShownWait {
    pub asker: Asker,
    /// A window picture a move cut: told at the new build's first pass to ask again.
    pub moved_picture: bool,
    pub client: ClientId,
    /// The Draw it waits to be shown; 0 until this pass's batches have gone.
    pub through: u64,
}

/// A window picture (struct picture_wait).
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct PictureWait {
    /// None: stale, nobody waits for it (asked before a move, or its asker went).
    pub asker: Option<Asker>,
    pub client: ClientId,
    pub file: String,
    /// The Draw it must hold; 0 until this pass's batches have gone.
    pub through: u64,
    /// Picture sent to the window.
    pub asked: bool,
}

/// The link's world-wide state (server-window.c's and cmd-raise-window.c's globals).
#[derive(Default)]
pub struct Link {
    pub shown_waits: Vec<ShownWait>,
    pub picture_waits: Vec<PictureWait>,
    pub raise: crate::raise::Raise,
}

fn link(core: &mut Core) -> &mut Link {
    core.piece_or_default::<Link>()
}

/// After the attach command: a window that didn't attach ends (server_window_attached).
fn attached(core: &mut Core, item: &mut Item) -> CmdResult {
    if let Some(c) = item.client {
        if !seams::is_attached(core, c) {
            seams::exit(core, c);
        }
    }
    CmdResult::Normal
}

/// A colour from the window, as the core holds it (server_window_colour).
fn colour(ac: Option<&at_language::Colour>) -> i32 {
    use at_language::ColourKind;
    let Some(ac) = ac else { return -1 };
    match ColourKind::try_from(ac.kind) {
        Ok(ColourKind::ColourRgb) => cells::colour_rgb(ac.value),
        Ok(ColourKind::ColourIndexed) => cells::colour_indexed(ac.value),
        _ => -1,
    }
}

/// The window's colours and theme (server_window_colours, tty_cells_set_colours).
fn colours(core: &mut Core, c: ClientId, co: Option<&Colours>) {
    let Some(co) = co else { return };
    let (fg, bg) = (colour(co.fg.as_ref()), colour(co.bg.as_ref()));
    if let Some(cl) = core.clients.get_mut(&c) {
        // draw_terminal_set_colours: the terminal's colours as the client says they are.
        cl.tty.fg = fg;
        cl.tty.bg = bg;
    }
    seams::with_cells(core, c, |cells, _| cells.set_palette(&co.palette));
    let theme = match at_language::Theme::try_from(co.theme) {
        Ok(at_language::Theme::Dark) => Theme::Dark,
        Ok(at_language::Theme::Light) => Theme::Light,
        _ => Theme::Unknown,
    };
    sc::set_theme(core, c, theme);
}

/// A window's terminal: no console, its drawing as cells. Its size and colours come next,
/// from its Attach or, carried by a move, from the build before (server_window_tty).
pub fn window_tty(core: &mut Core, c: ClientId) {
    sc::window_tty(core, c);
    create_cells(core, c);
}

/// Make the cell state of a window's terminal and draw it through it (tty_cells_create,
/// draw_backend_set).
pub fn create_cells(core: &mut Core, c: ClientId) {
    if let Some(cl) = core.clients.get_mut(&c) {
        cl.tty.backend = Some(Box::new(Cells::new(c)));
        cl.tty.flags |= ordos_sessions::tty::flags::CELLS;
    }
}

/// The words the window's Attach runs: `session new [-A -s name]` or `session attach
/// [-t name]`, as a terminal client's command line would.
pub fn attach_words(at: &Attach) -> Vec<String> {
    let mut w: Vec<String> = Vec::new();
    if at.create {
        w.extend(["session", "new"].map(String::from));
        if !at.session.is_empty() {
            w.extend(["-A".to_string(), "-s".to_string(), at.session.clone()]);
        }
    } else {
        w.extend(["session", "attach"].map(String::from));
        if !at.session.is_empty() {
            w.extend(["-t".to_string(), at.session.clone()]);
        }
    }
    w
}

/// The window attaches: a terminal client's identify and command, typed
/// (server_window_attach).
fn attach(core: &mut Core, c: ClientId, at: &Attach) {
    let wf = WindowFacts {
        read_only: at.read_only,
        ignore_size: at.ignore_size,
        cwd: at.working_directory.clone(),
        pid: at.pid,
        environment: at
            .environment
            .iter()
            .map(|v| (v.name.clone(), v.value.clone()))
            .collect(),
    };
    sc::become_window(core, c, &wf);
    window_tty(core, c);
    if let Some(rs) = &at.size {
        sc::window_size(core, c, rs.cols, rs.rows, rs.cell_width, rs.cell_height);
    }
    colours(core, c, at.colours.as_ref());
    sc::identify_window(core, c);

    // A window ready once it connects (the move's new one) is up now.
    let pid = seams::pid(core, c);
    if pid > 0 {
        crate::raise::started_connected(core, pid);
    }
    // Asks for the world's window waiting for one are answered.
    crate::raise::connected(core, c);

    sc::start_config(core, c);

    let request = match at_language::words::parse(&attach_words(at)) {
        Ok(at_language::Request {
            request: Some(r),
        }) => r,
        Ok(_) => {
            seams::exit(core, c);
            return;
        }
        Err(cause) => {
            ordos_sessions::server::seams::queue_error(core, Some(c), &cause);
            seams::exit(core, c);
            return;
        }
    };
    let low_trust = core.clients.get(&c).is_some_and(|cl| cl.low_trust);
    ordos_sessions::server::seams::queue_request(core, Some(c), request, low_trust);
    ordos_sessions::server::seams::queue_callback(core, Some(c), attached);
}

/// The core's key from a typed key (server_window_key_code).
pub fn key_code(k: &Key) -> u64 {
    let mut key = match &k.key {
        Some(key::Key::Text(text)) => {
            let mut key = key_of_text(text);
            if key == KEYC_NONE || key == KEYC_UNKNOWN {
                return key;
            }
            // C-a is a with Ctrl, as tty-keys.c makes ^A.
            if k.ctrl {
                if key < 0x80 {
                    key = (key as u8).to_ascii_lowercase() as u64;
                }
                key |= KEYC_CTRL;
            }
            key
        }
        Some(key::Key::Named(n)) => {
            let mut key = match NamedKey::try_from(*n) {
                Ok(NamedKey::KeyEnter) => C0_CR,
                Ok(NamedKey::KeyTab) => C0_HT,
                Ok(NamedKey::KeyEscape) => C0_ESC,
                Ok(NamedKey::KeyWin) => KEYC_WIN,
                _ => {
                    // Backspace to keypad period are the core's order.
                    let first = NamedKey::KeyBackspace as i32;
                    let last = NamedKey::KeyKpPeriod as i32;
                    if *n < first || *n > last {
                        return KEYC_UNKNOWN;
                    }
                    KEYC_BSPACE + (*n - first) as u64
                }
            };
            if k.ctrl {
                key |= KEYC_CTRL;
            }
            if k.shift {
                key |= KEYC_SHIFT;
            }
            key
        }
        None => return KEYC_UNKNOWN,
    };
    if k.meta {
        key |= KEYC_META;
    }
    key
}

/// A key from one grapheme cluster's text: its byte, or its UTF-8 character as the core packs
/// one (key_of_text).
pub fn key_of_text(text: &str) -> u64 {
    use ordos_sessions::screen::utf8::{self, Utf8Data, Utf8State};
    let b = text.as_bytes();
    if b.is_empty() {
        return KEYC_NONE;
    }
    if b.len() == 1 && b[0] < 0x80 {
        return b[0] as u64;
    }
    let mut ud = Utf8Data::default();
    if b.len() > ud.data.len() {
        return KEYC_UNKNOWN;
    }
    let mut more = ud.open(b[0]);
    for &ch in &b[1..] {
        if more != Utf8State::More {
            break;
        }
        more = ud.append(ch);
    }
    if more != Utf8State::Done {
        return KEYC_UNKNOWN;
    }
    match utf8::from_data(&ud) {
        Ok(uc) => uc as u64,
        Err(_) => KEYC_UNKNOWN,
    }
}

/// A key (server_window_key).
fn key(core: &mut Core, c: ClientId, k: &Key) {
    let code = key_code(k);
    if code == KEYC_NONE || code == KEYC_UNKNOWN {
        ordos_sessions::log_debug!("{}: a key with no key", seams::name(core, c));
        return;
    }
    ordos_sessions::log_debug!("{}: key {code:#x}", seams::name(core, c));
    match &k.key {
        Some(key::Key::Text(text)) => sc::key(core, c, code, text.as_bytes()),
        _ => sc::key(core, c, code, &[]),
    }
}

/// A mouse event, as tty-keys.c fills one from SGR mouse input (server_window_mouse).
pub fn window_mouse(mo: &at_language::Mouse) -> WindowMouse {
    use at_language::{MouseAction as A, MouseButton as B};
    use sc::{MouseAction, MouseButton};
    let button = match B::try_from(mo.button) {
        Ok(B::Left) => MouseButton::Left,
        Ok(B::Middle) => MouseButton::Middle,
        Ok(B::Right) => MouseButton::Right,
        Ok(B::WheelUp) => MouseButton::WheelUp,
        Ok(B::WheelDown) => MouseButton::WheelDown,
        Ok(B::WheelLeft) => MouseButton::WheelLeft,
        Ok(B::WheelRight) => MouseButton::WheelRight,
        Ok(B::MouseButton8) => MouseButton::B8,
        Ok(B::MouseButton9) => MouseButton::B9,
        Ok(B::MouseButton10) => MouseButton::B10,
        Ok(B::MouseButton11) => MouseButton::B11,
        _ => MouseButton::None,
    };
    let action = match A::try_from(mo.action) {
        Ok(A::MouseRelease) => MouseAction::Release,
        Ok(A::MouseMotion) => MouseAction::Motion,
        _ => MouseAction::Press,
    };
    WindowMouse {
        button,
        action,
        col: mo.col,
        row: mo.row,
        shift: mo.shift,
        meta: mo.meta,
        ctrl: mo.ctrl,
    }
}

/// Ends a window's connection that said something it shouldn't (connection_end).
fn connection_end(core: &mut Core, c: ClientId) {
    ordos_sessions::log_debug!("client {}: not a window's message", c.0);
    if let Some(p) = core.clients.get_mut(&c).and_then(|cl| cl.peer.as_mut()) {
        p.kill();
    }
}

/// One message from a window (server_window_dispatch); true for one it took, false for
/// one that ended its connection.
pub fn dispatch(core: &mut Core, c: ClientId, data: &[u8]) -> bool {
    let fw = match ToSessions::decode(data) {
        Ok(ToSessions {
            message: Some(to_sessions::Message::Window(fw)),
            ..
        }) => fw,
        _ => {
            connection_end(core, c);
            return false;
        }
    };
    let Some(message) = fw.message else {
        connection_end(core, c);
        return false;
    };
    if let from_window::Message::Attach(at) = &message {
        if seams::is_window(core, c) || seams::is_identified(core, c) {
            connection_end(core, c);
            return false;
        }
        attach(core, c, at);
        return true;
    }
    if !seams::is_window(core, c) {
        connection_end(core, c);
        return false;
    }
    if seams::is_exiting(core, c) {
        return true;
    }
    use from_window::Message as M;
    match message {
        M::Resize(rs) => sc::resized(core, c, rs.cols, rs.rows, rs.cell_width, rs.cell_height),
        M::Colours(co) => colours(core, c, Some(&co)),
        M::Key(k) => key(core, c, &k),
        M::Mouse(mo) => sc::mouse(core, c, &window_mouse(&mo)),
        M::Paste(p) => sc::paste(core, c, &p.text),
        M::Focus(f) => sc::focus(core, c, f.focused),
        M::Clipboard(cb) => sc::clipboard_answer(core, c, &cb.text),
        M::Effects(e) => at::effects_names(core, c, e.names),
        M::Detach(_) => sc::detach_asked(core, c),
        M::Shown(s) => {
            seams::with_cells(core, c, |cells, _| cells.set_shown(s.through, s.native));
            shown_check(core, c);
        }
        M::PictureTaken(t) => picture_taken(core, c, &t),
        M::Attach(_) => unreachable!("taken above"),
    }
    true
}

/// A window's message on its connection (server_window_message).
fn message(core: &mut Core, c: ClientId, _kind: u32, data: &[u8]) -> bool {
    if seams::exists(core, c) {
        dispatch(core, c, data);
    }
    true
}

// --------------------------------------------------------------------------- wait-shown
//
// window wait-shown: answered once the window showing a session has shown every Draw sent to
// it before the ask, as the window tells it (Shown), never asked again or timed (kb
// ordos-no-polling-between-our-pieces). What the commands before it changed is drawn at the
// end of the server's pass, so the ask's mark is the last Draw sent once that pass's batches
// have gone (shown_sent).

/// The last Draw sent to a window, and how far it has shown with its handle.
fn numbering(core: &mut Core, c: ClientId) -> (u64, u64, u64) {
    seams::with_cells(core, c, |cells, _| (cells.update, cells.shown, cells.native))
        .unwrap_or((0, 0, 0))
}

/// Answer an item, then let it go on.
fn answer_item(core: &mut Core, id: u64, print: Option<String>, a: Result<Answer, String>) {
    Queue::with_item(core, id, |item| match a {
        Ok(answer) => {
            if let Some(p) = print {
                item.print(&p);
            }
            item.answer(answer);
        }
        Err(why) => item.error(&why),
    });
    Queue::continue_item(core, id);
}

fn answer(core: &mut Core, asker: Asker, print: Option<String>, a: Result<Answer, String>) {
    match asker {
        Asker::Item(id) => answer_item(core, id, print, a),
        Asker::Held(ticket) => ordos_sessions::waits::waited(core, ticket, a),
        Asker::HeldPending => {}
    }
}

fn shown_answer(core: &mut Core, sw: &ShownWait) {
    let (_, through, native) = numbering(core, sw.client);
    let a = Answer {
        answer: Some(answer::Answer::Shown(Shown { through, native })),
    };
    answer(core, sw.asker, Some(format!("shown through {through} native {native}")), Ok(a));
}

/// Answer a window's waits whose mark it has shown (server_window_shown_check).
fn shown_check(core: &mut Core, c: ClientId) {
    let (_, shown, _) = numbering(core, c);
    let (done, kept): (Vec<_>, Vec<_>) = std::mem::take(&mut link(core).shown_waits)
        .into_iter()
        .partition(|sw| sw.client == c && sw.through != 0 && shown >= sw.through);
    link(core).shown_waits = kept;
    for sw in done {
        shown_answer(core, &sw);
    }
}

/// This pass's batches have gone: each new wait's mark is its window's last Draw
/// (server_window_shown_sent, EVENT_DRAWN).
pub fn shown_sent(core: &mut Core) {
    let waits = std::mem::take(&mut link(core).shown_waits);
    let mut kept = Vec::new();
    for mut sw in waits {
        if sw.through != 0 {
            kept.push(sw);
            continue;
        }
        // Carried by a move: told now the new build draws.
        if sw.moved_picture || !seams::exists(core, sw.client) || !seams::is_window(core, sw.client)
        {
            let why = if sw.moved_picture {
                "ordos moved while the window was taking the picture; ask again"
            } else {
                "the window went before it showed what was drawn"
            };
            answer(core, sw.asker, None, Err(why.to_string()));
            continue;
        }
        let (update, shown, _) = numbering(core, sw.client);
        sw.through = update;
        if sw.through == 0 || shown >= sw.through {
            // Nothing drawn yet, or shown already.
            shown_answer(core, &sw);
            continue;
        }
        kept.push(sw);
    }
    // Waits added while answering go after.
    let added = std::mem::take(&mut link(core).shown_waits);
    kept.extend(added);
    link(core).shown_waits = kept;
    picture_sent(core);
}

/// A window's connection has gone: what waited on it is told so (server_window_shown_lost).
fn shown_lost(core: &mut Core, c: ClientId) {
    let (lost, kept): (Vec<_>, Vec<_>) = std::mem::take(&mut link(core).shown_waits)
        .into_iter()
        .partition(|sw| sw.client == c);
    link(core).shown_waits = kept;
    for sw in lost {
        answer(
            core,
            sw.asker,
            None,
            Err("the window went before it showed what was drawn".to_string()),
        );
    }
    picture_lost(core, c);
}

/// A client has gone (EVENT_CLIENT_LOST): its at-protocol record, a window raise waiting
/// on it, and what waited for a window to show, end (server_window_client_lost).
fn client_lost(core: &mut Core, c: ClientId) {
    at::forget(core, c);
    if !seams::exists(core, c) {
        return;
    }
    crate::raise::client_lost(core, c);
    shown_lost(core, c);
}

/// The window showing a session; of several, the one used last.
fn window_of(core: &Core, s: SessionId) -> Option<ClientId> {
    seams::clients(core)
        .into_iter()
        .filter(|&c| {
            seams::is_window(core, c)
                && !seams::is_dead(core, c)
                && !seams::is_exiting(core, c)
                && seams::session(core, c) == Some(s)
        })
        .max_by_key(|&c| seams::activity(core, c))
}

/// Whether a tool's request asked this, so requests holds its answer off its queue
/// (answer_hold): then requests gives the wait its ticket (waits::wait), now or as it holds.
fn hold(core: &mut Core, item: &Item, window: ClientId, shown: bool) -> bool {
    let Some(hold) = core.registry.answer_hold else {
        return false;
    };
    hold(core, item, window.0, shown)
}

fn no_window(core: &Core, s: SessionId) -> String {
    let name = core.session(s).map_or_else(String::new, |s| s.name.clone());
    format!("no window shows session {name}")
}

/// The session a window command names (-t), resolved as every command resolves its own
/// target (cmd_find_target); a failure is the item's error.
fn session_target(core: &Core, item: &mut Item, t: Option<&at_language::Target>) -> Option<SessionId> {
    let found = ordos_sessions::command::find::resolve_flags(core, item, t, TargetKind::Session, 0).ok()?;
    item.target = found;
    found.session
}

/// `window wait-shown [-t target-session]`.
fn wait_shown_exec(core: &mut Core, item: &mut Item) -> CmdResult {
    let t = match item.request() {
        Some(Request::WindowWaitShown(r)) => r.target.clone(),
        _ => None,
    };
    let Some(s) = session_target(core, item, t.as_ref()) else {
        return CmdResult::Error;
    };
    let Some(found) = window_of(core, s) else {
            let why = no_window(core, s);
        item.error(&why);
        return CmdResult::Error;
    };
    // A tool's is held off its queue, carried by a move.
    link(core).shown_waits.push(ShownWait {
        asker: Asker::HeldPending,
        moved_picture: false,
        client: found,
        through: 0,
    });
    if hold(core, item, found, true) {
        return CmdResult::Normal;
    }
    let sw = link(core).shown_waits.last_mut().expect("just pushed");
    sw.asker = Asker::Item(item.id);
    CmdResult::Wait
}

pub static WAIT_SHOWN: CommandEntry = CommandEntry {
    piece: "window",
    noun: "window",
    verb: "wait-shown",
    old_name: Some("wait-shown"),
    alias: None,
    usage: "[-t target-session]",
    target: TargetKind::Session,
    flags: 0,
    exec: wait_shown_exec,
};

// ----------------------------------------------------------------------- window picture
//
// window picture: the picture of the window showing a session, from the window's own
// renderer, never a capture API (ATT-128). Its mark is wait-shown's. Once fixed, the window is
// asked for the frame holding it (ToWindow Picture) and writes it to the file; its
// PictureTaken answers the asker. The window answers its asks in order, so each answer is the
// oldest ask sent to it. A picture is never of no Draw at all: an ask whose window has been
// sent nothing yet makes it draw, and waits for a pass that sends a batch.

/// Ask the window for the frame holding a wait's mark (server_window_picture_ask).
fn picture_ask(core: &mut Core, pw: &mut PictureWait) {
    let (c, through, file) = (pw.client, pw.through, pw.file.clone());
    if seams::with_cells(core, c, |cells, _| cells.picture(through, &file)).is_none() {
        ordos_sessions::log_debug!("{}: picture not asked", seams::name(core, c));
    }
    pw.asked = true;
    ordos_sessions::log_debug!("{}: picture through {through} asked", seams::name(core, c));
}

/// This pass's batches have gone: each new ask's mark is its window's last Draw
/// (server_window_picture_sent).
fn picture_sent(core: &mut Core) {
    let mut waits = std::mem::take(&mut link(core).picture_waits);
    for pw in waits.iter_mut() {
        if pw.through != 0 {
            continue;
        }
        pw.through = numbering(core, pw.client).0;
        if pw.through != 0 {
            picture_ask(core, pw);
        }
    }
    let added = std::mem::take(&mut link(core).picture_waits);
    waits.extend(added);
    link(core).picture_waits = waits;
}

/// A window picture ends without its picture: its asker is told why.
fn picture_fail(core: &mut Core, pw: &PictureWait, why: &str) {
    if let Some(asker) = pw.asker {
        answer(core, asker, None, Err(why.to_string()));
    }
}

/// The window has written a picture, or says why not: the oldest ask sent to it
/// (server_window_picture_taken).
fn picture_taken(core: &mut Core, c: ClientId, taken: &PictureTaken) {
    let waits = &mut link(core).picture_waits;
    let Some(i) = waits.iter().position(|pw| pw.client == c && pw.asked) else {
        ordos_sessions::log_debug!("{}: a picture nobody asked for", seams::name(core, c));
        return;
    };
    let pw = waits.remove(i);
    let Some(asker) = pw.asker else {
        // Asked before a move, or by an asker that has gone.
        ordos_sessions::log_debug!(
            "{}: picture through {} nobody waits for",
            seams::name(core, c),
            taken.through
        );
        return;
    };
    if !taken.error.is_empty() {
        picture_fail(core, &pw, &taken.error);
    } else if taken.through < pw.through {
        let why = format!(
            "the window wrote a frame older than what was drawn (through {}, drawn through {})",
            taken.through, pw.through
        );
        picture_fail(core, &pw, &why);
    } else {
        let m = PictureTaken {
            through: taken.through,
            width: taken.width,
            height: taken.height,
            file: pw.file.clone(),
            error: String::new(),
        };
        let print = format!("picture through {} {}x{} {}", m.through, m.width, m.height, m.file);
        let a = Answer {
            answer: Some(answer::Answer::Picture(m)),
        };
        answer(core, asker, Some(print), Ok(a));
    }
}

/// A window's connection has gone: its asks are told so (server_window_picture_lost).
fn picture_lost(core: &mut Core, c: ClientId) {
    let (lost, kept): (Vec<_>, Vec<_>) = std::mem::take(&mut link(core).picture_waits)
        .into_iter()
        .partition(|pw| pw.client == c);
    link(core).picture_waits = kept;
    for pw in lost {
        picture_fail(core, &pw, "the window went before it wrote the picture");
    }
}

/// Whether a file names its folder from the root: the window writes it, not the asker
/// (server_window_full_path).
pub fn full_path(f: &str) -> bool {
    let b = f.as_bytes();
    if cfg!(windows) {
        let drive = b.len() >= 3
            && b[0].is_ascii_alphabetic()
            && b[1] == b':'
            && (b[2] == b'\\' || b[2] == b'/');
        let unc = b.len() >= 2 && (b[0] == b'\\' || b[0] == b'/') && (b[1] == b'\\' || b[1] == b'/');
        drive || unc
    } else {
        b.first() == Some(&b'/')
    }
}

/// `window picture [-t target-session] file`.
fn picture_exec(core: &mut Core, item: &mut Item) -> CmdResult {
    let (file, t) = match item.request() {
        Some(Request::WindowPicture(p)) => (p.file.clone(), p.target.clone()),
        _ => return CmdResult::Error,
    };
    let Some(s) = session_target(core, item, t.as_ref()) else {
        return CmdResult::Error;
    };
    if !full_path(&file) {
        item.error(&format!(
            "{file} is not a full path: the window writes it, from its own folder"
        ));
        return CmdResult::Error;
    }
    let Some(found) = window_of(core, s) else {
        let why = no_window(core, s);
        item.error(&why);
        return CmdResult::Error;
    };
    // A window sent nothing yet draws now: no picture is of no Draw.
    if numbering(core, found).0 == 0 {
        seams::redraw(core, found);
    }
    link(core).picture_waits.push(PictureWait {
        asker: Some(Asker::HeldPending),
        client: found,
        file,
        through: 0,
        asked: false,
    });
    // A tool's is held off its queue; a move answers it, to ask again.
    if hold(core, item, found, false) {
        return CmdResult::Normal;
    }
    let pw = link(core).picture_waits.last_mut().expect("just pushed");
    pw.asker = Some(Asker::Item(item.id));
    CmdResult::Wait
}

pub static PICTURE: CommandEntry = CommandEntry {
    piece: "window",
    noun: "window",
    verb: "picture",
    old_name: Some("window-picture"),
    alias: None,
    usage: "[-t target-session] file",
    target: TargetKind::Session,
    flags: 0,
    exec: picture_exec,
};

// ------------------------------------------------------------------ held waits and a move

/// The window's waits as requests holds a tool's (waits.rs): wait-shown and window picture,
/// by the window's client number.
pub struct ShownWaiter;

impl Waiter for ShownWaiter {
    fn handles(&self, on: &WaitOn) -> bool {
        matches!(on, WaitOn::Shown { .. })
    }

    /// requests holds a tool's answer and gives its ticket: the wait the command just made
    /// for that window takes it.
    fn wait(&mut self, core: &mut Core, ticket: u64, on: &WaitOn) -> Waited {
        let WaitOn::Shown { window, shown } = *on else {
            return Waited::Now(Err("not a window's wait".to_string()));
        };
        let c = ClientId(window);
        let l = link(core);
        let taken = if shown {
            l.shown_waits
                .iter_mut()
                .find(|sw| sw.client == c && sw.asker == Asker::HeldPending)
                .map(|sw| sw.asker = Asker::Held(ticket))
        } else {
            l.picture_waits
                .iter_mut()
                .find(|pw| pw.client == c && pw.asker == Some(Asker::HeldPending))
                .map(|pw| pw.asker = Some(Asker::Held(ticket)))
        };
            match taken {
            Some(()) => Waited::Later,
            None => Waited::Now(Err("the window went before it showed what was drawn".into())),
        }
    }

    fn carried(&mut self, core: &mut Core, ticket: u64, on: &WaitOn) {
        if let WaitOn::Shown { window, shown } = *on {
            held_carried(core, ticket, ClientId(window), shown);
        }
    }

    fn cancel(&mut self, core: &mut Core, ticket: u64) {
        held_cancel(core, ticket);
    }
}

/// A held wait the old build carried: a wait-shown waits again, its mark fixed by the new
/// build's first pass, which follows its redraw of every window, so it is answered by the new
/// build's drawing; a window picture is told at that pass that ordos moved and to ask again,
/// since the picture the old build asked for may be half taken (server_window_held_carried).
pub fn held_carried(core: &mut Core, ticket: u64, window: ClientId, shown: bool) {
    link(core).shown_waits.push(ShownWait {
        asker: Asker::Held(ticket),
        moved_picture: !shown,
        client: window,
        through: 0,
    });
}

/// A held wait's asker has gone: it is forgotten, an asked picture kept stale
/// (server_window_held_cancel).
pub fn held_cancel(core: &mut Core, ticket: u64) {
    let l = link(core);
    l.shown_waits.retain(|sw| sw.asker != Asker::Held(ticket));
    l.picture_waits.retain_mut(|pw| {
        if pw.asker != Some(Asker::Held(ticket)) {
            return true;
        }
        if pw.asked {
            pw.asker = None; // its PictureTaken is still to come
            true
        } else {
            false
        }
    });
}

/// The pictures a window has been asked for and not yet sent back (the move carries the
/// count; server_window_pictures_asked).
pub fn pictures_asked(core: &mut Core, c: ClientId) -> u32 {
    link(core)
        .picture_waits
        .iter()
        .filter(|pw| pw.client == c && pw.asked)
        .count() as u32
}

/// On the new build, that many pictures a window will send that nobody waits for any more:
/// each is dropped as it comes, so an ask made after the move gets its own picture
/// (server_window_pictures_stale).
pub fn pictures_stale(core: &mut Core, c: ClientId, n: u32) {
    for _ in 0..n {
        link(core).picture_waits.push(PictureWait {
            asker: None,
            client: c,
            file: String::new(),
            through: 1,
            asked: true,
        });
    }
}

// ----------------------------------------------------------------------- the move's part

/// What a window was told and told the server, carried by a move so the new build tells it
/// nothing again and it sees no change: its palette, the pictures it holds by ID, the
/// spare-space row and background last sent, the effects it draws, the Draw numbering and the
/// pictures asked of it. Its size, cell pixels, theme and colours go as any client's
/// (tty_cells_upgrade_save).
fn save_window(core: &mut Core, w: &mut Writer, c: ClientId) {
    let mut o = Writer::new();
    let (palette, numbers) = seams::with_cells(core, c, |cells, _| {
        (cells.palette, (cells.update, cells.shown, cells.native))
    })
    .unwrap_or(([-1; 256], (0, 0, 0)));
    for p in palette {
        o.u32((p + 1) as u32);
    }
    let r = at::find(core, c).cloned().unwrap_or_default();
    o.u32(r.images.len() as u32);
    for id in &r.images {
        o.u32(*id);
    }
    o.u32(r.spare_sent as u32);
    o.u32(r.spare);
    o.u32(r.background_sent as u32);
    o.str(r.background.as_deref());
    o.u32(r.effects.len() as u32);
    for e in &r.effects {
        o.str(Some(e));
    }
    // The Draw numbering goes on rising on the carried connection.
    o.u64(numbers.0);
    o.u64(numbers.1);
    o.u64(numbers.2);
    // The pictures it was asked for and hasn't sent back.
    let asked = pictures_asked(core, c);
    o.u32(asked);
    w.obj(&o);
}

/// Read what a window carried (tty_cells_upgrade_restore).
fn restore_window(core: &mut Core, o: &mut Reader<'_>, c: ClientId) -> Result<(), String> {
    let mut palette = [-1i32; 256];
    for p in palette.iter_mut() {
        *p = o.u32()?.wrapping_sub(1) as i32;
    }
    let n = o.u32()? as usize;
    if n > o.left() / 4 {
        return Err("can't take over the windows".into());
    }
    let mut images = Vec::with_capacity(n);
    for _ in 0..n {
        let id = o.u32()?;
        seams::picture_id_taken(core, id);
        images.push(id);
    }
    let spare_sent = o.u32()? != 0;
    let spare = o.u32()?;
    let mut background_sent = o.u32()? != 0;
    let background = o.str()?;
    if background.is_none() {
        background_sent = false;
    }
    let n = o.u32()? as usize;
    if n > o.left() / 4 {
        return Err("can't take over the windows".into());
    }
    let mut effects = Vec::with_capacity(n);
    for _ in 0..n {
        effects.push(o.str()?.unwrap_or_default());
    }
    if let Some(r) = at::record(core, c) {
        r.images = images;
        r.spare_sent = spare_sent;
        r.spare = spare;
        r.background_sent = background_sent;
        r.background = background;
    }
    seams::with_cells(core, c, |cells, _| cells.palette = palette);
    at::effects_names(core, c, effects);
    // The Draw numbering, which a build before it didn't write.
    if o.left() != 0 {
        let (update, shown, native) = (o.u64()?, o.u64()?, o.u64()?);
        seams::with_cells(core, c, |cells, _| cells.set_numbering(update, shown, native));
    }
    // Pictures nobody waits for now, which a build before it didn't write.
    if o.left() != 0 {
        let n = o.u32()?;
        pictures_stale(core, c, n);
    }
    if o.failed() {
        return Err("can't take over the windows".into());
    }
    Ok(())
}

/// The window's part of the move (interfaces.md 4.2): each window client by number with its
/// drawing state. Restored after sessions, which has made each window client's terminal; the
/// cells are made here, before anything draws.
pub struct WindowPart;

impl HandoverPart for WindowPart {
    fn name(&self) -> &'static str {
        "window"
    }
    fn version(&self) -> u32 {
        1
    }
    fn oldest(&self) -> u32 {
        1
    }

    fn save(&mut self, core: &mut Core, w: &mut Writer) -> Result<(), String> {
        let windows: Vec<ClientId> = seams::clients(core)
            .into_iter()
            .filter(|&c| seams::has_cells(core, c))
            .collect();
        w.u32(windows.len() as u32);
        for c in windows {
            w.u32(c.0);
            save_window(core, w, c);
        }
        Ok(())
    }

    fn restore(&mut self, core: &mut Core, r: &mut Reader<'_>, version: u32) -> Result<(), String> {
        if handover::is_old(version) {
            return restore_old(core);
        }
        let fail = || "can't take over the windows".to_string();
        let n = r.u32()? as usize;
        if r.failed() || n > r.left() {
            return Err(fail());
        }
        for _ in 0..n {
            let c = ClientId(r.u32()?);
            if r.failed() || !seams::is_window(core, c) || seams::has_cells(core, c) {
                return Err(fail());
            }
            create_cells(core, c);
            let mut o = r.obj()?;
            restore_window(core, &mut o, c).map_err(|_| fail())?;
            if r.failed() {
                return Err(fail());
            }
        }
        Ok(())
    }
}

/// The bridge: each window's bytes after its record, kept by sessions
/// (tty_cells_part_restore_old).
fn restore_old(core: &mut Core) -> Result<(), String> {
    for c in seams::clients(core) {
        if !seams::is_window(core, c) {
            continue;
        }
        create_cells(core, c);
        let Some(data) = core.restore.handover.old_client(c.0).map(<[u8]>::to_vec) else {
            continue;
        };
        let mut r = Reader::new(&data);
        let mut o = r.obj().map_err(|_| "can't take over the clients".to_string())?;
        restore_window(core, &mut o, c).map_err(|_| "can't take over the clients".to_string())?;
    }
    Ok(())
}

// -------------------------------------------------------------------------- registration

/// A pane's program wrote an at-protocol message: the link's, if it is one.
fn pane_message(core: &mut Core, pane: PaneId, data: &[u8]) -> bool {
    core.pane(pane).is_some() && at::from_pane(core, pane, data)
}

/// The window link's listeners (window_register's event_listen calls).
fn listen(core: &mut Core, event: &ordos_sessions::events::Event) {
    use ordos_sessions::events::Event;
    match event {
        Event::ClientLost(c) => client_lost(core, *c),
        // Every client's drawing of this pass is sent: what wait-shown waits for.
        Event::Drawn => shown_sent(core),
        // A pane's program is replaced or gone: its spare-space request goes.
        Event::PaneReset(p) => {
            if core.pane(*p).is_some() {
                at::pane_reset(core, *p);
            }
        }
        // A client was drawn again: what it shows may have moved its spare space (ATT-37),
        // or be another tab, with another effect (ATT-43).
        Event::ClientRedrawn(c) => {
            if seams::exists(core, *c) {
                at::spare_update(core, *c);
                at::background_update(core, *c);
            }
        }
        // A tab's effect set by hand reaches the terminal (ATT-43).
        Event::OptionApplied { name } if name == at::AMBIENCE_EFFECT_OPTION => {
            at::background_all(core)
        }
        _ => {}
    }
}

/// The window link's registrations with the core (window_register), before it starts.
pub fn register(registry: &mut ordos_sessions::registry::Registry) -> Result<(), String> {
    use ordos_sessions::server::proto::MSG_WINDOW;
    registry.part(Box::new(WindowPart));
    registry.connections.push((MSG_WINDOW, MSG_WINDOW, message));
    registry.listen(Box::new(listen));
    registry.command("window", &crate::raise::RAISE)?;
    registry.command("window", &WAIT_SHOWN)?;
    registry.command("window", &PICTURE)?;
    registry.waiters.push(Box::new(ShownWaiter));
    registry.dialect = Some(at::dialect());
    registry
        .formats
        .push(("at_protocol_version", format_at_protocol_version));
    registry.pane_messages.push(pane_message);
    Ok(())
}

/// `#{at_protocol_version}`.
fn format_at_protocol_version(_core: &Core, _place: &ordos_sessions::format::Context) -> Option<String> {
    Some(at::format_version())
}

#[cfg(test)]
mod tests;
