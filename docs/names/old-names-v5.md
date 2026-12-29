# The cutover's bridge and the old names (ORD-23 step 7, names-3)

Read from at-tmux ord-23-names-only a487cc52, where the core accepts no old spelling.

## What the v5 reader does today with text in the old spelling

tmux's release hands the world over by upgrade-server: it runs its own command in its own
parser, and this build reads its v5 stream. Nothing the release sends reaches this build's
parser as a command after the hand-over; but the stream carries text that this build parses:

- Key bindings (server-upgrade.c, the key tables): each binding's command text, printed by
  the release (old names: `split-window -h`, `confirm-before -p... kill-pane`), is parsed with
  cmd_parse_from_string. With the old names gone it fails to parse: a binding the release
  never changed takes this build's default (the comparison by parse, key_bindings_print_parsed,
  fails too, so key_bindings_legacy_default finds nothing); a binding a person changed is
  dropped (log_debug only).
- Hooks (options.c options_upgrade_restore, array command options): each hook's text is
  parsed (options_array_set); a failure is logged and the hook is lost. A single command
  option (case 2) is dropped silently.
- Options holding command text as a string: command-alias values (the release's and
  programs.conf's `system-session=if -F ... { new-session ... }`) are kept as text and fail
  when the alias runs. Option names are translated already (options_old_names, read only here).
- Formats in string options (status-format, the release's tab status formats with
  `#{window_index}`, `#{window_name}`): kept, and they expand to nothing, since no
  `window_*` variable exists any more.

## What it should do: translate at read, by the inventory's table

- Command text (bindings, hooks, command options, command-alias values): parse it with the
  old names allowed (a parse flag, CMD_PARSE_OLD_NAMES, that lets cmd_find take a hyphenated
  name or short alias exactly, as the release printed it, no prefix), then keep the parsed
  list, which prints by noun and verb (cmd_print). One table, the entries' own name and
  alias, so nothing is listed twice. Only the v5 reader passes the flag.
- Formats in string options: rename each `#{...}` variable by the field table (window_x to
  tab_x, session_windows to session_tabs, active/last_window_index), as format_other_name
  does today.
- Option and hook names: options_old_names, as now.
Not built here (compile-only audit).

## Built (names-4, TMUX-297)

The v5 reader passes `old` (`upgrade_bridge`) and everything below happens only then; a
move between two ordos builds reads as before.

- `CMD_PARSE_OLDNAMES` (tmux.h): cmd_parse takes a command by its old name or short alias
  exactly (`cmd_find_exact`) when noun and verb find nothing. Under it, each argument the
  entry takes as commands or a string (confirm-before's, if-shell's, a menu item's,
  command-prompt's template) is translated the same way, and bind-key's several command
  words become that command's text, so every command it holds prints by noun and verb. A
  part that is no command on its own (`%%`, a `#{?...}` that makes one) stays as it was,
  and if it names a command the old way the reader says so (`cmd_old_kept_take`).
- Formats (`format_rename_old`, format.c): inside each `#{...}`, a variable named by an old
  option or hook (`window-status-format`, from options_old_names) or with window for tab
  in its words (`window_name`, `session_windows`, `hook_window`) is renamed; `@` options
  and text outside `#{...}` are left. Applied to every carried string option and array
  item, and to binding, hook and alias text before it is parsed.
- Key bindings (server-upgrade.c `upgrade_restore_keys`): renamed formats, parsed under the
  flag, compared with this build's default the same way. A binding a person changed that
  still doesn't read is said in the world's log (an error, so kept for whoever subscribes
  after the hand-over) with its table, key, text and the parser's error.
- Options (options.c `options_upgrade_restore`): hooks and the one command option are
  translated text (`cmd_translate_old`) or, if they don't read, said as lost; a command
  alias's commands are translated, or kept as text and said; a user option whose text
  starts with an old command's hyphenated name (the at menu's `@at-menu`) is translated
  the same way, since the at defaults set before the restore are replaced by the
  release's value; an option this build doesn't have (and not one removed on purpose) is
  said as left behind.
- Tested by the bridge test (`a_v5_stream_from_tmuxs_release_restores`, Windows,
  `--ignored`): before the hand-over the release is given F7 `split-window -h`, F8
  `confirm-before ... kill-window`, F9 `display-message "#{window_name}"`, F11 a
  `command-prompt` template naming `kill-window`, an `after-split-window` hook, an alias,
  an alias that is no command, a status-right with `#{window_name} #{session_windows}`
  and a user option holding `display-message`; after it each reads in the new names, the
  template and the bad alias are kept and in the world's log, the format expands, and the
  alias and the hook run. The v5 stream exists only from the release, so this is the
  reader's boundary test.

## Senders that keep old names on purpose

- tmux's release: speaks only to itself (its own upgrade-server); what it hands over is the
  v5 stream above, translated at read.
- at-update's bridge (inventory 3.5): speaks to the release's tmux.exe, never to this build;
  it keeps its old names by addressing the release (no ord-23-names branch in at-update to read).
- Also old by necessity: the bridge test's calls to the release and its cleanup's
  kill-server to both binaries (tests/requests.rs).
