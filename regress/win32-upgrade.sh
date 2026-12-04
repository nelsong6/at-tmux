#!/bin/sh
# shellcheck disable=SC2329 # its functions are called by name, through wait_until, a trap or another such helper

# upgrade-server: a running server hands everything to another process of a
# build and nothing in it restarts. The server under test is attached to by a
# real client, which runs in a pane of a second server so its console is a
# real one. Upgrades go to the same build: what matters is the handover.

PATH=/bin:/usr/bin
TERM=screen

[ -z "$TEST_TMUX" ] && TEST_TMUX=$(readlink -f ../tmux)
. "$(dirname "$0")/win32-test.sh"
TMUX="$TEST_TMUX -L$TEST_SOCKET"
. "$(dirname "$0")/win32-wait.sh"
OUTER="$TEST_TMUX -L$TEST_SOCKET-outer"
$TMUX ordos end 2>/dev/null
$OUTER ordos end 2>/dev/null
wait_gone

CFG=$(mktemp)
printf "option set -g default-shell '%s'\noption set -g focus-events on\n" "$COMSPEC" >"$CFG"
OUT=$(mktemp)
BG_BEFORE=$(mktemp)
BG_AFTER=$(mktemp)
LOWDIR=$(mktemp -d)
# shellcheck disable=SC2064 # expanded now on purpose: the servers and paths are set above
trap "rm -f $CFG $OUT $BG_BEFORE $BG_AFTER; rm -rf $LOWDIR; $TMUX ordos end 2>/dev/null; $OUTER ordos end 2>/dev/null" 0 1 15
FAIL=0
EXE=$(cygpath -w "$TEST_TMUX")

fail() {
	echo "FAIL: $1"
	FAIL=1
}

server_pid() {
	$TMUX message show -p '#{pid}' 2>/dev/null | tr -d '\r'
}

pane_pids() {
	$TMUX pane list -a -F '#{pane_id}=#{pane_pid}' | tr -d '\r'
}

upgrade_status() {
	$TMUX message show -p '#{server_upgrade}' 2>/dev/null | tr -d '\r'
}

pid_changed_from() {
	_p=$(server_pid)
	[ -n "$_p" ] && [ "$_p" != "$1" ]
}

outer_has() {
	$OUTER pane capture -tout -p 2>/dev/null | tr -d '\r' | grep -q -- "$1"
}

client_unfocused() {
	! $TMUX client list -F '#{client_flags}' | grep -q focused
}

client_focused() {
	$TMUX client list -F '#{client_flags}' | grep -q focused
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
$TMUX tab select -tup:1
wait_panes up:1 2
wait_ready up:1.1
$TMUX pane send-keys -tup:1.0 "echo BEFORE_MARK" Enter
wait_for up:1.0 "^BEFORE_MARK"
$TMUX option set -g @upgrade-test kept
$TMUX key bind -T root F12 message show -p f12-bound
# A binding made before an alias took its command's old name (clock-mode) is
# carried as the command, printed by its noun and verb, not the alias.
$TMUX key bind -T root F11 pane clock -t up:1.0
$TMUX option set -s 'command-alias[100]' 'clock-mode=shell run -C "message show -p alias"'
$TMUX buffer set -b upbuf "buffer kept"
# Sessions in an order other than the one they were made in.
$TMUX session new -d -sup2 < /dev/null
$TMUX session new -d -sup3 < /dev/null
$TMUX session reorder -s up3 front
# As a server upgraded by an affected build carries it in its state.
$TMUX environment set -g TMUX_UPGRADE 1,2
# A variable removed from the global environment, and one added to it.
$TMUX environment set -g -u USERNAME
$TMUX environment set -g UPG_ADDED kept

# A real client, attached from a pane of the outer server.
$OUTER -f "$CFG" session new -d -sout -x 100 -y 32 < /dev/null || exit 1
$OUTER option set -g status off
wait_until outer_has '>' || { fail "outer shell never drew a prompt"; exit 1; }
$OUTER pane send-keys -tout "set TMUX=" Enter \
    "\"$EXE\" -L$TEST_SOCKET session attach -tup" Enter
wait_until client_count_is 1 || { fail "client never attached"; exit 1; }
wait_until outer_has BEFORE_MARK || fail "client never drew the pane"
CLIENT_PID=$($TMUX client list -F '#{client_pid}' | tr -d '\r')

# The client's pane asks for focus reports, as Claude Code and spotify_player
# do, and the client's terminal has lost focus: taking the client over must
# not report a change before the pane's pipe is back, and keeps the client
# unfocused.
# shellcheck disable=SC2016 # expanded by the shell in the pane
$TMUX pane send-keys -tup:1.1 'prompt FOCUS$E[?1004h$G' Enter
wait_for up:1.1 "^FOCUS" || fail "focus prompt never drawn"
$OUTER pane send-keys -tout -H 1b 5b 4f
wait_until client_unfocused || fail "client never lost focus"

PID0=$(server_pid)
pane_pids >"$OUT"
PANES0=$(cat "$OUT")

# A coloured text row with an erased tail, and an entirely erased coloured
# row. Those backgrounds live beyond cellused and must survive the handover.
# The window's shell started with the test, and a loaded runner can take
# longer than wait_for's 10 s to start it and draw (TMUX-283: 32 s once). So
# the shell itself says when it has run the prompt: it signals a channel the
# test waits on, which only the runner's own limit bounds; then the screen is
# read once it has settled on that prompt.
# shellcheck disable=SC2016 # expanded by the shell in the pane
$TMUX pane send-keys -tup:second \
    'prompt $E[H$E[2J$E[48;2;41;41;41m$E[2KCOLORED$E[3;1H$E[48;2;18;35;52m$E[2K$E[4;1H$E[0m$G' Enter \
    'set TMUX=' Enter \
    "\"$EXE\" -L$TEST_SOCKET channel signal coloured" Enter
$TMUX channel wait coloured || fail "the window's shell never ran its prompt"
wait_for up:second '^COLORED' || fail "coloured screen never drew"
wait_ready up:second || fail "coloured prompt never settled"
$TMUX pane capture -tup:second -peN >"$BG_BEFORE"

# --- Test 1: upgrade keeps processes, screens, state and the client ---
$TMUX upgrade-server "$EXE" || fail "upgrade-server refused"
wait_until pid_changed_from "$PID0" || fail "server did not change: $(upgrade_status)"
PID1=$(server_pid)
[ "$(pane_pids)" = "$PANES0" ] || fail "pane processes changed: $(pane_pids)"
pane_has up:1.0 "^BEFORE_MARK" || fail "pane screen lost"
$TMUX pane capture -tup:second -peN >"$BG_AFTER"
cmp -s "$BG_BEFORE" "$BG_AFTER" || fail "coloured erased cells lost during upgrade"
[ "$($TMUX option show -gv @upgrade-test | tr -d '\r')" = kept ] || fail "option lost"
[ "$($TMUX buffer show -b upbuf | tr -d '\r')" = "buffer kept" ] || fail "buffer lost"
$TMUX key list -T root F12 | grep -q f12-bound || fail "key binding lost"
$TMUX key list -T root F11 | grep -q "pane clock -t up:1.0" ||
    fail "a binding an alias shadows was lost"
[ "$($TMUX tab list -tup | wc -l)" -eq 2 ] || fail "window lost"
[ "$($TMUX message show -tup:2 -p '#{tab_name}' | tr -d '\r')" = second ] ||
	fail "window name lost"
client_count_is 1 || fail "client lost"
[ "$($TMUX message show -c "client-$CLIENT_PID" -p '#{client_pid}' | tr -d '\r')" = "$CLIENT_PID" ] ||
	fail "client name lost: $($TMUX client list -F '#{client_name}')"
[ "$($TMUX message show -p '#{S:#{session_name} }' | tr -d '\r')" = "up3 up up2 " ] ||
	fail "sessions row order lost"

# A client at Low (an agent) reaches the new server through the low pipe it
# made, the old server having closed its own, and is still refused what it may
# not run (win32-low-trust.sh). Its TEMP is a folder labelled Low.
LOWTEMP=$(cygpath -w "$LOWDIR")
MSYS2_ARG_CONV_EXCL='*' "$(cygpath -u "$SYSTEMROOT")/System32/icacls.exe" \
    "$LOWTEMP" /setintegritylevel Low >/dev/null || fail "labelling a folder Low"
low() {
	TEMP=$LOWTEMP TMP=$LOWTEMP MSYS2_ARG_CONV_EXCL='*' \
	    "$(cygpath -u "$POWERSHELL_EXE")" -NoProfile -ExecutionPolicy Bypass \
	    -File "$(cygpath -w "$(dirname "$0")/win32-low.ps1")" -Exe "$EXE" \
	    -Arguments "-L$TEST_SOCKET $1"
}
[ "$(low 'display-message -p "#{pid}"' | tr -d '\r')" = "$PID1" ] ||
	fail "a client at Low didn't reach the new server"
low 'shell run "echo hi"' >/dev/null && fail "at Low, run-shell ran after the upgrade"

$TMUX session new -d -sup4 < /dev/null
[ "$($TMUX message show -p '#{S:#{session_name} }' | tr -d '\r')" = "up3 up up2 up4 " ] ||
	fail "a session made after the upgrade is not last"
$TMUX session kill -t =up4
client_unfocused || fail "the upgrade changed the client's focus"
$OUTER pane send-keys -tout -H 1b 5b 49
wait_until client_focused || fail "focus-in lost after the upgrade"
echo "PASS 1: upgrade keeps panes, screens, options, buffers, keys, session order and client, its name too, with focus reports on"

# --- Test 1b: the environment is the one before, less TMUX_UPGRADE ---
$TMUX environment show -g TMUX_UPGRADE >/dev/null 2>&1 &&
	fail "TMUX_UPGRADE in the global environment"
$TMUX environment show -g USERNAME >/dev/null 2>&1 &&
	fail "a removed variable came back"
[ "$($TMUX environment show -g UPG_ADDED | tr -d '\r')" = UPG_ADDED=kept ] ||
	fail "an added variable lost"
$TMUX tab new -tup -n envcheck < /dev/null
wait_ready up:envcheck
$TMUX pane send-keys -tup:envcheck \
    "if defined TMUX_UPGRADE (echo UPG_SET) else (echo UPG_UNSET)" Enter
wait_for up:envcheck "^UPG_UNSET" || fail "a new pane inherits TMUX_UPGRADE"
$TMUX pane send-keys -tup:envcheck \
    "if defined USERNAME (echo USER_SET) else (echo USER_UNSET)" Enter
wait_for up:envcheck "^USER_UNSET" || fail "a new pane has a removed variable"
$TMUX tab kill -tup:envcheck
echo "PASS 1b: the global environment and a new pane's are as before the upgrade"

# --- Test 2: the panes and the client work after the upgrade ---
$TMUX pane send-keys -tup:1.0 "echo AFTER_MARK" Enter
wait_for up:1.0 "^AFTER_MARK" || fail "pane input or output broken"
wait_until outer_has AFTER_MARK || fail "client not drawn after upgrade"
# The client types into the active pane, the split.
$OUTER pane send-keys -tout "echo TYPED_MARK" Enter
wait_for up:1.1 "^TYPED_MARK" || fail "client keys not reaching pane"
echo "PASS 2: panes and client work after upgrade"

# --- Test 3: a pane scrolled back in copy mode doesn't hold it, and stays there ---
$TMUX pane send-keys -tup:1.0 "for /L %i in (1,1,100) do @echo LINE%i" Enter
wait_for up:1.0 "^LINE100" || fail "no history to scroll"
$TMUX pane copy-mode -u -tup:1.0
$TMUX pane send-keys -tup:1.0 -X begin-selection
$TMUX pane send-keys -tup:1.0 -X cursor-up
SCROLLED=$($TMUX message show -p -tup:1.0 '#{scroll_position} #{copy_cursor_x} #{copy_cursor_y} #{selection_present}' | tr -d '\r')
[ "${SCROLLED%% *}" -gt 0 ] || fail "copy mode didn't scroll: $SCROLLED"
$TMUX upgrade-server "$EXE"
wait_until pid_changed_from "$PID1" || fail "copy mode held the upgrade: $(upgrade_status)"
PID2=$(server_pid)
[ "$(pane_pids)" = "$PANES0" ] || fail "pane processes changed on second upgrade"
[ "$($TMUX message show -p -tup:1.0 '#{pane_mode}' | tr -d '\r')" = copy-mode ] || fail "copy mode wasn't carried"
[ "$($TMUX message show -p -tup:1.0 '#{scroll_position} #{copy_cursor_x} #{copy_cursor_y} #{selection_present}' | tr -d '\r')" = "$SCROLLED" ] ||
    fail "the place in copy mode changed"
$TMUX pane send-keys -tup:1.0 -X cancel
echo "PASS 3: copy mode doesn't hold an upgrade and keeps its place"

# --- Test 3b: a mode that can't be carried waits, and goes once it closes ---
$TMUX session choose -tup:1.0
$TMUX upgrade-server "$EXE"
wait_until status_starts "waiting: pane" || fail "did not wait: $(upgrade_status)"
[ "$(server_pid)" = "$PID2" ] || fail "upgraded during tree mode"
$TMUX pane send-keys -tup:1.0 q
wait_until pid_changed_from "$PID2" || fail "did not upgrade after tree mode"
PID2=$(server_pid)
echo "PASS 3b: waits for a mode it can't carry"

# --- Test 4: a build that can't take over leaves the server as it was ---
$TMUX upgrade-server "$(cygpath -w /c/Windows/System32/whoami.exe)"
wait_until status_starts "failed" || fail "no failure reported: $(upgrade_status)"
[ "$(server_pid)" = "$PID2" ] || fail "server changed after a failed upgrade"
$TMUX pane send-keys -tup:1.0 "echo ROLLBACK_MARK" Enter
wait_for up:1.0 "^ROLLBACK_MARK" || fail "pane broken after a failed upgrade"
wait_until outer_has ROLLBACK_MARK || fail "client broken after a failed upgrade"
echo "PASS 4: failed upgrade carries on"

# --- Test 5: a missing build is refused at once ---
$TMUX upgrade-server 'C:\no\such\tmux.exe' 2>"$OUT" && fail "missing build accepted"
grep -q "no such file" "$OUT" || fail "missing build: $(cat "$OUT")"
echo "PASS 5: missing build refused"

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
