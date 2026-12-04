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

## Senders that keep old names on purpose

- tmux's release: speaks only to itself (its own upgrade-server); what it hands over is the
  v5 stream above, translated at read.
- at-update's bridge (inventory 3.5): speaks to the release's tmux.exe, never to this build;
  it keeps its old names by addressing the release (no ord-23-names branch in at-update to read).
- Also old by necessity: the bridge test's calls to the release and its cleanup's
  kill-server to both binaries (tests/requests.rs).
