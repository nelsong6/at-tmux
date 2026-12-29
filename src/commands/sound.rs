//! sound: play (cmd-play-sound.c). A sound is played from the server without waiting for it,
//! and each call is recorded in the world's log, played or not, so whether a sound played can
//! be read back (TMUX-168).
//!
//! The agent sounds' mute is the server user option `@agent-sounds-muted` (the integrator's
//! ruling for E1's toggle-agent-sounds): while it is set, every sound is held back however it
//! is asked for. It replaces the C's switch, an alias of play-sound to `sound play -s muted`
//! whose existence was the state. The toggle itself is E1's compiled handler, which sets and
//! unsets the option; this module only reads it.

use super::outside::{self, Run};
use crate::command::{CmdResult, CommandEntry, TargetKind};
use crate::ids::TabId;
use crate::options::Place;
use crate::Core;
use at_language::request::Request;

/// The server user option that holds every sound back while it is set.
pub const MUTED_OPTION: &str = "@agent-sounds-muted";

/// What the sound player keeps between calls (cmd_play_sound_job): the player a sound runs
/// in on Linux, ended when the next starts.
#[derive(Default)]
pub struct State {
    pub job: Option<u32>,
}

/// Whether agent sounds are muted: the server option is set.
pub fn muted(core: &Core) -> bool {
    core.global_options.get_only(MUTED_OPTION).is_some()
}

/// cmd_play_sound_record: a sound played, or why not, with the tab it was for, at info.
fn record(core: &Core, tab: Option<TabId>, path: &str, why: Option<&str>) {
    let id = tab.map(|t| t.to_string());
    let name = tab.and_then(|t| core.tabs.get(&t)).map(|t| t.name.clone());
    let mut fields = vec![
        ("path", Some(path)),
        ("window", id.as_deref()),
        ("window_name", name.as_deref()),
    ];
    match why {
        None => outside::log_event("sound played", &fields),
        Some(why) => {
            fields.push(("why", Some(why)));
            outside::log_event("sound not played", &fields);
        }
    }
}

/// What playing does: hold back (and why), or play.
#[derive(Debug, PartialEq, Eq)]
pub enum Decision {
    Hold(String),
    Play,
}

/// Whether a sound plays, before the file is looked at: -s's reason, the mute, a tab being
/// looked at.
pub fn decide(
    core: &Core,
    run: &dyn Run,
    reason: Option<&str>,
    tab: Option<TabId>,
    seen: impl Fn(TabId) -> bool,
) -> Decision {
    if let Some(reason) = reason {
        return Decision::Hold(outside::expand(core, run, reason));
    }
    if muted(core) {
        return Decision::Hold("muted".to_string());
    }
    // A sound for a tab being looked at has nothing to tell.
    if tab.is_some_and(seen) {
        return Decision::Hold("the window is being looked at".to_string());
    }
    Decision::Play
}

/// cmd_play_sound_exec.
pub fn play(core: &mut Core, run: &mut dyn Run, r: &at_language::SoundPlay) -> CmdResult {
    let path = r.sound.as_str();
    let tab = if r.target.is_some() {
        run.target().tab
    } else {
        None
    };

    if let Decision::Hold(why) = decide(core, run, r.reason.as_deref(), tab, |t| {
        outside::tab_seen(core, t)
    }) {
        record(core, tab, path, Some(&why));
        return CmdResult::Normal;
    }

    if std::fs::File::open(path).is_err() {
        run.error(&format!("can't read {path}"));
        return CmdResult::Error;
    }
    match start(core, path) {
        Ok(()) => {
            record(core, tab, path, None);
            CmdResult::Normal
        }
        Err(cause) => {
            run.error(&cause);
            CmdResult::Error
        }
    }
}

/// Plays the file without waiting: Windows' PlaySound.
#[cfg(windows)]
fn start(core: &mut Core, path: &str) -> Result<(), String> {
    if outside::play_sound_file(path) {
        Ok(())
    } else {
        Err(format!("can't play {path}"))
    }
}

/// Plays the file without waiting: the first player found on the global PATH, as a job; one
/// still playing is ended first.
#[cfg(not(windows))]
fn start(core: &mut Core, path: &str) -> Result<(), String> {
    let path_var = core
        .environment
        .find("PATH")
        .and_then(|e| e.value.clone())
        .unwrap_or_else(|| DEFAULT_PATH.to_string());
    let Some(player) = find_player(&path_var, |p| is_executable(p)) else {
        return Err(format!("no sound player found to play {path}"));
    };
    if let Some(job) = core.commands.sound.job.take() {
        outside::free_job(core, job);
    }
    match outside::start_job(core, &[player.to_string(), path.to_string()]) {
        Some(job) => {
            core.commands.sound.job = Some(job);
            Ok(())
        }
        None => Err(format!("can't start {player}")),
    }
}

/// The players tried, in order (cmd_play_sound_players).
#[cfg(target_os = "macos")]
pub const PLAYERS: &[&str] = &["afplay"];
#[cfg(not(target_os = "macos"))]
pub const PLAYERS: &[&str] = &["pw-play", "paplay", "aplay"];

/// _PATH_DEFPATH.
pub const DEFAULT_PATH: &str = "/usr/bin:/bin";

/// cmd_play_sound_find_player: the first player found in a PATH.
pub fn find_player(path: &str, executable: impl Fn(&str) -> bool) -> Option<&'static str> {
    PLAYERS.iter().copied().find(|player| {
        path.split(':')
            .filter(|dir| !dir.is_empty())
            .any(|dir| executable(&format!("{dir}/{player}")))
    })
}

#[cfg(unix)]
fn is_executable(path: &str) -> bool {
    use std::os::unix::fs::PermissionsExt;
    std::fs::metadata(path).is_ok_and(|m| m.is_file() && m.permissions().mode() & 0o111 != 0)
}

#[cfg(not(unix))]
fn is_executable(path: &str) -> bool {
    std::path::Path::new(path).is_file()
}

/// A player that ended is forgotten (cmd_play_sound_complete).
pub fn job_ended(core: &mut Core, job: u32) {
    if core.commands.sound.job == Some(job) {
        core.commands.sound.job = None;
    }
}

fn exec(core: &mut Core, item: &mut crate::command::queue::Item) -> CmdResult {
    let Some(Request::SoundPlay(r)) = outside::request(item).cloned() else {
        return CmdResult::Error;
    };
    if outside::resolve_target(core, item, r.target.as_ref(), TargetKind::Pane).is_err() {
        return CmdResult::Error;
    }
    play(core, item, &r)
}

pub static PLAY: CommandEntry = CommandEntry {
    piece: "sessions",
    noun: "sound",
    verb: "play",
    old_name: Some("play-sound"),
    alias: None,
    usage: "[-s reason] [-t target-pane] path",
    target: TargetKind::Pane,
    flags: outside::AFTER_HOOK,
    exec,
};

pub fn register(registry: &mut crate::registry::Registry) -> Result<(), String> {
    registry.command("sessions", &PLAY)
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::commands::outside::testing::{core, Collect};

    #[test]
    fn the_mute_holds_a_sound_back_and_unsetting_it_lets_it_through() {
        let mut core = core();
        let run = Collect::default();
        assert_eq!(decide(&core, &run, None, None, |_| false), Decision::Play);
        crate::options::set_string(&mut core, Place::Server, MUTED_OPTION, false, "1");
        assert_eq!(
            decide(&core, &run, None, None, |_| false),
            Decision::Hold("muted".into())
        );
        crate::options::remove_or_default(&mut core, Place::Server, MUTED_OPTION, None).unwrap();
        assert_eq!(decide(&core, &run, None, None, |_| false), Decision::Play);
    }

    #[test]
    fn a_tab_being_looked_at_holds_its_sound() {
        let core = core();
        let run = Collect::default();
        assert_eq!(
            decide(&core, &run, None, Some(TabId(1)), |_| true),
            Decision::Hold("the window is being looked at".into())
        );
        assert_eq!(
            decide(&core, &run, None, None, |_| true),
            Decision::Play,
            "no -t, no tab"
        );
    }

    #[cfg(not(target_os = "macos"))]
    #[test]
    fn the_first_player_on_the_path_plays() {
        let have = |p: &str| p == "/b/paplay" || p == "/c/aplay";
        assert_eq!(find_player("/a::/b:/c", have), Some("paplay"));
        assert_eq!(find_player("/a", have), None);
    }
}
