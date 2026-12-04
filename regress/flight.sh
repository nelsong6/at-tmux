#!/bin/sh
# shellcheck disable=SC2329 # its functions are called by name, through wait_until, a trap or another such helper

# A server's flight record on Linux and macOS: a clean end leaves none, and a
# SIGKILL leaves a report that the next server writes.

PATH=/bin:/usr/bin
TERM=screen

[ -z "$TEST_TMUX" ] && TEST_TMUX=$(readlink -f ../tmux)
TMUX="$TEST_TMUX -v -Lflight-$$"
OUT=$(mktemp -d) || exit 1
# -v logs (ordos-server-<pid>.log) go to the folder fail() keeps.
cd "$OUT" || exit 1
ORDOS_FLIGHT_DIR=$OUT/flight
ORDOS_LOG=$OUT/tmux.log
export ORDOS_FLIGHT_DIR ORDOS_LOG
trap '$TMUX ordos end 2>/dev/null; rm -rf "$OUT"' 0 1 15

fail() {
	echo "FAIL: $1"
	ls -la "$OUT/flight" 2>/dev/null
	# What the servers left (their -v logs, records, tmux.log), kept past
	# the trap so a failure can be explained (TMUX-280: one wasn't).
	cp -r "$OUT" "${TMPDIR:-/tmp}/flight-failed-$$" 2>/dev/null &&
	    echo "kept in ${TMPDIR:-/tmp}/flight-failed-$$"
	exit 1
}
wait_for() {
	i=0
	while [ "$i" -lt 100 ]; do
		"$@" && return 0
		sleep 0.1
		i=$((i + 1))
	done
	return 1
}
no_records() { ! ls "$OUT"/flight/*.rec >/dev/null 2>&1; }
killed() { ! $TMUX session list >/dev/null 2>&1; }

$TMUX -f/dev/null session new -d || fail 'new-session'
pid=$($TMUX message show -p '#{pid}')
ls "$OUT"/flight/*"-$pid.rec" >/dev/null 2>&1 || fail 'a running server has no record'
$TMUX ordos end
wait_for no_records || fail 'a clean end left a record'
[ ! -d "$OUT/flight/ended" ] || fail 'a clean end was reported'

$TMUX -f/dev/null session new -d || fail 'new-session'
pid=$($TMUX message show -p '#{pid}')
$TMUX option set -g @flight-test 1
kill -9 "$pid"
wait_for killed || fail 'the server outlived its kill'
$TMUX -f/dev/null session new -d || fail 'new-session'
report=$OUT/flight/ended/tmux-$pid.log
[ -f "$report" ] || fail 'a killed server was not reported'
grep -q ' error server ended server=[0-9]* how=killed ' "$report" || fail 'the report says nothing of how it ended'
grep -q 'command option set' "$report" || fail 'the report has no recent events'

echo PASS
exit 0
