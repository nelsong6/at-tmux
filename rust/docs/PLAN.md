# The world's C in Rust: the split (ORD-45)

Nelson, 2026-12-06: the sessions role (tmux's C) and the pieces around it are converted to Rust
tonight, under the hub's watch. The improvements are part of the deliverable (kb
ordos-builtins-compiled-not-scripted): the world's built-in behaviour becomes compiled handlers,
commands are typed requests, and tmux's scripting layer (`if-shell`, `run-shell`, `;` and `{ }`
chains in built-ins, `#{...}` in binding values) is not carried over. This file is the split: the
decisions every area builds on, the areas in dependency order with their C files, sizes and tests,
and how an area window works. The integrator (the ORD-45 command-run window) owns this workspace's
interfaces and the final assembly.

## 1. Decisions every area builds on

1. **One workspace while converting.** `rust/` in ordos/sessions, branch `ord-45-rust`, holds one
   crate per piece (platform, sessions, roles, requests, window-link, flight, move) and `entry`
   (the built-ins and a dev binary). At final assembly each crate replaces its piece repo's C and
   `entry` moves into ordos's entry. Crate names are the pieces' (ordos-platform, ...).
2. **One state, numbers not pointers.** Everything tmux keeps in globals is one `Core` the loop
   owns; functions take `&mut Core`. Sessions, tabs, panes, clients and images are kept in maps by
   their numbers (`ids.rs`) and refer to each other by number (interfaces.md 2.1 rule 2). No `Rc`,
   no raw pointers between objects, no `unsafe` outside the platform's OS calls.
3. **One loop, no libevent.** The platform's `Reactor` is a channel every input source sends to
   (pane output and client frames read on their own threads, exits, timers, global keys); the loop
   drains it, runs the command queue, raises `LoopPass`, redraws. Nothing else touches `Core`.
4. **Commands are typed.** A command's input is the language's `Request` (tools.proto); its
   function reads the typed fields. The person's command line and config files are parsed to
   typed requests by a parser generated from tools.proto (area L1), client-side for the command
   line. This changes interfaces.md 5.2: sessions depends on the language's Rust crate (prost
   types only; its C goes).
5. **Built-ins are compiled handlers.** A key binding's, hook's or menu item's action is a typed
   request or a named `Handler` (`keys/handlers.rs`). The world's own behaviour (ORD-45's
   inventory, area E1) is handlers reading live state; a program that needs to know where it was
   started from asks the world through the language, and is named by the build's role table,
   never a string (Nelson, 2026-12-06).
6. **Formats stay for drawing only:** the status bars, a tab's automatic name, `message show`,
   list commands' `-F`. No binding, hook or menu action uses them.
7. **Not ported:** compat/ and the other OSes' osdep files (std, libc, windows-sys), imsg (sessions'
   own framing), win32-regex (regex crate), utf8proc and its adapter (uniseg, the world's crate),
   the generated cmd-parse.c, control mode (no caller), the choose and customize screens (their
   keys are unreachable: the world's prefix is None), `if-shell`, `run-shell`, the prefix and vi
   copy-mode default tables, the language's C glue. Kept: the escape-code terminal client and sixel
   (the laptop mirror).
8. **The bar** (kb conversion-good-not-perfect): identical wherever something reads the result:
   what programs see in a pane (input parsing, key encoding, sizes), cells the window and the
   mirror draw, the move's stream (the cutover's v5 bridge and sessions' own part), files written,
   command output tools parse. Free to differ where nothing reads it; each difference one line in
   the area's record. Reference for tricky translations: tmux-rs (github.com/richardscollin/tmux-rs,
   upstream tmux, unsafe Rust), never copied wholesale: its shape is C's.
9. **The comparison** is tmux's own: the regress scripts in ordos's `entry/regress` (131 scripts)
   and its Rust tests (events, requests, window), run against `ordos-dev`, plus each area's
   recorded cases where a script doesn't reach (S1/S2: byte streams fed to a pane in the C build,
   its `pane capture -e -p -J` recorded, the same through the Rust; S4: formats expanded by the C;
   S10: v5 and v6 streams written by the C build). Scripts that used `run-shell`/`if-shell` are
   rewritten to call the commands directly (area T1).

## 2. Areas, in dependency order

Sizes are lines of C (headers included). "Starts" is when a window can begin: every area builds
against the skeleton's interfaces from the start; "proves" is the tests that hold it, runnable once
the areas it needs have landed.

| Area | Crate::module | C files (lines) | Needs | Starts | Proves |
| --- | --- | --- | --- | --- | --- |
| **P1 platform** | platform | win32/ (pty, process, signal, ipc, crash, terminfo, compat), osdep-windows.c, osdep-linux.c, osdep-*-keys.c, platform.c (8,036) | none | wave 1 | its unit tests; win32-pty.ps1, win32-pty-close.sh, win32-pty-flood.ps1, win32-console-input.ps1, win32-crash.ps1, win32-crash-log.sh, win32-low.ps1 once S6 lands |
| **S1 screen and grid** | sessions::screen | grid.c, grid-view.c, grid-reader.c, screen.c, screen-write.c, utf8.c, utf8-combined.c, colour.c, attributes.c, style.c, hyperlinks.c, image.c, image-sixel.c, image-kitty.c, image-placeholder.c (10,272) | none | wave 1 | recorded cases (grid dumps); utf8-test.sh, combine-test.sh, style-trim.sh, win32-char-width.sh, win32-wrap.sh, win32-sixel.sh, win32-placed-images.sh |
| **S4 options and formats** | sessions::options, ::format | options.c, options-table.c, format.c, format-draw.c (10,029) | S0 | wave 1 | recorded expansions; format-strings.sh, win32-format-strings.sh, win32-strftime.sh, style-trim.sh |
| **S5 commands framework** | sessions::command, ::keys | cmd.c, cmd-queue.c, arguments.c, cmd-find.c, registry.c, answer.c, cmd-parse.y, key-string.c, key-bindings.c (9,173; the default tables move to E1) | L1 for parsing | wave 1 | command-order.sh, conf-syntax.sh, conf-crlf.sh, win32-conf-syntax.sh, win32-wait.sh |
| **L1 language** | ordos/language | protoc-gen-at's Rust side: words to Request and back from tools.proto's flags and positions; every field that carries a command takes a typed action instead (a Request or a handler name): `KeyBind.command`, `MenuItem.command`, `CommandConfirm.command`, `ClientSwitch.on_release`; `HookSet` already does; `ShellRun`/`ShellIf` removed; the C glue and C generation retired once requests is Rust | none | wave 1 | its generator check and round-trip tests over every command |
| **T1 tests** | ordos entry/regress, tests/ | the regress runner pointed at `ordos-dev`; the 214 lines using run-shell/if-shell rewritten; the recorders for S1/S2/S4/S10 | none | wave 1 | runs the C build green first, then each area's scripts as it lands |
| **S2 pane input** | sessions::input | input.c, input-keys.c (4,079) | S1 | wave 2 | recorded byte streams; input-keys.sh, cursor-test1-4.sh, osc-11colours.sh, capture-pane-hyperlink.sh, capture-pane-sgr0.sh, win32-csi-u.sh, win32-kitty.ps1, win32-whole-sequences.sh, win32-late-replies.sh |
| **S3 objects** | sessions::objects | window.c, session.c, layout.c, layout-set.c, layout-custom.c, resize.c, spawn.c, environ.c, paste.c, names.c, alerts.c, notify.c, job.c, objects.c, sort.c, regsub.c (9,848) | S1, S4, P1 | wave 2 | win32-layout.sh, win32-environment.sh, win32-child-path.sh, new-session-*.sh, new-window-command.sh, kill-session-process-exit.sh, hold.sh, win32-respawn-*.sh |
| **S6 server and clients** | sessions::server | server.c, server-client.c, server-fn.c, server-acl.c, server-low.c, proc.c, tmux.c, cfg.c, file.c, log.c, handover.c, client.c, tmux-protocol.h (10,212) | P1, S5, S3 | wave 2 | win32-basic.sh, win32-test.sh, win32-client-name.sh, has-session-return.sh, win32-has-session.sh, win32-low-trust.sh, win32-file.sh, win32-message-log.sh, win32-detach-exec.sh, win32-unidentified-client.ps1, win32-endsession.ps1 |
| **S7a commands: pane, tab, layout, bar** | sessions::commands | 30 cmd-*.c files (about 5,000) | S5, S3 | wave 3 | the scripts of their verbs (win32-move-pane.sh, win32-close.sh, win32-pane-command.sh, win32-new-window-*.sh, win32-reorder-session.sh, win32-single-window.sh, status-bars.sh, win32-copy-name.sh, ...) |
| **S7b commands: session, client, buffer, message, menu, palette, picker** | sessions::commands | 20 cmd-*.c files (about 3,800) | S5, S3, S8 for menus | wave 3 | palette.sh, palette-pick.sh, win32-palette*.sh/.ps1, win32-set-status.sh, win32-hidden-session.sh |
| **S7c commands: key, option, hook, environment, config, channel, command, ordos, sound** | sessions::commands | 20 cmd-*.c files (about 2,900) | S5, S4 | wave 3 | win32-option-*.sh, win32-key-trace.sh, play-sound.sh, win32-wait.sh |
| **S8a copy mode** | sessions::ui | window-copy.c (5,486) | S1, S3 | wave 3 | copy-mode-test-emacs.sh, win32-pane-clear.sh |
| **S8b status, redraw, menus, popups, clock** | sessions::ui | status.c, screen-redraw.c, menu.c, popup.c, window-clock.c (4,804) | S1, S4, S3 | wave 3 | status-bars.sh, border-arrows.sh, win32-clock.sh, win32-popup-output.sh, win32-option-redraw.sh |
| **S9 terminal client (mirror)** | sessions::tty | tty.c, tty-keys.c, tty-term.c, tty-features.c, tty-acs.c, tty-draw.c (7,299) | S1, S6, P1 | wave 3 | tty-keys.sh, am-terminal.sh, win32-attach-size.sh, win32-tty-*.sh/.ps1, win32-slow-terminal.ps1, win32-sixel-cap.sh |
| **S10 restore and hand-over** | sessions::restore | session-set.c, server-upgrade.c (5,626) | S3, S6 | wave 3 | upgrade.sh, win32-upgrade.sh, win32-restore-set.sh, win32-session-*.sh, win32-background-restore.sh; the recorded v5 stream from the live C release (the cutover bridge) |
| **R1 roles** | roles | started.c, at-programs.c, resident.c, listening.c, running.c, cmd-start-program.c, cmd-role.c, cmd-processes.c, cmd-open-outside.c, register.c (5,723) | S6, P1 | wave 4 | win32-start-program.sh, win32-programs.sh, win32-process-watch.sh, win32-palette-resident.sh, win32-resident-menu.ps1, win32-background*.sh |
| **R2 requests** | requests | server-tool.c, fields.c (2,805; glue.c not ported) | S5, S6, L1 | wave 4 | ordos's tests/requests.rs, tests/events.rs, win32-caller.sh |
| **R3 window link** | window-link | server-window.c, tty-cells.c, tty-at.c, cmd-raise-window.c, dep/at-protocol (3,900) | S6, S1, R1 | wave 4 | ordos's tests/window.rs, at-protocol.sh, win32-cell-size.sh, win32-spare-space.sh, win32-foreground.ps1, win32-global-foreground.sh |
| **R4 flight** | flight | flight.c, key-trace.c, tty-record.c, cmd-key-trace.c, register.c (1,572) | S6 | wave 4 | flight.sh, win32-flight.sh, win32-key-trace.sh |
| **R5 move** | move | conductor.c, server-move.c, cmd-upgrade-server.c (3,232) | every part | wave 4 | win32-upgrade.sh, upgrade.sh, the move's tests; a move from the live C release (the v5 bridge) on a throwaway world |
| **E1 built-ins** | entry | at-defaults.c, register.c (534), key-bindings.c's default tables; the ORD-45 inventory: about 40 behaviours and 8 menus as handlers | S5, S8b, R1 | wave 4 | at-defaults.sh, win32-at-defaults.sh, win32-keep-alive.sh, win32-hidden-text.sh, claude-attention.sh, win32-press.ps1, win32-keys.sh |
| **Final assembly** (integrator) | all | each crate into its piece repo, ordos's entry, anvil's batch | everything | last | every script and Rust test on Windows and Linux; a move from the live release on a throwaway world |

Not in any area: S0 (the skeleton and `core.rs`, `ids.rs`, `events.rs`, `registry.rs`, `draw.rs`)
is the integrator's; an area that needs an interface changed says so through the hub, and the
integrator changes it on `ord-45-rust`.

## 3. How an area window works

- Branch `ord-45-<area>` (lower case, e.g. `ord-45-s1`) off `ord-45-rust` in ordos/sessions; L1 and
  T1 branch in ordos/language and ordos/ordos. Touch only your modules (the table's
  crate::module). Merge `ord-45-rust` in when the integrator moves it.
- Port one function at a time from the C, every behaviour kept (error wording included), checked
  as you go against the C build: the area's recorded cases and its scripts. tmux-rs is a reference
  for a hard function, not a source.
- `cargo check -j 4` on nelsonpc only; builds and tests on upstairspc or nelsonlaptop by load,
  through the hub's remote-build.ps1. Both Windows and Linux (WSL Ubuntu-24.04) where the C
  differs by platform.
- Record on ORD-45 (or the area's own work package, if the hub makes one): what was ported, the
  cases and scripts that pass, each stated difference in one line, what isn't proven.
- Tell the hub "Done:" with the branch and head, or "Stalled on <what>; reap me".

## 4. Integrator rulings (as areas asked; ORD-45's comments have the detail)

- Key codes are `ordos_platform::keys` (generated from keys.h, numbers checked against gcc).
- `ids::Source` is the one numbering of every input the platform delivers; S6's loop decodes it
  and calls the owner (S3's timers are kinds 1-6, `objects::timer`).
- `Core` holds `server: server::State` (S6), `objects: objects::State` (S3), `config_finished`.
- An action is a typed request, a handler's name, or a sequence of actions. Menus
  (`ui::menu::open`), confirm and prompts (`ui::prompt::{confirm, ask}`) take actions or compiled
  answer code, never `%%` text. Copy mode's prompts are handlers.
- The registry carries the world's option defaults (`option_defaults`, S4 applies them) and the
  built-in bindings (`default_bindings`, S5 binds them as defaults at start). E1 fills both.
- `sound play` holds a sound back while the server user option `@agent-sounds-muted` is set
  (S7c): toggle-agent-sounds' replacement for aliasing play-sound to `sound play -s muted`.
- S10 builds the agent resume commands in code (fzt-automate resume-claude <id>; codex
  --no-daemon resume <id>), as reload-app does; `@session-set-resume` and its codex twin go.
- The Rust command role reaches a running server only through the language: `ordos move` is a
  typed OrdosMove request, which the live C requests piece serves (R5 proves it).
- On Windows an attached client's terminal bytes ride its own connection (types 400/401); no
  tty channel; win32-tty-pending.sh retires.
- objects.c's client half (client_become_window and the rest) is S6's; S3 keeps sessions, tabs
  and panes. `screen::colour::Theme` is the one theme type.
- Never commit `target/` (rust/.gitignore).
- Config files (S5): the world reads only home-sync's programs.conf (one `option set` line) and
  test configs; the work Mac's tmux.conf drives the old fork, not ordos (macOS waits for ATT-24),
  and when it joins, its scripted bindings become the same compiled built-ins. So the parser
  keeps a person's command line and a plain config: words, quotes and escapes, `$VAR` and `~`,
  comments, `\` continuations, CRLF, `;` between commands, and `\;` in `key bind` giving a
  sequence. Not ported: `%if`/`%elif`/`%else`/`%endif`, `%hidden`, `VAR=value` lines, `{ }`
  blocks, formats in command text. conf-syntax.sh and win32-conf-syntax.sh retire (a stated
  difference: tmux's config scripting is not the world's); conf-crlf.sh stays.
- `keys::Mouse` carries every field of the C's mouse_event (lb, sgr_type, sgr_b, ignore, ...);
  S2 and S6 use it, no second mouse type.
- The move's record (R5; kb ordos-no-generated-json-files, which replaces ordos.md 4's
  roles.json): a build's role record lives inside its executable, never in a file beside it.
  The move reads the new build's record by running `<new exe> version --record` (one call for
  all its roles) and compares it with what each running role reports about itself: ordos.exe
  hands every role it starts its own inputs hash and tag from its build's record and reports
  them to the world (`role report`), and `role list` answers them (Nelson, 2026-12-04; kb
  move-decides-role-needs-moving; ORD-104). Nothing is read from the folder a role was started
  from, and no folder decides whether it moves. It writes and reads no roles.json. A test that
  moves onto a folder holding only a copy of the dev binary therefore has a real record, and
  only the processes whose reported hash differs move (none, for an identical copy, besides the
  sessions process when `-c sessions` asks for it).
- A move carries at-terminal windows (CLIENT_CELLS), tools and command clients. A client with a
  terminal descriptor of its own (a plain attach to the live C release) fails the move, as the
  C's failed tty_init did, and the old build carries on; no reader for a second terminal channel
  is built, since the cutover's bridge (ordos.md 5.4 step 2) detaches every such client first
  (the laptop mirror's, window-shot's). R5's v5 proof includes a world with one attached.
- **Temporary, goes with the bridge:** the client parses a command line on its side (a mistake
  is told before any server is reached) but sends the words as msg_command's argv
  (`dispatch::encode_argv`), which the C's server and this build's both read, so a PC that
  installs the first Rust release before its move finishes keeps its typed commands against its
  C server. Decision 4's end state is unchanged: when the bridge goes (5.3.3), the client sends
  the typed Batch again (`encode_command`).
- **The set lands with the pieces' tests off** (Nelson, 2026-12-06: the Rust in now, broken or
  not): in the assembly, each piece's crate and ordos's entry set `autotests = false` and
  `test = false` on their targets, so the batch builds them and runs none; ord-45-rust keeps
  them, and they come back on in the pieces as the fix windows finish.
- Test hooks live in the dev binary (`ordos-dev`, entry/src/main.rs) and nowhere else:
  `ordos_test_fault` (the crash scripts start a thread at it by its PDB name, where the C's tests
  used xstrdup), the ORDOS_PROGRAMS_TABLE role stand-in, and `--stacks PID` (the runner's dump
  of a stuck server's threads, with ORDOS_SYMBOLS). Final assembly checks that the release
  ordos.exe has none of them (its PDB has no `ordos_test_fault`, its strings no
  `ORDOS_PROGRAMS_TABLE`, `ORDOS_SYMBOLS` or `--stacks`).
- An abort in the Rust is std's `__fastfail(FAST_FAIL_FATAL_APP_EXIT)` (status 0xC0000409,
  code 7), where the C's abort ended in an access violation; the crash log records the fault it
  saw (fail-fast 7) and crash-log's abort case expects that. A stated difference: the log names
  the real cause, never one copied from the C.

## 5. Final assembly (the integrator's; written 2026-12-06)

The conversion lands as **one anvil set**: one pull request in each repo below, linked as a set,
so anvil builds ordos's tree once with every branch in place and lands them as one world event,
ordos's Cargo.lock moving last (kb world-queue-batches-one-event, world-sets-whole-no-edge). No
piece lands alone: a Rust piece beside a C piece doesn't link (the C pieces share headers and
`ordos-build`, the Rust share `Core`). Nothing outside the set depends on a piece crate (ordos's
lock: only the pieces and at-tmux name them).

### 5.1 Which crate replaces which C

| Repo | Its C now | Becomes | Notes |
|---|---|---|---|
| ordos/platform | 97 C files, `ordos-build` (the C pieces' build helper), `wer/` | `rust/platform` at the root as `ordos-platform`, `rust/platform/wer` as `wer/` (ordos-wer.dll) | `ordos-build` goes: no C piece is left to build |
| ordos/sessions | 157 C files, CMake, the C regress | `rust/sessions` at the root as `ordos-sessions` | docs/ stays; the C regress scripts go (T1's branch replaces them in ordos) |
| ordos/roles | 10 C files | `rust/roles` as `ordos-roles` | |
| ordos/requests | 3 C files | `rust/requests` as `ordos-requests` | |
| ordos/window | `link/` (C, crate `ordos-window`) beside the window app | `rust/window-link` (crate `ordos-window`, the piece's name since 2026-12-06) into `link/` | the window app (rioterm) is untouched; it uses the language's Rust only |
| ordos/flight | 5 C files | `rust/flight` as `ordos-flight` | |
| ordos/move | 3 C files | `rust/move` as `ordos-move` | |
| ordos/language | `gen/c`, `src/at_protocol.c`, the C build in `gen/rust/build.rs` | branch `ord-45-l1-language` merged to main: the C goes, `gen/rust`'s build.rs only reads the language's commit (`VERSION`) | the window's C link was the C's last user besides the pieces |
| ordos/ordos | `entry/` = at-tmux (C `tmux_main`, `defaults/` C built-ins, its regress) | `rust/entry`'s library into `entry/` as `ordos-entry`; `src/main.rs` calls `ordos_entry::run` where it called `at_tmux::run`; T1's `ord-45-regress-scripts` merged | below |

Every workspace-internal dependency (`ordos-sessions = { path = ... }`) becomes the piece's git
repository named alone, no tag (kb world-components-no-version-pins), as ordos names every
component today. The workspace's own Cargo.lock and `rust/` folder go from ordos/sessions; each
piece repo keeps its crate at the root, as the C crates sit now.

### 5.2 ordos's entry

- `ordos_entry::run(args, world_file, programs)` (done 2026-12-06) replaces at-tmux's `run`,
  `set_world_file` and `set_programs`: it names the world file, hands in the program table,
  registers every piece and the built-ins, sets flight's client hooks, then runs
  `ordos_sessions::server::command(args)`. The dev binary runs through it too.
- **ordos's side** (branch `ord-45-assembly` in ordos/ordos, made from the regress-scripts branch
  merged into main): `entry/` holds the Rust entry (its C, `defaults/`'s C and `build.rs` gone;
  `ordos-256color.terminfo` and `docs/` kept); `main.rs` calls `ordos_entry::run` through
  `entry_run`; the record and `ordos version` name `ordos-entry` where they named at-tmux; the
  bare command names (nouns and one-word commands, the hard links) come from the language's
  command table (`at_language::words::COMMANDS`, a build-dependency), where at-tmux's build
  exported `DEP_TMUX_COMMANDS`; the regress runner runs `ordos-dev` (`CARGO_BIN_EXE_ordos-dev`)
  and the entry declares it as a `[[test]]`.
- **The server-start words are gone** (done 2026-12-06): the Rust starts a server as
  `<world file> [-v] -D -S <label>` (platform's `launch_server`, the move's `handover::words`),
  which ordos.exe's dispatch already sends to the command line (`-D` names no role), as the C's
  `"<exe>" -D` did. `SERVER_WORDS`, `set_server_words` and the unused `server_command` are
  deleted; nothing set them.
- **The dev binary's test hooks stay out of ordos.exe** (section 4's ruling). The program-table
  variable was read in the library; it is now read in the dev binary's main and handed in, so
  the library names no test variable (done 2026-12-06). The release check is a test in ordos
  (`tests/no_test_hooks.rs`), which the batch's build of ordos's tree runs: it reads the ordos.exe
  that build made (`CARGO_BIN_EXE_ordos`) and the PDB beside it and fails on `ordos_test_fault`,
  `ORDOS_PROGRAMS_TABLE`, `ORDOS_SYMBOLS` or `--stacks`. A debug build carries every name a
  release does, and more, so the check on it covers the release.

### 5.3 Order: at-update's world never meets an ordos without the bridge

at-update installs the newest ordos release and runs `ordos install`, which moves the running
world (kb at-update-no-special-ordos). The first release with the Rust pieces is the set's own
release (the prebuild the batch tested, kb world-release-built-once-by-prebuild), and that build
holds the bridge (sessions' v5 reader, the window's and requests' old parts), so the first Rust
build any PC meets can read the C it replaces. What has to hold around it:

1. **The bridge reads the last C release.** The set's batch runs the move from the C release
   then published (R5's v5 proof: a throwaway world on the installed release, an at-terminal
   window attached, tools and command clients, moved to the batch's ordos.exe) on Windows and on
   Linux. A C release landing after the last proof changes what the bridge reads, so the proof
   runs on the batch, not once beforehand.
2. **No C release after the set lands.** The C leaves main in the same event, so none can follow.
3. **The bridge stays until every machine's world runs Rust.** A PC that was off (nelsonlaptop
   roams) installs only the newest release when it returns, so every release carries the bridge
   until each machine that runs ordos (the home PCs and the Linux work laptop; the Mac waits for
   ATT-24) has reported a move onto a Rust build (`search logs`, at-update's install lines).
   Removing it is the first of the improvements, gated on those reports.
4. **A failed move leaves the C running.** The move's rule (section 4): a client it can't carry
   fails the move and the old build carries on; at-update's install reports the failure and the
   PC stays on the C until the fix's release.

### 5.4 Steps

1. Regress to 69 of 69 on Windows and the Linux scripts on Linux; the Rust tests on both.
2. The move-nowait port (ORD-64) merged; rs-regress's R5 pass, including the attached-window case.
3. Open the set: the nine pull requests of 5.1, each the crate moved to its repo's root with its
   C removed, and ordos's with the entry, T1's scripts, `tests/no_test_hooks.rs`, and the
   language named by repository alone.
4. anvil builds the set; the batch runs ordos's tests, the regress, and the bridge proof of 5.3.1.
5. The set lands as one event; at-update delivers it; each machine's move is read in its logs.

### 5.5 After the set lands

- **The piece repos are the code.** ord-45-rust stops taking changes once the set lands: a fix
  is a PR in the piece repo it touches (a set when it touches several, kb pr-sets-every-layer),
  landing through the world batch like any component. Its fix is written against the piece's
  own crate, which is this workspace's crate, formatted, with its manifest standalone.
- **Tests come back piece by piece.** A piece's tests go back on (drop `autotests = false` and
  the `test = false` lines from its Cargo.toml) in the PR that makes them pass, so the batch
  runs them from then on. ordos's entry tests (events, requests, window) and the regress runner
  likewise, in ordos.
- **A developer workspace across pieces** is a local `--config` patch of each piece's git URL
  to a local checkout (as docs/assembly's trial did), never a committed path dependency.
- **Carried over from ord-45-rust after the cut:** the caller-pane fix (84de5ac1, sessions'
  find.rs and server/client.rs), ported as a sessions PR.

