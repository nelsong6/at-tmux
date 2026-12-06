//! The move's proof against the live C release (R5): a stand-in new build. Staged as
//! `<folder>/ordos.exe`, it is what `ordos move <folder>` reaches:
//!
//! - `ordos.exe version --record` gives a record whose sessions role differs from every real
//!   build's, so `ordos move` names the sessions role changed and sends a typed OrdosMove;
//! - the old build's conductor then starts it as the new build (`-D -S <world>` with
//!   TMUX_UPGRADE): it takes the two pipes, reads the whole stream with the Rust conductor
//!   (frame, parts, the move's own part and its carried answer), writes what it read beside
//!   itself (`state.bin`, `read.txt`), and answers why it doesn't take over, so the old build
//!   carries on, as it must when a new build can't.

use ordos_move::{conductor, world};
use ordos_platform::handover;
use std::fmt::Write as _;

fn main() {
    let args: Vec<String> = std::env::args().collect();
    if args.get(1).map(String::as_str) == Some("version") {
        println!(
            "{}",
            r#"{"build":"r5-move-proof","roles":{"sessions":{"inputs":"r5-move-proof","kind":"sessions"}}}"#
        );
        return;
    }
    let here = std::env::current_exe().unwrap();
    let here = here.parent().unwrap();
    let Some((mut state, mut ack)) = handover::take_pipes() else {
        eprintln!("move-proof: no TMUX_UPGRADE");
        std::process::exit(1);
    };
    let Some(data) = handover::read_state(&mut state) else {
        handover::answer(&mut ack, "r5 move-proof: can't read the state");
        std::process::exit(1);
    };
    let _ = std::fs::write(here.join("state.bin"), &data);
    let mut out = format!("args {:?}\nstate {} bytes\n", &args[1..], data.len());
    let line = match read(&data, &mut out) {
        Ok(summary) => format!("r5 move-proof read {summary}; not taking over"),
        Err(why) => format!("r5 move-proof: {why}"),
    };
    out.push_str(&format!("answer {line}\n"));
    let _ = std::fs::write(here.join("read.txt"), &out);
    handover::answer(&mut ack, &line);
    // R5_ANSWER_WAIT=<ms>: stay that long after answering, as a new build that goes on
    // living would, so the old build reads the line before it sees this process end.
    if let Some(ms) = std::env::var("R5_ANSWER_WAIT").ok().and_then(|v| v.parse().ok()) {
        std::thread::sleep(std::time::Duration::from_millis(ms));
    }
    std::process::exit(1);
}

fn read(data: &[u8], out: &mut String) -> Result<String, String> {
    let mut frame = conductor::read_frame(data)?;
    let _ = writeln!(
        out,
        "frame old={} version={} protocol={}",
        frame.old, frame.version, frame.protocol
    );
    if frame.old {
        return Ok(format!("a tmux stream version {}", frame.version));
    }
    let parts = conductor::read_parts(&mut frame.body)?;
    let mut names = Vec::new();
    for p in &parts {
        let _ = writeln!(out, "part {} version {} {} bytes", p.name, p.version, p.data.len());
        names.push(format!("{} v{}", p.name, p.version));
        if p.name == "move" {
            let mut w = world::World::default();
            let mut r = ordos_sessions::restore::handover::Reader::new(p.data);
            ordos_move::part::read(&mut r, &mut w, p.version)?;
            let _ = writeln!(out, "move id {:?}", w.carried_id);
            let _ = writeln!(out, "move window {:?}", w.carried_window);
            let _ = writeln!(out, "move pendings {:?}", w.carried_pendings);
            match w.carried_answer.as_deref() {
                None => {
                    let _ = writeln!(out, "move answer none");
                }
                Some(text) => {
                    let (id, m) = world::parse_answer(text);
                    let m = m.ok_or("the carried answer doesn't decode")?;
                    let _ = writeln!(out, "move answer {id}: {m:?}");
                    if world::answer_text(&m) != text {
                        return Err("the carried answer reads back other than the C wrote it".into());
                    }
                    let _ = writeln!(out, "move answer re-encodes byte for byte");
                }
            }
        }
    }
    if frame.body.left() != 0 {
        return Err(format!("{} bytes after the parts", frame.body.left()));
    }
    Ok(format!("{} parts ({})", parts.len(), names.join(", ")))
}
