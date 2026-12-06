//! What the sessions role starts outside panes (role start, the program table's background
//! programs, the move's restarts), and the one way it starts them (started.c). The world owns
//! each (kb ordos-container-is-lifetime): it runs directly, never through a shell, in a job
//! of its own (Windows; elsewhere a process group of its own), which ends everything in it
//! when it ends; and its output is kept (kb ordos-keeps-background-output): stdout and stderr
//! are appended to its role's own log, `<role>.log` beside the world's sessions.log, each start
//! and each end marked with the world, the role, its pid and the time.
//!
//! This record is the world's own answer to "is it running" and "which role is this
//! process": nothing scans the process table. A running instance is never forgotten; the
//! newest [`KEEP_ENDED`] ended ones nobody waits on are kept for RoleWait. The move carries
//! the running ones (roles' hand-over part) and the new build takes each back, job and all,
//! before the old build exits ([`Record::adopt`]).
//!
//! What waits on an instance is told by the record, never by asking again (kb
//! ordos-no-polling-between-our-pieces): a person's `role wait` (its queue item), a tool's
//! held RoleWait (requests', R2), or the world's own watch (the move's). Each is told with
//! the whole core once the record is done with, as [`Tell`]s.

use crate::names;
use crate::seams;
use at_language as l;
use ordos_sessions::command::queue::Queue;
use ordos_sessions::ids::{ClientId, PaneId};
use ordos_sessions::Core;
use std::path::PathBuf;
use std::time::SystemTime;

/// Ended starts kept for RoleWait; a running one is never forgotten.
pub const KEEP_ENDED: usize = 64;
/// The most of a role's output an ended state carries.
pub const OUTPUT_TAIL: u64 = 4096;

/// When a start counts as up (RoleReadiness's numbers).
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub enum Readiness {
    /// Once its process has started.
    #[default]
    Started,
    /// Once it sends RoleReady.
    Told,
    /// Once it connects to the world.
    Connected,
}

impl Readiness {
    pub fn language(self) -> l::RoleReadiness {
        match self {
            Readiness::Started => l::RoleReadiness::Started,
            Readiness::Told => l::RoleReadiness::Told,
            Readiness::Connected => l::RoleReadiness::Connected,
        }
    }
    /// As ordos.toml spells it (at_readiness_name).
    pub fn name(self) -> &'static str {
        match self {
            Readiness::Started => "started",
            Readiness::Told => "told",
            Readiness::Connected => "connected",
        }
    }
    /// From its number; an unknown one is Started.
    pub fn from_number(n: i64) -> Readiness {
        match n {
            1 => Readiness::Told,
            2 => Readiness::Connected,
            _ => Readiness::Started,
        }
    }
}

/// What a world's own watch waits for.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum WatchFor {
    /// A process other than the one given is up, or it ended.
    Up,
    /// It ended.
    End,
}

/// An instance's state as a watch is told it (struct started_state).
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct StartedState {
    pub id: u64,
    pub pid: u32,
    pub ready: bool,
    pub ended: bool,
    /// A successor ended before it was up; its asker carries on.
    pub reverted: bool,
    pub exit: i64,
    pub how: String,
    pub output: String,
    pub argv: Vec<String>,
}

/// The world's own watch (the move's), told once with the whole core.
pub type Watch = Box<dyn FnOnce(&mut Core, &StartedState)>;
/// A tool's held wait (requests'), told its RoleState or why there is none.
pub type ToolWait = Box<dyn FnOnce(&mut Core, Result<l::RoleState, String>)>;

/// Who waits on an instance.
enum Waiter {
    /// A person's `role wait`: its queue item, its client, and whether a tool takes its answer.
    Item { item: u64, client: Option<ClientId>, typed: bool },
    /// The world's own, made by `owner` (what unwatch forgets).
    World { owner: u64, watch: WatchFor, after: u32, cb: Watch },
    /// A tool's, held off its queue (requests' key, what cancel forgets).
    Tool { owner: u64, cb: ToolWait },
}

struct Wait {
    waiter: Waiter,
    /// Until it ends, with all it printed.
    whole: bool,
}

/// One start the world made (struct started).
pub struct Instance {
    /// The world's, never reused.
    pub id: u64,
    /// Its process now (a successor's).
    pub pid: u32,
    pub readiness: Readiness,
    pub ready: bool,
    pub ended: bool,
    pub exit: i64,
    pub how: Option<String>,
    /// The last of its output, once ended.
    pub output: Option<String>,
    /// Where its output starts in its log.
    pub offset: u64,
    /// Where it ends, past its end's mark.
    pub end: u64,
    waits: Vec<Wait>,
    pub role: String,
    /// Its log; none for a pane's program (its pane is its output).
    pub log: Option<PathBuf>,
    pub argv: Vec<String>,
    /// The pane it was started for, + 1, or 0.
    pub over: u32,
    /// The pane it is the program of, + 1, or 0.
    pub pane: u32,
    pub when: SystemTime,
    /// A successor's asker, until it is up.
    pub prev: u32,
    /// Holds a person's: the move keeps it.
    pub held: bool,
    /// Taken over in a move outside panes: on Linux its exit status went with the build
    /// that started it.
    pub adopted: bool,
    /// Its process, for its whole exit code (Windows).
    process: Option<seams::Process>,
    prev_process: Option<seams::Process>,
}

/// A pane whose next program the world waits on (the move's).
struct Expect {
    pane: PaneId,
    readiness: Readiness,
    owner: u64,
    cb: Watch,
}

/// A wait on the end of a process the record doesn't hold (a window).
struct PidWatch {
    pid: u32,
    /// Its window's connection's end, not its process's.
    connection: bool,
    owner: u64,
    cb: Watch,
}

/// A tool's wait the old build handed over, kept until the records are this build's.
struct Carried {
    id: u64,
    whole: bool,
    owner: u64,
    cb: ToolWait,
}

/// Something to tell once the record is done with: each runs with the whole core.
pub enum Tell {
    /// A person's `role wait`: answered typed or as text, then continued.
    Item { item: u64, answer: Option<l::RoleState>, lines: Vec<String> },
    /// Continued with nothing (its client went).
    Continue(u64),
    World(Watch, StartedState),
    Tool(ToolWait, Result<l::RoleState, String>),
}

/// Runs what the record had to tell.
pub fn deliver(core: &mut Core, tells: Vec<Tell>) {
    for tell in tells {
        match tell {
            Tell::Item { item, answer, lines } => {
                Queue::with_item(core, item, |it| match answer {
                    Some(state) => it.answer(l::Answer {
                        answer: Some(l::answer::Answer::RoleState(state)),
                    }),
                    None => lines.iter().for_each(|line| it.print(line)),
                });
                Queue::continue_item(core, item);
            }
            Tell::Continue(item) => Queue::continue_item(core, item),
            Tell::World(cb, state) => cb(core, &state),
            Tell::Tool(cb, state) => cb(core, state),
        }
    }
}

/// The record (started.c's lists and counters).
#[derive(Default)]
pub struct Record {
    pub list: Vec<Instance>,
    next_id: u64,
    expects: Vec<Expect>,
    pid_watches: Vec<PidWatch>,
    carried_waits: Vec<Carried>,
    /// The record as text, noted on every change (started_save).
    text: String,
    /// What the old build handed over, until adopted.
    carried: Option<String>,
}

/// The facts a start's log lines carry that live in the server (the world's label).
pub struct Facts {
    /// socket_label(world_socket_path()).
    pub world: String,
}

/// The time now as a log line gives it (started_now).
fn now() -> String {
    seams::now_text().unwrap_or_else(|| "?".into())
}

/// The folder the world's logs are in: ORDOS_LOG's, else the world's own (started_log_dir).
pub fn log_dir() -> Option<PathBuf> {
    match std::env::var("ORDOS_LOG") {
        Ok(file) if !file.is_empty() => Some(match names::file_folder(&file) {
            Some(dir) => PathBuf::from(dir),
            None => PathBuf::from("."),
        }),
        _ => seams::ordos_dir(),
    }
}

/// The log a role's output goes to (started_log_path).
pub fn log_path(role: &str) -> Option<PathBuf> {
    let dir = log_dir()?;
    Some(PathBuf::from(format!("{}/{role}.log", dir.display())))
}

/// The line that marks a start in the role's log (started_start_line).
pub fn start_line(world: &str, role: &str, pid: u32, argv: &[String]) -> String {
    format!(
        "--- {} world {world}: {role} started, pid {pid}: {}\n",
        now(),
        names::command_line(argv)
    )
}

/// The line that marks an end.
fn end_line(world: &str, role: &str, pid: u32, how: &str) -> String {
    format!("--- {} world {world}: {role}, pid {pid}, {how}\n", now())
}

/// Appends a line to a role's log (started_log_append).
fn log_append(path: Option<&PathBuf>, line: &str) {
    use std::io::Write;
    if let Some(path) = path {
        if let Ok(mut f) = std::fs::OpenOptions::new().append(true).create(true).open(path) {
            let _ = f.write_all(line.as_bytes());
        }
    }
}

/// The size of the log at path now; 0 if it can't be read (started_log_size).
fn log_size(path: Option<&PathBuf>) -> u64 {
    path.and_then(|p| std::fs::metadata(p).ok()).map_or(0, |m| m.len())
}

/// The last of what path holds after offset, or "" (started_tail).
fn tail(path: Option<&PathBuf>, offset: u64) -> String {
    use std::io::{Read, Seek, SeekFrom};
    let Some(mut f) = path.and_then(|p| std::fs::File::open(p).ok()) else {
        return String::new();
    };
    let Ok(size) = f.seek(SeekFrom::End(0)) else {
        return String::new();
    };
    let mut offset = offset as i64;
    if size as i64 - offset > OUTPUT_TAIL as i64 {
        offset = size as i64 - OUTPUT_TAIL as i64;
    }
    if offset < 0 || offset > size as i64 {
        offset = 0;
    }
    let mut buf = Vec::new();
    if f.seek(SeekFrom::Start(offset as u64)).is_ok() {
        let _ = f.read_to_end(&mut buf);
    }
    String::from_utf8_lossy(&buf).into_owned()
}

/// How an exit status reads, and the exit code it carries (started_died's wording): on
/// Windows the whole code from its process, a crash's in hex.
fn how_ended(status: seams::ExitStatus, whole: Option<u32>) -> (String, i64) {
    if let Some(code) = whole {
        let how = if code > 0xff {
            format!("exited with 0x{code:x}")
        } else {
            format!("exited with status {code}")
        };
        return (how, code as i64);
    }
    match status {
        seams::ExitStatus::Exited(c) => (format!("exited with status {c}"), c as i64),
        seams::ExitStatus::Signalled(s) => (format!("ended by signal {s}"), -1),
    }
}

impl Instance {
    fn new(id: u64, pid: u32, argv: &[String], role: &str, over: u32) -> Instance {
        Instance {
            id,
            pid,
            readiness: Readiness::Started,
            ready: false,
            ended: false,
            exit: 0,
            how: None,
            output: None,
            offset: 0,
            end: 0,
            waits: Vec::new(),
            role: role.to_string(),
            log: log_path(role),
            argv: argv.to_vec(),
            over,
            pane: 0,
            when: SystemTime::now(),
            prev: 0,
            held: false,
            adopted: false,
            process: None,
            prev_process: None,
        }
    }

    /// Its state, as a watch is told it (started_state_of).
    fn state(&self) -> StartedState {
        StartedState {
            id: self.id,
            pid: self.pid,
            ready: self.ready,
            ended: self.ended,
            reverted: false,
            exit: self.exit,
            how: self.how.clone().unwrap_or_default(),
            output: self.output.clone().unwrap_or_default(),
            argv: self.argv.clone(),
        }
    }

    /// All an ended start printed: its log from where its output starts to past its end's
    /// mark. A pane's program's is its screen, as it ended (started_whole).
    fn whole(&self) -> String {
        use std::io::{Read, Seek, SeekFrom};
        let fallback = || self.output.clone().unwrap_or_default();
        if self.pane != 0 || self.end <= self.offset {
            return fallback();
        }
        let Some(mut f) = self.log.as_ref().and_then(|p| std::fs::File::open(p).ok()) else {
            return fallback();
        };
        let mut buf = vec![0; (self.end - self.offset) as usize];
        let mut n = 0;
        if f.seek(SeekFrom::Start(self.offset)).is_ok() {
            while n < buf.len() {
                match f.read(&mut buf[n..]) {
                    Ok(0) | Err(_) => break,
                    Ok(k) => n += k,
                }
            }
        }
        buf.truncate(n);
        String::from_utf8_lossy(&buf).into_owned()
    }

    /// Its state as the language's RoleState; `whole`, with all it printed.
    fn role_state(&self, whole: bool) -> l::RoleState {
        let output = if whole { self.whole() } else { self.output.clone().unwrap_or_default() };
        role_state(self.id, &self.role, self.pid, self.ready, self.ended, self.exit, self.how.as_deref(), &output)
    }

    /// How a person reads its state (started_answer's text): all it printed first, for
    /// `whole`.
    fn answer_lines(&self, whole: bool) -> Vec<String> {
        let mut lines = Vec::new();
        if whole {
            lines.push(self.whole());
        }
        if self.ended {
            lines.push(format!("{} {} ended: {}", self.role, self.id, self.how.as_deref().unwrap_or("")));
        } else {
            lines.push(format!("{} {} ready", self.role, self.id));
        }
        lines
    }
}

/// The instance a start made, as the language's RoleInstance.
pub fn instance_message(id: u64, role: &str, pid: u32) -> l::RoleInstance {
    l::RoleInstance { id, role: role.to_string(), pid }
}

/// An instance's state, as the language's RoleState.
#[allow(clippy::too_many_arguments)]
pub fn role_state(id: u64, role: &str, pid: u32, ready: bool, ended: bool, exit: i64, how: Option<&str>, output: &str) -> l::RoleState {
    l::RoleState {
        instance: Some(instance_message(id, role, pid)),
        ready,
        ended,
        exit,
        how: how.unwrap_or("").to_string(),
        output: output.to_string(),
    }
}

/// What a start asks for (started_start's arguments).
pub struct StartRequest<'a> {
    pub argv: &'a [String],
    /// argv[1] is a role and argv[0] the world's file.
    pub role: bool,
    pub cwd: Option<&'a str>,
    /// The whole environment it runs with.
    pub env: std::collections::BTreeMap<String, String>,
    /// The pane a person's key or menu started it for, + 1, or 0.
    pub over: u32,
    pub readiness: Readiness,
    /// The running role whose successor this is, or 0.
    pub asker: u32,
    /// May take the foreground (a window a person opened).
    pub front: bool,
}

impl Record {
    pub fn new() -> Record {
        Record { next_id: 1, ..Default::default() }
    }

    fn add(&mut self, pid: u32, argv: &[String], role: &str, over: u32) -> usize {
        let id = self.next_id;
        self.next_id += 1;
        self.list.push(Instance::new(id, pid, argv, role, over));
        self.list.len() - 1
    }

    /// The running start whose process is pid (started_find_pid).
    fn find_pid(&self, pid: u32) -> Option<usize> {
        self.list.iter().position(|s| !s.ended && s.pid == pid)
    }

    /// The start id names, running or ended (started_find_id).
    fn find_id(&self, id: u64) -> Option<usize> {
        self.list.iter().position(|s| s.id == id)
    }

    pub fn instance(&self, id: u64) -> Option<&Instance> {
        self.find_id(id).map(|i| &self.list[i])
    }

    /// The record as text, one line per process still running (the move's part, and the
    /// v5 bridge's @ordos-started): pid,id,readiness,ready,job,pane,role,held,offset, then
    /// the words, tab-separated (started_record_text).
    fn record_text(&self) -> String {
        let mut text = String::new();
        for st in self.list.iter().filter(|s| !s.ended) {
            let job = seams::job_name(st.pid);
            text.push_str(&format!(
                "{},{},{},{},{},{},{},{},{}",
                st.pid,
                st.id,
                st.readiness as u8,
                st.ready as u8,
                job,
                st.pane,
                st.role,
                st.held as u8,
                st.offset
            ));
            for w in &st.argv {
                text.push('\t');
                text.push_str(w);
            }
            text.push('\n');
        }
        text
    }

    /// Notes the record as it is now, on every change, while each job's first program can
    /// still be looked up (started_save).
    fn save(&mut self) {
        self.text = self.record_text();
    }

    /// The record as last noted.
    pub fn text(&self) -> &str {
        &self.text
    }

    /// Answers every wait on the instance at `i`: it is ready, or has ended
    /// (started_answer_waits).
    fn answer_waits(&mut self, i: usize) -> Vec<Tell> {
        let mut tells = Vec::new();
        let waits = std::mem::take(&mut self.list[i].waits);
        let mut kept = Vec::new();
        let mut told = Vec::new();
        for w in waits {
            let st = &self.list[i];
            match &w.waiter {
                Waiter::World { watch, after, .. } => {
                    if !st.ended && (*watch == WatchFor::End || !st.ready || st.pid == *after) {
                        kept.push(w);
                    } else {
                        told.push(w);
                    }
                }
                _ if w.whole && !st.ended => kept.push(w),
                Waiter::Tool { .. } => told.push(w),
                Waiter::Item { item, typed, .. } => {
                    tells.push(if *typed {
                        Tell::Item { item: *item, answer: Some(st.role_state(w.whole)), lines: Vec::new() }
                    } else {
                        Tell::Item { item: *item, answer: None, lines: st.answer_lines(w.whole) }
                    });
                }
            }
        }
        self.list[i].waits = kept;
        // Told once the list is done with: a watch may add one.
        let st = &self.list[i];
        for w in told {
            match w.waiter {
                Waiter::Tool { cb, .. } => tells.push(Tell::Tool(cb, Ok(st.role_state(w.whole)))),
                Waiter::World { cb, .. } => tells.push(Tell::World(cb, st.state())),
                Waiter::Item { .. } => unreachable!(),
            }
        }
        tells
    }

    /// The instance at `i` is up and running (started_set_ready).
    fn set_ready(&mut self, i: usize) -> Vec<Tell> {
        let st = &mut self.list[i];
        if st.ready || st.ended {
            return Vec::new();
        }
        st.ready = true;
        // A successor that is up is the role's process: its asker may go.
        st.prev = 0;
        st.prev_process = None;
        self.save();
        self.answer_waits(i)
    }

    /// Records a start whose process `pid` already runs (the second half of started_start,
    /// after the spawn): a new instance, or with `was` the role whose successor it is, the
    /// role's process from now on. Returns its index, and what to tell.
    #[allow(clippy::too_many_arguments)]
    fn record_start(
        &mut self,
        was: Option<usize>,
        pid: u32,
        process: Option<seams::Process>,
        argv: &[String],
        name: &str,
        over: u32,
        offset: u64,
        readiness: Readiness,
    ) -> (usize, Vec<Tell>) {
        let i = match was {
            Some(i) => {
                let st = &mut self.list[i];
                // Its asker carries on if it ends before it is up (revert).
                if st.ready && st.prev == 0 {
                    st.prev = st.pid;
                    st.prev_process = st.process.take();
                }
                st.pid = pid;
                st.argv = argv.to_vec();
                st.offset = offset;
                st.ready = false;
                st.readiness = readiness;
                st.process = process;
                i
            }
            None => {
                let i = self.add(pid, argv, name, over);
                let st = &mut self.list[i];
                st.offset = offset;
                st.readiness = readiness;
                st.process = process;
                i
            }
        };
        if readiness == Readiness::Started {
            self.list[i].ready = true;
        }
        self.save();
        // A successor up at once answers what waits on the instance.
        let tells = if self.list[i].ready { self.answer_waits(i) } else { Vec::new() };
        (i, tells)
    }

    /// A process of the record's has ended (started_died): marks it in its log and tells
    /// what waits. `exit` is the whole code its process gave, where the OS keeps one.
    pub fn died(&mut self, facts: &Facts, pid: u32, status: seams::ExitStatus) -> Vec<Tell> {
        if cfg!(target_os = "linux") && self.find_pid(pid).is_some_and(|i| self.list[i].adopted) {
            return self.adopted_ended(facts, pid);
        }
        let mut tells = self.pid_ended(pid, false, match status {
            seams::ExitStatus::Exited(c) => c as i64,
            _ => -1,
        });
        let Some(i) = self.find_pid(pid) else {
            return tells;
        };
        let whole = self.list[i].process.as_ref().and_then(seams::exit_code);
        let (how, exit) = how_ended(status, whole);
        self.list[i].exit = exit;
        tells.extend(self.end(facts, i, pid, &how));
        tells
    }

    /// The instance at `i`, whose process `pid` has ended as `how` says: its log, its waits,
    /// its record (started_end).
    fn end(&mut self, facts: &Facts, i: usize, pid: u32, how: &str) -> Vec<Tell> {
        let st = &mut self.list[i];
        // What it left in its process group ends with it (a pane's is the pane's).
        if cfg!(unix) && st.pane == 0 {
            seams::end_group(pid);
        }
        log_append(st.log.as_ref(), &end_line(&facts.world, &st.role, pid, how));
        st.end = log_size(st.log.as_ref());
        st.ended = true;
        st.how = Some(how.to_string());
        if st.pane == 0 {
            st.output = Some(tail(st.log.as_ref(), st.offset));
        } else if st.output.is_none() {
            st.output = Some(String::new());
        }
        seams::log_debug(&format!(
            "started_end: {} (pid {pid}) {how}, output in {}",
            st.role,
            st.log.as_ref().map_or("nothing".into(), |l| l.display().to_string())
        ));
        let tells = self.answer_waits(i);
        self.forget_ended();
        self.save();
        tells
    }

    /// Keeps only the newest KEEP_ENDED ended starts nobody waits on (started_forget_ended).
    fn forget_ended(&mut self) {
        let mut n = self.list.iter().filter(|s| s.ended).count();
        let mut i = 0;
        while i < self.list.len() && n > KEEP_ENDED {
            if self.list[i].ended && self.list[i].waits.is_empty() {
                self.list.remove(i);
                n -= 1;
            } else {
                i += 1;
            }
        }
    }

    /// Process `pid` (or, `connection` set, its window's connection) has ended: tells what
    /// waits on it outside the record (started_pid_ended).
    fn pid_ended(&mut self, pid: u32, connection: bool, exit: i64) -> Vec<Tell> {
        let state = StartedState {
            pid,
            ended: true,
            exit,
            how: "ended".into(),
            ..Default::default()
        };
        let (told, kept): (Vec<PidWatch>, Vec<PidWatch>) = std::mem::take(&mut self.pid_watches)
            .into_iter()
            .partition(|w| w.pid == pid && w.connection == connection);
        self.pid_watches = kept;
        told.into_iter().map(|w| Tell::World(w.cb, state.clone())).collect()
    }

    /// Whether any of `pids` is a running process of the record's, with the pane it was
    /// started for + 1 (started_has_pid).
    pub fn has_pid(&self, pids: &[u32]) -> Option<u32> {
        self.list
            .iter()
            .find(|s| !s.ended && pids.contains(&s.pid))
            .map(|s| s.over)
    }

    /// Whether a running process of the record's (not a pane's) runs words after its file
    /// that begin with `lead`, and hold `also` somewhere when given (started_running).
    pub fn running(&self, lead: &[String], also: Option<&str>) -> bool {
        self.list.iter().any(|st| {
            if st.ended || st.pane != 0 || st.argv.len() <= lead.len() {
                return false;
            }
            if !lead.iter().enumerate().all(|(i, w)| st.argv[i + 1] == *w) {
                return false;
            }
            also.is_none_or(|a| st.argv[1..].iter().any(|w| w == a))
        })
    }

    /// The role whose process is pid says it is up (started_told): Err if none.
    pub fn told(&mut self, pid: u32) -> Result<Vec<Tell>, ()> {
        let i = self.find_pid(pid).ok_or(())?;
        Ok(self.set_ready(i))
    }

    /// Start `id` holds something a person started: the move leaves it on its build
    /// (started_hold).
    pub fn hold(&mut self, id: u64) {
        if let Some(i) = self.find_id(id) {
            if !self.list[i].ended {
                self.list[i].held = true;
                self.save();
            }
        }
    }

    /// Whether the running process pid was started holding a person's (started_held).
    pub fn held(&self, pid: u32) -> bool {
        self.find_pid(pid).is_some_and(|i| self.list[i].held)
    }

    /// A process connected to the world: a role ready on connecting is up
    /// (started_connected).
    pub fn connected(&mut self, pid: u32) -> Vec<Tell> {
        match self.find_pid(pid) {
            Some(i) if self.list[i].readiness == Readiness::Connected => self.set_ready(i),
            _ => Vec::new(),
        }
    }

    /// A person's wait on start `id` (started_wait): Ok with what to tell now if it is
    /// answered at once (ready, or ended), Ok(None) if the item waits and is continued when it
    /// is, Err if the world has no such start. `whole` waits for its end and answers with all
    /// it printed.
    pub fn wait(&mut self, id: u64, item: u64, client: Option<ClientId>, typed: bool, whole: bool) -> Result<Option<Tell>, ()> {
        let i = self.find_id(id).ok_or(())?;
        let st = &mut self.list[i];
        if st.ended || (st.ready && !whole) {
            return Ok(Some(if typed {
                Tell::Item { item, answer: Some(st.role_state(whole)), lines: Vec::new() }
            } else {
                Tell::Item { item, answer: None, lines: st.answer_lines(whole) }
            }));
        }
        st.waits.push(Wait { waiter: Waiter::Item { item, client, typed }, whole });
        Ok(None)
    }

    /// The world's own wait on instance `id` (started_watch): told once a process other than
    /// `after` is up (Up) or once it has ended (End); an instance that ends first tells
    /// either. Ok(Some) if told now, Ok(None) if later, Err if no such instance.
    pub fn watch(&mut self, id: u64, watch: WatchFor, after: u32, owner: u64, cb: Watch) -> Result<Option<Tell>, Watch> {
        let Some(i) = self.find_id(id) else {
            return Err(cb);
        };
        let st = &mut self.list[i];
        if st.ended || (watch == WatchFor::Up && st.ready && st.pid != after) {
            return Ok(Some(Tell::World(cb, st.state())));
        }
        st.waits.push(Wait { waiter: Waiter::World { owner, watch, after, cb }, whole: false });
        Ok(None)
    }

    /// Forgets every watch and pane expectation `owner` made (started_unwatch).
    pub fn unwatch(&mut self, owner: u64) {
        for st in &mut self.list {
            st.waits
                .retain(|w| !matches!(w.waiter, Waiter::World { owner: o, .. } if o == owner));
        }
        self.expects.retain(|e| e.owner != owner);
        self.pid_watches.retain(|w| w.owner != owner);
        self.forget_ended();
    }

    /// A tool's wait on instance `id`, held off its queue (started_tool_wait): Ok(Some) with
    /// its state if it is ready (whole: has ended), Ok(None) if `cb` is told later, Err with
    /// the cause (and `cb` back) if the world has no such instance.
    pub fn tool_wait(&mut self, id: u64, whole: bool, owner: u64, cb: ToolWait) -> Result<Option<(ToolWait, l::RoleState)>, (ToolWait, String)> {
        let Some(i) = self.find_id(id).filter(|_| id != 0) else {
            return Err((cb, format!("no role instance {id} in this world")));
        };
        let st = &mut self.list[i];
        if st.ended || (st.ready && !whole) {
            let state = st.role_state(whole);
            return Ok(Some((cb, state)));
        }
        st.waits.push(Wait { waiter: Waiter::Tool { owner, cb }, whole });
        Ok(None)
    }

    /// A tool's held waits whose connection has gone (started_tool_wait_cancel).
    pub fn tool_wait_cancel(&mut self, owner: u64) {
        for st in &mut self.list {
            st.waits
                .retain(|w| !matches!(w.waiter, Waiter::Tool { owner: o, .. } if o == owner));
        }
        self.carried_waits.retain(|c| c.owner != owner);
        self.forget_ended();
    }

    /// A tool's wait the old build handed over (requests' part, restored before roles'),
    /// kept until the records are this build's (started_tool_wait_carried).
    pub fn tool_wait_carried(&mut self, id: u64, whole: bool, owner: u64, cb: ToolWait) {
        self.carried_waits.push(Carried { id, whole, owner, cb });
    }

    /// Whether a carried wait is on instance id (started_carried_wanted).
    fn carried_wanted(&self, id: u64) -> bool {
        id != 0 && self.carried_waits.iter().any(|c| c.id == id)
    }

    /// Everything is up (started_part_moved): each carried wait waits on its record again,
    /// answered now if the instance is ready or has ended, or when it is.
    pub fn moved(&mut self) -> Vec<Tell> {
        let mut tells = Vec::new();
        for c in std::mem::take(&mut self.carried_waits) {
            match self.tool_wait(c.id, c.whole, c.owner, c.cb) {
                Err((cb, cause)) => tells.push(Tell::Tool(cb, Err(cause))),
                Ok(Some((cb, state))) => tells.push(Tell::Tool(cb, Ok(state))),
                Ok(None) => {}
            }
        }
        tells
    }

    /// A successor that ended before it was up while its asker still runs (started_revert):
    /// the asker is the role's process again (at-claude's host keeps its old copy when its
    /// new build's dies), its job is not ended, and what waited on the successor is told how
    /// it ended. None if pid was no such successor.
    pub fn revert(&mut self, core_pane: impl FnOnce(u32, u32) -> Option<PaneId>, pid: u32, status: seams::ExitStatus) -> Option<(Vec<Tell>, Option<(PaneId, u32)>)> {
        let i = self.find_pid(pid)?;
        let st = &self.list[i];
        if st.prev == 0 || st.ready {
            return None;
        }
        let asker_alive = match &st.prev_process {
            Some(p) => seams::process_running(p),
            None => cfg!(unix) && seams::process_alive(st.prev),
        };
        if !asker_alive {
            return None;
        }
        let mut exit = match status {
            seams::ExitStatus::Exited(c) => c as i64,
            seams::ExitStatus::Signalled(_) => -1,
        };
        if let Some(code) = st.process.as_ref().and_then(seams::exit_code) {
            exit = code as i64;
        }
        let how = match status {
            seams::ExitStatus::Signalled(s) => format!("ended by signal {s}"),
            _ => format!("exited with status {exit}"),
        };
        // The pane it is the program of, if it still is.
        let pane = if st.pane != 0 { core_pane(st.pane - 1, pid) } else { None };
        let output = if st.pane != 0 { String::new() } else { tail(st.log.as_ref(), st.offset) };

        // The asker is the role's process again, in the same job.
        let st = &mut self.list[i];
        seams::job_rekey(pid, st.prev);
        let back = pane.map(|p| (p, st.prev));
        st.process = st.prev_process.take();
        st.pid = st.prev;
        st.prev = 0;
        st.ready = true;
        seams::log_message(
            "a successor ended before it was up; its asker carries on",
            &[("role", Some(&st.role)), ("how", Some(&how.to_string()))],
        );
        let state = StartedState {
            id: st.id,
            pid,
            ended: true,
            reverted: true,
            exit,
            how: how.clone(),
            output: output.clone(),
            ..Default::default()
        };
        let typed_state = role_state(st.id, &st.role, pid, false, true, exit, Some(&how), &output);
        let mut tells = Vec::new();
        for w in std::mem::take(&mut st.waits) {
            match w.waiter {
                Waiter::Item { item, typed, .. } => tells.push(if typed {
                    Tell::Item { item, answer: Some(typed_state.clone()), lines: Vec::new() }
                } else {
                    Tell::Item { item, answer: None, lines: vec![format!("{} {} ended: {how}", st.role, st.id)] }
                }),
                Waiter::Tool { cb, .. } => tells.push(Tell::Tool(cb, Ok(typed_state.clone()))),
                Waiter::World { cb, .. } => tells.push(Tell::World(cb, state.clone())),
            }
        }
        self.save();
        Some((tells, back))
    }

    /// The running instance whose process is pid: its id and readiness
    /// (started_instance).
    pub fn instance_of(&self, pid: u32) -> Option<(u64, Readiness)> {
        self.find_pid(pid).map(|i| (self.list[i].id, self.list[i].readiness))
    }

    /// The start whose process is, or last was, pid (list-processes): its role, id and pane
    /// + 1 (started_role_of). A running one wins over an ended one.
    pub fn role_of(&self, pid: u32) -> Option<(String, u64, u32)> {
        let mut found = None;
        for st in self.list.iter().filter(|s| s.pid == pid) {
            found = Some(st);
            if !st.ended {
                break;
            }
        }
        found.map(|st| (st.role.clone(), st.id, st.pane))
    }

    /// The move's role list: each process of the record still running, its words
    /// (roles_started_each).
    pub fn each_running(&self) -> impl Iterator<Item = (u32, &[String])> {
        self.list.iter().filter(|s| !s.ended).map(|s| (s.pid, s.argv.as_slice()))
    }

    /// A person's client has gone: its wait-roles end, each continued unanswered so its
    /// queue can empty (started_client_lost). `window_pid` is its process if it was a window,
    /// whose connection something may wait to see go.
    pub fn client_lost(&mut self, client: ClientId, window_pid: Option<u32>) -> Vec<Tell> {
        let mut tells = Vec::new();
        if let Some(pid) = window_pid.filter(|&p| p > 0) {
            tells.extend(self.pid_ended(pid, true, 0));
        }
        for st in &mut self.list {
            let mut kept = Vec::new();
            for w in std::mem::take(&mut st.waits) {
                match w.waiter {
                    Waiter::Item { item, client: Some(c), .. } if c == client => {
                        tells.push(Tell::Continue(item))
                    }
                    _ => kept.push(w),
                }
            }
            st.waits = kept;
        }
        self.forget_ended();
        tells
    }

    /// Waits on the end of a window the record doesn't hold, by its connection
    /// (started_watch_end_pid's middle case).
    pub fn watch_connection(&mut self, pid: u32, owner: u64, cb: Watch) {
        self.pid_watches.push(PidWatch { pid, connection: true, owner, cb });
    }

    /// Waits on the end of a process the record doesn't hold, by its process (Windows).
    pub fn watch_process(&mut self, pid: u32, owner: u64, cb: Watch) {
        self.pid_watches.push(PidWatch { pid, connection: false, owner, cb });
    }

    /// A process outside the record has ended: what waits on it is told (started_died's
    /// first step, for a pid the record doesn't hold).
    pub fn process_ended(&mut self, pid: u32, exit: i64) -> Vec<Tell> {
        self.pid_ended(pid, false, exit)
    }

    // ----------------------------------------------------------- panes (the move's)

    /// The running instance that is pane's program (started_of_pane).
    fn of_pane(&self, pane: PaneId, pane_pid: Option<u32>) -> Option<usize> {
        self.list
            .iter()
            .position(|s| !s.ended && s.pane == pane.0 + 1 && Some(s.pid) == pane_pid)
    }

    /// Waits on a pane's next program (started_expect_pane).
    pub fn expect_pane(&mut self, pane: PaneId, readiness: Readiness, owner: u64, cb: Watch) {
        self.expects.push(Expect { pane, readiness, owner, cb });
    }

    /// Whether an expectation made by `owner` still waits for its pane's next program
    /// (started_expecting).
    pub fn expecting(&self, owner: u64) -> bool {
        self.expects.iter().any(|e| e.owner == owner)
    }

    fn take_expect(&mut self, pane: PaneId) -> Option<Expect> {
        let i = self.expects.iter().position(|e| e.pane == pane)?;
        Some(self.expects.remove(i))
    }

    /// pane's new program is the instance at `i`: an expectation on pane watches it
    /// (started_pane_program).
    fn pane_program(&mut self, pane: PaneId, i: usize) -> Vec<Tell> {
        let Some(e) = self.take_expect(pane) else {
            return Vec::new();
        };
        let id = self.list[i].id;
        match self.watch(id, WatchFor::Up, 0, e.owner, e.cb) {
            Ok(Some(tell)) => vec![tell],
            _ => Vec::new(),
        }
    }

    /// A pane has been respawned (started_pane_spawned): an expected pane's new program, its
    /// words `argv` and process `pid`, is an instance of the world's from now on, up at once
    /// for `started`, else once it tells or connects.
    pub fn pane_spawned(&mut self, pane: PaneId, pid: u32, argv: &[String]) -> Vec<Tell> {
        let Some(readiness) = self.expects.iter().find(|e| e.pane == pane).map(|e| e.readiness) else {
            return Vec::new();
        };
        let name = names::role_name(argv, argv.len() > 1 && names::is_world_file(&argv[0]));
        let i = self.add(pid, argv, &name, pane.0 + 1);
        let st = &mut self.list[i];
        st.pane = pane.0 + 1;
        st.log = None;
        st.readiness = readiness;
        st.ready = readiness == Readiness::Started;
        self.save();
        self.pane_program(pane, i)
    }

    /// A pane's program has ended (started_pane_exited), before the pane goes: its instance's
    /// output is what its screen shows (`text`), and an expectation on the pane is told its
    /// program ended without a new one.
    pub fn pane_exited(&mut self, pane: PaneId, pane_pid: Option<u32>, status: seams::ExitStatus, text: impl Fn() -> String) -> Vec<Tell> {
        if let Some(i) = self.of_pane(pane, pane_pid) {
            self.list[i].output = Some(text());
        }
        let Some(e) = self.take_expect(pane) else {
            return Vec::new();
        };
        let (how, exit) = match status {
            seams::ExitStatus::Exited(c) => (format!("exited with status {c}"), c as i64),
            _ => ("ended".to_string(), -1),
        };
        let state = StartedState {
            pid: pane_pid.unwrap_or(0),
            ended: true,
            exit,
            how,
            output: text(),
            ..Default::default()
        };
        vec![Tell::World(e.cb, state)]
    }

    /// A pane is closing: an expectation on it is told it ended (started_pane_gone).
    pub fn pane_gone(&mut self, pane: PaneId, pane_pid: Option<u32>) -> Vec<Tell> {
        let Some(e) = self.take_expect(pane) else {
            return Vec::new();
        };
        let state = StartedState {
            pid: pane_pid.unwrap_or(0),
            ended: true,
            exit: -1,
            how: "its pane closed".into(),
            ..Default::default()
        };
        vec![Tell::World(e.cb, state)]
    }

    // --------------------------------------------------------------- the move

    /// The old build's record, as the move hands it over (started_part_save).
    pub fn part_text(&mut self) -> String {
        if self.text.is_empty() {
            self.save();
        }
        self.text.clone()
    }

    /// What the move handed over, kept until adopted (started_part_restore).
    pub fn carry(&mut self, text: Option<String>) {
        self.carried = text;
    }

    /// Takes back what an older build started, from what the move handed over
    /// (started_adopt): each still running goes back in the record, its job held and its end
    /// watched; one that ended while the world moved is forgotten unless a tool's carried
    /// wait is on it, which is then answered with its end.
    pub fn adopt(&mut self, facts: &Facts) {
        let Some(text) = self.carried.take() else {
            return;
        };
        for line in text.split('\n') {
            let Some((head, words)) = line.split_once('\t') else {
                continue;
            };
            let (pid_text, fields) = match head.find(',') {
                Some(i) => (&head[..i], Some(&head[i + 1..])),
                None => (head, None),
            };
            let pid = leading_number(pid_text) as u32;
            // An older build's record has fewer fields; an empty one (a job name off
            // Windows) is read as empty.
            let field: Vec<&str> = fields.map_or(Vec::new(), |f| f.splitn(8, ',').collect());
            let get = |n: usize| field.get(n).copied().unwrap_or("");
            let id = if field.is_empty() { 0 } else { leading_number(get(0)) as u64 };
            let readiness = Readiness::from_number(if field.len() > 1 { leading_number(get(1)) } else { 0 });
            let ready = if field.len() > 2 { leading_number(get(2)) != 0 } else { true };
            let job = get(3).to_string();
            let pane = if field.len() > 4 { leading_number(get(4)) as u32 } else { 0 };
            let role = get(5).to_string();
            let held = field.len() > 6 && leading_number(get(6)) != 0;
            let offset = if field.len() > 7 { leading_number(get(7)).max(0) as u64 } else { 0 };

            let (gone, process) = seams::adopt_process(pid);
            if gone && !self.carried_wanted(id) {
                continue;
            }
            let argv: Vec<String> = words.split('\t').map(str::to_string).collect();
            let name = if role.is_empty() {
                names::role_name(&argv, argv.len() > 1 && names::is_world_file(&argv[0]))
            } else {
                role
            };
            let i = self.add(pid, &argv, &name, pane);
            let st = &mut self.list[i];
            st.pane = pane;
            if pane != 0 {
                st.log = None;
            }
            if id != 0 {
                st.id = id;
                if id >= self.next_id {
                    self.next_id = id + 1;
                }
            }
            st.readiness = readiness;
            st.ready = ready;
            st.held = held;
            st.offset = offset;
            st.process = process;
            if gone {
                self.ended_moving(facts, i);
                continue;
            }
            // A pane's program: its pane watches its end.
            self.list[i].adopted = pane == 0;
            seams::adopt_job(pid, &job, pane == 0);
        }
        self.save();
    }

    /// The instance at `i` ended while the world moved (started_ended_moving): its end, as
    /// [`Record::died`] marks one, for the carried wait on it.
    fn ended_moving(&mut self, facts: &Facts, i: usize) {
        let st = &mut self.list[i];
        if let Some(code) = st.process.as_ref().and_then(seams::exit_code) {
            st.exit = code as i64;
            st.how = Some(if code > 0xff {
                format!("exited with 0x{code:x}")
            } else {
                format!("exited with status {code}")
            });
        }
        if st.how.is_none() {
            st.exit = -1;
            st.how = Some("ended while the world moved".into());
        }
        log_append(st.log.as_ref(), &end_line(&facts.world, &st.role, st.pid, st.how.as_deref().unwrap()));
        st.end = log_size(st.log.as_ref());
        st.ended = true;
        st.output = Some(if st.pane == 0 { tail(st.log.as_ref(), st.offset) } else { String::new() });
    }

    /// A role this build took over in a move, outside panes, has ended where no exit status
    /// reaches this build (Linux: its pidfd; started_pidfd_ended).
    pub fn adopted_ended(&mut self, facts: &Facts, pid: u32) -> Vec<Tell> {
        let mut tells = self.pid_ended(pid, false, -1);
        if let Some(i) = self.find_pid(pid) {
            self.list[i].exit = -1;
            tells.extend(self.end(facts, i, pid, "ended; its exit status went with the build that started it"));
        }
        tells
    }
}

/// strtol's reading: the leading number of `s`, 0 if none.
fn leading_number(s: &str) -> i64 {
    let s = s.trim_start();
    let end = s
        .char_indices()
        .find(|&(i, c)| !(c.is_ascii_digit() || (i == 0 && (c == '-' || c == '+'))))
        .map_or(s.len(), |(i, _)| i);
    s[..end].parse().unwrap_or(0)
}

// ------------------------------------------------------------------- with the core

/// The record, in the core.
pub fn record(core: &mut Core) -> &mut Record {
    &mut crate::state_mut(core).started
}

fn facts(core: &Core) -> Facts {
    Facts { world: seams::world_label(core) }
}

/// Starts `req.argv` as one of the world's own (started_start): a new instance, or with
/// `asker` that running role's successor, in its job (a pane's program's on its pane's
/// console). The instance's id and its process.
pub fn start(core: &mut Core, req: StartRequest<'_>) -> Result<(u64, u32), String> {
    let facts = facts(core);
    let rec = record(core);
    let mut was = None;
    let mut pane: Option<PaneId> = None;
    // A successor's asker is a role the world started, or a pane's program (at-claude's
    // host may be either): it starts in that one's job, a pane's on the pane's console.
    if req.asker != 0 {
        was = rec.find_pid(req.asker);
        match was {
            Some(i) if rec.list[i].pane != 0 => {
                let p = PaneId(rec.list[i].pane - 1);
                pane = core.panes.contains_key(&p).then_some(p);
            }
            Some(_) => {}
            None => pane = crate::panes::pane_of_pid(core, req.asker, true),
        }
        let pane_pid = pane.and_then(|p| core.pane(p)).and_then(|p| p.pid);
        if (was.is_none() && pane.is_none()) || (pane.is_some() && pane_pid != Some(req.asker)) {
            return Err(format!(
                "pid {} is neither a role the world started nor a pane's program, so it has no job to start a successor in",
                req.asker
            ));
        }
    }
    let rec = record(core);
    // A successor is its asker's role, whichever build's file it runs; a start of the
    // world's file runs the role its first argument names.
    let name = match was {
        Some(i) => rec.list[i].role.clone(),
        None => names::role_name(
            req.argv,
            req.role || (req.argv.len() > 1 && names::is_world_file(&req.argv[0])),
        ),
    };
    let (pid, process, offset) = match pane {
        Some(p) => {
            let (pid, process) = seams::pane_succeed(core, p, req.argv, req.cwd, &req.env)?;
            (pid, process, 0)
        }
        None => {
            let s = seams::spawn(core, &facts.world, req.argv, &name, req.cwd, &req.env, req.asker, req.front)?;
            (s.pid, s.process, s.offset)
        }
    };
    let rec = record(core);
    if was.is_none() {
        if let Some(p) = pane {
            // A pane's program's successor is a role of the world's from now on.
            let i = rec.add(pid, req.argv, &name, p.0 + 1);
            rec.list[i].pane = p.0 + 1;
            rec.list[i].log = None;
            was = Some(i);
        }
    }
    let successor = was.is_some();
    let (i, mut tells) = rec.record_start(was, pid, process, req.argv, &name, req.over, offset, req.readiness);
    let (id, log) = (rec.list[i].id, rec.list[i].log.clone());
    let log_text = log.map_or("(its pane's)".into(), |l| l.display().to_string());
    seams::log_event(
        if successor { "started a successor" } else { "started" },
        &[
            ("role", Some(&name)),
            ("pid", Some(&pid.to_string())),
            ("log", Some(&log_text)),
            ("front", Some(if req.front { "1" } else { "0" })),
        ],
    );
    // A pane's successor is the pane's new program, which the move may wait on.
    if let Some(p) = pane {
        tells.extend(record(core).pane_program(p, i));
    }
    deliver(core, tells);
    Ok((id, pid))
}

/// The world's own wait on instance `id` (the move's): 1 if told now, 0 later, -1 if no such
/// instance (started_watch).
pub fn watch(core: &mut Core, id: u64, watch: WatchFor, after: u32, owner: u64, cb: Watch) -> i32 {
    match record(core).watch(id, watch, after, owner, cb) {
        Err(_) => -1,
        Ok(Some(tell)) => {
            deliver(core, vec![tell]);
            1
        }
        Ok(None) => 0,
    }
}

/// Tells `cb` once process `pid` has ended (started_watch_end_pid): by its instance's record
/// if the world started it, by its connection if it is a window the world didn't start, else
/// by its process (Windows). 1 if it has ended already (cb is not told), 0 if cb is told
/// later, -1 if it can't be watched (a process elsewhere that isn't the world's).
pub fn watch_end_pid(core: &mut Core, pid: u32, owner: u64, cb: Watch) -> i32 {
    let rec = record(core);
    if let Some(i) = rec.find_pid(pid) {
        let id = rec.list[i].id;
        return watch(core, id, WatchFor::End, 0, owner, cb).min(0);
    }
    if crate::panes::client_of_process(core, pid, true).is_some() {
        record(core).watch_connection(pid, owner, cb);
        return 0;
    }
    match seams::watch_foreign(core, pid) {
        Some(true) => {
            record(core).watch_process(pid, owner, cb);
            0
        }
        Some(false) => 1,
        None => -1,
    }
}

/// A process of the record's (or one watched) has ended: the loop's exit for it.
pub fn died(core: &mut Core, pid: u32, status: seams::ExitStatus) {
    let facts = facts(core);
    let tells = record(core).died(&facts, pid, status);
    deliver(core, tells);
}

/// A successor that ended before it was up (the core asks before its exit is handled):
/// whether pid was one, its asker carrying on (started_revert).
pub fn revert(core: &mut Core, pid: u32, status: seams::ExitStatus) -> bool {
    let pane_of = |pane: u32, pid: u32| {
        let p = PaneId(pane);
        core.pane(p).filter(|x| x.pid == Some(pid)).map(|_| p)
    };
    // The closure borrows core; read the pane first.
    let found = {
        let rec = &crate::state(core).started;
        rec.find_pid(pid).and_then(|i| {
            let st = &rec.list[i];
            (st.pane != 0).then(|| pane_of(st.pane - 1, pid)).flatten()
        })
    };
    let Some((tells, back)) = record(core).revert(|_, _| found, pid, status) else {
        return false;
    };
    if let Some((pane, prev)) = back {
        seams::pane_take_back(core, pane, prev);
    }
    deliver(core, tells);
    true
}

/// The instance whose process is pid, and everything in its job, ends (started_stop).
pub fn stop(pid: u32) {
    seams::job_end(pid);
}

/// Whether a copy of `role` the world started still runs and has not connected: a window
/// coming (window raise waits for it rather than starting another; started_role_coming).
pub fn role_coming(core: &Core, role: &str) -> bool {
    crate::state(core)
        .started
        .list
        .iter()
        .filter(|s| !s.ended && s.role == role)
        .any(|s| crate::panes::client_of_process(core, s.pid, false).is_none())
}

/// A process connected to the world: a role ready once it connects is up (started_connected).
pub fn connected(core: &mut Core, pid: u32) {
    let tells = record(core).connected(pid);
    deliver(core, tells);
}

/// Starts a role of this program's own file, `args` led by the role, with the environment of
/// no session (TERM, COLORTERM), up as `readiness` says, taking the foreground when `front`
/// (window raise's start of the world's window: started_start(argc, argv, 1, NULL, env, 0,
/// readiness, 0, front)). Its instance.
pub fn start_self(core: &mut Core, args: &[String], readiness: Readiness, front: bool) -> Result<u64, String> {
    let me = seams::self_path().ok_or("can't find this program's own file")?;
    let argv: Vec<String> = std::iter::once(me.display().to_string()).chain(args.iter().cloned()).collect();
    let env = ordos_sessions::objects::environment::for_session(core, None, false).for_program();
    start(core, StartRequest { argv: &argv, role: true, cwd: None, env, over: 0, readiness, asker: 0, front }).map(|(id, _)| id)
}

/// Calls `ended` with the instance, how it ended and what it printed, once it ends
/// (started_watch(id, STARTED_WATCH_END, ...)); at once if it has. False if the world has no
/// such instance.
pub fn watch_end(core: &mut Core, instance: u64, ended: fn(&mut Core, u64, &str, &str)) -> bool {
    let cb: Watch = Box::new(move |core, st| ended(core, instance, &st.how, &st.output));
    watch(core, instance, WatchFor::End, 0, instance, cb) >= 0
}

/// Answers a start: the instance, typed for a tool, its id as text for a person
/// (started_answer_start).
pub fn answer_start(core: &mut Core, item: &mut ordos_sessions::command::queue::Item, id: u64) {
    let typed = item.answer_wanted(core);
    let Some(st) = crate::state(core).started.instance(id) else {
        return;
    };
    if typed {
        item.answer(l::Answer {
            answer: Some(l::answer::Answer::Started(instance_message(st.id, &st.role, st.pid))),
        });
    } else {
        item.print(&st.id.to_string());
    }
}

/// A pane's program has ended (the PaneExited event): its instance's output is its screen.
pub fn pane_exited(core: &mut Core, pane: PaneId) {
    let Some(p) = core.pane(pane) else { return };
    let (pid, status) = (p.pid, p.status);
    // What it printed last and the pane has read: on its screen before it is read.
    seams::pane_read_output(core, pane);
    let text = seams::pane_text(core, pane, OUTPUT_TAIL as usize);
    let tells = record(core).pane_exited(pane, pid, status, || text.clone());
    deliver(core, tells);
}

/// A pane was respawned (PaneSpawned): an expected pane's program is an instance.
pub fn pane_spawned(core: &mut Core, pane: PaneId, pid: u32) {
    if pid == 0 || !crate::state(core).started.expects.iter().any(|e| e.pane == pane) {
        return;
    }
    let argv = crate::panes::pane_words(core, pane);
    let tells = record(core).pane_spawned(pane, pid, &argv);
    deliver(core, tells);
}

/// A pane is closing (PaneGone).
pub fn pane_gone(core: &mut Core, pane: PaneId) {
    let pid = core.pane(pane).and_then(|p| p.pid);
    let tells = record(core).pane_gone(pane, pid);
    deliver(core, tells);
}

/// A client has gone (ClientLost): its wait-roles end; a window's connection someone waits
/// to see go is told.
pub fn client_lost(core: &mut Core, client: ClientId) {
    let window_pid = crate::panes::client_window_pid(core, client);
    let tells = record(core).client_lost(client, window_pid);
    deliver(core, tells);
}

#[cfg(test)]
mod tests {
    use super::*;

    fn facts() -> Facts {
        Facts { world: "test".into() }
    }

    fn argv(words: &[&str]) -> Vec<String> {
        words.iter().map(|s| s.to_string()).collect()
    }

    fn started(rec: &mut Record, pid: u32, readiness: Readiness) -> u64 {
        let (i, tells) = rec.record_start(None, pid, None, &argv(&["/b/ordos", "feed", "x"]), "feed", 0, 0, readiness);
        assert!(tells.is_empty());
        rec.list[i].log = None;
        rec.list[i].id
    }

    fn items(tells: &[Tell]) -> Vec<(u64, Option<bool>, Vec<String>)> {
        tells
            .iter()
            .filter_map(|t| match t {
                Tell::Item { item, answer, lines } => Some((*item, answer.as_ref().map(|a| a.ended), lines.clone())),
                _ => None,
            })
            .collect()
    }

    #[test]
    fn ids_are_never_reused_and_start_at_one() {
        let mut rec = Record::new();
        assert_eq!(started(&mut rec, 10, Readiness::Started), 1);
        assert_eq!(started(&mut rec, 11, Readiness::Started), 2);
    }

    #[test]
    fn a_started_role_is_ready_at_once_and_a_told_one_once_it_says() {
        let mut rec = Record::new();
        let a = started(&mut rec, 10, Readiness::Started);
        let b = started(&mut rec, 11, Readiness::Told);
        assert!(rec.instance(a).unwrap().ready);
        assert!(!rec.instance(b).unwrap().ready);
        // A person waits; told once the role says it is up.
        assert!(rec.wait(b, 7, None, false, false).unwrap().is_none());
        let tells = rec.told(11).unwrap();
        assert_eq!(items(&tells), [(7, None, vec!["feed 2 ready".to_string()])]);
        assert!(rec.told(99).is_err(), "no role the world started");
    }

    #[test]
    fn connected_readiness_comes_with_a_connection_only() {
        let mut rec = Record::new();
        let id = started(&mut rec, 12, Readiness::Connected);
        assert!(rec.connected(13).is_empty());
        assert!(rec.wait(id, 1, None, true, false).unwrap().is_none());
        let tells = rec.connected(12);
        assert_eq!(items(&tells), [(1, Some(false), vec![])]);
    }

    #[test]
    fn a_whole_wait_answers_at_the_end() {
        let mut rec = Record::new();
        let id = started(&mut rec, 20, Readiness::Started);
        assert!(rec.wait(id, 3, None, false, true).unwrap().is_none(), "ready isn't ended");
        let tells = rec.died(&facts(), 20, seams::ExitStatus::Exited(2));
        let got = items(&tells);
        assert_eq!(got[0].0, 3);
        assert_eq!(got[0].2.last().unwrap(), "feed 1 ended: exited with status 2");
        let st = rec.instance(id).unwrap();
        assert!(st.ended);
        assert_eq!(st.exit, 2);
        // Ended: answered at once.
        let Some(Tell::Item { lines, .. }) = rec.wait(id, 4, None, false, false).unwrap() else { panic!() };
        assert_eq!(lines, ["feed 1 ended: exited with status 2"]);
        assert!(rec.wait(999, 5, None, false, false).is_err());
    }

    #[test]
    fn a_signal_reads_as_one() {
        let (how, exit) = how_ended(seams::ExitStatus::Signalled(9), None);
        assert_eq!((how.as_str(), exit), ("ended by signal 9", -1));
        assert_eq!(how_ended(seams::ExitStatus::Exited(255), Some(0xC000_0005)).0, "exited with 0xc0000005");
        assert_eq!(how_ended(seams::ExitStatus::Exited(3), Some(3)).0, "exited with status 3");
    }

    #[test]
    fn a_world_watch_up_waits_for_a_process_other_than_after() {
        use std::cell::RefCell;
        use std::rc::Rc;
        let mut rec = Record::new();
        let id = started(&mut rec, 30, Readiness::Started);
        let seen = Rc::new(RefCell::new(None));
        let s = seen.clone();
        let cb: Watch = Box::new(move |_, st| *s.borrow_mut() = Some(st.pid));
        // Ready, but its process is `after`: waits.
        assert!(rec.watch(id, WatchFor::Up, 30, 5, cb).ok().unwrap().is_none());
        // A successor starts (told), then says it is up.
        let i = rec.find_pid(30).unwrap();
        let (_, tells) = rec.record_start(Some(i), 31, None, &argv(&["/b/ordos", "feed"]), "feed", 0, 0, Readiness::Told);
        assert!(tells.is_empty());
        assert_eq!(rec.list[i].prev, 30, "its asker carries on until it is up");
        let tells = rec.told(31).unwrap();
        assert_eq!(tells.len(), 1);
        assert!(matches!(&tells[0], Tell::World(_, st) if st.pid == 31 && st.ready));
        assert_eq!(rec.list[i].prev, 0);
        assert!(rec.watch(77, WatchFor::End, 0, 5, Box::new(|_, _| {})).is_err());
    }

    #[test]
    fn unwatch_forgets_an_owners_watches_only() {
        let mut rec = Record::new();
        let id = started(&mut rec, 40, Readiness::Told);
        rec.watch(id, WatchFor::End, 0, 1, Box::new(|_, _| {})).ok();
        rec.watch(id, WatchFor::End, 0, 2, Box::new(|_, _| {})).ok();
        rec.expect_pane(PaneId(3), Readiness::Told, 1, Box::new(|_, _| {}));
        rec.unwatch(1);
        assert!(!rec.expecting(1));
        assert_eq!(rec.list[0].waits.len(), 1);
    }

    #[test]
    fn a_tool_wait_is_answered_typed() {
        let mut rec = Record::new();
        let id = started(&mut rec, 50, Readiness::Told);
        let Err((_, cause)) = rec.tool_wait(0, false, 1, Box::new(|_, _| {})) else { panic!() };
        assert_eq!(cause, "no role instance 0 in this world");
        assert!(rec.tool_wait(id, false, 9, Box::new(|_, _| {})).ok().unwrap().is_none());
        let tells = rec.told(50).unwrap();
        assert!(matches!(&tells[0], Tell::Tool(_, Ok(s)) if s.ready && s.instance.as_ref().unwrap().id == id));
        // Cancelled waits are forgotten.
        let id2 = started(&mut rec, 51, Readiness::Told);
        assert!(rec.tool_wait(id2, false, 9, Box::new(|_, _| {})).ok().unwrap().is_none());
        rec.tool_wait_cancel(9);
        assert!(rec.told(51).unwrap().is_empty());
    }

    #[test]
    fn carried_tool_waits_wait_again_once_moved() {
        let mut rec = Record::new();
        rec.tool_wait_carried(5, false, 1, Box::new(|_, _| {}));
        rec.tool_wait_carried(6, false, 1, Box::new(|_, _| {}));
        assert!(rec.carried_wanted(5) && !rec.carried_wanted(0));
        // Instance 5 is carried, 6 isn't.
        rec.carry(Some("4242,5,1,0,,0,feed,0,0\t/b/ordos\tfeed\n".into()));
        rec.adopt_with(|_| (false, None));
        let tells = rec.moved();
        assert_eq!(tells.len(), 1, "5 waits again; 6 is answered no such instance");
        assert!(matches!(&tells[0], Tell::Tool(_, Err(c)) if c == "no role instance 6 in this world"));
        assert!(matches!(rec.told(4242).unwrap().as_slice(), [Tell::Tool(_, Ok(_))]));
    }

    #[test]
    fn the_record_round_trips_through_the_move() {
        let mut rec = Record::new();
        let id = started(&mut rec, 60, Readiness::Told);
        rec.hold(id);
        rec.list[0].offset = 123;
        rec.save();
        let text = rec.part_text();
        assert!(text.starts_with("60,1,1,0,"), "{text}");
        assert!(text.ends_with(",0,feed,1,123\t/b/ordos\tfeed\tx\n"), "{text}");

        let mut next = Record::new();
        next.carry(Some(text));
        next.adopt_with(|_| (false, None));
        let st = &next.list[0];
        assert_eq!((st.pid, st.id, st.readiness, st.ready, st.held, st.offset), (60, 1, Readiness::Told, false, true, 123));
        assert_eq!(st.role, "feed");
        assert_eq!(st.argv, ["/b/ordos", "feed", "x"]);
        // The next start's id follows the carried one.
        assert_eq!(started(&mut next, 61, Readiness::Started), 2);
    }

    #[test]
    fn an_older_builds_shorter_record_is_read() {
        let mut rec = Record::new();
        rec.carry(Some("70\t/b/ordos\tkb\n71,9\t/b/x\n\nnot a line".into()));
        rec.adopt_with(|_| (false, None));
        assert_eq!(rec.list.len(), 2);
        assert_eq!((rec.list[0].id, rec.list[0].ready, rec.list[0].role.as_str()), (1, true, "kb"));
        assert_eq!((rec.list[1].id, rec.list[1].role.as_str()), (9, "x"));
        assert_eq!(rec.next_id, 10);
    }

    #[test]
    fn one_that_ended_while_moving_is_forgotten_unless_carried() {
        let mut rec = Record::new();
        rec.tool_wait_carried(2, false, 1, Box::new(|_, _| {}));
        rec.carry(Some("80,1,0,1,,0,a,0,0\t/b/a\n81,2,0,1,,0,b,0,0\t/b/b\n".into()));
        rec.adopt_with(|_| (true, None));
        assert_eq!(rec.list.len(), 1);
        let st = &rec.list[0];
        assert!(st.ended);
        assert_eq!((st.exit, st.how.as_deref()), (-1, Some("ended while the world moved")));
    }

    #[test]
    fn only_the_newest_ended_are_kept() {
        let mut rec = Record::new();
        for pid in 0..KEEP_ENDED as u32 + 3 {
            started(&mut rec, 1000 + pid, Readiness::Started);
            rec.died(&facts(), 1000 + pid, seams::ExitStatus::Exited(0));
        }
        assert_eq!(rec.list.len(), KEEP_ENDED);
        assert_eq!(rec.list[0].id, 4);
    }

    #[test]
    fn running_matches_the_words_after_the_file() {
        let mut rec = Record::new();
        started(&mut rec, 90, Readiness::Started);
        assert!(rec.running(&argv(&["feed"]), None));
        assert!(rec.running(&argv(&["feed", "x"]), None));
        assert!(!rec.running(&argv(&["feed", "x", "y"]), None));
        assert!(rec.running(&argv(&["feed"]), Some("x")));
        assert!(!rec.running(&argv(&["feed"]), Some("z")));
        assert_eq!(rec.has_pid(&[1, 90]), Some(0));
        assert_eq!(rec.role_of(90), Some(("feed".into(), 1, 0)));
    }

    #[test]
    fn a_lost_client_continues_its_waits_unanswered() {
        let mut rec = Record::new();
        let id = started(&mut rec, 100, Readiness::Told);
        rec.wait(id, 1, Some(ClientId(4)), false, false).unwrap();
        rec.wait(id, 2, Some(ClientId(5)), false, false).unwrap();
        let tells = rec.client_lost(ClientId(4), None);
        assert!(matches!(tells.as_slice(), [Tell::Continue(1)]));
        assert_eq!(rec.list[0].waits.len(), 1);
    }

    #[test]
    fn a_window_connection_watch_is_told_when_it_goes() {
        let mut rec = Record::new();
        rec.watch_connection(500, 1, Box::new(|_, _| {}));
        assert!(rec.process_ended(500, 0).is_empty(), "its process isn't its connection");
        let tells = rec.client_lost(ClientId(1), Some(500));
        assert!(matches!(tells.as_slice(), [Tell::World(_, s)] if s.ended && s.how == "ended"));
    }

    #[test]
    fn an_expected_panes_program_is_an_instance() {
        let mut rec = Record::new();
        rec.expect_pane(PaneId(3), Readiness::Told, 1, Box::new(|_, _| {}));
        assert!(rec.pane_spawned(PaneId(4), 9, &argv(&["/b/x"])).is_empty(), "not expected");
        let tells = rec.pane_spawned(PaneId(3), 300, &argv(&["/b/ordos", "at-claude"]));
        assert!(tells.is_empty(), "told once it is up");
        assert!(!rec.expecting(1));
        let st = &rec.list[0];
        assert_eq!((st.pane, st.role.as_str(), st.ready, st.log.is_none()), (4, "at-claude", false, true));
        let tells = rec.told(300).unwrap();
        assert!(matches!(tells.as_slice(), [Tell::World(_, s)] if s.pid == 300 && s.ready));
    }

    #[test]
    fn an_expected_pane_that_ends_or_closes_tells_it_ended() {
        let mut rec = Record::new();
        rec.expect_pane(PaneId(1), Readiness::Told, 1, Box::new(|_, _| {}));
        let tells = rec.pane_exited(PaneId(1), Some(5), seams::ExitStatus::Exited(1), || "bye".into());
        assert!(matches!(tells.as_slice(), [Tell::World(_, s)] if s.how == "exited with status 1" && s.output == "bye"));
        rec.expect_pane(PaneId(2), Readiness::Told, 1, Box::new(|_, _| {}));
        let tells = rec.pane_gone(PaneId(2), None);
        assert!(matches!(tells.as_slice(), [Tell::World(_, s)] if s.how == "its pane closed" && s.exit == -1));
    }

    #[test]
    fn leading_numbers_as_strtol() {
        assert_eq!(leading_number("12x"), 12);
        assert_eq!(leading_number(""), 0);
        assert_eq!(leading_number("-3"), -3);
    }
}

#[cfg(test)]
impl Record {
    /// [`Record::adopt`] with the process facts given (gone, its process).
    fn adopt_with(&mut self, process: impl Fn(u32) -> (bool, Option<seams::Process>) + 'static) {
        seams::with_adopt_process(process, || self.adopt(&Facts { world: "test".into() }));
    }
}

// ------------------------------------------------------------------- registration

/// A tool's held `role wait` (requests' WaitRole, through the core's waits).
struct RoleWaiter;

fn tool_answer(ticket: u64) -> ToolWait {
    Box::new(move |core, result| {
        let result = result.map(|state| l::Answer { answer: Some(l::answer::Answer::RoleState(state)) });
        ordos_sessions::waits::waited(core, ticket, result);
    })
}

impl ordos_sessions::waits::Waiter for RoleWaiter {
    fn handles(&self, on: &ordos_sessions::waits::WaitOn) -> bool {
        matches!(on, ordos_sessions::waits::WaitOn::Role { .. })
    }

    fn wait(&mut self, core: &mut Core, ticket: u64, on: &ordos_sessions::waits::WaitOn) -> ordos_sessions::waits::Waited {
        use ordos_sessions::waits::{WaitOn, Waited};
        let WaitOn::Role { instance, whole } = *on else {
            return Waited::Now(Err("not a role's wait".into()));
        };
        match record(core).tool_wait(instance, whole, ticket, tool_answer(ticket)) {
            Err((_, cause)) => Waited::Now(Err(cause)),
            Ok(Some((_, state))) => Waited::Now(Ok(l::Answer { answer: Some(l::answer::Answer::RoleState(state)) })),
            Ok(None) => Waited::Later,
        }
    }

    /// A tool's wait the old build handed over: kept until the record is this build's, then
    /// waiting on it again (started_part_moved).
    fn carried(&mut self, core: &mut Core, ticket: u64, on: &ordos_sessions::waits::WaitOn) {
        if let ordos_sessions::waits::WaitOn::Role { instance, whole } = *on {
            record(core).tool_wait_carried(instance, whole, ticket, tool_answer(ticket));
        }
    }

    fn cancel(&mut self, core: &mut Core, ticket: u64) {
        record(core).tool_wait_cancel(ticket);
    }
}

/// roles' part of the move (docs/split/interfaces.md 4.2): the record of what the world
/// started and still runs, read in the new build and adopted (each job held, each end
/// watched) before the old build exits.
struct Part;

impl ordos_sessions::restore::handover::HandoverPart for Part {
    fn name(&self) -> &'static str {
        "roles"
    }
    fn version(&self) -> u32 {
        1
    }
    fn oldest(&self) -> u32 {
        1
    }

    fn save(&mut self, core: &mut Core, w: &mut ordos_sessions::restore::handover::Writer) -> Result<(), String> {
        let text = record(core).part_text();
        w.str(Some(&text));
        Ok(())
    }

    fn restore(&mut self, core: &mut Core, r: &mut ordos_sessions::restore::handover::Reader<'_>, version: u32) -> Result<(), String> {
        use ordos_sessions::options::{get_item, remove_or_default, to_string, Place};
        if ordos_sessions::restore::handover::is_old(version) {
            // The bridge: @ordos-started, where sessions put the options.
            let carried = get_item(core, Place::Server, "@ordos-started").map(|(_, o)| to_string(o, None, false));
            let _ = remove_or_default(core, Place::Server, "@ordos-started", None);
            record(core).carry(carried);
            return Ok(());
        }
        let text = r.str().map_err(|_| "can't read the started record".to_string())?;
        if r.failed() {
            return Err("can't read the started record".into());
        }
        record(core).carry(text);
        Ok(())
    }

    /// Holds every job the old build holds before it exits: a job whose last handle closes
    /// ends everything in it.
    fn adopt(&mut self, core: &mut Core) -> Result<(), String> {
        let facts = facts(core);
        let tx = core.reactor.sender();
        seams::with_watch_sender(tx, || record(core).adopt(&facts));
        Ok(())
    }

    fn moved(&mut self, core: &mut Core) {
        let tells = record(core).moved();
        deliver(core, tells);
    }
}

/// What a process the record started is over, for the core's process owners: the pane it
/// was started for (started_has_pid).
fn owner(core: &Core, pids: &[u32]) -> Option<u32> {
    core.piece::<crate::State>()?.started.has_pid(pids)
}

/// A pane's one command line is a role started as its own process (roles_role_line).
fn pane_line(_: &Core, line: &str) -> Option<Vec<String>> {
    names::role_line(line)
}

/// The record's registrations: its events, waits, the move's part, the process owners and
/// the pane line rule (register.c).
pub fn register(core: &mut Core) {
    use ordos_sessions::events::Event;
    core.registry.part(Box::new(Part));
    core.registry.waiters.push(Box::new(RoleWaiter));
    core.objects.process_owners.push(owner);
    core.registry.pane_line = Some(pane_line);
    // A successor that died before it was up: its asker carries on, and nothing else of the
    // core handles the exit (the C's EVENT_CHILD_EXITING answered).
    core.registry.child_exiting.push(revert);
    core.registry.listen(Box::new(|core, event| match event {
        // A tool connected: a role ready once it connects is up now.
        Event::ToolConnected { pid } => {
            let tells = record(core).connected(*pid);
            deliver(core, tells);
        }
        Event::ChildExited { pid, status } => died(core, *pid, *status),
        Event::PaneExited(pane) => pane_exited(core, *pane),
        Event::PaneSpawned { pane, pid } => pane_spawned(core, *pane, *pid),
        Event::PaneGone(pane) => pane_gone(core, *pane),
        Event::ClientLost(c) => client_lost(core, *c),
        _ => {}
    }));
}
