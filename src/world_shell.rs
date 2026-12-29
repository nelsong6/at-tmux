//! The world's shell (ORD-45, ORD-109; kb ordos-shells-not-trusted): what every pane the world
//! opens for a person to type at runs. A new tab or split with no program, a restored shell
//! pane, a respawn, a popup with no program and a client's `-c` all start the world's `shell`
//! role by the role call: the world's own file with `shell` first, never a shell of the PC's
//! (the caller's SHELL, pwsh, cmd.exe, /bin/sh) and never the role's link (`shell.exe`) found by
//! its name. A command line the world is given to run (a pane's one word that is no file and no
//! role, default-command, a popup's or pipe-pane's line) is the world's shell's too:
//! `shell -c <line>`. A pane that runs a named program (spt, tuimail, a tool) is unchanged.
//!
//! tmux's default-shell option is gone and the caller's SHELL is not read: a PC's shell is a
//! guest the world makes no accommodation for.

/// The role the world's shell runs as (kb ordos-shell-name): its name in the role call, and
/// what a pane running it is called (`#{pane_current_command}`, a tab's name, the session set).
pub const ROLE: &str = "shell";

/// The world's file, every role's executable (ordos.exe in a release, ordos-dev in the tests).
pub fn file() -> String {
    ordos_platform::world_file().to_string_lossy().into_owned()
}

/// The words of the world's shell for a person to type at: the world's file, then the role.
pub fn words() -> Vec<String> {
    vec![file(), ROLE.to_string()]
}

/// The words that run `line` in the world's shell.
pub fn line_words(line: &str) -> Vec<String> {
    vec![file(), ROLE.to_string(), "-c".to_string(), line.to_string()]
}

/// The SHELL a pane's programs are given: the world's shell where a program of the PC's can start
/// it by a path (the role's link beside the world's file, which a release installs), so `$SHELL
/// -c ...` in a program the shell runs reaches the world's shell, never the PC's.
pub fn link() -> String {
    let file = ordos_platform::world_file();
    let link = format!("{ROLE}{}", std::env::consts::EXE_SUFFIX);
    match file.parent() {
        Some(folder) => folder.join(link).to_string_lossy().into_owned(),
        None => link,
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn the_shell_is_the_worlds_file_with_the_role_first() {
        let w = words();
        assert_eq!(w.len(), 2);
        assert_eq!(w[0], file());
        assert_eq!(w[1], "shell");
        assert_eq!(
            line_words("echo hi; exit 3"),
            vec![
                file(),
                "shell".into(),
                "-c".into(),
                "echo hi; exit 3".into()
            ]
        );
    }

    #[test]
    fn the_link_sits_beside_the_worlds_file() {
        let link = std::path::PathBuf::from(link());
        assert_eq!(
            link.parent(),
            ordos_platform::world_file().parent(),
            "{}",
            link.display()
        );
        let name = link.file_name().unwrap().to_string_lossy().into_owned();
        assert_eq!(name, format!("shell{}", std::env::consts::EXE_SUFFIX));
    }
}
