#!/bin/sh

# {caller} names the pane a command was run from, not the current window, so a
# program in a background window can set its own window's options; play-sound
# refuses a file it can't read, and records a sound held back with -s
# (TMUX-168).

PATH=/bin:/usr/bin
TERM=screen

[ -z "$TEST_TMUX" ] && TEST_TMUX=$(readlink -f ../tmux)
. "$(dirname "$0")/win32-test.sh"
TMUX="$TEST_TMUX -L$TEST_SOCKET"
. "$(dirname "$0")/win32-wait.sh"
$TMUX ordos end 2>/dev/null
wait_gone

FNULL="-fNUL"
# shellcheck disable=SC2064 # expanded now on purpose: the servers and paths are set above
trap "$TMUX ordos end 2>/dev/null" 0 1 15

fail() {
	echo "FAIL: $1"
	$TMUX tab list -a -F '#{session_name}:#{tab_index} #{tab_name}' 2>&1
	exit 1
}

opt() {
	$TMUX option show -wqv -t "$1" "$2" 2>/dev/null | tr -d '\r'
}

# shellcheck disable=SC2329 # called by name, through wait_until, a trap or another such helper
opt_is() {
	[ "$(opt "$1" "$2")" = "$3" ]
}

WTMUX=$(cygpath -w "$(readlink -f "$TEST_TMUX")")

$TMUX $FNULL session new -d -s p -n front </dev/null || fail "start server"
$TMUX option set -g remain-on-exit on || fail "remain-on-exit"

# A program in a background window sets an option on its own window.
$TMUX tab new -d -t p: -n back "$WTMUX" option set -w -t '{caller}' @hook yes ||
    fail "new-window"
wait_until opt_is p:back @hook yes ||
    fail "{caller}: the background window has no @hook"
[ -z "$(opt p:front @hook)" ] || fail "{caller}: the current window got @hook"

# Without a target the same command still means the current window.
$TMUX tab new -d -t p: -n back2 "$WTMUX" option set -w @plain yes ||
    fail "new-window back2"
wait_until opt_is p:front @plain yes ||
    fail "no target: the current window has no @plain"

# A shell from before the world was ordos (carried over by upgrade-server) has
# neither ORDOS nor ORDOS_PANE, but it and what it starts are in its pane's
# job: the command line, given no -L, finds its world by asking the worlds, and
# {caller} is the pane whose job holds it (ATP-4). The pane's shell runs the
# line, emptying both first.
$TMUX tab new -d -t p: -n carried "set ORDOS=& set ORDOS_PANE=& \"$WTMUX\" option set -w -t {caller} @carried yes" ||
    fail "new-window carried"
wait_until opt_is p:carried @carried yes ||
    fail "a shell with neither variable: its window has no @carried"
[ -z "$(opt p:front @carried)" ] ||
    fail "a shell with neither variable: the current window got @carried"

# Outside any pane there is no caller.
# shellcheck disable=SC2086 # $TMUX is a tmux command with its flags, split on purpose
out=$(env -u ORDOS -u ORDOS_PANE $TMUX option set -w -t '{caller}' @x 1 2>&1) &&
    fail "{caller} from outside a pane succeeded"
echo "$out" | grep -q 'caller' || fail "{caller}: wrong error: $out"

# play-sound fails on a file it can't read.
out=$($TMUX sound play 'C:\no\such\file.wav' 2>&1) &&
    fail "play-sound of a missing file succeeded"
echo "$out" | grep -q "can't read" || fail "play-sound: wrong error: $out"

# -s plays nothing and records why in tmux's log, as a format for the target; a
# sound held back is not a failure, so its line is info, not error (TMUX-169).
$TMUX option set -w -t p:front @hold 'landing x #1' || fail "set @hold"
$TMUX sound play -t p:front -s 'held: #{@hold}' 'C:/no/such/file.wav' ||
    fail "play-sound -s failed"
tr -d '\r' <"$ORDOS_LOG" |
    grep -q ' info sound not played path=C:/no/such/file.wav window=@[0-9]* window_name=front why="held: landing x #1" ' ||
    fail "play-sound -s: no record in: $(cat "$ORDOS_LOG")"
grep -q ' error sound not played' "$ORDOS_LOG" &&
    fail "play-sound -s: recorded as an error: $(cat "$ORDOS_LOG")"

exit 0
