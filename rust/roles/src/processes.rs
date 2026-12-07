//! `ordos processes`: what each role and pane of a world runs and uses (kb
//! ordos-records-processes-per-role). Every process of the world shows as ordos.exe in Task
//! Manager; this is where a person sees which role it is, what each role and pane is using, and
//! what ran under one, a console that flashed and ended included. The sessions role keeps the
//! record (its jobs' accounting and process lists); this reads it with `role usage` and
//! `role processes`.
//!
//! - `ordos processes`: one line a role or pane: its CPU time, memory now and at its peak, and
//!   how many processes it runs now and has ever run, the busiest first.
//! - `ordos processes <role>` (`-p <pid>`, `-t <pane>`): every process recorded under it, the
//!   newest first: how long ago it started (and ended, with its exit), its pid and parent, and
//!   what it ran. `--running` leaves out the ended ones.
//!
//! `--world <name>` reads another world than the one this runs in (`at`, or the replicant a
//! `replicant run` started it in: own_world).

use std::ffi::OsString;
use std::time::{SystemTime, UNIX_EPOCH};

use at_language::{ProcessRecord, RoleProcesses, RoleUsage, Usage, World};

const USAGE: &str =
    "usage: ordos processes [--world <name>] [<role> | -p <pid> | -t <pane>] [--running]";

#[derive(Debug, Default, PartialEq)]
struct Options {
    world: String,
    role: String,
    pid: Option<u32>,
    pane: Option<u32>,
    running: bool,
}

impl Options {
    fn one(&self) -> bool {
        !self.role.is_empty() || self.pid.is_some() || self.pane.is_some()
    }
}

fn parse(args: &[OsString]) -> Result<Options, String> {
    let mut o = Options::default();
    let mut it = args.iter().map(|a| a.to_string_lossy().into_owned());
    let number = |flag: &str, v: Option<String>| -> Result<u32, String> {
        let v = v.ok_or(format!("{flag} takes a number"))?;
        v.trim_start_matches('%')
            .parse()
            .map_err(|_| format!("{flag} takes a number, not {v}"))
    };
    while let Some(arg) = it.next() {
        match arg.as_str() {
            "--world" => o.world = it.next().ok_or("--world takes the world's name")?,
            "-p" => o.pid = Some(number("-p", it.next())?),
            "-t" => o.pane = Some(number("-t", it.next())?),
            "--running" => o.running = true,
            a if a.starts_with('-') => return Err(format!("unknown option {a}")),
            a if o.role.is_empty() => o.role = a.to_string(),
            a => return Err(format!("one role at a time, not {a} as well")),
        }
    }
    Ok(o)
}

/// `ordos processes`.
pub fn run(args: &[OsString]) -> i32 {
    let mut o = match parse(args) {
        Ok(o) => o,
        Err(why) => {
            eprintln!("ordos processes: {why}");
            eprintln!("{USAGE}");
            return 2;
        }
    };
    if o.world.is_empty() {
        o.world = match crate::world::own_world() {
            Ok(world) => world,
            Err(why) => {
                eprintln!("ordos processes: {why}");
                return 1;
            }
        };
    }
    let world = match World::connect(&o.world) {
        Ok(w) => w,
        Err(e) => {
            eprintln!("ordos processes: no world {} is running: {e}", o.world);
            return 3;
        }
    };
    let now = now_ms();
    let text = if o.one() {
        match world.role_processes(RoleProcesses {
            pid: o.pid,
            pane: o.pane,
            role: o.role.clone(),
            running: o.running,
        }) {
            Ok(answer) => records(&answer.processes, now),
            Err(e) => {
                eprintln!("ordos processes: {e}");
                return 1;
            }
        }
    } else {
        match world.role_usage(RoleUsage {}) {
            Ok(answer) => usages(&answer.usages),
            Err(e) => {
                eprintln!("ordos processes: {e}");
                return 1;
            }
        }
    };
    say_raw!("{text}");
    0
}

fn now_ms() -> i64 {
    SystemTime::now()
        .duration_since(UNIX_EPOCH)
        .map(|d| d.as_millis() as i64)
        .unwrap_or(0)
}

/// What holds a process or a use: its role, its pane, or both (`tuimail %3`, `%5` for a
/// pane's shell, which is no role).
fn holder(role: &str, pane: Option<u32>) -> String {
    match (role.is_empty(), pane) {
        (false, Some(p)) => format!("{role} %{p}"),
        (false, None) => role.to_string(),
        (true, Some(p)) => format!("%{p}"),
        (true, None) => "(the world)".to_string(),
    }
}

fn megabytes(bytes: u64) -> String {
    format!("{:.1} MB", bytes as f64 / (1024.0 * 1024.0))
}

fn cpu(ms: i64) -> String {
    if ms < 60_000 {
        format!("{:.1} s", ms as f64 / 1000.0)
    } else {
        format!("{} min {} s", ms / 60_000, (ms % 60_000) / 1000)
    }
}

/// How long ago, in plain words.
fn ago(then_ms: i64, now_ms: i64) -> String {
    let s = ((now_ms - then_ms).max(0)) / 1000;
    match s {
        0..=59 => format!("{s} s ago"),
        60..=3599 => format!("{} min ago", s / 60),
        3600..=86_399 => format!("{} h {} min ago", s / 3600, (s % 3600) / 60),
        _ => format!("{} days ago", s / 86_400),
    }
}

/// One line a role or pane, the busiest (most CPU) first.
fn usages(list: &[Usage]) -> String {
    let mut list: Vec<&Usage> = list.iter().collect();
    list.sort_by_key(|u| std::cmp::Reverse(u.cpu_ms));
    let rows: Vec<[String; 6]> = list
        .iter()
        .map(|u| {
            [
                holder(&u.role, u.pane),
                u.pid.to_string(),
                cpu(u.cpu_ms),
                megabytes(u.memory),
                megabytes(u.peak_memory),
                format!("{} of {}", u.running, u.started),
            ]
        })
        .collect();
    table(["role", "pid", "cpu", "memory", "peak", "processes"], &rows)
}

/// Every process recorded, the newest first.
fn records(list: &[ProcessRecord], now: i64) -> String {
    if list.is_empty() {
        return "no process recorded\n".to_string();
    }
    let mut list: Vec<&ProcessRecord> = list.iter().collect();
    list.sort_by_key(|p| std::cmp::Reverse(p.started));
    let rows: Vec<[String; 6]> = list
        .iter()
        .map(|p| {
            let state = if p.ended == 0 {
                "running".to_string()
            } else {
                match p.exit {
                    Some(code) => format!("ended {} (exit {code})", ago(p.ended, now)),
                    None => format!("ended {}", ago(p.ended, now)),
                }
            };
            [
                holder(&p.role, p.pane),
                p.pid.to_string(),
                p.parent.to_string(),
                format!("started {}", ago(p.started, now)),
                state,
                if p.command_line.is_empty() {
                    p.image.clone()
                } else {
                    p.command_line.clone()
                },
            ]
        })
        .collect();
    table(["role", "pid", "parent", "when", "now", "ran"], &rows)
}

/// Columns padded to their widest cell; the last column runs to the line's end.
fn table<const N: usize>(head: [&str; N], rows: &[[String; N]]) -> String {
    let mut width = head.map(str::len);
    for row in rows {
        for (i, cell) in row.iter().enumerate() {
            width[i] = width[i].max(cell.chars().count());
        }
    }
    let line = |cells: Vec<&str>| {
        let mut out = String::new();
        for (i, cell) in cells.iter().enumerate() {
            if i + 1 == N {
                out.push_str(cell);
            } else {
                out.push_str(&format!("{cell:<w$}  ", w = width[i]));
            }
        }
        out.trim_end().to_string() + "\n"
    };
    let mut out = line(head.to_vec());
    for row in rows {
        out.push_str(&line(row.iter().map(String::as_str).collect()));
    }
    out
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn the_options_name_one_holder_or_none() {
        let args = |a: &[&str]| a.iter().map(OsString::from).collect::<Vec<_>>();
        assert!(!parse(&args(&[])).unwrap().one());
        let o = parse(&args(&["tuimail", "--running", "--world", "w"])).unwrap();
        assert_eq!(
            (o.role.as_str(), o.running, o.world.as_str()),
            ("tuimail", true, "w")
        );
        assert_eq!(parse(&args(&["-t", "%3"])).unwrap().pane, Some(3));
        assert_eq!(parse(&args(&["-p", "42"])).unwrap().pid, Some(42));
        assert!(parse(&args(&["a", "b"])).is_err());
        assert!(parse(&args(&["-p", "x"])).is_err());
    }

    #[test]
    fn usage_lines_put_the_busiest_role_first() {
        let u = |role: &str, pane, cpu_ms, memory| Usage {
            role: role.into(),
            pane,
            cpu_ms,
            memory,
            ..Default::default()
        };
        let out = usages(&[
            u("", Some(4), 1_000, 1 << 20),
            u("tuimail", Some(3), 75_500, 3 << 20),
        ]);
        let lines: Vec<&str> = out.lines().collect();
        assert!(lines[0].starts_with("role"), "{out}");
        assert!(
            lines[1].starts_with("tuimail %3") && lines[1].contains("1 min 15 s"),
            "{out}"
        );
        assert!(lines[1].contains("3.0 MB"), "{out}");
        assert!(lines[2].starts_with("%4 "), "{out}");
    }

    #[test]
    fn a_process_that_ended_says_when_and_how() {
        let now = 10_000_000;
        let p = ProcessRecord {
            pid: 7,
            parent: 3,
            command_line: "gh api user".into(),
            started: now - 125_000,
            ended: now - 5_000,
            exit: Some(1),
            role: "at-claude".into(),
            ..Default::default()
        };
        let out = records(&[p], now);
        assert!(out.contains("started 2 min ago"), "{out}");
        assert!(out.contains("ended 5 s ago (exit 1)"), "{out}");
        assert!(out.trim_end().ends_with("gh api user"), "{out}");
        assert_eq!(records(&[], now), "no process recorded\n");
    }
}
