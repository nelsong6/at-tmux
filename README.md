# sessions (ix/sessions)

The C port of tmux under ISC: the ix world's terminal multiplexer core (ORD-253). It was ported a chunk at a time from the frozen Rust, its specification, which went with the last chunk (`git show abdfaab0:src/<file>.rs` shows it, from before the C took its place). tmux's own C (`git show 08956053^:<file>.c`) shows the idioms, and each C file opens with the copyright lines of the tmux files it descends from.

It sits on [ix/base](https://forgejo.romaine.life/ix/base) (status, str, struct error, struct buf and the allocator), [ix/platform](https://forgejo.romaine.life/ix/platform) (the OS), [ix/logline](https://forgejo.romaine.life/ix/logline), [ix/uniseg](https://forgejo.romaine.life/ix/uniseg) (character widths and graphemes, where tmux's Windows build used utf8proc) and [ix/pcre2-world](https://forgejo.romaine.life/ix/pcre2-world) (PCRE2, for a pane's regular expression search). They are named in `uses`.

## What is here

The terminal-reading code ported here (the ordered map, the screen's cells, the grid, the move's
encoding, the screen and its writer, the pictures, the parser and base64) now lives in
[ix/vt](https://forgejo.romaine.life/ix/vt), named `vt_`, so ix/shell reads its programs' output
through the same code (ORD-537). The chunks below still list it where it was ported; its history
is here.

Chunk 1:

- the numbers everything is named by (`ids`)
- the world's shell, an app of the world's called by its name (`world_shell`)
- the ordered map that stands in for the Rust's BTreeMap (`map`)
- the screen's cells:
  - UTF-8 characters (`utf8`)
  - colours and attributes (`colour`)
  - styles (`style`)
  - OSC 8 hyperlinks (`hyperlinks`)
  - the grid, by absolute and visible position (`grid`, `grid_view`)
  - copy mode's cursor over it (`grid_reader`)
  - the move's encoding of what they own (`wire`)
  - kitty's Unicode image placeholders (`image_placeholder`)

Chunk 2:

- what the screen asks a terminal to draw (`tty`)
- the screen: its grid, cursor, modes, titles, selection and alternate screen (`screen`)
- the writer every change to a screen goes through (`screen_write`)
- images:
  - sixel, read and made from pixels (`image_sixel`)
  - the images a screen keeps (`image`)
  - the kitty graphics protocol (`image_kitty`)

Chunk 3:

- the core that holds the world, and its events (`core`, `events`)
- what the pieces register, and each piece's own state (`registry`, `pieces`)
- the door each app's World in process posts through: its inbox, which each loop pass hands to the registry's envelope handler (a channel's envelope to its kind's handler: the window link's, and native panes', where an app in a native pane is its program: its records taken as a connection's frames, the latest frame it published drawn, and its keys and sizes sent on the channel), its lines, on which any thread posts a call the loop runs (an app's end, ORD-658), and through which an app's thread calls the core and waits for the call to have run (`sessions_core_run`, the line entry gives each app's thread: how an app inside ix does something in the core, with no request), and its close at the core's end (`door`); a native pane whose words name an app the registry's app starter knows runs it on a thread in the pane rather than as a process, its end posted back on a line as the pane's end (`native`)
- menu channels, the core's own popup provider (ORD-817): a popup whose program is resident has its menu sent to the app that opened a menu channel for that program (the app named for it, its file's name without folder or `.exe`, in any case), its start, input, sizes and close as ToResident and its cells and end back as FromResident, a menu still open when its channel closes lost with code 1, and the pane its last menu was over kept for what the app's World answers as (`menu_channel`); roles' resident provider replaces it where roles registers
- the pieces' waits (`waits`)
- key names and codes (`keys`)
- key tables and their bindings (`key_bindings`)
- options:
  - the table of every built-in (`options_table`)
  - values, places, arrays and changes (`options`)
  - what a changed option sets off (`options_seams`)
  - what the move carries (`options_upgrade`)
- fnmatch(3), which options and the objects match names with (`fnmatch`)

Chunk 4:

- the objects' state, their timers and ids as text (`objects`)
- sessions, their groups and their tabs by index (`session`, `winlink`)
- tabs and their panes (`tab`, `pane`)
- layouts:
  - the cell tree, splits, resizes and closes (`layout`)
  - layout strings (`layout_custom`)
  - the preset arrangements (`layout_set`)
- a tab's size from its clients and options (`resize`)
- the orders lists and pickers sort by (`sort`)

Chunk 5:

- environments, and what a program started is given (`environment`)
- jobs: programs run outside panes (`job`)
- making tabs and panes and starting their apps, typed: the app and its words, never ix.exe's path or a command line (`spawn`)
- paste buffers (`paste`)
- a tab's automatic name (`names`)
- bell, activity and silence (`alerts`)
- notifications and their hooks (`notify`)
- what the other pieces ask of panes by number (`query`)
- regular expression substitution, through ix/pcre2-world (`regsub`)

A job whose output would be captured (run-shell, if-shell, pipe-pane) fails, saying so: none of
those is ported, and the world gives a role no stdin a job could write. A job on a terminal of its
own (a popup's) starts as it did.

Chunk 6:

- the commands' shared pieces: typed sizes, prompt templates and words quoted as command text
  (`command`)
- finding a command's target: a session, tab, pane or client from its text or the language's
  typed targets (`find`)
- the command line and config parser: words, quotes, escapes, `$VAR` from the server's global
  environment, `~` its HOME, aliases, and requests through the language (`parse`)
- the queue: items, their state, hooks before and after a command, waits, and a tool's answer
  (`queue`)
- what calls give back: captured lines, the format's records, the picker's rows (`answer`); a typed
  command answers only with what it prints

Chunk 7:

- formats: `#{...}` expansion over the world's state, its modifiers, loops and conditionals, and
  the variables each a function of the tree (`format`, `format_fields`)
- strftime and the lists' times, printing what each platform's C library printed (`format_time`)
- drawing a format's styled text into a screen with its ranges, and measuring and trimming it
  (`format_draw`)

`#(command)` runs nothing and expands to nothing. `m/r` and `s/` match with PCRE2 through
ix/pcre2-world.

Chunk 9:

- the frames on a client's connection and its peer (`proto`)
- the server's log, its path handed in as a value (`log`)
- the server's start options, from the command line alone (`start`)
- who may connect (`acl`)
- the clients' and server's state (`client`, `server`) and the startup config (`cfg`)
- files read and written through a client, and what a command prints to it (`file`)
- a client's frames and commands (`dispatch`) and its keys (`client_input`)
- the server's start, its socket's name from the world's address, and its loop over the
  platform's reactor (`server_main`), with what tells a client the server went (`client_hooks`)
- the command client (`cli`): it sends the command line as typed requests, never the words, and
  sends no environment; once attached it relays its terminal, holding the server's output to the
  end of each escape sequence; `-c`, detach-client -E's command and the lock command run on the
  person's terminal in the world's shell, which runs in the client's process (ix/shell's
  shell_run with `-c <line>`; no shell is started, ORD-856)

Chunk 10:

- a client: its overlay, key tables and holds, session, flags, printing to it, its loss and its
  freeing once nothing holds it, and what the window link and other pieces ask of one by number
  (`client`)
- the mouse: a terminal's mouse event as a key, where it fell, clicks, drags and the scrollbar
  (`client_mouse`)
- each pass's work over the clients and panes: tab and pane resizes, clients exiting, redraws, the
  cursor and modes put back, and what was drawn flushed (`client_loop`)
- the server's functions: redrawing, locking, killing and closing, linking and renumbering tabs, a
  pane's end and a session's (`server_fn`)
- the terminal codes and dialects a window's backend draws with (`draw`)

Chunk 11, the escape-code terminal client (the laptop mirror):

- the built-in terminfo, xterm-256color's capabilities and tparm, compiled in so no machine needs a
  terminfo database (`terminfo`)
- a terminal's description from its capabilities, features and overrides (`term`)
- the named terminal features (`features`)
- line drawing: the VT100 alternate character set and the border sets (`acs`)
- a client's terminal: its size, cursor, region, margins, pen and modes (`tty`), the codes,
  characters and attributes it is sent (`tty_out`), a pane's line drawn in runs (`tty_draw`), the
  screen writer's commands drawn on it (`tty_cmd`), its life from open to close with what it is
  asked and its timers (`tty_life`), and the keys and replies it sends (`tty_keys`)

Chunk 12, the screen interface:

- a pane's modes and the interface's timers (`ui`), and clock mode (`clock`)
- a client's status lines, the message over them and the prompt, with the prompt's history
  (`status`), its line editor (`prompt_edit`) and Tab completion (`prompt_complete`)
- menus drawn over a client, and display-menu's placing of one (`menu`)
- a client's screen drawn: the borders between panes, the panes, their status lines and
  scrollbars, the status line and the overlay (`redraw`)
- popups: a program run in a box over a client, its job's output drawn there and the client's
  keys sent to it, dragged, resized, given a menu or turned into a pane; and the editor, run in
  the world's shell as the `editor` option's line, its file in the temporary folder (`popup`)

A window client sends no environment.

Chunk 13, copy mode:

- copy mode: the mode's data, entering and leaving it, its formats and the move's hand-over
  of it (`copy`)
- its drawing: the view, the search marks, the mark and the position indicator (`copy_draw`)
- moving the cursor by character, word, line, page, paragraph, jump and prompt (`copy_cursor`)
- the selection, copied to a paste buffer and the clipboard (`copy_select`)
- searching as text or a regular expression through ix/pcre2-world, and marking every match
  (`copy_search`)
- the commands `send-keys -X` runs in it (`copy_commands`)

Chunk 14, part 1, the tab, layout and bar commands:

- what the pane, tab, layout and bar commands share: targets, a typed program as the C's
  arguments, `args_string_percentage`, printing and hooks (`commands`)
- tab new (with -M's apps and -W's wait for the pane to draw), kill, unlink, select, next,
  previous, last, move, link, swap, rename, rotate, resize, respawn, reopen, copy-name (and session
  copy-name), toggle-single and list, and pane list (`commands_tab`)
- layout select, next and previous, and the bar toggles (`commands_layout`)

Chunk 14, part 2, the pane commands:

- pane split, kill, close (and tab close and session close), select, last, swap, join, move,
  break, resize and respawn (`commands_pane`)
- pane capture, clear-history, send-keys, send-prefix, copy-mode, clock, display, adopt (Linux)
  and export (Windows) (`commands_pane_io`); pane pipe and start-server are gone

Chunk 15, part 1, the session, client, buffer and message commands:

- session new, has, attach, kill, rename, list, restore, reorder, set-status (and tab set-status)
  and lock, and the window bar's attention cleared where a client looks (`commands_session`)
- client list, detach, suspend, switch, refresh and lock, and ix lock (`commands_client`)
- buffer list, set, delete, load, save, show and paste (`commands_buffer`)
- message show (and a tool's query) and list (`commands_message`)

Chunk 15, part 2, the menu, popup, picker and palette commands:

- menu open and popup open, placed as `cmd_display_menu_get_pos` places them; picker open, a box in
  the pane of the app that asks, a mode of it, drawn by the app serving its program on a menu
  channel (`commands_menu`, `menus`)
- the main menu's palette (a call, sessions_palette_open): the world's own functions (the listed handlers) and the root and prefix bindings
  that call one, as the picker's rows, in the main menu: a tab named menu beside the one it was
  opened from, closed as he leaves it, for which its picks are called. The commands aren't rows:
  they are for typing in the shell (kb ix-is-functions-commands-only-in-the-shell). The menu opens
  by a call too, `sessions_palette_open` (`commands_palette`, `menus`)

From roles (ORD-817 PR 6), on ix/platform's records:

- role processes and role usage: every process the world's jobs started and what each job uses,
  a line each, its holder named by the outsider it is or the pane it runs in; entry owns the role
  noun, so ix registers them after entry's verbs (`sessions_commands_register_outside`)
- outside open: a file, folder or link handed to the OS, never the world's own file
  (`commands_outside`)

## Not ported

As CONVERSION.md §1.7 decided:

- compat/ and the other OSes' osdep files
- imsg (sessions has its own framing)
- win32-regex
- utf8proc and its adapter (ix/uniseg replaces them)
- the generated cmd-parse.c
- control mode (nothing calls it)
- the choose and customize screens (the world's prefix is none, so their keys are unreachable)
- `if-shell`, `run-shell` and `pipe-pane`
- the prefix and vi copy-mode default tables
- the language's C glue
- config scripting: `%if`, `%hidden` and `{ }`

Kept: the escape-code terminal client and sixel (the laptop mirror).

## The layout

| Path | What it is |
|---|---|
| `include/sessions/*.h` | the interface, one header per file |
| `src/*.c` | the component, compiled as one unit |
| `test/*.c` | the Rust's tests, ported; each a program |
| `uses` | the components it builds against |
| `prefix` | `sessions_`, which every non-static name carries |

The files that read the stream a replaced server wrote (`src/server_upgrade.c` and the like) are counter code: their first line says so (`// house: counter`). ix/vt's `wire.c` is too.

## Building and testing

In an ix/ix checkout (its ix.md, §8.1), naming this one's folder:

    bootstrap test ix/sessions=<this checkout>

That builds the tests under ASan and UBSan and runs them, with ix/base's leak report failing a test that leaves anything allocated. The process-wide tables (the width overrides, the long characters, the hyperlinks list) are kept for the process's life on `alloc_process()`, which the report lists as kept.

Every pull request runs the C suite (pipeline-templates `suites/c`) on Windows and Linux:

- the build
- the tests under the sanitizers
- clang-tidy
- the house checker

## Licence

ISC, as tmux's: [COPYING](COPYING).
