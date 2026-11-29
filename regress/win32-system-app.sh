#!/bin/sh

# An app with one place (TMUX-167). remain-on-exit relaunch keeps a pane on any
# exit, its line saying so and that Enter starts it again, which it does; no
# other key does. new-window -M finds the app's window in any session, by its
# @<name>-window mark or by a lone pane started as its program, moves it into
# the target session, starts a dead program again and selects it, making a
# window only when there is none. A program that exits 75 (EX_TEMPFAIL, "try
# again") is relaunched at once with no key, unless that run drew nothing.

PATH=/bin:/usr/bin
TERM=screen

[ -z "$TEST_TMUX" ] && TEST_TMUX=$(readlink -f ../tmux)
. "$(dirname "$0")/win32-test.sh"
TMUX="$TEST_TMUX -L$TEST_SOCKET"
. "$(dirname "$0")/win32-wait.sh"
$TMUX kill-server 2>/dev/null
wait_gone

CMDEXE=$(cygpath -w "$SYSTEMROOT/System32/cmd.exe")
PING=$(cygpath -w "$SYSTEMROOT/System32/PING.EXE")
CFG=$(mktemp)
printf "set -g default-shell '%s'\n" "$COMSPEC" >$CFG
OUT=$(mktemp)
RUNS=$(mktemp)
WRUNS=$(cygpath -w "$RUNS")
CTL=$(mktemp)
SLEEPER=$(mktemp)
AGAIN=$(mktemp)
WAGAIN=$(cygpath -w "$AGAIN")
FAIL=0
cleanup() {
	$TMUX kill-server 2>/dev/null
	[ -s $SLEEPER ] && kill "$(cat $SLEEPER)" 2>/dev/null
	rm -f $CFG $OUT $RUNS $CTL $SLEEPER $AGAIN
}
trap cleanup 0 1 15

TFAIL=0
fail() {
	echo "FAIL: $1"
	FAIL=1
	TFAIL=1
}

pass() {
	[ $TFAIL -eq 0 ] && echo "PASS $1"
	TFAIL=0
}

value() { $TMUX display -p -t "$1" "$2" 2>/dev/null | tr -d '\r'; }
pane_dead() { [ "$(value "$1" '#{pane_dead}')" = 1 ]; }
runs() { wc -l <$RUNS | tr -d ' '; }
again() { wc -l <$AGAIN | tr -d ' '; }
# Session $1 has no window named $2.
window_gone() {
	! $TMUX lsw -t "$1" -F '#{window_name}' | tr -d '\r' | grep -qx "$2"
}
# No dead-pane line of either kind on TARGET's screen.
no_dead_line() {
	! $TMUX capture-pane -p -t "$1" | tr -d '\r' |
	    grep -q 'stopped (exit\|^Pane is dead\|asked to be relaunched'
}
# Windows marked for app $1, in every session.
marked() {
	$TMUX lsw -a -F "#{?#{@$1-window},#{session_name},}" | tr -d '\r' |
	    grep -c .
}

$TMUX -f$CFG new -d -s w -n home -x 80 -y 24 </dev/null || exit 1
$TMUX new -d -s sys -n first -x 80 -y 24 </dev/null || exit 1

# --- Test 1: -M with no window makes one, named for the app and marked; with
# relaunch, a program that ends stays with its line. ---
$TMUX new-window -M app -d -t w: -o remain-on-exit=relaunch \
    "$CMDEXE" //c "echo run>>$WRUNS& echo up& exit 3" >$OUT 2>&1 ||
    fail "1: $(cat $OUT)"
wait_until pane_dead w:app || fail "1: the pane didn't stay, dead"
[ "$(value w:app '#{@app-window}')" = 1 ] || fail "1: no mark"
wait_for w:app '^app stopped (exit 3)\. Press Enter to relaunch\.$' ||
    fail "1: no relaunch line: $($TMUX capture-pane -p -t w:app | tr -d '\r')"
# The relaunch line goes on a new last line, which can scroll the first line
# of output into the history.
$TMUX capture-pane -p -S - -t w:app | tr -d '\r' | grep -q '^up' ||
    fail "1: the program's output went"
[ "$(runs)" = 1 ] || fail "1: ran $(runs) times"
pass "1: made, marked, kept on exit"

# --- Test 2: a key other than Enter does nothing; Enter starts the program
# again, in the same pane. ---
PANE=$(value w:app '#{pane_id}')
$TMUX send-keys -t w:app x
$TMUX send-keys -t w:app Space
[ "$(runs)" = 1 ] || fail "2: another key relaunched it"
$TMUX send-keys -t w:app Enter
wait_until test "$(runs)" = 2 || fail "2: Enter didn't relaunch it"
wait_until pane_dead w:app || fail "2: not dead again"
wait_for w:app '^app stopped (exit 3)' || fail "2: no line after the relaunch"
[ "$(value w:app '#{pane_id}')" = "$PANE" ] || fail "2: a new pane"
pass "2: Enter relaunches, nothing else does"

# --- Test 3: a program that exits 0 stays too. Another app's window running
# the same program isn't taken. ---
$TMUX new-window -M quiet -d -t w: -o remain-on-exit=relaunch \
    "$CMDEXE" //c "exit 0" >$OUT 2>&1 || fail "3: $(cat $OUT)"
wait_for w:quiet '^quiet stopped (exit 0)\. Press Enter to relaunch\.$' ||
    fail "3: a clean exit closed it or showed no line"
[ "$(value w:app '#{@quiet-window}')" = "" ] || fail "3: took app's window"
[ "$(runs)" = 2 ] || fail "3: app was relaunched"
pass "3: a clean exit keeps the window"

# --- Test 4: -M from another session moves the dead window there, starts it
# again and makes no second window. ---
ID=$(value w:app '#{window_id}')
$TMUX new-window -M app -d -t sys: -o remain-on-exit=relaunch \
    "$CMDEXE" //c "echo run>>$WRUNS& echo up& exit 3" >$OUT 2>&1 ||
    fail "4: $(cat $OUT)"
[ "$(value sys:app '#{window_id}')" = "$ID" ] || fail "4: not the same window"
[ "$(marked app)" = 1 ] || fail "4: $(marked app) windows marked"
$TMUX lsw -t w -F '#{window_id}' | tr -d '\r' | grep -qx "$ID" &&
    fail "4: still in w"
wait_until test "$(runs)" = 3 || fail "4: not relaunched"
pass "4: moved into the target session and relaunched"

# --- Test 5: a live app's window moves and keeps running: no restart. ---
$TMUX new-window -M pinger -d -t w: "$PING" -n 300 127.0.0.1 >$OUT 2>&1 ||
    fail "5: $(cat $OUT)"
PID=$(value w:pinger '#{pane_pid}')
$TMUX new-window -M pinger -d -t sys: "$PING" -n 300 127.0.0.1 >$OUT 2>&1 ||
    fail "5: $(cat $OUT)"
[ "$(value sys:pinger '#{pane_pid}')" = "$PID" ] || fail "5: restarted"
[ "$(marked pinger)" = 1 ] || fail "5: $(marked pinger) windows"
pass "5: a running app is moved, not restarted"
$TMUX kill-window -t sys:pinger

# --- Test 6: a window with no mark whose only pane was started as the same
# command is taken and marked; one where the program runs under a shell is
# not, nor one with other arguments. ---
$TMUX new-window -d -t w: -n loose "$PING" -n 300 127.0.0.1 || fail "6: loose"
$TMUX new-window -d -t w: -n shell "$CMDEXE" //k "$PING" -n 300 127.0.0.1 ||
    fail "6: shell"
$TMUX new-window -d -t w: -n other "$PING" -n 299 127.0.0.1 || fail "6: other"
LOOSE=$(value w:loose '#{window_id}')
$TMUX new-window -M ping -d -t sys: "$PING" -n 300 127.0.0.1 >$OUT 2>&1 ||
    fail "6: $(cat $OUT)"
[ "$(value sys:loose '#{window_id}')" = "$LOOSE" ] ||
    fail "6: the program's window wasn't taken"
[ "$(value sys:loose '#{@ping-window}')" = 1 ] || fail "6: not marked"
value w:shell '#{window_id}' | grep -q . || fail "6: the shell's window moved"
value w:other '#{window_id}' | grep -q . ||
    fail "6: a window with other arguments moved"
[ "$(marked ping)" = 1 ] || fail "6: $(marked ping) windows"
pass "6: a lone program's window is taken, a shell's is not"
$TMUX kill-window -t sys:loose
$TMUX kill-window -t w:shell
$TMUX kill-window -t w:other

# --- Test 7: without -d the window is selected; a bad name is refused and
# makes nothing. ---
$TMUX new-window -M app -t sys: "$CMDEXE" //c "exit 3" >$OUT 2>&1 ||
    true
[ "$(value sys: '#{window_name}')" = app ] || fail "7: not selected"
BEFORE=$($TMUX lsw -a | wc -l)
for bad in "" a=b a:b "a b" a.b; do
	if $TMUX new-window -M "$bad" -d "$CMDEXE" //c "exit 0" >$OUT 2>&1; then
		fail "7: -M '$bad' was taken"
	fi
done
[ "$($TMUX lsw -a | wc -l)" = "$BEFORE" ] || fail "7: a bad name made a window"
pass "7: selected, and bad names refused"

# --- Test 8: with -W, a relaunched app switches the client once it has drawn;
# one already running switches it at once. ---
(sleep 300 >/dev/null 2>&1 & echo $! >$SLEEPER; wait) |
    $TMUX -C attach -t w >$CTL 2>&1 &
wait_until has_clients $TMUX || { fail "8: no client"; exit 1; }
C=$($TMUX list-clients -F '#{client_name}' | tr -d '\r')
wait_until pane_dead sys:app || fail "8: app not dead"
N=$(runs)
$TMUX new-window -M app -t sys: -W "$C" "$CMDEXE" //c "exit 3" >$OUT 2>&1 ||
    fail "8: $(cat $OUT)"
[ "$(runs)" -gt "$N" ] || fail "8: not relaunched"
[ "$($TMUX list-clients -F '#{session_name}:#{window_name}' | tr -d '\r')" = sys:app ] ||
    fail "8: client not switched"
$TMUX switch-client -c "$C" -t w
$TMUX new-window -M pinger -d -t sys: "$PING" -n 300 127.0.0.1 >$OUT 2>&1 ||
    fail "8: pinger"
$TMUX new-window -M pinger -t sys: -W "$C" "$PING" -n 300 127.0.0.1 >$OUT 2>&1 ||
    fail "8: $(cat $OUT)"
[ "$($TMUX list-clients -F '#{session_name}:#{window_name}' | tr -d '\r')" = sys:pinger ] ||
    fail "8: client not switched to a running app"
pass "8: -W switches to the app"

# --- Test 9: a pane's own remain-on-exit (a restore leaves a program's first
# pane failed) gives way to -M's -o, so the app keeps its relaunch line. ---
# It waits a moment, so its pane is given the option before it ends.
$TMUX new-window -d -t w: -n kept -o @kept-window=1 "$CMDEXE" //c \
    "\"$PING\" -n 3 127.0.0.1 >nul& exit 3" || fail "9: kept"
$TMUX set -p -t w:kept remain-on-exit failed
wait_until pane_dead w:kept || fail "9: not kept by its pane's option"
$TMUX new-window -M kept -d -t sys: -o remain-on-exit=relaunch \
    "$CMDEXE" //c "exit 3" >$OUT 2>&1 || fail "9: $(cat $OUT)"
[ -z "$($TMUX show -pv -t sys:kept remain-on-exit 2>/dev/null | tr -d '\r')" ] ||
    fail "9: the pane kept its own remain-on-exit"
[ "$(value sys:kept '#{remain-on-exit}')" = relaunch ] || fail "9: not relaunch"
wait_for sys:kept '^kept stopped (exit 3)\. Press Enter to relaunch\.$' ||
    fail "9: no relaunch line: $($TMUX capture-pane -p -t sys:kept | tr -d '\r')"
pass "9: -o reaches a pane with its own value"

# --- Test 10: moved in with -b or -a, the window takes the place a new one
# would, the others making room. ---
$TMUX new-window -M lead -d -t w: "$PING" -n 300 127.0.0.1 || fail "10: lead"
$TMUX new-window -M tail -d -t w: "$PING" -n 301 127.0.0.1 || fail "10: tail"
$TMUX new-window -M lead -d -b -t sys:^ "$PING" -n 300 127.0.0.1 >$OUT 2>&1 ||
    fail "10: -b: $(cat $OUT)"
[ "$($TMUX lsw -t sys -F '#{window_name}' | head -1 | tr -d '\r')" = lead ] ||
    fail "10: not first: $($TMUX lsw -t sys -F '#{window_name}' | tr -d '\r' | tr '\n' ' ')"
$TMUX new-window -M tail -d -a -t sys:lead "$PING" -n 301 127.0.0.1 >$OUT 2>&1 ||
    fail "10: -a: $(cat $OUT)"
[ "$($TMUX lsw -t sys -F '#{window_name}' | sed -n 2p | tr -d '\r')" = tail ] ||
    fail "10: not after lead: $($TMUX lsw -t sys -F '#{window_name}' | tr -d '\r' | tr '\n' ' ')"
pass "10: -b and -a place a moved window"

# --- Test 11: with relaunch, a program that drew and exits 75 is started again
# at once, with no key and no dead line, in the same pane; nothing is logged as
# a failure. It reads a line, so the Enter that ends it is its own. ---
$TMUX new-window -M again -d -t w: -o remain-on-exit=relaunch \
    "$CMDEXE" //c "echo run>>$WAGAIN& echo up& set /p x=& exit 75" >$OUT 2>&1 ||
    fail "11: $(cat $OUT)"
wait_for w:again '^up' || fail "11: it didn't draw"
PANE=$(value w:again '#{pane_id}')
$TMUX send-keys -t w:again Enter
wait_until test "$(again)" = 2 || fail "11: not relaunched: ran $(again) times"
wait_for w:again '^up' || fail "11: the new run didn't draw"
pane_dead w:again && fail "11: dead"
no_dead_line w:again ||
    fail "11: a dead line: $($TMUX capture-pane -p -t w:again | tr -d '\r')"
[ "$(value w:again '#{pane_id}')" = "$PANE" ] || fail "11: a new pane"
[ "$(value w:again '#{remain-on-exit}')" = relaunch ] || fail "11: not relaunch"
$TMUX show-messages | tr -d '\r' | grep -q 'exited with status 75' &&
    fail "11: logged as a failed exit"
# It does so again on the next exit 75.
$TMUX send-keys -t w:again Enter
wait_until test "$(again)" = 3 || fail "11: not relaunched twice"
pane_dead w:again && fail "11: dead after the second"
pass "11: exit 75 relaunches at once"
$TMUX kill-window -t w:again

# --- Test 12: a run that exits 75 having drawn nothing is not relaunched: it
# stays dead with the relaunch line and one saying why, and Enter still
# relaunches it. ---
: >$AGAIN
$TMUX new-window -M blank -d -t w: -o remain-on-exit=relaunch \
    "$CMDEXE" //c "echo run>>$WAGAIN& exit 75" >$OUT 2>&1 ||
    fail "12: $(cat $OUT)"
wait_until pane_dead w:blank || fail "12: not dead"
wait_for w:blank '^blank stopped (exit 75)\. Press Enter to relaunch\.$' ||
    fail "12: no relaunch line: $($TMUX capture-pane -p -t w:blank | tr -d '\r')"
wait_for w:blank "^It asked to be relaunched (exit 75) but drew nothing, so it wasn't\.$" ||
    fail "12: no line saying why: $($TMUX capture-pane -p -t w:blank | tr -d '\r')"
[ "$(again)" = 1 ] || fail "12: ran $(again) times"
$TMUX show-messages | tr -d '\r' | grep -q 'exited with status 75' ||
    fail "12: its failed exit isn't logged"
$TMUX send-keys -t w:blank Enter
wait_until test "$(again)" = 2 || fail "12: Enter didn't relaunch it"
wait_for w:blank '^It asked to be relaunched (exit 75)' ||
    fail "12: no line after Enter's relaunch"
[ "$(again)" = 2 ] || fail "12: looped: ran $(again) times"
pass "12: exit 75 with nothing drawn stays dead"
$TMUX kill-window -t w:blank

# --- Test 13: with relaunch, a program that drew and exits 0 or 1 keeps
# today's dead pane, with no relaunch and no line about 75. ---
for code in 0 1; do
	: >$AGAIN
	$TMUX new-window -M exit$code -d -t w: -o remain-on-exit=relaunch \
	    "$CMDEXE" //c "echo run>>$WAGAIN& echo up& exit $code" >$OUT 2>&1 ||
	    fail "13: $code: $(cat $OUT)"
	wait_for w:exit$code "^exit$code stopped (exit $code)\. Press Enter to relaunch\.$" ||
	    fail "13: $code: no relaunch line"
	pane_dead w:exit$code || fail "13: $code: not dead"
	pane_has w:exit$code 'asked to be relaunched' && fail "13: $code: a 75 line"
	[ "$(again)" = 1 ] || fail "13: $code: ran $(again) times"
	$TMUX kill-window -t w:exit$code
done
pass "13: exit 0 and 1 keep the dead pane"

# --- Test 14: a pane that isn't relaunch ignores 75: remain-on-exit on keeps
# it dead with its line, off closes it, neither relaunched. ---
: >$AGAIN
$TMUX new-window -d -t w: -n kept75 -o remain-on-exit=on \
    "$CMDEXE" //c "echo run>>$WAGAIN& echo up& exit 75" || fail "14: on"
wait_for w:kept75 '^Pane is dead (status 75,' ||
    fail "14: no dead line: $($TMUX capture-pane -p -t w:kept75 | tr -d '\r')"
pane_has w:kept75 'asked to be relaunched' && fail "14: a relaunch line"
$TMUX new-window -d -t w: -n gone75 -o remain-on-exit=off \
    "$CMDEXE" //c "echo run>>$WAGAIN& echo up& exit 75" || fail "14: off"
wait_until window_gone w gone75 ||
    fail "14: off kept the window"
[ "$(again)" = 2 ] || fail "14: ran $(again) times"
pass "14: 75 without relaunch is a plain exit"
$TMUX kill-window -t w:kept75

# --- Test 15: a crash-sized exit code whose low byte is 75 (0xC000004B) is no
# exit 75: a Windows code past one byte reads as 255, so the pane that drew
# stays dead with its line and isn't relaunched. ---
: >$AGAIN
$TMUX new-window -M crash -d -t w: -o remain-on-exit=relaunch \
    "$CMDEXE" //c "echo run>>$WAGAIN& echo up& exit -1073741749" >$OUT 2>&1 ||
    fail "15: $(cat $OUT)"
wait_for w:crash '^crash stopped (exit 255)\. Press Enter to relaunch\.$' ||
    fail "15: no exit 255 line: $($TMUX capture-pane -p -t w:crash | tr -d '\r')"
pane_dead w:crash || fail "15: not dead"
pane_has w:crash 'asked to be relaunched' && fail "15: read as a 75"
[ "$(again)" = 1 ] || fail "15: relaunched: ran $(again) times"
pass "15: a crash code ending in 0x4B is no exit 75"
$TMUX kill-window -t w:crash

exit $FAIL
