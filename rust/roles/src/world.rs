//! The command role's shared pieces, from ordos's launcher (kb world-root-holds-no-code): the
//! ordos a command acts on when it names none, and printing a command's answer.

/// The world a person's own window shows.
pub const HOME_WORLD: &str = "at";

/// The ordos a command acts on when it names none (`move`, `version`, `processes`): the one
/// it runs in, which the environment names (`ORDOS`, which every ordos gives what it starts),
/// else `at`. So a command run inside a replicant (`replicant run t1 move <folder>`, which
/// runs there as a role) acts on the replicant and never on your ordos (kb ordos-replicant);
/// one whose environment names an ordos that isn't listening is refused rather than turned
/// onto `at`.
pub fn own_world() -> Result<String, String> {
    let ordos = std::env::var("ORDOS").unwrap_or_default();
    own_world_from(&ordos, || at_language::worlds().unwrap_or_default())
}

/// own_world for `ordos` (ORDOS), `listening` giving the worlds that listen. The world ORDOS
/// names is read in the one form a world writes there (at_language::transport::world_in: on
/// Windows its pipe's bare name); ORDOS naming no world of this user's (none, or another's)
/// is `at`.
fn own_world_from(ordos: &str, listening: impl FnOnce() -> Vec<String>) -> Result<String, String> {
    let Some(named) = at_language::transport::world_in(ordos) else {
        return Ok(HOME_WORLD.to_string());
    };
    at_language::transport::named_world(ordos, &listening()).ok_or_else(|| {
        format!("the ordos this runs in ({named}) isn't listening; name one with --world")
    })
}

/// A reader that has gone (`ordos version | head`) ends the command quietly; any other
/// failure to write the answer ends it with 1.
pub fn reader_gone(e: std::io::Error) -> ! {
    if e.kind() == std::io::ErrorKind::BrokenPipe {
        std::process::exit(0)
    }
    eprintln!("ordos: writing the answer: {e}");
    std::process::exit(1)
}

#[cfg(test)]
mod tests {
    #[test]
    fn a_command_acts_on_the_ordos_it_runs_in() {
        use at_language::transport::ordos_address;
        let listening = || vec!["at".to_string(), "t1".to_string()];
        // ORDOS as a replicant's world writes it (on Windows the pipe's bare name, as in
        // proofs-5's ordos-upstairspc-t1,32096,-1)
        let inside = format!("{},32096,-1", ordos_address("t1"));
        assert_eq!(
            super::own_world_from(&inside, listening),
            Ok("t1".to_string())
        );
        assert_eq!(super::own_world_from("", listening), Ok("at".to_string()));
        assert_eq!(
            super::own_world_from("tmux-someone-at,1,0", listening),
            Ok("at".to_string())
        );
        let gone = format!("{},1,0", ordos_address("gone"));
        assert!(super::own_world_from(&gone, listening).is_err());
    }
}
