#!/bin/sh

# #{pane_current_command} is answered from names a thread of their own keeps,
# never by walking a pane's processes on the server's thread past the first time
# (TMUX-266: across 48 panes that walk held the thread, and every key, for
# 135 ms). The name still follows the program: a pane's shell, then a program
# the shell starts, then the shell again once it ends, each within a second.

PATH=/bin:/usr/bin
TERM=screen

[ -z "$TEST_TMUX" ] && TEST_TMUX=$(readlink -f ../tmux)
. "$(dirname "$0")/win32-test.sh"
TMUX="$TEST_TMUX -L$TEST_SOCKET"
. "$(dirname "$0")/win32-wait.sh"
$TMUX ordos end 2>/dev/null
wait_gone

CFG=$(mktemp)
printf "option set -g default-shell '%s'\n" "$COMSPEC" >"$CFG"
# shellcheck disable=SC2064 # expanded now on purpose: the servers and paths are set above
trap "$TMUX ordos end 2>/dev/null; rm -f $CFG" 0 1 15

fail() {
	echo "FAIL: $1"
	$TMUX pane list -a -F '#{pane_id} #{pane_current_command}' 2>&1
	$TMUX message list 2>&1 | tail -10
	exit 1
}

name() {
	$TMUX message show -p -t main:one '#{pane_current_command}'
}

# named TARGET NAME: TARGET's program is NAME now (wait_until runs it again
# each try; an argument it is given is read once).
# shellcheck disable=SC2329 # called by name, through wait_until, a trap or another such helper
named() {
	test "$($TMUX message show -p -t "$1" '#{pane_current_command}')" = "$2"
}

SYS=$(cygpath -w "$SYSTEMROOT")
PING="$SYS\System32\PING.EXE"

$TMUX -f"$(cygpath -m "$CFG")" session new -d -s main -n one || fail "start server"

# The first answer is the shell's, named on the server's thread.
wait_until named main:one cmd || fail "shell not named: $(name)"

# A program the shell starts is named by the thread, while something asks.
# It runs four seconds, long enough to be seen and short enough to end alone.
$TMUX pane send-keys -t main:one "\"$PING\" -n 5 127.0.0.1" Enter ||
    fail "start ping"
wait_until named main:one PING || fail "program not named: $(name)"

# Its end, four seconds on, is seen the same way.
wait_until named main:one cmd || fail "shell not named again: $(name)"

# A second pane has a name of its own.
$TMUX pane split -d -t main:one "$PING" -n 300 127.0.0.1 || fail "split"
wait_until named main:one.1 PING ||
    fail "second pane not named"
test "$(name)" = cmd || fail "first pane took the second's name: $(name)"

exit 0
