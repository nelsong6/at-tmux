#!/bin/sh
# shellcheck disable=SC2329 # its functions are called by name, through wait_until, a trap or another such helper

# display-palette (FZT-54) on Unix: win32-palette.sh's tests, with the client
# attached from a pane of a second server and palette-pick.sh in place of fzt.
# The rows a picker is given, and what its pick runs once the popup closes.

PATH=/bin:/usr/bin
TERM=screen

[ -z "$TEST_TMUX" ] && TEST_TMUX=$(readlink -f ../tmux)
TMUX="$TEST_TMUX -Ltest"
TMUX_OUTER="$TEST_TMUX -Ltest-outer"
. "$(dirname "$0")/win32-wait.sh"
$TMUX ordos end 2>/dev/null
$TMUX_OUTER ordos end 2>/dev/null
wait_gone

OUT=$(mktemp -d)
# shellcheck disable=SC2064 # expanded now on purpose: the servers and paths are set above
trap "$TMUX ordos end 2>/dev/null; $TMUX_OUTER ordos end 2>/dev/null; rm -rf $OUT" 0 1 15

PICK="$(cd "$(dirname "$0")" && pwd)/palette-pick.sh"

cat >"$OUT/test.conf" <<EOF
option set -g status off
# The rows below number windows from 0, not the at system's 1.
option set -g base-index 0
key bind -n F5 palette open -w 100% -h 100% /bin/sh "$PICK" "$OUT"
key bind -N 'Rename the window' n command prompt -I'#W' { tab rename -- '%%' }
key bind -n M-w menu open Split s { pane split } '' "#{?#{==:1,0},Never,}" x { ordos end } Last l { tab last }
option set -g @go-menu 'menu open -T go "#{session_name}" g "tab select -t first"'
option set -s command-alias[100] 'go-to=shell run -C "#{E:@go-menu}"'
option set -g @no-menu 'menu open -T none #{?#{==:1,0},"Never" n "ordos end",}'
option set -s command-alias[101] 'go-nowhere=shell run -C "#{E:@no-menu}"'
option set -s command-alias[102] 'clock-mode=message show clock'
EOF
$TMUX -f "$OUT/test.conf" session new -d -x100 -y30 -n first </dev/null || exit 1
$TMUX tab new -d -n second || exit 1

$TMUX_OUTER -f/dev/null session new -d -x100 -y30 "$TMUX session attach" </dev/null || exit 1
attached() {
	[ -n "$($TMUX client list 2>/dev/null)" ]
}
wait_until attached || { echo "client never attached"; exit 1; }
CLIENT=$($TMUX client list -F '#{client_name}')

# palette LINE ...: open the palette with the picker told LINE ... (name=value),
# and wait for the picker to exit.
picker_done() {
	[ -e "$OUT/done" ]
}
palette() {
	rm -f "$OUT/rows" "$OUT/done"
	printf '%s\n' "$@" >"$OUT/pick"
	$TMUX pane send-keys -K -c "$CLIENT" F5
	wait_until picker_done || { echo "picker never ran ($*)"; exit 1; }
}

window_count() {
	$TMUX tab list 2>/dev/null | wc -l
}
count_is() {
	[ "$(window_count)" -eq "$1" ]
}
window_name() {
	$TMUX message show -p '#{tab_name}' 2>/dev/null | tr -d '\r'
}
window_name_is() {
	[ "$(window_name)" = "$1" ]
}
row() {
	tr -d '\r' <"$OUT/rows" | grep -q -- "$1"
}

# A command with no arguments runs as picked.
palette 'pick=tab new'
wait_until count_is 3 || { echo "new-window did not run: $(window_count) windows"; exit 1; }
$TMUX tab kill
wait_until count_is 2 || exit 1
$TMUX tab select -t first

# The rows: a command with its description from the manual, an alias, a
# binding named by its note, a root binding's menu as a folder of the items it
# shows (Never is hidden by its format), and a chooser's sessions and windows.
fail_row() {
	echo "$1"
	tr -d '\r' <"$OUT/rows" | grep -- "$2"
	exit 1
}
row '^0	pane kill	Destroy the given pane\.		[0-9]*	pane kill window$' ||
    fail_row "no pane kill row" 'pane kill'
row '^0	splitp	alias for pane split		' || fail_row "no alias row" splitp
row '^0	Rename the window	command prompt.*	new-name (now first)	' ||
    fail_row "no prompted binding row" Rename
row '^0	M-w	' || fail_row "no root binding row" M-w
row '^1	Split		' || fail_row "no menu item row" Split
row '^1	Split			[0-9]*	$' || fail_row "a menu item has tags" Split
row '^1	Never	' && fail_row "a hidden menu item was offered" Never
row '^0	session choose	' || fail_row "no session choose row" 'session choose'
row '^2	1: second	1 panes	' || fail_row "no window under a session" second
# An alias that runs a menu through run-shell -C, as send-to-session does: its format
# is expanded and its menu is a folder (building it once crashed the server).
row '^0	go-to	alias for shell run' || fail_row "no run-shell -C alias row" go-to
row '^1	0		' || fail_row "no item in the run-shell -C menu" "^1	0"
row "^0	go-nowhere	alias for shell run.*		[0-9]*	shell run miscellaneous\$" ||
    fail_row "no row for a run-shell -C menu with nothing in it" go-nowhere
# An alias that takes a command's name replaces that command's row, as typing
# the name runs the alias.
{ [ "$(tr -d '\r' <"$OUT/rows" | grep -c '^0	clock-mode	')" = 1 ] &&
    row '^0	clock-mode	alias for message show clock	'; } ||
    fail_row "clock-mode is not one alias row" clock-mode

# Fixed alternatives are picked without typing an argument. Session picks
# affect both windows here, window picks only the current one, and neither
# changes another session.
status_session=$($TMUX message show -p -c "$CLIENT" '#{client_session}' | tr -d '\r')
$TMUX session new -d -s status-other </dev/null || exit 1
$TMUX session set-status -t status-other waiting || exit 1
statuses_are() {
	[ "$($TMUX tab list -t "$1" -F '#{?@claude,#{@claude},done}' |
	    tr -d '\r' | tr '\n' ' ')" = "$2 " ]
}
for state in working waiting 'done'; do
	palette "pick=$state" 'under=session set-status'
	row '^0	session set-status	[^	]*		[0-9]*	' ||
	    fail_row "set-session-status still asks for text" set-session-status
	row "^1	$state			[0-9]*	$" ||
	    fail_row "no $state choice" "$state"
	wait_until statuses_are "$status_session" "$state $state" ||
	    { echo "session choice $state did not set both windows"; exit 1; }
	statuses_are status-other waiting ||
	    { echo "session choice changed another session"; exit 1; }
done
for state in working waiting 'done'; do
	palette "pick=$state" 'under=tab set-status'
	row '^0	tab set-status	[^	]*		[0-9]*	' ||
	    fail_row "set-window-status still asks for text" set-window-status
	wait_until statuses_are "$status_session" "$state done" ||
	    { echo "window choice $state did not set only its window"; exit 1; }
	statuses_are status-other waiting ||
	    { echo "window choice changed another session"; exit 1; }
done
$TMUX session kill -t status-other || exit 1

. "$(dirname "$0")/status-bars.sh"

# A pick that asks for text runs its template with the text, quotes and
# non-ASCII intact.
palette 'pick=Rename the window' 'text=pal "q" é'
wait_until window_name_is 'pal "q" é' ||
    { echo "rename got: $(window_name)"; exit 1; }

# A command that takes one argument is typed in the picker.
palette 'pick=tab rename' 'text=two words'
wait_until window_name_is 'two words' ||
    { echo "rename-window got: $(window_name)"; exit 1; }

# A choice in a chooser's folder runs on the pressing client.
palette 'pick=1: second' 'under=session choose'
wait_until window_name_is second ||
    { echo "choose-tree pick went to: $(window_name)"; exit 1; }

# A menu item runs.
palette pick=Split under=M-w
wait_panes : 2 || { echo "the menu item did not run"; exit 1; }

$TMUX ordos end 2>/dev/null

echo "ALL PALETTE TESTS PASSED"
exit 0
