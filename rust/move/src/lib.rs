//! The move (R5), from ordos/move's C: conductor.c (the order, the stream's frame, starting
//! the new build, the v5 reader for the cutover), server-move.c (`ordos move`: the roles
//! outside the sessions process, wait-move, the move's own part), cmd-upgrade-server.c (no
//! command of its own now: the sessions process moves only as `ordos move` names it).
//!
//! `ordos move` reaches the sessions role as a typed OrdosMove (the command role compares
//! records, ordos's src/moving.rs); its OS half (the new build's pipes) is
//! `ordos_platform::handover`.

/// `ordos move`'s command side (from ordos's launcher, kb world-root-holds-no-code).
pub mod command;
pub mod conductor;
mod core_host;
pub mod host;
pub mod part;
#[cfg(test)]
mod tests;
pub mod world;

use at_language::request::Request;
use conductor::Conductor;
use host::{Host, Started};
use ordos_sessions::command::queue::Item;
use ordos_sessions::command::{CmdResult, CommandEntry, TargetKind};
use ordos_sessions::registry::Registry;
use ordos_sessions::Core;
use world::World;

pub use core_host::CoreHost;

/// The move's timers, by their kind in Source::Timer: n 0 is the conductor's move, any other
/// a world token (world::token).
pub const TIMER: u8 = 0x50;

/// Something told the move while one of its own calls ran (a roles watch delivered at once,
/// a menu answered as the move closed it): run once that call is done, in order, so the move
/// is never entered twice.
enum Later {
    Told(host::Token, Started),
    Notice(host::Token, Option<usize>, ordos_platform::keys::KeyCode),
    StartAsked(u32, u64, String),
}

/// Whether one of the move's calls runs, and what was told meanwhile.
#[derive(Default)]
struct Deferred {
    busy: bool,
    later: Vec<Later>,
}

/// Runs f with the world's state taken out of the core and a host over it, then anything
/// told meanwhile; the sessions role's own move it asked for goes to the conductor after.
pub fn with_world<R>(core: &mut Core, f: impl FnOnce(&mut World, &mut dyn Host) -> R) -> R {
    with_world_item(core, None, f)
}

fn with_world_item<R>(
    core: &mut Core,
    item: Option<&mut Item>,
    f: impl FnOnce(&mut World, &mut dyn Host) -> R,
) -> R {
    let outer = std::mem::replace(&mut core.piece_or_default::<Deferred>().busy, true);
    let mut world = std::mem::take(core.piece_or_default::<World>());
    let r = {
        let mut host = CoreHost::new(core, item);
        f(&mut world, &mut host)
    };
    // What was told meanwhile, in order, each with the world in hand.
    if !outer {
        loop {
            let later = std::mem::take(&mut core.piece_or_default::<Deferred>().later);
            if later.is_empty() {
                break;
            }
            for l in later {
                let mut host = CoreHost::new(core, None);
                match l {
                    Later::Told(t, ss) => world.told(&mut host, t, &ss),
                    Later::Notice(t, chosen, key) => {
                        if let Some((world::Tell::NoticeChoice, n)) = world::untoken(t) {
                            world.notice_choice(&mut host, n, chosen.is_some(), key);
                        }
                    }
                    Later::StartAsked(caller, id, cause) => world.start_asked(&mut host, caller, id, &cause),
                }
            }
        }
        core.piece_or_default::<Deferred>().busy = false;
    }
    let upgrade = world.upgrade.take();
    core.set_piece(world);
    if let Some(exe) = upgrade {
        // Checked already (conductor::check_file): it can't fail here.
        let _ = with_conductor(core, |c, host| c.request(host, &exe));
    }
    r
}

/// Tells the world, now or once the call running has finished.
fn tell(core: &mut Core, later: Later) {
    let d = core.piece_or_default::<Deferred>();
    if d.busy {
        d.later.push(later);
        return;
    }
    with_world(core, |w, host| match later {
        Later::Told(t, ss) => w.told(host, t, &ss),
        Later::Notice(t, chosen, key) => {
            if let Some((world::Tell::NoticeChoice, n)) = world::untoken(t) {
                w.notice_choice(host, n, chosen.is_some(), key);
            }
        }
        Later::StartAsked(caller, id, cause) => w.start_asked(host, caller, id, &cause),
    });
}

/// The same for the conductor's state.
pub fn with_conductor<R>(core: &mut Core, f: impl FnOnce(&mut Conductor, &mut dyn Host) -> R) -> R {
    let mut c = std::mem::take(core.piece_or_default::<Conductor>());
    let r = {
        let mut host = CoreHost::new(core, None);
        f(&mut c, &mut host)
    };
    core.set_piece(c);
    r
}

/// One of the move's timers went off (S6's loop, for Source::Timer of kind [`TIMER`]).
pub fn timer(core: &mut Core, n: u32) {
    if n == 0 {
        with_conductor(core, |c, host| c.run_now(host));
    } else {
        told(core, n as u64, &Started::default());
    }
}

/// What the world tells one of the move's tokens (a roles watch, R1).
pub fn told(core: &mut Core, token: host::Token, ss: &Started) {
    tell(core, Later::Told(token, ss.clone()));
}

/// A notice's menu was answered (S8b's centred menu): the line chosen, or none, and the key.
pub fn notice_answered(core: &mut Core, token: host::Token, chosen: Option<usize>, key: ordos_platform::keys::KeyCode) {
    tell(core, Later::Notice(token, chosen, key));
}

/// A tool asked the world to start a program it marked as its mover (roles' tool start, R1):
/// its instance, or 0 and why it couldn't start.
pub fn start_asked(core: &mut Core, caller: u32, id: u64, cause: &str) {
    tell(core, Later::StartAsked(caller, id, cause.to_string()));
}

/// The same in roles' listener shape (commands::ToolStartListener), for
/// `ordos_roles::commands::tool_start_listen(core, ordos_move::tool_start_asked)`.
pub fn tool_start_asked(core: &mut Core, caller: u32, id: u64, cause: Option<&str>) {
    start_asked(core, caller, id, cause.unwrap_or(""));
}

/// #{server_upgrade}: "", "waiting[: reason]" or "failed: reason".
fn format_status(core: &Core, _: &ordos_sessions::format::Context) -> Option<String> {
    Some(core.piece::<Conductor>().map_or("", |c| c.status()).to_string())
}

/// `ordos move` (move-world).
static MOVE: CommandEntry = CommandEntry {
    piece: "move",
    noun: "ordos",
    verb: "move",
    old_name: Some("move-world"),
    alias: None,
    usage: "[-c changed-role] [-k kept-role] [-m message-role] [-t told-role] [-C connected-role] [-n notice-seconds] [-w front|behind] folder",
    target: TargetKind::None,
    flags: 0,
    exec: exec_move,
};

/// `ordos wait-move`.
static WAIT_MOVE: CommandEntry = CommandEntry {
    piece: "move",
    noun: "ordos",
    verb: "wait-move",
    old_name: Some("wait-move"),
    alias: None,
    usage: "move",
    target: TargetKind::None,
    flags: 0,
    exec: exec_wait_move,
};

fn exec_move(core: &mut Core, item: &mut Item) -> CmdResult {
    let Some(Request::OrdosMove(req)) = item.request().cloned() else {
        return CmdResult::Error;
    };
    let id = item.id;
    match with_world_item(core, Some(item), |w, host| w.move_world(host, id, &req)) {
        Ok(true) => CmdResult::Wait,
        Ok(false) => CmdResult::Normal,
        Err(e) => {
            item.error(&e);
            CmdResult::Error
        }
    }
}

fn exec_wait_move(core: &mut Core, item: &mut Item) -> CmdResult {
    let Some(Request::OrdosWaitMove(req)) = item.request().cloned() else {
        return CmdResult::Error;
    };
    let id = item.id;
    match with_world_item(core, Some(item), |w, host| w.wait_move(host, id, req.r#move)) {
        Ok(true) => CmdResult::Wait,
        Ok(false) => CmdResult::Normal,
        Err(e) => {
            item.error(&e);
            CmdResult::Error
        }
    }
}

/// A tool's WaitMove, held without a queue (waits.rs).
struct MoveWaiter;

impl ordos_sessions::waits::Waiter for MoveWaiter {
    fn handles(&self, on: &ordos_sessions::waits::WaitOn) -> bool {
        matches!(on, ordos_sessions::waits::WaitOn::Move(_))
    }
    fn wait(&mut self, core: &mut Core, ticket: u64, on: &ordos_sessions::waits::WaitOn) -> ordos_sessions::waits::Waited {
        use ordos_sessions::waits::{WaitOn, Waited};
        let WaitOn::Move(id) = on else {
            return Waited::Now(Err("not a move".into()));
        };
        match with_world(core, |w, _| w.wait(*id, ticket)) {
            Ok(Some(m)) => Waited::Now(Ok(core_host::move_answer(m))),
            Ok(None) => Waited::Later,
            Err(why) => Waited::Now(Err(why)),
        }
    }
    /// A WaitMove the old build held, carried here with its tool's connection
    /// (server_move_wait_carried): held for its move, which this build learns once it has
    /// taken over.
    fn carried(&mut self, core: &mut Core, ticket: u64, on: &ordos_sessions::waits::WaitOn) {
        if let ordos_sessions::waits::WaitOn::Move(id) = on {
            let id = *id;
            with_world(core, |w, _| w.wait_carried(id, ticket));
        }
    }
    fn cancel(&mut self, core: &mut Core, ticket: u64) {
        with_world(core, |w, _| w.wait_cancel(ticket));
    }
}

/// The move's registrations with the core (move_register), before the server starts: the
/// server's start from a handed-over state, the end of each loop pass, #{server_upgrade},
/// its commands, its part, its waits and a client's end.
pub fn register(registry: &mut Registry) {
    registry.restore = Some(|core| conductor::restore(&mut CoreHost::new(core, None)));
    registry.listen(Box::new(|core, event| match event {
        // After the pass's queues have run (move_on_loop_done): a request a client sent this
        // pass is answered by now, not counted as running.
        ordos_sessions::events::Event::LoopDone => with_conductor(core, |c, host| c.loop_pass(host)),
        ordos_sessions::events::Event::ClientLost(c) => {
            let c = *c;
            with_world(core, |w, host| w.client_lost(host, c))
        }
        _ => {}
    }));
    registry.formats.push(("server_upgrade", format_status));
    registry.share_noun("ordos");
    for entry in [&MOVE, &WAIT_MOVE] {
        if let Err(e) = registry.command("move", entry) {
            panic!("{e}");
        }
    }
    registry.part(Box::new(part::MovePart));
    registry.waiters.push(Box::new(MoveWaiter));
    registry.timers.push((TIMER, timer));
}
