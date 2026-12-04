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

## Next

Step 2, platform. Then flight, requests, the window link, roles; then the move; then the
crates.
