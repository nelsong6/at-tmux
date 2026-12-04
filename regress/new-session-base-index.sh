#!/bin/sh

# new session base-index

PATH=/bin:/usr/bin
TERM=screen

[ -z "$TEST_TMUX" ] && TEST_TMUX=$(readlink -f ../tmux)
TMUX="$TEST_TMUX -Ltest"
$TMUX ordos end 2>/dev/null

TMP=$(mktemp)
trap "rm -f $TMP" 0 1 15

cat <<EOF >$TMP
option set -g base-index 100
session new
option set base-index 200
tab new
EOF

$TMUX -f$TMP start-server
echo $($TMUX tab list -F'#{tab_index}') >$TMP
(echo "100 200"|cmp -s - $TMP) || exit 1
$TMUX ordos end 2>/dev/null

exit 0
