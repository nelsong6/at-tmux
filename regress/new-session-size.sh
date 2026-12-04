#!/bin/sh

# new-session without clients should be the right size

PATH=/bin:/usr/bin
TERM=screen

[ -z "$TEST_TMUX" ] && TEST_TMUX=$(readlink -f ../tmux)
TMUX="$TEST_TMUX -Ltest"
$TMUX ordos end 2>/dev/null

TMP=$(mktemp)
trap "rm -f $TMP" 0 1 15

$TMUX -f/dev/null session new -d </dev/null || exit 1
sleep 1
$TMUX session list -F "#{tab_width} #{tab_height}" >$TMP
printf "80 24\n"|cmp -s $TMP - || exit 1
$TMUX ordos end 2>/dev/null

$TMUX -f/dev/null session new -d -x 100 -y 50 </dev/null || exit 1
sleep 1
$TMUX session list -F "#{tab_width} #{tab_height}" >$TMP
printf "100 50\n"|cmp -s $TMP - || exit 1
$TMUX ordos end 2>/dev/null

exit 0
