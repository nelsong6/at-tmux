//! Sessions' part of the move (server-upgrade.c): the core's own objects, handed to another
//! build without restarting anything in them. The old build waits until nothing is in flight
//! ([`busy`]), stops reading its panes' terminals (parsing what was already read), and writes
//! its sessions, tabs, panes, screens, options, key bindings, buffers and clients, each
//! pane's terminal and each client's connection copied into the new build's process. The new
//! build rebuilds all of it without touching any of them; only once the old build has gone
//! does it start reading ([`SessionsPart::start`]). If anything fails before that, the old
//! build carries on as it was ([`SessionsPart::resume`]). The conductor (R5's `ordos move`)
//! orders the parts and frames the stream.
//!
//! The record is byte for byte the C's: version 1 of the part is laid out as the whole of a
//! version 5 stream after its frame, so the cutover's bridge reads tmux's release with the
//! same code ([`handover::is_old`]): there the platform's socket and pipes come first, client
//! records end with what other parts take ([`handover::State::old_client_keep`]), and key
//! bindings and formats are in tmux's old names.
//!
//! Stated differences from the C, where nothing reads the result: a binding's action is
//! carried as its text in this build's words (a request's, or a handler's name; the C wrote
//! cmd_list_print's text, which this reads in the bridge); a stream from before binding
//! defaults were carried (before TMUX-207) keeps no binding as a default (the C compared it
//! with the defaults of that era's build).

use super::handover::{self, Reader, Writer};
use super::seams;
use crate::ids::*;
use crate::keys::bindings::{self, Action};
use crate::keys::KeyCode;
use crate::objects::layout::{CellId, LayoutType};
use crate::objects::pane::{PANE_DREW, PANE_EMPTY, PANE_REDRAW, PANE_STYLECHANGED, PANE_VISITED};
use crate::objects::session::WINLINK_VISITED;
use crate::objects::tab::{TAB_RESIZE, TAB_WASZOOMED, TAB_ZOOMED};
use crate::objects::{self, Environment};
use crate::options::{self, Place};
use crate::screen::wire;
use std::collections::BTreeMap;

/// A pane `pane export` writes: version 5, a pane record as the move writes it.
pub const PANE_VERSION: u32 = 5;
pub const PANE_MAGIC: &str = "tmux-pane";

/// The platform's records a v5 stream carried as hidden options (Windows).
const PLATFORM_OPTIONS: [&str; 3] = [
    "@ordos-names-port",
    "@ordos-untold-jobs",
    "@ordos-processes",
];

/// The layout cell kinds as the record numbers them (LAYOUT_*).
fn layout_number(kind: LayoutType) -> u32 {
    match kind {
        LayoutType::LeftRight => 0,
        LayoutType::TopBottom => 1,
        LayoutType::Pane => 2,
    }
}

/// A wait status as the C kept it (WEXITSTATUS in the second byte, a signal in the first).
pub fn status_raw(s: ordos_platform::process::ExitStatus) -> u32 {
    use ordos_platform::process::ExitStatus as E;
    match s {
        E::Exited(c) => ((c as u32) & 0xff) << 8,
        E::Signalled(sig) => (sig as u32) & 0x7f,
    }
}
pub fn status_from_raw(raw: u32) -> ordos_platform::process::ExitStatus {
    use ordos_platform::process::ExitStatus as E;
    if raw & 0x7f == 0 {
        E::Exited(((raw >> 8) & 0xff) as i32)
    } else {
        E::Signalled((raw & 0x7f) as i32)
    }
}

/// An object written from a [`wire::W`] (S1's and S2's records).
fn put_wire(w: &mut Writer, o: &wire::W) {
    w.data(&o.0);
}

/// Reads an object with S1's or S2's reader, failing `r` as tmux's error flag would.
fn get_wire<T>(r: &mut Reader<'_>, f: impl FnOnce(&mut wire::R<'_>) -> T) -> Result<T, String> {
    let bytes = r.data_ref()?;
    let mut o = wire::R::new(bytes);
    let v = f(&mut o);
    if o.error {
        return Err(r.fail());
    }
    Ok(v)
}

/// Bytes that were one object, as a stream holding that object, so a reader that reads its
/// own object (options, buffers) can read it later.
fn reframe(bytes: &[u8]) -> Vec<u8> {
    let mut w = Writer::new();
    w.data(bytes);
    w.bytes
}

// ---------------------------------------------------------------------------- environments

/// upgrade_save_environ.
pub fn save_environ(w: &mut Writer, env: &Environment) {
    let mut o = Writer::new();
    o.u32(env.len() as u32);
    for e in env.iter() {
        o.str(Some(&e.name));
        o.str(e.value.as_deref());
        o.u32(e.flags);
    }
    w.obj(&o);
}

/// upgrade_restore_environ: names with no value are cleared.
pub fn restore_environ(r: &mut Reader<'_>, env: &mut Environment) -> Result<(), String> {
    let mut o = r.obj()?;
    let n = o.u32()?;
    for _ in 0..n {
        let name = o.str()?;
        let value = o.str()?;
        let flags = o.u32()?;
        if let Some(name) = name {
            match value {
                None => env.clear(&name),
                Some(v) => env.set(&name, flags, &v),
            }
        }
    }
    Ok(())
}

// ---------------------------------------------------------------------------- key bindings

/// KEY_BINDING_REPEAT, the only flag carried.
const KEY_BINDING_REPEAT: u32 = 0x1;

/// upw_key: a key by its name and its flags.
fn put_key(w: &mut Writer, key: KeyCode) {
    use ordos_platform::keys::{KEYC_MASK_KEY, KEYC_MASK_MODIFIERS};
    w.str(Some(&crate::keys::key_name(key)));
    w.u64(key.0 & !(KEYC_MASK_KEY | KEYC_MASK_MODIFIERS));
}

/// upr_key: a key by its name; None for one this build has no key for (a key gone from this
/// build is no reason to fail the move).
fn get_key(r: &mut Reader<'_>) -> Result<Option<KeyCode>, String> {
    let name = r.str()?;
    let flags = r.u64()?;
    let Some(name) = name else {
        return Err(r.fail());
    };
    match crate::keys::key_from_name(&name) {
        Some(k) => Ok(Some(KeyCode(k.0 | flags))),
        None => {
            seams::log_debug(&format!("upr_key: no key {name} in this build"));
            Ok(None)
        }
    }
}

/// An action as the record carries it: a request in its words, a handler by its name, a
/// sequence joined by " ; " (cmd_list_print's text in the C).
pub fn action_text(a: &Action) -> String {
    match a {
        Action::Request(r) => crate::command::parse::request_line(r),
        Action::Handler(name) => name.to_string(),
        Action::Sequence(actions) => actions
            .iter()
            .map(action_text)
            .collect::<Vec<_>>()
            .join(" ; "),
    }
}

/// An action from the record's text: a handler this build has by its name, else the requests
/// the words are. In the bridge, tmux's release's text is translated first.
fn action_from_text(core: &crate::Core, text: &str, bridge: bool) -> Result<Action, String> {
    let text = if bridge {
        let (translated, kept) = options::seams::translate_old_text(core, text);
        if let Some(kept) = kept {
            seams::log_message(
                "part of a key binding carried over from tmux's release names a command the old way and was kept as it was, so it fails when it runs: bind the key again",
                &[("kept", &kept)],
            );
        }
        translated?
    } else {
        text.to_string()
    };
    if let Some(h) = core.registry.find_handler(&text) {
        return Ok(Action::Handler(h.name));
    }
    let mut requests = crate::command::parse::config_to_requests(&text).map_err(|(_, e)| e)?;
    Ok(match requests.len() {
        1 => Action::Request(requests.remove(0)),
        _ => Action::Sequence(requests.into_iter().map(Action::Request).collect()),
    })
}

/// upgrade_save_key_tables: every table's bindings, or with `defaults` this build's defaults.
fn save_key_tables(core: &crate::Core, o: &mut Writer, defaults: bool) {
    let tables = &core.bindings.tables;
    o.u32(tables.len() as u32);
    for (name, t) in tables {
        o.str(Some(name));
        let list = if defaults { &t.defaults } else { &t.bindings };
        o.u32(list.len() as u32);
        for b in list.values() {
            put_key(o, b.key);
            o.str(b.note.as_deref());
            o.u32(if b.repeat { KEY_BINDING_REPEAT } else { 0 });
            o.str(Some(&action_text(&b.action)));
        }
    }
}

/// upgrade_save_keys: the bindings, then this build's defaults, from which the next build
/// tells which were never changed.
pub fn save_keys(core: &crate::Core, w: &mut Writer) {
    let mut o = Writer::new();
    save_key_tables(core, &mut o, false);
    save_key_tables(core, &mut o, true);
    w.obj(&o);
}

/// A key binding as the move carries it (struct upgrade_key); `table` None for a key this
/// build no longer has.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct CarriedKey {
    pub table: Option<String>,
    pub key: KeyCode,
    pub note: Option<String>,
    pub flags: u32,
    pub cmd: Option<String>,
}

/// upgrade_read_key_tables.
fn read_key_tables(o: &mut Reader<'_>) -> Result<Vec<CarriedKey>, String> {
    let mut list = Vec::new();
    let ntables = o.u32()?;
    for _ in 0..ntables {
        let name = o.str()?;
        let n = o.u32()?;
        for _ in 0..n {
            let key = get_key(o)?;
            let note = o.str()?;
            let flags = o.u32()?;
            let cmd = o.str()?;
            list.push(CarriedKey {
                table: key.and(name.clone()),
                key: key.unwrap_or(KeyCode(0)),
                note,
                flags,
                cmd,
            });
        }
    }
    Ok(list)
}

/// upgrade_find_key.
fn find_key<'a>(list: &'a [CarriedKey], table: &str, key: KeyCode) -> Option<&'a CarriedKey> {
    list.iter()
        .find(|k| k.key == key && k.table.as_deref() == Some(table))
}

fn same_binding(a: &CarriedKey, b: &CarriedKey) -> bool {
    a.cmd == b.cmd
        && a.note == b.note
        && (a.flags & KEY_BINDING_REPEAT) == (b.flags & KEY_BINDING_REPEAT)
}

/// upgrade_is_default: is a carried binding, as parsed, the same as this build's default?
fn is_default(core: &crate::Core, table: &str, k: &CarriedKey, action: &Action) -> bool {
    let Some(d) = bindings::get_default(core, table, k.key) else {
        return false;
    };
    action_text(&d.action) == action_text(action)
        && d.note == k.note
        && d.repeat == (k.flags & KEY_BINDING_REPEAT != 0)
}

/// upgrade_take_default: bind the key to this build's default for it, if it has one.
fn take_default(core: &mut crate::Core, table: &str, key: KeyCode) {
    if let Some(d) = bindings::get_default(core, table, key).cloned() {
        bindings::add(
            core,
            table,
            d.key,
            d.note.as_deref(),
            d.repeat,
            Some(d.action),
        );
    }
}

/// upgrade_restore_keys: take out every binding of this build's own, then put the old
/// server's in. One still as the old build's default becomes this build's default, or goes if
/// this build has none; so does one the same as this build's default. A default new in this
/// build is added unless the old server had it and it was unbound.
pub fn restore_keys(
    core: &mut crate::Core,
    r: &mut Reader<'_>,
    bridge: bool,
) -> Result<(), String> {
    let own: Vec<(String, KeyCode)> = core
        .bindings
        .tables
        .iter()
        .flat_map(|(name, t)| t.bindings.keys().map(move |k| (name.clone(), *k)))
        .collect();
    for (table, key) in own {
        bindings::remove(core, &table, key);
    }

    let mut o = r.obj()?;
    let keys = read_key_tables(&mut o)?;
    let defaults = o.left() != 0;
    let old = if defaults {
        read_key_tables(&mut o)?
    } else {
        Vec::new()
    };

    for k in &keys {
        let (Some(table), Some(cmd)) = (&k.table, &k.cmd) else {
            continue;
        };
        // Before TMUX-207 no defaults were carried: nothing is kept as one (a stated
        // difference: the C compared with that era's build's).
        let mut untouched =
            defaults && find_key(&old, table, k.key).is_some_and(|d| same_binding(d, k));
        match action_from_text(core, cmd, bridge) {
            Err(e) => {
                // A command this build no longer has: the old build's default for the key
                // becomes this build's, as it would had it parsed. One a person set is gone,
                // said in the world's log when it came from tmux's release.
                seams::log_debug(&format!("upgrade_restore_keys: {table}: {e}"));
                if bridge && !untouched {
                    seams::log_message(
                        "a key binding carried over from tmux's release isn't a command this build reads, so the key does nothing: bind it again",
                        &[("table", table), ("key", &crate::keys::key_name(k.key)), ("command", cmd), ("error", &e)],
                    );
                }
                if untouched {
                    take_default(core, table, k.key);
                }
            }
            Ok(action) => {
                if !untouched {
                    untouched = is_default(core, table, k, &action);
                }
                let repeat = k.flags & KEY_BINDING_REPEAT != 0;
                bindings::add(core, table, k.key, k.note.as_deref(), repeat, Some(action));
                if untouched {
                    bindings::reset(core, table, k.key);
                }
            }
        }
    }

    if defaults {
        let mut add = Vec::new();
        for (name, t) in &core.bindings.tables {
            for d in t.defaults.values() {
                if find_key(&keys, name, d.key).is_none() && find_key(&old, name, d.key).is_none() {
                    add.push((name.clone(), d.clone()));
                }
            }
        }
        for (name, d) in add {
            bindings::add(
                core,
                &name,
                d.key,
                d.note.as_deref(),
                d.repeat,
                Some(d.action),
            );
        }
    }
    Ok(())
}

// ---------------------------------------------------------------------------- screens

/// upgrade_save_screen: its title and folder, its grids (S1's records, each one object), its
/// cursor, modes and saved state, its tab stops, and its images.
pub fn save_screen(w: &mut Writer, s: &crate::screen::Screen) {
    let mut o = Writer::new();
    let hl = s.hyperlinks.as_ref();
    o.str(Some(&s.title));
    o.str(s.path.as_deref());
    put_wire(&mut o, &s.grid.upgrade_save(hl));
    o.u32(s.saved_grid.is_some() as u32);
    if let Some(g) = &s.saved_grid {
        put_wire(&mut o, &g.upgrade_save(hl));
    }
    o.u32(s.cx);
    o.u32(s.cy);
    o.u32(s.cstyle as u32);
    o.u32(s.default_cstyle as u32);
    o.u32(s.ccolour as u32);
    o.u32(s.default_ccolour as u32);
    o.u32(s.rupper);
    o.u32(s.rlower);
    o.u32(s.mode);
    o.u32(s.default_mode);
    o.u32(s.saved_cx);
    o.u32(s.saved_cy);
    let mut cell = wire::W::new();
    cell.cell(hl, &s.saved_cell);
    o.bytes.extend_from_slice(&cell.0);
    o.u32(s.saved_flags as u32);
    o.data(&tabs_bits(&s.tabs, s.grid.sx));
    let mut ids = wire::W::new();
    put_wire(&mut o, &s.images.upgrade_save(&mut ids));
    put_wire(&mut o, &s.images.upgrade_save_pixels());
    put_wire(&mut o, &ids);
    w.obj(&o);
}

/// The tab stops as bit_alloc's bits: column x is bit x%8 of byte x/8.
pub fn tabs_bits(tabs: &[bool], sx: u32) -> Vec<u8> {
    let mut bits = vec![0u8; (sx as usize).div_ceil(8)];
    for (x, &on) in tabs.iter().enumerate().take(sx as usize) {
        if on {
            bits[x / 8] |= 1 << (x % 8);
        }
    }
    bits
}

/// The tab stops from bit_alloc's bits, as many columns as the screen has.
pub fn tabs_from_bits(bits: &[u8], sx: u32) -> Vec<bool> {
    (0..sx as usize)
        .map(|x| bits.get(x / 8).is_some_and(|b| b & (1 << (x % 8)) != 0))
        .collect()
}

/// upgrade_restore_screen: into a screen made at the pane's size. A build before images were
/// carried sent none, and one before the virtual images' pixels no pixels.
pub fn restore_screen(r: &mut Reader<'_>, s: &mut crate::screen::Screen) -> Result<(), String> {
    let mut o = r.obj()?;
    let title = o.str()?;
    let path = o.str()?;
    let hl = s.hyperlinks.as_ref().map(|h| h.share());
    let grid = get_wire(&mut o, |g| {
        crate::screen::Grid::upgrade_restore(g, hl.as_ref())
    })
    .map_err(|_| "its grid doesn't read".to_string())?;
    let Some(grid) = grid else {
        r.fail();
        return Err("its grid doesn't read".into());
    };
    s.grid = grid;
    if o.u32()? != 0 {
        let saved = get_wire(&mut o, |g| {
            crate::screen::Grid::upgrade_restore(g, hl.as_ref())
        })
        .map_err(|_| "its alternate screen's grid doesn't read".to_string())?;
        let Some(saved) = saved else {
            r.fail();
            return Err("its alternate screen's grid doesn't read".into());
        };
        s.saved_grid = Some(saved);
    }
    if let Some(t) = title {
        s.set_title(t);
    }
    if let Some(p) = path {
        s.set_path(p);
    }
    s.cx = o.u32()?;
    s.cy = o.u32()?;
    s.cstyle = o.u32()? as i32;
    s.default_cstyle = o.u32()? as i32;
    s.ccolour = o.u32()? as i32;
    s.default_ccolour = o.u32()? as i32;
    s.rupper = o.u32()?;
    s.rlower = o.u32()?;
    s.mode = o.u32()?;
    s.default_mode = o.u32()?;
    s.saved_cx = o.u32()?;
    s.saved_cy = o.u32()?;
    {
        let mut cr = wire::R::new(o.rest());
        let before = cr.left();
        s.saved_cell = cr.cell(hl.as_ref());
        if cr.error {
            r.fail();
            return Err("its saved cell doesn't read".into());
        }
        o.at += before - cr.left();
    }
    s.saved_flags = o.u32()? as i32;
    let tabs = o.data_ref()?;
    s.tabs = tabs_from_bits(tabs, s.grid.sx);
    let mut list = Vec::new();
    if o.left() != 0 {
        let mut cr = wire::R::new(o.rest());
        let before = cr.left();
        list = s.images.upgrade_restore(&mut cr);
        o.at += before - cr.left();
    }
    if o.left() != 0 {
        let mut cr = wire::R::new(o.rest());
        let before = cr.left();
        s.images.upgrade_restore_pixels(&mut cr);
        o.at += before - cr.left();
    }
    if o.left() != 0 {
        let mut cr = wire::R::new(o.rest());
        let before = cr.left();
        s.images.upgrade_restore_ids(&mut cr, &list);
        o.at += before - cr.left();
    }
    if o.failed() {
        r.fail();
        return Err("its images or tab stops don't read".into());
    }
    if s.cx > s.grid.sx || s.cy >= s.grid.sy || s.rlower >= s.grid.sy || s.rupper > s.rlower {
        r.fail();
        return Err(format!(
            "its cursor {},{} or region {}-{} is outside its {}x{} grid",
            s.cx, s.cy, s.rupper, s.rlower, s.grid.sx, s.grid.sy
        ));
    }
    Ok(())
}

// ---------------------------------------------------------------------------- layouts

/// upgrade_save_layout.
pub fn save_layout(w: &mut Writer, l: &crate::objects::layout::Layout, lc: CellId) {
    let c = l.get(lc);
    w.u32(layout_number(c.kind));
    w.u32(c.sx);
    w.u32(c.sy);
    w.u32(c.xoff);
    w.u32(c.yoff);
    w.u32(c.pane.map_or(u32::MAX, |p| p.0));
    w.u32(c.cells.len() as u32);
    for &child in &c.cells {
        save_layout(w, l, child);
    }
}

/// upgrade_restore_layout: a tree of at most 100 levels whose leaves are this tab's panes,
/// each once.
fn restore_layout(
    core: &mut crate::Core,
    r: &mut Reader<'_>,
    t: TabId,
    parent: Option<CellId>,
    depth: u32,
) -> Result<CellId, String> {
    let kind = r.u32()?;
    let sx = r.u32()?;
    let sy = r.u32()?;
    let xoff = r.u32()?;
    let yoff = r.u32()?;
    let id = r.u32()?;
    let n = r.u32()?;
    let kind = match kind {
        _ if depth > 100 => return Err(r.fail()),
        0 => LayoutType::LeftRight,
        1 => LayoutType::TopBottom,
        2 => LayoutType::Pane,
        _ => return Err(r.fail()),
    };
    let lc = core
        .tabs
        .get_mut(&t)
        .expect("the tab being restored")
        .layout
        .create(parent);
    objects::layout::set_size(core, t, lc, sx, sy, xoff, yoff);
    if kind == LayoutType::Pane {
        let p = PaneId(id);
        let ok = n == 0
            && core
                .pane(p)
                .is_some_and(|wp| wp.tab == t && wp.layout_cell.is_none());
        if !ok {
            return Err(r.fail());
        }
        objects::layout::make_leaf(core, t, lc, p);
        return Ok(lc);
    }
    objects::layout::make_node(core, t, lc, kind);
    if n == 0 {
        return Err(r.fail());
    }
    for _ in 0..n {
        let child = restore_layout(core, r, t, Some(lc), depth + 1)?;
        core.tabs
            .get_mut(&t)
            .unwrap()
            .layout
            .get_mut(lc)
            .cells
            .push(child);
    }
    Ok(lc)
}

// ---------------------------------------------------------------------------- palettes

/// upgrade_save_palette.
pub fn save_palette(w: &mut Writer, p: &crate::screen::colour::Palette) {
    w.u32(p.fg as u32);
    w.u32(p.bg as u32);
    match &p.palette {
        None => w.data(&[]),
        Some(pal) => {
            let bytes: Vec<u8> = pal.iter().flat_map(|c| c.to_le_bytes()).collect();
            w.data(&bytes);
        }
    }
}

/// upgrade_restore_palette: a palette of 256 colours or none.
pub fn restore_palette(
    r: &mut Reader<'_>,
    p: &mut crate::screen::colour::Palette,
) -> Result<(), String> {
    p.fg = r.u32()? as i32;
    p.bg = r.u32()? as i32;
    let data = r.data_ref()?;
    if data.len() == 256 * 4 {
        let mut pal = Box::new([0i32; 256]);
        for (i, c) in data.chunks_exact(4).enumerate() {
            pal[i] = i32::from_le_bytes(c.try_into().unwrap());
        }
        p.palette = Some(pal);
    }
    Ok(())
}

// ---------------------------------------------------------------------------- the part

/// A restored client attached once every part has restored (struct upgrade_attach).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Attach {
    pub client: ClientId,
    pub session: SessionId,
    pub last: u32,
    pub flags: u64,
}

/// Sessions' part's state across the move (server-upgrade.c's statics).
#[derive(Default)]
pub struct SessionsPart {
    /// Reading a stream tmux's upgrade-server wrote (the cutover's bridge).
    bridge: bool,
    attaches: Vec<Attach>,
    /// Input the old build kept for a pane's program, given first once this build reads the
    /// terminal (upgrade_keep_input).
    inputs: BTreeMap<PaneId, Vec<u8>>,
    /// What the old build's terminals hadn't taken when stopped, kept for the record (the C
    /// kept it in each pane's output buffer).
    unsent: BTreeMap<PaneId, Vec<u8>>,
    /// Copy modes read, applied once each tab is whole (upgrade_copy on the pane).
    copies: BTreeMap<PaneId, Box<dyn std::any::Any>>,
}

/// The platform's part (interfaces.md 4.2, 4.8): the listening socket, and on Windows the
/// discovery pipes and the jobs' completion port, handed to the new process, and the
/// records the platform keeps across a move.
#[derive(Default)]
pub struct PlatformPart {
    /// What the restore read, for adopt (the pipes).
    pipes: Option<seams::Pipes>,
}

impl SessionsPart {
    /// upgrade_save_pane: one pane's record, its terminal copied into the new build's
    /// process.
    fn save_pane(
        &mut self,
        core: &mut crate::Core,
        w: &mut Writer,
        p: PaneId,
    ) -> Result<(), String> {
        let mut o = Writer::new();
        // A held picture is not carried: the pane's own screen is.
        objects::pane::release(core, p);
        let wp = core.pane(p).ok_or("no pane")?;
        o.u32(p.0);
        o.u32(wp.sx);
        o.u32(wp.sy);
        o.u32(wp.xoff);
        o.u32(wp.yoff);
        o.u32(wp.flags);
        o.u32(wp.words.len() as u32);
        for word in &wp.words {
            o.str(Some(word));
        }
        o.str(wp.shell.as_deref());
        o.str(wp.cwd.as_deref());
        o.u32(wp.pid.unwrap_or(0));
        o.str(Some(&wp.tty));
        o.u32(status_raw(wp.status));
        o.time(wp.dead_time);
        options::upgrade::save(core, Place::Pane(p), &mut o);
        let wp = core.pane(p).unwrap();
        save_palette(&mut o, &wp.palette);
        save_screen(&mut o, &wp.base);

        o.u32(wp.pty.is_some() as u32);
        if let Some(pty) = &wp.pty {
            let h = seams::export_pty(core, pty)?;
            if cfg!(windows) {
                o.u64(h.signal);
                o.u64(h.reference);
                o.u64(h.conhost);
                o.u64(h.input);
                o.u64(h.output);
                o.u64(h.process);
                o.u32(h.pid);
            } else {
                o.u32(h.input as u32);
                core.restore.handover.keep_fd(h.input as i32);
            }
        }
        let wp = core.pane(p).unwrap();
        match seams::input_save(core, p) {
            Some(bytes) => {
                o.u32(1);
                o.bytes.extend_from_slice(&bytes);
            }
            None => o.u32(0),
        }
        seams::copy_save(core, &mut o, p);
        // Last, so a build that doesn't know it ignores it (ATT-37).
        o.u32(wp.at_spare_row);
        // What the program hasn't been given yet, for the build that reads the terminal next
        // to give it first (TMUX-292).
        o.data(self.unsent.get(&p).map_or(&[][..], Vec::as_slice));
        // Its program's start environment (what -e gave it), for the move's respawn.
        match &wp.start_environment {
            Some(env) if !env.is_empty() => {
                o.u32(env.len() as u32);
                for e in env.iter() {
                    o.str(Some(&e.name));
                    o.str(e.value.as_deref());
                    o.u32(e.flags);
                }
            }
            _ => o.u32(0),
        }
        w.obj(&o);
        Ok(())
    }

    /// upgrade_read_pane: what save_pane wrote after the pane's id, into pane `p`. A pane moved
    /// from another server keeps the place it was given here and none of that server's options
    /// or pane flags; its screen and size are the old server's until it is resized.
    fn read_pane(
        &mut self,
        core: &mut crate::Core,
        o: &mut Reader<'_>,
        p: PaneId,
        moved: bool,
    ) -> Result<(), String> {
        let sx = o.u32()?;
        let sy = o.u32()?;
        let xoff = o.u32()?;
        let yoff = o.u32()?;
        let mut flags = o.u32()?;
        {
            let wp = core.panes.get_mut(&p).unwrap();
            wp.sx = sx;
            wp.sy = sy;
            if moved {
                flags = wp.flags & !PANE_EMPTY;
            } else {
                wp.xoff = xoff;
                wp.yoff = yoff;
                flags &= !PANE_VISITED;
            }
            // Its cached default style is this process's to work out again.
            wp.flags = flags | PANE_REDRAW | PANE_STYLECHANGED;
        }
        let argc = o.u32()? as usize;
        if argc > o.left() {
            return Err(o.fail());
        }
        let mut words = Vec::with_capacity(argc);
        for _ in 0..argc {
            words.push(o.str()?.unwrap_or_default());
        }
        let shell = o.str()?;
        let cwd = o.str()?;
        let pid = o.u32()?;
        let tty = o.str()?;
        let status = o.u32()?;
        let dead_time = o.time()?;
        {
            let wp = core.panes.get_mut(&p).unwrap();
            wp.words = words;
            wp.shell = shell;
            wp.cwd = cwd;
            wp.pid = (pid != 0).then_some(pid);
            if let Some(t) = tty {
                wp.tty = t;
            }
            wp.status = status_from_raw(status);
            wp.dead_time = dead_time;
        }
        if moved {
            o.obj()?;
        } else {
            options::upgrade::restore(core, Place::Pane(p), o, self.bridge && !moved)?;
        }
        {
            let wp = core.panes.get_mut(&p).unwrap();
            restore_palette(o, &mut wp.palette)
                .map_err(|e| format!("pane %{}'s palette: {e}", p.0))?;
            // The screen was made at the tab's size; make it the pane's. The grid restored
            // into it brings its own history limit.
            let hidden = std::mem::take(&mut wp.base.hidden_text);
            let mut base = crate::screen::Screen::new(wp.sx, wp.sy, 0);
            base.hidden_text = hidden;
            restore_screen(o, &mut base).map_err(|e| format!("pane %{}'s screen: {e}", p.0))?;
            // A build before exit 75's relaunch didn't keep whether it drew.
            if !base.is_blank() {
                wp.flags |= PANE_DREW;
            }
            if base.grid.sx != wp.sx || base.grid.sy != wp.sy {
                o.fail();
                return Err(format!(
                    "pane %{}'s screen is {}x{}, not its {}x{}",
                    p.0, base.grid.sx, base.grid.sy, wp.sx, wp.sy
                ));
            }
            wp.base = base;
        }

        if o.u32()? != 0 {
            let h = if cfg!(windows) {
                ordos_platform::pty::Handoff {
                    signal: o.u64()?,
                    reference: o.u64()?,
                    conhost: o.u64()?,
                    input: o.u64()?,
                    output: o.u64()?,
                    process: o.u64()?,
                    pid: o.u32()?,
                }
            } else {
                // Inherited at the same number; not read until the old server goes.
                ordos_platform::pty::Handoff {
                    input: o.u32()? as u64,
                    pid,
                    ..Default::default()
                }
            };
            let pty = seams::import_pty(core, p, &h).map_err(|e| {
                o.fail();
                format!("pane %{} can't take over its console: {e}", p.0)
            })?;
            core.panes.get_mut(&p).unwrap().pty = Some(pty);
        }
        if o.u32()? != 0 {
            seams::input_restore(core, p, o).map_err(|e| format!("pane %{}'s parser: {e}", p.0))?;
        }
        if let Some(copy) =
            seams::copy_read(core, o, p).map_err(|e| format!("pane %{}'s copy mode: {e}", p.0))?
        {
            self.copies.insert(p, copy);
        }
        // A spare-space request, which a build before ATT-37 didn't write.
        let spare = if o.left() >= 4 { o.u32()? } else { u32::MAX };
        core.panes.get_mut(&p).unwrap().at_spare_row = spare;
        // What the program hasn't been given yet; none before TMUX-292.
        if o.left() >= 4 {
            let data = o.data()?;
            if !data.is_empty() {
                self.inputs.insert(p, data);
            }
        }
        // Its program's start environment; none before TMUX-299.
        let mut env = Environment::default();
        if o.left() >= 4 {
            let n = o.u32()? as usize;
            if n > o.left() {
                return Err(o.fail());
            }
            for _ in 0..n {
                let name = o.str()?;
                let value = o.str()?;
                let flags = o.u32()?;
                if let Some(name) = name {
                    match value {
                        None => env.clear(&name),
                        Some(v) => env.set(&name, flags, &v),
                    }
                }
            }
        }
        core.panes.get_mut(&p).unwrap().start_environment = Some(env);
        Ok(())
    }

    /// upgrade_restore_pane: a pane with the number it had, in tab `t`.
    fn restore_pane(
        &mut self,
        core: &mut crate::Core,
        r: &mut Reader<'_>,
        t: TabId,
    ) -> Result<PaneId, String> {
        let mut o = r.obj()?;
        let id = o.u32()?;
        if core.pane(PaneId(id)).is_some() {
            return Err(r.fail());
        }
        let (next_tab, next_pane) = objects::pane::next_ids(core);
        objects::pane::set_next_ids(core, next_tab, id);
        let p = objects::tab::add_pane(core, t, None, 0, objects::spawn::SPAWN_FULLSIZE);
        objects::pane::set_next_ids(core, next_tab, next_pane);
        self.read_pane(core, &mut o, p, false).map_err(|e| {
            r.fail();
            e
        })?;
        Ok(p)
    }

    /// upgrade_save_window.
    fn save_window(
        &mut self,
        core: &mut crate::Core,
        w: &mut Writer,
        t: TabId,
    ) -> Result<(), String> {
        let mut o = Writer::new();
        let tab = core.tab(t).ok_or("no tab")?;
        o.u32(t.0);
        o.str(Some(&tab.name));
        o.u32(tab.flags & !(TAB_ZOOMED | TAB_WASZOOMED | TAB_RESIZE));
        o.u32(tab.zoomed() as u32);
        o.u32(tab.sx);
        o.u32(tab.sy);
        o.u32(tab.manual_sx);
        o.u32(tab.manual_sy);
        o.u32(tab.xpixel);
        o.u32(tab.ypixel);
        o.time(Some(tab.activity));
        o.time(Some(tab.created));
        o.time(seams::name_time(core, t));
        options::upgrade::save(core, Place::Tab(t), &mut o);
        let panes = core.tabs[&t].panes.clone();
        o.u32(panes.len() as u32);
        for p in panes {
            self.save_pane(core, &mut o, p)?;
        }
        let tab = &core.tabs[&t];
        let root = if tab.zoomed() {
            tab.layout.saved_root
        } else {
            tab.layout.root
        };
        if let Some(root) = root {
            save_layout(&mut o, &tab.layout, root);
        }
        o.u32(tab.active.map_or(u32::MAX, |p| p.0));
        o.u32(tab.last_panes.len() as u32);
        for p in &tab.last_panes {
            o.u32(p.0);
        }
        w.obj(&o);
        Ok(())
    }

    /// upgrade_restore_window: a tab with the number it had, its panes, layout, active pane
    /// and last-pane stack.
    fn restore_window(&mut self, core: &mut crate::Core, r: &mut Reader<'_>) -> Result<(), String> {
        let mut o = r.obj()?;
        let id = o.u32()?;
        let name = o.str()?;
        let flags = o.u32()?;
        let zoomed = o.u32()?;
        let sx = o.u32()?;
        let sy = o.u32()?;
        if sx == 0 || sy == 0 || core.tab(TabId(id)).is_some() {
            return Err(r.fail());
        }
        let (next_tab, next_pane) = objects::pane::next_ids(core);
        objects::pane::set_next_ids(core, id, next_pane);
        let t = objects::tab::create(core, sx, sy, 0, 0);
        objects::pane::set_next_ids(core, next_tab, next_pane);
        let fail = |r: &mut Reader<'_>, e: String| {
            r.fail();
            e
        };
        {
            let manual_sx = o.u32()?;
            let manual_sy = o.u32()?;
            let xpixel = o.u32()?;
            let ypixel = o.u32()?;
            let activity = o.time()?;
            let created = o.time()?;
            let name_time = o.time()?;
            let tab = core.tabs.get_mut(&t).unwrap();
            tab.name = name.unwrap_or_default();
            tab.flags = flags;
            tab.manual_sx = manual_sx;
            tab.manual_sy = manual_sy;
            tab.xpixel = xpixel;
            tab.ypixel = ypixel;
            if let Some(a) = activity {
                tab.activity = a;
            }
            if let Some(c) = created {
                tab.created = c;
            }
            seams::set_name_time(core, t, name_time);
        }
        options::upgrade::restore(core, Place::Tab(t), &mut o, self.bridge)
            .map_err(|e| fail(r, format!("tab @{id}'s options: {e}")))?;
        objects::tab::set_fill_character(core, t);

        let n = o.u32()?;
        for _ in 0..n {
            self.restore_pane(core, &mut o, t).map_err(|e| fail(r, e))?;
        }
        let root = restore_layout(core, &mut o, t, None, 0)
            .map_err(|e| fail(r, format!("tab @{id}'s layout: {e}")))?;
        core.tabs.get_mut(&t).unwrap().layout.root = Some(root);
        if core.tabs[&t]
            .panes
            .iter()
            .any(|p| core.panes[p].layout_cell.is_none())
        {
            r.fail();
            return Err(format!("tab @{id} has a pane its layout doesn't place"));
        }

        let active = PaneId(o.u32()?);
        let first = core.tabs[&t].panes.first().copied();
        let active = if core.pane(active).is_some_and(|wp| wp.tab == t) {
            Some(active)
        } else {
            first
        };
        core.tabs.get_mut(&t).unwrap().active = active;
        let n = o.u32()?;
        for _ in 0..n {
            let p = PaneId(o.u32()?);
            let ok = Some(p) != active
                && core
                    .pane(p)
                    .is_some_and(|wp| wp.tab == t && wp.flags & PANE_VISITED == 0);
            if ok {
                core.tabs.get_mut(&t).unwrap().last_panes.push(p);
                core.panes.get_mut(&p).unwrap().flags |= PANE_VISITED;
            }
        }
        if zoomed != 0 {
            if let Some(a) = active {
                let _ = objects::tab::zoom(core, a);
            }
        }
        Ok(())
    }

    /// upgrade_save_session.
    fn save_session(core: &crate::Core, w: &mut Writer, s: SessionId) {
        let mut o = Writer::new();
        let sess = &core.sessions[&s];
        o.u32(s.0);
        o.str(Some(&sess.name));
        o.str(Some(&sess.cwd));
        o.time(Some(sess.created));
        o.time(Some(sess.last_attached));
        o.time(Some(sess.activity));
        o.time(Some(sess.last_activity));
        o.u32(sess.flags);
        options::upgrade::save(core, Place::Session(s), &mut o);
        save_environ(&mut o, &sess.environment);
        o.str(objects::session::group_contains(core, s).as_deref());
        o.u32(sess.tabs.len() as u32);
        for (idx, wl) in &sess.tabs {
            o.u32(*idx);
            o.u32(wl.tab.0);
            o.u32(wl.flags);
        }
        o.u32(sess.current.unwrap_or(u32::MAX));
        o.u32(sess.last.len() as u32);
        for idx in &sess.last {
            o.u32(*idx);
        }
        o.u32(sess.order);
        w.obj(&o);
    }

    /// upgrade_restore_session: a session with the number and name it had, its tabs linked at
    /// their indexes, its current and last tabs, its place in the sessions row.
    fn restore_session(
        &mut self,
        core: &mut crate::Core,
        r: &mut Reader<'_>,
    ) -> Result<(), String> {
        let mut o = r.obj()?;
        let id = o.u32()?;
        let name = o.str()?;
        let cwd = o.str()?;
        let times = [o.time()?, o.time()?, o.time()?, o.time()?];
        let flags = o.u32()?;
        // The options are read into the session once it is made.
        let opts = o.data_ref()?.to_vec();
        let mut env = Environment::default();
        restore_environ(&mut o, &mut env)?;
        let group = o.str()?;
        let Some(name) = name else {
            return Err(r.fail());
        };
        if objects::session::find(core, &name).is_some() || core.session(SessionId(id)).is_some() {
            return Err(r.fail());
        }
        core.next.session = id;
        let s = objects::session::create(
            core,
            None,
            Some(&name),
            cwd.as_deref().unwrap_or(""),
            env,
            options::Options::default(),
            None,
        );
        let framed = reframe(&opts);
        options::upgrade::restore(
            core,
            Place::Session(s),
            &mut Reader::new(&framed),
            self.bridge,
        )?;
        {
            let sess = core.sessions.get_mut(&s).unwrap();
            let [c, la, a, lact] = times;
            sess.created = c.unwrap_or(sess.created);
            sess.last_attached = la.unwrap_or(sess.last_attached);
            sess.activity = a.unwrap_or(sess.activity);
            sess.last_activity = lact.unwrap_or(sess.last_activity);
            sess.flags = flags;
        }
        if !core.sessions[&s].hidden() {
            seams::sessions_changed(core);
        }
        if let Some(g) = group {
            let g = objects::session::group_find(core, &g)
                .unwrap_or_else(|| objects::session::group_new(core, &g));
            objects::session::group_add(core, &g, s);
        }

        let n = o.u32()?;
        for _ in 0..n {
            let idx = o.u32()?;
            let t = TabId(o.u32()?);
            let wlflags = o.u32()?;
            if core.tab(t).is_none() || core.sessions[&s].tabs.contains_key(&idx) {
                return Err(r.fail());
            }
            core.sessions.get_mut(&s).unwrap().tabs.insert(
                idx,
                crate::objects::session::Winlink {
                    tab: t,
                    flags: wlflags & !WINLINK_VISITED,
                },
            );
            objects::tab::link(core, t, s, idx);
        }
        let current = o.u32()?;
        let sess = core.sessions.get_mut(&s).unwrap();
        sess.current = if sess.tabs.contains_key(&current) {
            Some(current)
        } else {
            sess.tabs.keys().next().copied()
        };
        let n = o.u32()?;
        for _ in 0..n {
            let idx = o.u32()?;
            let sess = core.sessions.get_mut(&s).unwrap();
            if Some(idx) != sess.current {
                if let Some(wl) = sess.tabs.get_mut(&idx) {
                    if wl.flags & WINLINK_VISITED == 0 {
                        wl.flags |= WINLINK_VISITED;
                        sess.last.push(idx);
                    }
                }
            }
        }
        // The session's place in the sessions row comes last; a build without it kept
        // sessions in number order.
        let order = if o.left() >= 4 { o.u32()? } else { id };
        core.sessions.get_mut(&s).unwrap().order = order;
        let st = objects::state_mut(core);
        if order >= st.next_session_order {
            st.next_session_order = order + 1;
        }
        if core.sessions[&s].current.is_none() {
            return Err(r.fail());
        }
        Ok(())
    }

    /// upgrade_restore_client: a client keeps its connection, so it only sees its screen
    /// drawn again; attached once every part has restored.
    fn restore_client(&mut self, core: &mut crate::Core, r: &mut Reader<'_>) -> Result<(), String> {
        let mut o = r.obj()?;
        let rec = ClientRecord::read(&mut o, self.bridge)?;
        let c = seams::client_from_record(core, &rec).map_err(|e| {
            r.fail();
            e
        })?;
        // In a version 5 stream a tool's subscriptions follow, and after the old side panel a
        // window's drawing state: requests' and the window's parts take them in the bridge.
        if self.bridge
            && rec.flags & crate::server::client::flags::CLIENT_TOOL != 0
            && o.left() != 0
        {
            core.restore.handover.old_client_keep(c.0, o.rest());
            o.skip_rest();
        }
        skip_panel(&mut o)?;
        if self.bridge
            && rec.flags & crate::server::client::flags::CLIENT_CELLS != 0
            && o.left() != 0
        {
            core.restore.handover.old_client_keep(c.0, o.rest());
            o.skip_rest();
        }
        if core.session(SessionId(rec.session)).is_none() {
            return Ok(());
        }
        self.attaches.push(Attach {
            client: c,
            session: SessionId(rec.session),
            last: rec.last_session,
            flags: rec.flags,
        });
        Ok(())
    }

    /// upgrade_save: the stream for the new build, with handles that are its own.
    fn save_all(&mut self, core: &mut crate::Core, w: &mut Writer) -> Result<(), String> {
        let mut o = Writer::new();
        let (next_tab, next_pane) = objects::pane::next_ids(core);
        o.time(Some(core.start_time));
        o.u32(core.next.session);
        o.u32(next_tab);
        o.u32(next_pane);
        // Client numbers, carried from stream v6.
        o.u32(seams::next_client_id(core));
        // The client showing the session set's offer, which the new build shows it again
        // (ORD-114); an older reader leaves it, an older writer reads as none.
        o.str(super::set::offer_carry(core).as_deref());
        w.obj(&o);

        options::upgrade::save(core, Place::Server, w);
        options::upgrade::save(core, Place::GlobalSession, w);
        options::upgrade::save(core, Place::GlobalTab, w);
        save_environ(w, &core.environment);
        save_keys(core, w);
        objects::paste::upgrade_save(core, w);

        let tabs: Vec<TabId> = core.tabs.keys().copied().collect();
        w.u32(tabs.len() as u32);
        for t in tabs {
            self.save_window(core, w, t)
                .map_err(|_| "can't hand over a pane's console".to_string())?;
        }
        w.u32(core.sessions.len() as u32);
        for &s in core.sessions.keys() {
            Self::save_session(core, w, s);
        }
        let clients: Vec<ClientId> = core.clients.keys().copied().collect();
        w.u32(clients.len() as u32);
        for c in &clients {
            let rec = seams::client_record(core, *c)
                .map_err(|_| "can't hand over a client".to_string())?;
            let mut o = Writer::new();
            rec.write(&mut o);
            w.obj(&o);
        }

        // The command clients waiting on a channel, by number, and the channels signalled
        // with nobody waiting (cmd-wait-for.c).
        let waiting: Vec<(ClientId, String)> = clients
            .iter()
            .filter_map(|&c| seams::client_channel(core, c).map(|ch| (c, ch)))
            .collect();
        w.u32(waiting.len() as u32);
        for (c, ch) in &waiting {
            w.u32(c.0);
            w.str(Some(ch));
        }
        let woken = seams::channels_woken(core);
        w.u32(woken.len() as u32);
        for ch in &woken {
            w.str(Some(ch));
        }
        Ok(())
    }

    /// upgrade_restore_waits: the command clients the old build carried waiting on a channel,
    /// each waiting there again, and the channels signalled with nobody waiting.
    fn restore_waits(core: &mut crate::Core, r: &mut Reader<'_>) -> Result<(), String> {
        if r.left() == 0 {
            return Ok(());
        }
        let n = r.u32()? as usize;
        if n > r.left() {
            return Err(r.fail());
        }
        for _ in 0..n {
            let id = ClientId(r.u32()?);
            let name = r.str()?.ok_or_else(|| r.fail())?;
            if core.client(id).is_some() {
                seams::channel_carry(core, &name, id);
            }
        }
        let n = r.u32()? as usize;
        if n > r.left() {
            return Err(r.fail());
        }
        for _ in 0..n {
            let name = r.str()?.ok_or_else(|| r.fail())?;
            seams::channel_carry_woken(core, &name);
        }
        Ok(())
    }

    /// upgrade_attach_clients: each restored client attached to its session, as the old build
    /// had it.
    fn attach_clients(&mut self, core: &mut crate::Core) -> Result<(), String> {
        for a in std::mem::take(&mut self.attaches) {
            if core.client(a.client).is_none() || core.session(a.session).is_none() {
                continue;
            }
            seams::attach_restored(core, a.client, a.session, SessionId(a.last), a.flags).map_err(
                |e| {
                    seams::log_debug(&format!("upgrade_attach_clients: {e}"));
                    "can't take over the clients".to_string()
                },
            )?;
        }
        Ok(())
    }

    /// upgrade_stop_panes: stop reading every terminal and parse what was read, so the new
    /// server starts at the next byte; what the program hasn't taken is kept for the record.
    fn stop_panes(&mut self, core: &mut crate::Core) {
        let panes: Vec<PaneId> = core.panes.keys().copied().collect();
        for p in panes {
            let Some(pty) = core.panes.get_mut(&p).and_then(|wp| wp.pty.as_mut()) else {
                continue;
            };
            let stopped = pty.stop();
            if stopped.stalled {
                seams::log_event(
                    "upgrade-server hands over",
                    &[
                        ("step", "a pane's console didn't take its input in 5 s; what it hasn't taken goes to the new build"),
                        ("pane", &p.to_string()),
                    ],
                );
            }
            seams::log_debug(&format!(
                "upgrade: {p} stopped with {} bytes left, {} to send",
                stopped.output.len(),
                stopped.left.len()
            ));
            if !stopped.left.is_empty() {
                self.unsent.insert(p, stopped.left);
            }
            objects::pane::upgrade_feed(core, p, stopped.output);
        }
    }

    /// upgrade_resume_panes: read each terminal again after a move that didn't happen, giving
    /// it first what stop_panes kept.
    fn resume_panes(&mut self, core: &mut crate::Core) {
        let sender = core.reactor.sender();
        let panes: Vec<PaneId> = core.panes.keys().copied().collect();
        for p in panes {
            let kept = self.unsent.remove(&p);
            let Some(wp) = core.panes.get_mut(&p) else {
                continue;
            };
            let Some(pty) = wp.pty.as_mut() else { continue };
            if pty.resume(sender.clone()).is_err() {
                wp.flags |= crate::objects::pane::PANE_EXITED;
                continue;
            }
            if let Some(k) = kept {
                let _ = pty.write(&k);
            }
        }
    }

    /// upgrade_give_input: the terminal is read now; give its program what was kept for it,
    /// first.
    fn give_input(&mut self, core: &mut crate::Core, p: PaneId) {
        if let Some(data) = self.inputs.remove(&p) {
            seams::log_debug(&format!(
                "upgrade: {p} given {} bytes kept for it",
                data.len()
            ));
            objects::pane::write(core, p, &data);
        }
    }
}

/// upgrade_skip_panel: the side panel an older build kept for a client, read past and
/// dropped (AGT-49). A build from before the panel wrote nothing here.
fn skip_panel(o: &mut Reader<'_>) -> Result<(), String> {
    if o.left() == 0 || o.u32()? == 0 {
        return Ok(());
    }
    for _ in 0..5 {
        o.u32()?; // source pane, tabs, top, choice, focused
    }
    o.str()?; // generation
    o.str()?; // title
    let count = o.u32()? as usize;
    if count > o.left() {
        return Err(o.fail());
    }
    for _ in 0..count {
        o.str()?;
        if o.u32()? != 0 {
            get_key(o)?;
        }
        o.str()?;
        o.str()?;
    }
    Ok(())
}

/// A client's record (upgrade_save_client's fields), which S6 makes from a client and a
/// client from; the connections are the new build's own copies.
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct ClientRecord {
    /// Windows: the connection's WSAPROTOCOL_INFOW, and its terminal's if it has one. Unix:
    /// the descriptors at the same numbers.
    pub peer: Vec<u8>,
    pub peer_fd: u32,
    pub tty: Option<Vec<u8>>,
    pub tty_fd: Option<u32>,
    pub out_fd: Option<u32>,
    pub flags: u64,
    pub pid: u32,
    pub term_name: Option<String>,
    pub term_features: u32,
    pub term_type: Option<String>,
    pub term_caps: Vec<String>,
    pub ttyname: Option<String>,
    pub cwd: Option<String>,
    pub environment: Vec<(String, Option<String>, u32)>,
    pub created: Option<std::time::SystemTime>,
    pub activity: Option<std::time::SystemTime>,
    pub sx: u32,
    pub sy: u32,
    pub xpixel: u32,
    pub ypixel: u32,
    pub theme: u32,
    pub session: u32,
    pub last_session: u32,
    pub pause_age: u32,
    /// Control mode's own record (never in the world: no control clients).
    pub control: Option<Vec<u8>>,
    /// The terminal's reported colours, -1 unknown.
    pub fg: i32,
    pub bg: i32,
    /// Its number; a v5 record has none.
    pub id: Option<u32>,
}

impl ClientRecord {
    pub fn write(&self, o: &mut Writer) {
        if cfg!(windows) {
            o.data(&self.peer);
            o.u32(self.tty.is_some() as u32);
            if let Some(t) = &self.tty {
                o.data(t);
            }
        } else {
            o.u32(self.peer_fd);
            o.u32(self.tty_fd.is_some() as u32);
            if let Some(fd) = self.tty_fd {
                o.u32(fd);
            }
            o.u32(self.out_fd.is_some() as u32);
            if let Some(fd) = self.out_fd {
                o.u32(fd);
            }
        }
        o.u64(self.flags);
        o.u32(self.pid);
        o.str(self.term_name.as_deref());
        o.u32(self.term_features);
        o.str(self.term_type.as_deref());
        o.u32(self.term_caps.len() as u32);
        for c in &self.term_caps {
            o.str(Some(c));
        }
        o.str(self.ttyname.as_deref());
        o.str(self.cwd.as_deref());
        let mut env = Writer::new();
        env.u32(self.environment.len() as u32);
        for (name, value, flags) in &self.environment {
            env.str(Some(name));
            env.str(value.as_deref());
            env.u32(*flags);
        }
        o.obj(&env);
        o.time(self.created);
        o.time(self.activity);
        o.u32(self.sx);
        o.u32(self.sy);
        o.u32(self.xpixel);
        o.u32(self.ypixel);
        o.u32(self.theme);
        o.u32(self.session);
        o.u32(self.last_session);
        o.u32(self.pause_age);
        o.u32(self.control.is_some() as u32);
        if let Some(c) = &self.control {
            o.bytes.extend_from_slice(c);
        }
        // Written one up so an older writer's zero reads as unknown.
        o.u32((self.fg + 1) as u32);
        o.u32((self.bg + 1) as u32);
        o.u32(self.id.unwrap_or(0));
    }

    /// Reads a record; `bridge` for a v5 one, which has no number.
    pub fn read(o: &mut Reader<'_>, bridge: bool) -> Result<ClientRecord, String> {
        let mut c = ClientRecord::default();
        if cfg!(windows) {
            c.peer = o.data()?;
            if o.u32()? != 0 {
                c.tty = Some(o.data()?);
            }
        } else {
            c.peer_fd = o.u32()?;
            if o.u32()? != 0 {
                c.tty_fd = Some(o.u32()?);
            }
            if o.u32()? != 0 {
                c.out_fd = Some(o.u32()?);
            }
        }
        c.flags = o.u64()?;
        c.pid = o.u32()?;
        c.term_name = o.str()?;
        c.term_features = o.u32()?;
        c.term_type = o.str()?;
        let ncaps = o.u32()? as usize;
        if ncaps > o.left() {
            return Err(o.fail());
        }
        for _ in 0..ncaps {
            c.term_caps.push(o.str()?.unwrap_or_default());
        }
        c.ttyname = o.str()?;
        c.cwd = o.str()?;
        let mut env = o.obj()?;
        let n = env.u32()?;
        for _ in 0..n {
            let name = env.str()?;
            let value = env.str()?;
            let flags = env.u32()?;
            if let Some(name) = name {
                c.environment.push((name, value, flags));
            }
        }
        c.created = o.time()?;
        c.activity = o.time()?;
        c.sx = o.u32()?;
        c.sy = o.u32()?;
        c.xpixel = o.u32()?;
        c.ypixel = o.u32()?;
        c.theme = o.u32()?;
        c.session = o.u32()?;
        c.last_session = o.u32()?;
        c.pause_age = o.u32()?;
        if o.u32()? != 0 {
            // Control mode is not in the world (no caller): a control client's record can't be
            // read past, so the move fails rather than misread what follows.
            return Err(o.fail());
        }
        c.fg = o.u32()? as i32 - 1;
        c.bg = o.u32()? as i32 - 1;
        if !bridge {
            c.id = Some(o.u32()?);
        }
        Ok(c)
    }
}

/// upgrade_busy: what would be lost or cut off if the server changed hands now; each is
/// short-lived or ends when the person at the screen finishes with it.
pub fn busy(core: &crate::Core) -> Option<String> {
    if super::set::restoring(core) {
        return Some("a restore is running".into());
    }
    if !ordos_platform::pty::Pty::can_export() {
        return Some("panes use Windows' own console, not conpty.dll".into());
    }
    if seams::jobs_running(core) {
        return Some("a command started by tmux is still running".into());
    }
    if seams::pending_ttys(core) {
        return Some("a client is connecting".into());
    }
    // Panes first: a client running a command is often the one asking for the status, and
    // would hide what holds the move.
    for (p, wp) in &core.panes {
        let reason = if !seams::copy_carries(core, *p) {
            Some(format!("pane {p} is in {}", seams::mode_name(core, *p)))
        } else if wp.pipe.is_some() {
            Some(format!("pane {p} is piped"))
        } else if seams::draw_waiting(core, *p) {
            Some(format!("pane {p} is waiting to draw"))
        } else if wp.flags & crate::objects::pane::PANE_CLOSING != 0 {
            Some(format!("pane {p} is closing"))
        } else {
            None
        };
        if reason.is_some() {
            return reason;
        }
    }
    for c in core.clients.keys() {
        if let Some(reason) = client_busy(&seams::client_facts(core, *c)) {
            return Some(reason);
        }
    }
    None
}

/// What upgrade_busy asks of a client.
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct ClientFacts {
    pub name: String,
    /// Dead, exiting or suspended.
    pub closing: bool,
    pub tool: bool,
    /// A window asked for its clipboard (OSC 52 query or input requests waiting).
    pub clipboard_asked: bool,
    pub attached: bool,
    /// The channel it waits on, if that is all it waits on.
    pub waits_on_channel: bool,
    pub connecting: bool,
    /// "popup" or "menu" over it.
    pub overlay: Option<&'static str>,
    pub prompt: bool,
    pub key_table: String,
    pub reading_file: bool,
    pub sending_keys: bool,
}

/// upgrade_busy's client half, in the C's order.
pub fn client_busy(f: &ClientFacts) -> Option<String> {
    let n = &f.name;
    if f.closing {
        Some(format!("client {n} is closing"))
    } else if f.tool {
        None // a tool's request: requests' part says
    } else if f.clipboard_asked {
        Some(format!("window {n} is asked for its clipboard"))
    } else if !f.attached {
        // One waiting on a channel, and only that, is carried.
        (!f.waits_on_channel).then(|| "a tmux command is running".to_string())
    } else if f.connecting {
        Some(format!("client {n} is connecting"))
    } else if let Some(o) = f.overlay {
        Some(format!("client {n} has a {o} open"))
    } else if f.prompt {
        Some(format!("client {n} has a prompt open"))
    } else if f.key_table != "root" {
        Some(format!("client {n} is in key table {}", f.key_table))
    } else if f.reading_file {
        Some(format!("client {n} is reading a file"))
    } else if f.sending_keys {
        Some(format!("client {n} is sending keys"))
    } else {
        None
    }
}

impl handover::HandoverPart for SessionsPart {
    fn name(&self) -> &'static str {
        "sessions"
    }
    fn version(&self) -> u32 {
        1
    }
    fn oldest(&self) -> u32 {
        1
    }
    fn busy(&self, core: &crate::Core) -> Option<String> {
        busy(core)
    }
    /// sessions_prepare: every client sent what is queued for it, the prompt history saved.
    fn prepare(&mut self, core: &mut crate::Core) -> Result<(), String> {
        seams::flush_clients(core).map_err(|_| "a client is not reading".to_string())?;
        seams::save_prompt_history(core);
        Ok(())
    }
    /// sessions_quiesce.
    fn quiesce(&mut self, core: &mut crate::Core) -> Result<(), String> {
        seams::log_event(
            "upgrade-server hands over",
            &[("step", "stopping the panes' consoles")],
        );
        self.stop_panes(core);
        Ok(())
    }
    fn save(&mut self, core: &mut crate::Core, w: &mut Writer) -> Result<(), String> {
        self.save_all(core, w)
    }
    /// sessions_resume: the move failed: read the panes again and draw every client.
    fn resume(&mut self, core: &mut crate::Core) {
        self.resume_panes(core);
        let clients: Vec<ClientId> = core.clients.keys().copied().collect();
        for c in clients {
            // Its connection stopped being read as it was saved for the new build.
            if let Some(peer) = core.clients.get_mut(&c).and_then(|cl| cl.peer.as_mut()) {
                let _ = peer.conn.resume_reading();
            }
            seams::redraw_client(core, c);
        }
    }

    /// sessions_restore: version 1 of the part is laid out as a version 5 stream's body; the
    /// bridge reads the old build's stream with this.
    fn restore(
        &mut self,
        core: &mut crate::Core,
        r: &mut Reader<'_>,
        version: u32,
    ) -> Result<(), String> {
        self.bridge = handover::is_old(version);
        core.restore.upgrading = true;
        // This build's default key bindings are queued; set them first.
        while crate::command::queue::Queue::next(core, None) != 0 {}

        // A v5 stream starts with the platform's socket and pipes, which the platform's part
        // holds from v6.
        if self.bridge {
            let mut o = r.obj()?;
            let pipes = seams::read_pipes(&mut o, true)
                .map_err(|_| "can't take over the server's socket".to_string())?;
            seams::keep_pipes(core, pipes);
        }

        let mut o = r.obj()?;
        if let Some(t) = o.time()? {
            core.start_time = t;
        }
        let next_session = o.u32()?;
        let next_tab = o.u32()?;
        let next_pane = o.u32()?;
        let mut offer = None;
        if !self.bridge {
            let next = o.u32()?;
            seams::set_next_client_id(core, next);
            offer = o.str()?;
        }
        super::set::upgraded(core, offer);

        let options_failed = |_| "can't read the options".to_string();
        options::upgrade::restore(core, Place::Server, r, self.bridge).map_err(options_failed)?;
        if self.bridge && cfg!(windows) {
            // The platform's records and the low pipe, which the old build carried as hidden
            // options, go to the platform.
            for name in PLATFORM_OPTIONS {
                if let Some(o) =
                    options::options_at(core, Place::Server).and_then(|oo| oo.get_only(name))
                {
                    let text = options::to_string(o, None, false);
                    core.restore.handover.platform_set(name, &text);
                    let _ = options::remove_or_default(core, Place::Server, name, None);
                }
            }
            seams::pane_names_import(core);
            let low = options::options_at(core, Place::Server)
                .and_then(|oo| oo.get_only("@ordos-low-pipe"))
                .map(|o| super::set::strtoll(&options::to_string(o, None, false)) as u64)
                .unwrap_or(0);
            let _ = options::remove_or_default(core, Place::Server, "@ordos-low-pipe", None);
            seams::set_low_pipe(core, low);
        }
        options::upgrade::restore(core, Place::GlobalSession, r, self.bridge)
            .map_err(options_failed)?;
        options::upgrade::restore(core, Place::GlobalTab, r, self.bridge)
            .map_err(options_failed)?;
        // The old server's global environment replaces the one built from this process's,
        // which holds what was removed since; panes must not inherit TMUX_UPGRADE.
        let mut env = Environment::default();
        restore_environ(r, &mut env).map_err(options_failed)?;
        env.unset("TMUX_UPGRADE");
        core.environment = env;
        restore_keys(core, r, self.bridge).map_err(options_failed)?;
        objects::paste::upgrade_restore(core, r).map_err(options_failed)?;

        let n = r.u32()?;
        for _ in 0..n {
            self.restore_window(core, r)
                .map_err(|e| format!("can't rebuild the windows: {e}"))?;
        }
        let n = r.u32()?;
        for _ in 0..n {
            self.restore_session(core, r)
                .map_err(|e| format!("can't rebuild the sessions: {e}"))?;
        }
        objects::pane::set_next_ids(core, next_tab, next_pane);
        core.next.session = next_session;
        for (p, copy) in std::mem::take(&mut self.copies) {
            seams::copy_apply(core, p, copy);
        }

        let n = r.u32()?;
        for _ in 0..n {
            self.restore_client(core, r)
                .map_err(|e| format!("can't take over the clients: {e}"))?;
        }
        Self::restore_waits(core, r)
            .map_err(|e| format!("can't take over the waits on channels: {e}"))?;
        core.config_finished = true;
        seams::load_prompt_history(core);
        Ok(())
    }

    /// sessions_adopt: clients attached, and on Windows every pane's job held before the old
    /// build exits (a job whose last handle closes ends everything in it).
    fn adopt(&mut self, core: &mut crate::Core) -> Result<(), String> {
        self.attach_clients(core)?;
        if cfg!(windows) {
            let pids: Vec<u32> = core
                .panes
                .values()
                .filter(|wp| wp.pty.is_some())
                .filter_map(|wp| wp.pid)
                .collect();
            for pid in pids {
                seams::pane_job_keep(core, pid);
            }
        }
        Ok(())
    }

    /// sessions_start: the old server has gone; start reading, giving each program first what
    /// was kept for it, and ask each terminal again for what it reports.
    fn start(&mut self, core: &mut crate::Core) {
        let sender = core.reactor.sender();
        let panes: Vec<PaneId> = core.panes.keys().copied().collect();
        for p in panes {
            let Some(wp) = core.panes.get_mut(&p) else {
                continue;
            };
            let Some(pty) = wp.pty.as_mut() else { continue };
            if pty.resume(sender.clone()).is_err() {
                wp.flags |= crate::objects::pane::PANE_EXITED;
                continue;
            }
            self.give_input(core, p);
            seams::process_watch(core, p);
        }
        self.inputs.clear();
        core.restore.handover.old_clear();
        seams::recalculate_sizes(core);
        let clients: Vec<ClientId> = core.clients.keys().copied().collect();
        for c in clients {
            seams::redraw_client(core, c);
            seams::send_terminal_requests(core, c);
        }
        core.restore.upgrading = false;
    }

    /// sessions_moved: programs.conf and the starts queued only now, with the options the old
    /// build carried; the set written; each tab's focus told.
    fn moved(&mut self, core: &mut crate::Core) {
        core.raise(crate::events::Event::DefaultsLate);
        super::set::changed(core);
        super::set::moved(core);
        let tabs: Vec<TabId> = core.tabs.keys().copied().collect();
        for t in tabs {
            objects::tab::update_focus(core, t);
        }
    }
}

impl handover::HandoverPart for PlatformPart {
    fn name(&self) -> &'static str {
        "platform"
    }
    fn version(&self) -> u32 {
        1
    }
    fn oldest(&self) -> u32 {
        1
    }
    /// platform_part_save: the socket and pipes copied into the new build, then the
    /// platform's records, which this build carries on keeping its own of.
    fn save(&mut self, core: &mut crate::Core, w: &mut Writer) -> Result<(), String> {
        let pipes = seams::export_pipes(core)
            .map_err(|_| "can't hand over the server's socket".to_string())?;
        seams::write_pipes(w, &pipes);
        if !cfg!(windows) {
            if let Some(fd) = std::str::from_utf8(&pipes.listen)
                .ok()
                .and_then(|s| s.parse().ok())
            {
                core.restore.handover.keep_fd(fd);
            }
        } else {
            // The jobs' completion port, which they tell and no other, with the process records
            // and the moved panes' jobs that tell another server's (win32_pane_names_export).
            core.restore.handover.platform.clear();
            seams::pane_names_export(core);
        }
        let records: Vec<(String, String)> =
            core.restore.handover.platform.clone().into_iter().collect();
        w.u32(records.len() as u32);
        for (name, value) in &records {
            w.str(Some(name));
            w.str(Some(value));
        }
        core.restore.handover.platform.clear();
        Ok(())
    }
    fn resume(&mut self, core: &mut crate::Core) {
        seams::resume_pipes(core);
    }
    /// platform_part_restore: in the bridge, sessions reads them where a v5 stream has them.
    fn restore(
        &mut self,
        core: &mut crate::Core,
        r: &mut Reader<'_>,
        version: u32,
    ) -> Result<(), String> {
        if handover::is_old(version) {
            return Ok(());
        }
        let pipes = seams::read_pipes(r, false)
            .map_err(|_| "can't take over the server's socket".to_string())?;
        self.pipes = Some(pipes);
        let n = r.u32()? as usize;
        if n > r.left() {
            return Err("can't read the platform's records".into());
        }
        for _ in 0..n {
            let name = r.str()?;
            let value = r.str()?;
            if let (Some(n), Some(v)) = (name, value) {
                core.restore.handover.platform_set(&n, &v);
            }
        }
        seams::pane_names_import(core);
        Ok(())
    }
    /// platform_part_adopt: the discovery pipes taken over.
    fn adopt(&mut self, core: &mut crate::Core) -> Result<(), String> {
        match self.pipes.take() {
            Some(p) => seams::import_pipes(core, p)
                .map_err(|_| "can't take over the discovery pipe".to_string()),
            None => match seams::taken_pipes(core) {
                Some(p) => seams::import_pipes(core, p)
                    .map_err(|_| "can't take over the discovery pipe".to_string()),
                None => Ok(()),
            },
        }
    }
}

/// server_upgrade_register: the core's own parts, registered as the server starts.
pub fn register(registry: &mut crate::registry::Registry) {
    registry.part(Box::new(PlatformPart::default()));
    registry.part(Box::new(SessionsPart::default()));
}

/// server_upgrade_export_pane: one pane moved to another server (`pane export`). The pane is
/// written as the move hands it on, its terminal already copied into the other server
/// (`pid`), to a file `pane split -M` reads there; the pane left here says where its
/// program went. Windows only.
pub fn export_pane(core: &mut crate::Core, p: PaneId, pid: u32, path: &str) -> Result<(), String> {
    if !cfg!(windows) {
        return Err("moving a pane is only on Windows".into());
    }
    if !ordos_platform::pty::Pty::can_export() {
        return Err("this build's consoles can't be handed on".into());
    }
    let running = core
        .pane(p)
        .is_some_and(|wp| wp.pty.is_some() && wp.flags & crate::objects::pane::PANE_EXITED == 0);
    if !running {
        return Err("the pane's program isn't running".into());
    }
    let saved_child = core.restore.handover.child;
    core.restore.handover.child = handover::Child {
        pid: Some(pid),
        process: None,
    };
    objects::pane::reset_mode_all(core, p);
    let mut part = SessionsPart::default();
    part.stop_panes_one(core, p);
    let mut w = Writer::new();
    w.str(Some(PANE_MAGIC));
    w.u32(PANE_VERSION);
    let saved = part.save_pane(core, &mut w, p).is_ok();
    core.restore.handover.child = saved_child;
    // The pane's job goes with it (kb ordos-container-is-lifetime).
    let job = if saved {
        seams::pane_job_hand(core, p, pid).ok()
    } else {
        None
    };
    if saved {
        w.str(Some(job.as_ref().map_or("", |j| j.0.as_str())));
        w.u64(job.as_ref().map_or(0, |j| j.1));
    }
    let written = saved && std::fs::write(path, &w.bytes).is_ok();
    if saved && !written {
        let _ = std::fs::remove_file(path);
    }
    if let (Some(job), false) = (&job, written) {
        // Not moved after all: take the job back, close the copy given.
        seams::pane_job_take_back(core, p, pid, job);
    }
    if !saved || !written {
        part.resume_panes(core);
        return Err(if !saved {
            format!("can't hand the console to process {pid}")
        } else {
            format!("can't write {path}")
        });
    }

    // The program is the other server's: let it go without ending it.
    let wp = core.panes.get_mut(&p).unwrap();
    if let Some(pty) = wp.pty.take() {
        pty.forget();
    }
    wp.pid = None;
    wp.status = ordos_platform::process::ExitStatus::Exited(0);
    wp.flags |= crate::objects::pane::PANE_EXITED | crate::objects::pane::PANE_STATUSREADY;
    options::set_number(core, Place::Pane(p), "remain-on-exit", 1);
    options::set_string(
        core,
        Place::Pane(p),
        "remain-on-exit-format",
        false,
        &format!("Moved to the tmux server with process {pid}"),
    );
    seams::destroy_pane(core, p);
    Ok(())
}

impl SessionsPart {
    /// upgrade_stop_pane for one pane.
    fn stop_panes_one(&mut self, core: &mut crate::Core, p: PaneId) {
        let Some(pty) = core.panes.get_mut(&p).and_then(|wp| wp.pty.as_mut()) else {
            return;
        };
        let stopped = pty.stop();
        if !stopped.left.is_empty() {
            self.unsent.insert(p, stopped.left);
        }
        objects::pane::upgrade_feed(core, p, stopped.output);
    }
}

/// server_upgrade_import_pane: make `p`, a pane `pane split` has just made with nothing in
/// it, the pane `pane export` wrote to `path`, at p's size.
pub fn import_pane(core: &mut crate::Core, p: PaneId, path: &str) -> Result<(), String> {
    if !cfg!(windows) {
        return Err("moving a pane is only on Windows".into());
    }
    let (sx, sy) = core.pane(p).map(|wp| (wp.sx, wp.sy)).ok_or("no pane")?;
    let data = std::fs::read(path).map_err(|e| format!("{path}: {e}"))?;
    if data.is_empty() {
        return Err(format!("{path} is empty"));
    }
    let mut r = Reader::new(&data);
    let magic = r.str().ok().flatten();
    let version = r.u32().unwrap_or(0);
    if magic.as_deref() != Some(PANE_MAGIC) || version != PANE_VERSION {
        return Err(format!("{path} is not a pane this build can take"));
    }
    let mut part = SessionsPart::default();
    let ok = (|| -> Result<(), String> {
        let mut o = r.obj()?;
        o.u32()?;
        part.read_pane(core, &mut o, p, true)
    })()
    .is_ok();
    // The pane's job, handed with it: hold it before anything else.
    let job = r.str().ok().flatten();
    let job_handle = r.u64().unwrap_or(0);
    let pid = core.pane(p).and_then(|wp| wp.pid);
    if ok && !r.failed() {
        if let Some(pid) = pid {
            seams::pane_job_take(core, pid, job.as_deref().unwrap_or(""), job_handle);
        }
    }
    let sender = core.reactor.sender();
    let resumed = ok
        && core
            .panes
            .get_mut(&p)
            .and_then(|wp| wp.pty.as_mut())
            .is_some_and(|pty| pty.resume(sender).is_ok());
    if !resumed {
        if let Some(mut pty) = core.panes.get_mut(&p).and_then(|wp| wp.pty.take()) {
            pty.close();
        }
        return Err("can't take over the pane's console".into());
    }
    part.give_input(core, p);
    seams::process_watch(core, p);
    for (q, copy) in std::mem::take(&mut part.copies) {
        seams::copy_apply(core, q, copy);
    }
    objects::pane::resize(core, p, sx, sy);
    Ok(())
}

#[cfg(test)]
mod tests;
