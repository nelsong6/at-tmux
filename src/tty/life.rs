//! A client's terminal from open to close (tty.c's other half): describing it, starting and
//! stopping it, what it is asked at start (device attributes, XTVERSION, colours, its cell
//! size, its theme) and asked again, features and options as they change, its output sent and
//! dropped while it can't keep up, the window's offset when it is bigger than the terminal,
//! and its timers. Each is `fn(core, client, ...)` as S6 calls it.

use super::out::{T, UNKNOWN};
use super::{flags as tf, keys, term, timers, Tty};
use crate::draw::{mode, CursorStyle, TermCode};
use crate::ids::{ClientId, PaneId, TabId};
use crate::screen::grid::Cell;
use crate::server::client::flags as cf;
use crate::Core;
use std::time::Duration;

/// How long between repeats of the start requests (s).
pub const REQUEST_LIMIT: i64 = 30;

fn log_debug(text: &str) {
    ordos_platform::debug(text);
}

fn now_secs() -> i64 {
    std::time::SystemTime::now()
        .duration_since(std::time::UNIX_EPOCH)
        .map_or(0, |d| d.as_secs() as i64)
}

fn t(core: &mut Core, c: ClientId) -> Option<T<'_>> {
    T::new(core, c)
}

fn tty(core: &Core, c: ClientId) -> Option<&Tty> {
    core.clients.get(&c).map(|cl| &cl.tty)
}

fn tty_mut(core: &mut Core, c: ClientId) -> Option<&mut Tty> {
    core.clients.get_mut(&c).map(|cl| &mut cl.tty)
}

fn global_number(core: &Core, name: &str) -> i64 {
    crate::options::get_number(core, crate::options::Place::Server, name)
}

fn global_strings(core: &Core, name: &str) -> Vec<String> {
    let Some(item) = core.global_options.get_only(name) else {
        return Vec::new();
    };
    match &item.value {
        crate::options::Value::Array(items) => items
            .values()
            .filter_map(|v| match v {
                crate::options::Value::String(s) => Some(s.clone()),
                _ => None,
            })
            .collect(),
        crate::options::Value::String(s) => vec![s.clone()],
        _ => Vec::new(),
    }
}

fn user_keys(core: &Core) -> Vec<(u32, String)> {
    let Some(item) = core.global_options.get_only("user-keys") else {
        return Vec::new();
    };
    match &item.value {
        crate::options::Value::Array(items) => items
            .iter()
            .filter_map(|(i, v)| match v {
                crate::options::Value::String(s) => Some((*i, s.clone())),
                _ => None,
            })
            .collect(),
        _ => Vec::new(),
    }
}

/// A client's terminal before it is opened (tty_init): its state as Tty::new made it. Every
/// client's input rides its connection, so there is no descriptor to check.
pub fn init(core: &mut Core, c: ClientId) -> Result<(), String> {
    if let Some(cl) = core.clients.get_mut(&c) {
        let (sx, sy) = (cl.tty.sx, cl.tty.sy);
        let backend = cl.tty.backend.take();
        cl.tty = Tty::new(c);
        cl.tty.sx = sx;
        cl.tty.sy = sy;
        cl.tty.backend = backend;
    }
    Ok(())
}

/// Describes the terminal and starts it (tty_open): the window's built-in description, or
/// the client's from its TERM, capabilities and features.
pub fn open(core: &mut Core, c: ClientId) -> Result<(), String> {
    let cells = tty(core, c).is_some_and(|t| t.flags & tf::CELLS != 0);
    let term = if cells {
        Ok(term::Term::create_cells())
    } else {
        let features = global_strings(core, "terminal-features");
        let overrides = global_strings(core, "terminal-overrides");
        let cl = core.clients.get(&c).ok_or("no client")?;
        let caps: Vec<(String, String)> = cl
            .term_caps
            .iter()
            .map(|s| match s.split_once('=') {
                Some((n, v)) => (n.to_string(), v.to_string()),
                None => (s.clone(), String::new()),
            })
            .collect();
        let caps = if caps.is_empty() {
            term::read_list(&cl.term_name)?
        } else {
            caps
        };
        let colorterm = cl
            .environment
            .find("COLORTERM")
            .and_then(|e| e.value.clone());
        let opts = term::TermOptions {
            features: &features,
            overrides: &overrides,
            colorterm: colorterm.as_deref(),
        };
        let (name, client_name) = (cl.term_name.clone(), cl.name.clone());
        let mut feat = cl.term_features;
        let r = term::Term::create(&name, &caps, &mut feat, &opts, &client_name);
        if let Some(cl) = core.clients.get_mut(&c) {
            cl.term_features = feat;
        }
        r
    };
    let term = match term {
        Ok(term) => term,
        Err(cause) => {
            close(core, c);
            return Err(cause);
        }
    };
    let Some(t) = tty_mut(core, c) else {
        return Err("no client".to_string());
    };
    t.term = Some(term);
    t.flags |= tf::OPENED;
    t.flags &= !(tf::NOCURSOR | tf::FREEZE | tf::BLOCK | tf::TIMER);
    t.input.clear();
    t.output.clear();

    start_tty(core, c);
    if !cells {
        let keys = user_keys(core);
        if let Some(t) = tty_mut(core, c) {
            keys::build(t, &keys);
        }
    }
    Ok(())
}

/// The start timer ran out (tty_start_timer_callback): what wasn't answered won't be.
pub(super) fn start_timer(core: &mut Core, c: ClientId) {
    let Some(name) = core.clients.get(&c).map(|cl| cl.name.clone()) else {
        return;
    };
    log_debug(&format!("{}: start timer fired", name));
    if tty(core, c).is_some_and(|t| t.flags & (tf::HAVEDA | tf::HAVEDA2 | tf::HAVEXDA) == 0) {
        update_features(core, c);
    }
    if let Some(t) = tty_mut(core, c) {
        t.flags |= tf::ALL_REQUEST_FLAGS;
        t.flags &= !(tf::WAITBG | tf::WAITFG);
    }
    super::cell_size_known(core, c);
    ask_theme(core, c, true);
}

/// Asks the terminal its theme (CSI ? 996 n), alone and once its other answers are in, or
/// with force once the start timer has given up on them: over SSH to a Windows PC its answer
/// was lost with the seven bytes after it in the same burst (TMUX-258).
pub fn ask_theme(core: &mut Core, c: ClientId, force: bool) {
    let Some(tt) = tty(core, c) else {
        return;
    };
    let vt100 = tt
        .term
        .as_ref()
        .is_some_and(|t| t.flags & term::flags::VT100LIKE != 0);
    if tt.flags & tf::STARTED == 0 || tt.flags & tf::THEMEASKED != 0 || !vt100 {
        return;
    }
    if !force
        && (tt.flags & tf::ALL_REQUEST_FLAGS != tf::ALL_REQUEST_FLAGS
            || tt.flags & tf::WINSIZEQUERY != 0)
    {
        return;
    }
    if let Some(mut t) = t(core, c) {
        t.puts(b"\x1b[?996n");
    }
    if let Some(t) = tty_mut(core, c) {
        t.flags |= tf::THEMEASKED;
        super::exchanged(t);
    }
}

fn start_start_timer(core: &mut Core, c: ClientId) {
    if let Some(cl) = core.clients.get(&c) {
        log_debug(&format!("{}: start timer started", cl.name));
    }
    super::timer_del(core, c, timers::START);
    super::timer_add(
        core,
        c,
        timers::START,
        Duration::from_secs(super::QUERY_TIMEOUT),
    );
}

/// Starts the terminal (tty_start_tty): the alternate screen, keypad, cleared, mouse and
/// paste modes, the theme subscription, and on Windows its cell size asked first.
pub fn start_tty(core: &mut Core, c: ClientId) {
    let Some(cl) = core.clients.get_mut(&c) else {
        return;
    };
    cl.mouse.drag_flag = 0;
    cl.mouse.drag_update = None;
    cl.mouse.drag_release = None;

    if cl.tty.flags & tf::CELLS != 0 {
        // The core begins the terminal (draw_terminal_begin: started, its model invalidated),
        // then the window's backend starts on it (tty_cells_start).
        cl.tty.flags |= tf::STARTED;
        super::invalidate(core, c);
        super::draw(core, c, |be, dt| be.start(dt));
        return;
    }
    // Raw mode is the client's own (it reads its console); the server only writes.

    let Some(mut tt) = t(core, c) else {
        return;
    };
    // A terminal taken over by a move is on its alternate screen; Windows Terminal makes a new
    // one at its main screen's size, so leave first.
    if tt.flags() & tf::INHERITED != 0 {
        tt.putcode(TermCode::Rmcup);
        tt.tty().flags &= !tf::INHERITED;
    }
    tt.putcode(TermCode::Smcup);
    tt.putcode(TermCode::Smkx);
    tt.putcode(TermCode::Clear);
    {
        let t = tt.tty();
        if let Some(sizes) = t.line_sizes.as_mut() {
            *sizes = vec![-1; t.sy as usize];
        }
    }

    let name = tt.name();
    let utf8 = tt.client().flags & cf::CLIENT_UTF8 != 0;
    if super::acs::needed(tt.tty_ref().term.as_ref(), utf8) {
        log_debug(&format!("{}: using capabilities for ACS", name));
        tt.putcode(TermCode::Enacs);
    } else {
        log_debug(&format!("{}: using UTF-8 for ACS", name));
    }

    tt.putcode(TermCode::Cnorm);
    if tt.has(TermCode::Kmous) {
        tt.puts(b"\x1b[?1000l\x1b[?1002l\x1b[?1003l");
        tt.puts(b"\x1b[?1006l\x1b[?1005l");
    }
    if tt.has(TermCode::Enbp) {
        tt.putcode(TermCode::Enbp);
    }
    if tt.term_flags() & term::flags::VT100LIKE != 0 {
        // Theme changes subscribed now; the theme is asked once the rest is answered.
        tt.puts(b"\x1b[?2031h");
    }
    tt.tty().flags &= !tf::THEMEASKED;

    start_start_timer(core, c);

    if let Some(t) = tty_mut(core, c) {
        t.flags |= tf::STARTED;
    }
    super::invalidate(core, c);

    // On Windows a window sized before the cell size is known keeps tmux's default cell, and a
    // program that asked hears of no change: a new client sizes no window until its terminal
    // answers. Primary DA is asked after this, so its answer first means this one never comes.
    if cfg!(windows) {
        query_cell_size(core, c);
        if let Some(t) = tty_mut(core, c) {
            if t.flags & tf::WINSIZEQUERY != 0 && t.flags & tf::HAVEDA == 0 && t.xpixel == 0 {
                t.flags |= tf::CELLWAIT;
            }
        }
    }

    if tty(core, c).is_some_and(|t| t.ccolour != -1) {
        if let Some(mut tt) = t(core, c) {
            tt.force_cursor_colour(-1);
        }
    }
}

/// Asks what a terminal says of itself (tty_send_requests).
pub fn send_requests(core: &mut Core, c: ClientId) {
    let Some(tt) = tty(core, c) else {
        return;
    };
    if tt.flags & tf::STARTED == 0 || tt.flags & tf::CELLS != 0 {
        return;
    }
    let vt100 = tt
        .term
        .as_ref()
        .is_some_and(|t| t.flags & term::flags::VT100LIKE != 0);
    if vt100 {
        let f = tt.flags;
        if let Some(mut t) = t(core, c) {
            if f & tf::HAVEDA == 0 {
                t.puts(b"\x1b[c");
            }
            if f & tf::HAVEDA2 == 0 {
                t.puts(b"\x1b[>c");
            }
            if f & tf::HAVEXDA == 0 {
                t.puts(b"\x1b[>q");
            }
            t.puts(b"\x1b]10;?\x1b\\\x1b]11;?\x1b\\");
            t.tty().flags |= tf::WAITBG | tf::WAITFG;
        }
        if let Some(hello) = core.registry.dialect.as_ref().map(|d| d.hello) {
            hello(core, c);
        }
        if let Some(t) = tty_mut(core, c) {
            super::exchanged(t);
        }
    } else if let Some(t) = tty_mut(core, c) {
        t.flags |= tf::ALL_REQUEST_FLAGS;
    }
    if let Some(t) = tty_mut(core, c) {
        t.last_requests = now_secs();
    }
}

/// Asks the colours again, at most every REQUEST_LIMIT seconds unless forced
/// (tty_repeat_requests).
pub fn repeat_requests(core: &mut Core, c: ClientId, force: bool) {
    let Some(tt) = tty(core, c) else {
        return;
    };
    if tt.flags & tf::STARTED == 0 || tt.flags & tf::CELLS != 0 {
        return;
    }
    let now = now_secs();
    let n = now - tt.last_requests;
    let name = core
        .clients
        .get(&c)
        .map(|cl| cl.name.clone())
        .unwrap_or_default();
    if !force && n <= REQUEST_LIMIT {
        log_debug(&format!("{}: not repeating requests ({} seconds)", name, n));
        return;
    }
    log_debug(&format!(
        "{}: {}repeating requests ({} seconds)",
        name,
        if force { "(force) " } else { "" },
        n
    ));
    let vt100 = tt
        .term
        .as_ref()
        .is_some_and(|t| t.flags & term::flags::VT100LIKE != 0);
    if let Some(t) = tty_mut(core, c) {
        t.last_requests = now;
    }
    if vt100 {
        if let Some(mut t) = t(core, c) {
            t.puts(b"\x1b]10;?\x1b\\\x1b]11;?\x1b\\");
            t.tty().flags |= tf::WAITBG | tf::WAITFG;
            super::exchanged(t.tty());
        }
    }
    start_start_timer(core, c);
}

/// Asks the terminal its size in pixels, which the key reader divides into a cell's size; on
/// Windows the console reports none, so this is the only source (tty_query_cell_size).
pub fn query_cell_size(core: &mut Core, c: ClientId) {
    let Some(tt) = tty(core, c) else {
        return;
    };
    let vt100 = tt
        .term
        .as_ref()
        .is_some_and(|t| t.flags & term::flags::VT100LIKE != 0);
    if tt.flags & tf::STARTED != 0 && tt.flags & tf::WINSIZEQUERY == 0 && vt100 {
        if let Some(mut t) = t(core, c) {
            t.puts(b"\x1b[14t");
            t.tty().flags |= tf::WINSIZEQUERY;
            super::exchanged(t.tty());
        }
    }
}

/// The client's size changed (tty_resize). The client sends its size (MSG_TTY_RESIZE, the
/// identify), which S6 applies with set_size: there is no descriptor here to ask.
pub fn resize(core: &mut Core, c: ClientId) {}

/// Stops the terminal (tty_stop_tty): what start set undone, written straight out.
pub fn stop_tty(core: &mut Core, c: ClientId) {
    let Some(tt) = tty(core, c) else {
        return;
    };
    if tt.flags & tf::STARTED == 0 {
        return;
    }
    let cells = tt.flags & tf::CELLS != 0;
    if let Some(t) = tty_mut(core, c) {
        t.flags &= !tf::STARTED;
        t.flags &= !tf::BLOCK;
    }
    super::timer_del(core, c, timers::START);
    super::timer_del(core, c, timers::CLIPBOARD);
    super::timer_del(core, c, timers::BLOCK);

    if cells {
        // The model as it was while started: STARTED is off now, as the C's.
        super::draw(core, c, |be, dt| be.stop(dt));
        return;
    }

    // Whatever was queued goes first, then the stop, unbuffered (tty_raw).
    write_out(core, c);
    let Some(tt) = tty(core, c) else {
        return;
    };
    let Some(term) = tt.term.as_ref() else {
        return;
    };
    let utf8 = core
        .clients
        .get(&c)
        .is_some_and(|cl| cl.flags & cf::CLIENT_UTF8 != 0);
    let mut s: Vec<u8> = Vec::new();
    s.extend(term.string_ii(TermCode::Csr, 0, tt.sy as i32 - 1));
    if super::acs::needed(Some(term), utf8) {
        s.extend(term.string(TermCode::Rmacs).bytes());
    }
    s.extend(term.string(TermCode::Sgr0).bytes());
    s.extend(term.string(TermCode::Rmkx).bytes());
    s.extend(term.string(TermCode::Clear).bytes());
    if tt.cstyle != CursorStyle::Default {
        if term.has(TermCode::Se) {
            s.extend(term.string(TermCode::Se).bytes());
        } else if term.has(TermCode::Ss) {
            s.extend(term.string_i(TermCode::Ss, 0));
        }
    }
    if tt.ccolour != -1 {
        s.extend(term.string(TermCode::Cr).bytes());
    }
    s.extend(term.string(TermCode::Cnorm).bytes());
    if term.has(TermCode::Kmous) {
        s.extend(b"\x1b[?1000l\x1b[?1002l\x1b[?1003l");
        s.extend(b"\x1b[?1006l\x1b[?1005l");
    }
    if term.has(TermCode::Dsbp) {
        s.extend(term.string(TermCode::Dsbp).bytes());
    }
    let vt100 = term.flags & term::flags::VT100LIKE != 0;
    if vt100 {
        s.extend(b"\x1b[?7727l");
    }
    s.extend(term.string(TermCode::Dsfcs).bytes());
    s.extend(term.string(TermCode::Dseks).bytes());
    if super::use_margin(tt) {
        s.extend(term.string(TermCode::Dsmg).bytes());
    }
    s.extend(term.string(TermCode::Rmcup).bytes());
    if vt100 {
        s.extend(b"\x1b[?2031l");
    }
    if let Some(t) = tty_mut(core, c) {
        t.flags &= !tf::EXTKEYS;
    }
    raw(core, c, &s);
}

/// Closes the terminal (tty_close): stopped, its description and keys freed, the dialect told.
pub fn close(core: &mut Core, c: ClientId) {
    super::timer_del(core, c, timers::KEY);
    stop_tty(core, c);
    if tty(core, c).is_some_and(|t| t.flags & tf::OPENED != 0) {
        if let Some(t) = tty_mut(core, c) {
            t.input.clear();
            t.output.clear();
            t.term = None;
            keys::free(t);
            t.flags &= !tf::OPENED;
        }
        if let Some(reset) = core.registry.dialect.as_ref().map(|d| d.reset) {
            reset(core, c);
        }
    }
}

/// Frees it (tty_free): closed, its backend dropped.
pub fn free(core: &mut Core, c: ClientId) {
    close(core, c);
    if let Some(t) = tty_mut(core, c) {
        t.backend = None;
        t.line_sizes = None;
    }
}

/// Asks for extended keys once, or ends them: the terminal keeps a stack of the kitty
/// protocol's modes, so a repeat isn't harmless (tty_update_extended_keys).
pub fn update_extended_keys(core: &mut Core, c: ClientId) {
    let Some(tt) = tty(core, c) else {
        return;
    };
    if tt.flags & tf::STARTED == 0 {
        return;
    }
    let on = global_number(core, "extended-keys") != 0;
    let Some(mut t) = t(core, c) else {
        return;
    };
    if on {
        if t.flags() & tf::EXTKEYS == 0 && t.has(TermCode::Eneks) {
            let s = t
                .tty_ref()
                .term
                .as_ref()
                .map(|x| x.string(TermCode::Eneks).as_bytes().to_vec());
            t.puts(&s.unwrap_or_default());
            t.tty().flags |= tf::EXTKEYS;
        }
    } else if t.flags() & tf::EXTKEYS != 0 {
        let s = t
            .tty_ref()
            .term
            .as_ref()
            .map(|x| x.string(TermCode::Dseks).as_bytes().to_vec());
        t.puts(&s.unwrap_or_default());
        t.tty().flags &= !tf::EXTKEYS;
    }
}

/// Describes an open terminal again after terminal-features or terminal-overrides change;
/// what it said of itself stays in the client's features (tty_update_term).
pub fn update_term(core: &mut Core, c: ClientId) {
    let features = global_strings(core, "terminal-features");
    let overrides = global_strings(core, "terminal-overrides");
    let Some(cl) = core.clients.get(&c) else {
        return;
    };
    if cl.tty.flags & tf::CELLS != 0 {
        return;
    }
    let caps: Vec<(String, String)> = cl
        .term_caps
        .iter()
        .map(|s| match s.split_once('=') {
            Some((n, v)) => (n.to_string(), v.to_string()),
            None => (s.clone(), String::new()),
        })
        .collect();
    let caps = if caps.is_empty() {
        term::read_list(&cl.term_name).unwrap_or_default()
    } else {
        caps
    };
    let colorterm = cl
        .environment
        .find("COLORTERM")
        .and_then(|e| e.value.clone());
    let opts = term::TermOptions {
        features: &features,
        overrides: &overrides,
        colorterm: colorterm.as_deref(),
    };
    let (name, client_name) = (cl.term_name.clone(), cl.name.clone());
    let mut feat = cl.term_features;
    let new = match term::Term::create(&name, &caps, &mut feat, &opts, &client_name) {
        Ok(t) => t,
        Err(cause) => {
            log_debug(&format!("{}: {}", client_name, cause));
            return;
        }
    };
    if let Some(cl) = core.clients.get_mut(&c) {
        cl.term_features = feat;
    }

    let old_ext = tty(core, c).and_then(|t| t.term.as_ref()).map(|o| {
        (
            o.string(TermCode::Eneks).to_string(),
            o.string(TermCode::Dseks).as_bytes().to_vec(),
        )
    });
    if let Some((old_en, old_ds)) = old_ext {
        let ext = tty(core, c).is_some_and(|t| t.flags & tf::EXTKEYS != 0);
        if ext && old_en != new.string(TermCode::Eneks) {
            if let Some(mut t) = t(core, c) {
                t.puts(&old_ds);
                t.tty().flags &= !tf::EXTKEYS;
            }
        }
    }
    let keys_list = user_keys(core);
    if let Some(t) = tty_mut(core, c) {
        t.term = Some(new);
        keys::build(t, &keys_list);
    }
    if tty(core, c).is_some_and(|t| t.flags & tf::STARTED != 0) {
        update_features(core, c);
    }
}

/// Applies the client's features to its terminal and what follows: margins, extended keys,
/// focus events, the private mode 7727, a redraw (tty_update_features).
pub fn update_features(core: &mut Core, c: ClientId) {
    let Some(feat) = core.clients.get(&c).map(|cl| cl.term_features) else {
        return;
    };
    let overrides = global_strings(core, "terminal-overrides");
    if let Some(term) = tty_mut(core, c).and_then(|t| t.term.as_mut()) {
        if super::features::apply(term, feat) {
            term.apply_overrides(&overrides);
        }
    }
    if let Some(mut t) = t(core, c) {
        if t.use_margin() {
            t.putcode(TermCode::Enmg);
        }
    }
    update_extended_keys(core, c);
    let focus = global_number(core, "focus-events") != 0;
    if let Some(mut t) = t(core, c) {
        if focus {
            let s = t
                .tty_ref()
                .term
                .as_ref()
                .map(|x| x.string(TermCode::Enfcs).as_bytes().to_vec());
            t.puts(&s.unwrap_or_default());
        }
        if t.term_flags() & term::flags::VT100LIKE != 0 {
            t.puts(b"\x1b[?7727h");
        }
    }
    // Features may have changed since attach's first draw (DA replies).
    crate::server::fns::redraw_client(core, c);
    super::invalidate(core, c);
}

/// Writes straight to the terminal, past the output buffer (tty_raw): a stop, a lock.
pub fn raw(core: &mut Core, c: ClientId, s: &[u8]) {
    if s.is_empty() {
        return;
    }
    if let Some(cl) = core.clients.get_mut(&c) {
        cl.send(crate::server::proto::MSG_TTY_OUTPUT, s);
    }
}

/// What the terminal sent (S6's MSG_TTY_INPUT): kept and read as keys and replies
/// (tty_read_callback).
pub fn input(core: &mut Core, c: ClientId, bytes: &[u8]) {
    let Some(cl) = core.clients.get_mut(&c) else {
        return;
    };
    if cl.flags & cf::CLIENT_DEAD != 0 {
        return;
    }
    let had = cl.tty.input.len();
    cl.tty.input.extend_from_slice(bytes);
    log_debug(&format!(
        "{}: read {} bytes (already {})",
        cl.name,
        bytes.len(),
        had
    ));
    while keys::next(core, c) {}
}

/// The bytes waiting for one client, sent (tty_write_callback): a redraw's bytes counted down,
/// else a block if the connection can't keep up. S6's loop calls it after each pass.
pub fn write_out(core: &mut Core, c: ClientId) {
    let Some(cl) = core.clients.get_mut(&c) else {
        return;
    };
    if cl.tty.output.is_empty() {
        return;
    }
    let data = std::mem::take(&mut cl.tty.output);
    let size = data.len();
    let sent = cl.send(crate::server::proto::MSG_TTY_OUTPUT, &data);
    let name = cl.name.clone();
    if !sent {
        return;
    }
    super::seams::taps_sent(core, c, &data);
    log_debug(&format!("{}: wrote {} bytes (of {})", name, size, size));

    let Some(cl) = core.clients.get_mut(&c) else {
        return;
    };
    if cl.redraw > 0 {
        cl.redraw = cl.redraw.saturating_sub(size);
        log_debug(&format!(
            "{}: waiting for redraw, {} bytes left",
            name, cl.redraw
        ));
    } else {
        block_maybe(core, c);
    }
}

/// Every client's waiting bytes sent (the write events of every terminal).
pub fn write_all(core: &mut Core) {
    let ids: Vec<ClientId> = core.clients.keys().copied().collect();
    for c in ids {
        write_out(core, c);
    }
}

/// Starts a block if what hasn't gone is more than the terminal can catch up with
/// (tty_block_maybe): it is dropped, and drawn again whole after BLOCK_INTERVAL.
fn block_maybe(core: &mut Core, c: ClientId) -> bool {
    let size = super::seams::connection_queued(core, c);
    let Some(t) = tty_mut(core, c) else {
        return false;
    };
    if size == 0 {
        t.flags &= !tf::NOBLOCK;
    } else if t.flags & tf::NOBLOCK != 0 {
        return false;
    }
    if size < 1 + (t.sx as usize * t.sy as usize) * 8 {
        return false;
    }
    if t.flags & tf::BLOCK != 0 {
        return true;
    }
    t.flags |= tf::BLOCK;
    let name = core
        .clients
        .get(&c)
        .map(|cl| cl.name.clone())
        .unwrap_or_default();
    log_debug(&format!("{}: can't keep up, {} discarded", name, size));
    super::seams::taps_discarded(core, c, size);
    if let Some(t) = tty_mut(core, c) {
        t.client_discarded += size;
        t.discarded = 0;
    }
    super::timer_add(
        core,
        c,
        timers::BLOCK,
        Duration::from_micros(super::BLOCK_INTERVAL as u64),
    );
    true
}

/// The block timer (tty_timer_callback): the client is drawn again whole; the block ends once
/// little enough was dropped meanwhile.
pub(super) fn block_timer(core: &mut Core, c: ClientId) {
    let Some(cl) = core.clients.get_mut(&c) else {
        return;
    };
    let discarded = cl.tty.discarded;
    log_debug(&format!("{}: {} discarded", cl.name, discarded));
    cl.flags |= cf::CLIENT_ALLREDRAWFLAGS;
    cl.tty.client_discarded += discarded;
    let stop = 1 + (cl.tty.sx as usize * cl.tty.sy as usize) / 8;
    super::seams::taps_discarded(core, c, discarded);
    let Some(t) = tty_mut(core, c) else {
        return;
    };
    if discarded < stop {
        t.flags &= !tf::BLOCK;
        super::invalidate(core, c);
        return;
    }
    t.discarded = 0;
    super::timer_add(
        core,
        c,
        timers::BLOCK,
        Duration::from_micros(super::BLOCK_INTERVAL as u64),
    );
}

/// The clipboard query's wait ran out (tty_clipboard_query_callback).
pub(super) fn clipboard_timer(core: &mut Core, c: ClientId) {
    if let Some(t) = tty_mut(core, c) {
        t.flags &= !tf::OSC52QUERY;
    }
}

/// Asks the terminal its clipboard, the answer kept as a paste buffer (tty_clipboard_query).
pub fn clipboard_query(core: &mut Core, c: ClientId) {
    let Some(f) = tty(core, c).map(|t| t.flags) else {
        return;
    };
    if f & tf::STARTED != 0 && f & tf::OSC52QUERY == 0 {
        if let Some(mut t) = t(core, c) {
            t.putcode_ss(TermCode::Ms, "", "?");
            t.tty().flags |= tf::OSC52QUERY;
            super::exchanged(t.tty());
        }
        super::timer_add(
            core,
            c,
            timers::CLIPBOARD,
            Duration::from_secs(super::QUERY_TIMEOUT),
        );
    }
}

// The window's offset in a terminal smaller than it.

/// Whether the client's tab is bigger than its terminal (tty_window_bigger).
pub fn window_bigger(core: &Core, c: ClientId) -> bool {
    let Some(cl) = core.clients.get(&c) else {
        return false;
    };
    let Some(w) = cl
        .session
        .and_then(|s| crate::server::seams::session_current_tab(core, s))
        .and_then(|w| core.tab(w))
    else {
        return false;
    };
    let lines = super::seams::status_line_size(core, c);
    cl.tty.sx < w.sx || cl.tty.sy.wrapping_sub(lines) < w.sy
}

/// The offset and size the window is drawn at, and whether it is bigger (tty_window_offset).
pub fn window_offset(core: &Core, c: ClientId) -> (bool, u32, u32, u32, u32) {
    match tty(core, c) {
        Some(t) => (t.oflag, t.oox, t.ooy, t.osx, t.osy),
        None => (false, 0, 0, 0, 0),
    }
}

/// Works the offset out (tty_window_offset1): panned where the client panned, else around the
/// active pane's cursor.
fn window_offset1(core: &mut Core, c: ClientId) -> Option<(bool, u32, u32, u32, u32)> {
    let session = core.clients.get(&c)?.session?;
    let wid: TabId = crate::server::seams::session_current_tab(core, session)?;
    let (wsx, wsy) = core.tab(wid).map(|w| (w.sx, w.sy))?;
    let lines = super::seams::status_line_size(core, c);
    let wp = crate::server::client::get_pane(core, c);
    let t = tty(core, c)?;

    if t.sx >= wsx && t.sy.wrapping_sub(lines) >= wsy {
        tty_mut(core, c)?.pan_tab = None;
        return Some((false, 0, 0, wsx, wsy));
    }
    let sx = t.sx;
    let sy = t.sy.wrapping_sub(lines);

    if t.pan_tab == Some(wid) {
        let t = tty_mut(core, c)?;
        if sx >= wsx {
            t.pan_ox = 0;
        } else if t.pan_ox + sx > wsx {
            t.pan_ox = wsx - sx;
        }
        if sy >= wsy {
            t.pan_oy = 0;
        } else if t.pan_oy + sy > wsy {
            t.pan_oy = wsy - sy;
        }
        return Some((true, t.pan_ox, t.pan_oy, sx, sy));
    }

    let cursor = wp.and_then(|p| {
        let pane = core.pane(p)?;
        let s = super::cmd::Src::Pane(p).get(core)?;
        Some((
            s.mode as i32 & mode::CURSOR != 0,
            pane.xoff + s.cx,
            pane.yoff + s.cy,
        ))
    });
    let (ox, oy) = match cursor {
        Some((true, cx, cy)) => {
            let ox = if cx < sx {
                0
            } else if cx > wsx.wrapping_sub(sx) {
                wsx.wrapping_sub(sx)
            } else {
                cx - sx / 2
            };
            let oy = if cy < sy {
                0
            } else if cy > wsy.wrapping_sub(sy) {
                wsy.wrapping_sub(sy)
            } else {
                cy - sy / 2
            };
            (ox, oy)
        }
        _ => (0, 0),
    };
    tty_mut(core, c)?.pan_tab = None;
    Some((true, ox, oy, sx, sy))
}

/// Keeps a client's window offset, redrawing it when it changes (tty_update_client_offset).
pub fn update_client_offset(core: &mut Core, c: ClientId) {
    if core
        .clients
        .get(&c)
        .is_none_or(|cl| cl.flags & cf::CLIENT_TERMINAL == 0)
    {
        return;
    }
    let Some((oflag, ox, oy, sx, sy)) = window_offset1(core, c) else {
        return;
    };
    let Some(cl) = core.clients.get_mut(&c) else {
        return;
    };
    let t = &mut cl.tty;
    t.oflag = oflag;
    if ox == t.oox && oy == t.ooy && sx == t.osx && sy == t.osy {
        return;
    }
    log_debug(&format!(
        "tty_update_client_offset: {} offset has changed ({},{} {}x{} -> {},{} {}x{})",
        cl.name, t.oox, t.ooy, t.osx, t.osy, ox, oy, sx, sy
    ));
    t.oox = ox;
    t.ooy = oy;
    t.osx = sx;
    t.osy = sy;
    cl.flags |= cf::CLIENT_REDRAWWINDOW | cf::CLIENT_REDRAWSTATUS;
}

/// Every client showing a tab keeps its offset (tty_update_window_offset).
pub fn update_window_offset(core: &mut Core, w: TabId) {
    let ids: Vec<ClientId> = core
        .clients
        .iter()
        .filter(|(_, cl)| {
            cl.session
                .and_then(|s| crate::server::seams::session_current_tab(core, s))
                == Some(w)
        })
        .map(|(id, _)| *id)
        .collect();
    for c in ids {
        update_client_offset(core, c);
    }
}

// A pane's default colours.

/// A pane's default colours (tty_default_colours): its tab-style, or tab-active-style while it
/// is its tab's active pane, worked out again after a style change.
pub fn default_colours(core: &mut Core, wp: PaneId) -> Cell {
    let mut gc = crate::screen::grid::DEFAULT_CELL;
    let Some(p) = core.pane(wp) else {
        return gc;
    };
    if p.flags & crate::objects::pane::PANE_STYLECHANGED != 0 {
        log_debug(&format!("{}: style changed", wp));
        let (normal, active) = super::seams::pane_styles(core, wp);
        if let Some(p) = core.panes.get_mut(&wp) {
            p.flags &= !crate::objects::pane::PANE_STYLECHANGED;
            p.cached_cell = normal;
            p.cached_active_cell = active;
        }
    }
    let Some(p) = core.pane(wp) else {
        return gc;
    };
    let active = core.tab(p.tab).and_then(|w| w.active) == Some(wp);
    if gc.fg == 8 {
        gc.fg = if active && p.cached_active_cell.fg != 8 {
            p.cached_active_cell.fg
        } else {
            p.cached_cell.fg
        };
    }
    if gc.bg == 8 {
        gc.bg = if active && p.cached_active_cell.bg != 8 {
            p.cached_active_cell.bg
        } else {
            p.cached_cell.bg
        };
    }
    gc
}

/// default_colours read without keeping the worked-out styles: what a reader holding only
/// &Core gets (a format's #{pane_fg}, the parser's default colour).
pub fn default_colours_now(core: &Core, wp: PaneId) -> Cell {
    let mut gc = crate::screen::grid::DEFAULT_CELL;
    let Some(p) = core.pane(wp) else {
        return gc;
    };
    let (normal, active_cell) = if p.flags & crate::objects::pane::PANE_STYLECHANGED != 0 {
        super::seams::pane_styles(core, wp)
    } else {
        (p.cached_cell, p.cached_active_cell)
    };
    let active = core.tab(p.tab).and_then(|w| w.active) == Some(wp);
    if gc.fg == 8 {
        gc.fg = if active && active_cell.fg != 8 {
            active_cell.fg
        } else {
            normal.fg
        };
    }
    if gc.bg == 8 {
        gc.bg = if active && active_cell.bg != 8 {
            active_cell.bg
        } else {
            normal.bg
        };
    }
    gc
}

/// Works a pane's colours out again after an option a format reads changed: whether they
/// differ from what it was drawn with (tty_window_pane_styles_changed).
pub fn window_pane_styles_changed(core: &mut Core, wp: PaneId) -> bool {
    let Some(p) = core.pane(wp) else {
        return false;
    };
    let place = crate::options::Place::Pane(wp);
    if !crate::options::is_format(core, place, "tab-style")
        && !crate::options::is_format(core, place, "tab-active-style")
    {
        return false;
    }
    if p.flags & crate::objects::pane::PANE_STYLECHANGED != 0 {
        return true;
    }
    let (normal, active) = super::seams::pane_styles(core, wp);
    let Some(p) = core.panes.get_mut(&wp) else {
        return false;
    };
    if normal == p.cached_cell && active == p.cached_active_cell {
        return false;
    }
    p.cached_cell = normal;
    p.cached_active_cell = active;
    true
}

/// The cursor and mode of a screen, as S6's redraw hands them (tty_update_mode with its
/// screen).
pub fn update_mode(core: &mut Core, c: ClientId, m: i32, s: Option<&crate::screen::Screen>) {
    let cursor = s.map(super::out::ScreenCursor::of);
    if let Some(mut t) = t(core, c) {
        t.update_mode(m, cursor.as_ref());
    }
}

/// The cursor to x,y (tty_cursor).
pub fn cursor(core: &mut Core, c: ClientId, x: u32, y: u32) {
    if let Some(mut t) = t(core, c) {
        t.cursor(x, y);
    }
}

pub fn region_off(core: &mut Core, c: ClientId) {
    if let Some(mut t) = t(core, c) {
        t.region_off();
    }
}

pub fn margin_off(core: &mut Core, c: ClientId) {
    if let Some(mut t) = t(core, c) {
        t.margin_off();
    }
}

pub fn reset(core: &mut Core, c: ClientId) {
    if let Some(mut t) = t(core, c) {
        t.reset();
    }
}

pub fn sync_start(core: &mut Core, c: ClientId) {
    if let Some(mut t) = t(core, c) {
        t.sync_start();
    }
}

pub fn sync_end(core: &mut Core, c: ClientId) {
    if let Some(mut t) = t(core, c) {
        t.sync_end();
    }
}

pub fn set_title(core: &mut Core, c: ClientId, title: &str) {
    if let Some(mut t) = t(core, c) {
        t.set_title(title);
    }
}

pub fn set_path(core: &mut Core, c: ClientId, path: &str) {
    if let Some(mut t) = t(core, c) {
        t.set_path(path);
    }
}

pub fn set_selection(core: &mut Core, c: ClientId, flags: &str, data: &[u8]) {
    if let Some(mut t) = t(core, c) {
        t.set_selection(flags, data);
    }
}

/// How much output hasn't gone to the terminal (EVBUFFER_LENGTH(tty->out)).
pub fn output_left(core: &Core, c: ClientId) -> usize {
    tty(core, c).map_or(0, |t| t.output.len()) + super::seams::connection_queued(core, c)
}

/// The cursor's position in the model, and UNKNOWN for none.
pub fn cursor_known(core: &Core, c: ClientId) -> Option<(u32, u32)> {
    tty(core, c)
        .filter(|t| t.cx != UNKNOWN && t.cy != UNKNOWN)
        .map(|t| (t.cx, t.cy))
}

/// The terminal's features as -T names them, for a client's identify (tty_add_features).
pub fn features_from_names(names: &[String]) -> i32 {
    let mut feat = 0;
    for n in names {
        super::features::add(&mut feat, n, ",");
    }
    feat
}

// What S6's redraw, lock and window answer ask of the terminal.

/// Locks the terminal before the lock command runs (server_lock_client's tty part): stopped,
/// then the alternate screen, cleared, its scrollback too.
pub fn lock_screen(core: &mut Core, c: ClientId) {
    stop_tty(core, c);
    let Some(term) = tty(core, c).and_then(|t| t.term.as_ref()) else {
        return;
    };
    let mut s = Vec::new();
    s.extend(term.string(TermCode::Smcup).bytes());
    s.extend(term.string(TermCode::Clear).bytes());
    s.extend(term.string(TermCode::E3).bytes());
    raw(core, c, &s);
}

/// TTY_BLOCK taken off for a reset and whether it was on (server_client_reset_state).
pub fn take_block(core: &mut Core, c: ClientId) -> bool {
    let Some(t) = tty_mut(core, c) else {
        return false;
    };
    let was = t.flags & tf::BLOCK != 0;
    t.flags &= !tf::BLOCK;
    was
}

/// TTY_BLOCK given back after the reset.
pub fn restore_block(core: &mut Core, c: ClientId, block: bool) {
    if let Some(t) = tty_mut(core, c) {
        if block {
            t.flags |= tf::BLOCK;
        }
    }
}

/// A redraw starts (server_client_check_redraw): not blocked or frozen, no cursor; the flags
/// to put back.
pub fn begin_redraw(core: &mut Core, c: ClientId) -> u32 {
    let Some(t) = tty_mut(core, c) else {
        return 0;
    };
    let saved = t.flags & (tf::BLOCK | tf::FREEZE | tf::NOCURSOR);
    t.flags = (t.flags & !(tf::BLOCK | tf::FREEZE)) | tf::NOCURSOR;
    saved as u32
}

/// The redraw ends: the cursor as it was, the mode set again, the flags put back.
pub fn end_redraw(core: &mut Core, c: ClientId, saved: u32) {
    let saved = saved as i32;
    let Some(t) = tty_mut(core, c) else {
        return;
    };
    t.flags = (t.flags & !tf::NOCURSOR) | (saved & tf::NOCURSOR);
    let m = t.mode;
    update_mode(core, c, m, None);
    if let Some(t) = tty_mut(core, c) {
        t.flags = (t.flags & !(tf::BLOCK | tf::FREEZE | tf::NOCURSOR)) | saved;
    }
}

/// A window answered the clipboard query: a paste buffer, and the query over
/// (client_clipboard_answer's tty part).
pub fn clipboard_answered(core: &mut Core, c: ClientId, data: &[u8]) {
    if tty(core, c).is_some_and(|t| t.flags & tf::OSC52QUERY != 0) {
        crate::objects::paste::add(core, None, data.to_vec());
        super::timer_del(core, c, timers::CLIPBOARD);
        if let Some(t) = tty_mut(core, c) {
            t.flags &= !tf::OSC52QUERY;
        }
    }
}
