#!/bin/sh
# shellcheck disable=SC2329 # its functions are called by name, through wait_until, a trap or another such helper

# Two clients attached to one server can each be named. Every Windows console
# reports the tty CON, so before TMUX-119 both clients were called CON and a
# command naming one reached whichever attached first. Each client runs in its
# own pane of a second server, so each has a console of its own.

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
EXE=$(cygpath -ma "$TEST_TMUX")

fail() {
	echo "FAIL: $1"
	FAIL=1
}

pass() {
	[ "$FAIL" -eq 0 ] && echo "PASS $1"
}

# The status line's job records each run, per client: with status-interval 0
# it runs again only when that client's status is refreshed.
cat >"$OUT/inner.conf" <<EOF
option set -g default-shell '$COMSPEC'
option set -g status on
option set -g status-interval 0
option set -g status-right '#(echo run>>$(cygpath -m "$OUT")/run-#{client_pid})'
EOF
cat >"$OUT/outer.conf" <<EOF
option set -g default-shell '$COMSPEC'
option set -g status off
EOF

$TMUX -f "$OUT/inner.conf" session new -d -s one -x 80 -y 24 </dev/null || exit 1
$TMUX session new -d -s two </dev/null || exit 1
$OUTER -f "$OUT/outer.conf" session new -d -s out -x 80 -y 24 \
    "\"$EXE\" -L$TEST_SOCKET session attach -t one" </dev/null || exit 1

clients_are() {
	[ "$($TMUX client list 2>/dev/null | wc -l)" -eq "$1" ]
}
wait_until clients_are 1 || { echo "first client never attached"; exit 1; }
FIRST=$($TMUX client list -F '#{client_pid}' | tr -d '\r')

# Attached second, so a name both shared would reach the first, not this one.
$OUTER tab new -d -t out "\"$EXE\" -L$TEST_SOCKET session attach -t one" </dev/null || exit 1
wait_until clients_are 2 || { echo "second client never attached"; exit 1; }
SECOND=$($TMUX client list -F '#{client_pid}' | tr -d '\r' | grep -v "^$FIRST$")
[ -n "$FIRST" ] && [ -n "$SECOND" ] && [ "$FIRST" != "$SECOND" ] ||
    { echo "clients not told apart: $FIRST, $SECOND"; exit 1; }
NAME1=client-$FIRST
NAME2=client-$SECOND

# --- Test 1: each client has a name of its own, from its process ---
[ "$($TMUX client list -F '#{client_pid} #{client_name}' | tr -d '\r' | sort)" = \
    "$(printf '%s\n%s\n' "$FIRST $NAME1" "$SECOND $NAME2" | sort)" ] ||
    fail "names: $($TMUX client list -F '#{client_pid} #{client_name}')"
[ "$($TMUX client list -F '#{client_tty}' | tr -d '\r' | sort -u)" = CON ] ||
    fail "client_tty changed: $($TMUX client list -F '#{client_tty}')"
pass "1: each client's name is its own"

# --- Test 2: a command naming a client reaches that client ---
for pair in "$NAME1 $FIRST" "$NAME2 $SECOND"; do
	# shellcheck disable=SC2086 # splits the pair into its two fields
	set -- $pair
	GOT=$($TMUX message show -c "$1" -p '#{client_pid}' | tr -d '\r')
	[ "$GOT" = "$2" ] || fail "display-message -c $1 reached $GOT"
done
pass "2: a name reaches its client"

# --- Test 3: refreshing one client's status runs only its job ---
runs() {
	if [ -f "$OUT/run-$1" ]; then
		wc -l <"$OUT/run-$1" | tr -d ' '
	else
		echo 0
	fi
}
ran() {
	[ "$(runs "$1")" -gt "$2" ]
}
wait_until ran "$FIRST" 0 || fail "first client's job never ran"
wait_until ran "$SECOND" 0 || fail "second client's job never ran"

RUNS1=$(runs "$FIRST")
RUNS2=$(runs "$SECOND")
$TMUX client refresh -S -t "$NAME2"
wait_until ran "$SECOND" "$RUNS2" || fail "refresh of the second client ran nothing"
RUNS2=$(runs "$SECOND")
$TMUX client refresh -S -t "$NAME1"
wait_until ran "$FIRST" "$RUNS1" || fail "refresh of the first client ran nothing"
[ "$(runs "$SECOND")" = "$RUNS2" ] || fail "refreshing the first ran the second's job"
pass "3: a refresh reaches the client named and no other"

# --- Test 4: switch-client -c moves the client named ---
$TMUX client switch -c "$NAME2" -t two
session_of() {
	$TMUX client list -F '#{client_pid} #{client_session}' | tr -d '\r' |
	    sed -n "s/^$1 //p"
}
second_moved() {
	[ "$(session_of "$SECOND")" = two ]
}
wait_until second_moved || fail "second client stayed in $(session_of "$SECOND")"
[ "$(session_of "$FIRST")" = one ] || fail "first client moved to $(session_of "$FIRST")"
pass "4: switch-client moves the client named"

# --- Test 5: a choice in choose-client acts on the client chosen ---
# Its Enter runs detach-client on the row's client.
$TMUX client choose -t two -f "#{==:#{client_pid},$SECOND}"
in_mode() {
	[ "$($TMUX message show -t two -p '#{pane_in_mode}' | tr -d '\r')" = 1 ]
}
wait_until in_mode || fail "choose-client never opened"
$TMUX pane send-keys -t two Enter
wait_until clients_are 1 || fail "choose-client detached nobody"
[ "$($TMUX client list -F '#{client_pid}' | tr -d '\r')" = "$FIRST" ] ||
    fail "choose-client detached the other client"
pass "5: choose-client detaches the client chosen"

# --- Test 6: choose-client is rebuilt beside a client not yet named ---
# A client is named when it identifies itself. choose-client sorts every
# client by name each time the status line of a client showing it is drawn,
# and one connected but not yet identified ended the server (TMUX-233).
PS="$(cygpath -u "$SYSTEMROOT")/System32/WindowsPowerShell/v1.0/powershell.exe"
HELPER=$(cygpath -w "$(dirname "$0")/win32-unidentified-client.ps1")
LABEL=$($TMUX message show -p '#{socket_path}' | tr -d '\r')
$TMUX client choose -t one
in_mode_one() {
	[ "$($TMUX message show -t one -p '#{pane_in_mode}' | tr -d '\r')" = 1 ]
}
wait_until in_mode_one || fail "choose-client never opened in one"
"$PS" -NoProfile -ExecutionPolicy Bypass -File "$HELPER" -Label "$LABEL" \
    -Ready "$(cygpath -w "$OUT/ready")" -Release "$(cygpath -w "$OUT/release")" &
HELD=$!
ready() {
	[ -s "$OUT/ready" ]
}
wait_until ready || fail "the unidentified client never connected"
# The server accepts connections in order, so this client is accepted after
# the one that never identifies, and draws the status line it shows.
$TMUX client refresh -S -t "$NAME1"
GOT=$($TMUX message show -p ok 2>&1 | tr -d '\r')
[ "$GOT" = ok ] || fail "server ended rebuilding choose-client: '$GOT'"
touch "$OUT/release"
wait $HELD
pass "6: choose-client is rebuilt beside a client not yet named"

$OUTER ordos end 2>/dev/null
$TMUX ordos end 2>/dev/null

[ "$FAIL" -eq 0 ] || exit 1
echo "ALL CLIENT NAME TESTS PASSED"
exit 0
