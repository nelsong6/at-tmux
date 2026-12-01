# at-protocol: what the server says to an at-terminal client

at-tmux and at-terminal are one program in two processes: neither is ever used without
the other (HOMECFG-60, ATT-7). Where they need to say something the terminal protocol
can't, they say it in at-protocol (<https://forgejo.romaine.life/romaine-life/at-protocol>),
one package both compile, pinned in `dep/vcpkg-overlay-ports/at-protocol/portfile.cmake`:
its `REF` is the one place this build's version of the language is chosen, and the build
says that commit in its hello. `#{at_protocol_version}` shows it.

Every build speaks it (`HAVE_AT_PROTOCOL`), since at-terminal is built on Rio for
Windows, macOS and Linux (ATT-19, TMUX-239). The Windows build gets the package through
vcpkg from Forgejo (`CMakeLists.txt`). The Mac and Linux builds can't reach Forgejo, so
`configure` runs `dep/fetch.sh`, which reads the same `REF` from the portfile and
fetches that commit from the package's GitHub push mirror
(<https://github.com/romaine-life/at-protocol>, private, so git needs a GitHub sign-in) into
`dep/at-protocol`, again only when the `REF` changes; changing the portfile runs
`configure` again. `--disable-at-protocol` builds without it: no hello, sixel to every
terminal, and `#{at_protocol_version}` empty. at-protocol carries images, so it needs
them, which every build now has (`--disable-sixel` turns them off).

## The handshake (tty-at.c)

With its opening requests to a client terminal (`tty_send_requests`), the server sends
`hello`, an APC string `ESC _ at; <base64> ESC \`. A terminal that speaks the language
answers on its input with its own `hello`; `tty_keys_at` reads it, as the device
attributes replies are read.

- The same version: the client speaks at-protocol (`tty->at_speaks`), and is drawn again.
- Another version: the server tells that client on one line and, when its own file on
  disk is newer than the running process (home-sync installed a release and switched the
  `current` junction under it, or on a Mac or Linux machine a new build was installed
  over it: `proc_pidpath`, `/proc/self/exe`), hands itself to it with `upgrade-server`.
  Otherwise home-sync's next run brings the pair together. Either way that client keeps
  getting sixel, so nothing is lost in between.
- No answer (any other terminal, a test server's pane): sixel, as always.

## Images

A client that speaks at-protocol is sent each virtual image (kitty graphics `a=T` with
`U=1`, image-placeholder.c) once, with its pixels as the program sent them and the
grid of cells the whole picture fills (`image-store`), under an ID of the server's (`at_id`): the program's ID is its own pane's, and every pane's pictures go to the one terminal (TMUX-222). Then a run of placeholders is one
`image-place`, naming the picture's cells and the terminal's. The terminal keeps the
picture and writes those cells into its text buffer, where its own scrolling and
redrawing carry them. When the image goes, every client that has it gets `image-drop`.

A virtual image restored by `upgrade-server` from a build that kept no pixels goes as
sixel until the program sends it again.

## Spare space

at-terminal is fullscreen and its rows are whole pixels, so less than a row of pixels is
left over, which it draws under the last row. A program in a pane can ask for it above a
row of its own instead (ATT-37): at-claude does, so its bottom rows meet the screen's edge
and the gap sits above its status line. The program prints `spare-space` with a row of its
pane, counting from 0, as an APC string like any at-protocol message (`input_exit_apc`);
the server keeps it for the pane, never as the pane's title, and forgets it when the
pane's program exits or is respawned. Any other at-protocol message from a pane goes on
as any APC string does.

The server works out, for each client that speaks at-protocol, the screen row that is:
in the client's current window, a pane with a request whose rows are the window's whole
width (the active pane's first), its row below the status lines drawn above the window
(`status-position top`) and the pane's place in the window. A pane beside another, a
row past the pane's last or off the client's part of the window, or a window with no
request is none (`AT_PROTO_SPARE_NONE`), and the terminal draws the spare pixels under its
last row as before. The client is sent `spare-space` with that row only when it differs
from the last one sent (`tty_at_spare_space`), checked after each redraw of the client
(a window or pane change, a resize and the status line moving all redraw it) and when a
pane's request changes; a new hello sends it again. `upgrade-server` carries the request.

## Backgrounds

Every tmux window has an ambience effect of its own, which at-terminal draws behind it
(ATT-43), so each window looks different and a glance says which one is on screen. The
effect is the window option `@ambience-effect`, the one place it lives; the name is
deliberately not `@<name>-window`, which `new-window -M` takes for an app's mark.

A terminal sends `effects`, the names of the effects it can draw, whenever it likes
(at-terminal sends it after each hello, as plain input). The server keeps the latest list
for the client until the client goes (`tty_keys_at`): a new list replaces it, a new hello
keeps it, and one that comes before the hello still counts once the terminal speaks. A
window with no effect is dealt one the first time it is shown to a client that has sent
its list, not when it is made: a restore as the server starts and a `new-window -d` from a
tool have no terminal to ask. The deal (`tty_at_deal`) picks an effect no other window on
the server has, else one of the least used, at random. A window keeps its effect: it is
never dealt again while it has one, and setting the option by hand changes it.

The server sends each client that speaks at-protocol `background` with its current
window's effect, an empty name for none, whenever that differs from the last one sent
(`tty_at_background_update`): checked after each redraw of the client, where spare space
is, so a window or session change sends it; when the option is set; when the list
arrives; and again after a new hello. `upgrade-server` carries the option with the
window's other options. The session set saves it in a field of its own beside the
window's marks and a restore or `reopen-window` sets it again (`new-window -o`), so a
restored window keeps its effect rather than being dealt another (`session-set.c`).

## Testing

`regress/win32-placed-images.sh` plays the terminal: it sends the inner client a hello
with the wrong version and reads the message, then one with `#{at_protocol_version}` and
reads the placements where sixel was. `regress/at-protocol.sh` does the same on macOS and
Linux, and checks the build speaks the version the portfile pins.
`regress/win32-spare-space.sh` plays the terminal too, with a pane asking for spare space
and reading the screen rows the client is told. `regress/win32-background.sh` sends a list
of effects and reads the backgrounds the client is told as windows are made and shown.

## Terminal features

A terminal that names itself `Rio` or `at-terminal` in its XTVERSION answer gets the
features Rio has (`tty-features.c`): curly and coloured underlines, the kitty keyboard
protocol, synchronized output, OSC 8 and OSC 7, cursor colour and style, and focus
reports.
