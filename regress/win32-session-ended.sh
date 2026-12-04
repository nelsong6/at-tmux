#!/bin/sh
# shellcheck disable=SC2329 # its functions are called by name, through wait_until, a trap or another such helper

# The session set's offer says how the server that saved the set really ended:
# told to exit, killed from outside, crashed, with Windows, or nothing says, each
# with its own title, and the answer is that server's even with others come and
# gone since.
# The client runs in a pane of a second server, whose copy shows what it drew.

PATH=/bin:/usr/bin
TERM=screen

[ -z "$TEST_TMUX" ] && TEST_TMUX=$(readlink -f ../tmux)
. "$(dirname "$0")/win32-test.sh"
. "$(dirname "$0")/win32-wait.sh"
TMUX="$TEST_TMUX -L$TEST_SOCKET"
OUTER="$TEST_TMUX -L$TEST_SOCKET-outer"
OUT=$(mktemp -d) || exit 1
ORDOS_FLIGHT_DIR=$(cygpath -m "$OUT/flight")
ORDOS_LOG=$(cygpath -m "$OUT/tmux.log")
export ORDOS_FLIGHT_DIR ORDOS_LOG
system=$(cygpath "$SYSTEMROOT")/System32
taskkill=$system/taskkill.exe
powershell=$system/WindowsPowerShell/v1.0/powershell.exe
package=$(cd "$(dirname "$TEST_TMUX")" && pwd)
trap '$TMUX ordos end 2>/dev/null; $OUTER ordos end 2>/dev/null; rm -rf "$OUT"' 0 1 15

cat >"$OUT/test.conf" <<EOF
option set -g default-shell '$COMSPEC'
option set -g status off
option set -g @session-set-dir '$(cygpath -m "$OUT/sets")'
option set -g @session-set-signin 0
EOF
CONF=$(cygpath -m "$OUT/test.conf")
cat >"$OUT/outer.conf" <<EOF
option set -g default-shell '$COMSPEC'
option set -g status off
EOF

fail() {
	echo "FAIL: $1"
	$OUTER pane capture -p 2>&1
	ls -R "$OUT" 2>&1
	exit 1
}

# The panes' shells start in the test's own folder: their prompt shows it, and a
# checkout's path can hold a word the screen is checked for (TMUX-260: a
# worktree named tmux-260-crash-log-test put "crash" on the screen).
home=$(cygpath -w "$OUT")
$OUTER -f "$(cygpath -m "$OUT/outer.conf")" session new -d -c "$home" -x 100 -y 30 </dev/null ||
    fail 'outer server'
$OUTER pane send-keys "set TMUX=" Enter

screen_has() { $OUTER pane capture -p | tr -d '\r' | grep -q -- "$1"; }
messages_have() { $TMUX message list | tr -d '\r' | grep -q -- "$1"; }
attached() { [ -n "$($TMUX client list 2>/dev/null)" ]; }
detached() { [ -z "$($TMUX client list 2>/dev/null)" ]; }
killed() { ! $TMUX session list >/dev/null 2>&1; }
snapshot() { ls "$OUT"/sets/live/*"$TEST_SOCKET".set 2>/dev/null; }
previous() { ls "$OUT"/sets/live/*-previous.set >/dev/null 2>&1; }
snapshot_saved() { [ -n "$(snapshot)" ] && grep -q "$1" "$(snapshot)"; }

# started: a server, with a client that has shown it, so its set is offered.
started() {
	TMP=$(cygpath -aw "$OUT") $TMUX -f "$CONF" session new -d -s kept -c "$home" -x 100 -y 30 </dev/null ||
	    fail 'starting a server'
	pid=$($TMUX message show -p '#{pid}' | tr -d '\r')
}
shown() {
	started
	$OUTER pane send-keys "\"$(cygpath -w "$TEST_TMUX")\" -L$TEST_SOCKET session attach" Enter
	wait_until attached || fail 'no client attached'
	wait_until snapshot_saved "^attached.kept" || fail 'the set was not saved'
	sleep 1.1
}
kill_it() {
	"$taskkill" //F //PID "$pid" >/dev/null || fail 'killing the server'
	wait_until killed || fail 'the server outlived its kill'
	sleep 1.1
}

# offered WORDS: the next client gets a menu saying WORDS. Escape archives the
# set and leaves the client in the fresh server.
offered() {
	$OUTER pane send-keys "\"$(cygpath -w "$TEST_TMUX")\" -L$TEST_SOCKET session attach" Enter
	wait_until attached || fail 'no client attached'
	for _words in "$@"; do
		wait_until screen_has "$_words" || fail "the menu lacks: $_words"
	done
	$TMUX pane send-keys -K -c "$($TMUX list-clients -F '#{client_name}' | tr -d '\r')" Escape
	gone_previous() { ! previous; }
	wait_until gone_previous || fail 'Escape left the set'
}
not_offered() { ! screen_has "$1" || fail "the menu says: $1"; }
# stopped: the running server is gone, leaving its set as kill-server does.
stopped() {
	$TMUX ordos end
	wait_until killed || fail 'kill-server'
	sleep 1.1
}
detach() {
	$TMUX client detach
	wait_until detached || fail 'the client stayed'
	$OUTER pane send-keys "cls" Enter
	cleared() { ! screen_has 'tmux server'; }
	wait_until cleared || fail 'the screen stayed'
}

# Told to exit: the snapshot says so, and that is no crash.
shown
stopped
snapshot_saved '^stopped.[1-9]' || fail 'the snapshot does not say it was stopped'
started
offered ' Server shut down ' 'The tmux server was told to exit'
not_offered 'crash'
messages_have 'offered after being told to exit' || fail 'not logged as an exit'
detach
stopped

# Killed from outside: its report has no crash in it.
shown
kill_it
dead=$pid
started
offered ' Server killed ' 'The tmux server was killed from outside' \
    "ended/tmux-$dead.log"
messages_have 'offered after an outside kill' || fail 'not logged as a kill'
detach
stopped

# The answer is the server that saved the set: one no client showed dies after
# it, and the menu still names the first.
shown
kill_it
dead=$pid
started
wait_until previous || fail 'the set was not set aside'
kill_it
started
offered ' Server killed ' "ended/tmux-$dead.log"
detach
stopped

# A crash gives its reason. win32-crash.ps1 finds tmux.pdb beside the exe.
shown
"$powershell" -NoProfile -ExecutionPolicy Bypass \
    -File "$(cygpath -aw "$(dirname "$0")/win32-crash.ps1")" -Id "$pid" \
    -Exe "$(cygpath -aw "$package/tmux.exe")" ||
    fail 'crashing the server'
wait_until killed || fail 'the server outlived its crash'
sleep 1.1
dead=$pid
started
offered ' Server crashed ' 'The tmux server crashed: exception' \
    "ended/tmux-$dead.log"
messages_have 'offered after a crash' || fail 'not logged as a crash'
detach
stopped

# A # in a reason is text, not a format.
shown
kill_it
dead=$pid
started
sed '/ server ended /{s/ how=[a-z-]*/ how=crashed/;s/ reason="[^"]*"/ reason="bad #{pid} #[bold] text"/;}' \
    "$OUT/flight/ended/tmux-$dead.log" >"$OUT/edited"
cat "$OUT/edited" >"$OUT/flight/ended/tmux-$dead.log"
offered 'crashed: bad #{pid} #\[bold\] text'
detach
stopped

# Windows ended it. A set from before this sign-in never gets here, so this is
# a set the sign-in time doesn't place, which @session-set-signin 0 stands for.
shown
windows_ended() {
	"$powershell" -NoProfile -ExecutionPolicy Bypass \
	    -File "$(cygpath -aw "$(dirname "$0")/win32-endsession.ps1")" \
	    -Id "$pid" 2>/dev/null
}
wait_until windows_ended || fail 'the server did not take the end of the session'
kill_it
dead=$pid
started
offered ' Ended with Windows ' 'Windows ended the session' \
    "ended/tmux-$dead.log"
not_offered 'killed'
messages_have 'offered after Windows ended the session' ||
    fail 'not logged as Windows ending'
detach
stopped

# Before this sign-in with no word from Windows: not called a kill.
shown
kill_it
dead=$pid
ORDOS_FLIGHT_SIGNIN=9999999999
export ORDOS_FLIGHT_SIGNIN
started
unset ORDOS_FLIGHT_SIGNIN
offered ' Previous session set ' 'ended before this' "ended/tmux-$dead.log"
not_offered 'killed'
messages_have 'offered after an end before this sign-in' ||
    fail 'not logged as before this sign-in'
detach
stopped

# A report older than the set is an earlier process with that pid, so it says
# nothing, and the menu doesn't guess.
shown
kill_it
dead=$pid
started
touch -d '2020-01-01' "$OUT/flight/ended/tmux-$dead.log" ||
    fail 'dating the report'
offered ' Previous session set ' 'nothing says why'
not_offered 'crash'
messages_have 'offered after a stop with no report' || fail 'not logged'

echo PASS
exit 0
