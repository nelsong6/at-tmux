# Built-in settings

Every build, on every platform, carries the at system's settings in `at-defaults.c`, so
every server starts the same (TMUX-210). The world's tools are roles of its one file
(ordos.md 2.1), so every binding starts one as `"#{world_file}" <role> ...`, the file the
sessions role runs from, never from an install folder or by a name on the PATH; only
programs past the fence (codex, the shell) are found by name. The Windows server reads no
configuration file of its own; on Linux and macOS a config file still loads after them.
Nelson's rule: every instance of the app behaves the same, and a setting kept in a file
outside it is a way for instances to drift. A setting is changed by changing
`at-defaults.c`; `-f` and `source-file` still load a file when asked (the tests use them).

They hold what the home configuration (`windows.conf` and shell-config's shared
`tmux.conf`) used to: windows numbered from 1, the mouse, no prefix, Ctrl+B and Alt+Tab
opening the at menu, the Windows-style keys, the Ctrl+T chords, the command aliases in the
at menu and the hidden bypass label. The conversation strip and its
side panel are at-claude's own, drawn in its window and a split beside it (AGT-49);
the at menu's `links` opens the panel through strip, and Ctrl+Shift+O gives it the
keyboard (`at-claude panel -focus`), as a click on it does.
The shell is pwsh unless whoever starts the server names one in `SHELL`.

- **Options** take these values as their defaults (`at_defaults_option`, called from
  `options_default`), so `set -u` returns to them.
- **User options and key bindings** are commands queued after tmux's own default bindings,
  before any client. The snapshot `upgrade-server` uses to tell this build's defaults from
  what was set later (TMUX-207) is taken after them, user options included, so a changed
  setting reaches a running server at its next upgrade.
- **The at server alone**, the one at-terminal shows (`-L at`: its socket name ends in `-at`
  on Windows, is `at` elsewhere), gets
  its session set, the Win key, desktop Alt+Tab, and the programs it starts. A test or throwaway server
  has none of them.

The programs at keeps running (the system session's spotify, mail and alerts windows, the
alerts listener and strip-owner) are the one exception to settings living here: how each
starts is declared once in home-sync, which restarts a running copy from that declaration
when it changes (AHT-193). Kept here too, spt's NAS flag outlived its removal in both
places. Each home-sync run writes `%LOCALAPPDATA%\at-home\programs.conf`, which sets the
`system-session` alias and `@at-programs-start`, and sources it into the at server; every
server reads it as it starts (`source-file -q`, so a PC home-sync hasn't run on starts
without it), and the at server alone runs `@at-programs-start` then. Sourcing it again
starts nothing.

Each app now declares its own programs in its `ordos.toml` (`[[role.start]]`, ordos.md
1.3), and the world's build compiles them into its program table, which ordos hands the
library before it runs (`at_tmux::set_programs`): a line of JSON for each program, every
field present (`name`, `entry`, the world's own file, `args`, led by the role, `place`,
`whole`, `keep`, `order`, `serves`, `restart`). No file of declarations is read: the table
changes with the build, which the world's move brings. at-tmux composes from it what
home-sync composed (`at-programs.c`, AHT-231): `system-session` from the `system-window` programs
that are `whole`, by `order` then name, the first as `new-session`, each window marked
`@<name>-window` and relaunched on Enter; and `@at-programs-start`, a `run-shell -b` for
each `at-background` program. `{socket}` in an argument is the server's socket. A line
that can't be taken (not one JSON object, a field missing, a single quote or line break
in a word, a window whose name isn't one lower-case word, a name already declared) is
passed over and said in `show-messages`, and the rest are read.

While home-sync still writes programs.conf, both are read, and a program in the table
replaces programs.conf's of the same name. A window of programs.conf's keeps its place
there (first, second, third) as its `order`. programs.conf's starts carry no names, so
one is the same program as a declared one when it runs the same file with the same first
argument, which is how home-sync tells a running copy. `@session-set-ready-file` is
programs.conf's alone. With nothing declared in the table, what programs.conf set stands
unchanged; with no programs.conf, the table's stands alone.

The composition runs whenever a file named `programs.conf` has been sourced, there or
not: as the server starts and on each home-sync run. On the
at server, once its starts have run (`@at-programs-started`), a `keep` program that
isn't running then is started: a process of the entry's file whose arguments begin with
the ones it serves with (`serves`, else `args`; in the world every file is ordos.exe and
the first argument the role, so the first alone can't tell feed's listener from its views)
and, when its arguments name `{socket}`, that
names this server's socket. A running one, and one that isn't `keep`, are left alone.
This repo's own tmux, which its tests run, takes a table from the file
`ORDOS_PROGRAMS_TABLE` names; `ORDOS_PROGRAMS_CONF` names another programs.conf.

home-sync starts the at server at sign-in, before the NAS is reachable, so at-terminal
and the Win key work from the start (AHT-206). What needs the NAS waits for it, and
at-tmux, not home-sync, decides when it runs (AHT-61). When `@session-set-ready-file`
names a file, which programs.conf sets, a new server that can't read it holds the
restore of its previous set (or the offer) and, on the at server, `@at-programs-start`.
The server checks the file itself every two seconds, off its own loop, and once it
reads runs both as it would have at start. Meanwhile `#{server_restore}` reads
`waiting for the NAS`, then `starting` until the restore has begun (when it shows the
restore's progress) or has nothing to do, and is empty once it is over, so whatever
waits on it for the restore (home-sync's sign-in) waits through the hold. A client that
attaches meanwhile sees a menu, Waiting for the NAS, saying the saved windows come back
once it can be reached: Restore now (Enter) ends the hold at once, NAS or not, and Keep
waiting (Escape) closes it on that client while the hold goes on. A restore that runs
once the shell in the fresh session has been used is offered, as always, rather than
run unasked. With no file named, or on an upgraded server, nothing is held
(`regress/win32-session-hold.sh`).

Alt+Tab and Alt+Shift+Tab anywhere summon at-terminal and open the at menu's
windows folder. With no client, `start-program -R -K M-Tab window --world at` launches
the terminal and delivers the menu key when it attaches. The launch request
is consumed once; Ctrl+Alt+Tab stays with Windows.
at-terminal's own foreground interception still delivers the same root binding,
so whichever hook sees the press first opens one menu. With the menu already
open, Alt+Tab brings at-terminal forward and opens a fresh windows menu in its
place, and Win a fresh menu (`display-palette -R` in `@at-menu`, TMUX-225).

fzt-automate draws the at menu from a copy that stays running (`display-palette -S`
in `@at-menu`, `resident.c`, FZTA-25): the at server starts `fzt-automate --serve`
as it starts (`start-program -S`), with no console, and each menu is sent to it and
drawn in the popup from what it sends back, so opening the menu starts no program
(starting one cost 60 to 200 ms before the menu drew). One that exits is started
again, and one a new fzt-automate release replaced is ended once its menus close,
with the new release started in its place. A script's picker goes to the same
program: `rows | tmux display-picker -b none '#{@fzt-automate}' pick <fzt's flags>`
prints the pick and exits with the picker's status, as fzt.exe run in place did.

The Win key tapped on its own is the global key `Win`, and Start stays shut (TMUX-248,
ATT-32). With at-terminal in front it opens the at menu; otherwise `start-program -R
window --world at` (ordos's window role) brings the running terminal forward through its single instance, or
starts one when none is open. That summon first closes an at menu resting on a success
(a quick pick that exited 0, a link opened, the menu synced), since nothing in it is left
to read: fzt-automate keeps `@at-menu-done` set to its client's name while its panel
shows a green result and clears it with anything else, and Win closes the menu only
when the mark names the client it acts for (ATT-45). A menu that is running a pick,
shows a failure, or has no result yet stays open. Win with any other key stays Windows'. There is no
`` Win+` `` binding: the tap is its own key, so nothing has to be registered for it, and no
program holding `` Win+` `` at logon can take it.

Ctrl+Win tapped, with Ctrl held at any point while Win is down and no other key, is the
global key `C-Win`: wherever the focus is, `start-program -R window --world at` brings
at-terminal to the front, or starts it, and leaves whatever menu it shows open, a
finished one included (TMUX-261, ATT-45). Start stays shut as for Win,
and Ctrl+Win with another key (Ctrl+Win+D, Ctrl+Win+arrows) stays Windows' (TMUX-261).

A plain drag selects text over any program that didn't ask for drags: one that takes
only clicks (mode 1000, as gvoice-tui and the fzt pickers do) keeps its clicks, and a
drag starts tmux's selection as it does over a program that took no mouse. A program
that asked for drags (1002 or 1003) gets them (TMUX-227; `regress/win32-at-defaults.sh`).

A program's links (OSC 8 hyperlinks, as at-claude draws them) are passed on to
at-terminal, which never names itself, so the `hyperlinks` feature is asked for with the
kitty keyboard protocol and synchronized output. The terminal opens a link on Ctrl+click
and underlines it under the pointer; a plain click, such as one that only focuses a pane,
goes to tmux and the program and opens nothing (ATC-154; `regress/win32-at-defaults.sh`).

A Ctrl+click that at-terminal doesn't take for a link goes to a program that takes the
mouse, selecting its pane as a plain click does, so a program can open things on Ctrl+click
as a link opens (at-claude's system posts, ATC-241). On a pane whose program takes no mouse
it swaps that pane with the active one, as tmux's own binding does
(`regress/win32-at-defaults.sh`).

A program's copy (OSC 52, which at-claude writes when text is copied) is passed on:
`set-clipboard` is `on`, where tmux's default, `external`, drops it. The server sends it
to every client whose current window holds the pane, so it reaches at-terminal's
clipboard, through more than one server too: nelsonlaptop's at-claude windows are
clients of its own server running inside a pane of nelsonpc's, and each server passes
the copy on (TMUX-256, ATC-216; `regress/win32-at-defaults.sh`). What comes with it:

- every copy also becomes a tmux paste buffer on each server it passes, so
  `paste-buffer` and the buffer list hold what programs copied;
- a client with a popup or menu open (the at menu, a confirm prompt's menu) gets no
  copy sent while it is open;
- a client whose terminal has no `clipboard` feature gets none. A client whose
  `TERM` matches `xterm*`, as at-terminal's does, has it from `terminal-features`; one
  inside another ordos's pane (`TERM` is `ordos-256color`) has it only from that ordos's
  reply to its terminal queries (XTVERSION `ordos <version>`, feature set `ordos`), and a nested client that attached while its outer
  server had no client of its own was seen to get none.

At an upgrade, a binding identical to this build's default becomes that default. Test:
`regress/win32-at-defaults.sh`. The upgrade has none: its test needed other builds of
tmux compiled during the run, and that build failed at random (TMUX-265).
