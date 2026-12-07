//! `ordos move [--report json] [--world <name>] [<folder>]`: the world moves onto the build in
//! `folder`, by default this executable's own (ordos.md 5.1, 5.2). at-update runs the new
//! build's own ordos.exe as `move --report json` and reads the report.
//!
//! The command role asks the sessions role which roles run now and from which folders, reads
//! each folder's record (its ordos.exe's, `version --record`) and the new build's, and sends one typed OrdosMove naming the
//! roles whose record changed (and which of them move themselves on Moving). The sessions role
//! moves exactly those, itself last with upgrade-server, and says Moved once the new build has
//! taken over. Roles started by a Windows task are restarted here, through their task (the
//! world at's by their names, another world's as <task>.<world>). The report has a line per role: moved, unchanged, kept or failed.
//!
//! When the sessions role moves in the same move, the old build answers what it can and the
//! rest (itself, the windows it hands over) pending, with the move's number; the new build
//! completes them, and `OrdosWaitMove` on a new connection (a language change closes the first)
//! reads the whole answer from it. The sessions role's move doesn't wait for a role that moves
//! itself (ORD-46: tuimail when safe, at-claude's host at the end of a turn): the new build
//! watches it, and the report says pending until it is up.

use std::collections::{BTreeMap, HashMap};
use std::ffi::OsString;
use std::path::{Path, PathBuf};
use std::sync::mpsc;
use std::time::Duration;

use at_language::{
    event, value, EventKind, MoveAnswer, MoveOutcome, OptionScope, OptionSet, OptionShow,
    OrdosMove, OrdosWaitMove, RoleList, RoleRestored, Subscribe, World,
};
use serde_json::Value;

/// How long the sessions role's own move may take before it counts as failed: it waits for
/// nothing in flight, then hands every pane over (UPGRADE_ACK_TIMEOUT is 30 s).
const SESSIONS_MOVE_LIMIT: Duration = Duration::from_secs(120);

/// The exit code when no world of that name is running (at-update's item 8).
pub const NO_WORLD: i32 = 3;

/// One role's line of the report.
#[derive(Clone, Debug, PartialEq, Default)]
pub struct Line {
    pub role: String,
    pub outcome: &'static str,
    pub reason: String,
    pub version: String,
    /// For a role whose new copy ended at start: its exit code and the last of its output.
    pub exit: i64,
    pub output: String,
    /// For a failed role: whether its old build's copy is running again (`running`) or failed
    /// too (`failed`); empty when there was nothing to start again.
    pub restored: &'static str,
}

struct Options {
    json: bool,
    world: String,
    folder: PathBuf,
    /// `--window front|behind`: where the world's window goes (at-update, after its bridge
    /// ended the old build's windows): one the move replaces comes back there, and with none
    /// running one opens there.
    window: String,
}

/// `own` is the ordos to act on when `--world` names none: the one this runs in (own_world).
fn parse(
    args: &[OsString],
    own: impl FnOnce() -> Result<String, String>,
) -> Result<Options, String> {
    let mut json = false;
    let mut world = None;
    let mut folder = None;
    let mut window = String::new();
    let mut it = args.iter().map(|a| a.to_string_lossy().into_owned());
    while let Some(arg) = it.next() {
        match arg.as_str() {
            "--report" => match it.next().as_deref() {
                Some("json") => json = true,
                Some("text") => json = false,
                other => return Err(format!("--report takes json or text, not {other:?}")),
            },
            "--world" => world = Some(it.next().ok_or("--world takes the world's name")?),
            "--window" => match it.next().as_deref() {
                Some(place @ ("front" | "behind")) => window = place.to_string(),
                other => return Err(format!("--window takes front or behind, not {other:?}")),
            },
            a if a.starts_with('-') => return Err(format!("unknown option {a}")),
            a => folder = Some(PathBuf::from(a)),
        }
    }
    let folder = match folder {
        Some(f) => f,
        None => std::env::current_exe()
            .map_err(|e| format!("this program's own file: {e}"))?
            .parent()
            .ok_or("this program's file has no folder")?
            .to_path_buf(),
    };
    let world = match world {
        Some(w) => w,
        None => own()?,
    };
    Ok(Options {
        json,
        world,
        folder,
        window,
    })
}

/// A folder's record, which lives only inside that build's ordos.exe (ordos.md 6.1, kb
/// ordos-no-generated-json-files), asked with `version --record`; `own` is this build's, for its
/// own folder. A folder whose ordos.exe gives none has no record, so its roles count as changed.
pub(crate) fn record_of(folder: &Path, own: &str) -> Option<Value> {
    let me = std::env::current_exe().ok();
    let text = if me.as_deref().and_then(Path::parent) == Some(folder) {
        own.to_string()
    } else {
        let exe = folder.join(format!("ordos{}", std::env::consts::EXE_SUFFIX));
        let out = std::process::Command::new(exe)
            .args(["version", "--record"])
            .stdin(std::process::Stdio::null())
            .stderr(std::process::Stdio::null())
            .output()
            .ok()?;
        if !out.status.success() {
            return None;
        }
        String::from_utf8(out.stdout).ok()?
    };
    serde_json::from_str(&text).ok()
}

/// The world's build: the folder its last move went onto (ordos.md 5.2, step 5), kept by the
/// sessions role as a server option, so it outlives this command and the sessions role's own
/// move. A role the world starts outside it (a task) is compared with this build's record: the
/// sessions role's own folder is older when the sessions role was unchanged by a move.
const WORLD_BUILD: &str = "@ordos-build";

/// The folder the world last moved onto, if a move has recorded one.
fn world_build(world: &World) -> Option<String> {
    let options = world
        .option_show(OptionShow {
            scope: OptionScope::Server as i32,
            global: true,
            name: Some(WORLD_BUILD.into()),
            quiet: true,
            ..Default::default()
        })
        .ok()?;
    let found = options
        .options
        .into_iter()
        .find(|o| o.name == WORLD_BUILD)?;
    match found.value?.value? {
        value::Value::Text(folder) if !folder.is_empty() => Some(folder),
        _ => None,
    }
}

/// Records `folder` as the world's build, over a connection of its own (the sessions role may
/// have moved since the move's own connection was made).
fn record_world_build(world: &str, folder: &str) -> Result<(), String> {
    let connection = World::connect(world).map_err(|e| format!("world {world}: {e}"))?;
    connection
        .option_set(OptionSet {
            scope: OptionScope::Server as i32,
            global: true,
            name: WORLD_BUILD.into(),
            value: Some(at_language::Value {
                value: Some(value::Value::Text(folder.into())),
            }),
            ..Default::default()
        })
        .map_err(|e| format!("recording the world's build: {e}"))
}

/// A role's inputs in a record.
fn inputs<'a>(record: Option<&'a Value>, role: &str) -> Option<&'a str> {
    record?["roles"][role]["inputs"].as_str()
}

/// `ordos move`.
pub fn run(args: &[OsString], own: &str) -> i32 {
    let options = match parse(args, ordos_roles::world::own_world) {
        Ok(o) => o,
        Err(why) => {
            eprintln!("ordos move: {why}");
            eprintln!(
                "usage: ordos move [--report json] [--world <name>] [--window front|behind] [<folder>]"
            );
            return 2;
        }
    };
    let Some(new) = record_of(&options.folder, own) else {
        eprintln!(
            "ordos move: {} has no ordos.exe that gives its record: it is no build of ordos",
            options.folder.display()
        );
        return 2;
    };
    let build = new["build"].as_str().unwrap_or("").to_string();
    let world = match World::connect(&options.world) {
        Ok(w) => w,
        Err(e) => {
            eprintln!("ordos move: no world {} is running: {e}", options.world);
            return NO_WORLD;
        }
    };
    let mut lines = match move_world(&world, &options, &new, own) {
        Ok(lines) => lines,
        Err(why) => vec![Line {
            role: "sessions".into(),
            outcome: "failed",
            reason: why,
            version: String::new(),
            ..Default::default()
        }],
    };
    if lines.iter().all(|l| l.outcome != "failed") {
        let folder = options.folder.display().to_string();
        if let Err(why) = record_world_build(&options.world, &folder) {
            lines.push(Line {
                role: "sessions".into(),
                outcome: "failed",
                reason: why,
                version: String::new(),
                ..Default::default()
            });
        }
    }
    ordos_roles::say_raw!("{}", report(&build, &lines, options.json));
    if lines.iter().any(|l| l.outcome == "failed") {
        1
    } else {
        0
    }
}

/// The report: JSON for at-update (`{build, roles: [{role, outcome, reason, version}]}`), or a
/// line a role for a person.
pub fn report(build: &str, lines: &[Line], json: bool) -> String {
    if !json {
        let mut out = format!("ordos move onto {build}\n");
        for l in lines {
            out.push_str(&format!("  {} {}", l.role, l.outcome));
            if !l.version.is_empty() {
                out.push_str(&format!(" ({})", l.version));
            }
            if !l.reason.is_empty() {
                out.push_str(&format!(": {}", l.reason));
            }
            if l.outcome == "failed" && l.exit != 0 {
                out.push_str(&format!(" (exit {})", l.exit));
            }
            match l.restored {
                "running" => out.push_str("; its old build's copy runs again"),
                "failed" => out.push_str("; its old build's copy failed to start again too"),
                _ => {}
            }
            out.push('\n');
            // What its new copy said as it ended, indented under its line.
            for said in l.output.lines().filter(|s| !s.trim().is_empty()) {
                out.push_str(&format!("    | {said}\n"));
            }
        }
        return out;
    }
    let roles: Vec<Value> = lines
        .iter()
        .map(|l| {
            let mut m = serde_json::Map::new();
            m.insert("role".into(), l.role.clone().into());
            m.insert("outcome".into(), l.outcome.into());
            if !l.reason.is_empty() {
                m.insert("reason".into(), l.reason.clone().into());
            }
            if !l.version.is_empty() {
                m.insert("version".into(), l.version.clone().into());
            }
            if l.outcome == "failed" && (l.exit != 0 || !l.output.is_empty()) {
                m.insert("exit".into(), l.exit.into());
                m.insert("output".into(), l.output.clone().into());
            }
            if !l.restored.is_empty() {
                m.insert("restored".into(), l.restored.into());
            }
            Value::Object(m)
        })
        .collect();
    let mut out = serde_json::json!({"build": build, "roles": roles}).to_string();
    out.push('\n');
    out
}

/// What the move did to one running process of a role.
struct Instance {
    role: String,
    pid: u32,
    folder: String,
    outcome: &'static str,
    reason: String,
    exit: i64,
    output: String,
    restored: &'static str,
}

fn outcome_name(outcome: i32) -> &'static str {
    match MoveOutcome::try_from(outcome) {
        Ok(MoveOutcome::MoveMoved) => "moved",
        Ok(MoveOutcome::MoveKept) => "kept",
        Ok(MoveOutcome::MoveFailed) => "failed",
        Ok(MoveOutcome::MovePending) => "pending",
        _ => "unchanged",
    }
}

fn restored_name(restored: i32) -> &'static str {
    match RoleRestored::try_from(restored) {
        Ok(RoleRestored::Running) => "running",
        Ok(RoleRestored::Failed) => "failed",
        _ => "",
    }
}

/// Puts a move's answer on the processes it is about (a role and the pid the move found).
fn apply(answer: &MoveAnswer, instances: &mut [Instance], folder: &str) {
    for rm in &answer.roles {
        for i in instances
            .iter_mut()
            .filter(|i| i.pid == rm.pid && i.role == rm.role)
        {
            i.outcome = outcome_name(rm.outcome);
            i.reason = rm.reason.clone();
            i.exit = rm.exit;
            i.output = rm.output.clone();
            i.restored = restored_name(rm.restored);
            if i.outcome == "moved" {
                i.folder = folder.to_string();
            }
        }
    }
}

/// After the whole answer: a role that moves itself (`message`) may still be pending, since the
/// sessions role's move doesn't wait for it (ORD-46): it moves at its own moment, the new build
/// answers it then, and the report says pending, which isn't moved (kb
/// ordos-move-moved-means-running). Any other role the answer leaves pending failed.
fn settle_pending(instances: &mut [Instance], message: &[String]) {
    for i in instances
        .iter_mut()
        .filter(|i| i.outcome == "pending" && !message.contains(&i.role))
    {
        i.outcome = "failed";
        i.reason = "the move finished without saying how it went".into();
    }
}

/// Whether any role of the answer waits for the sessions role that runs after the move.
fn pending(answer: &MoveAnswer) -> bool {
    answer
        .roles
        .iter()
        .any(|r| r.outcome == MoveOutcome::MovePending as i32)
}

/// The move's conductor a record says its build carries (build/record.rs CONDUCTOR): 0 for a
/// record without one, an older build's, whose move waits on roles that move themselves.
fn conductor(record: Option<&Value>) -> u64 {
    record.and_then(|r| r["conductor"].as_u64()).unwrap_or(0)
}

/// Whether the sessions role, running from `old`'s build, must be handed straight to `new`
/// before the move (ORD-64): its build's move would wait on roles that move themselves with
/// no clock (move parts before ORD-64), and `new`'s doesn't. Moves made by such a server
/// stack up in it, each waiting; the direct hand-over ends them with the old process.
fn hands_straight(old: Option<&Value>, new: &Value) -> bool {
    conductor(old) < 2 && conductor(Some(new)) >= 2
}

/// Hands the world's sessions role, running from `old_folder`'s build, straight to this
/// build's file in `folder` with that build's own command line (`ordos -L <world>
/// upgrade-server <file>`), the hand-over a move ends with, without the move's role handling;
/// answered by the Moved the new build says, or the old one's failure.
fn hand_straight(world: &World, options: &Options, old_folder: &str) -> Result<(), String> {
    let sub = world
        .subscribe(Subscribe {
            events: vec![EventKind::EventMoved as i32],
            ..Default::default()
        })
        .map_err(|e| format!("subscribing to the hand-over: {e}"))?;
    let (tx, rx) = mpsc::channel();
    std::thread::spawn(move || {
        for ev in sub {
            if let Some(event::Event::Moved(m)) = ev.event {
                let _ = tx.send(m.failed);
                return;
            }
        }
        let _ = tx.send("the world's connection ended during its hand-over".into());
    });
    let exe = |dir: &Path| dir.join(format!("ordos{}", std::env::consts::EXE_SUFFIX));
    let new = exe(&options.folder);
    let out = std::process::Command::new(exe(Path::new(old_folder)))
        .arg("-L")
        .arg(&options.world)
        .arg("upgrade-server")
        .arg(&new)
        .stdin(std::process::Stdio::null())
        .output()
        .map_err(|e| format!("running {old_folder}'s ordos.exe upgrade-server: {e}"))?;
    if !out.status.success() {
        return Err(format!(
            "{old_folder}'s ordos.exe upgrade-server {}: {}{}",
            new.display(),
            String::from_utf8_lossy(&out.stdout).trim(),
            String::from_utf8_lossy(&out.stderr).trim()
        ));
    }
    match rx.recv_timeout(SESSIONS_MOVE_LIMIT) {
        Ok(failed) if failed.is_empty() => Ok(()),
        Ok(failed) => Err(failed),
        Err(_) => Err(format!(
            "the new build did not take over within {} s; the old build's hand-over stays asked for",
            SESSIONS_MOVE_LIMIT.as_secs()
        )),
    }
}

fn move_world(
    world: &World,
    options: &Options,
    new: &Value,
    own: &str,
) -> Result<Vec<Line>, String> {
    let folder = options.folder.display().to_string();
    let running = world
        .role_list(RoleList {})
        .map_err(|e| format!("asking the world which roles run: {e}"))?;
    let mut records: HashMap<String, Option<Value>> = HashMap::new();
    // A sessions role from a build whose move waits on roles that move themselves is handed
    // straight to this build first; the move then runs on this build's conductor (ORD-64).
    if let Some(s) = running
        .roles
        .iter()
        .find(|r| r.role == "sessions" && r.folder != folder)
    {
        let old = record_of(Path::new(&s.folder), own);
        if hands_straight(old.as_ref(), new) {
            hand_straight(world, options, &s.folder)?;
            let world = World::connect(&options.world)
                .map_err(|e| format!("reaching the world after its hand-over: {e}"))?;
            let mut lines = move_world(&world, options, new, own)?;
            let version = old
                .as_ref()
                .and_then(|r| r["build"].as_str())
                .unwrap_or("an older build");
            let reason = format!(
                "handed straight from {version} to this build, whose move doesn't wait on roles that move themselves (ORD-64); the move then ran on this build"
            );
            match lines.iter_mut().find(|l| l.role == "sessions") {
                Some(l) if l.outcome != "failed" => {
                    l.outcome = "moved";
                    l.reason = reason;
                }
                Some(_) => {}
                None => lines.insert(
                    0,
                    Line {
                        role: "sessions".into(),
                        outcome: "moved",
                        reason,
                        version: new["build"].as_str().unwrap_or("").into(),
                        ..Default::default()
                    },
                ),
            }
            return Ok(lines);
        }
    }
    let mut instances = Vec::new();
    let mut changed: Vec<String> = Vec::new();
    let mut message: Vec<String> = Vec::new();
    // Of the changed roles, those whose new copy is up once it says so, and once it connects
    // to the world, as the new build's record says (ordos.toml's readiness); any other is up
    // once started.
    let mut told: Vec<String> = Vec::new();
    let mut connected: Vec<String> = Vec::new();
    // Of the changed roles, those the move leaves on their build until they end (`move =
    // "keep"`: a role that only ever runs holding something a person started).
    let mut kept: Vec<String> = Vec::new();
    // The world's build, as its last move recorded it; else the sessions role's folder.
    let mut old_world: Option<Value> =
        world_build(world).and_then(|f| record_of(Path::new(&f), own));
    let recorded = old_world.is_some();
    for r in &running.roles {
        let old = records
            .entry(r.folder.clone())
            .or_insert_with(|| record_of(Path::new(&r.folder), own))
            .clone();
        if r.role == "sessions" && !recorded {
            old_world = old.clone();
        }
        let new_role = &new["roles"][&r.role];
        if new_role.is_null() {
            if inputs(old.as_ref(), &r.role).is_some() {
                instances.push(Instance {
                    role: r.role.clone(),
                    pid: r.pid,
                    folder: r.folder.clone(),
                    outcome: "failed",
                    reason: "the new build has no such role".into(),
                    exit: 0,
                    output: String::new(),
                    restored: "",
                });
            }
            // Otherwise a command, not a role: never touched.
            continue;
        }
        // A person's command is never touched, unless the world starts it (a background or
        // task start) or it declares the move keeps it (a holder running as a role).
        let world_runs = new_role["starts"].as_array().is_some_and(|s| !s.is_empty())
            || new_role["move"] == "keep";
        if new_role["kind"] == "person" && r.role != "sessions" && !world_runs {
            continue;
        }
        let same = inputs(old.as_ref(), &r.role).is_some()
            && inputs(old.as_ref(), &r.role) == new_role["inputs"].as_str();
        if !same && !changed.contains(&r.role) {
            changed.push(r.role.clone());
            match new_role["move"].as_str() {
                Some("message") => message.push(r.role.clone()),
                Some("keep") => kept.push(r.role.clone()),
                _ => {}
            }
            match new_role["readiness"].as_str() {
                Some("told") => told.push(r.role.clone()),
                Some("connected") => connected.push(r.role.clone()),
                _ => {}
            }
        }
        instances.push(Instance {
            role: r.role.clone(),
            pid: r.pid,
            folder: r.folder.clone(),
            outcome: "unchanged",
            reason: String::new(),
            exit: 0,
            output: String::new(),
            restored: "",
        });
    }

    // The sessions role's own move ends with Moved, or Moved saying it failed.
    let sessions_moves = changed.iter().any(|r| r == "sessions");
    let moved_events = if sessions_moves {
        let sub = world
            .subscribe(Subscribe {
                events: vec![EventKind::EventMoved as i32],
                ..Default::default()
            })
            .map_err(|e| format!("subscribing to the move: {e}"))?;
        let (tx, rx) = mpsc::channel();
        std::thread::spawn(move || {
            for ev in sub {
                if let Some(event::Event::Moved(m)) = ev.event {
                    let _ = tx.send(m.failed);
                    return;
                }
            }
            let _ = tx.send("the world's connection ended during its move".into());
        });
        Some(rx)
    } else {
        None
    };

    let mut moved_events = moved_events;
    if !changed.is_empty() || !options.window.is_empty() {
        let answer = world
            .ordos_move(OrdosMove {
                folder: folder.clone(),
                changed: changed.clone(),
                message: message.clone(),
                window: options.window.clone(),
                notice: None,
                told,
                connected,
                kept,
            })
            .map_err(|e| format!("the move: {e}"))?;
        apply(&answer, &mut instances, &folder);
        if pending(&answer) {
            // The new build completes the move and says how its sessions role's own move went:
            // its whole answer replaces the Moved this connection may never see.
            moved_events = None;
            let whole = World::connect(&options.world)
                .map_err(|e| format!("reaching the world after its sessions role moved: {e}"))?
                .ordos_wait_move(OrdosWaitMove {
                    r#move: answer.r#move,
                })
                .map_err(|e| format!("waiting for the move to finish: {e}"))?;
            apply(&whole, &mut instances, &folder);
            settle_pending(&mut instances, &message);
        }
    }

    if let Some(rx) = moved_events {
        let failed = match rx.recv_timeout(SESSIONS_MOVE_LIMIT) {
            Ok(failed) => failed,
            Err(_) => format!(
                "the new build did not take over within {} s",
                SESSIONS_MOVE_LIMIT.as_secs()
            ),
        };
        if let Some(s) = instances.iter_mut().find(|i| i.role == "sessions") {
            if failed.is_empty() {
                s.outcome = "moved";
                s.folder = folder.clone();
            } else if s.outcome != "failed" {
                s.outcome = "failed";
                s.reason = failed;
            }
        }
    }

    let mut lines = lines_by_role(&instances, &mut records, own);
    lines.extend(tasks::restart(new, old_world.as_ref(), &options.world));
    Ok(lines)
}

/// One line per role: failed if any of its processes failed, else moved if any moved, else
/// kept, else unchanged; its version is the build its folder records.
fn lines_by_role(
    instances: &[Instance],
    records: &mut HashMap<String, Option<Value>>,
    own: &str,
) -> Vec<Line> {
    // A role with a copy still moving itself is pending, not moved (ORD-46).
    let rank = |o: &str| match o {
        "failed" => 4,
        "pending" => 3,
        "moved" => 2,
        "kept" => 1,
        _ => 0,
    };
    let mut by_role: BTreeMap<&str, Line> = BTreeMap::new();
    for i in instances {
        let version = records
            .entry(i.folder.clone())
            .or_insert_with(|| record_of(Path::new(&i.folder), own))
            .as_ref()
            .and_then(|r| r["build"].as_str())
            .unwrap_or("")
            .to_string();
        let line = Line {
            role: i.role.clone(),
            outcome: i.outcome,
            reason: i.reason.clone(),
            version,
            exit: i.exit,
            output: i.output.clone(),
            restored: i.restored,
        };
        match by_role.get(i.role.as_str()) {
            Some(have) if rank(have.outcome) >= rank(line.outcome) => {}
            _ => {
                by_role.insert(i.role.as_str(), line);
            }
        }
    }
    // The sessions role first, as the world's own line.
    let mut lines: Vec<Line> = by_role.remove("sessions").into_iter().collect();
    lines.extend(by_role.into_values());
    lines
}

/// Roles a Windows task starts (ordos.toml `[[role.start]] kind = "task"`): at-update has
/// already pointed the task at the new build's folder; a role whose record changed since the
/// world's last build has its running instance ended and the task run again, and must stay up
/// (at-update's handoff.go logic, moved here: ordos.md 5.1). The tasks are the world `at`'s
/// under their own names; another world's (a rehearsal's, a proof's) are registered as
/// `<task>.<world>`, and a task with no such registration is not that world's.
mod tasks {
    use super::Line;
    use serde_json::Value;

    /// The tasks among a record's starts, each `(role, task name)`.
    pub fn tasks_of(record: &Value) -> Vec<(String, String)> {
        let mut out = Vec::new();
        if let Some(roles) = record["roles"].as_object() {
            for (role, r) in roles {
                for start in r["starts"].as_array().into_iter().flatten() {
                    if let Some(task) = start.as_str().and_then(|s| s.strip_prefix("task:")) {
                        out.push((role.clone(), task.to_string()));
                    }
                }
            }
        }
        out
    }

    /// The name a world's task is registered under.
    pub fn task_name(task: &str, world: &str) -> String {
        if world == "at" {
            task.to_string()
        } else {
            format!("{task}.{world}")
        }
    }

    pub fn restart(new: &Value, old: Option<&Value>, world: &str) -> Vec<Line> {
        let build = new["build"].as_str().unwrap_or("").to_string();
        tasks_of(new)
            .into_iter()
            .filter_map(|(role, task)| {
                let task = task_name(&task, world);
                (world == "at" || registered(&task)).then_some((role, task))
            })
            .map(|(role, task)| {
                let now = new["roles"][&role]["inputs"].as_str();
                let before = old.and_then(|o| o["roles"][&role]["inputs"].as_str());
                if before.is_some() && before == now {
                    return Line {
                        role,
                        outcome: "unchanged",
                        reason: String::new(),
                        version: old.and_then(|o| o["build"].as_str()).unwrap_or("").into(),
                        ..Default::default()
                    };
                }
                match run_again(&task) {
                    Ok(()) => Line {
                        role,
                        outcome: "moved",
                        reason: String::new(),
                        version: build.clone(),
                        ..Default::default()
                    },
                    Err(why) => Line {
                        role,
                        outcome: "failed",
                        reason: why,
                        version: String::new(),
                        ..Default::default()
                    },
                }
            })
            .collect()
    }

    #[cfg(windows)]
    fn schtasks(args: &[&str]) -> Result<String, String> {
        let out = std::process::Command::new("schtasks")
            .args(args)
            .output()
            .map_err(|e| format!("schtasks: {e}"))?;
        let text = String::from_utf8_lossy(&out.stdout).into_owned();
        if out.status.success() {
            Ok(text)
        } else {
            Err(String::from_utf8_lossy(&out.stderr).trim().to_string())
        }
    }

    /// Whether the task is registered on this PC.
    #[cfg(windows)]
    fn registered(task: &str) -> bool {
        schtasks(&["/query", "/tn", task]).is_ok()
    }

    #[cfg(not(windows))]
    fn registered(_task: &str) -> bool {
        false
    }

    /// End the task's running instance, run it again, and check it is still running a few
    /// seconds later.
    #[cfg(windows)]
    fn run_again(task: &str) -> Result<(), String> {
        schtasks(&["/query", "/tn", task]).map_err(|e| format!("task {task}: {e}"))?;
        let _ = schtasks(&["/end", "/tn", task]);
        schtasks(&["/run", "/tn", task]).map_err(|e| format!("running task {task}: {e}"))?;
        std::thread::sleep(std::time::Duration::from_secs(5));
        let status = schtasks(&["/query", "/tn", task, "/fo", "csv", "/nh"])?;
        if status.contains("\"Running\"") {
            Ok(())
        } else {
            Err(format!("task {task} did not stay up: {}", status.trim()))
        }
    }

    /// Tasks are Windows': elsewhere the world's own start (KDE autostart, a LaunchAgent)
    /// starts nothing a move restarts.
    #[cfg(not(windows))]
    fn run_again(task: &str) -> Result<(), String> {
        Err(format!("task {task}: tasks are Windows-only"))
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn line(role: &str, outcome: &'static str, reason: &str, version: &str) -> Line {
        Line {
            role: role.into(),
            outcome,
            reason: reason.into(),
            version: version.into(),
            ..Default::default()
        }
    }

    /// The JSON is the shape at-update's world.ParseReport reads strictly.
    #[test]
    fn the_json_report_is_at_updates_shape() {
        let out = report(
            "v0.1.2",
            &[
                line("sessions", "moved", "", "v0.1.2"),
                line("tuner", "failed", "it would not start", ""),
            ],
            true,
        );
        let got: Value = serde_json::from_str(&out).unwrap();
        let want: Value = serde_json::json!({"build": "v0.1.2", "roles": [
            {"role": "sessions", "outcome": "moved", "version": "v0.1.2"},
            {"role": "tuner", "outcome": "failed", "reason": "it would not start"},
        ]});
        assert_eq!(got, want);
        assert!(
            out.ends_with(
                "}
"
            ) && out.lines().count() == 1,
            "{out}"
        );
    }

    /// A role whose new copy ended at start carries its exit and output: in the JSON, and
    /// under its line for a person (kb ordos-move-moved-means-running).
    #[test]
    fn a_failed_new_copy_reports_its_exit_and_output() {
        let mut failed = line("tuner", "failed", "its new copy exited with status 3", "");
        failed.exit = 3;
        failed.output = "no audio device".into();
        let lines = [line("sessions", "unchanged", "", "v0.1.1"), failed];
        let got: Value = serde_json::from_str(&report("v0.1.2", &lines, true)).unwrap();
        assert_eq!(got["roles"][1]["exit"], 3);
        assert_eq!(got["roles"][1]["output"], "no audio device");
        assert!(
            got["roles"][0].get("exit").is_none(),
            "only a failed role has one"
        );
        let person = report("v0.1.2", &lines, false);
        assert!(person.contains("tuner failed: its new copy exited with status 3 (exit 3)"));
        assert!(person.contains("    | no audio device"), "{person}");
    }

    /// A move in which the sessions role moves too: the first answer leaves it and the window
    /// pending, and the new build's whole answer (OrdosWaitMove) settles them; a failed role's old
    /// copy running again is in the report.
    #[test]
    fn a_pending_answer_is_settled_by_the_whole_answer() {
        let i = |role: &str, pid| Instance {
            role: role.into(),
            pid,
            folder: "o".into(),
            outcome: "unchanged",
            reason: String::new(),
            exit: 0,
            output: String::new(),
            restored: "",
        };
        let rm = |role: &str, pid, outcome: MoveOutcome| at_language::RoleMove {
            role: role.into(),
            pid,
            outcome: outcome as i32,
            ..Default::default()
        };
        let mut instances = vec![i("sessions", 1), i("window", 2), i("tuner", 3)];
        let first = MoveAnswer {
            roles: vec![
                rm("sessions", 1, MoveOutcome::MovePending),
                rm("window", 2, MoveOutcome::MovePending),
                rm("tuner", 3, MoveOutcome::MoveMoved),
            ],
            build: String::new(),
            r#move: 7,
        };
        apply(&first, &mut instances, "n");
        assert!(pending(&first));
        let mut failed = rm("window", 2, MoveOutcome::MoveFailed);
        failed.restored = RoleRestored::Running as i32;
        let whole = MoveAnswer {
            roles: vec![rm("sessions", 1, MoveOutcome::MoveMoved), failed],
            build: "n".into(),
            r#move: 7,
        };
        assert!(!pending(&whole));
        apply(&whole, &mut instances, "n");
        let got: Vec<(&str, &str, &str)> = instances
            .iter()
            .map(|i| (i.role.as_str(), i.outcome, i.restored))
            .collect();
        assert_eq!(
            got,
            vec![
                ("sessions", "moved", ""),
                ("window", "failed", "running"),
                ("tuner", "moved", "")
            ]
        );
        let mut line = line("window", "failed", "it ended at start", "");
        line.restored = "running";
        let json: Value = serde_json::from_str(&report("v1", &[line.clone()], true)).unwrap();
        assert_eq!(json["roles"][0]["restored"], "running");
        assert!(report("v1", &[line], false).contains("its old build's copy runs again"));
    }

    /// The sessions role's move doesn't wait for a role that moves itself (ORD-46): the whole
    /// answer may leave such a role pending, and the report says pending, its line too when
    /// another copy of the role moved; a role the move restarts itself, left pending, failed.
    #[test]
    fn a_role_that_moves_itself_stays_pending_after_the_whole_answer() {
        let i = |role: &str, pid| Instance {
            role: role.into(),
            pid,
            folder: "o".into(),
            outcome: "pending",
            reason: "told Moving".into(),
            exit: 0,
            output: String::new(),
            restored: "",
        };
        let mut instances = vec![
            i("tuimail", 1),
            i("at-claude", 2),
            i("at-claude", 3),
            i("feed", 4),
        ];
        instances[2].outcome = "moved";
        settle_pending(&mut instances, &["tuimail".into(), "at-claude".into()]);
        let got: Vec<(&str, &str)> = instances
            .iter()
            .map(|i| (i.role.as_str(), i.outcome))
            .collect();
        assert_eq!(
            got,
            vec![
                ("tuimail", "pending"),
                ("at-claude", "pending"),
                ("at-claude", "moved"),
                ("feed", "failed")
            ]
        );
        let lines = lines_by_role(&instances, &mut HashMap::new(), "{}");
        let of = |role: &str| lines.iter().find(|l| l.role == role).unwrap().outcome;
        assert_eq!(
            of("at-claude"),
            "pending",
            "a role with a copy still moving isn't moved"
        );
        assert_eq!(of("tuimail"), "pending");
        assert_eq!(of("feed"), "failed");
    }

    /// A sessions role from a build whose record names no conductor (before ORD-64, whose move
    /// waits on roles that move themselves) is handed straight to a build whose does; never
    /// one already on such a conductor, nor to a build without one.
    #[test]
    fn an_old_conductor_is_handed_straight_to_the_new_build() {
        let old = serde_json::json!({"schema": 1, "build": "v0.1.7", "roles": {}});
        let new = serde_json::json!({"schema": 1, "conductor": 2, "build": "v0.1.14", "roles": {}});
        assert!(hands_straight(Some(&old), &new));
        assert!(hands_straight(None, &new), "a folder with no record");
        assert!(!hands_straight(Some(&new), &new));
        assert!(!hands_straight(Some(&old), &old));
    }

    #[test]
    fn a_role_is_failed_if_any_of_its_processes_failed() {
        let i = |pid, outcome, folder: &str| Instance {
            role: "kb".into(),
            pid,
            folder: folder.into(),
            outcome,
            reason: String::new(),
            exit: 0,
            output: String::new(),
            restored: "",
        };
        let mut records = HashMap::new();
        let lines = lines_by_role(
            &[
                i(1, "moved", "n"),
                i(2, "failed", "o"),
                i(3, "unchanged", "o"),
            ],
            &mut records,
            "{}",
        );
        assert_eq!(lines.len(), 1);
        assert_eq!(lines[0].outcome, "failed");
    }

    #[test]
    fn task_roles_come_from_the_records_starts() {
        let record: Value = serde_json::from_str(
            r#"{"build":"v1","roles":{"at-claude":{"starts":["task:at-claude-agent"],"inputs":"a"},"kb":{"starts":[],"inputs":"b"}}}"#,
        )
        .unwrap();
        assert_eq!(
            tasks::tasks_of(&record),
            vec![("at-claude".to_string(), "at-claude-agent".to_string())]
        );
        // Unchanged since the world's last build: the task is left running.
        let lines = tasks::restart(&record, Some(&record), "at");
        assert_eq!(lines, vec![line("at-claude", "unchanged", "", "v1")]);
        // Another world's tasks carry its name, and one never registered for it isn't its.
        assert_eq!(
            tasks::task_name("at-claude-agent", "rehearse-1"),
            "at-claude-agent.rehearse-1"
        );
        assert_eq!(tasks::task_name("at-claude-agent", "at"), "at-claude-agent");
        let changed: Value = serde_json::from_str(
            r#"{"build":"v2","roles":{"at-claude":{"starts":["task:ordos-no-such-task"],"inputs":"c"}}}"#,
        )
        .unwrap();
        assert!(tasks::restart(&changed, Some(&record), "rehearse-1").is_empty());
    }

    #[test]
    fn options_default_to_his_world_and_this_build() {
        let his = || Ok("at".to_string());
        let o = parse(&["--report".into(), "json".into()], his).unwrap();
        assert!(o.json);
        assert_eq!(o.world, "at");
        let o = parse(&["--world".into(), "t1".into(), "D:/x".into()], his).unwrap();
        assert_eq!((o.world.as_str(), o.folder), ("t1", PathBuf::from("D:/x")));
        assert!(parse(&["--report".into(), "yaml".into()], his).is_err());
        let o = parse(&["--window".into(), "behind".into()], his).unwrap();
        assert_eq!(o.window, "behind");
        assert!(parse(&["--window".into(), "left".into()], his).is_err());
    }
}
