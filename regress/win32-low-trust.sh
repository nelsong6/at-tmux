#!/bin/sh
# shellcheck disable=SC2329 # its functions are called by name, through wait_until, a trap or another such helper

# A client below the server's integrity level, an agent run at Low under the
# same account, reaches the server through its discovery pipe (labelled Low)
# and may run only the commands server-low.c allows: reads, and the window and
# pane state the agent tools keep. It is refused anything that would have the
# server run a program, write a file, make a window or send a pane input as
# the user: run-shell, new-window, save-buffer, send-keys, a #() format, an
# option the built-in bindings run as a command, if-shell without -F, and those
# inside if-shell -F or a sourced file. A normal client is unaffected, and a
# client at Low has every right on a server that runs at Low too.

PATH=/bin:/usr/bin
TERM=screen

[ -z "$TEST_TMUX" ] && TEST_TMUX=$(readlink -f ../tmux)
. "$(dirname "$0")/win32-test.sh"
TMUX="$TEST_TMUX -L$TEST_SOCKET"
. "$(dirname "$0")/win32-wait.sh"
$TMUX ordos end 2>/dev/null
wait_gone

PS="$(cygpath -u "$POWERSHELL_EXE")"
LOW=$(cygpath -w "$(dirname "$0")/win32-low.ps1")
EXE=$(cygpath -w "$TEST_TMUX")
OUT=$(mktemp -d)
LOWSOCK=$TEST_SOCKET-low

# A process at Low writes only where a folder is labelled Low, and a client
# needs its TEMP: libevent makes its socket pairs from a file there. An agent's
# TEMP is such a folder, as %LOCALAPPDATA%\Temp\Low is for Windows' own.
mkdir "$OUT/low" || exit 1
LOWTEMP=$(cygpath -w "$OUT/low")
MSYS2_ARG_CONV_EXCL='*' "$(cygpath -u "$SYSTEMROOT")/System32/icacls.exe" "$LOWTEMP" /setintegritylevel Low >/dev/null ||
    { echo "FAIL: labelling a folder Low"; exit 1; }

# low ARGUMENTS: tmux at Low integrity, ARGUMENTS its command line as Windows
# reads it, on the test's server; prints what it printed, exits as it did.
low() {
	low_on "$TEST_SOCKET" "$1"
}

# low_on SOCKET ARGUMENTS: the same on another server.
low_on() {
	_out=$(TEMP=$LOWTEMP TMP=$LOWTEMP MSYS2_ARG_CONV_EXCL='*' "$PS" \
	    -NoProfile -ExecutionPolicy Bypass -File "$LOW" -Exe "$EXE" \
	    -Arguments "-L$1 $2")
	_status=$?
	[ -n "$_out" ] && printf '%s\n' "$_out" | tr -d '\r'
	return $_status
}

trap 'low_on $LOWSOCK ordos end >/dev/null 2>&1; $TMUX ordos end 2>/dev/null; rm -rf "$OUT"' 0 1 15

fail() {
	echo "FAIL: $1"
	exit 1
}

# allowed ARGUMENTS EXPECTED: at Low, ARGUMENTS succeed and print EXPECTED.
allowed() {
	got=$(low "$1"; echo "exit=$?")
	[ "$got" = "$2
exit=0" ] || { [ -z "$2" ] && [ "$got" = "exit=0" ]; } ||
	    fail "at Low, '$1' gave '$got', expected '$2'"
}

# refused ARGUMENTS WHAT: at Low, ARGUMENTS fail with an error naming WHAT and
# saying a client at Low integrity can't.
refused() {
	got=$(low "$1"; echo "exit=$?")
	case "$got" in
	*"$2"*"a client at Low integrity, such as an agent, can't"*exit=1) ;;
	*) fail "at Low, '$1' gave '$got', expected a refusal naming $2" ;;
	esac
}

# The helper really runs a program at Low.
MSYS2_ARG_CONV_EXCL='*' "$PS" -NoProfile -ExecutionPolicy Bypass -File "$LOW" \
    -Exe 'C:\Windows\System32\whoami.exe' -Arguments '/groups' |
    grep -q 'S-1-16-4096' || fail "the helper doesn't run at Low"

$TMUX -fNUL session new -d -s a -n a1 </dev/null || fail "new-session"
PANE=$($TMUX message show -p -t a: '#{pane_id}' | tr -d '\r')
wait_ready a: || fail "the pane's shell didn't start"
windows() {
	$TMUX tab list -a | wc -l | tr -d ' '
}

# Reads.
allowed 'message show -p -t a: "#{session_name}"' a
allowed 'pane list -t a: -F "#{pane_id}"' "$PANE"
allowed 'session list -F "#{session_name}"' a
allowed 'session has -t a' ''
allowed 'option show -gv base-index' "$($TMUX option show -gv base-index | tr -d '\r')"
allowed 'pane capture -p -t a: -S 0 -E 0' "$($TMUX pane capture -p -t a: -S 0 -E 0 | tr -d '\r')"

# The state agent tools keep, checked by the normal client.
allowed "option set -p -t $PANE @claude-session 0f8e-11aa" ''
[ "$($TMUX option show -pqv -t "$PANE" @claude-session | tr -d '\r')" = 0f8e-11aa ] ||
    fail "@claude-session wasn't set"
allowed "option set -w -t $PANE @claude working" ''
allowed "option set -wu -t $PANE @claude" ''
allowed "tab set-status -t a: waiting" ''
[ "$($TMUX option show -wqv -t a: @claude | tr -d '\r')" = waiting ] ||
    fail "set-window-status didn't set @claude"
allowed "option set -w -t $PANE monitor-bell off" ''
allowed "option set -pF -t $PANE @agent-question-sync \"#{e|+:0#{@agent-question-sync},1}\"" ''
[ "$($TMUX option show -pqv -t "$PANE" @agent-question-sync | tr -d '\r')" = 1 ] ||
    fail "set -pF didn't expand its value"
allowed "shell if -F -t $PANE \"#{?@claude-hold,,1}\" \"option set -w -t $PANE @claude-hold held\"" ''
[ "$($TMUX option show -wqv -t a: @claude-hold | tr -d '\r')" = held ] ||
    fail "if-shell -F didn't run its command"
allowed 'channel signal low-channel' ''

# Running a program, writing a file, making a window, sending input.
before=$(windows)
refused 'shell run "echo hi"' 'shell run'
refused 'tab new' 'tab new'
refused 'tab new -d cmd.exe' 'tab new'
refused "pane split -t $PANE" 'pane split'
refused "pane respawn -k -t $PANE" 'pane respawn'
refused 'session new -d -s b' 'session new'
[ "$(windows)" = "$before" ] || fail "a refused command made a window"
refused 'shell if "exit 0" "message show hi"' 'shell if'
refused "pane send-keys -t $PANE echo Enter" 'pane send-keys'
$TMUX buffer set -b x secret || fail "set-buffer"
SAVED=$(cygpath -w "$OUT/saved.txt")
refused "buffer save -b x \"$SAVED\"" 'buffer save'
[ -e "$OUT/saved.txt" ] && fail "save-buffer wrote the file"
refused "buffer paste -b x -t $PANE" 'buffer paste'
refused 'buffer set -b y hi' 'buffer set'
refused "pane capture -t $PANE" 'pane capture'
refused "pane pipe -t $PANE \"cmd.exe\"" 'pane pipe'
refused 'popup open -E cmd.exe' 'popup open'
refused 'key bind -n F12 shell run exit' 'key bind'
refused 'hook set -g after-tab-new "shell run exit"' 'hook set'
refused 'environment set -g PATH x' 'environment set'

# A format runs no job: refused outright, and not run when it comes from an
# option the user set. A job is its client's and goes when the client does, so
# each client waits (wait-for) while its job would run, and the job shows by
# the file it writes: the normal client's, started after the one at Low,
# writes its file and the one at Low none.
refused 'message show -p "#(echo hi)"' 'message show'
JOBS=$(cygpath -m "$OUT")
$TMUX option set -g @low-job "#(echo ran>>$JOBS/low-job)" || fail "set @low-job"
$TMUX option set -g @job "#(echo ran>>$JOBS/job)" || fail "set @job"
low 'message show -p "[#{E:@low-job}]" ; channel wait low-job' >"$OUT/low-out" &
lowjob=$!
messaged() {
	$TMUX message list | tr -d '\r' | grep -q "command: channel wait $1"
}
wait_until messaged low-job || fail "the client at Low didn't reach wait-for"
$TMUX message show -p '#{E:@job}' \; channel wait job >/dev/null &
job=$!
wait_until test -s "$OUT/job" || fail "a normal client's #() didn't run"
$TMUX channel signal job
$TMUX channel signal low-job
wait $job $lowjob
[ "$(cat "$OUT/low-out")" = '[]' ] ||
    fail "at Low, the #() from an option gave '$(cat "$OUT/low-out")'"
[ -e "$OUT/low-job" ] && fail "a #() a client at Low expanded ran"

# Options: only the agents' own, on a window or pane, with values that are
# what they hold.
refused "option set -p -t $PANE @at-menu \"shell run calc\"" @at-menu
refused "option set -w -t $PANE @work-on-app calc" @work-on-app
refused 'option set -g @claude working' -g
refused "option set -t a: @claude working" "window's (-w) or pane's (-p)"
refused "option set -w -t $PANE default-command calc" default-command
refused "option set -p -t $PANE remain-on-exit on" remain-on-exit
refused "option set -p -t $PANE \"#{l:@at-menu}\" calc" @at-menu
refused "option set -p -t $PANE @claude-session \"x --settings evil.json\"" @claude-session
refused "option set -p -t $PANE @claude-cwd \"C:\\x;shell run\"" @claude-cwd
refused "option set -p -t $PANE @strip-plan \"#{E:@at-menu}\"" @strip-plan
refused "option set -pF -t $PANE @strip-plan \"#{l:#{E:@at-menu}}\"" @strip-plan
refused "option set -a -p -t $PANE @strip-plan x" -a

# The commands if-shell -F and source-file run are checked in turn.
refused 'shell if -F 1 "shell run exit"' 'shell run'
printf 'option set -p -t %s @strip-who agent\n' "$PANE" >"$OUT/ok.conf"
printf 'tab new -d\n' >"$OUT/bad.conf"
allowed "config load \"$(cygpath -w "$OUT/ok.conf")\"" ''
[ "$($TMUX option show -pqv -t "$PANE" @strip-who | tr -d '\r')" = agent ] ||
    fail "source-file didn't run its commands"
before=$(windows)
refused "config load \"$(cygpath -w "$OUT/bad.conf")\"" 'tab new'
[ "$(windows)" = "$before" ] || fail "a sourced new-window made a window"

# A normal client is unaffected.
got=$($TMUX shell run 'echo hi' | tr -d '\r')
[ "$got" = hi ] || fail "run-shell from a normal client gave '$got'"
before=$(windows)
$TMUX tab new -d -t a: || fail "new-window from a normal client"
[ "$(windows)" -gt "$before" ] || fail "a normal client's new-window made none"
$TMUX option set -g @at-menu x || fail "set -g from a normal client"

# A server at Low gives a client at Low every right: the two are at one level.
# Its records go where Low may write. The client that starts it waits while
# the checks run: started under CTest, a server at Low ends with the process
# that started it.
ORDOS_FLIGHT_DIR=$(cygpath -m "$OUT/low/flight") \
    ORDOS_LOG=$(cygpath -m "$OUT/low/tmux.log") \
    low_on "$LOWSOCK" '-fNUL session new -d -s z ; channel wait low-server' \
    >/dev/null &
starter=$!
low_server() {
	low_on "$LOWSOCK" 'session has -t z' >/dev/null 2>&1
}
wait_until low_server || fail "a client at Low couldn't start a server"
got=$(low_on "$LOWSOCK" 'shell run "echo hi"')
[ "$got" = hi ] || fail "at Low on a server at Low, run-shell gave '$got'"
got=$($TEST_TMUX -L"$LOWSOCK" shell run 'echo hi' | tr -d '\r')
[ "$got" = hi ] || fail "on a server at Low, a normal client's run-shell gave '$got'"
low_on "$LOWSOCK" 'channel signal low-server' >/dev/null
wait $starter

exit 0
