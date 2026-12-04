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
| (this commit) | 1, the lookup | `cargo build -j 4` at below-normal priority: built and linked, no warnings; every C file (198) `gcc -fsyntax-only` in WSL with build.rs's Linux flags: only the four names Ubuntu 20.04 lacks (strlcpy, strlcat, closefrom, SYS_pidfd_getfd) | the Windows Rust tests (asked of runner-2) |
