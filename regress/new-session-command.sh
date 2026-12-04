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
session new sleep 101
session new -- sleep 102
session new "sleep 103"
EOF

$TMUX -f$TMP start-server
[ $($TMUX session list|wc -l) -eq 3 ] || exit 1
$TMUX ordos end 2>/dev/null

exit 0
