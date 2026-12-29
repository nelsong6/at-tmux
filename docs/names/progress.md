# The names phase in the sessions code: progress (ORD-23, TMUX-289)

Branch `ord-23-names`, off `ord-23-split` at d0e9f04c. What is renamed is the inventory's
(ordos branch `ord-23-names-inventory`, `docs/names/inventory.md`): part 1 is the table, part 3
what is not a mechanical rename, part 4.2 the order. The decisions are kb
`ordos-command-names`, `ordos-window-becomes-tab`, `ordos-names-stand-alone`,
`ordos-words-line-up`, `ordos-how-we-talk`, `ordos-sessions-split-seven-pieces` and ORD-23's
map. This branch builds the order's first steps in the sessions code; the language
(at-protocol), the tools, owner-guard, the config chain, the docs elsewhere and removing the
old names are later steps of other windows.

Settled by the hub, not open here: the noun `ordos` belongs to ordos/ordos, and the move,
sessions and the entry register their verbs under it; the bars are `bar toggle session` and
`bar toggle tab`; window becomes tab in formats, options and hooks too, and a tab keeps `@N`;
the short tmux aliases (`neww`, `splitw`) go (in the last code step, with the old names);
`lock-server` is `ordos lock`; `make-system-session` is a verb of `session`; command aliases
set through `command-alias` stay as they are; the key trace is `flight keys`.

Left exactly as they are, for Nelson: the files and socket names that carry tmux
(inventory 3.4). `TMUX` and `TMUX_PANE` were listed here too until Nelson decided (kb
`ordos-panes-no-tmux-variables`, 2026-12-04): a pane sets `ORDOS` and `ORDOS_PANE` only,
TERM is `ordos-256color` (defaults/ordos-256color.terminfo), TERM_PROGRAM `ordos`, and
XTVERSION answers `ordos <version>` (window names-env-1, branch `ord-23-names-env`, ATP-4).

Building this branch (names-6, from e585b651): the language sits in at-protocol's
`.claude/worktrees/ord-23-names` folder beside at-tmux (`../../../../at-protocol/...` from
this checkout's folder), holding at-protocol `ord-23-names-crates`. A runner lays it out
so; ordos `ord-23-names` and every other renamed component name the same folder, so the
graph has one at-language (`cargo metadata`: one package with `links = "at_language"`).
Before e585b651 this branch named `att-55-ordos-names`, the split and replicant sets'
folder, and ordos could not build from the renamed set (two packages linking at_language).

## Step 1: the lookup

- `struct cmd_entry` carries `noun` and `verb` beside today's `name` and `alias`; a piece's
  `command_entry` already did, and the registry now copies them in. `entry->name` stays
  today's name until the last code step: the language's glue (at-protocol `gen/c/at-glue.c`)
  and the gate compare it.
- `cmd_find_words` (cmd.c): a command is found by its noun and verb first, then by today's
  name, alias or unique prefix. A noun and verb is typed whole: no prefix, no short form.
  A noun with no such verb says which verbs it has. The core's spellings table names what an
  entry's own noun and verb can't: one entry by several verbs, each setting a flag (`channel
  signal` is `wait-for -S`), and one of several entries by a third word (`bar toggle
  session`). A spelling parses into exactly the command its old form did, so everything
  after the parser (the glue, the gate, hooks, the upgrade stream) sees no difference.
- The parser (`cmd_parse`) takes the name's words and parses what follows as the
  arguments; the alias check that an alias named like a command runs some other command
  reads a noun-and-verb name too (cmd-parse.y and the generated cmd-parse.c, edited alike).
- `after-` hooks: a hook's name is one word, so a command's after hook is `after-` and its
  noun and verb joined by a hyphen (`after-pane-split`), once the options table has that
  hook (step 3); until then `after-` and its old name.
- `command list` (list-commands) lists every command by noun and verb, then the names it
  is still found by (`pane split (split-window, splitw) ...`), and each spelling on its own
  line; formats `command_list_noun`, `command_list_verb`, `command_list_old_names`. Given a
  command, it takes its words.
- The palette shows a command by its noun and verb and runs it so; its tags take the words
  of both names. The prompt completes a noun at the start and a noun's verbs after it.
- The registry: a noun and verb already taken is refused; the core's own nouns are the
  sessions piece's; `ordos` is shared.
- build.rs exports the nouns (`cargo:nouns`, DEP_TMUX_NOUNS in ordos's build) beside the
  names, for ordos's check that no role is named like a command. That check reading them is
  ordos's: `window` is both its window role and the window piece's noun (inventory 3.1).

## Checks

| Commit | Step | What ran here | What runs on upstairspc |
| --- | --- | --- | --- |
| 9028beae | 1, the lookup | `cargo build -j 4` at below-normal priority: built and linked, no warnings; every C file (198) `gcc -fsyntax-only` in WSL with build.rs's Linux flags: only the four names Ubuntu 20.04 lacks (strlcpy, strlcat, closefrom, SYS_pidfd_getfd) | runner-2, Windows Rust tests: 62 passed, 10 failed, 12 ignored; 8 of the failures fail on d0e9f04c too (the move, fixed on ord-23-split after it); `innermost_world_wins` (its helper's connect_caller never returned) asked on d0e9f04c to place it; `processes_are_recorded_per_pane_and_role` fails waiting on a move, taken as the move's; runner-2 ran `innermost_world_wins` once on d0e9f04c: it fails there the same way, so it is not this change (TMUX-291) |
| 2b47d151 | 2, the table | `cargo build -j 4`: clean; the 77 changed C files syntax-checked in WSL: clean | nothing (the full cycle at the end of step 4) |
| (merge) | ord-23-split's head 90ef2f1c merged (split-6's move fixes) | | |
| 63f1032a | 3, formats, options and hooks | `cargo build -j 4`: clean; the 23 changed C files syntax-checked in WSL: clean | nothing (the full cycle at the end of step 4) |
| (step 4a) | 4, what at-tmux sends and prints: the code | `cargo build -j 4`: clean; the 27 changed C files syntax-checked in WSL: clean | the full cycle, once step 4b's tests are moved |
| 8a2fab35 | 4c, the tests' expectations; programs.conf read in either spelling | `cargo build -j 4 --tests`: clean; at-programs.c in WSL: clean | runner-3: Windows Rust tests and the 14 changed regress scripts (asked) |

## Step 2: the table

Every command in cmd.c's table and the pieces' registrations has its noun and verb, from the
inventory's part 1 (107 built-ins edited, 9 pieces' entries already had theirs), with what
the hub settled: `wait-for` is `channel wait` and its flags are spellings (`channel signal`
is `-S`, `channel lock` `-L`, `channel unlock` `-U`); `toggle-status-bars` is `bar toggle`,
and `bar toggle session` and `bar toggle tab` are spellings naming toggle-session-bar and
toggle-window-bar; `lock-server` is `ordos lock`; `make-system-session` is `session system`
(the verb is mine: the hub said only "a verb of session"; the inventory's question 5 offered
`session system`), registered by roles under the sessions piece's noun, which the registry
lets roles add to (`registry_noun_also`). No noun and verb of their own: `start-server` and
`upgrade-server` (they retire), `set-window-option` and `show-window-options` (they are
`option set -w` and `option show -w`), and the two bar entries the spellings name.
`list-roles`, `move-world` and `wait-move` (server-move.c, the move's) are `role list`,
`ordos move` and `ordos wait-move`; when the move registers them as a piece, `role` is the
roles piece's noun and needs the same allowance.

## Step 3: formats, options and hooks

- Options (options-table.c): the 15 that say window meaning tab have tab names
  (`tab-status-format`, `renumber-tabs`, `status-tab-bar`, `tab-size`, ...); the hooks
  `session-tab-changed`, `tab-linked`, `tab-unlinked`; and each `after-` hook is `after-` and
  its command's noun and verb (`after-pane-split`, `after-ordos-lock`). Every old name is in
  `options_other_names`, so it is still read and set; the C's quoted uses of them are the new
  names (options.c's lists, notify's event names, requests/server-tool.c's hook name).
- The upgrade stream's reader (options.c `options_upgrade_restore`) maps an older build's
  option name to the new one, so a world moving from a build with old names keeps them (it
  matched the table exactly and would have dropped them).
- Formats (format.c `format_find`): a format is found by its name or by the name with tab
  and window traded word for word. The language's fields still say window (`window_id`): a
  tab name finds them until the language's step renames them. at-tmux's own say tab
  (`hook_tab`, `hook_tab_name`, `popup_tab_status_line_x|y`): a window name finds those.
- Text that uses these names (the defaults' formats and config) moves in step 4.

## Step 4: what at-tmux sends and prints (code done; tests in progress)

Done (commit "names, step 4a"):
- The default bindings (key-bindings.c), the at system's settings (roles/at-defaults.c), the
  system session's alias (roles/at-programs.c), the session set (session-set.c), the
  palette's, reorder's and display-panes' command text, example_tmux.conf, options-table.c's
  defaults (tmux's command aliases' values, `default-command`, the status formats) and the
  default list formats all name commands by noun and verb, options and hooks by their tab
  names, and formats by `tab_*`. Done by `docs/names/scripts/step4.py` (`names.py` is the
  renamer: command words at command positions, a `name=command` alias value, wait-for's flags
  as verbs), then by hand where command text sits in a `#{?...}` value or is split around a
  macro (`AT_SERVER`).
- Kept as they are: the command-alias names `move-window` and `play-sound` where our text
  invokes the alias by that name (how an alias named like a command behaves is Nelson's, as
  today); their values now run `tab move` and `sound play -s muted`. strip's own `menu`
  subcommand. Control mode's `%session-window-changed` (a wire protocol for programs we
  didn't write). `upgrade-server` and `start-server` (they retire). Prose words "windows"
  in list-sessions' and the tree's output.
- `ss_add_command` writes a command's name as is (its two words), not escaped as one word.
- The window link starts its client with `session new` / `session attach` (argv widened to 5).
- Printed names: `cmd_print` prints a command by noun and verb (list-keys, show-hooks, the
  upgrade stream's key text, which parses either way); list-keys' `key bind`; the command log
  line and the `command` format; the gate's refusals and its list (server-low.c compares
  `cmd_entry_spoken`); a confirm prompt's command name (arguments.c).

In progress (commit "names, step 4b, WIP"): the regress scripts' tmux calls were renamed by
`docs/names/scripts/shellnames.py` (115 scripts; every `$TMUX`-style call's command word,
its `\;` commands and quoted commands). Left before the full run:
1. Expectations on text the rename changes: the gate's refusal names in
   `win32-low-trust.sh` (`refused '...' run-shell` expects `run-shell`; it is `shell run`
   now), `show-options` listings that expect window option names (24 scripts set or read
   them; reading one by its old name still works, a listing prints the new), list-keys or
   list-commands output, `unknown command`/`usage:` text, after- hook names.
   `docs/names/scripts/resid.py` and a grep for old full names list candidates; most hits
   are verbs that keep their word (`pane copy-mode`, `pane send-keys`).
2. The Rust tests (tests/*.rs, tests/common): word lists `&["split-window", ...]` become
   `&["pane", "split", ...]`; command strings likewise. None reads back a renamed text
   today (checked: no list-keys, refusal or after- hook expectations).
3. One full cycle on upstairspc through runner-3 (both regress suites and the Rust tests,
   Windows and Linux), then fixes, on the head with ord-23-split merged.

## Step 4c: the tests' expectations (names-3, TMUX-293)

Commit 8a2fab35 (items 1 and 2 above):
- Regress, text that now prints by noun and verb: the gate's refusal names
  (win32-low-trust: `shell run`, `tab new`, ...; its message log line `command: channel
  wait`); key list's `key bind` and its commands (at-defaults, win32-at-defaults, win32-close,
  win32-start-program, win32-upgrade, win32-basic); command list's line, `tab copy-name
  (copy-window-name-to-clipboard) [-c ...]` (win32-copy-name); the palette's rows, picks and
  tags (`pane kill`, `alias for pane split`, `shell run miscellaneous`, `bar toggle session`;
  palette, win32-palette, status-bars); the error log's `command="tab new"` and `command="sound
  play"` (logline quotes a value with a space; win32-message-log, play-sound); the flight
  event `command option set` (win32-flight). Usage text keeps the typed name (`usage:
  split-window ...` when typed so), and no test reads an option or hook listing, so neither
  moved.
- What `resid2.py`-style scans list besides these are calls (config text, short aliases,
  arguments to helpers like `low` and `refused`) that work because the old spelling is still
  accepted; they move when step 7 removes it.
- Rust tests: 86 word lists start with noun and verb (`&["pane", "split", ...]`), plus the
  `-f conf session new` lists, a `bind -n F12 shell run` and `palette open`; events.rs's
  logged command is `session kill`.
- roles/at-programs.c: step 4a had changed the macros that parse home-sync's programs.conf
  along with those that write the alias, so the old spelling home-sync writes was refused
  ("isn't in home-sync's form") and system-session lost programs.conf's windows. It reads
  either spelling now (`at_alias_heads`, `_tails`, `_firsts`, `_nexts`, `at_start_heads`)
  and writes noun and verb; win32-programs writes programs.conf in the old spelling and
  expects the composed alias in the new.

Checks: `cargo build -j 4 --tests` at below-normal priority: clean; roles/at-programs.c
syntax-checked in WSL (`-Wall` too): clean. Asked runner-3 for the Windows Rust tests and the
14 changed regress scripts (11 Windows, 3 Linux) on 8a2fab35; the full cycle waits for the
ord-23-split merge (the hub sends split-6's green head).

## Step 4d and the language's interface (names-3, TMUX-293)

- 60c2cdd5: runner-3 on 8a2fab35 found every server exiting as it started: `command confirm
  -p"..." tab close`, where confirm takes its command as one argument. The confirms (& and x,
  the at defaults' C-w) quote their command; C-t's `-R` command is `'tab new'`; the C-n
  prompt reads "new session name:" again (the renamer took its "new" for an alias). The
  legacy defaults (builds before TMUX-207) are back to the old text those builds sent, and
  they and `upgrade_is_default` compare an older build's binding by what it parses to
  (`key_bindings_print_parsed`). Scanned C defaults, regress and Rust for other two-word names
  in one-argument slots (confirm, if-shell, run-shell -C, prompts, menus, -R): none.
- 1c9b18e0: the public command interface at-protocol ord-23-names' glue calls
  (`command_values_*`, `command_parse_values`, `command_add_event_arg`, `command_spoken`,
  `command_list_new`, `command_list_append`; `command_value_string` NULL for commands), in
  answer.c. Additive: the 5484c15 glue still builds. @at-menu passes fzt-automate `--tab`.
- Waiting on the language's generated files (its generate fails in protoc on 846e272,
  `at.MenuOpen` defined twice; names-lang-2 fixes it, runner-3 copies gen/ here): then
  Cargo.toml's path moves to at-protocol ord-23-names, and requests/glue.c, server-tool.c
  (`SERVER_TOOL_EMITTER` arguments too), server-move.c, spawn.c and cmd-start-program.c take
  the renamed C names (users.md's at-tmux@ord-23-names section), the `at_glue_extra_from_*`
  and `at_glue_answer_*` signatures take `struct command` and `struct command_item`, and
  format.c's 38 field callbacks become `format_cb_tab_*` with `FORMAT_VALUE_TAB`.
- Not built here: `RoleStart.mover` (`role start -M`, counted by `server_move_start_asked`):
  the move's code, which split-6 is reworking on ord-23-split.

## The renamed language (names-3, TMUX-293)

- 76c29cfb: the picture merged from att-55-ordos-names (78070a65 only, with its parent's
  win32-upgrade.sh check), placed as HANDOFF-ordos.md's "picture-1 (ATT-131)" says: the wait,
  mark, PictureTaken and lost window in window/server-window.c beside wait-shown's, `window
  picture` registered in window_register, answered through answer_message, asked through
  tty_cells_picture. The join branch's hand-over and TMUX-292 commits change the move that
  split-6 is rebuilding; they come through ord-23-split.
- at-protocol ord-23-names cf128cb (mine, the hub's hand-over from names-lang-2): the
  generator wrote `u_int` in the glue's repeated-group loop, which the glue no longer has
  since 846e272 made it include only ordos/base.h and ordos/command.h. runner-3 generated
  be4fc8b from it. The join branch's glue (att-55-ordos-names dc06671) writes the same
  `u_int` but includes tmux.h, so it compiles there.
- dd8e8e74: at-tmux builds against be4fc8b (Cargo.toml's local path is ord-23-names):
  users.py's sure renames, then by hand what it left for review or got wrong (glue.c's
  setters and extra functions, server-tool.c's ->tab fields and emitters, format.c's 38
  `format_cb_tab_*` with `struct format_tab`/`FORMAT_VALUE_TAB`, the tests' imports and
  fields; users.py's `last_panes`, `Child::wait()` and `World::capture()` renames undone).
  `cargo build -j 4 --tests`: clean. The generated glue reaches the core only through
  include/ordos/command.h; requests/glue.c and server-move.c are the hand-written files
  that include at-glue.h.
- Not built: `RoleStart.mover` (`role start -M`): the move's code, for split-6.

## On ord-23-names-crates (names-3, TMUX-293)

- 25f78d9e, 4cec9ec6: ord-23-split 647fd64a merged (see the section above for what it
  decided), and the dead-pane hook test's index.
- f62e3783: `role start -M` (RoleStart.mover): only a start a role marks as its mover is
  told to the move (roles/cmd-start-program.c, roles_tool_start_listen), which counts it as
  before (move/server-move.c server_move_start_asked); a helper a role told Moving starts
  unmarked is not its move. Test a_helper_a_moving_role_starts_is_not_its_mover (new) and the
  selfmover stand-in marking its mover. cargo fmt over what the renames wrote. Compile-only:
  `cargo build -j 4 --tests` clean, fmt clean; nothing run on this branch yet.
- Next: merge the split's green crates head when the hub sends it, then one full cycle here;
  from then this is the renames' branch and ord-23-names is history.
- The mover's users (the hub's audit): every Moving handler in the tools' ord-23-names
  branches read. Only at-claude starts its move through the world: its window's and its
  windowless host's update, and the restart the update starts; at-claude 23caff3 marks all
  three (restartLater only when the update asks, not for a person's `at-claude restart`).
  Successor starts (at-claude's host spawnmove, feed's alerts) are the move's own wait, never
  told to the listener, so need no mark; music-core's follow (looper, tuner), spotify-player,
  tuimail, fzt-automate and ordos's stand-in move by PaneRespawn; fisch, strip-protocol,
  strip-owner, preview and tmux-throwaway start roles that are not moves. The rule is one
  line in at-protocol docs/names/README.md (1777c1d).

## ord-23-names-crates is the renames' branch (names-3, TMUX-293)

From the merge of ord-23-split c4717250 (the split's green crates head, code 9ba06897), this
branch is where the names phase goes on; ord-23-names is history (its last head 03759592).
The merge's one conflict was the bridge test: the split now asks this build by its label
(`-L`), the renames by noun and verb; both kept, and the release's calls keep the old names.
`cargo build -j 4 --tests` clean, fmt clean. The full cycle on both systems, the bridge test
with --ignored, is asked of runner-4 against at-protocol ord-23-names-crates.

## The old names go (names-4, TMUX-297)

ord-23-names-only (the old spellings no longer accepted) is merged here (57a24353), with:

- The cutover's bridge (38951583, `docs/names/old-names-v5.md`, "Built"): the v5 reader
  translates what tmux's release carries in the old names (bindings, hooks, the command
  option, command-alias values, a user option holding commands such as @at-menu, formats'
  `#{window_*}` and old option names) under `CMD_PARSE_OLDNAMES`, which only it passes; what
  doesn't read is kept as text where it can be and logged as an error (the kept errors). The
  bridge test gives the release each kind and checks each after the hand-over.
- The sessions code's last old names (26843531): reorder's menu, the session set's message
  prefixes, the buffer and client choosers' default commands.
- Regress and the Rust tests (cc07ae97; `scripts/remnames.py`, `aliasvars.py`,
  `printfconf.py`, each pass's every line read): every call through a helper, here-document,
  printf'd config, hook text, programs.conf and programs.d argv, alias value, the short
  aliases every test pane attached with (`attach`), and formats. at-programs.c reads only the
  new spelling of programs.conf (an old one no longer loads at all).
- tmux-strip is `strip` (d16e32a0, names-strip-1's lines).
- The mute (daec862f): the play-sound alias stays the switch (HOMECFG-210), and `sound play`
  reads it, so a typed `sound play` and `SoundPlay` are held while muted
  (`a_sound_asked_for_through_the_language_is_held_while_muted`, win32-at-defaults).
- The export to ordos (daec862f): only the commands the lookup takes by one word (no noun);
  ordos ord-23-names e65ff0f refuses a role named as a noun or one of those, and nothing else.

Elsewhere: home-sync `ord-23-names` eef5d21 (held: its world calls by noun and verb); ordos
`ord-23-names-proofs` cb3fe9e (the proofs; att-55-design-docs keeps the old form until a
build without the old names runs them; p11 and the replicant helpers come last, from
`ord-23-replicant-docs`). The tools' ord-23-names branches send no old name (the audit's
hits there are prose, identifiers, fixtures, or old text matched on purpose); owner-guard's
`tmux ...` corpus addresses the release, and its `ordos ... new`/`new-session` lines test a
recognizer that also takes `session new`.

For the cutover's list (not edited here): the config chain's lines (shell-config 59, the
profiles 3; `old-names-audit.md`); the laptop mirror's relaunch commands, which live in
Nelson's live panes and their saved session set (`... tmux -T sixel -L at new-session -A -H
...`, which must become `session new -A -H` once the laptop runs ordos), and AHT-217's
builders of them (at-home-tools, local branch `aht-217-remote-session`, view.go, not pushed:
another session's work).

Building ordos from the renames: ordos's committed Cargo.toml names at-tmux's
`.claude/worktrees/ord-23-names` folder (LOCAL ONLY) and stays so; the builder checks
this branch's head (`ord-23-names-crates`) out in that folder, not `ord-23-names`, which
is history.

## The server's own defaults still hold old names (names-4, stopped at its context bound)

runner-4's cycle on 0f16b493 failed whole on both systems: the server exits at start,
`fatal: bad default key: key bind -n MouseDown2Pane { ... { paste -p } }` (the current
defaults in key-bindings.c still use short forms the lookup no longer takes; nc\log\cr2*).
The hub's ask: find every default the server reads at start by parsing, not by eye, then
fix them all.

Built, not yet working (this commit): `cmd_check_text` (cmd.c: parses as the server does,
no CMD_PARSE_OLDNAMES, and walks the command text inside arguments), iterators
`key_bindings_default_text` (the current-defaults table moved to file level),
`options_default_text` (options.c), `at_defaults_text` (defaults/at-defaults.c),
`format_names_old` (format.c), `tmux_platform_init` (tmux.c, what tmux_main does first),
and the test `defaults_all_read` (src/lib.rs, parser only, starts no server). It compiles
and runs here, but the process ends with an access violation (0xC0000005) inside the
first `cmd_check_text` call (a trace showed the format check returning and the parse of
the first default never returning), even with tmux_platform_init called first. Next: find
what else tmux_main sets up that the parse reaches (win32_init_environ, setlocale UTF-8,
xmalloc/fatal hooks...); or run the same check in the real binary's process instead. Then
fix every default it lists, then ask runner-4 for one events test as a smoke before the
full cycle.

## The check works; the defaults read (names-5, TMUX-298)

- Why the check crashed: `cmd_parse_from_*` returns one static result, so the parse of a
  binding's inner commands overwrote the outer `pr->cmdlist`, and the outer free freed the
  inner list a second time. Each list is now taken from the result before a nested parse.
  The test also builds the global option trees first (`tmux_options_init`, now what
  tmux_main calls), since the parser reads `command-alias` and `codepoint-widths` there.
  (Placed by tmux's own crash handler, `win32_crash_init`, called from the test once.)
- What it listed, and the fixes: the default `MouseDown2Pane` ran `paste -p` (now
  `buffer paste -p`, key-bindings.c); and `@work-on-app`, a format template run through
  `#{E:}`, was flagged only because `cmd_names_old` took the verb `new` after the noun `tab`
  for the old `new` alias: the word after a noun is its verb now (this also keeps the
  bridge's kept-errors from naming new text as old).
- The check also reads the choosers' default commands (choose-buffer, choose-client,
  choose-tree; their defines moved to tmux.h, `cmd_default_command`). The default menus
  are inside the bindings, as command blocks, so they were read already.
- `cargo test -j 4 --lib defaults_all_read` at below-normal priority: 1 passed. Nothing
  else run here; the smoke and the full cycle are runner-4's.

### runner-4's cycle on 6ed42ade, and the fixes (names-5, ef386a39)

The smoke passed (events `subscriptions_get_their_events`); the cycle failed in parts
(Windows: 7 Rust tests, regress 52 of 74; Linux: 11 window tests, regress 31 of 42). Causes:
- format.c's single-letter aliases still named `window_flags`, `window_index` and
  `window_name`, which the lookup no longer finds: `#F`, `#I` and `#W` drew empty, so the
  window bar read `[]` and a prompt's `-I'#W'` was empty (set-status, single-window,
  hidden-session, palette). They name `tab_*` now, and defaults_all_read checks every alias
  (proven: with `#W` back on window_name it fails naming `#{window_name}`). It also parses
  the option table's default command aliases, one comma-separated string it only
  format-checked before.
- Test text names-4's passes missed: a server started after a quoted `-f"$(cygpath ...)"`
  with `new -d` (13 scripts); `start` (now `start-server`, which keeps its one word);
  continuation lines (utf8-test); a control client's echoed input (control-client);
  here-document configs (new-session-*, new-window-command, session-offer's `source`);
  `attach` inside send-keys text (keys); `wait-for -L` inside run-shell text
  (process-watch); `low 'display-message ...'` (upgrade); `$1 capture-pane` (wrap); `source`
  echoed into a control client (if-shell-error). The Rust tests' configs said `set -g ...`,
  so every world opened on its config error in view-mode: no prompt, and the move tests'
  hand-over waited on that view (window.rs, common/mod.rs); requests.rs passed `new-window`
  as words.
- win32-low-trust: the `@claude-cwd` value with `;run-shell` was one word; with `;shell run`
  it is two, so the value is quoted for the Windows command line it goes through.
- Also on the branch: the long-TEMP fix (06f71bed) and its test (27ab2678), cherry-picked
  and spoken by noun and verb, and the bridge test ending this build by `ordos end` (its
  `kill-server` was refused).
- Scans (names-5's scratch): command words after a tmux variable or helper, skipping global
  flags with quoted arguments; echo/printf text and here-document lines; Rust strings that
  start a command. `cargo test -j 4 --no-run`: every test target builds; fmt clean;
  defaults_all_read passes.

### The second ask, on 3cb30ca9 (names-5, the head after it)

Linux: lib and the 11 window tests passed; regress 9 of 11 (conf-syntax and
new-session-environment: a bare `start` inside `$(...)` or before `)`; has-session-return
had one too, and passed only because its check failed the same way). Windows: every Rust
test named and the bridge passed; regress 18 of 22. The four, and the fixes:
- win32-conf-syntax and conf-crlf: regress/conf, upstream's corpus of 21 real configs, was
  never renamed. Renamed by names.py a logical line at a time (continuations joined, so a
  binding's command on the next line is at command position; `command confirm`'s command
  quoted, being one argument), then by hand the command strings no flag marked (`'lastp'`,
  `"send Up"`, `"selectl ..."`, a `set-env` prefix, ...), and two keys written backslash and
  space, which escaped the space and took the command's first word into the key, quoted.
  Shell text (`run "tmux lsk ..."`) keeps the release's names. Checked in-process with
  cmd_check_text over every file (a throwaway test, not kept): what it still lists is shell
  text, the choose-window alias and a `\u` the test process's locale can't make, none of
  which `config load -n` parses.
- win32-session-ended: `$($TMUX list-clients ...)` inside a substitution (`client list`).
- win32-restore-set: `$SHELL_TMUX restore-set` and `new-session` inside hook text.

### Green by parts (names-5): 640829dd

- 6ed42ade, the full cycle on both systems: what passed there (fmt, build, clippy, events,
  ordos-build, the bridge, 38 requests tests, 21 Windows and 16 Linux window tests, 52 and
  31 regress scripts) was not run again.
- 3cb30ca9: every Rust test that had failed, the two cherry-picked ones and the bridge pass
  on both systems; the failing regress but six pass.
- d5eb4b31 and 640829dd (regress text only): the six pass; has-session-return passes.
- Not run on the head as a whole: the tests that passed on 6ed42ade, after the code change
  at ef386a39 (`#W`/`#I`/`#F` name `tab_*`, which only fills what drew empty).

### The final cycle, and what came after it (names-5)

- edada1c4 (names-env-1's ORDOS and ORDOS_PANE, ordos-256color, XTVERSION `ordos`), language
  at-protocol ord-23-names-crates dc72859 (ord-23-names 3dcefc1 merged: the clients read
  ORDOS): runner-4's one full cycle, green on both systems. Windows: fmt, build, clippy
  --workspace; lib 1, events 17 (1 ignored), requests 41 (13 ignored), window 27;
  ordos-build 1; the bridge; regress 74 of 74. Linux: the same suites, requests 15 (5
  ignored), regress 42 of 42.
- Then replicant-5's three (TMUX-301), from ord-23-split: 2f9fe9a2 and e8a4cf7e (a tool's
  WaitShown and WindowPicture never hold a move) and cc448534 (a respawn keeps the pane's
  start environment, finishing 2efac4fd). spawn.c's conflict resolved to ORDOS_PANE; the
  tests' language calls (tab_new, pane_respawn, window_wait_shown) and `message show`
  renamed. By the hub's ruling no second full cycle: runner-4 runs the tests they reach.

### The twelve proofs: where names-5 stopped (context bound)

Asked by the hub: merge ordos `ord-23-replicant-docs` (dd80cef; replicant-5 may add one more p11
change, taken on the hub's word) into `ord-23-names-proofs` (60c84a4, which already has p11,
replicant.ps1 and p7b-replicant.sh converted), and rename p1, p1h, p2, p3, p4, p5, p7-menu, p7a,
p8, p9, p10 and capture-stuck to the new names, every changed line read; TMUX/TMUX_PANE become
ORDOS/ORDOS_PANE where cleared or read; TERM and XTVERSION expectations ordos's. Parse-check;
run nothing.

What a first try found (merge aborted, nothing committed; the branch is at 60c84a4):
- `git merge --no-commit origin/ord-23-replicant-docs`: 12 files conflict, 55 hunks (p5 14,
  p7-menu 8, p1 6, p10 6, p1h 4, p2 4, p9 4, p3 2, p4 2, p7a 2, p8 2, capture-stuck 1);
  replicant.ps1 and p11 are add/add (keep ours, the converted ones).
- Both sides changed these proofs in substance, not only names: since the base 0f95e953 the
  proofs branch has the ORD-31/ORD-33 work (p5 C and R menu-1/menu-2, p10's two windows and
  $Chan, p9's profile folders: 518bff0..4b739fa) and replicant-docs has the replicant rework (Ord
  = `Rep run $W`, attach.cmd through replicant run, ...). So no hunk may be resolved wholesale
  to one side: each must keep both sides' changes. Resolving every hunk to replicant-docs'
  side (`scripts/theirs.py`) was tried and drops the ORD-31/33 work.
- After the hunks are merged by hand, the renames: `scripts/twelve.py DIR` (exact-text edits:
  attach.cmd's `@set TMUX=` to ORDOS and ORDOS_PANE and `session attach`; Remove-Item Env:TMUX
  and p9/p10's foreach lists also clear ORDOS and ORDOS_PANE; Ord's list-clients, select-window,
  kill-server, send-keys, display, new-window, show, start-program, wait-for -S to client list,
  tab select, ordos end, pane send-keys, message show, tab new, option show, role start, channel
  signal; capture-stuck's list-sessions; p4's display and TMUX_PANE echo; p1h's TMUX echo; three
  comments). Then `scripts/pscan.py FILE...` (old names left; `if`, PowerShell types, cmd's `set
  PATH` and `start` are its known noise) and a grep for short aliases after Ord, HostCmd, `$Exe`
  and `-L x`. p1h's TERM lines are only echoed, never checked; no proof expects XTVERSION.
- Parse check: PowerShell's parser over each file (`[System.Management.Automation.Language.
  Parser]::ParseFile`), `bash -n` for .sh.

## names-6 (TMUX-302)

- The folder: e585b651 names at-protocol's `ord-23-names` folder in all five Cargo.toml files
  (the root, move, requests, roles, window), as ordos `ord-23-names` and every other renamed
  component do. `cargo metadata` in a scratch tree laid out that way (at-protocol
  ord-23-names-crates dc72859 there): one at-language. build-3 told the head (a254af17).
- The channel-wait carry: 6c61b3fc is ord-23-split 429b9cbb (TMUX-301) picked clean; 6819d7fd
  renames its two tests (`channel signal`, `channel wait`, the language's ChannelWait;
  `upgrade-server` keeps its one word in this build). `cargo build -j 4 --tests` clean, fmt
  clean. runner-5, once on each system (nc, the language in its ord-23-names folder): build 0;
  smoke subscriptions_get_their_events passed; the two new events tests and
  an_idle_tool_is_carried_by_a_move, a_wait_move_reaching_the_old_build_is_carried,
  a_subscription_outlives_the_sessions_roles_move: 5 passed, 0 failed, Windows and Linux.
- The twelve proofs: ordos `ord-23-names-proofs` 1a2f509 merges `ord-23-replicant-docs` 57be19c
  (64 hunks: 54 where the proofs branch had changed only names took replicant-docs' side and
  were renamed by twelve.py, plus p7-menu's list-roles and list-processes by hand; ten carried
  ORD-31/33 work and were merged by hand, in the merge commit's message). Parse-checked (all
  fourteen .ps1 with PowerShell's parser, 0 errors; p7b-replicant.sh `bash -n`); nothing run.
  pscan and the hyphenated-name sweep left only their known noise.
- Left: replicant-docs' p11 (fcd2e44, fe2bd3f) and its new `names-check.ps1` (fe2bd3f, after
  the merged 57be19c), on the hub's word; replicant.ps1 has no change since dd80cef. Before
  the twelve can run on the renamed build: the replicant holder (tmux-throwaway
  `ord-23-replicant` replicant.go:604) starts a replicant's first session with `new-session -d`,
  which this build refuses, and tmux-throwaway's `ord-23-names` has no replicant.

## The replicant set onto the renamed set (names-6, TMUX-302)

One set, each component's side branch `ord-23-names-replicant` off its `ord-23-names` (at-tmux:
off `ord-23-names-crates`), `ord-23-replicant` merged in and renamed:

- at-protocol c2cbf7b: c839901 merges ord-23-replicant 910f846; WaitRoleEnded is RoleWaitEnded
  (`role wait`, fixed flag e, Request case 52); the caller lookup is the names branch's (3dcefc1
  already had it, reading ORDOS); c2cbf7b is runner-5's generated commit (protoc 35.0, --check 0
  differ, the language's tests passed). A build puts it in at-protocol's `ord-23-names` folder.
- at-tmux 69b95577: e4ee19df merges ord-23-replicant 0a0f5a55 (the role-wait carry, `role wait
  -e`, the -v request line, their tests; what the names branch had by cherry-pick resolves to its
  renamed form; the merge doubled the channel-wait tests, the old copy removed); 69b95577 fixes
  clippy's format_in_format_args in world_in_role. runner-5 (nrt): Windows fmt, build, clippy,
  lib 1, events 20, requests 44, window 29, ordos-build 1, all passed; Linux the same suites
  passed but events a_role_inside_a_world_moving_it_is_answered_moved, which failed differently
  on two runs (a Timeout, then MoveFailed: `server_upgrade=failed: can't send the new server its
  state`, the new build exiting 0.6 ms after it started). It had only ever run on Windows
  (replicant's r13); replicant-6 has the logs and the fix on ord-23-replicant, to come here.
- tmux-throwaway 4362e9c: replicant.go and replicant_test.go (which replaced throwaway.go) on
  the renamed language, the preview package's new path, a replicant's first session
  `session new -d`, `pane export`, ORDOS and ORDOS_PANE dropped from a replicant's environment.
  go vet 0 and go test -p 2 on Windows (one test rewritten: it failed on PowerShell's `=C:`
  per-drive entries).
- ordos 22c65d9: the table's role `replicant`; `-L <name> <role>` by RoleStart and
  RoleWaitEnded; own_world reads ORDOS; `-L t1 window raise` is the command line. Not compiled
  here (the check of the whole set filled drive C; build-3's whole build is its first compile).
- owner-guard e76ffd5: replicant's -L/-S rule by the new names; compare answers rewritten, the
  changed cases named in the commit; world:: tests 6 passed.
- site-login ac0ad27 (nothing to rename), browser-test e59dab0 (no change): cargo check clean.
- at-claude: see TMUX-302's record.
- Then (the hub's ids from replicant-5): at-tmux f21841e7 (ord-23-replicant da595512, test
  only, renamed; clippy on --test requests clean; e3255f36 after it not taken, not passed yet);
  tmux-throwaway 3907632 (bb8a89d: innerStateDir; first session stays `session new -d`; vet 0,
  go test -p 2 ok on Windows); ordos 9643a8b is names' 977f927 already; ordos da5d870 commits
  Cargo.lock as cargo metadata writes it in the build's layout (1,090 to 1,098 packages);
  ordos ord-23-names-proofs d546e86: p11 from a9b46da onto names-5's conversion (three-way,
  base dd80cef), names-check.ps1 at a9b46da; parse 0, names-check 0 clashes.
- Owed by runner-5: Linux go vet and go test of tmux-throwaway 3907632 and at-claude dcacf1f;
  Windows a_shown_pane_outlives_... on f21841e7.
- Final (names-6, Nelson's change of course: get to the end, fix after): at-protocol f279c5e
  (7826e0b, worldtest's pipe, go vet/test ok), at-tmux ebb9df1a (e3255f36, test only; clippy
  on --test requests clean), ordos da5d870 (lock; the later at-tmux and at-protocol picks
  change no dependency), proofs 92ea29f (p6-rehearse clears ORDOS and ORDOS_PANE; it calls no
  helper; p11 and the rest wait until after the cutover). Owed to the set: replicant-6's Linux
  role-wait fix or Linux ignore, through the hub; runner-5's Linux Go runs and the Windows
  shown-pane test.
