# Splitting at-tmux into the ordos pieces, in place: progress (ORD-23, TMUX-281)

Branch `ord-23-split`, off `att-55-ordos-names` at e668792a. The design is
`docs/split/interfaces.md` on ordos branch `ord-23-split-design` (5289ee1); this file is what
is built of it, step by step, and what the next window needs. Behaviour does not change in this
phase; command names do not change (the names phase renames by editing the entries).

## Layout

- The repo's root is the **sessions** piece (tmux's core and our sessions files), so moving
  the other folders out leaves ordos/sessions. `tmux.h` is its private header.
- `include/ordos/` holds the core's public headers (section 2): `base.h`, `command.h`,
  `objects.h`, `options.h`, `format.h`, `events.h`, `connection.h`, `draw.h`, `answer.h`,
  `handover.h`, and `popup.h` (the popup program provider, 3.8, which the design left
  unplaced). tmux.h includes them; a piece includes only them.
- One folder per other piece: `platform/`, `roles/`, `move/`, `requests/`, `window/` (the
  link half), `flight/`. A piece's files move into its folder in its step.
- Every build is the crate's (build.rs, which reads `CMakeLists.txt`'s lists). Undeclared
  calls are errors (`/we4013`, `-Werror=implicit-function-declaration`), so a piece that calls
  past the public headers fails to build.

## Measuring

`python -I docs/split/measure.py . out.json` (ORD-25's script, grouping by folder): per piece,
the core's calls into it by name, its calls into the core outside the public headers, private
struct fields it names (by field name, so an upper bound), and its files that include tmux.h.
A piece is done when the first, second and fourth are 0 (the fourth makes the third 0: a file
without tmux.h cannot reach a private struct and still build).

## Step 1: the frame (done)

- Public headers declared, tmux.h carved: allocation, the log, fatal, `ordos_dir`,
  `getversion`, `socket_label` moved into `base.h`.
- Registration points in the core (`registry.c`), nothing registered yet:
  - commands (3.1): `command_register` turns a public `command_entry` (piece, noun, verb,
    today's name and alias) into one of the core's; `cmd_table` is now the built-in table plus
    registered entries. A noun belongs to the first piece registering it unless
    `command_noun_share` makes it shared (so question 1, who owns `ordos`, is one call either
    way).
  - events (3.2): `event_listen`, `event_raise`; the core raises nothing yet: each piece's step
    replaces its by-name calls with raises.
  - options (3.3): `option_table_register`; `options_table` is the built-in table plus
    registered entries in one array (an option's index is used by upgrade-server).
  - formats (3.3): `format_register`; `format_find` looks there after the core's table.
  - connections (3.4): `connection_handle`; server-client.c offers every message to the
    registered handlers first.
  - the gate (3.7): `command_gate_set`; cmd-queue.c and cmd-set-option.c call through it, and
    server-low.c (the core's own) sets itself at server start.
  - stored, wired by the piece's step: drawing backends, taps and dialects (3.5, window);
    the answer sink (3.6, requests); the popup provider (3.8, roles); hand-over parts (4.2,
    move).
- Clients have numbers (`struct client` `id`, from 0 as they connect); `objects.c` answers by
  number. The move carries them from stream v6 (step 4); until then a moved client gets a new
  one.
- Measured (the design's numbers at 4227e1e0, less the gate's 2 calls, which became the
  registry's): core calls by name: platform 98, roles 22, move 24, requests 28, window 29,
  flight 19.

Run on upstairspc (join-ordos-2, `D:\agents\split`, at 2f5b71e4): Windows fmt, build, clippy
clean, tests events 12, requests 30 + 12 ignored, window 21; Linux fmt, build, clippy clean
(no implicit declaration under the new flag), tests events 12, requests 13 + 5 ignored,
window 21. Regress: see below.

## Step 2: platform (done)

- Moved: `win32/` to `platform/win32/`, `compat/` to `platform/compat/`, `osdep-*.c` to
  `platform/`, `compat.h` and `xmalloc.h` to `platform/include/`, and `xmalloc.c` to
  `platform/` (allocation is the bottom layer: the platform allocates, and moving it there is
  what lets the platform name nothing above it; base.h still declares it for the pieces).
- New: `platform/include/ordos/platform.h` (the platform's interface) and
  `platform/include/ordos/keys.h` (the key codes, carved out of tmux.h: the keyboard makes
  them). `platform/platform.c` holds the table of calls upward and what moved down into the
  platform: `get_timer`, `setblocking` (from tmux.c), and the world's own file
  (`platform_self_path`, `platform_world_file`, `platform_set_world_file`, from
  cmd-start-program.c's `start_program_self` and `start_program_world_name`; the Rust
  entry's `at_tmux_set_world_file` is kept as a name for it).
- Upward calls became the table sessions hands the platform first thing in `tmux_main`
  (`platform_set_calls`, tmux.c): the log and its level, fatal, a global key pressed (the
  binding, or the key trace for `KEYC_NONE`), a key's name, a crash (`flight_crashed`), and
  the state the platform carries across a move (`@ordos-names-port`, `@ordos-untold-jobs`,
  `@ordos-processes`), still in hidden options until the move's parts carry it (step 4).
- Arguments instead of reaching up: `win32_launch_server` takes the config files from
  client.c; `systemd_create_socket` returns -2 when not socket-activated and server.c makes
  its own socket (and sets `socket_path`).
- Include paths: `include`, `platform/include`, `platform`, `platform/compat` (its
  angle-bracket `<imsg.h>`), and on Windows `platform/win32`, in build.rs, CMakeLists.txt and
  Makefile.am (autotools' `AC_CONFIG_LIBOBJ_DIR(platform/compat)`). wer/ builds from
  `platform/win32/`.
- Measured: platform calls nothing above it (0 private, 0 public, 0 to other pieces), and no
  platform file includes tmux.h. The core calls the platform by name (109), as sessions
  depends on it. Built on Windows here (-j 4); compat files not built in any of our builds
  (aix, haiku, hpux, sunos forkpty; systemd) were changed the same way unbuilt.

A fix after step 2 (71a74086): `nitems` (and with flight, `printflike`) moved from tmux.h into
compat.h; the Linux link failed on `nitems` in `platform/osdep-linux-keys.c`. The Linux build
did not refuse the undeclared call at compile time, so `-Werror=implicit-function-declaration`
is not taking effect there yet (asked join-ordos-2 for the compile line).

## Step 3a: flight (done)

- Moved: `flight.c`, `key-trace.c`, `tty-record.c`, `cmd-key-trace.c` into `flight/`, with
  `flight/flight.h` (its own header: compat, platform and the public headers only) and
  `flight/register.c` (`flight_register`). No flight file includes tmux.h.
- Registered by flight: the `key-trace` command (noun `flight`, verb `keys`), its options
  `record-output` and `record-output-limit` (out of options-table.c), the output tap (tty.c
  and tty-cells.c call `draw_tap_*`), and the answer to how the last server ended
  (`ending_questions`, which session-set.c asks through `ending_ended` and
  `ending_signed_in`; `enum flight_how` became the public `enum ending_how`).
- Events the core now raises in place of the by-name calls: server started (with whether it
  was handed over, so flight removes an old recording only on a fresh start), ending (with
  why; the move's "handed over to N" too), each loop pass, a format expanding, crashing (fatal
  and the platform's crash handler, through `server_crashing`), a command run, a client on a
  session (flight tells the first client how the last server went), a client process losing
  its server, a key pressed, read, taken, sent to a pane and answered, an option changed.
- New public questions: `client_best`, `client_pid`, `client_size`, `client_show_message`,
  `session_name`, `pane_tab`, `tab_name`, `pane_input_state`, `option_server_number`,
  `command_has`, `command_print`, `world_socket_path`, `message_add`, `log_message`,
  `log_prune_messages`.
- The program's entry registers every piece before tmux starts, in every process
  (`src/lib.rs` `register`); build.rs's command list reads the pieces' folders too.
- Command order: a registered command is placed before the first whose name sorts after it,
  so key-trace keeps its place; the commands that sat unsorted at the end of the old table
  (open-outside, start-program's neighbours, wait-role, wait-move, role-usage,
  raise-window, wait-shown) will take their name-order places as their pieces register them,
  which changes only the order `list-commands` and the palette show them in.
- Measured: core calls into flight by name 0; flight calls into the core outside the public
  headers 0; flight files including tmux.h 0 (the 4 field names the script reports are
  public-header members: `.exec`, `discarded`, `ended`, `value`).

## Next

Step 3: requests, the window link, roles. Then the move; then the crates.
