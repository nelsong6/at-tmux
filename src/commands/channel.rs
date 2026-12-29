//! channel: wait, signal, lock, unlock (cmd-wait-for.c). A command client waits on a channel
//! by its queue item; a tool's Wait and LockChannel wait without holding its queue, as a
//! callback woken with true when the channel is signalled or its lock taken, and false when
//! the server ends. A move carries what nobody has taken yet (the signalled channels nobody
//! waited on) and a command client whose last command is a wait.

use super::outside::{self, Run};
use crate::command::{CmdResult, CommandEntry, TargetKind};
use crate::ids::ClientId;
use crate::Core;
use at_language::request::Request;
use std::collections::{BTreeMap, VecDeque};

/// What a waiter is woken with: true signalled (or the lock taken), false the server ends.
pub type Wake = Box<dyn FnOnce(&mut Core, bool)>;

/// Who waits (struct wait_item).
pub enum Waiter {
    /// A command's queue item, continued when woken.
    Item { id: u64, client: Option<ClientId> },
    /// A tool's (or a carried client's) callback, with the token it is cancelled by.
    Callback { token: u64, wake: Wake },
    /// A command client a move carried, waiting again on the new build
    /// (cmd_wait_for_carried_done's waiter).
    Carried { client: ClientId },
}

/// One channel (struct wait_channel).
#[derive(Default)]
pub struct Channel {
    pub locked: bool,
    pub woken: bool,
    /// Woken for every wait while the server holds it (cmd_wait_for_latch).
    pub latched: bool,
    pub waiters: VecDeque<Waiter>,
    pub lockers: VecDeque<Waiter>,
}

/// Every channel by name, sorted as strcmp sorts (the C's RB tree).
#[derive(Default)]
pub struct Channels {
    pub channels: BTreeMap<String, Channel>,
}

impl Channels {
    /// cmd_wait_for_add: a channel made if missing.
    fn add(&mut self, name: &str) -> &mut Channel {
        if !self.channels.contains_key(name) {
            outside::log_debug(&format!("add wait channel {name}"));
        }
        self.channels.entry(name.to_string()).or_default()
    }

    /// cmd_wait_for_remove: a channel nobody holds, nobody waits on and that was woken goes.
    fn remove(&mut self, name: &str) {
        let Some(wc) = self.channels.get(name) else {
            return;
        };
        if wc.locked || wc.latched || !wc.waiters.is_empty() || !wc.woken {
            return;
        }
        outside::log_debug(&format!("remove wait channel {name}"));
        self.channels.remove(name);
    }
}

fn channels(core: &mut Core) -> &mut Channels {
    &mut core.commands.channels
}

/// cmd_wait_for_wake: continues an item, or calls a callback.
fn wake(core: &mut Core, waiter: Waiter, done: bool) {
    match waiter {
        Waiter::Item { id, .. } => outside::continue_item(core, id),
        Waiter::Callback { wake, .. } => wake(core, done),
        Waiter::Carried { client } => outside::carried_wait_done(core, client),
    }
}

/// cmd_wait_for_signal.
pub fn signal(core: &mut Core, name: &str) -> CmdResult {
    channels(core).add(name);
    core.raise(crate::events::Event::ChannelSignalled {
        channel: name.to_string(),
    });

    let wc = channels(core).add(name);
    if wc.waiters.is_empty() && !wc.woken {
        outside::log_debug(&format!("signal wait channel {name}, no waiters"));
        wc.woken = true;
        return CmdResult::Normal;
    }
    outside::log_debug(&format!("signal wait channel {name}, with waiters"));
    let waiters = std::mem::take(&mut wc.waiters);
    for waiter in waiters {
        wake(core, waiter, true);
    }
    channels(core).remove(name);
    CmdResult::Normal
}

/// cmd_wait_for_wait: Normal at once if the channel was signalled already, else Wait.
pub fn wait(core: &mut Core, run: &mut dyn Run, name: &str) -> CmdResult {
    let Some(client) = run.client() else {
        run.error("not able to wait");
        return CmdResult::Error;
    };
    let id = run.id();
    let chans = channels(core);
    let wc = chans.add(name);
    if wc.woken {
        outside::log_debug(&format!("wait channel {name} already woken ({})", client.0));
        chans.remove(name); // a latched one stays woken
        return CmdResult::Normal;
    }
    outside::log_debug(&format!("wait channel {name} not woken ({})", client.0));
    wc.waiters.push_back(Waiter::Item {
        id,
        client: Some(client),
    });
    CmdResult::Wait
}

/// cmd_wait_for_lock: Normal with the lock taken, Wait for it.
pub fn lock(core: &mut Core, run: &mut dyn Run, name: &str) -> CmdResult {
    let Some(client) = run.client() else {
        run.error("not able to lock");
        return CmdResult::Error;
    };
    let id = run.id();
    let wc = channels(core).add(name);
    if wc.locked {
        wc.lockers.push_back(Waiter::Item {
            id,
            client: Some(client),
        });
        return CmdResult::Wait;
    }
    wc.locked = true;
    CmdResult::Normal
}

/// cmd_wait_for_unlock: the next locker gets the lock, or the channel is unlocked.
pub fn unlock(core: &mut Core, run: &mut dyn Run, name: &str) -> CmdResult {
    let chans = channels(core);
    let Some(wc) = chans.channels.get_mut(name).filter(|wc| wc.locked) else {
        run.error(&format!("channel {name} not locked"));
        return CmdResult::Error;
    };
    match wc.lockers.pop_front() {
        Some(next) => wake(core, next, true),
        None => {
            wc.locked = false;
            channels(core).remove(name);
        }
    }
    CmdResult::Normal
}

/// cmd_wait_for_flush: the server ends; every waiter and locker is woken with false.
pub fn flush(core: &mut Core) {
    let names: Vec<String> = channels(core).channels.keys().cloned().collect();
    for name in names {
        let Some(wc) = channels(core).channels.get_mut(&name) else {
            continue;
        };
        let waiters = std::mem::take(&mut wc.waiters);
        wc.woken = true;
        let lockers = std::mem::take(&mut wc.lockers);
        wc.locked = false;
        for waiter in waiters {
            wake(core, waiter, false);
        }
        for locker in lockers {
            wake(core, locker, false);
        }
        channels(core).remove(&name);
    }
}

/// cmd_wait_for_tool: a tool waits on a channel (lock false) or for its lock (true) without
/// holding its queue. True if that is so already (the callback is dropped), false when it is
/// to be called.
pub fn tool(core: &mut Core, name: &str, lock: bool, token: u64, wake: Wake) -> bool {
    let chans = channels(core);
    let wc = chans.add(name);
    if lock && !wc.locked {
        wc.locked = true;
        return true;
    }
    if !lock && wc.woken {
        outside::log_debug(&format!("wait channel {name} already woken (a tool)"));
        chans.remove(name);
        return true;
    }
    let waiter = Waiter::Callback { token, wake };
    if lock {
        wc.lockers.push_back(waiter);
    } else {
        wc.waiters.push_back(waiter);
    }
    false
}

/// cmd_wait_for_latch: a channel the server holds signalled while a state lasts (the session
/// set's restore having ended): on, every waiter is woken and every later wait returns at
/// once until it is turned off; off, waits wait again.
pub fn latch(core: &mut Core, name: &str, on: bool) {
    let chans = channels(core);
    if !chans.channels.contains_key(name) && !on {
        return;
    }
    let wc = chans.add(name);
    if !on {
        wc.latched = false;
        wc.woken = false;
        chans.remove(name);
        return;
    }
    if wc.latched {
        return;
    }
    wc.latched = true;
    wc.woken = true;
    let waiters = std::mem::take(&mut wc.waiters);
    core.raise(crate::events::Event::ChannelSignalled {
        channel: name.to_string(),
    });
    for waiter in waiters {
        wake(core, waiter, true);
    }
}

/// cmd_wait_for_cancel: a tool's waiters are no longer wanted (its connection has gone).
/// How many were waiting.
pub fn cancel(core: &mut Core, token: u64) -> usize {
    let mut n = 0;
    for wc in channels(core).channels.values_mut() {
        for list in [&mut wc.waiters, &mut wc.lockers] {
            let before = list.len();
            list.retain(|w| !matches!(w, Waiter::Callback { token: t, .. } if *t == token));
            n += before - list.len();
        }
    }
    n
}

/// cmd_wait_for_cancel with a client: the waits a move carried for a command client that has
/// now gone (the C passed the client as the waiter's data). How many were waiting.
pub fn cancel_client(core: &mut Core, client: ClientId) -> usize {
    let mut n = 0;
    for wc in channels(core).channels.values_mut() {
        for list in [&mut wc.waiters, &mut wc.lockers] {
            let before = list.len();
            list.retain(|w| !matches!(w, Waiter::Carried { client: c } if *c == client));
            n += before - list.len();
        }
    }
    n
}

/// cmd_wait_for_client_channel: the channel a client waits on, if that wait is all it has
/// left to run (a wait typed or carried); such a client holds no move.
pub fn client_channel(core: &Core, client: ClientId) -> Option<String> {
    for (name, wc) in &core.commands.channels.channels {
        for waiter in &wc.waiters {
            match waiter {
                Waiter::Item {
                    id,
                    client: Some(c),
                } if *c == client && outside::waits_last(core, *id) => {
                    return Some(name.clone());
                }
                Waiter::Carried { client: c } if *c == client => return Some(name.clone()),
                _ => {}
            }
        }
    }
    None
}

/// cmd_wait_for_woken: the channels signalled with nobody waiting, whose signal the next
/// wait takes (a move carries them). One the server latches is its owner's to set again.
pub fn woken(core: &Core) -> Vec<String> {
    core.commands
        .channels
        .channels
        .iter()
        .filter(|(_, wc)| wc.woken && !wc.latched && wc.waiters.is_empty())
        .map(|(name, _)| name.clone())
        .collect()
}

/// cmd_wait_for_carry: on the new build, a carried client waits on `name` again.
pub fn carry(core: &mut Core, name: &str, client: ClientId) {
    let chans = channels(core);
    let wc = chans.add(name);
    if wc.woken {
        chans.remove(name);
        outside::carried_wait_done(core, client);
        return;
    }
    wc.waiters.push_back(Waiter::Carried { client });
}

/// cmd_wait_for_carry_woken: on the new build, `name` was signalled with nobody waiting.
pub fn carry_woken(core: &mut Core, name: &str) {
    let wc = channels(core).add(name);
    if wc.waiters.is_empty() {
        wc.woken = true;
    }
}

/// The channels' waiter for a tool's held request (waits.rs): a Wait or LockChannel held
/// without holding the tool's queue, answered Done when signalled or the lock is taken.
pub struct ChannelWaiter;

impl crate::waits::Waiter for ChannelWaiter {
    fn handles(&self, on: &crate::waits::WaitOn) -> bool {
        matches!(on, crate::waits::WaitOn::Channel { .. })
    }

    fn wait(
        &mut self,
        core: &mut Core,
        ticket: u64,
        on: &crate::waits::WaitOn,
    ) -> crate::waits::Waited {
        let crate::waits::WaitOn::Channel { channel, lock } = on else {
            return crate::waits::Waited::Now(Err("not a channel".to_string()));
        };
        let wake: Wake =
            Box::new(move |core, done| crate::waits::waited(core, ticket, answer(done)));
        if tool(core, channel, *lock, ticket, wake) {
            crate::waits::Waited::Now(answer(true))
        } else {
            crate::waits::Waited::Later
        }
    }

    /// The move carries the wait: the new build waits again, so this one lets it go.
    fn carried(&mut self, core: &mut Core, ticket: u64, _on: &crate::waits::WaitOn) {
        cancel(core, ticket);
    }

    fn cancel(&mut self, core: &mut Core, ticket: u64) {
        cancel(core, ticket);
    }
}

/// A held wait's answer: Done, or the server ending.
fn answer(done: bool) -> Result<at_language::Answer, String> {
    if done {
        Ok(at_language::Answer {
            answer: Some(at_language::answer::Answer::Done(at_language::Done {})),
        })
    } else {
        Err("the server is ending".to_string())
    }
}

/// cmd_wait_for_exec, by the request's spelling: signal (-S), lock (-L), unlock (-U), wait.
fn exec(core: &mut Core, item: &mut crate::command::queue::Item) -> CmdResult {
    match outside::request(item).cloned() {
        Some(Request::ChannelSignal(r)) => signal(core, &r.channel),
        Some(Request::ChannelLock(r)) => lock(core, item, &r.channel),
        Some(Request::ChannelUnlock(r)) => unlock(core, item, &r.channel),
        Some(Request::ChannelWait(r)) => wait(core, item, &r.channel),
        _ => CmdResult::Error,
    }
}

pub static WAIT: CommandEntry = CommandEntry {
    piece: "sessions",
    noun: "channel",
    verb: "wait",
    old_name: Some("wait-for"),
    alias: Some("wait"),
    usage: "[-L|-S|-U] channel",
    target: TargetKind::None,
    flags: 0,
    exec,
};

pub fn register(registry: &mut crate::registry::Registry) -> Result<(), String> {
    registry.waiters.push(Box::new(ChannelWaiter));
    registry.command("sessions", &WAIT)
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::commands::outside::testing::{core, Collect};
    use std::cell::RefCell;
    use std::rc::Rc;

    fn client_run(id: u64) -> Collect {
        Collect {
            client: Some(ClientId(1)),
            id,
            ..Default::default()
        }
    }

    fn woke() -> (Rc<RefCell<Vec<bool>>>, impl Fn() -> Wake) {
        let seen = Rc::new(RefCell::new(Vec::new()));
        let s = seen.clone();
        (seen, move || {
            let s = s.clone();
            Box::new(move |_: &mut Core, done: bool| s.borrow_mut().push(done)) as Wake
        })
    }

    #[test]
    fn a_wait_with_no_client_or_lock_is_refused() {
        let mut core = core();
        let mut run = Collect::default();
        assert_eq!(wait(&mut core, &mut run, "c"), CmdResult::Error);
        assert_eq!(lock(&mut core, &mut run, "c"), CmdResult::Error);
        assert_eq!(unlock(&mut core, &mut run, "c"), CmdResult::Error);
        assert_eq!(
            run.errors,
            [
                "not able to wait",
                "not able to lock",
                "channel c not locked"
            ]
        );
    }

    #[test]
    fn a_signal_nobody_waits_for_is_kept_for_the_next_wait_then_goes() {
        let mut core = core();
        assert_eq!(signal(&mut core, "c"), CmdResult::Normal);
        assert_eq!(woken(&core), ["c"]);
        assert_eq!(wait(&mut core, &mut client_run(1), "c"), CmdResult::Normal);
        assert!(core.commands.channels.channels.is_empty());
        assert_eq!(wait(&mut core, &mut client_run(2), "c"), CmdResult::Wait);
    }

    #[test]
    fn a_signal_wakes_every_tool_waiting() {
        let mut core = core();
        let (seen, wake) = woke();
        assert!(!tool(&mut core, "c", false, 7, wake()));
        assert!(!tool(&mut core, "c", false, 8, wake()));
        signal(&mut core, "c");
        assert_eq!(*seen.borrow(), [true, true]);
        // As the C: a channel whose waiters were woken was never "woken" itself, so it stays,
        // and the next wait waits.
        let wc = &core.commands.channels.channels["c"];
        assert!(wc.waiters.is_empty() && !wc.woken);
    }

    #[test]
    fn a_lock_passes_to_the_next_locker_in_order() {
        let mut core = core();
        let (seen, wake) = woke();
        assert_eq!(lock(&mut core, &mut client_run(1), "l"), CmdResult::Normal);
        assert!(!tool(&mut core, "l", true, 5, wake()));
        assert_eq!(
            unlock(&mut core, &mut client_run(2), "l"),
            CmdResult::Normal
        );
        assert_eq!(*seen.borrow(), [true]);
        assert!(
            core.commands.channels.channels["l"].locked,
            "the locker holds it"
        );
        unlock(&mut core, &mut client_run(3), "l");
        assert!(
            !core.commands.channels.channels["l"].locked,
            "unlocked; kept, as the C keeps it"
        );
    }

    #[test]
    fn a_latch_wakes_waiters_and_every_later_wait_until_off() {
        let mut core = core();
        let (seen, wake) = woke();
        tool(&mut core, "r", false, 1, wake());
        latch(&mut core, "r", true);
        assert_eq!(*seen.borrow(), [true]);
        assert!(tool(&mut core, "r", false, 2, wake()));
        assert!(tool(&mut core, "r", false, 3, wake()));
        assert!(woken(&core).is_empty(), "a latched channel is its owner's");
        latch(&mut core, "r", false);
        assert!(!tool(&mut core, "r", false, 4, wake()));
    }

    #[test]
    fn cancel_and_flush() {
        let mut core = core();
        let (seen, wake) = woke();
        tool(&mut core, "a", false, 1, wake());
        tool(&mut core, "a", false, 2, wake());
        assert_eq!(cancel(&mut core, 1), 1);
        flush(&mut core);
        assert_eq!(*seen.borrow(), [false]);
        assert!(core.commands.channels.channels.is_empty());
    }

    #[test]
    fn carried_woken_channels_wait_for_the_next_wait() {
        let mut core = core();
        carry_woken(&mut core, "x");
        assert_eq!(woken(&core), ["x"]);
    }
}
