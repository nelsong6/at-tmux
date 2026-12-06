//! at-protocol to a client's terminal (tty-at.c, ATT-7): the language the server speaks to an
//! at-terminal, in band. The server says hello with its opening requests; a terminal that
//! speaks it answers with its own hello, and when the versions are the same the server sends
//! it each virtual image once, by ID, and draws a placeholder run as a placement of the
//! picture's cells instead of sixel. Any other client, and one whose version differs, keeps
//! getting sixel. A window (cells) gets the same messages as its own (cells.rs).
//!
//! The versions are the commits each side's build pinned, so neither can tell which is newer;
//! on a mismatch the server says so to that client. No move from here (interfaces.md 4.9): the
//! window and the sessions process come from one build, and a move is at-update's one hand-off.

use ordos_sessions::draw::{DialectReply, DrawPicture, TerminalDialect};
use ordos_sessions::ids::*;
use ordos_sessions::Core;

use crate::protocol::{self, Decoded, Msg};
use crate::seams;

/// The tab option holding a window's ambience effect (ATT-43).
pub const AMBIENCE_EFFECT_OPTION: &str = "@ambience-effect";

/// What the link knows of a client's terminal (struct tty_at_client), kept in the client's
/// parts: the version its hello said, whether it is this build's, the pictures sent to it by
/// ID, the spare-space row last sent, the effects it draws and the background last sent.
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct AtClient {
    pub version: String,
    pub speaks: bool,
    pub images: Vec<u32>,
    pub spare: u32,
    pub spare_sent: bool,
    pub effects: Vec<String>,
    pub background: Option<String>,
    pub background_sent: bool,
}

/// `#{at_protocol_version}`: the version this build speaks.
pub fn format_version() -> String {
    protocol::version().to_string()
}

/// The link's record of a client's terminal, if it has one (tty_at_find).
pub fn find(core: &Core, c: ClientId) -> Option<&AtClient> {
    core.clients.get(&c)?.parts.get::<AtClient>()
}

/// The link's record of a client's terminal, made empty the first time (tty_at_record).
pub fn record(core: &mut Core, c: ClientId) -> Option<&mut AtClient> {
    Some(core.clients.get_mut(&c)?.parts.entry::<AtClient>())
}

/// A client has gone: its record goes with it (tty_at_forget).
pub fn forget(core: &mut Core, c: ClientId) {
    if let Some(cl) = core.clients.get_mut(&c) {
        cl.parts.remove::<AtClient>();
    }
}

/// Whether a client's terminal takes pictures by ID (the dialect's question): one that said
/// this build's hello, or a window whose cells have started (tty_cells_start sets at_speaks as
/// the core starts its terminal, and a reset stops both).
pub fn speaks(core: &Core, c: ClientId) -> bool {
    if find(core, c).is_some_and(|r| r.speaks) {
        return true;
    }
    seams::is_window(core, c)
        && core
            .clients
            .get(&c)
            .is_some_and(|cl| cl.tty.flags & ordos_sessions::tty::flags::STARTED != 0)
}

/// Send a message whole or not at all (tty_at_send, TMUX-240). While the client can't keep
/// up, the core discards what it would write and later redraws, which places every image
/// again; a message discarded then is not sent, so a picture is never thought delivered when
/// it didn't go. A window gets the message as a plain message of its own.
fn send(core: &mut Core, c: ClientId, msg: &Msg) -> Result<(), ()> {
    if seams::terminal_blocked(core, c) {
        ordos_sessions::log_debug!(
            "{}: not sending {} while blocked",
            seams::name(core, c),
            msg.kind().name()
        );
        return Err(());
    }
    if let Some(r) = seams::with_cells(core, c, |cells, dt| cells.at(dt, msg)) {
        return r;
    }
    let Some(out) = protocol::encode(msg) else {
        ordos_sessions::log_debug!("{}: can't encode {}", seams::name(core, c), msg.kind().name());
        return Err(());
    };
    seams::write_whole(core, c, &out);
    Ok(())
}

/// Say hello to the terminal (tty_at_hello).
pub fn hello(core: &mut Core, c: ClientId) {
    let _ = send(core, c, &Msg::Hello(protocol::version().to_string()));
}

/// The terminal answered hello with its version (tty_at_answered).
fn answered(core: &mut Core, c: ClientId, version: &str) {
    let name = seams::name(core, c);
    let Some(r) = record(core, c) else { return };
    r.version = version.chars().take(protocol::VERSION_MAX).collect();
    r.spare_sent = false;
    // Its background is sent again; the effects it draws are kept: the terminal sends them
    // when it likes, and a new list replaces them.
    r.background_sent = false;
    r.images.clear();
    // An empty version names no build: two that say none are not the same.
    if !version.is_empty() && version == protocol::version() {
        ordos_sessions::log_debug!("{name}: at-protocol {version}, the same as this build");
        r.speaks = true;
        seams::redraw(core, c);
        return;
    }
    r.speaks = false;
    let mine = protocol::version();
    ordos_sessions::log_debug!("{name}: at-protocol {version}, this build {mine}");
    let text = format!(
        "The terminal speaks at-protocol {} and this server {}: avatars go as sixel until both \
         are built from the same at-protocol",
        first_bytes(version, 12),
        first_bytes(mine, 12)
    );
    seams::status_message(core, c, &text);
}

/// The first n bytes of a string, as %.12s prints it (whole characters only).
fn first_bytes(s: &str, n: usize) -> &str {
    let mut end = n.min(s.len());
    while !s.is_char_boundary(end) {
        end -= 1;
    }
    &s[..end]
}

/// Send a virtual image to the terminal, once; Ok once it has gone (tty_at_store).
fn store(core: &mut Core, c: ClientId, pic: &DrawPicture) -> Result<(), ()> {
    if find(core, c).is_some_and(|r| r.images.contains(&pic.at_id)) {
        return Ok(());
    }
    let msg = Msg::ImageStore(protocol::ImageStore {
        id: pic.at_id,
        width: pic.width,
        height: pic.height,
        cols: pic.cols,
        rows: pic.rows,
        format: if pic.bpp == 4 {
            protocol::Pixels::Rgba
        } else {
            protocol::Pixels::Rgb
        },
        pixels: pic.pixels.clone(),
    });
    send(core, c, &msg)?;
    if let Some(r) = record(core, c) {
        r.images.push(pic.at_id);
    }
    ordos_sessions::log_debug!(
        "{}: sent image {} as {} ({}x{}, {}x{} cells)",
        seams::name(core, c),
        pic.id,
        pic.at_id,
        pic.width,
        pic.height,
        pic.cols,
        pic.rows
    );
    Ok(())
}

/// Show cells sc,sr of a virtual image's grid, nx by ny, at x,y on the terminal
/// (tty_at_place).
#[allow(clippy::too_many_arguments)]
pub fn place(
    core: &mut Core,
    c: ClientId,
    pic: &DrawPicture,
    x: u32,
    y: u32,
    sc: u32,
    sr: u32,
    nx: u32,
    ny: u32,
) {
    if store(core, c, pic).is_err() {
        return;
    }
    let msg = Msg::ImagePlace(protocol::ImagePlace {
        id: pic.at_id,
        col: x,
        row: y,
        src_col: sc,
        src_row: sr,
        cols: nx,
        rows: ny,
    });
    let _ = send(core, c, &msg);
}

/// A virtual image is going: every terminal that has it forgets it (tty_at_drop). The
/// terminals are the link's records, so one that never was sent anything has none to forget.
pub fn drop(core: &mut Core, at_id: u32) {
    for c in seams::clients(core) {
        // A started window speaks it too (tty_cells_start set at_speaks).
        if !seams::terminal_open(core, c) || !speaks(core, c) {
            continue;
        }
        let Some(r) = record(core, c) else { continue };
        let Some(i) = r.images.iter().position(|&id| id == at_id) else {
            continue;
        };
        r.images.remove(i);
        let _ = send(core, c, &Msg::ImageDrop(at_id));
    }
}

/// The terminal is gone: nothing it was sent is known any more (tty_at_reset). Not made
/// here: a client that has gone has had its record taken.
pub fn reset(core: &mut Core, c: ClientId) {
    let Some(r) = core.clients.get_mut(&c).and_then(|cl| cl.parts.get_mut::<AtClient>()) else {
        return;
    };
    r.images.clear();
    r.speaks = false;
    r.version.clear();
    r.spare_sent = false;
    effects_free(r);
}

// Spare space (ATT-37): a fullscreen at-terminal's rows are whole pixels, so less than a row
// is left over, which it draws under the last row unless told to put it above a screen row. A
// program in a pane asks for it above a row of its pane; the server keeps that per pane and
// tells each client that speaks at-protocol the screen row it comes to, or none, whenever that
// changes: after the client is drawn and when a pane's request changes.

/// Send the terminal a spare-space row, if it isn't the one it has (tty_at_spare_space).
fn spare_space(core: &mut Core, c: ClientId, row: u32) {
    if !seams::terminal_open(core, c) || !speaks(core, c) {
        return;
    }
    if find(core, c).is_some_and(|r| r.spare_sent && r.spare == row) {
        return;
    }
    let wire = if row == u32::MAX {
        protocol::SPARE_NONE
    } else {
        row
    };
    if send(core, c, &Msg::SpareSpace(wire)).is_err() {
        return;
    }
    if let Some(r) = record(core, c) {
        r.spare = row;
        r.spare_sent = true;
    }
    if row == u32::MAX {
        ordos_sessions::log_debug!("{}: spare space none", seams::name(core, c));
    } else {
        ordos_sessions::log_debug!("{}: spare space above row {row}", seams::name(core, c));
    }
}

/// A pane with a request whose rows are the whole width of its window (tty_at_spare_pane).
fn spare_pane(core: &Core, tab: TabId, pane: Option<PaneId>) -> bool {
    let Some(pane) = pane else { return false };
    let Some((xoff, _, sx, sy)) = seams::pane_place(core, pane) else {
        return false;
    };
    let Some(w) = core.tab(tab) else { return false };
    let row = seams::pane_spare_row(core, pane);
    row != u32::MAX && row < sy && xoff == 0 && sx == w.sx && seams::pane_visible(core, pane)
}

/// The screen row a client's spare space goes above: the row a full-width pane of its window
/// asked for (the active pane's first), below the status lines drawn above the window
/// (tty_at_spare_row). u32::MAX for none.
fn spare_row(core: &Core, c: ClientId) -> u32 {
    let Some(tab) = seams::tab(core, c) else {
        return u32::MAX;
    };
    let active = core.tab(tab).and_then(|w| w.active);
    let pane = if spare_pane(core, tab, active) {
        active
    } else {
        let panes = core.tab(tab).map(|w| w.panes.clone()).unwrap_or_default();
        match panes.into_iter().find(|&p| spare_pane(core, tab, Some(p))) {
            Some(p) => Some(p),
            None => return u32::MAX,
        }
    };
    let Some(pane) = pane else { return u32::MAX };
    let Some((_, yoff, _, _)) = seams::pane_place(core, pane) else {
        return u32::MAX;
    };
    let y = yoff.wrapping_add(seams::pane_spare_row(core, pane));
    let (_, oy, _, sy) = seams::tab_view(core, c);
    if y < oy || y - oy >= sy {
        return u32::MAX;
    }
    (y - oy).wrapping_add(seams::rows_above(core, c))
}

/// Tell a client where its spare space goes now (tty_at_spare_update).
pub fn spare_update(core: &mut Core, c: ClientId) {
    if !seams::exists(core, c) {
        return;
    }
    if seams::session(core, c).is_none() || seams::is_control(core, c) {
        return;
    }
    if !seams::terminal_open(core, c) || !speaks(core, c) {
        return;
    }
    let row = spare_row(core, c);
    spare_space(core, c, row);
}

/// A pane's request changed: tell every client showing its tab (tty_at_spare_tab).
pub fn spare_tab(core: &mut Core, tab: Option<TabId>) {
    let Some(tab) = tab else { return };
    for c in seams::clients(core) {
        if seams::tab(core, c) == Some(tab) {
            spare_update(core, c);
        }
    }
}

/// A pane's program has gone: its request goes with it (tty_at_pane_reset).
pub fn pane_reset(core: &mut Core, pane: PaneId) {
    if seams::pane_spare_row(core, pane) == u32::MAX {
        return;
    }
    seams::pane_set_spare_row(core, pane, u32::MAX);
    let tab = seams::pane_tab(core, pane);
    spare_tab(core, tab);
}

/// An APC string from a program in a pane (input_exit_apc). A spare-space request is kept
/// for the pane; true for that, false for anything else, which goes on as any APC string
/// does (tty_at_from_pane).
pub fn from_pane(core: &mut Core, pane: PaneId, buf: &[u8]) -> bool {
    if !buf.starts_with(protocol::PREFIX.as_bytes()) || core.pane(pane).is_none() {
        return false;
    }
    let Decoded::Ours(Msg::SpareSpace(row)) = protocol::decode(buf) else {
        return false;
    };
    let row = if row == protocol::SPARE_NONE {
        u32::MAX
    } else {
        row
    };
    if row == u32::MAX {
        ordos_sessions::log_debug!("{pane}: spare space none");
    } else {
        ordos_sessions::log_debug!("{pane}: spare space above pane row {row}");
    }
    if seams::pane_spare_row(core, pane) != row {
        seams::pane_set_spare_row(core, pane, row);
        let tab = seams::pane_tab(core, pane);
        spare_tab(core, tab);
    }
    true
}

// Backgrounds (ATT-43): every tab is dealt an ambience effect, which at-terminal draws behind
// it, so each looks its own. The effect is the tab's option @ambience-effect and lives nowhere
// else. A terminal sends the effects it draws whenever it likes (after each hello), and the
// client keeps the latest list until it goes. A tab with none is dealt one the first time it is
// shown to a client that has sent them, never when it is made. Each client that speaks
// at-protocol is sent its current tab's effect whenever that differs from the one it was last
// sent: after it is drawn, when the option is set, and again after a new hello.

/// Forget the effects a terminal said it draws, and the background it has.
fn effects_free(r: &mut AtClient) {
    r.effects.clear();
    r.background = None;
    r.background_sent = false;
}

/// Keep the effects the terminal says it draws, in place of any before (tty_at_effects_set).
fn effects_set(core: &mut Core, c: ClientId, names: Vec<String>) {
    let name = seams::name(core, c);
    let Some(r) = record(core, c) else { return };
    r.effects = names;
    ordos_sessions::log_debug!("{name}: the terminal draws {} effects", r.effects.len());
}

/// The effects a window says it draws, by name (its Effects message; tty_at_effects_names).
pub fn effects_names(core: &mut Core, c: ClientId, names: Vec<String>) {
    let name = seams::name(core, c);
    let Some(r) = record(core, c) else { return };
    r.effects = names;
    ordos_sessions::log_debug!("{name}: the window draws {} effects", r.effects.len());
    background_update(core, c);
}

/// A tab's own effect, or "" for none.
fn window_effect(core: &Core, tab: TabId) -> String {
    seams::tab_option(core, tab, AMBIENCE_EFFECT_OPTION).unwrap_or_default()
}

/// A small generator for the deal (the C's rand(), seeded from the time and pid once).
fn random_below(n: usize) -> usize {
    use std::sync::atomic::{AtomicU64, Ordering};
    static STATE: AtomicU64 = AtomicU64::new(0);
    let mut s = STATE.load(Ordering::Relaxed);
    if s == 0 {
        let t = std::time::SystemTime::now()
            .duration_since(std::time::UNIX_EPOCH)
            .map_or(1, |d| d.as_nanos() as u64);
        s = t ^ (std::process::id() as u64) << 32 | 1;
    }
    // xorshift64*.
    s ^= s >> 12;
    s ^= s << 25;
    s ^= s >> 27;
    STATE.store(s, Ordering::Relaxed);
    (s.wrapping_mul(0x2545_f491_4f6c_dd1d) >> 33) as usize % n
}

/// Deal a tab one of the effects a terminal draws: one no other tab has, else one of the
/// least used, picked at random (tty_at_deal).
fn deal(core: &mut Core, effects: &[String], tab: TabId) {
    let deal = pick(core, effects, tab, random_below);
    let (effect, least) = deal;
    seams::set_tab_option(core, tab, AMBIENCE_EFFECT_OPTION, &effect);
    ordos_sessions::log_debug!("{tab}: dealt effect {effect} ({least} other windows have it)");
    seams::session_set_changed(core);
}

/// Which effect the deal picks, and how many other tabs have it.
fn pick(
    core: &Core,
    effects: &[String],
    tab: TabId,
    random: impl FnOnce(usize) -> usize,
) -> (String, u32) {
    let mut used = vec![0u32; effects.len()];
    for &t in core.tabs.keys() {
        if t == tab {
            continue;
        }
        let effect = window_effect(core, t);
        for (i, e) in effects.iter().enumerate() {
            if *e == effect {
                used[i] += 1;
            }
        }
    }
    let least = used.iter().copied().min().unwrap_or(0);
    let n = used.iter().filter(|&&u| u == least).count();
    let pick = random(n);
    let i = used
        .iter()
        .enumerate()
        .filter(|(_, &u)| u == least)
        .nth(pick)
        .map_or(0, |(i, _)| i);
    (effects[i].clone(), least)
}

/// Tell a client the effect behind its current tab, dealing the tab one if it has none,
/// unless that is what it was last sent (tty_at_background_update).
pub fn background_update(core: &mut Core, c: ClientId) {
    if !seams::exists(core, c) {
        return;
    }
    let Some(tab) = seams::tab(core, c) else { return };
    if seams::is_control(core, c) || !seams::terminal_open(core, c) || !speaks(core, c) {
        return;
    }
    let effects = find(core, c).map(|r| r.effects.clone()).unwrap_or_default();
    let mut effect = window_effect(core, tab);
    if effect.is_empty() && !effects.is_empty() {
        deal(core, &effects, tab);
        effect = window_effect(core, tab);
    }
    if effect.len() > protocol::EFFECT_MAX {
        ordos_sessions::log_debug!("{tab}: effect name too long: {effect}");
        effect = String::new();
    }
    if find(core, c).is_some_and(|r| r.background_sent && r.background.as_deref() == Some(&effect))
    {
        return;
    }
    if send(core, c, &Msg::Background(effect.clone())).is_err() {
        return;
    }
    let name = seams::name(core, c);
    if let Some(r) = record(core, c) {
        r.background = Some(effect.clone());
        r.background_sent = true;
    }
    let shown = if effect.is_empty() { "none" } else { &effect };
    ordos_sessions::log_debug!("{name}: background {shown}");
}

/// A tab's effect was set: tell every client what it shows now (tty_at_background_all).
pub fn background_all(core: &mut Core) {
    for c in seams::clients(core) {
        background_update(core, c);
    }
}

/// An at-protocol message from the terminal, in its input: ESC _ at; ... ESC \
/// (tty_at_reply): read, not one, or the start of one.
pub fn reply(core: &mut Core, c: ClientId, buf: &[u8]) -> DialectReply {
    match split_reply(buf) {
        Split::NotMine => DialectReply::NotMine,
        Split::Partial => DialectReply::Partial,
        Split::Read(size, apc) => {
            match protocol::decode(apc) {
                Decoded::Ours(Msg::Hello(version)) => answered(core, c, &version),
                Decoded::Ours(Msg::Effects(names)) => {
                    effects_set(core, c, names);
                    background_update(core, c);
                }
                Decoded::Ours(other) => {
                    ordos_sessions::log_debug!(
                        "{}: the terminal sent {}",
                        seams::name(core, c),
                        other.kind().name()
                    );
                }
                _ => ordos_sessions::log_debug!(
                    "{}: malformed at-protocol message from the terminal",
                    seams::name(core, c)
                ),
            }
            DialectReply::Read(size)
        }
    }
}

enum Split<'a> {
    NotMine,
    Partial,
    /// Its length, and the APC's contents (from `at;`).
    Read(usize, &'a [u8]),
}

/// Where an at-protocol reply ends in the terminal's input.
fn split_reply(buf: &[u8]) -> Split<'_> {
    const PREFIX: &[u8] = b"\x1b_at;";
    if buf.len() < PREFIX.len() {
        return if PREFIX.starts_with(buf) {
            Split::Partial
        } else {
            Split::NotMine
        };
    }
    if !buf.starts_with(PREFIX) {
        return Split::NotMine;
    }
    let Some(end) = buf[PREFIX.len()..].iter().position(|&b| b == 0x1b) else {
        return Split::Partial;
    };
    let end = end + PREFIX.len();
    match buf.get(end + 1) {
        None => Split::Partial,
        Some(b'\\') => Split::Read(end + 2, &buf[2..end]),
        Some(_) => Split::NotMine,
    }
}

/// The in-band at-protocol, a dialect of the escape-code terminal (draw.h).
pub fn dialect() -> TerminalDialect {
    TerminalDialect {
        hello,
        reply,
        reset,
        speaks,
        place,
        drop,
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_reply_is_read_whole_waited_for_or_not_ours() {
        assert!(matches!(split_reply(b"\x1b_a"), Split::Partial));
        assert!(matches!(split_reply(b"\x1b"), Split::Partial));
        assert!(matches!(split_reply(b"\x1b_at;AQJh"), Split::Partial));
        assert!(matches!(split_reply(b"\x1b_at;AQJh\x1b"), Split::Partial));
        assert!(matches!(split_reply(b"\x1b[A"), Split::NotMine));
        assert!(matches!(split_reply(b"\x1b_at;AQ\x1bx"), Split::NotMine));
        let Split::Read(n, apc) = split_reply(b"\x1b_at;AQJhYg==\x1b\\rest") else {
            panic!()
        };
        assert_eq!(n, 15);
        assert_eq!(apc, b"at;AQJhYg==");
    }

    #[test]
    fn the_deal_takes_an_unused_effect_else_the_least_used() {
        let mut core = Core::new(ordos_platform::reactor::Reactor::new());
        let effects: Vec<String> = ["a", "b", "c"].iter().map(|s| s.to_string()).collect();
        // No tabs: any of the three, by the random pick.
        assert_eq!(pick(&core, &effects, TabId(9), |n| n - 1).0, "c");
        assert_eq!(pick(&core, &effects, TabId(9), |_| 0).0, "a");
        let _ = &mut core;
    }

    #[test]
    fn the_message_cuts_versions_as_the_c_does() {
        assert_eq!(first_bytes("0123456789abcdef", 12), "0123456789ab");
        assert_eq!(first_bytes("short", 12), "short");
        assert_eq!(first_bytes("ééééééé", 12), "éééééé");
    }

    #[test]
    fn random_stays_below() {
        for n in 1..20 {
            assert!(random_below(n) < n);
        }
    }
}
