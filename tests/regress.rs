//! The regress scripts, run as CI runs them, by the entry's own test (ORD-23, the hub's
//! ruling in interfaces.md 5.4 as amended: every test needing the whole binary goes with
//! the entry, with a runner of its own and no CTest).
//!
//! Windows: the table below is CMakeLists.txt's `tmux_test` list (74), and each test is
//! run as CTest and regress/win32-stage.cmake run it: a folder of its own holding a copy
//! of this build's tmux.exe and what its kind puts beside it, a short TEMP of its own,
//! Git for Windows' bash running `regress/win32-run.sh <script>` from the repo with
//! TEST_TMUX, TEST_BUILD, TEMP, TMP, TMPDIR, TEST_POWERSHELL and TEST_TIMEOUT, four at a
//! time, the tests that bind a global key taking turns. win32-run.sh stops a test at its
//! TEST_TIMEOUT and ends what it left running, so nothing here keeps a clock.
//!
//! Linux and macOS: every portable script (regress/*.sh but win32-*, and the two files
//! other scripts use, status-bars.sh and palette-pick.sh), one at a time from regress/
//! with TEST_TMUX, stdin closed and a runtime folder of the run's own, each followed by
//! `kill-server` on the `test` socket the scripts share.
//!
//! Each result prints as it ends; the run fails naming every failing script, with its
//! output. `cargo test --test regress -- <text>` runs the tests whose name holds the text.

use std::path::Path;
#[cfg(windows)]
use std::path::PathBuf;
use std::process::{Command, Stdio};
use std::time::Instant;

const TMUX: &str = env!("CARGO_BIN_EXE_tmux");
const ROOT: &str = env!("CARGO_MANIFEST_DIR");

struct Outcome {
    name: String,
    ok: bool,
    secs: f64,
    output: String,
}

fn main() {
    let filter = std::env::args().skip(1).find(|a| !a.starts_with('-'));
    let started = Instant::now();
    let outcomes = run(filter.as_deref());
    let failed: Vec<&Outcome> = outcomes.iter().filter(|o| !o.ok).collect();
    println!(
        "\nregress: {} passed, {} failed, of {} ({:.0}s)",
        outcomes.len() - failed.len(),
        failed.len(),
        outcomes.len(),
        started.elapsed().as_secs_f64()
    );
    if !failed.is_empty() {
        for o in &failed {
            println!(
                "\n===== {} (failed, {:.0}s) =====\n{}",
                o.name, o.secs, o.output
            );
        }
        let names: Vec<&str> = failed.iter().map(|o| o.name.as_str()).collect();
        eprintln!("regress failed: {}", names.join(", "));
        std::process::exit(1);
    }
}

fn report(o: &Outcome) {
    let word = if o.ok { "ok" } else { "FAILED" };
    println!("{word:>6}  {}  ({:.0}s)", o.name, o.secs);
}

#[cfg(windows)]
mod windows {
    use super::*;
    use std::collections::VecDeque;
    use std::sync::{Arc, Condvar, Mutex};

    /// What sits beside a test's tmux.exe (win32-stage.cmake's kinds).
    #[derive(Clone, Copy, PartialEq)]
    pub enum Kind {
        /// Windows' own console: ordos-wer.dll beside it.
        Build,
        /// That and alt-tab-test.exe.
        AltTab,
        /// That and the PDB.
        Pdb,
        /// A home PC's package: ordos-wer.dll, the PDB, conpty.dll and OpenConsole.exe,
        /// and no PDB at the path the exe names.
        Package,
        /// conpty.dll and OpenConsole.exe, as a release runs.
        Conpty,
    }
    use Kind::*;

    /// name, script, kind, TEST_TIMEOUT (0: win32-run.sh's own), takes the global keys.
    pub const TESTS: &[(&str, &str, Kind, u32, bool)] = &[
        ("win32-key-trace", "win32-key-trace.sh", Build, 0, false),
        ("win32-basic", "win32-basic.sh", Build, 0, false),
        ("win32-at-defaults", "win32-at-defaults.sh", Build, 0, false),
        (
            "win32-claude-swarm",
            "win32-claude-swarm.sh",
            Build,
            0,
            false,
        ),
        (
            "win32-format-strings",
            "win32-format-strings.sh",
            Build,
            0,
            false,
        ),
        ("win32-conf-syntax", "win32-conf-syntax.sh", Build, 0, false),
        (
            "win32-pane-command",
            "win32-pane-command.sh",
            Build,
            0,
            false,
        ),
        ("conf-crlf", "conf-crlf.sh", Build, 300, false),
        ("win32-pty-close", "win32-pty-close.sh", Build, 300, false),
        ("win32-keys", "win32-keys.sh", Build, 300, false),
        ("win32-csi-u", "win32-csi-u.sh", Build, 300, false),
        (
            "win32-late-terminal",
            "win32-late-terminal.sh",
            Build,
            300,
            false,
        ),
        (
            "win32-detach-exec",
            "win32-detach-exec.sh",
            Build,
            300,
            false,
        ),
        ("win32-has-session", "win32-has-session.sh", Build, 0, false),
        ("win32-file", "win32-file.sh", Build, 0, false),
        ("win32-strftime", "win32-strftime.sh", Build, 0, false),
        ("win32-char-width", "win32-char-width.sh", Build, 0, false),
        ("win32-tty-pending", "win32-tty-pending.sh", Build, 0, false),
        ("win32-clock", "win32-clock.sh", Build, 0, false),
        (
            "win32-respawn-failed",
            "win32-respawn-failed.sh",
            Build,
            0,
            false,
        ),
        (
            "win32-respawn-hold",
            "win32-respawn-hold.sh",
            Build,
            0,
            false,
        ),
        (
            "win32-message-log",
            "win32-message-log.sh",
            Build,
            300,
            false,
        ),
        (
            "win32-run-shell-background",
            "win32-run-shell-background.sh",
            Build,
            300,
            false,
        ),
        ("win32-low-trust", "win32-low-trust.sh", Build, 300, false),
        ("win32-layout", "win32-layout.sh", Build, 0, false),
        ("win32-attach-size", "win32-attach-size.sh", Build, 0, false),
        ("win32-cell-size", "win32-cell-size.sh", Build, 0, false),
        ("win32-wrap", "win32-wrap.sh", Build, 0, false),
        (
            "win32-control-client",
            "win32-control-client.sh",
            Build,
            0,
            true,
        ),
        (
            "win32-hidden-text",
            "win32-hidden-text.sh",
            Build,
            180,
            false,
        ),
        (
            "win32-client-name",
            "win32-client-name.sh",
            Build,
            180,
            false,
        ),
        ("win32-pane-clear", "win32-pane-clear.sh", Build, 300, false),
        (
            "win32-popup-output",
            "win32-popup-output.sh",
            Build,
            300,
            false,
        ),
        ("win32-linesize", "win32-linesize.sh", Build, 0, false),
        ("win32-palette", "win32-palette.sh", Build, 0, false),
        (
            "win32-palette-resident",
            "win32-palette-resident.sh",
            Build,
            0,
            false,
        ),
        (
            "win32-process-watch",
            "win32-process-watch.sh",
            Build,
            300,
            false,
        ),
        (
            "win32-environment",
            "win32-environment.sh",
            Build,
            300,
            false,
        ),
        ("win32-child-path", "win32-child-path.sh", Build, 300, false),
        ("win32-keep-alive", "win32-keep-alive.sh", Build, 0, false),
        ("win32-set-status", "win32-set-status.sh", Build, 0, false),
        (
            "win32-single-window",
            "win32-single-window.sh",
            Build,
            0,
            false,
        ),
        ("win32-copy-name", "win32-copy-name.sh", Build, 0, false),
        ("win32-caller", "win32-caller.sh", Build, 0, false),
        (
            "win32-reorder-session",
            "win32-reorder-session.sh",
            Build,
            0,
            false,
        ),
        (
            "win32-hidden-session",
            "win32-hidden-session.sh",
            Build,
            0,
            false,
        ),
        (
            "win32-session-offer",
            "win32-session-offer.sh",
            Build,
            300,
            false,
        ),
        (
            "win32-restore-set",
            "win32-restore-set.sh",
            Build,
            300,
            false,
        ),
        (
            "win32-new-window-draw",
            "win32-new-window-draw.sh",
            Build,
            300,
            false,
        ),
        (
            "win32-new-window-options",
            "win32-new-window-options.sh",
            Build,
            300,
            false,
        ),
        (
            "win32-option-rename",
            "win32-option-rename.sh",
            Build,
            300,
            false,
        ),
        (
            "win32-session-ended",
            "win32-session-ended.sh",
            Pdb,
            300,
            false,
        ),
        (
            "win32-global-foreground",
            "win32-global-foreground.sh",
            Build,
            300,
            true,
        ),
        (
            "win32-session-hold",
            "win32-session-hold.sh",
            Build,
            300,
            true,
        ),
        ("win32-programs", "win32-programs.sh", Build, 300, true),
        (
            "win32-start-program",
            "win32-start-program.sh",
            AltTab,
            300,
            true,
        ),
        (
            "conpty-win32-pty-close",
            "win32-pty-close.sh",
            Conpty,
            0,
            false,
        ),
        (
            "conpty-win32-pane-clear",
            "win32-pane-clear.sh",
            Conpty,
            0,
            false,
        ),
        (
            "conpty-win32-popup-output",
            "win32-popup-output.sh",
            Conpty,
            0,
            false,
        ),
        ("conpty-win32-sixel", "win32-sixel.sh", Conpty, 0, false),
        (
            "conpty-win32-sixel-cap",
            "win32-sixel-cap.sh",
            Conpty,
            0,
            false,
        ),
        (
            "conpty-win32-placed-images",
            "win32-placed-images.sh",
            Conpty,
            0,
            false,
        ),
        (
            "conpty-win32-option-redraw",
            "win32-option-redraw.sh",
            Conpty,
            0,
            false,
        ),
        ("conpty-win32-upgrade", "win32-upgrade.sh", Conpty, 0, false),
        (
            "conpty-win32-move-pane",
            "win32-move-pane.sh",
            Conpty,
            0,
            false,
        ),
        ("conpty-win32-close", "win32-close.sh", Conpty, 0, false),
        ("conpty-win32-flight", "win32-flight.sh", Conpty, 0, false),
        (
            "conpty-win32-whole-sequences",
            "win32-whole-sequences.sh",
            Conpty,
            0,
            false,
        ),
        (
            "conpty-win32-spare-space",
            "win32-spare-space.sh",
            Conpty,
            0,
            false,
        ),
        (
            "conpty-win32-late-replies",
            "win32-late-replies.sh",
            Conpty,
            0,
            false,
        ),
        (
            "conpty-win32-background",
            "win32-background.sh",
            Conpty,
            0,
            false,
        ),
        (
            "conpty-win32-background-upgrade",
            "win32-background-upgrade.sh",
            Conpty,
            0,
            false,
        ),
        (
            "conpty-win32-background-restore",
            "win32-background-restore.sh",
            Conpty,
            0,
            false,
        ),
        (
            "package-win32-crash-log",
            "win32-crash-log.sh",
            Package,
            300,
            false,
        ),
    ];

    /// What the build put beside tmux.exe, and the helpers this crate's build made.
    struct Inputs {
        exe: PathBuf,
        wer: PathBuf,
        pdb: PathBuf,
        conpty: [PathBuf; 2],
        alt_tab: PathBuf,
        powershell: PathBuf,
        bash: PathBuf,
    }

    fn inputs() -> Inputs {
        let exe = PathBuf::from(TMUX);
        let dir = exe.parent().expect("the build's folder").to_path_buf();
        let program_files = std::env::var("ProgramFiles").unwrap_or(r"C:\Program Files".into());
        let i = Inputs {
            wer: dir.join("ordos_wer.dll"),
            pdb: dir.join("tmux.pdb"),
            conpty: [dir.join("conpty.dll"), dir.join("OpenConsole.exe")],
            alt_tab: PathBuf::from(env!("REGRESS_ALT_TAB")),
            powershell: PathBuf::from(env!("REGRESS_POWERSHELL")),
            bash: Path::new(&program_files)
                .join("Git")
                .join("bin")
                .join("bash.exe"),
            exe,
        };
        for (path, how) in [
            (
                &i.wer,
                "the workspace's ordos-wer (cargo test --workspace builds it)",
            ),
            (&i.pdb, "the build"),
            (
                &i.conpty[0],
                "the release's ConPTY package, as the Rust tests need it",
            ),
            (
                &i.conpty[1],
                "the release's ConPTY package, as the Rust tests need it",
            ),
            (&i.bash, "Git for Windows"),
        ] {
            assert!(
                path.exists(),
                "the regress tests need {} (from {how})",
                path.display()
            );
        }
        let pwsh = Command::new("pwsh")
            .args(["-NoProfile", "-Command", "exit 0"])
            .status();
        assert!(
            pwsh.map(|s| s.success()).unwrap_or(false),
            "the regress tests need pwsh on PATH"
        );
        i
    }

    /// The PDB path the exe names (its CodeView record: "RSDS", the GUID, the age, then
    /// the path), which a package must not have, as a home PC's doesn't.
    fn named_pdb(exe: &Path) -> Option<PathBuf> {
        let bytes = std::fs::read(exe).ok()?;
        let at = bytes.windows(4).rposition(|w| w == b"RSDS")? + 24;
        let end = bytes[at..].iter().position(|&b| b == 0)? + at;
        Some(PathBuf::from(
            String::from_utf8_lossy(&bytes[at..end]).to_string(),
        ))
    }

    /// A short temporary root, as CMakeLists.txt makes it: libevent makes its socket
    /// pairs from a temporary file name, which must fit an AF_UNIX path (108 characters).
    fn temp_root(build: &Path) -> PathBuf {
        let mut hash: u32 = 0x811c_9dc5;
        for b in build.to_string_lossy().bytes() {
            hash = (hash ^ u32::from(b)).wrapping_mul(0x0100_0193);
        }
        let root = std::env::temp_dir().join(format!("tmux-tests-{hash:08x}"));
        assert!(
            root.to_string_lossy().len() <= 70,
            "TEMP is too long for the tests' temporary folders: {}",
            root.display()
        );
        root
    }

    fn copy(from: &Path, dir: &Path, name: &str) {
        std::fs::copy(from, dir.join(name))
            .unwrap_or_else(|e| panic!("copying {} to {}: {e}", from.display(), dir.display()));
    }

    struct Staged {
        index: usize,
        dir: PathBuf,
        temp: PathBuf,
    }

    /// Each test's folder, as win32-stage.cmake's stage makes it.
    fn stage(i: &Inputs, chosen: &[usize]) -> Vec<Staged> {
        let build = i.exe.parent().unwrap();
        let tests = build.join("regress-t");
        let temps = temp_root(build);
        chosen
            .iter()
            .map(|&index| {
                let (name, _, kind, _, _) = TESTS[index];
                let dir = tests.join(name);
                let temp = temps.join(index.to_string());
                for d in [&dir, &temp] {
                    let _ = std::fs::remove_dir_all(d);
                    std::fs::create_dir_all(d).expect("a test's folder");
                }
                copy(&i.exe, &dir, "tmux.exe");
                if kind != Conpty {
                    copy(&i.wer, &dir, "ordos-wer.dll");
                }
                if kind == AltTab {
                    copy(&i.alt_tab, &dir, "alt-tab-test.exe");
                }
                if kind == Pdb || kind == Package {
                    copy(&i.pdb, &dir, "tmux.pdb");
                }
                if kind == Conpty || kind == Package {
                    copy(&i.conpty[0], &dir, "conpty.dll");
                    copy(&i.conpty[1], &dir, "OpenConsole.exe");
                }
                let shell = dir.join("shell");
                std::fs::create_dir_all(&shell).expect("the shell folder");
                copy(&i.powershell, &shell, "powershell.exe");
                Staged { index, dir, temp }
            })
            .collect()
    }

    fn slashed(p: &Path) -> String {
        p.to_string_lossy().replace('\\', "/")
    }

    fn run_one(i: &Inputs, s: &Staged) -> Outcome {
        let (name, script, _, timeout, _) = TESTS[s.index];
        let started = Instant::now();
        let mut cmd = Command::new(&i.bash);
        cmd.arg("regress/win32-run.sh")
            .arg(script)
            .current_dir(ROOT)
            .stdin(Stdio::null())
            .env("TEST_TMUX", slashed(&s.dir.join("tmux.exe")))
            .env("TEST_BUILD", slashed(&s.dir))
            .env("TEMP", &s.temp)
            .env("TMP", &s.temp)
            // Git Bash's mktemp reads TMPDIR before TEMP.
            .env("TMPDIR", slashed(&s.temp))
            .env(
                "TEST_POWERSHELL",
                slashed(&s.dir.join("shell").join("powershell.exe")),
            );
        if timeout != 0 {
            cmd.env("TEST_TIMEOUT", timeout.to_string());
        }
        let out = cmd.output().expect("Git for Windows' bash");
        Outcome {
            name: name.to_string(),
            ok: out.status.success(),
            secs: started.elapsed().as_secs_f64(),
            output: format!(
                "{}{}",
                String::from_utf8_lossy(&out.stdout),
                String::from_utf8_lossy(&out.stderr)
            ),
        }
    }

    pub fn run(filter: Option<&str>) -> Vec<Outcome> {
        let i = inputs();
        let chosen: Vec<usize> = (0..TESTS.len())
            .filter(|&n| filter.is_none_or(|f| TESTS[n].0.contains(f)))
            .collect();
        let staged = stage(&i, &chosen);

        // The package has its PDB beside the exe and none where the exe says, as a home
        // PC's: moved there once every test that copies it has (win32-stage.cmake), and
        // back when the run ends.
        let package = staged.iter().find(|s| TESTS[s.index].2 == Package);
        let moved = package
            .and_then(|_| named_pdb(&i.exe))
            .filter(|p| p.exists());
        if let Some(pdb) = &moved {
            std::fs::rename(pdb, pdb.with_extension("pdb.regress"))
                .expect("moving the build's PDB aside for the package");
        }

        // Four at a time; a test taking the global keys waits for the one holding them.
        // A worker with nothing it may start waits on the others' ends, never a clock.
        struct Queue {
            waiting: VecDeque<Staged>,
            keys_held: bool,
            done: Vec<Outcome>,
        }
        let queue = Arc::new((
            Mutex::new(Queue {
                waiting: staged.into(),
                keys_held: false,
                done: Vec::new(),
            }),
            Condvar::new(),
        ));
        let i = Arc::new(i);
        let workers: Vec<_> = (0..4)
            .map(|_| {
                let queue = Arc::clone(&queue);
                let i = Arc::clone(&i);
                std::thread::spawn(move || loop {
                    let (lock, changed) = &*queue;
                    let mut q = lock.lock().unwrap();
                    let next = loop {
                        if q.waiting.is_empty() {
                            return;
                        }
                        let held = q.keys_held;
                        if let Some(at) = q.waiting.iter().position(|s| !(held && TESTS[s.index].4))
                        {
                            let s = q.waiting.remove(at).unwrap();
                            if TESTS[s.index].4 {
                                q.keys_held = true;
                            }
                            break s;
                        }
                        q = changed.wait(q).unwrap();
                    };
                    drop(q);
                    let outcome = run_one(&i, &next);
                    report(&outcome);
                    let mut q = lock.lock().unwrap();
                    if TESTS[next.index].4 {
                        q.keys_held = false;
                    }
                    q.done.push(outcome);
                    changed.notify_all();
                })
            })
            .collect();
        for w in workers {
            w.join().expect("a regress worker");
        }

        if let Some(pdb) = &moved {
            let _ = std::fs::rename(pdb.with_extension("pdb.regress"), pdb);
        }
        let _ = std::fs::remove_dir_all(temp_root(i.exe.parent().unwrap()));
        let (lock, _) = &*queue;
        let mut q = lock.lock().unwrap();
        std::mem::take(&mut q.done)
    }
}

#[cfg(windows)]
fn run(filter: Option<&str>) -> Vec<Outcome> {
    windows::run(filter)
}

/// The scripts that aren't tests: other scripts source or run them.
#[cfg(unix)]
const NOT_TESTS: &[&str] = &["status-bars.sh", "palette-pick.sh"];

#[cfg(unix)]
fn run(filter: Option<&str>) -> Vec<Outcome> {
    use std::os::unix::fs::PermissionsExt;

    let regress = Path::new(ROOT).join("regress");
    let mut scripts: Vec<String> = std::fs::read_dir(&regress)
        .expect("regress/")
        .filter_map(|e| e.ok())
        .map(|e| e.file_name().to_string_lossy().to_string())
        .filter(|n| {
            n.ends_with(".sh") && !n.starts_with("win32-") && !NOT_TESTS.contains(&n.as_str())
        })
        .filter(|n| filter.is_none_or(|f| n.contains(f)))
        .collect();
    scripts.sort();

    // The run's own runtime folder, so no socket it makes is anyone else's.
    let runtime = std::env::temp_dir().join(format!("ordos-regress-{}", std::process::id()));
    let _ = std::fs::remove_dir_all(&runtime);
    std::fs::create_dir_all(&runtime).expect("the run's runtime folder");
    std::fs::set_permissions(&runtime, std::fs::Permissions::from_mode(0o700))
        .expect("the runtime folder's permissions");

    let mut outcomes = Vec::new();
    for script in scripts {
        let started = Instant::now();
        let out = Command::new("sh")
            .arg(format!("./{script}"))
            .current_dir(&regress)
            .stdin(Stdio::null())
            .env("TEST_TMUX", TMUX)
            .env("XDG_RUNTIME_DIR", &runtime)
            .output()
            .expect("sh");
        let outcome = Outcome {
            name: script.trim_end_matches(".sh").to_string(),
            ok: out.status.success(),
            secs: started.elapsed().as_secs_f64(),
            output: format!(
                "{}{}",
                String::from_utf8_lossy(&out.stdout),
                String::from_utf8_lossy(&out.stderr)
            ),
        };
        report(&outcome);
        outcomes.push(outcome);
        // The scripts share the `test` socket: what one left goes before the next.
        let _ = Command::new(TMUX)
            .args(["-Ltest", "kill-server"])
            .env("XDG_RUNTIME_DIR", &runtime)
            .stdin(Stdio::null())
            .stdout(Stdio::null())
            .stderr(Stdio::null())
            .status();
    }
    let _ = std::fs::remove_dir_all(&runtime);
    outcomes
}
