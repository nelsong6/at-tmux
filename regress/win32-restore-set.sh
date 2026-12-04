#!/bin/sh
# shellcheck disable=SC2329 # its functions are called by name, through wait_until, a trap or another such helper

# restore-set runs a window at a time with the server free between windows: the
# client that asked waits for the end, other clients are answered with the true
# state, and commands that make what the restore is making wait. A window that
# can't be made loses only itself, a client that dies or a hook that runs tmux doesn't stop
# it, and a server that dies part way through leaves the set to be offered again.

PATH=/bin:/usr/bin
TERM=screen

[ -z "$TEST_TMUX" ] && TEST_TMUX=$(readlink -f ../tmux)
. "$(dirname "$0")/win32-test.sh"
TMUX="$TEST_TMUX -L$TEST_SOCKET"
. "$(dirname "$0")/win32-wait.sh"
$TMUX ordos end 2>/dev/null
wait_gone

DIR=$(mktemp -d)
WDIR=$(cygpath -m "$DIR")
CFG=$(mktemp)
printf "option set -g default-shell '%s'\n" "$COMSPEC" >"$CFG"
# end_jobs: ends the clients this script left running in the background, each
# with what it started (a pseudo-console client's harness takes its tmux).
end_jobs() {
	for job in $(jobs -p); do
		[ -f /proc/"$job"/winpid ] || continue
		"$(cygpath -u "$SYSTEMROOT")/System32/taskkill.exe" //F //T 		    //PID "$(cat /proc/"$job"/winpid)" >/dev/null 2>&1
	done
}
# shellcheck disable=SC2064 # expanded now on purpose: the servers and paths are set above
trap "end_jobs; $TMUX ordos end 2>/dev/null; rm -rf $DIR $CFG" 0 1 15

fail() {
	echo "FAIL: $1"
	$TMUX tab list -a -F '#{session_name}:#{tab_index} #{tab_name} #{tab_panes}' 2>&1
	$TMUX message list 2>&1 | tail -20
	cat "$DIR"/out 2>/dev/null
	exit 1
}

T=$(printf '\t')
PS="$(cygpath -m "$POWERSHELL_EXE")"

# A pane that stays up, doing nothing, with {id} in a comment.
SYS=$(cygpath -w "$SYSTEMROOT")
RESUME="$SYS\System32\cmd.exe /c \"$SYS\System32\PING.EXE -n 300 127.0.0.1 >nul & rem {id}\""

start_server() {
	$TMUX -f"$(cygpath -m "$CFG")" session new -d -s main -n one || fail "start server"
	$TMUX option set -g @session-set-dir "$WDIR" || fail "set dir"
	$TMUX option set -g @session-set-resume "$RESUME" || fail "set resume"
	$TMUX option set -g @session-set-resume-codex "$RESUME" || fail "set codex resume"
	SOCKET=$(basename "$($TMUX message show -p '#{socket_path}' | tr -d '\r')")
	SNAP="$DIR/live/$SOCKET.set"
}
status_has() {
	$TMUX message show -p '#{server_restore}' 2>/dev/null | tr -d '\r' |
	    grep -q -- "$1"
}
restored() { [ -z "$($TMUX message show -p '#{server_restore}' | tr -d '\r')" ]; }
snap_has() { grep -q -- "$1" "$SNAP" 2>/dev/null; }
# wait_job PID WHAT: the background client PID ends within 60 s (a restore
# of the set takes a few) and its exit status is returned; one that
# doesn't fails the test naming WHAT, where a bare wait held it until CI's
# limit (TMUX-250).
job_done() { ! kill -0 "$1" 2>/dev/null; }
wait_job() {
	WAIT_TIMEOUT=60 wait_until job_done "$1" || fail "$2 never ended"
	wait "$1"
}
# signalled CHANNEL WHAT: returns once something has run wait-for -S CHANNEL,
# before this or after; a signal that never comes fails naming WHAT, as
# wait_job does.
signalled() {
	$TMUX channel wait "$1" &
	wait_job $! "$2" || fail "$2: the server went"
}

# The tmux a program the server runs calls, as a Windows command line.
SHELL_TMUX="\"$(cygpath -w "$(readlink -f "$TEST_TMUX")")\" -L$TEST_SOCKET"

# A restore held at its first window, until the test lets it go: what is
# checked while it runs or after it ends is then so whatever the runner's
# speed, where a restore paced at a second a window ended before the test's
# commands on a slow one. hold_restore arms an after-new-window hook that, on
# the first window made in main-2 (the session every restore here makes), takes
# itself off and runs a tmux that signals gated and waits on go, holding the
# global queue the restore's steps run on. The steps stop part way through
# that window, so nothing the restore is still to do can happen until
# release_restore. Only the hook's own tmux is let past the restore's wait
# (session_set_hold), so the test's commands still wait, which part 3 checks.
GATE="$DIR/gate.conf"
cat >"$GATE" <<EOF
hook set -g after-tab-new {
	shell if -F '#{==:#{session_name},main-2}' {
		hook set -gu after-tab-new
		shell if '$SHELL_TMUX channel signal gated ; channel wait go' ''
	}
}
EOF
hold_restore() { $TMUX config load "$(cygpath -m "$GATE")" || fail "arm the hold"; }
# held: the restore has reached its first window and is stopped there.
held() { signalled gated "the restore reaching its hold"; }
release_restore() { $TMUX channel signal go || fail "release the restore"; }
# restore_over: returns once the restore has ended, as a window made in the
# session it is making waits for its end (part 3).
restore_over() {
	$TMUX tab new -d -t =main-2 -n over &
	wait_job $! "a window waiting for the restore's end" ||
	    fail "a window waiting for the restore's end wasn't made"
}

start_server

# The set: four windows, one split between a Claude and a Codex pane.
for i in 1 2 3; do
	$TMUX tab new -d -t main -n w$i "$SYS\System32\PING.EXE -n 300 127.0.0.1" ||
	    fail "make w$i"
	$TMUX option set -p -t main:w$i @claude-session id$i
	$TMUX option set -p -t main:w$i @claude-cwd "$WDIR"
done
$TMUX option set -w -t main:w1 automatic-rename on
$TMUX pane split -d -t main:w3 "$SYS\System32\PING.EXE -n 300 127.0.0.1" ||
    fail "split w3"
$TMUX option set -p -t main:w3.1 @codex-session cid
$TMUX option set -p -t main:w3.1 @codex-cwd "$WDIR"
renamed() { [ "$($TMUX message show -p -t main:2 '#{tab_name}' | tr -d '\r')" != w1 ]; }
wait_until renamed || fail "the window wasn't named automatically"
wait_until snap_has "id3" || fail "the snapshot has no IDs"
wait_until snap_has "cid" || fail "the snapshot has no Codex ID"
cp "$SNAP" "$DIR/saved"

# 1. With no restore running or run, it says so.
[ "$($TMUX session restore | tr -d '\r')" = "no restore running" ] ||
    fail "restore-set with no file, before any restore"

# 2. The client gets its answer at the end, and the windows a restore removes
#    aren't closed windows.
closed_count() {
	if [ -f "$DIR/closed-windows" ]; then
		wc -l <"$DIR/closed-windows" | tr -d ' '
	else
		echo 0
	fi
}
CLOSED=$(closed_count)
cp "$DIR/saved" "$DIR/one.set"
$TMUX session restore -d one.set || fail "restore-set"
[ ! -f "$DIR/one.set" ] || fail "the source stayed after the restore"
$TMUX session has -t =main-2 || fail "restore-set made no set"
WINDOWS=$($TMUX tab list -t =main-2 | wc -l | tr -d ' ')
[ "$WINDOWS" = "$($TMUX tab list -t =main | wc -l | tr -d ' ')" ] ||
    fail "restore-set made $WINDOWS windows"
[ "$(closed_count)" = "$CLOSED" ] ||
    fail "the restore's stand-in windows went on closed-windows"
$TMUX session restore | tr -d '\r' | grep -q "^no restore running; last restored $WINDOWS of $WINDOWS windows$" ||
    fail "the last restore isn't reported"
$TMUX session kill -t =main-2 || fail "clean up"

# 3. While it runs: progress, reads answered, a second restore refused with the
#    state, a command that makes a window waits, and the source is still there.
hold_restore
cp "$DIR/saved" "$DIR/two.set"
cp "$DIR/saved" "$DIR/three.set"
$TMUX session restore -d two.set >"$DIR/out" 2>&1 &
RESTORE=$!
held
status_has '^restoring ' || fail "#{server_restore} showed no restore"
$TMUX session restore | tr -d '\r' | grep -q '^restoring [0-9]* of [0-9]* windows$' ||
    fail "restore-set with no file during a restore"
$TMUX session has -t =main || fail "a read wasn't answered during a restore"
[ -f "$DIR/two.set" ] || fail "the source went before the restore ended"
snap_has '^restoring	0' || fail "a restore beside live windows marked the snapshot"
if $TMUX session restore -d three.set 2>"$DIR/refused"; then
	fail "a second restore started"
fi
grep -q '^restoring ' "$DIR/refused" || fail "the refusal doesn't say why"
$TMUX tab new -d -t =main -n beside ||
    fail "a window in a session the restore isn't making"
[ -n "$($TMUX message show -p '#{server_restore}' | tr -d '\r')" ] ||
    fail "the restore ended before the window beside it"
# The signal and new-window are one client's commands, run in turn: once the
# signal is seen the server has held the new-window or made it.
(
	$TMUX channel signal sent \; tab new -d -t =main-2 -n held
	[ "$($TMUX message show -p '#{server_restore}' | tr -d '\r')" = "" ] &&
	    touch "$DIR/after-restore"
	touch "$DIR/made"
) &
HELD=$!
signalled sent "the new-window to hold"
$TMUX tab list -t =main-2 -F '#{tab_name}' | tr -d '\r' | grep -qx held &&
    fail "a window was made during the restore"
[ ! -f "$DIR/made" ] || fail "a window was made during the restore"
release_restore
wait_job "$RESTORE" restore-set || fail "restore-set failed"
wait_job "$HELD" "the held new-window"
[ -f "$DIR/made" ] || fail "the held command never ran"
[ -f "$DIR/after-restore" ] || fail "the held command ran before the end"
$TMUX tab list -t =main-2 -F '#{tab_name}' | tr -d '\r' | grep -qx held ||
    fail "the held window wasn't made"
$TMUX tab kill -t =main:beside || fail "clean up"
[ ! -f "$DIR/two.set" ] || fail "the source wasn't archived"
wait_until sh -c "! grep -q '^restoring	1' '$SNAP'" ||
    fail "the snapshot stayed marked restoring"
$TMUX session kill -t =main-2 || fail "clean up"

# 4. Windows keep their order however a client moves about during the restore.
hold_restore
cp "$DIR/saved" "$DIR/four.set"
$TMUX session restore -d four.set &
RESTORE=$!
held
[ "$($TMUX tab list -t =main-2 | wc -l)" -ge 2 ] || fail "no second window"
$TMUX tab select -t "=main-2:^" || fail "select the first window"
release_restore
wait_job "$RESTORE" restore-set || fail "restore-set failed"
# A name the program gives (automatic-rename) can come from a title it has
# not set again yet, so those windows are compared by place alone.
IDS='#{?automatic-rename,-,#{tab_name}}'
[ "$($TMUX tab list -t =main -F "$IDS" | tr -d '\r' | tail -3 | tr '\n' ' ')" = \
  "$($TMUX tab list -t =main-2 -F "$IDS" | tr -d '\r' | tail -3 | tr '\n' ' ')" ] ||
    fail "the windows came back out of order"
$TMUX session kill -t =main-2 || fail "clean up"

# 5. A program that can't start leaves a shell, and the exit says which.
$TMUX option set -g @session-set-resume "no-such-program.exe argument {id}"
cp "$DIR/saved" "$DIR/five.set"
if $TMUX session restore -d five.set 2>"$DIR/out"; then
	fail "a program that can't start wasn't reported"
fi
grep -q "^restored $WINDOWS of $WINDOWS windows, a shell in place of: main-2:.* (w2), can't start no-such-program.exe" "$DIR/out" ||
    fail "the failure doesn't name the window"
[ -z "$($TMUX message show -p -t =main-2:w2 '#{pane_start_command}' | tr -d '\r')" ] ||
    fail "the window isn't a shell"
$TMUX session kill -t =main-2 || fail "clean up"
$TMUX option set -g @session-set-resume "$RESUME"

# 6. A window that can't be made loses only itself, and the exit says which:
#    here the set's size leaves no room for w3's second pane.
sed "s/^window${T}\([0-9]*\)${T}[0-9]*${T}[0-9]*${T}/window${T}\1${T}3${T}1${T}/" \
    "$DIR/saved" >"$DIR/six.set"
if $TMUX session restore -d six.set 2>"$DIR/out"; then
	fail "a failed window wasn't reported"
fi
grep -q "^restored [0-9]* of $WINDOWS windows, failed: main-2:[0-9]* (w3)" "$DIR/out" ||
    fail "the failure doesn't name the window"
$TMUX tab list -t =main-2 -F '#{tab_name}' | tr -d '\r' | grep -qx w2 ||
    fail "the windows before the failed one were lost"
$TMUX session kill -t =main-2 || fail "clean up"

# 7. upgrade-server waits for the restore, and says so.
hold_restore
cp "$DIR/saved" "$DIR/seven.set"
$TMUX session restore -d seven.set &
RESTORE=$!
held
$TMUX upgrade-server "$(cygpath -m "$TEST_TMUX")" 2>/dev/null
# The reason is the upgrade's own timer's, the server's next turn; held, the
# restore can't end first, so this waits only for the server to go round.
upgrade_waits() {
	$TMUX message show -p '#{server_upgrade}' | tr -d '\r' |
	    grep -q 'a restore is running'
}
wait_until upgrade_waits || fail "the upgrade doesn't say it waits for the restore"
release_restore
wait_job "$RESTORE" restore-set || fail "restore-set failed"
$TMUX session kill -t =main-2 2>/dev/null

# 8. The client that asked dies during a restore with a program failing: the
#    server carries on, and the failure stays on record.
$TMUX option set -g @session-set-resume "no-such-program.exe argument {id}"
hold_restore
cp "$DIR/saved" "$DIR/dead.set"
$TMUX session restore -d dead.set >/dev/null 2>&1 &
RESTORE=$!
held
"$(cygpath -u "$SYSTEMROOT")/System32/taskkill.exe" //F //PID \
    "$(cat /proc/$RESTORE/winpid)" >/dev/null
wait_job "$RESTORE" "the killed restore-set client"
release_restore
restore_over
restored || fail "the restore never ended"
$TMUX session has -t =main 2>/dev/null ||
    fail "a dead client's failed restore ended the server"
$TMUX session restore | tr -d '\r' | grep -q "a shell in place of: main-2:" ||
    fail "the failure isn't on record"
$TMUX session kill -t =main-2 || fail "clean up"
$TMUX option set -g @session-set-resume "$RESUME"

# 9. restore-set from a hook runs on the queue its own steps use, so nothing
#    waits for it there. No client waits for that restore, so its end is read
#    from the state the server reports, with wait_job's minute for a hang.
hook_restored() { $TMUX session has -t =main 2>/dev/null && restored; }
wait_hook_restored() { WAIT_TIMEOUT=60 wait_until hook_restored; }
hook_clean() {
	$TMUX hook set -gu session-renamed
	$TMUX session kill -t =main || fail "clean up"
	$TMUX session rename -t =moved main || fail "clean up"
}
cp "$DIR/saved" "$DIR/hook.set"
$TMUX hook set -g session-renamed 'session restore -d hook.set'
$TMUX session rename -t =main moved || fail "rename"
wait_hook_restored || fail "restore-set from a hook never finished"
hook_clean

# 10. A foreground run-shell in a hook holds that queue until its program ends.
#     The tmux it runs can't be left waiting for the restore behind it, whether
#     that tmux starts the restore or runs a command that waits for one.
cp "$DIR/saved" "$DIR/shell.set"
$TMUX hook set -g session-renamed "shell run '$SHELL_TMUX session restore -d shell.set'"
$TMUX session rename -t =main moved || fail "rename"
wait_hook_restored || fail "restore-set from a hook's run-shell never finished"
hook_clean
cp "$DIR/saved" "$DIR/inner.set"
$TMUX hook set -g after-tab-new "shell run '$SHELL_TMUX session new -d -s inner'"
$TMUX session restore -d inner.set || fail "a restore with a hook's tmux in it"
wait_until restored || fail "a hook's tmux held the restore up"
$TMUX hook set -gu after-tab-new
$TMUX session has -t =inner || fail "the hook's tmux never ran"
$TMUX session kill -t =inner || fail "clean up"
[ "$($TMUX tab list -t =main-2 | wc -l | tr -d ' ')" = "$WINDOWS" ] ||
    fail "a hook's tmux cost the restore windows"
$TMUX session kill -t =main-2 || fail "clean up"
# A window that tmux makes in the session being restored would wait for the
# restore, which waits for the hook: it fails instead, as a failing command in
# a hook does, and the restore goes on with every window of its own, from a
# run-shell as from an if-shell, which holds the queue as well (TMUX-262: an
# if-shell's tmux waited and the restore never ended; a run-shell's was let
# through and took a place the restore was still to fill). if-shell's other
# branch records the failure; run-shell's is in the message log.
HOOKED="$SHELL_TMUX tab new -d -t =main-2 -n hooked"
for HOOK_RUN in "shell if '$HOOKED' '' 'option set -g @hook-failed 1'" \
    "shell run '$HOOKED'"; do
	$TMUX option set -gu @hook-failed
	cat >"$DIR/hooked.conf" <<EOF
hook set -g after-tab-new {
	shell if -F '#{==:#{session_name},main-2}' {
		hook set -gu after-tab-new
		$HOOK_RUN
	}
}
EOF
	$TMUX config load "$(cygpath -m "$DIR/hooked.conf")" || fail "arm the hook"
	cp "$DIR/saved" "$DIR/hooked.set"
	$TMUX session restore -d hooked.set &
	wait_job $! "a restore whose hook's tmux makes a window in it ($HOOK_RUN)" ||
	    fail "restore-set failed with a hook making a window ($HOOK_RUN)"
	restored || fail "the restore stayed running ($HOOK_RUN)"
	$TMUX tab list -t =main-2 -F '#{tab_name}' | tr -d '\r' | grep -qx hooked &&
	    fail "the hook's tmux made its window during the restore ($HOOK_RUN)"
	[ "$($TMUX tab list -t =main-2 | wc -l | tr -d ' ')" = "$WINDOWS" ] ||
	    fail "the hook's tmux cost the restore windows ($HOOK_RUN)"
	case "$HOOK_RUN" in
	if-shell*)
		[ "$($TMUX option show -gv @hook-failed 2>/dev/null | tr -d '\r')" = 1 ] ||
		    fail "the hook's tmux didn't fail ($HOOK_RUN)";;
	*)
		hook_said() {
			$TMUX message list | tr -d '\r' |
			    grep -q 'session main-2 is being restored, and the restore is waiting for the hook that ran this'
		}
		wait_until hook_said || fail "the hook's failure isn't in the message log";;
	esac
	$TMUX session kill -t =main-2 || fail "clean up"
done
$TMUX option set -gu @hook-failed

# 11. kill-server during a restore ends the server and the waiting client, and
#     leaves the source.
$TMUX ordos end
wait_gone || fail "kill-server left the server running"
start_server
hold_restore
cp "$DIR/saved" "$DIR/eight.set"
$TMUX session restore -d eight.set >/dev/null 2>&1 &
RESTORE=$!
held
$TMUX ordos end
wait_gone || fail "kill-server during a restore left the server running"
wait_job "$RESTORE" "session restore after kill-server"
[ -f "$DIR/eight.set" ] || fail "kill-server lost the source"

# A client in a pseudo-console: a server that showed nobody leaves nothing to
# offer, whatever its snapshot says.
attach() {
	"$PS" -NoProfile -ExecutionPolicy Bypass 	    -File "$(cygpath -w "$(dirname "$0")/win32-pty.ps1")" 	    -Command "\"$(cygpath -wa "$TEST_TMUX")\" -L$TEST_SOCKET session attach" 	    -Cols 100 -Rows 30 -ResizeFile "$(cygpath -w "$DIR/resize")" &
	CLIENT=$!
	wait_until snap_has "^attached	main$" || fail "the client wasn't saved"
}
# The server and its panes die, as in a crash. The client ends with it.
die() {
	PID=$($TMUX message show -p '#{pid}' | tr -d '')
	PANES=$($TMUX pane list -a -F '#{pane_pid}' | tr -d '')
	"$(cygpath -u "$SYSTEMROOT")/System32/taskkill.exe" //F //PID "$PID" >/dev/null
	wait_gone || fail "the killed server still answers"
	for pane in $PANES; do
		"$(cygpath -u "$SYSTEMROOT")/System32/taskkill.exe" //F //T //PID "$pane" >/dev/null 2>&1
	done
	wait_job "$RESTORE" "session restore after its server died"
	wait_job "$CLIENT" "the attached client after its server died"
}

# 12. A server that dies restoring the set it was offered leaves that set where
#     the next server offers it, with the partly restored snapshot in the archive.
start_server
attach
hold_restore
PREVIOUS="$DIR/live/$SOCKET-previous.set"
cp "$DIR/saved" "$PREVIOUS"
$TMUX session restore -d "live/$SOCKET-previous.set" >/dev/null 2>&1 &
RESTORE=$!
held
# Written as the restore starts, or a second later if the file was being
# read; held, the restore is still running whenever it is.
wait_until snap_has '^restoring	1' || fail "the snapshot isn't marked"
die
start_server
wait_until sh -c "! grep -q '^restoring	1' '$SNAP'" ||
    fail "the new server's snapshot is marked restoring"
cmp -s "$DIR/saved" "$PREVIOUS" || fail "the set wasn't left to be offered"

# 13. A server that dies restoring anything else leaves its own windows offered.
rm "$PREVIOUS"
attach
hold_restore
cp "$DIR/saved" "$DIR/beside.set"
$TMUX session restore -d beside.set >/dev/null 2>&1 &
RESTORE=$!
held
wait_until snap_has 'main-2' || fail "the snapshot has no restored window"
snap_has '^restoring	0' || fail "a restore beside live windows marked the snapshot"
die
start_server
wait_until test -f "$PREVIOUS" || fail "the server's windows weren't left to be offered"
[ -f "$DIR/beside.set" ] || fail "the source went with the server"

exit 0
