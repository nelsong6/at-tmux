//! The move's own part of the hand-over (server-move.c's move_part; interfaces.md 4.2): the
//! world's last move number, the answer the old build hands the new one ("<move> <hex>"), and
//! the windows the new build starts ("<pid>\t<words>" lines), each none when there is none.
//! A build before parts carried them as the server options @ordos-move-id,
//! @ordos-move-answer and @ordos-move-window, which the bridge takes and removes.
//!
//! Version 2 (ORD-64) carries a fourth string: the roles that move themselves the sessions
//! role's move didn't wait for (ORD-46; World::pendings_text's lines), and the answer as it
//! stands at the hand-over, since such a role may have answered after the move first saved it.
//! Version 1 (three strings) is still read.

use crate::world::World;
use ordos_sessions::restore::handover::{self, HandoverPart, Reader, Writer};
use ordos_sessions::Core;

pub struct MovePart;

/// The carried strings as the part writes them (move_part_save): the move's number, its answer,
/// the windows to start, and the roles that move themselves (`pendings`, version 2).
pub fn save(w: &mut Writer, world: &World, pendings: Option<&str>) {
    w.str(world.carried_id.as_deref());
    w.str(world.carried_answer.as_deref());
    w.str(world.carried_window.as_deref());
    w.str(pendings);
}

/// Reads them back (move_part_restore's stream half): the fourth string from version 2.
pub fn read(r: &mut Reader<'_>, world: &mut World, version: u32) -> Result<(), String> {
    let read = |r: &mut Reader<'_>| r.str().map_err(|_| "can't read the move's answer".to_string());
    world.carried_id = read(r)?;
    world.carried_answer = read(r)?;
    world.carried_window = read(r)?;
    if version >= 2 {
        world.carried_pendings = read(r)?;
    }
    Ok(())
}

/// The bridge: the options an older build carried them in, then removed
/// (move_part_take_option).
fn take_option(core: &mut Core, name: &str) -> Option<String> {
    use ordos_sessions::options::{self, Place};
    options::get_item(core, Place::Server, name)?;
    let value = options::get_string(core, Place::Server, name).to_string();
    let _ = options::remove_or_default(core, Place::Server, name, None);
    Some(value)
}

impl HandoverPart for MovePart {
    fn name(&self) -> &'static str {
        "move"
    }
    fn version(&self) -> u32 {
        2
    }
    fn oldest(&self) -> u32 {
        1
    }
    fn save(&mut self, core: &mut Core, w: &mut Writer) -> Result<(), String> {
        // The answer as it stands, once roles that move themselves may have answered since
        // the move first saved it; and those still pending, from the run handing over.
        let pendings = crate::with_world(core, |world, host| {
            if world.handing_over && !world.last_done {
                if let Some((_, m)) = &world.last {
                    world.carried_answer = Some(crate::world::answer_text(m));
                }
            }
            let ri = world.handing_run.and_then(|n| world.runs.iter().position(|r| r.n == n));
            ri.and_then(|ri| world.pendings_text(host, ri))
        });
        save(w, core.piece_or_default::<World>(), pendings.as_deref());
        Ok(())
    }
    fn failed(&mut self, core: &mut Core, cause: &str) {
        crate::with_world(core, |world, host| world.upgrade_failed(host, cause));
    }
    fn restore(&mut self, core: &mut Core, r: &mut Reader<'_>, version: u32) -> Result<(), String> {
        let mut world = std::mem::take(core.piece_or_default::<World>());
        world.carried_id = None;
        world.carried_answer = None;
        world.carried_window = None;
        world.carried_pendings = None;
        let result = if handover::is_old(version) {
            world.carried_id = take_option(core, "@ordos-move-id");
            world.carried_answer = take_option(core, "@ordos-move-answer");
            world.carried_window = take_option(core, "@ordos-move-window");
            Ok(())
        } else {
            read(r, &mut world, version)
        };
        core.set_piece(world);
        result
    }
    fn moved(&mut self, core: &mut Core) {
        crate::with_world(core, |world, host| world.restored(host));
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    /// The part's bytes are the C's: four strings at version 2, none as u32::MAX; a version 1
    /// part (three strings) reads with no pendings.
    #[test]
    fn the_part_is_four_strings_as_the_c_writes_them() {
        let mut world = World {
            carried_id: Some("4".into()),
            carried_answer: None,
            carried_window: Some("12\tw\n".into()),
            ..Default::default()
        };
        let mut w = Writer::new();
        save(&mut w, &world, Some("7\t"));
        let mut want = vec![1, 0, 0, 0, b'4', 0xff, 0xff, 0xff, 0xff, 5, 0, 0, 0];
        want.extend_from_slice(b"12\tw\n");
        want.extend_from_slice(&[2, 0, 0, 0, b'7', b'\t']);
        assert_eq!(w.bytes, want);
        world.carried_id = None;
        world.carried_window = None;
        read(&mut Reader::new(&w.bytes), &mut world, 2).unwrap();
        assert_eq!(world.carried_id.as_deref(), Some("4"));
        assert_eq!(world.carried_answer, None);
        assert_eq!(world.carried_window.as_deref(), Some("12\tw\n"));
        assert_eq!(world.carried_pendings.as_deref(), Some("7\t"));
        // None is written as u32::MAX.
        let mut w = Writer::new();
        save(&mut w, &world, None);
        assert_eq!(w.bytes[w.bytes.len() - 4..], [0xff; 4]);
        // Version 1: three strings, nothing after them read.
        world.carried_pendings = None;
        let three = &want[..want.len() - 6];
        read(&mut Reader::new(three), &mut world, 1).unwrap();
        assert_eq!(world.carried_window.as_deref(), Some("12\tw\n"));
        assert_eq!(world.carried_pendings, None);
        // An empty part (a build's whose move carried nothing) reads as none, no error.
        read(&mut Reader::new(&[]), &mut world, 2).unwrap();
        assert_eq!(world.carried_id, None);
        assert_eq!(world.carried_pendings, None);
        assert!(read(&mut Reader::new(&[9, 0, 0, 0, b'x']), &mut world, 2).is_err());
    }
}
