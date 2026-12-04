#!/bin/sh
# shellcheck disable=SC2329 # its functions are called by name, through wait_until, a trap or another such helper

# A key the terminal sends in the kitty keyboard protocol's short form,
# ESC [ key u with the modifier left out, is read as that key (TMUX-30:
# Windows Terminal sends Esc as ESC [ 27 u once tmux asks for the protocol,
# and tmux read it as M-[ and then typed 27u into the pane). The numeric
# keypad comes as numbers in Unicode's private use area (ESC [ 57414 u is
# keypad Enter), read as the keypad's keys; one tmux has no key for (F13,
# 57376) is dropped. Before TMUX-177 each was typed into the pane as a
# private use character. The client runs in a pane of a second server, which stands in for Windows Terminal: keys
# sent to that pane reach the client as its terminal's input.

PATH=/bin:/usr/bin
TERM=screen

[ -z "$TEST_TMUX" ] && TEST_TMUX=$(readlink -f ../tmux)
. "$(dirname "$0")/win32-test.sh"
TMUX="$TEST_TMUX -L$TEST_SOCKET"
OUTER="$TEST_TMUX -L$TEST_SOCKET-outer"
. "$(dirname "$0")/win32-wait.sh"
$TMUX ordos end 2>/dev/null
$OUTER ordos end 2>/dev/null
wait_gone

OUT=$(mktemp -d)
# shellcheck disable=SC2064 # expanded now on purpose: the servers and paths are set above
trap "$OUTER ordos end 2>/dev/null; $TMUX ordos end 2>/dev/null; rm -rf $OUT" 0 1 15
FAIL=0

fail() {
	echo "FAIL: $1"
	FAIL=1
}

CFG="$OUT/csi-u.conf"
cat >"$CFG" <<EOF
option set -g default-shell "$(cygpath -m "$POWERSHELL_EXE")"
option set -g status off
option set -s extended-keys on
option set -s terminal-features[90] 'xterm-256color:extkeys'
key bind -n Escape option set -g @got Escape
key bind -n M-[ option set -g @got M-[
key bind -n C-a option set -g @got C-a
key bind -n M-Escape option set -g @got M-Escape
key bind -n KPEnter option set -g @got KPEnter
key bind -n KP5 option set -g @got KP5
key bind -n KP. option set -g @got KP.
key bind -n Up option set -g @got Up
key bind -n PageDown option set -g @got PageDown
key bind -n = option set -g @got =
EOF

$TMUX -f "$CFG" session new -d -x40 -y10 "Start-Sleep 60" </dev/null || exit 1
$OUTER -f "$CFG" session new -d -x40 -y10 -e TERM=xterm-256color \
    "& '$(cygpath -ma "$TEST_TMUX")' -L$TEST_SOCKET session attach" </dev/null || exit 1

attached() {
	[ -n "$($TMUX client list 2>/dev/null)" ]
}
wait_until attached || { echo "client never attached"; $OUTER pane capture -p; exit 1; }

got_is() {
	[ "$($TMUX option show -gv @got 2>/dev/null)" = "$1" ]
}

# check NAME KEY HEX...: the bytes, as the client's terminal input, are KEY.
check() {
	_name=$1 _want=$2
	shift 2
	$TMUX option set -g @got none
	$OUTER pane send-keys -H "$@"
	if wait_until got_is "$_want"; then
		echo "PASS: $_name"
	else
		fail "$_name read as $($TMUX option show -gv @got)"
	fi
}

check "ESC [ 27 u is Escape" Escape 1b 5b 32 37 75
check "ESC [ 97 ; 5 u is still C-a" C-a 1b 5b 39 37 3b 35 75
check "ESC [ 27 ; 3 u is still M-Escape" M-Escape 1b 5b 32 37 3b 33 75
check "ESC [ 57414 u is KPEnter" KPEnter 1b 5b 35 37 34 31 34 75
check "ESC [ 57404 u is KP5" KP5 1b 5b 35 37 34 30 34 75
check "ESC [ 57409 u is KP." KP. 1b 5b 35 37 34 30 39 75
check "ESC [ 57419 u (keypad Up, Num Lock off) is Up" Up \
    1b 5b 35 37 34 31 39 75
check "ESC [ 57422 u (keypad PageDown) is PageDown" PageDown \
    1b 5b 35 37 34 32 32 75
check "ESC [ 57415 u (keypad =) is =" = 1b 5b 35 37 34 31 35 75

# In a shell's pane, keypad Enter runs the typed line as Enter does and F13
# adds nothing to it. A private use character would leave the line reading
# kp-ran and something more; the \n tmux sent for keypad Enter before
# TMUX-177 opened a continuation line in PowerShell instead of running it.
$TMUX key unbind -n KPEnter
$TMUX tab new -n shell
wait_ready shell || { echo "FAIL: shell never drew a prompt"; exit 1; }
$OUTER pane send-keys -l "echo kp-ran"
$OUTER pane send-keys -H 1b 5b 35 37 33 37 36 75
$OUTER pane send-keys -H 1b 5b 35 37 34 31 34 75
if wait_for shell '^kp-ran$'; then
	echo "PASS: keypad Enter runs the line, F13 is dropped"
else
	fail "keypad Enter in a shell pane"
	$TMUX pane capture -t shell -p
fi

exit $FAIL
