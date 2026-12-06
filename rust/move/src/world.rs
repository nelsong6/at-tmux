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
    /// A dead pane whose role came to nothing goes, once its end is done with
    /// (move_pane_gone's event_once).
    PaneGone,
}

impl Tell {
    const ALL: [Tell; 10] = [
        Tell::Up,
        Tell::Restart,
        Tell::MoverEnded,
        Tell::ResidentUp,
        Tell::Restore,
        Tell::CheckDue,
        Tell::NoticeTimer,
        Tell::NoticeChoice,
        Tell::StartEnded,
        Tell::PaneGone,
    ];
}

/// The panes whose remain-on-exit a move has set, each with the value it had before (+ 1), as
/// this server option's lines ("<pane>\t<remain>"), which the sessions part carries across a
/// hand-over (MOVE_REMAIN). A pane a move marked is told apart from one a person set, so the
/// build that takes over puts back what a move it doesn't carry left set (remain_restore,
/// ORD-64); a pane already marked keeps the value from before any move.
pub const MOVE_REMAIN: &str = "@ordos-move-remain";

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
    /// A role that moves itself outside panes: the instance its successor starts in, which the
    /// new build watches once it has the move.
    pub inst: u64,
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
    /// Its pane is as it was.
    pub back: bool,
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
    /// Answered already, its roles that move themselves still pending (ORD-46): the command's
    /// answer, or the sessions role's move, waited for none of them. Its answer is the last
    /// move's (World::last), or its own (`m`) once a later move has replaced that (`owns_m`).
    /// The C's `dead` (a run freed with a check due) has no counterpart: a check finds its run
    /// by number, and a run gone is not found.
    pub trailing: bool,
    pub owns_m: bool,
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
    /// The roles that move themselves the handing run carried, as the old build handed them
    /// over (pendings_text's lines).
    pub carried_pendings: Option<String>,
    pub runs: Vec<Run>,
    pub notices: Vec<Notice>,
    pub startings: Vec<(u32, Starting)>,
    pub waiters: Vec<(u64, Asker)>,
    /// The last move's number and answer, and whether it is whole.
    pub last: Option<(u64, MoveAnswer)>,
    pub last_done: bool,
    /// Nothing of it is pending but roles that move themselves at their own moment, which
    /// wait-move doesn't wait for (ORD-46): it answers what it has, those roles pending, and a
    /// later wait-move what has come since.
    pub last_settled: bool,
    /// This build has handed its move to the conductor, which hasn't failed.
    pub handing_over: bool,
    /// The run (by number) whose sessions role is being handed over with roles that move
    /// themselves still pending: they are watched here until the hand-over, and the move's
    /// part carries them to the new build (part::MovePart's save).
    pub handing_run: Option<u32>,
    /// Dead panes to go once their end is done with (move_pane_gone), by timer number.
    pub gone: Vec<(u32, PaneId)>,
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

    /// The answer run ri completes: its own, or, trailing without one of its own, the last
    /// move's (the C's run->m pointing at move_last).
    fn answer_of(&mut self, ri: usize) -> &mut MoveAnswer {
        let run = &self.runs[ri];
        if run.trailing && !run.owns_m && self.last.is_some() {
            return &mut self.last.as_mut().unwrap().1;
        }
        &mut self.runs[ri].m
    }
}

/// The value from before a move pane had (+ 1), or 0 when no move marked it
/// (move_remain_marked).
fn remain_marked(host: &dyn Host, pane: PaneId) -> i64 {
    let Some(text) = host.server_option(MOVE_REMAIN) else { return 0 };
    for line in text.split('\n') {
        if let Some((p, rest)) = mark_line(line) {
            if p == pane.0 as u64 {
                return leading_number(rest);
            }
        }
    }
    0
}

/// A mark line's pane and what follows its tab, as strtoul and the C's check of the tab read
/// it.
fn mark_line(line: &str) -> Option<(u64, &str)> {
    let digits = line.chars().take_while(|c| c.is_ascii_digit()).count();
    let rest = line[digits..].strip_prefix('\t')?;
    Some((line[..digits].parse().unwrap_or(0), rest))
}

/// Sets or (remain 0) drops pane's mark (move_remain_mark).
fn remain_mark(host: &mut dyn Host, pane: PaneId, remain: i64) {
    let mut out = String::new();
    if let Some(text) = host.server_option(MOVE_REMAIN) {
        for line in text.split_inclusive('\n') {
            if mark_line(line).is_some_and(|(p, _)| p == pane.0 as u64) {
                continue;
            }
            out.push_str(line);
        }
    }
    if remain != 0 {
        out.push_str(&format!("{}\t{remain}\n", pane.0));
    }
    if out.is_empty() {
        host.remove_server_option(MOVE_REMAIN);
    } else {
        host.set_server_option(MOVE_REMAIN, &out);
    }
}

/// enum started_readiness's numbers, as the move's part writes them.
fn readiness_number(r: Readiness) -> i64 {
    match r {
        Readiness::Started => 0,
        Readiness::Told => 1,
        Readiness::Connected => 2,
    }
}

fn readiness_from_number(n: i64) -> Readiness {
    match n {
        1 => Readiness::Told,
        2 => Readiness::Connected,
        _ => Readiness::Started,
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
    /// its old copy. A pane an earlier move still marks keeps its value from before.
    fn pending_add(&mut self, host: &mut dyn Host, ri: usize, r: &Running, kind: Kind, readiness: Readiness) -> usize {
        let n = self.number();
        let mut remain = 0;
        if let Some(pane) = r.pane {
            let marked = remain_marked(host, pane);
            if marked != 0 {
                remain = marked - 1;
            } else {
                remain = host.pane_number(pane, "remain-on-exit");
                remain_mark(host, pane, remain + 1);
            }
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
            inst: 0,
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
            back: false,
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
        let run = &self.runs[ri];
        let (item, role, pid) = (run.item, run.pendings[pi].role.clone(), run.pendings[pi].pid);
        outcome_of(host, item, self.answer_of(ri), &role, pid, o, reason, exit, output, new_pid, restored);
        self.pane_back(host, ri, pi);
        self.runs[ri].pending -= 1;
        self.check_later(host, ri);
    }

    /// Whether a pending role other than (ri, pi), not yet answered, holds pane; a run being
    /// freed (`freeing`, out of the C's list by then) holds nothing (move_pane_held).
    fn pane_held(&self, pane: PaneId, ri: usize, pi: usize, freeing: Option<usize>) -> bool {
        self.runs.iter().enumerate().any(|(rj, run)| {
            Some(rj) != freeing
                && run
                    .pendings
                    .iter()
                    .enumerate()
                    .any(|(pj, p)| (rj, pj) != (ri, pi) && p.pane == Some(pane) && !p.done)
        })
    }

    /// The pane of pending (ri, pi) as it was before the move, once it is answered
    /// (move_pane_back): its remain-on-exit put back and its mark dropped (a pane another
    /// move still holds keeps what that one set), and, dead with nothing running again where
    /// it would have gone, the pane goes. Done as each role is answered, not when the move
    /// ends: a move may go on for long after (a role that never answers).
    fn pane_back(&mut self, host: &mut dyn Host, ri: usize, pi: usize) {
        let mp = &mut self.runs[ri].pendings[pi];
        let Some(pane) = mp.pane else { return };
        if mp.back {
            return;
        }
        mp.back = true;
        let (remain, lost) = (mp.remain, mp.lost);
        if !host.pane_exists(pane) {
            remain_mark(host, pane, 0);
            return;
        }
        if self.pane_held(pane, ri, pi, None) {
            return;
        }
        remain_mark(host, pane, 0);
        host.set_pane_number(pane, "remain-on-exit", remain);
        if lost && host.pane_is_exited(pane) && remain == 0 {
            let n = self.number();
            self.gone.push((n, pane));
            host.timer(token(Tell::PaneGone, n), Duration::ZERO);
        }
    }

    /// A dead pane whose role came to nothing goes, once its end is done with
    /// (move_pane_gone).
    fn pane_gone(&mut self, host: &mut dyn Host, n: u32) {
        let Some(i) = self.gone.iter().position(|(k, _)| *k == n) else { return };
        let (_, pane) = self.gone.remove(i);
        if host.pane_exists(pane) && host.pane_is_exited(pane) {
            host.pane_destroy(pane);
        }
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

    /// Forgets every pending role of a run that is going (move_pendings_free): one not
    /// answered (the move ended first) has its pane put back now, unless another move holds it.
    fn pendings_free(&mut self, host: &mut dyn Host, ri: usize) {
        for pi in 0..self.runs[ri].pendings.len() {
            Self::unwatch(host, self.runs[ri].pendings[pi].n);
            self.window_came(host, ri, pi);
            let mp = &mut self.runs[ri].pendings[pi];
            let Some(pane) = mp.pane.filter(|_| !mp.back) else { continue };
            mp.back = true;
            let remain = mp.remain;
            if !host.pane_exists(pane) {
                remain_mark(host, pane, 0);
            } else if !self.pane_held(pane, ri, pi, Some(ri)) {
                remain_mark(host, pane, 0);
                host.set_pane_number(pane, "remain-on-exit", remain);
            }
        }
        self.runs[ri].pendings.clear();
    }

    /// Forgets run ri (move_run_free), now: the C waits for a check due on it, which here
    /// finds no run by its number.
    fn run_free(&mut self, host: &mut dyn Host, ri: usize) {
        self.pendings_free(host, ri);
        self.runs.remove(ri);
    }

    /// Whether every role run ri still waits on moves itself at its own moment (told Moving,
    /// its old copy not being started again): what the move doesn't wait for (ORD-64). Such a
    /// role answers once its successor is up, which may be when it is safe (tuimail), at the
    /// end of a Claude turn (at-claude's host), or never; the sessions role moves meanwhile,
    /// and the new build watches it (move_only_itself).
    fn only_itself(&self, ri: usize) -> bool {
        self.runs[ri]
            .pendings
            .iter()
            .filter(|p| !p.done)
            .all(|p| p.kind == Kind::Itself && !p.restoring)
    }

    /// A trailing run has no role pending: the move's whole answer is known, and the
    /// wait-moves waiting for it are answered. One being handed over has the sessions role's
    /// own move left, which the new build answers (move_trail_end).
    fn trail_end(&mut self, host: &mut dyn Host, ri: usize) {
        let run = &self.runs[ri];
        if self.handing_run == Some(run.n) {
            self.handing_run = None;
        } else if !run.owns_m {
            self.last_done = true;
            self.last_settled = true;
            self.answer_waiters(host);
        }
        self.run_free(host, ri);
    }

    /// A trailing run: whole once nothing is pending, settled once only roles that move
    /// themselves are (move_trail_check).
    fn trail_check(&mut self, host: &mut dyn Host, ri: usize) {
        let run = &self.runs[ri];
        if run.pending == 0 {
            return self.trail_end(host, ri);
        }
        if self.handing_run != Some(run.n) && !run.owns_m && !self.last_settled && self.only_itself(ri) {
            self.last_settled = true;
            self.answer_waiters(host);
        }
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

    /// The move ends once every notice is answered and every new copy is up or has failed,
    /// or once only roles that move themselves are left (ORD-46), whether or not the sessions
    /// role moves (move_check).
    fn check(&mut self, host: &mut dyn Host, ri: usize) {
        let run = &self.runs[ri];
        if run.in_exec || run.waiting != 0 {
            return;
        }
        if run.trailing {
            return self.trail_check(host, ri);
        }
        if run.pending != 0 && !self.only_itself(ri) {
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
    /// The roles that move themselves run `ri` still watches, by role and copy
    /// (move_watching's question, asked of each).
    fn watching(&self, ri: Option<usize>) -> Vec<(String, u32)> {
        let Some(ri) = ri else { return Vec::new() };
        self.runs[ri].pendings.iter().filter(|p| !p.done).map(|p| (p.role.clone(), p.pid)).collect()
    }

    /// The pending roles of m failed: the sessions role didn't move (move_unpend); the
    /// windows told to go come back from this build. A role that moves itself, which the run
    /// still watches (`watching`), stays pending: it moves at its own moment whatever the
    /// sessions role did, and is answered then.
    fn unpend(&mut self, host: &mut dyn Host, m: &mut MoveAnswer, why: &str, watching: &[(String, u32)]) {
        for r in m.roles.iter_mut() {
            if r.outcome != MoveOutcome::MovePending as i32 {
                continue;
            }
            if watching.iter().any(|(role, pid)| *role == r.role && *pid == r.pid) {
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
    /// its answer is known (whole, or with only roles that move themselves pending, ORD-46),
    /// else None and held until it is.
    pub fn wait(&mut self, id: u64, ticket: u64) -> Result<Option<MoveAnswer>, String> {
        match &self.last {
            Some((last, m)) if *last == id => {
                if self.last_done || self.last_settled {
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

    /// The last move's answer is the one this build has (move_set_last). A trailing run of the
    /// move it replaces keeps that answer as its own.
    fn set_last(&mut self, id: u64, m: MoveAnswer, done: bool) {
        if let Some((_, last)) = &self.last {
            for run in self.runs.iter_mut().filter(|r| r.trailing && !r.owns_m) {
                run.m = last.clone();
                run.owns_m = true;
            }
        }
        self.last = Some((id, m));
        self.last_done = done;
        self.last_settled = done;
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
        // Roles that move themselves and haven't yet: the move doesn't wait for them (ORD-46),
        // nor does the sessions role's when it moves too, so ordos move returns and a release
        // reaches a PC by itself. Each is answered pending, watched here (until the hand-over,
        // then by the new build), and answered once its successor is up (kb
        // ordos-move-moved-means-running), through ordos wait-move.
        let item = self.runs[ri].item;
        for pi in 0..self.runs[ri].pendings.len() {
            let run = &mut self.runs[ri];
            let mp = &run.pendings[pi];
            if mp.done {
                continue;
            }
            let reason = format!(
                "it moves itself at its own moment, which the move doesn't wait for; {}; ordos wait-move answers it",
                mp.waiting.as_deref().unwrap_or("pending")
            );
            let (role, pid) = (mp.role.clone(), mp.pid);
            outcome(host, item, &mut run.m, &role, pid, MoveOutcome::MovePending, Some(&reason));
        }
        let mut handed = false;
        if self.runs[ri].sessions {
            let (pid, exe) = (self.runs[ri].sessions_pid, self.runs[ri].exe.clone());
            match crate::conductor::check_file(&exe) {
                Err(cause) => {
                    let mut m = std::mem::take(&mut self.runs[ri].m);
                    outcome(host, item, &mut m, "sessions", pid, MoveOutcome::MoveFailed, Some(&cause));
                    let watching = self.watching(Some(ri));
                    self.unpend(host, &mut m, &cause, &watching);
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
                    handed = true;
                    // The conductor takes it from here, once this call is done.
                    self.upgrade = Some(exe);
                }
            }
        }
        // What wait-move reads while roles that move themselves are pending.
        if self.runs[ri].pending != 0 && !handed {
            let m = self.runs[ri].m.clone();
            self.set_last(m.r#move, m, false);
        }
        let m = std::mem::take(&mut self.runs[ri].m);
        if let Some(item) = item {
            host.item_answer(item, m);
        }
        if self.runs[ri].pending == 0 {
            return self.run_free(host, ri);
        }
        let run = &mut self.runs[ri];
        run.item = None;
        run.trailing = true;
        run.owns_m = false;
        if handed {
            self.handing_run = Some(run.n);
        } else {
            self.trail_check(host, ri);
        }
    }

    /// A move starts while an earlier one still waits on roles that move themselves (a
    /// release while tuimail has yet to find a safe moment): this move tells each Moving
    /// again, from its own records, and answers it. The earlier move answers each failed, its
    /// old copy running on, before this one watches the same panes, and is whole once nothing
    /// else of it is pending (move_retire).
    fn retire(&mut self, host: &mut dyn Host, next: u64) {
        for ri in 0..self.runs.len() {
            if !self.runs[ri].trailing {
                continue;
            }
            for pi in 0..self.runs[ri].pendings.len() {
                let mp = &self.runs[ri].pendings[pi];
                if mp.done || mp.kind != Kind::Itself || mp.restoring {
                    continue;
                }
                let reason = format!("move {next} started before it moved itself, and moves it instead; its old copy carries on");
                self.pending_done(host, ri, pi, MoveOutcome::MoveFailed, Some(&reason), 0, None, 0, RoleRestored::Running);
            }
            // Its wait-moves read it whole before this move replaces it.
            let run = &self.runs[ri];
            if run.pending == 0 && self.handing_run != Some(run.n) && !run.owns_m {
                self.last_done = true;
                self.last_settled = true;
                self.answer_waiters(host);
            }
        }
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
        let world = host.world_file().or_else(|| {
            host.self_path().map(|p| p.rsplit(['/', '\\']).next().unwrap_or(&p).to_string())
        });
        let world = world.as_deref();
        // The move's number, for wait-move (carried with the move's part).
        let number = 1 + self.carried_id.as_deref().map_or(0, |s| {
            s.chars().take_while(|c| c.is_ascii_digit()).collect::<String>().parse().unwrap_or(0)
        });
        self.carried_id = Some(number.to_string());
        let n = self.number();
        let exe = format!("{folder}{SEP}{}", world.unwrap_or(if cfg!(windows) { "ordos.exe" } else { "ordos" }));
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
            trailing: false,
            owns_m: false,
        });
        let ri = self.runs.len() - 1;
        self.retire(host, number);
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
                    self.runs[ri].pendings[pi].inst = id;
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
        if run.waiting != 0 || (run.pending != 0 && !self.only_itself(ri)) {
            return Ok(true);
        }
        self.finish(host, ri);
        Ok(false)
    }

    /// `ordos wait-move` as a command (cmd_wait_move_exec): Ok(true) when it waits.
    pub fn wait_move(&mut self, host: &mut dyn Host, item: u64, id: u64) -> Result<bool, String> {
        match &self.last {
            Some((last, m)) if *last == id => {
                if self.last_done || self.last_settled {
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
    /// move's answer the old build handed over (its sessions role moved, now that this build
    /// runs), starts the windows that waited for it, each moved once it connects, and waits on
    /// the roles that move themselves the old build carried (ORD-46); wait-move reads the
    /// answer once nothing but those is pending, and whole once none is. An older build that
    /// handed over only the windows has them started as before.
    pub fn restored(&mut self, host: &mut dyn Host) {
        let Some(me) = host.self_path() else { return };
        let taken = self.take_answer();
        let lines = self.carried_window.take().unwrap_or_default();
        let Some((id, Some(mut m))) = taken else {
            if !lines.is_empty() {
                self.start_windows(host, &lines, &me);
            }
            self.carried_pendings = None;
            self.remain_restore(host, None);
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
        self.set_last(id, m, false);
        let n = self.number();
        self.runs.push(Run {
            n,
            item: None,
            m: MoveAnswer::default(),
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
            trailing: true,
            owns_m: false,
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
        if let Some(text) = self.carried_pendings.take() {
            for line in text.split('\n').filter(|l| !l.is_empty()) {
                self.pending_take(host, ri, line);
            }
        }
        self.remain_restore(host, Some(ri));
        self.runs[ri].in_exec = false;
        self.check(host, ri);
    }

    /// The roles that move themselves run ri still waits on, as text for the move's part
    /// (ORD-46), one line each: pid, pane + 1, the pane's remain-on-exit + 1, readiness,
    /// since, the instance its successor is in (0: its pane's next program, not started yet),
    /// its movers' instances (comma separated, or -), the role, then the words it ran with,
    /// tab-separated (move_pendings_text). Each is referred to by the world's IDs (kb
    /// ordos-move-each-piece-carries-its-own): the panes and instances are the sessions and
    /// roles parts' to carry. None when there is none.
    pub fn pendings_text(&self, host: &dyn Host, ri: usize) -> Option<String> {
        let mut out = String::new();
        for mp in self.runs[ri].pendings.iter().filter(|p| !p.done) {
            let mut inst = mp.inst;
            if let Some(pane) = mp.pane {
                if !host.expecting(token(Tell::Up, mp.n)) {
                    inst = host.pane_pid(pane).and_then(|pid| host.instance(pid)).map_or(0, |(id, _)| id);
                }
            }
            let since = match mp.since.duration_since(std::time::UNIX_EPOCH) {
                Ok(d) => d.as_secs() as i64,
                Err(e) => -(e.duration().as_secs() as i64),
            };
            let (pane, remain) = match mp.pane {
                Some(p) => (p.0 as u64 + 1, mp.remain + 1),
                None => (0, 0),
            };
            out.push_str(&format!(
                "{}\t{pane}\t{remain}\t{}\t{since}\t{inst}\t",
                mp.pid,
                readiness_number(mp.readiness)
            ));
            if mp.movers.is_empty() {
                out.push('-');
            }
            let movers: Vec<String> = mp.movers.iter().map(u64::to_string).collect();
            out.push_str(&movers.join(","));
            out.push('\t');
            out.push_str(&mp.role);
            for w in &mp.old_words {
                out.push('\t');
                out.push_str(w);
            }
            out.push('\n');
        }
        (!out.is_empty()).then_some(out)
    }

    /// One carried role that moves itself, waited on by this build as the old one waited
    /// (move_pending_take): its successor up, by its pane's next program or its instance, or
    /// what its movers do. Its answer is already pending in the move's answer.
    fn pending_take(&mut self, host: &mut dyn Host, ri: usize, line: &str) {
        let mut field = Vec::with_capacity(7);
        let mut rest = line;
        for _ in 0..7 {
            let Some((f, r)) = rest.split_once('\t') else { return };
            field.push(f);
            rest = r;
        }
        // The role, then the words it ran with.
        let mut argv = tab_words(rest);
        let role = argv.remove(0);
        let r = Running {
            role,
            pid: leading_number(field[0]).max(0) as u32,
            words: argv,
            ..Default::default()
        };
        let readiness = readiness_from_number(leading_number(field[3]));
        let pi = self.pending_add(host, ri, &r, Kind::Itself, readiness);
        let pane = leading_number(field[1]);
        let since = leading_number(field[4]);
        let mp = &mut self.runs[ri].pendings[pi];
        mp.pane = (pane > 0).then(|| PaneId((pane - 1) as u32));
        mp.remain = leading_number(field[2]) - 1;
        mp.since = if since >= 0 {
            std::time::UNIX_EPOCH + Duration::from_secs(since as u64)
        } else {
            std::time::UNIX_EPOCH - Duration::from_secs(since.unsigned_abs())
        };
        mp.inst = field[5].parse().unwrap_or(0);
        let ids: Vec<u64> = if field[6] == "-" {
            Vec::new()
        } else {
            field[6].split(',').filter(|s| !s.is_empty()).map(|s| s.parse().unwrap_or(0)).collect()
        };
        let (n, pid, inst, pane) = (mp.n, mp.pid, mp.inst, mp.pane);

        if pane.is_some_and(|p| !host.pane_exists(p)) {
            self.runs[ri].pendings[pi].pane = None;
            self.pending_done(host, ri, pi, MoveOutcome::MoveFailed, Some("its pane closed while the sessions role moved"), 0, None, 0, RoleRestored::None);
            return;
        }
        if inst != 0 {
            // Its successor is up once its instance is, in a process past its old copy.
            match host.watch(inst, WatchFor::Up, pid, token(Tell::Up, n)) {
                Watch::Cannot => {
                    self.pending_done(
                        host,
                        ri,
                        pi,
                        MoveOutcome::MoveFailed,
                        Some("the world has no record of it after the sessions role moved"),
                        0,
                        None,
                        0,
                        RoleRestored::None,
                    );
                    return;
                }
                Watch::Ended(ss) => self.up(host, ri, pi, &ss),
                Watch::Watching => {}
            }
        } else if let Some(pane) = pane {
            host.expect_pane(pane, readiness, token(Tell::Up, n));
        }
        if self.runs[ri].pendings[pi].done {
            return;
        }

        // Its movers, each watched to its end; one already gone is lost.
        self.runs[ri].pendings[pi].movers = ids.clone();
        let mut lost = 0;
        for id in ids {
            if self.runs[ri].pendings[pi].done {
                break;
            }
            match host.watch(id, WatchFor::End, 0, token(Tell::MoverEnded, n)) {
                Watch::Watching => {}
                Watch::Ended(ss) => self.mover_ended(host, ri, pi, &ss),
                Watch::Cannot => {
                    let movers = &mut self.runs[ri].pendings[pi].movers;
                    if let Some(i) = movers.iter().position(|m| *m == id) {
                        movers.remove(i);
                        lost += 1;
                    }
                }
            }
        }
        if lost != 0 && self.runs[ri].pendings[pi].movers.is_empty() {
            self.itself_unmoved(
                host,
                ri,
                pi,
                "told Moving, the program it started to move it ended while the sessions role moved, without starting its successor; its old copy carries on",
                0,
                "",
            );
        }
        // In this build's log too: what it waits for, and since when.
        if !self.runs[ri].pendings[pi].done {
            self.pending_arm(host, ri, pi);
        }
    }

    /// On taking over: a pane a move marked (MOVE_REMAIN) that no move this build carries
    /// holds gets back the remain-on-exit it had before that move, which ended with the old
    /// build without putting it back (a move a later one took over, an upgrade-server asked
    /// directly). One gone is forgotten (move_remain_restore).
    fn remain_restore(&mut self, host: &mut dyn Host, ri: Option<usize>) {
        let Some(text) = host.server_option(MOVE_REMAIN) else { return };
        for line in text.split('\n') {
            let Some((pane, rest)) = mark_line(line) else { continue };
            let pane = PaneId(pane as u32);
            let remain = leading_number(rest);
            let held = ri.is_some_and(|ri| self.runs[ri].pendings.iter().any(|p| !p.done && p.pane == Some(pane)));
            if held {
                continue;
            }
            if host.pane_exists(pane) && remain > 0 {
                host.set_pane_number(pane, "remain-on-exit", remain - 1);
                let number = pane.0.to_string();
                host.log_event(
                    "move put back",
                    &[("pane", Some(&number)), ("remain-on-exit", Some(if remain > 1 { "on" } else { "off" }))],
                );
            }
            remain_mark(host, pane, 0);
        }
    }

    /// The sessions role did not move after all (server_move_upgrade_failed): this build
    /// answers the move's pending roles failed and starts its own windows again; a role that
    /// moves itself, which the handing run still watches, stays pending and is answered here
    /// as it comes.
    pub fn upgrade_failed(&mut self, host: &mut dyn Host, why: &str) {
        self.carried_pendings = None;
        let Some((id, m)) = self.take_answer() else { return };
        let Some(saved) = m else { return };
        let ri = self.handing_run.and_then(|n| self.runs.iter().position(|r| r.n == n));
        // The answer this build kept answering since it handed the move over (roles that move
        // themselves, ORD-46) is newer than the one it saved.
        let live = matches!(&self.last, Some((last, _)) if *last == id) && !self.last_done;
        let mut m = if live { std::mem::take(&mut self.last.as_mut().unwrap().1) } else { saved };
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
        self.handing_run = None;
        let watching = self.watching(ri);
        self.unpend(host, &mut m, why, &watching);
        if live {
            self.last.as_mut().unwrap().1 = m;
            if let Some(ri) = ri {
                // Its roles that move themselves are answered here as they come.
                return self.trail_check(host, ri);
            }
            self.last_done = true;
            self.last_settled = true;
        } else {
            self.set_last(id, m, true);
        }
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
            Tell::PaneGone => self.pane_gone(host, n),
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
