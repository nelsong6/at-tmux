//! What the crate's tests share: a throwaway world (a sessions role of the
//! test's own, with the regress runner's isolation), ended when the test is.

#![allow(dead_code)]

use std::path::PathBuf;
use std::process::{Command, Output};

use at_language::{
    field_ref, target, value, Caller, ErrorKind, Field, FieldRef, List, ListKind, ListScope,
    PaneId, Record, Target, Value, World as Tool, WorldError,
};

/// A sessions role on a world of the test's own, ended when the test is.
pub struct World {
    pub name: String,
    pub dir: PathBuf,
    /// Variables every command line against this world starts with (the server's too).
    pub env: Vec<(String, String)>,
}

impl World {
    pub fn start(test: &str) -> World {
        World::start_with(test, &[])
    }

    /// World::start, with variables the sessions role and every command line start with.
    pub fn start_with(test: &str, env: &[(&str, &str)]) -> World {
        let name = format!("att55-{test}-{}", std::process::id());
        let dir = std::env::temp_dir().join(&name);
        std::fs::create_dir_all(&dir).unwrap();
        // The panes' shell, with a prompt that ends in ">" as Windows' shells' do.
        let conf = if cfg!(windows) {
            ""
        } else {
            "option set -g default-command \"PS1='> ' exec /bin/sh\"\n"
        };
        std::fs::write(dir.join("tmux.conf"), conf).unwrap();
        let env = env
            .iter()
            .map(|(k, v)| (k.to_string(), v.to_string()))
            .collect();
        let world = World { name, dir, env };
        let conf = world.dir.join("tmux.conf");
        let out = world.tmux(&[
            "-f",
            conf.to_str().unwrap(),
            "session",
            "new",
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
        self.command(args).output().expect("the tmux binary")
    }

    /// World::tmux's command line, to start rather than run to its end.
    pub fn command(&self, args: &[&str]) -> Command {
        let mut cmd = Command::new(env!("CARGO_BIN_EXE_tmux"));
        // ATT55_LOG=1 keeps the world's folder with the server's -vv logs in it.
        if std::env::var_os("ATT55_LOG").is_some() {
            cmd.arg("-vv");
        }
        cmd.current_dir(&self.dir)
            .arg("-L")
            .arg(&self.name)
            .args(args)
            .env_remove("ORDOS")
            .env("ORDOS_FLIGHT_DIR", self.path("flight"))
            .env("ORDOS_LOG", self.path("tmux.log"))
            .env("ORDOS_PROGRAMS_CONF", self.path("programs.conf"))
            .env_remove("ORDOS_PROGRAMS_TABLE")
            .envs(self.env.iter().map(|(k, v)| (k, v)));
        cmd
    }
}

impl World {
    /// A file in the world's folder, with forward slashes: tmux takes no
    /// backslash in ORDOS_PROGRAMS_CONF (as the regress runner's cygpath -m).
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
        let _ = self.tmux(&["ordos", "end"]);
        if std::env::var_os("ATT55_LOG").is_none() {
            let _ = std::fs::remove_dir_all(&self.dir);
        }
    }
}

// The language as the tests speak it.

pub fn connect(world: &World) -> Tool {
    Tool::connect(&world.name).expect("connect to the world")
}

pub fn known(field: Field) -> FieldRef {
    FieldRef {
        field: Some(field_ref::Field::Known(field as i32)),
    }
}

pub fn pane(id: u32) -> Target {
    Target {
        target: Some(target::Target::Pane(PaneId { id })),
    }
}

pub fn session(name: &str) -> Target {
    Target {
        target: Some(target::Target::SessionNamed(name.into())),
    }
}

pub fn caller() -> Target {
    Target {
        target: Some(target::Target::Caller(Caller {})),
    }
}

pub fn text(s: &str) -> Value {
    Value {
        value: Some(value::Value::Text(s.into())),
    }
}

/// A field's value in a record.
pub fn get(record: &Record, field: Field) -> Option<value::Value> {
    record
        .values
        .iter()
        .find(|fv| fv.field == Some(known(field)))
        .and_then(|fv| fv.value.clone())
        .and_then(|v| v.value)
}

pub fn pane_of(record: &Record, field: Field) -> u32 {
    match get(record, field) {
        Some(value::Value::Pane(PaneId { id })) => id,
        other => panic!("{field:?} is {other:?}, not a pane"),
    }
}

/// The world's first pane, by a List.
pub fn first_pane(tool: &Tool) -> u32 {
    let panes = tool
        .list(List {
            kind: ListKind::ListPanes as i32,
            scope: ListScope::All as i32,
            fields: vec![known(Field::PaneId)],
            ..Default::default()
        })
        .expect("list panes");
    pane_of(&panes.records[0], Field::PaneId)
}

pub fn kind(e: WorldError) -> ErrorKind {
    match e {
        WorldError::World { kind, .. } => kind,
        other => panic!("not an error from the world: {other}"),
    }
}
