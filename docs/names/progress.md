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

Left exactly as they are, for Nelson (what a guest that looks for tmux sees): `TMUX`,
`TMUX_PANE`, and the files and socket names that carry tmux (inventory 3.4).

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
| (this commit) | 3, formats, options and hooks | `cargo build -j 4`: clean; the 23 changed C files syntax-checked in WSL: clean | nothing (the full cycle at the end of step 4) |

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
