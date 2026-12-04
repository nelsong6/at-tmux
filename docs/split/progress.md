# Splitting at-tmux into the ordos pieces, in place: progress (ORD-23, TMUX-281, TMUX-284)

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
  link half), `flight/`. A piece's files move into its folder in its step. A piece other
  pieces call has a public header of its own under `<piece>/include/ordos/` (roles today).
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
did not refuse the undeclared call at compile time: `-Werror=implicit-function-declaration`
did not take effect there (cc's `-w`; see "The Linux build and undeclared calls" below, fixed
in 84c320d5).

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

### R2: roles' files move and use only the public headers (done, 498750e6)

- Moved into `roles/`: started.c, at-programs.c, at-defaults.c, resident.c, listening.c,
  cmd-start-program.c, cmd-open-outside.c, cmd-role.c, cmd-processes.c. `roles/roles.h` is
  roles' own header (compat, xmalloc, the platform's and the public headers, roles' public
  header); `roles/include/ordos/roles.h` is what the pieces that depend on roles call (the
  move, the window): starting a role, watching an instance, the record's questions, the
  residents, and which role a pane's program is. `roles/register.c` holds `roles_register`.
- roles' seven commands are registered, not in cmd.c's table: start-program (role start),
  role-ready (role ready), wait-role (role wait), list-processes (role processes), role-usage
  (role usage), hand-outside (outside open), make-system-session (no noun or verb yet: the
  names phase gives it one). list-roles stays in server-move.c until the move's step (it
  reads the move's role list).
- New public interface, each the same tmux code behind a public name:
  - command.h: `command_error`, `command_args_get`, `_string`, `_count`, `_strtonum`,
    `_vector`, `_first_value`, `_next_value`, `command_value_string`, `command_item_client`,
    `command_continue`, `command_parse`, `command_insert_after` (the item's target, as
    make-system-session ran the alias), `command_alias`;
  - base.h: `words_copy`, `words_free`, `words_join` (a program's words), and
    `world_child_signals` (a forked child, before exec);
  - objects.h: `client_is_window`, `client_of_process`, `client_active_pane`,
    `client_caller_pane` (asked of the piece that registered `client_caller_register`:
    requests), `pane_pid`, `pane_of_pid`, `pane_words`, `pane_folder`, `pane_read_output`,
    `pane_text`, `pane_succeed` (a successor on the pane's console, Windows: the code that
    was started.c's `started_spawn_pane`), `pane_take_back`, `key_known`,
    `session_set_queue_started`;
  - options.h: `option_server_array_get`, `_array_set`, `option_session_get`, `_set`,
    `_remove`, `option_entry_name`, `_set`, `_array_set` (EVENT_OPTION_DEFAULT's option),
    and the environment (`struct environment`: `environment_for_session`, `_put`, `_set`,
    `_push`, `_free`, `_block`);
  - jobs.h (new): `job_start` and the job callbacks and flags, out of tmux.h;
  - answer.h: `answer_message` and the sink's `message`: a piece's command answers with one
    of the language's messages (RoleInstance, RoleState, Processes, Usages); the core passes
    it to the sink without reading it, or frees it with the piece's free function. requests'
    sink puts it in the Answer member its case names (the descriptor's field).
- The caller's pane stays a question by client number (`client_caller_pane`), not a fact on
  the request's queue state as interfaces.md 3.6 has it: a command a tool's request runs
  can queue commands with a state of their own, which carries no sink, and start-program
  there still found its caller's pane by client. The design's form would change that.
- roles names no other piece: the move's pane-role helpers (a pane's words, the role of a
  program's words, a file's folder and stem) are roles' public `roles_pane_words`,
  `roles_role_of`, `roles_file_folder`, `roles_file_stem`, `roles_pane_role`, which the
  move calls (the move depends on roles); the move and the window hear EVENT_CLIENT_LOST
  themselves (`move_register`, and `window_register`, new, called from src/lib.rs); a role's
  end is logged by roles (the move's `server_move_started_died` was only that log line).
- Measured: roles' files include no tmux.h; roles calls nothing private (the script's one
  hit, `popup_provider`, is the public struct's name, which is also a private function's);
  the field names it reports are public structs' members (`exec`, `start`, `resize`,
  platform's `line` and `parent`, `value`); uses.py's leftovers are `TAILQ_*` (compat's
  queue.h) and `menu` (a word in roles' names). The core calls roles by name once: tmux.c's
  C `main` (not built by the crate) setting the program table, an entry's call.

### Merged in: att-55-ordos-names 3fa364bd (831f8993)

The fixes from 8247cb0a to 3fa364bd (a mover with no successor answered failed, a
successor's job surviving the sessions role's move, a resident sending what can't be read
ended, the move's and upgrade-server's log lines, the menu tests, `#{at_protocol_version}` in
every build). Resolved into the split's shape: `started_expecting` is in roles' public
header; the new by-name call from start-program into the move (`server_move_start_asked`)
is a registration the move makes with roles (`roles_tool_start_listen`, one listener), so
roles still names no other piece; tty-at.c's empty-version check reads the link's record.
Measured after the merge: unchanged (roles 0 private, core to roles 1, core to window 6).

## Step 3d: the window link

### W1: the core draws a window and hands it its messages through registrations (done, 132e4cf6)

- Drawing: tty.c and tty-draw.c call a window's client through its drawing backend
  (`tty->backend`, draw.h) by client number: start, stop, free, code, put, putn, control,
  clear, line size, attributes (the core resolves the cell's hyperlink into the pen: only
  attr, fg, bg and us were ever read from the pen), title, path, mouse mode, selection.
  input.c asks the backend for a palette colour, server-client.c for the window's exit, and
  the loop flushes each client's backend and then raises EVENT_DRAWN (new), which the link
  hears for wait-shown. `tty_draw_terminal` (tty.c) fills the terminal model the backend
  reads; W1's backend doesn't read it yet (W2 will).
- tty-cells.c keeps its cell state on a list by client number (`tty_cells_all`) and sets the
  backend when it makes the cells; its backend functions find the cells by number.
- MSG_WINDOW reaches server-window.c as a connection type it registers
  (`window_register`), not from server-client.c by name.
- Events the link hears in place of the core's calls: EVENT_PANE_MESSAGE (input.c, a pane's
  at-protocol message), EVENT_PANE_RESET (new: spawn.c and server-fn.c, a pane's program
  replaced or gone), EVENT_CLIENT_REDRAWN (new: server-client.c, after a client's screen is
  drawn again: spare space and effect), EVENT_OPTION_APPLIED (the ambience effect set by
  hand).
- Measured: core calls into the window link 29 to 6. Left: the in-band at-protocol dialect
  (`tty_at_hello`, `tty_at_reset`, `tty_at_place`, `tty_at_drop`, `tty_keys_at`), and
  format.c's `format_cb_at_protocol_version`, which calls `tty_at_version`. That format is
  live: format.c's table is generated from the language's at-fields.h (`format_cb_##f`), which
  lists at_protocol_version, so the callback is used though no line names it. (132e4cf6's
  message says it had no table entry since 07863c8f; that reading missed the generated table
  and is wrong; nothing was changed on it.) It becomes `format_register` by the link in W2.

### W2.1a: the link's per-client at-protocol state leaves struct tty (done, 457b0c04)

- `struct tty`'s `at_version`, `at_speaks`, `at_images`/`at_nimages`, `at_spare`/`_sent`,
  `at_effects`/`at_neffects` and `at_background`/`_sent` are the link's record by client
  number (`struct tty_at_client`, tty-at.c's list): `tty_at_of(tty)` finds or makes it,
  `tty_at_reset` (tty_close) resets a record it finds and makes none, and the link drops a
  client's record when it hears EVENT_CLIENT_LOST (`tty_at_forget`), before tty_free.
- The core's question whether a terminal takes pictures by ID (image-placeholder.c) is the
  dialect's `speaks` (draw.h's `terminal_dialect`, new member), asked through
  `draw_dialect_speaks`; the link registers `tty_at_dialect` in `window_register`.
- A change to prove: a lost client's background and effect names are now freed (before,
  only its images were, at tty_free).

### W2.1b: the core reaches the in-band at-protocol only through the dialect (done, 718a7b85)

- draw.h's `terminal_dialect` is by client number: `hello`, `reply` (today's three answers:
  whole with its length, none, partial), `reset`, `speaks`, `place` (a public
  `struct draw_picture`: at-id, pixel and cell size, bytes per pixel, pixels) and `drop` (the
  at-id). tty.c, tty-keys.c, image.c and image-placeholder.c call `draw_dialect_*` in
  registry.c; the core has no `HAVE_AT_PROTOCOL` of its own (no dialect is registered
  without it, so each call does nothing, as before).
- `#{at_protocol_version}` stays in format.c's table (generated from at-fields.h); its
  callback asks the value the link registers with `format_register`.
- The link's at-protocol works by client number (`tty_at_record`); what it asks of the
  escape-code terminal is public: `draw_terminal_open`, `_blocked`, `_write_whole`; and
  `client_redraw`, `client_status_message`, `world_start_seconds`.
- Measured: core calls into the window link by name 0 (from 6).

### W2.2: tty-cells.c draws from the terminal model (done, d40404ca)

- `struct tty_cells` is found by client number; `struct tty` has no `cells` field; every
  drawing function reads `struct draw_terminal`. `put`, `putn`, `control` and `code` move the
  cursor in the model they are handed and the core keeps where they leave it (tty.c's
  `tty_backend_*`); a call not handed one asks `draw_terminal_of`, a copy of its own. The
  model gained `cstyle`, `ccolour` and `margins`.
- New public calls for what tty-cells.c did to the core's struct: `draw_terminal_started`,
  `_begin`, `_take_inherited`, `_discarding`, `_block`, `_set_colours`, `connection_queued`,
  the taps by number (`draw_tap_wanted`, `_sent_cells`, `_discarded`), `client_leaving`.
  Moved to the core's side of the backend call, same order: a line-drawing character is
  resolved before `putn`, the mouse drag reset after `start`, and after `exit` the core lets
  the client go.
- What tty-cells.c still takes from tmux.h: constants the contract needs (GRID_ATTR_*,
  COLOUR_*, MODE_*, SCREEN_CURSOR_*, GRID_LINE_*, the TTYC_* codes), `struct grid_cell` as
  the pen's store, `colour_join_rgb`, `image_at_id_taken`, and the hand-over encoding (step
  4). The constants move into draw.h in W2 step 6.
- Measured: window link private calls 60 (from 68), fields 62 (from 73).

### W2.3a: server-window.c handles a window by client number (done, 3292a4e7)

- The window as a client is the core's handling, asked by number (objects.h, code moved
  from server-window.c into objects.c): `client_become_window` (a public
  `struct client_window_facts`), `client_window_tty`, `client_window_size`,
  `client_identify_window`, `client_start_config`, `client_set_theme` (public
  `enum terminal_theme`), `client_is_attached`, `client_is_exiting`, `client_exit`,
  `client_is_low_trust`, `client_key` with `key_of_text`, `client_mouse` (public button and
  action enums; the core builds tmux's mouse event), `client_paste`, `client_focus`,
  `client_resized`, `client_clipboard_answer`, `client_detach_asked`. command.h gained
  `command_parse_words`, `command_queue_error`, `command_state_new_low_trust`.
- Attaching keeps its order. The message handler, shown waits, and raise-window's connected
  and lost hooks go by number; a bad message ends the connection (`connection_end`).
- Measured: window link private calls 26 (from 60), fields 39 (from 62).

### W2.3b: tty-at.c's spare space and backgrounds by number (done, 994c7b0f)

- New public questions, each the code tty-at.c ran on the core's structs, moved into
  objects.c: `client_list` (the client list's order; held clients are not in it, as before),
  `client_is_control`, `client_tab`, `client_tab_view` (`tty_window_offset`),
  `client_rows_above` (status lines, message or prompt above the tab when the status line is
  at the top), `tab_list` (the windows tree's order), `tab_size`, `tab_active_pane`,
  `tab_panes`, `pane_place`, `pane_visible`; options.h `option_tab_get` (the tab's own value,
  as `options_get_only` read it) and `option_tab_set`; objects.h declares
  `session_set_changed`.
- The pane's spare-space request stays in `window_pane` (the ruling) behind `pane_spare_row`
  and `pane_set_spare_row`: `tty_at_from_pane` and `tty_at_pane_reset` take a pane number,
  `tty_at_spare_window` is `tty_at_spare_tab`.
- draw.h: `draw_colour_rgb`, `draw_colour_indexed` (server-window.c's colours, the cells'
  palette) and `draw_picture_id_taken` (`image_at_id_taken`, the cells' restore).

### W2.4: raise-window and wait-shown registered by the link (done, c3cb55ad)

- `window raise` (raise-window) and `window wait-shown` (wait-shown) are registered in
  `window_register`, off cmd.c's table; names, flags, usage and target unchanged. Their answers
  (WindowShown, Shown) go through `answer_message`; no link file includes at-glue.h.
- New public calls: `command_target_session`, `client_press` (a key by name, as its root table
  binds it: raise-window -K), `client_activity` (microseconds: wait-shown picks the window used
  last, as `timercmp` did). The key's name is checked with `key_known`.
- Room for att-128-picture: one more `command_register` in `window_register`, and one more
  message on the link's connection (`CONNECTION_LANGUAGE_WINDOW`, server-window.c's dispatch).

### W2.5: the link's files move to window/ (done: 19ca5c0d, then eb133d84)

- 19ca5c0d: the cells' hand-over state (`tty_cells_upgrade_save`, `_restore`) is written and
  read with handover.h's calls, as requests' subscriptions are; the restore returns -1 where it
  set the record's error, and server-upgrade.c sets it.
- Moved: tty-cells.c, tty-at.c, server-window.c, cmd-raise-window.c into `window/`, each
  including only `window/window.h` (compat, xmalloc, the platform's and the public headers,
  roles' public header, the link's own) and the language's messages. No window file includes
  tmux.h.
- `window/include/ordos/window.h`, what other pieces call: `window_register` (the entry), and
  for the move until step 4 `tty_cells_upgrade_save`, `_restore`, `server_window_tty`,
  `raise_window_settled`. server-upgrade.c and server-move.c include it.
- The contract's constants moved from tmux.h into draw.h whole: `enum tty_code_code` (TTYC_*),
  the MODE_* block, COLOUR_FLAG_* and COLOUR_DEFAULT, GRID_ATTR_*, the GRID_LINE_* block and
  `enum screen_cursor_style`. `AMBIENCE_EFFECT_OPTION` moved to options.h, `HAVE_SERVER_UPGRADE`
  to handover.h (whether a move exists here), and connection.h gained
  `CONNECTION_LANGUAGE_WINDOW` (503, tmux-protocol.h's MSG_WINDOW). The cells' pen is a
  `struct draw_pen` set to the default cell's look (attr 0, fg, bg and us 8), not a
  `struct grid_cell`.
- Measured: window link core calls by name 0, private calls 0, files including tmux.h 0; the
  16 field names the script lists are public structs' members and the language's message
  fields. Other pieces it names: roles 4 (its public header: the window is started as a role),
  platform 6, and **the move 2, named and explained**: `server_move_window_coming` (raise-window
  waits for a window the move is starting; the conductor tells the link in step 4) and
  `server_upgrade_request` (tty-at.c hands the world to the installed build when a terminal
  speaks another at-protocol; interfaces.md 4.9 drops it, a change of behaviour of its own,
  the link's step 5). The move calls the link 4 times (the hand-over pair, the carried
  window's cells, `raise_window_settled`) through ordos/window.h, until step 4.

### Next, for the window that carries on

1. Not yet: the link's own move request (step 5 of the link, a change of behaviour), the move
   (step 4) and the crates (step 5).

### W2's plan as it stood before W2.3b (kept for its reasoning)

1. **W2.3b, the rest of the link's reaches** (each a public question by number):
   - tty-at.c's spare space and background (`tty_at_spare_row`, `_spare_pane`,
     `_spare_update`, `_spare_window`, `_background_update`, `_background_all`, `_deal`,
     `_window_effect`): a client's session and current tab, a tab's active pane and its
     panes, a pane's place and size (`xoff`, `yoff`, `sx`, `sy`) and whether it shows, a
     client's window offset (`tty_window_offset`), the status lines above (`status_line_size`,
     a message or prompt showing, `status-position`), whether a client is a control client,
     a tab's `@ambience-effect` read and set, every tab (for dealing), `session_set_changed`.
   - the pane's spare-space request stays in `window_pane` (`at_spare_row`) until step 4, by
     the ruling: give it a get and set by pane number (`pane_spare_row`,
     `pane_set_spare_row`), so `tty_at_from_pane` and `tty_at_pane_reset` take a pane number
     and server-window.c's pane listeners stop calling `window_pane_find_by_id`.
   - colours: `colour_join_rgb` and `COLOUR_FLAG_256` (server-window.c's
     `server_window_colour`, tty-cells.c's palette) become a public colour call in draw.h;
     `image_at_id_taken` (tty-cells.c's restore) a public call.
2. **W2.4, raise-window and wait-shown**: both registered with `command_register` (noun
   `window`, verbs as today's names keep: raise, wait-shown), off cmd.c's table; their
   `cmdq_*` become command.h calls; wait-shown's answer `at_glue_answer_shown` becomes
   `answer_message` (as roles' commands do); raise-window's key-binding dispatch,
   `environ_for_session`, `global_s_options` and `socket_path` become public questions or
   calls. `server_move_window_coming` stays (the move's step 4 makes it the conductor's).
   Leave room for att-128-picture's one more request and message type.
3. **W2.5, the files move** to `window/` with `window/window.h` (the link's own header:
   tty_at_*, tty_cells_*, raise_*, server_window_*), public headers only. The contract's
   constants move into draw.h (GRID_ATTR_*, COLOUR_*, MODE_*, SCREEN_CURSOR_*,
   GRID_LINE_*, the TTYC_* codes), and the cells' pen stops using `struct grid_cell`. Add
   `window/include` and the files' paths to build.rs, CMakeLists.txt and Makefile.am, and
   measure: what remains is the move's (the hand-over encoding `upw_*`/`upr_*`,
   `server_upgrade_request`, `server_move_window_coming`), named and explained, and roles'
   public header (allowed).
4. Then the reviewer's read of 007fc0f3.. for slips no compile catches.

### W2: the plan as written before W2.1b (kept for its reasoning)

The link's files still include tmux.h: 70 private functions, 81 field names, and the move
(10: the hand-over encoding, `server_upgrade_request`, `server_move_window_coming`) and roles
(4, allowed: the window is started as a role). In this order:

1. **The rest of the link's state out of the core's structs**: `tty->cells` (the cells list
   by number exists, `tty_cells_all`), and `window_pane`'s `at_spare_row`, which is carried
   inside the pane's record (server-upgrade.c 998, 1110-1114), so it moves with step 4 (the
   window's part, by pane number). Then the dialect becomes `terminal_dialect_register` (draw.h) with the
   client's number: hello (tty.c `tty_send_requests`), reply (tty-keys.c: change draw.h's
   `reply` to today's three answers, yes with its size, no, partial), reset (tty.c
   `tty_close`: the link drops its entry, so finding the client is no longer needed, which
   is what blocks it today), place (tty.c `tty_cmd_sixelimage`, image-placeholder.c: the
   core hands a public picture, its at-id, size in pixels and cells, bytes per pixel and
   pixels, not `struct image`), drop (image.c, image-placeholder.c: the at-id only, which is
   all `tty_at_drop` reads).
2. **tty-cells.c reads the terminal model** (`struct draw_terminal`, already passed) instead
   of `struct tty`: cx, cy, sx, sy, the region and margins, mode; and what else it reads
   (`tty->cell.attr` in tty_putc stays the core's; `cstyle`, `ccolour`, the mouse-drag
   fields in `tty_cells_start`, `term`, `timer`, `discarded`) becomes a question or moves
   to the core's side of the backend call.
3. **server-window.c's reaches** (the window as a client: attach, identify, keys, mouse,
   paste, focus, size, detach, set session, overlays, latest client) become objects.h
   operations by client number, and its command queueing the command.h calls roles already
   uses.
4. **cmd-raise-window.c** to the public command interface and roles' public header (it
   already includes it); `server_move_window_coming` becomes the conductor telling the link
   a window is coming (interfaces.md 4.1), in the move's step.
5. **tty-at.c's move request** (`server_upgrade_request` when a terminal speaks another
   version and the installed build is newer) is dropped, per interfaces.md 4.9: that is a
   change of behaviour, its own commit.
6. Then the four files move to `window/`, with `window/window.h` and public headers only.

The picture request join-window-4 adds on `att-128-picture` (the picture of a session's
window) lands in server-window.c as one more message on the link's connection; it reaches
this branch by merge, and W2's step 3 converts it with the rest.

## Changes of behaviour to prove first

Each is believed to change nothing anyone sees; none has run.

- 3ea53c06 alone (requests): its client-lost raise lost its braces; fixed in 7938c497.
- 498750e6 (roles R2): roles' seven commands are registered, so `list-commands` and the
  palette list them in name order among the rest (split-1 noted the same for flight). The
  move's and the window's client-lost work runs after requests' instead of inside roles'
  (all of it continues queue items for the lost client).
- W2.1a: a lost client's at-protocol background and effect names are freed (before, kept
  until the process ended).
- 132e4cf6 (W1): the ambience effect set by hand reaches terminals after
  options_push_changes' rename and cursor work and after flight's listener, not first.
- 718a7b85 (W2.1b): a picture's drop goes to terminals in the link's record order, not the
  client list's; the link no longer makes an empty record for every open client it asks
  about (none is visible).
- d40404ca (W2.2): `tty_draw_terminal` reads `tty->term` only when it is set (the window's
  is); a window's started flag is set after its at-protocol record is marked, still before
  `tty_invalidate`.
- 3292a4e7 (W2.3a): two debug log lines change ("client %p: not a window's message" names
  the client's number; the attach callback's log name is given, not generated). A window's
  terminal is marked a cells terminal (`CLIENT_CELLS|CLIENT_TERMINAL`) before its cells are
  made, not after (nothing between reads them).
- 84c320d5: the Linux C build now refuses an undeclared call at compile time (below), so a
  Linux build may now fail where it linked before; that is the point.
- 994c7b0f (W2.3b): a client on a session with no current window gets no spare space (the old
  code would have dereferenced the missing window); spare space and backgrounds walk a copy
  of the client list (`client_list`) rather than the list itself.
- c3cb55ad (W2.4): raise-window and wait-shown take their name-order places in
  `list-commands` and the palette (they sat after wait-move).
- 19ca5c0d (W2.5a): the cells' nested hand-over reader is allocated and freed
  (`handover_get_object`, `handover_done`) rather than on the stack; a record that can't be
  read fails the client's restore as before, through the restore's -1.
- W2.5 (the move): the cells' pen starts as the default cell's look written out (attr 0, fg,
  bg, us 8), not copied from `grid_default_cell`; the same values.
- c37edf79 (split-5's fix): a ClientDetached event names the client that detached (it was "" from
  3ea53c06 on). Shown by a tool subscribed to client events while a terminal client attaches
  and detaches: ClientAttached and ClientDetached both carry `client-<pid>`.

### Found by the reviewer's read (split-4), each fixed in its own commit

- **3292a4e7 broke the Linux build** (fixed in 6e8c1512): objects.h's public
  `client_exit(unsigned int)` clashed with client.c's static `client_exit(void)`. gcc refuses
  the conflicting types; the Windows build compiles it (warnings are off there), so Windows
  heads since 3292a4e7 built and Linux heads did not. split-3's Linux checks covered only the
  changed files; a pass over every file found it. **Run no Linux head from 3292a4e7 to
  19ca5c0d.**
- **132e4cf6 (W1) let a window client go only if it had a backend** (fixed in d723e8b4): `server_client_check_exit` set the session to none, recalculated sizes, closed the
  tty and killed the peer only inside `if (backend && backend->exit)`; before, tty_cells_exit
  did all four for every window client. A window client exiting before its cells were made
  (`client_become_window` marks it CLIENT_CELLS first) would have stayed connected. Now the
  backend's exit is called if there is one, and the four steps always run.

### Read and found the same (split-4's read, 007fc0f3.. against HEAD)

server-client.c (client lost, the loop's flush and EVENT_DRAWN, the redraw event, the
dispatch), tty.c (every backend call is behind TTY_CELLS, which `draw_backend_set` sets exactly
when a backend is set; the line-drawing character resolved before putn; the model copied back
after put, putn, control and code), server.c (child exiting, exited, pane exited, the queue
pass's count), spawn.c, server-fn.c, input.c, window.c (pane gone and tab closed: requests'
listener before roles', as the old calls ran), notify.c, cmd-queue.c (the sink), cmd.c (the
hook event formats, identical to server-tool.c's), cmd-source-file.c (programs.conf's sourcing
and composing), cmd-wait-for.c, options.c (option changed, default: `option_entry_set` reaches
the same owner), job.c (the popup provider), format.c, image.c, image-placeholder.c,
tty-keys.c, log.c, key-bindings.c, popup.c, registry.c's dialect calls, requests' client lost
and queue pass, objects.c's window handling against 3292a4e7^'s server-window.c (attach, key,
mouse, paste, focus, resize, clipboard, detach), and tty-cells.c's blocking. **Not read**, for
the next reader or the first run to aim at: roles/started.c (552 lines changed) and the rest of
roles/, requests/server-tool.c beyond client lost and the queue pass, server-move.c and
server-upgrade.c (the move's side), and tty-cells.c's W2.2 rewrite beyond blocking. (split-5
read all of these: below.)

### split-5's read (007fc0f3.. against c37edf79; ORD-23, TMUX-287)

Each file compared with 007fc0f3 (`git diff -M`), and for the files the att-55 merge also
touched, with 3fa364bd, so that only the cut's edits show; every public call a moved body now
makes was read in the core (objects.c, answer.c, registry.c, options.c, handover.c, job.c) and
compared with the code it replaced.

**Found and fixed, its own commit:**

- **3ea53c06 (requests) emptied the client's name in every ClientDetached event** (fixed in
  c37edf79). requests' ClientAttached and ClientDetached asked `client_name(number)`;
  notify.c raises client-detached from `server_client_lost` after `TAILQ_REMOVE(&clients)`,
  where the number finds only a held client (a tool with a request running), so a person's
  terminal or a window detaching gave a ClientDetached with name "". At 007fc0f3
  `server_tool_notify` read `c->name` from the client it was handed. EVENT_NOTIFICATION's
  facts now carry the client's name (`text`, events.h), and both events take it there.

**Read and found the same:**

- roles/started.c, whole: `started_start` (the asker's pane: `pane_exists` where
  `window_pane_find_by_id` was, `pane_of_pid(asker, 1)` the old live-pane walk; `pane_succeed`
  is the old `started_spawn_pane` whole, the cwd fallback, the pane's words, pid and process
  watch included), `started_revert` (`pane_take_back` restores the console only when the pane
  has one and sets the pid either way, as before), `started_watch_end_pid` and
  `started_role_coming` (`client_of_process` with window 1 and 0: the two old walks),
  `started_save`/`_adopt` (`option_server_set`/`_get`: the same options call, NULL only when
  the option is absent), the pane expectations (spawned, exited, gone: each raise is made while
  the pane is in the tree, and `pane_text` is the old `started_pane_text`), `started_client_lost`
  (raised before the client leaves the list), the answers (identical to
  `server_tool_started`/`_role_state`), and the move's pane helpers now `roles_*` (identical to
  `server_move_pane_words`, `move_role_of`, `move_folder`, `move_stem`; `roles_pane_role` is
  `server_move_pane_role`, a pane with no words included). The `telling` guard came with the
  att-55 merge, not the cut.
- the rest of roles/: cmd-start-program.c (the caller's pane, the -N asker, -K kept in
  `@start-program-key`, the move told of a tool's start through `roles_tool_start_listen`),
  cmd-processes.c (`pane_of_pid(owner, 0)` is the old walk over every pane), cmd-role.c,
  at-defaults.c (`option_entry_set` uses the entry's owner, `command_queue_list` the old
  append), at-programs.c (`option_server_array_set` returns 1 for a missing option, as
  `options_get` returned, so no message; `command_insert_after` builds the same state;
  `at_queue` is `cmd_parse_and_append`), resident.c (`job_start` passes the old `job_run`
  arguments one to one), cmd-open-outside.c, listening.c, register.c.
- requests/server-tool.c, whole: the answer sink (every core `answer_*` returns 0 with no
  sink, which is what the removed `cmdq_get_answer(item) == NULL` checks did; picker rows and
  picked carry the same bytes), field typing (`format_typed_from_value` is the old switch,
  the zero time included), show-options' typing, option changed (`option_where` and
  `option_typed` are the old owner walk and typing, global window options scope WINDOW with no
  target), the caller's pane (`pane_of_process` is the old pane walk per platform,
  `process_owner` the jobs then roles' record), events and subscriptions (`connection_send`
  numbers equal MSG_LANGUAGE_*), identify (`client_become_tool` before `EVENT_TOOL_CONNECTED`;
  the name is set before roles hears it, which reads only the pid), dispatch (registered at
  the old place in `server_client_dispatch`; `client_is_identified` tests CELLS and
  IDENTIFIED), waits, WaitMove (the core's `move_wait`), lost (only a tool, as before; it holds
  the client while its queue drains), the queue pass, busy, hand-over.
- server-move.c (the pane helpers to roles, `started_expect_pane` by number, client lost by
  number while the client is in the list; the movers are the att-55 merge's) and
  server-upgrade.c (calls by number; a restored client is in the list from
  `server_client_create`, so requests and the window find it; the busy and wait-logging
  changes are the merge's).
- window/tty-cells.c, whole: the model (only cx and cy come back from a backend call; every
  other field the old code wrote on `struct tty` goes through a `draw_terminal_*` call: block,
  discarding, begin, inherited, colours), the region (`margins` is the old DECSLRM and
  not-line-sized test), clear, scroll, shift, lines, put, putn, control, code, cursor, flush,
  start, exit (`client_leaving` maps the exit types and messages as before), colours, the
  hand-over pair, and the backend wrappers.
- window/tty-at.c, whole, against 007fc0f3's tty-at.c: send (`tty_cells_has` for TTY_CELLS,
  `draw_terminal_write_whole` writes then sets NOBLOCK as before), hello, answered, store,
  place, drop, reset, spare space (`client_rows_above`, `client_tab`, `tab_panes`, `pane_place`
  carry the old expressions), effects, dealing (`tab_list` is the windows tree's order),
  backgrounds, the reply parser.
- window/server-window.c's registrations and listeners, wait-shown and raise-window (against
  007fc0f3's entries and execs: flags, usage, target, the window chosen, the key pressed).
- The registration points: src/lib.rs registers flight, requests, roles, the move and the
  window once, before `tmux_main`, in every process, so a move's new build (the same program
  started again) has them before it reads the stream; client-lost's listeners run roles
  (first), requests, the move, the window. Command lookup is linear, so registered entries'
  places change only listing order; no two pieces claim one noun.
- The fixed slips' neighbours: the backend gates left in the core (input.c's palette answer,
  the loop's flush, check_exit, tty_free) each match the old CLIENT_CELLS or TTY_CELLS test,
  since a window's backend is set in the handler that marks it a window. A public name clashing
  with a static elsewhere is refused by gcc (all 177 files checked) and by MSVC (C2375).

**Unread:** nothing in the cut's files. Not a slip of the cut, noted once: tmux.c's C `main`
(the CMake and autotools builds) registers no piece, but those builds compile no
requests/server-tool.c and have not linked since before 007fc0f3, so no build that runs is
affected.

## The Linux build and undeclared calls (found)

cc's `warnings(false)` adds GCC's `-w`, which drops a warning before
`-Werror=implicit-function-declaration` can make it an error, so an undeclared call compiled
and failed only at link (`nitems`, 71a74086's run). Checked here with gcc 9 in WSL: `-w` with
the flag exits 0 on an undeclared call; `-Wall -Wno-all` with it exits 1. build.rs now gives
`-Wall`, `-Wno-all` and the flag (84c320d5). The 71a74086 link failure itself was stale
objects (build.rs's rerun-if-changed named the .c files, not the headers: join-ordos-2);
build.rs now reruns when tmux.h, tmux-protocol.h, upgrade-v1-keys.h or a piece's folder
changes (498750e6).

## Step 4, written down before it was built: each piece hands over its own part

Today one stream, `server-upgrade.c` (UPGRADE_VERSION 5), written by `upgrade_save`
(1921-2028) and read by `server_upgrade_restore` (2597-2856); the conductor's run is
`upgrade_run` (Windows 2151-2240, Unix 2333-2410): `upgrade_flush_clients` (2161),
`upgrade_spawn`, `upgrade_stop_panes` (2191), `upgrade_save` and the writer thread,
`upgrade_wait_ack` (30 s), then EVENT_SERVER_ENDING "handed over" (2213) and `_exit`; on any
failure `upgrade_resume_panes` (2228) and a redraw. The busy check is `upgrade_busy`
(1683-1764), asked from `server_upgrade_loop` (2460) each pass.

What each piece hands over today, by where it is written and read:

| Piece | Written (save) | Read (restore) | What | Refers to |
| --- | --- | --- | --- | --- |
| platform | `upgrade_save` 1946-1967: `win32_ipc_export` (discovery pipe, port, nonces, the low pipe as `@ordos-low-pipe`), `win32_socket_export` of the listening socket (Unix: the fd number, kept open); 1979 `win32_pane_names_export` (the jobs' completion port); hidden options `@ordos-names-port`, `@ordos-processes`, `@ordos-untold-jobs` (osdep-windows.c) ride in the global options (1983) | 2674-2690 the socket; 2703 `win32_pane_names_import`; 2705 the low pipe; 2764 `win32_ipc_import` | handles the new process takes | nothing |
| sessions | 1969-1974 start time, next session, tab and pane numbers; 1983, 1990-1991 global server, session and tab options; 1992 global environment (`upgrade_save_environ` 382); 1993 key tables (`upgrade_save_keys` 468); 1994 paste buffers; 2001 each tab (`upgrade_save_window` 1142: options, layout 851, each pane `upgrade_save_pane` 940: console handle, screen 734, palette 913, copy mode, `@ordos-readiness` among its options); 2012 each session (`upgrade_save_session` 1267); 2019 each client (`upgrade_save_client` 1419: connection, terminal, size, theme, session $N, control state, reported colours) | 2700, 2714-2715 options (`upgrade_old_keys` for v1); 2724 environment; 2726 keys (`upgrade_restore_keys` 636, defaults merged 591-635); 2727 paste; 2735 tabs (`upgrade_restore_window` 1191, panes 1011-1141); 2742 sessions (1309); 2754 clients (1538); then 2781 each pane's job held, 2811 consoles resumed and watched, 2821 sizes, 2826 terminals asked again, 2835 `session_set_changed` | the core's objects | its own numbers; a client's session by $N |
| requests | 1982 `server_tool_errors_export` puts the kept errors in `@ordos-errors` (global options), 1984 `_exported`; inside each tool client's record, 1489 `server_tool_upgrade_save` (subscriptions); busy: 1699 `server_tool_busy(ORDOS_NONE)` and per tool client 1728 | 2701 `server_tool_errors_import`; inside the client's record 1644 `server_tool_upgrade_restore`; 2836 `server_tool_moved` (Moved to subscribers) | kept errors and their next number; each tool's subscriptions | client number |
| window | inside each window client's record, 1490-1492: no side panel (0), then `tty_cells_upgrade_save` (tty-cells.c 1097: palette, at-images sent, spare space, background, effect names, Draw numbering); terminal clients' at-protocol state is not carried (they are asked again, 2826) | 1649-1651 `upgrade_skip_panel`, `tty_cells_upgrade_restore` (1123); 1629 a window client's cells made at its size (`server_window_tty`), `TTY_INHERITED` | the window's drawing state | client number; image at-ids |
| roles | `started_save` writes the started record to `@ordos-started` on every change (pid, id, readiness, ready, job name, pane + 1, role, held, words), carried in the global options (1983) | 2777 `started_adopt` (each still running back in the record, its job held by name, its end watched); 2834 EVENT_DEFAULTS_LATE (at-defaults.c queues programs.conf and the session set's start) | the record of what the world started | pane %N, pid, job name |
| move | `@ordos-move-answer`, `@ordos-move-id`, `@ordos-move-window` (server-move.c) in the global options | 2837 `server_move_restored` (answers the asker, starts the window again) | the move's own answer and the window to start | role instance ids, move id |
| flight | nothing in the stream; EVENT_SERVER_ENDING "handed over to N" (2213) marks the record, and EVENT_SERVER_STARTED with "handed" keeps the old recording | (its listener) | the flight record's note | nothing |

Pane export and import (`server_upgrade_export_pane` 2863, `server_upgrade_import_pane`
2961) write and read one pane's record with the same functions as the move: in step 4 they
become sessions' own commands over the sessions part's pane record (interfaces.md 4.5).

**The parts, versions and order (v6).** Each part starts at version 1 in stream v6
(`"ordos-move"`, 6, the client protocol version, then name, version, length and bytes per
part, interfaces.md 4.5). The order is interfaces.md 4.3's table, which keeps today's:

| Phase | Order | Today |
| --- | --- | --- |
| busy | platform, sessions, requests | `upgrade_busy`: conpty, a restore, a job, a connecting client; then requests' busy before panes and clients (the one difference: only which reason shows) |
| prepare (old) | sessions | `upgrade_flush_clients`, prompt history |
| spawn | conductor | `upgrade_spawn` with the state and answer pipes |
| quiesce (old) | sessions | `upgrade_stop_panes` |
| save (old) | platform, sessions, requests, window, roles, move, flight | as the table above, top to bottom |
| restore (new) | the same | as written |
| adopt (new) | platform, roles, sessions | `win32_ipc_import`; `started_adopt`; each pane's job |
| answer | conductor | "ok"; the old build exits with no handlers |
| start (new) | sessions | consoles resumed, sizes, terminals asked again |
| moved (new) | roles, sessions, requests, move | EVENT_DEFAULTS_LATE, `session_set_changed`, `server_tool_moved`, `server_move_restored` |

Two orders inside today's single stream are not part boundaries and have to be split with
care: requests' subscriptions and the window's drawing state are inside each client's record
(sessions'), so in v6 each piece writes a list of (client number, its bytes) and the sessions
part restores clients first; and the hidden options are written inside the global options,
so each leaves them for its own part (interfaces.md 4.8) and sessions stops carrying them.

**What the v5 reader keeps, for the cutover's bridge only** (interfaces.md 4.5): the frame
of a v5 stream, read by the conductor in today's order; it hands sessions the whole stream
from the ids object to the clients, with two hooks that pass each tool client's subscription
bytes to requests (`server_tool_upgrade_restore` at version 5) and each window client's
drawing bytes to the window (`tty_cells_upgrade_restore`, after `upgrade_skip_panel`); and
after the global options are read, each hidden option to its piece at version 5:
`@ordos-started` to roles, `@ordos-errors` to requests, `@ordos-move-*` to the move,
`@ordos-low-pipe`, `@ordos-names-port`, `@ordos-processes`, `@ordos-untold-jobs` to the
platform. v1 to v4 (`upgrade_legacy_key`, upgrade-v1-keys.h, `upgrade_old_keys`) go with the
cutover build, as interfaces.md says.

## Step 4, as built (split-6, TMUX-288)

### Item 1: the conductor (204cd6d9)

- `move/conductor.c` holds the run, the wait for a quiet moment, `upgrade-server`'s request and
  status, and the new build's restore. One table, `move_order`, holds each phase's order
  (interfaces.md 4.3): busy platform, sessions, requests; prepare and quiesce sessions; save and
  restore platform, sessions, requests, window, roles, move, flight; failed requests, roles, move;
  adopt platform, roles, sessions; start sessions; moved roles, sessions, requests, move. A part
  not registered is skipped; a registered part with no place in the save row, or with a function
  for a phase whose row leaves it out, refuses the move (old build) or the restore (new build)
  with the cause, rather than being dropped silently.
- The run keeps each OS's order: Windows prepare, spawn, quiesce, save, write, wait for "ok";
  Linux and macOS prepare, quiesce, save (the parts list the descriptors to keep with
  `handover_keep_fd`), spawn, write, wait. A failure after quiesce resumes each part in reverse
  save order; then each part's `failed`.
- Stream v6: `"ordos-move"`, 6, the client protocol version, the number of parts, then per part
  its name, version and bytes (`handover_put_data`). The new build refuses a part it has no
  piece for, a part outside its `oldest`..`version`, and the absence of a part that may not start
  empty.
- Nothing calls the move: server.c starts a handed-over server with `handover_restore_run` (the
  conductor registers `move_restore` with `handover_restore_set`); the wait hears
  `EVENT_LOOP_DONE` (new, raised where `server_upgrade_loop` was called, after the clients are
  drawn); `#{server_upgrade}` asks the value the move registers (`format_register`).
- sessions is the first part (server-upgrade.c, the core's own, registered in `server_start`):
  its version 1 is laid out as a version 5 stream's body, so a `"tmux-upgrade"` stream is read by
  handing its body to sessions at `HANDOVER_OLD_STREAM | version`.
- Changes of behaviour: the stream's frame (a build from here on hands over only to a build that
  reads v6; it still takes tmux's v5); a bad magic is "not a move's state".

### The two nested places, settled before coding them

1. **Bytes inside a client's record** (requests' subscriptions, the window's drawing state).
   In v6 sessions' client record ends with the reported colours. requests' part holds its kept
   errors and then, for each tool client, its number and its object; the window's holds, for
   each window client, its number and its object. Restore runs sessions, requests, window, so
   each finds its clients by number. A window client's tty is the core's
   (`client_window_tty`, its size, `TTY_INHERITED`, set by sessions); its cells are the link's
   (`tty_cells_create`, made by the window's restore before it reads them). Nothing draws
   between the two: drawing starts after `start`. requests' restore renames each tool
   (`client_rename_tool`) as today, so a tool with no subscriptions is still listed. In the
   bridge, sessions' v5 client reader keeps, by client number, the bytes after its own fields (a
   tool's: everything after the colours; any other's: after the side panel it skips), copied
   (`handover_old_client_keep`); requests and the window at the old version take those of their
   clients (`handover_old_client`, `client_is_tool`, `client_is_window`); a window with none gets
   fresh cells, as today's `o.left != 0`. sessions frees what is kept when it starts.
2. **Hidden options in the global options** (`@ordos-errors`, `@ordos-started`,
   `@ordos-move-*`, the platform's four). Each piece writes its state into its own part and stops
   setting the option, so sessions stops carrying it without a special case. In the bridge,
   sessions restores the old build's global options as written, hidden options included, and
   each piece's restore at the old version reads its own option there and removes it (as each
   import does today: `server_tool_errors_import`, `started_adopt`, the platform's imports).
   `@ordos-readiness` is a pane option, not a global one: roles' step decides it.

- The orders inside phases that move with the pieces: busy (requests' "a request from a tool
  that has gone" and each tool's running request are asked after sessions' panes and clients:
  only which reason shows first changes, as interfaces.md 4.3 says); moved (sessions' focus
  update now runs before Moved to subscribers and the asker's answer, which keep their order).

### Item 2: each piece's own part

| Part | Commit | Version 1 holds | Restored / adopted | Covered by |
| --- | --- | --- | --- | --- |
| platform | d593b55c | the listening socket; on Windows the discovery pipe, its port and nonces, the low pipe, the jobs' completion port, and the platform's records (names port, jobs not yet told, ended processes), which the core now keeps in its own table (`handover_platform_state_*`) rather than hidden options | first; adopts the discovery pipe first | every move test; `errors_logged_before_a_subscribe_reach_it`, regress `win32-programs.sh` |
| sessions | 204cd6d9, 6cd5a37f, f6f7d3cd, a6778934 | ids (with the next client number), options, environment, keys, buffers, tabs and panes, sessions, clients (each ending with its number) | second; attaches its clients in adopt, after every part has restored; holds each pane's job | every move test |
| requests | d0e9f04c | kept errors and their next number; each tool by number with its subscriptions, Waits and WaitMoves | after sessions; Moved on moved and failed | `errors_logged_before_a_subscribe_reach_it`, `an_idle_tool_is_carried_by_a_move`, `a_subscription_outlives_the_sessions_roles_move`, `a_wait_move_reaching_the_old_build_is_carried` |
| window | 38b15c8e | each window client by number with its drawing state; the link makes the cells as it reads | after requests | `carried_across_upgrade_server`, `upgrade_server_with_a_menu_open`, `a_whole_move_with_a_menu_open` |
| roles | 90ef2f1c, 43cdab8b, 46a4c0df | the started record, noted on every change (each line's job named while it can still be looked up) | after the window; adopted before sessions' adopt | `a_successor_outlives_the_sessions_roles_upgrade`, `a_moved_sessions_role_starts_no_background_role_again`, `a_carried_connection_places_what_it_starts` |
| move | d4509399 | the last move number, the answer handed to the new build, the windows it starts | last; answers on moved, fails its pending roles on failed | `move_with_the_sessions_role_answers_by_wait_move`, `a_wait_move_reaching_the_old_build_is_carried`, `move_told_where_opens_a_window` |
| flight | none | carries nothing: its "handed over" is its EVENT_SERVER_ENDING listener, its kept recording EVENT_SERVER_STARTED's "handed" | | regress `win32-flight.sh` (upgrade-server reports nothing) |

Found by runner-2 and runner-3, each fixed in its own commit:

- **Client numbers were not carried** (d0e9f04c, 38b15c8e; fixed 6cd5a37f): the new build gave
  restored clients new numbers, so requests' and the window's parts found none of theirs.
  sessions now writes each client's number and the next one; the bridge gives v5 clients new
  numbers and keys their kept bytes by those.
- **A window's session was set before its cells existed** (38b15c8e; fixed f6f7d3cd): the new
  build died ("the new server exited"). Clients are attached in sessions' adopt, after every
  part's restore, before "ok".
- **roles' part compiled out** (90ef2f1c; fixed 46a4c0df): `HAVE_SERVER_UPGRADE` is defined by
  handover.h, which roles' header did not include, so no roles part was saved and a role
  successor's job closed with the old build. The conductor now refuses a move whose table names
  a part nobody registered. (43cdab8b, noting the record per change rather than at save, was an
  earlier guess at this failure; it keeps the old timing of the job names and stays.)

Other changes of behaviour: the busy reasons of requests come after sessions' (only which shows
first); sessions' focus update runs before Moved and the asker's answer; `@ordos-started`,
`@ordos-errors`, `@ordos-move-*`, `@ordos-low-pipe` and the platform's three records are no longer
options anyone can read (`show -s`); `@ordos-readiness` stays a pane option (set from the command
line and the program table, carried with the pane's options).

### Item 3: stream v6 and the v5 reader (2b54f1a1, test 4a7da994)

- The new build reads v6 and, of tmux's streams, only version 5. What the v5 reader still
  reads, for the cutover's bridge only: the frame (`"tmux-upgrade"`, 5, the protocol version)
  in the conductor; the body as sessions' part at `HANDOVER_OLD_STREAM | 5` (v6's sessions
  layout plus the socket object at its start, the bytes after each tool's and window's client
  record, kept by client number for requests and the window, the side panel's zero); and the
  hidden options in the global options, which each piece takes at the old version
  (`@ordos-started` roles, `@ordos-errors` requests, `@ordos-move-*` the move,
  `@ordos-low-pipe` and the three records the platform). Every other part is restored at the
  old version with nothing to read. A release after every home PC has cut over deletes it.
- Gone: v1's numbered keys (upgrade-v1-keys.h, `upgrade_legacy_key`), the footer layout test,
  the pre-v3 pane layout, the pre-v4 side panel entries, pane files other than version 5.
- `a_v5_stream_from_tmuxs_release_restores` (requests.rs, Windows, ignored by default): tmux's
  installed release serves a world on the test's own socket, its upgrade-server hands it to
  this build, which keeps the pane, its program (still answering keys) and its screen.
- 4a7da994 alone does not build (it took the header's removal with the test); 2b54f1a1 is the
  code.

### Owed to the proofs window (written down, not run here)

1. **The rehearsal from Nelson's live tmux release.** On a PC with the release installed, a
   throwaway world from the release's tmux.exe (`-L <name>`, never `at`), with what the live world
   has that crosses the bridge: a person's terminal attached in a pane of an outer server, a
   window (at-terminal) attached, a tool subscribed with a Wait, a role started outside panes
   with a successor, a pane program's successor, kept errors, a menu resident. Then the release's
   `upgrade-server <ordos build>`. Check: the new build is the server; every pane, program and
   job survives the release's exit; the window keeps drawing (its cells, pictures, background);
   the tool gets Moved and its Wait answers; the started record lists the role and its
   successor (`list-roles`); kept errors replay; `list-processes` shows the ended records; the
   world's log has `upgrade: reading tmux's stream version 5` in the new build's -vv log and no
   hidden `@ordos-*` option left (`show -s`). Then a second move, ordos to ordos, from that world.
2. **A move between two ordos builds that differ in the sessions role, in a world.** Two builds
   of this branch whose `roles.json` differ only in the sessions role; `ordos move` from the first
   to the second with the same set attached as above. Check the per-role answers (`moved` for
   sessions, `unchanged` for the rest), that the stream's parts are platform, sessions, requests,
   window, roles, move (the old build's -vv log lists each with its size), that every pane and
   role survives, and a refused case: a build whose table names a part it doesn't register
   refuses the move and the old copy carries on.

## Step 5, the crates: read and planned (split-6, not started)

Read at 2b54f1a1 against interfaces.md section 5. The measure (docs/split/measure.py, which
now counts server-upgrade.c as sessions' own, since it is sessions' part of the move and the
encoding) gives, per piece, the core's by-name calls into it, its calls past the public headers,
and its files including tmux.h:

| Piece | Core calls it | Its private calls | tmux.h | Calls into other pieces |
| --- | --- | --- | --- | --- |
| platform | 112 (sessions depends on it) | 0 | 0 | none |
| flight | 0 | 0 | 0 | platform |
| roles | 1 (tmux.c's C `main`, not the crate's) | 1 | 0 | platform |
| requests | 0 | 0 | 0, plus glue.c (the known reach) | platform |
| window | 0 | 0 | 0 | platform, roles 4, **move 2** |
| move | 0 | **36, and 15 fields** | **3** (server-move.c, cmd-upgrade-server.c, conductor.c) | platform, roles 18, requests 1, window 1 |

So four pieces could be crates now; the move and the window wait on the work below, and four
findings change interfaces.md 5.1 or need a ruling.

### What has to happen first

1. **The move's cut** (its own step, like the others'): server-move.c and cmd-upgrade-server.c
   into move/ with conductor.c, on public headers only. Its 36 private calls group as: command
   arguments and the queue (`args_*`, `cmdq_*`, `cmd_copy_argv`/`cmd_free_argv`: command.h has
   them), options on the server (`options_*` on global options: `option_server_*`), the
   environment (`environ_*`: options.h has them), the log and messages (`server_add_message`:
   `message_add`; `event_raise_text`: `event_raise`), the notice's menu (`menu_create`,
   `menu_add_item`, `menu_display`, `menu_free`, `server_client_clear_overlay`: a new public
   menu call, the screen's interface's), and respawning a pane for a role (`spawn_pane`,
   `server_destroy_pane`, `window_pane_find_by_id`, `server_status_window`,
   `server_redraw_window_borders`, `client_by_id`, `server_client_unref`: a new
   `pane_respawn` by number and the client hold/release that exist). The conductor also reads
   `socket_path` (`world_socket_path`) and `PROTOCOL_VERSION` (connection.h should publish it)
   and uses libevent's timer directly (a public deferred call, or libevent's header, which
   pieces then share). `upgrade-server` registers as the move's command (`ordos move`'s
   in-place half) off cmd.c's table. The move's calls into roles, requests and the window are
   allowed (the move depends on every piece).
2. **The window's two calls into the move** (5.2: nothing depends on the move):
   `server_move_window_coming` (raise-window waits for a window a move is starting) becomes the
   conductor telling the link (`window_coming_set`, the window's public call the move makes);
   `server_upgrade_request` in tty-at.c (a terminal speaking another at-protocol version asks
   for a move) is dropped, interfaces.md 4.9: a change of behaviour, its own commit.
3. **at-defaults.c to ordos/ordos** (kb `ordos-command-names`): in this repo it becomes the entry
   crate's C (a `defaults/` folder the root crate compiles), with its own registration of
   EVENT_DEFAULTS, EVENT_DEFAULTS_LATE and EVENT_OPTION_DEFAULT, taken out of roles/register.c.
   It uses only the public headers (roles.h brings them; it calls nothing of roles'). Only
   roles' three listeners hear these events today, and each only calls at-defaults
   (`at_defaults_init`, `_late`, `_option`), so moving them changes no order.

Done since the plan was written (compile-only, not run): 2 above, as 93f01f2a (the move tells
the link how many windows it is starting, `window_move_coming`) and 37e3067a (the link's own move
request dropped, a change of behaviour). Measured after: the window calls the move 0 times; the
move's cut (1) is next, then the crates.

### Findings that change interfaces.md 5.1 (for the hub)

- **libevent goes with the platform, not sessions.** osdep-windows.c and win32-pty.c use
  evbuffers, and the platform depends on nothing above it, so libevent (and compat's imsg) is
  compiled by ordos-platform (or a crate below it), not ordos-sessions as 5.1's table has it.
  utf8proc and logline stay with sessions.
- **The language's C is compiled once, by the language.** roles, requests, window and move each
  compile against at/wire.pb-c.h; today at-tmux's build.rs compiles the language's C
  (DEP_AT_LANGUAGE_C). With several crates it must be one static library: at-protocol's
  gen/rust build.rs compiles gen/c itself and publishes its include folder; the pieces only
  include. That is a change in at-protocol.
- **sessions reads one of the language's headers**: format.c's table is generated from
  at-fields.h (the typed fields), so sessions depends on the language's headers, though not on
  its code. 5.2 says sessions does not depend on the language; either at-fields.h's table moves
  to requests (it serves typed answers), or sessions takes the language's include folder only.
- **requests' glue.c** (the known reach) includes tmux.h until the names phase regenerates the
  glue for the public command interface. Until then requests' build.rs needs sessions' private
  include folder for that one file: ordos-sessions publishes it under a name of its own
  (`cargo:private_include`) and requests' build.rs uses it only for glue.c, an exception named
  in both build.rs files that ends with the names phase.

### The shape in this repo, then the repos

- First as one Cargo workspace here, a member per piece folder (platform, root sessions,
  roles, flight, requests, window, move), each with its Cargo.toml, `links = "ordos-<piece>"`,
  a build.rs compiling its folder's C with cc into a static library and printing
  `cargo:include=` for its public headers and `cargo:commands=` for its nouns and verbs. The
  root crate becomes the entry stand-in (the `tmux` bin, src/lib.rs's register of every piece,
  the defaults, the tests, and the check that no two pieces register one noun, which build.rs's
  `commands` does today). Moving each member into its own repo is the step after, by `git
  filter-repo` of its folder, keeping history.
- Link order: each piece's library names the core's functions, the core names no piece, and the
  platform names nothing above it, so dependents-first order (cargo's) links on GNU ld and MSVC
  with no cycle once libevent sits with the platform.
- Order of work, each compile-only here and its piece's tests on upstairspc after: the move's
  cut (1) and the window's two calls (2); then the platform and sessions crates; then flight,
  roles, requests (with its exception), window, move; then the defaults (3) and the entry.

## Step 5, as built (split-7, TMUX-294)

### Done (each compile-only: cargo build -j 4 on Windows, gcc -fsyntax-only in WSL on the files changed)

| Commit | What |
| --- | --- |
| dd7f2246 | **The move's cut.** server-move.c and cmd-upgrade-server.c are in move/ with conductor.c, each including only move/move.h. Measured: the move calls nothing private, no move file includes tmux.h, the core calls it by no name; it calls roles 15, requests 1 (`requests_tell_moving`, requests' new public header `requests/include/ordos/requests.h`), window 1 (`window_move_coming`), platform 16. The running roles are roles' (`roles/running.c`, `roles_running()`, by pane and client number), and list-roles is roles' (noun role, verb list). The move registers move-world (ordos move), wait-move (ordos wait-move) and upgrade-server (no noun yet); the entry shares the noun `ordos` (src/lib.rs, `command_noun_share`). New public calls: `pane_running`, `pane_is_exited`, `pane_respawn`, `pane_destroy`, `client_is_focused`, `client_replace`, `client_menu`, `client_clear_overlay`, `option_pane_get`, `option_pane_number`, `option_pane_set_number`, `connection_protocol_version`; the platform's `platform_process_alive`, `platform_process_file`. Changes of behaviour: those four commands take their name-order places in list-commands; a pane gone before its respawn fails "its pane has gone". |
| ab838923 | The bridge test `a_v5_stream_from_tmuxs_release_restores` waits on the release's server process (its process object) instead of asking this build's display-message every 100 ms: runner-3 at 2b54f1a1 found the release "waiting: a client is connecting" for all 30 s, the flight folder logging a lost client about 8 times a second; each poll was a client connecting to the release. |
| 5bc5c674 | The hub's ruling 2: the language's C comes compiled from at-language (at-protocol `ord-23-split` 1ebf960, off `att-55-ordos-names` dc06671: gen/rust's build compiles at/*.pb-c.c and protobuf-c.c into `at_language_c` and publishes gen/c as `DEP_AT_LANGUAGE_INCLUDE`). build.rs drops those files and compiles only at-glue.c (requests' exception). Cargo.toml's local path is now at-protocol's `ord-23-split` worktree, so a runner needs that worktree at the same relative place. |
| 11d7789b | window-picture (the join's att-128-picture) in the link, by client number, registered by `window_register` (noun window, verb picture), ahead of the merge. |
| 7b12b4e3 | role-ready from a running pane's own program (the join's f738b234) by public calls (`pane_of_pid`, `pane_running`), ahead of the merge. |
| 5732837e | The hub's ruling 3 as amended: sessions owns `include/ordos/format-fields.h` (192 fields) and format.c builds its table from it; `requests/fields.c` checks the language's AT_FIELDS against it at compile time (a `_Static_assert` per field on `FORMAT_FIELD_TYPE_<name>`, and the counts). Fail-first: gcc refuses a changed type, a missing variable and an extra one; MSVC refuses a changed type (C2338). |

interfaces.md (ordos `ord-23-split-design`, pushed): 4902616 the rulings 1, 2 and 4 as section 5.1a;
cb12b33 ruling 3 as amended. Ruling 4's name is `ORDOS_EXCEPTION_REQUESTS_GLUE` (used in both
build.rs files once the requests crate exists).

### The merge of att-55-ordos-names (not done: next; 2b54f1a1's cycle is green but for the bridge test, so it may go now)

Merge **fa91a16f** (the hub's latest: b61a5372, ea91d6c3's rewritten successor test, and resident.c's
debug line, `--debug-log` under -v, and 'R' only when a menu's size changed). A trial merge of
ea91d6c3 (aborted) conflicted in cmd.c, move/server-move.c, requests/server-tool.c,
roles/cmd-role.c, server-upgrade.c, tests/requests.rs, tmux.h, and server-window.c (deleted here).
How each goes:

- **cmd.c, tmux.h**: this side throughout (the join adds `cmd_window_picture_entry` to the table and
  roles', requests' and the move's declarations, all pieces' own here).
- **server-window.c** (root): delete it; window/server-window.c has window-picture (11d7789b).
  **roles/cmd-role.c**: this side (7b12b4e3).
- **roles/resident.c**: auto-merges (the frame holding only the end of a synchronised update
  dropped, fa91a16f's debug lines); check it uses no private call.
- **spawn.c and `server_move_role_line`** (6e07c81e): the rule for which one-string pane line is a
  role's own process is roles' (it reads `roles_role_of`): make it roles' public
  `roles_role_line(line, &argc, &argv)` beside `roles_pane_words` (the old
  `server_move_pane_words`, which must read such a pane the same way). spawn.c is the core and
  names no piece: a registration in objects.h, as `client_caller_register`:
  `pane_line_register(int (*)(const char *, int *, char ***))`, which roles fills in
  `roles_register`; spawn.c asks it where 6e07c81e calls `server_move_role_line` (Windows and Unix
  halves). The test `a_role_in_one_string_is_its_own_process` comes with it.
- **environ.c, cmd-set-environment.c, cmd-parse.y, cmd.c** (the environment-changed set, ba9a01f9):
  `environ_change` calls `server_tool_environment_changed(s, name, value)` and the new pane's
  environment `server_tool_environment_number()`, both requests' by name. The first becomes an event
  (`EVENT_ENVIRONMENT_CHANGED`, facts: session number or ORDOS_NONE, the name, the value as `text`,
  NULL for none) requests hears; the second a registration (options.h:
  `environment_number_register(uint64_t (*)(void))`, requests' counter; 0 with none registered).
- **requests/server-tool.c**: the join generalised the kept errors into `struct kept_events` with two
  kinds (errors `@ordos-errors`, environment changes `@ordos-environment`), exported and imported
  through those options. Here the kept errors are requests' part (step 4): keep `kept_events`, write
  both kinds into requests' part version 1 (errors, then environment changes: each its next number
  and its ring; no shipped build wrote v1), and in the v5 bridge take `@ordos-errors` and
  `@ordos-environment` from the global options as the errors are taken today. The answer setters
  stay in glue.c (add `GLUE_SETTER(picture, At__PictureTaken, picture, AT__ANSWER__ANSWER_PICTURE)`).
  The join's `server_tool_kept_export`, `_exported` and `_import` calls in server-upgrade.c go.
- **server-upgrade.c** (a2f55fc9, 92b92cd9, 519fb4fe; sessions' part here): nothing is written to a
  console during the hand-over; `win32_pty_stop` keeps what the console didn't take in the pane's
  output buffer, saved after the spare-space row in the pane record (sessions' part, shared with
  export-pane and `split-window -M`), given first by the next build, given back on failure. The
  step log lines ("upgrade-server hands over step=... new_pid=", "takes over step=...", "failed
  why=") go where each step now is: the conductor's own steps in move/conductor.c, sessions' (stop
  panes, save) in its part functions. win32-pty.c and win32-platform.h are the platform's and
  auto-merge.
- **move/server-move.c**: the join's lines are the role-line rule (to roles, above) and the move
  reading panes through it; take them in the cut's terms (public calls, roles' public header).
- **tests/**: the join's side (events.rs needs `..Default::default()` on Subscribe for dc06671's
  `environment_after`).

After the merge: one full cycle (fmt, build, clippy, every Rust test, Windows regress, Linux
regress, the bridge test with --ignored) on the merged head, asked of runner-3, against at-protocol
`ord-23-split` 1ebf960 at the Cargo.toml path.

### Then the crates (interfaces.md 5.1, 5.1a)

In order: platform (with libevent, ruling 1), sessions (publishes include/ordos and, for glue.c
only, its private folder under `ORDOS_EXCEPTION_REQUESTS_GLUE`), flight, roles, requests (with
fields.c and glue.c), window, move; then at-defaults.c to the entry's defaults (roles/register.c's
EVENT_DEFAULTS, EVENT_DEFAULTS_LATE, EVENT_OPTION_DEFAULT listeners move with it) and the entry.
One full cycle at the end.

## Step 5, as built (split-8, TMUX-295)

### The merge of att-55-ordos-names fa91a16f (3d72e734), then edce1af3

Resolved as planned above, with interfaces.md 5.1a rule 5 (ordos `ord-23-split-design` 3e81216, split-8's
amendment) for the three registrations the join's by-name calls became:

- **The role line** (6e07c81e): roles' `roles_role_line` beside `roles_pane_words`; the core's spawn.c asks
  `pane_line_words`, which roles fills with `pane_line_register` (objects.h). A shell line naming a role is
  read as the shell's words through a new public `pane_shell_words` (the pane's shell and `/c` or `-c`).
- **Environment changes**: `environ_change` raises `EVENT_ENVIRONMENT_CHANGED` (session or ORDOS_NONE, name,
  text the new value or NULL); requests hears it, numbers, keeps and tells it. `ORDOS_ENVIRONMENT` is
  `environment_number()`, filled by requests with `environment_number_register` (options.h).
- **requests' part** version 1: kept errors, then kept environment changes (each its next number and ring),
  then the tools. The v5 bridge takes `@ordos-errors` and `@ordos-environment` from the global options. The
  option export functions are gone.
- **server-upgrade.c**: the join's a2f55fc9 and 92b92cd9 in sessions' part (nothing written to a console;
  what it didn't take stays in the pane's output buffer, saved after the spare-space row, given first by the
  next build or back on failure; export-pane alike). The step log lines: the conductor's own in
  move/conductor.c (started, saving, "sent the state; waiting for the new build to take everything over",
  failed; the new build's reading, restoring, "holds everything", failed), sessions' "stopping the panes'
  consoles" in its quiesce.
- roles/resident.c: fa91a16f's debug lines, with a local visible-bytes helper for the core's `utf8_stravisx`.
- edce1af3: the bridge test's failure after the hand-over prints the client's exit and stderr, the flight
  folder and the world's log (build-3's run on ab838923 failed there, "this build doesn't serve the world
  after the release's server exited", with nothing to read).

### The crates (0e7c0b60, 6c758fe5, 4a79e4f4, e3009cc0)

| Crate (links) | Folder | Compiles | Depends on | Publishes |
| --- | --- | --- | --- | --- |
| ordos-build | platform/ordos-build | (build helper) the core's defines and flags per OS, deps' include folders, CMakeLists.txt's lists by folder, the command scan | cc | |
| ordos-platform | platform/ | its files (CMake lists; Linux osdep and compat), then libevent, logline (5.1a rule 1; logline too, since win32-crash.c writes a log line) | | include (its headers, libevent's, logline's); config (config/linux.h) |
| ordos-sessions | sessions/ (C at the root) | the root's files, Linux's compat/utf8proc.c, then utf8proc; palette-descriptions.h | platform | include (include/), private_include (the root, ORDOS_EXCEPTION_REQUESTS_GLUE), commands |
| ordos-flight | flight/ | its files | platform, sessions | commands |
| ordos-roles | roles/ | its files | platform, sessions, at-language | include, commands |
| ordos-requests | requests/ | its files, server-tool.c, fields.c; glue.c and at-glue.c with sessions' private folder (the exception), archived in the same library | platform, sessions, at-language | include, commands |
| ordos-window | window/ | its files, tty-cells.c, server-window.c, then the at-protocol library | platform, sessions, roles, at-language | include, commands |
| ordos-move | move/ | its files, server-move.c | every piece, at-language | commands |
| at-tmux (tmux) | root | defaults/ (at-defaults.c and register.c: the three listeners, `defaults_register`) | every piece | commands (every piece's, a name two define refused) |

- Each library is named `ordos_<piece>`; within a crate, what it calls comes after it (platform then libevent
  then logline; sessions then utf8proc; window then at_protocol), and cargo orders crates dependents first,
  so GNU ld reads each once. Not linked on Linux here: the cycle proves it.
- A crate nothing names isn't linked: the entry names each (`use ordos_<piece> as _`), and each piece's lib.rs
  names its dependencies.
- The language's path in every Cargo.toml names at-protocol's `att-55-ordos-names` worktree folder (the hub's
  rule); this branch needs at-protocol `ord-23-split` 1ebf960 there. On nelsonpc, where that folder holds the
  join branch, compile in a throwaway tree with both repos at those relative places.
- CMakeLists.txt lists defaults/at-defaults.c and defaults/register.c in place of roles/at-defaults.c. The
  CMake build's C main still calls no piece's register (as before).
- Moving each crate's folder to its own repo (`git filter-repo`) is the step after. What each then needs: the
  pieces read CMakeLists.txt at the root and dep/ (platform's libevent and logline, sessions' utf8proc,
  window's at-protocol), which go with them.

## Step 5, as built (split-9, TMUX-296)

### The bridge (aa8948a2): passed

The bridge worked on edce1af3 too; the test asked the wrong name. Since fdbb4260 ("A moved server serves under
its own build's name") the new build renames the discovery pipes from the release's `tmux-<user>-<label>` to
its own `ordos-<user>-<label>` (server.c `server_own_endpoint`), and edce1af3's flight record,
`ordos-upstairspc-att55-v5-3840-27692.rec`, shows this build serving there, while the test asked the old name
with `-S`, which nothing serves after the hand-over. Its cleanup killed by the old name too, so that run's
server (pid 27692) stayed running on upstairspc until runner-4 ended it by its PID.

aa8948a2: the test asks this build by the label (`-L`) and checks it serves under its own path; on a failure
it says whether this build's process (its flight record's pid) still runs or has ended, prints the flight
records and keeps the world folder; its end kills this build by the label. The new build's log gains three
steps: "started the parts; the server listens next" (move/conductor.c, after the moved parts), "serving under
this build's name" with both paths (server.c, when it renames), and "listening" (server.c, after
EVENT_SERVER_LISTENING, for a handed-over server). runner-4 ran it once on Windows: 1 passed, 1.89 s, nothing
left running.

interfaces.md 5.1a's logline ruling (item 3 of split-9's brief) was already written by split-8 (ordos
`ord-23-split-design` 35ee28b).

## The split's last step: each piece in a repo of its own (split-9, planned; nothing created)

Read against ordos `ord-23-org-plan` docs/org/plan.md (3207fff): step 8 creates the seven repos with
`forgejo-management create ordos/<piece>` once this branch is proven in place; its 1.2 item 1 the hub has
settled: `nelsong6/at-tmux` itself becomes ordos/sessions (interfaces.md 5.4 as amended, ordos
`ord-23-split-design` 11e71f0), so six repos are new. Nothing here creates a repo, pushes or changes
Forgejo.

**The proof** is `docs/split/extract.py`: from a head it makes each repo in a scratch folder, side by side
under the names the organization will have, applies each one's stand-alone change, and with `--build` runs
`cargo build -j 4` in each in the order below (one shared target folder, below-normal priority).
`--history` makes each repo by `git filter-repo` from a clone, with the paths below, and commits the
stand-alone change in it (it needs `git filter-repo` on PATH: a pip install of git-filter-repo into the scratch folder, its folder on PYTHONPATH). Run here at 9ba06897, with and without history: every repo built against the others; see "What has run where".

### What each repo takes

Paths are the head's; "before" are the paths the split moved the files from, which `--history` keeps so the
history and blame carry on: after the renames each lands on the same name it had before the split.

| Repo | Takes (lands at) | Before the split (lands at) |
| --- | --- | --- |
| ordos/platform | `platform/` (root, `ordos-build/` a second crate of its workspace), `wer/`, `config/`, `dep/libevent/`, `dep/logline/`, `dep/vcpkg-overlay-ports/logline/`, `dep/vendor.sh`, `dep/fetch.sh`; not `platform/compat/utf8proc.c` | `win32/`, `compat/`, `osdep-*.c`, `xmalloc.c` (same names), `compat.h` and `xmalloc.h` (`include/`) |
| ordos/sessions: at-tmux itself, transferred and renamed (the hub's ruling) | everything no other repo takes, in place; at the stand-alone change `sessions/` moves to the root and `platform/compat/utf8proc.c` to `compat/utf8proc.c` (only sessions compiles it, with utf8proc) | not filtered: its whole history, tmux's and the fork's, with one removal commit per other piece in the order below |
| ordos/flight | `flight/` (root), docs `flight-record.md`, `key-trace.md`, `typing-latency.md` | `flight.c`, `key-trace.c`, `tty-record.c`, `cmd-key-trace.c` |
| ordos/roles | `roles/` (root) | `started.c`, `at-programs.c`, `resident.c`, `listening.c`, `cmd-start-program.c`, `cmd-open-outside.c`, `cmd-role.c`, `cmd-processes.c` |
| ordos/requests | `requests/` (root) | `server-tool.c` |
| ordos/window (the link, a crate of its own in at-terminal's workspace; the proof gives it a folder of its own) | `window/`, `dep/at-protocol/`, `dep/vcpkg-overlay-ports/at-protocol/`, docs `at-protocol.md` | `tty-at.c`, `tty-cells.c`, `server-window.c`, `cmd-raise-window.c` |
| ordos/move | `move/` (root) | `server-move.c`, `cmd-upgrade-server.c` |
| ordos/ordos (the entry, merged into ordos's own crate) | the root crate (`Cargo.toml`, `build.rs`, `src/`), `defaults/`, `tests/`, `regress/`, docs `built-in-settings.md` | `at-defaults.c` and `roles/at-defaults.c` (`defaults/at-defaults.c`) |

Every repo also takes COPYING (tmux's ISC licence) and `.cargo/config.toml` (the static C runtime, `/MT`, as
the CMake release links it: a dependency's cargo config doesn't reach a repo's own tests).

What no piece takes stays in ordos/sessions where it is (37 files at 9ba06897, which the script writes out as stays-in-sessions.txt): the CMake build and its packaging (CMakeLists.txt, CMakePresets.json, vcpkg.json), the autotools build (Makefile.am, configure.ac, autogen.sh, mdoc2man.awk), at-app.json, `.github/`, `.travis.yml`, `.githooks/`, AGENTS.md, CLAUDE.md, TESTING.md, TODO.md, README.ja, README_WIN32.MD, example_tmux.conf, presentations/, docs/split/, Cargo.lock. The CMake build, its packaging and at-app.json build and install the live tmux release until the cutover; after the removals they describe a program that is no longer in the repo, so they go with the cutover that retires that release (not part of this step).

**With history, every piece.** sessions is at-tmux (the hub's ruling, interfaces.md 5.4 as amended): transferred and renamed, so its history and its merge base with upstream tmux (SYNCING) stay as they are and nothing is filtered; each other piece leaves it by one removal commit, in the order below. Each other piece is extracted with its history by `git filter-repo`: its files are tmux's and the fork's, their commit messages carry why each line is there (the TMUX-, ATT-, ORD- work packages), and because each file lands on the name it had before the split, `git log` and blame read straight through. filter-repo keeps only commits touching a piece's paths, so a small piece's history is small. The window link and the entry join existing repos: each is filtered as above, its paths renamed under its folder there, and merged (`--allow-unrelated-histories`).

### What Cargo.toml and build.rs become (the stand-alone change, one commit in each repo)

- **Dependencies.** Each `path = "../<piece>"` becomes `{ git = "https://forgejo.romaine.life/ordos/<piece>",
  tag = "v…" }`; `ordos-build` becomes the same with the platform's URL (cargo finds a crate by name in a git
  repo's workspace); `at-language` becomes ordos/language by tag. In the proof the repos sit side by side, so
  the path dependencies stand where the tags will, unchanged, and at-language names the given folder.
- **Workspaces.** platform's Cargo.toml gains `[workspace] members = [".", "ordos-build", "wer"]`; the entry
  loses at-tmux's workspace (its members are other repos now). Each other piece is a single crate.
- **ordos-build** (the one helper, in platform): `root()` is the crate's own folder (each piece's C is at its
  repo's root), the lists are read from the repo's `sources.cmake`, and `piece_files` returns the whole list.
  `sources.cmake` is CMakeLists.txt's four lists (TMUX_SOURCES and the Windows osdep, compat and win32 lists)
  cut to the repo's files, by where they land, in the same syntax, so the reader is unchanged; an empty list
  holds a comment line.
- **Each build.rs**: `root.join("<piece>")` is the root and `"<piece>/x.c"` drops its folder (platform's Linux
  compat list, requests' glue.c, server-tool.c and fields.c, window's tty-cells.c and server-window.c, the
  move's server-move.c); sessions compiles `compat/utf8proc.c` from its own repo; wer reads `win32/` beside it.
  Nothing else changes: the include folders still come from `DEP_ORDOS_<PIECE>_INCLUDE`, and
  `ORDOS_EXCEPTION_REQUESTS_GLUE` still reaches sessions' root as `DEP_ORDOS_SESSIONS_PRIVATE_INCLUDE`, which
  is sessions' checkout in cargo's git folder.

### CI topics

Each piece repo (platform, sessions, flight, roles, requests, move): `anvil-cargo` (anvil reads its crates and
bumps their users' `tag = "…"`), `anvil-sets` (a change to a public header spans pieces: its PRs land as one
set), `ci-release`, `ci-rust`, `release-module` (a library: a merge takes the next tag and publishes its
source; no PC installs it, so no `app`), `rust-test-linux`, `rust-test-windows`. The window link rides
at-terminal's topics, which gains `anvil-cargo` and `anvil-sets`; the entry rides ordos/ordos's.

### Tests

- **With each piece**: its build and clippy, in its own CI (each piece compiles on its own against the tags it names, so a reach past a public header fails there). A piece's repo keeps only tests that build and run against that piece alone: none exist today (no `#[test]` in any piece's crate, and every regress script and Rust test runs the whole binary).
- **With the whole (the entry, ordos/ordos)**: every Rust test (tests/events.rs, requests.rs, window.rs and
  tests/common) and every regress script. Each starts a real world from the `tmux` binary only the entry
  links (its register list and the defaults); the move can't build that binary, which is why the entry,
  not ordos/move, of interfaces.md 5.4's two places.
- **The regress runner of the entry** (the hub's ruling, interfaces.md 5.4 as amended: every test needing the whole binary goes with the whole, with a runner of its own and no CTest). Today CTest runs the scripts: CMakeLists.txt registers each (`tmux_test(name script kind [TIMEOUT s] [LOCK resource])`), regress/win32-stage.cmake gives each a folder of its own (`t/<name>`: its copy of tmux.exe and PDB, and by its kind conpty.dll and OpenConsole.exe, the crash package, or the test PowerShell), a short TEMP of its own, and runs it through Git Bash and `regress/win32-run.sh` with TEST_TMUX, TEST_BUILD, TEMP, TMP, TMPDIR, TEST_POWERSHELL and TEST_TIMEOUT, four at a time, the global-key tests taking turns by their lock. The smallest thing doing the same with no CTest, and the one ordos/ordos's CI already runs (the rust suite's `cargo test`): one Rust test file, `tests/regress.rs` (`harness = false`), holding that list as a table and doing those steps itself: stage each folder from the entry's built binary, set the same environment, run `bash regress/win32-run.sh <script>` four at a time with the locks, and fail with each failing script's name; on Linux it runs the portable scripts directly with TEST_TMUX (as TESTING.md says). The helpers the scripts need (regress/alt-tab.c, regress/win32-noprofile.c) are compiled by the entry's build.rs, and conpty.dll and OpenConsole.exe come as the Rust tests' do today. **Built** (split-9, the hub's ask): `tests/regress.rs` in the root crate, the entry's stand-in. Windows: the 74 of CMakeLists.txt's `tmux_test` list as a table (name, script, kind, TEST_TIMEOUT, global keys), each staged as win32-stage.cmake stages it (tmux.exe; `ordos_wer.dll` as ordos-wer.dll but for conpty; alt-tab-test.exe; the PDB; conpty.dll and OpenConsole.exe from beside the build's tmux.exe; `shell/powershell.exe`) under `<target>/regress-t/<name>`, TEMP under a short `%TEMP%/tmux-tests-<hash>`, four workers, a global-key test waiting on a condition variable for the one holding the keys; the package's PDB moved from the path the exe names (read from its CodeView record) after staging and back at the end. Linux and macOS: every `regress/*.sh` but `win32-*`, status-bars.sh and palette-pick.sh (which other scripts use), one at a time from regress/ with TEST_TMUX, stdin closed and a runtime folder of the run's own, `-Ltest kill-server` after each. Each result prints as it ends; a failure ends the run naming each failing script with its output; `cargo test --test regress -- <text>` filters by name. The entry's build.rs builds alt-tab-test.exe and the test powershell.exe (REGRESS_ALT_TAB, REGRESS_POWERSHELL). No clock: win32-run.sh's TEST_TIMEOUT stops a Windows test; runner-4's Linux runs put 180 s on each script, which the runner doesn't. CTest stays until the runner has matched it once on each system: it has (e5abae1d, 74 of 74 and 42 of 42, script for script). CTest itself is what at-tmux's `ci-cmake` suite runs on every PR (PIPT-21), so it goes when that suite does: at the cutover, when at-tmux's topics change from `ci-cmake` to the piece topics (ordos `docs/join/anvil/cutover-topics.md`); taking it out of CMakeLists.txt before then would leave this branch's cmake suite testing nothing.

### The order (each state builds)

1. **platform** (names nothing of ours). 2. **flight**, **roles**, **requests**, in any order (platform, sessions; roles and requests the language). 3. **the window link** (roles). 4. **move** (every piece). 5. **the entry** into ordos/ordos (every piece). Each step: the repo from filter-repo, its stand-alone commit, its first release tag (`release-module`), then the next names it by that tag; and in at-tmux one removal commit, after which what remains names the new repo by its tag. What remains after the last is ordos/sessions, whose stand-alone commit puts its crate at the root; the transfer and rename are the organization plan's step 6. at-tmux's master and its live release don't change until then: the extraction reads the `ord-23-split` branch.

### What ordos becomes when the pieces are repos (read at ordos `att-55-ordos-names` dff1855)

Today ordos takes the sessions code as one component, the package `at-tmux` (Cargo.toml line 42, a LOCAL
ONLY path to at-tmux's att-55-ordos-names worktree), and calls `at_tmux::set_world_file`,
`at_tmux::set_programs` and `at_tmux::run` (src/main.rs 181, 186, 225, 302). Every place that names it, and
what each names after the split:

| Where in ordos | Today | After the split |
| --- | --- | --- |
| Cargo.toml `[dependencies]` | `at-tmux = { path = … }` | `ordos-platform`, `ordos-sessions`, `ordos-flight`, `ordos-roles`, `ordos-requests`, `ordos-move` (each `{ git = "https://forgejo.romaine.life/ordos/<piece>", tag = … }`), and `ordos-window` from ordos/window (at-terminal's repo, which `rioterm` already comes from: the same git URL, a second package). Each must be a direct dependency: a piece's `DEP_ORDOS_<PIECE>_*` metadata reaches only its direct dependents' build scripts |
| Cargo.toml `[build-dependencies]` | `winres`, `cc` (Windows) | add `ordos-build` (from ordos/platform), which compiles the entry's C |
| Cargo.toml dev-dependencies and tests | none of at-tmux's | `prost` (tests/window.rs); `[[test]] window` and `[[test]] regress` with `harness = false` |
| The entry's code (at-tmux's root crate, src/lib.rs) | in at-tmux | ordos's own module (`src/sessions.rs`): the `extern "C"` declarations (`tmux_main`, each piece's `<piece>_register`, `defaults_register`, `command_noun_share`, `at_tmux_set_world_file`, `at_tmux_set_programs`), `register()` (the noun `ordos` shared, every piece registered, once), `run`, `set_world_file`, `set_programs`, and `use ordos_<piece> as _` for each piece so each library stays in the link. main.rs's four `at_tmux::` calls become `sessions::` |
| build.rs: the entry's C | at-tmux's build.rs compiles `defaults/` | ordos's build.rs compiles `defaults/` (at-defaults.c, register.c, defaults.h, moved into ordos) with `ordos_build::build`, `include_piece(platform)`, `include_piece(sessions)`, and its `sources.cmake` list; on Windows it also builds the regress helpers (alt-tab-test.exe, the test powershell.exe) |
| build.rs: tmux's command names | `DEP_TMUX_COMMANDS` from at-tmux's `links = "tmux"` (`one_meaning_per_name`, line 194) | the union of `DEP_ORDOS_{SESSIONS,FLIGHT,ROLES,REQUESTS,WINDOW,MOVE}_COMMANDS`, refusing a name two pieces define (at-tmux build.rs `commands()`, moved into build/checks.rs); then the same `checks::tmux_commands` and collision check. build/checks.rs's tests that read an `at-tmux` lock entry (lines 203, 227-246) name `ordos-sessions` |
| build.rs: the roles' records (roles.json, `ordos move`'s comparison) | `id_of("at-tmux")`; the roles `sessions` and `command` are component `at-tmux`, version its tag, `own` the closure of at-tmux's package | component `ordos/sessions`, version the ordos-sessions tag, and `own` the union of the seven pieces' closures (record.rs `closure` from several roots), so a change in any piece moves both roles and a change elsewhere in ordos moves neither, as today. The entry's own files (src/sessions.rs, defaults/) are ordos's, which today's record counts as world core for every role, as src/go.rs |
| build.rs: the crash helper (`crash_helper`, ordos.md N4) | `cargo build --release -p ordos-wer` in at-tmux's folder (its `.cargo/config.toml`'s static C runtime applies) | the same in ordos-platform's folder (`dirs` of the `ordos-platform` package: cargo's checkout of ordos/platform, whose workspace holds `wer/` and its own `.cargo/config.toml`) |
| build.rs: `component_versions` (`ordos version`) | `ORDOS_VERSION_AT_TMUX`, `ORDOS_VERSION_RIOTERM` from Cargo.lock | `ORDOS_VERSION_ORDOS_<PIECE>` for the seven and rioterm; main.rs's line "anything else is tmux's command line (at-tmux …)" names ordos-sessions' version (or lists the seven) |
| The readiness check (roles.json; `o-full.ps1`: no pane, popup or started role without `readiness`) | `sessions` and `command` are `started` | unchanged: both stay `started` |
| The release build (`[package.metadata.pipeline-templates]` go, pdb, make; build/manifest.rs's assets) | ordos.exe, its PDB, ordos-wer.dll, conpty.dll, OpenConsole.exe | unchanged in what it ships; the PDB covers every piece's C, linked into ordos.exe as today |
| tests/ | build_checks, manifest, record | add events.rs, requests.rs, window.rs, regress.rs, tests/common and regress/ from at-tmux; `CARGO_BIN_EXE_tmux` becomes `CARGO_BIN_EXE_ordos` (`ordos -L <world> …` reaches tmux's command line, main.rs line 225); conpty.dll and OpenConsole.exe beside the test binary's ordos.exe as the tests need them today |
| `.cargo/config.toml` | the static C runtime, "as at-tmux's" | unchanged; its comment names the pieces |
| docs/join/anvil/cutover-topics.md | at-tmux's topics and "at-tmux's version" (open) | at-tmux becomes ordos/sessions with the piece topics above (`anvil-cargo`, `anvil-sets`, `ci-release`, `ci-rust`, `release-module`, `rust-test-linux`, `rust-test-windows`); the version question is then sessions' |

**The staged builds on upstairspc** (HANDOFF-ordos.md, `D:\agents\join-ordos`):

- Clones: today one at-tmux clone at `D:\agents\join-ordos\at-tmux\.claude\worktrees\<branch>`. After the
  split: that clone stays (it is ordos/sessions), plus one each for platform, flight, roles, requests and
  move; the window link is in the at-terminal clone already there. `closure.py` finds them by following the
  path dependencies, so it needs no change; `mkbundles.sh`, `sync.sh`, `b15\ff.sh` and `b15\heads.sh` take the
  repo list it gives, which gains the five.
- Private crates: once the pieces are git dependencies, upstairspc's offline build needs the five new repos
  in `C:\Users\upstairspc\.cargo\git\db` (the tar of nelsonpc's db gains them).
- `o-build.cmd` and `o-full.ps1`: nothing names at-tmux in what they run; their output changes where ordos's
  does: `ordos version` names the pieces, and "the roles whose record differs from <base>" shows `sessions`
  and `command` for a change in any piece.
- The first build of ordos from separate pieces is the table above, in this order: ordos-build and the seven
  dependencies in Cargo.toml; the entry's module and defaults/ moved in with its build.rs step; the command
  union in build/checks.rs; the records' multi-root closure; the crash helper's folder; the version names;
  the tests and regress/ with the binary's new name.

## What has run where

| Head | Step | Windows here (-j 4) | upstairspc |
| --- | --- | --- | --- |
| 2f5b71e4 | 1 frame | built | Windows and Linux: fmt, build, clippy, Rust tests (events 12, requests 30 + 12 ignored, window 21; Linux 12, 13 + 5, 21) |
| be9a400c | 2 platform | built | Windows: fmt, build, clippy, tests as above; Linux build failed to link (`nitems`, stale objects) |
| 71a74086 | nitems fix | built | Windows regress invalid (Defender quarantined the build's tmux.exe, 10 of 74 ran); its requests suite failed processes_are_recorded_per_pane_and_role (list-processes refused at Low), which passed on 007fc0f3 |
| 007fc0f3 | 3a flight | built | Windows: fmt, clippy 0; build 101 only from a stale ordos-wer build script naming the area's old folder (not the branch: `cargo clean -p ordos-wer`), so regress staged be9a400c's crash helper; tests events 12, requests 30 + 12 ignored, window 21; regress 74 of 74. Linux: fmt, build, clippy 0; tests events 12, requests 13 + 5 ignored, window 21; regress 42 of 42 |
| 3ea53c06 | 3b requests | built, Rust tests compiled, not run | nothing (never run it alone: its client-lost raise is fixed in 7938c497) |
| 7938c497 | 3c roles R1 | built | nothing |
| 84c320d5 | Linux flag | (Linux only) | nothing |
| 498750e6 | 3c roles R2 | built and linked, Rust tests linked (`cargo build --tests`); changed files syntax-checked with gcc 9 in WSL | nothing |
| 132e4cf6 | 3d window W1 | built and linked, Rust tests linked (`cargo test --no-run`); changed files syntax-checked with gcc 9 in WSL | nothing |
| 457b0c04 | 3d window W2.1a | built and linked, Rust tests linked; changed files syntax-checked with gcc 9 in WSL | nothing |
| 831f8993 | merge of att-55-ordos-names 3fa364bd | built and linked, Rust tests linked; cargo fmt clean; changed files syntax-checked with gcc 9 in WSL | nothing |
| 718a7b85 | 3d window W2.1b | built and linked (cargo build -j 4); changed files syntax-checked with gcc 9 in WSL | nothing |
| d40404ca | 3d window W2.2 | built and linked (cargo build -j 4); changed files syntax-checked with gcc 9 in WSL | nothing |
| 3292a4e7 | 3d window W2.3a | built and linked (cargo build -j 4); changed files syntax-checked with gcc 9 in WSL (the Linux build fails here: client.c, fixed in 6e8c1512) | nothing |
| 994c7b0f | 3d window W2.3b | built and linked (cargo build -j 4); changed files syntax-checked in WSL | nothing |
| c3cb55ad | 3d window W2.4 | built and linked (cargo build -j 4); changed files syntax-checked in WSL | nothing |
| 19ca5c0d | 3d window W2.5a | built and linked (cargo build -j 4); changed files syntax-checked in WSL | nothing |
| 6e8c1512 | client.c rename | built with what follows | nothing |
| eb133d84 | 3d window W2.5 | built and linked (cargo build -j 4); every C file syntax-checked in WSL | nothing |
| d723e8b4 | review fix (check_exit) | built and linked (cargo build -j 4) | nothing |
| c37edf79 | review fix (ClientDetached's name) | built and linked (cargo build -j 4); every C file syntax-checked in WSL (177: only strlcpy, strlcat, closefrom and SYS_pidfd_getfd) | nothing |
| 9897ebde | merge of att-55-ordos-names b99aab0d | built (cargo build -j 4) | runner-2: Windows fmt, build, clippy 0; events 12, requests 35 + 12 ignored, window 25; regress 74 of 74. Linux the same: events 12, requests 14 + 5 ignored, window 25; regress 42 of 42 |
| 204cd6d9 | 4 item 1 conductor | built; every C file syntax-checked in WSL | runner-2: the 12 move tests named then, Windows, 12 passed |
| d0e9f04c | 4 requests | built; WSL check | runner-2: move tests, Windows: 8 of 12 failed (client numbers) |
| 38b15c8e | 4 window | built; WSL check | runner-2: 30 move tests, Windows: 19 passed, 9 failed (client numbers; cells) |
| 6cd5a37f | client numbers | built; WSL check | runner-2: 26 passed, 3 failed (the window's three upgrade tests) |
| f6f7d3cd | attach after parts | built; WSL check | runner-3: a_successor_outlives_the_sessions_roles_upgrade alone passed |
| 90ef2f1c | 4 roles | built; WSL check | runner-2: 28 passed, 1 failed (the successor test); regress win32-programs and win32-upgrade passed |
| 43cdab8b | record noted per change | built; WSL check | runner-3: the same 28 and 1; both regress passed; the log showed no roles part |
| d4509399, 46a4c0df, d593b55c, a6778934 | move, roles fix, platform, sessions | built; WSL check | full cycle asked of runner-3 on a6778934 |
| 4a7da994, 2b54f1a1 | 4 item 3 | built, Rust tests compiled (cargo build --tests -j 4); WSL check | full cycle and the bridge test asked of runner-3 on 2b54f1a1 (the hub folded a6778934's cycle into it) |
| e973ccef, 93f01f2a, 37e3067a | crates plan; window's two calls into the move | built; WSL check | nothing |
| 2b54f1a1 | 4 item 3 | (split-6) | runner-3: Windows fmt, build, clippy 0; events 12, requests 35 + 13 ignored, window 25; the bridge test FAILED ("this build never took the world over", the release "waiting: a client is connecting": the test's own poll, fixed in ab838923); Windows regress 74 of 74; Linux fmt, build, clippy 0, events 12, requests 14 + 5 ignored, window 25, regress 42 of 42 |
| dd7f2246, ab838923, 5bc5c674, 11d7789b, 7b12b4e3, 5732837e | the move's cut; bridge wait; language C; picture; role-ready; format fields | built (cargo build -j 4; requests test built, clippy clean); WSL check on changed files | runner-3 asked for the bridge test alone on ab838923 |
| ab838923 | bridge wait | (split-7) | build-3 for runner-4: the bridge test FAILED after the hand-over ("this build doesn't serve the world after the release's server exited: \"\"", 1.49 s; no log to read) |
| 3d72e734, edce1af3 | merge of att-55-ordos-names fa91a16f; bridge test's report | cargo build --tests -j 4; WSL check over 182 files | full cycle asked of runner-4 on edce1af3 |
| edce1af3 | merge; bridge report | (above) | runner-4, Windows: fmt 0, build 0, clippy 0; events 17 passed 1 ignored, requests 37 passed 13 ignored, window 27 passed; the bridge test FAILED in 1.77 s: the client got "no server running on tmux-upstairspc-att55-v5-3840" (exit 1); the flight folder held only this build's record (pid 27692); the world's log ends at this build's "holds everything; told the old build, starting the parts" (reading, restoring, holds everything all logged, nothing after): the test asking the release's old pipe name (split-9, above). Windows regress 74 of 74. Linux: fmt 0, build 0, clippy 0; events 17 passed 1 ignored, requests 14 passed 5 ignored, window 27 passed; regress 42 of 42 |
| 0e7c0b60, 6c758fe5, 4a79e4f4, e3009cc0 | the crates, the defaults to the entry | throwaway tree (at-protocol 1ebf960 at the att-55-ordos-names place): cargo build --tests -j 4, no warnings; clippy --workspace --all-targets -D warnings; fmt; WSL check over 183 files | full cycle asked of runner-4 on e3009cc0 |
| aa8948a2 | bridge test by the label; the new build's last steps logged | throwaway tree: cargo build --tests -j 4, clippy --workspace --all-targets -D warnings, fmt; WSL check on server.c and move/conductor.c (only glibc 2.31's strlcpy) | runner-4: the bridge test, Windows, once: passed (1 passed, 1.89 s, nothing left running). Full cycle (647fd64a's never started): Windows fmt 0, build 0, clippy 0; events 17 passed 1 ignored, requests 37 passed 13 ignored, window 27 passed; regress running. Linux: fmt 0, clippy 0, build FAILED: the tmux bin didn't link, undefined `__b64_pton` and `__b64_ntop` (sessions' image-kitty.c, input.c, tty-keys.c, tty.c), no `-lresolv` on the line: the crates dropped the single crate's `resolv` and `m` |
| 9ba06897 | ordos-platform links resolv and m on Linux (config/linux.h's HAVE_B64_NTOP) | clippy --workspace --all-targets -D warnings, fmt (Windows; the change is under `!windows`, so Windows' results on aa8948a2 stand) | the Linux half asked of runner-4 |
| 9ba06897 | the split's last step as the hub ruled it (sessions is at-tmux), proved here | `docs/split/extract.py --history --build` (git filter-repo 2.47.0): sessions is a clone of at-tmux with seven removal commits (platform, flight, roles, requests, window, move, the entry) and its stand-alone commit, 11,429 commits (at-tmux's 11,421 and those 8); the six others filtered with their history (platform 470, flight 27, roles 76, requests 44, window 132, move 60, the entry 458 commits), a file's history matching at-tmux's across the split (roles' started.c 29, window's tty-at.c 18, move's server-move.c 43, the entry's defaults/at-defaults.c 38; platform's include/compat.h back to 2009). Every repo built on Windows against the others, cargo build -j 4 at below-normal priority, the entry linking the `tmux` binary. Earlier the same without history (aa8948a2) and with a filtered sessions (9ba06897), both built. Not done: a Linux build of the separate repos; anything on Forgejo | nothing |
| 5a67da61 | the split's last step on Linux (docs/split/extract-linux.sh) | ran in WSL here up to the build (this WSL's glibc 2.31 has no strlcpy) | runner-4, WSL on upstairspc, once: "built: platform, sessions, flight, roles, requests, window, move, ordos", exit 0, about 3 minutes; no error lines, 28 gcc warnings as in the crates' builds |
| e5abae1d | the regress runner, tests/regress.rs | Windows: clippy --workspace --all-targets -D warnings (the helpers built by build.rs), fmt; Linux: the runner alone compiled with rustc -D warnings in WSL (this WSL's glibc 2.31 can't build the C) | runner-4, once each: Linux "regress: 42 passed, 0 failed, of 42 (193s)", the same 42 as lregress.sh in the same order; Windows "regress: 74 passed, 0 failed, of 74 (339s)", its 74 names identical to CTest's (sorted, diff empty), 5 min 39 s at four at a time against 16 to 25 min serially. The runner has matched CTest on both systems |
| 9ba06897 (Linux), aa8948a2 (Windows) | the crates' cycle | (above) | runner-4: GREEN. Windows fmt 0, build 0, clippy 0; events 17 passed 1 ignored, requests 37 passed 13 ignored, window 27 passed; regress 74 of 74; the bridge passed. Linux: fmt 0, build 0, clippy 0; events 17 passed 1 ignored, requests 14 passed 5 ignored, window 27 passed; regress 42 of 42 |

The WSL checks are `gcc -fsyntax-only` with build.rs's Linux flags; WSL here is Ubuntu 20.04
(glibc 2.31), which lacks `strlcpy`, `strlcat` and `closefrom`, so those three are reported
for unchanged files too and are not the branch's; nor is cmd-adopt-pane.c's
`SYS_pidfd_getfd`, which its kernel headers lack. From split-4 on, the pass covers every file
(`*.c`, `roles/`, `flight/`, `requests/`, `window/`, the Linux osdep files), not only the
changed ones, since a public header's new name can clash with any file's static.

## Next

**The bridge: passed** on aa8948a2 (split-9, above).

split-9: the merged head edce1af3 is green on both systems (all but the bridge test, the test's own fault,
fixed in aa8948a2). The crates head aa8948a2's full cycle is runner-4's, running; once green it goes to the
hub for names-3 and replicant-2. Then `RoleStart.mover` in the move's code once the renamed language
reaches this branch (the hub sends it). The repos: "The split's last step" above, waiting on Nelson's
answers to ordos `ord-23-org-plan` plan.md 1.2 (item 1 above all) and on the organization; the hub's for
the regress runner of the entry and the difference from interfaces.md 5.4.

Earlier: the window link is cut (W2.5). Left: run the stack (oldest first from 7938c497; no Linux head
from 3292a4e7 to 19ca5c0d), aimed first at "Changes of behaviour to prove first" (the
reviewer's read now covers every file of the cut: split-5's read above); the link's own move request dropped (its step 5, a
change of behaviour); then the move (step 4, as written down above), then the crates (step 5).
