#!/bin/sh
# shellcheck disable=SC2329 # its functions are called by name, through wait_until, a trap or another such helper

# A row a pane let wrap on its own reaches the client's console whole: its
# last column and the wrapped part on the next row (HOMECFG-21: with the
# console's autowrap off, both were lost and later rows drew one row off).
# The client runs in a pane of a second server, which stands in for Windows
# Terminal; that pane shows what the client's console drew.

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

CFG="$OUT/wrap.conf"
cat >"$CFG" <<EOF
option set -g default-shell "$(cygpath -m "$POWERSHELL_EXE")"
option set -g status off
EOF

# 40 columns, then more: the pane wraps it, as a program's long line. It
# starts on a cleared screen, clear of anything the shell's profile printed.
$TMUX -f "$CFG" session new -d -x40 -y10 \
    "while (-not (Test-Path '$(cygpath -m "$OUT/go")')) { Start-Sleep -Milliseconds 50 }; [Console]::Write([string][char]27 + '[H' + [char]27 + '[2J' + ('A' * 39) + 'Z' + 'wrapped'); Start-Sleep 60" \
    </dev/null || exit 1
$OUTER -f "$CFG" session new -d -x40 -y10 "& '$(cygpath -ma "$TEST_TMUX")' -L$TEST_SOCKET session attach" \
    </dev/null || exit 1

attached() {
	[ -n "$($TMUX client list 2>/dev/null)" ]
}
wait_until attached || { echo "client never attached"; $OUTER pane capture -p; exit 1; }

# Written while the client is attached, so it is drawn as it arrives.
touch "$OUT/go"
EXPECTED="$(printf 'AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAZ\nwrapped')"
rows() {
	$1 capture-pane -p 2>/dev/null | tr -d '\r' | head -2
}
inner_has() {
	[ "$(rows "$TMUX")" = "$EXPECTED" ]
}
wait_until inner_has || { echo "pane never held the wrapped row"; exit 1; }
drawn() {
	[ "$(rows "$OUTER")" = "$EXPECTED" ]
}
if ! wait_until drawn; then
	echo "client drew:"
	rows "$OUTER"
	exit 1
fi

$OUTER ordos end 2>/dev/null
$TMUX ordos end 2>/dev/null

echo "ALL WRAP TESTS PASSED"
exit 0
