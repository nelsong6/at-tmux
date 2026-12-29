# Claude Code Project Notes — tmux-windows

Read [AGENTS.md](AGENTS.md) for the required live-terminal preparation and manual
testing handoff. Interactive changes must be ready in the existing terminal
before reporting completion.

## Staged runtimes

Keep staged runtimes outside both the repos directory and build output, as
described in `AGENTS.md`.

## MSYS2 / Git Bash Shell Quirks

### Ending test servers

Never end tmux.exe by name (`taskkill //IM tmux.exe`, `Stop-Process -Name tmux`): on a desktop that also ends at-terminal's live server and every window open in it (HOMECFG-97). End only the tmux running from this checkout's `build` folder, before a rebuild (the linker fails with `LNK1104: cannot open file 'tmux.exe'` while it runs):

```bash
bash regress/win32-stop-build.sh
```

### Single-slash flags

MSYS2 converts single-slash flags (`/F`) passed to native commands into paths (`F:/`). Write them with **double slashes** (`//F`).

### MSYS2 path conversion

MSYS2 converts Unix-style paths passed to native Windows executables. This affects:

- Relative paths like `regress/conf/foo.conf` may become `C\:/src/tmux/regress/conf/foo.conf`
- The escaped colon (`C\:`) has a literal backslash before the colon
- Code checking `path[1] == ':'` for Windows drive letters must also check `path[1] == '\\' && path[2] == ':'`

### Test temp variables

Never use `TMP` as a shell variable name in test scripts — it shadows Windows `%TMP%` and causes `GetTempFileName()` ACCESS_DENIED errors in child processes. Use `OUT` instead.

## Build Commands

```bash
# Debug build (from Git Bash)
bash regress/win32-stop-build.sh
powershell.exe -NoProfile -Command "& { cmd.exe /c '\"C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvarsall.bat\" x64 >nul 2>&1 && cmake --build C:\src\tmux\build --config Debug' }"

# Run tests
TEST_TMUX=./build/Debug/tmux.exe bash regress/win32-run.sh win32-basic.sh
```

### The cargo build

at-terminal and at-tmux are one program (ATT-49): at-terminal's build takes this repo as
a Rust crate at a pinned commit, and its binaries are the roles of the one artifact. The
crate is `Cargo.toml`, `build.rs` and `src/`: build.rs compiles the sources
`CMakeLists.txt` lists (read from it, so the two builds can't drift) and the C libraries
under `dep/`, each at the commit `dep/vendor.sh` pinned and committed with it, so every
machine builds the same with no vcpkg; `tmux.c` keeps the program as `tmux_main`, which
`src/lib.rs` calls. `cargo build -j 4` here makes a `tmux.exe` for the tests
(`TEST_TMUX=target/debug/tmux.exe`, with `conpty.dll` and `OpenConsole.exe` copied
beside it). Changing a pin (a port's REF, or vendor.sh's for libevent and utf8proc) means
running `sh dep/vendor.sh <name>` and committing what it wrote; build.rs refuses a
vendored copy whose commit isn't the port's.

The crate builds on Linux too (ATT-55), for the Linux laptop (Kubuntu, glibc, x86_64):
`cargo build` makes `target/debug/tmux` (`TEST_TMUX` for the `regress/*.sh` that aren't
`win32-`), with no system libraries but glibc's (libresolv, libm). build.rs compiles
`CMakeLists.txt`'s `TMUX_SOURCES` (the same list autotools builds) with
`platform/osdep-linux.c`, `platform/osdep-linux-keys.c` and the compat files configure picks there (its
`TMUX_LINUX`), and includes `config/linux.h` in every file: configure's answers on that
machine, captured once from `./configure --enable-utf8proc` (the file says how to
refresh it). terminfo is the built-in xterm-256color table and `tparm`
(`platform/win32/win32-terminfo.c`, no Windows API) as on Windows, selected by
`TMUX_BUILTIN_TERMINFO`, so no ncurses; the autotools build still links ncurses.
libevent's Linux backends (epoll, poll, select) and its configuration
(`dep/libevent/linux/`) come from `dep/vendor.sh libevent` run on Linux, configured
without signalfd (libevent's main branch would block tmux's signals, and panes and jobs
would inherit the blocked mask, so a killed session's programs never got SIGHUP); it writes
the configuration of the OS it runs on and keeps the other's; each carries the commit it
was configured at, and build.rs refuses one that isn't the vendored commit. macOS waits
for ATT-24: build.rs stops there, saying what it needs (`fn macos`).

## Test Suite

The tests run on every PR that changes the code, and a failing one keeps the change from the PCs (PIPT-21; Nelson lands one anyway by saying so, through `pull-request merge`). `CMakeLists.txt` registers them with CTest, which pipeline-templates' `cmake` suite runs after building the `ci` preset on upstairspc's runner, four at a time, each through Git Bash and `win32-run.sh`. Each test has a folder of its own, `t/<name>` in the build folder (`regress/win32-stage.cmake`), holding its own copy of the `tmux.exe` it runs and what it needs beside it (the PDB, `conpty.dll` and `OpenConsole.exe` for the `conpty-` set, or for the crash log test a package with the build's PDB moved beside the exe), and a `TEMP` of its own; `TEST_BUILD` names that folder, so `win32-run.sh` checks and ends only its processes. The tests that bind a global key take turns, since one is registered for the whole desktop. On a PC, `ctest --test-dir <build> -C Release -R <name>` runs one. The scripts in `regress/`:

- `win32-message-log.sh` — failed launches keep their caller errors and make no pane, failed program exits are recorded as standard log lines in tmux's log (`ORDOS_LOG`; AHT-204), and that history survives server shutdown and rotates to `.old` (TMUX-41)
- `win32-run-shell-background.sh` — a `run-shell -b` started by a command-line client, a config file or a hook puts its output and failed exit in the message log (the failure in tmux's log too), never into whichever pane is current, even with a client attached; one started by a key press shows in that client's pane, and one with `-t` in its pane (TMUX-101)
- `win32-basic.sh` — core session/window/pane operations
- `win32-low-trust.sh` — a client below the server's integrity level (an agent run at Low; `win32-low.ps1` starts a program at Low, its TEMP a folder labelled Low) reaches the server through its second discovery pipe, the one labelled Low, and may run only what `server-low.c` allows: reads (`display-message`, `list-*`, `show-options`, `has-session`, `capture-pane -p`) and the window and pane state the agent tools keep (their own `@` options, checked by what each holds, `monitor-bell`, `set-window-status`, `play-sound`, `wait-for`, `if-shell -F` and `source-file`, whose commands are checked in turn); it is refused `run-shell`, `new-window`, `save-buffer`, `send-keys`, a `#()` format (and one an option holds runs no job), `set -g`, and an option the built-in bindings run as a command (`@at-menu`), each with an error naming it; a normal client is unaffected, and a client at Low has every right on a server at Low
- `win32-at-defaults.sh` — the at system's settings are built in (`docs/built-in-settings.md`, TMUX-210): a server reads no `~/.tmux.conf`, starts with them (windows from 1, no prefix, Ctrl+B and Alt+Tab opening the at menu), returns to them on `set -u` (`toggle-bypass-label` hides the label again, `toggle-agent-sounds` holds `play-sound` back and keeps bells from the terminal, then lets both through again, GLC-49), a test server has none of the at server's (no Win+`, no session set), every server reads home-sync's`programs.conf` (the `system-session` alias) while only the at server runs its `@at-programs-start`, which`run-shell -C` does start (AHT-193), and, through a real attached client, a plain drag selects and copies text over a program that asked only for clicks (mode 1000) while one that asked for drags (1002) gets them (TMUX-227), a Ctrl+click reaches a program that takes the mouse, selecting its pane, and still swaps a plain pane with the active one (ATC-241), and a program's OSC 8 link reaches that client as a hyperlink, so at-terminal opens it on Ctrl+click and a plain click opens nothing (ATC-154), and a program's copy (OSC 52) reaches the terminal through that server and the one whose pane the client runs in, each keeping it as a paste buffer (TMUX-256)
- `win32-claude-swarm.sh` — multi-session concurrent usage
- `win32-format-strings.sh` — `#{...}` format engine (171 assertions)
- `win32-conf-syntax.sh` — config file parsing (21 files)
- `win32-pty-close.sh` — closing four consoles producing output leaves the server responsive and releases its workers before freeing them (tested with both Windows' console and packaged ConPTY)
- `win32-move-pane.sh` — `export-pane` and `split-window -M` move a running pane to another server: its program keeps running with the screen it had, takes the new pane's size and input, outlives the server it came from and closes the pane when it exits; the old server's pane options stay behind, and the pane left there is dead and names the server that took it. A move to a process that isn't there leaves the pane running, and a file that isn't a pane makes none (AHT-165: `tmux-throwaway show` drew a test server's window through a nested client, which redrew it wrong; run beside `conpty.dll`)
- `win32-keys.sh` — key handling (13 tests, tests effects not raw codes)
- `win32-csi-u.sh` — a key in the kitty keyboard protocol's short form (`ESC [ 27 u`) is read as that key, not as `M-[` and typed text; the numeric keypad's private use numbers (`ESC [ 57414 u`) are read as keypad keys, keypad Enter runs a PowerShell line, and one tmux has no key for (F13) is dropped rather than typed into the pane (TMUX-177) (client in a pane of a second server)
- `win32-late-terminal.sh` — `terminal-features`, `terminal-overrides` and `extended-keys` set after a client attached reach it at once, and setting them again sends the kitty keyboard request no second time (TMUX-157: a config loaded after the first attach left Ctrl+Tab dead until the window reopened)
- `win32-detach-exec.sh` — a client started by `detach-client -E` has the same terminal features as the one it replaced, in a pseudo-console (TMUX-161: the replaced client stays alive and the terminal's first reply went missing, so the new client lost `clipboard` and `sixel`)
- `win32-has-session.sh` — exit code validation
- `win32-key-trace.sh` — the key trace names where a key stopped: pressed and never read, taken by a menu, or stuck going into a pane whose console stopped reading (`win32-suspend.ps1` suspends the console), each with its message and recovery (TMUX-131); a key its pane answers shows when, and one answered more than 25 ms after it went down, past the typing budget, is told with its steps (TMUX-252)
- `win32-pane-command.sh` — `#{pane_current_command}` names a pane's shell, then a program the shell starts, then the shell again once it ends, and a second pane apart from the first, while only the first answer for a pane walks its processes on the server's thread: the rest come from names a thread of their own keeps (TMUX-266: across 48 panes that walk held the thread, and every key, for 135 ms)
- `win32-file.sh` — `source-file`, `load-buffer` and `save-buffer` from a second client finish, keep the bytes, and fail with exit 1; relative config paths work from a client's folder containing spaces and punctuation; stdin from a pipe or a file reaches `source-file -`, `load-buffer -` and `split-window -I` byte for byte and as it arrives, an unreadable stdin exits 1, and a stdin nobody closes doesn't hold a client whose server has gone (before TMUX-137 stdin read as empty and exited 0)
- `conf-crlf.sh` — LF and Windows CRLF continuations give the same options when sourced, parsed without execution or loaded at startup; literal carriage returns stay intact and errors report physical line numbers (also runs on Linux and macOS)
- `win32-strftime.sh` — a `%` sequence Windows' `strftime` doesn't know (`%Q`, `% -`, a trailing `%`) is printed as written and the server keeps running (it ended the server before TMUX-37), and the format is recorded once in `show-messages`
- `win32-tty-pending.sh` — tty channels no client claims (`win32-tty-channel.ps1` opens them through the discovery pipe) are closed when 16 already wait and once 30 seconds old, and the server keeps running (before TMUX-229 both closed the socket with the C runtime's `close()`, which ended it)
- `win32-char-width.sh` — tmux counts an emoji 2 columns as the terminal draws it, past U+FFFF too, with `codepoint-widths` reaching those, and narrow, combining and private-use characters as before (TMUX-159)
- `win32-clock.sh` � clock mode draws in all four `clock-mode-style` values and the server keeps running (the 12-hour styles ended it before TMUX-43); the 12-hour hour is padded with a space and its AM or PM is right at 12 AM, 12 PM and a one-digit hour on either side, as text and as large digits (the server's `TZ` sets the hour, the client runs in a pane of a second server, since `capture-pane` can't read clock mode)
- `win32-respawn-failed.sh` — a pane whose respawn can't start its program reads as one whose program printed why and exited 1: the reason above the "Pane is dead (status 1, …)" line, `#{pane_dead}` 1, `pane-died` run, and `remain-on-exit` keeping or closing it (before TMUX-62 a second failure left it blank and not dead); and it stays usable: another respawn, `capture-pane -P` and `send-keys -R` work on it and the server keeps running (before TMUX-61 the next respawn ended the server)
- `win32-respawn-hold.sh` � a respawned pane goes on showing what it showed until its new program first puts something on the screen, then shows that in one step: a title and the alternate screen keep the old picture, and a program that ends without drawing shows remain-on-exit's line, not the old picture (TMUX-193: the pane was erased at once, so every at-claude update and home-sync restart flashed it blank; client in a pane of a second server)
- `win32-process-watch.sh` — the server sees every child it starts exit: 70 jobs at once, rounds of overlapping jobs that end oldest first, and a job and a pane started beside a program that keeps running (before TMUX-54 a table of 64 filled up and popups, jobs and panes stayed open after their program ended)
- `win32-environment.sh` — changes to global and session environments reach background commands and pane pipes, including PATH lookup through a directory with spaces, removed variables and Unicode values; new panes receive the same values, except PATH in a window or pane made from the command line, which takes the PATH of the shell that ran tmux, as upstream tmux does (TMUX-80, TMUX-203)
- `win32-child-path.sh` — direct pane and pipe programs resolve through their child environment's PATH, including directories with spaces, session overrides and removed paths (TMUX-86)
- `win32-crash-log.sh` — run on the signed package: a server started through a junction that then moves to the next release, faulting in its own code (`win32-crash.ps1`, a thread started on `xstrdup`), writes a `ordos-crash-<pid>.log` naming function, file and line from the `tmux.pdb` beside the exe, with none at the build path stored in it (TMUX-114); then `abort()`, a bad C runtime argument and a true fail-fast (`__report_gsfailure`), whose log `ordos-wer.dll` writes from Windows' error reporting (TMUX-150; `docs/flight-record.md`)
- `win32-layout.sh` — pane dimension verification (7 tests)
- `win32-control-client.sh` — complex pane operations, and a `-C` client's replies, subscriptions and exit (9 tests)
- `win32-popup-output.sh` — a pane changing behind a popup (erasing to the end of a line or the screen, deleting or inserting characters, scrolling part of its screen, overwriting half a wide character) leaves every popup row and its border alone and still changes beside the popup; a wide character of its own colour across the popup's edge no longer stops the server (TMUX-103; also run beside `conpty.dll`, which is what passes the delete and insert through to tmux)
- `win32-attach-size.sh` — a client attaches at its console's size when the console is resized between identify and attach (runs the client in a pseudo-console via `win32-pty.ps1`)
- `win32-cell-size.sh` — a window takes the cell size its client's terminal answers to CSI 14 t, which arrives after the client attached: the client sizes no window until then, so a program reading CSI 16 t gets the real cell, for a window the client resizes and one whose cell is all that changes (AHT-129: an at-claude preview drew its avatars for tmux's default 16x32; the client runs in a pseudo-console whose host answers as a 10x20 terminal)
- `win32-client-name.sh` — two attached clients each have the name `client-<pid>`, since every Windows console reports the tty `CON`: `display-message -c`, `refresh-client -S -t`, `switch-client -c` and `choose-client`'s Enter reach the client named and no other; `#{client_tty}` stays `CON` (before TMUX-119 both were `CON` and all of these reached whichever attached first); and choose-client, rebuilt while a client has connected but not yet identified itself (so has no name; `win32-unidentified-client.ps1` holds one), keeps the server running (before TMUX-233 sorting the clients by name ended it). `win32-upgrade.sh` checks the name survives `upgrade-server`
- `win32-wrap.sh` — a row a pane wrapped reaches the client's console whole (the client runs in a pane of a second server, whose copy shows what it drew)
- `win32-hidden-text.sh` — `pane-hidden-text` draws as blanks the first of its texts a row starts with after any spaces, and nothing else in the row or elsewhere; a row that stops matching shows every cell, the ones its program left alone too, and one that matches again hides it; `capture-pane` still reads it, and unsetting the option shows it (TMUX-183; outer-server pattern as above)
- `win32-pane-clear.sh` — clearing either side of a split preserves the other pane and native border in an attached Windows client, even when terminal features request DECSLRM margins; console output cannot preserve those margins, so Windows always uses bounded clear operations
- `win32-sixel.sh` — a sixel image a pane prints reaches the attached client's terminal as a sixel, not the "SIXEL IMAGE" text placeholder, and still does after the client resizes: the Windows console reports no pixel size, so the client asks its terminal (CSI 14 t) when it starts and after each resize, keeping its cell size meanwhile (TMUX-190; outer-server pattern as above, run beside `conpty.dll`)
- `win32-late-replies.sh` — no terminal reply reaches the pane as keys, whole or in pieces, late or after an `upgrade-server` handover: a reply that comes after the one the client used (the pixel size, XTVERSION, primary and secondary device attributes) is dropped; one in pieces waits for its rest (a piece only a reply starts with always, any other within five seconds of the last query or reply, a lone Escape there 100 ms), the key timer reading what has come before it decides; one whose rest never comes is dropped; the end of a reply whose start was lost (text ended by ST, digits ended by t, c, R or n) within those five seconds is dropped; and the theme (CSI ? 996 n) is asked alone, after the pixel size and XTVERSION, and still learned (TMUX-258: over SSH to a Windows PC the console there sent the client's queries twice, broke replies into pieces 15 to 83 ms apart, and lost the theme answer with the seven bytes after it, so at-claude's message boxes got "|tmux 3.6a-win32", "4;2534t" and "2\\"). The late answers go straight into the client's console input with `win32-console-input.ps1`, past the pseudo-console's parser, and each piece goes in only once the server's `-vv` log says it has read the one before and waits for its rest, so no case depends on how fast the PC is; outer-server pattern as above, run beside `conpty.dll`
- `win32-sixel-cap.sh` — each pane keeps 20 sixel images of its own: two panes of 20 keep all 40, a pane's 21st frees its own oldest and none of another pane's, and the alternate screen has 20 of its own, freeing none of those the main screen put aside, which come back when it is turned off (TMUX-197: the 20 were for the whole server, so at-claude windows freed each other's avatars; outer-server pattern as above, run beside `conpty.dll`)
- `win32-placed-images.sh` — an image a program places with the kitty graphics protocol (APC G, `a=T` with an ID, in one piece or chunks) is kept by tmux until the program deletes it (`a=d`): text beside it sends nothing, and text written over it, its rows cleared or the screen cleared draw it again; the same ID placed elsewhere replaces it, a scroll moves it with its row, a synchronized update's redraw includes it, `a=q` answers OK or ENOTSUP, and `upgrade-server` carries it, while a sixel image still goes when its row is cleared (TMUX-212: tmux freed an image on any clearing of its rows, so at-claude had to predict when and draw it again; outer-server pattern as above, run beside `conpty.dll`); a virtual placement (`a=T` with `U=1`) draws nothing itself, and each Unicode placeholder the program writes (U+10EEEE, its foreground the image ID, two diacritics the image cell) draws that cell, is a blank in `capture-pane`, and since the position is the text's, text over one takes only that cell, a resize keeps them, a scroll moves them with their rows and `upgrade-server` carries the placement (TMUX-215: tmux freed every image on a resize, the last way tmux's list of image positions fell out of step with the grid, ATC-84); and the test plays an at-terminal (`docs/at-protocol.md`, TMUX-217): a hello of another version is told so on one line and keeps sixel, one of `#{at_protocol_version}` is sent the picture once and placements where sixel was, and a drop when the image goes; a second window placing the same image ID is sent a picture of its own, and closing it drops only that one (TMUX-222: at-terminal knew pictures by the program's ID, so every at-claude window showed whichever window's avatars were drawn first)
- `win32-spare-space.sh` — a program in a pane asks for at-protocol spare-space above a row of its pane (`docs/at-protocol.md`, ATT-37), and a client that speaks at-protocol is told the screen row it comes to, once each time it changes: nothing to a terminal that hasn't said hello, nor on a redraw that changes nothing, and the request is no pane title; a status line on top moves it down, one at the bottom doesn't; a pane beside it is none, one above it moves it down by its rows and border; the program moving it or asking for none, a row past the pane's last (none), another window with no request (none) and back; `upgrade-server` carries it, and a respawned pane's new program hasn't asked (outer-server pattern as above, run beside `conpty.dll`)
- `win32-background.sh` � each window is dealt an ambience effect (`@ambience-effect`, `docs/at-protocol.md`, ATT-43) when first shown to a client that speaks at-protocol and has sent its `effects`: nothing before the hello or the list, distinct effects while there are enough, then the least used, a `new-window -d` window only once shown; the client is told the effect on each window switch and when the option is set, nothing on a redraw that changes nothing, and no window is dealt twice; a new list replaces the last and a new hello keeps it. `win32-background-upgrade.sh`: `upgrade-server` carries the effects, a new hello is told its window's, and a list sent before that hello counts. `win32-background-restore.sh`: the session set saves the effect in a field of its own (version 3), `restore-set` and `reopen-window` set it again, and a version 2 snapshot still restores. The three share `win32-background-lib.sh` (outer-server pattern as above, run beside `conpty.dll`), which ends its own pseudo-consoles once its servers are killed, since one sometimes outlived them (TMUX-265)
- `win32-option-redraw.sh` — setting a user option (`set -g @x`, `set-window-status`) or an option only the status line, borders and title read (`status-right`) redraws what shows it and leaves pane contents alone: no pane text, sixel image or erase in a pane's rows reaches the client (TMUX-198: every `set-option` redrew each client in full, so Claude's `@claude` hook flashed every image), while the status line, a border's status line, format border styles and the terminal title still update; a pane whose format `window-style` now gives other colours is drawn again, image and all (outer-server pattern as above, run beside `conpty.dll`)
- `win32-linesize.sh` — a double-width or double-height line (DECDWL, DECDHL) wraps at half the pane's width and DECSWL restores it, in the pane and as the client draws it (outer-server pattern as above). That the terminal shows the rows at double size is checked by eye in Windows Terminal (`window-shot`), since no capture reports a row's size
- `win32-palette.sh` — `display-palette`'s rows and what a pick runs, an alias's `command-alias-tags` added to its row's tags (TMUX-196), the picker's stderr being the popup's console (an invalid handle before FZT-75), and a failing picker (not 0, nor 130 for a cancel) keeping the popup open until a key; `display-palette -b none` giving the picker the border's cells; a folder of windows colouring each name as the window bar does for its Claude state, as SGR codes, with the current window's in brackets (TMUX-205); `win32-palette-pick.ps1` stands in for fzt, and keys reach the pseudo-console client with `send-keys -K`
- `win32-palette-resident.sh` — `display-palette -S` draws each palette from one program that stays running (`start-program -S` starts it ahead of the first, once): its arguments, the rows, keys (Escape as CSI 27 u), a smaller terminal's size and tmux closing it reach it, what it draws shows in the popup, and its pick runs; a program that ends takes its palette with it, saying so until a key, and the next palette starts another; one that says a new release replaced it is ended and another started at once; `display-picker` gives the same program a script's piped rows and its folder, prints its pick and exits with its status, 0 or 130 (FZTA-25; `win32-resident-menu.ps1` stands in for fzt-automate --serve; outer-server pattern as above)
- `win32-close.sh` — `close-pane`, `close-window` and `close-session` send a pane's programs the console close event, as closing a Windows Terminal tab does (`kill-*` ends them with none): one that handles it finishes its handler, a program the pane's shell started gets it too, and one that ignores it keeps its window, `#{window_closing}` and `#{pane_closing}` 1, until Windows ends it about five seconds later; remain-on-exit, `on` or `relaunch`, keeps no closed pane, a dead one goes at once, `-a` closes all but the target, `reopen-window` brings a closed window back with every pane, `close-session` opens no keep-alive window and only unlinks a window linked elsewhere, and `upgrade-server` waits for a closing pane; prefix `&` and `x` and the window and pane menus close (TMUX-204; `win32-close-watch.ps1` records the events, run beside `conpty.dll`)
- `win32-keep-alive.sh` — a session with `keep-alive-window` set opens that window when its last one goes by kill-window, the shell exiting or move-window, and still ends by kill-session or when the replacement's program exits within a second
- `win32-reorder-session.sh` — `reorder-session` moves a session to the front, the back, one place either way, or before or after a named session in the sessions row (the `S:` loop's index order); a bad place changes nothing, and a session made afterwards goes at the end
- `win32-hidden-session.sh` — `new-session -H` makes a hidden session: the `S:` loop and the sessions row leave it out and don't count it (one session and a hidden one draw no row), a client on it shows the first visible session of its group as current, a target naming no session never picks it, its window choice is its own, and `#{session_hidden}` says which it is (TMUX-237: window-shot's off-screen terminal attaches to one, so taking a picture changes nothing on screen; client in a pane of a second server)
- `win32-set-status.sh` — `set-window-status` and `set-session-status` set a window's Claude state (the window option `@claude`, its tab color) by hand: `working` and `waiting` set it, `done` unsets it, anything else is refused; the session form sets every window in its session and no other ; the current window and session are marked by brackets alone, so colour is only the state's (TMUX-67, TMUX-147)
- `win32-single-window.sh` — the window bar shows every window while they fit and, once they don't, the current one with the window either side, or the current one alone when those don't fit either, following the current window; `toggle-single-window` shows only the current one however many fit, and every one again (TMUX-202); whenever windows are left out, `◀ N` and `N ▶` count them on each side, and a side with none has neither (TMUX-205; client in a pane of a second server)
- `win32-copy-name.sh` — `copy-window-name-to-clipboard` and `copy-session-name-to-clipboard` put the name in a new paste buffer and the client's terminal clipboard (OSC 52), of a window named by `-t` or the client's current one, and copy nothing with no client attached or a window with no name (TMUX-200); the client runs in a pane of a second server with `set-clipboard on`, whose paste buffer is what the clipboard received (before TMUX-201 that buffer held freed memory)
- `win32-caller.sh` — a program in a background pane can target its own window with `{caller}`, and `play-sound` rejects a missing file and records a sound held back with `-s` in tmux's log at `info`, never `error` (TMUX-168, TMUX-169)
- `win32-session-offer.sh` — a server offers the snapshot an earlier server of its name left in a menu on the first client to attach (pseudo-console client, keys by `send-keys -K`): Enter rebuilds it in place of the fresh session, which stays if it is `primary` and the set has none (sessions in the sessions row's order, as made or as reorder-session left it, not by name; a zoomed window zoomed with its layout; each session's current and last window), Escape archives it, a server no client showed is archived without an offer, `restore-set` rebuilds an archived snapshot beside the sessions there, a set saved before this sign-in comes back with no client and no offer with the first client on the session it showed, and one that can't finish leaves the fresh session and is offered next rather than run again (`@session-set-signin` stands in for the sign-in time)
- `win32-session-hold.sh` — an at server (socket name ending in `-at`, its desktop keys unbound by its config; takes turns with the tests that bind global keys) whose `@session-set-ready-file` (set in programs.conf, read as the server starts) can't be read holds the restore of its previous set and `@at-programs-start` until it reads, with `#{server_restore}` saying `waiting for the NAS` and empty once the restore is over, showing an attaching client the Waiting for the NAS menu: Escape closes it and the hold goes on (a later client sees it again), the file appearing restores the set and runs the starts, and with no file named nothing is held (AHT-206); Restore now (Enter) has no test since its check failed at random (TMUX-265)
- `win32-programs.sh` — the programs at keeps running as each app declares its own in its `ordos.toml`, compiled into the world's program table (`docs/built-in-settings.md`, AHT-231; this repo's tmux takes it from the file `ORDOS_PROGRAMS_TABLE` names): with neither a server has no `system-session`, and programs.conf beside an empty table stands unchanged; the table's `whole` windows compose `system-session` by `order` then name whatever the lines' order, the first as `new-session`, a window that isn't `whole` left out, and the alias run makes each window, marked and relaunching, while its background programs are `@at-programs-start`, each argument quoted as a Windows command line; a program in both the table and programs.conf is the table's (a window by name, a start by its file and first argument), a second read of programs.conf gives the same, and the table stands alone when programs.conf goes; a line that isn't one JSON object, lacks a field, holds a single quote, names another place or repeats a name is skipped and said in `show-messages` while the rest are read; and an at server (socket name ending in `-at`, taking turns with the tests that bind global keys) starts its background programs as it starts, then on a later read of programs.conf starts a `keep` program that isn't running, once, and neither a running one nor one that isn't `keep`
- `win32-restore-set.sh` — `restore-set` runs a window at a time: reads are answered with `#{server_restore}` and `restore-set` with no file reporting progress, a second restore is refused, a client's `new-window` in a session the restore is making waits for the end while one elsewhere runs, `upgrade-server` says it waits, windows keep their order however a client moves about, a program that can't start leaves a shell, a window that can't be made loses only itself, and either is named in the exit, a dying client or a hook running tmux doesn't stop it (a window its run-shell or if-shell's tmux makes in the session being restored fails, as a failing command in a hook does, where a client's waits; TMUX-262), the windows it removes aren't closed windows, and `kill-server` or the server dying part way leaves the set to be offered again (TMUX-109). What it checks while a restore runs it checks with the restore held at its first window until the test lets it go (an `after-new-window` hook's `if-shell` runs a tmux that signals one `wait-for` channel and waits on another), and the order of what runs it reads from `wait-for` signals, never from how long the restore takes (TMUX-259: paced at a second a window, a restore ended before the check on a slow runner)
- `win32-session-ended.sh` � that menu says how the server that saved the set really ended: told to exit, killed from outside or crashed (a real crash, its reason as text whatever it holds), each with its own title; it goes by that server's report even after another server has come and gone, and a report older than the set counts for nothing (client in a pane of a second server, whose copy shows the menu)
- `win32-new-window-draw.sh` — `new-window -W` switches the client only once the new pane has drawn (not on ConPTY's setup alone), fails without switching when the program exits or the window is killed first, and a killed waiting command gives the wait up
- `win32-new-window-options.sh` — `new-window -o name=value` sets window options on the new window before its program can end: with `remain-on-exit=failed` a program that fails at once keeps its window, output and exit status, the output on screen with the dead line on the row below it (scrolling one row only when the output reaches the bottom; TMUX-192), one that succeeds closes it, a bad `-o` makes no window, and `-W` switches to the dead pane once its message is drawn (TMUX-52)
- `win32-option-rename.sh` — a window's automatic name follows a user option its `automatic-rename-format` reads while its program prints nothing: setting or unsetting one at pane, window or global scope, or setting the format, has every automatically named window named again, and a window renamed by hand keeps its name (TMUX-231: tmux named a window again only after output, so after a restore each at-claude window kept the name it had before its start hook set `@claude-title`)
- `win32-global-foreground.sh` — `#{global_key_terminal_foreground}` is 1 when the client's terminal (a window of a process it runs under) had the focus at a global key, else 0; `win32-foreground.ps1` presses Win+`only on a CI runner with a desktop of its own (`ci_desktop` in `win32-test.sh`), which upstairspc's runner, in session 0, is not;`win32-control-client.sh`'s global key test likewise
- `win32-flight.sh` — a server's flight record (`docs/flight-record.md`): a clean end leaves none and a line saying how, a forced kill leaves a report the next server writes and tells the first client about, with the moment an attached client lost the server (the client's message held until a key, so the check can't miss it; TMUX-265), `upgrade-server` reports nothing, and a server Windows took with it (`win32-endsession.ps1` sends Windows' messages) is reported as that without telling the client, a cancelled shutdown doesn't count, and one that last worked before this sign-in with no word from Windows says so (TMUX-40, TMUX-153; `regress/flight.sh` covers the first four on Linux)
- `win32-start-program.sh` — `start-program` runs a program from the server with no shell, keeps an argument with spaces whole, and fails with the program's name when it can't start; a program named without a path is found on the global environment's PATH and gets that environment, and one only on the PATH the server started with is not found (TMUX-247: it searched the server's own PATH, so a tool home-sync installed later stayed invisible to Win+` until the server restarted); the Windows CI runner has no desktop, so a press reaching the `global-no-client` table was tested by hand (HOMECFG-94)
- `win32-upgrade.sh` — `upgrade-server` hands a server with an attached client (unfocused, its pane asking for focus reports) to another process without restarting its panes, carries copy mode across with its place and selection, waits for a mode it cannot carry, carries on when the new build fails, keeps the sessions row's order, and keeps the global environment as it was, less its handover variable `TMUX_UPGRADE`, in it and in new panes, and a client at Low reaches the new server through the low pipe it makes and is still refused `run-shell` (6 tests; runs beside `conpty.dll`)

No CI builds for macOS: GitHub's macOS runners stopped being dependable, so the work Mac builds this repo itself from the GitHub push mirror (`sh autogen.sh && ./configure --enable-utf8proc && make`, Homebrew's autoconf, automake, pkgconf, libevent and utf8proc) and runs `.githooks/pre-push`'s tests there, `regress/at-protocol.sh` among them. Images and at-protocol are built in by default (`--disable-sixel`, `--disable-at-protocol`); `configure` fetches at-protocol's source at the commit the Windows build pins from its private GitHub mirror, so git needs a GitHub sign-in (`docs/at-protocol.md`, TMUX-239). The macOS keyboard (held modifiers, the global table as registered hotkeys) is `platform/osdep-darwin-keys.c`.

Nelson's Linux machine does the same (apt's autoconf, automake, pkg-config, bison, libevent, ncurses and utf8proc), with the same two tests and `regress/upgrade.sh` (`upgrade-server` on Linux: the new build is started from the old server and inherits every pty and socket at the same descriptor number, so nothing restarts). `adopt-pane` takes a pane's pty from another server (`pidfd_getfd`), for moving a server that has no `upgrade-server` onto the fork (profile 2's `bin/tmux-move-server`). The Linux keyboard is `platform/osdep-linux-keys.c`: it reads the keyboards' evdev devices, so it needs the user in the `input` group and works under X11 and Wayland alike.

`win32-run.sh TEST` fails a test that leaves anything running from the `build` folder (`TEST_BUILD`, a test's own folder under CTest) 10 s after it ends, naming each process (an error annotation in CI), then ends those; it refuses to start a test while one is already running and ends nothing then (TMUX-35). Each run's servers keep their crash records and log (`ORDOS_FLIGHT_DIR`, `ORDOS_LOG`) in a folder of the run's own, removed afterwards, never in `~/.tmux` beside the live server's (TMUX-164). Its servers read the run's own `programs.conf`, which isn't there (`ORDOS_PROGRAMS_CONF`), never the PC's live one (TMUX-254: on upstairspc's runner its NAS hold put the Waiting for the NAS menu in front of the tests' keys), and no program table but one a test names (`ORDOS_PROGRAMS_TABLE` unset, AHT-231). A test kills every server it starts in its exit trap.

`win32-test.sh` gives each invocation a private `TEST_SOCKET`; secondary servers append a suffix to it. The runner stops a test after `TEST_TIMEOUT` seconds (300 by default), then performs its usual process cleanup. Config parsing also limits each client to `WAIT_TIMEOUT` seconds and reports the fixture being parsed.

They wait with `regress/win32-wait.sh` (poll until a condition holds, fail after 10 s), not fixed sleeps. Match a command's output with `^`: the typed command line holds the same text.

## Where changes land

GitHub (<https://forgejo.romaine.life/ix/sessions>) and Forgejo stay in step, so a change can land on either, and the work Mac and Linux machine land theirs on GitHub. `git config core.hooksPath .githooks` makes a push on a Mac or Linux machine build and run the tests `.githooks/pre-push` lists.

A push to GitHub's `master` reaches Forgejo through romaine-life/forgejo-sync, which GitHub's push webhook reaches (HOMECFG-263): a fast-forward, or GitHub's head on `github/master` with a queued pull request that anvil lands with a merge commit (HOMECFG-248). Forgejo's push mirror keeps GitHub equal to Forgejo on every push, the estate's one way for GitHub copies (PIPT-85). Forgejo's push runs the release.

## Publishing

CI comes from pipeline-templates' `cmake` and `release` suites (its `fleet.json` holds the repo's settings; PIPT-12); the repo keeps no build or release workflow of its own. A PR that changes the code builds the `ci` preset in `CMakePresets.json` on upstairspc's runner (Ninja, sccache, vcpkg's packages kept on the runner, every download through Artifact Keeper), and one that changes how it is built or packaged also builds, packages and signs the release, publishing nothing. The tests run there too, and a failing one blocks the merge (PIPT-21, replacing TMUX-128's nightly run).

A merge to master that changed what the release is built from gets a Forgejo release from the `release` suite, named for the tmux version the fork is built on and a number, `v3.6a.1`, `v3.6a.2` and so on (`prefixFrom: CMakeLists.txt`, PIPT-7: the base is `PACKAGE_VERSION`, so a new base starts a new series). The release is `cmake --install` of a Release build, each installed file an asset under its own name: `tmux.exe` with its `tmux.pdb`, `ordos-wer.dll`, `conpty.dll` and `OpenConsole.exe` from Microsoft's ConPTY package, which `CMakeLists.txt` fetches through Artifact Keeper, and `at-protocol.txt`, the programs signed with at-terminal's certificate, and `SHA256SUMS` over them all (PIPT-33). No version is inside the package (`tmux -V` prints `PACKAGE_VERSION`).

A master run the runner dropped leaves that commit with no release. `strip-owner` (agent-tools), delivering the PR it landed, sees no release run on the merge commit and starts it again, which runs and publishes as the push would have; no agent starts it by hand (AHT-69).

After the complete release is published, CI starts home-sync on every PC. home-sync verifies the signed Windows package, switches `C:\Program Files\at-home\tmux\current`, and reconciles existing servers using `upgrade-server` while preserving their panes. The manual `publish.ps1` was retired by HOMECFG-110; merges need no separate publishing command.

## Winget Package Submission

Package: `arndawg.tmux-windows` in `microsoft/winget-pkgs`.

### How to submit a new version

1. **Sync the fork** before anything else:

   ```bash
   gh api repos/arndawg/winget-pkgs/merge-upstream -X POST -f branch=master
   ```

2. **Create a branch** from the synced master:

   ```bash
   MASTER_SHA=$(gh api repos/arndawg/winget-pkgs/git/refs/heads/master --jq '.object.sha')
   gh api repos/arndawg/winget-pkgs/git/refs -X POST \
     -f ref=refs/heads/arndawg.tmux-windows-VERSION \
     -f sha="$MASTER_SHA"
   ```

3. **Create files via the contents API** (one PUT per file). Do NOT use the git trees API — on a repo this large it produces phantom diffs with hundreds of unrelated files. The contents API creates clean per-file commits:

   ```bash
   CONTENT=$(printf '%s' "$YAML" | base64 -w0)
   gh api repos/arndawg/winget-pkgs/contents/manifests/a/arndawg/tmux-windows/VERSION/FILENAME \
     -X PUT -f message="Add manifest" -f content="$CONTENT" \
     -f branch=arndawg.tmux-windows-VERSION
   ```

   Three files needed: `arndawg.tmux-windows.installer.yaml`, `arndawg.tmux-windows.locale.en-US.yaml`, `arndawg.tmux-windows.yaml`.

4. **Verify** the branch diff before creating the PR:

   ```bash
   gh api repos/arndawg/winget-pkgs/compare/master...arndawg.tmux-windows-VERSION \
     --jq '{ahead_by: .ahead_by, files: [.files[].filename]}'
   ```

   Must show exactly 3 files and 3 commits ahead.

5. **Create the PR** with `gh pr create --repo microsoft/winget-pkgs`.

6. **Validation takes up to 3 hours.** Monitor with:

   ```bash
   gh pr view PRNUM --repo microsoft/winget-pkgs --json labels,comments \
     --jq '{labels: [.labels[].name], latest: .comments[-1].body[:200]}'
   ```

   Look for the `Validation-Completed` label. The Azure DevOps pipeline comment has a badge link.

### Manifest template reference

Copy from the previous version directory in `manifests/a/arndawg/tmux-windows/` — update `PackageVersion`, `InstallerUrl`, `InstallerSha256`, `ReleaseDate`, `ReleaseNotes`, and `ReleaseNotesUrl`.

### Manifest formatting

Do **not** add a trailing blank line to manifest YAML files. Earlier versions (3.6a-win32.1/3/4) had one, but from v3.6a-win32.6 onward we omit it.

## Known Quirks

- A second client reads and writes files for the server synchronously (`file.c`, `_WIN32`): libevent's bufferevent never fires on a file descriptor that isn't a socket, so `source-file`, `load-buffer` and `save-buffer` from a second client hung until HOMECFG-44. Stdin may never end, so a thread copies it to a socket the client's bufferevent can watch (`win32_read_socket`, TMUX-137). The read happens in the client, so a newer client fixes it against an older server
- Command-line arguments arrive in the ANSI code page (no `wmain`/UTF-8 manifest), so non-ASCII in argv is mangled: `display -p '#{s/✳/*/:pane_title}'` inserted `*` between every byte. Put non-ASCII formats in a config file
- `default-shell` with forward slashes (`C:/WINDOWS/system32/cmd.exe`) leaves the first pane dead and the server exits; use backslashes
- A server started from Git Bash passes ignoring Ctrl-C on to its panes (issue 6), so the tests can't exercise Ctrl-C
