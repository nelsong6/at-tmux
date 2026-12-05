#!/bin/sh

# A tmux server and its clients leave no files in TEMP (SES-459). On Windows 10
# and later libevent makes each socket pair (one per event loop, so one per tmux
# process) through a Unix socket file named like GetTempFileName's (abc1F2E.tmp)
# and never deleted it: every client and server left one behind, 1.7 million on a
# PC with tmux in daily use. dep/vcpkg-overlay-ports/libevent deletes it once the
# pair is connected. The test's TEMP is a folder of its own (CMakeLists.txt).

PATH=/bin:/usr/bin
TERM=screen

[ -z "$TEST_TMUX" ] && TEST_TMUX=$(readlink -f ../tmux)
. "$(dirname "$0")/win32-test.sh"
TMUX="$TEST_TMUX -L$TEST_SOCKET"
. "$(dirname "$0")/win32-wait.sh"
$TMUX kill-server 2>/dev/null
wait_gone

temp=$(cygpath -u "${TMP:-$TEMP}")
[ -d "$temp" ] || { echo "TEMP is not a folder: $temp"; exit 1; }
trap '$TMUX kill-server 2>/dev/null' 0 1 15

# The socket files sit in TEMP itself, named by GetTempFileName: up to three
# prefix characters and up to four hex digits.
socket_files() {
	find "$temp" -maxdepth 1 -name '*.tmp' | grep -E '/[a-z0-5]{3}[0-9A-F]{1,4}\.tmp$'
}

before=$(socket_files | wc -l)

$TMUX -fNUL new -d </dev/null || { echo "new-session failed"; exit 1; }
i=0
while [ $i -lt 10 ]; do
	$TMUX display -p '#{session_name}' >/dev/null </dev/null || { echo "display-message $i failed"; exit 1; }
	i=$((i + 1))
done
$TMUX kill-server 2>/dev/null
wait_gone

after=$(socket_files | wc -l)
if [ "$after" -ne "$before" ]; then
	echo "a server and 11 clients left $((after - before)) socket files in TEMP ($temp):"
	socket_files | head -5
	exit 1
fi

echo "ALL TEMP-FILES TESTS PASSED"
exit 0
