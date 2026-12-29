//! Paste buffers (paste.c): named or automatic, newest first. A buffer's data is bytes, not
//! necessarily text. Automatic buffers (`buffer0`, ...) are kept to `buffer-limit`, the
//! oldest freed first; a named one is never freed for room.

use crate::core::Core;
use std::collections::BTreeMap;

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct PasteBuffer {
    pub name: String,
    pub data: Vec<u8>,
    /// Seconds since the epoch.
    pub created: u64,
    pub automatic: bool,
    /// Higher is newer.
    pub order: u32,
}

#[derive(Default, Clone, Debug)]
pub struct PasteBuffers {
    /// By name.
    pub buffers: BTreeMap<String, PasteBuffer>,
    pub next_index: u32,
    pub next_order: u32,
    pub num_automatic: u32,
}

fn now() -> u64 {
    std::time::SystemTime::now()
        .duration_since(std::time::UNIX_EPOCH)
        .map_or(0, |d| d.as_secs())
}

impl PasteBuffers {
    /// Names newest first (paste_walk's order).
    pub fn walk(&self) -> Vec<&PasteBuffer> {
        let mut v: Vec<&PasteBuffer> = self.buffers.values().collect();
        v.sort_by(|a, b| b.order.cmp(&a.order));
        v
    }

    pub fn is_empty(&self) -> bool {
        self.buffers.is_empty()
    }

    /// The newest automatic buffer (paste_get_top).
    pub fn top(&self) -> Option<&PasteBuffer> {
        self.walk().into_iter().find(|pb| pb.automatic)
    }

    /// paste_get_name: none for an empty name.
    pub fn get(&self, name: &str) -> Option<&PasteBuffer> {
        if name.is_empty() {
            return None;
        }
        self.buffers.get(name)
    }

    fn remove(&mut self, name: &str) -> Option<PasteBuffer> {
        let pb = self.buffers.remove(name)?;
        if pb.automatic {
            self.num_automatic -= 1;
        }
        Some(pb)
    }

    /// The name paste_add would give, advancing the index past names in use.
    fn next_name(&mut self, prefix: &str) -> String {
        loop {
            let name = format!("{prefix}{}", self.next_index);
            self.next_index = self.next_index.wrapping_add(1);
            if !self.buffers.contains_key(&name) {
                return name;
            }
        }
    }

    /// paste_make_sample: the start of a buffer as printable text, `...` when cut.
    pub fn sample(pb: &PasteBuffer) -> String {
        const WIDTH: usize = 200;
        let len = pb.data.len().min(WIDTH);
        let mut out =
            crate::objects::needs::strvis(&pb.data[..len], crate::objects::needs::VIS_SAMPLE);
        if pb.data.len() > WIDTH || out.len() > WIDTH {
            // strlcpy at buf + width: the visible text is cut there.
            let mut cut = WIDTH.min(out.len());
            while !out.is_char_boundary(cut) {
                cut -= 1;
            }
            out.truncate(cut);
            out.push_str("...");
        }
        out
    }
}

/// paste_free: a buffer goes, told as paste-buffer-deleted.
pub fn free(core: &mut Core, name: &str) {
    if core.buffers.remove(name).is_some() {
        crate::objects::notify::paste_buffer(core, name, true);
    }
}

/// paste_add: a new automatic buffer named `<prefix>N` ("buffer" by default), freeing the
/// oldest automatic ones past `buffer-limit`. Empty data adds nothing.
pub fn add(core: &mut Core, prefix: Option<&str>, data: Vec<u8>) {
    let prefix = prefix.unwrap_or("buffer");
    if data.is_empty() {
        return;
    }

    let limit = crate::objects::opts::server_number(core, "buffer-limit").max(0) as u32;
    // Oldest first, as RB_FOREACH_REVERSE walks the time tree.
    let mut oldest: Vec<(u32, String, bool)> = core
        .buffers
        .buffers
        .values()
        .map(|pb| (pb.order, pb.name.clone(), pb.automatic))
        .collect();
    oldest.sort_by(|a, b| a.0.cmp(&b.0));
    for (_, name, automatic) in oldest {
        if core.buffers.num_automatic < limit {
            break;
        }
        if automatic {
            free(core, &name);
        }
    }

    let name = core.buffers.next_name(prefix);
    let order = core.buffers.next_order;
    core.buffers.next_order = order.wrapping_add(1);
    core.buffers.num_automatic += 1;
    core.buffers.buffers.insert(
        name.clone(),
        PasteBuffer {
            name: name.clone(),
            data,
            created: now(),
            automatic: true,
            order,
        },
    );
    crate::objects::notify::paste_buffer(core, &name, false);
}

/// paste_rename: Err with why (wording kept). A buffer renamed is no longer automatic; one
/// already named `new` is freed.
pub fn rename(core: &mut Core, old: Option<&str>, new: Option<&str>) -> Result<(), String> {
    let old = match old {
        Some(o) if !o.is_empty() => o,
        _ => return Err("no buffer".into()),
    };
    let new = match new {
        Some(n) if !n.is_empty() => n,
        _ => return Err("new name is empty".into()),
    };
    if core.buffers.get(old).is_none() {
        return Err(format!("no buffer {old}"));
    }
    if old == new {
        return Ok(());
    }
    if core.buffers.get(new).is_some() {
        free(core, new);
    }

    let mut pb = core.buffers.remove(old).expect("checked above");
    pb.name = new.to_string();
    pb.automatic = false;
    core.buffers.buffers.insert(new.to_string(), pb);

    crate::objects::notify::paste_buffer(core, old, true);
    crate::objects::notify::paste_buffer(core, new, false);
    Ok(())
}

/// paste_set: add or replace a named buffer, or with no name an automatic one. Empty data
/// changes nothing.
pub fn set(core: &mut Core, data: Vec<u8>, name: Option<&str>) -> Result<(), String> {
    if data.is_empty() {
        return Ok(());
    }
    let Some(name) = name else {
        add(core, None, data);
        return Ok(());
    };
    if name.is_empty() {
        return Err("empty buffer name".into());
    }

    let order = core.buffers.next_order;
    core.buffers.next_order = order.wrapping_add(1);
    let pb = PasteBuffer {
        name: name.to_string(),
        data,
        created: now(),
        automatic: false,
        order,
    };

    if core.buffers.get(name).is_some() {
        free(core, name);
    }
    core.buffers.buffers.insert(name.to_string(), pb);
    crate::objects::notify::paste_buffer(core, name, false);
    Ok(())
}

/// paste_replace: new data, the rest kept.
pub fn replace(core: &mut Core, name: &str, data: Vec<u8>) {
    if let Some(pb) = core.buffers.buffers.get_mut(name) {
        pb.data = data;
        crate::objects::notify::paste_buffer(core, name, false);
    }
}

/// paste_upgrade_save: every buffer as it is, for the next build (one object: its length,
/// then the counters and the buffers newest first).
pub fn upgrade_save(core: &Core, w: &mut crate::restore::handover::Writer) {
    let mut o = crate::restore::handover::Writer::new();
    let all = core.buffers.walk();
    o.u32(core.buffers.next_index);
    o.u32(core.buffers.next_order);
    o.u32(all.len() as u32);
    for pb in all {
        o.str(Some(&pb.name));
        o.data(&pb.data);
        o.u64(pb.created);
        o.u32(pb.automatic as u32);
        o.u32(pb.order);
    }
    w.obj(&o);
}

/// paste_upgrade_restore: the buffers paste_upgrade_save wrote. A buffer that doesn't read
/// whole, or whose name is taken, is skipped.
pub fn upgrade_restore(
    core: &mut Core,
    r: &mut crate::restore::handover::Reader<'_>,
) -> Result<(), String> {
    let mut o = r.obj()?;
    core.buffers.next_index = o.u32()?;
    core.buffers.next_order = o.u32()?;
    let n = o.u32()?;
    for _ in 0..n {
        let name = o.str()?;
        let data = o.data()?;
        let created = o.u64()?;
        let automatic = o.u32()? != 0;
        let order = o.u32()?;
        let Some(name) = name else { continue };
        if core.buffers.get(&name).is_some() {
            continue;
        }
        if automatic {
            core.buffers.num_automatic += 1;
        }
        core.buffers.buffers.insert(
            name.clone(),
            PasteBuffer {
                name,
                data,
                created,
                automatic,
                order,
            },
        );
    }
    Ok(())
}
