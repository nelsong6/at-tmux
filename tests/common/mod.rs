//! What the crate's tests share: a throwaway world (a sessions role of the
//! test's own, with the regress runner's isolation), ended when the test is.

#![allow(dead_code)]

use std::path::PathBuf;
use std::process::{Command, Output};

/// A sessions role on a world of the test's own, ended when the test is.
pub struct World {
    pub name: String,
    pub dir: PathBuf,
}

impl World {
    pub fn start(test: &str) -> World {
        let name = format!("att55-{test}-{}", std::process::id());
        let dir = std::env::temp_dir().join(&name);
        std::fs::create_dir_all(&dir).unwrap();
        // The panes' shell, with a prompt that ends in ">" as Windows' shells' do.
        let conf = if cfg!(windows) {
            ""
        } else {
            "set -g default-command \"PS1='> ' exec /bin/sh\"\n"
        };
        std::fs::write(dir.join("tmux.conf"), conf).unwrap();
        let world = World { name, dir };
        let conf = world.dir.join("tmux.conf");
        let out = world.tmux(&[
            "-f",
            conf.to_str().unwrap(),
            "new-session",
            "-d",
            "-s",
            "primary",
            "-x",
            "80",
            "-y",
            "24",
        ]);
        assert!(
            out.status.success(),
            "new-session: {}",
            String::from_utf8_lossy(&out.stderr)
        );
        world
    }

    /// The tmux command line against this world, with the regress runner's
    /// isolation (its own crash records, log and programs, never the PC's).
    pub fn tmux(&self, args: &[&str]) -> Output {
        let mut cmd = Command::new(env!("CARGO_BIN_EXE_tmux"));
        // ATT55_LOG=1 keeps the world's folder with the server's -vv logs in it.
        if std::env::var_os("ATT55_LOG").is_some() {
            cmd.arg("-vv");
        }
        cmd.current_dir(&self.dir)
            .arg("-L")
            .arg(&self.name)
            .args(args)
            .env_remove("TMUX")
            .env("TMUX_FLIGHT_DIR", self.path("flight"))
            .env("TMUX_LOG", self.path("tmux.log"))
            .env("TMUX_PROGRAMS_CONF", self.path("programs.conf"))
            .env("TMUX_PROGRAMS_D", self.path("programs.d"))
            .output()
            .expect("the tmux binary")
    }
}

impl World {
    /// A file in the world's folder, with forward slashes: tmux takes no
    /// backslash in TMUX_PROGRAMS_CONF (as the regress runner's cygpath -m).
    pub fn path(&self, name: &str) -> String {
        self.dir
            .join(name)
            .display()
            .to_string()
            .replace(char::from(b'\\'), "/")
    }
}

impl Drop for World {
    fn drop(&mut self) {
        let _ = self.tmux(&["kill-server"]);
        if std::env::var_os("ATT55_LOG").is_none() {
            let _ = std::fs::remove_dir_all(&self.dir);
        }
    }
}
