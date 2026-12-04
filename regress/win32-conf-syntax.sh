#!/bin/sh

# Parse the upstream fixtures without executing their commands or plugins.
PATH=/bin:/usr/bin
TERM=screen

[ -z "$TEST_TMUX" ] && TEST_TMUX=$(readlink -f ../tmux)
. "$(dirname "$0")/win32-test.sh"
. "$(dirname "$0")/win32-wait.sh"
TMUX="timeout --foreground --kill-after=1 $WAIT_TIMEOUT $TEST_TMUX -L$TEST_SOCKET"
trap "$TMUX ordos end 2>/dev/null" 0 1 15

# A timed-out ls is a failure, not evidence that the server has exited.
server_gone() {
	$TMUX session list >/dev/null 2>&1
	RC=$?
	[ $RC -eq 1 ] && return 0
	[ $RC -eq 0 ] && return 1
	echo "FAIL: $BASENAME (ls exited $RC)"
	exit 1
}

# The start is held only to the runner's TEST_TIMEOUT, as every test's is:
# WAIT_TIMEOUT is for a parse that hangs, and a server start on a busy runner
# can take longer (TMUX-263: one ran past it with four tests running beside).
$TEST_TMUX -L$TEST_SOCKET -fNUL start-server \; option set -s exit-empty off </dev/null ||
    { echo "FAIL: the server didn't start"; exit 1; }

COUNT=0
for i in regress/conf/*.conf; do
	BASENAME=$(basename "$i")
	echo "Parsing $BASENAME"
	ERR=$($TMUX config load -n "$(cygpath -ma "$i")" </dev/null 2>&1)
	RC=$?
	if [ $RC -ne 0 ]; then
		echo "FAIL: $BASENAME (parse exited $RC: $ERR)"
		exit 1
	fi
	COUNT=$((COUNT + 1))
done

$TMUX ordos end 2>/dev/null
wait_gone || { echo "FAIL: server did not exit"; exit 1; }

echo "ALL $COUNT CONFIG SYNTAX TESTS PASSED"
