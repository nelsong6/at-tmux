#!/bin/sh

# new session command

PATH=/bin:/usr/bin
TERM=screen

[ -z "$TEST_TMUX" ] && TEST_TMUX=$(readlink -f ../tmux)
TMUX="$TEST_TMUX -Ltest"
$TMUX ordos end 2>/dev/null

TMP=$(mktemp)
trap "rm -f $TMP" 0 1 15

cat <<EOF >$TMP
session new
tab new sleep 101
tab new -- sleep 102
tab new "sleep 103"
EOF

$TMUX -f$TMP start-server
[ $($TMUX tab list|wc -l) -eq 4 ] || exit 1
$TMUX ordos end 2>/dev/null

exit 0
