#!/bin/sh

# win32-run.sh TEST: runs regress/TEST and fails it if it leaves anything
# running from the build folder (TEST_BUILD, else this checkout's build),
# naming each process and then ending it. It fails without running TEST if
# something from the build folder is running already, and ends nothing then.

dir=$(dirname "$0")
build=$(cygpath -aw "${TEST_BUILD:-$dir/../build}")

# running SECONDS ACTION: lists the build folder's processes still running
# after up to SECONDS for them to exit; ACTION end then ends them.
running() {
	powershell.exe -NoProfile -Command "
		\$deadline = (Get-Date).AddSeconds($1)
		do {
			\$p = @(Get-CimInstance Win32_Process |
				Where-Object { \$_.ExecutablePath -like '$build\\*' })
			if (-not \$p) { break }
			Start-Sleep -Milliseconds 200
		} while ((Get-Date) -lt \$deadline)
		\$p | ForEach-Object {
			'pid ' + \$_.ProcessId + ': ' + \$_.CommandLine
			if ('$2' -eq 'end') {
				Stop-Process -Id \$_.ProcessId -Force -ErrorAction SilentlyContinue
			}
		}" | tr -d '\r'
}

# report MESSAGE LIST: prints MESSAGE and LIST, and in GitHub Actions makes
# each line an error annotation on the run.
report() {
	echo "FAIL: $1"
	echo "$2" | sed 's/^/  /'
	[ -n "$GITHUB_ACTIONS" ] && echo "$2" | sed "s/^/::error::$1 /"
}

left=$(running 0 keep)
if [ -n "$left" ]; then
	report "already running from the build folder before $1:" "$left"
	exit 1
fi

# The servers a test starts keep their crash records and log in a folder of
# their own, removed after the run. In ~/.tmux they sat beside the
# live server's, where a test server's end read as a crash (TMUX-164). A test
# that checks those records points them somewhere of its own.
records=$(mktemp -d)
ORDOS_FLIGHT_DIR=$(cygpath -m "$records/flight")
ORDOS_LOG=$(cygpath -m "$records/tmux.log")
export ORDOS_FLIGHT_DIR ORDOS_LOG

# Every server sources $LOCALAPPDATA/at-home/programs.conf (at-defaults.c), so a
# test server read the PC's live one, home-sync's: on upstairspc's runner, with
# no S: in session 0, its @session-set-ready-file held every server and put the
# Waiting for the NAS menu in front of the tests' keys (TMUX-254). The servers
# read one of the run's own that isn't there; a test that needs a programs.conf
# unsets this and writes its own under a LOCALAPPDATA of its own.
ORDOS_PROGRAMS_CONF=$(cygpath -m "$records/programs.conf")
export ORDOS_PROGRAMS_CONF
# The same for programs.d beside it, at-update's (at-programs.c, AHT-231).
ORDOS_PROGRAMS_D=$(cygpath -m "$records/programs.d")
export ORDOS_PROGRAMS_D

timeout --foreground --kill-after=5 "${TEST_TIMEOUT:-300}" bash "$dir/$1"
status=$?
if [ $status -eq 124 ] || [ $status -eq 137 ]; then
	report "$1 exceeded ${TEST_TIMEOUT:-300}s" "test was stopped"
fi

left=$(running 10 end)
if [ -n "$left" ]; then
	report "$1 left running:" "$left"
	[ $status -eq 0 ] && status=1
fi
rm -rf "$records"
exit $status
