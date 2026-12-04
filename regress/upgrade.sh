#!/bin/sh
# shellcheck disable=SC2329 # its functions are called by name, through wait_until, a trap or another such helper

# upgrade-server on Linux: a running server hands everything to another
# process of a build and nothing in it restarts. The server under test is
# attached to by a real client, which runs in a pane of a second server.
# Upgrades go to the same build: what matters is the handover.

PATH=/bin:/usr/bin
TERM=screen

[ -z "$TEST_TMUX" ] && TEST_TMUX=$(readlink -f ../tmux)
TMUX="$TEST_TMUX -Lupgtest"
. "$(dirname "$0")/win32-wait.sh"
OUTER="$TEST_TMUX -Lupgouter"
$TMUX ordos end 2>/dev/null
$OUTER ordos end 2>/dev/null
wait_gone

CFG=$(mktemp)
printf "option set -g default-shell /bin/sh\noption set -g base-index 0\n" >"$CFG"
OUT=$(mktemp)
# shellcheck disable=SC2064 # expanded now on purpose: the servers and paths are set above
trap "rm -f $CFG $OUT $OUT.keys; $TMUX ordos end 2>/dev/null; $OUTER ordos end 2>/dev/null" 0 1 15
FAIL=0
EXE=$(readlink -f "$TEST_TMUX")
export PS1='$ '

fail() {
	echo "FAIL: $1"
	FAIL=1
}

server_pid() {
	$TMUX message show -p '#{pid}' 2>/dev/null
}

pane_pids() {
	$TMUX pane list -a -F '#{pane_id}=#{pane_pid}'
}

upgrade_status() {
	$TMUX message show -p '#{server_upgrade}' 2>/dev/null
}

pid_changed_from() {
	_p=$(server_pid)
	[ -n "$_p" ] && [ "$_p" != "$1" ]
}

outer_has() {
	$OUTER pane capture -tout -p 2>/dev/null | grep -q -- "$1"
}

client_count_is() {
	[ "$($TMUX client list 2>/dev/null | wc -l)" -eq "$1" ]
}

status_starts() {
	upgrade_status | grep -q "^$1"
}

$TMUX -f "$CFG" session new -d -sup -x 100 -y 30 < /dev/null || exit 1
wait_ready up || { fail "shell never drew a prompt"; exit 1; }
$TMUX pane split -tup < /dev/null
$TMUX tab new -tup -n second < /dev/null
$TMUX tab select -tup:0
wait_panes up:0 2
wait_ready up:0.1
$TMUX pane send-keys -tup:0.0 "echo BEFORE_MARK" Enter
wait_for up:0.0 "^BEFORE_MARK"
$TMUX option set -g @upgrade-test kept
$TMUX key bind -T root F12 message show -p f12-bound
$TMUX key bind -T upgrade-custom C-MouseDrag1Pane message show -p custom-drag
$TMUX option set -g prefix F2
$TMUX key list >"$OUT".keys
$TMUX buffer set -b upbuf "buffer kept"
# As a server upgraded by an affected build carries it in its state.
$TMUX environment set -g TMUX_UPGRADE 1,2
# A variable removed from the global environment, and one added to it.
$TMUX environment set -g -u LOGNAME
$TMUX environment set -g UPG_ADDED kept

# A real client, attached from a pane of the outer server.
$OUTER -f "$CFG" session new -d -sout -x 100 -y 32 < /dev/null || exit 1
$OUTER option set -g status off
wait_until outer_has '\$' || { fail "outer shell never drew a prompt"; exit 1; }
$OUTER pane send-keys -tout "unset TMUX; $EXE -Lupgtest session attach -tup" Enter
wait_until client_count_is 1 || { fail "client never attached"; exit 1; }
wait_until outer_has BEFORE_MARK || fail "client never drew the pane"

COLOURS0=$($TMUX message show -tup:0.0 -p '#{pane_fg} #{pane_bg}')

PID0=$(server_pid)
pane_pids >"$OUT"
PANES0=$(cat "$OUT")

# --- Test 1: upgrade keeps processes, screens, state and the client ---
$TMUX upgrade-server "$EXE" || fail "upgrade-server refused"
wait_until pid_changed_from "$PID0" || fail "server did not change: $(upgrade_status)"
PID1=$(server_pid)
[ "$(pane_pids)" = "$PANES0" ] || fail "pane processes changed: $(pane_pids)"
pane_has up:0.0 "^BEFORE_MARK" || fail "pane screen lost"
[ "$($TMUX option show -gv @upgrade-test)" = kept ] || fail "option lost"
[ "$($TMUX buffer show -b upbuf)" = "buffer kept" ] || fail "buffer lost"
$TMUX key list -T root F12 | grep -q f12-bound || fail "key binding lost"
[ "$($TMUX option show -gv prefix)" = F2 ] || fail "key option changed"
$TMUX key list | diff -u "$OUT".keys - || fail "named key bindings changed"
[ "$($TMUX tab list -tup | wc -l)" -eq 2 ] || fail "window lost"
[ "$($TMUX message show -tup:1 -p '#{tab_name}')" = second ] ||
	fail "window name lost"
client_count_is 1 || fail "client lost"
# A pane's default colours are worked out again, not left as zeroes (black
# on black), once the new server has settled.
sleep 2.5
[ "$($TMUX message show -tup:0.0 -p '#{pane_fg} #{pane_bg}')" = "$COLOURS0" ] ||
	fail "pane colours changed: $($TMUX message show -tup:0.0 -p '#{pane_fg} #{pane_bg}'), were $COLOURS0"
echo "PASS 1: upgrade keeps panes, screens, options, buffers, keys, client and pane colours"

# --- Test 1b: the environment is the one before, less TMUX_UPGRADE ---
$TMUX environment show -g TMUX_UPGRADE >/dev/null 2>&1 &&
	fail "TMUX_UPGRADE in the global environment"
$TMUX environment show -g LOGNAME >/dev/null 2>&1 &&
	fail "a removed variable came back"
[ "$($TMUX environment show -g UPG_ADDED)" = UPG_ADDED=kept ] ||
	fail "an added variable lost"
$TMUX tab new -tup -n envcheck < /dev/null
wait_ready up:envcheck
# shellcheck disable=SC2016 # expanded by the shell in the pane
$TMUX pane send-keys -tup:envcheck \
    'echo UPG_${TMUX_UPGRADE:-UNSET} USER_${LOGNAME:-UNSET}' Enter
wait_for up:envcheck "^UPG_UNSET USER_UNSET" ||
	fail "a new pane inherits TMUX_UPGRADE or a removed variable"
$TMUX tab kill -tup:envcheck
echo "PASS 1b: the global environment and a new pane's are as before the upgrade"

# --- Test 2: the panes and the client work after the upgrade ---
$TMUX pane send-keys -tup:0.0 "echo AFTER_MARK" Enter
wait_for up:0.0 "^AFTER_MARK" || fail "pane input or output broken"
wait_until outer_has AFTER_MARK || fail "client not drawn after upgrade"
# The client types into the active pane, the split.
$OUTER pane send-keys -tout "echo TYPED_MARK" Enter
wait_for up:0.1 "^TYPED_MARK" || fail "client keys not reaching pane"
echo "PASS 2: panes and client work after upgrade"

# --- Test 3: a pane scrolled back in copy mode doesn't hold it, and stays there ---
# shellcheck disable=SC2016 # expanded by the shell in the pane
$TMUX pane send-keys -tup:0.0 'for i in $(seq 1 100); do echo LINE$i; done' Enter
wait_for up:0.0 "^LINE100" || fail "no history to scroll"
$TMUX pane copy-mode -u -tup:0.0
$TMUX pane send-keys -tup:0.0 -X begin-selection
$TMUX pane send-keys -tup:0.0 -X cursor-up
SCROLLED=$($TMUX message show -p -tup:0.0 '#{scroll_position} #{copy_cursor_x} #{copy_cursor_y} #{selection_present}')
[ "${SCROLLED%% *}" -gt 0 ] || fail "copy mode didn't scroll: $SCROLLED"
$TMUX upgrade-server "$EXE"
wait_until pid_changed_from "$PID1" || fail "copy mode held the upgrade: $(upgrade_status)"
PID2=$(server_pid)
[ "$(pane_pids)" = "$PANES0" ] || fail "pane processes changed on second upgrade"
[ "$($TMUX message show -p -tup:0.0 '#{pane_mode}')" = copy-mode ] || fail "copy mode wasn't carried"
[ "$($TMUX message show -p -tup:0.0 '#{scroll_position} #{copy_cursor_x} #{copy_cursor_y} #{selection_present}')" = "$SCROLLED" ] ||
	fail "the place in copy mode changed"
$TMUX pane send-keys -tup:0.0 -X cancel
echo "PASS 3: copy mode doesn't hold an upgrade and keeps its place"

# --- Test 3b: a mode that can't be carried waits, and goes once it closes ---
$TMUX session choose -tup:0.0
$TMUX upgrade-server "$EXE"
wait_until status_starts "waiting: pane" || fail "did not wait: $(upgrade_status)"
[ "$(server_pid)" = "$PID2" ] || fail "upgraded during tree mode"
$TMUX pane send-keys -tup:0.0 q
wait_until pid_changed_from "$PID2" || fail "did not upgrade after tree mode"
PID2=$(server_pid)
echo "PASS 3b: waits for a mode it can't carry"

# --- Test 4: a build that can't take over leaves the server as it was ---
$TMUX upgrade-server /usr/bin/false
wait_until status_starts "failed" || fail "no failure reported: $(upgrade_status)"
[ "$(server_pid)" = "$PID2" ] || fail "server changed after a failed upgrade"
$TMUX pane send-keys -tup:0.0 "echo ROLLBACK_MARK" Enter
wait_for up:0.0 "^ROLLBACK_MARK" || fail "pane broken after a failed upgrade"
wait_until outer_has ROLLBACK_MARK || fail "client broken after a failed upgrade"
echo "PASS 4: failed upgrade carries on"

# --- Test 5: a missing build is refused at once ---
$TMUX upgrade-server /no/such/tmux 2>"$OUT" && fail "missing build accepted"
grep -q "no such file" "$OUT" || fail "missing build: $(cat "$OUT")"
echo "PASS 5: missing build refused"

# --- Test 6: a pane still writing, on the client's screen, is handed over ---
# Its output not yet drawn is put back to be parsed; it was lost, and the pane's
# read offset left past the end of its input crashed the server.
$TMUX tab new -tup: -n busy 'yes busy-pane-output'
PID6=$(server_pid)
for i in 1 2 3 4 5; do
	$TMUX upgrade-server "$EXE"
	wait_until pid_changed_from "$PID6" || { fail "upgrade $i with a busy pane didn't finish"; break; }
	PID6=$(server_pid)
done
[ -n "$(server_pid)" ] || fail "the server went during an upgrade with a busy pane"
$TMUX tab list -tup: -F '#{tab_name}' | grep -q '^busy$' ||
	fail "the busy pane didn't survive the upgrades"
$TMUX tab kill -tup:busy
echo "PASS 6: a pane still writing is handed over"

$TMUX ordos end 2>/dev/null
$OUTER ordos end 2>/dev/null

if [ $FAIL -eq 0 ]; then
	echo ""
	echo "ALL UPGRADE TESTS PASSED"
	exit 0
else
	echo ""
	echo "SOME UPGRADE TESTS FAILED"
	exit 1
fi
