#!/bin/sh

# A background run-shell started by a command-line client, a config file or a
# hook has nobody watching for it: its output and failed exit go to the message
# log (the failure to tmux's log too), never into whichever pane is current,
# even with a client attached (TMUX-101). One started by a key press is shown in
# that client's pane, and one with -t in its pane, as before. The client runs in
# a pseudo-console and keys reach it with send-keys -K.

PATH=/bin:/usr/bin
TERM=screen

[ -z "$TEST_TMUX" ] && TEST_TMUX=$(readlink -f ../tmux)
. "$(dirname "$0")/win32-test.sh"
TMUX="$TEST_TMUX -L$TEST_SOCKET"
. "$(dirname "$0")/win32-wait.sh"
$TMUX ordos end 2>/dev/null
wait_gone

OUT=$(mktemp -d)
# shellcheck disable=SC2064 # expanded now on purpose: the servers and paths are set above
trap "$TMUX ordos end 2>/dev/null; rm -rf $OUT" 0 1 15
ORDOS_LOG=$(cygpath -w "$OUT/tmux.log")
export ORDOS_LOG
fail() { echo "FAIL: $*"; exit 1; }

PS="$(cygpath -m "$POWERSHELL_EXE")"

cat >"$OUT/test.conf" <<EOF
option set -g default-shell '$COMSPEC'
option set -g status off
key bind -n F5 shell run -b "echo tmux101-pressed& exit 5"
shell run -b "echo tmux101-config& exit 6"
EOF
$TMUX -f "$(cygpath -m "$OUT/test.conf")" session new -d -x100 -y30 -s w -n home \
    </dev/null || fail "start server"
LOG="$OUT/tmux.log"

"$PS" -NoProfile -ExecutionPolicy Bypass \
    -File "$(cygpath -w "$(dirname "$0")/win32-pty.ps1")" \
    -Command "\"$(cygpath -wa "$TEST_TMUX")\" -L$TEST_SOCKET session attach" \
    -Cols 100 -Rows 30 -ResizeFile "$(cygpath -w "$OUT/resize")" &
attached() {
	[ -n "$($TMUX client list 2>/dev/null)" ]
}
wait_until attached || fail "client never attached"
CLIENT=$($TMUX client list -F '#{client_name}' | tr -d '\r')
$TMUX pane split -d -t w:home || fail "split"

messages() {
	$TMUX message list 2>/dev/null | tr -d '\r'
}
logged() {
	messages | grep -q -- "$1"
}
in_mode() {
	$TMUX pane list -a -F '#{pane_in_mode}' | tr -d '\r' | grep -q 1
}

# The config's job, started before any client attached.
wait_until logged "returned 6" || fail "config job's exit not in the message log"
logged "'echo tmux101-config& exit 6': tmux101-config" || fail "config job's output not in the message log"

# A command-line client's job, with a client attached: the case that put the
# alerts listener's exit into a pane.
$TMUX shell run -b "echo tmux101-cli& exit 3" || fail "run-shell -b"
wait_until logged "returned 3" || fail "command-line job's exit not in the message log"
logged "'echo tmux101-cli& exit 3': tmux101-cli" || fail "command-line job's output not in the message log"
grep -q "returned 3" "$LOG" || fail "command-line job's exit not in tmux's log"
grep -v ' background command failed ' "$LOG" | grep -q tmux101-cli && fail "output line in tmux's log"
in_mode && fail "a background job's output took over a pane"

# One that succeeds quietly leaves nothing.
$TMUX shell run -b "exit 0" || fail "run-shell -b quiet"
$TMUX shell run "exit 0" || fail "run-shell quiet"
logged "'exit 0'" && fail "a quiet job was logged"

# A key press: the pressing client's pane, not the log.
$TMUX pane send-keys -K -c "$CLIENT" F5 || fail "press F5"
wait_until in_mode || fail "pressed job not shown in the client's pane"
active=$($TMUX message show -p -t w:home '#{pane_id}' | tr -d '\r')
[ "$($TMUX message show -p -t "$active" '#{pane_in_mode}' | tr -d '\r')" = 1 ] || fail "pressed job shown in another pane"
$TMUX pane capture -M -p -t "$active" | grep -q "tmux101-pressed" || fail "pressed job's output missing"
logged "returned 5" && fail "pressed job's exit went to the message log"
$TMUX pane send-keys -t "$active" -X cancel 2>/dev/null || $TMUX pane copy-mode -q -t "$active"

# -t: that pane, even when it is not the current one.
other=$($TMUX pane list -t w:home -F '#{pane_id} #{pane_active}' | tr -d '\r' | awk '$2 == 0 { print $1 }')
$TMUX shell run -b -t "$other" "echo tmux101-target& exit 4" || fail "run-shell -b -t"
target_in_mode() {
	[ "$($TMUX message show -p -t "$other" '#{pane_in_mode}' | tr -d '\r')" = 1 ]
}
wait_until target_in_mode || fail "-t job not shown in its pane"
$TMUX pane capture -M -p -t "$other" | grep -q "returned 4" || fail "-t job's exit missing from its pane"
logged "returned 4" && fail "-t job's exit went to the message log"

echo "PASS: background run-shell output reaches the message log, a pressed key's client pane, or its -t pane"
