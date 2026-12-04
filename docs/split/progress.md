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

## Step 3b: requests (done)

- Moved: `server-tool.c` into `requests/`, with `requests/requests.h` (public headers, the
  platform's, and the language's messages `at/wire.pb-c.h` only) and `requests/glue.c`.
- **The one known reach** (the hub's ruling, option A): the language's generated glue
  (at-protocol `gen/c/at-glue.c`, 7,793 lines) builds tmux's own argument values and calls the
  core by tmux's names, and `at-glue.h` includes tmux.h. `requests/glue.c` is the only
  requests file that includes it: it carries the hooks the glue declares (the answer
  setters, the caller's pane, the program word, the `extra` hooks, all unchanged) and gives
  server-tool.c the glue under requests' own names (`requests_commands`,
  `requests_field_name`, `requests_nfields`, `requests_field_at`). The measure reports it apart
  as a known reach, not folded into the counts. It ends when the glue's generator targets the
  public command interface, in the names phase (when the language's requests are
  regenerated for noun-then-verb commands). What the generator would need from the public
  interface, in ordos's words (today's tmux names in brackets):
  1. reading a command's arguments: `command_args_has` (args_has, 506 calls),
     `command_args_get` (args_get, 209), `command_args_string` (args_string),
     `command_args_count` (args_count), `command_args_first_value` and
     `command_args_next_value` (args_first_value, args_next_value), and the value type
     `struct command_value` (struct args_value), with `command_values_free`
     (args_free_values);
  2. building commands: `command_list_new`, `command_list_append`, `command_list_free`
     (cmd_list_new, cmd_list_append, cmd_list_free; the last is public already), and
     `command_parse_values` (cmd_parse over argument values);
  3. a hook's event arguments: `command_add_event_arg` (cmd_add_event_arg);
  4. a command's entry and arguments: `command_entry_of` and `command_args_of` (cmd_get_entry,
     cmd_get_args), for `at_glue_cmd_to_request`.
- The core's 28 by-name calls into requests became: the answer sink (17; `answer.h`: each
  core command calls the core's `answer_*`, which go to the sink a queue state carries;
  `cmdq_set_answer`/`cmdq_get_answer` became `command_state_set_sink` and
  `answer_wanted`/`answer_data`), the connection handler for REQUEST (500), and events: a
  notification, a pane gone, a tab closed, a channel signalled, an error logged (with its
  fields), an option changed (its options as opaque data; requests asks `option_where` and
  `option_typed` only when a tool wants the event, as before), a client lost, and each pass of
  the queues (`EVENT_QUEUE_PASS`, whose answer counts what ran). A hook's event arguments
  (`server_tool_event_formats`, `_value`) never touched the language: they moved into cmd.c.
- requests' own state the core held moved into requests: a tool's caller facts
  (`struct client`'s `caller` field is gone; requests keeps them by client number). A client a
  piece holds past its end (`client_hold`/`client_release`) stays findable by its number.
- requests no longer names roles or the move: a tool connecting is `EVENT_TOOL_CONNECTED`, which
  roles hears (`roles_register` in started.c, called from the entry until roles moves); the
  processes roles owns are asked through `process_owner` (roles registers `started_has_pid`);
  a WaitMove waits through the core's `move_wait` registry, which the move fills
  (`move_register` in server-move.c). The flight listener for record-output now hears
  `EVENT_OPTION_APPLIED`, the name for "an option's effect is applied", apart from requests'
  "an option is set".
- What roles and the move still call in requests by name (they move in their own steps):
  `server_tool_started`, `_role_state`, `_caller_pane` (now by client number), `_busy`,
  `_upgrade_save`/`_restore` (now through the public hand-over encoding), `_moved`,
  `_move_failed`, `_send_moving`, and the kept errors' export and import.
- Measured: core calls into requests by name 0; requests calls into the core outside the
  public headers 0; requests files including tmux.h 0, glue.c reported apart; requests names
  no other piece but the platform. (The field names the script lists are the language's
  message fields.)

## Order changed: roles before the window link

The brief listed the window link before roles, and its own rule is fewest edges first. Roles
has fewer (core calls 21 against 29, private reaches 57 against 69), and the window link
depends on roles (the window is started as a role: raise-window calls roles' start, watch and
"coming"; interfaces.md 5.2), so the window link is cut after roles' public interface exists.

## Step 3c: roles

### R1: the core stops naming roles (done, 7938c497)

- The core's by-name calls into roles became events roles hears (`roles_register`, in
  started.c until roles moves): `EVENT_STARTING` (listening_take), `EVENT_SERVER_LISTENING`
  (listening_tell), `EVENT_CHILD_EXITING` (a reverted successor answers it whole),
  `EVENT_CHILD_EXITED`, `EVENT_PANE_SPAWNED`, `EVENT_PANE_EXITED`, `EVENT_PANE_GONE`,
  `EVENT_CLIENT_LOST` (roles first, `event_listen_first`, as its wait-roles ended before a
  tool's requests did), `EVENT_DEFAULTS` and `EVENT_DEFAULTS_LATE` (at-defaults.c),
  `EVENT_OPTION_DEFAULT`, and `EVENT_CONFIG_SOURCING` / `EVENT_CONFIG_SOURCED`
  (programs.conf, which source-file asked about by name). job.c reaches residents through the
  popup provider (popup.h; `start`, not `open`, since MSVC's headers make `open` a macro).
- It also fixes the requests step's client-lost raise, which lost its braces (the event's
  facts were uninitialised for a client that is not a tool): **never run 3ea53c06 alone; run
  7938c497 or later.**
- Measured: core calls into roles by name 1, the C `main` of the CMake build (tmux.c, not built
  by the crate) setting the program table from `ORDOS_PROGRAMS_TABLE`, which is an entry's
  call (src/main.rs does it for the crate).

### R2: roles' files move and use only the public headers (next)

What roles' files still take from tmux.h (by `python /tmp/uses.py`-style listing; started.c
54 names, at-programs.c 32, cmd-start-program.c 33, cmd-processes.c 16, at-defaults.c 13,
resident.c 13, cmd-open-outside.c 12, cmd-role.c 11, listening.c 0), beyond roles' own
declarations (which move into a roles header):

- the command interface: arguments (`args_get`, `_has`, `_string`, `_strtonum`,
  `_first_value`, `_next_value`, `_value`, `_to_vector`, `cmd_get_args`, `cmd_free_argv`,
  `cmd_copy_argv`, `cmd_stringify_argv`, `cmd_get_alias`), the queue (`cmdq_error`, `_print`,
  `_get_client`, `_continue`, `_get_current`, `_insert_after`, `_new_state`, `_free_state`,
  `_get_command`, `_append`, `_get_callback`), parsing (`cmd_parse_from_string`,
  `cmd_parse_and_append`, `cmd_list_free`), and the entries (to `command_register`);
- options: server and session options by name, arrays (`options_array_get`, `_set`), and the
  default hook's `options_from_string` on the new option;
- the environment (`environ_for_session`, `_put`, `_push`, `_set`, `_free`,
  `_to_win32_block`): an opaque environment in the public interface;
- jobs (`job_run`, `job_free`, `job_get_*`) for residents;
- panes by number: their program's pid, words and folder, exited, `input_parse_pane` (feeding
  a pane), `grid_view_string_cells` and the screen size (a pane's text);
- clients by number (`client_is_tool`, `_is_dead` exist; a window client's kind is needed);
- `key_string_lookup_string`, `message_add` (exists), `world_socket_path` (exists),
  `proc_clear_signals(server_proc)` for a child, `session_set_started`.
- roles still names the move (`server_move_client_lost`, `_pane_role`, `_pane_words`,
  `_started_died`), requests (`server_tool_started`, `_role_state`, `_caller_pane`) and the
  window (`raise_window_client_lost`, `server_window_shown_lost`): the move and the window
  listen to `EVENT_CLIENT_LOST` themselves; the typed answers go through `answer_message`
  (answer.h, 3.6); the caller's pane becomes a fact on the request's queue state; the move's
  pane-role questions become roles' public interface the move calls (the move depends on
  roles, not the reverse).

## What has run where

| Head | Step | Windows here (-j 4) | upstairspc |
| --- | --- | --- | --- |
| 2f5b71e4 | 1 frame | built | Windows and Linux: fmt, build, clippy, Rust tests (events 12, requests 30 + 12 ignored, window 21; Linux 12, 13 + 5, 21) |
| be9a400c | 2 platform | built | Windows: fmt, build, clippy, tests as above; Linux build failed to link (`nitems`) |
| 71a74086 | nitems fix | built | Windows regress invalid (Defender quarantined the build's tmux.exe, 10 of 74 ran) |
| 007fc0f3 | 3a flight | built | the runner's last full cycle (both regress suites) is running on it |
| 3ea53c06 | 3b requests | built, Rust tests compiled, not run | nothing (never run it alone: its client-lost raise is fixed in 7938c497) |
| 7938c497 | 3c roles R1 | built | nothing |

## Next

Roles R2 (above), then the window link, then the move (step 4), then the crates (step 5).
