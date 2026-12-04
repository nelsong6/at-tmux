#!/bin/sh
# shellcheck disable=SC2329 # its functions are called by name, through wait_until, a trap or another such helper

# copy-window-name-to-clipboard and copy-session-name-to-clipboard put the
# name in a new paste buffer and send it to the client's terminal clipboard
# (OSC 52). The client runs in a pane of a second server with set-clipboard
# on, which stands in for Windows Terminal: the clipboard it receives becomes
# its own paste buffer.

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

CFG="$OUT/copy.conf"
cat >"$CFG" <<EOF
option set -g default-shell "$(cygpath -m "$POWERSHELL_EXE")"
option set -g status off
option set -g set-clipboard on
EOF

FAIL=0
fail() {
	echo "FAIL: $1"
	FAIL=1
}

$TMUX -f "$CFG" session new -d -s 'work session' -n 'build window' -x40 -y10 \
    </dev/null || exit 1
$TMUX tab new -d -t 'work session' -n 'other window' || exit 1

# The client is -c, the window or session -t.
for c in window:tab session:session; do
	n=${c#*:} c=${c%:*}
	$TMUX command list $n copy-name | grep -q \
	    "^$n copy-name (copy-$c-name-to-clipboard) \[-c target-client\] \[-t target-$c\]" || \
	    fail "$n copy-name usage: $($TMUX command list $n copy-name)"
done

# No client yet: nothing to copy to.
$TMUX tab copy-name -t 'work session:build window' \
    2>/dev/null && fail "copied with no client attached"
[ -z "$($TMUX buffer list 2>/dev/null)" ] || \
    fail "a failed copy left a paste buffer"

$OUTER -f "$CFG" session new -d -x40 -y10 "& '$(cygpath -ma "$TEST_TMUX")' -L$TEST_SOCKET session attach" \
    </dev/null || exit 1
attached() {
	[ -n "$($TMUX client list 2>/dev/null)" ]
}
wait_until attached || { echo "client never attached"; $OUTER pane capture -p; exit 1; }

# The newest buffer of a server.
top() {
	$1 buffer show 2>/dev/null
}
outer_has() {
	[ "$(top "$OUTER")" = "$EXPECTED" ]
}

# A window that isn't current, named by -t.
EXPECTED='other window'
$TMUX tab copy-name -t 'work session:other window' || \
    fail "copy-window-name-to-clipboard failed"
[ "$(top "$TMUX")" = "$EXPECTED" ] || \
    fail "paste buffer is '$(top "$TMUX")', not '$EXPECTED'"
wait_until outer_has || fail "terminal clipboard got '$(top "$OUTER")', not '$EXPECTED'"

# With no -t, the client's current window.
EXPECTED='build window'
$TMUX tab copy-name || \
    fail "copy-window-name-to-clipboard (current) failed"
wait_until outer_has || fail "terminal clipboard got '$(top "$OUTER")', not '$EXPECTED'"

EXPECTED='work session'
$TMUX session copy-name || \
    fail "copy-session-name-to-clipboard failed"
[ "$(top "$TMUX")" = "$EXPECTED" ] || \
    fail "paste buffer is '$(top "$TMUX")', not '$EXPECTED'"
wait_until outer_has || fail "terminal clipboard got '$(top "$OUTER")', not '$EXPECTED'"

# A window with no name copies nothing and says so.
$TMUX tab rename -t 'work session:other window' '' || exit 1
COUNT=$($TMUX buffer list | wc -l)
ERR=$($TMUX tab copy-name -t 'work session:2' 2>&1) && \
    fail "copied an empty name"
echo "$ERR" | grep -q "no name to copy" || fail "empty name error was '$ERR'"
[ "$($TMUX buffer list | wc -l)" = "$COUNT" ] || \
    fail "an empty name made a paste buffer"

$OUTER ordos end 2>/dev/null
$TMUX ordos end 2>/dev/null

[ $FAIL = 0 ] || exit 1
echo "ALL COPY NAME TESTS PASSED"
exit 0
