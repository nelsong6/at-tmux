#!/bin/sh
# shellcheck disable=SC2329 # its functions are called by name, through wait_until, a trap or another such helper

# The key trace names the step a key stopped at: pressed and never read,
# taken by a menu, or stuck going into a pane whose console stopped reading
# (TMUX-131). A press is recorded with key-trace -p, as the keyboard hook would.
# The client runs in a pane of a second server; keys sent there reach it as
# keys from a terminal.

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

CFG="$OUT/trace.conf"
cat >"$CFG" <<EOF
option set -g default-shell "$(cygpath -m "$POWERSHELL_EXE")"
option set -g status off
EOF

$TMUX -f "$CFG" session new -d -x80 -y24 </dev/null || exit 1
$OUTER -f "$CFG" session new -d -x80 -y24 "& '$(cygpath -ma "$TEST_TMUX")' -L$TEST_SOCKET session attach" \
    </dev/null || exit 1
attached() {
	[ -n "$($TMUX client list 2>/dev/null)" ]
}
wait_until attached || { echo "client never attached"; exit 1; }

trace_has() {
	$TMUX flight keys 2>/dev/null | grep -q "$1"
}
message_has() {
	$TMUX message list 2>/dev/null | grep -q "$1"
}

# Pressed, read, and sent to the pane.
$TMUX flight keys -p || exit 1
$OUTER pane send-keys a
sent_to_pane() { trace_has 'went to pane %0'; }
wait_until sent_to_pane || { echo "key not traced to its pane"; $TMUX flight keys; exit 1; }

# The pane's shell echoes it, which answers it (TMUX-252).
answered() { trace_has 'went to pane %0, answered +'; }
wait_until answered || { echo "pane's echo not traced"; $TMUX flight keys; exit 1; }

# A key answered more than 25 ms after it went down is told, with its steps. The
# press is recorded early, as a key held up before reaching tmux would be.
$TMUX flight keys -p
sleep 0.3
$OUTER pane send-keys c
slow() { message_has 'a key took [0-9]* ms to be answered by pane %0'; }
wait_until slow || { echo "slow key not told"; $TMUX flight keys; $TMUX message list; exit 1; }
message_has 'seen +[0-9]* ms, read +[0-9]* ms, pane +[0-9]* ms' ||
    { echo "slow key's steps not told"; $TMUX message list; exit 1; }

# Pressed and never read: told once two have gone unanswered, then cleared.
$TMUX flight keys -p
$TMUX flight keys -p
never_read() { message_has 'are not reaching tmux'; }
wait_until never_read || { echo "unread keys not reported"; $TMUX flight keys; exit 1; }
trace_has 'never read' || { echo "unread key not in the trace"; $TMUX flight keys; exit 1; }
$OUTER pane send-keys b
reach_again() { message_has 'keys reach tmux again'; }
wait_until reach_again || { echo "recovery not reported"; exit 1; }

# A key a menu takes is shown stopping there.
$TMUX menu open -x0 -y0 one 1 'message show picked' &
menu_open() { $OUTER pane capture -p 2>/dev/null | grep -q one; }
wait_until menu_open || { echo "menu never drew"; exit 1; }
$TMUX flight keys -p
$OUTER pane send-keys z
to_menu() { trace_has 'went to a menu or popup'; }
wait_until to_menu || { echo "key taken by the menu not traced"; $TMUX flight keys; exit 1; }
$OUTER pane send-keys Escape

# A pane whose console has stopped reading: more input than the pipe holds
# leaves the write blocked, and that pane is named.
PS="$(cygpath -u "$POWERSHELL_EXE")"
CONSOLE=$("$PS" -NoProfile -Command "Get-CimInstance Win32_Process -Filter \"ParentProcessId=$(tr -d '\r' <<EOF
$($TMUX message show -p '#{pid}')
EOF
)\" | Where-Object Name -match 'OpenConsole|conhost' | Select-Object -First 1 -ExpandProperty ProcessId" | tr -d '\r')
[ -n "$CONSOLE" ] || { echo "no console process found for the pane"; exit 1; }
SUSPEND="$(dirname "$0")/win32-suspend.ps1"
"$PS" -NoProfile -ExecutionPolicy Bypass -File "$(cygpath -w "$SUSPEND")" -Id "$CONSOLE" -Suspend
i=0
while [ $i -lt 40 ]; do
	$TMUX pane send-keys -l "0123456789012345678901234567890123456789012345678901234567890123456789012345678901234567890123456789012345678901234567890123456789012345678901234567890123456789012345678901234567890123456789012345678901234567890123456789012345678901234567890123456789012345678901234567890123456789"
	i=$((i + 1))
done
$TMUX flight keys -p
$OUTER pane send-keys c
stuck() { message_has 'keys are stuck going into pane %0'; }
wait_until stuck
RESULT=$?
"$PS" -NoProfile -ExecutionPolicy Bypass -File "$(cygpath -w "$SUSPEND")" -Id "$CONSOLE"
[ $RESULT -eq 0 ] || { echo "blocked console not reported"; $TMUX message list | tail -5; exit 1; }
moving() { message_has 'keys reach pane %0 again'; }
wait_until moving || { echo "blocked console recovery not reported"; exit 1; }

exit 0
