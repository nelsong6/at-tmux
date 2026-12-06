//! A tool of the live release for the move's proof (ORD-45): connects to a world over the
//! language as v0.1.7's tools do and holds a ChannelWait; says when it is answered.
//! v5-proof-tool <world> <channel> <log>
use std::io::Write;

fn say(log: &str, line: &str) {
    if let Ok(mut f) = std::fs::OpenOptions::new().create(true).append(true).open(log) {
        let _ = writeln!(f, "{} {line}", std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).unwrap().as_millis());
    }
}

fn main() {
    let a: Vec<String> = std::env::args().collect();
    let (world, channel, log) = (&a[1], &a[2], &a[3]);
    let w = match at_language::World::connect(world) {
        Ok(w) => w,
        Err(e) => {
            say(log, &format!("connect failed: {e}"));
            std::process::exit(2);
        }
    };
    say(log, &format!("connected; waiting on {channel}, pid {}", std::process::id()));
    match w.channel_wait(at_language::ChannelWait { channel: channel.clone() }) {
        Ok(()) => {
            say(log, "answered");
            std::process::exit(0);
        }
        Err(e) => {
            say(log, &format!("wait failed: {e}"));
            std::process::exit(1);
        }
    }
}
