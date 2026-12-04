#!/bin/sh

# start-program runs a program from the server with no shell: an argument with
# spaces reaches it whole, and one that can't start fails with its name. A
# program named without a path is found on the global environment's PATH, not
# the PATH the server started with, and runs with the global environment.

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

fail() {
	echo "FAIL: $1"
	exit 1
}

WTMUX=$(cygpath -w "$(readlink -f "$TEST_TMUX")")
"$(dirname "$TEST_TMUX")/alt-tab-test.exe" || fail "Alt+Tab and Win tap hook gates"

# The server starts with old/ on its own PATH; the global environment's PATH
# is changed below to "global tools" alone, as home-sync changes it on a server
# that keeps running (TMUX-247).
mkdir "$OUT/old" "$OUT/global tools" || fail "probe folders"
cp "$(cygpath -u "$SYSTEMROOT")/System32/where.exe" "$OUT/old/tmux-sp-old.exe" ||
    fail "old probe"
cp "$(readlink -f "$TEST_TMUX")" "$OUT/global tools/tmux-sp-probe.exe" ||
    fail "global probe"
PATH="$OUT/old:/bin:/usr/bin" $TMUX -fNUL session new -d -s p </dev/null ||
    fail "start server"

$TMUX role start "$WTMUX" "-L$TEST_SOCKET" option set -g @started 'two words' ||
    fail "start-program"
started() {
	[ "$($TMUX option show -gqv @started | tr -d '\r')" = "two words" ]
}
wait_until started || fail "the program didn't run with its argument whole"

ERR=$($TMUX role start no-such-program-94.exe 2>&1 | tr -d '\r')
case "$ERR" in
*"can't start no-such-program-94.exe"*) ;;
*) fail "a missing program gave: $ERR" ;;
esac
$TMUX session has -t p || fail "server ended after a failed start"

$TMUX role start -K M-Tab no-such-program-94.exe >/dev/null 2>&1 &&
    fail "missing program succeeded"
[ -z "$($TMUX option show -gqv @start-program-key | tr -d '\r')" ] ||
    fail "failed launch left a pending key"
$TMUX role start -K no-such-key "$WTMUX" "-L$TEST_SOCKET" \
    set -g @invalid-key-started yes >/dev/null 2>&1 && fail "invalid key succeeded"
[ -z "$($TMUX option show -gqv @invalid-key-started | tr -d '\r')" ] ||
    fail "invalid key started the program"

$TMUX key bind -n M-Tab option set -g @launch-key forward || fail "bind forward"
$TMUX key bind -n M-BTab option set -g @launch-key backward || fail "bind backward"
$TMUX role start -K M-Tab "$WTMUX" "-L$TEST_SOCKET" \
    set -g @started first || fail "defer forward"
$TMUX role start -K M-BTab "$WTMUX" "-L$TEST_SOCKET" \
    set -g @started second || fail "replace deferred key"
[ -z "$($TMUX option show -gqv @launch-key | tr -d '\r')" ] ||
    fail "key ran without a client"

PS="$(cygpath -m "$POWERSHELL_EXE")"
attach() {
    "$PS" -NoProfile -ExecutionPolicy Bypass \
        -File "$(cygpath -w "$(dirname "$0")/win32-pty.ps1")" \
        -Command "\"$WTMUX\" -L$TEST_SOCKET session attach" \
        -Cols 100 -Rows 30 -ResizeFile "$(cygpath -w "$OUT/resize")" &
}
delivered() {
    [ "$($TMUX option show -gqv @launch-key | tr -d '\r')" = backward ]
}
attach
wait_until delivered || fail "key was not delivered to the attached client"
[ -z "$($TMUX option show -gqv @start-program-key | tr -d '\r')" ] ||
    fail "delivered key was not cleared"
$TMUX client detach || fail "detach"
detached() { [ -z "$($TMUX client list | tr -d '\r')" ]; }
wait_until detached || fail "client did not detach"
$TMUX option set -g @launch-key consumed || fail "mark consumed"
attach
attached() { [ -n "$($TMUX client list | tr -d '\r')" ]; }
wait_until attached || fail "second client did not attach"
[ "$($TMUX option show -gqv @launch-key | tr -d '\r')" = consumed ] ||
    fail "key was delivered a second time"
echo "PASS: launch key waits for attachment, replaces repeats and runs once"

NATIVE=$(cygpath -ma "$OUT")
$TMUX environment set -g PATH "$NATIVE/global tools;$SYSTEMROOT/System32" ||
    fail "set global PATH"
$TMUX environment set -g SP_PROBE from-global || fail "set probe variable"
$TMUX option set -ga update-environment SP_PROBE || fail "update-environment"
$TMUX role start tmux-sp-probe.exe "-L$TEST_SOCKET" session new -d -s probe ||
    fail "a program on the global PATH didn't start"
probed() { $TMUX session has -t probe 2>/dev/null; }
wait_until probed || fail "the program found on the global PATH didn't run"
[ "$($TMUX environment show -t probe SP_PROBE | tr -d '\r')" = \
    SP_PROBE=from-global ] || fail "the program didn't get the global environment"
$TMUX role start tmux-sp-old.exe >/dev/null 2>&1 &&
    fail "a program on the server's own PATH started"
echo "PASS: start-program finds a program on the global PATH, not the server's"

$TMUX key bind -T global-no-client 'W-`' role start x.exe || fail "bind"
$TMUX key list -T global-no-client | grep -q 'role start' || fail "bound key"

echo "PASS: start-program"
