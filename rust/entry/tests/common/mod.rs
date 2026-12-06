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
}

impl World {
    pub fn start(test: &str) -> World {
        World::start_with(test, &[])
    }

    /// A world whose server logs at -v, into `<its folder>/*server*.log`.
    pub fn start_verbose(test: &str) -> World {
        World::start_with(test, &["-v"])
    }

    /// A world whose sessions role is another build's (`exe`, an installed release run from its
    /// own folder), started with the same isolation; everything after the start is this
    /// build's command line, as `tmux` gives it.
    #[allow(dead_code)]
    pub fn start_from(test: &str, exe: &std::path::Path) -> World {
        World::start_exe(test, &[], Some(exe))
    }

    fn start_with(test: &str, flags: &[&str]) -> World {
        World::start_exe(test, flags, None)
    }

    fn start_exe(test: &str, flags: &[&str], exe: Option<&std::path::Path>) -> World {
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
        let world = World { name, dir };
        let conf = world.dir.join("tmux.conf");
        let mut args = flags.to_vec();
        args.extend([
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
        // On Windows the first pane runs a program from its own words, never the default
        // shell (kb test-panes-no-shells-why): that is the caller's SHELL or pwsh with the
        // PC's profile, which can report its folder (OSC 7).
        if cfg!(windows) {
            args.extend(["ping.exe", "-t", "localhost"]);
        }
        let out = match exe {
            Some(exe) => world.command_of(exe, &args),
            None => world.command(&args),
        }
        .output()
        .expect("the build's file");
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
        self.command_of(std::path::Path::new(env!("CARGO_BIN_EXE_ordos-dev")), args)
    }

    /// World::command with another build's file (`exe`): its command line, the same isolation.
    pub fn command_of(&self, exe: &std::path::Path, args: &[&str]) -> Command {
        let mut cmd = Command::new(exe);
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
            .env_remove("ORDOS_PROGRAMS_TABLE");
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

/// Whether conpty.dll and OpenConsole.exe are beside this build, copying them there first from
/// the release's files the build fetched (build.rs test_conpty) when they aren't: panes move
/// only on conpty.dll's consoles (TESTING.md), so a move test needs them (ORD-23).
#[allow(dead_code)]
pub fn conpty_beside_build() -> bool {
    let exe = std::path::Path::new(env!("CARGO_BIN_EXE_ordos-dev"));
    let dir = exe.parent().unwrap();
    ["conpty.dll", "OpenConsole.exe"].iter().all(|file| {
        let fetched = test_conpty().join(file);
        if !dir.join(file).exists() && fetched.exists() {
            let _ = std::fs::copy(&fetched, dir.join(file));
        }
        dir.join(file).exists()
    })
}

/// A new build for a move: this build's file as the world's, in a folder of its own.
pub fn new_build(world: &World) -> std::path::PathBuf {
    next_build(&world.dir)
}

/// A new build for a move, in a folder of its own under `dir` (`next`, then `next-2` ...): a
/// copy of ordos-dev under its own name, which the move starts (`<folder>/<name> -D -S
/// <world>`), and as ordos, the name the world's release takes, with conpty.dll and
/// OpenConsole.exe beside it on Windows. Each move takes a fresh folder, since the build a
/// world runs on can't be written over (ORD-45: upgrade-server <exe> became `ordos move -c
/// sessions <folder>`, which reads the new build's record from `<exe> version --record`).
#[allow(dead_code)]
pub fn next_build(dir: &std::path::Path) -> std::path::PathBuf {
    let exe = std::path::Path::new(env!("CARGO_BIN_EXE_ordos-dev"));
    let beside = exe.parent().unwrap();
    let mut build = dir.join("next");
    let mut n = 1;
    while build.exists() {
        n += 1;
        build = dir.join(format!("next-{n}"));
    }
    std::fs::create_dir_all(&build).unwrap();
    let names = [
        exe.file_name().unwrap().to_owned(),
        std::ffi::OsString::from(if cfg!(windows) { "ordos.exe" } else { "ordos" }),
    ];
    if cfg!(windows) {
        // Panes move only on conpty.dll's consoles (TESTING.md): the release's files beside
        // this build first, so its own panes are on them too.
        for file in ["conpty.dll", "OpenConsole.exe"] {
            let fetched = test_conpty().join(file);
            if !beside.join(file).exists() && fetched.exists() {
                let _ = std::fs::copy(&fetched, beside.join(file));
            }
            assert!(
                beside.join(file).exists(),
                "a move needs {file} beside {} (ORDOS_TEST_CONPTY names their folder)",
                exe.display()
            );
            std::fs::copy(beside.join(file), build.join(file)).unwrap();
        }
        for name in &names {
            std::fs::copy(exe, build.join(name)).unwrap();
        }
    } else {
        // By cp, a process of its own: a copy open for writing here while the test's other
        // threads start programs can make the exec of it fail with ETXTBSY.
        for name in &names {
            let ok = std::process::Command::new("cp")
                .arg(exe)
                .arg(build.join(name))
                .status()
                .expect("cp");
            assert!(ok.success(), "cp the build");
        }
    }
    build
}

/// The words that move a world's sessions process onto the build in `folder`, as
/// upgrade-server did: `ordos move -c sessions <folder>`. For an identical copy no role
/// counts as changed; only the sessions process moves.
#[allow(dead_code)]
pub fn move_words(folder: &std::path::Path) -> [String; 5] {
    [
        "ordos".into(),
        "move".into(),
        "-c".into(),
        "sessions".into(),
        folder.display().to_string(),
    ]
}

/// The release's ConPTY files (conpty.dll and OpenConsole.exe), from the folder
/// `ORDOS_TEST_CONPTY` names at run time: ordos's C entry fetched them in its build.rs
/// (test_conpty); this crate has no build script, so a run names that folder (ORD-45).
#[allow(dead_code)]
pub fn test_conpty() -> std::path::PathBuf {
    std::path::PathBuf::from(std::env::var_os("ORDOS_TEST_CONPTY").unwrap_or_default())
}

/// A folder or file a run names in the environment variable `name`, which a test needs.
#[allow(dead_code)]
pub fn test_env(name: &str) -> std::path::PathBuf {
    std::path::PathBuf::from(
        std::env::var_os(name).unwrap_or_else(|| panic!("this test needs {name} set")),
    )
}
