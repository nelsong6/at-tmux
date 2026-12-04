#!/bin/sh

# export-pane and split-window -M move a running pane to another server: its
# program keeps running there with the screen it had, takes the new pane's
# size and input, outlives the server it came from, and closes the pane when
# it exits; none of the old server's pane options come with it, and the pane
# left behind is dead and says where it went. A move that can't happen leaves
# the pane where it was, still running (AHT-165, TMUX-228). Needs conpty.dll
# beside the tmux under test, as upgrade-server does.

PATH=/bin:/usr/bin
TERM=screen

[ -z "$TEST_TMUX" ] && TEST_TMUX=$(readlink -f ../tmux)
. "$(dirname "$0")/win32-test.sh"
TMUX="$TEST_TMUX -L$TEST_SOCKET"
. "$(dirname "$0")/win32-wait.sh"
SRC="$TMUX"
DST="$TEST_TMUX -L$TEST_SOCKET-dst"
$SRC ordos end 2>/dev/null
$DST ordos end 2>/dev/null

OUT=$(mktemp -d)
# shellcheck disable=SC2064 # expanded now on purpose: the servers and paths are set above
trap "rm -rf $OUT; $SRC ordos end 2>/dev/null; $DST ordos end 2>/dev/null" 0 1 15
FAIL=0

fail() {
	echo "FAIL: $1"
	FAIL=1
}

dst_has() {
	$DST pane capture -t"$1" -p 2>/dev/null | tr -d '\r' | grep -q -- "$2"
}

dst_panes_are() {
	[ "$($DST pane list -tdst 2>/dev/null | wc -l)" -eq "$1" ]
}

$SRC session new -d -ssrc -x 100 -y 30 </dev/null || exit 1
$DST session new -d -sdst -x 120 -y 40 </dev/null || exit 1
wait_ready src || { fail "the first server's shell never drew a prompt"; exit 1; }
TMUX="$DST" wait_ready dst || { fail "the second server's shell never drew a prompt"; exit 1; }

$SRC option set -p -tsrc @carried yes
$SRC pane send-keys -tsrc "echo BEFORE_MOVE" Enter
wait_for src "^BEFORE_MOVE" || fail "the shell never ran the first command"
DST_PID=$($DST message show -p '#{pid}' | tr -d '\r')
PANE_PID=$($SRC message show -p -tsrc '#{pane_pid}' | tr -d '\r')

# A server that isn't there takes nothing, and the pane goes on as it was.
if $SRC pane export -p 999999 -tsrc "$(cygpath -m "$OUT/none")" 2>/dev/null; then
	fail "export-pane to a process that doesn't exist succeeded"
fi
$SRC pane send-keys -tsrc "echo STILL_HERE" Enter
wait_for src "^STILL_HERE" || fail "the pane stopped after a move that failed"

# A file that isn't a pane makes no pane.
echo nothing >"$OUT/junk"
if $DST pane split -d -tdst -M "$(cygpath -m "$OUT/junk")" 2>/dev/null; then
	fail "split-window -M took a file that isn't a pane"
fi
dst_panes_are 1 || fail "split-window -M left a pane after failing"

$SRC pane export -p "$DST_PID" -tsrc "$(cygpath -m "$OUT/pane")" ||
    fail "export-pane failed"
NEW=$($DST pane split -d -v -tdst -M "$(cygpath -m "$OUT/pane")" -P -F '#{pane_id}' |
    tr -d '\r')
[ -n "$NEW" ] || { fail "split-window -M made no pane"; exit 1; }

dst_has "$NEW" "^BEFORE_MOVE" || fail "the moved pane lost its screen"
[ "$($DST message show -p -t"$NEW" '#{pane_pid}' | tr -d '\r')" = "$PANE_PID" ] ||
    fail "the moved pane runs another process"
[ -z "$($DST option show -p -t"$NEW" -v @carried 2>/dev/null)" ] ||
    fail "the first server's pane options came with the pane"
[ "$($SRC message show -p -tsrc '#{pane_dead}' | tr -d '\r')" = 1 ] ||
    fail "the pane left behind isn't dead"
pane_has src "Moved to the tmux server with process $DST_PID" ||
    fail "the pane left behind doesn't say where it went"

$DST pane send-keys -t"$NEW" "echo AFTER_MOVE" Enter
wait_until dst_has "$NEW" "^AFTER_MOVE" || fail "the moved pane takes no input"

WIDTH=$($DST message show -p -t"$NEW" '#{pane_width}' | tr -d '\r')
# The test's PATH reaches the shell, and has no System32.
$DST pane send-keys -t"$NEW" '%SystemRoot%\System32\mode.com con' Enter
wait_until dst_has "$NEW" "Columns: *$WIDTH\$" ||
    fail "the moved program wasn't resized to its new pane ($WIDTH columns)"

$SRC ordos end
wait_gone
$DST pane send-keys -t"$NEW" "echo OUTLIVED" Enter
wait_until dst_has "$NEW" "^OUTLIVED" ||
    fail "the moved program stopped with the server it came from"

# Its job came with it but still tells the server it came from, so this server
# names the pane from its job each time it is asked; so does a new build this
# server is upgraded onto: the name follows the program both times.
named() {
	test "$($DST message show -p -t"$1" '#{pane_current_command}' | tr -d '\r')" = "$2"
}
dst_pid() {
	$DST message show -p '#{pid}' 2>/dev/null | tr -d '\r'
}
dst_pid_is_not() {
	_p=$(dst_pid)
	[ -n "$_p" ] && [ "$_p" != "$1" ]
}
SHELL_NAME=$($DST message show -p -t"$NEW" '#{pane_current_command}' | tr -d '\r')
PING="$(cygpath -w "$SYSTEMROOT")\System32\PING.EXE"
$DST pane send-keys -t"$NEW" "\"$PING\" -n 4 127.0.0.1" Enter
wait_until named "$NEW" PING || fail "the moved pane's program isn't named: $SHELL_NAME"
wait_until named "$NEW" "$SHELL_NAME" ||
    fail "the moved pane isn't named again once its program ends"
$DST upgrade-server "$(cygpath -w "$TEST_TMUX")" || fail "upgrade-server refused"
wait_until dst_pid_is_not "$DST_PID" || fail "the receiving server did not upgrade"
named "$NEW" "$SHELL_NAME" || fail "after the upgrade the moved pane is named $($DST message show -p -t"$NEW" '#{pane_current_command}')"
$DST pane send-keys -t"$NEW" "\"$PING\" -n 4 127.0.0.1" Enter
wait_until named "$NEW" PING || fail "after the upgrade the moved pane's program isn't named"
wait_until named "$NEW" "$SHELL_NAME" ||
    fail "after the upgrade the moved pane isn't named again once its program ends"

$DST pane send-keys -t"$NEW" "exit" Enter
wait_until dst_panes_are 1 || fail "the moved pane stayed after its program exited"

exit $FAIL
