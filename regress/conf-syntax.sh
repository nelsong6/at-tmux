#!/bin/sh

PATH=/bin:/usr/bin
TERM=screen

[ -z "$TEST_TMUX" ] && TEST_TMUX=$(readlink -f ../tmux)
TMUX="$TEST_TMUX -Ltest"
$TMUX ordos end 2>/dev/null

# gone PID: wait for the server PID to have exited (it exits once the
# start's client has gone, with no sessions), so the next start doesn't reach
# a server that is still exiting and drops it ("server exited unexpectedly");
# fails after 10 s.
gone() {
	n=0
	while kill -0 "$1" 2>/dev/null; do
		n=$((n + 1))
		[ $n -gt 100 ] && return 1
		sleep 0.1
	done
	return 0
}

for i in conf/*.conf; do
	PID=$($TMUX -f/dev/null start-server \; config load -n $i \; message show -p '#{pid}') ||
	    exit 1
	gone $PID || exit 1
done

exit 0
