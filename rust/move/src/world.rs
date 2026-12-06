//! The world's move onto another build (server-move.c; ordos.md 5.2), carried out by the
//! sessions role. The command role (`ordos move`) compares each running role's record with
//! the new build's (`<exe> version --record`) and sends one typed OrdosMove naming the roles
//! whose record changed; this moves exactly those:
//!
//! - a pane role with move = message gets a typed Moving on its own connections and respawns
//!   itself at its own moment; one not listening is respawned;
//! - any other pane role is respawned with the same arguments on the new build's file;
//! - a menu resident is retired, ended once its open menus end, and its replacement starts
//!   from the new build's file at once;
//! - a window is replaced (EXIT_REPLACED) by one from the new build, after the sessions role's
//!   own move when that changed too, once its notice is answered;
//! - the sessions role moves in place with the conductor, last, once this request has been
//!   answered; the new build says Moved (or the old one says it failed) to every subscriber.
//!
//! Only the roles named are touched; short-lived roles (commands) never are. A role counts as
//! moved only once its new copy is up (kb ordos-move-moved-means-running); one whose new copy
//! fails has its old copy started again from the old build, which is still the world's.

use crate::host::{Host, Readiness, Running, Started, Token, Watch, WatchFor};
use at_language::{MoveAnswer, MoveOutcome, Moving, OrdosMove, RoleMove, RoleRestored};
use ordos_sessions::ids::{ClientId, PaneId};
use prost::Message;
use std::time::{Duration, SystemTime};

#[cfg(windows)]
pub const SEP: char = '\\';
#[cfg(not(windows))]
pub const SEP: char = '/';

/// How long a changed window's notice waits before it moves, in seconds.
pub const NOTICE_SECONDS: u32 = 30;

/// What a token tells (the C's callback for each pointer it handed out).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
#[repr(u8)]
pub enum Tell {
    /// A pending role's copy is up, or ended first (move_up).
    Up = 1,
    /// A restarted role's copy, or a window's old one, has ended (move_restart).
    Restart,
    /// A program a role told Moving started to move it has ended (move_mover_ended).
    MoverEnded,
    /// A menu resident's replacement is up, or ended first (move_resident_up).
    ResidentUp,
    /// A failed role's old copy starts again, once what told of the failure is done
    /// (move_restore's event_once).
    Restore,
    /// A run is checked once what told it is done (move_check_due).
    CheckDue,
    /// A notice ran out of time (move_notice_timer).
    NoticeTimer,
    /// A notice's menu was answered (move_notice_choice).
    NoticeChoice,
    /// An old window has ended: the windows waiting for it start (move_start_ended).
    StartEnded,
}

impl Tell {
    const ALL: [Tell; 9] = [
        Tell::Up,
        Tell::Restart,
        Tell::MoverEnded,
        Tell::ResidentUp,
        Tell::Restore,
        Tell::CheckDue,
        Tell::NoticeTimer,
        Tell::NoticeChoice,
        Tell::StartEnded,
    ];
}

/// A token: what it tells in the top byte of 32 bits, whose number below (so a timer's fits
/// a Source::Timer's n).
pub fn token(tell: Tell, n: u32) -> Token {
    (tell as u64) << 24 | (n & 0xff_ffff) as u64
}

pub fn untoken(t: Token) -> Option<(Tell, u32)> {
    let tell = Tell::ALL.into_iter().find(|k| *k as u64 == t >> 24)?;
    Some((tell, (t & 0xff_ffff) as u32))
}

/// What a pending role waits on (enum move_pending_kind).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Kind {
    /// Respawned in its pane.
    Pane,
    /// Restarted outside panes.
    Background,
    /// Moves itself on Moving.
    Itself,
    /// A window, once its notice says so.
    Window,
    /// A menu resident, once it says it serves.
    Resident,
}

/// A changed role whose new copy the move waits on (struct move_pending).
#[derive(Clone, Debug)]
pub struct Pending {
    pub n: u32,
    pub role: String,
    /// The copy the move found.
    pub pid: u32,
    pub kind: Kind,
    /// As its ordos.toml declares.
    pub readiness: Readiness,
    pub pane: Option<PaneId>,
    /// The pane's remain-on-exit as it was.
    pub remain: i64,
    /// A restart's new words.
    pub words: Vec<String>,
    /// The words it ran with.
    pub old_words: Vec<String>,
    pub new_pid: u32,
    pub new_id: u64,
    /// Its old copy is starting again.
    pub restoring: bool,
    /// A window not started yet.
    pub coming: bool,
    /// And that failed too.
    pub lost: bool,
    /// Why the new copy failed.
    pub reason: Option<String>,
    /// What it waits for, since when.
    pub waiting: Option<String>,
    pub since: SystemTime,
    /// A role told Moving: the instances it has started since to move it, still running.
    pub movers: Vec<u64>,
    pub exit: i64,
    pub output: String,
    pub done: bool,
}

/// A move in progress (struct move_run): waiting for its windows' notices, then finished.
#[derive(Debug)]
pub struct Run {
    pub n: u32,
    /// The queue item asking (none for one the new build continues).
    pub item: Option<u64>,
    pub m: MoveAnswer,
    pub folder: String,
    pub exe: String,
    /// The sessions role moves too.
    pub sessions: bool,
    pub sessions_pid: u32,
    /// Notices not answered yet.
    pub waiting: u32,
    /// Windows to start, a line each: the pid it replaces, a tab, its words tab-separated.
    pub start: String,
    pub pendings: Vec<Pending>,
    /// New copies not yet up.
    pub pending: u32,
    /// move-world has not returned yet.
    pub in_exec: bool,
    /// A check is due.
    pub scheduled: bool,
    /// After the sessions role's move.
    pub continued: bool,
}

/// A changed window's notice: the sessions role's own menu on that window (move_notice).
#[derive(Clone, Debug)]
pub struct Notice {
    pub n: u32,
    pub run: u32,
    /// The window's client, held.
    pub c: ClientId,
    pub role: String,
    pub pid: u32,
    /// The new window's words, tab-separated.
    pub words: String,
    pub argv: Vec<String>,
    /// The old build's window again.
    pub old_argv: Vec<String>,
    /// Its menu is shown.
    pub open: bool,
    pub timed_out: bool,
}

/// Windows waiting to start (move_starting): each line the pid of the window it replaces (0
/// for none), then its words, tab-separated.
#[derive(Clone, Debug)]
pub struct Starting {
    pub lines: String,
    pub exe: String,
    /// Old windows not ended yet.
    pub waiting: u32,
}

/// Who waits for a move's whole answer (move_waiter): a command, or a tool's WaitMove.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Asker {
    Item(u64),
    Ticket(u64),
}

/// The move piece's state: what server-move.c kept in globals.
#[derive(Debug, Default)]
pub struct World {
    /// The move's own part (part.rs): the world's last move number, the answer the old build
    /// hands the new one ("<move> <hex>"), the windows the new build starts.
    pub carried_id: Option<String>,
    pub carried_answer: Option<String>,
    pub carried_window: Option<String>,
    pub runs: Vec<Run>,
    pub notices: Vec<Notice>,
    pub startings: Vec<(u32, Starting)>,
    pub waiters: Vec<(u64, Asker)>,
    /// The last move's number and answer, and whether it is whole.
    pub last: Option<(u64, MoveAnswer)>,
    pub last_done: bool,
    /// This build has handed its move to the conductor, which hasn't failed.
    pub handing_over: bool,
    /// Windows the move has decided to start and not started yet.
    pub windows_coming: u32,
    /// The sessions role's own move, for the conductor once this call returns
    /// (server_upgrade_request from move_finish).
    pub upgrade: Option<String>,
    pub(crate) next: u32,
}

impl World {
    fn number(&mut self) -> u32 {
        self.next = (self.next + 1) & 0xff_ffff;
        if self.next == 0 {
            self.next = 1;
        }
        self.next
    }

    /// The run and index of pending n.
    fn find_pending(&self, n: u32) -> Option<(usize, usize)> {
        self.runs.iter().enumerate().find_map(|(ri, r)| {
            r.pendings.iter().position(|p| p.n == n).map(|pi| (ri, pi))
        })
    }
}

/// A role's outcome by name (move_outcome_of's names).
pub fn outcome_name(outcome: i32) -> &'static str {
    match MoveOutcome::try_from(outcome) {
        Ok(MoveOutcome::MoveUnchanged) => "unchanged",
        Ok(MoveOutcome::MoveMoved) => "moved",
        Ok(MoveOutcome::MoveKept) => "kept",
        Ok(MoveOutcome::MoveFailed) => "failed",
        Ok(MoveOutcome::MovePending) => "pending",
        Err(_) => "?",
    }
}

/// A file's name without .exe, lower-cased on Windows (roles_file_stem).
pub fn file_stem(path: &str) -> String {
    let base = path.rsplit(['/', '\\']).next().unwrap_or(path);
    let stem = if base.len() > 4 && base[base.len() - 4..].eq_ignore_ascii_case(".exe") {
        &base[..base.len() - 4]
    } else {
        base
    };
    if cfg!(windows) {
        stem.to_lowercase()
    } else {
        stem.to_string()
    }
}

/// The same words on the new build (move_new_argv): its world's file when the old program
/// was the world's, else the world's file with the role first (ordos.md 2.1): a role found by
/// its own file's name (a hard link kb.exe, an app's own release at the cutover) starts from
/// the new build's world file, which is there whatever names its folder holds. With no world
/// file, the new build's file of the same name.
pub fn new_words(r: &Running, folder: &str, world: Option<&str>) -> Vec<String> {
    if let Some(world) = world {
        if file_stem(&r.file) != file_stem(world) {
            let mut w = vec![format!("{folder}{SEP}{world}"), r.role.clone()];
            w.extend(r.words.iter().skip(1).cloned());
            return w;
        }
    }
    let mut w = r.words.clone();
    let file = format!("{folder}{SEP}{}", world.unwrap_or(&r.file));
    match w.first_mut() {
        Some(first) => *first = file,
        None => w.push(file),
    }
    w
}

/// The words a window is started again with: behind when the old one was
/// (move_window_words), tab-separated.
pub fn window_words(argv: &[String], behind: bool) -> String {
    let mut out: Vec<&str> = Vec::new();
    let mut has = false;
    for a in argv {
        if a == "--behind" {
            has = true;
            if !behind {
                continue;
            }
        }
        out.push(a);
    }
    if behind && !has {
        out.push("--behind");
    }
    out.join("\t")
}

/// Tab-separated words as words (move_tab_argv).
pub fn tab_words(words: &str) -> Vec<String> {
    words.split('\t').map(String::from).collect()
}

/// A role's answer (move_outcome_of): completed in place if the old build answered it pending
/// (the sessions role moved first), else added; in the world's log, and printed for a
/// command that waits on it.
#[allow(clippy::too_many_arguments)]
pub fn outcome_of(
    host: &mut dyn Host,
    item: Option<u64>,
    m: &mut MoveAnswer,
    role: &str,
    pid: u32,
    outcome: MoveOutcome,
    reason: Option<&str>,
    exit: i64,
    output: Option<&str>,
    new_pid: u32,
    restored: RoleRestored,
) {
    let at = m.roles.iter().position(|r| {
        r.outcome == MoveOutcome::MovePending as i32 && r.pid == pid && r.role == role
    });
    let rm = match at {
        Some(i) => &mut m.roles[i],
        None => {
            m.roles.push(RoleMove {
                role: role.to_string(),
                ..Default::default()
            });
            m.roles.last_mut().unwrap()
        }
    };
    rm.outcome = outcome as i32;
    rm.reason = reason.unwrap_or("").to_string();
    rm.pid = pid;
    rm.exit = exit;
    rm.output = output.unwrap_or("").to_string();
    rm.new_pid = new_pid;
    rm.restored = restored as i32;
    // In the world's log too, beside its "move pending": without it the log showed what each
    // role waited for and never that it came.
    let (old, new) = (pid.to_string(), new_pid.to_string());
    host.log_event(
        "move answered",
        &[
            ("role", Some(role)),
            ("pid", Some(&old)),
            ("outcome", Some(outcome_name(outcome as i32))),
            ("new_pid", (new_pid > 0).then_some(new.as_str())),
            ("reason", reason),
        ],
    );
    // Completed after the sessions role's own move: no command waits here.
    let Some(item) = item else { return };
    let sep = if reason.is_some() { ": " } else { "" };
    host.item_print(
        item,
        &format!("{role} {pid} {}{sep}{}", outcome_name(outcome as i32), reason.unwrap_or("")),
    );
    if let Some(o) = output.filter(|o| !o.is_empty()) {
        host.item_print(item, o);
    }
    match restored {
        RoleRestored::Running => host.item_print(item, &format!("{role}: its old build's copy runs again")),
        RoleRestored::Failed => host.item_print(item, &format!("{role}: its old build's copy failed too")),
        RoleRestored::None => {}
    }
}

fn outcome(host: &mut dyn Host, item: Option<u64>, m: &mut MoveAnswer, role: &str, pid: u32, o: MoveOutcome, reason: Option<&str>) {
    outcome_of(host, item, m, role, pid, o, reason, 0, None, 0, RoleRestored::None);
}

/// The readiness the move was told for role (move_readiness).
fn readiness_told(req: &OrdosMove, role: &str) -> Readiness {
    if req.told.iter().any(|r| r == role) {
        Readiness::Told
    } else if req.connected.iter().any(|r| r == role) {
        Readiness::Connected
    } else {
        Readiness::Started
    }
}

/// When one running copy counts as up once moved (move_readiness_of): a pane's by the
/// readiness its start marked it with (@ordos-readiness), one outside panes by its start's
/// record, else as the move is told for the role.
fn readiness_of(host: &dyn Host, req: &OrdosMove, r: &Running) -> Readiness {
    if let Some(pane) = r.pane {
        match host.pane_option(pane, "@ordos-readiness").as_deref() {
            Some("told") => return Readiness::Told,
            Some("connected") => return Readiness::Connected,
            Some("started") => return Readiness::Started,
            _ => {}
        }
    } else if let Some((_, was)) = host.instance(r.pid) {
        return was;
    }
    readiness_told(req, &r.role)
}

impl World {
    /// A coming window has started, or come to nothing (move_window_came).
    fn window_came(&mut self, host: &mut dyn Host, ri: usize, pi: usize) {
        let mp = &mut self.runs[ri].pendings[pi];
        if mp.kind != Kind::Window || !mp.coming {
            return;
        }
        mp.coming = false;
        self.windows_coming = self.windows_coming.saturating_sub(1);
        // The window link waits on it; nothing in the link asks the move.
        host.windows_coming(self.windows_coming);
    }

    /// Every watch telling pending n, gone (started_unwatch).
    fn unwatch(host: &mut dyn Host, n: u32) {
        for tell in [Tell::Up, Tell::Restart, Tell::MoverEnded, Tell::ResidentUp] {
            host.unwatch(token(tell, n));
        }
    }

    /// A pending role (move_pending_add): a pane's new copy that dies leaves the pane, for
    /// its old copy.
    fn pending_add(&mut self, host: &mut dyn Host, ri: usize, r: &Running, kind: Kind, readiness: Readiness) -> usize {
        let n = self.number();
        let mut remain = 0;
        if let Some(pane) = r.pane {
            remain = host.pane_number(pane, "remain-on-exit");
            host.set_pane_number(pane, "remain-on-exit", 1);
        }
        let run = &mut self.runs[ri];
        run.pendings.push(Pending {
            n,
            role: r.role.clone(),
            pid: r.pid,
            kind,
            readiness,
            pane: r.pane,
            remain,
            words: Vec::new(),
            old_words: r.words.clone(),
            new_pid: 0,
            new_id: 0,
            restoring: false,
            coming: false,
            lost: false,
            reason: None,
            waiting: None,
            since: SystemTime::now(),
            movers: Vec::new(),
            exit: 0,
            output: String::new(),
            done: false,
        });
        run.pending += 1;
        run.pendings.len() - 1
    }

    /// A pending role's outcome is known (move_pending_done): answered, and the move goes on.
    #[allow(clippy::too_many_arguments)]
    fn pending_done(
        &mut self,
        host: &mut dyn Host,
        ri: usize,
        pi: usize,
        o: MoveOutcome,
        reason: Option<&str>,
        exit: i64,
        output: Option<&str>,
        new_pid: u32,
        restored: RoleRestored,
    ) {
        if self.runs[ri].pendings[pi].done {
            return;
        }
        self.runs[ri].pendings[pi].done = true;
        Self::unwatch(host, self.runs[ri].pendings[pi].n);
        self.window_came(host, ri, pi);
        let run = &mut self.runs[ri];
        let (role, pid) = (run.pendings[pi].role.clone(), run.pendings[pi].pid);
        outcome_of(host, run.item, &mut run.m, &role, pid, o, reason, exit, output, new_pid, restored);
        run.pending -= 1;
        self.check_later(host, ri);
    }

    /// The old copy's outcome: the move answers failed, with the new copy's why
    /// (move_pending_restored).
    fn pending_restored(&mut self, host: &mut dyn Host, ri: usize, pi: usize, restored: RoleRestored) {
        let mp = &mut self.runs[ri].pendings[pi];
        mp.lost = restored == RoleRestored::Failed;
        let (reason, exit, output, new_pid) = (mp.reason.clone(), mp.exit, mp.output.clone(), mp.new_pid);
        self.pending_done(host, ri, pi, MoveOutcome::MoveFailed, reason.as_deref(), exit, Some(&output), new_pid, restored);
    }

    /// What a pending role waits for, said with since when (move_pending_arm). No clock fails
    /// it (kb timer-where-event-exists): one that neither comes up nor ends leaves the move
    /// pending, and the move's notice is what tells a person.
    fn pending_arm(&mut self, host: &mut dyn Host, ri: usize, pi: usize) {
        let has_successor = self.itself_has_successor(host, ri, pi);
        let mp = &mut self.runs[ri].pendings[pi];
        let up = match mp.readiness {
            Readiness::Told => "tell it is up",
            Readiness::Connected => "connect",
            Readiness::Started => "start",
        };
        let what = if mp.kind == Kind::Window && mp.new_pid == 0 {
            "its old window to end".to_string()
        } else if mp.kind == Kind::Itself && !mp.restoring && !has_successor {
            if mp.movers.is_empty() {
                format!("its successor to {up}; told Moving, it has started nothing yet to move it")
            } else {
                let n = mp.movers.len();
                format!(
                    "its successor to {up}, or the {n} program{} it started to move it to end without one",
                    if n == 1 { "" } else { "s" }
                )
            }
        } else {
            format!("its new copy to {up}")
        };
        let since = host.clock(mp.since);
        let waiting = format!("pending since {since}, waiting for {what}");
        let role = mp.role.clone();
        mp.waiting = Some(waiting.clone());
        host.log_event("move pending", &[("role", Some(&role)), ("waiting", Some(&waiting))]);
    }

    /// Whether a role told Moving has a successor yet (move_itself_has_successor): its pane's
    /// next program, or outside panes a successor in its instance.
    fn itself_has_successor(&self, host: &dyn Host, ri: usize, pi: usize) -> bool {
        let mp = &self.runs[ri].pendings[pi];
        if mp.pane.is_some() {
            return !host.expecting(token(Tell::Up, mp.n));
        }
        host.instance(mp.pid).is_none()
    }

    /// Whether the copy of a role told Moving still runs (move_itself_running).
    fn itself_running(&self, host: &dyn Host, ri: usize, pi: usize) -> bool {
        let mp = &self.runs[ri].pendings[pi];
        match mp.pane {
            Some(pane) => host.pane_pid(pane) == Some(mp.pid) && !host.pane_is_exited(pane),
            None => host.process_alive(mp.pid),
        }
    }

    /// A role told Moving has nothing left moving it and no successor (move_itself_unmoved):
    /// its move failed, its old copy carrying on, never having stopped.
    fn itself_unmoved(&mut self, host: &mut dyn Host, ri: usize, pi: usize, reason: &str, exit: i64, output: &str) {
        let mp = &self.runs[ri].pendings[pi];
        if mp.done || mp.restoring || !mp.movers.is_empty() {
            return;
        }
        if self.itself_has_successor(host, ri, pi) {
            // What it started started its successor: the move waits on that.
            self.pending_arm(host, ri, pi);
            return;
        }
        if !self.itself_running(host, ri, pi) {
            return;
        }
        self.pending_done(host, ri, pi, MoveOutcome::MoveFailed, Some(reason), exit, Some(output), 0, RoleRestored::Running);
    }

    /// A program a role told Moving started to move it has ended (move_mover_ended).
    fn mover_ended(&mut self, host: &mut dyn Host, ri: usize, pi: usize, ss: &Started) {
        let mp = &mut self.runs[ri].pendings[pi];
        let Some(i) = mp.movers.iter().position(|m| *m == ss.id) else { return };
        mp.movers.remove(i);
        if mp.done || mp.restoring {
            return;
        }
        let words = ss.words.join(" ");
        let reason = format!(
            "told Moving, it started {words} (pid {}) to move it, which {} without starting its successor; its old copy carries on",
            ss.pid, ss.how
        );
        let role = mp.role.clone();
        host.log_event("move mover ended", &[("role", Some(&role)), ("words", Some(&words)), ("how", Some(&ss.how))]);
        if !self.runs[ri].pendings[pi].movers.is_empty() {
            self.pending_arm(host, ri, pi);
        } else {
            self.itself_unmoved(host, ri, pi, &reason, ss.exit, &ss.output);
        }
    }

    /// Process caller asked the world to start a program it marked as its mover (id), or the
    /// start failed (id 0, why in cause) (server_move_start_asked): if caller is a role told
    /// Moving whose move waits on it, or one of its movers, the move waits for each such
    /// program to end, and a role left with none running and no successor failed to move.
    pub fn start_asked(&mut self, host: &mut dyn Host, caller: u32, id: u64, cause: &str) {
        for ri in 0..self.runs.len() {
            for pi in 0..self.runs[ri].pendings.len() {
                let mp = &self.runs[ri].pendings[pi];
                if mp.kind != Kind::Itself || mp.done || mp.restoring {
                    continue;
                }
                let ours = caller == mp.pid
                    || host.instance(caller).is_some_and(|(mover, _)| mp.movers.contains(&mover));
                if !ours {
                    continue;
                }
                if id == 0 {
                    let reason = format!(
                        "told Moving, it asked the world to start a program to move it, which couldn't start: {cause}; its old copy carries on"
                    );
                    self.itself_unmoved(host, ri, pi, &reason, 0, "");
                    return;
                }
                let n = mp.n;
                self.runs[ri].pendings[pi].movers.push(id);
                self.pending_arm(host, ri, pi);
                // One that has ended already is told now.
                if let Watch::Ended(ss) = host.watch(id, WatchFor::End, 0, token(Tell::MoverEnded, n)) {
                    self.mover_ended(host, ri, pi, &ss);
                }
                return;
            }
        }
    }

    /// Starts words for a pending role outside panes, watched up (move_pending_start).
    fn pending_start(&mut self, host: &mut dyn Host, ri: usize, pi: usize, words: &[String]) -> Result<(), String> {
        let readiness = self.runs[ri].pendings[pi].readiness;
        let (pid, id) = host.start(words, readiness)?;
        let mp = &mut self.runs[ri].pendings[pi];
        if !mp.restoring {
            mp.new_pid = pid;
            mp.new_id = id;
        }
        let n = mp.n;
        self.window_came(host, ri, pi);
        self.pending_arm(host, ri, pi);
        if let Watch::Ended(ss) = host.watch(id, WatchFor::Up, 0, token(Tell::Up, n)) {
            self.up(host, ri, pi, &ss);
        }
        Ok(())
    }

    /// A pending role's new copy failed (move_fail): the world's build is still the old one,
    /// so the role's old copy starts again from it with the words it ran with, once what told
    /// of the failure is done with.
    fn fail(&mut self, host: &mut dyn Host, ri: usize, pi: usize, reason: &str, exit: i64, output: &str, new_pid: u32) {
        let mp = &self.runs[ri].pendings[pi];
        if mp.done || mp.restoring {
            return;
        }
        // Nothing older to start again: a window the new build started after the sessions
        // role's own move has no older build left to come from.
        if mp.old_words.is_empty() && mp.pane.is_none() {
            self.pending_done(host, ri, pi, MoveOutcome::MoveFailed, Some(reason), exit, Some(output), new_pid, RoleRestored::None);
            return;
        }
        let mp = &mut self.runs[ri].pendings[pi];
        mp.restoring = true;
        mp.reason = Some(reason.to_string());
        mp.exit = exit;
        mp.output = output.to_string();
        mp.new_pid = new_pid;
        let n = mp.n;
        Self::unwatch(host, n);
        host.timer(token(Tell::Restore, n), Duration::ZERO);
    }

    /// Starts a failed role's old copy again from the old build (move_restore).
    fn restore(&mut self, host: &mut dyn Host, ri: usize, pi: usize) {
        let mp = &self.runs[ri].pendings[pi];
        if mp.done {
            return;
        }
        let n = mp.n;
        if let Some(pane) = mp.pane {
            if !host.pane_exists(pane) {
                return self.pending_restored(host, ri, pi, RoleRestored::Failed);
            }
            let (readiness, old, item) = (mp.readiness, mp.old_words.clone(), self.runs[ri].item);
            host.expect_pane(pane, readiness, token(Tell::Up, n));
            if host.pane_respawn(pane, &old, item).is_err() {
                return self.pending_restored(host, ri, pi, RoleRestored::Failed);
            }
            return self.pending_arm(host, ri, pi);
        }
        // Outside panes: once the new copy has ended (it holds what its role holds).
        if mp.new_id != 0 {
            let (id, new_pid) = (mp.new_id, mp.new_pid);
            match host.watch(id, WatchFor::End, 0, token(Tell::Restart, n)) {
                Watch::Watching => {
                    host.stop(new_pid);
                    return;
                }
                // It had ended: the old copy starts now.
                Watch::Ended(_) => return self.restart(host, ri, pi),
                Watch::Cannot => {}
            }
        }
        let old = self.runs[ri].pendings[pi].old_words.clone();
        if self.pending_start(host, ri, pi, &old).is_err() {
            self.pending_restored(host, ri, pi, RoleRestored::Failed);
        }
    }

    /// A watch on a pending role's copy is told: it is up, or it ended first (move_up).
    fn up(&mut self, host: &mut dyn Host, ri: usize, pi: usize, ss: &Started) {
        let mp = &self.runs[ri].pendings[pi];
        if mp.done {
            return;
        }
        if mp.restoring {
            let restored = if ss.ended { RoleRestored::Failed } else { RoleRestored::Running };
            return self.pending_restored(host, ri, pi, restored);
        }
        if !ss.ended {
            return self.pending_done(host, ri, pi, MoveOutcome::MoveMoved, None, 0, None, ss.pid, RoleRestored::None);
        }
        if ss.reverted {
            let reason = format!("its new copy {} before it was up; its old copy carries on", ss.how);
            return self.pending_done(host, ri, pi, MoveOutcome::MoveFailed, Some(&reason), ss.exit, Some(&ss.output), ss.pid, RoleRestored::Running);
        }
        let same = ss.pid == mp.pid;
        let reason = if same {
            format!("it {} before a new copy started", ss.how)
        } else {
            format!("its new copy {} before it was up", ss.how)
        };
        self.fail(host, ri, pi, &reason, ss.exit, &ss.output, if same { 0 } else { ss.pid });
    }

    /// A restarted role's copy has ended: the new build's starts, or, restoring, the old
    /// build's again (move_restart).
    fn restart(&mut self, host: &mut dyn Host, ri: usize, pi: usize) {
        let mp = &self.runs[ri].pendings[pi];
        if mp.done {
            return;
        }
        if mp.restoring {
            let old = mp.old_words.clone();
            if self.pending_start(host, ri, pi, &old).is_err() {
                self.pending_restored(host, ri, pi, RoleRestored::Failed);
            }
            return;
        }
        let words = mp.words.clone();
        if let Err(cause) = self.pending_start(host, ri, pi, &words) {
            self.fail(host, ri, pi, &cause, 0, "", 0);
        }
    }

    /// A menu resident's replacement is up, or ended before it was (move_resident_up).
    fn resident_up(&mut self, host: &mut dyn Host, ri: usize, pi: usize, up: bool, exit: i64) {
        let new_pid = self.runs[ri].pendings[pi].new_pid;
        if up {
            return self.pending_done(host, ri, pi, MoveOutcome::MoveMoved, None, 0, None, new_pid, RoleRestored::None);
        }
        self.pending_done(
            host,
            ri,
            pi,
            MoveOutcome::MoveFailed,
            Some("its new copy ended before it said it serves; the old copy serves on"),
            exit,
            Some(""),
            new_pid,
            RoleRestored::Running,
        );
    }

    /// A window whose notice says it moves (move_window_pending_words): its new build's
    /// window starts once the old one has ended (it holds the world's one-window claim until
    /// then), and it has moved once it connects. One that ends first is failed, and the old
    /// build's window starts again.
    #[allow(clippy::too_many_arguments)]
    fn window_pending(&mut self, host: &mut dyn Host, ri: usize, role: &str, pid: u32, words: Vec<String>, old_words: Vec<String>) {
        let r = Running {
            role: role.to_string(),
            pid,
            words: old_words,
            ..Default::default()
        };
        let pi = self.pending_add(host, ri, &r, Kind::Window, Readiness::Connected);
        self.runs[ri].pendings[pi].coming = true;
        self.windows_coming += 1;
        host.windows_coming(self.windows_coming);
        self.runs[ri].pendings[pi].words = words;
        self.pending_arm(host, ri, pi);
        let n = self.runs[ri].pendings[pi].n;
        let watched = if pid > 0 { host.watch_end_pid(pid, token(Tell::Restart, n)) } else { Watch::Cannot };
        match watched {
            Watch::Watching => {}
            Watch::Cannot if pid > 0 => {
                host.log_debug(&format!("move: can't watch window {pid} end; starting its new one now"));
                self.restart(host, ri, pi);
            }
            _ => self.restart(host, ri, pi),
        }
    }

    /// Forgets every pending role of a run, each pane's remain-on-exit as it was
    /// (move_pendings_free); a pane dead with nothing running again goes as it would have.
    fn pendings_free(&mut self, host: &mut dyn Host, ri: usize) {
        for pi in 0..self.runs[ri].pendings.len() {
            Self::unwatch(host, self.runs[ri].pendings[pi].n);
            self.window_came(host, ri, pi);
            let mp = &self.runs[ri].pendings[pi];
            if let Some(pane) = mp.pane.filter(|p| host.pane_exists(*p)) {
                host.set_pane_number(pane, "remain-on-exit", mp.remain);
                if mp.lost && host.pane_is_exited(pane) && mp.remain == 0 {
                    host.pane_destroy(pane);
                }
            }
        }
        self.runs[ri].pendings.clear();
    }

    /// Restarts a role outside panes that is not moving itself (move_restart_role): its old
    /// copy is ended and, once it has, the new build's starts, since the role may hold
    /// something only one copy can. Err when the world has no record of it.
    fn restart_role(&mut self, host: &mut dyn Host, ri: usize, r: &Running, readiness: Readiness, world: Option<&str>) -> Result<(), ()> {
        let (id, _) = host.instance(r.pid).ok_or(())?;
        let pi = self.pending_add(host, ri, r, Kind::Background, readiness);
        let words = new_words(r, &self.runs[ri].folder.clone(), world);
        self.runs[ri].pendings[pi].words = words;
        let n = self.runs[ri].pendings[pi].n;
        match host.watch(id, WatchFor::End, 0, token(Tell::Restart, n)) {
            Watch::Watching => host.stop(r.pid),
            Watch::Ended(_) => self.restart(host, ri, pi),
            Watch::Cannot => {}
        }
        Ok(())
    }

    /// The move ends once every notice is answered and every new copy is up or has failed
    /// (move_check).
    fn check(&mut self, host: &mut dyn Host, ri: usize) {
        let run = &self.runs[ri];
        if run.in_exec || run.waiting != 0 || run.pending != 0 {
            return;
        }
        let item = run.item;
        self.finish(host, ri);
        if let Some(item) = item {
            host.item_continue(item);
        }
    }

    /// Checks the run once the caller (a watch being told) is done with it
    /// (move_check_later).
    fn check_later(&mut self, host: &mut dyn Host, ri: usize) {
        let run = &mut self.runs[ri];
        if run.in_exec || run.scheduled {
            return;
        }
        run.scheduled = true;
        host.timer(token(Tell::CheckDue, run.n), Duration::ZERO);
    }

    /// A notice is answered: the window moves or stays, and the move goes on
    /// (move_notice_done).
    fn notice_done(&mut self, host: &mut dyn Host, ni: usize, moves: bool) {
        let mn = self.notices.remove(ni);
        host.cancel_timer(token(Tell::NoticeTimer, mn.n));
        let Some(ri) = self.runs.iter().position(|r| r.n == mn.run) else {
            host.client_release(mn.c);
            return;
        };
        let name = host.client_name(mn.c);
        host.message(&format!(
            "move: {name}'s notice answered: {}",
            if moves { "it moves" } else { "it is kept" }
        ));
        if moves {
            host.client_replace(mn.c);
            if self.runs[ri].sessions {
                // The new build starts it once the sessions role has moved (restored); this
                // one has answered the move by then.
                let run = &mut self.runs[ri];
                run.start.push_str(&format!("{}\t{}\n", mn.pid, mn.words));
                outcome(
                    host,
                    run.item,
                    &mut run.m,
                    &mn.role,
                    mn.pid,
                    MoveOutcome::MovePending,
                    Some("the new build starts it after the sessions role's move; ordos wait-move answers it"),
                );
            } else {
                self.window_pending(host, ri, &mn.role, mn.pid, mn.argv.clone(), mn.old_argv.clone());
            }
        } else {
            let run = &mut self.runs[ri];
            outcome(host, run.item, &mut run.m, &mn.role, mn.pid, MoveOutcome::MoveKept, Some("kept: it stays on its build until it is closed"));
        }
        host.client_release(mn.c);
        self.runs[ri].waiting -= 1;
        self.check(host, ri);
    }

    /// Shows a changed window its notice (move_notice_show); its answer comes back here.
    fn notice_show(&mut self, host: &mut dyn Host, ri: usize, r: &Running, seconds: u32, behind: bool, world: Option<&str>) {
        let Some(c) = r.client else { return };
        let n = self.number();
        host.client_hold(c);
        let run = &mut self.runs[ri];
        let mut argv = new_words(r, &run.folder, world);
        // A window is always the new build's world file, whatever its process was.
        argv[0] = run.exe.clone();
        let words = window_words(&argv, behind);
        let argv = tab_words(&words);
        // And the old build's, should the new one fail.
        let old_argv = tab_words(&window_words(&new_words(r, &r.folder, world), behind));
        run.waiting += 1;
        let run_n = run.n;
        self.notices.push(Notice {
            n,
            run: run_n,
            c,
            role: r.role.clone(),
            pid: r.pid,
            words,
            argv,
            old_argv,
            open: false,
            timed_out: false,
        });
        let title = format!(" This window moves to a new build in {seconds} seconds ");
        use crate::host::MenuLine;
        let lines = [
            MenuLine { name: Some("-Your sessions and windows keep running."), key: None },
            MenuLine { name: None, key: None },
            MenuLine { name: Some("Move now"), key: Some("Enter") },
            MenuLine { name: Some("Keep this window until it closes"), key: Some("Escape") },
        ];
        // Too small to show it: the time still runs out and it moves.
        if host.client_menu(c, &title, &lines, token(Tell::NoticeChoice, n)) {
            if let Some(mn) = self.notices.iter_mut().find(|m| m.n == n) {
                mn.open = true;
            }
        }
        let name = host.client_name(c);
        host.message(&format!(
            "move: {name}'s notice shows for {seconds} seconds; it comes back {}",
            if behind { "behind" } else { "in front" }
        ));
        host.timer(token(Tell::NoticeTimer, n), Duration::from_secs(seconds as u64));
    }

    /// A notice's menu was answered (move_notice_choice): Enter moves now; Esc, or the menu
    /// closed with q or C-c while its window stays, keeps the old window until it closes;
    /// running out of time moves; a window that has gone moves.
    pub fn notice_choice(&mut self, host: &mut dyn Host, n: u32, chosen: bool, key: ordos_platform::keys::KeyCode) {
        let Some(ni) = self.notices.iter().position(|m| m.n == n) else { return };
        self.notices[ni].open = false;
        let gone = host.client_gone(self.notices[ni].c);
        let moves = notice_decide(key, chosen, self.notices[ni].timed_out, gone);
        self.notice_done(host, ni, moves);
    }

    /// A notice ran out of time (move_notice_timer): its menu closes, which answers it.
    fn notice_timer(&mut self, host: &mut dyn Host, n: u32) {
        let Some(ni) = self.notices.iter().position(|m| m.n == n) else { return };
        self.notices[ni].timed_out = true;
        if self.notices[ni].open {
            host.client_clear_overlay(self.notices[ni].c);
        } else {
            self.notice_done(host, ni, true);
        }
    }
}

/// The notice's decision (move_notice_decide): Enter moves; running out of time or a window
/// gone moves; anything else keeps.
pub fn notice_decide(key: ordos_platform::keys::KeyCode, chosen: bool, timed_out: bool, window_gone: bool) -> bool {
    timed_out || window_gone || (chosen && key.0 == '\r' as u64)
}

/// The answer as the conductor carries it ("<move> <hex>", move_save_answer).
pub fn answer_text(m: &MoveAnswer) -> String {
    let hex: String = m.encode_to_vec().iter().map(|b| format!("{b:02x}")).collect();
    format!("{} {hex}", m.r#move)
}

/// An answer an older build handed over, and its move (move_take_answer's parse): the move
/// is read as strtoull would (leading digits, else 0), and a hex that isn't whole pairs or
/// doesn't decode gives none.
pub fn parse_answer(text: &str) -> (u64, Option<MoveAnswer>) {
    let digits: String = text.trim_start().chars().take_while(|c| c.is_ascii_digit()).collect();
    let id = digits.parse().unwrap_or(0);
    let m = text.split_once(' ').and_then(|(_, hex)| {
        if hex.len() % 2 != 0 {
            return None;
        }
        let bytes: Option<Vec<u8>> = (0..hex.len())
            .step_by(2)
            .map(|i| u8::from_str_radix(hex.get(i..i + 2)?, 16).ok())
            .collect();
        MoveAnswer::decode(&bytes?[..]).ok()
    });
    (id, m)
}

impl World {
    /// The pending roles of m failed: the sessions role didn't move (move_unpend); the
    /// windows told to go come back from this build.
    fn unpend(&mut self, host: &mut dyn Host, m: &mut MoveAnswer, why: &str) {
        for r in m.roles.iter_mut() {
            if r.outcome != MoveOutcome::MovePending as i32 {
                continue;
            }
            r.outcome = MoveOutcome::MoveFailed as i32;
            r.reason = format!("the sessions role did not move ({why}); this build's copy starts again");
        }
        if let Some(lines) = self.carried_window.take() {
            if let Some(me) = host.self_path() {
                self.start_windows(host, &lines, &me);
            }
        }
    }

    /// Hands m to the build the sessions role moves to (move_save_answer).
    fn save_answer(&mut self, m: &MoveAnswer) {
        self.carried_answer = Some(answer_text(m));
    }

    /// The answer an older build of this world handed over, and its move
    /// (move_take_answer).
    fn take_answer(&mut self) -> Option<(u64, Option<MoveAnswer>)> {
        let text = self.carried_answer.take()?;
        Some(parse_answer(&text))
    }

    /// Answers the waits for the last move's whole answer (move_answer_waiters); one for
    /// another move is answered why.
    fn answer_waiters(&mut self, host: &mut dyn Host) {
        for (id, asker) in std::mem::take(&mut self.waiters) {
            let answer = match &self.last {
                Some((last, m)) if *last == id => Ok(m.clone()),
                _ => Err(format!("move {id}'s answer did not reach this sessions role")),
            };
            match asker {
                Asker::Item(item) => {
                    match answer {
                        Ok(m) => host.item_answer(item, m),
                        Err(why) => host.item_error(item, &why),
                    }
                    host.item_continue(item);
                }
                Asker::Ticket(t) => host.answer_wait(t, answer),
            }
        }
    }

    /// A tool's WaitMove (server_move_wait): Err if this build knows no such move, Some if
    /// its whole answer is known, else None and held until the move is done.
    pub fn wait(&mut self, id: u64, ticket: u64) -> Result<Option<MoveAnswer>, String> {
        match &self.last {
            Some((last, m)) if *last == id => {
                if self.last_done {
                    return Ok(Some(m.clone()));
                }
            }
            _ => return Err(format!("no move {id} is known to this sessions role")),
        }
        self.wait_carried(id, ticket);
        Ok(None)
    }

    /// A WaitMove the old build held, carried here with its connection
    /// (server_move_wait_carried): held for its move, which this build learns once it has
    /// taken over.
    pub fn wait_carried(&mut self, id: u64, ticket: u64) {
        self.waiters.push((id, Asker::Ticket(ticket)));
    }

    /// A tool's held WaitMove whose connection has gone (server_move_wait_cancel).
    pub fn wait_cancel(&mut self, ticket: u64) {
        self.waiters.retain(|(_, a)| *a != Asker::Ticket(ticket));
    }

    /// A gone client's wait-move commands end unanswered, so its queue can empty
    /// (server_move_client_lost).
    pub fn client_lost(&mut self, host: &mut dyn Host, c: ClientId) {
        let mut keep = Vec::new();
        for (id, asker) in std::mem::take(&mut self.waiters) {
            match asker {
                Asker::Item(item) if host.item_client(item) == Some(c) => host.item_continue(item),
                _ => keep.push((id, asker)),
            }
        }
        self.waiters = keep;
    }

    /// The last move's answer is the one this build has (move_set_last).
    fn set_last(&mut self, id: u64, m: MoveAnswer, done: bool) {
        self.last = Some((id, m));
        self.last_done = done;
    }

    /// The move's end (move_finish): windows start (now, or by the new build once the
    /// sessions role has moved), the sessions role moves last, and the move is answered.
    fn finish(&mut self, host: &mut dyn Host, ri: usize) {
        let start = std::mem::take(&mut self.runs[ri].start);
        if !start.is_empty() {
            if self.runs[ri].sessions {
                self.carried_window = Some(start);
            } else {
                let exe = self.runs[ri].exe.clone();
                self.start_windows(host, &start, &exe);
            }
        }
        if self.runs[ri].continued {
            // Every role is answered: the move's whole answer is known.
            if let Some((_, last)) = &mut self.last {
                *last = self.runs[ri].m.clone();
            }
            self.last_done = true;
            self.answer_waiters(host);
            self.pendings_free(host, ri);
            self.runs.remove(ri);
            return;
        }
        if self.runs[ri].sessions {
            let (pid, exe, item) = (self.runs[ri].sessions_pid, self.runs[ri].exe.clone(), self.runs[ri].item);
            match crate::conductor::check_file(&exe) {
                Err(cause) => {
                    let mut m = std::mem::take(&mut self.runs[ri].m);
                    outcome(host, item, &mut m, "sessions", pid, MoveOutcome::MoveFailed, Some(&cause));
                    self.unpend(host, &mut m, &cause);
                    self.runs[ri].m = m;
                }
                Ok(()) => {
                    // Moved once the new build runs: it answers this and the windows it
                    // starts. A WaitMove that reaches this build first is held here and
                    // carried there with its connection; if the conductor fails, this build
                    // answers it (upgrade_failed).
                    let run = &mut self.runs[ri];
                    outcome(
                        host,
                        item,
                        &mut run.m,
                        "sessions",
                        pid,
                        MoveOutcome::MovePending,
                        Some("answered once the new build has taken over; ordos wait-move answers it"),
                    );
                    let m = self.runs[ri].m.clone();
                    self.save_answer(&m);
                    self.set_last(m.r#move, m, false);
                    self.handing_over = true;
                    // The conductor takes it from here, once this call is done.
                    self.upgrade = Some(exe);
                }
            }
        }
        let m = self.runs[ri].m.clone();
        if let Some(item) = self.runs[ri].item {
            host.item_answer(item, m);
        }
        self.pendings_free(host, ri);
        self.runs.remove(ri);
    }

    /// `ordos move` (cmd_move_world_exec): the roles OrdosMove names move; Ok(true) when the
    /// command waits (a notice, a pending role), Err with what is wrong with it.
    pub fn move_world(&mut self, host: &mut dyn Host, item: u64, req: &OrdosMove) -> Result<bool, String> {
        let folder = req.folder.as_str();
        let place = (!req.window.is_empty()).then_some(req.window.as_str());
        if let Some(p) = place.filter(|p| *p != "front" && *p != "behind") {
            return Err(format!("-w is front or behind, not {p}"));
        }
        let seconds = match req.notice {
            None => NOTICE_SECONDS,
            Some(0) => return Err("notice too small".into()),
            Some(n) if n > 3600 => return Err("notice too large".into()),
            Some(n) => n,
        };
        // A role's new words take the world's file as named (move_new_argv's
        // platform_world_file): a process that names none (the dev binary) starts each role
        // from the new build's file of the same name. The new build itself is its world file,
        // else this process's own name.
        let named = host.world_file();
        let world = named.as_deref();
        let own = named.clone().or_else(|| {
            host.self_path().map(|p| p.rsplit(['/', '\\']).next().unwrap_or(&p).to_string())
        });
        // The move's number, for wait-move (carried with the move's part).
        let number = 1 + self.carried_id.as_deref().map_or(0, |s| {
            s.chars().take_while(|c| c.is_ascii_digit()).collect::<String>().parse().unwrap_or(0)
        });
        self.carried_id = Some(number.to_string());
        let n = self.number();
        let exe = format!("{folder}{SEP}{}", own.as_deref().unwrap_or(if cfg!(windows) { "ordos.exe" } else { "ordos" }));
        self.runs.push(Run {
            n,
            item: Some(item),
            m: MoveAnswer {
                build: folder.to_string(),
                r#move: number,
                ..Default::default()
            },
            folder: folder.to_string(),
            exe: exe.clone(),
            sessions: false,
            sessions_pid: 0,
            waiting: 0,
            start: String::new(),
            pendings: Vec::new(),
            pending: 0,
            in_exec: true,
            scheduled: false,
            continued: false,
        });
        let ri = self.runs.len() - 1;
        let named = |list: &[String], role: &str| list.iter().any(|r| r == role);
        let mut windows = 0;
        for r in host.running() {
            if r.client.is_some() {
                windows += 1;
            }
            if !named(&req.changed, &r.role) {
                continue;
            }
            if r.folder == folder {
                let run = &mut self.runs[ri];
                outcome(host, Some(item), &mut run.m, &r.role, r.pid, MoveOutcome::MoveUnchanged, None);
                continue;
            }
            if r.role == "sessions" {
                self.runs[ri].sessions = true;
                self.runs[ri].sessions_pid = r.pid;
                continue;
            }
            // Holding something a person started (its ordos.toml's move = "keep", or
            // started held): left on its build until it ends.
            if named(&req.kept, &r.role) || host.held(r.pid) {
                let run = &mut self.runs[ri];
                outcome(
                    host,
                    Some(item),
                    &mut run.m,
                    &r.role,
                    r.pid,
                    MoveOutcome::MoveKept,
                    Some("kept: it holds something a person started and stays on its build until it ends"),
                );
                continue;
            }
            if let Some(c) = r.client {
                // A window: its notice first. It comes back where it was, behind if it
                // didn't have the focus, unless the move is told (-w).
                let behind = match place {
                    Some(p) => p == "behind",
                    None => !host.client_focused(c),
                };
                self.notice_show(host, ri, &r, seconds, behind, world);
                continue;
            }
            if r.resident {
                // A menu resident: its replacement starts from the new build and is up once
                // it says it serves; the old copy takes the menus until then.
                let pi = self.pending_add(host, ri, &r, Kind::Resident, Readiness::Told);
                let n = self.runs[ri].pendings[pi].n;
                match host.resident_move(r.pid, folder, token(Tell::ResidentUp, n)) {
                    Err(cause) => self.pending_done(host, ri, pi, MoveOutcome::MoveFailed, Some(&cause), 0, None, 0, RoleRestored::Running),
                    Ok(new_pid) => {
                        self.runs[ri].pendings[pi].new_pid = new_pid;
                        self.pending_arm(host, ri, pi);
                    }
                }
                continue;
            }
            if named(&req.message, &r.role) {
                // It moves itself at its own moment: a pane's by its pane's next program,
                // one outside panes by its successor in the same instance.
                let readiness = readiness_of(host, req, &r);
                let pi = self.pending_add(host, ri, &r, Kind::Itself, readiness);
                let n = self.runs[ri].pendings[pi].n;
                if let Some(pane) = r.pane {
                    host.expect_pane(pane, readiness, token(Tell::Up, n));
                } else if let Some((id, _)) = host.instance(r.pid) {
                    if let Watch::Ended(ss) = host.watch(id, WatchFor::Up, r.pid, token(Tell::Up, n)) {
                        self.up(host, ri, pi, &ss);
                    }
                } else {
                    self.pending_done(host, ri, pi, MoveOutcome::MoveFailed, Some("the world has no record of starting it"), 0, None, 0, RoleRestored::None);
                    continue;
                }
                let moving = Moving {
                    folder: folder.to_string(),
                    role: r.role.clone(),
                    exe: exe.clone(),
                };
                if host.tell_moving(r.pid, moving) > 0 {
                    self.pending_arm(host, ri, pi);
                    continue;
                }
                // Not listening: a pane's is respawned, another restarted.
                Self::unwatch(host, n);
                let run = &mut self.runs[ri];
                if let Some(pane) = r.pane {
                    host.set_pane_number(pane, "remain-on-exit", run.pendings[pi].remain);
                }
                if !run.pendings[pi].done {
                    run.pending -= 1;
                }
                run.pendings.remove(pi);
            }
            if r.pane.is_none() {
                let readiness = readiness_of(host, req, &r);
                if self.restart_role(host, ri, &r, readiness, world).is_err() {
                    let run = &mut self.runs[ri];
                    outcome(
                        host,
                        Some(item),
                        &mut run.m,
                        &r.role,
                        r.pid,
                        MoveOutcome::MoveFailed,
                        Some("it runs outside a pane, is not listening for Moving, and the world has no record of starting it"),
                    );
                }
                continue;
            }
            let readiness = readiness_of(host, req, &r);
            let pi = self.pending_add(host, ri, &r, Kind::Pane, readiness);
            let n = self.runs[ri].pendings[pi].n;
            let pane = r.pane.unwrap();
            host.expect_pane(pane, readiness, token(Tell::Up, n));
            let words = new_words(&r, folder, world);
            match host.pane_respawn(pane, &words, Some(item)) {
                Err(cause) => self.fail(host, ri, pi, &cause, 0, "", 0),
                Ok(()) => self.pending_arm(host, ri, pi),
            }
        }
        // Told where the world's window goes (at-update, once its bridge has ended the old
        // build's windows), and none is running: one starts there.
        if let Some(p) = place.filter(|_| windows == 0) {
            let label = host.socket_label();
            let argv = [exe.clone(), "window".into(), "--world".into(), label];
            let words = window_words(&argv, p == "behind");
            self.runs[ri].start.push_str(&format!("0\t{words}\n"));
        }
        let run = &mut self.runs[ri];
        run.in_exec = false;
        if run.waiting != 0 || run.pending != 0 {
            return Ok(true);
        }
        self.finish(host, ri);
        Ok(false)
    }

    /// `ordos wait-move` as a command (cmd_wait_move_exec): Ok(true) when it waits.
    pub fn wait_move(&mut self, host: &mut dyn Host, item: u64, id: u64) -> Result<bool, String> {
        match &self.last {
            Some((last, m)) if *last == id => {
                if self.last_done {
                    host.item_answer(item, m.clone());
                    return Ok(false);
                }
            }
            _ => return Err(format!("no move {id} is known to this sessions role")),
        }
        // A command waiting holds its client's queue, which the conductor waits to be
        // empty: it would wait for itself. A tool's WaitMove sent on its own holds no queue.
        if self.handing_over {
            return Err(format!(
                "the sessions role is handing move {id} to its new build; send WaitMove on its own, not in a Batch or as a command"
            ));
        }
        self.waiters.push((id, Asker::Item(item)));
        Ok(true)
    }

    /// Starts the windows in lines from exe, each once the window it replaces has ended
    /// (server_move_start_windows): told as each old window ends, never asked on a timer
    /// (kb ordos-no-polling-between-our-pieces).
    pub fn start_windows(&mut self, host: &mut dyn Host, lines: &str, exe: &str) {
        let n = self.number();
        self.startings.push((n, Starting { lines: lines.to_string(), exe: exe.to_string(), waiting: 1 }));
        for line in lines.split('\n').filter(|l| !l.is_empty()) {
            let old = leading_number(line);
            if old <= 0 {
                continue;
            }
            match host.watch_end_pid(old as u32, token(Tell::StartEnded, n)) {
                Watch::Watching => {
                    if let Some((_, s)) = self.startings.iter_mut().find(|(k, _)| *k == n) {
                        s.waiting += 1;
                    }
                }
                Watch::Cannot => host.log_debug(&format!("move: can't watch window {old} end")),
                Watch::Ended(_) => {}
            }
        }
        self.start_ended(host, n);
    }

    /// An old window has ended: once every one has, the new ones start (move_start_ended).
    fn start_ended(&mut self, host: &mut dyn Host, n: u32) {
        let Some(i) = self.startings.iter().position(|(k, _)| *k == n) else { return };
        self.startings[i].1.waiting -= 1;
        if self.startings[i].1.waiting != 0 {
            return;
        }
        let (_, ms) = self.startings.remove(i);
        for line in ms.lines.split('\n').filter(|l| !l.is_empty()) {
            let Some((_, words)) = line.split_once('\t') else { continue };
            let mut argv = tab_words(words);
            argv[0] = ms.exe.clone();
            match host.start_window(&argv) {
                Ok(_) => host.message(&format!("move: the window started from {}", ms.exe)),
                Err(cause) => {
                    host.log_event("move: can't start a window", &[("why", Some(&cause))]);
                    host.message("the move could not start the window");
                }
            }
        }
    }

    /// This build took over from another in a move (server_move_restored): it completes the
    /// move's answer the old build handed over and starts the windows that waited for it,
    /// each moved once it connects; wait-move reads the whole answer once none is pending.
    pub fn restored(&mut self, host: &mut dyn Host) {
        let Some(me) = host.self_path() else { return };
        let taken = self.take_answer();
        let lines = self.carried_window.take().unwrap_or_default();
        let Some((id, Some(mut m))) = taken else {
            if !lines.is_empty() {
                self.start_windows(host, &lines, &me);
            }
            // A wait carried for a move whose answer didn't come.
            self.answer_waiters(host);
            return;
        };
        let own = std::process::id();
        let pendings: Vec<u32> = m
            .roles
            .iter()
            .filter(|r| r.role == "sessions" && r.outcome == MoveOutcome::MovePending as i32)
            .map(|r| r.pid)
            .collect();
        for pid in pendings {
            outcome_of(host, None, &mut m, "sessions", pid, MoveOutcome::MoveMoved, None, 0, None, own, RoleRestored::None);
        }
        self.set_last(id, m.clone(), false);
        let n = self.number();
        self.runs.push(Run {
            n,
            item: None,
            m,
            folder: String::new(),
            exe: me.clone(),
            sessions: false,
            sessions_pid: 0,
            waiting: 0,
            start: String::new(),
            pendings: Vec::new(),
            pending: 0,
            in_exec: true,
            scheduled: false,
            continued: true,
        });
        let ri = self.runs.len() - 1;
        for line in lines.split('\n').filter(|l| !l.is_empty()) {
            let Some((pid, words)) = line.split_once('\t') else { continue };
            let pid = leading_number(pid).max(0) as u32;
            let mut argv = tab_words(words);
            // Started from this build's file; nothing older to start again.
            argv[0] = me.clone();
            let role = argv.get(1).cloned().unwrap_or_else(|| "window".into());
            self.window_pending(host, ri, &role, pid, argv, Vec::new());
        }
        self.runs[ri].in_exec = false;
        self.check(host, ri);
    }

    /// The sessions role did not move after all (server_move_upgrade_failed): this build
    /// answers the move's pending roles failed and starts its own windows again.
    pub fn upgrade_failed(&mut self, host: &mut dyn Host, why: &str) {
        let Some((id, m)) = self.take_answer() else { return };
        let Some(mut m) = m else { return };
        let pendings: Vec<u32> = m
            .roles
            .iter()
            .filter(|r| r.role == "sessions" && r.outcome == MoveOutcome::MovePending as i32)
            .map(|r| r.pid)
            .collect();
        for pid in pendings {
            outcome_of(host, None, &mut m, "sessions", pid, MoveOutcome::MoveFailed, Some(why), 0, None, 0, RoleRestored::Running);
        }
        self.handing_over = false;
        self.unpend(host, &mut m, why);
        self.set_last(id, m, true);
        self.answer_waiters(host);
    }

    /// What a token tells, when the host tells it (a watch, a timer, a menu's answer).
    pub fn told(&mut self, host: &mut dyn Host, t: Token, ss: &Started) {
        let Some((tell, n)) = untoken(t) else { return };
        match tell {
            Tell::CheckDue => {
                if let Some(ri) = self.runs.iter().position(|r| r.n == n) {
                    self.runs[ri].scheduled = false;
                    self.check(host, ri);
                }
            }
            Tell::NoticeTimer => self.notice_timer(host, n),
            Tell::NoticeChoice => {}
            Tell::StartEnded => self.start_ended(host, n),
            Tell::Up | Tell::Restart | Tell::MoverEnded | Tell::ResidentUp | Tell::Restore => {
                let Some((ri, pi)) = self.find_pending(n) else { return };
                match tell {
                    Tell::Up => self.up(host, ri, pi, ss),
                    Tell::Restart => self.restart(host, ri, pi),
                    Tell::MoverEnded => self.mover_ended(host, ri, pi, ss),
                    Tell::ResidentUp => self.resident_up(host, ri, pi, !ss.ended, ss.exit),
                    _ => self.restore(host, ri, pi),
                }
            }
        }
    }
}

/// A line's leading number as strtol reads it (spaces, a sign, digits; else 0).
fn leading_number(s: &str) -> i64 {
    let s = s.trim_start();
    let (sign, rest) = match s.strip_prefix('-') {
        Some(r) => (-1, r),
        None => (1, s.strip_prefix('+').unwrap_or(s)),
    };
    let digits: String = rest.chars().take_while(|c| c.is_ascii_digit()).collect();
    sign * digits.parse::<i64>().unwrap_or(0)
}
