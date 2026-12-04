#!/bin/sh
# shellcheck disable=SC2329 # its functions are called by name, through wait_until, a trap or another such helper

# The at system's settings are built in (TMUX-210): a server reads no
# configuration file of its own, starts with them, returns to them on set -u,
# leaves what only the at server does (Win+`) to the at server, and lets a
# plain drag select over a program that asked only for clicks (TMUX-227) and a
# Ctrl+click reach a program that takes the mouse (ATC-241), and passes a program's links (ATC-154) and copies (OSC 52, TMUX-256) on to the
# terminal. The programs at keeps running start from home-sync's programs.conf
# (AHT-193).

PATH=/bin:/usr/bin
TERM=screen
. "$(dirname "$0")/win32-test.sh"
. "$(dirname "$0")/win32-wait.sh"
TMUX="$TEST_TMUX -L$TEST_SOCKET"
OUTER="$TEST_TMUX -L$TEST_SOCKET-outer"
HOMEDIR=$(mktemp -d)
# PowerShell finds its local app data under USERPROFILE: with USERPROFILE
# moved here and no AppData\Local in it, that comes back empty and it writes
# its module cache (Microsoft\) into the folder it runs from, the checkout
# (TMUX-265).
mkdir -p "$HOMEDIR/AppData/Local"
PROGRAMS="$TEST_TMUX -L$TEST_SOCKET-programs"
# shellcheck disable=SC2064 # expanded now on purpose: the servers and paths are set above
trap "$TMUX ordos end 2>/dev/null; $OUTER ordos end 2>/dev/null; $PROGRAMS ordos end 2>/dev/null; rm -rf $HOMEDIR" 0 1 15

fail() {
	echo "FAIL: $1"
	exit 1
}
value() { $TMUX option show -gv "$1" | tr -d '\r'; }
binding() {
	$TMUX key list -T "$1" "$2" 2>/dev/null | tr -d '\r' |
	    sed 's/^key bind *-T [^ ]* *[^ ]* *//'
}

# A ~/.tmux.conf is there, and is not read.
printf 'option set -g @from-file yes\noption set -g base-index 7\n' >"$HOMEDIR/.tmux.conf"
USERPROFILE=$(cygpath -w "$HOMEDIR") \
    $TMUX session new -d -s defaults </dev/null || fail "start"
[ -z "$($TMUX message show -p '#{config_files}' | tr -d '\r')" ] ||
    fail "a configuration file was loaded"
# shellcheck disable=SC2088 # names the file in a message: nothing to expand
[ -z "$(value @from-file)" ] || fail "~/.tmux.conf was read"
echo 'PASS: no configuration file is read'

[ "$(value base-index)" = 1 ] || fail "base-index is $(value base-index)"
[ "$(value prefix)" = None ] || fail "prefix is $(value prefix)"
[ "$(value mouse)" = on ] || fail "mouse is $(value mouse)"
[ -n "$(value @fzt-automate)" ] || fail "@fzt-automate missing"
binding root C-b | grep -q -- '--open tmux' || fail "Ctrl+B is not the at menu"
binding root M-Tab | grep -q -- '--open windows' ||
    fail "Alt+Tab does not open the windows folder"
binding root M-BTab | grep -q -- '--open windows' ||
    fail "Alt+Shift+Tab does not open the windows folder"
[ "$(binding prefix t)" = "tab new" ] || fail "prefix t is $(binding prefix t)"
echo 'PASS: the built-in settings are there'

# No default starts a program by a path (ordos.md 2.1): the world's tools are roles
# of its one file, started as "#{world_file}" <role>, never from an install folder the
# cutover retires; what is past the fence (codex, the shell) goes by its name. Read
# where tools are started: key bindings, @ options and command aliases
# (default-shell is the PC's own shell, a guest).
by_path=$({ $TMUX key list; $TMUX option show -g; $TMUX option show -gw; $TMUX option show -s; } \
    2>/dev/null | tr -d '\r' | grep -e '^key bind' -e '^@' -e '^command-alias' |
    grep -i -e 'program files' -e '/current/' \
    -e '[a-z]:/[^ ]*\.exe' -e '[a-z]:\\[^ ]*\.exe')
[ -z "$by_path" ] || fail "a default starts a program by a path: $by_path"
binding ctrl-t C-c | grep -q 'world_file}[^ ]* at-claude -pick-repo' ||
    fail "Ctrl+T Ctrl+C doesn't start at-claude from the world's file: $(binding ctrl-t C-c)"
$TMUX option show -s command-alias | tr -d '\r' | grep -q 'world_file}[^ ]* strip menu' ||
    fail "links doesn't run strip from the world's file"
[ "$(value @fzt-automate)" = fzt-automate ] ||
    fail "@fzt-automate is $(value @fzt-automate), not its role"
world_file=$($TMUX message show -p '#{world_file}' | tr -d '\r')
case "$world_file" in
*'\'*|'') fail "#{world_file} is '$world_file'" ;;
*/tmux.exe) ;;
*) fail "#{world_file} is '$world_file', not this server's own file" ;;
esac
echo 'PASS: every default starts a tool from the world'"'"'s own file'

$TMUX option set -g base-index 5 || fail "set base-index"
$TMUX option set -gu base-index || fail "unset base-index"
[ "$(value base-index)" = 1 ] || fail "set -u gave base-index $(value base-index)"
$TMUX toggle-bypass-label || fail "toggle-bypass-label"
[ -z "$(value pane-hidden-text)" ] || fail "the bypass label is still hidden"
$TMUX toggle-bypass-label || fail "toggle-bypass-label again"
$TMUX option show -g pane-hidden-text | grep -q 'bypass permissions on' ||
    fail "the bypass label is not hidden again"
echo 'PASS: set -u returns to the built-in settings'

# move-window alone is the at menu's command (its @move-window stands in for
# the menu here), and move-window given a source and destination is tmux's
# own, as a script runs it (TMUX-268: it ran the menu's run-shell with the
# script's arguments, "too many arguments").
$TMUX option set -g @move-window 'option set -g @moved-bare yes' || fail "set @move-window"
$TMUX move-window || fail "move-window alone"
[ "$(value @moved-bare)" = yes ] || fail "move-window alone ran no menu"
$TMUX option set -gu @moved-bare
$TMUX tab new -d -t defaults: -n tomove </dev/null || fail "new-window"
$TMUX session new -d -s other </dev/null || fail "new-session other"
$TMUX tab move -s defaults:tomove -t other: ||
    fail "move-window with a source and destination"
$TMUX tab list -t other -F '#{tab_name}' | tr -d '\r' | grep -qx tomove ||
    fail "move-window did not move the window"
[ -z "$(value @moved-bare)" ] || fail "move-window with arguments ran the menu"
$TMUX session kill -t other
$TMUX option set -gu @move-window
echo 'PASS: move-window moves with arguments and opens the menu without'

# toggle-agent-sounds holds sound play back and keeps bells from the terminal,
# the switch the looper turns too (GLC-49): a missing file is an error only
# while sounds play. The switch is the play-sound alias, and sound play reads
# it however the sound is asked for (typed SoundPlay: requests.rs).
$TMUX sound play -t defaults: /no-such-sound.wav 2>/dev/null &&
    fail "sound play played a missing file"
$TMUX toggle-agent-sounds || fail "toggle-agent-sounds"
$TMUX sound play -t defaults: /no-such-sound.wav ||
    fail "sound play was not held back while muted"
[ "$(value bell-action)" = none ] || fail "bell-action is $(value bell-action) while muted"
$TMUX toggle-agent-sounds || fail "toggle-agent-sounds again"
$TMUX sound play -t defaults: /no-such-sound.wav 2>/dev/null &&
    fail "sound play is still held back"
[ "$(value bell-action)" = any ] || fail "bell-action is $(value bell-action) after unmuting"
echo 'PASS: toggle-agent-sounds mutes and unmutes sounds and bells'

[ -z "$($TMUX key list -T global 2>/dev/null)" ] ||
    fail "a test server has the at server's global keys"
[ -z "$(value @session-set-dir)" ] ||
    fail "a test server writes the session set"
echo 'PASS: only the at server has its global key and session set'

# A plain drag selects text over a program that asked only for clicks (mode
# 1000, as tcell's MouseButtonEvents does), and reaches one that asked for
# drags (1002) (TMUX-227). Real mouse packets reach an attached client through
# an outer server's pane.
cat >"$HOMEDIR/mode.sh" <<'EOF'
printf '\033[?%sh\033[?1006hSELECT THIS LINE\n' "$1"
exec sleep 600
EOF
program() { echo "$(cygpath -d /usr/bin/bash) $(cygpath -m "$HOMEDIR/mode.sh") $1"; }
flag() { $TMUX message show -p -t drag "#{$1}" | tr -d '\r'; }
shown() { $TMUX pane capture -p -t drag | grep -q 'SELECT THIS LINE'; }
# drag: presses on the line's first column, drags to the sixth and releases.
drag() {
	sleep 0.4 # tmux's click timer, so this is no double click
	# shellcheck disable=SC2046 # send-keys -H takes each hex byte as its own argument
	$OUTER pane send-keys -H $(printf '\033[<0;1;%dM\033[<32;6;%dM\033[<0;6;%dm' "$row" "$row" "$row" | od -An -tx1)
}
$TMUX session new -d -s drag -x 81 -y 24 "$(program 1000)" </dev/null || fail "start drag"
printf "option set -g default-shell '%s'\noption set -g status off\n" "$COMSPEC" >"$HOMEDIR/outer.conf"
$OUTER -f "$HOMEDIR/outer.conf" session new -d -x 81 -y 24 </dev/null || fail "start outer"
# The client names its terminal as at-terminal's does.
$OUTER pane send-keys "set TMUX=" Enter "set TERM=xterm-256color" Enter "\"$(cygpath -w "$TEST_TMUX")\" -L$TEST_SOCKET session attach -t drag" Enter
attached() { [ "$($TMUX client list | wc -l)" = 1 ]; }
wait_until attached || fail "no client attached"
# The line's row on the client's screen, under the window bar.
row() { $OUTER pane capture -p | tr -d '\r' | grep -n 'SELECT THIS LINE' | cut -d: -f1; }
drawn() { [ -n "$(row)" ]; }
wait_until drawn || fail "the client never drew the line"
row=$(row)
standard() { [ "$(flag mouse_standard_flag)" = 1 ] && shown; }
wait_until standard || fail "the pane never asked for clicks"
[ "$(flag mouse_button_flag)" = 0 ] || fail "mode 1000 set the drag flag"
drag
copied() {
	$TMUX buffer show 2>/dev/null | grep -q '^SELEC' &&
	    [ "$(flag pane_in_mode)" = 0 ]
}
wait_until copied ||
    fail "a plain drag didn't select: buffer '$($TMUX buffer show 2>/dev/null)'"
echo 'PASS: a plain drag selects over a program that asked only for clicks'

$TMUX buffer delete
$TMUX pane respawn -k -t drag "$(program 1002)"
button() { [ "$(flag mouse_button_flag)" = 1 ] && shown; }
wait_until button || fail "the pane never asked for drags"
drag
sleep 1
[ "$(flag pane_in_mode)" = 0 ] || fail "a drag the program asked for started copy mode"
! $TMUX buffer show >/dev/null 2>&1 || fail "a drag the program asked for was copied"
echo 'PASS: a drag reaches a program that asked for drags'

# Ctrl+click goes to a program that takes the mouse, selecting its pane as a
# plain click does, so at-claude can open things on it as a link opens on
# Ctrl+click; on a pane whose program doesn't, it still swaps panes (ATC-241).
# The program's pane is on the left, a plain one on the right, made active.
$TMUX pane respawn -k -t drag "$(program 1000)"
wait_until standard || fail "the pane never asked for clicks"
$TMUX pane split -h -t drag "$(cygpath -d /usr/bin/bash) -c 'exec sleep 600'" ||
    fail "split drag"
panes() { $TMUX pane list -t drag -F '#{pane_id}#{?pane_active,*,}' | tr -d '\r' | tr '\n' ' '; }
left=$($TMUX message show -p -t drag.0 '#{pane_id}' | tr -d '\r')
right=$($TMUX message show -p -t drag.1 '#{pane_id}' | tr -d '\r')
split() { [ "$(panes)" = "$left $right* " ]; }
wait_until split || fail "the split is $(panes)"
# ctrl_click: presses and releases button 1 with Ctrl (16) at a column.
ctrl_click() {
	sleep 0.4 # tmux's click timer, so this is no double click
	# shellcheck disable=SC2046 # send-keys -H takes each hex byte as its own argument
	$OUTER pane send-keys -H $(printf '\033[<16;%d;%dM\033[<16;%d;%dm' "$1" "$row" "$1" "$row" | od -An -tx1)
}
ctrl_click 5
selected() { [ "$(panes)" = "$left* $right " ]; }
wait_until selected ||
    fail "a Ctrl+click on a program that takes the mouse left the panes $(panes), not $left* $right"
echo 'PASS: a Ctrl+click reaches a program that takes the mouse'
ctrl_click 60
swapped() { [ "$(panes)" = "$right $left* " ] || [ "$(panes)" = "$right* $left " ]; }
wait_until swapped ||
    fail "a Ctrl+click on a pane whose program doesn't take the mouse left the panes $(panes)"
echo "PASS: a Ctrl+click elsewhere still swaps panes"
$TMUX pane kill -t "$right"

# A program's links reach the terminal as OSC 8 hyperlinks, so at-terminal
# opens one on Ctrl+click and a plain click, one that only focuses a pane,
# opens nothing (ATC-154). The outer server's pane holds what the client drew,
# its links included.
features() { $TMUX message show -p '#{client_termfeatures}' | tr -d '\r'; }
features | grep -q hyperlinks ||
    fail "the client has no hyperlinks feature: $(features)"
cat >"$HOMEDIR/link.sh" <<'EOF'
printf '\033]8;;https://example.com/at-link\033\\LINK TEXT\033]8;;\033\\\n'
exec sleep 600
EOF
$TMUX pane respawn -k -t drag \
    "$(cygpath -d /usr/bin/bash) $(cygpath -m "$HOMEDIR/link.sh")"
linked() {
	$OUTER pane capture -ep | tr -d '\r' |
	    grep -q 'https://example.com/at-link.*LINK TEXT'
}
wait_until linked ||
    fail "the link never reached the terminal: $($OUTER pane capture -ep | grep 'LINK TEXT' | od -c | head -5)"
echo "PASS: a program's link reaches the terminal as a hyperlink"

# A program's copy (OSC 52, as at-claude writes it) reaches the terminal's
# clipboard: this server passes it to the client, whose terminal is the outer
# server's pane, and the outer server, this build too, passes it on, keeping it
# as its paste buffer (TMUX-256: nelsonlaptop's at-claude windows are clients
# inside a pane of nelsonpc's at). Each server it passes keeps a paste buffer.
[ "$($TMUX option show -sv set-clipboard | tr -d '\r')" = on ] ||
    fail "set-clipboard is $($TMUX option show -sv set-clipboard)"
features | grep -q clipboard ||
    fail "the client has no clipboard feature: $(features)"
COPY=AT-CLIPBOARD-COPY
cat >"$HOMEDIR/copy.sh" <<EOF
printf '\033]52;c;$(printf %s "$COPY" | base64)\007COPIED\n'
exec sleep 600
EOF
$TMUX pane respawn -k -t drag \
    "$(cygpath -d /usr/bin/bash) $(cygpath -m "$HOMEDIR/copy.sh")"
copied_to() { "$@" buffer show 2>/dev/null | tr -d '\r' | grep -q "^$COPY\$"; }
# shellcheck disable=SC2086 # $OUTER is a tmux command with its flags, split on purpose
wait_until copied_to $OUTER ||
    fail "the copy never reached the terminal: buffer '$($OUTER buffer show 2>/dev/null)'"
# shellcheck disable=SC2086 # $TMUX is a tmux command with its flags, split on purpose
copied_to $TMUX || fail "the server kept no paste buffer of the copy"
echo "PASS: a program's copy reaches the terminal's clipboard through both servers"

# home-sync's programs.conf gives every server the system-session alias, and
# its starts are the at server's alone, run as it starts (AHT-193).
mkdir "$HOMEDIR/at-home"
cat >"$HOMEDIR/at-home/programs.conf" <<EOF
option set -s command-alias[112] 'system-session=message show from-programs-conf'
option set -g @at-programs-start "shell run -b 'echo started >$(cygpath -m "$HOMEDIR")/started'"
EOF
ORDOS_PROGRAMS_CONF='' LOCALAPPDATA=$(cygpath -w "$HOMEDIR") $PROGRAMS session new -d -s programs </dev/null ||
    fail "start with programs.conf"
$PROGRAMS option show -s command-alias | grep -q 'system-session=message show from-programs-conf' ||
    fail "programs.conf's system-session is missing"
[ -n "$($PROGRAMS option show -gv @at-programs-start)" ] ||
    fail "programs.conf's starts are missing"
$PROGRAMS shell run 'echo ran' >/dev/null || fail "the server stopped answering"
[ ! -e "$HOMEDIR/started" ] || fail "a test server ran the at server's starts"
# What the at server runs as it starts starts them.
$PROGRAMS shell run -C '#{@at-programs-start}' || fail "run the starts"
started() { [ -e "$HOMEDIR/started" ]; }
wait_until started || fail "@at-programs-start started nothing"
$PROGRAMS ordos end
echo "PASS: every server reads programs.conf, and only the at server starts its programs"

echo 'ALL AT DEFAULTS TESTS PASSED'
exit 0
